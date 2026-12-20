// Machines (spec 7.2): the row, its audit actor, its access token, and revocation.
//
// A machine belongs to one organisation and is always read with that org id: from the verified
// access token (the machine guard), from the refresh credential's own row, or from the caller's
// session. Revoking a machine (sign-out, release, refresh reuse, org suspension) sets its status,
// revokes every refresh credential it holds, lists it on the revocation list for one access-token
// lifetime (contract C5) and frees its seat (src/leases/leases.ts), all audited.

import { auditWhen, type AuditActor } from "../lib/audit";
import { HttpError, isoTime } from "../lib/http";
import { releaseLeaseStatements, releaseOrgLeases } from "../leases/leases";
import { showInOrg } from "../shows/shows";
import { ACCESS_TTL_S, issueMachineAccessToken } from "../tokens/issue";
import type { SigningKeys } from "../tokens/keys";
import { ACCESS_SKEW_S } from "../verify";

export type MachineProduct = "pro" | "edge" | "volt-server";
export type MachineKind = "venue" | "cloud";
export type MachineStatus = "pending" | "active" | "signed_out" | "released" | "revoked" | "abandoned";

export type MachineRow = {
  id: string;
  org_id: string;
  product: MachineProduct;
  name: string;
  os: string;
  kind: MachineKind;
  jkt: string;
  public_jwk: string;
  show_id: string | null;
  signed_in_by: string;
  status: MachineStatus;
  created_at: number;
  last_seen_at: number | null;
};

export type ShowRef = { id: string; name: string; slug: string };

/**
 * How long a revoked machine stays on the revocation list (C5): one access-token lifetime, plus the
 * verifier's 60 s skew on `exp` (a token issued just before the revocation verifies that long), plus
 * one 60 s consumer poll interval. 3720 s.
 */
export const REVOCATION_WINDOW_MS = (ACCESS_TTL_S + ACCESS_SKEW_S + 60) * 1000;

export const MAX_MACHINE_NAME = 80;
const CONTROL = /[\u0000-\u001f\u007f-\u009f\u2028\u2029]/;
const MACHINE_ID_RE = /^m_[A-Za-z0-9_-]{16}$/;
/** R27 lists at most this many machines (newest first). */
const MAX_LISTED = 1000;

/** Trimmed text of 1-`max` characters without control characters, or null. */
export function cleanText(v: unknown, max: number): string | null {
  if (typeof v !== "string") return null;
  const t = v.trim();
  return t.length >= 1 && t.length <= max && !CONTROL.test(t) ? t : null;
}

/** Statuses a machine can be revoked from. */
const LIVE = "('pending', 'active')";

/** A machine as the audit actor of what it does itself (sign-in, refresh reuse). */
export function machineActor(m: Pick<MachineRow, "id" | "name">): AuditActor {
  return { kind: "machine", id: m.id, label: m.name };
}

/** The machine `id` in `org_id`, or null. */
export async function machineInOrg(db: D1Database, org_id: string, id: string): Promise<MachineRow | null> {
  return db.prepare("SELECT * FROM machines WHERE org_id = ? AND id = ?").bind(org_id, id).first<MachineRow>();
}

/** The `shows` claim (C1): the machine's show, else every show. */
export function showsClaim(m: Pick<MachineRow, "show_id">): string[] | "*" {
  return m.show_id ? [m.show_id] : "*";
}

/** The machine's show as `{id, name, slug}`, or null (always read inside the machine's org). */
export async function showOf(db: D1Database, m: Pick<MachineRow, "org_id" | "show_id">): Promise<ShowRef | null> {
  if (!m.show_id) return null;
  return db.prepare("SELECT id, name, slug FROM shows WHERE org_id = ? AND id = ?").bind(m.org_id, m.show_id).first<ShowRef>();
}

/** A fresh access token for the machine (C1), its shows following the machine's current show. */
export async function machineAccessToken(keys: SigningKeys, m: MachineRow, now: number): Promise<string> {
  const { token } = await issueMachineAccessToken(keys, { machine_id: m.id, org_id: m.org_id, product: m.product, shows: showsClaim(m), jkt: m.jkt }, Math.floor(now / 1000));
  return token;
}

