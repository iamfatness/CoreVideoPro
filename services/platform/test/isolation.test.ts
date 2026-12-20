// Cross-organisation isolation: every registered route must say how org B tries to reach org A
// through it, and every attempt must answer the expected refusal without leaking any of org A's
// data. Each later task adds a case for each route it registers. The harness first checks that
// the attempt's method + path really reach the route the case is filed under, so a typo or a
// changed pattern cannot pass as "isolated" on the fallback 404.
import { env } from "cloudflare:test";
import { beforeAll, describe, expect, it } from "vitest";
import "../src/index";
import { matchRoute, register, ROUTES } from "../src/router";
import { mg, ORIGIN } from "./helpers";
import { buildWorld, headersFor, type Actor, type MachineActor, type World } from "./world";

export type Attempt = {
  as: Actor | MachineActor;
  method: "GET" | "POST";
  path: string;
  body?: unknown;
  /**
   * The refusal org B must get. Session routes answer 404 for anything outside your org (403 only
   * for a role missing inside your own scope); 400/401 are for credential cross-use (org B's
   * token, proof or code presented against org A).
   */
  expect: 400 | 401 | 403 | 404;
  mustNotLeak: string[];
  /** Org A's own actor: the same request must succeed (2xx) for it, proving the attempt is live. */
  control?: Actor | MachineActor;
};

/**
 * Route id -> how org B attacks org A through it. "public" = no auth at all. "self-only" = the
 * route takes no org or resource input; its own tests prove it acts only on the caller.
 */
export const ISOLATION_CASES: Record<string, (w: World) => Attempt[] | "public" | "self-only"> = {
  R1: () => "public",
  R2: () => "public",
  // Sign-in: no session, no org. The callback's own tests prove a state binds one browser.
  R4: () => "public",
  R5: () => "public",
  // Logout ends the caller's session only (auth.test.ts "logout ... deletes the session").
  R6: () => "self-only",
  // /api/me answers for the caller only ("R7 self-only" below, and auth.test.ts).
  R7: () => "self-only",
  R8: (w) => [
    { as: w.b.admin, method: "POST", path: "/api/session/org", body: { org_id: w.a.org_id }, expect: 404, mustNotLeak: [w.a.name], control: w.a.admin },
    { as: w.b.owner, method: "POST", path: "/api/session/org", body: { org_id: w.a.org_id }, expect: 404, mustNotLeak: [w.a.name], control: w.a.member },
  ],
};

/** Why an attempt does not exercise route `id` (null when its method + path match that route). */
export function routeProblem(id: string, a: Pick<Attempt, "method" | "path">): string | null {
  const m = matchRoute(a.method, new URL(a.path, ORIGIN).pathname);
  if (!m) return `${a.method} ${a.path} matches no route (case filed under ${id})`;
  if (m.def.id !== id) return `${a.method} ${a.path} matches ${m.def.id}, not ${id}`;
  return null;
}

/** What is wrong with an attempt's outcome: status, leaked secrets, and a control that did not succeed. */
export function outcomeProblems(a: Attempt, got: { status: number; text: string }, controlStatus?: number): string[] {
  const out: string[] = [];
  if (got.status !== a.expect) out.push(`status ${got.status}, expected ${a.expect}`);
  for (const secret of a.mustNotLeak) if (got.text.includes(secret)) out.push(`leaks ${secret}`);
  if (a.control && !(controlStatus !== undefined && controlStatus >= 200 && controlStatus < 300)) {
    out.push(`control got ${controlStatus}, expected 2xx`);
  }
  return out;
}

async function send(as: Actor | MachineActor, a: Attempt): Promise<{ status: number; text: string }> {
  const headers = await headersFor(as, a.method, a.path);
  if (a.body !== undefined) headers["content-type"] = "application/json";
  const res = await mg(a.path, { method: a.method, headers, body: a.body === undefined ? undefined : JSON.stringify(a.body) });
  return { status: res.status, text: await res.text() };
}

