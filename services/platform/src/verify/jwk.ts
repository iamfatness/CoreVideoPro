// P-256 public keys (JWK), strict base64url, and the RFC 7638 thumbprint.
// src/verify/ imports nothing outside src/verify/: phases 2 and 3 copy this directory as the
// reference verifier for platform tokens, leases and DPoP proofs.

const encoder = new TextEncoder();

/** A P-256 public key as JWK: exactly what a thumbprint and a verifier need. */
export type P256PublicJwk = { kty: "EC"; crv: "P-256"; x: string; y: string };

/** base64url (no padding) of raw bytes. */
export function b64urlEncode(bytes: ArrayBuffer | Uint8Array): string {
  const buf = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
  let bin = "";
  for (const b of buf) bin += String.fromCharCode(b);
  return btoa(bin).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
}

/**
 * Strict base64url decode: URL-safe alphabet only, no padding, canonical (the unused trailing bits
 * are zero, so each byte string has exactly one encoding). Returns null on any deviation.
 */
export function b64urlDecode(value: string): Uint8Array<ArrayBuffer> | null {
  if (!/^[A-Za-z0-9_-]*$/.test(value) || value.length % 4 === 1) return null;
  let bin: string;
  try {
    bin = atob(value.replace(/-/g, "+").replace(/_/g, "/") + "=".repeat((4 - (value.length % 4)) % 4));
  } catch {
    return null;
  }
  const out = new Uint8Array(bin.length);
  for (let i = 0; i < bin.length; i++) out[i] = bin.charCodeAt(i);
  return b64urlEncode(out) === value ? out : null;
}

/** base64url(SHA-256(UTF-8 value)). */
export async function sha256b64url(value: string): Promise<string> {
  return b64urlEncode(await crypto.subtle.digest("SHA-256", encoder.encode(value)));
}

/** True when `v` is a canonical base64url encoding of exactly 32 bytes (a P-256 coordinate). */
export function isCoordinate(v: unknown): v is string {
  return typeof v === "string" && v.length === 43 && b64urlDecode(v)?.byteLength === 32;
}

/** True when `v` looks like an RFC 7638 SHA-256 thumbprint (32 bytes, base64url). */
export function isThumbprint(v: unknown): v is string {
  return isCoordinate(v);
}

/**
 * Reads a P-256 public JWK. With `exact`, the object must hold kty, crv, x and y and nothing else
 * (DPoP header keys); otherwise other members are ignored but `d` is always refused.
 */
export function p256PublicJwk(v: unknown, exact: boolean): P256PublicJwk | null {
  if (!v || typeof v !== "object" || Array.isArray(v)) return null;
  const o = v as Record<string, unknown>;
  if (Object.hasOwn(o, "d")) return null;
  if (exact && Object.keys(o).some((k) => k !== "kty" && k !== "crv" && k !== "x" && k !== "y")) return null;
  if (o.kty !== "EC" || o.crv !== "P-256" || !isCoordinate(o.x) || !isCoordinate(o.y)) return null;
  return { kty: "EC", crv: "P-256", x: o.x, y: o.y };
}

/** Imports a P-256 public key for ES256 verification. Throws if the point is not on the curve. */
export function importP256Verify(jwk: P256PublicJwk): Promise<CryptoKey> {
  return crypto.subtle.importKey("jwk", { kty: "EC", crv: "P-256", x: jwk.x, y: jwk.y }, { name: "ECDSA", namedCurve: "P-256" }, false, ["verify"]);
}

/**
 * RFC 7638 JWK SHA-256 thumbprint of a P-256 key: the required members (crv, kty, x, y) in
 * lexicographic order, no whitespace, hashed and base64url-encoded. Throws on a malformed key.
 */
export async function jwkThumbprint(jwk: { kty: "EC"; crv: "P-256"; x: string; y: string }): Promise<string> {
  const k = p256PublicJwk(jwk, false);
  if (!k) throw new Error("not a P-256 public JWK");
  // x and y are base64url, so JSON.stringify adds no escapes; written out to fix the order.
  return sha256b64url(`{"crv":"P-256","kty":"EC","x":${JSON.stringify(k.x)},"y":${JSON.stringify(k.y)}}`);
}
