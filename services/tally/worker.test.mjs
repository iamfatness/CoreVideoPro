// @vitest-environment node
import { readFileSync } from "node:fs";
import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";

// workerd provides cloudflare:workers; under Node the entrypoint base class is a stand-in
// with the same constructor shape (ctx, env).
vi.mock("cloudflare:workers", () => ({
  WorkerEntrypoint: class WorkerEntrypoint {
    constructor(ctx, env) {
      this.ctx = ctx;
      this.env = env;
    }
  },
}));

import { WorkerEntrypoint } from "cloudflare:workers";
import worker, { TallyInternal, TallyShow } from "./worker.mjs";
import { SHOW_NAME_RE, validateInternalMessage } from "./lib/internal.mjs";

const FIXTURE = JSON.parse(readFileSync(new URL("./test-fixtures/tally-watch-all.json", import.meta.url), "utf8"));

const KEY = "dev-key-1";
const BASE = "https://tally.iamfatness.us";

function makeCtx() {
  const data = new Map();
  const sockets = [];
  const ctx = {
    puts: 0,
    alarmAt: null,
    autoResponse: null,
    storage: {
      async get(k) {
        return data.has(k) ? structuredClone(data.get(k)) : undefined;
      },
      async put(k, v) {
        ctx.puts++;
        data.set(k, structuredClone(v));
      },
      async setAlarm(t) {
        ctx.alarmAt = t;
      },
      async getAlarm() {
        return ctx.alarmAt;
      },
      async deleteAlarm() {
        ctx.alarmAt = null;
      },
    },
    acceptWebSocket(ws, tags = []) {
      ws.tags = tags;
      sockets.push(ws);
    },
    getWebSockets(tag) {
      return tag === undefined ? sockets : sockets.filter((ws) => (ws.tags ?? []).includes(tag));
    },
    setWebSocketAutoResponse(pair) {
      ctx.autoResponse = pair;
    },
  };
  return ctx;
}

function fakeSocket(pin) {
  return {
    attachment: null,
    sent: [],
    serializeAttachment(a) {
      this.attachment = structuredClone(a);
    },
    deserializeAttachment() {
      return this.attachment;
    },
    send(m) {
      this.sent.push(JSON.parse(m));
    },
    close() {},
    _pin: pin,
  };
}

function makeEnv(overrides = {}) {
  const objects = new Map();
  const env = {
    PUBLISH_KEYS: `other-key,${KEY}`,
    ASSETS: { fetch: async () => new Response("<!doctype html>page", { headers: { "content-type": "text/html" } }) },
    SHOWS: {
      idFromName(name) {
        return `id:${name}`;
      },
      get(id) {
        if (!objects.has(id)) {
          const ctx = makeCtx();
          objects.set(id, { ctx, obj: new TallyShow(ctx, env) });
        }
        return objects.get(id).obj;
      },
    },
    ...overrides,
  };
  env.show = (name) => {
    env.SHOWS.get(env.SHOWS.idFromName(name));
    return objects.get(env.SHOWS.idFromName(name));
  };
  return env;
}

function body(over = {}) {
  return { v: 1, session: "s1", seq: 1, status: "live", program: [1685], preview: [2201], known: [1685, 2201, 3310], ...over };
}

function publish(env, b, { key = KEY, show = "officehours", raw } = {}) {
  const headers = { "content-type": "application/json" };
  if (key !== null) headers.authorization = `Bearer ${key}`;
  return worker.fetch(
    new Request(`${BASE}/${show}/api/publish`, { method: "POST", headers, body: raw ?? JSON.stringify(b) }),
    env,
    {},
  );
}

function getState(env, pin, show = "officehours") {
  return worker.fetch(new Request(`${BASE}/${show}/api/state?pin=${pin}`), env, {});
}

