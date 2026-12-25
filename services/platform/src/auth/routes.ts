// Sign-in and session routes R4-R8 (docs/reference/platform-api.md C7). Lifted from the remote
// gateway's login / callback / logout, with D1 in place of the Directory and two providers.
//
// R4 GET  /auth/:provider/login     public       302 to the provider; sets __Host-cvm_login (state)
// R5 GET  /auth/:provider/callback  public       login-cookie bound; 303 to next, or /welcome
// R6 POST /auth/logout              session-csrf form; 303 /
// R7 GET  /api/me                   session
// R8 POST /api/session/org          session-csrf {org_id}
//
// Logs and audit carry reasons only: never the state, code, ID token, session id or provider subject.
//
// Rate limits (owner ruling 2026-12-24: per person, with a per-IP flood guard, so a venue of crew
// behind one address can sign in together): R4 and R5 check AUTH_IP_LIMITER `ip:<ip>` (300/min,
// shared with R67) first; R5 then, right after the ID token is verified and before anything is
// written, AUTH_LIMITER `id:<HMAC of provider:subject>` (20/min per sign-in identity;
// signInLimitKey). R4 has no person yet. R6 is AUTH_LIMITER `out:<person>`.

import { audit, emailLabel, type AuditActor } from "../lib/audit";
import { constantTimeEquals, hmacHex, pkceChallenge, randomToken } from "../lib/crypto";
import { ipLimitKey, hostCookie, json, log, parseCookies, readJson, redirect } from "../lib/http";
import { overLimit } from "../lib/ratelimit";
import { defer, syncAfterAccept } from "../connect/sync";
import { applyEmailInvites } from "../orgs/invites";
import { myJoinRequests } from "../orgs/joinRequests";
import { messagePage } from "../pages/layout";
import { actingStopAudit } from "../platform/admin";
import { SSO_AUTHORIZE_PATH } from "../sso/clients";
import type { Ctx, RouteDef } from "../router";
import { maybeBootstrap } from "./bootstrap";
import { authorizationUrl, exchangeCode, OidcError, verifyIdToken } from "./oidc";
import { resolvePerson, type Identity } from "./people";
import { clientOf, isProviderId, providerConfigured, sessionKey, type ProviderId } from "./providers";
import {
  clearSessionCookie,
  COOKIE_VALUE_RE,
  createSession,
  endSession,
  LOGIN_COOKIE,
  LOGIN_TTL_MS,
  sessionHashOf,
  sessionOf,
  siteOrigin,
} from "./session";

const PROVIDER_LABEL: Record<ProviderId, string> = { google: "Google", microsoft: "Microsoft" };
const ORG_ID_RE = /^o_[A-Za-z0-9_-]{16}$/;

// ---- small helpers ----

function notFound(): Response {
  return json({ error: "not-found" }, 404);
}

/** A one-message page in the console shell (src/pages/layout.ts). No script. */
const page = messagePage;

function slowDown(extra: Record<string, string> = {}): Response {
  return page("Slow down", "Too many sign-in attempts. Wait a minute and try again.", { href: "/", label: "Back" }, 429, { "retry-after": "60", ...extra });
}

function notConfigured(p: ProviderId): Response {
  log("auth-not-configured", { provider: p });
  return page("Sign-in is not set up", `${PROVIDER_LABEL[p]} sign-in is not configured on this service yet.`, { href: "/", label: "Back" }, 503);
}

/**
 * Post-login destination (lifted). Only a same-origin path survives: no control characters,
 * whitespace or backslashes anywhere (browsers strip tabs/newlines and treat "\\" as "/", which
 * turns "/\t/evil.com" into "//evil.com"), it must start with a single "/", and it must still
 * resolve to this origin with a parsed path that is not protocol-relative. Anything else lands on "/".
 */
