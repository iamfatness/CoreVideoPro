import { env } from "cloudflare:test";
import { describe, expect, it } from "vitest";
import { audit } from "../src/lib/audit";
import * as cryptoLib from "../src/lib/crypto";
import { dpopAuthorization, newId } from "../src/lib/crypto";
import { overLimit } from "../src/lib/ratelimit";

describe("lib", () => {
  it("newId is <prefix>_<16 base64url chars> and random", () => {
    const a = newId("o");
    expect(a).toMatch(/^o_[A-Za-z0-9_-]{16}$/);
    expect(newId("jr")).toMatch(/^jr_[A-Za-z0-9_-]{16}$/);
    expect(newId("o")).not.toBe(a);
  });

  it("dpopAuthorization takes only the DPoP scheme, never Bearer (RFC 9449 7.1)", () => {
    const req = (h?: string) => new Request("https://manage.test/x", { headers: h === undefined ? {} : { authorization: h } });
    expect(dpopAuthorization(req("DPoP abc.def.ghi"))).toBe("abc.def.ghi");
    expect(dpopAuthorization(req("dpop abc"))).toBe("abc");
    expect(dpopAuthorization(req("DPoP  abc"))).toBe("abc");
    for (const h of [undefined, "", "Bearer abc", "bearer abc", "DPoP", "DPoP ", "DPoP a b", "DPoPabc", "Basic abc", "Bearer DPoP abc", "DPoP abc, Bearer def"]) {
      expect(dpopAuthorization(req(h)), String(h)).toBeNull();
    }
    // The Bearer helper is gone, so a DPoP-bound token cannot be read from a Bearer header.
    expect("bearer" in cryptoLib).toBe(false);
  });

  it("audit returns a statement that writes one row (outcome defaults to ok)", async () => {
    const at = Date.now();
    const stmt = audit(env.DB, { at, org_id: null, actor: { kind: "system", id: null, label: "test" }, action: "test.audit" });
    await env.DB.batch([stmt]);
    const row = await env.DB.prepare("SELECT * FROM audit WHERE action = 'test.audit' AND at = ?").bind(at).first<Record<string, unknown>>();
    expect(row).toMatchObject({ org_id: null, actor_kind: "system", actor_id: null, actor_label: "test", target: null, outcome: "ok", detail: null });
  });

  it("an unbound rate limiter fails closed; a bound one counts", async () => {
    expect(env.TEST_NO_LIMITS).toBeUndefined();
    expect(await overLimit(undefined, "ip:198.51.100.1")).toBe(true);
    expect(await overLimit(env.ADMIN_LIMITER, `p:${newId("p")}`)).toBe(false);
  });
});
