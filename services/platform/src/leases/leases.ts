// Leases and seats (spec 8.1-8.6; docs/reference/platform-api.md C2, R41).
//
// A `licensed` lease holds one seat of its product in its org and is a row in `leases` (one row per
// machine). A `trial` lease (spec 8.6: no free seat) is signed without a row and holds no seat.
// Seats in use = live rows (released_at IS NULL AND expires_at > now), so an expired lease frees its
// seat without any call.
//
// Every take or renewal of a `pro` or `edge` seat is ONE conditional upsert: it writes this
// machine's row only while the OTHER live rows of (org, product) are fewer than the org's seats
// (grantedSql). Two machines racing for the last seat cannot both get it: exactly one licensed,
// the other trial. When the statement refuses, nothing is written: a live licensed row is never
// shortened, so when seats fall below use nobody renews licensed until enough leases are released
// or expire, and nobody is kicked (spec 8.4). `volt-server` takes no seat: its row needs only the
// org's Volt switch on, and it has no trial (refused = 409 volt-off).
//
// Audit: `lease.take` when a machine starts holding a seat, `lease.release` when one is freed,
// `lease.refused` when a refusal changes the outcome (a first take at approval, or a licensed
// machine falling to trial, once). Plain renewals, licensed or trial, are not audited: hourly cloud
// renewals would flood the log. The lease JWS is signed after the row is written, with its values.

import { auditWhen, type AuditActor } from "../lib/audit";
import { newId } from "../lib/crypto";
import type { MachineRow } from "../machines/machines";
import { grantedSql, productForMachine } from "../platform/seats";
import { leaseTimes, signLease } from "../tokens/issue";
import type { SigningKeys } from "../tokens/keys";
import type { LeaseClaims } from "../verify";

export type LeaseTier = LeaseClaims["tier"];
export type SeatTake = { machine_id: string; org_id: string; product: MachineRow["product"]; kind: MachineRow["kind"] };
/** Why a machine got a trial lease: no seat was free, or it held one but seats fell below use. */
export type TrialReason = "no-free-seats" | "seats-over-limit";
/** A signed lease; times are NumericDate seconds. `reason` is set on a trial lease. */
export type LeaseGrant = { lease: string; renew_after: number; expires: number; tier: LeaseTier; reason?: TrialReason };
export type LeaseRefusal = "volt-off" | "machine-revoked";

const LIVE_MACHINE = "('pending', 'active')";

/**
 * The seat upsert. Placeholders: ?1 machine, ?2 lid, ?3 org, ?4 product, ?5 kind, ?6 issued_at,
 * ?7 renew_after, ?8 expires_at, ?9 now. `machineLive` also requires the machine row to be live in
 * the org (renewals; at approval the row does not exist yet). The ON CONFLICT update only ever
 * touches this machine's own row in the same org and product.
 */
function seatUpsert(db: D1Database, product: MachineRow["product"], machineLive: boolean, capped = false): D1PreparedStatement {
  const seat = productForMachine[product];
  const p = { org: "?3", now: "?9" };
  const room =
    seat === "volt"
      ? `${grantedSql("volt", p)} > 0`
      : `(SELECT COUNT(*) FROM leases WHERE org_id = ?3 AND product = ?4 AND released_at IS NULL AND expires_at > ?9 AND machine_id <> ?1) < ${grantedSql(seat, p)}`;
  const live = machineLive ? ` AND EXISTS (SELECT 1 FROM machines WHERE org_id = ?3 AND id = ?1 AND status IN ${LIVE_MACHINE})` : "";
  // take_lid: a renewal of a live row keeps the lid that started the holding; anything else is a new take.
  // A capped take (approval, capped at the device code's expiry) never touches a live row: the machine
  // may have been collected meanwhile, and its full lease must not be cut back to the code's expiry.
  const keepLive = capped ? " AND NOT (leases.released_at IS NULL AND leases.expires_at > ?9)" : "";
  return db.prepare(
    `INSERT INTO leases (machine_id, lid, org_id, product, kind, issued_at, renew_after, expires_at, released_at, refused_at, take_lid)
     SELECT ?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, NULL, NULL, ?2
     WHERE ${room}${live}
     ON CONFLICT (machine_id) DO UPDATE SET lid = excluded.lid, kind = excluded.kind, issued_at = excluded.issued_at,
       renew_after = excluded.renew_after, expires_at = excluded.expires_at, released_at = NULL, refused_at = NULL,
       take_lid = CASE WHEN leases.released_at IS NULL AND leases.expires_at > ?9 THEN leases.take_lid ELSE excluded.take_lid END
     WHERE leases.org_id = excluded.org_id AND leases.product = excluded.product${keepLive}`,
  );
}

