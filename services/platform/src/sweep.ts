// Housekeeping, run by the cron trigger (`scheduled` in src/index.ts, every 15 minutes) in one batch.
//
// Deletes: sessions past their absolute expiry or idle limit; login states, DPoP jtis and revocation
// entries past `expires_at`; device codes of any status an hour after they expire (R37 is reachable
// without an account, so dead codes do not linger); refresh credentials revoked, or expired, more
// than 30 days ago (a dead credential is refused the same way whether its row is there or not).
//
// Marks `pending` machines `abandoned`: a device sign-in approved but never collected once its device
// code has expired or is gone (a machine whose code is still live is never touched), and an
// enrolment left pending by a request that died mid-way (src/machines/enrolment.ts) an hour after it
// started. Their seats were capped (at the code's expiry, or two minutes at enrol), so they have
// already freed themselves.
//
// Never touches `audit`, `grants`, `enrolment_tokens` or `leases` (an expired lease frees its seat
// without any row change).

import { SESSION_IDLE_MS } from "./auth/session";

/** Device codes are deleted this long after they expire, whatever their status. */
export const DEVICE_CODE_SWEEP_AFTER_MS = 3600_000;
/** Revoked or expired refresh credentials are deleted this long after. */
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
    db.prepare("DELETE FROM device_codes WHERE expires_at < ?").bind(now - DEVICE_CODE_SWEEP_AFTER_MS),
    db
      .prepare("DELETE FROM refresh_credentials WHERE (revoked_at IS NOT NULL AND revoked_at < ?) OR expires_at < ?")
      .bind(now - REFRESH_SWEEP_AFTER_MS, now - REFRESH_SWEEP_AFTER_MS),
  ]);
}
