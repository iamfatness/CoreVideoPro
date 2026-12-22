// Fixes from the PR #1474 review (items 1-10). Each block names its item.
import { env } from "cloudflare:workers";
import { runDurableObjectAlarm, runInDurableObject } from "cloudflare:test";
import { beforeAll, describe, expect, it } from "vitest";
import { DIRECTORY_NAME } from "../src/directory";
import {
  addPerson,
  adminCall,
  bossSession,
  createShow,
  FakeGoogle,
  freshPerson,
  mustSignIn,
  sessionSocket,
  signIn,
  type Admin,
} from "./google";
import { safeNext } from "../src/index";
import { ADMIN, connectCvp, freshShowId, gw, mintInvite, openSocket, provision, settle } from "./helpers";

let google: FakeGoogle;
let boss: Admin;

beforeAll(async () => {
  google = await new FakeGoogle().init();
  google.install();
  boss = await bossSession(google);
});

const directory = () => env.DIRECTORY.getByName(DIRECTORY_NAME);
const sql = <T = Record<string, unknown>>(query: string, ...b: unknown[]) =>
  runInDurableObject(directory(), (_i, state) => state.storage.sql.exec(query, ...b).toArray() as T[]);

describe("1. post-login redirect (open redirect)", () => {
  const BOSS = { email: "boss@example.com", sub: "google-sub-boss" };
  for (const next of ["/\t/evil.com", "/\n/evil.com", "/\r/evil.com", "/\\evil.com", "/\\/evil.com", "//evil.com", "https://evil.com/", "/ /evil.com", "/\u0000x", "javascript:alert(1)", "/auth/logout", "/..//evil.com", "/.//evil.com", "/%2e%2e//evil.com", "/./%2e//evil.com"]) {
    it(`lands on / for next=${JSON.stringify(next)}`, async () => {
      const r = await signIn(google, BOSS, { next });
      expect(r.res.status).toBe(303);
      expect(r.res.headers.get("location")).toBe("/");
    });
  }
  it("safeNext unit cases (raw and decoded forms)", () => {
    const o = "https://remote.corevideo.io";
    const sep = (code: number) => `/${String.fromCharCode(code)}/x`;
    for (const bad of ["/\t/evil.com", "/\n/evil.com", "/\\evil.com", "\\\\evil.com", "//evil.com", sep(0x2028), sep(0xa0), sep(0x09), "http://evil.com", "", null, "x".repeat(600)]) {
      expect(safeNext(bad, o), JSON.stringify(bad)).toBe("/");
    }
    // Percent-encoded forms stay inert paths on this origin (never decoded into a host).
    expect(safeNext("/%09/evil.com", o)).toBe("/%09/evil.com");
    expect(safeNext("/%2F%2Fevil.com", o)).toBe("/%2F%2Fevil.com");
    expect(safeNext("/a1?show=x&session=1#top", o)).toBe("/a1?show=x&session=1#top");
    // Dot segments normalise to a protocol-relative path ("//evil.com"), which a browser reads as another host.
    for (const bad of ["/..//evil.com", "/.//evil.com", "/%2e%2e//evil.com", "/%2E%2E//evil.com", "/./%2e//evil.com", "/a/../..//evil.com"]) {
      expect(safeNext(bad, o), JSON.stringify(bad)).toBe("/");
    }
    // The parsed path is returned, not the raw input.
    expect(safeNext("/a/./b/../c?x=1", o)).toBe("/a/c?x=1");
  });

  it("keeps a same-site path with its query", async () => {
    const r = await signIn(google, BOSS, { next: "/td?show=friday-show&session=1" });
    expect(r.res.headers.get("location")).toBe("/td?show=friday-show&session=1");
  });
});

describe("2. bootstrap admin only while no active admin exists", () => {
  it("a second bootstrap email is refused while an admin exists, and a removed admin stays out", async () => {
    // Second.Boss@example.com is in BOOTSTRAP_ADMIN_EMAILS, but boss is already an active admin.
    const second = { email: "second.boss@example.com", sub: "google-sub-second-boss" };
    expect((await signIn(google, second)).res.status).toBe(403);

    const id = await addPerson(boss, second.email, "td", { admin: true });
    expect((await signIn(google, second)).res.status).toBe(303);
    expect((await adminCall(boss, "POST", `people/${id}/remove`)).status).toBe(200);
    const again = await signIn(google, second);
    expect(again.res.status).toBe(403);
    expect(again.cookie).toBeNull();
  });
});

