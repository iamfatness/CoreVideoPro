// CVP Remote gateway: Worker entry.
//   /                       landing (Sign in with Google, or the shows you can open)
//   /auth/login|callback|logout   Google OIDC (code + PKCE, state, nonce) and sessions
//   /admin, /admin/api/*    admin area (admins only; CSRF-checked POSTs)
//   /show/<showId>/*        that show's ShowRoom Durable Object (CVP + browser sockets, legacy admin API)
//   anything else           the remote web app in public/ (static assets)
// Every response carries the security headers in http.ts.

import { constantTimeEquals, hmacHex, pkceChallenge, randomToken } from "./crypto";
import {
  accountMayUseShow,
  DIRECTORY_NAME,
  displayName,
  SESSION_ABSOLUTE_MS,
  SHOW_ID_RE,
  type Actor,
  type SessionView,
} from "./directory";
import { clientIp, hostCookie, html, json, log, parseCookies, redirect, withSecurityHeaders } from "./http";
import { authorizationUrl, exchangeCode, OidcError, verifyGoogleIdToken } from "./oidc";
import { adminPage, deniedPage, landingPage, messagePage, privacyPage, signedOutPage, termsPage, type LandingShow } from "./pages";
import { IDENTITY_HEADER, type SessionIdentity } from "./show-room";

export { Directory } from "./directory";
export { ShowRoom } from "./show-room";

const ROUTE_RE = /^(cvp|client|invites|invites\/[A-Za-z0-9_-]{1,32}|health|provision)$/;
const SESSION_COOKIE = "cvp_session";
const LOGIN_COOKIE = "cvp_login";
const COOKIE_VALUE_RE = /^[A-Za-z0-9_-]{20,128}$/;
const MAX_ADMIN_BODY = 16 * 1024;

// ---- small helpers ----

function notFound(): Response {
  return json({ error: "not-found" }, 404);
}

function directory(env: Env) {
  return env.DIRECTORY.getByName(DIRECTORY_NAME);
}

function publicOrigin(env: Env): string {
  return (env.PUBLIC_ORIGIN || "").replace(/\/+$/, "");
}

/**
 * Origins registered on the Google OAuth client (authorized origins and <origin>/auth/callback
 * redirect URIs). The OAuth redirect URI follows the request's own origin only when it is one of
 * these (or PUBLIC_ORIGIN); anything else falls back to PUBLIC_ORIGIN, so a Host header can never
 * steer the redirect somewhere unregistered.
 */
export const OAUTH_ORIGINS = ["https://remote.corevideo.io", "http://localhost:8787"];

/** This request's origin if it is allow-listed, else PUBLIC_ORIGIN. */
function siteOrigin(request: Request, env: Env): string {
  const own = new URL(request.url).origin;
  if (own === publicOrigin(env) || OAUTH_ORIGINS.includes(own)) return own;
  return publicOrigin(env);
}

function sessionKey(env: Env): string | null {
  const k = env.SESSION_KEY;
  return typeof k === "string" && k.length >= 32 ? k : null;
}

function googleConfigured(env: Env): boolean {
  const id = env.GOOGLE_CLIENT_ID;
  return (
    typeof id === "string" && id.length > 0 && !id.startsWith("REPLACE") && typeof env.GOOGLE_CLIENT_SECRET === "string" &&
    env.GOOGLE_CLIENT_SECRET.length > 0 && sessionKey(env) !== null && publicOrigin(env).length > 0
  );
}

function bootstrapEmails(env: Env): string[] {
  return (env.BOOTSTRAP_ADMIN_EMAILS ?? "")
    .split(/[,\s]+/)
    .map((s) => s.trim().toLowerCase())
    .filter((s) => s.includes("@"));
}

/** true when the request is over its rate limit. Missing binding = no limit (logged once per call). */
async function overLimit(limiter: RateLimit | undefined, key: string): Promise<boolean> {
  if (!limiter) return false;
  const { success } = await limiter.limit({ key });
  return !success;
}

/** Only same-site relative paths survive as a post-login destination. */
function safeNext(value: string | null): string {
  if (!value || !value.startsWith("/") || value.startsWith("//") || value.startsWith("/\\") || value.length > 512) return "/";
  if (value.startsWith("/auth/")) return "/";
  return value;
}

