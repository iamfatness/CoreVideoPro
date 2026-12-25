// Connect routes R52-R66, R68 (docs/reference/platform-api.md C7, C8): show settings for CoreVideo
// Connect (org-admin) and the Connect Servers page (platform-admin), over the CONNECT binding.
//
// R52 GET  /api/org/shows/:id/connect                              getShow           -> {connect}
// R53 POST /api/org/shows/:id/connect/settings                     enableShow ({enable:true, settings}) or putSettings ({settings})
// R54 POST /api/org/shows/:id/connect/channels                     putChannels       {channels}
// R55 POST /api/org/shows/:id/connect/roles/:role                  putRole           {assigns, feeds, ifbs, controller, all_talk}
// R56 POST /api/org/shows/:id/connect/members/:member              putMember         {role, overrides, tally_pin}
// R57 POST /api/org/shows/:id/connect/guests                       addGuest          {name, role}
// R58 POST /api/org/shows/:id/connect/guests/:member/remove        removeGuest
// R59 POST /api/org/shows/:id/connect/feeds                        putFeeds          {feeds}
// R60 POST /api/org/shows/:id/connect/ifbs                         putIfbs           {ifbs}
// R61 POST /api/org/shows/:id/connect/links                        createLink        {member, expires_at, max_uses} -> {link:{id,url}}
// R62 POST /api/org/shows/:id/connect/links/:link/revoke           revokeLink
// R63 POST /api/org/shows/:id/connect/start                        startShow
// R68 POST /api/org/shows/:id/connect/crew                         Add crew          {email | person_id, crew_role, org_role?} (src/connect/addCrew.ts)
// R64 GET  /api/platform/connect/servers                           listNodes         -> {servers, shows: {id: {name, org}}}
// R65 POST /api/platform/connect/servers/:node/:action             nodeAction        -> {node}
// R66 POST /api/platform/connect/settings                          putFleetSettings  {max_nodes?, capacity?, spare_per_region?} -> {settings}
//
// Every org route takes the org from the session (org guard) and resolves :id with showInOrg in that
// org before anything else: another org's show, an unknown id and a malformed one are the same 404,
// and Connect is never called for them. Path ids Connect makes (member, link, node) and the role and
// action names are shape-checked (404 otherwise). Manage checks the body's outer shape only; Connect
// validates every value (its 400 comes back as it is). Every call carries the caller (callerOf),
// the platform show (name, slug, archived read now) and the crew (crewFor; a crew that cannot be
// read fails the request before Connect is called). Connect's refusals keep their status and code;
// a binding that throws, times out or answers outside the contract is 503 connect-unavailable.
// Every POST that reaches Connect is audited `connect.<what>` (ok, or failed with Connect's code),
// target the show (or the node); never a guest link URL or code, which appears in R61's answer only.

import { sessionOf } from "../auth/session";
import { audit, type AuditActor } from "../lib/audit";
import { HttpError, json, readJson } from "../lib/http";
import { orgActor, orgOf } from "../orgs/guards";
import { platformActor } from "../platform/admin";
import type { Ctx, RouteDef } from "../router";
import { SHOW_ID_RE, showInOrg } from "../shows/shows";
import type { Caller, ConnectAdminApi, CrewEntry, PlatformShow, RpcResult, ServersView } from "./adminApi";
import { addCrewRoute } from "./addCrew";
import { crewFor } from "./crew";
import { callerOf, connectCall, ROUTE_TIMEOUT_MS, type Unavailable } from "./sync";

/** Connect bodies (a 128-channel role, a 64-feed list) are larger than the session default. */
const MAX_CONNECT_JSON = 64 * 1024;
const ROLE_IDS: ReadonlySet<string> = new Set(["producer", "director", "td", "camera", "talent", "a1", "stage"]);
const NODE_ACTIONS: ReadonlySet<string> = new Set(["start", "stop", "keep_on", "keep_off", "forget"]);
const MEMBER_ID_RE = /^mb_[a-z2-7]{16}$/;
const LINK_ID_RE = /^gl_[a-z2-7]{16}$/;
const NODE_ID_RE = /^[a-z2-7]{16}$/;
const FLEET_KEYS = ["max_nodes", "capacity", "spare_per_region"] as const;

type Result<T> = RpcResult<T> | Unavailable;

