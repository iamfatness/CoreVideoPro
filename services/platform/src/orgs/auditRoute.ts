// R33 GET /api/org/audit?before=&limit=  (org-admin; docs/reference/platform-api.md C7)
//
// The current org's audit rows, newest first, paged by row id: `before` (exclusive) is the previous
// page's `next_before`, which is null on the last page. `limit` is 1-200 (default 50). The org is
// the session's, through the org guard, never the request's. `detail` is not returned; no audit row
// ever holds a secret, token, code or cookie (src/lib/audit.ts).

import { isoTime, json } from "../lib/http";
import type { Ctx, RouteDef } from "../router";
import { orgOf } from "./guards";

export const AUDIT_DEFAULT_LIMIT = 50;
export const AUDIT_MAX_LIMIT = 200;
const INT_RE = /^[1-9][0-9]{0,14}$/;

type Row = { id: number; at: number; actor_kind: string; actor_id: string | null; actor_label: string | null; action: string; target: string | null; outcome: string };

async function auditRoute(ctx: Ctx): Promise<Response> {
  const org = orgOf(ctx);
  const q = ctx.url.searchParams;
  const rawLimit = q.get("limit");
  const rawBefore = q.get("before");
  if ((rawLimit !== null && !INT_RE.test(rawLimit)) || (rawBefore !== null && !INT_RE.test(rawBefore))) return json({ error: "bad-query" }, 400);
  const limit = rawLimit === null ? AUDIT_DEFAULT_LIMIT : Number(rawLimit);
  if (limit > AUDIT_MAX_LIMIT) return json({ error: "bad-query" }, 400);
  const before = rawBefore === null ? null : Number(rawBefore);
  const { results } = await ctx.env.DB.prepare(
    `SELECT id, at, actor_kind, actor_id, actor_label, action, target, outcome FROM audit
     WHERE org_id = ?1 AND (?2 IS NULL OR id < ?2) ORDER BY id DESC LIMIT ?3`,
  )
    .bind(org.id, before, limit)
    .all<Row>();
  return json({
    entries: results.map((r) => ({
      id: r.id,
      at: isoTime(r.at),
      actor_kind: r.actor_kind,
      actor: { id: r.actor_id, label: r.actor_label },
      action: r.action,
      target: r.target,
      outcome: r.outcome,
    })),
    next_before: results.length === limit ? results[results.length - 1].id : null,
  });
}

export const AUDIT_ROUTE: RouteDef = { id: "R33", method: "GET", pattern: "/api/org/audit", auth: "org-admin", handler: auditRoute };
