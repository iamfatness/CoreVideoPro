// Housekeeping, run by the cron trigger (`scheduled` in src/index.ts, every 15 minutes) in one batch.
//
// Deletes: sessions past their absolute expiry or idle limit; login states, DPoP jtis and revocation
// entries past `expires_at`; device codes of any status an hour after they expire (R37 is reachable
// without an account, so dead codes do not linger); and a refresh family's rows once the WHOLE family
// has been dead (every row revoked or expired) for 30 days. A live machine's spent and cancelled
// credentials therefore stay, so presenting one is still caught as reuse (src/machines/refresh.ts).
//
// Marks `pending` machines `abandoned`: a device sign-in approved but never collected once its device
// code has expired or is gone (a machine whose code is still live is never touched), and an
// enrolment left pending by a request that died mid-way (src/machines/enrolment.ts) an hour after it
// started. In the same batch it frees any live seat an abandoned machine still holds: a request can
// die after writing the machine's full lease (6 h, or 14 days for a venue) and before making it
// active, so a capped seat cannot be relied on. The release is not audited (the sweep never writes
// audit rows); R12 and R34 stop counting the seat at once.
//
// Never touches `audit`, `grants` or `enrolment_tokens`, and never a lease of a machine that is not
// abandoned (an expired lease frees its seat without any row change).

import { SESSION_IDLE_MS } from "./auth/session";

/** Device codes are deleted this long after they expire, whatever their status. */
export const DEVICE_CODE_SWEEP_AFTER_MS = 3600_000;
/** A refresh family is deleted this long after its last row died (revoked or expired). */
export const REFRESH_SWEEP_AFTER_MS = 30 * 24 * 3600_000;
/** An enrolment machine still `pending` this long after it was written is abandoned. */
export const ENROL_PENDING_ABANDON_MS = 3600_000;

export async function sweep(db: D1Database, now: number): Promise<void> {
  await db.batch([
    db.prepare("DELETE FROM dpop_jtis WHERE expires_at < ?").bind(now),
    db.prepare("DELETE FROM sessions WHERE expires_at <= ? OR last_seen_at <= ?").bind(now, now - SESSION_IDLE_MS),
    db.prepare("DELETE FROM login_states WHERE expires_at <= ?").bind(now),
    db.prepare("DELETE FROM revocations WHERE expires_at <= ?").bind(now),
    // Before the device codes go, so a code deleted in this run still counts as gone, not live.
    db
      .prepare(
        `UPDATE machines SET status = 'abandoned' WHERE status = 'pending' AND (
           (substr(signed_in_by, 1, 3) = 'et_' AND created_at <= ?)
           OR (substr(signed_in_by, 1, 3) <> 'et_'
               AND NOT EXISTS (SELECT 1 FROM device_codes d WHERE d.org_id = machines.org_id AND d.machine_id = machines.id AND d.expires_at > ?)))`,
      )
      .bind(now - ENROL_PENDING_ABANDON_MS, now),
    // The seats of abandoned machines (this run's and any earlier), freed now.
    db
      .prepare(
        `UPDATE leases SET released_at = ? WHERE released_at IS NULL AND expires_at > ?
           AND EXISTS (SELECT 1 FROM machines m WHERE m.org_id = leases.org_id AND m.id = leases.machine_id AND m.status = 'abandoned')`,
      )
      .bind(now, now),
    db.prepare("DELETE FROM device_codes WHERE expires_at < ?").bind(now - DEVICE_CODE_SWEEP_AFTER_MS),
    // A row dies at its revocation or its expiry, whichever is first; a family goes when its last row died 30 days ago.
    db
      .prepare(
        `DELETE FROM refresh_credentials WHERE NOT EXISTS (
           SELECT 1 FROM refresh_credentials f WHERE f.org_id = refresh_credentials.org_id AND f.family_id = refresh_credentials.family_id
             AND (CASE WHEN f.revoked_at IS NOT NULL AND f.revoked_at < f.expires_at THEN f.revoked_at ELSE f.expires_at END) >= ?)`,
      )
      .bind(now - REFRESH_SWEEP_AFTER_MS),
  ]);
}
