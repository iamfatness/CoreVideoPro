// Signing keys, JWKS (R1), access tokens (C1) and leases (C2), docs/reference/platform-api.md.
import { createExecutionContext, env } from "cloudflare:test";
import { createHash, generateKeyPairSync } from "node:crypto";
import { describe, expect, it, vi } from "vitest";
import worker from "../src/index";
import { ACCESS_TTL_S, LEASE, issueMachineAccessToken, issuePersonAccessToken, signLease } from "../src/tokens/issue";
import { loadSigningKeys, signingKeysOr503, type SigningKeys } from "../src/tokens/keys";
import { jwkThumbprint, LEASE as VERIFY_LEASE, TokenError, verifyAccessToken, verifyLease, type Jwks, type LeaseClaims } from "../src/verify";
import { mg, ORIGIN } from "./helpers";
import { b64u, machineKey } from "./machineKey";

const ISS = "https://manage.corevideo.io";
const ACTIVE = "2026-12-test";
const nowS = () => Math.floor(Date.now() / 1000);

async function keys(): Promise<SigningKeys> {
  const k = await loadSigningKeys(env);
  if (!k) throw new Error("test SIGNING_KEYS did not load");
  return k;
}

/** SigningKeys whose active key is one of the retired test keys (to sign as an old key). */
async function keysAs(kid: string): Promise<SigningKeys> {
  const priv = JSON.parse(env.TEST_SIGNING_PRIVATE)[kid];
  const k = await loadSigningKeys({ ...env, SIGNING_KEYS: JSON.stringify({ active: kid, keys: [{ kid, private: priv }] }) });
  if (!k) throw new Error(`could not load ${kid}`);
  return k;
}

function parts(jwt: string): { header: Record<string, unknown>; payload: Record<string, unknown> } {
  const dec = (s: string) => JSON.parse(atob(s.replace(/-/g, "+").replace(/_/g, "/")));
  const [h, p] = jwt.split(".");
  return { header: dec(h), payload: dec(p) };
}

function withHeader(jwt: string, header: object): string {
  const [, p, s] = jwt.split(".");
  return `${b64u(JSON.stringify(header))}.${p}.${s}`;
}

async function reason(p: Promise<unknown>): Promise<string> {
  try {
    await p;
  } catch (e) {
    if (e instanceof TokenError) return e.reason;
    throw e;
  }
  return "accepted";
}

async function machineToken(k: SigningKeys, at: number, jkt: string) {
  return issueMachineAccessToken(k, { machine_id: "m_AAAAAAAAAAAAAAAA", org_id: "o_BBBBBBBBBBBBBBBB", product: "pro", shows: "*", jkt }, at);
}

function lease(kind: "venue" | "cloud", issued: number, jkt: string): Omit<LeaseClaims, "iss"> {
  return {
    lid: "l_CCCCCCCCCCCCCCCC",
    org: "o_BBBBBBBBBBBBBBBB",
    machine: "m_AAAAAAAAAAAAAAAA",
    product: "edge",
    jkt,
    issued,
    renew_after: issued + LEASE[kind].renewAfterS,
    expires: issued + LEASE[kind].ttlS,
    kind,
    tier: "licensed",
  };
}

