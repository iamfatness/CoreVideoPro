// Platform routes R44-R47 (docs/reference/platform-api.md C7), all `platform-admin`.
//
// R44 GET  /api/platform/orgs               {orgs:[{id,name,status,founding,members,seats}]}
// R45 POST /api/platform/act-as             {org_id}            -> {current_org, acting:true}
// R46 POST /api/platform/act-as/stop                            -> {acting:false}
// R47 POST /api/platform/orgs/:id/status    {status}            -> {org}
//
// These are the only routes that take an org id from the request; the platform-admin guard is what
// makes that safe. An org id that is malformed, unknown or (for R45) not active is 404.

import { sessionOf } from "../auth/session";
import { HttpError, json, readJson } from "../lib/http";
import type { Ctx, RouteDef } from "../router";
import { actAs, listOrgs, platformActor, setOrgStatus, stopActing } from "./admin";

const ORG_ID_RE = /^o_[A-Za-z0-9_-]{16}$/;

async function orgsRoute(ctx: Ctx): Promise<Response> {
  return json({ orgs: await listOrgs(ctx.env.DB) });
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

export const PLATFORM_ROUTES: RouteDef[] = [
  { id: "R44", method: "GET", pattern: "/api/platform/orgs", auth: "platform-admin", handler: orgsRoute },
  { id: "R45", method: "POST", pattern: "/api/platform/act-as", auth: "platform-admin", handler: actAsRoute },
  { id: "R46", method: "POST", pattern: "/api/platform/act-as/stop", auth: "platform-admin", handler: stopRoute },
  { id: "R47", method: "POST", pattern: "/api/platform/orgs/:id/status", auth: "platform-admin", handler: statusRoute },
];
