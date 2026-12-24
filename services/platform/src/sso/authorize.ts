// R67 GET /sso/authorize (docs/reference/platform-api.md C9): the authorization endpoint for the
// platform's web-surface SSO clients (connect.corevideo.io). Authorization code + PKCE S256; the code
// is redeemed only over the PlatformSso service binding (src/sso/entrypoint.ts), never over HTTP.
//
// Checks, in order:
//  1. AUTH_IP_LIMITER `ip:<ip>` (300/min, shared with R4 and R5): 429 page.
//  2. `client_id` once, a registered client; `redirect_uri` once, exactly that client's URI (string
//     equality, no normalisation). Otherwise a 400 page here: never a redirect anywhere.
//  3. `state` once, `^[A-Za-z0-9_-]{20,128}$`; `code_challenge` once, `^[A-Za-z0-9_-]{43}$`;
//     `code_challenge_method` once, exactly `S256`. Otherwise the same 400 page.
//  4. Signed out (no live session; a suspended person's session is ended by getSession): 303 to
//     sign-in with `next` = this path and the validated parameters only, rebuilt (straight to
//     `/auth/<provider>/login` when `provider` is google or microsoft; anything else is ignored).
//  5. Signed in: AUTH_LIMITER `sso:<person>` (20/min): 429 page.
//  6. A 256-bit code, stored only as codeHash, bound to client, redirect URI, the session's own person
//     (an acting platform admin's code is for themselves: acting never crosses to another surface)
//     and the challenge, 60 s; audited `sso.authorize` in the same batch. 303 to
//     `<redirect_uri>?code=<code>&state=<state>`.
//
// Logs and audit rows never carry the code, its hash, the state or the challenge.

import { safeNext } from "../auth/routes";
import { getSession, siteOrigin } from "../auth/session";
import { isProviderId, sessionKey } from "../auth/providers";
import { audit, emailLabel } from "../lib/audit";
import { hmacHex, randomToken } from "../lib/crypto";
import { ipLimitKey, log, redirect } from "../lib/http";
import { overLimit } from "../lib/ratelimit";
import { messagePage } from "../pages/layout";
import type { Ctx, RouteDef } from "../router";
import { SSO_AUTHORIZE_PATH, ssoClient } from "./clients";
import { SSO_CODE_TTL_S } from "./ssoApi";

const STATE_RE = /^[A-Za-z0-9_-]{20,128}$/;
const CHALLENGE_RE = /^[A-Za-z0-9_-]{43}$/;
/** safeNext's own bound: a longer next would land on "/". */
const MAX_NEXT = 512;

/** The stored form of a code: HMAC-SHA256(SESSION_KEY, "sso-code:" + code), lowercase hex. */
export async function codeHash(env: Env, code: string): Promise<string> {
  const key = sessionKey(env);
  if (!key) throw new Error("SESSION_KEY is not configured");
  return hmacHex(key, `sso-code:${code}`);
}

/** The parameter's value when it appears exactly once, else null (absent or repeated). */
function once(sp: URLSearchParams, name: string): string | null {
  const all = sp.getAll(name);
  return all.length === 1 ? all[0] : null;
}

function refused(reason: string): Response {
  log("sso-authorize-refused", { reason });
  return messagePage("Can't sign in", "This sign-in link isn't valid.", { href: "/", label: "Back" }, 400);
}

function slowDown(): Response {
  return messagePage("Slow down", "Too many sign-in attempts. Wait a minute and try again.", { href: "/", label: "Back" }, 429, { "retry-after": "60" });
}

async function authorize(ctx: Ctx): Promise<Response> {
  const { env, req, url, now } = ctx;
  if (await overLimit(env.AUTH_IP_LIMITER, `ip:${ipLimitKey(req)}`)) return slowDown();

  const sp = url.searchParams;
  const clientId = once(sp, "client_id");
  const client = clientId === null ? null : ssoClient(clientId);
  if (!client || clientId === null) return refused("unknown-client");
  const redirectUri = once(sp, "redirect_uri");
  if (redirectUri !== client.redirect_uri) return refused("redirect-uri-mismatch");

  const state = once(sp, "state");
  const challenge = once(sp, "code_challenge");
  if (state === null || !STATE_RE.test(state)) return refused("bad-state");
  if (challenge === null || !CHALLENGE_RE.test(challenge)) return refused("bad-challenge");
  if (once(sp, "code_challenge_method") !== "S256") return refused("bad-challenge-method");
  const providerParam = once(sp, "provider");
  const provider = providerParam !== null && isProviderId(providerParam) ? providerParam : null;

  const s = await getSession(ctx);
  if (!s) {
    // Only the validated parameters go into next, in a fixed order: nothing else rides the round trip.
    const q = new URLSearchParams({ client_id: clientId, redirect_uri: redirectUri, state, code_challenge: challenge, code_challenge_method: "S256" });
    if (provider) q.set("provider", provider);
    const next = `${SSO_AUTHORIZE_PATH}?${q}`;
    // R4 keeps next through safeNext; anything it would change or drop is a bug here, so fail loud.
    if (next.length > MAX_NEXT || safeNext(next, siteOrigin(req, env)) !== next) throw new Error("sso next does not survive safeNext");
    const enc = encodeURIComponent(next);
    return redirect(provider ? `/auth/${provider}/login?next=${enc}` : `/?next=${enc}`, 303);
  }

  if (await overLimit(env.AUTH_LIMITER, `sso:${s.person.id}`)) return slowDown();

  const code = randomToken(32);
  const db = env.DB;
  await db.batch([
    db
      .prepare("INSERT INTO sso_codes (code_hash, client, person_id, challenge, redirect_uri, expires_at) VALUES (?, ?, ?, ?, ?, ?)")
      .bind(await codeHash(env, code), clientId, s.person.id, challenge, client.redirect_uri, now + SSO_CODE_TTL_S * 1000),
    audit(db, {
      at: now,
      org_id: null,
      actor: { kind: "person", id: s.person.id, label: emailLabel(s.person.email, s.person.email_verified) },
      action: "sso.authorize",
      target: clientId,
    }),
  ]);
  log("sso-authorize", { client: clientId, person: s.person.id });
  return redirect(`${client.redirect_uri}?${new URLSearchParams({ code, state })}`, 303);
}

export const SSO_ROUTES: RouteDef[] = [{ id: "R67", method: "GET", pattern: SSO_AUTHORIZE_PATH, auth: "public", handler: authorize }];