describe("signing keys and JWKS (R1, C4)", () => {
  it("jwks lists active and not-yet-retired keys only, cacheable", async () => {
    const res = await mg("/.well-known/jwks.json");
    expect(res.status).toBe(200);
    expect(res.headers.get("cache-control")).toBe("public, max-age=300");
    expect(res.headers.get("x-frame-options")).toBe("DENY");
    const body = (await res.json()) as Jwks;
    expect(body.keys.map((k) => k.kid).sort()).toEqual(["2026-06-soon", ACTIVE]);
    for (const k of body.keys) {
      expect(Object.keys(k).sort()).toEqual(["alg", "crv", "kid", "kty", "use", "x", "y"]);
      expect(k).toMatchObject({ kty: "EC", crv: "P-256", alg: "ES256", use: "sig" });
      expect(k).not.toHaveProperty("d");
    }
    expect(JSON.stringify(body)).not.toContain("2026-01-gone");
  });

  it("jwks and issuing are 503 not-configured without SIGNING_KEYS", async () => {
    const bad = [
      "",
      '{"active":"x","keys":[]}',
      "not json",
      '{"active":"x","keys":[{"kid":"x","public":' + JSON.stringify((await keys()).jwks(Date.now()).keys[0]) + "}]}",
    ];
    for (const SIGNING_KEYS of bad) {
      const e = { ...env, SIGNING_KEYS };
      expect(await loadSigningKeys(e), SIGNING_KEYS).toBeNull();
      const res = await worker.fetch(new Request(`${ORIGIN}/.well-known/jwks.json`), e, createExecutionContext());
      expect(res.status, SIGNING_KEYS).toBe(503);
      expect(await res.json()).toEqual({ error: "not-configured" });
      const gate = await signingKeysOr503(e);
      expect(gate).toBeInstanceOf(Response);
      expect((gate as Response).status).toBe(503);
    }
    const { SIGNING_KEYS: _drop, ...missing } = env;
    expect(await loadSigningKeys(missing as unknown as Env)).toBeNull();
  });

  it("SIGNING_KEYS that is malformed in any way fails closed", async () => {
    const good = JSON.parse(env.SIGNING_KEYS);
    const priv = good.keys[0].private;
    const other = JSON.parse(env.TEST_SIGNING_PRIVATE)["2026-06-soon"];
    const variants: unknown[] = [
      { ...good, active: "missing" },
      { ...good, active: "2026-06-soon" }, // active key has no private half
      { ...good, keys: [...good.keys, good.keys[0]] }, // duplicate kid
      { ...good, extra: 1 },
      { active: ACTIVE, keys: [{ kid: ACTIVE, private: { ...priv, d: other.d } }] }, // d does not match x,y
      { active: ACTIVE, keys: [{ kid: ACTIVE, private: { ...priv, crv: "P-384" } }] },
      { active: ACTIVE, keys: [{ kid: ACTIVE, private: { ...priv, kty: "RSA" } }] },
      { active: ACTIVE, keys: [{ kid: ACTIVE, private: { ...priv, alg: "ES256" } }] }, // unknown member
      { active: ACTIVE, keys: [{ kid: ACTIVE, private: { ...priv, x: priv.x + "A" } }] },
      { active: ACTIVE, keys: [{ kid: ACTIVE, private: priv, public: { kty: "EC", crv: "P-256", x: priv.x, y: priv.y } }] },
      { active: ACTIVE, keys: [{ kid: ACTIVE, private: priv, retire_after: "2099-01-01T00:00:00Z" }] }, // active cannot retire
      { active: ACTIVE, keys: [{ kid: ACTIVE, private: priv }, { kid: "old", public: { kty: "EC", crv: "P-256", x: other.x, y: other.y, d: other.d } }] },
      { active: ACTIVE, keys: [{ kid: ACTIVE, private: priv }, { kid: "old", public: { kty: "EC", crv: "P-256", x: other.x, y: other.y }, retire_after: "soon" }] },
      { active: ACTIVE, keys: [{ kid: "bad kid!", private: priv }] },
      [good],
      null,
    ];
    for (const v of variants) expect(await loadSigningKeys({ ...env, SIGNING_KEYS: JSON.stringify(v) }), JSON.stringify(v).slice(0, 80)).toBeNull();
    expect(await loadSigningKeys({ ...env, ISSUER: "" })).toBeNull();
    // The minimal valid form loads.
    expect(await loadSigningKeys({ ...env, SIGNING_KEYS: JSON.stringify({ active: ACTIVE, keys: [{ kid: ACTIVE, private: priv }] }) })).not.toBeNull();
  });
});

