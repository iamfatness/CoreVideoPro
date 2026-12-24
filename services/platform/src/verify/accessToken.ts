// Access token verification (docs/reference/platform-api.md C1). Imports nothing outside src/verify/.

import { isThumbprint } from "./jwk";
import { isSeconds, isText, isTextArray, TokenError, verifyPlatformJws, type Jwks } from "./jws";

export type AccessClaims = {
  iss: string;
  sub: string;
  org: string;
  kind: "person" | "machine";
  /** Machine: one product. Person: the membership's products. */
  product: string | string[];
  roles: string[];
  shows: string[] | "*";
  /** Machine tokens only: the RFC 7638 thumbprint of the machine key (check it against DPoP). */
  cnf?: { jkt: string };
  iat: number;
  exp: number;
  jti: string;
};

/** Clock skew allowed on `exp` and `iat`, seconds. */
export const ACCESS_SKEW_S = 60;

/** Access token lifetime fixed by the contract (C1), seconds. */
export const ACCESS_LIFETIME_S = 3600;

export const MACHINE_PRODUCTS = ["pro", "edge", "volt-server"] as const;
export const PERSON_PRODUCTS = ["pro", "edge", "volt", "connect"] as const;

/**
 * Verifies an access token: ES256 under a JWKS key, `typ: "at+jwt"`, issuer, `exp > now - 60`,
 * `iat <= now + 60`, `exp - iat <= 3660`, and well-formed claims (a machine token must carry `cnf.jkt`). It does not
 * check `org`, `shows` or proof of possession: callers check those for the request in hand.
 */
export async function verifyAccessToken(jwt: string, o: { jwks: Jwks; issuer: string; nowS: number }): Promise<AccessClaims> {
  const c = await verifyPlatformJws(jwt, o.jwks, "at+jwt");
  if (typeof c.iss !== "string" || c.iss !== o.issuer) throw new TokenError("bad-iss");
  // The lifetime is fixed (3600 s); refuse anything longer than that plus the skew, so a token minted
  // with a long life by mistake or misuse is not honoured anywhere this verifier is copied.
  if (!isSeconds(c.iat) || !isSeconds(c.exp) || c.exp <= c.iat || c.exp - c.iat > ACCESS_LIFETIME_S + ACCESS_SKEW_S) {
    throw new TokenError("bad-claims");
  }
  if (c.exp <= o.nowS - ACCESS_SKEW_S) throw new TokenError("expired");
  if (c.iat > o.nowS + ACCESS_SKEW_S) throw new TokenError("iat-in-future");
  if (!isText(c.jti, 128) || !isText(c.org, 64) || !c.org.startsWith("o_") || !isText(c.sub, 64)) throw new TokenError("bad-claims");
  if (!(c.shows === "*" || isTextArray(c.shows)) || !isTextArray(c.roles)) throw new TokenError("bad-claims");
  const shows: string[] | "*" = c.shows === "*" ? "*" : (c.shows as string[]);
  const base = { iss: c.iss, sub: c.sub, org: c.org, roles: c.roles, shows, iat: c.iat, exp: c.exp, jti: c.jti };

  if (c.kind === "machine") {
    if (!c.sub.startsWith("m_") || c.roles.length !== 0 || typeof c.product !== "string" || !(MACHINE_PRODUCTS as readonly string[]).includes(c.product)) {
      throw new TokenError("bad-claims");
    }
    const cnf = c.cnf as Record<string, unknown> | undefined;
    if (!cnf || typeof cnf !== "object" || Array.isArray(cnf) || !isThumbprint(cnf.jkt)) throw new TokenError("bad-claims");
    return { ...base, kind: "machine", product: c.product, cnf: { jkt: cnf.jkt } };
  }
  if (c.kind === "person") {
    if (!c.sub.startsWith("p_") || !isTextArray(c.product, PERSON_PRODUCTS) || c.cnf !== undefined) throw new TokenError("bad-claims");
    return { ...base, kind: "person", product: c.product };
  }
  throw new TokenError("bad-claims");
}
