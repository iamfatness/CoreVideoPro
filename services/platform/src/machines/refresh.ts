// Refresh credentials (spec 7.2; docs/reference/platform-api.md R40, MachineGrant).
//
// `cvr_` + 256 random bits, stored only as SHA-256 hex, bound to the machine key (the presenting
// DPoP key must be the machine's), rotated on every use, dead after 90 days unused. Each sign-in
// starts a family; each use marks the credential used and names its successor.
//
// Presenting a credential that was already used:
// - within 120 s of its use, while its successor is still unused, and only ONCE per credential
//   (`retries = 0`): a retry (the machine lost the answer on a venue network, Review Focus 3). That
//   successor is cancelled (revoked, `superseded = 1`) and a new one issued, so the family never has
//   two live credentials.
// - anything else: reuse. The family is revoked, the machine is `revoked` (with a revocation entry
//   for one hour) and the event is audited `machine.refresh-reuse`. A second presentation inside the
//   window is reuse, and so is presenting a successor that a retry cancelled: a correct client never
//   sends either, so whoever does holds a copy.
//
// Every rotation is a compare-and-swap on the presented row (`used_at IS NULL`, or `successor_id =
// <the successor read>`) with the new row inserted only when that swap named it, all in one batch,
// so racing presentations of one credential can never leave two live successors.

import { randomToken, sha256Hex } from "../lib/crypto";
import { machineActor, revokeMachine, type MachineRow } from "./machines";

export const REFRESH_IDLE_TTL_MS = 90 * 24 * 3600_000;
export const REUSE_GRACE_MS = 120_000;

const TOKEN_RE = /^cvr_[A-Za-z0-9_-]{43}$/;
/** Racing presentations retry the compare-and-swap at most this many times. */
const MAX_ATTEMPTS = 4;

export type RotateError = "invalid_grant" | "invalid_dpop_proof" | "machine-revoked" | "org-suspended";

type Credential = {
  id: string;
  machine_id: string;
  org_id: string;
  family_id: string;
  used_at: number | null;
  successor_id: string | null;
  expires_at: number;
  revoked_at: number | null;
  retries: number;
  superseded: number;
  s_used_at: number | null;
  s_revoked_at: number | null;
  org_status: string;
};

/**
 * A new credential for `m` in `family_id` (a new family when null): its id, its token, and the
 * INSERT, which runs only when `gate(id)` (SQL with its binds) holds when it executes.
 */
export async function refreshInsert(
  db: D1Database,
  m: Pick<MachineRow, "id" | "org_id">,
  family_id: string | null,
  now: number,
  gate: (id: string) => { sql: string; binds: unknown[] } = () => ({ sql: "1", binds: [] }),
): Promise<{ id: string; token: string; statement: D1PreparedStatement }> {
  const id = `rc_${randomToken(12)}`;
  const token = `cvr_${randomToken(32)}`;
  const g = gate(id);
  const statement = db
    .prepare(
      `INSERT INTO refresh_credentials (id, machine_id, org_id, family_id, token_hash, created_at, expires_at)
       SELECT ?, ?, ?, ?, ?, ?, ? WHERE ${g.sql}`,
    )
    .bind(id, m.id, m.org_id, family_id ?? id, await sha256Hex(token), now, now + REFRESH_IDLE_TTL_MS, ...g.binds);
  return { id, token, statement };
}

/** Issues a credential for `machine` (a new family when `family_id` is null). */
export async function issueRefresh(db: D1Database, machine: Pick<MachineRow, "id" | "org_id">, family_id: string | null, now: number): Promise<string> {
  const r = await refreshInsert(db, machine, family_id, now);
  await r.statement.run();
  return r.token;
}

/**
 * Rotates `token`, presented with a DPoP proof by key `jkt`, at `now`. Refusals, in order: unknown
 * token, or its machine gone: invalid_grant; a key other than the machine's: invalid_dpop_proof
 * (nothing spent); past its 90 days, or revoked: invalid_grant (a successor cancelled by a retry:
 * reuse); used and not the one allowed retry: reuse (above),
 * invalid_grant; machine not active: machine-revoked; org suspended: org-suspended.
 */
