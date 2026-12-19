// Secret handling helpers. Nothing in here logs.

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

/** Bearer token from the Authorization header, or null. */
export function bearer(request: Request): string | null {
  const h = request.headers.get("Authorization");
  if (!h) return null;
  const m = /^Bearer\s+(\S+)\s*$/i.exec(h);
  return m ? m[1] : null;
}
