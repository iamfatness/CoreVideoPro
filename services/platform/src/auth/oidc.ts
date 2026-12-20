// OpenID Connect authorization-code flow with PKCE, state and nonce, for Google and Microsoft
// (lifted from services/remote-gateway/src/oidc.ts and generalised per provider). The ID token is
// verified here (JWKS signature, iss, aud, exp, nbf, iat, nonce); nothing about the person is
// trusted until verifyIdToken returns.

import { base64urlDecode } from "../lib/crypto";
import { OidcError, PROVIDERS, SCOPES, type ProviderId } from "./providers";

export { OidcError };

/** Allowed clock skew for exp / nbf / iat, seconds. */
const SKEW_S = 60;
/** JWKS cache lifetime when the provider sends no max-age. */
const DEFAULT_JWKS_TTL_MS = 60 * 60 * 1000;
const MAX_NAME = 200;

export function authorizationUrl(p: ProviderId, o: { clientId: string; redirectUri: string; state: string; nonce: string; challenge: string }): string {
  const q = new URLSearchParams({
    client_id: o.clientId,
    redirect_uri: o.redirectUri,
    response_type: "code",
    scope: SCOPES,
    state: o.state,
    nonce: o.nonce,
    code_challenge: o.challenge,
    code_challenge_method: "S256",
    prompt: "select_account",
  });
  return `${PROVIDERS[p].authUrl}?${q}`;
}

/** Exchanges the authorization code (with the PKCE verifier) for an ID token. */
export async function exchangeCode(
  p: ProviderId,
  o: { code: string; verifier: string; clientId: string; clientSecret: string; redirectUri: string },
): Promise<string> {
  let res: Response;
  try {
    res = await fetch(PROVIDERS[p].tokenUrl, {
      method: "POST",
      headers: { "content-type": "application/x-www-form-urlencoded", accept: "application/json" },
      body: new URLSearchParams({
        grant_type: "authorization_code",
        code: o.code,
        code_verifier: o.verifier,
        client_id: o.clientId,
        client_secret: o.clientSecret,
        redirect_uri: o.redirectUri,
      }),
    });
  } catch {
    throw new OidcError("token-endpoint-unreachable");
  }
  if (!res.ok) {
    await res.body?.cancel();
    throw new OidcError(`token-endpoint-${res.status}`);
  }
  const body = (await res.json().catch(() => null)) as { id_token?: unknown } | null;
  if (!body || typeof body.id_token !== "string") throw new OidcError("no-id-token");
  return body.id_token;
}

// ---- JWKS (one cache per provider) ----

type KeySet = { keys: Map<string, CryptoKey>; expiresAt: number };
// Caches of each provider's public keys (not request state). Refetched on expiry or an unknown kid.
const jwksCache = new Map<ProviderId, KeySet>();

async function fetchJwks(p: ProviderId): Promise<KeySet> {
  let res: Response;
  try {
    res = await fetch(PROVIDERS[p].jwksUrl, { headers: { accept: "application/json" } });
  } catch {
    throw new OidcError("jwks-unreachable");
  }
  if (!res.ok) {
    await res.body?.cancel();
    throw new OidcError(`jwks-${res.status}`);
  }
  const body = (await res.json().catch(() => null)) as { keys?: unknown } | null;
  if (!body || !Array.isArray(body.keys)) throw new OidcError("jwks-malformed");
  const keys = new Map<string, CryptoKey>();
  for (const jwk of body.keys as (JsonWebKey & { kid?: string })[]) {
    if (!jwk || jwk.kty !== "RSA" || typeof jwk.kid !== "string") continue;
    if (jwk.alg && jwk.alg !== "RS256") continue;
    try {
      const key = await crypto.subtle.importKey(
        "jwk",
        { kty: "RSA", n: jwk.n, e: jwk.e, alg: "RS256", ext: true },
        { name: "RSASSA-PKCS1-v1_5", hash: "SHA-256" },
        false,
        ["verify"],
      );
      keys.set(jwk.kid, key);
    } catch {
      /* skip unusable key */
    }
  }
  const maxAge = /max-age=(\d+)/.exec(res.headers.get("cache-control") ?? "");
  const ttl = maxAge ? Math.min(Number(maxAge[1]) * 1000, 24 * 3600_000) : DEFAULT_JWKS_TTL_MS;
  return { keys, expiresAt: Date.now() + ttl };
}

async function keyFor(p: ProviderId, kid: string): Promise<CryptoKey> {
  const cached = jwksCache.get(p);
  if (cached && cached.expiresAt > Date.now()) {
    const k = cached.keys.get(kid);
    if (k) return k;
  }
  // Unknown kid or stale cache: the provider may have rotated keys. Refetch once.
  const fresh = await fetchJwks(p);
  jwksCache.set(p, fresh);
  const k = fresh.keys.get(kid);
  if (!k) throw new OidcError("unknown-kid");
  return k;
}

/** Test hook: forget cached keys (every provider). */
export function clearJwksCache(): void {
  jwksCache.clear();
}

// ---- ID token ----

function decodeJson(segment: string): Record<string, unknown> {
  try {
    const v = JSON.parse(new TextDecoder().decode(base64urlDecode(segment)));
    if (!v || typeof v !== "object" || Array.isArray(v)) throw new Error("not an object");
    return v as Record<string, unknown>;
  } catch {
    throw new OidcError("malformed");
  }
}

export type VerifiedIdentity = { subject: string; email: string; emailVerified: boolean; name: string };

export async function verifyIdToken(p: ProviderId, idToken: string, expected: { clientId: string; nonce: string; nowMs?: number }): Promise<VerifiedIdentity> {
  const provider = PROVIDERS[p];
  const parts = idToken.split(".");
  if (parts.length !== 3) throw new OidcError("malformed");
  const header = decodeJson(parts[0]);
  if (header.alg !== "RS256") throw new OidcError("bad-alg");
  if (typeof header.kid !== "string") throw new OidcError("no-kid");

  const key = await keyFor(p, header.kid);
  let signature: Uint8Array<ArrayBuffer>;
  try {
    signature = base64urlDecode(parts[2]);
  } catch {
    throw new OidcError("malformed");
  }
  const signed = new TextEncoder().encode(`${parts[0]}.${parts[1]}`);
  const valid = await crypto.subtle.verify("RSASSA-PKCS1-v1_5", key, signature, signed);
  if (!valid) throw new OidcError("bad-signature");

  const c = decodeJson(parts[1]);
  const now = Math.floor((expected.nowMs ?? Date.now()) / 1000);
  if (typeof c.iss !== "string" || !provider.checkIssuer(c.iss, c)) throw new OidcError("bad-iss");
  const aud = c.aud;
  const audOk = aud === expected.clientId || (Array.isArray(aud) && aud.includes(expected.clientId) && c.azp === expected.clientId);
  if (!audOk) throw new OidcError("bad-aud");
  if (typeof c.exp !== "number" || c.exp + SKEW_S < now) throw new OidcError("expired");
  if (typeof c.nbf === "number" && c.nbf - SKEW_S > now) throw new OidcError("not-yet-valid");
  if (typeof c.iat === "number" && c.iat - SKEW_S > now) throw new OidcError("iat-in-future");
  if (typeof c.nonce !== "string" || c.nonce !== expected.nonce) throw new OidcError("bad-nonce");

  const subject = provider.subject(c);
  const { email, verified } = provider.email(c);
  const name = typeof c.name === "string" ? c.name.trim().slice(0, MAX_NAME) : "";
  return { subject, email, emailVerified: verified, name };
}
