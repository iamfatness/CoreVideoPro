// Route registry and dispatch. Every route is declared once with its Contract id (R1..R51,
// docs/reference/platform-api.md C7) and its auth kind; the guard for that kind runs before the
// handler. A kind with no guard is refused at registration, so a route can never be served open by
// mistake. Unmatched requests fall through to static assets, else 404 {"error":"not-found"}.
// Every response carries the security headers.

import { sessionCsrfGuard, sessionGuard, type SessionCtx } from "./auth/session";
import { HttpError, json, log, withSecurityHeaders } from "./lib/http";
import { dpopGuard, machineGuard, type DpopCtx, type MachineCtx } from "./machines/guard";
import { orgAdminGuard, orgMemberGuard, orgOwnerGuard, type OrgCtx } from "./orgs/guards";
import { licenceGranterGuard, platformAdminGuard } from "./platform/admin";

export type { DpopCtx, MachineCtx, OrgCtx, SessionCtx };

export type AuthKind =
  | "public"
  | "session"
  | "session-csrf"
  | "org-member"
  | "org-admin"
  | "org-owner"
  | "platform-admin"
  | "licence-granter"
  | "dpop"
  | "machine";

export type Ctx = {
  req: Request;
  env: Env;
  url: URL;
  params: Record<string, string>;
  /** Date.now(), read once per request. */
  now: number;
  /** The matched route's Contract id (R1..R67), for logs: never the path, which carries ids. */
  route?: string;
  session?: SessionCtx;
  org?: OrgCtx;
  /** The verified DPoP proof's key (auth kinds `dpop` and `machine`). */
  dpop?: DpopCtx;
  machine?: MachineCtx;
  /** The request's ExecutionContext: work after the response (src/connect/sync.ts defer). */
  ectx?: ExecutionContext;
};

export type Handler = (ctx: Ctx) => Promise<Response> | Response;

export type RouteDef = { id: string; method: "GET" | "POST"; pattern: string; auth: AuthKind; handler: Handler };

/** A guard returns null to let the request through, or the response that ends it (401/403/404...). */
export type Guard = (ctx: Ctx) => Promise<Response | null>;

/** One guard per auth kind. Later tasks add theirs; a kind missing here cannot be registered. */
const GUARDS: Partial<Record<AuthKind, Guard>> = {
  public: async () => null,
  session: sessionGuard,
  "session-csrf": sessionCsrfGuard,
  "org-member": orgMemberGuard,
  "org-admin": orgAdminGuard,
  "org-owner": orgOwnerGuard,
  "platform-admin": platformAdminGuard,
  "licence-granter": licenceGranterGuard,
  dpop: dpopGuard,
  machine: machineGuard,
};

export function authGuard(kind: AuthKind): Guard {
  const guard = GUARDS[kind];
  if (!guard) throw new Error(`auth kind "${kind}" has no guard yet`);
  return guard;
}

export const ROUTES: RouteDef[] = [];

type Compiled = { def: RouteDef; segments: string[]; guard: Guard };
/** Parsed form of each entry in ROUTES. ROUTES stays the source of truth for what is served. */
const COMPILED = new Map<RouteDef, Compiled>();

function segmentsOf(pattern: string): string[] {
  if (!pattern.startsWith("/")) throw new Error(`route pattern must start with "/": ${pattern}`);
  return pattern.split("/").slice(1);
}

/** Method + pattern with parameter names erased, so "/a/:x" and "/a/:y" collide. */
function shapeOf(method: string, segments: string[]): string {
  return `${method} /${segments.map((s) => (s.startsWith(":") ? ":" : s)).join("/")}`;
}

