// Show routes R24-R26 (docs/reference/platform-api.md C7).
//
// R24 GET  /api/org/shows        org-member  (allow-listed shows only; owners and admins see all)
// R25 POST /api/org/shows        org-admin   {name, slug, mukana_event?}
// R26 POST /api/org/shows/:id    org-admin   any of {name, slug, mukana_event, archived}
//
// The org comes from the session through the org guard, never from the request. A show id from
// another organisation is 404, like an id that does not exist.

import { callerOf, defer, syncConnect } from "../connect/sync";
import { HttpError, json, readJson } from "../lib/http";
import { orgActor, orgOf } from "../orgs/guards";
import type { Ctx, RouteDef } from "../router";
import { createShow, listShows, parseShowInput, parseShowPatch, SHOW_ID_RE, updateShow } from "./shows";

async function body(ctx: Ctx): Promise<Record<string, unknown>> {
  const b = await readJson(ctx.req);
  if (!b) throw new HttpError(400, "bad-json");
  return b;
}

async function listRoute(ctx: Ctx): Promise<Response> {
  return json({ shows: await listShows(ctx.env.DB, orgOf(ctx)) });
}

async function createRoute(ctx: Ctx): Promise<Response> {
  const input = parseShowInput(await body(ctx));
  const show = await createShow(ctx.env.DB, orgOf(ctx), orgActor(ctx), input, ctx.now);
  return json({ show }, 201);
}

async function updateRoute(ctx: Ctx): Promise<Response> {
  const id = ctx.params.id;
  if (!SHOW_ID_RE.test(id)) throw new HttpError(404, "not-found");
  const patch = parseShowPatch(await body(ctx));
  const show = await updateShow(ctx.env.DB, orgOf(ctx), orgActor(ctx), id, patch, ctx.now);
  // Connect keeps the show's name, slug and archived from the platform: tell it, best effort, after
  // the response (src/connect/sync.ts). The change never waits on or fails with Connect.
  await defer(ctx, syncConnect(ctx.env, callerOf(ctx), [id], ctx.now));
  return json({ show });
}

export const SHOW_ROUTES: RouteDef[] = [
  { id: "R24", method: "GET", pattern: "/api/org/shows", auth: "org-member", handler: listRoute },
  { id: "R25", method: "POST", pattern: "/api/org/shows", auth: "org-admin", handler: createRoute },
  { id: "R26", method: "POST", pattern: "/api/org/shows/:id", auth: "org-admin", handler: updateRoute },
];