describe("3 + 10. Directory maintenance alarm", () => {
  it("is scheduled, prunes the audit log, and deletes expired sessions and logins", async () => {
    // Bring the Directory up, then plant an old audit row far below the keep window,
    // an idle-expired session, an absolutely-expired session and a stale login state.
    await adminCall(boss, "GET", "people");
    const now = Date.now();
    await sql("INSERT INTO audit (id, at, kind) VALUES (1000000, ?, 'marker')", now);
    await sql("INSERT INTO audit (id, at, kind) VALUES (-1, ?, 'ancient')", now - 1e10);
    await sql("INSERT INTO sessions (id_hash, account_id, csrf, created_at, last_seen_at, expires_at) VALUES ('idle-dead', 'x', 'c', ?, ?, ?)", now - 2e8, now - 13 * 3600_000, now + 1e8);
    await sql("INSERT INTO sessions (id_hash, account_id, csrf, created_at, last_seen_at, expires_at) VALUES ('abs-dead', 'x', 'c', ?, ?, ?)", now - 2e8, now, now - 1);
    await sql("INSERT INTO login_states (state_hash, verifier, nonce, return_to, expires_at) VALUES ('old-login', 'v', 'n', '/', ?)", now - 1);

    expect(await runDurableObjectAlarm(directory())).toBe(true);

    expect(await sql("SELECT id FROM audit WHERE id = -1")).toHaveLength(0);
    expect(await sql("SELECT id FROM audit WHERE id = 1000000")).toHaveLength(1);
    expect(((await sql<{ n: number }>("SELECT MAX(id) - MIN(id) AS n FROM audit"))[0].n)).toBeLessThan(50_000);
    expect(await sql("SELECT id_hash FROM sessions WHERE id_hash IN ('idle-dead', 'abs-dead')")).toHaveLength(0);
    expect(await sql("SELECT state_hash FROM login_states WHERE state_hash = 'old-login'")).toHaveLength(0);
    // Live sessions survive, and the alarm re-arms itself.
    expect((await gw("/", { headers: { cookie: boss.cookie } })).status).toBe(200);
    expect(await (await gw("/", { headers: { cookie: boss.cookie } })).text()).toContain("Your shows");
    const next = await runInDurableObject(directory(), (_i, state) => state.storage.getAlarm());
    expect(next).toBeGreaterThan(Date.now());
  });
});

describe("4. one invite store", () => {
  it("invites minted and revoked through the legacy show-secret API appear in /admin", async () => {
    const showId = freshShowId();
    const secret = await provision(showId);
    const inv = await mintInvite(showId, secret, "a1", "Legacy Guest");
    type Listed = { invites: { id: string; showId: string; revokedAt: number | null; name: string }[] };
    let listed = ((await (await adminCall(boss, "GET", "invites")).json()) as Listed).invites;
    expect(listed.find((i) => i.id === inv.id)).toMatchObject({ showId, name: "Legacy Guest", revokedAt: null });

    const del = await gw(`/show/${showId}/invites/${inv.id}`, { method: "DELETE", headers: { Authorization: `Bearer ${secret}` } });
    expect(del.status).toBe(200);
    listed = ((await (await adminCall(boss, "GET", "invites")).json()) as Listed).invites;
    expect(listed.find((i) => i.id === inv.id)?.revokedAt).toBeGreaterThan(0);

    // An invite id from another show cannot be revoked with this show's secret.
    const other = freshShowId();
    const otherSecret = await provision(other);
    const foreign = await mintInvite(other, otherSecret, "td");
    expect((await gw(`/show/${showId}/invites/${foreign.id}`, { method: "DELETE", headers: { Authorization: `Bearer ${secret}` } })).status).toBe(404);
    // And the admin-token is still not a show secret.
    expect((await gw(`/show/${showId}/invites`, { method: "POST", headers: { Authorization: `Bearer ${ADMIN}`, "content-type": "application/json" }, body: JSON.stringify({ role: "td", name: "x" }) })).status).toBe(401);
  });
});