describe("signing keys: a thrown error while loading", () => {
  it("is not configured (null, 503), logs signing-keys-invalid, and is not cached", async () => {
    // A value no other test loads, so the per-isolate cache starts cold for it.
    const raw = ` ${env.SIGNING_KEYS} `;
    const e = { ...env, SIGNING_KEYS: raw };
    const logs: string[] = [];
    const logSpy = vi.spyOn(console, "log").mockImplementation((line: unknown) => void logs.push(String(line)));
    const signSpy = vi.spyOn(crypto.subtle, "sign").mockRejectedValue(new Error("boom"));
    try {
      expect(await loadSigningKeys(e)).toBeNull();
      const res = await worker.fetch(new Request(`${ORIGIN}/.well-known/jwks.json`), e, createExecutionContext());
      expect(res.status).toBe(503);
      expect(await res.json()).toEqual({ error: "not-configured" });
    } finally {
      signSpy.mockRestore();
      logSpy.mockRestore();
    }
    expect(logs.some((l) => l.includes('"event":"signing-keys-invalid"'))).toBe(true);
    expect(logs.join(" ")).not.toContain("boom");
    // Once signing works again, the same secret loads.
    const k = await loadSigningKeys(e);
    expect(k?.activeKid).toBe(ACTIVE);
  });
});