function param(ctx: Ctx, name: string, ok: (v: string) => boolean): string {
  const v = ctx.params[name];
  if (!ok(v)) throw new HttpError(404, "not-found");
  return v;
}

async function body(ctx: Ctx): Promise<Record<string, unknown>> {
  const b = await readJson(ctx.req, MAX_CONNECT_JSON);
  if (!b) throw new HttpError(400, "bad-json");
  return b;
}

function isObject(v: unknown): v is Record<string, unknown> {
  return !!v && typeof v === "object" && !Array.isArray(v);
}

/** `b[key]` when it is an array, else 400 bad-<key>. */
function arrayField(b: Record<string, unknown>, key: string): unknown[] {
  const v = b[key];
  if (!Array.isArray(v)) throw new HttpError(400, `bad-${key}`);
  return v;
}

/** The answer for a result: the value under `key`, Connect's refusal, or 503 connect-unavailable. */
function answer<T>(r: Result<T>, key: string): Response {
  if ("unavailable" in r) return json({ error: "connect-unavailable" }, 503);
  if (!r.ok) return json({ error: r.error }, r.status);
  return json({ [key]: r.value });
}

/** The audit row for a POST that reached Connect: ok with `detail`, or failed with the error code. */
async function record(ctx: Ctx, org_id: string | null, actor: AuditActor, action: string, target: string | null, r: Result<unknown>, detail: string | null): Promise<void> {
  const failed = "unavailable" in r ? "connect-unavailable" : r.ok ? null : r.error;
  await audit(ctx.env.DB, { at: ctx.now, org_id, actor, action, target, outcome: failed ? "failed" : "ok", detail: failed ?? detail }).run();
}

// ---- org routes (R52-R63) ----

type ShowCall<T> = (api: ConnectAdminApi, c: Caller, show: PlatformShow, crew: CrewEntry[]) => Promise<RpcResult<T>>;

/** The guarded org's show :id (else 404) with the caller and the crew, ready for one Connect call. */
async function onShow(ctx: Ctx): Promise<{ org_id: string; show: PlatformShow; caller: Caller; crew: CrewEntry[] }> {
  const org = orgOf(ctx);
  const row = await showInOrg(ctx.env.DB, org.id, ctx.params.id);
  if (!row) throw new HttpError(404, "not-found");
  const show: PlatformShow = { id: row.id, org_id: row.org_id, name: row.name, slug: row.slug, archived: row.archived === 1 };
  // Fails closed: a crew that cannot be read throws here, before Connect is called.
  const crew = await crewFor(ctx.env.DB, org.id, show.id, ctx.now);
  return { org_id: org.id, show, caller: callerOf(ctx), crew };
}

/**
 * An org write: `prepare` resolves the show, then checks path ids and body (so B's request for
 * A's show is 404 whatever it carries), then Connect is called and the result audited.
 */
function orgWrite<T>(
  what: string,
  key: string,
  prepare: (ctx: Ctx) => Promise<{ call: ShowCall<T>; detail: (value: T) => string | null; action?: string }>,
): (ctx: Ctx) => Promise<Response> {
  return async (ctx) => {
    const s = await onShow(ctx);
    const p = await prepare(ctx);
    const r = await connectCall(ctx.env, ROUTE_TIMEOUT_MS, (api) => p.call(api, s.caller, s.show, s.crew));
    const detail = !("unavailable" in r) && r.ok ? p.detail(r.value) : null;
    await record(ctx, s.org_id, orgActor(ctx), `connect.${p.action ?? what}`, s.show.id, r, detail);
    return answer(r, key);
  };
}

const NO_DETAIL = () => null;

async function getRoute(ctx: Ctx): Promise<Response> {
  const s = await onShow(ctx);
  return answer(await connectCall(ctx.env, ROUTE_TIMEOUT_MS, (api) => api.getShow(s.caller, s.show, s.crew)), "connect");
}

const settingsRoute = orgWrite("settings", "connect", async (ctx) => {
  const b = await body(ctx);
  if (b.enable !== undefined && typeof b.enable !== "boolean") throw new HttpError(400, "bad-enable");
  if (!isObject(b.settings)) throw new HttpError(400, "bad-settings");
  const settings = b.settings as never;
  if (b.enable === true) return { action: "enable", call: (api, c, show, crew) => api.enableShow(c, show, crew, settings), detail: NO_DETAIL };
  return { call: (api, c, show, crew) => api.putSettings(c, show, crew, settings), detail: NO_DETAIL };
});