/**
 * `lease.take` for the upsert just batched before it: written only when that upsert wrote (changes() = 1)
 * AND it started a new holding (take_lid is its lid). Decided in SQL, inside the batch, so two racing
 * renewals that both start from a trial audit one take, never two.
 */
function takeAudit(db: D1Database, m: Pick<SeatTake, "machine_id" | "org_id" | "product">, lid: string, actor: AuditActor, now: number): D1PreparedStatement {
  return auditWhen(
    db,
    { at: now, org_id: m.org_id, actor, action: "lease.take", target: m.machine_id, detail: m.product },
    "changes() = 1 AND EXISTS (SELECT 1 FROM leases WHERE org_id = ? AND machine_id = ? AND take_lid = ?)",
    [m.org_id, m.machine_id, lid],
  );
}

/**
 * Takes a seat of the machine's product for it in its org at approval, before the machine row
 * exists: `licensed` when taken (a row written), `trial` when no seat is free (nothing written),
 * `volt-off` for a `volt-server` while the org's Volt is off. `expiresAtCap` (epoch ms) caps the
 * row for a machine that is not collected yet (its device code's expiry), so an approval nobody
 * collects frees its seat when the code dies. A capped take never changes a live row (a machine that
 * already holds its seat, possibly collected with its full lease since): it answers `licensed` and
 * writes nothing. Not audited unless `actor` is given (`lease.take`, only
 * when this call started the holding): a fresh approval audits it in its own batch instead.
 */
export async function takeSeat(db: D1Database, m: SeatTake, now: number, expiresAtCap?: number, actor?: AuditActor): Promise<LeaseTier | "volt-off"> {
  const t = leaseTimes(m.kind, Math.floor(now / 1000));
  let expires = t.expires * 1000;
  let renew = t.renew_after * 1000;
  if (expiresAtCap !== undefined) {
    expires = Math.min(expires, expiresAtCap);
    renew = Math.min(renew, expires);
  }
  const lid = newId("l");
  const upsert = seatUpsert(db, m.product, false, expiresAtCap !== undefined).bind(m.machine_id, lid, m.org_id, m.product, m.kind, t.issued * 1000, renew, expires, now);
  const [r] = await db.batch(actor ? [upsert, takeAudit(db, m, lid, actor, now)] : [upsert]);
  if (r.meta.changes === 1) return "licensed";
  if (expiresAtCap !== undefined && (await holdsSeat(db, m.org_id, m.machine_id, now))) return "licensed";
  return m.product === "volt-server" ? "volt-off" : "trial";
}

/** Whether the machine holds a live licensed lease now. */
export async function holdsSeat(db: D1Database, org_id: string, machine_id: string, now: number): Promise<boolean> {
  const row = await db.prepare("SELECT 1 AS x FROM leases WHERE org_id = ? AND machine_id = ? AND released_at IS NULL AND expires_at > ?").bind(org_id, machine_id, now).first("x");
  return row !== null;
}

/** The machine's live licensed lease as `{expires, renew_after}` (epoch ms), or null (R27, R43). */
export async function liveLease(db: D1Database, org_id: string, machine_id: string, now: number): Promise<{ expires_at: number; renew_after: number } | null> {
  return db
    .prepare("SELECT expires_at, renew_after FROM leases WHERE org_id = ? AND machine_id = ? AND released_at IS NULL AND expires_at > ?")
    .bind(org_id, machine_id, now)
    .first<{ expires_at: number; renew_after: number }>();
}

/**
 * Renews (or first issues, at the token poll) the machine's lease for its kind's full lifetime,
 * the kind read from the machine row the caller passes (an admin change applies here). `pro` /
 * `edge`: licensed when the seat statement writes the row, else a trial lease with no row change.
 * `volt-server`: licensed while Volt is on, else `volt-off`. A machine that is no longer live is
 * `machine-revoked` and nothing is written.
 */
