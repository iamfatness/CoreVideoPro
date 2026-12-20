// Enrolment tokens (spec 7.2 "Enrolment tokens", 8.1, 8.6; docs/reference/platform-api.md R30-R32,
// R39).
//
// An org admin makes a token (R31) for one product, optionally one show, with an expiry (1-2160 h)
// and a maximum number of uses (1-1000). A machine started with it (an automated cloud image) signs
// itself in with R39: the token is the credential, presented with a DPoP proof that binds the
// machine's key, exactly as device sign-in binds it. The machine lands in the token's org (never one
// named by the request), defaults to `cloud` (venue only with `kind_hint: "venue"`), is attached to
// the token's show, and is signed in by the token (`signed_in_by` = the token id).
//
// Seats (Review Focus 2, trial ruling spec 8.6): the seat is taken first (takeSeat: one conditional
// upsert, so racing enrolments on the last seat get one `licensed` and the rest `trial`). The use is
// then counted with ONE conditional UPDATE (`uses < max_uses`, not revoked, not expired, org active,
// show still live), which inserts the machine in the same batch only when it counted. When it
// counts nothing the seat is given back and the answer is invalid_grant: a failed enrolment leaves no
// seat, no machine row and no refresh credential. A trial enrolment counts a use too: the token
// bounds machines, not seats. `volt-server` needs the org's Volt on (409 volt-off, nothing counted).
//
// The token is `cve_` + 256 random bits, answered once by R31 and stored only as SHA-256 hex. No
// log or audit row ever holds the token, its hash, the machine's key thumbprint or its credentials;
// audit rows name the token by its id.

import { audit, auditWhen, type AuditActor } from "../lib/audit";
import { newId, randomToken, sha256Hex } from "../lib/crypto";
import { HttpError, isoTime } from "../lib/http";
import { releaseLease, renewLease, takeSeat, type LeaseTier } from "../leases/leases";
import type { OrgCtx } from "../orgs/guards";
import { showInOrg } from "../shows/shows";
import type { SigningKeys } from "../tokens/keys";
import { MACHINE_PRODUCTS } from "../verify";
import type { MachineGrant, MachineInfo } from "./device";
import { cleanText, machineAccessToken, machineActor, showOf, type MachineKind, type MachineProduct, type MachineRow } from "./machines";
import { refreshInsert } from "./refresh";

export const MAX_EXPIRES_IN_HOURS = 2160;
export const MAX_USES = 1000;
export const MAX_NOTE = 200;
/** R30 lists at most this many tokens (newest first). */
const MAX_LISTED = 1000;
/**
 * The seat taken at enrol is capped this far ahead until the machine is written and its full lease
 * issued (a moment later in the same request), so a request that dies in between frees its seat on
 * its own, as an uncollected device approval does at its code's expiry. A request that dies after the
 * full lease and before the final batch leaves a pending machine holding a full lease: the sweep
 * abandons it an hour later and frees that seat (src/sweep.ts).
 */
const ENROL_SEAT_HOLD_MS = 120_000;
const TOKEN_RE = /^cve_[A-Za-z0-9_-]{43}$/;
const TOKEN_ID_RE = /^et_[A-Za-z0-9_-]{16}$/;

export type EnrolmentTokenInput = { product: MachineProduct; show_id: string | null; expires_in_hours: number; max_uses: number; note: string | null };

export type EnrolmentTokenView = {
  id: string;
  product: MachineProduct;
  show_id: string | null;
  expires_at: string;
  max_uses: number;
  uses: number;
  revoked_at: string | null;
  note: string | null;
};

type TokenRow = {
  id: string;
  org_id: string;
  product: MachineProduct;
  show_id: string | null;
  expires_at: number;
  max_uses: number;
  uses: number;
  note: string | null;
  revoked_at: number | null;
};

export type EnrolError = "invalid_grant" | "volt-off";

function bad(code: string): never {
  throw new HttpError(400, code);
}

