// Browser sessions (lifted from the remote gateway's Directory sessions, stored in D1).
//
// Cookie `__Host-cvm_session` holds a random 256-bit id. D1 keeps only HMAC-SHA256(SESSION_KEY,
// "session:" + id), so a copy of the database cannot be replayed as a cookie. A session ends after
// 12 h idle or 7 days, when its person is suspended, or at sign-out. Every POST on a session needs
// this site's Origin and the session's CSRF token (`x-csrf-token` header for JSON, `csrf` field for
// forms). Nothing here logs or audits the session id, its hash or the CSRF token.

import { constantTimeEquals, hmacHex, randomToken } from "../lib/crypto";
import { hostCookie, json, parseCookies } from "../lib/http";
import type { Ctx, Guard } from "../router";
import { sessionKey } from "./providers";

export const SESSION_IDLE_MS = 12 * 3600_000;
export const SESSION_ABSOLUTE_MS = 7 * 24 * 3600_000;
/** A sign-in (state + nonce + PKCE verifier) must complete within this. */
export const LOGIN_TTL_MS = 10 * 60_000;
/** last_seen_at is written at most this often per session. */
const TOUCH_EVERY_MS = 5 * 60_000;

/** Cookie names without the `__Host-` prefix that hostCookie adds. */
export const SESSION_COOKIE = "cvm_session";
export const LOGIN_COOKIE = "cvm_login";
export const COOKIE_VALUE_RE = /^[A-Za-z0-9_-]{20,128}$/;
/** Largest form body read for a `csrf` field. */
const MAX_FORM_BYTES = 4096;

/**
 * Origins registered on the OAuth clients (authorized redirect URIs `<origin>/auth/<provider>/callback`).
 * The redirect follows the request's own origin only when it is one of these (or PUBLIC_ORIGIN);
 * anything else falls back to PUBLIC_ORIGIN, so a Host header cannot steer it.
 */
export const OAUTH_ORIGINS = ["https://manage.corevideo.io"];
/**
 * Followed only when ALLOW_DEV_ORIGINS is "1" (.dev.vars, tests). Off in production, so a
 * production client never needs an http:// redirect URI; register it on a separate dev client.
 */
export const DEV_OAUTH_ORIGINS = ["http://localhost:8788"];

export function publicOrigin(env: Env): string {
  // Trim trailing slashes without a regex (CodeQL js/polynomial-redos).
  const origin = env.PUBLIC_ORIGIN || "";
  let end = origin.length;
  while (end > 0 && origin.charCodeAt(end - 1) === 47 /* "/" */) end--;
  return origin.slice(0, end);
}

/** This request's origin if it is allow-listed, else PUBLIC_ORIGIN. */
export function siteOrigin(req: Request, env: Env): string {
  const own = new URL(req.url).origin;
  if (own === publicOrigin(env) || OAUTH_ORIGINS.includes(own)) return own;
  if (env.ALLOW_DEV_ORIGINS === "1" && DEV_OAUTH_ORIGINS.includes(own)) return own;
  return publicOrigin(env);
}

/** CSRF origin check: the browser's Origin header must be this site. */
export function sameOrigin(req: Request, env: Env): boolean {
  const origin = req.headers.get("Origin");
  return origin !== null && origin === siteOrigin(req, env);
}

export type SessionCtx = {
  /** HMAC of the session id: the row key. Never logged, audited or returned. */
  hash: string;
  /** email_verified: Google with email_verified only; a Microsoft email never is. */
  person: { id: string; email: string | null; email_verified: boolean; name: string };
  csrf: string;
  current_org: string | null;
  acting: boolean;
  platform_roles: string[];
};

type Row = {
  person_id: string;
  current_org: string | null;
  acting: number;
  csrf: string;
  last_seen_at: number;
  expires_at: number;
  email: string | null;
  email_verified: number;
  name: string;
  status: string;
  roles: string | null;
  member: number;
};

async function hashOf(key: string, id: string): Promise<string> {
  return hmacHex(key, `session:${id}`);
}

/** The session id from the cookie (shape-checked), or null. */
function cookieId(req: Request): string | null {
  const id = parseCookies(req).get(`__Host-${SESSION_COOKIE}`);
  return id && COOKIE_VALUE_RE.test(id) ? id : null;
}

/** The hash of the session cookie on this request (for ending a previous session), or null. */
export async function sessionHashOf(req: Request, env: Env): Promise<string | null> {
  const id = cookieId(req);
  const key = sessionKey(env);
  return id && key ? hashOf(key, id) : null;
}

/**
 * The live session on this request, or null. Deletes an expired session or one whose person is no
 * longer active. Clears the current org when the membership behind it, or its organisation, is no
 * longer active (or, when acting, when the person no longer holds platform_admin), as the org
 * guards do.
 */
