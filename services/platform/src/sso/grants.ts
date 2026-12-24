// SSO grants and person access tokens for web surfaces (docs/reference/platform-api.md C9; platform
// addendum 2026-12-24). Reached only over the PlatformSso service binding (src/sso/entrypoint.ts),
// never over HTTP. Errors are values (`invalid_request`, `invalid_grant`); a throw means the
// platform is unavailable (D1 down, signing keys missing).
//
// ssoRedeem, in order:
//  1. Shape: `client` a registered client (own keys only), `code` 43 base64url characters, `verifier`
//     `^[A-Za-z0-9_-]{43,128}$`, `redirect_uri` a string. Otherwise `invalid_request` (the code row
//     is not touched). Signing keys loaded (missing: throw, before any code is spent).
//  2. One statement deletes and returns the code row of that hash AND that client (DELETE ...
//     RETURNING): single use even when a later check fails, and two concurrent redemptions cannot
//     both see it. A code of another client is not this client's row: it is left alone for its own
//     client, and this caller gets `invalid_grant`.
//  3. Then, on the row: not expired; `redirect_uri` string-equal to the row's and to the client's;
//     `pkceChallenge(verifier)` equal to the stored challenge (constant time); the person active.
//     Any failure: `invalid_grant`, audited `sso.redeem` failed with the reason only.
//  4. Tokens for the person's own memberships (personOrgTokens), then one batch inserts the grant
//     (32 random bytes, stored only as grantHash) and the `sign-in` audit row (detail `sso:<client>`).
//
// ssoAccess: shape as above (`grant` 43 characters). One conditional UPDATE touches `last_used_at`
// only for the row of that hash AND that client that is within 12 h idle and 7 days absolute and
// whose person is active. When nothing was touched, the row of that client (if any) is deleted and
// the answer is `invalid_grant`, audited `sso.access` with the reason (`unknown-grant`, `expired`,
// `idle`, `person-not-active`). A grant of another client is never touched or deleted.
//
// ssoRevoke: shape as above; deletes the row of that hash AND that client; audited `sso.revoke`
// (ok, or failed `unknown-grant` with `invalid_grant`).
//
// Grants are per person: an acting platform admin's grant covers only their own memberships (R67
// binds the code to the session's own person; acting is never consulted). Logs and audit rows never
// carry the code, grant, verifier, challenge, a token or any hash of them.

import { sessionKey } from "../auth/providers";
import { audit, emailLabel, type AuditActor } from "../lib/audit";
import { constantTimeEquals, hmacHex, pkceChallenge, randomToken } from "../lib/crypto";
import { log } from "../lib/http";
import { parseProducts, parseShows } from "../orgs/memberships";
import { issuePersonAccessToken } from "../tokens/issue";
import { loadSigningKeys, type SigningKeys } from "../tokens/keys";
import { codeHash } from "./authorize";
import { ssoClient } from "./clients";
import {
  SSO_GRANT_ABSOLUTE_S,
  SSO_GRANT_IDLE_S,
  SSO_MAX_ORGS,
  type SsoAccess,
  type SsoClientId,
  type SsoGrantArgs,
  type SsoGranted,
  type SsoOrgToken,
  type SsoRedeemArgs,
  type SsoResult,
} from "./ssoApi";

const SECRET_RE = /^[A-Za-z0-9_-]{43}$/;
const VERIFIER_RE = /^[A-Za-z0-9_-]{43,128}$/;
const IDLE_MS = SSO_GRANT_IDLE_S * 1000;
const ABSOLUTE_MS = SSO_GRANT_ABSOLUTE_S * 1000;
/** A redirect URI longer than this is not a registered one; refused as a malformed request. */
const MAX_REDIRECT_URI = 2048;

const INVALID_REQUEST = { ok: false, error: "invalid_request" } as const;
const INVALID_GRANT = { ok: false, error: "invalid_grant" } as const;

/** The stored form of a grant: HMAC-SHA256(SESSION_KEY, "sso-grant:" + grant), lowercase hex. */
export async function grantHash(env: Env, grant: string): Promise<string> {
  const key = sessionKey(env);
  if (!key) throw new Error("SESSION_KEY is not configured");
  return hmacHex(key, `sso-grant:${grant}`);
}

const toS = (ms: number) => Math.floor(ms / 1000);
const SYSTEM: AuditActor = { kind: "system", id: null, label: null };

type PersonRow = { id: string; name: string; email: string | null; email_verified: number; status: string };

function personActor(p: PersonRow): AuditActor {
  return { kind: "person", id: p.id, label: emailLabel(p.email, p.email_verified === 1) };
}

async function readPerson(db: D1Database, id: string): Promise<PersonRow | null> {
  return db.prepare("SELECT id, name, email, email_verified, status FROM people WHERE id = ?").bind(id).first<PersonRow>();
}

/** A plain object (not null, not an array) whose own string members are read; anything else is null. */
function record(a: unknown): Record<string, unknown> | null {
  return typeof a === "object" && a !== null && !Array.isArray(a) ? (a as Record<string, unknown>) : null;
}

