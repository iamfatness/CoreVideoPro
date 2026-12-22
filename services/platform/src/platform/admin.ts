// Platform admin (R44-R47): the `platform-admin` guard, act-as, and organisation status.
//
// platform_admin is support: it can list organisations, act for one (R45) and suspend or reactivate
// one. It cannot create seats (grants are licence_granter's, src/platform/grants.ts), and no route appoints platform
// admins (spec 13, call 10). Platform routes are the only routes that take an org id from the
// request, and they are gated on the role, re-read from D1 on every request: a person without it
// gets 403 platform-admin-only (platform scope), whatever orgs they own.
//
// Acting: R45 points the session at the org with `acting = 1`. The org guards then give the person
// role `admin` (never `owner`) for as long as they still hold platform_admin and the org is active,
// and every org write made that way is audited with actor kind `platform` (src/orgs/guards.ts). R8
// (switching to one of your own orgs) and R46 end acting. Act-as and its end are audited in the
// target org's log, so the org's own admins see support access in R33.

import { sessionCsrfGuard, sessionGuard, type SessionCtx } from "../auth/session";
import { auditWhen, emailLabel, type AuditActor } from "../lib/audit";
import { HttpError, json } from "../lib/http";
import { overLimit } from "../lib/ratelimit";
import { revokeOrgMachines } from "../machines/machines";
import type { Guard } from "../router";
import { seatSummaries, type SeatSummary } from "./seats";

export type OrgStatus = "active" | "suspended";
/** `machines` = the org's live machines (pending or active): the ones R47 suspending would sign out. */
export type PlatformOrgView = { id: string; name: string; status: string; founding: boolean; members: number; machines: number; seats: SeatSummary };
export type OrgView = { id: string; name: string; status: string; founding: boolean };

const MAX_ORGS_LISTED = 1000;

/** `platform-admin`: a session (session-csrf for POST) whose person holds platform_admin. */
export const platformAdminGuard: Guard = async (ctx) => {
  const base = ctx.req.method === "GET" || ctx.req.method === "HEAD" ? sessionGuard : sessionCsrfGuard;
  const denied = await base(ctx);
  if (denied) return denied;
  const s = ctx.session as SessionCtx;
  if (!s.platform_roles.includes("platform_admin")) return json({ error: "platform-admin-only" }, 403);
  if (ctx.req.method === "POST" && (await overLimit(ctx.env.ADMIN_LIMITER, `p:${s.person.id}`))) {
    return json({ error: "rate-limited" }, 429, { "retry-after": "60" });
  }
  return null;
};

/**
 * `licence-granter`: a session (session-csrf for POST) whose person holds licence_granter (spec 8.3:
 * the owner's alone). platform_admin alone is 403 licence-granter-only. No acting is needed: grant
 * routes take the org id from the body, like every platform route.
 */
export const licenceGranterGuard: Guard = async (ctx) => {
  const base = ctx.req.method === "GET" || ctx.req.method === "HEAD" ? sessionGuard : sessionCsrfGuard;
  const denied = await base(ctx);
  if (denied) return denied;
  const s = ctx.session as SessionCtx;
  if (!s.platform_roles.includes("licence_granter")) return json({ error: "licence-granter-only" }, 403);
  if (ctx.req.method === "POST" && (await overLimit(ctx.env.ADMIN_LIMITER, `p:${s.person.id}`))) {
    return json({ error: "rate-limited" }, 429, { "retry-after": "60" });
  }
  return null;
};

/** The platform admin (or licence granter) as an audit actor. */
export function platformActor(s: SessionCtx): AuditActor {
  return { kind: "platform", id: s.person.id, label: emailLabel(s.person.email, s.person.email_verified) };
}

/** R44: every organisation with its active member count and seats (one grouped seats read). */
export async function listOrgs(db: D1Database, now: number): Promise<PlatformOrgView[]> {
  const { results } = await db
    .prepare(
      `SELECT o.id, o.name, o.status, o.founding,
        (SELECT COUNT(*) FROM memberships m WHERE m.org_id = o.id AND m.status = 'active') AS members,
        (SELECT COUNT(*) FROM machines x WHERE x.org_id = o.id AND x.status IN ('pending', 'active')) AS machines
       FROM orgs o ORDER BY o.created_at, o.id LIMIT ?`,
    )
    .bind(MAX_ORGS_LISTED)
    .all<{ id: string; name: string; status: string; founding: number; members: number; machines: number }>();
  const seats = await seatSummaries(db, results.map((o) => o.id), now);
  return results.map((o) => ({ id: o.id, name: o.name, status: o.status, founding: o.founding === 1, members: o.members, machines: o.machines, seats: seats.get(o.id) as SeatSummary }));
}