export async function getSession(ctx: Ctx): Promise<SessionCtx | null> {
  const hash = await sessionHashOf(ctx.req, ctx.env);
  if (!hash) return null;
  const db = ctx.env.DB;
  const row = await db
    .prepare(
      `SELECT s.person_id, s.current_org, s.acting, s.csrf, s.last_seen_at, s.expires_at, p.email, p.email_verified, p.name, p.status,
        (SELECT group_concat(r.role) FROM platform_roles r WHERE r.person_id = s.person_id) AS roles,
        EXISTS (SELECT 1 FROM memberships m JOIN orgs o ON o.id = m.org_id WHERE m.org_id = s.current_org AND m.person_id = s.person_id AND m.status = 'active' AND o.status = 'active') AS member
       FROM sessions s JOIN people p ON p.id = s.person_id WHERE s.id_hash = ?`,
    )
    .bind(hash)
    .first<Row>();
  if (!row) return null;
  const now = ctx.now;
  if (row.expires_at <= now || row.last_seen_at + SESSION_IDLE_MS <= now || row.status !== "active") {
    await endSession(db, hash);
    return null;
  }
  const platform_roles = (row.roles ? row.roles.split(",") : []).sort();
  let current_org = row.current_org;
  let acting = row.acting === 1;
  const lost = current_org !== null && (acting ? !platform_roles.includes("platform_admin") : row.member !== 1);
  if (lost) {
    current_org = null;
    acting = false;
  }
  if (lost || now - row.last_seen_at > TOUCH_EVERY_MS) {
    await db
      .prepare("UPDATE sessions SET last_seen_at = ?, current_org = ?, acting = ? WHERE id_hash = ?")
      .bind(now, current_org, acting ? 1 : 0, hash)
      .run();
  }
  return { hash, person: { id: row.person_id, email: row.email, email_verified: row.email_verified === 1, name: row.name }, csrf: row.csrf, current_org, acting, platform_roles };
}

/**
 * A new session for `person_id`, opened on their most recently used active membership in an active
 * organisation (or none).
 * `extra` statements (the sign-in audit row) are written in the same batch.
 */
export async function createSession(
  db: D1Database,
  env: Env,
  person_id: string,
  now: number,
  extra: D1PreparedStatement[] = [],
): Promise<{ cookie: string; current_org: string | null }> {
  const key = sessionKey(env);
  if (!key) throw new Error("SESSION_KEY is not configured");
  const current_org = await db
    .prepare(
      `SELECT m.org_id FROM memberships m JOIN orgs o ON o.id = m.org_id WHERE m.person_id = ? AND m.status = 'active' AND o.status = 'active'
       ORDER BY m.last_used_at IS NULL, m.last_used_at DESC, m.created_at DESC, m.org_id LIMIT 1`,
    )
    .bind(person_id)
    .first<string>("org_id");
  const id = randomToken(32);
  const statements = [
    db
      .prepare("INSERT INTO sessions (id_hash, person_id, current_org, acting, csrf, created_at, last_seen_at, expires_at) VALUES (?, ?, ?, 0, ?, ?, ?, ?)")
      .bind(await hashOf(key, id), person_id, current_org, randomToken(32), now, now, now + SESSION_ABSOLUTE_MS),
    ...extra,
  ];
  if (current_org) {
    statements.push(db.prepare("UPDATE memberships SET last_used_at = ? WHERE org_id = ? AND person_id = ?").bind(now, current_org, person_id));
  }
  await db.batch(statements);
  return { cookie: hostCookie(SESSION_COOKIE, id, Math.floor(SESSION_ABSOLUTE_MS / 1000)), current_org };
}

export async function endSession(db: D1Database, hash: string): Promise<void> {
  await db.prepare("DELETE FROM sessions WHERE id_hash = ?").bind(hash).run();
}

/** Set-Cookie value that deletes the session cookie. */
export function clearSessionCookie(): string {
  return hostCookie(SESSION_COOKIE, "", 0);
}

/** The guarded session on a route whose auth kind is `session` or `session-csrf`. */
export function sessionOf(ctx: Ctx): SessionCtx {
  if (!ctx.session) throw new Error("route has no session guard");
  return ctx.session;
}

/** The CSRF token the request presents: `x-csrf-token`, else a form's `csrf` field. */
async function presentedCsrf(req: Request): Promise<string | null> {
  const header = req.headers.get("x-csrf-token");
  if (header !== null) return header;
  const type = req.headers.get("content-type") ?? "";
  if (!type.startsWith("application/x-www-form-urlencoded") && !type.startsWith("multipart/form-data")) return null;
  // Browsers send a Content-Length with a form; anything unsized or large is refused unread.
  const len = Number(req.headers.get("content-length") ?? "NaN");
  if (!Number.isInteger(len) || len <= 0 || len > MAX_FORM_BYTES) return null;
  // The handler may still read the body, so the guard reads a copy.
  const form = await req
    .clone()
    .formData()
    .catch(() => null);
  const v = form?.get("csrf");
  return typeof v === "string" ? v : null;
}

/** Origin and CSRF check for a session request; null when it passes. */
export async function checkCsrf(ctx: Ctx, s: SessionCtx): Promise<Response | null> {
  if (!sameOrigin(ctx.req, ctx.env)) return json({ error: "bad-origin" }, 403);
  const token = await presentedCsrf(ctx.req);
  if (!token || !(await constantTimeEquals(token, s.csrf))) return json({ error: "csrf" }, 403);
  return null;
}

/** `session`: a signed-in person (401 otherwise). */
export const sessionGuard: Guard = async (ctx) => {
  const s = await getSession(ctx);
  if (!s) return json({ error: "sign-in-required" }, 401);
  ctx.session = s;
  return null;
};

/** `session-csrf`: a signed-in person, this site's Origin and the session's CSRF token. */
export const sessionCsrfGuard: Guard = async (ctx) => {
  const s = await getSession(ctx);
  if (!s) return json({ error: "sign-in-required" }, 401);
  const refused = await checkCsrf(ctx, s);
  if (refused) return refused;
  ctx.session = s;
  return null;
};