/**
 * CSRF / cross-site WebSocket check: the browser's Origin must be this site. That is the request's
 * own origin (a victim's browser always reports the attacker page's origin, which differs) or the
 * site origin. Under `wrangler dev` both request.url and Origin are rewritten to the route host.
 */
function sameOrigin(request: Request, env: Env): boolean {
  const origin = request.headers.get("Origin");
  return origin !== null && (origin === new URL(request.url).origin || origin === siteOrigin(request, env));
}

type Session = { view: SessionView; hash: string; tag: string };

async function currentSession(request: Request, env: Env): Promise<Session | null> {
  const id = parseCookies(request).get(`__Host-${SESSION_COOKIE}`);
  const key = sessionKey(env);
  if (!id || !key || !COOKIE_VALUE_RE.test(id)) return null;
  const hash = await hmacHex(key, `session:${id}`);
  const view = await directory(env).getSession(hash);
  // The socket tag is a prefix of the keyed hash: enough to find this session's sockets, useless as a cookie.
  return view ? { view, hash, tag: hash.slice(0, 32) } : null;
}

/** Accepts a WebSocket and immediately closes it with an application code the remote pages understand. */
function closeSocket(code: number, reason: string): Response {
  const pair = new WebSocketPair();
  const [client, server] = Object.values(pair) as [WebSocket, WebSocket];
  server.accept();
  server.close(code, reason);
  return new Response(null, { status: 101, webSocket: client });
}

// ---- auth ----

async function login(request: Request, env: Env, url: URL): Promise<Response> {
  if (request.method !== "GET") return json({ error: "method-not-allowed" }, 405);
  if (await overLimit(env.AUTH_LIMITER, `ip:${clientIp(request)}`)) {
    return html(messagePage("Slow down", "Too many sign-in attempts. Wait a minute and try again."), 429);
  }
  if (!googleConfigured(env)) {
    log("auth-not-configured");
    return html(messagePage("Sign-in is not set up", "This gateway has no Google sign-in configuration yet."), 503);
  }
  const state = randomToken(32);
  const nonce = randomToken(32);
  const verifier = randomToken(48);
  const key = sessionKey(env) as string;
  await directory(env).saveLoginState(await hmacHex(key, `login:${state}`), verifier, nonce, safeNext(url.searchParams.get("next")));
  const location = authorizationUrl({
    clientId: env.GOOGLE_CLIENT_ID,
    redirectUri: `${siteOrigin(request, env)}/auth/callback`,
    state,
    nonce,
    challenge: await pkceChallenge(verifier),
  });
  // The state cookie binds the callback to this browser (login CSRF).
  return redirect(location, 302, { "set-cookie": hostCookie(LOGIN_COOKIE, state, 600) });
}