function intIn(v: unknown, min: number, max: number): v is number {
  return typeof v === "number" && Number.isInteger(v) && v >= min && v <= max;
}

/**
 * R31 body: `{product, show_id?, expires_in_hours (1-2160), max_uses (1-1000), note?}`. 400
 * bad-product | bad-expires | bad-max-uses | bad-note. A `show_id` that is not a string is a show
 * that is not there (404 at creation, like another org's).
 */
export function parseEnrolmentTokenInput(body: Record<string, unknown>): EnrolmentTokenInput {
  if (typeof body.product !== "string" || !(MACHINE_PRODUCTS as readonly string[]).includes(body.product)) bad("bad-product");
  if (!intIn(body.expires_in_hours, 1, MAX_EXPIRES_IN_HOURS)) bad("bad-expires");
  if (!intIn(body.max_uses, 1, MAX_USES)) bad("bad-max-uses");
  let note: string | null = null;
  if (body.note !== undefined && body.note !== null) {
    note = cleanText(body.note, MAX_NOTE);
    if (note === null) bad("bad-note");
  }
  const show = body.show_id ?? null;
  if (show !== null && typeof show !== "string") throw new HttpError(404, "not-found");
  return { product: body.product as MachineProduct, show_id: show, expires_in_hours: body.expires_in_hours, max_uses: body.max_uses, note };
}

function view(r: TokenRow): EnrolmentTokenView {
  return { id: r.id, product: r.product, show_id: r.show_id, expires_at: isoTime(r.expires_at) as string, max_uses: r.max_uses, uses: r.uses, revoked_at: isoTime(r.revoked_at), note: r.note };
}

/**
 * R31. A new token in `org`: the show, when named, must be an unarchived show of the org (404
 * not-found otherwise, so another org's show id confirms nothing). No product access is needed
 * (products are a usage allow-list, not an admin right, as for R29); a platform admin acting for the
 * org is refused by the route (403 acting-not-allowed). Audited `enrolment-token.create` (detail the
 * product) as `actor` (orgActor), never with the token, its hash or the note.
 */
export async function createEnrolmentToken(db: D1Database, org: OrgCtx, actor: AuditActor, input: EnrolmentTokenInput, now: number): Promise<{ id: string; token: string }> {
  if (input.show_id !== null) {
    const show = await showInOrg(db, org.id, input.show_id);
    if (!show || show.archived === 1) throw new HttpError(404, "not-found");
  }
  const id = newId("et");
  const token = `cve_${randomToken(32)}`;
  await db.batch([
    db
      .prepare(
        `INSERT INTO enrolment_tokens (id, org_id, token_hash, product, show_id, expires_at, max_uses, uses, note, created_by, created_at)
         VALUES (?, ?, ?, ?, ?, ?, ?, 0, ?, ?, ?)`,
      )
      .bind(id, org.id, await sha256Hex(token), input.product, input.show_id, now + input.expires_in_hours * 3600_000, input.max_uses, input.note, actor.id ?? "", now),
    audit(db, { at: now, org_id: org.id, actor, action: "enrolment-token.create", target: id, detail: input.product }),
  ]);
  return { id, token };
}

/** R30: the org's tokens, newest first (max 1000), never the token or its hash. */
export async function listEnrolmentTokens(db: D1Database, org_id: string): Promise<EnrolmentTokenView[]> {
  const { results } = await db
    .prepare("SELECT id, org_id, product, show_id, expires_at, max_uses, uses, note, revoked_at FROM enrolment_tokens WHERE org_id = ? ORDER BY created_at DESC, id LIMIT ?")
    .bind(org_id, MAX_LISTED)
    .all<TokenRow>();
  return results.map(view);
}

