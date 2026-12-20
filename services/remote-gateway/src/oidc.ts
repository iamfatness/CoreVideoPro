// Sign in with Google: OpenID Connect authorization-code flow with PKCE, state and nonce.
// The ID token is verified here (JWKS signature, iss, aud, exp, iat, nonce, email_verified);
// nothing about the user is trusted until verifyGoogleIdToken returns.

import { base64urlDecode } from "./crypto";

export const GOOGLE_AUTH_URL = "https://accounts.google.com/o/oauth2/v2/auth";
export const GOOGLE_TOKEN_URL = "https://oauth2.googleapis.com/token";
export const GOOGLE_JWKS_URL = "https://www.googleapis.com/oauth2/v3/certs";
const GOOGLE_ISSUERS = ["https://accounts.google.com", "accounts.google.com"];

/** Allowed clock skew for exp / iat, seconds. */
const SKEW_S = 60;
/** JWKS cache lifetime when Google sends no max-age. */
const DEFAULT_JWKS_TTL_MS = 60 * 60 * 1000;

export class OidcError extends Error {
  constructor(readonly reason: string) {
    super(reason);
  }
}

export type GoogleIdentity = { sub: string; email: string; name: string };

export function authorizationUrl(p: { clientId: string; redirectUri: string; state: string; nonce: string; challenge: string }): string {
  const q = new URLSearchParams({
    client_id: p.clientId,
    redirect_uri: p.redirectUri,
    response_type: "code",
    scope: "openid email profile",
    state: p.state,
    nonce: p.nonce,
    code_challenge: p.challenge,
    code_challenge_method: "S256",
    prompt: "select_account",
  });
  return `${GOOGLE_AUTH_URL}?${q}`;
}

/** Exchanges the authorization code (with the PKCE verifier) for an ID token. */
export async function exchangeCode(p: {
  code: string;
  verifier: string;
  clientId: string;
  clientSecret: string;
  redirectUri: string;
}): Promise<string> {
  let res: Response;
  try {
    res = await fetch(GOOGLE_TOKEN_URL, {
      method: "POST",
      headers: { "content-type": "application/x-www-form-urlencoded", accept: "application/json" },
      body: new URLSearchParams({
        grant_type: "authorization_code",
        code: p.code,
        code_verifier: p.verifier,
        client_id: p.clientId,
        client_secret: p.clientSecret,
        redirect_uri: p.redirectUri,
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

// ---- JWKS ----

type KeySet = { keys: Map<string, CryptoKey>; expiresAt: number };
// A cache of Google's public keys (not request state). Refetched when it expires or a kid is unknown.
let jwksCache: KeySet | null = null;

async function fetchJwks(): Promise<KeySet> {
  let res: Response;
  try {
    res = await fetch(GOOGLE_JWKS_URL, { headers: { accept: "application/json" } });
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

async function keyFor(kid: string): Promise<CryptoKey> {
  if (jwksCache && jwksCache.expiresAt > Date.now()) {
    const k = jwksCache.keys.get(kid);
    if (k) return k;
  }
  // Unknown kid or stale cache: Google may have rotated keys. Refetch once.
  jwksCache = await fetchJwks();
  const k = jwksCache.keys.get(kid);
  if (!k) throw new OidcError("unknown-kid");
  return k;
}

/** Test hook: forget cached keys. */
export function clearJwksCache(): void {
  jwksCache = null;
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

export async function verifyGoogleIdToken(
  idToken: string,
  expected: { clientId: string; nonce: string; nowMs?: number; hd?: string },
): Promise<GoogleIdentity> {
  const parts = idToken.split(".");
  if (parts.length !== 3) throw new OidcError("malformed");
  const header = decodeJson(parts[0]);
  if (header.alg !== "RS256") throw new OidcError("bad-alg");
  if (typeof header.kid !== "string") throw new OidcError("no-kid");

  const key = await keyFor(header.kid);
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
  if (typeof c.iss !== "string" || !GOOGLE_ISSUERS.includes(c.iss)) throw new OidcError("bad-iss");
  const aud = c.aud;
  const audOk =
    aud === expected.clientId || (Array.isArray(aud) && aud.includes(expected.clientId) && c.azp === expected.clientId);
  if (!audOk) throw new OidcError("bad-aud");
  if (typeof c.exp !== "number" || c.exp + SKEW_S < now) throw new OidcError("expired");
  if (typeof c.iat === "number" && c.iat - SKEW_S > now) throw new OidcError("iat-in-future");
  if (typeof c.nonce !== "string" || c.nonce !== expected.nonce) throw new OidcError("bad-nonce");
  if (typeof c.sub !== "string" || c.sub.length === 0 || c.sub.length > 255) throw new OidcError("bad-sub");
  if (typeof c.email !== "string" || !c.email.includes("@")) throw new OidcError("no-email");
  if (c.email_verified !== true && c.email_verified !== "true") throw new OidcError("email-unverified");
  // Optional Google Workspace restriction (ALLOWED_GOOGLE_HD): the hosted-domain claim must match.
  if (expected.hd && c.hd !== expected.hd) throw new OidcError("bad-hd");

  const name = typeof c.name === "string" ? c.name : "";
  return { sub: c.sub, email: c.email.toLowerCase(), name };
}