describe("access tokens (C1)", () => {
  it("machine access token has exactly the spec 7.3 claims", async () => {
    const k = await keys();
    const m = await machineKey();
    const at = nowS();
    const { token, jti, exp } = await machineToken(k, at, m.jkt);
    const { header, payload } = parts(token);
    expect(header).toEqual({ alg: "ES256", typ: "at+jwt", kid: ACTIVE });
    expect(Object.keys(payload).sort()).toEqual(["cnf", "exp", "iat", "iss", "jti", "kind", "org", "product", "roles", "shows", "sub"]);
    expect(payload).toMatchObject({ iss: ISS, sub: "m_AAAAAAAAAAAAAAAA", org: "o_BBBBBBBBBBBBBBBB", kind: "machine", product: "pro", roles: [], shows: "*" });
    expect(payload.exp).toBe(exp);
    expect((payload.exp as number) - (payload.iat as number)).toBe(3600);
    expect(ACCESS_TTL_S).toBe(3600);
    expect(payload.jti).toBe(jti);
    expect(jti).toMatch(/^[A-Za-z0-9_-]{22}$/);
    expect(payload.cnf).toEqual({ jkt: await jwkThumbprint(m.jwk) });
    expect(token.split(".")[2]).toMatch(/^[A-Za-z0-9_-]{86}$/); // 64-byte r||s
    const claims = await verifyAccessToken(token, { jwks: k.jwks(Date.now()), issuer: ISS, nowS: at });
    expect(claims.cnf).toEqual({ jkt: m.jkt });
    const second = await machineToken(k, at, m.jkt);
    expect(second.jti).not.toBe(jti);
  });

  it("person access token has no cnf and product is an array", async () => {
    const k = await keys();
    const { token } = await issuePersonAccessToken(
      k,
      { person_id: "p_DDDDDDDDDDDDDDDD", org_id: "o_BBBBBBBBBBBBBBBB", products: ["pro", "volt"], roles: ["admin", "td"], shows: ["s_EEEEEEEEEEEEEEEE"] },
      nowS(),
    );
    const { header, payload } = parts(token);
    expect(header.typ).toBe("at+jwt");
    expect(Object.keys(payload).sort()).toEqual(["exp", "iat", "iss", "jti", "kind", "org", "product", "roles", "shows", "sub"]);
    expect(payload).toMatchObject({ kind: "person", sub: "p_DDDDDDDDDDDDDDDD", product: ["pro", "volt"], roles: ["admin", "td"], shows: ["s_EEEEEEEEEEEEEEEE"] });
    const claims = await verifyAccessToken(token, { jwks: k.jwks(Date.now()), issuer: ISS, nowS: nowS() });
    expect(claims.kind).toBe("person");
    expect(claims.cnf).toBeUndefined();
  });

  it("verifyAccessToken rejects: tampered payload, unknown kid, alg none, alg HS256, typ cvp-lease+jwt, exp past by 61 s, iat 61 s in future, machine without cnf", async () => {
    const k = await keys();
    const jwks = k.jwks(Date.now());
    const m = await machineKey();
    const now = nowS();
    const v = (t: string, o: Partial<{ issuer: string; nowS: number }> = {}) => reason(verifyAccessToken(t, { jwks, issuer: ISS, nowS: now, ...o }));
    const { token } = await machineToken(k, now, m.jkt);
    expect(await v(token)).toBe("accepted");

    const [h, p, s] = token.split(".");
    const tampered = `${h}.${b64u(JSON.stringify({ ...parts(token).payload, org: "o_ZZZZZZZZZZZZZZZZ" }))}.${s}`;
    expect(await v(tampered)).toBe("bad-signature");
    expect(await v(withHeader(token, { alg: "ES256", typ: "at+jwt", kid: "nope" }))).toBe("unknown-kid");
    expect(await v(withHeader(token, { alg: "ES256", typ: "at+jwt" }))).toBe("unknown-kid");
    expect(await v(withHeader(token, { alg: "none", typ: "at+jwt", kid: ACTIVE }))).toBe("bad-alg");
    expect(await v(`${b64u(JSON.stringify({ alg: "none", typ: "at+jwt", kid: ACTIVE }))}.${p}.`)).not.toBe("accepted");
    expect(await v(withHeader(token, { alg: "HS256", typ: "at+jwt", kid: ACTIVE }))).toBe("bad-alg");
    expect(await v(withHeader(token, { alg: "ES256", typ: "AT+JWT", kid: ACTIVE }))).toBe("wrong-type");
    expect(await v(withHeader(token, { alg: "ES256", typ: "at+jwt", kid: ACTIVE, crit: ["exp"] }))).toBe("malformed");
    expect(await v(await k.sign(parts(token).payload, "cvp-lease+jwt"))).toBe("wrong-type");

    expect(await v((await machineToken(k, now - 3661, m.jkt)).token)).toBe("expired");
    expect(await v((await machineToken(k, now - 3660, m.jkt)).token)).toBe("expired"); // exp == now - 60
    expect(await v((await machineToken(k, now + 61, m.jkt)).token)).toBe("iat-in-future");
    expect(await v((await machineToken(k, now + 60, m.jkt)).token)).toBe("accepted");

    const { cnf: _cnf, ...noCnf } = parts(token).payload;
    expect(await v(await k.sign(noCnf, "at+jwt"))).toBe("bad-claims");
    expect(await v(await k.sign({ ...noCnf, cnf: { jkt: "short" } }, "at+jwt"))).toBe("bad-claims");
    expect(await v(await k.sign({ ...parts(token).payload, kind: "robot" }, "at+jwt"))).toBe("bad-claims");
    expect(await v(await k.sign({ ...parts(token).payload, roles: ["admin"] }, "at+jwt"))).toBe("bad-claims");
    expect(await v(await k.sign({ ...parts(token).payload, sub: "p_DDDDDDDDDDDDDDDD" }, "at+jwt"))).toBe("bad-claims");
    expect(await v(await k.sign({ ...parts(token).payload, exp: now - 1, iat: now }, "at+jwt"))).toBe("bad-claims");
    // Lifetime is fixed at 3600 s; a verifier allows the 60 s skew on top and no more.
    expect(await v(await k.sign({ ...parts(token).payload, iat: now, exp: now + 3600 + 61 }, "at+jwt"))).toBe("bad-claims");
    expect(await v(await k.sign({ ...parts(token).payload, iat: now, exp: now + 365 * 86_400 }, "at+jwt"))).toBe("bad-claims");
    expect(await v(await k.sign({ ...parts(token).payload, iat: now, exp: now + 3600 }, "at+jwt"))).toBe("accepted");
    expect(await v(await k.sign({ ...parts(token).payload, iat: String(now) }, "at+jwt"))).toBe("bad-claims");
    expect(await v(token, { issuer: "https://evil.example" })).toBe("bad-iss");

    // Signature must be exactly 64 raw bytes: a DER-encoded or truncated signature is refused.
    expect(await v(`${h}.${p}.${s.slice(0, 85)}`)).not.toBe("accepted");
    expect(await v(`${h}.${p}.${s}AAAA`)).toBe("bad-signature");
    expect(await v(`${h}.${p}`)).toBe("malformed");
    expect(await v(`${h}.${p}.${s}.x`)).toBe("malformed");
    expect(await v(`${h}=.${p}.${s}`)).toBe("malformed");
    expect(await v(`${b64u("[1]")}.${p}.${s}`)).toBe("malformed");
  });

  it("verifyAccessToken accepts exp 59 s past (skew)", async () => {
    const k = await keys();
    const m = await machineKey();
    const now = nowS();
    const { token } = await machineToken(k, now - 3659, m.jkt);
    const claims = await verifyAccessToken(token, { jwks: k.jwks(Date.now()), issuer: ISS, nowS: now });
    expect(claims.exp).toBe(now - 59);
  });
});