describe("tally worker", () => {
  beforeEach(() => {
    vi.useFakeTimers();
    vi.setSystemTime(1_000_000);
  });
  afterEach(() => {
    vi.useRealTimers();
  });

  it("publishWithoutKeysConfiguredIs500", async () => {
    for (const keys of [undefined, "", " , "]) {
      const res = await publish(makeEnv({ PUBLISH_KEYS: keys }), body());
      expect(res.status).toBe(500);
      expect(await res.json()).toEqual({ error: "not configured" });
    }
  });

  it("publishWithWrongKeyIs401", async () => {
    const env = makeEnv();
    expect((await publish(env, body(), { key: "nope" })).status).toBe(401);
    expect((await publish(env, body(), { key: null })).status).toBe(401);
    expect((await publish(env, body(), { key: `${KEY}x` })).status).toBe(401);
    const ok = await publish(env, body(), { key: KEY });
    expect(ok.status).toBe(200);
    expect(await ok.json()).toEqual({ viewers: 0 });
  });

  it("publishOver16KbIs413", async () => {
    const env = makeEnv();
    const big = JSON.stringify({ ...body(), pad: "x".repeat(16 * 1024) });
    const res = await publish(env, null, { raw: big });
    expect(res.status).toBe(413);
    const bad = await publish(env, null, { raw: "{not json" });
    expect(bad.status).toBe(400);
    const invalid = await publish(env, body({ status: "maybe" }));
    expect(invalid.status).toBe(400);
  });

  it("badShowNameIs404", async () => {
    const env = makeEnv();
    for (const path of ["/bad.name/api/state?pin=1", `/${"a".repeat(65)}/api/state?pin=1`, "/a%20b/1685", "/officehours/12345678901", "/officehours/api/nope", "/officehours/1685/extra"]) {
      const res = await worker.fetch(new Request(`${BASE}${path}`), env, {});
      expect(res.status, path).toBe(404);
    }
    expect((await publish(env, body(), { show: "bad!show" })).status).toBe(404);
    // The page routes are served from assets.
    for (const path of ["/officehours", "/officehours/", "/officehours/1685"]) {
      const res = await worker.fetch(new Request(`${BASE}${path}`), env, {});
      expect(res.status, path).toBe(200);
    }
  });

  it("stateEndpointReturnsOwnPinOnly", async () => {
    const env = makeEnv();
    const none = await getState(env, 1685);
    expect(await none.json()).toEqual({ state: "no-show", ageMs: 0 });
    await publish(env, body());
    vi.advanceTimersByTime(300);
    const res = await getState(env, 1685);
    expect(res.status).toBe(200);
    const json = await res.json();
    expect(Object.keys(json).sort()).toEqual(["ageMs", "state"]);
    expect(json).toEqual({ state: "program", ageMs: 300 });
    expect(await (await getState(env, 2201)).json()).toMatchObject({ state: "preview" });
    expect(await (await getState(env, 3310)).json()).toMatchObject({ state: "clear" });
    expect(await (await getState(env, 9999)).json()).toMatchObject({ state: "not-found" });
    expect((await getState(env, "abc")).status).toBe(400);
  });

  it("publishPushesEachSocketItsOwnPin", async () => {
    const env = makeEnv();
    const { ctx } = env.show("officehours");
    const a = fakeSocket();
    a.serializeAttachment({ pin: 1685 });
    const b = fakeSocket();
    b.serializeAttachment({ pin: 2201 });
    ctx.acceptWebSocket(a);
    ctx.acceptWebSocket(b);
    const res = await publish(env, body({ program: [1685], preview: [], known: [1685, 2201] }));
    expect(await res.json()).toEqual({ viewers: 2 });
    expect(a.sent.at(-1)).toEqual({ state: "program", ageMs: 0 });
    expect(b.sent.at(-1)).toEqual({ state: "clear", ageMs: 0 });
    for (const m of [...a.sent, ...b.sent]) expect(Object.keys(m).sort()).toEqual(["ageMs", "state"]);
    // Heartbeats re-send (they feed the page watchdog).
    await publish(env, body({ seq: 2, program: [1685], preview: [], known: [1685, 2201] }));
    expect(a.sent.length).toBe(2);
  });

  it("alarmTurnsStateStaleAndPushes", async () => {
    const env = makeEnv();
    const { ctx, obj } = env.show("officehours");
    const a = fakeSocket();
    a.serializeAttachment({ pin: 1685 });
    ctx.acceptWebSocket(a);
    await publish(env, body());
    expect(ctx.alarmAt).toBe(1_000_000 + 5000);
    vi.setSystemTime(1_000_000 + 5001);
    await obj.alarm();
    expect(a.sent.at(-1)).toEqual({ state: "stale", ageMs: 5001 });
    expect(await (await getState(env, 1685)).json()).toEqual({ state: "stale", ageMs: 5001 });
  });

  it("alarmBeforeStaleReArmsWithoutPushing", async () => {
    const env = makeEnv();
    const { ctx, obj } = env.show("officehours");
    const a = fakeSocket();
    a.serializeAttachment({ pin: 1685 });
    ctx.acceptWebSocket(a);
    await publish(env, body());
    vi.setSystemTime(1_000_000 + 5000);
    await obj.alarm();
    expect(a.sent.length).toBe(1);
    expect(ctx.alarmAt).toBeGreaterThan(1_000_000 + 5000);
  });

  it("offNeverGoesStale", async () => {
    const env = makeEnv();
    const { obj } = env.show("officehours");
    await publish(env, body({ status: "off" }));
    vi.setSystemTime(1_000_000 + 60_000);
    await obj.alarm();
    expect(await (await getState(env, 1685)).json()).toMatchObject({ state: "off" });
  });

  it("storageWrittenOnlyOnChange", async () => {
    const env = makeEnv();
    const { ctx } = env.show("officehours");
    await publish(env, body({ seq: 1 }));
    vi.advanceTimersByTime(2000);
    await publish(env, body({ seq: 2 }));
    expect(ctx.puts).toBe(1);
    await publish(env, body({ seq: 3, program: [2201], preview: [1685] }));
    expect(ctx.puts).toBe(2);
    // A takeover by a new session is a change, and superseded is persisted.
    await publish(env, body({ session: "s2", seq: 1, program: [2201], preview: [1685] }));
    expect(ctx.puts).toBe(3);
  });

  it("supersededSessionIs409EvenAfterEviction", async () => {
    const env = makeEnv();
    const { ctx } = env.show("officehours");
    await publish(env, body({ session: "s1", seq: 5 }));
    await publish(env, body({ session: "s2", seq: 1 }));
    // A fresh object on the same storage (eviction) still remembers s1 was replaced.
    const revived = new TallyShow(ctx, env);
    const res = await revived.fetch(
      new Request("https://do/publish", { method: "POST", body: JSON.stringify(body({ session: "s1", seq: 6 })) }),
    );
    expect(res.status).toBe(409);
    expect(await res.json()).toEqual({ error: "superseded" });
    // An older seq within the owning session is ignored with 200.
    const old = await publish(env, body({ session: "s2", seq: 0, program: [] }));
    expect(old.status).toBe(200);
    expect(await (await getState(env, 1685)).json()).toMatchObject({ state: "program" });
  });

  it("rateLimitedStateIs429", async () => {
    const env = makeEnv({ RATE_LIMITER: { limit: async () => ({ success: false }) } });
    const res = await getState(env, 1685);
    expect(res.status).toBe(429);
  });

  it("watchRefusesUpgradeOver200SocketsPerShow", async () => {
    const env = makeEnv();
    const { ctx, obj } = env.show("officehours");
    for (let i = 0; i < 200; i++) ctx.getWebSockets().push(fakeSocket(1685));
    const req = new Request(`${BASE}/officehours/api/watch?pin=1685`, { headers: { upgrade: "websocket" } });
    const res = obj.watch(req, 1685);
    expect(res.status).toBe(429);
    expect(await res.json()).toEqual({ error: "too many viewers for this show" });
    expect(ctx.getWebSockets().length).toBe(200);
  });

  it("watchAcceptsTheSocketJustUnderTheCap", () => {
    const env = makeEnv();
    const { ctx, obj } = env.show("officehours");
    for (let i = 0; i < 199; i++) ctx.getWebSockets().push(fakeSocket(1685));
    const server = fakeSocket(1685);
    vi.stubGlobal("WebSocketPair", function () {
      return { 0: {}, 1: server };
    });
    const req = new Request(`${BASE}/officehours/api/watch?pin=1685`, { headers: { upgrade: "websocket" } });
    try {
      obj.watch(req, 1685); // Node's Response refuses status 101; the socket was accepted before that
    } catch {
      /* expected outside workerd */
    } finally {
      vi.unstubAllGlobals();
    }
    expect(ctx.getWebSockets().length).toBe(200);
  });

  it("exportsOnlyHandlerDurableObjectAndInternalEntrypoint", async () => {
    // workerd refuses to start when a module exports anything that is not a handler, a Durable
    // Object class or a named entrypoint (found in the local smoke).
    const mod = await import("./worker.mjs");
    expect(Object.keys(mod).sort()).toEqual(["TallyInternal", "TallyShow", "default"]);
    expect(new TallyInternal({}, makeEnv())).toBeInstanceOf(WorkerEntrypoint);
  });

  it("rootIsHelpPage", async () => {
    const res = await worker.fetch(new Request(`${BASE}/`), makeEnv(), {});
    expect(res.status).toBe(200);
    expect(await res.text()).toContain("tally.iamfatness.us/");
  });

  // ---- Internal stream (CoreVideo Connect, #1544): TallyInternal, binding only ------------

  const INTERNAL = "https://tally.internal";

  function internalFetch(env, path, init) {
    return new TallyInternal({}, env).fetch(new Request(`${INTERNAL}${path}`, init));
  }

  // Opens an internal socket through TallyInternal. Node's Response refuses status 101, so the
  // upgrade response itself throws here; the socket was accepted (and sent its first message)
  // before that.
  async function openInternal(env, show = "officehours") {
    const server = fakeSocket();
    vi.stubGlobal("WebSocketPair", function () {
      return { 0: {}, 1: server };
    });
    let res = null;
    try {
      res = await internalFetch(env, `/${show}/watch-all`, { headers: { upgrade: "websocket" } });
    } catch {
      /* expected outside workerd */
    } finally {
      vi.unstubAllGlobals();
    }
    return { server, res };
  }

  async function snapshot(env, show = "officehours") {
    const res = await internalFetch(env, `/${show}/snapshot`);
    expect(res.status).toBe(200);
    return res.json();
  }

  function pageWatch(obj) {
    return obj.watch(new Request(`${BASE}/officehours/api/watch?pin=1685`, { headers: { upgrade: "websocket" } }), 1685);
  }

  it("internal_watch_all_sends_full_lists_on_connect", async () => {
    const env = makeEnv();
    await publish(env, body({ program: [3310, 1685], preview: [2201], known: [3310, 2201, 1685] }));
    vi.advanceTimersByTime(250);
    const { server, res } = await openInternal(env);
    expect(res).toBeNull();
    expect(server.sent).toEqual([
      { v: 1, status: "live", program: [1685, 3310], preview: [2201], known: [1685, 2201, 3310], ageMs: 250 },
    ]);
    expect(server.attachment).toEqual({ internal: true });
    expect(server.tags).toEqual(["internal"]);
    for (const m of server.sent) expect(validateInternalMessage(m)).toEqual({ ok: true });
    // Before anything was published the first message is no-show.
    const empty = await openInternal(makeEnv(), "newshow");
    expect(empty.server.sent).toEqual([{ v: 1, status: "no-show", program: [], preview: [], known: [], ageMs: 0 }]);
  });

  it("internal_sends_on_change_and_heartbeat", async () => {
    const env = makeEnv();
    await publish(env, body());
    const { server } = await openInternal(env);
    expect(server.sent.length).toBe(1);
    vi.advanceTimersByTime(2000);
    await publish(env, body({ seq: 2 })); // heartbeat, same content
    expect(server.sent.length).toBe(2);
    expect(server.sent[1]).toEqual(FIXTURE.find((m) => m.status === "live"));
    await publish(env, body({ seq: 3, program: [2201], preview: [1685] })); // change
    expect(server.sent.length).toBe(3);
    expect(server.sent[2]).toMatchObject({ status: "live", program: [2201], preview: [1685] });
    // A page socket on the same show still gets only its own PIN state.
    const { ctx, obj } = env.show("officehours");
    const page = fakeSocket();
    page.serializeAttachment({ pin: 1685 });
    ctx.acceptWebSocket(page);
    await publish(env, body({ seq: 4 }));
    expect(page.sent.at(-1)).toEqual({ state: "program", ageMs: 0 });
    expect(server.sent.at(-1)).toMatchObject({ status: "live", program: [1685] });
    // The socket can ask again ("state"), like the page.
    const before = server.sent.length;
    await obj.webSocketMessage(server, "state");
    expect(server.sent.length).toBe(before + 1);
  });

  it("internal_sends_stale_after_5s", async () => {
    const env = makeEnv();
    const { obj } = env.show("officehours");
    await publish(env, body());
    const { server } = await openInternal(env);
    vi.setSystemTime(1_000_000 + 5000);
    await obj.alarm(); // on the boundary: not stale yet, nothing pushed
    expect(server.sent.length).toBe(1);
    vi.setSystemTime(1_000_000 + 5001);
    await obj.alarm();
    expect(server.sent.at(-1)).toEqual({ v: 1, status: "stale", program: [], preview: [], known: [], ageMs: 5001 });
    expect(await snapshot(env)).toEqual(server.sent.at(-1));
  });

  it("internal_off_status_passed_through", async () => {
    const env = makeEnv();
    await publish(env, body());
    const { server } = await openInternal(env);
    await publish(env, body({ seq: 2, status: "off", program: [1685], preview: [], known: [1685] }));
    // Lists are only carried while live: a colour is never derived from a non-live state.
    expect(server.sent.at(-1)).toEqual({ v: 1, status: "off", program: [], preview: [], known: [], ageMs: 0 });
    vi.setSystemTime(1_000_000 + 60_000);
    await env.show("officehours").obj.alarm();
    expect(await snapshot(env)).toEqual({ v: 1, status: "off", program: [], preview: [], known: [], ageMs: 60_000 });
    let seq = 3;
    for (const status of ["no-core", "no-meeting"]) {
      await publish(env, body({ seq: seq++, status }));
      expect(server.sent.at(-1)).toMatchObject({ status, program: [], preview: [], known: [] });
    }
  });

  it("internal_socket_cap_16_then_429", async () => {
    const env = makeEnv();
    await publish(env, body());
    const { ctx } = env.show("officehours");
    for (let i = 0; i < 16; i++) {
      const { server } = await openInternal(env);
      expect(server.sent.length, `socket ${i + 1}`).toBe(1);
    }
    expect(ctx.getWebSockets("internal").length).toBe(16);
    const res = await internalFetch(env, "/officehours/watch-all", { headers: { upgrade: "websocket" } });
    expect(res.status).toBe(429);
    expect(await res.json()).toEqual({ error: "too many internal sockets for this show" });
    expect(ctx.getWebSockets("internal").length).toBe(16);
    // Not a WebSocket upgrade: 426. Wrong method: 405.
    expect((await internalFetch(env, "/officehours/watch-all")).status).toBe(426);
    expect(
      (await internalFetch(env, "/officehours/watch-all", { method: "POST", headers: { upgrade: "websocket" } })).status,
    ).toBe(405);
    expect((await internalFetch(env, "/officehours/snapshot", { method: "POST" })).status).toBe(405);
  });

  it("internal_cap_separate_from_page_cap", async () => {
    // 200 page sockets (the page cap) do not block an internal socket.
    const env = makeEnv();
    await publish(env, body());
    const one = env.show("officehours");
    for (let i = 0; i < 200; i++) one.ctx.acceptWebSocket(fakeSocket(1685));
    expect(pageWatch(one.obj).status).toBe(429);
    const { server } = await openInternal(env);
    expect(server.sent.length).toBe(1);
    expect(one.ctx.getWebSockets("internal").length).toBe(1);

    // 16 internal sockets do not count against the 200 page sockets.
    const env2 = makeEnv();
    await publish(env2, body());
    const two = env2.show("officehours");
    for (let i = 0; i < 16; i++) await openInternal(env2);
    for (let i = 0; i < 199; i++) two.ctx.acceptWebSocket(fakeSocket(1685));
    const page = fakeSocket(1685);
    vi.stubGlobal("WebSocketPair", function () {
      return { 0: {}, 1: page };
    });
    try {
      pageWatch(two.obj);
    } catch {
      /* Node's Response refuses 101; the socket was accepted before that */
    } finally {
      vi.unstubAllGlobals();
    }
    expect(two.ctx.getWebSockets().length).toBe(16 + 200);
    expect(pageWatch(two.obj).status).toBe(429);
    // The publish reply still counts page viewers only.
    expect(await (await publish(env2, body({ seq: 2 }))).json()).toEqual({ viewers: 200 });
  });

  it("public_fetch_404s_watch_all_and_snapshot", async () => {
    const env = makeEnv();
    await publish(env, body());
    const paths = [
      "/officehours/watch-all",
      "/officehours/snapshot",
      "/officehours/watch-all/",
      "/officehours/api/watch-all",
      "/officehours/api/snapshot",
      "/officehours/1685/watch-all",
    ];
    for (const path of paths) {
      for (const init of [{}, { headers: { upgrade: "websocket" } }]) {
        const res = await worker.fetch(new Request(`${BASE}${path}`, init), env, {});
        expect(res.status, `${path} ${JSON.stringify(init)}`).toBe(404);
      }
    }
    // No socket of any kind was opened through the public handler.
    expect(env.show("officehours").ctx.getWebSockets().length).toBe(0);
    // The same paths are served by the binding-only entrypoint.
    expect((await internalFetch(env, "/officehours/snapshot")).status).toBe(200);
    // The entrypoint serves nothing else (no page, no publish, no per-PIN API).
    for (const path of [
      "/",
      "/officehours",
      "/officehours/1685",
      "/officehours/api/state?pin=1685",
      "/officehours/api/publish",
      "/officehours/snapshot/x",
    ]) {
      expect((await internalFetch(env, path)).status, path).toBe(404);
    }
  });

  it("snapshot_matches_fixture_shapes", async () => {
    // One fixture message per status, each valid under the schema the Worker emits.
    expect(FIXTURE.map((m) => m.status).sort()).toEqual(["live", "no-core", "no-meeting", "no-show", "off", "stale"]);
    for (const m of FIXTURE) expect(validateInternalMessage(m), m.status).toEqual({ ok: true });
    const want = (status) => FIXTURE.find((m) => m.status === status);

    // The Worker produces exactly the fixture for each status.
    expect(await snapshot(makeEnv())).toEqual(want("no-show"));
    for (const status of ["live", "no-core", "no-meeting", "off"]) {
      const env = makeEnv();
      await publish(env, status === "live" ? body() : body({ status, program: [], preview: [], known: [] }));
      expect(await snapshot(env), status).toEqual(want(status));
    }
    const env = makeEnv();
    await publish(env, body());
    vi.setSystemTime(1_000_000 + 5001);
    expect(await snapshot(env)).toEqual(want("stale"));

    // The schema refuses what the Worker never emits.
    const live = want("live");
    for (const bad of [
      null,
      [],
      { ...live, v: 2 },
      { ...live, status: "program" },
      { ...live, program: [1.5] },
      { ...live, program: [-1] },
      { ...live, program: [100_000_000] },
      { ...live, known: "1685" },
      { ...live, ageMs: -1 },
      { ...live, extra: 1 },
      { v: 1, status: "live", program: [], preview: [], known: [] },
      { ...want("off"), program: [1685] },
    ]) {
      expect(validateInternalMessage(bad).ok, JSON.stringify(bad)).toBe(false);
    }
  });

  it("show_name_rule_unchanged", async () => {
    expect(SHOW_NAME_RE.source).toBe("^[A-Za-z0-9_-]{1,64}$");
    const env = makeEnv();
    for (const show of ["bad.name", "a%20b", "bad!show", "a".repeat(65), ""]) {
      expect((await internalFetch(env, `/${show}/snapshot`)).status, show).toBe(404);
    }
    for (const show of ["officehours", "A-z_09", "a".repeat(64)]) {
      expect((await internalFetch(env, `/${show}/snapshot`)).status, show).toBe(200);
    }
    // The public handler keeps the same rule.
    expect((await worker.fetch(new Request(`${BASE}/${"a".repeat(65)}`), env, {})).status).toBe(404);
    expect((await worker.fetch(new Request(`${BASE}/${"a".repeat(64)}`), env, {})).status).toBe(200);
  });
});
