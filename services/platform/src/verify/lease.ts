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
  /** `licensed` holds a seat; `trial` holds none and the app watermarks its outputs (spec 8.6). */
  tier: "licensed" | "trial";
};

/**
 * Lease lifetimes by kind, seconds (C2). The issuer signs exactly these; the verifier refuses a
 * lease that lives longer than `ttlS` for its kind, so a mis-issued lease cannot run for years.
 */
export const LEASE = {
  venue: { renewAfterS: 86_400, ttlS: 1_209_600 },
  cloud: { renewAfterS: 3_600, ttlS: 21_600 },
} as const;

const PRODUCTS: readonly string[] = ["pro", "edge", "volt-server"];
const KINDS: readonly string[] = ["venue", "cloud"];
/** Lease tiers (spec 8.1, 8.6). Anything else, or a missing tier, is bad-claims. */
export const LEASE_TIERS = ["licensed", "trial"] as const;
const TIERS: readonly string[] = LEASE_TIERS;

/**
 * Verifies a lease: ES256 under a JWKS key, `typ: "cvp-lease+jwt"`, issuer, well-formed claims,
 * `tier` exactly `licensed` or `trial`, a lifetime no longer than its kind allows (`expires - issued <= LEASE[kind].ttlS`, `renew_after` in
 * `(issued, expires]`), `expires > now` (no skew: the lease ends when it says), and `jkt` equal to the caller's own key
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
    typeof c.tier !== "string" ||
    !TIERS.includes(c.tier) ||
    !isThumbprint(c.jkt) ||
    !isSeconds(c.issued) ||
    !isSeconds(c.renew_after) ||
    !isSeconds(c.expires) ||
    !(c.issued < c.renew_after && c.renew_after <= c.expires) ||
    c.expires - c.issued > LEASE[c.kind as LeaseClaims["kind"]].ttlS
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
    tier: c.tier as LeaseClaims["tier"],
  };
}
