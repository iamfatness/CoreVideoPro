// Activation routes: a signed-in person approves a machine's device sign-in (docs/reference/
// platform-api.md C7; spec 7.2).
//
// R34 POST /api/activate/lookup   session-csrf  {user_code}             ACTIVATE_LIMITER 30/IP + STRICT_LIMITER 10/person
// R35 POST /api/activate/approve  session-csrf  {user_code, show_id?}   (the same limits)
// R36 POST /api/activate/deny     session-csrf  {user_code}             (the same limits)
//
// The organisation is always the session's CURRENT org, resolved fresh from D1 like the org guards
// (an active membership in an active org, or a platform admin acting for it), never one named by
// the request. A code approved or denied by another org is 404 unknown-code, so nothing about it is
// confirmed. Writes are audited through orgActor, so an acting platform admin is audited as
// `platform`; an acting admin holds no products, so it can deny but never approve.

import { sessionOf } from "../auth/session";
import { ipLimitKey, json, readJson } from "../lib/http";
import { overLimit } from "../lib/ratelimit";
import { approve, deny, lookup } from "../machines/device";
import { rateLimited } from "../machines/guard";
import { orgActor, resolveOrg } from "../orgs/guards";
import type { Ctx, RouteDef } from "../router";

const STATUS: Record<string, number> = {
  "unknown-code": 404,
  "not-found": 404,
  expired: 410,
  "no-product-access": 403,
  "show-required": 403,
  "volt-off": 409,
  "not-pending": 409,
};

function refused(error: string): Response {
  return json({ error }, STATUS[error] ?? 400);
}

/** Rate limits, the body and the current org (null when the session has none that resolves). */
async function prepare(ctx: Ctx): Promise<{ body: Record<string, unknown> } | Response> {
  const s = sessionOf(ctx);
  if (await overLimit(ctx.env.ACTIVATE_LIMITER, `ip:${ipLimitKey(ctx.req)}`)) return rateLimited();
  if (await overLimit(ctx.env.STRICT_LIMITER, `activate-p:${s.person.id}`)) return rateLimited();
  const org = await resolveOrg(ctx.env.DB, s);
  if (org) ctx.org = org;
  // A malformed body is an unknown code, as a wrong code is.
  return { body: (await readJson(ctx.req)) ?? {} };
}

function approver(ctx: Ctx): { person_id: string; actor: ReturnType<typeof orgActor> } {
  return { person_id: sessionOf(ctx).person.id, actor: orgActor(ctx) };
}

async function lookupRoute(ctx: Ctx): Promise<Response> {
  const p = await prepare(ctx);
  if (p instanceof Response) return p;
  const r = await lookup(ctx.env.DB, p.body.user_code, ctx.org ?? null, ctx.now);
  return "error" in r ? refused(r.error) : json(r);
}

async function approveRoute(ctx: Ctx): Promise<Response> {
  const p = await prepare(ctx);
  if (p instanceof Response) return p;
  if (!ctx.org) return refused("not-found");
  const r = await approve(ctx.env.DB, ctx.org, approver(ctx), p.body.user_code, p.body.show_id, ctx.now);
  if ("error" in r) return refused(r.error);
  // No free seat still approves: the machine signs in on a trial, and the answer says why (spec 8.3).
  return json({ machine: { id: r.machine_id, name: r.name }, tier: r.tier, ...(r.tier === "trial" ? { reason: "no-free-seats" } : {}) });
}

async function denyRoute(ctx: Ctx): Promise<Response> {
  const p = await prepare(ctx);
  if (p instanceof Response) return p;
  if (!ctx.org) return refused("not-found");
  const r = await deny(ctx.env.DB, ctx.org, approver(ctx), p.body.user_code, ctx.now);
  return "error" in r ? refused(r.error) : json(r);
}

export const ACTIVATE_ROUTES: RouteDef[] = [
  { id: "R34", method: "POST", pattern: "/api/activate/lookup", auth: "session-csrf", handler: lookupRoute },
  { id: "R35", method: "POST", pattern: "/api/activate/approve", auth: "session-csrf", handler: approveRoute },
  { id: "R36", method: "POST", pattern: "/api/activate/deny", auth: "session-csrf", handler: denyRoute },
];