/** The registered client named by `a.client`, or null. */
function clientOf(a: Record<string, unknown>): { id: SsoClientId; c: NonNullable<ReturnType<typeof ssoClient>> } | null {
  if (typeof a.client !== "string") return null;
  const c = ssoClient(a.client);
  return c ? { id: a.client as SsoClientId, c } : null;
}

async function refuse(db: D1Database, now: number, action: string, client: string, reason: string, actor: AuditActor = SYSTEM): Promise<typeof INVALID_GRANT> {
  log(`${action}-refused`, { client, reason });
  await audit(db, { at: now, org_id: null, actor, action, target: client, outcome: "failed", detail: reason }).run();
  return INVALID_GRANT;
}

async function keysOrThrow(env: Env): Promise<SigningKeys> {
  const keys = await loadSigningKeys(env);
  if (!keys) throw new Error("not-configured");
  return keys;
}

type MembershipRow = { org_id: string; org_name: string; org_role: string; crew_role: string | null; products: string; shows: string | null };

/**
 * The membership's products and shows read with the platform's own parsers (src/orgs/memberships.ts:
 * products a duplicate-free subset of the known products, shows null or a duplicate-free list of
 * show ids), so a token never carries a value the membership routes would refuse. null when either
 * cannot be read.
 */
function readMembership(m: MembershipRow): { products: string[]; shows: string[] | "*" } | null {
  try {
    const products = parseProducts(JSON.parse(m.products) as unknown);
    const shows = m.shows === null ? null : parseShows(JSON.parse(m.shows) as unknown);
    return { products, shows: shows ?? "*" };
  } catch {
    return null;
  }
}

/**
 * One person access token per organisation for `client`: the person's active memberships in active
 * organisations whose products include every product of the client, most recently used first (then
 * by org id), at most SSO_MAX_ORGS. `product` = membership products ∩ client products; `roles` =
 * [org_role] plus crew_role when set; `shows` = the allow-list, or "*". A membership whose products
 * or shows cannot be read is skipped (logged `sso-membership-unreadable`, without ids).
 */
export async function personOrgTokens(env: Env, person_id: string, client: SsoClientId, nowMs: number, keys?: SigningKeys): Promise<SsoOrgToken[]> {
  const c = ssoClient(client);
  if (!c) throw new Error("unknown SSO client");
  const k = keys ?? (await keysOrThrow(env));
  const { results } = await env.DB.prepare(
    `SELECT m.org_id AS org_id, o.name AS org_name, m.org_role AS org_role, m.crew_role AS crew_role, m.products AS products, m.shows AS shows
     FROM memberships m JOIN orgs o ON o.id = m.org_id
     WHERE m.person_id = ? AND m.status = 'active' AND o.status = 'active'
     ORDER BY m.last_used_at DESC, m.org_id`,
  )
    .bind(person_id)
    .all<MembershipRow>();
  const nowS = toS(nowMs);
  const out: SsoOrgToken[] = [];
  for (const m of results) {
    if (out.length >= SSO_MAX_ORGS) break;
    const read = readMembership(m);
    if (!read) {
      log("sso-membership-unreadable", { client });
      continue;
    }
    const { products, shows } = read;
    if (!c.products.every((p) => products.includes(p))) continue;
    const narrowed = c.products.filter((p) => products.includes(p));
    const roles = m.crew_role ? [m.org_role, m.crew_role] : [m.org_role];
    const t = await issuePersonAccessToken(k, { person_id, org_id: m.org_id, products: narrowed, roles, shows }, nowS);
    out.push({ org_id: m.org_id, org_name: m.org_name, token: t.token, exp: t.exp });
  }
  return out;
}

