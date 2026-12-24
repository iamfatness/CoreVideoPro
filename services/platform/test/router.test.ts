import { env } from "cloudflare:test";
import { describe, expect, it, vi } from "vitest";
import "../src/index";
import { NULLABLE_TENANT_TABLES, TENANT_TABLES } from "../src/lib/db";
import { authGuard, matchRoute, register, ROUTES, type AuthKind } from "../src/router";
import { mg } from "./helpers";

describe("router", () => {
  it("healthz answers with security headers", async () => {
    const res = await mg("/healthz");
    expect(res.status).toBe(200);
    expect(await res.json()).toEqual({ ok: true });
    expect(res.headers.get("content-security-policy")).toContain("frame-ancestors 'none'");
    expect(res.headers.get("strict-transport-security")).toContain("max-age=");
    expect(res.headers.get("x-content-type-options")).toBe("nosniff");
  });

  it("unknown paths are 404 not-found JSON", async () => {
    for (const [method, path] of [
      ["GET", "/api/nope"],
      ["POST", "/api/org/zzz"],
      ["POST", "/healthz"],
      ["GET", "/no-such-page"],
    ]) {
      const res = await mg(path, { method });
      expect(res.status, `${method} ${path}`).toBe(404);
      expect(await res.json()).toEqual({ error: "not-found" });
      expect(res.headers.get("content-security-policy")).toContain("frame-ancestors 'none'");
    }
  });

  it("static assets still carry the security headers", async () => {
    const res = await mg("/robots.txt");
    expect(res.status).toBe(200);
    expect(res.headers.get("x-frame-options")).toBe("DENY");
  });

  it("migrations applied: every tenant table has org_id", async () => {
    expect(TENANT_TABLES.length).toBeGreaterThan(0);
    for (const table of TENANT_TABLES) {
      const { results } = await env.DB.prepare(`PRAGMA table_info(${table})`).all<{ name: string; notnull: number }>();
      const col = results.find((c) => c.name === "org_id");
      expect(col, table).toBeDefined();
      expect(col?.notnull, table).toBe(1);
    }
  });

  it("migrations applied: every nullable tenant table has a nullable org_id", async () => {
    expect(NULLABLE_TENANT_TABLES).toEqual(["invites", "grants", "device_codes"]);
    for (const table of NULLABLE_TENANT_TABLES) {
      expect(TENANT_TABLES).not.toContain(table);
      const { results } = await env.DB.prepare(`PRAGMA table_info(${table})`).all<{ name: string; notnull: number }>();
      const col = results.find((c) => c.name === "org_id");
      expect(col, table).toBeDefined();
      expect(col?.notnull, table).toBe(0);
    }
  });

  it("route ids are unique and every route has a known guard", () => {
    const ids = ROUTES.map((r) => r.id);
    expect(new Set(ids).size).toBe(ids.length);
    for (const r of ROUTES) expect(() => authGuard(r.auth), r.id).not.toThrow();
  });

  it("an auth kind with no guard fails loud at registration", () => {
    const before = ROUTES.length;
    // Every declared kind has a guard now (dpop and machine arrived with Task 7); an undeclared one
    // stands in for a kind added to AuthKind without its guard.
    const kind = "unguarded" as AuthKind;
    expect(() => register([{ id: "RX", method: "GET", pattern: "/api/x", auth: kind, handler: () => new Response("open") }])).toThrow(/no guard/);
    expect(ROUTES.length).toBe(before);
  });

  it("a duplicate route id or method+pattern is refused", () => {
    const handler = () => new Response("dup");
    const before = ROUTES.length;
    expect(() => register([{ id: "R2", method: "GET", pattern: "/healthz-2", auth: "public", handler }])).toThrow(/duplicate/);
    expect(() => register([{ id: "RY", method: "GET", pattern: "/healthz", auth: "public", handler }])).toThrow(/duplicate/);
    expect(ROUTES.length).toBe(before);
  });

  it("an unhandled error logs the route id and pattern, never the raw path or its parameters", async () => {
    register([
      {
        id: "RT-boom",
        method: "GET",
        pattern: "/test-only/boom/:id",
        auth: "public",
        handler: () => {
          throw new Error("boom");
        },
      },
    ]);
    const logs: string[] = [];
    const logSpy = vi.spyOn(console, "log").mockImplementation((line: unknown) => void logs.push(String(line)));
    try {
      const res = await mg("/test-only/boom/SECRET-PARAM-VALUE-123?q=also-secret");
      expect(res.status).toBe(500);
      expect(await res.json()).toEqual({ error: "internal" });
      const entry = logs.map((l) => JSON.parse(l) as Record<string, unknown>).find((e) => e.event === "error");
      expect(entry).toMatchObject({ event: "error", route: "RT-boom", pattern: "/test-only/boom/:id", message: "boom" });
      expect(logs.join("\n")).not.toContain("SECRET-PARAM-VALUE-123");
      expect(logs.join("\n")).not.toContain("also-secret");
    } finally {
      logSpy.mockRestore();
      ROUTES.splice(ROUTES.findIndex((r) => r.id === "RT-boom"), 1);
    }
  });

  it("a :name segment matches one path segment only", async () => {
    // Registered on a throwaway path that no real route uses; proves params and segment counts.
    register([{ id: "RT-params", method: "GET", pattern: "/test-only/:id/x", auth: "public", handler: (ctx) => Response.json(ctx.params) }]);
    const ok = await mg("/test-only/abc_123/x");
    expect(ok.status).toBe(200);
    expect(await ok.json()).toEqual({ id: "abc_123" });
    expect((await mg("/test-only/a/b/x")).status).toBe(404);
    expect((await mg("/test-only//x")).status).toBe(404);
    // matchRoute is the matcher dispatch uses: same route, same params, same misses.
    expect(matchRoute("GET", "/test-only/abc_123/x")).toMatchObject({ def: { id: "RT-params" }, params: { id: "abc_123" } });
    expect(matchRoute("GET", "/test-only/a/b/x")).toBeNull();
    expect(matchRoute("POST", "/test-only/abc/x")).toBeNull();
    expect(matchRoute("GET", "/healthz")?.def.id).toBe("R2");
    // R67 SSO authorize is public (it reads the session itself) and GET only.
    expect(matchRoute("GET", "/sso/authorize")?.def).toMatchObject({ id: "R67", auth: "public" });
    expect(matchRoute("POST", "/sso/authorize")).toBeNull();
    ROUTES.splice(ROUTES.findIndex((r) => r.id === "RT-params"), 1);
  });
});
