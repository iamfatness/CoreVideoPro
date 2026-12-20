// Device sign-in (spec 7.2; RFC 8628 device authorization grant with RFC 9449 DPoP key binding;
// docs/reference/platform-api.md R34-R38).
//
// The app asks for a code with a DPoP proof (R37), which binds the code to its key. A person opens
// /activate, signs in, and looks the user code up (R34) and approves (R35) or denies (R36) it in
// their CURRENT organisation: a pending code belongs to no org, and the org is always the caller's,
// never one named by the request. Approval creates the machine (`pending`) and takes its seat, or,
// with no free seat, still completes and the machine signs in on a `trial` lease (spec 8.3, 8.6). The
// app polls (R38) with the same key and collects a MachineGrant: machine `active`, lease, refresh
// credential, access token, code `consumed`.
//
// Device codes are `cvd_` + 256 random bits, stored only as SHA-256 hex. User codes are 8 characters
// from the RFC 8628 section 6.1 alphabet (no vowels, so no words), shown XXXX-XXXX and compared after
// normaliseCode. Every state change is a conditional UPDATE (`WHERE status = 'pending'` /
// `'approved'`) with the rows that depend on it gated on `changes() = 1` in the same batch, so a
// code is approved once and consumed once, however requests race. Nothing here logs or audits a
// device code, a user code or a hash of either.

import { auditWhen, type AuditActor } from "../lib/audit";
import { newId, randomToken, sha256Hex } from "../lib/crypto";
import { isoTime } from "../lib/http";
import { holdsSeat, releaseLease, renewLease, takeSeat, type LeaseTier } from "../leases/leases";
import type { OrgCtx } from "../orgs/guards";
import { productForMachine, seatSummary } from "../platform/seats";
import { showInOrg } from "../shows/shows";
import type { SigningKeys } from "../tokens/keys";
import { MACHINE_PRODUCTS } from "../verify";
import { cleanText, MAX_MACHINE_NAME, machineAccessToken, machineActor, showOf, type MachineKind, type MachineProduct, type MachineRow, type ShowRef } from "./machines";
import { refreshInsert } from "./refresh";

export const DEVICE_CODE_TTL_S = 900;
export const POLL_INTERVAL_S = 5;
/** RFC 8628 section 6.1: base-20, no vowels. */
export const USER_CODE_ALPHABET = "BCDFGHJKLMNPQRSTVWXZ";
/** RFC 8628 section 3.5: each slow_down adds 5 s to the interval. */
const SLOW_DOWN_STEP_S = 5;
const USER_CODE_RE = new RegExp(`^[${USER_CODE_ALPHABET}]{8}$`);
const DEVICE_CODE_RE = /^cvd_[A-Za-z0-9_-]{43}$/;
const MAX_OS = 40;
const MAX_HOLDERS = 200;

export type DeviceInput = { product: MachineProduct; name: string; os: string; kind_hint: MachineKind | null };

export type MachineGrant = {
  machine_id: string;
  org: { id: string; name: string };
  show: ShowRef | null;
  kind: MachineKind;
  access_token: string;
  token_type: "DPoP";
  expires_in: number;
  refresh_token: string;
  lease: string;
};

export type PollError = "authorization_pending" | "slow_down" | "access_denied" | "expired_token" | "invalid_grant" | "invalid_dpop_proof" | "volt-off";

type CodeRow = {
  device_code_hash: string;
  user_code: string;
  product: MachineProduct;
  machine_name: string;
  os: string;
  kind_hint: MachineKind | null;
  jkt: string;
  public_jwk: string;
  status: "pending" | "approved" | "denied" | "consumed";
  org_id: string | null;
  show_id: string | null;
  machine_id: string | null;
  approved_by: string | null;
  interval_s: number;
  last_poll_at: number | null;
  expires_at: number;
  created_at: number;
};

/** A user code as typed (any case, spaces, dashes) -> its 8 stored characters, or null. */
export function normaliseCode(value: unknown): string | null {
  if (typeof value !== "string" || value.length > 64) return null;
  const v = value.toUpperCase().replace(/[\s-]/g, "");
  return USER_CODE_RE.test(v) ? v : null;
}

/** The stored 8 characters -> XXXX-XXXX. */
export function formatCode(code: string): string {
  return `${code.slice(0, 4)}-${code.slice(4)}`;
}

/** 8 characters, uniform over the alphabet (rejection sampling: 240 = 12 x 20). */
function newUserCode(): string {
  let out = "";
  while (out.length < 8) {
    for (const b of crypto.getRandomValues(new Uint8Array(16))) {
      if (b < 240 && out.length < 8) out += USER_CODE_ALPHABET[b % 20];
    }
  }
  return out;
}

