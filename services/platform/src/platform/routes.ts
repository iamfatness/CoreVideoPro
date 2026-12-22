// Platform routes R44-R50 (docs/reference/platform-api.md C7): R44-R48 `platform-admin`, R49-R50
// `licence-granter`.
//
// R44 GET  /api/platform/orgs               {orgs:[{id,name,status,founding,members,seats}]}
// R45 POST /api/platform/act-as             {org_id}            -> {current_org, acting:true}
// R46 POST /api/platform/act-as/stop                            -> {acting:false}
// R47 POST /api/platform/orgs/:id/status    {status}            -> {org}
// R48 GET  /api/platform/grants?org_id=                         -> {grants}
// R49 POST /api/platform/grants             {org_id|email+new_org_name, product, quantity, starts_at?, ends_at?, note}
//                                                               -> 201 {grant, invite_url?}
// R50 POST /api/platform/grants/:id/end     {ends_at?}          -> {grant}
//
// These are the only routes that take an org id from the request; the platform-admin and
// licence-granter guards are what make that safe. An org id that is malformed, unknown or (for R45)
// not active is 404.

import { publicOrigin, sessionOf } from "../auth/session";
import { HttpError, json, readJson } from "../lib/http";
import type { Ctx, RouteDef } from "../router";
import { actAs, listOrgs, platformActor, setOrgStatus, stopActing } from "./admin";
import { createGrant, endGrant, GRANT_ID_RE, listGrants, ORG_ID_RE, parseGrantInput, parseTime } from "./grants";

async function orgsRoute(ctx: Ctx): Promise<Response> {
  return json({ orgs: await listOrgs(ctx.env.DB, ctx.now) });
}

async function actAsRoute(ctx: Ctx): Promise<Response> {
  const s = sessionOf(ctx);
  const org_id = (await readJson(ctx.req))?.org_id;
  if (typeof org_id !== "string" || !ORG_ID_RE.test(org_id)) return json({ error: "not-found" }, 404);
  await actAs(ctx.env.DB, s, org_id, ctx.now);
  return json({ current_org: org_id, acting: true });
}

async function stopRoute(ctx: Ctx): Promise<Response> {
  await stopActing(ctx.env.DB, sessionOf(ctx), ctx.now);
  return json({ acting: false });
}

async function statusRoute(ctx: Ctx): Promise<Response> {
  const org_id = ctx.params.id;
  if (!ORG_ID_RE.test(org_id)) throw new HttpError(404, "not-found");
  const b = await readJson(ctx.req);
  if (!b) return json({ error: "bad-json" }, 400);
  if (b.status !== "active" && b.status !== "suspended") return json({ error: "bad-status" }, 400);
  const org = await setOrgStatus(ctx.env.DB, platformActor(sessionOf(ctx)), org_id, b.status, ctx.now);
  return json({ org });
}

async function grantsRoute(ctx: Ctx): Promise<Response> {
  const org_id = ctx.url.searchParams.get("org_id");
  if (org_id !== null && !ORG_ID_RE.test(org_id)) throw new HttpError(404, "not-found");
  return json({ grants: await listGrants(ctx.env.DB, org_id, ctx.now) });
}

async function createGrantRoute(ctx: Ctx): Promise<Response> {
  const b = await readJson(ctx.req);
  if (!b) return json({ error: "bad-json" }, 400);
  const input = parseGrantInput(b, ctx.now);
  const { grant, invite_token } = await createGrant(ctx.env.DB, platformActor(sessionOf(ctx)), input, ctx.now);
  // The token is in the fragment, so it never reaches the server, its logs or a Referer (as R19).
  return json(invite_token ? { grant, invite_url: `${publicOrigin(ctx.env)}/invite#${invite_token}` } : { grant }, 201);
}

async function endGrantRoute(ctx: Ctx): Promise<Response> {
  const id = ctx.params.id;
  if (!GRANT_ID_RE.test(id)) throw new HttpError(404, "not-found");
  // The body is optional: none at all means "end it now".
  const b = ctx.req.headers.get("content-type") === null && ctx.req.body === null ? {} : await readJson(ctx.req);
  if (!b) return json({ error: "bad-json" }, 400);
  const grant = await endGrant(ctx.env.DB, platformActor(sessionOf(ctx)), id, parseTime(b.ends_at, "bad-ends-at"), ctx.now);
  return json({ grant });
}

export const PLATFORM_ROUTES: RouteDef[] = [
  { id: "R44", method: "GET", pattern: "/api/platform/orgs", auth: "platform-admin", handler: orgsRoute },
  { id: "R45", method: "POST", pattern: "/api/platform/act-as", auth: "platform-admin", handler: actAsRoute },
  { id: "R46", method: "POST", pattern: "/api/platform/act-as/stop", auth: "platform-admin", handler: stopRoute },
  { id: "R47", method: "POST", pattern: "/api/platform/orgs/:id/status", auth: "platform-admin", handler: statusRoute },
  { id: "R48", method: "GET", pattern: "/api/platform/grants", auth: "platform-admin", handler: grantsRoute },
  { id: "R49", method: "POST", pattern: "/api/platform/grants", auth: "licence-granter", handler: createGrantRoute },
  { id: "R50", method: "POST", pattern: "/api/platform/grants/:id/end", auth: "licence-granter", handler: endGrantRoute },
];
