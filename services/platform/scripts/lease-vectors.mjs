#!/usr/bin/env node
// Conformance vectors for the CoreVideo Pro lease verifier (native-shell/CoreVideoPro.Licensing),
// which ports src/verify/jws.ts and lease.ts. Node 22.15+, no dependencies, no build step.
//
// It makes a throwaway SIGNING_KEYS (two fresh P-256 keys from node:crypto; never the production
// keys), signs each case with the platform's own loadSigningKeys(env).sign, or signs raw bytes when
// a case needs a header the platform never writes, and then runs the platform's verifyLease on
// every case to record the expected outcome. The C# tests must reach the same outcome.
//
// Usage: node scripts/lease-vectors.mjs --out <path>
// The output holds public keys and throwaway tokens only. It prints no token and no claim.
import { createHash, generateKeyPairSync, sign as nodeSign } from "node:crypto";
import { writeFileSync } from "node:fs";
import { loadTs } from "./lib/loadTs.mjs";

const ISSUER = "https://manage.corevideo.io";
/** 2026-12-20T00:00:00Z: the vectors' clock. */
const NOW_S = Date.UTC(2026, 11, 20) / 1000;
/** A lone high surrogate (U+D800), used as a JSON member name. */
const LONE_SURROGATE = String.fromCharCode(0xd800);

function parseOut(argv) {
  const i = argv.indexOf("--out");
  if (argv.length !== 2 || i !== 0) {
    console.error("Usage: node scripts/lease-vectors.mjs --out <path>");
    process.exit(1);
  }
  return argv[1];
}

const b64url = (buf) => Buffer.from(buf).toString("base64url");
const fromB64url = (s) => Buffer.from(s, "base64url");

function newKey() {
  const { privateKey } = generateKeyPairSync("ec", { namedCurve: "P-256" });
  const jwk = privateKey.export({ format: "jwk" });
  return { privateKey, jwk };
}

/** RFC 7638 thumbprint computed with node:crypto alone (independent of src/verify/jwk.ts). */
function thumbprint(x, y) {
  return b64url(createHash("sha256").update(`{"crv":"P-256","kty":"EC","x":"${x}","y":"${y}"}`).digest());
}

/** Raw ES256 compact JWS over an arbitrary header (for headers the platform never writes). */
function rawSign(privateKey, header, payload) {
  const input = `${b64url(JSON.stringify(header))}.${b64url(JSON.stringify(payload))}`;
  const sig = nodeSign("sha256", Buffer.from(input), { key: privateKey, dsaEncoding: "ieee-p1363" });
  return `${input}.${b64url(sig)}`;
}