export type MachineInfo = Omit<DeviceInput, "product">;

/** A request's `machine:{name (1-80), os (1-40), kind_hint?}` (R37, R39), or null (400 invalid_request). */
export function parseMachineInfo(m: unknown): MachineInfo | null {
  if (!m || typeof m !== "object" || Array.isArray(m)) return null;
  const machine = m as Record<string, unknown>;
  const name = cleanText(machine.name, MAX_MACHINE_NAME);
  const os = cleanText(machine.os, MAX_OS);
  const hint = machine.kind_hint ?? null;
  if (!name || !os || !(hint === null || hint === "venue" || hint === "cloud")) return null;
  return { name, os, kind_hint: hint };
}

/** R37 body `{product, machine:{name (1-80), os (1-40), kind_hint?}}`, or null (400 invalid_request). */
export function parseDeviceInput(body: Record<string, unknown>): DeviceInput | null {
  if (typeof body.product !== "string" || !(MACHINE_PRODUCTS as readonly string[]).includes(body.product)) return null;
  const info = parseMachineInfo(body.machine);
  return info && { product: body.product as MachineProduct, ...info };
}

function isUniqueViolation(err: unknown): boolean {
  return err instanceof Error && /UNIQUE constraint failed/i.test(err.message);
}

/**
 * R37. A new pending code bound to the key `jkt`. Not audited: the caller has no account yet, and an
 * unauthenticated caller never writes a durable audit row (the code row itself is swept an hour
 * after expiry). The org's audit starts at `machine.approve`.
 */
export async function startDevice(db: D1Database, input: DeviceInput, jwk: JsonWebKey, jkt: string, now: number): Promise<{ device_code: string; user_code: string }> {
  const public_jwk = JSON.stringify({ kty: jwk.kty, crv: jwk.crv, x: jwk.x, y: jwk.y });
  // A user code clash (about 1 in 10^10 per live code) just draws again.
  for (let attempt = 0; ; attempt++) {
    const device_code = `cvd_${randomToken(32)}`;
    const user_code = newUserCode();
    try {
      await db
        .prepare(
          `INSERT INTO device_codes (device_code_hash, user_code, product, machine_name, os, kind_hint, jkt, public_jwk, status, interval_s, expires_at, created_at)
           VALUES (?, ?, ?, ?, ?, ?, ?, ?, 'pending', ?, ?, ?)`,
        )
        .bind(await sha256Hex(device_code), user_code, input.product, input.name, input.os, input.kind_hint, jkt, public_jwk, POLL_INTERVAL_S, now + DEVICE_CODE_TTL_S * 1000, now)
        .run();
      return { device_code, user_code: formatCode(user_code) };
    } catch (err) {
      if (!isUniqueViolation(err) || attempt >= 4) throw err;
    }
  }
}

async function codeByUserCode(db: D1Database, user_code: unknown): Promise<CodeRow | null> {
  const code = normaliseCode(user_code);
  if (!code) return null;
  return db.prepare("SELECT * FROM device_codes WHERE user_code = ?").bind(code).first<CodeRow>();
}

/** A code the caller may see: pending (no org yet), or one that belongs to the caller's org. */
function visible(row: CodeRow | null, org: OrgCtx | null): row is CodeRow {
  return !!row && (row.org_id === null || (org !== null && row.org_id === org.id));
}

/** Pending or approved and past its expiry: the code is dead (410 expired / expired_token). */
function expired(row: CodeRow, now: number): boolean {
  return (row.status === "pending" || row.status === "approved") && row.expires_at <= now;
}

function hasProduct(org: OrgCtx, product: MachineProduct): boolean {
  return org.products.includes(productForMachine[product]);
}

export type LookupView = {
  request: { product: MachineProduct; machine_name: string; os: string; kind: MachineKind; expires_at: string };
  org: { id: string; name: string; seats: { in_use: number; available: number }; holders?: { id: string; name: string; os: string; last_seen_at: string | null; lease_expires: string | null }[] } | null;
  can_approve: boolean;
  reason?: "no-org" | "no-product-access" | "volt-off" | "approved" | "consumed" | "denied";
  /** Present (true) when the caller must pick a show from their allow-list to approve (L3 I1). */
  show_required?: true;
};

/**
 * Whether the caller must name a show to approve: a member with a show allow-list (`shows` not
 * null). A machine with no show gets `shows: "*"` in every access token, so only those who already
 * reach every show (owners, admins, members with no allow-list) may approve without one.
 */
