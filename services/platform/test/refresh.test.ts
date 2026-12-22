// Refresh credentials and machine access tokens (R40, R43; spec 7.2, Review Focus 3). Every fixture
// is fresh (new orgs, new machine keys), so tests share D1 safely.
//
// Time is deterministic: the cases that depend on the clock either pass `now` to rotate() or run on
// a fake Date (`atFixedTime`; the routes read ctx.now = Date.now(), so a fake Date reaches them).
// The one clock this file cannot fake is the rate limiter's, which runs in its own Durable Object
// with fixed 60 s windows; the limit cases run their burst inside one window (`inOneWindow`), so a
// burst that straddles a window edge is re-run, never judged.
import { env } from "cloudflare:test";
import { afterEach, describe, expect, it, vi } from "vitest";
import "../src/index";
import { sha256Hex } from "../src/lib/crypto";
import { REFRESH_IDLE_TTL_MS, REUSE_GRACE_MS, rotate } from "../src/machines/refresh";
import { REVOCATION_WINDOW_MS } from "../src/machines/machines";
import { verifyAccessToken, type Jwks } from "../src/verify";
import { mg } from "./helpers";
import { machineKey } from "./machineKey";
import { createShowAs, expectJson, machineCall, signInMachine, smallOrg, type MachineActor } from "./world";

type TokenBody = { access_token: string; token_type: string; expires_in: number; refresh_token: string };

function refresh(m: Pick<MachineActor, "key">, refresh_token: string, key = m.key): Promise<Response> {
  return machineCall(key, "POST", "/api/machine/token", { body: { grant_type: "refresh_token", refresh_token } });
}

async function machineStatus(id: string): Promise<string> {
  return (await env.DB.prepare("SELECT status FROM machines WHERE id = ?").bind(id).first<string>("status")) as string;
}

async function liveCredentials(machine_id: string): Promise<number> {
  return (await env.DB.prepare("SELECT COUNT(*) AS n FROM refresh_credentials WHERE machine_id = ? AND used_at IS NULL AND revoked_at IS NULL AND expires_at > ?")
    .bind(machine_id, Date.now())
    .first<number>("n")) as number;
}

/** Runs `body` with Date fixed at `t` (ms); the clock moves only when the test calls setSystemTime. */
async function atFixedTime<T>(t: number, body: () => Promise<T>): Promise<T> {
  vi.useFakeTimers({ toFake: ["Date"] });
  vi.setSystemTime(t);
  try {
    return await body();
  } finally {
    vi.useRealTimers();
  }
}

/**
 * Runs a rate-limit burst so it lands in one of the limiter's fixed 60 s windows (the limiter keys
 * its bucket on floor(now / 60 s)). `burst(attempt)` must use keys fresh for each attempt. A burst
 * that starts in the last 15 s of a window, or ends in another one, is run again with new keys; a
 * burst takes a few seconds, so the second attempt always fits.
 */
async function inOneWindow<T>(burst: (attempt: number) => Promise<T>): Promise<T> {
  const windowOf = (ms: number) => Math.floor(ms / 60_000);
  for (let attempt = 0; attempt < 3; attempt++) {
    const start = Date.now();
    if (60_000 - (start % 60_000) < 15_000) {
      await new Promise((r) => setTimeout(r, 60_000 - (start % 60_000) + 50));
      continue;
    }
    const out = await burst(attempt);
    if (windowOf(Date.now()) === windowOf(start)) return out;
  }
  throw new Error("rate-limit burst did not fit in one window in three attempts");
}

afterEach(() => {
  vi.useRealTimers();
});