describe("leases (C2)", () => {
  it("lease claims and lifetimes", async () => {
    const k = await keys();
    const m = await machineKey();
    const now = nowS();
    expect(LEASE).toEqual({ venue: { renewAfterS: 86_400, ttlS: 1_209_600 }, cloud: { renewAfterS: 3_600, ttlS: 21_600 } });
    for (const [kind, ttl, renew] of [
      ["venue", 1_209_600, 86_400],
      ["cloud", 21_600, 3_600],
    ] as const) {
      const jws = await signLease(k, lease(kind, now, m.jkt));
      const { header, payload } = parts(jws);
      expect(header).toEqual({ alg: "ES256", typ: "cvp-lease+jwt", kid: ACTIVE });
      expect(Object.keys(payload).sort()).toEqual(["expires", "issued", "iss", "jkt", "kind", "lid", "machine", "org", "product", "renew_after", "tier"].sort());
      expect((payload.expires as number) - (payload.issued as number)).toBe(ttl);
      expect((payload.renew_after as number) - (payload.issued as number)).toBe(renew);
      expect(payload.iss).toBe(ISS);
      const claims = await verifyLease(jws, { jwks: k.jwks(Date.now()), issuer: ISS, nowS: now, jkt: m.jkt });
      expect(claims).toEqual({ iss: ISS, ...lease(kind, now, m.jkt) });
    }
  });

  it("verifyLease rejects another machine key (wrong-machine), an access token (wrong-type), and expires <= now", async () => {
    const k = await keys();
    const jwks = k.jwks(Date.now());
    const m = await machineKey();
    const other = await machineKey();
    const now = nowS();
    const jws = await signLease(k, lease("cloud", now, m.jkt));
    const v = (t: string, o: Partial<{ nowS: number; jkt: string }> = {}) => reason(verifyLease(t, { jwks, issuer: ISS, nowS: now, jkt: m.jkt, ...o }));
    expect(await v(jws)).toBe("accepted");
    expect(await v(jws, { jkt: other.jkt })).toBe("wrong-machine");
    expect(await v((await machineToken(k, now, m.jkt)).token)).toBe("wrong-type");
    expect(await v(jws, { nowS: now + 21_600 })).toBe("expired");
    expect(await v(jws, { nowS: now + 21_599 })).toBe("accepted");
    expect(await v(await k.sign({ ...parts(jws).payload, kind: "forever" }, "cvp-lease+jwt"))).toBe("bad-claims");
    expect(await v(await k.sign({ ...parts(jws).payload, product: "volt" }, "cvp-lease+jwt"))).toBe("bad-claims");
    // tier is `licensed` or `trial` (spec 8.6), nothing else, and never missing.
    expect(await v(await signLease(k, { ...lease("cloud", now, m.jkt), tier: "trial" }))).toBe("accepted");
    expect((await verifyLease(await signLease(k, { ...lease("cloud", now, m.jkt), tier: "trial" }), { jwks, issuer: ISS, nowS: now, jkt: m.jkt })).tier).toBe("trial");
    for (const tier of ["free", "", 1, null, undefined]) {
      expect(await v(await k.sign({ ...parts(jws).payload, tier }, "cvp-lease+jwt")), String(tier)).toBe("bad-claims");
    }
    await expect(signLease(k, { ...lease("cloud", now, m.jkt), tier: "free" as "trial" })).rejects.toThrow(/bad lease input/);
    // An access token is never accepted as a lease and a lease never as an access token.
    expect(await reason(verifyAccessToken(jws, { jwks, issuer: ISS, nowS: now }))).toBe("wrong-type");
  });

  it("lease lifetime is fixed by kind: signLease refuses other times, verifyLease caps them (bad-claims)", async () => {
    const k = await keys();
    const jwks = k.jwks(Date.now());
    const m = await machineKey();
    const now = nowS();
    const YEAR = 365 * 86_400;
    // One source of truth: the issuer uses the verifier's constants.
    expect(LEASE).toBe(VERIFY_LEASE);
    // The issuer signs only the contract's lifetimes.
    const venue = lease("venue", now, m.jkt);
    await expect(signLease(k, { ...venue, expires: now + 10 * YEAR })).rejects.toThrow(/lease lifetime/);
    await expect(signLease(k, { ...venue, expires: venue.expires - 1 })).rejects.toThrow(/lease lifetime/);
    await expect(signLease(k, { ...venue, renew_after: venue.renew_after + 1 })).rejects.toThrow(/lease lifetime/);
    await expect(signLease(k, { ...lease("cloud", now, m.jkt), expires: now + LEASE.venue.ttlS })).rejects.toThrow(/lease lifetime/);
    // The verifier refuses a lease that outlives its kind, even if a key signed it.
    const v = (claims: object, at = now) => reason(k.sign({ iss: ISS, ...claims }, "cvp-lease+jwt").then((t) => verifyLease(t, { jwks, issuer: ISS, nowS: at, jkt: m.jkt })));
    expect(await v({ ...venue, expires: now + 10 * YEAR }, now + 5 * YEAR)).toBe("bad-claims");
    expect(await v({ ...venue, expires: venue.expires + 1 })).toBe("bad-claims");
    expect(await v({ ...lease("cloud", now, m.jkt), expires: now + LEASE.venue.ttlS })).toBe("bad-claims");
    // renew_after must lie in (issued, expires].
    expect(await v({ ...venue, renew_after: now })).toBe("bad-claims");
    expect(await v({ ...venue, renew_after: venue.expires + 1 })).toBe("bad-claims");
    expect(await v({ ...venue, renew_after: venue.expires })).toBe("accepted");
    // A shorter lease (cap, not exact) and the exact one still verify.
    expect(await v({ ...venue, expires: venue.expires - 1 })).toBe("accepted");
    expect(await v(venue)).toBe("accepted");
  });

  it("a lease signed by a retired-but-listed key still verifies; removed key → unknown-kid", async () => {
    const jwks = (await keys()).jwks(Date.now());
    const m = await machineKey();
    const now = nowS();
    const old = await signLease(await keysAs("2026-06-soon"), lease("venue", now, m.jkt));
    expect(parts(old).header.kid).toBe("2026-06-soon");
    expect(await reason(verifyLease(old, { jwks, issuer: ISS, nowS: now, jkt: m.jkt }))).toBe("accepted");
    const removed = await signLease(await keysAs("2026-01-gone"), lease("venue", now, m.jkt));
    expect(await reason(verifyLease(removed, { jwks, issuer: ISS, nowS: now, jkt: m.jkt }))).toBe("unknown-kid");
  });
});

describe("RFC 7638 thumbprint", () => {
  it("rfc 7638 thumbprint matches the RFC 7638 section 3.1 style vector computed with node:crypto", async () => {
    const jwk = generateKeyPairSync("ec", { namedCurve: "P-256" }).publicKey.export({ format: "jwk" });
    const pub = { kty: "EC" as const, crv: "P-256" as const, x: jwk.x as string, y: jwk.y as string };
    // Section 3.1: required members only, lexicographic order, no whitespace, SHA-256, base64url.
    const canonical = `{"crv":"P-256","kty":"EC","x":"${pub.x}","y":"${pub.y}"}`;
    const expected = createHash("sha256").update(canonical).digest("base64url");
    expect(await jwkThumbprint(pub)).toBe(expected);
    // Member order in the input object does not matter; extra members are not part of it.
    expect(await jwkThumbprint({ y: pub.y, x: pub.x, crv: "P-256", kty: "EC" })).toBe(expected);
    await expect(jwkThumbprint({ ...pub, x: "AAAA" })).rejects.toThrow();
  });
});
