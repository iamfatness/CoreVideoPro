// The CONNECT binding (docs/reference/platform-api.md C8): the caller context Manage passes,
// one guarded call into ConnectAdmin, and the best-effort crew sync after platform changes.
//
// Manage reaches Connect only through `env.CONNECT` (Workers RPC to the ConnectAdmin entrypoint of
// corevideo-connect). A call that throws, times out, or answers anything outside the RpcResult
// contract is "unavailable"; a route then answers 503 connect-unavailable. Nothing here logs a
// call's arguments or answer (a guest link URL carries its code).

import { log } from "../lib/http";
import type { Ctx } from "../router";
import type { Caller, ConnectAdminApi, RpcResult } from "./adminApi";
import { crewOf, crewSnapshot, type CrewShow } from "./crew";

/** Route calls wait this long for Connect (startShow may place a show on a node). */
export const ROUTE_TIMEOUT_MS = 10_000;
/** Each sync call waits this long. */
export const SYNC_TIMEOUT_MS = 3_000;
/** Sync calls in flight at once. */
const SYNC_CONCURRENCY = 6;

/**
 * The org id a platform caller (Servers routes) carries. Reserved: Connect's caller parsing
 * requires `^o_[A-Za-z0-9_-]{16}$`, the same alphabet newId draws from, so no value can be outside
 * it structurally; a random org id equals this one with probability 2^-96. It is also harmless if
 * one did: the caller has org role `member` and never names that org's shows, and Connect's org
 * methods require owner or admin.
 */
export const PLATFORM_CALLER_ORG = "o_platform00000000";

const STATUSES: ReadonlySet<number> = new Set([400, 403, 404, 409, 503]);
const ERROR_CODE = /^[a-z0-9_-]{1,64}$/;

/** Why a call produced no RpcResult. */
export type Unavailable = { unavailable: "unbound" | "error" | "timeout" | "bad-answer" };

/**
 * Who is calling, as the platform authenticated them: on an org route the session's person, the
 * guarded org and their role in it (`admin` while a platform admin is acting, with acting true);
 * on a platform route the person with PLATFORM_CALLER_ORG and role `member`. `platform_roles` are
 * the person's, re-read on this request.
 */
export function callerOf(ctx: Ctx): Caller {
  const s = ctx.session;
  if (!s) throw new Error("callerOf on a route without a session");
  if (ctx.org) return { person_id: s.person.id, org_id: ctx.org.id, org_role: ctx.org.role, platform_roles: [...s.platform_roles], acting: ctx.org.acting };
  return { person_id: s.person.id, org_id: PLATFORM_CALLER_ORG, org_role: "member", platform_roles: [...s.platform_roles], acting: false };
}

/** The answer if it is an RpcResult as the contract defines it, else null. */
function checked<T>(v: unknown): RpcResult<T> | null {
  if (!v || typeof v !== "object") return null;
  const r = v as Record<string, unknown>;
  if (r.ok === true && "value" in r) return { ok: true, value: r.value as T };
  if (r.ok === false && typeof r.status === "number" && STATUSES.has(r.status) && typeof r.error === "string" && ERROR_CODE.test(r.error)) {
    return { ok: false, status: r.status as 400 | 403 | 404 | 409 | 503, error: r.error };
  }
  return null;
}

/** One ConnectAdmin call, bounded by `timeoutMs`. Never throws. */
export async function connectCall<T>(env: Env, timeoutMs: number, f: (api: ConnectAdminApi) => Promise<RpcResult<T>>): Promise<RpcResult<T> | Unavailable> {
  const api = (env as { CONNECT?: unknown }).CONNECT as ConnectAdminApi | undefined;
  if (!api) return { unavailable: "unbound" };
  let timer: ReturnType<typeof setTimeout> | undefined;
  const timeout = new Promise<Unavailable>((resolve) => {
    timer = setTimeout(() => resolve({ unavailable: "timeout" }), timeoutMs);
  });
  try {
    const answer = await Promise.race([
      f(api).then(
        (v) => checked<T>(v) ?? ({ unavailable: "bad-answer" } as Unavailable),
        () => ({ unavailable: "error" }) as Unavailable,
      ),
      timeout,
    ]);
    return answer;
  } catch {
    return { unavailable: "error" };
  } finally {
    if (timer !== undefined) clearTimeout(timer);
  }
}

/** Runs `work` after the response when the request has an ExecutionContext, else before it. */
export async function defer(ctx: Ctx, work: Promise<void>): Promise<void> {
  if (ctx.ectx) ctx.ectx.waitUntil(work);
  else await work;
}

function platformShow(s: CrewShow): CrewShow {
  return { id: s.id, org_id: s.org_id, name: s.name, slug: s.slug, archived: s.archived };
}

/**
 * Best effort: tells Connect the current crew (and name, slug, archived) of `show_ids` (or every
 * show) of `caller.org_id`, after a platform change has committed (memberships R16, R17, R22; show
 * R26). Never throws and never blocks the change: a failure is logged and the next Manage call
 * reconciles anyway, since every call carries the crew. Fails closed: when the crew cannot be read,
 * Connect is not called at all. A show Connect does not have answers 404, which is expected and
 * not logged. The first call that finds Connect unavailable stops the rest.
 */
export async function syncConnect(env: Env, caller: Caller, show_ids: string[] | "all"): Promise<void> {
  try {
    const snap = await crewSnapshot(env.DB, caller.org_id).catch(() => null);
    if (!snap) {
      log("connect-sync-failed", { reason: "crew-unreadable" });
      return;
    }
    const shows = show_ids === "all" ? snap.shows : snap.shows.filter((s) => show_ids.includes(s.id));
    let down: Unavailable["unavailable"] | null = null;
    let refused = 0;
    let next = 0;
    const worker = async () => {
      while (!down && next < shows.length) {
        const show = shows[next++];
        let crew;
        try {
          crew = crewOf(snap, show.id);
        } catch {
          log("connect-sync-failed", { reason: "crew-unreadable" });
          continue;
        }
        const r = await connectCall(env, SYNC_TIMEOUT_MS, (api) => api.syncCrew(caller, platformShow(show), crew));
        if ("unavailable" in r) down ??= r.unavailable;
        else if (!r.ok && r.status !== 404) refused++;
      }
    };
    await Promise.all(Array.from({ length: Math.min(SYNC_CONCURRENCY, shows.length) }, worker));
    if (down) log("connect-sync-failed", { reason: down, shows: shows.length });
    if (refused) log("connect-sync-refused", { shows: refused });
  } catch (e) {
    log("connect-sync-failed", { reason: "internal", message: e instanceof Error ? e.message : String(e) });
  }
}