const channelsRoute = orgWrite("channels", "connect", async (ctx) => {
  const channels = arrayField(await body(ctx), "channels") as never;
  return { call: (api, c, show, crew) => api.putChannels(c, show, crew, channels), detail: NO_DETAIL };
});

const roleRoute = orgWrite("role", "connect", async (ctx) => {
  const role = param(ctx, "role", (v) => ROLE_IDS.has(v));
  const b = await body(ctx);
  const template = { id: role, assigns: b.assigns, feeds: b.feeds, ifbs: b.ifbs, controller: b.controller, all_talk: b.all_talk } as never;
  return { call: (api, c, show, crew) => api.putRole(c, show, crew, template), detail: () => role };
});

const memberRoute = orgWrite("member", "connect", async (ctx) => {
  const member = param(ctx, "member", (v) => MEMBER_ID_RE.test(v));
  const b = await body(ctx);
  const settings = { member, role: b.role, overrides: b.overrides, tally_pin: b.tally_pin } as never;
  return { call: (api, c, show, crew) => api.putMember(c, show, crew, settings), detail: () => member };
});

const addGuestRoute = orgWrite("guest.add", "connect", async (ctx) => {
  const b = await body(ctx);
  const guest = { name: b.name, role: b.role } as never;
  return { call: (api, c, show, crew) => api.addGuest(c, show, crew, guest), detail: NO_DETAIL };
});

const removeGuestRoute = orgWrite("guest.remove", "connect", async (ctx) => {
  const member = param(ctx, "member", (v) => MEMBER_ID_RE.test(v));
  return { call: (api, c, show, crew) => api.removeGuest(c, show, crew, member), detail: () => member };
});

const feedsRoute = orgWrite("feeds", "connect", async (ctx) => {
  const feeds = arrayField(await body(ctx), "feeds") as never;
  return { call: (api, c, show, crew) => api.putFeeds(c, show, crew, feeds), detail: NO_DETAIL };
});

const ifbsRoute = orgWrite("ifbs", "connect", async (ctx) => {
  const ifbs = arrayField(await body(ctx), "ifbs") as never;
  return { call: (api, c, show, crew) => api.putIfbs(c, show, crew, ifbs), detail: NO_DETAIL };
});

// The URL (with the guest code in its fragment) is in this answer only: the audit row names the
// member, and the detail callback never sees more than the member Manage already checked. A
// platform admin acting for the org gets 403 acting-not-allowed (after the show check, so another
// org's show is still 404): a guest link is a bearer credential, and support never mints one (as
// R14's join code and R31's enrolment tokens).
const linkRoute = orgWrite<{ id: string; url: string }>("link.create", "link", async (ctx) => {
  if (orgOf(ctx).acting) throw new HttpError(403, "acting-not-allowed");
  const b = await body(ctx);
  const req = { member: b.member, expires_at: b.expires_at, max_uses: b.max_uses } as never;
  const member = typeof b.member === "string" && MEMBER_ID_RE.test(b.member) ? b.member : null;
  return { call: (api, c, show, crew) => api.createLink(c, show, crew, req), detail: () => member };
});

const revokeLinkRoute = orgWrite("link.revoke", "connect", async (ctx) => {
  const link = param(ctx, "link", (v) => LINK_ID_RE.test(v));
  return { call: (api, c, show, crew) => api.revokeLink(c, show, crew, link), detail: () => link };
});

const startRoute = orgWrite("start", "connect", async () => ({ call: (api, c, show, crew) => api.startShow(c, show, crew), detail: NO_DETAIL }));

// ---- platform routes (R64-R66) ----

/**
 * The platform show and its organisation for each show id a node reports (placed or not), so the
 * Servers page names shows instead of showing ids. Ids that are not platform shows are left out.
 */