describe("5. live sockets follow their session", () => {
  async function connectedTd() {
    const showId = freshShowId();
    await createShow(boss, showId);
    const p = freshPerson("live");
    const id = await addPerson(boss, p.email, "producer");
    const cookie = await mustSignIn(google, p);
    const { sock } = await sessionSocket(showId, cookie);
    await sock!.next((m) => m.type === "hello");
    return { showId, id, sock: sock! };
  }

  it("a connected view-only socket keeps its session alive (receiving counts as activity)", async () => {
    const { showId, id, sock } = await connectedTd();
    const old = Date.now() - 11 * 3600_000; // 11 h without a page load: still inside the 12 h window
    await sql("UPDATE sessions SET last_seen_at = ? WHERE account_id = ?", old, id);
    expect(await runDurableObjectAlarm(env.SHOW_ROOM.getByName(showId))).toBe(true);
    await settle();
    expect(sock.closeCode).toBeNull();
    const [row] = await sql<{ last_seen_at: number }>("SELECT last_seen_at FROM sessions WHERE account_id = ?", id);
    expect(row.last_seen_at).toBeGreaterThan(Date.now() - 60_000);
  });

  it("a socket whose session expired is closed with 4401 even if it never sends", async () => {
    const { showId, id, sock } = await connectedTd();
    await sql("UPDATE sessions SET expires_at = ? WHERE account_id = ?", Date.now() - 1, id);
    expect(await runDurableObjectAlarm(env.SHOW_ROOM.getByName(showId))).toBe(true);
    expect((await sock.closed).code).toBe(4401);
  });

  it("a socket whose session was deleted (cleanup, logout elsewhere) is closed with 4401", async () => {
    const { showId, id, sock } = await connectedTd();
    await sql("DELETE FROM sessions WHERE account_id = ?", id);
    expect(await runDurableObjectAlarm(env.SHOW_ROOM.getByName(showId))).toBe(true);
    expect((await sock.closed).code).toBe(4401);
  });
});

describe("6. create show is atomic and retry-safe", () => {
  it("two concurrent creates of one id: one secret, one 409", async () => {
    const showId = freshShowId();
    const [a, b] = await Promise.all([adminCall(boss, "POST", "shows", { id: showId }), adminCall(boss, "POST", "shows", { id: showId })]);
    expect([a.status, b.status].sort()).toEqual([201, 409]);
    const ok = (a.status === 201 ? a : b);
    const { showSecret } = (await ok.json()) as { showSecret: string };
    (await connectCvp(showId, showSecret)).close();
  });

  it("a create that died after provisioning can be retried and yields a working secret", async () => {
    const showId = freshShowId();
    // State left by a create that claimed the id and provisioned, then lost its reply.
    await sql("INSERT INTO shows (id, name, created_at, created_by, ready) VALUES (?, ?, ?, 'x', 0)", showId, showId, Date.now());
    const lost = await env.SHOW_ROOM.getByName(showId).provisionSecret(false);
    expect(lost).toBeTruthy();
    // Not visible while pending.
    const before = ((await (await adminCall(boss, "GET", "shows")).json()) as { shows: { id: string }[] }).shows;
    expect(before.some((s) => s.id === showId)).toBe(false);

    const retry = await adminCall(boss, "POST", "shows", { id: showId, name: "Retried" });
    expect(retry.status).toBe(201);
    const { showSecret } = (await retry.json()) as { showSecret: string };
    expect(showSecret).not.toBe(lost);
    expect((await openSocket(`/show/${showId}/cvp?key=${lost}`)).res.status).toBe(401);
    (await connectCvp(showId, showSecret)).close();
    expect((await adminCall(boss, "POST", "shows", { id: showId })).status).toBe(409);
  });
});

describe("7. closes reach only the shows an account used", () => {
  it("records which shows a session connected to and clears them on suspend", async () => {
    const used = freshShowId();
    const unused = freshShowId();
    await createShow(boss, used);
    await createShow(boss, unused);
    const p = freshPerson("track");
    const id = await addPerson(boss, p.email, "td");
    const cookie = await mustSignIn(google, p);
    const { sock } = await sessionSocket(used, cookie);
    await sock!.next((m) => m.type === "hello");
    const rows = await sql<{ show_id: string }>("SELECT show_id FROM socket_shows WHERE account_id = ?", id);
    expect(rows.map((r) => r.show_id)).toEqual([used]);
    expect((await adminCall(boss, "POST", `people/${id}`, { status: "suspended" })).status).toBe(200);
    expect((await sock!.closed).code).toBe(4403);
    expect(await sql("SELECT show_id FROM socket_shows WHERE account_id = ?", id)).toHaveLength(0);
  });
});

describe("8. landing reads the cached CVP link", () => {
  it("ShowRoom pushes up/down to the Directory; the landing page shows it", async () => {
    const showId = freshShowId();
    const secret = await createShow(boss, showId);
    const card = async () => {
      const page = await (await gw("/", { headers: { cookie: boss.cookie } })).text();
      const i = page.indexOf(showId);
      return page.slice(i, i + 600);
    };
    expect(await card()).toContain("CVP offline");
    const cvp = await connectCvp(showId, secret);
    await settle();
    expect((await sql<{ cvp_up: number }>("SELECT cvp_up FROM shows WHERE id = ?", showId))[0].cvp_up).toBe(1);
    expect(await card()).toContain("CVP connected");
    cvp.close();
    await settle(200);
    expect((await sql<{ cvp_up: number }>("SELECT cvp_up FROM shows WHERE id = ?", showId))[0].cvp_up).toBe(0);
    expect(await card()).toContain("CVP offline");
  });
});
