// Audit log rows. The statement is returned, not run, so callers batch it with the write it
// records: either both land or neither does. Never pass secrets, tokens, codes, cookies or their
// hashes in target or detail.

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
