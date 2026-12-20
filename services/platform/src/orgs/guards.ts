// Org guards: `org-member`, `org-admin`, `org-owner` (docs/reference/platform-api.md C6).
//
// Each runs the session guard (GET) or the session-csrf guard (POST), then resolves the session's
// current org to the caller's ACTIVE membership in an ACTIVE org, read fresh from D1 on every
// request. The session's current_org is only a pointer: when it no longer resolves (membership
// suspended or removed, org suspended, or a stale row), the guard clears it and answers 404, never
// 403, so nothing confirms the org exists. 403 is only for a role missing inside the caller's own
// org. POSTs then count against ADMIN_LIMITER (60 per person per minute).

import { sessionCsrfGuard, sessionGuard, type SessionCtx } from "../auth/session";
import { json } from "../lib/http";
import { overLimit } from "../lib/ratelimit";
import type { Ctx, Guard } from "../router";

export type OrgRole = "owner" | "admin" | "member";

/** The current organisation and the caller's membership in it. */
export type OrgCtx = {
  id: string;
  name: string;
  status: string;
  founding: boolean;
  role: OrgRole;
  crew_role: string | null;
  products: string[];
  shows: string[] | null;
  /** A platform admin acting for this org (Task 5), not a member of it. */
  acting: boolean;
};

const RANK: Record<OrgRole, number> = { member: 0, admin: 1, owner: 2 };
const ALL_PRODUCTS = ["pro", "edge", "volt"];

type Row = { id: string; name: string; status: string; founding: number; org_role: OrgRole; crew_role: string | null; products: string; shows: string | null };

function parseList(value: string | null): string[] | null {
  if (value === null) return null;
  const v = JSON.parse(value) as unknown;
  return Array.isArray(v) ? v.filter((x): x is string => typeof x === "string") : [];
}

/** The org behind `s.current_org` for this session, or null when it does not resolve. */
export async function resolveOrg(db: D1Database, s: SessionCtx): Promise<OrgCtx | null> {
  if (!s.current_org) return null;
  if (s.acting) {
    // getSession has already checked that the person still holds platform_admin. Acting is set by
    // Task 5 (R45); until then no session can be acting. Task 5 owns its policy and audit.
    const o = await db
      .prepare("SELECT id, name, status, founding FROM orgs WHERE id = ? AND status = 'active'")
      .bind(s.current_org)
      .first<{ id: string; name: string; status: string; founding: number }>();
    if (!o) return null;
    return { id: o.id, name: o.name, status: o.status, founding: o.founding === 1, role: "owner", crew_role: null, products: ALL_PRODUCTS, shows: null, acting: true };
  }
  const r = await db
    .prepare(
      `SELECT o.id, o.name, o.status, o.founding, m.org_role, m.crew_role, m.products, m.shows
       FROM memberships m JOIN orgs o ON o.id = m.org_id
       WHERE m.org_id = ? AND m.person_id = ? AND m.status = 'active' AND o.status = 'active'`,
    )
    .bind(s.current_org, s.person.id)
    .first<Row>();
  if (!r) return null;
  return {
    id: r.id,
    name: r.name,
    status: r.status,
    founding: r.founding === 1,
    role: r.org_role,
    crew_role: r.crew_role,
    products: parseList(r.products) ?? [],
    shows: parseList(r.shows),
    acting: false,
  };
}

function orgGuard(min: OrgRole): Guard {
  return async (ctx) => {
    const base = ctx.req.method === "GET" || ctx.req.method === "HEAD" ? sessionGuard : sessionCsrfGuard;
    const denied = await base(ctx);
    if (denied) return denied;
    const s = ctx.session as SessionCtx;
    const org = await resolveOrg(ctx.env.DB, s);
    if (!org) {
      if (s.current_org) {
        await ctx.env.DB.prepare("UPDATE sessions SET current_org = NULL, acting = 0 WHERE id_hash = ? AND current_org = ?").bind(s.hash, s.current_org).run();
        s.current_org = null;
        s.acting = false;
      }
      return json({ error: "not-found" }, 404);
    }
    if (RANK[org.role] < RANK[min]) return json({ error: min === "owner" ? "owner-only" : "admin-only" }, 403);
    if (ctx.req.method === "POST" && (await overLimit(ctx.env.ADMIN_LIMITER, `p:${s.person.id}`))) {
      return json({ error: "rate-limited" }, 429, { "retry-after": "60" });
    }
    ctx.org = org;
    return null;
  };
}

export const orgMemberGuard = orgGuard("member");
export const orgAdminGuard = orgGuard("admin");
export const orgOwnerGuard = orgGuard("owner");

/** The guarded org on a route whose auth kind is org-member / org-admin / org-owner. */
export function orgOf(ctx: Ctx): OrgCtx {
  if (!ctx.org) throw new Error("route has no org guard");
  return ctx.org;
}