export async function renewLease(db: D1Database, keys: SigningKeys, machine: MachineRow, now: number): Promise<LeaseGrant | { error: LeaseRefusal }> {
  const t = leaseTimes(machine.kind, Math.floor(now / 1000));
  const lid = newId("l");
  const actor: AuditActor = { kind: "machine", id: machine.id, label: machine.name };
  const prior = await db
    .prepare("SELECT expires_at, released_at, refused_at FROM leases WHERE org_id = ? AND machine_id = ?")
    .bind(machine.org_id, machine.id)
    .first<{ expires_at: number; released_at: number | null; refused_at: number | null }>();
  const holding = prior !== null && prior.released_at === null && prior.expires_at > now;
  const upsert = seatUpsert(db, machine.product, true).bind(machine.id, lid, machine.org_id, machine.product, machine.kind, t.issued * 1000, t.renew_after * 1000, t.expires * 1000, now);
  // A machine that starts holding a seat here (a trial that found one, or an expired lease renewed) is a take.
  const [written] = await db.batch([upsert, takeAudit(db, { machine_id: machine.id, org_id: machine.org_id, product: machine.product }, lid, actor, now)]);
  const sign = (tier: LeaseTier) => signLease(keys, { lid, org: machine.org_id, machine: machine.id, product: machine.product, jkt: machine.jkt, kind: machine.kind, tier, ...t });
  if (written.meta.changes === 1) return { lease: await sign("licensed"), renew_after: t.renew_after, expires: t.expires, tier: "licensed" };

  const status = await db.prepare("SELECT status FROM machines WHERE org_id = ? AND id = ?").bind(machine.org_id, machine.id).first<string>("status");
  if (status !== "pending" && status !== "active") return { error: "machine-revoked" };
  if (machine.product === "volt-server") return { error: "volt-off" };
  const reason: TrialReason = holding ? "seats-over-limit" : "no-free-seats";
  // A licensed machine falling to trial is audited once; its row is marked, never shortened.
  if (prior !== null && prior.released_at === null && prior.refused_at === null) {
    await db.batch([
      db.prepare("UPDATE leases SET refused_at = ? WHERE org_id = ? AND machine_id = ? AND released_at IS NULL AND refused_at IS NULL").bind(now, machine.org_id, machine.id),
      auditWhen(db, { at: now, org_id: machine.org_id, actor, action: "lease.refused", target: machine.id, outcome: "denied", detail: reason }, "changes() = 1"),
    ]);
  }
  return { lease: await sign("trial"), renew_after: t.renew_after, expires: t.expires, tier: "trial", reason };
}

/**
 * Statements that free the machine's seat now (sign-out, release, revocation), batched with the
 * revocation: the live row released, and `lease.release` (detail: the product) audited as `actor`
 * only when a live seat was freed.
 */
export function releaseLeaseStatements(db: D1Database, org_id: string, machine_id: string, actor: AuditActor, now: number): D1PreparedStatement[] {
  return [
    db.prepare("UPDATE leases SET released_at = ? WHERE org_id = ? AND machine_id = ? AND released_at IS NULL AND expires_at > ?").bind(now, org_id, machine_id, now),
    db
      .prepare(
        `INSERT INTO audit (at, org_id, actor_kind, actor_id, actor_label, action, target, outcome, detail)
         SELECT ?, org_id, ?, ?, ?, 'lease.release', machine_id, 'ok', product FROM leases WHERE org_id = ? AND machine_id = ? AND changes() = 1`,
      )
      .bind(now, actor.kind, actor.id, actor.label, org_id, machine_id),
  ];
}

/**
 * Frees a seat nobody will use, unaudited: an approval that lost its race (no machine was created)
 * or a token poll that lost to the code's expiry (src/machines/device.ts).
 */
export async function releaseLease(db: D1Database, org_id: string, machine_id: string, now: number): Promise<void> {
  await db.prepare("UPDATE leases SET released_at = ? WHERE org_id = ? AND machine_id = ? AND released_at IS NULL").bind(now, org_id, machine_id).run();
}

/**
 * Statements that free every seat of the org, batched with its suspension (revokeOrgMachines):
 * one `lease.release` audit row per live lease (detail `org-suspended`), then the rows released.
 */
export function releaseOrgLeases(db: D1Database, org_id: string, actor: AuditActor, now: number): D1PreparedStatement[] {
  return [
    db
      .prepare(
        `INSERT INTO audit (at, org_id, actor_kind, actor_id, actor_label, action, target, outcome, detail)
         SELECT ?, org_id, ?, ?, ?, 'lease.release', machine_id, 'ok', 'org-suspended' FROM leases
         WHERE org_id = ? AND released_at IS NULL AND expires_at > ? ORDER BY issued_at, machine_id`,
      )
      .bind(now, actor.kind, actor.id, actor.label, org_id, now),
    db.prepare("UPDATE leases SET released_at = ? WHERE org_id = ? AND released_at IS NULL").bind(now, org_id),
  ];
}