/**
 * Ends one machine of `org_id`: status `signed_out`, `released` or `revoked`, its refresh
 * credentials revoked, a `machine` revocation entry for REVOCATION_WINDOW_MS, the seat freed, in one batch.
 * Audited `action` (`machine.revoke` by default, with the new status as detail) only when the status
 * changed, and `lease.release` only when a live seat was freed. The credentials are revoked and the
 * seat freed even when the machine had already ended. True when the status changed.
 */
export async function revokeMachine(
  db: D1Database,
  org_id: string,
  machine_id: string,
  status: "signed_out" | "released" | "revoked",
  actor: AuditActor,
  now: number,
  action: "machine.revoke" | "machine.refresh-reuse" = "machine.revoke",
): Promise<boolean> {
  const [changed] = await db.batch([
    db.prepare(`UPDATE machines SET status = ? WHERE org_id = ? AND id = ? AND status IN ${LIVE}`).bind(status, org_id, machine_id),
    auditWhen(db, { at: now, org_id, actor, action, target: machine_id, detail: action === "machine.revoke" ? status : null }, "changes() = 1"),
    db
      .prepare(
        `INSERT INTO revocations (kind, value, org_id, revoked_at, expires_at)
         SELECT 'machine', ?, ?, ?, ? WHERE EXISTS (SELECT 1 FROM machines WHERE org_id = ? AND id = ? AND status = ?)
         ON CONFLICT (kind, value) DO NOTHING`,
      )
      .bind(machine_id, org_id, now, now + REVOCATION_WINDOW_MS, org_id, machine_id, status),
    db.prepare("UPDATE refresh_credentials SET revoked_at = ? WHERE org_id = ? AND machine_id = ? AND revoked_at IS NULL").bind(now, org_id, machine_id),
    ...releaseLeaseStatements(db, org_id, machine_id, actor, now),
  ]);
  return changed.meta.changes === 1;
}

/**
 * Statements that revoke every live machine of the org, batched with its suspension (R47): one
 * `machine.revoke` audit row per machine (detail `org-suspended`), revocation entries, every refresh
 * credential of the org revoked, the machines `revoked`, and their seats freed (one `lease.release`
 * audit row per live lease, detail `org-suspended`).
 * Reactivating the org does not bring them back: each machine signs in again.
 */
export function revokeOrgMachines(db: D1Database, org_id: string, actor: AuditActor, now: number): D1PreparedStatement[] {
  return [
    db
      .prepare(
        `INSERT INTO audit (at, org_id, actor_kind, actor_id, actor_label, action, target, outcome, detail)
         SELECT ?, org_id, ?, ?, ?, 'machine.revoke', id, 'ok', 'org-suspended' FROM machines WHERE org_id = ? AND status IN ${LIVE} ORDER BY created_at, id`,
      )
      .bind(now, actor.kind, actor.id, actor.label, org_id),
    db
      .prepare(
        `INSERT INTO revocations (kind, value, org_id, revoked_at, expires_at)
         SELECT 'machine', id, org_id, ?, ? FROM machines WHERE org_id = ? AND status IN ${LIVE}
         ON CONFLICT (kind, value) DO NOTHING`,
      )
      .bind(now, now + REVOCATION_WINDOW_MS, org_id),
    db.prepare("UPDATE refresh_credentials SET revoked_at = ? WHERE org_id = ? AND revoked_at IS NULL").bind(now, org_id),
    db.prepare(`UPDATE machines SET status = 'revoked' WHERE org_id = ? AND status IN ${LIVE}`).bind(org_id),
    ...releaseOrgLeases(db, org_id, actor, now),
  ];
}

/** A machine as R27 and R28 show it: the live licensed lease (if any) as `{expires, renew_after}`. */
export type MachineView = {
  id: string;
  name: string;
  product: MachineProduct;
  os: string;
  kind: MachineKind;
  status: MachineStatus;
  show_id: string | null;
  signed_in_by: string;
  last_seen_at: string | null;
  lease: { expires: string; renew_after: string } | null;
};