/**
 * R45. Points the session at `org_id` in acting mode (404 when the org does not exist or is not
 * active), audited `platform.act-as` in that org. Moving straight from acting in another org also
 * audits `platform.act-as.stop` there.
 */
export async function actAs(db: D1Database, s: SessionCtx, org_id: string, now: number): Promise<void> {
  const actor = platformActor(s);
  const statements: D1PreparedStatement[] = [
    db.prepare("UPDATE sessions SET current_org = ?, acting = 1 WHERE id_hash = ? AND EXISTS (SELECT 1 FROM orgs WHERE id = ? AND status = 'active')").bind(org_id, s.hash, org_id),
    auditWhen(db, { at: now, org_id, actor, action: "platform.act-as", target: org_id }, "changes() = 1"),
  ];
  if (s.acting && s.current_org && s.current_org !== org_id) {
    statements.push(
      auditWhen(db, { at: now, org_id: s.current_org, actor, action: "platform.act-as.stop", target: s.current_org }, "EXISTS (SELECT 1 FROM sessions WHERE id_hash = ? AND current_org = ? AND acting = 1)", [
        s.hash,
        org_id,
      ]),
    );
  }
  const [updated] = await db.batch(statements);
  if (updated.meta.changes !== 1) throw new HttpError(404, "not-found");
}

/**
 * The `platform.act-as.stop` row for a session that is acting, in the acted-for org's log (empty
 * when the session is not acting). Every path that ends acting puts it right after the statement
 * that ends it, guarded by that statement (`condition`, default "changes() = 1"): R46, R8 (switching
 * to one of your own orgs), landing after R9 or R11, and sign-out (R6). So the acted-for org's admins
 * see support access end whichever way it ends (spec 11).
 */
export function actingStopAudit(db: D1Database, s: SessionCtx, now: number, condition = "changes() = 1", binds: unknown[] = []): D1PreparedStatement[] {
  if (!s.acting || !s.current_org) return [];
  return [auditWhen(db, { at: now, org_id: s.current_org, actor: platformActor(s), action: "platform.act-as.stop", target: s.current_org }, condition, binds)];
}

/** R46. Ends acting: the session has no current org. A session that is not acting is left as it is. */
export async function stopActing(db: D1Database, s: SessionCtx, now: number): Promise<void> {
  if (!s.acting || !s.current_org) return;
  await db.batch([
    db.prepare("UPDATE sessions SET current_org = NULL, acting = 0 WHERE id_hash = ? AND acting = 1 AND current_org = ?").bind(s.hash, s.current_org),
    ...actingStopAudit(db, s, now),
  ]);
}

/**
 * R47. Sets the org's status (404 when it does not exist), audited `org.suspend` / `org.activate`
 * only when it changed. Suspending revokes the org's machines in the same batch
 * (src/machines/machines.ts revokeOrgMachines: refresh credentials, revocation entries, status
 * `revoked`, each audited `machine.revoke` by the platform admin). Members lose the
 * org on their next request: the org guards and getSession require an active org.
 */
export async function setOrgStatus(db: D1Database, actor: AuditActor, org_id: string, status: OrgStatus, now: number): Promise<OrgView> {
  const exists = await db.prepare("SELECT 1 AS x FROM orgs WHERE id = ?").bind(org_id).first("x");
  if (!exists) throw new HttpError(404, "not-found");
  await db.batch([
    db.prepare("UPDATE orgs SET status = ? WHERE id = ? AND status <> ?").bind(status, org_id, status),
    auditWhen(db, { at: now, org_id, actor, action: status === "suspended" ? "org.suspend" : "org.activate", target: org_id }, "changes() = 1"),
    ...(status === "suspended" ? revokeOrgMachines(db, org_id, actor, now) : []),
  ]);
  const o = await db.prepare("SELECT id, name, status, founding FROM orgs WHERE id = ?").bind(org_id).first<{ id: string; name: string; status: string; founding: number }>();
  if (!o) throw new HttpError(404, "not-found");
  return { id: o.id, name: o.name, status: o.status, founding: o.founding === 1 };
}
