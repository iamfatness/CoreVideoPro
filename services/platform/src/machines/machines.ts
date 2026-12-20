// Machines (spec 7.2): the row, its audit actor, its access token, and revocation.
//
// A machine belongs to one organisation and is always read with that org id: from the verified
// access token (the machine guard), from the refresh credential's own row, or from the caller's
// session. Revoking a machine (sign-out, release, refresh reuse, org suspension) sets its status,
// revokes every refresh credential it holds, lists it on the revocation list for one access-token
// lifetime (contract C5) and frees its seat (Task 8 hook, src/leases/leases.ts), all audited.

import { auditWhen, type AuditActor } from "../lib/audit";
import { releaseLease, releaseOrgLeases } from "../leases/leases";
import { issueMachineAccessToken } from "../tokens/issue";
import type { SigningKeys } from "../tokens/keys";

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

/** How long a revoked machine stays on the revocation list: one access-token lifetime (C5). */
export const REVOCATION_WINDOW_MS = 3600_000;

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
 * credentials revoked, a `machine` revocation entry for one hour, the seat freed. Audited `action`
 * (`machine.revoke` by default, with the new status as detail) only when the status changed. The
 * credentials are revoked even when the machine had already ended. True when the status changed.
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
  ]);
  await releaseLease(db, machine_id, now);
  return changed.meta.changes === 1;
}

/**
 * Statements that revoke every live machine of the org, batched with its suspension (R47): one
 * `machine.revoke` audit row per machine (detail `org-suspended`), revocation entries, every refresh
 * credential of the org revoked, the machines `revoked`, and their seats freed (Task 8 hook).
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
    ...releaseOrgLeases(db, org_id, now),
  ];
}