export function safeNext(value: string | null, origin: string): string {
  if (!value || value.length > 512) return "/";
  if (/[\u0000-\u0020\u007f-\u00a0\u1680\u2000-\u200f\u2028\u2029\u202f\u205f\u3000\ufeff\\]/.test(value)) return "/";
  if (!value.startsWith("/") || value.startsWith("//")) return "/";
  let u: URL;
  try {
    u = new URL(value, origin);
  } catch {
    return "/";
  }
  // Dot segments normalise: "/..//evil.com" and "/%2e%2e//evil.com" parse to the path "//evil.com",
  // which a browser reads as another host. Judge the parsed path, and return it, never the raw input.
  const path = u.pathname;
  if (u.origin !== new URL(origin).origin || path.startsWith("//") || path.startsWith("/\\") || path.startsWith("/auth/")) return "/";
  return path + u.search + u.hash;
}

/**
 * R5's per-person limiter key, from the verified identity alone (no D1 read or write):
 * `id:` + HMAC(SESSION_KEY, "limit:" + provider + ":" + subject). The same key on a first sign-in
 * and every later one, so a refused sign-in creates or updates nothing, and the subject never
 * appears in a key. One person signing in with both providers has a budget per provider.
 */
export async function signInLimitKey(key: string, p: ProviderId, subject: string): Promise<string> {
  return `id:${await hmacHex(key, `limit:${p}:${subject}`)}`;
}

function personActor(person_id: string, label: string | null): AuditActor {
  return { kind: "person", id: person_id, label };
}

// ---- R4 login ----

async function login(ctx: Ctx): Promise<Response> {
  const p = ctx.params.provider;
  if (!isProviderId(p)) return notFound();
  if (await overLimit(ctx.env.AUTH_IP_LIMITER, `ip:${ipLimitKey(ctx.req)}`)) return slowDown();
  if (!providerConfigured(ctx.env, p)) return notConfigured(p);
  const key = sessionKey(ctx.env) as string;
  const origin = siteOrigin(ctx.req, ctx.env);
  const state = randomToken(32);
  const nonce = randomToken(32);
  const verifier = randomToken(48);
  await ctx.env.DB.prepare("INSERT INTO login_states (state_hash, provider, verifier, nonce, return_to, expires_at) VALUES (?, ?, ?, ?, ?, ?)")
    .bind(await hmacHex(key, `login:${state}`), p, verifier, nonce, safeNext(ctx.url.searchParams.get("next"), origin), ctx.now + LOGIN_TTL_MS)
    .run();
  const location = authorizationUrl(p, {
    clientId: clientOf(ctx.env, p).id,
    redirectUri: `${origin}/auth/${p}/callback`,
    state,
    nonce,
    challenge: await pkceChallenge(verifier),
  });
  // The state cookie binds the callback to this browser (login CSRF).
  return redirect(location, 302, { "set-cookie": hostCookie(LOGIN_COOKIE, state, LOGIN_TTL_MS / 1000) });
}

// ---- R5 callback ----

type LoginState = { provider: string; verifier: string; nonce: string; return_to: string; expires_at: number };

