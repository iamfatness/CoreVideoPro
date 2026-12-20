// Join requests (R10, R21-R23, and the caller's own list in R7).
//
// A person enters an organisation's join code; that creates a pending request and nothing else: no
// membership, no access, until one of the org's admins approves it and picks the membership. The
// code reveals only the org's name to the person asking (the purpose of a join code). Lookups are
// rate limited per person by the route (JOIN_LIMITER). The code never reaches logs or the audit.
// The admin routes bind org_id from OrgCtx.id; requestJoin takes the org id from the code lookup.

import { audit, auditWhen, emailLabel, type AuditActor } from "../lib/audit";
import { newId } from "../lib/crypto";
import { HttpError, isoTime } from "../lib/http";
import { assertShowsInOrg } from "../shows/shows";
import type { OrgCtx } from "./guards";
import { addMembership, personIn, type MembershipFields, type PersonView } from "./memberships";
import { JOIN_CODE_RE, normaliseCode } from "./orgs";

export type JoinRequestView = { id: string; person: { id: string; email: string | null; email_verified: boolean; name: string }; created_at: string | null; status: string };

function isUniqueViolation(err: unknown): boolean {
  return err instanceof Error && /UNIQUE constraint failed/i.test(err.message);
}

/** R10. 404 unknown-code (unknown, malformed or a suspended org's), 409 already-member / already-requested. */
export async function requestJoin(db: D1Database, person: { id: string; email: string | null; email_verified: boolean }, code: string, now: number): Promise<{ id: string; org_name: string }> {
  const c = normaliseCode(code);
  if (!JOIN_CODE_RE.test(c)) throw new HttpError(404, "unknown-code");
  const org = await db.prepare("SELECT id, name FROM orgs WHERE join_code = ? AND status = 'active'").bind(c).first<{ id: string; name: string }>();
  if (!org) throw new HttpError(404, "unknown-code");
  const state = await db
    .prepare(
      `SELECT EXISTS (SELECT 1 FROM memberships WHERE org_id = ? AND person_id = ?) AS member,
              EXISTS (SELECT 1 FROM join_requests WHERE org_id = ? AND person_id = ? AND status = 'pending') AS pending`,
    )
    .bind(org.id, person.id, org.id, person.id)
    .first<{ member: number; pending: number }>();
  if (state?.member) throw new HttpError(409, "already-member");
  if (state?.pending) throw new HttpError(409, "already-requested");
  const id = newId("jr");
  const actor: AuditActor = { kind: "person", id: person.id, label: emailLabel(person.email, person.email_verified) };
  try {
    await db.batch([
      db.prepare("INSERT INTO join_requests (id, org_id, person_id, status, created_at) VALUES (?, ?, ?, 'pending', ?)").bind(id, org.id, person.id, now),
      audit(db, { at: now, org_id: org.id, actor, action: "join-request.create", target: id }),
    ]);
  } catch (err) {
    // Two requests raced; the partial unique index kept one.
    if (isUniqueViolation(err)) throw new HttpError(409, "already-requested");
    throw err;
  }
  return { id, org_name: org.name };
}

type Row = { id: string; person_id: string; email: string | null; email_verified: number; name: string; created_at: number; status: string };

/** R21: the org's join requests, pending first, then newest. */
export async function listJoinRequests(db: D1Database, org: OrgCtx): Promise<JoinRequestView[]> {
  const { results } = await db
    .prepare(
      `SELECT jr.id, jr.person_id, p.email, p.email_verified, p.name, jr.created_at, jr.status
       FROM join_requests jr JOIN people p ON p.id = jr.person_id
       WHERE jr.org_id = ? ORDER BY jr.status <> 'pending', jr.created_at DESC, jr.id LIMIT 500`,
    )
    .bind(org.id)
    .all<Row>();
  return results.map((r) => ({ id: r.id, person: { id: r.person_id, email: r.email, email_verified: r.email_verified === 1, name: r.name }, created_at: isoTime(r.created_at), status: r.status }));
}