function showRequired(org: OrgCtx): boolean {
  return org.role === "member" && org.shows !== null;
}

/**
 * R34. The request behind `user_code` and the caller's current org (`org`, null when the session
 * has none), with its seats for the product, the machines holding them (live licensed leases; org
 * admins and owners only), and whether the caller can approve it here. No free seat does not stop
 * approval (the machine signs in on a trial; `available` 0 tells the page to say so). A
 * `volt-server` needs the org's Volt on (`volt-off`). A code that belongs to another org is unknown.
 */
export async function lookup(db: D1Database, user_code: unknown, org: OrgCtx | null, now: number): Promise<LookupView | { error: "unknown-code" | "expired" }> {
  const row = await codeByUserCode(db, user_code);
  if (!visible(row, org)) return { error: "unknown-code" };
  if (expired(row, now)) return { error: "expired" };
  const request = { product: row.product, machine_name: row.machine_name, os: row.os, kind: row.kind_hint ?? "venue", expires_at: isoTime(row.expires_at) as string };
  if (!org) return { request, org: null, can_approve: false, reason: "no-org" };
  const summary = await seatSummary(db, org.id, now);
  const seat = productForMachine[row.product];
  // volt-server takes no seat (spec 8.5): it needs the org's Volt switch on.
  const seats = seat === "volt" ? { in_use: 0, available: summary.volt.on ? 1 : 0 } : { in_use: summary[seat].in_use, available: summary[seat].available };
  const view: LookupView = { request, org: { id: org.id, name: org.name, seats }, can_approve: false };
  if (org.role === "owner" || org.role === "admin") {
    const { results } = await db
      .prepare(
        `SELECT m.id, m.name, m.os, m.last_seen_at, l.expires_at FROM leases l JOIN machines m ON m.org_id = l.org_id AND m.id = l.machine_id
         WHERE l.org_id = ? AND l.product = ? AND l.released_at IS NULL AND l.expires_at > ? ORDER BY m.last_seen_at DESC, m.id LIMIT ?`,
      )
      .bind(org.id, row.product, now, MAX_HOLDERS)
      .all<{ id: string; name: string; os: string; last_seen_at: number | null; expires_at: number }>();
    (view.org as NonNullable<LookupView["org"]>).holders = results.map((m) => ({ id: m.id, name: m.name, os: m.os, last_seen_at: isoTime(m.last_seen_at), lease_expires: isoTime(m.expires_at) }));
  }
  if (!hasProduct(org, row.product)) view.reason = "no-product-access";
  else if (row.status !== "pending") view.reason = row.status;
  else if (seat === "volt" && !summary.volt.on) view.reason = "volt-off";
  else view.can_approve = true;
  if (showRequired(org)) view.show_required = true;
  return view;
}

export type ApproveError = "unknown-code" | "no-product-access" | "show-required" | "volt-off" | "expired" | "not-pending" | "not-found";

/**
 * R35. Approves `user_code` into the caller's current org `org`: the caller needs the product
 * (productForMachine) in that org, and a `show_id` must be an unarchived show of the org on the
 * caller's allow-list (404 not-found otherwise, like another org's show). Creates the machine
 * (`pending`) and takes its seat, capped at the code's expiry: `tier` `licensed`, or `trial` when no
 * seat is free (approval still completes, spec 8.3). A `volt-server` takes no seat and needs Volt on
 * (`volt-off`). Approving a code this org already approved answers the same machine. Audited
 * `machine.approve` and `lease.take` (or `lease.refused`, detail `no-free-seats`) as
 * `approver.actor` (orgActor).
 */