async function callback(ctx: Ctx): Promise<Response> {
  const p = ctx.params.provider;
  if (!isProviderId(p)) return notFound();
  const { env, req, url, now } = ctx;
  const db = env.DB;
  if (await overLimit(env.AUTH_IP_LIMITER, `ip:${ipLimitKey(req)}`)) return slowDown();
  if (!providerConfigured(env, p)) return notConfigured(p);
  const key = sessionKey(env) as string;
  const clearLogin = hostCookie(LOGIN_COOKIE, "", 0);

  const failed = async (reason: string): Promise<Response> => {
    log("sign-in-failed", { provider: p, reason });
    await audit(db, { at: now, org_id: null, actor: { kind: "system", id: null, label: null }, action: "sign-in", target: p, outcome: "failed", detail: reason }).run();
    return page(
      "Sign-in didn't complete",
      `${PROVIDER_LABEL[p]} sign-in could not be completed. Please try again.`,
      { href: `/auth/${p}/login`, label: "Try again" },
      400,
      { "set-cookie": clearLogin },
    );
  };

  if (url.searchParams.has("error")) return failed("provider-error");
  const state = url.searchParams.get("state");
  const code = url.searchParams.get("code");
  if (!state || !code || !COOKIE_VALUE_RE.test(state) || code.length > 4096) return failed("missing-params");
  const cookieState = parseCookies(req).get(`__Host-${LOGIN_COOKIE}`);
  if (!cookieState || !(await constantTimeEquals(cookieState, state))) return failed("state-mismatch");

  // Single use: the row is deleted whether or not it is still valid.
  const pending = await db
    .prepare("DELETE FROM login_states WHERE state_hash = ? RETURNING provider, verifier, nonce, return_to, expires_at")
    .bind(await hmacHex(key, `login:${state}`))
    .first<LoginState>();
  if (!pending) return failed("state-unknown");
  if (pending.expires_at <= now) return failed("state-expired");
  if (pending.provider !== p) return failed("provider-mismatch");

  const client = clientOf(env, p);
  const redirectUri = `${siteOrigin(req, env)}/auth/${p}/callback`;
  let identity: Identity;
  try {
    const idToken = await exchangeCode(p, { code, verifier: pending.verifier, clientId: client.id, clientSecret: client.secret, redirectUri });
    const v = await verifyIdToken(p, idToken, { clientId: client.id, nonce: pending.nonce, nowMs: now });
    identity = { provider: p, ...v };
  } catch (err) {
    return failed(err instanceof OidcError ? err.reason : "oidc-error");
  }

  // Per person (the ID token has named them): 20 sign-ins a minute, whatever the address. Checked
  // before resolvePerson, so a refused sign-in writes no people, sign_ins or session row.
  if (await overLimit(env.AUTH_LIMITER, await signInLimitKey(key, p, identity.subject))) {
    log("sign-in-failed", { provider: p, reason: "rate-limited" });
    // Who it was, when the subject already names a person (a read only), for the audit row.
    const known = await db.prepare("SELECT person_id FROM sign_ins WHERE provider = ? AND subject = ?").bind(p, identity.subject).first<string>("person_id");
    const actor: AuditActor = known ? personActor(known, emailLabel(identity.email || null, identity.emailVerified)) : { kind: "system", id: null, label: null };
    await audit(db, { at: now, org_id: null, actor, action: "sign-in", target: known ?? p, outcome: "failed", detail: "rate-limited" }).run();
    return slowDown({ "set-cookie": clearLogin });
  }

  const resolved = await resolvePerson(db, identity, now);
  if ("denied" in resolved) {
    const row = resolved.person_id;
    log("sign-in-denied", { provider: p, reason: resolved.denied });
    await audit(db, { at: now, org_id: null, actor: personActor(row, emailLabel(identity.email || null, identity.emailVerified)), action: "sign-in", target: row, outcome: "denied", detail: resolved.denied }).run();
    return page(
      "You can't sign in",
      "This account can't sign in to CoreVideo. If you think that's a mistake, contact your organisation's admin.",
      { href: "/", label: "Back" },
      403,
      { "set-cookie": clearLogin },
    );
  }
  const person_id = resolved.person_id;
  await maybeBootstrap(db, env, person_id, identity, now);
  // Open email invites join at once, but only for a verified email: Google with email_verified.
  // A Microsoft email is never verified (Review Focus 1), whatever its claims say.
  const accepted = await applyEmailInvites(db, { id: person_id, email: identity.email || null }, identity.provider === "google" && identity.emailVerified, now);
  // Each accepted invite's shows are synced to Connect, best effort, after the response.
  if (accepted.length) await defer(ctx, Promise.all(accepted.map((a) => syncAfterAccept(env, a, now))).then(() => undefined));

  // Signing in again in this browser replaces its previous session (whoever it belonged to).
  const previous = await sessionHashOf(req, env);
  if (previous) await endSession(db, previous);

  const session = await createSession(db, env, person_id, now, [
    audit(db, { at: now, org_id: null, actor: personActor(person_id, emailLabel(identity.email || null, identity.emailVerified)), action: "sign-in", target: person_id, detail: p }),
  ]);
  log("sign-in", { provider: p, person: person_id });
  const h = new Headers();
  h.append("set-cookie", clearLogin);
  h.append("set-cookie", session.cookie);
  // A person with no organisation yet lands on /welcome, except on the way back to an SSO client's
  // authorize (R67), which finishes the client's sign-in instead.
  const toSso = pending.return_to.startsWith(`${SSO_AUTHORIZE_PATH}?`);
  return redirect(session.current_org || toSso ? pending.return_to : "/welcome", 303, h);
}

