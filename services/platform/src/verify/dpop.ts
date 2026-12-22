// DPoP proof verification (RFC 9449; docs/reference/platform-api.md C3). No replay check here: the
// caller remembers `jti` (the platform in D1, services per isolate). Imports nothing outside
// src/verify/.

import { importP256Verify, jwkThumbprint, p256PublicJwk, sha256b64url, type P256PublicJwk } from "./jwk";
import { decodeJsonObject, splitCompact, verifyEs256 } from "./jws";

export type DpopErrorReason =
  | "malformed"
  | "bad-typ"
  | "bad-alg"
  | "bad-jwk"
  | "bad-signature"
  | "bad-jti"
  | "bad-htm"
  | "bad-htu"
  | "bad-iat"
  | "bad-ath"
  | "wrong-key";

export class DpopError extends Error {
  constructor(readonly reason: DpopErrorReason) {
    super(reason);
    this.name = "DpopError";
  }
}

/** Default allowed |iat - now|, seconds. Replay memory must cover twice this (iat can be ahead). */
export const DPOP_MAX_SKEW_S = 300;

/**
 * RFC 9449 4.3 step 9: compare `htu` without query and fragment after syntax-based normalisation
 * (scheme and host case, default port, dot segments). The contract forbids a query or fragment in
 * the proof's `htu` at all, and userinfo is refused. Returns the normalised URL or null.
 */
export function normaliseHtu(value: unknown, allowQuery: boolean): string | null {
  if (typeof value !== "string" || value.length > 2048) return null;
  if (/[\s\u0000-\u001f\u007f]/.test(value)) return null;
  if (!allowQuery && /[?#]/.test(value)) return null;
  let u: URL;
  try {
    u = new URL(value);
  } catch {
    return null;
  }
  if ((u.protocol !== "https:" && u.protocol !== "http:") || u.username !== "" || u.password !== "") return null;
  u.search = "";
  u.hash = "";
  return u.href;
}

/**
 * Verifies a DPoP proof JWT for one request.
 * - header exactly `{typ:"dpop+jwt", alg:"ES256", jwk:{kty:"EC",crv:"P-256",x,y}}` (no `d`, no
 *   other members), signature raw r||s by that key;
 * - `jti` 16-128 chars, `htm` equal to `method`, `htu` equal to `htu` (normalised, no query),
 *   integer `iat` within `maxSkewS` (default 300) of `nowS` either way;
 * - with `accessToken`, `ath` = base64url(SHA-256(accessToken)); with `expectedJkt`, the key's
 *   RFC 7638 thumbprint must equal it.
 */
export async function verifyDpop(
  proof: string,
  o: { method: string; htu: string; nowS: number; accessToken?: string; expectedJkt?: string; maxSkewS?: number },
): Promise<{ jkt: string; jti: string; jwk: JsonWebKey; iat: number }> {
  const parts = splitCompact(proof);
  if (!parts) throw new DpopError("malformed");
  const header = decodeJsonObject(parts[0]);
  if (!header) throw new DpopError("malformed");
  if (header.typ !== "dpop+jwt") throw new DpopError("bad-typ");
  if (header.alg !== "ES256") throw new DpopError("bad-alg");
  if (Object.keys(header).some((k) => k !== "typ" && k !== "alg" && k !== "jwk")) throw new DpopError("malformed");
  const jwk: P256PublicJwk | null = p256PublicJwk(header.jwk, true);
  if (!jwk) throw new DpopError("bad-jwk");
  let key: CryptoKey;
  try {
    key = await importP256Verify(jwk);
  } catch {
    throw new DpopError("bad-jwk");
  }
  if (!(await verifyEs256(key, `${parts[0]}.${parts[1]}`, parts[2]))) throw new DpopError("bad-signature");

  const c = decodeJsonObject(parts[1]);
  if (!c) throw new DpopError("malformed");
  if (typeof c.jti !== "string" || c.jti.length < 16 || c.jti.length > 128) throw new DpopError("bad-jti");
  if (typeof c.htm !== "string" || c.htm !== o.method) throw new DpopError("bad-htm");
  const expected = normaliseHtu(o.htu, true);
  const got = normaliseHtu(c.htu, false);
  if (!expected || !got || got !== expected) throw new DpopError("bad-htu");
  const skew = o.maxSkewS ?? DPOP_MAX_SKEW_S;
  if (typeof c.iat !== "number" || !Number.isSafeInteger(c.iat) || Math.abs(c.iat - o.nowS) > skew) throw new DpopError("bad-iat");
  if (o.accessToken !== undefined) {
    if (typeof c.ath !== "string" || c.ath !== (await sha256b64url(o.accessToken))) throw new DpopError("bad-ath");
  }
  const jkt = await jwkThumbprint(jwk);
  if (o.expectedJkt !== undefined && jkt !== o.expectedJkt) throw new DpopError("wrong-key");
  return { jkt, jti: c.jti, jwk: { ...jwk }, iat: c.iat };
}