export async function ssoRedeem(env: Env, a: SsoRedeemArgs, nowMs: number): Promise<SsoResult<SsoGranted>> {
  const db = env.DB;
  const r = record(a);
  const cl = r && clientOf(r);
  if (
    !r ||
    !cl ||
    typeof r.code !== "string" ||
    !SECRET_RE.test(r.code) ||
    typeof r.verifier !== "string" ||
    !VERIFIER_RE.test(r.verifier) ||
    typeof r.redirect_uri !== "string" ||
    r.redirect_uri.length > MAX_REDIRECT_URI
  ) {
    log("sso.redeem-refused", { reason: "bad-request" });
    return INVALID_REQUEST;
  }
  const { id: client, c } = cl;
  const verifier = r.verifier;
  const redirectUri = r.redirect_uri;
  const keys = await keysOrThrow(env);

  // Spent here, before any other check: single use whatever happens next.
  const row = await db
    .prepare("DELETE FROM sso_codes WHERE code_hash = ? AND client = ? RETURNING person_id, challenge, redirect_uri, expires_at")
    .bind(await codeHash(env, r.code), client)
    .first<{ person_id: string; challenge: string; redirect_uri: string; expires_at: number }>();
  if (!row) return refuse(db, nowMs, "sso.redeem", client, "unknown-code");
  const p = await readPerson(db, row.person_id);
  const actor = p ? personActor(p) : SYSTEM;
  if (row.expires_at <= nowMs) return refuse(db, nowMs, "sso.redeem", client, "expired", actor);
  if (redirectUri !== row.redirect_uri || redirectUri !== c.redirect_uri) return refuse(db, nowMs, "sso.redeem", client, "redirect-uri-mismatch", actor);
  if (!(await constantTimeEquals(await pkceChallenge(verifier), row.challenge))) return refuse(db, nowMs, "sso.redeem", client, "pkce-mismatch", actor);
  if (!p || p.status !== "active") return refuse(db, nowMs, "sso.redeem", client, "person-not-active", actor);

  const orgs = await personOrgTokens(env, p.id, client, nowMs, keys);
  const grant = randomToken(32);
  const expiresAt = nowMs + ABSOLUTE_MS;
  await db.batch([
    db
      .prepare("INSERT INTO sso_grants (id_hash, client, person_id, created_at, last_used_at, expires_at) VALUES (?, ?, ?, ?, ?, ?)")
      .bind(await grantHash(env, grant), client, p.id, nowMs, nowMs, expiresAt),
    audit(db, { at: nowMs, org_id: null, actor: personActor(p), action: "sign-in", target: p.id, detail: `sso:${client}` }),
  ]);
  log("sso-redeem", { client, person: p.id, orgs: orgs.length });
  return { ok: true, value: { person: { id: p.id, name: p.name }, orgs, grant, grant_expires_at: toS(expiresAt) } };
}

/** Shape check shared by access and revoke: the client and the grant hash, or null. */
async function grantArgs(env: Env, a: SsoGrantArgs): Promise<{ client: SsoClientId; hash: string } | null> {
  const r = record(a);
  const cl = r && clientOf(r);
  if (!r || !cl || typeof r.grant !== "string" || !SECRET_RE.test(r.grant)) return null;
  return { client: cl.id, hash: await grantHash(env, r.grant) };
}

export async function ssoAccess(env: Env, a: SsoGrantArgs, nowMs: number): Promise<SsoResult<SsoAccess>> {
  const db = env.DB;
  const g = await grantArgs(env, a);
  if (!g) {
    log("sso.access-refused", { reason: "bad-request" });
    return INVALID_REQUEST;
  }
  const keys = await keysOrThrow(env);
  // Touched only while live and its person active, in one statement (a concurrent revoke or
  // suspension either lands first, and nothing is touched, or after).
  const live = await db
    .prepare(
      `UPDATE sso_grants SET last_used_at = ?1
       WHERE id_hash = ?2 AND client = ?3 AND expires_at > ?1 AND last_used_at > ?4
         AND EXISTS (SELECT 1 FROM people p WHERE p.id = sso_grants.person_id AND p.status = 'active')
       RETURNING person_id`,
    )
    .bind(nowMs, g.hash, g.client, nowMs - IDLE_MS)
    .first<{ person_id: string }>();
  if (!live) {
    const dead = await db
      .prepare("DELETE FROM sso_grants WHERE id_hash = ? AND client = ? RETURNING person_id, last_used_at, expires_at")
      .bind(g.hash, g.client)
      .first<{ person_id: string; last_used_at: number; expires_at: number }>();
    if (!dead) return refuse(db, nowMs, "sso.access", g.client, "unknown-grant");
    const p = await readPerson(db, dead.person_id);
    const actor = p ? personActor(p) : SYSTEM;
    const reason = dead.expires_at <= nowMs ? "expired" : dead.last_used_at <= nowMs - IDLE_MS ? "idle" : "person-not-active";
    return refuse(db, nowMs, "sso.access", g.client, reason, actor);
  }
  const p = await readPerson(db, live.person_id);
  if (!p) throw new Error("grant person missing");
  const orgs = await personOrgTokens(env, p.id, g.client, nowMs, keys);
  return { ok: true, value: { person: { id: p.id, name: p.name }, orgs } };
}

export async function ssoRevoke(env: Env, a: SsoGrantArgs, nowMs: number): Promise<SsoResult<null>> {
  const db = env.DB;
  const g = await grantArgs(env, a);
  if (!g) {
    log("sso.revoke-refused", { reason: "bad-request" });
    return INVALID_REQUEST;
  }
  const row = await db.prepare("DELETE FROM sso_grants WHERE id_hash = ? AND client = ? RETURNING person_id").bind(g.hash, g.client).first<{ person_id: string }>();
  if (!row) return refuse(db, nowMs, "sso.revoke", g.client, "unknown-grant");
  const p = await readPerson(db, row.person_id);
  await audit(db, { at: nowMs, org_id: null, actor: p ? personActor(p) : SYSTEM, action: "sso.revoke", target: g.client }).run();
  log("sso-revoke", { client: g.client, person: row.person_id });
  return { ok: true, value: null };
}