export async function approve(
  db: D1Database,
  org: OrgCtx,
  approver: { person_id: string; actor: AuditActor },
  user_code: unknown,
  show_id: unknown,
  now: number,
  again = true,
): Promise<{ machine_id: string; name: string; tier: LeaseTier } | { error: ApproveError }> {
  const row = await codeByUserCode(db, user_code);
  if (!visible(row, org)) return { error: "unknown-code" };
  // An acting platform admin holds no products (support takes no seats); refused explicitly too.
  if (org.acting || !hasProduct(org, row.product)) return { error: "no-product-access" };
  if (expired(row, now)) return { error: "expired" };
  // The show is checked first, so a foreign or archived show is 404 on an approved code too.
  let show: string | null = null;
  if (show_id !== undefined && show_id !== null) {
    const s = typeof show_id === "string" ? await showInOrg(db, org.id, show_id) : null;
    const allowed = org.role === "owner" || org.role === "admin" || org.shows === null || (s !== null && org.shows.includes(s.id));
    if (!s || s.archived === 1 || !allowed) return { error: "not-found" };
    show = s.id;
  }
  // A member with a show allow-list never creates (or re-approves) a machine for every show.
  if (show === null && showRequired(org)) return { error: "show-required" };
  if (row.status === "approved" || row.status === "consumed") {
    const machine_id = row.machine_id as string;
    // Not collected yet: try the seat again (capped at the code's expiry), so an approver is never
    // told "trial" while a seat is free (a seat freed since, or a lost approval race whose winner got
    // none). A capped take never changes a live row, so a poll collecting the machine between the
    // check below and the take keeps its full lease.
    if (row.status === "approved") {
      const m = await db.prepare("SELECT product, kind FROM machines WHERE org_id = ? AND id = ? AND status = 'pending'").bind(org.id, machine_id).first<{ product: MachineProduct; kind: MachineKind }>();
      if (m && (await takeSeat(db, { machine_id, org_id: org.id, product: m.product, kind: m.kind }, now, row.expires_at, approver.actor)) === "licensed") {
        return { machine_id, name: row.machine_name, tier: "licensed" };
      }
    }
    return { machine_id, name: row.machine_name, tier: (await holdsSeat(db, org.id, machine_id, now)) ? "licensed" : "trial" };
  }
  if (row.status !== "pending") return { error: "not-pending" };

  const machine_id = newId("m");
  const kind: MachineKind = row.kind_hint ?? "venue";
  const tier = await takeSeat(db, { machine_id, org_id: org.id, product: row.product, kind }, now, row.expires_at);
  if (tier === "volt-off") return { error: "volt-off" };
  const seatAudit =
    tier === "licensed"
      ? { action: "lease.take", outcome: "ok" as const, detail: row.product }
      : { action: "lease.refused", outcome: "denied" as const, detail: "no-free-seats" };
  const [claimed] = await db.batch([
    db
      .prepare("UPDATE device_codes SET status = 'approved', org_id = ?, show_id = ?, machine_id = ?, approved_by = ? WHERE device_code_hash = ? AND status = 'pending' AND expires_at > ?")
      .bind(org.id, show, machine_id, approver.person_id, row.device_code_hash, now),
    db
      .prepare(
        `INSERT INTO machines (id, org_id, product, name, os, kind, jkt, public_jwk, show_id, signed_in_by, status, created_at)
         SELECT ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, 'pending', ? WHERE changes() = 1`,
      )
      .bind(machine_id, org.id, row.product, row.machine_name, row.os, kind, row.jkt, row.public_jwk, show, approver.person_id, now),
    auditWhen(db, { at: now, org_id: org.id, actor: approver.actor, action: "machine.approve", target: machine_id, detail: row.product }, "changes() = 1"),
    auditWhen(db, { at: now, org_id: org.id, actor: approver.actor, target: machine_id, ...seatAudit }, "changes() = 1"),
  ]);
  if (claimed.meta.changes === 1) return { machine_id, name: row.machine_name, tier };
  // Another approval, a denial or the expiry got there first: give the seat back (no machine was
  // created, so nothing was audited) and answer as of now.
  await releaseLease(db, org.id, machine_id, now);
  return again ? approve(db, org, approver, user_code, show_id, now, false) : { error: "not-pending" };
}

/** R36. Denies `user_code` in the caller's org (idempotent); audited `machine.deny`. */
export async function deny(db: D1Database, org: OrgCtx, approver: { person_id: string; actor: AuditActor }, user_code: unknown, now: number, again = true): Promise<{ denied: true } | { error: "unknown-code" | "expired" | "not-pending" }> {
  const row = await codeByUserCode(db, user_code);
  if (!visible(row, org)) return { error: "unknown-code" };
  if (row.status === "denied") return { denied: true };
  if (expired(row, now)) return { error: "expired" };
  if (row.status !== "pending") return { error: "not-pending" };
  const [denied] = await db.batch([
    db
      .prepare("UPDATE device_codes SET status = 'denied', org_id = ?, approved_by = ? WHERE device_code_hash = ? AND status = 'pending' AND expires_at > ?")
      .bind(org.id, approver.person_id, row.device_code_hash, now),
    auditWhen(db, { at: now, org_id: org.id, actor: approver.actor, action: "machine.deny", detail: row.product }, "changes() = 1"),
  ]);
  if (denied.meta.changes === 1) return { denied: true };
  return again ? deny(db, org, approver, user_code, now, false) : { error: "not-pending" };
}