// ---- R6 logout ----

async function logout(ctx: Ctx): Promise<Response> {
  const s = sessionOf(ctx);
  if (await overLimit(ctx.env.AUTH_LIMITER, `out:${s.person.id}`)) return json({ error: "rate-limited" }, 429, { "retry-after": "60" });
  await ctx.env.DB.batch([
    ctx.env.DB.prepare("DELETE FROM sessions WHERE id_hash = ?").bind(s.hash),
    // Signing out while acting ends it: the acted-for org's log records the stop.
    ...actingStopAudit(ctx.env.DB, s, ctx.now),
    audit(ctx.env.DB, { at: ctx.now, org_id: null, actor: personActor(s.person.id, emailLabel(s.person.email, s.person.email_verified)), action: "sign-out", target: s.person.id }),
  ]);
  return redirect("/", 303, { "set-cookie": clearSessionCookie() });
}

// ---- R7 me ----

async function apiMe(ctx: Ctx): Promise<Response> {
  const s = sessionOf(ctx);
  const { results: orgs } = await ctx.env.DB.prepare(
    "SELECT o.id AS id, o.name AS name, m.org_role AS org_role FROM memberships m JOIN orgs o ON o.id = m.org_id WHERE m.person_id = ? AND m.status = 'active' AND o.status = 'active' ORDER BY o.name, o.id",
  )
    .bind(s.person.id)
    .all<{ id: string; name: string; org_role: string }>();
  return json({
    person: s.person,
    platform_roles: s.platform_roles,
    orgs,
    current_org: s.current_org,
    acting: s.acting,
    join_requests: await myJoinRequests(ctx.env.DB, s.person.id),
    csrf: s.csrf,
  });
}

// ---- R8 switch org ----

async function switchOrg(ctx: Ctx): Promise<Response> {
  const s = sessionOf(ctx);
  if (await overLimit(ctx.env.ADMIN_LIMITER, `p:${s.person.id}`)) return json({ error: "rate-limited" }, 429, { "retry-after": "60" });
  const body = await readJson(ctx.req);
  if (!body) return json({ error: "bad-json" }, 400);
  const org_id = body.org_id;
  if (typeof org_id !== "string" || !ORG_ID_RE.test(org_id)) return notFound();
  const db = ctx.env.DB;
  // Only an active membership of the caller's own, in an active org; the session and the
  // membership move together.
  const [updated] = await db.batch([
    db
      .prepare(
        "UPDATE sessions SET current_org = ?, acting = 0 WHERE id_hash = ? AND EXISTS (SELECT 1 FROM memberships m JOIN orgs o ON o.id = m.org_id WHERE m.org_id = ? AND m.person_id = ? AND m.status = 'active' AND o.status = 'active')",
      )
      .bind(org_id, s.hash, org_id, s.person.id),
    // Switching to one of your own orgs ends acting: the acted-for org's log records the stop.
    ...actingStopAudit(db, s, ctx.now),
    db
      .prepare("UPDATE memberships SET last_used_at = ? WHERE org_id = ? AND person_id = ? AND status = 'active' AND EXISTS (SELECT 1 FROM orgs WHERE id = ? AND status = 'active')")
      .bind(ctx.now, org_id, s.person.id, org_id),
  ]);
  if (updated.meta.changes !== 1) return notFound();
  return json({ current_org: org_id });
}

export const AUTH_ROUTES: RouteDef[] = [
  { id: "R4", method: "GET", pattern: "/auth/:provider/login", auth: "public", handler: login },
  { id: "R5", method: "GET", pattern: "/auth/:provider/callback", auth: "public", handler: callback },
  { id: "R6", method: "POST", pattern: "/auth/logout", auth: "session-csrf", handler: logout },
  { id: "R7", method: "GET", pattern: "/api/me", auth: "session", handler: apiMe },
  { id: "R8", method: "POST", pattern: "/api/session/org", auth: "session-csrf", handler: switchOrg },
];