async function callback(request: Request, env: Env, url: URL): Promise<Response> {
  if (request.method !== "GET") return json({ error: "method-not-allowed" }, 405);
  if (await overLimit(env.AUTH_LIMITER, `ip:${clientIp(request)}`)) {
    return html(messagePage("Slow down", "Too many sign-in attempts. Wait a minute and try again."), 429);
  }
  if (!googleConfigured(env)) return html(messagePage("Sign-in is not set up", "This gateway has no Google sign-in configuration yet."), 503);

  const clearLogin = hostCookie(LOGIN_COOKIE, "", 0);
  const failed = async (reason: string, status = 400): Promise<Response> => {
    log("sign-in-failed", { reason });
    await directory(env).recordSignInFailure(reason);
    const h = new Headers({ "set-cookie": clearLogin });
    return html(messagePage("Sign-in didn't complete", "Google sign-in could not be completed. Please try again.", { href: "/auth/login", label: "Try again" }), status, h);
  };

  if (url.searchParams.has("error")) return failed("google-error");
  const state = url.searchParams.get("state");
  const code = url.searchParams.get("code");
  if (!state || !code || !COOKIE_VALUE_RE.test(state) || code.length > 2048) return failed("missing-params");
  const cookieState = parseCookies(request).get(`__Host-${LOGIN_COOKIE}`);
  if (!cookieState || !(await constantTimeEquals(cookieState, state))) return failed("state-mismatch");

  const key = sessionKey(env) as string;
  const pending = await directory(env).takeLoginState(await hmacHex(key, `login:${state}`));
  if (!pending) return failed("state-expired");

  let identity;
  try {
    const idToken = await exchangeCode({
      code,
      verifier: pending.verifier,
      clientId: env.GOOGLE_CLIENT_ID,
      clientSecret: env.GOOGLE_CLIENT_SECRET,
      redirectUri: `${siteOrigin(request, env)}/auth/callback`,
    });
    identity = await verifyGoogleIdToken(idToken, { clientId: env.GOOGLE_CLIENT_ID, nonce: pending.nonce });
  } catch (err) {
    return failed(err instanceof OidcError ? err.reason : "oidc-error");
  }

  const sessionId = randomToken(32);
  const result = await directory(env).completeSignIn({
    sub: identity.sub,
    email: identity.email,
    name: identity.name,
    sessionHash: await hmacHex(key, `session:${sessionId}`),
    csrf: randomToken(24),
    bootstrap: bootstrapEmails(env),
  });
  if (!result.ok) {
    log("sign-in-denied", { reason: result.reason });
    return html(deniedPage(), 403, { "set-cookie": clearLogin });
  }
  log("sign-in", { accountId: result.account.id });
  const h = new Headers();
  h.append("set-cookie", clearLogin);
  h.append("set-cookie", hostCookie(SESSION_COOKIE, sessionId, Math.floor(SESSION_ABSOLUTE_MS / 1000)));
  return redirect(pending.returnTo, 303, h);
}

async function logout(request: Request, env: Env): Promise<Response> {
  if (request.method !== "POST") return json({ error: "method-not-allowed" }, 405);
  if (await overLimit(env.AUTH_LIMITER, `ip:${clientIp(request)}`)) return json({ error: "rate-limited" }, 429);
  if (!sameOrigin(request, env)) return json({ error: "bad-origin" }, 403);
  const s = await currentSession(request, env);
  if (s) {
    const len = Number(request.headers.get("content-length") ?? "0");
    const form = len > 0 && len <= 4096 ? await request.formData().catch(() => null) : null;
    const csrf = form?.get("csrf");
    if (typeof csrf !== "string" || !(await constantTimeEquals(csrf, s.view.csrf))) return json({ error: "csrf" }, 403);
    await directory(env).endSession(s.hash, `sess:${s.tag}`);
  }
  return redirect("/", 303, { "set-cookie": hostCookie(SESSION_COOKIE, "", 0) });
}

// ---- pages ----

async function landing(request: Request, env: Env): Promise<Response> {
  if (request.method !== "GET" && request.method !== "HEAD") return json({ error: "method-not-allowed" }, 405);
  const s = await currentSession(request, env);
  if (!s) return html(signedOutPage());
  const account = s.view.account;
  const shows = (await directory(env).listShows()).filter((sh) => accountMayUseShow(account, sh.id)).slice(0, 100);
  const withLink: LandingShow[] = await Promise.all(
    shows.map(async (sh) => {
      try {
        const st = await env.SHOW_ROOM.getByName(sh.id).status();
        return { id: sh.id, name: sh.name, cvp: st.cvp };
      } catch {
        return { id: sh.id, name: sh.name, cvp: "unknown" as const };
      }
    }),
  );
  return html(landingPage(account, s.view.csrf, withLink));
}

async function admin(request: Request, env: Env): Promise<Response> {
  if (request.method !== "GET" && request.method !== "HEAD") return json({ error: "method-not-allowed" }, 405);
  const s = await currentSession(request, env);
  if (!s) return redirect("/auth/login?next=%2Fadmin", 303);
  if (!s.view.account.admin) return html(messagePage("Admins only", "Your account can open shows but not the admin area."), 403);
  return html(adminPage(s.view.account, s.view.csrf));
}

// ---- admin API ----

function inviteUrl(origin: string, showId: string, role: string, token: string): string {
  const page = role === "a1" || role === "a2" ? "a1" : "td";
  return `${origin}/${page}?${new URLSearchParams({ show: showId, invite: token })}`;
}