/** R32: revokes the org's token `id` (idempotent); 404 for an id that is not the org's. Audited once. */
export async function revokeEnrolmentToken(db: D1Database, org_id: string, actor: AuditActor, id: string, now: number): Promise<void> {
  const row = TOKEN_ID_RE.test(id) ? await db.prepare("SELECT id FROM enrolment_tokens WHERE org_id = ? AND id = ?").bind(org_id, id).first("id") : null;
  if (!row) throw new HttpError(404, "not-found");
  await db.batch([
    db.prepare("UPDATE enrolment_tokens SET revoked_at = ? WHERE org_id = ? AND id = ? AND revoked_at IS NULL").bind(now, org_id, id),
    auditWhen(db, { at: now, org_id, actor, action: "enrolment-token.revoke", target: id }, "changes() = 1"),
  ]);
}

/** The token's org, its show and the token's state can each end the enrolment: all of them are re-checked in the counting UPDATE. */
const USABLE = `uses < max_uses AND revoked_at IS NULL AND expires_at > ?
  AND EXISTS (SELECT 1 FROM orgs WHERE orgs.id = enrolment_tokens.org_id AND orgs.status = 'active')
  AND (show_id IS NULL OR EXISTS (SELECT 1 FROM shows WHERE shows.org_id = enrolment_tokens.org_id AND shows.id = enrolment_tokens.show_id AND shows.archived = 0))`;

/**
 * R39. Enrols a machine with `token`, its key `jwk` / `jkt` bound by the request's DPoP proof.
 * invalid_grant for a token that is unknown, malformed, revoked, expired or used up, of a suspended
 * org, or whose show has been archived since (the machine is never attached to an archived show, and
 * never silently given every show instead). volt-off for a `volt-server` while the org's Volt is off.
 * Otherwise the MachineGrant: machine `active`, lease (`licensed` when a seat was free, else `trial`),
 * refresh credential and access token. Audited `machine.enrol` (detail the token id) and
 * `lease.take` / `lease.refused` with the machine as actor.
 */
