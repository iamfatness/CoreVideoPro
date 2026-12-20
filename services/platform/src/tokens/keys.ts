// Platform signing keys from the SIGNING_KEYS secret (docs/reference/platform-api.md C4):
//   {"active":"<kid>","keys":[{"kid","private":{kty,crv,x,y,d}} | {"kid","public":{kty,crv,x,y},"retire_after"?}]}
// Anything malformed (bad JSON, an unknown member, a key that is not P-256, a private half that
// does not match its public half, an active key that is missing, public-only or retiring) makes
// the whole set invalid: issuing routes and the JWKS then answer 503. There is no fallback.

import { json, log } from "../lib/http";
import type { Jwks } from "../verify";
import { importP256Verify, isCoordinate, p256PublicJwk, type P256PublicJwk } from "../verify/jwk";
import { keysMatch, signCompact, type JwsTyp } from "./sign";

export type SigningKeys = {
  activeKid: string;
  /** `iss` of every token and lease (the ISSUER var). */
  issuer: string;
  sign(payload: object, typ: JwsTyp): Promise<string>;
  /** Published keys at `nowMs`: every key whose retire_after is absent or still in the future. */
  jwks(nowMs: number): Jwks;
};

type Entry = { kid: string; pub: P256PublicJwk; retireAfterMs?: number; signer?: CryptoKey };

const KID = /^[A-Za-z0-9._-]{1,64}$/;
const RFC3339 = /^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}(\.\d{1,9})?(Z|[+-]\d{2}:\d{2})$/;
const MAX_KEYS = 16;

function isObject(v: unknown): v is Record<string, unknown> {
  return !!v && typeof v === "object" && !Array.isArray(v);
}

function onlyMembers(o: Record<string, unknown>, allowed: string[]): boolean {
  return Object.keys(o).every((k) => allowed.includes(k));
}

async function parseEntry(v: unknown): Promise<Entry | null> {
  if (!isObject(v) || !onlyMembers(v, ["kid", "private", "public", "retire_after"])) return null;
  if (typeof v.kid !== "string" || !KID.test(v.kid)) return null;
  if ((v.private === undefined) === (v.public === undefined)) return null; // exactly one of them
  let retireAfterMs: number | undefined;
  if (v.retire_after !== undefined) {
    if (typeof v.retire_after !== "string" || !RFC3339.test(v.retire_after)) return null;
    retireAfterMs = Date.parse(v.retire_after);
    if (!Number.isFinite(retireAfterMs)) return null;
  }
  const raw = v.private ?? v.public;
  if (!isObject(raw)) return null;
  const isPrivate = v.private !== undefined;
  if (!onlyMembers(raw, isPrivate ? ["kty", "crv", "x", "y", "d"] : ["kty", "crv", "x", "y"])) return null;
  const pub = p256PublicJwk({ kty: raw.kty, crv: raw.crv, x: raw.x, y: raw.y }, true);
  if (!pub) return null;
  let verifier: CryptoKey;
  try {
    verifier = await importP256Verify(pub);
  } catch {
    return null;
  }
  if (!isPrivate) return { kid: v.kid, pub, retireAfterMs };
  if (!isCoordinate(raw.d)) return null;
  let signer: CryptoKey;
  try {
    signer = await crypto.subtle.importKey("jwk", { ...pub, d: raw.d }, { name: "ECDSA", namedCurve: "P-256" }, false, ["sign"]);
  } catch {
    return null;
  }
  // Import does not promise to check that d belongs to (x, y); a signing round trip does.
  if (!(await keysMatch(signer, verifier))) return null;
  return { kid: v.kid, pub, retireAfterMs, signer };
}

async function parse(raw: string, issuer: string): Promise<SigningKeys | null> {
  let v: unknown;
  try {
    v = JSON.parse(raw);
  } catch {
    return null;
  }
  if (!isObject(v) || !onlyMembers(v, ["active", "keys"]) || typeof v.active !== "string") return null;
  if (!Array.isArray(v.keys) || v.keys.length === 0 || v.keys.length > MAX_KEYS) return null;
  const entries: Entry[] = [];
  for (const k of v.keys) {
    const e = await parseEntry(k);
    if (!e || entries.some((x) => x.kid === e.kid)) return null;
    entries.push(e);
  }
  const active = entries.find((e) => e.kid === v.active);
  // The active key signs, so it needs its private half, and it is never on its way out.
  if (!active?.signer || active.retireAfterMs !== undefined) return null;
  const signer = active.signer;
  const activeKid = active.kid;
  return {
    activeKid,
    issuer,
    sign: (payload, typ) => signCompact(signer, activeKid, typ, payload),
    jwks: (nowMs) => ({
      keys: entries
        .filter((e) => e.retireAfterMs === undefined || e.retireAfterMs > nowMs)
        .map((e) => ({ kty: "EC", crv: "P-256", x: e.pub.x, y: e.pub.y, kid: e.kid, alg: "ES256", use: "sig" })),
    }),
  };
}

// Parsed once per isolate per secret value (and issuer).
let cache: { raw: string; issuer: string; keys: Promise<SigningKeys | null> } | null = null;

/** The signing keys, or null when SIGNING_KEYS (or ISSUER) is missing or invalid in any way. */
export function loadSigningKeys(env: Env): Promise<SigningKeys | null> {
  const raw = typeof env.SIGNING_KEYS === "string" ? env.SIGNING_KEYS : "";
  const issuer = typeof env.ISSUER === "string" ? env.ISSUER : "";
  if (raw.trim() === "" || !/^https:\/\/[^/?#\s]+$/.test(issuer)) return Promise.resolve(null);
  if (cache && cache.raw === raw && cache.issuer === issuer) return cache.keys;
  // A thrown error (e.g. WebCrypto failing) also means "not configured" (503), never a 500, and it
  // is not cached: the next request tries again. Never log the value or anything derived from it,
  // and not the error either (its message could quote key material).
  const entry: { raw: string; issuer: string; keys: Promise<SigningKeys | null> } = { raw, issuer, keys: Promise.resolve(null) };
  entry.keys = parse(raw, issuer).then(
    (k) => {
      if (!k) log("signing-keys-invalid");
      return k;
    },
    () => {
      log("signing-keys-invalid", { thrown: true });
      if (cache === entry) cache = null;
      return null;
    },
  );
  cache = entry;
  return entry.keys;
}

/** For issuing routes and the JWKS: the keys, or `503 {"error":"not-configured"}`. */
export async function signingKeysOr503(env: Env): Promise<SigningKeys | Response> {
  return (await loadSigningKeys(env)) ?? json({ error: "not-configured" }, 503);
}