function result<T extends { ok: boolean }>(r: T | { ok: false; error: string; status?: number }, status = 200): Response {
  if (!r.ok) {
    const f = r as { error: string; status?: number };
    return json({ error: f.error }, f.status ?? 400);
  }
  return json(r, status);
}

async function adminApi(request: Request, env: Env, url: URL): Promise<Response> {
  const s = await currentSession(request, env);
  if (!s) return json({ error: "sign-in-required" }, 401);
  const account = s.view.account;
  if (!account.admin) return json({ error: "forbidden" }, 403);

  const method = request.method;
  let body: Record<string, unknown> = {};
  if (method === "POST") {
    if (!sameOrigin(request, env)) return json({ error: "bad-origin" }, 403);
    const token = request.headers.get("x-csrf-token");
    if (!token || !(await constantTimeEquals(token, s.view.csrf))) return json({ error: "csrf" }, 403);
    if (await overLimit(env.ADMIN_LIMITER, `acct:${account.id}`)) return json({ error: "rate-limited" }, 429);
    const len = Number(request.headers.get("content-length") ?? "0");
    if (len > MAX_ADMIN_BODY) return json({ error: "too-large" }, 413);
    if (len > 0) {
      if (!request.headers.get("content-type")?.includes("application/json")) return json({ error: "expected-json" }, 415);
      const text = await request.text();
      if (text.length > MAX_ADMIN_BODY) return json({ error: "too-large" }, 413);
      try {
        const parsed = JSON.parse(text) as unknown;
        if (!parsed || typeof parsed !== "object" || Array.isArray(parsed)) return json({ error: "bad-json" }, 400);
        body = parsed as Record<string, unknown>;
      } catch {
        return json({ error: "bad-json" }, 400);
      }
    }
  } else if (method !== "GET") {
    return json({ error: "method-not-allowed" }, 405);
  }

  const actor: Actor = { id: account.id, email: account.email };
  const dir = directory(env);
  const parts = url.pathname.slice("/admin/api/".length).split("/").filter(Boolean);
  const [res, id, sub] = parts;
  const route = `${method} ${res ?? ""}${id !== undefined ? "/:id" : ""}${sub ? `/${sub}` : ""}`;
  if (id !== undefined && !/^[A-Za-z0-9_-]{1,64}$/.test(id)) return notFound();
  if (parts.length > 3) return notFound();

  switch (route) {
    case "GET people":
      return json({ people: await dir.listAccounts(), me: account.id });
    case "POST people":
      return result(await dir.addAccount(actor, body), 201);
    case "POST people/:id":
      return result(await dir.updateAccount(actor, id, body));
    case "POST people/:id/remove":
      return result(await dir.removeAccount(actor, id));

    case "GET shows": {
      const shows = await dir.listShows();
      const out = await Promise.all(
        shows.map(async (sh) => {
          try {
            return { ...sh, ...(await env.SHOW_ROOM.getByName(sh.id).status()) };
          } catch {
            return { ...sh, provisioned: false, cvp: "unknown", clients: [] };
          }
        }),
      );
      return json({ shows: out });
    }
    case "POST shows":
      return result(await dir.createShow(actor, body.id, body.name), 201);
    case "POST shows/:id/rotate":
      return result(await dir.rotateShowSecret(actor, id));
    case "POST shows/:id/kick":
      return result(await dir.kick(actor, id, body.connId));

    case "GET invites": {
      const invites = await dir.listInvites();
      const byShow = new Map<string, string[]>();
      for (const i of invites) {
        if (i.revokedAt === null && i.expiresAt > Date.now()) byShow.set(i.showId, [...(byShow.get(i.showId) ?? []), i.id]);
      }
      const counts: Record<string, number> = {};
      await Promise.all(
        [...byShow].map(async ([showId, ids]) => {
          try {
            Object.assign(counts, await env.SHOW_ROOM.getByName(showId).inviteConnections(ids));
          } catch {
            /* show unreachable: no counts */
          }
        }),
      );
      return json({ invites: invites.map((i) => ({ ...i, connected: counts[i.id] ?? 0 })) });
    }
    case "POST invites": {
      const r = await dir.mintInvite(actor, body);
      if (!r.ok) return result(r);
      return json({ invite: r.invite, url: inviteUrl(siteOrigin(request, env), r.invite.showId, r.invite.role, r.token) }, 201);
    }
    case "POST invites/:id/revoke":
      return result(await dir.revokeInvite(actor, id));

    case "GET audit": {
      const before = Number(url.searchParams.get("before") ?? "") || null;
      const limit = Number(url.searchParams.get("limit") ?? "50") || 50;
      return json(await dir.listAudit(before, limit));
    }
    default:
      return notFound();
  }
}

