// Leases (spec 8.1-8.4; docs/reference/platform-api.md C2, R41).
//
// STUBS until Task 8. Task 8 adds the `leases` table, the atomic seat count and the real bodies of
// these functions, behind exactly these signatures (the device sign-in in src/machines/ and
// revokeMachine already call them where the real ones belong):
//   - takeSeat always succeeds (no seat is counted yet);
//   - renewLease signs a lease for the machine's kind with the existing lease signer, without
//     counting seats and without writing anything;
//   - releaseLease and releaseOrgLeases release nothing (there is nothing to release yet).
// No `leases` table may be created before Task 8: src/platform/seats.ts refuses to run once one
// exists without the real `in_use` count.

import { newId } from "../lib/crypto";
import type { MachineRow } from "../machines/machines";
import { leaseTimes, signLease } from "../tokens/issue";
import type { SigningKeys } from "../tokens/keys";

export type SeatTake = { machine_id: string; org_id: string; product: string; kind: "venue" | "cloud" };
export type LeaseGrant = { lease: string; renew_after: number; expires: number };

/**
 * Takes a seat of the machine's product for it in its org: true when taken. `expiresAtCap` (epoch
 * ms) caps the seat for a machine that is not collected yet (a device code's expiry), so an
 * approval nobody collects frees its seat when the code dies. STUB: always true until Task 8.
 */
export async function takeSeat(_db: D1Database, _m: SeatTake, _now: number, _expiresAtCap?: number): Promise<boolean> {
  return true;
}

/**
 * Renews (or first issues) the machine's lease for its kind's full lifetime and signs it. Times in
 * the answer are NumericDate seconds. STUB: signs without counting seats or writing a row; Task 8
 * writes the row first (refusing with no-free-seats / seats-over-limit) and signs its values.
 */
export async function renewLease(_db: D1Database, keys: SigningKeys, machine: MachineRow, now: number): Promise<LeaseGrant | { error: "no-free-seats" | "seats-over-limit" }> {
  const t = leaseTimes(machine.kind, Math.floor(now / 1000));
  const lease = await signLease(keys, { lid: newId("l"), org: machine.org_id, machine: machine.id, product: machine.product, jkt: machine.jkt, kind: machine.kind, ...t });
  return { lease, renew_after: t.renew_after, expires: t.expires };
}

/** Frees the machine's seat now (sign-out, release, revocation). STUB: nothing to free until Task 8. */
export async function releaseLease(_db: D1Database, _machine_id: string, _now: number): Promise<void> {}

/**
 * Statements that free every seat of the org, batched with its suspension (revokeOrgMachines).
 * STUB: none until Task 8.
 */
export function releaseOrgLeases(_db: D1Database, _org_id: string, _now: number): D1PreparedStatement[] {
  return [];
}
