// Compact JWS (RFC 7515) verification for platform tokens: ES256 only, key chosen by `kid` from the
// platform JWKS, `typ` pinned by the caller. Imports nothing outside src/verify/.

import { b64urlDecode, importP256Verify, p256PublicJwk } from "./jwk";

/** The platform's published keys (GET /.well-known/jwks.json, docs/reference/platform-api.md C4). */
export type Jwks = { keys: { kty: "EC"; crv: "P-256"; x: string; y: string; kid: string; alg: "ES256"; use: "sig" }[] };

export type TokenErrorReason =
  | "malformed"
  | "bad-alg"
  | "wrong-type"
  | "unknown-kid"
  | "bad-signature"
  | "expired"
  | "iat-in-future"
  | "bad-iss"
  | "bad-claims"
  | "wrong-machine";

export class TokenError extends Error {
  constructor(readonly reason: TokenErrorReason) {
    super(reason);
    this.name = "TokenError";
  }
}

/** Longest compact JWS accepted (tokens and proofs are well under 2 KiB). */
export const MAX_JWS_LENGTH = 8192;

const SEGMENT = /^[A-Za-z0-9_-]+$/;
const ES256 = { name: "ECDSA", hash: "SHA-256" } as const;

/** Splits a compact JWS into its three non-empty base64url segments, or null. */
export function splitCompact(jws: unknown): [string, string, string] | null {
  if (typeof jws !== "string" || jws.length > MAX_JWS_LENGTH) return null;
  const parts = jws.split(".");
  if (parts.length !== 3 || !parts.every((p) => SEGMENT.test(p))) return null;
  return parts as [string, string, string];
}

/** base64url -> UTF-8 (fatal on bad UTF-8) -> JSON, which must be a plain object. Null otherwise. */
export function decodeJsonObject(segment: string): Record<string, unknown> | null {
  const bytes = b64urlDecode(segment);
  if (!bytes) return null;
  try {
    const v: unknown = JSON.parse(new TextDecoder("utf-8", { fatal: true }).decode(bytes));
    if (!v || typeof v !== "object" || Array.isArray(v)) return null;
    return v as Record<string, unknown>;
  } catch {
    return null;
  }
}

/** Verifies an ES256 signature over `signingInput`. The signature must be raw r||s, 64 bytes. */
export async function verifyEs256(key: CryptoKey, signingInput: string, signatureB64: string): Promise<boolean> {
  const sig = b64urlDecode(signatureB64);
  if (!sig || sig.byteLength !== 64) return false;
  return crypto.subtle.verify(ES256, key, sig, new TextEncoder().encode(signingInput));
}

async function keyFor(jwks: Jwks, kid: unknown): Promise<CryptoKey> {
  if (typeof kid !== "string" || !jwks || !Array.isArray(jwks.keys)) throw new TokenError("unknown-kid");
  const matches = jwks.keys.filter((k) => k && typeof k === "object" && k.kid === kid);
  // Exactly one key per kid; an ambiguous JWKS is treated as not knowing the key.
  if (matches.length !== 1) throw new TokenError("unknown-kid");
  const k = matches[0] as Record<string, unknown>;
  const jwk = p256PublicJwk(k, false);
  if (!jwk || (k.alg !== undefined && k.alg !== "ES256") || (k.use !== undefined && k.use !== "sig")) throw new TokenError("unknown-kid");
  try {
    return await importP256Verify(jwk);
  } catch {
    throw new TokenError("unknown-kid");
  }
}

/**
 * Verifies a platform-signed compact JWS and returns its payload object. The header must be
 * exactly `{alg:"ES256", typ:<typ>, kid}`; the key comes only from `jwks` by `kid` (never from the
 * token). Claims are not checked here.
 */
export async function verifyPlatformJws(jws: string, jwks: Jwks, typ: string): Promise<Record<string, unknown>> {
  const parts = splitCompact(jws);
  if (!parts) throw new TokenError("malformed");
  const header = decodeJsonObject(parts[0]);
  if (!header) throw new TokenError("malformed");
  if (header.alg !== "ES256") throw new TokenError("bad-alg");
  if (header.typ !== typ) throw new TokenError("wrong-type");
  // No other header members (no crit, jwk, jku, x5u, ...): the platform never sets them.
  if (Object.keys(header).some((k) => k !== "alg" && k !== "typ" && k !== "kid")) throw new TokenError("malformed");
  const key = await keyFor(jwks, header.kid);
  if (!(await verifyEs256(key, `${parts[0]}.${parts[1]}`, parts[2]))) throw new TokenError("bad-signature");
  const payload = decodeJsonObject(parts[1]);
  if (!payload) throw new TokenError("malformed");
  return payload;
}

/** NumericDate as the platform writes it: a non-negative safe integer. */
export function isSeconds(v: unknown): v is number {
  return typeof v === "number" && Number.isSafeInteger(v) && v >= 0;
}

/** Non-empty string of at most `max` characters. */
export function isText(v: unknown, max = 255): v is string {
  return typeof v === "string" && v.length > 0 && v.length <= max;
}

/** Array of non-empty strings, no duplicates. */
export function isTextArray(v: unknown, allowed?: readonly string[]): v is string[] {
  return (
    Array.isArray(v) &&
    v.length <= 256 &&
    v.every((s) => isText(s) && (!allowed || allowed.includes(s))) &&
    new Set(v).size === v.length
  );
}
