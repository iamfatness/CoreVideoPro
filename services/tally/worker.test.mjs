// @vitest-environment node
import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";
import worker, { TallyShow } from "./worker.mjs";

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
    acceptWebSocket(ws) {
      sockets.push(ws);
    },
    getWebSockets() {
      return sockets;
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

  it("exportsOnlyHandlerAndDurableObject", async () => {
    // workerd refuses to start when a module exports anything else (found in the local smoke).
    const mod = await import("./worker.mjs");
    expect(Object.keys(mod).sort()).toEqual(["TallyShow", "default"]);
  });

  it("rootIsHelpPage", async () => {
    const res = await worker.fetch(new Request(`${BASE}/`), makeEnv(), {});
    expect(res.status).toBe(200);
    expect(await res.text()).toContain("tally.iamfatness.us/");
  });
});