export async function enrol(db: D1Database, keys: SigningKeys, token: string, input: MachineInfo, jwk: JsonWebKey, jkt: string, now: number): Promise<MachineGrant | { error: EnrolError }> {
  if (typeof token !== "string" || !TOKEN_RE.test(token)) return { error: "invalid_grant" };
  const t = await db
    .prepare(`SELECT id, org_id, product, show_id, expires_at, max_uses, uses, note, revoked_at FROM enrolment_tokens WHERE token_hash = ? AND ${USABLE}`)
    .bind(await sha256Hex(token), now)
    .first<TokenRow>();
  if (!t) return { error: "invalid_grant" };
  const org = await db.prepare("SELECT id, name FROM orgs WHERE id = ?").bind(t.org_id).first<{ id: string; name: string }>();
  if (!org) return { error: "invalid_grant" };

  const kind: MachineKind = input.kind_hint === "venue" ? "venue" : "cloud";
  const machine: MachineRow = {
    id: newId("m"),
    org_id: t.org_id,
    product: t.product,
    name: input.name,
    os: input.os,
    kind,
    jkt,
    public_jwk: JSON.stringify({ kty: jwk.kty, crv: jwk.crv, x: jwk.x, y: jwk.y }),
    show_id: t.show_id,
    signed_in_by: t.id,
    status: "pending",
    created_at: now,
    last_seen_at: null,
  };
  // 1. The seat, first (capped until the full lease below).
  const first = await takeSeat(db, { machine_id: machine.id, org_id: t.org_id, product: t.product, kind }, now, now + ENROL_SEAT_HOLD_MS);
  if (first === "volt-off") return { error: "volt-off" };

  // 2. The use, counted only while the token is still usable; the machine row only when it counted.
  const [counted] = await db.batch([
    db.prepare(`UPDATE enrolment_tokens SET uses = uses + 1 WHERE id = ? AND ${USABLE}`).bind(t.id, now),
    db
      .prepare(
        `INSERT INTO machines (id, org_id, product, name, os, kind, jkt, public_jwk, show_id, signed_in_by, status, created_at)
         SELECT ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, 'pending', ? WHERE changes() = 1`,
      )
      .bind(machine.id, machine.org_id, machine.product, machine.name, machine.os, kind, jkt, machine.public_jwk, machine.show_id, t.id, now),
  ]);
  if (counted.meta.changes !== 1) {
    // Used up, revoked, expired, org suspended or show archived by a racing request: give the seat back.
    await releaseLease(db, t.org_id, machine.id, now);
    return { error: "invalid_grant" };
  }

  // 3. The full lease for the machine's kind (renews the capped seat row, or a trial).
  const lease = await renewLease(db, keys, machine, now);
  if ("error" in lease) {
    // Volt switched off, or the org suspended, since step 1: undo the enrolment (seat, machine, use).
    await db.batch([
      db.prepare("UPDATE leases SET released_at = ? WHERE org_id = ? AND machine_id = ? AND released_at IS NULL").bind(now, t.org_id, machine.id),
      db.prepare("DELETE FROM machines WHERE org_id = ? AND id = ? AND status = 'pending'").bind(t.org_id, machine.id),
      db.prepare("UPDATE enrolment_tokens SET uses = uses - 1 WHERE id = ? AND uses > 0 AND changes() = 1").bind(t.id),
    ]);
    return { error: lease.error === "volt-off" ? "volt-off" : "invalid_grant" };
  }

  // 4. Machine active, refresh credential, audit: one batch, gated on the machine still pending in an active org.
  const active: MachineRow = { ...machine, status: "active", last_seen_at: now };
  const access_token = await machineAccessToken(keys, active, now);
  const refresh = await refreshInsert(db, active, null, now, () => ({ sql: "changes() = 1", binds: [] }));
  const actor = machineActor(machine);
  const seatAudit = seatAuditFor(first, lease.tier, t.product);
  const [activated] = await db.batch([
    db
      .prepare(
        `UPDATE machines SET status = 'active', last_seen_at = ? WHERE org_id = ? AND id = ? AND status = 'pending'
           AND EXISTS (SELECT 1 FROM orgs WHERE id = ? AND status = 'active')`,
      )
      .bind(now, t.org_id, machine.id, t.org_id),
    refresh.statement,
    auditWhen(db, { at: now, org_id: t.org_id, actor, action: "machine.enrol", target: machine.id, detail: t.id }, "changes() = 1"),
    ...(seatAudit ? [auditWhen(db, { at: now, org_id: t.org_id, actor, target: machine.id, ...seatAudit }, "changes() = 1")] : []),
  ]);
  if (activated.meta.changes !== 1) {
    // Revoked meanwhile (its org suspended: revokeOrgMachines set it `revoked`, freed its seat and
    // audited it). No credential was written.
    return { error: "invalid_grant" };
  }
  return {
    machine_id: machine.id,
    org: { id: org.id, name: org.name },
    show: await showOf(db, machine),
    kind,
    access_token,
    token_type: "DPoP",
    expires_in: 3600,
    refresh_token: refresh.token,
    lease: lease.lease,
  };
}

/**
 * The seat audit row the enrol batch writes, or null when renewLease already wrote one: `lease.take`
 * when the seat taken at step 1 is the one the full lease holds (renewLease keeps that holding's
 * take, so it does not audit it), `lease.refused` when there was no seat at either step. A trial
 * at step 1 that found a seat at step 3 was audited `lease.take` by renewLease; a seat at step 1
 * lost by step 3 (seats lowered meanwhile) was audited `lease.refused` by renewLease.
 */
function seatAuditFor(first: LeaseTier, final: LeaseTier, product: MachineProduct): { action: string; outcome: "ok" | "denied"; detail: string } | null {
  if (first === "licensed" && final === "licensed") return { action: "lease.take", outcome: "ok", detail: product };
  if (first === "trial" && final === "trial") return { action: "lease.refused", outcome: "denied", detail: "no-free-seats" };
  return null;
}