/**
 * R38. The poll for `device_code` by the key `jkt`. A key other than the code's is
 * invalid_dpop_proof and changes nothing. While pending: authorization_pending, or slow_down (the
 * interval grows by 5 s) when polled sooner than the interval since the last poll. Once approved:
 * the lease (renewLease, full lifetime; licensed when a seat is held or free, else trial), an access
 * token and a refresh credential, and in one batch the code `consumed`, the machine `active`, the
 * credential stored and `machine.sign-in` audited. The lease is written just before that batch;
 * racing polls upsert the machine's one row (machine_id is its key), so they never write two.
 * A consumed code is invalid_grant; a denied one access_denied; an expired one expired_token.
 */
export async function pollToken(db: D1Database, keys: SigningKeys, device_code: string, jkt: string, now: number): Promise<MachineGrant | { error: PollError }> {
  if (!DEVICE_CODE_RE.test(device_code)) return { error: "invalid_grant" };
  const hash = await sha256Hex(device_code);
  const row = await db.prepare("SELECT * FROM device_codes WHERE device_code_hash = ?").bind(hash).first<CodeRow>();
  if (!row) return { error: "invalid_grant" };
  if (row.jkt !== jkt) return { error: "invalid_dpop_proof" };
  if (row.status === "consumed") return { error: "invalid_grant" };
  if (row.status === "denied") return { error: "access_denied" };
  if (expired(row, now)) return { error: "expired_token" };

  if (row.status === "pending") {
    // RFC 8628 3.5: slow_down is a variant of authorization_pending; it only applies while pending.
    const tooSoon = row.last_poll_at !== null && now - row.last_poll_at < row.interval_s * 1000;
    await db
      .prepare(`UPDATE device_codes SET last_poll_at = ?, interval_s = interval_s + ? WHERE device_code_hash = ? AND status = 'pending'`)
      .bind(now, tooSoon ? SLOW_DOWN_STEP_S : 0, hash)
      .run();
    return { error: tooSoon ? "slow_down" : "authorization_pending" };
  }

  const org_id = row.org_id as string;
  const machine = await db.prepare("SELECT * FROM machines WHERE org_id = ? AND id = ?").bind(org_id, row.machine_id).first<MachineRow>();
  const org = await db.prepare("SELECT id, name, status FROM orgs WHERE id = ?").bind(org_id).first<{ id: string; name: string; status: string }>();
  // Revoked before it was collected (its org was suspended).
  if (!machine || machine.status !== "pending" || !org || org.status !== "active") return { error: "access_denied" };
  const active: MachineRow = { ...machine, status: "active", last_seen_at: now };
  const lease = await renewLease(db, keys, active, now);
  // Volt switched off since approval; or the machine was revoked meanwhile (its org suspended).
  if ("error" in lease) return { error: lease.error === "volt-off" ? "volt-off" : "access_denied" };
  const access_token = await machineAccessToken(keys, active, now);
  const refresh = await refreshInsert(db, active, null, now, () => ({ sql: "changes() = 1", binds: [] }));
  const [consumed] = await db.batch([
    db
      .prepare(
        `UPDATE device_codes SET status = 'consumed' WHERE device_code_hash = ? AND status = 'approved' AND expires_at > ?
           AND EXISTS (SELECT 1 FROM machines m JOIN orgs o ON o.id = m.org_id WHERE m.org_id = ? AND m.id = ? AND m.status = 'pending' AND o.status = 'active')`,
      )
      .bind(hash, now, org_id, machine.id),
    db.prepare("UPDATE machines SET status = 'active', last_seen_at = ? WHERE org_id = ? AND id = ? AND status = 'pending' AND changes() = 1").bind(now, org_id, machine.id),
    refresh.statement,
    auditWhen(db, { at: now, org_id, actor: machineActor(machine), action: "machine.sign-in", target: machine.id, detail: machine.product }, "changes() = 1"),
  ]);
  if (consumed.meta.changes !== 1) {
    // Only two things can beat this batch (the code's expiry was checked above with the same `now`):
    // a racing poll consumed the code (it shares the machine's one lease row, which stays), or the
    // machine or its org was revoked meanwhile (revokeMachine / revokeOrgMachines released the row,
    // and the renewal above cannot have revived it: it requires a live machine).
    const again = await db.prepare("SELECT status FROM device_codes WHERE device_code_hash = ?").bind(hash).first<{ status: string }>();
    return { error: again?.status === "consumed" ? "invalid_grant" : "access_denied" };
  }
  return {
    machine_id: machine.id,
    org: { id: org.id, name: org.name },
    show: await showOf(db, machine),
    kind: machine.kind,
    access_token,
    token_type: "DPoP",
    expires_in: 3600,
    refresh_token: refresh.token,
    lease: lease.lease,
  };
}