// ---- show routes ----

async function showRoute(request: Request, env: Env, url: URL): Promise<Response> {
  const m = /^\/show\/([^/]+)\/(.+)$/.exec(url.pathname);
  if (!m) return notFound();
  let showId: string;
  try {
    showId = decodeURIComponent(m[1]);
  } catch {
    return notFound();
  }
  const route = m[2];
  if (!SHOW_ID_RE.test(showId) || !ROUTE_RE.test(route)) return notFound();

  // Identity travels in x-cvp-* headers we set here; anything a client sent under that prefix is dropped.
  const headers = new Headers(request.headers);
  for (const k of [...headers.keys()]) if (k.toLowerCase().startsWith("x-cvp-")) headers.delete(k);
  headers.set("x-cvp-show-id", showId);
  headers.set("x-cvp-route", route);

  if (route === "client" && !url.searchParams.has("invite")) {
    // Signed-in browser (same-origin page; the session cookie rides on the upgrade).
    if (request.headers.get("Upgrade")?.toLowerCase() !== "websocket") return json({ error: "expected-websocket" }, 426);
    // Neither a browser (no Origin) nor signed in (no cookie): the plain 401 every non-browser caller got before.
    if (!request.headers.has("Origin") && !parseCookies(request).has(`__Host-${SESSION_COOKIE}`)) return json({ error: "unauthorized" }, 401);
    if (!sameOrigin(request, env)) return json({ error: "bad-origin" }, 403); // cross-site WebSocket hijacking
    const s = await currentSession(request, env);
    if (!s) return closeSocket(4401, "sign-in-required");
    const account = s.view.account;
    if (!accountMayUseShow(account, showId) || !(await directory(env).hasShow(showId))) {
      log("client-show-denied", { showId, accountId: account.id });
      return closeSocket(4403, "not-allowed");
    }
    const identity: SessionIdentity = {
      accountId: account.id,
      name: displayName(account),
      role: account.role,
      expiresAt: s.view.expiresAt,
      sessionTag: s.tag,
    };
    headers.set(IDENTITY_HEADER, JSON.stringify(identity));
  }

  const res = await env.SHOW_ROOM.getByName(showId).fetch(new Request(request, { headers }));
  if (route === "provision" && res.status === 201) await directory(env).registerShow(showId);
  return res;
}

// ---- entry ----

async function route(request: Request, env: Env): Promise<Response> {
  const url = new URL(request.url);
  const path = url.pathname;
  if (path.startsWith("/show/")) return showRoute(request, env, url);
  if (path === "/auth/login") return login(request, env, url);
  if (path === "/auth/callback") return callback(request, env, url);
  if (path === "/auth/logout") return logout(request, env);
  if (path === "/") return landing(request, env);
  if (path === "/admin" || path === "/admin/") return admin(request, env);
  if (path === "/privacy" || path === "/terms") {
    if (request.method !== "GET" && request.method !== "HEAD") return json({ error: "method-not-allowed" }, 405);
    return html(path === "/privacy" ? privacyPage() : termsPage());
  }
  if (path.startsWith("/admin/api/")) return adminApi(request, env, url);
  if (path.startsWith("/auth/") || path.startsWith("/admin/")) return notFound();
  return env.ASSETS.fetch(request);
}

export default {
  async fetch(request: Request, env: Env): Promise<Response> {
    try {
      return withSecurityHeaders(await route(request, env));
    } catch (err) {
      log("error", { path: new URL(request.url).pathname, message: err instanceof Error ? err.message : String(err) });
      return withSecurityHeaders(json({ error: "internal" }, 500));
    }
  },
} satisfies ExportedHandler<Env>;
