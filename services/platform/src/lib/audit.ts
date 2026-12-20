// Audit log rows. The statement is returned, not run, so callers batch it with the write it
// records: either both land or neither does. Never pass secrets, tokens, codes, cookies or their
// hashes in target or detail.

/**
 * The audit label for a person's email: the address when it is verified (Google with
 * email_verified), else the address marked " (unverified)", so a claimed Microsoft address can never
 * pass for the real person in the log. null when there is no email.
 */
export function emailLabel(email: string | null, verified: boolean): string | null {
  if (!email) return null;
  return verified ? email : `${email} (unverified)`;
}

export type AuditActor = { kind: "person" | "machine" | "platform" | "system"; id: string | null; label: string | null };

export type AuditEntry = {
  at: number;
  org_id: string | null;
  actor: AuditActor;
  action: string;
  target?: string | null;
  outcome?: "ok" | "denied" | "failed";
  detail?: string | null;
};

export function audit(db: D1Database, e: AuditEntry): D1PreparedStatement {
  return db
    .prepare("INSERT INTO audit (at, org_id, actor_kind, actor_id, actor_label, action, target, outcome, detail) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)")
    .bind(e.at, e.org_id, e.actor.kind, e.actor.id, e.actor.label, e.action, e.target ?? null, e.outcome ?? "ok", e.detail ?? null);
}

/**
 * The same row, written only when `condition` (SQL, with `binds`) holds when the statement runs.
 * Batched after the write it records, `"changes() = 1"` audits exactly the write that happened.
 */
export function auditWhen(db: D1Database, e: AuditEntry, condition: string, binds: unknown[] = []): D1PreparedStatement {
  return db
    .prepare(`INSERT INTO audit (at, org_id, actor_kind, actor_id, actor_label, action, target, outcome, detail) SELECT ?, ?, ?, ?, ?, ?, ?, ?, ? WHERE ${condition}`)
    .bind(e.at, e.org_id, e.actor.kind, e.actor.id, e.actor.label, e.action, e.target ?? null, e.outcome ?? "ok", e.detail ?? null, ...binds);
}
