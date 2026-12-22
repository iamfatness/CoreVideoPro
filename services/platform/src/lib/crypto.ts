// Secret handling helpers (lifted from services/remote-gateway/src/crypto.ts, plus newId and
// dpopAuthorization). Nothing in here logs.

const encoder = new TextEncoder();

/** Random URL-safe token with `bytes` bytes of entropy (base64url, no padding). */
export function randomToken(bytes: number): string {
  const buf = new Uint8Array(bytes);
  crypto.getRandomValues(buf);
  let bin = "";
  for (const b of buf) bin += String.fromCharCode(b);
  return btoa(bin).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
}

/** SHA-256 of a UTF-8 string, lowercase hex. Secrets are 192+ random bits, so a fast hash is enough. */
export async function sha256Hex(value: string): Promise<string> {
  const digest = await crypto.subtle.digest("SHA-256", encoder.encode(value));
  let hex = "";
  for (const b of new Uint8Array(digest)) hex += b.toString(16).padStart(2, "0");
  return hex;
}

/**
 * Constant-time check of a presented secret against a stored SHA-256 hex digest.
 * Hashing first gives equal-length inputs, so timingSafeEqual never short-circuits on length.
 */
export async function secretMatchesHash(presented: string, storedHex: string): Promise<boolean> {
  const presentedHex = await sha256Hex(presented);
  const a = encoder.encode(presentedHex);
  const b = encoder.encode(storedHex);
  if (a.byteLength !== b.byteLength) return false;
  return crypto.subtle.timingSafeEqual(a, b);
}

/** Constant-time comparison of two arbitrary strings (hashes both, then compares digests). */
export async function constantTimeEquals(a: string, b: string): Promise<boolean> {
  return secretMatchesHash(a, await sha256Hex(b));
}

/**
 * Access token from `Authorization: DPoP <token>`, or null. Only the DPoP scheme is read (name
 * case-insensitive, RFC 7235): RFC 9449 section 7.1 says a DPoP-bound token presented as Bearer
 * must be refused, so there is deliberately no Bearer reader in this service.
 */
export function dpopAuthorization(req: Request): string | null {
  const h = req.headers.get("Authorization");
  if (!h) return null;
  const m = /^DPoP\s+(\S+)$/i.exec(h);
  return m ? m[1] : null;
}

/** base64url (no padding) of raw bytes. */
export function base64url(bytes: ArrayBuffer | Uint8Array): string {
  const buf = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
  let bin = "";
  for (const b of buf) bin += String.fromCharCode(b);
  return btoa(bin).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
}

/** Decodes base64url (padding optional) to bytes. Throws on bad input. */
export function base64urlDecode(value: string): Uint8Array<ArrayBuffer> {
  const b64 = value.replace(/-/g, "+").replace(/_/g, "/");
  const bin = atob(b64 + "=".repeat((4 - (b64.length % 4)) % 4));
  const out = new Uint8Array(bin.length);
  for (let i = 0; i < bin.length; i++) out[i] = bin.charCodeAt(i);
  return out;
}

/** PKCE S256 code challenge for a verifier. */
export async function pkceChallenge(verifier: string): Promise<string> {
  return base64url(await crypto.subtle.digest("SHA-256", encoder.encode(verifier)));
}

/**
 * HMAC-SHA-256(key, message) as lowercase hex. Session ids and login states are stored only as
 * this keyed hash, so a copy of the Directory's storage cannot be replayed as a cookie.
 */
export async function hmacHex(key: string, message: string): Promise<string> {
  const k = await crypto.subtle.importKey("raw", encoder.encode(key), { name: "HMAC", hash: "SHA-256" }, false, ["sign"]);
  const sig = await crypto.subtle.sign("HMAC", k, encoder.encode(message));
  let hex = "";
  for (const b of new Uint8Array(sig)) hex += b.toString(16).padStart(2, "0");
  return hex;
}

/** Id prefixes (docs/reference/platform-api.md "Contract"). */
export type IdPrefix = "o" | "p" | "m" | "s" | "g" | "i" | "jr" | "et" | "l";

/** `<prefix>_<16 base64url chars>`: 96 random bits. */
export function newId(prefix: IdPrefix): string {
  return `${prefix}_${randomToken(12)}`;
}