async function showNames(db: D1Database, v: ServersView): Promise<Record<string, { name: string; org: string }>> {
  const ids = [...new Set(v.nodes.flatMap((n) => [...n.shows.map((s) => s.show), ...n.unplaced_sessions.map((s) => s.show)]))].filter((id) => SHOW_ID_RE.test(id));
  if (!ids.length) return {};
  // json_each, not one bind per id (D1 binds max 100).
  const rows = await db
    .prepare("SELECT s.id, s.name, o.name AS org FROM shows s JOIN orgs o ON o.id = s.org_id WHERE s.id IN (SELECT value FROM json_each(?))")
    .bind(JSON.stringify(ids))
    .all<{ id: string; name: string; org: string }>();
  return Object.fromEntries(rows.results.map((r) => [r.id, { name: r.name, org: r.org }]));
}

async function serversRoute(ctx: Ctx): Promise<Response> {
  const c = callerOf(ctx);
  const r = await connectCall(ctx.env, ROUTE_TIMEOUT_MS, (api) => api.listNodes(c));
  if ("unavailable" in r || !r.ok) return answer(r, "servers");
  return json({ servers: r.value, shows: await showNames(ctx.env.DB, r.value) });
}

async function nodeActionRoute(ctx: Ctx): Promise<Response> {
  const node = param(ctx, "node", (v) => NODE_ID_RE.test(v));
  const action = param(ctx, "action", (v) => NODE_ACTIONS.has(v)) as "start" | "stop" | "keep_on" | "keep_off" | "forget";
  const c = callerOf(ctx);
  const r = await connectCall(ctx.env, ROUTE_TIMEOUT_MS, (api) => api.nodeAction(c, node, action));
  await record(ctx, null, platformActor(sessionOf(ctx)), "connect.node", node, r, action);
  return answer(r, "node");
}

async function fleetRoute(ctx: Ctx): Promise<Response> {
  const b = await body(ctx);
  const s: Record<string, unknown> = {};
  for (const k of FLEET_KEYS) if (k in b) s[k] = b[k];
  const c = callerOf(ctx);
  const r = await connectCall(ctx.env, ROUTE_TIMEOUT_MS, (api) => api.putFleetSettings(c, s as never));
  await record(ctx, null, platformActor(sessionOf(ctx)), "connect.fleet", null, r, Object.keys(s).sort().join(",") || null);
  return answer(r, "settings");
}

const SHOW = "/api/org/shows/:id/connect";

export const CONNECT_ROUTES: RouteDef[] = [
  { id: "R52", method: "GET", pattern: SHOW, auth: "org-admin", handler: getRoute },
  { id: "R53", method: "POST", pattern: `${SHOW}/settings`, auth: "org-admin", handler: settingsRoute },
  { id: "R54", method: "POST", pattern: `${SHOW}/channels`, auth: "org-admin", handler: channelsRoute },
  { id: "R55", method: "POST", pattern: `${SHOW}/roles/:role`, auth: "org-admin", handler: roleRoute },
  { id: "R56", method: "POST", pattern: `${SHOW}/members/:member`, auth: "org-admin", handler: memberRoute },
  { id: "R57", method: "POST", pattern: `${SHOW}/guests`, auth: "org-admin", handler: addGuestRoute },
  { id: "R58", method: "POST", pattern: `${SHOW}/guests/:member/remove`, auth: "org-admin", handler: removeGuestRoute },
  { id: "R59", method: "POST", pattern: `${SHOW}/feeds`, auth: "org-admin", handler: feedsRoute },
  { id: "R60", method: "POST", pattern: `${SHOW}/ifbs`, auth: "org-admin", handler: ifbsRoute },
  { id: "R61", method: "POST", pattern: `${SHOW}/links`, auth: "org-admin", handler: linkRoute },
  { id: "R62", method: "POST", pattern: `${SHOW}/links/:link/revoke`, auth: "org-admin", handler: revokeLinkRoute },
  { id: "R63", method: "POST", pattern: `${SHOW}/start`, auth: "org-admin", handler: startRoute },
  { id: "R68", method: "POST", pattern: `${SHOW}/crew`, auth: "org-admin", handler: addCrewRoute },
  { id: "R64", method: "GET", pattern: "/api/platform/connect/servers", auth: "platform-admin", handler: serversRoute },
  { id: "R65", method: "POST", pattern: "/api/platform/connect/servers/:node/:action", auth: "platform-admin", handler: nodeActionRoute },
  { id: "R66", method: "POST", pattern: "/api/platform/connect/settings", auth: "platform-admin", handler: fleetRoute },
];
