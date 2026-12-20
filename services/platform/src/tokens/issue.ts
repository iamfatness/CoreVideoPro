// Access tokens (C1) and leases (C2), docs/reference/platform-api.md. Claims are written out
// explicitly here, so a token never carries anything the contract does not list.

import { randomToken } from "../lib/crypto";
import { isThumbprint, LEASE, LEASE_TIERS, MACHINE_PRODUCTS, PERSON_PRODUCTS, type LeaseClaims } from "../verify";
import type { SigningKeys } from "./keys";

export const ACCESS_TTL_S = 3600;

/** Lease lifetimes by kind, seconds. Defined in src/verify/lease.ts (one source for issuer and verifier). */
export { LEASE };

function assertSeconds(v: number, what: string): void {
  if (!Number.isSafeInteger(v) || v < 0) throw new Error(`${what} must be integer seconds`);
}

function assertShows(shows: string[] | "*"): void {
  if (shows !== "*" && !(Array.isArray(shows) && shows.every((s) => typeof s === "string" && s.length > 0))) throw new Error("bad shows");
}

/** Machine access token: `cnf.jkt` binds it to the machine key; `roles` is always empty. */
export async function issueMachineAccessToken(
  keys: SigningKeys,
  m: { machine_id: string; org_id: string; product: string; shows: string[] | "*"; jkt: string },
  nowS: number,
): Promise<{ token: string; jti: string; exp: number }> {
  assertSeconds(nowS, "nowS");
  if (!(MACHINE_PRODUCTS as readonly string[]).includes(m.product)) throw new Error("bad machine product");
  if (!m.machine_id.startsWith("m_") || !m.org_id.startsWith("o_") || !isThumbprint(m.jkt)) throw new Error("bad machine token input");
  assertShows(m.shows);
  const jti = randomToken(16);
  const exp = nowS + ACCESS_TTL_S;
  const token = await keys.sign(
    {
      iss: keys.issuer,
      sub: m.machine_id,
      org: m.org_id,
      kind: "machine",
      product: m.product,
      roles: [],
      shows: m.shows,
      cnf: { jkt: m.jkt },
      iat: nowS,
      exp,
      jti,
    },
    "at+jwt",
  );
  return { token, jti, exp };
}

/** Person access token (format fixed in phase 1, first issued in phase 3): no `cnf`. */
export async function issuePersonAccessToken(
  keys: SigningKeys,
  p: { person_id: string; org_id: string; products: string[]; roles: string[]; shows: string[] | "*" },
  nowS: number,
): Promise<{ token: string; jti: string; exp: number }> {
  assertSeconds(nowS, "nowS");
  if (!p.person_id.startsWith("p_") || !p.org_id.startsWith("o_")) throw new Error("bad person token input");
  if (!p.products.every((x) => (PERSON_PRODUCTS as readonly string[]).includes(x))) throw new Error("bad person products");
  assertShows(p.shows);
  const jti = randomToken(16);
  const exp = nowS + ACCESS_TTL_S;
  const token = await keys.sign(
    {
      iss: keys.issuer,
      sub: p.person_id,
      org: p.org_id,
      kind: "person",
      product: [...p.products],
      roles: [...p.roles],
      shows: p.shows,
      iat: nowS,
      exp,
      jti,
    },
    "at+jwt",
  );
  return { token, jti, exp };
}

/** `issued`, `renew_after` and `expires` for a lease of `kind` issued at `issuedS`. */
export function leaseTimes(kind: LeaseClaims["kind"], issuedS: number): Pick<LeaseClaims, "issued" | "renew_after" | "expires"> {
  return { issued: issuedS, renew_after: issuedS + LEASE[kind].renewAfterS, expires: issuedS + LEASE[kind].ttlS };
}

/**
 * Signs a lease (`typ: "cvp-lease+jwt"`). The times must be exactly leaseTimes(kind, issued) and the
 * tier `licensed` or `trial`; anything else throws.
 */
export async function signLease(keys: SigningKeys, l: Omit<LeaseClaims, "iss">): Promise<string> {
  for (const [k, v] of [
    ["issued", l.issued],
    ["renew_after", l.renew_after],
    ["expires", l.expires],
  ] as const) {
    assertSeconds(v, k);
  }
  if (!Object.hasOwn(LEASE, l.kind)) throw new Error("bad lease input");
  if (l.expires - l.issued !== LEASE[l.kind].ttlS || l.renew_after - l.issued !== LEASE[l.kind].renewAfterS) {
    throw new Error(`lease lifetime must be the contract's for a ${l.kind} lease`);
  }
  if (!(MACHINE_PRODUCTS as readonly string[]).includes(l.product) || !isThumbprint(l.jkt)) throw new Error("bad lease input");
  if (!(LEASE_TIERS as readonly string[]).includes(l.tier)) throw new Error("bad lease input");
  if (!l.lid.startsWith("l_") || !l.org.startsWith("o_") || !l.machine.startsWith("m_")) throw new Error("bad lease ids");
  return keys.sign(
    {
      iss: keys.issuer,
      lid: l.lid,
      org: l.org,
      machine: l.machine,
      product: l.product,
      jkt: l.jkt,
      issued: l.issued,
      renew_after: l.renew_after,
      expires: l.expires,
      kind: l.kind,
      tier: l.tier,
    },
    "cvp-lease+jwt",
  );
}
