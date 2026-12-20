import { env } from "cloudflare:test";
import { describe, expect, it } from "vitest";
import { audit } from "../src/lib/audit";
import { newId } from "../src/lib/crypto";
import { overLimit } from "../src/lib/ratelimit";

describe("lib", () => {
  it("newId is <prefix>_<16 base64url chars> and random", () => {
    const a = newId("o");
    expect(a).toMatch(/^o_[A-Za-z0-9_-]{16}$/);
    expect(newId("jr")).toMatch(/^jr_[A-Za-z0-9_-]{16}$/);
    expect(newId("o")).not.toBe(a);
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