async function main() {
  const out = parseOut(process.argv.slice(2));
  const { loadSigningKeys } = await loadTs("../src/tokens/keys.ts", import.meta.url);
  const { verifyLease, TokenError, jwkThumbprint } = await loadTs("../src/verify/index.ts", import.meta.url);

  // Two throwaway platform keys: A signs, B is published only.
  const a = newKey();
  const b = newKey();
  const kidA = "vec-2026-12-a";
  const kidB = "vec-2026-12-b";
  const signingKeys = JSON.stringify({
    active: kidA,
    keys: [
      { kid: kidA, private: { kty: "EC", crv: "P-256", x: a.jwk.x, y: a.jwk.y, d: a.jwk.d } },
      { kid: kidB, public: { kty: "EC", crv: "P-256", x: b.jwk.x, y: b.jwk.y } },
    ],
  });
  const keys = await loadSigningKeys({ SIGNING_KEYS: signingKeys, ISSUER });
  if (!keys) throw new Error("throwaway SIGNING_KEYS did not load");

  // A kid published twice with two different points: ambiguous, so unknown-kid.
  const dupKid = "vec-2026-12-dup";
  const dup1 = newKey();
  const dup2 = newKey();
  // A key that signs but is not published at all.
  const stranger = newKey();
  const jwks = {
    keys: [
      ...keys.jwks(NOW_S * 1000).keys,
      { kty: "EC", crv: "P-256", x: dup1.jwk.x, y: dup1.jwk.y, kid: dupKid, alg: "ES256", use: "sig" },
      { kty: "EC", crv: "P-256", x: dup2.jwk.x, y: dup2.jwk.y, kid: dupKid, alg: "ES256", use: "sig" },
    ],
  };

  // This machine's key (the verifier's own jkt) and another machine's.
  const machine = newKey();
  const jkt = thumbprint(machine.jwk.x, machine.jwk.y);
  if ((await jwkThumbprint({ kty: "EC", crv: "P-256", x: machine.jwk.x, y: machine.jwk.y })) !== jkt) {
    throw new Error("node:crypto thumbprint disagrees with src/verify/jwk.ts");
  }
  const other = newKey();
  const otherJkt = thumbprint(other.jwk.x, other.jwk.y);

  const VENUE = { renew: 86_400, ttl: 2_592_000 };
  const CLOUD = { renew: 3_600, ttl: 21_600 };
  const claims = (over = {}) => {
    const kind = over.kind ?? "venue";
    const life = kind === "cloud" ? CLOUD : VENUE;
    const issued = over.issued ?? NOW_S - 3_600;
    const c = {
      iss: ISSUER,
      lid: "l_0123456789abcdef",
      org: "o_0123456789abcdef",
      machine: "m_0123456789abcdef",
      product: "pro",
      jkt,
      issued,
      renew_after: issued + life.renew,
      expires: issued + life.ttl,
      kind,
      tier: "licensed",
      ...over,
    };
    for (const [k, v] of Object.entries(c)) if (v === undefined) delete c[k];
    return c;
  };
  const signed = (c, typ = "cvp-lease+jwt") => keys.sign(c, typ);
  const header = (over = {}) => ({ alg: "ES256", typ: "cvp-lease+jwt", kid: kidA, ...over });

  const flipPayloadBit = (jws) => {
    const [h, p, s] = jws.split(".");
    const bytes = fromB64url(p);
    bytes[bytes.length - 2] ^= 0x01;
    return `${h}.${b64url(bytes)}.${s}`;
  };
  const shortSignature = (jws) => {
    const [h, p, s] = jws.split(".");
    return `${h}.${p}.${b64url(fromB64url(s).subarray(0, 63))}`;
  };
  /** Same signature bytes, but the last base64url character has non-zero unused bits. */
  const nonCanonicalSignature = (jws) => {
    const [h, p, s] = jws.split(".");
    const alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    const last = alphabet.indexOf(s[s.length - 1]);
    // 64 bytes -> 86 chars: the last char carries 4 data bits and 2 unused bits.
    return `${h}.${p}.${s.slice(0, -1)}${alphabet[last | 0x01]}`;
  };

  const cases = [
    ["venue licensed", "ok", await signed(claims())],
    ["venue trial", "ok", await signed(claims({ tier: "trial" }))],
    ["cloud licensed", "ok", await signed(claims({ kind: "cloud", issued: NOW_S - 600 }))],
    ["cloud trial", "ok", await signed(claims({ kind: "cloud", issued: NOW_S - 600, tier: "trial" }))],
    ["venue lifetime exactly 2592000", "ok", await signed(claims({ issued: NOW_S - 10, expires: NOW_S - 10 + 2_592_000 }))],
    ["venue lifetime 2592001", "bad-claims", await signed(claims({ issued: NOW_S - 10, expires: NOW_S - 10 + 2_592_001 }))],
    ["cloud lifetime 21601", "bad-claims", await signed(claims({ kind: "cloud", issued: NOW_S - 10, expires: NOW_S - 10 + 21_601 }))],
    ["expires equals now", "expired", await signed(claims({ kind: "cloud", issued: NOW_S - 21_600 }))],
    ["expires one second after now", "ok", await signed(claims({ kind: "cloud", issued: NOW_S - 21_599 }))],
    ["issued an hour in the future", "ok", await signed(claims({ issued: NOW_S + 3_600 }))],
    ["another machine's jkt", "wrong-machine", await signed(claims({ jkt: otherJkt }))],
    ["typ at+jwt", "wrong-type", await signed(claims(), "at+jwt")],
    ["unknown kid", "unknown-kid", rawSign(stranger.privateKey, header({ kid: "vec-2026-12-none" }), claims())],
    ["kid listed twice in the jwks", "unknown-kid", rawSign(dup1.privateKey, header({ kid: dupKid }), claims())],
    ["signed by published key b", "ok", rawSign(b.privateKey, header({ kid: kidB }), claims())],
    ["alg ES384", "bad-alg", rawSign(a.privateKey, header({ alg: "ES384" }), claims())],
    ["alg none", "bad-alg", rawSign(a.privateKey, header({ alg: "none" }), claims())],
    ["extra header jku", "malformed", rawSign(a.privateKey, header({ jku: "https://example.invalid/jwks.json" }), claims())],
    ["padded base64", "malformed", (await signed(claims())).replace(".", "=.")],
    ["two segments", "malformed", (await signed(claims())).split(".").slice(0, 2).join(".")],
    ["63-byte signature", "bad-signature", shortSignature(await signed(claims()))],
    ["non-canonical signature base64", "bad-signature", nonCanonicalSignature(await signed(claims()))],
    ["flipped payload bit", "bad-signature", flipPayloadBit(await signed(claims()))],
    ["tier missing", "bad-claims", await signed(claims({ tier: undefined }))],
    ["tier gold", "bad-claims", await signed(claims({ tier: "gold" }))],
    ["product edge", "ok", await signed(claims({ product: "edge" }))],
    ["product unknown", "bad-claims", await signed(claims({ product: "zoom" }))],
    ["renew_after equals issued", "bad-claims", await signed(claims({ renew_after: NOW_S - 3_600 }))],
    ["renew_after equals expires", "ok", await signed(claims({ renew_after: NOW_S - 3_600 + 2_592_000 }))],
    ["renew_after after expires", "bad-claims", await signed(claims({ renew_after: NOW_S - 3_600 + 2_592_001 }))],
    ["wrong issuer", "bad-iss", await signed(claims({ iss: "https://manage.example.invalid" }))],
    ["lid without prefix", "bad-claims", await signed(claims({ lid: "x_0123456789abcdef" }))],
    ["org 65 characters", "bad-claims", await signed(claims({ org: `o_${"a".repeat(63)}` }))],
    ["org 64 characters", "ok", await signed(claims({ org: `o_${"a".repeat(62)}` }))],
    ["machine empty", "bad-claims", await signed(claims({ machine: "" }))],
    ["jkt not a thumbprint", "bad-claims", await signed(claims({ jkt: "abc" }))],
    ["issued fractional", "bad-claims", await signed(claims({ issued: NOW_S - 3_600.5, renew_after: NOW_S + 1000, expires: NOW_S + 2000 }))],
    ["issued negative", "bad-claims", await signed(claims({ issued: -1, renew_after: NOW_S + 1000, expires: NOW_S + 2000 }))],
    ["expires beyond safe integer", "bad-claims", await signed(claims({ expires: 2 ** 53 }))],
    ["expires as string", "bad-claims", await signed(claims({ expires: String(NOW_S + 1000) }))],
    ["kind unknown", "bad-claims", await signed(claims({ kind: "forever" }))],
    // A member name that is a lone UTF-16 surrogate (JSON.stringify writes it as an escape). The
    // platform refuses it in the header (not alg/typ/kid) and ignores it in the payload; the C#
    // port refuses both as malformed (its ruling: System.Text.Json cannot read the name), so the
    // payload case records that divergence as its fourth element.
    ["header member named by a lone surrogate", "malformed", rawSign(a.privateKey, { ...header(), [LONE_SURROGATE]: 1 }, claims())],
    ["payload member named by a lone surrogate", "ok", await signed({ ...claims(), [LONE_SURROGATE]: 1 }), "malformed"],
  ];

  const vectors = [];
  const mismatches = [];
  for (const [name, want, jws, port] of cases) {
    let expect;
    let got;
    try {
      got = await verifyLease(jws, { jwks, issuer: ISSUER, nowS: NOW_S, jkt });
      expect = "ok";
    } catch (e) {
      if (!(e instanceof TokenError)) throw new Error(`case "${name}": verifier threw a non-TokenError`);
      expect = e.reason;
    }
    // The platform verifier is the oracle, but a regression there must not be recorded silently:
    // each case states the outcome the spec requires, and generation fails when TS disagrees.
    if (expect !== want) mismatches.push(`"${name}": platform verifier says ${expect}, spec says ${want}`);
    const v = expect === "ok" ? { name, jws, expect, claims: got } : { name, jws, expect };
    // portExpect: the C# port's ruling where it is stricter than TS (refusing direction only).
    if (port !== undefined) {
      if (port === "ok") throw new Error(`case "${name}": a port divergence may only refuse`);
      v.portExpect = port;
    }
    vectors.push(v);
  }
  if (mismatches.length) throw new Error(`src/verify disagrees with the expected outcomes:\n${mismatches.join("\n")}`);

  const thumbKey = newKey();
  const fixture = {
    note: "Generated by services/platform/scripts/lease-vectors.mjs with throwaway keys; expectations come from src/verify/lease.ts. Regenerate, never hand-edit.",
    jwks,
    issuer: ISSUER,
    jkt,
    nowS: NOW_S,
    thumbprint: { x: thumbKey.jwk.x, y: thumbKey.jwk.y, jkt: thumbprint(thumbKey.jwk.x, thumbKey.jwk.y) },
    cases: vectors,
  };
  writeFileSync(out, JSON.stringify(fixture, null, 2) + "\n");
  const tally = {};
  for (const v of vectors) tally[v.expect] = (tally[v.expect] ?? 0) + 1;
  console.log(`wrote ${vectors.length} vectors to ${out}: ${Object.entries(tally).map(([k, n]) => `${k} ${n}`).join(", ")}`);
}

await main();
