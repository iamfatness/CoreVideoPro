// Revocation list over the Service Binding (contract C5; spec 7.4) and the scheduled sweep. Every
// fixture is fresh (new orgs, new machine keys), so tests share D1 safely.
import { createScheduledController, env } from "cloudflare:test";
import { exports } from "cloudflare:workers";
import { describe, expect, it } from "vitest";
import worker from "../src/index";
import { renewLease, takeSeat } from "../src/leases/leases";
import { newId } from "../src/lib/crypto";
import type { MachineRow } from "../src/machines/machines";
import { loadSigningKeys, type SigningKeys } from "../src/tokens/keys";
import { REVOCATION_WINDOW_MS } from "../src/machines/machines";
import { ACCESS_TTL_S } from "../src/tokens/issue";
import { ACCESS_SKEW_S } from "../src/verify";
import { revocationList } from "../src/revocations";
import { ROUTES } from "../src/router";
import { sweep } from "../src/sweep";
import { mg } from "./helpers";
import { machineKey } from "./machineKey";
import { call, deviceCode, enrolCall, enrolmentTokenAs, expectJson, grantAs, licenceGranterActor, machineCall, signInMachine, smallOrg, type MachineGrantBody } from "./world";

const DAY = 86_400_000;
const HOUR = 3600_000;

type TokenBody = { access_token: string; refresh_token: string };

describe("revocation window (C5)", () => {
  it("covers a token's exp plus the verifier skew plus one consumer poll", () => {
    expect(REVOCATION_WINDOW_MS).toBe((ACCESS_TTL_S + ACCESS_SKEW_S + 60) * 1000);
    expect(REVOCATION_WINDOW_MS).toBe(3_720_000);
  });
});

describe("revocation list", () => {
  it("revocation list has signed-out, released and reuse-revoked machines for one hour, then drops them", async () => {
    const o = await smallOrg("rv-list");
    const granter = await licenceGranterActor("rv-list-granter");
    await grantAs(granter, { org_id: o.org_id, product: "pro", quantity: 4 });
    const out = await signInMachine(o.member, { name: "Signs out" });
    const released = await signInMachine(o.member, { name: "Released" });
    const reused = await signInMachine(o.member, { name: "Reused" });
    const live = await signInMachine(o.member, { name: "Live" });
    const t0 = Date.now();
    expect((await machineCall(out.key, "POST", "/api/machine/sign-out", { access: out.access })).status).toBe(204);
    await expectJson(await call(o.admin, "POST", `/api/org/machines/${released.machine_id}/release`), 200);
    const rot = (refresh_token: string) => machineCall(reused.key, "POST", "/api/machine/token", { body: { grant_type: "refresh_token", refresh_token } });
    const next = await expectJson<TokenBody>(await rot(reused.refresh), 200);
    await expectJson(await rot(next.refresh_token), 200);
    expect((await rot(reused.refresh)).status).toBe(400);
    const t1 = Date.now();

    // Over the Service Binding entrypoint (the shape phase 3 reads).
    const list = await exports.PlatformRpc.revocations();
    // One access-token lifetime + the verifier's 60 s skew + one 60 s poll interval (C5, L3 M1).
    expect(list).toMatchObject({ v: 1, window_s: 3720, jtis: [] });
    expect(Date.parse(list.generated_at)).toBeGreaterThanOrEqual(t0 - 1000);
    const ids = [out.machine_id, released.machine_id, reused.machine_id];
    const mine = list.machines.filter((m) => ids.includes(m.id) || m.id === live.machine_id);
    expect(mine.map((m) => m.id).sort()).toEqual([...ids].sort());
    for (const m of mine) {
      expect(Date.parse(m.revoked_at)).toBeGreaterThanOrEqual(t0 - 1000);
      expect(Date.parse(m.revoked_at)).toBeLessThanOrEqual(t1);
    }
    // No org id, name or key in the list: machine ids and times only.
    expect(Object.keys(mine[0]).sort()).toEqual(["id", "revoked_at"]);
    expect(JSON.stringify(list)).not.toContain(o.org_id);

    // Listed for one hour after revocation, then dropped (before any sweep runs).
    const rows = await env.DB.prepare(`SELECT value, revoked_at, expires_at FROM revocations WHERE value IN (?, ?, ?)`).bind(...ids).all<{ value: string; revoked_at: number; expires_at: number }>();
    for (const r of rows.results) expect(r.expires_at - r.revoked_at).toBe(REVOCATION_WINDOW_MS);
    const last = Math.max(...rows.results.map((r) => r.revoked_at));
    const first = Math.min(...rows.results.map((r) => r.revoked_at));
    const stillIn = await revocationList(env.DB, first + REVOCATION_WINDOW_MS - 1);
    expect(stillIn.machines.filter((m) => ids.includes(m.id)).length).toBe(3);
    const later = await revocationList(env.DB, last + REVOCATION_WINDOW_MS);
    expect(later.machines.filter((m) => ids.includes(m.id))).toEqual([]);
    expect(later.generated_at).toBe(new Date(last + REVOCATION_WINDOW_MS).toISOString());
  });

  it("PlatformRpc.revocations and jwks are not reachable over HTTP", async () => {
    for (const path of ["/revocations", "/api/revocations", "/api/platform/revocations", "/rpc", "/api/rpc", "/jwks", "/PlatformRpc/revocations"]) {
      for (const method of ["GET", "POST"]) {
        const res = await mg(path, { method });
        expect(res.status, `${method} ${path}`).toBe(404);
      }
    }
    for (const r of ROUTES) expect(r.pattern, r.id).not.toMatch(/revocation|rpc/i);
    // jwks() over the binding is the published JWKS.
    const published = await (await mg("/.well-known/jwks.json")).json();
    expect(await exports.PlatformRpc.jwks()).toEqual(published);
  });
});