describe("refresh credentials", () => {
  it("constants", () => {
    expect(REFRESH_IDLE_TTL_MS).toBe(90 * 24 * 3600_000);
    expect(REUSE_GRACE_MS).toBe(120_000);
  });

  it("a copied refresh credential fails with another key", async () => {
    const o = await smallOrg("rf-copy");
    const m = await signInMachine(o.member);
    const res = await refresh(m, m.refresh, await machineKey());
    expect(await expectJson(res, 401)).toEqual({ error: "invalid_dpop_proof" });
    expect(res.headers.get("date")).toBeTruthy();
    // Not spent, not counted as reuse: the machine's own key still rotates it.
    expect(await machineStatus(m.machine_id)).toBe("active");
    await expectJson(await refresh(m, m.refresh), 200);
  });

  it("refresh rotates: old credential is spent, new one works", async () => {
    const o = await smallOrg("rf-rotate");
    const show = await createShowAs(o.admin, { name: "Rotate show" });
    const m = await signInMachine(o.member);
    const first = await expectJson<TokenBody>(await refresh(m, m.refresh), 200);
    expect(Object.keys(first).sort()).toEqual(["access_token", "expires_in", "refresh_token", "token_type"]);
    expect(first).toMatchObject({ token_type: "DPoP", expires_in: 3600 });
    expect(first.refresh_token).toMatch(/^cvr_[A-Za-z0-9_-]{43}$/);
    expect(first.refresh_token).not.toBe(m.refresh);
    const old = await env.DB.prepare("SELECT used_at, successor_id FROM refresh_credentials WHERE token_hash = ?").bind(await sha256Hex(m.refresh)).first<{ used_at: number; successor_id: string }>();
    expect(old?.used_at).toBeGreaterThan(0);
    expect(old?.successor_id).toMatch(/.+/);
    expect(await liveCredentials(m.machine_id)).toBe(1);
    // The new access token works for R43, and its shows follow the machine's current show.
    expect((await machineCall(m.key, "GET", "/api/machine/me", { access: first.access_token })).status).toBe(200);
    const keys = (await (await mg("/.well-known/jwks.json")).json()) as Jwks;
    const nowS = Math.floor(Date.now() / 1000);
    expect((await verifyAccessToken(first.access_token, { jwks: keys, issuer: env.ISSUER, nowS })).shows).toBe("*");
    await env.DB.prepare("UPDATE machines SET show_id = ? WHERE id = ?").bind(show.id, m.machine_id).run();
    const second = await expectJson<TokenBody>(await refresh(m, first.refresh_token), 200);
    expect((await verifyAccessToken(second.access_token, { jwks: keys, issuer: env.ISSUER, nowS })).shows).toEqual([show.id]);
    const me = await expectJson<{ machine: { show: unknown } }>(await machineCall(m.key, "GET", "/api/machine/me", { access: second.access_token }), 200);
    expect(me.machine.show).toEqual({ id: show.id, name: "Rotate show", slug: show.slug });
    // Garbage and wrong grant types.
    expect(await expectJson(await refresh(m, "cvr_nope"), 400)).toEqual({ error: "invalid_grant" });
    expect(await expectJson(await machineCall(m.key, "POST", "/api/machine/token", { body: { grant_type: "password", refresh_token: second.refresh_token } }), 400)).toEqual({ error: "unsupported_grant_type" });
    expect(await expectJson(await machineCall(m.key, "POST", "/api/machine/token", { body: { grant_type: "refresh_token" } }), 400)).toEqual({ error: "invalid_request" });
    await expectJson(await refresh(m, second.refresh_token), 200);
  });

  it("retry within 120 s of rotation is not reuse", async () => {
    const o = await smallOrg("rf-retry");
    const m = await signInMachine(o.member);
    const t = Date.now();
    await atFixedTime(t, async () => {
      const lost = await expectJson<TokenBody>(await refresh(m, m.refresh), 200);
      // The response was lost on a venue network: the machine sends the same credential again,
      // 119 s later (inside the 120 s grace, whatever the test machine's load).
      vi.setSystemTime(t + REUSE_GRACE_MS - 1000);
      const retry = await expectJson<TokenBody>(await refresh(m, m.refresh), 200);
      expect(retry.refresh_token).not.toBe(lost.refresh_token);
      expect(await machineStatus(m.machine_id)).toBe("active");
      expect(await liveCredentials(m.machine_id)).toBe(1);
      // The retried successor works, and rotates on as normal.
      await expectJson(await refresh(m, retry.refresh_token), 200);
      expect(await machineStatus(m.machine_id)).toBe("active");
    });
  });

  it("only one retry per spent credential: a second presentation in the window is reuse", async () => {
    const o = await smallOrg("rf-retry-twice");
    const m = await signInMachine(o.member);
    await expectJson(await refresh(m, m.refresh), 200);
    await expectJson(await refresh(m, m.refresh), 200);
    expect(await machineStatus(m.machine_id)).toBe("active");
    expect(await expectJson(await refresh(m, m.refresh), 400)).toEqual({ error: "invalid_grant" });
    expect(await machineStatus(m.machine_id)).toBe("revoked");
    expect(await liveCredentials(m.machine_id)).toBe(0);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM revocations WHERE kind = 'machine' AND value = ?").bind(m.machine_id).first("n")).toBe(1);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM audit WHERE org_id = ? AND action = 'machine.refresh-reuse'").bind(o.org_id).first("n")).toBe(1);
    // Three racing presentations of one credential: never all accepted; the third is reuse.
    const n = await signInMachine(o.member);
    const racing = await Promise.all([1, 2, 3].map(() => refresh(n, n.refresh)));
    expect(racing.every((r) => r.status === 200)).toBe(false);
    expect(await machineStatus(n.machine_id)).toBe("revoked");
    expect(await liveCredentials(n.machine_id)).toBe(0);
  });

  it("a successor cancelled by a retry, presented later, is reuse", async () => {
    const o = await smallOrg("rf-cancelled");
    const m = await signInMachine(o.member);
    const lost = await expectJson<TokenBody>(await refresh(m, m.refresh), 200);
    const retry = await expectJson<TokenBody>(await refresh(m, m.refresh), 200);
    // A correct client never sends the cancelled one: whoever does holds a copy.
    expect(await expectJson(await refresh(m, lost.refresh_token), 400)).toEqual({ error: "invalid_grant" });
    expect(await machineStatus(m.machine_id)).toBe("revoked");
    expect(await expectJson(await refresh(m, retry.refresh_token), 400)).toEqual({ error: "invalid_grant" });
    const { results } = await env.DB.prepare("SELECT actor_kind, action, target FROM audit WHERE org_id = ? AND action = 'machine.refresh-reuse'").bind(o.org_id).all();
    expect(results).toEqual([{ actor_kind: "machine", action: "machine.refresh-reuse", target: m.machine_id }]);
  });

  it("R40 and R38 are limited per IP /64 as well as per key or code", async () => {
    const key = await machineKey();
    // Each attempt uses its own /64s (2001:db8:40:<attempt*16 + 7>::), so a re-run starts from zero.
    const statuses = await inOneWindow(async (attempt) => {
      const out: number[] = [];
      for (let i = 0; i < 121; i++) {
        const res = await machineCall(await machineKey(), "POST", "/api/machine/token", {
          body: { grant_type: "refresh_token", refresh_token: "cvr_nope" },
          headers: { "cf-connecting-ip": `2001:db8:40:${(attempt * 16 + 7).toString(16)}::${(i + 1).toString(16)}` },
        });
        out.push(res.status);
      }
      return out;
    });
    expect(statuses.slice(0, 120).every((s) => s === 400)).toBe(true);
    expect(statuses[120]).toBe(429);
    // Another /64 is not affected.
    expect((await machineCall(key, "POST", "/api/machine/token", { body: { grant_type: "refresh_token", refresh_token: "cvr_nope" }, headers: { "cf-connecting-ip": "2001:db8:40:ff00::1" } })).status).toBe(400);
    const polls = await inOneWindow(async (attempt) => {
      const out: number[] = [];
      for (let i = 0; i < 121; i++) {
        const res = await machineCall(key, "POST", "/api/device/token", {
          body: { grant_type: "urn:ietf:params:oauth:grant-type:device_code", device_code: `cvd_${String(attempt * 1000 + i).padStart(43, "x")}` },
          headers: { "cf-connecting-ip": `2001:db8:38:${(attempt * 16 + 7).toString(16)}::${(i + 1).toString(16)}` },
        });
        out.push(res.status);
      }
      return out;
    });
    expect(polls.slice(0, 120).every((s) => s === 400)).toBe(true);
    expect(polls[120]).toBe(429);
  }, 120_000);

  it("reuse after the successor was used revokes the machine", async () => {
    const o = await smallOrg("rf-reuse");
    const m = await signInMachine(o.member);
    const next = await expectJson<TokenBody>(await refresh(m, m.refresh), 200);
    const after = await expectJson<TokenBody>(await refresh(m, next.refresh_token), 200);
    // Someone replays the first credential (stolen) a minute later: reuse, stamped at that instant.
    const t0 = Date.now() + 60_000;
    await atFixedTime(t0, async () => {
      expect(await expectJson(await refresh(m, m.refresh), 400)).toEqual({ error: "invalid_grant" });
    });
    expect(await machineStatus(m.machine_id)).toBe("revoked");
    const rev = await env.DB.prepare("SELECT org_id, revoked_at, expires_at FROM revocations WHERE kind = 'machine' AND value = ?").bind(m.machine_id).first<{ org_id: string; revoked_at: number; expires_at: number }>();
    expect(rev?.org_id).toBe(o.org_id);
    expect(rev?.revoked_at).toBe(t0);
    expect((rev?.expires_at as number) - (rev?.revoked_at as number)).toBe(REVOCATION_WINDOW_MS);
    expect(await liveCredentials(m.machine_id)).toBe(0);
    // The whole family is dead, the live access token is refused, and the event is audited.
    expect(await expectJson(await refresh(m, after.refresh_token), 400)).toEqual({ error: "invalid_grant" });
    expect(await expectJson(await machineCall(m.key, "GET", "/api/machine/me", { access: after.access_token }), 403)).toEqual({ error: "machine-revoked" });
    const { results } = await env.DB.prepare("SELECT actor_kind, actor_id, action, target, detail FROM audit WHERE org_id = ? AND action = 'machine.refresh-reuse'").bind(o.org_id).all();
    expect(results).toEqual([{ actor_kind: "machine", actor_id: m.machine_id, action: "machine.refresh-reuse", target: m.machine_id, detail: null }]);
  });

  it("a used credential presented after 120 s is reuse, even when its successor is unused", async () => {
    const o = await smallOrg("rf-late");
    const m = await signInMachine(o.member);
    const now = Date.now();
    const r1 = await rotate(env.DB, m.refresh, m.key.jkt, now);
    expect("refresh" in r1).toBe(true);
    expect(await rotate(env.DB, m.refresh, m.key.jkt, now + REUSE_GRACE_MS)).toMatchObject({ refresh: expect.stringMatching(/^cvr_/) });
    expect(await rotate(env.DB, m.refresh, m.key.jkt, now + REUSE_GRACE_MS + 1)).toEqual({ error: "invalid_grant" });
    expect(await machineStatus(m.machine_id)).toBe("revoked");
  });

  it("refresh unused for 90 days is invalid_grant", async () => {
    const o = await smallOrg("rf-idle");
    const m = await signInMachine(o.member);
    const created = (await env.DB.prepare("SELECT created_at FROM refresh_credentials WHERE token_hash = ?").bind(await sha256Hex(m.refresh)).first<number>("created_at")) as number;
    expect(await rotate(env.DB, m.refresh, m.key.jkt, created + REFRESH_IDLE_TTL_MS + 1)).toEqual({ error: "invalid_grant" });
    // Not reuse: the machine is untouched, and the day before it still rotates.
    expect(await machineStatus(m.machine_id)).toBe("active");
    expect(await rotate(env.DB, m.refresh, m.key.jkt, created + REFRESH_IDLE_TTL_MS - 1)).toMatchObject({ refresh: expect.stringMatching(/^cvr_/) });
    expect(await rotate(env.DB, "cvr_unknown", m.key.jkt, created)).toEqual({ error: "invalid_grant" });
    expect(await rotate(env.DB, m.refresh, (await machineKey()).jkt, created)).toEqual({ error: "invalid_dpop_proof" });
  });

  it("a machine that is not active, or whose org is suspended, cannot refresh", async () => {
    const o = await smallOrg("rf-status");
    const m = await signInMachine(o.member);
    await env.DB.prepare("UPDATE orgs SET status = 'suspended' WHERE id = ?").bind(o.org_id).run();
    expect(await expectJson(await refresh(m, m.refresh), 403)).toEqual({ error: "org-suspended" });
    expect(await expectJson(await machineCall(m.key, "GET", "/api/machine/me", { access: m.access }), 403)).toEqual({ error: "org-suspended" });
    await env.DB.prepare("UPDATE orgs SET status = 'active' WHERE id = ?").bind(o.org_id).run();
    await env.DB.prepare("UPDATE machines SET status = 'signed_out' WHERE id = ?").bind(m.machine_id).run();
    expect(await expectJson(await refresh(m, m.refresh), 403)).toEqual({ error: "machine-revoked" });
    expect(await expectJson(await machineCall(m.key, "GET", "/api/machine/me", { access: m.access }), 403)).toEqual({ error: "machine-revoked" });
    // Neither refusal spent the credential.
    await env.DB.prepare("UPDATE machines SET status = 'active' WHERE id = ?").bind(m.machine_id).run();
    await expectJson(await refresh(m, m.refresh), 200);
  });
});