/** Runs one attempt filed under route `id`; returns every problem found (empty = isolated). */
async function runAttempt(id: string, a: Attempt): Promise<string[]> {
  const wrong = routeProblem(id, a);
  if (wrong) return [wrong];
  const got = await send(a.as, a);
  // The control runs after the attempt, so the attempt sees org A's state untouched.
  const control = a.control ? (await send(a.control, a)).status : undefined;
  return outcomeProblems(a, got, control);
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

  it("R7 self-only: A's cookie never shows B's orgs", async () => {
    for (const [mine, theirs] of [
      [w.a, w.b],
      [w.b, w.a],
    ]) {
      for (const actor of [mine.owner, mine.admin, mine.member]) {
        const res = await mg("/api/me", { headers: await headersFor(actor, "GET", "/api/me") });
        expect(res.status).toBe(200);
        const text = await res.text();
        const body = JSON.parse(text) as { person: { id: string }; orgs: { id: string }[]; current_org: string };
        expect(body.person.id).toBe(actor.person_id);
        expect(body.orgs.map((o) => o.id)).toEqual([mine.org_id]);
        expect(body.current_org).toBe(mine.org_id);
        for (const secret of [theirs.org_id, theirs.name, theirs.owner.person_id, theirs.admin.person_id, theirs.member.person_id, theirs.owner.csrf]) {
          expect(text).not.toContain(secret);
        }
      }
    }
  });

  it("R8: a refused switch leaves the attacker's current org as it was", async () => {
    for (const a of ISOLATION_CASES.R8(w) as Attempt[]) {
      expect(await runAttempt("R8", { ...a, control: undefined })).toEqual([]);
      const res = await mg("/api/me", { headers: await headersFor(a.as, "GET", "/api/me") });
      expect(((await res.json()) as { current_org: string }).current_org).toBe(w.b.org_id);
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

  it("harness self-test: a wrong path, a leaking body and a failed control are all caught", async () => {
    // Throwaway public route answering the fallback's 404 but with org A's id in the body.
    register([
      { id: "RT-leak", method: "GET", pattern: "/test-only/leak/:id", auth: "public", handler: (ctx) => Response.json({ error: "not-found", id: ctx.params.id }, { status: 404 }) },
    ]);
    try {
      const base = { as: w.b.member, method: "GET" as const, expect: 404 as const, mustNotLeak: [w.a.org_id] };
      // (a) A typo'd path answers 404 not-found from the fallback; the harness refuses it anyway.
      expect(await runAttempt("RT-leak", { ...base, path: "/test-only/leakk/x" })).toEqual(["GET /test-only/leakk/x matches no route (case filed under RT-leak)"]);
      expect(await runAttempt("RT-leak", { ...base, method: "POST", path: "/test-only/leak/x" })).toEqual(["POST /test-only/leak/x matches no route (case filed under RT-leak)"]);
      expect(await runAttempt("R1", { ...base, path: "/test-only/leak/x" })).toEqual(["GET /test-only/leak/x matches RT-leak, not R1"]);
      // (b) The right route with the right status but org A's id in the body fails the leak check.
      expect(await runAttempt("RT-leak", { ...base, path: `/test-only/leak/${w.a.org_id}` })).toEqual([`leaks ${w.a.org_id}`]);
      // A clean body passes; a control that does not get 2xx fails.
      expect(await runAttempt("RT-leak", { ...base, path: "/test-only/leak/x" })).toEqual([]);
      expect(await runAttempt("RT-leak", { ...base, path: "/test-only/leak/x", control: w.a.member })).toEqual(["control got 404, expected 2xx"]);
      expect(await runAttempt("R2", { ...base, path: "/healthz", control: w.a.member })).toEqual(["status 200, expected 404"]);
    } finally {
      ROUTES.splice(ROUTES.findIndex((r) => r.id === "RT-leak"), 1);
    }
  });

  it("harness checker: status, leaks and control are reported together", () => {
    const a: Attempt = { as: w.b.member, method: "GET", path: "/x", expect: 404, mustNotLeak: ["secret-1"], control: w.a.member };
    expect(outcomeProblems(a, { status: 200, text: "has secret-1" }, 404)).toEqual(["status 200, expected 404", "leaks secret-1", "control got 404, expected 2xx"]);
    expect(outcomeProblems(a, { status: 404, text: "{}" }, 204)).toEqual([]);
    expect(outcomeProblems({ ...a, expect: 401 }, { status: 401, text: "{}" }, 200)).toEqual([]);
  });

  it("isolation: org B cannot reach org A", async () => {
    for (const [id, make] of Object.entries(ISOLATION_CASES)) {
      const attempts = make(w);
      if (attempts === "public" || attempts === "self-only") continue;
      for (const a of attempts) {
        expect(await runAttempt(id, a), `${id} ${a.method} ${a.path}`).toEqual([]);
      }
    }
  });
});