describe("sweep", () => {
  it("sweep removes expired rows and leaves audit, grants and live leases alone", async () => {
    const o = await smallOrg("sw-all");
    const granter = await licenceGranterActor("sw-all-granter");
    await grantAs(granter, { org_id: o.org_id, product: "pro", quantity: 5 });
    const now = Date.now();

    const count = async (sql: string) => (await env.DB.prepare(sql).first<number>("n")) as number;
    // A signed-in machine with a live lease and a live refresh credential.
    const live = await signInMachine(o.member, { name: "Live" });
    // Device sign-in approved but never collected: one with its code expired, one with its code live.
    const staleKey = await machineKey();
    const stale = await deviceCode(staleKey);
    const staleApproved = await expectJson<{ machine: { id: string } }>(await call(o.member, "POST", "/api/activate/approve", { user_code: stale.user_code }), 200);
    const freshCode = await deviceCode(await machineKey());
    const fresh = await expectJson<{ machine: { id: string } }>(await call(o.member, "POST", "/api/activate/approve", { user_code: freshCode.user_code }), 200);
    await env.DB.prepare("UPDATE device_codes SET expires_at = ? WHERE machine_id = ?").bind(now - 1000, staleApproved.machine.id).run();
    // An approved code whose row is already gone (deleted by an earlier sweep).
    const goneCode = await deviceCode(await machineKey());
    const gone = await expectJson<{ machine: { id: string } }>(await call(o.member, "POST", "/api/activate/approve", { user_code: goneCode.user_code }), 200);
    await env.DB.prepare("DELETE FROM device_codes WHERE machine_id = ?").bind(gone.machine.id).run();
    // Enrolment machines left pending (a request that died mid-way): an old one and one in flight.
    const t = await enrolmentTokenAs(o.admin);
    const enrolled = await expectJson<MachineGrantBody>(await enrolCall(await machineKey(), t.token), 200);
    const oldPending = newId("m");
    const newPending = newId("m");
    const pendingRow = (id: string, created: number) =>
      env.DB.prepare(
        "INSERT INTO machines (id, org_id, product, name, os, kind, jkt, public_jwk, show_id, signed_in_by, status, created_at) VALUES (?, ?, 'pro', 'p', 'w', 'cloud', 'x', '{}', NULL, ?, 'pending', ?)",
      ).bind(id, o.org_id, t.id, created);

    // Refresh credentials, by expiry only: revoked 31 days ago but unexpired (kept), revoked 29 days ago
    // (kept), expired 31 days ago (gone), expired 2 days ago (gone), expired 12 hours ago (kept: 1-day margin).
    const cred = (id: string, revoked: number | null, expires: number) =>
      env.DB.prepare("INSERT INTO refresh_credentials (id, machine_id, org_id, family_id, token_hash, created_at, expires_at, revoked_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?)").bind(
        id,
        live.machine_id,
        o.org_id,
        id,
        `hash-${id}`,
        now - 100 * DAY,
        expires,
        revoked,
      );
    await env.DB.batch([
      pendingRow(oldPending, now - 2 * HOUR),
      pendingRow(newPending, now - 60_000),
      cred("rc_sweepRevOld", now - 31 * DAY, now + DAY),
      cred("rc_sweepRevNew", now - 29 * DAY, now + DAY),
      cred("rc_sweepExpOld", null, now - 31 * DAY),
      cred("rc_sweepExpNew", null, now - 2 * DAY),
      cred("rc_sweepExpHalf", null, now - 12 * HOUR),
      env.DB.prepare("INSERT INTO login_states (state_hash, provider, verifier, nonce, return_to, expires_at) VALUES ('sweep-ls-old', 'google', 'v', 'n', '/', ?)").bind(now - 1),
      env.DB.prepare("INSERT INTO login_states (state_hash, provider, verifier, nonce, return_to, expires_at) VALUES ('sweep-ls-new', 'google', 'v', 'n', '/', ?)").bind(now + 600_000),
      env.DB.prepare("INSERT INTO dpop_jtis (jti, expires_at) VALUES ('sweep-jti-old', ?)").bind(now - 1),
      env.DB.prepare("INSERT INTO dpop_jtis (jti, expires_at) VALUES ('sweep-jti-new', ?)").bind(now + 600_000),
      env.DB.prepare("INSERT INTO revocations (kind, value, org_id, revoked_at, expires_at) VALUES ('machine', 'm_sweepRevGoneXXXX', ?, ?, ?)").bind(o.org_id, now - 2 * HOUR, now - HOUR),
      env.DB.prepare("INSERT INTO revocations (kind, value, org_id, revoked_at, expires_at) VALUES ('machine', 'm_sweepRevLiveXXXX', ?, ?, ?)").bind(o.org_id, now, now + HOUR),
    ]);
    const audits = await count("SELECT COUNT(*) AS n FROM audit");
    const grants = await env.DB.prepare("SELECT * FROM grants ORDER BY id").all();
    const abandonedIds = [staleApproved.machine.id, gone.machine.id];
    const leasesSql = `SELECT * FROM leases WHERE org_id = ? AND machine_id NOT IN ('${abandonedIds.join("','")}') ORDER BY machine_id`;
    const leases = await env.DB.prepare(leasesSql).bind(o.org_id).all();
    // The approvals still hold their (capped) seats until the sweep abandons them.
    expect(await count(`SELECT COUNT(*) AS n FROM leases WHERE machine_id IN ('${abandonedIds.join("','")}') AND released_at IS NULL AND expires_at > ${now}`)).toBe(2);
    const tokens = await env.DB.prepare("SELECT * FROM enrolment_tokens WHERE org_id = ?").bind(o.org_id).all();

    await sweep(env.DB, now);

    const status = async (id: string) => env.DB.prepare("SELECT status FROM machines WHERE id = ?").bind(id).first<string>("status");
    expect(await status(staleApproved.machine.id)).toBe("abandoned");
    expect(await status(gone.machine.id)).toBe("abandoned");
    expect(await status(fresh.machine.id)).toBe("pending");
    expect(await status(oldPending)).toBe("abandoned");
    expect(await status(newPending)).toBe("pending");
    expect(await status(live.machine_id)).toBe("active");
    expect(await status(enrolled.machine_id)).toBe("active");
    const creds = await env.DB.prepare("SELECT id FROM refresh_credentials WHERE id LIKE 'rc_sweep%' ORDER BY id").all<{ id: string }>();
    expect(creds.results.map((r) => r.id)).toEqual(["rc_sweepExpHalf", "rc_sweepRevNew", "rc_sweepRevOld"]);
    expect(await count("SELECT COUNT(*) AS n FROM login_states WHERE state_hash LIKE 'sweep-ls-%'")).toBe(1);
    expect(await env.DB.prepare("SELECT state_hash FROM login_states WHERE state_hash LIKE 'sweep-ls-%'").first("state_hash")).toBe("sweep-ls-new");
    expect(await env.DB.prepare("SELECT jti FROM dpop_jtis WHERE jti LIKE 'sweep-jti-%'").all().then((r) => r.results)).toEqual([{ jti: "sweep-jti-new" }]);
    expect(await env.DB.prepare("SELECT value FROM revocations WHERE value LIKE 'm_sweepRev%'").all().then((r) => r.results)).toEqual([{ value: "m_sweepRevLiveXXXX" }]);
    // An abandoned machine's seat is freed in the same batch (unaudited: the sweep never writes audit).
    expect(await count(`SELECT COUNT(*) AS n FROM leases WHERE machine_id IN ('${abandonedIds.join("','")}') AND released_at = ${now}`)).toBe(2);
    // Never touched: audit, grants, live machines' leases, enrolment tokens, live refresh credentials.
    expect(await count("SELECT COUNT(*) AS n FROM audit")).toBe(audits);
    expect((await env.DB.prepare("SELECT * FROM grants ORDER BY id").all()).results).toEqual(grants.results);
    expect((await env.DB.prepare(leasesSql).bind(o.org_id).all()).results).toEqual(leases.results);
    expect((await env.DB.prepare("SELECT * FROM enrolment_tokens WHERE org_id = ?").bind(o.org_id).all()).results).toEqual(tokens.results);
    expect(await count(`SELECT COUNT(*) AS n FROM refresh_credentials WHERE machine_id = '${live.machine_id}' AND revoked_at IS NULL AND used_at IS NULL AND id NOT LIKE 'rc_sweep%'`)).toBe(1);
    // The abandoned machine's code, past expiry by less than an hour, is still there until then.
    expect(await count(`SELECT COUNT(*) AS n FROM device_codes WHERE machine_id = '${staleApproved.machine.id}'`)).toBe(1);
    await sweep(env.DB, now + HOUR);
    expect(await count(`SELECT COUNT(*) AS n FROM device_codes WHERE machine_id = '${staleApproved.machine.id}'`)).toBe(0);
  });

  it("an enrolment that died after its full lease: the sweep abandons the machine and frees the seat", async () => {
    const o = await smallOrg("sw-lease");
    const granter = await licenceGranterActor("sw-lease-granter");
    await grantAs(granter, { org_id: o.org_id, product: "pro", quantity: 1 });
    const t = await enrolmentTokenAs(o.admin);
    const now = Date.now();
    // Steps 1-3 of an enrolment (seat, counted use with the pending machine, full 30-day venue lease),
    // then the request dies before the final batch: no credential, machine still pending.
    const machine: MachineRow = {
      id: newId("m"),
      org_id: o.org_id,
      product: "pro",
      name: "Died",
      os: "windows",
      kind: "venue",
      jkt: (await machineKey()).jkt,
      public_jwk: "{}",
      show_id: null,
      signed_in_by: t.id,
      status: "pending",
      created_at: now - 2 * HOUR,
      last_seen_at: null,
    };
    // (The grant starts now, so the steps run just before the sweep; the machine row is dated two hours back.)
    expect(await takeSeat(env.DB, { machine_id: machine.id, org_id: o.org_id, product: "pro", kind: "venue" }, now, now + 120_000)).toBe("licensed");
    await env.DB.prepare(
      "INSERT INTO machines (id, org_id, product, name, os, kind, jkt, public_jwk, show_id, signed_in_by, status, created_at) VALUES (?, ?, 'pro', 'Died', 'windows', 'venue', ?, '{}', NULL, ?, 'pending', ?)",
    ).bind(machine.id, o.org_id, machine.jkt, t.id, machine.created_at).run();
    const keys = (await loadSigningKeys(env)) as SigningKeys;
    expect((await renewLease(env.DB, keys, machine, now)) as { tier: string }).toMatchObject({ tier: "licensed" });
    const pro = async () => (await expectJson<{ seats: { pro: { in_use: number } } }>(await call(o.admin, "GET", "/api/org"), 200)).seats.pro.in_use;
    expect(await pro()).toBe(1);
    await sweep(env.DB, now);
    expect(await env.DB.prepare("SELECT status FROM machines WHERE id = ?").bind(machine.id).first("status")).toBe("abandoned");
    expect(await pro()).toBe(0);
    expect(await env.DB.prepare("SELECT released_at FROM leases WHERE machine_id = ?").bind(machine.id).first("released_at")).toBe(now);
  });

  it("unexpired refresh rows are kept, so a superseded credential is still reuse after the sweep; expired rows go", async () => {
    const o = await smallOrg("sw-family");
    const m = await signInMachine(o.member);
    const rot = (refresh_token: string) => machineCall(m.key, "POST", "/api/machine/token", { body: { grant_type: "refresh_token", refresh_token } });
    // The answer to the first rotation is "lost"; the retry cancels its successor (superseded).
    const lost = await expectJson<TokenBody>(await rot(m.refresh), 200);
    const retried = await expectJson<TokenBody>(await rot(m.refresh), 200);
    expect(retried.refresh_token).not.toBe(lost.refresh_token);
    const now = Date.now();
    // Push the cancellation 31 days back: revoked long ago, but not expired, so it stays.
    await env.DB.prepare("UPDATE refresh_credentials SET revoked_at = ? WHERE machine_id = ? AND superseded = 1").bind(now - 31 * DAY, m.machine_id).run();
    // An expired row of the same live family (an old spent credential) is swept: once expired it is
    // refused before any reuse check, so it is no evidence.
    const spent = await env.DB.prepare("SELECT family_id FROM refresh_credentials WHERE machine_id = ? LIMIT 1").bind(m.machine_id).first<string>("family_id");
    await env.DB.prepare(
      "INSERT INTO refresh_credentials (id, machine_id, org_id, family_id, token_hash, created_at, used_at, expires_at) VALUES ('rc_famExpired', ?, ?, ?, 'hash-famExpired', ?, ?, ?)",
    ).bind(m.machine_id, o.org_id, spent, now - 100 * DAY, now - 99 * DAY, now - 10 * DAY).run();
    // Another machine whose rows were all revoked 31 days ago but have not expired: kept too.
    const dead = await signInMachine(o.member);
    await env.DB.prepare("UPDATE refresh_credentials SET revoked_at = ? WHERE machine_id = ?").bind(now - 31 * DAY, dead.machine_id).run();
    const rowsNow = await env.DB.prepare("SELECT id, family_id, used_at, revoked_at, superseded, successor_id FROM refresh_credentials WHERE machine_id = ?").bind(m.machine_id).all();
    expect(rowsNow.results).toHaveLength(4);
    await sweep(env.DB, now);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM refresh_credentials WHERE machine_id = ?").bind(m.machine_id).first("n")).toBe(3);
    expect(await env.DB.prepare("SELECT 1 AS x FROM refresh_credentials WHERE id = 'rc_famExpired'").first()).toBeNull();
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM refresh_credentials WHERE machine_id = ?").bind(dead.machine_id).first("n")).toBe(1);
    // Whoever holds the cancelled credential is still caught: reuse revokes the machine.
    expect(await expectJson(await rot(lost.refresh_token), 400)).toEqual({ error: "invalid_grant" });
    expect(await env.DB.prepare("SELECT status FROM machines WHERE id = ?").bind(m.machine_id).first("status")).toBe("revoked");
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM audit WHERE org_id = ? AND action = 'machine.refresh-reuse' AND target = ?").bind(o.org_id, m.machine_id).first("n")).toBe(1);
  });

  it("the cron runs the sweep", async () => {
    const o = await smallOrg("sw-cron");
    const now = Date.now();
    await env.DB.prepare("INSERT INTO revocations (kind, value, org_id, revoked_at, expires_at) VALUES ('machine', 'm_sweepCronXXXXXXX', ?, ?, ?)").bind(o.org_id, now - 2 * HOUR, now - 1).run();
    await worker.scheduled(createScheduledController(), env);
    expect(await env.DB.prepare("SELECT 1 AS x FROM revocations WHERE value = 'm_sweepCronXXXXXXX'").first()).toBeNull();
  });
});