export async function rotate(db: D1Database, token: string, jkt: string, now: number): Promise<{ machine: MachineRow; refresh: string } | { error: RotateError }> {
  if (typeof token !== "string" || !TOKEN_RE.test(token)) return { error: "invalid_grant" };
  const hash = await sha256Hex(token);
  for (let attempt = 0; attempt < MAX_ATTEMPTS; attempt++) {
    const c = await db
      .prepare(
        `SELECT rc.id, rc.machine_id, rc.org_id, rc.family_id, rc.used_at, rc.successor_id, rc.expires_at, rc.revoked_at, rc.retries, rc.superseded,
           s.used_at AS s_used_at, s.revoked_at AS s_revoked_at, o.status AS org_status
         FROM refresh_credentials rc
         JOIN orgs o ON o.id = rc.org_id
         LEFT JOIN refresh_credentials s ON s.id = rc.successor_id AND s.org_id = rc.org_id
         WHERE rc.token_hash = ?`,
      )
      .bind(hash)
      .first<Credential>();
    if (!c) return { error: "invalid_grant" };
    const machine = await db.prepare("SELECT * FROM machines WHERE org_id = ? AND id = ?").bind(c.org_id, c.machine_id).first<MachineRow>();
    if (!machine) return { error: "invalid_grant" };
    if (machine.jkt !== jkt) return { error: "invalid_dpop_proof" };
    const reuse = async (): Promise<{ error: "invalid_grant" }> => {
      await revokeMachine(db, c.org_id, c.machine_id, "revoked", machineActor(machine), now, "machine.refresh-reuse");
      await db.prepare("UPDATE refresh_credentials SET revoked_at = ? WHERE org_id = ? AND family_id = ? AND revoked_at IS NULL").bind(now, c.org_id, c.family_id).run();
      return { error: "invalid_grant" };
    };
    if (c.expires_at <= now) return { error: "invalid_grant" };
    if (c.revoked_at !== null) return c.superseded === 1 ? reuse() : { error: "invalid_grant" };

    const retry = c.used_at !== null;
    if (retry) {
      const graceful =
        c.retries === 0 && c.successor_id !== null && c.s_used_at === null && c.s_revoked_at === null && now - (c.used_at as number) <= REUSE_GRACE_MS;
      if (!graceful) return reuse();
    }
    if (machine.status !== "active") return { error: "machine-revoked" };
    if (c.org_status !== "active") return { error: "org-suspended" };

    // The new row is written only when the swap below named it as the presented row's successor.
    const next = await refreshInsert(db, machine, c.family_id, now, (id) => ({ sql: "EXISTS (SELECT 1 FROM refresh_credentials WHERE id = ? AND successor_id = ?)", binds: [c.id, id] }));
    const swap = retry
      ? db
          .prepare(
            `UPDATE refresh_credentials SET successor_id = ?, retries = retries + 1 WHERE id = ? AND successor_id = ? AND retries = 0 AND used_at IS NOT NULL AND revoked_at IS NULL
               AND EXISTS (SELECT 1 FROM refresh_credentials WHERE id = ? AND used_at IS NULL AND revoked_at IS NULL)`,
          )
          .bind(next.id, c.id, c.successor_id, c.successor_id)
      : db.prepare("UPDATE refresh_credentials SET used_at = ?, successor_id = ? WHERE id = ? AND used_at IS NULL AND revoked_at IS NULL").bind(now, next.id, c.id);
    const statements = [swap];
    // A retry revokes the successor whose answer was lost (only when the swap above happened).
    if (retry) statements.push(db.prepare("UPDATE refresh_credentials SET revoked_at = ?, superseded = 1 WHERE id = ? AND revoked_at IS NULL AND changes() = 1").bind(now, c.successor_id));
    statements.push(next.statement);
    const [swapped] = await db.batch(statements);
    if (swapped.meta.changes === 1) return { machine, refresh: next.token };
    // Another presentation of this credential got there first: read it again.
  }
  return { error: "invalid_grant" };
}
