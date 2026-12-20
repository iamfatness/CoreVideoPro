// DPoP proofs (RFC 9449; docs/reference/platform-api.md C3): verifyDpop and the replay check.
import { createScheduledController, env } from "cloudflare:test";
import { describe, expect, it } from "vitest";
import worker from "../src/index";
import type { Ctx } from "../src/router";
import { checkDpop, DPOP_JTI_TTL_MS } from "../src/tokens/checkDpop";
import { DpopError, DPOP_MAX_SKEW_S, verifyDpop } from "../src/verify";
import { ORIGIN } from "./helpers";
import { b64u, machineKey, sha256b64u } from "./machineKey";

const HTU = "https://manage.corevideo.io/api/machine/token";
const nowS = () => Math.floor(Date.now() / 1000);

async function reason(p: Promise<unknown>): Promise<string> {
  try {
    await p;
  } catch (e) {
    if (e instanceof DpopError) return e.reason;
    throw e;
  }
  return "accepted";
}

function ctxFor(path: string, headers: Record<string, string>, method = "POST"): Ctx {
  const req = new Request(ORIGIN + path, { method, headers });
  return { req, env, url: new URL(req.url), params: {}, now: Date.now() };
}

describe("DPoP proofs (C3)", () => {
  it("valid proof returns the jkt", async () => {
    const m = await machineKey();
    const now = nowS();
    const proof = await m.proof("POST", HTU, { iat: now, jti: "jti-0123456789abcdef" });
    const r = await verifyDpop(proof, { method: "POST", htu: HTU, nowS: now });
    expect(r.jkt).toBe(m.jkt);
    expect(r.jti).toBe("jti-0123456789abcdef");
    expect(r.iat).toBe(now);
    expect(r.jwk).toEqual(m.jwk);
    // Bound to the expected key and an access token.
    const at = "header.payload.signature";
    const bound = await m.proof("GET", HTU, { accessToken: at });
    expect((await verifyDpop(bound, { method: "GET", htu: HTU, nowS: now, accessToken: at, expectedJkt: m.jkt })).jkt).toBe(m.jkt);
    const other = await machineKey();
    expect(await reason(verifyDpop(bound, { method: "GET", htu: HTU, nowS: now, accessToken: at, expectedJkt: other.jkt }))).toBe("wrong-key");
  });

  it("dpop iat skew: 300 s accepted, 301 s rejected", async () => {
    const m = await machineKey();
    const now = nowS();
    const v = async (iat: number) => reason(verifyDpop(await m.proof("POST", HTU, { iat }), { method: "POST", htu: HTU, nowS: now }));
    expect(await v(now - 300)).toBe("accepted");
    expect(await v(now + 300)).toBe("accepted");
    expect(await v(now - 301)).toBe("bad-iat");
    expect(await v(now + 301)).toBe("bad-iat");
    expect(await reason(verifyDpop(await m.proof("POST", HTU, { iat: now + 30 }), { method: "POST", htu: HTU, nowS: now, maxSkewS: 29 }))).toBe("bad-iat");
  });

  it("rejects: wrong htm, wrong htu, query string in htu, missing ath with access token, wrong ath, jwk with d, alg ES384, typ jwt, bad signature", async () => {
    const m = await machineKey();
    const now = nowS();
    const at = "the.access.token";
    const v = async (proof: string, o: { method?: string; accessToken?: string } = {}) =>
      reason(verifyDpop(proof, { method: o.method ?? "POST", htu: HTU, nowS: now, ...(o.accessToken !== undefined ? { accessToken: o.accessToken } : {}) }));

    expect(await v(await m.proof("POST", HTU))).toBe("accepted");
    expect(await v(await m.proof("GET", HTU))).toBe("bad-htm");
    expect(await v(await m.proof("post", HTU))).toBe("bad-htm");
    expect(await v(await m.proof("POST", "https://manage.corevideo.io/api/machine/lease"))).toBe("bad-htu");
    expect(await v(await m.proof("POST", "https://evil.example/api/machine/token"))).toBe("bad-htu");
    expect(await v(await m.proof("POST", "http://manage.corevideo.io/api/machine/token"))).toBe("bad-htu");
    expect(await v(await m.proof("POST", `${HTU}?a=1`))).toBe("bad-htu");
    expect(await v(await m.proof("POST", `${HTU}?`))).toBe("bad-htu");
    expect(await v(await m.proof("POST", `${HTU}#x`))).toBe("bad-htu");
    expect(await v(await m.proof("POST", "https://user@manage.corevideo.io/api/machine/token"))).toBe("bad-htu");
    // Syntax-based normalisation (RFC 9449 4.3 step 9): host case and the default port do not matter.
    expect(await v(await m.proof("POST", "https://MANAGE.corevideo.io:443/api/machine/token"))).toBe("accepted");

    expect(await v(await m.proof("POST", HTU), { accessToken: at })).toBe("bad-ath");
    expect(await v(await m.proof("POST", HTU, { ath: await sha256b64u("another.access.token") }), { accessToken: at })).toBe("bad-ath");
    expect(await v(await m.proof("POST", HTU, { accessToken: at }), { accessToken: at })).toBe("accepted");

    expect(await v(await m.proof("POST", HTU, { header: { jwk: { ...m.jwk, d: m.privateJwk.d } } }))).toBe("bad-jwk");
    expect(await v(await m.proof("POST", HTU, { header: { jwk: { ...m.jwk, crv: "P-384" } } }))).toBe("bad-jwk");
    expect(await v(await m.proof("POST", HTU, { header: { jwk: undefined } }))).toBe("bad-jwk");
    expect(await v(await m.proof("POST", HTU, { header: { alg: "ES384" } }))).toBe("bad-alg");
    expect(await v(await m.proof("POST", HTU, { header: { alg: "none" } }))).toBe("bad-alg");
    expect(await v(await m.proof("POST", HTU, { header: { typ: "jwt" } }))).toBe("bad-typ");
    expect(await v(await m.proof("POST", HTU, { header: { typ: undefined } }))).toBe("bad-typ");
    expect(await v(await m.proof("POST", HTU, { header: { crit: ["x"] } }))).toBe("malformed");

    // A proof signed by one key but naming another key's jwk fails the signature.
    const other = await machineKey();
    expect(await v(await m.proof("POST", HTU, { header: { jwk: other.jwk } }))).toBe("bad-signature");
    const good = await m.proof("POST", HTU);
    const [h, p, s] = good.split(".");
    const flipped = s.slice(0, 10) + (s[10] === "A" ? "B" : "A") + s.slice(11);
    expect(await v(`${h}.${p}.${flipped}`)).toBe("bad-signature");
    expect(await v(`${h}.${p}.${s}AAAA`)).toBe("bad-signature");
    expect(await v(`${h}.${b64u(JSON.stringify({ ...JSON.parse(atob(p.replace(/-/g, "+").replace(/_/g, "/"))), htm: "GET" }))}.${s}`)).toBe("bad-signature");

    // jti 16-128 chars, iat an integer.
    expect(await v(await m.proof("POST", HTU, { jti: "short" }))).toBe("bad-jti");
    expect(await v(await m.proof("POST", HTU, { jti: "x".repeat(129) }))).toBe("bad-jti");
    expect(await v(await m.proof("POST", HTU, { jti: "x".repeat(128) }))).toBe("accepted");
    expect(await v(await m.proof("POST", HTU, { payload: { iat: String(now) } }))).toBe("bad-iat");
    expect(await v(await m.proof("POST", HTU, { payload: { iat: now + 0.5 } }))).toBe("bad-iat");
    expect(await v("not-a-jwt")).toBe("malformed");
  });

  it("checkDpop refuses a replayed jti with 401 invalid_dpop_proof and a Date header", async () => {
    const m = await machineKey();
    const htu = `${env.PUBLIC_ORIGIN}/api/machine/token`;
    const proof = await m.proof("POST", htu);
    const first = await checkDpop(ctxFor("/api/machine/token", { DPoP: proof }), {});
    expect(first).not.toBeInstanceOf(Response);
    expect(first).toMatchObject({ jkt: m.jkt, jwk: m.jwk });

    const again = await checkDpop(ctxFor("/api/machine/token", { DPoP: proof }), {});
    expect(again).toBeInstanceOf(Response);
    const res = again as Response;
    expect(res.status).toBe(401);
    expect(await res.json()).toEqual({ error: "invalid_dpop_proof" });
    expect(Date.parse(res.headers.get("date") ?? "")).not.toBeNaN();
    expect(res.headers.get("www-authenticate")).toContain('error="invalid_dpop_proof"');

    // The jti is remembered for 2 x skew + 2 s (602 s): whole-second iat plus sub-second request time
    // can put a proof's last acceptable moment just past iat + skew; the margin covers it.
    expect(DPOP_JTI_TTL_MS).toBe((2 * DPOP_MAX_SKEW_S + 2) * 1000);
    const row = await env.DB.prepare("SELECT expires_at FROM dpop_jtis WHERE jti LIKE ?").bind(`%${JSON.parse(atob(proof.split(".")[1].replace(/-/g, "+").replace(/_/g, "/"))).jti}`).first<number>("expires_at");
    expect(row).toBeGreaterThanOrEqual(Date.now() + 601_000);

    // Missing proof, a proof for another path, and a wrong key are refused the same way.
    for (const r of [
      await checkDpop(ctxFor("/api/machine/token", {}), {}),
      await checkDpop(ctxFor("/api/machine/lease", { DPoP: await m.proof("POST", htu) }), {}),
      await checkDpop(ctxFor("/api/machine/token", { DPoP: await m.proof("POST", htu) }), { expectedJkt: (await machineKey()).jkt }),
      await checkDpop(ctxFor("/api/machine/token", { DPoP: await m.proof("POST", htu) }), { accessToken: "a.b.c" }),
    ]) {
      expect(r).toBeInstanceOf(Response);
      expect((r as Response).status).toBe(401);
      expect((r as Response).headers.get("date")).toBeTruthy();
    }
    // A proof that fails verification is not remembered; one that passes is, whatever it was for.
    const at = "a.b.c";
    const p2 = await m.proof("POST", htu, { accessToken: at });
    expect(await checkDpop(ctxFor("/api/machine/token", { DPoP: p2 }), { expectedJkt: (await machineKey()).jkt })).toBeInstanceOf(Response);
    expect(await checkDpop(ctxFor("/api/machine/token", { DPoP: p2 }), { accessToken: at, expectedJkt: m.jkt })).toMatchObject({ jkt: m.jkt });
    expect(await checkDpop(ctxFor("/api/machine/token", { DPoP: p2 }), { accessToken: at, expectedJkt: m.jkt })).toBeInstanceOf(Response);
    // Two headers (comma-joined by fetch) are refused.
    const twice = await checkDpop(ctxFor("/api/machine/token", { DPoP: `${await m.proof("POST", htu)}, ${await m.proof("POST", htu)}` }), {});
    expect(twice).toBeInstanceOf(Response);
  });

  it("the cron sweep forgets expired jtis only", async () => {
    const now = Date.now();
    await env.DB.batch([
      env.DB.prepare("INSERT INTO dpop_jtis (jti, expires_at) VALUES (?, ?)").bind("sweep-old", now - 1),
      env.DB.prepare("INSERT INTO dpop_jtis (jti, expires_at) VALUES (?, ?)").bind("sweep-new", now + 600_000),
    ]);
    await worker.scheduled(createScheduledController(), env);
    const { results } = await env.DB.prepare("SELECT jti FROM dpop_jtis WHERE jti LIKE 'sweep-%'").all<{ jti: string }>();
    expect(results.map((r) => r.jti)).toEqual(["sweep-new"]);
  });
});
