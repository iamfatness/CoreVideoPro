// Lease verification (docs/reference/platform-api.md C2). The app runs this offline, on its own
// clock, against the keys bundled in the build plus the cached JWKS. Imports nothing outside
// src/verify/.

import { isThumbprint } from "./jwk";
import { isSeconds, isText, TokenError, verifyPlatformJws, type Jwks } from "./jws";

export type LeaseClaims = {
  iss: string;
  lid: string;
  org: string;
  machine: string;
  product: "pro" | "edge" | "volt-server";
  jkt: string;
  issued: number;
  renew_after: number;
  expires: number;
  kind: "venue" | "cloud";
};

const PRODUCTS: readonly string[] = ["pro", "edge", "volt-server"];
const KINDS: readonly string[] = ["venue", "cloud"];

/**
 * Verifies a lease: ES256 under a JWKS key, `typ: "cvp-lease+jwt"`, issuer, well-formed claims,
 * `expires > now` (no skew: the lease ends when it says), and `jkt` equal to the caller's own key
 * thumbprint (`wrong-machine` otherwise, so a copied lease does not work on another machine).
 */
export async function verifyLease(jws: string, o: { jwks: Jwks; issuer: string; nowS: number; jkt: string }): Promise<LeaseClaims> {
  const c = await verifyPlatformJws(jws, o.jwks, "cvp-lease+jwt");
  if (typeof c.iss !== "string" || c.iss !== o.issuer) throw new TokenError("bad-iss");
  if (
    !isText(c.lid, 64) ||
    !c.lid.startsWith("l_") ||
    !isText(c.org, 64) ||
    !c.org.startsWith("o_") ||
    !isText(c.machine, 64) ||
    !c.machine.startsWith("m_") ||
    typeof c.product !== "string" ||
    !PRODUCTS.includes(c.product) ||
    typeof c.kind !== "string" ||
    !KINDS.includes(c.kind) ||
    !isThumbprint(c.jkt) ||
    !isSeconds(c.issued) ||
    !isSeconds(c.renew_after) ||
    !isSeconds(c.expires) ||
    !(c.issued <= c.renew_after && c.renew_after < c.expires)
  ) {
    throw new TokenError("bad-claims");
  }
  if (c.expires <= o.nowS) throw new TokenError("expired");
  if (c.jkt !== o.jkt) throw new TokenError("wrong-machine");
  return {
    iss: c.iss,
    lid: c.lid,
    org: c.org,
    machine: c.machine,
    product: c.product as LeaseClaims["product"],
    jkt: c.jkt,
    issued: c.issued,
    renew_after: c.renew_after,
    expires: c.expires,
    kind: c.kind as LeaseClaims["kind"],
  };
}