type ViewRow = MachineRow & { lease_expires: number | null; lease_renew_after: number | null };

const VIEW_SELECT = `SELECT m.*, l.expires_at AS lease_expires, l.renew_after AS lease_renew_after FROM machines m
  LEFT JOIN leases l ON l.org_id = m.org_id AND l.machine_id = m.id AND l.released_at IS NULL AND l.expires_at > ?`;

function view(r: ViewRow): MachineView {
  return {
    id: r.id,
    name: r.name,
    product: r.product,
    os: r.os,
    kind: r.kind,
    status: r.status,
    show_id: r.show_id,
    signed_in_by: r.signed_in_by,
    last_seen_at: isoTime(r.last_seen_at),
    lease: r.lease_expires === null || r.lease_renew_after === null ? null : { expires: isoTime(r.lease_expires) as string, renew_after: isoTime(r.lease_renew_after) as string },
  };
}

/** R27: the org's machines, newest first (max 1000). A trial machine holds no seat, so its lease is null. */
export async function listMachines(db: D1Database, org_id: string, now: number): Promise<MachineView[]> {
  const { results } = await db.prepare(`${VIEW_SELECT} WHERE m.org_id = ? ORDER BY m.created_at DESC, m.id LIMIT ?`).bind(now, org_id, MAX_LISTED).all<ViewRow>();
  return results.map(view);
}

/** The machine `id` of `org_id` in the R27 shape; 404 not-found for an id that is not the org's. */
export async function machineView(db: D1Database, org_id: string, id: string, now: number): Promise<MachineView> {
  const r = MACHINE_ID_RE.test(id) ? await db.prepare(`${VIEW_SELECT} WHERE m.org_id = ? AND m.id = ?`).bind(now, org_id, id).first<ViewRow>() : null;
  if (!r) throw new HttpError(404, "not-found");
  return view(r);
}

export type MachinePatch = { name?: string; kind?: MachineKind; show_id?: string | null };

/** R28 body: any of `{name (1-80), kind ("venue"|"cloud"), show_id (id or null)}`, at least one. */
export function parseMachinePatch(body: Record<string, unknown>): MachinePatch {
  const patch: MachinePatch = {};
  if ("name" in body) {
    const name = cleanText(body.name, MAX_MACHINE_NAME);
    if (!name) throw new HttpError(400, "bad-name");
    patch.name = name;
  }
  if ("kind" in body) {
    if (body.kind !== "venue" && body.kind !== "cloud") throw new HttpError(400, "bad-kind");
    patch.kind = body.kind;
  }
  if ("show_id" in body) {
    if (body.show_id !== null && typeof body.show_id !== "string") throw new HttpError(404, "not-found");
    patch.show_id = body.show_id;
  }
  if (Object.keys(patch).length === 0) throw new HttpError(400, "nothing-to-change");
  return patch;
}

/**
 * R28: changes the machine's name, kind or show. The kind applies at its next lease renewal and the
 * show at its next access token; nothing already issued changes. The show must be an unarchived
 * show of the org (404 not-found otherwise, like another org's show). Audited `machine.update` with
 * the changed fields as detail.
 */
export async function updateMachine(db: D1Database, org_id: string, actor: AuditActor, id: string, patch: MachinePatch, now: number): Promise<MachineView> {
  await machineView(db, org_id, id, now);
  if (patch.show_id) {
    const show = await showInOrg(db, org_id, patch.show_id);
    if (!show || show.archived === 1) throw new HttpError(404, "not-found");
  }
  const fields = (["name", "kind", "show_id"] as const).filter((f) => f in patch);
  await db.batch([
    db.prepare(`UPDATE machines SET ${fields.map((f) => `${f} = ?`).join(", ")} WHERE org_id = ? AND id = ?`).bind(...fields.map((f) => patch[f] ?? null), org_id, id),
    auditWhen(db, { at: now, org_id, actor, action: "machine.update", target: id, detail: fields.join(",") }, "changes() = 1"),
  ]);
  return machineView(db, org_id, id, now);
}
