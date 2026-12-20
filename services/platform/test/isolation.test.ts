// Cross-organisation isolation: every registered route must say how org B tries to reach org A
// through it, and every attempt must answer 404 (or 403 inside the caller's own scope) without
// leaking any of org A's data. Each later task adds a case for each route it registers.
import { env } from "cloudflare:test";
import { beforeAll, describe, expect, it } from "vitest";
import "../src/index";
import { ROUTES } from "../src/router";
import { mg } from "./helpers";
import { buildWorld, headersFor, type Actor, type MachineActor, type World } from "./world";

export type Attempt = {
  as: Actor | MachineActor;
  method: "GET" | "POST";
  path: string;
  body?: unknown;
  expect: 403 | 404;
  mustNotLeak: string[];
};

/**
 * Route id -> how org B attacks org A through it. "public" = no auth at all. "self-only" = the
 * route takes no org or resource input; its own tests prove it acts only on the caller.
 */
export const ISOLATION_CASES: Record<string, (w: World) => Attempt[] | "public" | "self-only"> = {
  R1: () => "public",
  R2: () => "public",
};

async function runAttempt(a: Attempt): Promise<{ status: number; text: string }> {
  const headers = await headersFor(a.as, a.method, a.path);
  if (a.body !== undefined) headers["content-type"] = "application/json";
  const res = await mg(a.path, { method: a.method, headers, body: a.body === undefined ? undefined : JSON.stringify(a.body) });
  return { status: res.status, text: await res.text() };
}

describe("isolation", () => {
  let w: World;
  beforeAll(async () => {
    w = await buildWorld();
  });

  it("the world holds two distinct orgs with signed-in owner/admin/member", async () => {
    expect(w.a.org_id).not.toBe(w.b.org_id);
    for (const f of [w.a, w.b]) {
      const { results } = await env.DB.prepare("SELECT person_id, org_role FROM memberships WHERE org_id = ? ORDER BY org_role")
        .bind(f.org_id)
        .all();
      expect(results).toEqual([
        { person_id: f.admin.person_id, org_role: "admin" },
        { person_id: f.member.person_id, org_role: "member" },
        { person_id: f.owner.person_id, org_role: "owner" },
      ]);
      for (const actor of [f.owner, f.admin, f.member]) {
        expect(actor.cookie).toMatch(/^__Host-cvm_session=[A-Za-z0-9_-]{43}$/);
        const n = await env.DB.prepare("SELECT COUNT(*) AS n FROM sessions WHERE person_id = ? AND current_org = ?")
          .bind(actor.person_id, f.org_id)
          .first<number>("n");
        expect(n).toBe(1);
      }
    }
  });

  it("every non-public route has an isolation case", () => {
    for (const r of ROUTES) expect(ISOLATION_CASES[r.id], r.id).toBeDefined();
  });

  it("every isolation case names a registered route", () => {
    const ids = new Set(ROUTES.map((r) => r.id));
    for (const id of Object.keys(ISOLATION_CASES)) expect(ids.has(id), id).toBe(true);
  });

  it("a route is marked public exactly when its auth is public", () => {
    for (const r of ROUTES) expect(ISOLATION_CASES[r.id](w) === "public", r.id).toBe(r.auth === "public");
  });

  it("the attempt runner reports the status and the body it got", async () => {
    const r = await runAttempt({ as: w.b.member, method: "POST", path: "/api/org/zzz", body: { org_id: w.a.org_id }, expect: 404, mustNotLeak: [] });
    expect(r.status).toBe(404);
    expect(JSON.parse(r.text)).toEqual({ error: "not-found" });
  });

  it("isolation: org B cannot reach org A", async () => {
    for (const [id, make] of Object.entries(ISOLATION_CASES)) {
      const attempts = make(w);
      if (attempts === "public" || attempts === "self-only") continue;
      for (const a of attempts) {
        const r = await runAttempt(a);
        const what = `${id} ${a.method} ${a.path}`;
        expect(r.status, what).toBe(a.expect);
        for (const secret of a.mustNotLeak) expect(r.text.includes(secret), `${what} leaks ${secret}`).toBe(false);
      }
    }
  });
});