/** Adds routes. All or nothing: any invalid definition throws before one is added. */
export function register(defs: RouteDef[]): void {
  const ids = new Set(ROUTES.map((r) => r.id));
  const shapes = new Set(ROUTES.map((r) => shapeOf(r.method, segmentsOf(r.pattern))));
  const batch: Compiled[] = [];
  for (const def of defs) {
    const guard = authGuard(def.auth);
    const segments = segmentsOf(def.pattern);
    const names = segments.filter((s) => s.startsWith(":")).map((s) => s.slice(1));
    if (names.some((n) => !/^[a-z_]+$/.test(n)) || new Set(names).size !== names.length) {
      throw new Error(`route ${def.id}: bad parameter names in ${def.pattern}`);
    }
    const shape = shapeOf(def.method, segments);
    if (ids.has(def.id)) throw new Error(`duplicate route id ${def.id}`);
    if (shapes.has(shape)) throw new Error(`duplicate route ${shape} (${def.id})`);
    ids.add(def.id);
    shapes.add(shape);
    batch.push({ def, segments, guard });
  }
  for (const c of batch) {
    ROUTES.push(c.def);
    COMPILED.set(c.def, c);
  }
}

function match(c: Compiled, method: string, parts: string[]): Record<string, string> | null {
  if (c.def.method !== method || c.segments.length !== parts.length) return null;
  const params: Record<string, string> = {};
  for (let i = 0; i < parts.length; i++) {
    const seg = c.segments[i];
    if (seg.startsWith(":")) {
      if (parts[i] === "") return null;
      try {
        params[seg.slice(1)] = decodeURIComponent(parts[i]);
      } catch {
        return null;
      }
    } else if (seg !== parts[i]) {
      return null;
    }
  }
  return params;
}

function notFound(): Response {
  return json({ error: "not-found" }, 404);
}

function find(method: string, pathname: string): { c: Compiled; params: Record<string, string> } | null {
  const parts = pathname.split("/").slice(1);
  for (const def of ROUTES) {
    const c = COMPILED.get(def);
    if (!c) throw new Error(`route ${def.id} was added without register()`);
    const params = match(c, method, parts);
    if (params) return { c, params };
  }
  return null;
}

/**
 * The route a request reaches, with its decoded parameters, or null (static assets / 404). This is
 * the one matcher: dispatch uses it, and the isolation harness uses it to prove each attempt
 * really reaches the route it is filed under.
 */
export function matchRoute(method: string, pathname: string): { def: RouteDef; params: Record<string, string> } | null {
  const f = find(method, pathname);
  return f && { def: f.c.def, params: f.params };
}

/** The route a request matched, recorded for the error log. */
type Seen = { def?: RouteDef };

async function route(req: Request, env: Env, seen: Seen, ectx?: ExecutionContext): Promise<Response> {
  const url = new URL(req.url);
  const now = Date.now();
  const f = find(req.method, url.pathname);
  if (f) {
    seen.def = f.c.def;
    const ctx: Ctx = { req, env, url, params: f.params, now, route: f.c.def.id, ectx };
    const denied = await f.c.guard(ctx);
    if (denied) return denied;
    return f.c.def.handler(ctx);
  }
  if (req.method !== "GET" && req.method !== "HEAD") return notFound();
  const asset = await env.ASSETS.fetch(req);
  return asset.status === 404 ? notFound() : asset;
}

export async function dispatch(req: Request, env: Env, ectx: ExecutionContext): Promise<Response> {
  const seen: Seen = {};
  try {
    return withSecurityHeaders(await route(req, env, seen, ectx));
  } catch (err) {
    if (err instanceof HttpError) return withSecurityHeaders(json({ error: err.code }, err.status, err.headers));
    // The route id and pattern only, never the request path: paths carry ids (and query strings
    // codes), so neither is logged. An unmatched request (static assets) logs its method only.
    log("error", {
      method: req.method,
      route: seen.def?.id ?? null,
      pattern: seen.def?.pattern ?? null,
      message: err instanceof Error ? err.message : String(err),
    });
    return withSecurityHeaders(json({ error: "internal" }, 500));
  }
}