/** R7: the caller's own requests (any org), newest first. */
export async function myJoinRequests(db: D1Database, person_id: string): Promise<{ id: string; org_name: string; status: string }[]> {
  const { results } = await db
    .prepare(
      "SELECT jr.id, o.name AS org_name, jr.status FROM join_requests jr JOIN orgs o ON o.id = jr.org_id WHERE jr.person_id = ? ORDER BY jr.created_at DESC, jr.id LIMIT 50",
    )
    .bind(person_id)
    .all<{ id: string; org_name: string; status: string }>();
  return results;
}

async function statusOf(db: D1Database, org: OrgCtx, id: string): Promise<string> {
  const s = await db.prepare("SELECT status FROM join_requests WHERE org_id = ? AND id = ?").bind(org.id, id).first<string>("status");
  if (!s) throw new HttpError(404, "not-found");
  return s;
}

/**
 * R22. Approves a pending request with the membership the admin picks (only an owner may make an
 * owner). The decision and the membership are one batch. If the person already has a membership in
 * the org (they joined by an invite meanwhile, perhaps since suspended), it is 409 already-member:
 * the request stays pending for the admin to decline, the membership is untouched, nothing is audited.
 * Approving your own request is 409 self.
 */
export async function approve(db: D1Database, org: OrgCtx, actor: AuditActor, id: string, membership: MembershipFields, now: number): Promise<PersonView> {
  const status = await statusOf(db, org, id);
  if (status !== "pending") throw new HttpError(409, "not-pending");
  if (membership.org_role === "owner" && org.role !== "owner") throw new HttpError(403, "owner-only");
  await assertShowsInOrg(db, org.id, membership.shows);
  const person_id = await db.prepare("SELECT person_id FROM join_requests WHERE org_id = ? AND id = ?").bind(org.id, id).first<string>("person_id");
  // Nobody approves their own request (a platform admin acting for the org included).
  if (person_id === actor.id) throw new HttpError(409, "self");
  const isMember = () =>
    db.prepare("SELECT 1 AS x FROM memberships WHERE org_id = ? AND person_id = ?").bind(org.id, person_id).first("x");
  if (await isMember()) throw new HttpError(409, "already-member");
  const decided = "EXISTS (SELECT 1 FROM join_requests WHERE org_id = ? AND id = ? AND status = 'approved' AND decided_by = ? AND decided_at = ?)";
  const [updated] = await db.batch([
    db
      .prepare(
        `UPDATE join_requests SET status = 'approved', decided_by = ?, decided_at = ? WHERE org_id = ? AND id = ? AND status = 'pending'
         AND NOT EXISTS (SELECT 1 FROM memberships WHERE org_id = ? AND person_id = join_requests.person_id)`,
      )
      .bind(actor.id, now, org.id, id, org.id),
    auditWhen(db, { at: now, org_id: org.id, actor, action: "join-request.approve", target: id, detail: membership.org_role }, "changes() = 1"),
    ...addMembership(db, { ...membership, org_id: org.id, person_id: person_id as string }, actor, now, { sql: decided, binds: [org.id, id, actor.id, now] }),
  ]);
  if (updated.meta.changes !== 1) {
    // Lost a race: decided by someone else, or the person joined in between.
    if ((await statusOf(db, org, id)) === "pending" && (await isMember())) throw new HttpError(409, "already-member");
    throw new HttpError(409, "not-pending");
  }
  return (await personIn(db, org, person_id as string)) as PersonView;
}

/** R23. */
export async function decline(db: D1Database, org: OrgCtx, actor: AuditActor, id: string, now: number): Promise<void> {
  const [updated] = await db.batch([
    db
      .prepare("UPDATE join_requests SET status = 'declined', decided_by = ?, decided_at = ? WHERE org_id = ? AND id = ? AND status = 'pending'")
      .bind(actor.id, now, org.id, id),
    auditWhen(db, { at: now, org_id: org.id, actor, action: "join-request.decline", target: id }, "changes() = 1"),
  ]);
  if (updated.meta.changes === 1) return;
  await statusOf(db, org, id);
  throw new HttpError(409, "not-pending");
}
