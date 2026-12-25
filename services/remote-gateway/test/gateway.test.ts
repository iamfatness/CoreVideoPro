import { env } from "cloudflare:workers";
import { evictDurableObject, runInDurableObject } from "cloudflare:test";
import { describe, expect, it } from "vitest";
import manifest from "../../../contracts/control.manifest.json";
import leaseVectors from "../../../contracts/lease-vectors.json";
import { isLeaseCovered, LEASE_EXEMPT_ACTIONS, READ_ONLY_ACTIONS } from "../src/access-rules";
import { auditKind, auditWindowMs, roleMayInvoke } from "../src/roles";
import { INVOKE_BURST, MAX_CLIENT_FRAME_BYTES } from "../src/show-room";
import {
  ADMIN,
  connectClient,
  connectCvp,
  freshShowId,
  gw,
  mintInvite,
  openSocket,
  provision,
  settle,
  showWith,
  type Sock,
} from "./helpers";

/** Sends an invoke and returns what CVP received and/or what the browser got back. */
async function invoke(client: Sock, requestId: string, action: string, args: unknown[] = [{}]) {
  client.send({ type: "invoke", requestId, action, args });
}

describe("provisioning (admin token)", () => {
  it("requires the admin token, refuses double provisioning, rotates on request", async () => {
    const showId = freshShowId();
    expect((await gw(`/show/${showId}/provision`, { method: "POST" })).status).toBe(401);
    expect((await gw(`/show/${showId}/provision`, { method: "POST", headers: { Authorization: "Bearer nope" } })).status).toBe(401);

    const first = await provision(showId);
    expect(first.length).toBeGreaterThanOrEqual(43); // 256-bit base64url
    expect((await gw(`/show/${showId}/provision`, { method: "POST", headers: { Authorization: `Bearer ${ADMIN}` } })).status).toBe(409);

    const cvp = await connectCvp(showId, first);
    const res = await gw(`/show/${showId}/provision`, {
      method: "POST",
      headers: { Authorization: `Bearer ${ADMIN}`, "content-type": "application/json" },
      body: JSON.stringify({ rotate: true }),
    });
    expect(res.status).toBe(201);
    const { showSecret: second } = (await res.json()) as { showSecret: string };
    expect(second).not.toBe(first);
    expect((await cvp.closed).code).toBe(4001);
    expect((await openSocket(`/show/${showId}/cvp?key=${first}`)).res.status).toBe(401);
    (await connectCvp(showId, second)).close();
  });

  it("stores only a hash of the show secret and invite tokens", async () => {
    const showId = freshShowId();
    const secret = await provision(showId);
    const inv = await mintInvite(showId, secret, "td");
    const dump = await runInDurableObject(env.SHOW_ROOM.getByName(showId), (_i, state) => {
      const meta = state.storage.sql.exec("SELECT * FROM meta").toArray();
      const invites = state.storage.sql.exec("SELECT * FROM invites").toArray();
      return JSON.stringify({ meta, invites });
    });
    expect(dump).not.toContain(secret);
    expect(dump).not.toContain(inv.token);
  });
});

describe("auth", () => {
  it("rejects CVP with a bad, missing or unprovisioned key", async () => {
    const showId = freshShowId();
    expect((await openSocket(`/show/${showId}/cvp?key=anything`)).res.status).toBe(401); // not provisioned
    const secret = await provision(showId);
    expect((await openSocket(`/show/${showId}/cvp`)).res.status).toBe(401);
    expect((await openSocket(`/show/${showId}/cvp?key=${secret}x`)).res.status).toBe(401);
    expect((await gw(`/show/${showId}/cvp?key=${secret}`)).status).toBe(426); // not an upgrade
    // Bearer header works too (keeps the key out of URLs).
    const { sock } = await openSocket(`/show/${showId}/cvp`, { Authorization: `Bearer ${secret}` });
    expect(sock).toBeDefined();
    sock?.close();
  });

  it("rejects browsers with a bad or missing invite", async () => {
    const showId = freshShowId();
    await provision(showId);
    expect((await openSocket(`/show/${showId}/client`)).res.status).toBe(401);
    expect((await openSocket(`/show/${showId}/client?invite=AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA`)).res.status).toBe(401);
  });

  it("invites are minted only with the show secret and validate role/name", async () => {
    const showId = freshShowId();
    const secret = await provision(showId);
    const post = (auth: string | null, body: unknown) =>
      gw(`/show/${showId}/invites`, {
        method: "POST",
        headers: { "content-type": "application/json", ...(auth ? { Authorization: `Bearer ${auth}` } : {}) },
        body: JSON.stringify(body),
      });
    expect((await post(null, { role: "td", name: "x" })).status).toBe(401);
    expect((await post(ADMIN, { role: "td", name: "x" })).status).toBe(401); // admin token is not the show secret
    expect((await post(secret, { role: "boss", name: "x" })).status).toBe(400);
    expect((await post(secret, { role: "td", name: "" })).status).toBe(400);
    const ok = await post(secret, { role: "a1", name: "Sam" });
    expect(ok.status).toBe(201);
    const inv = (await ok.json()) as { token: string; clientPath: string; role: string };
    expect(inv.role).toBe("a1");
    expect(inv.token.length).toBeGreaterThanOrEqual(32); // 192-bit base64url
    expect(inv.clientPath).toBe(`/show/${showId}/client?invite=${inv.token}`);

    const list = await gw(`/show/${showId}/invites`, { headers: { Authorization: `Bearer ${secret}` } });
    const text = await list.text();
    expect(text).toContain("Sam");
    expect(text).not.toContain(inv.token);
    expect((await gw(`/show/${showId}/invites`)).status).toBe(401);
  });

  it("revoking an invite closes its live socket and blocks reconnect", async () => {
    const showId = freshShowId();
    const secret = await provision(showId);
    const inv = await mintInvite(showId, secret, "td");
    const td = await connectClient(showId, inv.token);
    expect((await gw(`/show/${showId}/invites/${inv.id}`, { method: "DELETE" })).status).toBe(401);
    const del = await gw(`/show/${showId}/invites/${inv.id}`, { method: "DELETE", headers: { Authorization: `Bearer ${secret}` } });
    expect(del.status).toBe(200);
    expect((await td.closed).code).toBe(4003);
    expect((await openSocket(`/show/${showId}/client?invite=${inv.token}`)).res.status).toBe(401);
    expect((await gw(`/show/${showId}/invites/nope`, { method: "DELETE", headers: { Authorization: `Bearer ${secret}` } })).status).toBe(404);
  });

  it("rejects expired invites", async () => {
    const showId = freshShowId();
    const secret = await provision(showId);
    const inv = await mintInvite(showId, secret, "gfx");
    await runInDurableObject(env.SHOW_ROOM.getByName(showId), (_i, state) => {
      state.storage.sql.exec("UPDATE invites SET expires_at = ? WHERE id = ?", Date.now() - 1, inv.id);
    });
    expect((await openSocket(`/show/${showId}/client?invite=${inv.token}`)).res.status).toBe(401);
  });

  it("unknown routes and bad show ids are 404", async () => {
    expect((await gw(`/show/ab/health`)).status).toBe(404);
    expect((await gw(`/show/${freshShowId()}/whatever`)).status).toBe(404);
    expect((await gw(`/nope`)).status).toBe(404);
  });
});

describe("switcher lease (generated from CVP's registry: Switcher, ReadOnly, ExemptFields)", () => {
  const actions = (manifest as { Actions: { Id: string; Switcher: boolean; ReadOnly: boolean; ExemptFields?: unknown[] }[] }).Actions;
  const req = (o: object) => [JSON.stringify(o)];
  const content = { instanceId: "i", expectedRevision: 1, target: "program", fields: { name: "Ana" } };

  it("is exactly the manifest under rules 2: one source for CVP, the gateway and the pages", () => {
    for (const a of actions) {
      // An action exempt only for content fields is covered when judged without its arguments (fails closed).
      expect(isLeaseCovered(a.Id, undefined, 2), a.Id).toBe(a.Switcher || !!a.ExemptFields);
      expect(READ_ONLY_ACTIONS.has(a.Id), a.Id).toBe(a.ReadOnly);
    }
    expect([...LEASE_EXEMPT_ACTIONS].sort()).toEqual(actions.filter((a) => !a.Switcher && !a.ReadOnly && !a.ExemptFields).map((a) => a.Id).sort());
    expect(isLeaseCovered("graphics.someFutureThing", undefined, 2)).toBe(true); // unknown actions are covered
  });

  it("exempts a JSON call only when every field is a content field (an allow-list fails closed)", () => {
    expect(isLeaseCovered("graphics.instance.update", req(content), 2)).toBe(false);
    expect(isLeaseCovered("graphics.instance.update", [content], 2)).toBe(false);
    expect(isLeaseCovered("graphics.instance.update", req({ schemaVersion: 1, requestId: "r", clientId: "c", coreEpoch: "e", ...content }), 2)).toBe(false);
    for (const extra of [{ target: "cue" }, { sceneIds: ["a"] }, { slot: "lower" }, { slotGroup: "g" }, { tile: { sourceId: "s" } },
      { stack: true }, { style: {} }, { somethingNew: 1 }]) {
      expect(isLeaseCovered("graphics.instance.update", req({ ...content, ...extra }), 2), JSON.stringify(extra)).toBe(true);
    }
    expect(isLeaseCovered("graphics.instance.update", ["not json"], 2)).toBe(true);
    expect(isLeaseCovered("graphics.instance.update", [], 2)).toBe(true);
    // Every row save, cue creation and slot change is covered (a save replaces the whole row, ties and slot included).
    expect(isLeaseCovered("graphics.playlist.row.set", req({ id: "r", kind: "title", fields: { title: "Hi" } }), 2)).toBe(true);
    expect(isLeaseCovered("graphics.playlist.row.set", req({ id: "r", sceneTies: { mode: "only" }, playOutAfterMs: 0 }), 2)).toBe(true);
    expect(isLeaseCovered("graphics.cue.create", ["lower-third", "1"], 2)).toBe(true);
    expect(isLeaseCovered("graphics.playlist.slot.set", ["guest", "lower", false], 2)).toBe(true);
    expect(isLeaseCovered("graphics.instance.create", req({ templateId: "t" }), 2)).toBe(true);
  });

  it("exempts scoreboard and clock values (owner ruling), and covers anything more", () => {
    expect(isLeaseCovered("graphics.scoreboard.set", ["score", 2, 1, "Q3"], 2)).toBe(false);
    expect(isLeaseCovered("graphics.scoreboard.set", ["score", 2, 1, "Q3", "extra"], 2)).toBe(true);
    expect(isLeaseCovered("graphics.scoreboard.set", [{ rowId: "score", home: 2, away: 1, period: "Q3" }], 2)).toBe(true); // CVP binds positionally
    expect(isLeaseCovered("graphics.scoreboard.set", [{ rowId: "score", home: 2, away: 1, period: "Q3", slot: "x" }], 2)).toBe(true);
    for (const op of ["start", "pause", "resume", "reset"]) expect(isLeaseCovered("graphics.playlist.clock", ["clock", op], 2), op).toBe(false);
    expect(isLeaseCovered("graphics.playlist.clock", ["clock", "show"], 2)).toBe(true);
    expect(isLeaseCovered("graphics.playlist.clock", ["clock", "start", "x"], 2)).toBe(true);
    expect(isLeaseCovered("graphics.playlist.clock.sync", ["clock", 60000, true], 2)).toBe(false);
    expect(isLeaseCovered("graphics.playlist.clock.sync", ["clock", 60000, true, 1], 2)).toBe(true);
    const clock = { schemaVersion: 1, requestId: "r", clientId: "c", coreEpoch: "e" };
    for (const op of ["start", "pause", "resume", "reset"]) expect(isLeaseCovered("graphics.clock.control", req({ ...clock, action: op }), 2), op).toBe(false);
    expect(isLeaseCovered("graphics.clock.control", req({ ...clock, action: "configure", configuration: {} }), 2)).toBe(true); // values only (round 5)
    expect(isLeaseCovered("graphics.clock.control", req({ ...clock, instanceId: "pl-clock", expectedRevision: 4, action: "start" }), 2)).toBe(false);
    expect(isLeaseCovered("graphics.clock.control", req({ ...clock, action: "start", somethingNew: 1 }), 2)).toBe(true);
    for (const a of ["graphics.caption.set", "graphics.data.publish", "graphics.palette.updateOnAir"]) expect(isLeaseCovered(a, [{}], 2), a).toBe(true);
  });

  it("judges the shared vectors exactly like CVP (contracts/lease-vectors.json, also run by the C# suite)", () => {
    for (const v of (leaseVectors as { vectors: { action: string; args: unknown[]; covered: boolean }[] }).vectors) {
      expect(isLeaseCovered(v.action, v.args, 2), `${v.action} ${JSON.stringify(v.args)}`).toBe(v.covered);
    }
  });

  it("eic reaches what TD, GFX and A1 reach together (loudness included); producer stays watch-only", () => {
    for (const a of ["transport.cut", "transport.auto", "scene.select", "scene.route.framing.set", "input.preview", "input.program", "control.lease.takeover",
      "graphics.playIn", "graphics.lowerThird.toggle", "qa.in", "audio.strip.set", "audio.mastering.set", "audio.masterLimiter.set", "audio.monitor.set"]) {
      expect(roleMayInvoke("eic", a, [{}]), a).toBe(true);
    }
    for (const a of ["transport.cut", "graphics.playIn", "audio.strip.set"]) expect(roleMayInvoke("producer", a, [{}]), a).toBe(false);
  });

  it("never reads prototype keys: toString, __proto__ and constructor as an action or a field are covered", () => {
    for (const a of ["toString", "__proto__", "constructor", "hasOwnProperty"]) {
      expect(isLeaseCovered(a, [], 2), a).toBe(true);
      expect(roleMayInvoke("gfx", a, []), a).toBe(false);
    }
    for (const f of ["toString", "__proto__", "constructor"]) {
      expect(isLeaseCovered("graphics.instance.update", [`{"instanceId":"i","target":"program","${f}":1}`], 2), f).toBe(true);
      expect(isLeaseCovered("graphics.scoreboard.set", [{ rowId: "s", home: 1, away: 0, period: "1", [f]: 1 }], 2), f).toBe(true);
    }
    expect(roleMayInvoke("toString" as never, "graphics.playIn", [])).toBe(false);
  });

  it("exempts the exact calls the TD/GFX page sends for lower thirds and Q&A", () => {
    expect(isLeaseCovered("graphics.playIn", ["guest", "zoom:7"], 2)).toBe(false);
    expect(isLeaseCovered("graphics.playOut", ["guest", "zoom:7"], 2)).toBe(false);
    expect(isLeaseCovered("qa.in", [{ id: 7 }], 2)).toBe(false);
    expect(isLeaseCovered("qa.next", [{}], 2)).toBe(false);
    expect(isLeaseCovered("qa.out", [{}], 2)).toBe(false);
    expect(isLeaseCovered("qa.approve", [{ id: 7 }], 2)).toBe(false);
  });

  it("a CVP that does not advertise its rules (v1.5.0 and older) keeps the v1 lease: graphics and Q&A covered", () => {
    expect(isLeaseCovered("graphics.playIn")).toBe(true); // default is rules 1
    expect(isLeaseCovered("qa.in", [], 1)).toBe(true);
    expect(isLeaseCovered("audio.strip.set", [], 1)).toBe(false);
    expect(isLeaseCovered("graphics.strip", [], 1)).toBe(false);
  });

  it("GFX gets the same lower-third, Q&A, scoreboard and clock allow-list under any rules, never a switcher call", () => {
    for (const rules of [1, 2]) {
      for (const a of ["graphics.playIn", "graphics.playOut", "qa.in", "qa.out", "qa.approve", "graphics.strip"]) {
        expect(roleMayInvoke("gfx", a, [{}]), `${a} rules ${rules}`).toBe(true);
      }
      expect(roleMayInvoke("gfx", "graphics.scoreboard.set", ["score", 2, 1, "Q3"])).toBe(true);
      expect(roleMayInvoke("gfx", "graphics.playlist.clock", ["clock", "start"])).toBe(true);
      for (const a of ["graphics.layout.take", "graphics.layout.cue", "graphics.toPreview", "graphics.group.trigger", "graphics.cue.create",
        "graphics.playlist.row.set", "graphics.someFutureThing", "transport.cut", "scene.tiles.names.set"]) {
        expect(roleMayInvoke("gfx", a, [{}]), `${a} rules ${rules}`).toBe(false);
      }
      expect(roleMayInvoke("gfx", "graphics.instance.update", req(content))).toBe(true);
      expect(roleMayInvoke("gfx", "graphics.instance.update", req({ ...content, target: "cue" }))).toBe(false);
      expect(roleMayInvoke("td", "graphics.layout.take", [{}])).toBe(true);
    }
  });

  it("audits high-rate value updates once a minute per action, every other change every 2 s", () => {
    for (const a of ["graphics.playlist.clock.sync", "graphics.instance.update", "graphics.scoreboard.set", "graphics.clock.control"]) {
      expect(auditWindowMs(a), a).toBe(60_000);
    }
    for (const a of ["graphics.playIn", "transport.cut", "qa.in"]) expect(auditWindowMs(a), a).toBe(2_000);
  });

  it("audits from the generated data: lease actions, and every call that changes the show except audio and reads", () => {
    expect(auditKind("graphics.playIn")).toBe("invoke");
    expect(auditKind("qa.in")).toBe("invoke");
    expect(auditKind("transport.cut")).toBe("invoke");
    expect(auditKind("control.lease.acquire")).toBe("lease");
    expect(auditKind("audio.strip.set")).toBeNull();
    expect(auditKind("graphics.strip")).toBeNull();
    expect(auditKind("qa.list")).toBeNull();
  });

  it("on the wire: GFX's lower thirds reach CVP before and after rules are advertised; switcher graphics never do", async () => {
    const { cvp, clients } = await showWith(["gfx"]);
    const { gfx } = clients;
    await invoke(gfx, "g-early", "graphics.playIn", ["guest"]);
    expect((await cvp.next((m) => m.type === "invoke")).action).toBe("graphics.playIn"); // CVP enforces its own lease
    await invoke(gfx, "g-take", "graphics.layout.take");
    expect(await gfx.next((m) => m.type === "result")).toMatchObject({ requestId: "g-take", error: "forbidden" });
    cvp.send({ type: "state", seq: 1, state: { leaseRules: 2 } });
    await gfx.next((m) => m.type === "state");
    await invoke(gfx, "g-l3", "graphics.playIn", ["guest"]);
    expect((await cvp.next((m) => m.type === "invoke" && String(m.requestId).endsWith(".g-l3"))).action).toBe("graphics.playIn");
  });

  it("tells pages the fresh rules when a CVP connects (a link frame), never the previous CVP's", async () => {
    const { showId, secret, cvp, clients } = await showWith(["gfx"]);
    cvp.send({ type: "state", seq: 1, state: { leaseRules: 2 } });
    await clients.gfx.next((m) => m.type === "state");
    await connectCvp(showId, secret);
    expect(await clients.gfx.next((m) => m.type === "link" && m.cvp === "up" && "leaseRules" in m)).toMatchObject({ leaseRules: 1 });
  });

  it("a browser joining after a CVP reconnect never sees the previous CVP's rules in the cached state", async () => {
    const { showId, secret, cvp } = await showWith([]);
    cvp.send({ type: "state", seq: 9, state: { leaseRules: 2, program: 3 } });
    await settle();
    await connectCvp(showId, secret);
    await settle();
    const late = await connectClient(showId, (await mintInvite(showId, secret, "td")).token);
    const state = late.ofType("state")[0] ?? (await late.next((m) => m.type === "state"));
    expect(state).toMatchObject({ seq: 9, state: { program: 3 } });
    expect((state as { state: Record<string, unknown> }).state.leaseRules).toBeUndefined();
  });

  it("remembers CVP's advertised rules across hibernation, and forgets them on a CVP reconnect", async () => {
    const { showId, secret, cvp } = await showWith([]);
    cvp.send({ type: "state", seq: 5, state: { leaseRules: 2 } });
    await settle();
    await evictDurableObject(env.SHOW_ROOM.getByName(showId));
    const woken = await connectClient(showId, (await mintInvite(showId, secret, "gfx")).token);
    expect(woken.ofType("hello")[0]).toMatchObject({ leaseRules: 2 }); // connectClient already waited for it

    await connectCvp(showId, secret); // a new CVP: nothing advertised yet, never the previous one's rules
    await settle();
    const fresh = await connectClient(showId, (await mintInvite(showId, secret, "gfx")).token);
    expect(fresh.ofType("hello")[0]).toMatchObject({ leaseRules: 1 });
  });
});

describe("role allow-list", () => {
  it("matches the contract table", () => {
    expect(roleMayInvoke("td", "transport.cut")).toBe(true);
    expect(roleMayInvoke("td", "scene.route.framing.set")).toBe(true);
    expect(roleMayInvoke("td", "input.preview")).toBe(true);
    expect(roleMayInvoke("td", "input.program")).toBe(true);
    expect(roleMayInvoke("td", "input.remove")).toBe(false);
    expect(roleMayInvoke("td", "control.lease.takeover")).toBe(true);
    expect(roleMayInvoke("td", "qa.next")).toBe(true);
    expect(roleMayInvoke("td", "audio.strip.set")).toBe(false);
    expect(roleMayInvoke("td", "transportx.cut")).toBe(false);
    expect(roleMayInvoke("td", "transport")).toBe(false);
    expect(roleMayInvoke("gfx", "graphics.playIn", [{}])).toBe(true);
    expect(roleMayInvoke("gfx", "qa.in", [{}])).toBe(true);
    expect(roleMayInvoke("gfx", "transport.cut")).toBe(false);
    expect(roleMayInvoke("a1", "audio.strip.set")).toBe(true);
    expect(roleMayInvoke("a1", "audio.mastering.set")).toBe(true);
    expect(roleMayInvoke("a1", "transport.cut")).toBe(false);
    expect(roleMayInvoke("a2", "audio.strip.set")).toBe(true);
    expect(roleMayInvoke("a2", "audio.mastering.set")).toBe(false);
    expect(roleMayInvoke("a2", "audio.masterLimiter.set")).toBe(false);
    expect(roleMayInvoke("producer", "qa.list")).toBe(false);
    expect(roleMayInvoke("producer", "audio.strip.set")).toBe(false);
  });

  it("enforces it on the wire and injects the client identity", async () => {
    const { cvp, clients } = await showWith(["td", "a1", "a2", "gfx", "producer"]);
    const { td, a1, a2, gfx, producer } = clients;

    await invoke(a1, "a1-cut", "transport.cut");
    expect(await a1.next((m) => m.type === "result")).toMatchObject({ requestId: "a1-cut", ok: false, error: "forbidden" });
    await invoke(a2, "a2-master", "audio.mastering.set");
    expect(await a2.next((m) => m.type === "result")).toMatchObject({ requestId: "a2-master", ok: false, error: "forbidden" });
    await invoke(a2, "a2-lim", "audio.masterLimiter.set");
    expect(await a2.next((m) => m.type === "result")).toMatchObject({ error: "forbidden" });
    await invoke(producer, "p-1", "qa.list");
    expect(await producer.next((m) => m.type === "result")).toMatchObject({ requestId: "p-1", error: "forbidden" });
    await invoke(gfx, "g-cut", "transport.cut");
    expect(await gfx.next((m) => m.type === "result")).toMatchObject({ error: "forbidden" });

    // Allowed ones reach CVP with client injected; a spoofed client field is overwritten.
    td.send({ type: "invoke", requestId: "td-1", action: "transport.cut", args: [{}], client: { id: "evil", role: "td", name: "x" } });
    const fwd = await cvp.next((m) => m.type === "invoke");
    expect(fwd.action).toBe("transport.cut");
    expect(fwd.args).toEqual([{}]);
    expect(fwd.client).toMatchObject({ role: "td", name: "td person" });
    expect((fwd.client as { id: string }).id).not.toBe("evil");
    expect(typeof fwd.requestId).toBe("string");

    await invoke(a2, "a2-strip", "audio.strip.set", [{ sourceId: "s1", faderDb: -6 }]);
    const fwd2 = await cvp.next((m) => m.type === "invoke");
    expect(fwd2).toMatchObject({ action: "audio.strip.set", client: { role: "a2" } });

    await settle();
    // Nothing forbidden leaked through.
    expect(cvp.ofType("invoke").map((m) => m.action)).toEqual(["transport.cut", "audio.strip.set"]);
  });

  it("rejects malformed invokes", async () => {
    const { clients } = await showWith(["td"]);
    clients.td.send({ type: "invoke", requestId: "x", action: "transport.cut; drop", args: [] });
    expect(await clients.td.next((m) => m.type === "result")).toMatchObject({ ok: false, error: "bad-request" });
    clients.td.send({ type: "invoke", requestId: "y", action: "transport.cut", args: {} });
    expect(await clients.td.next((m) => m.type === "result")).toMatchObject({ ok: false, error: "bad-request" });
    clients.td.send("not json");
    expect(await clients.td.next((m) => m.type === "error")).toMatchObject({ error: "bad-json" });
    clients.td.send({ type: "subscribe" });
    expect(await clients.td.next((m) => m.type === "error")).toMatchObject({ error: "unknown-type" });
  });
});

describe("relay", () => {
  it("routes results only to the requesting browser, restoring its requestId", async () => {
    const showId = freshShowId();
    const secret = await provision(showId);
    const cvp = await connectCvp(showId, secret);
    const tdA = await connectClient(showId, (await mintInvite(showId, secret, "td", "A")).token);
    const tdB = await connectClient(showId, (await mintInvite(showId, secret, "td", "B")).token);

    // Both browsers use the same requestId; the gateway must keep them apart.
    await invoke(tdA, "r1", "transport.cut");
    const fA = await cvp.next((m) => m.type === "invoke");
    await invoke(tdB, "r1", "transport.auto");
    const fB = await cvp.next((m) => m.type === "invoke");
    expect(fA.requestId).not.toBe(fB.requestId);

    cvp.send({ type: "result", requestId: fB.requestId, ok: true, seq: 7 });
    cvp.send({ type: "result", requestId: fA.requestId, ok: false, error: "lease-held", seq: 7 });

    expect(await tdA.next((m) => m.type === "result")).toEqual({ type: "result", requestId: "r1", ok: false, error: "lease-held", seq: 7 });
    expect(await tdB.next((m) => m.type === "result")).toEqual({ type: "result", requestId: "r1", ok: true, seq: 7 });
    await settle();
    expect(tdA.ofType("result")).toHaveLength(1);
    expect(tdB.ofType("result")).toHaveLength(1);
  });

  it("fans state out to every browser and greets new browsers with the latest state", async () => {
    const { showId, secret, cvp, clients } = await showWith(["td", "producer"]);
    cvp.send({ type: "state", seq: 1, state: { program: 1 } });
    cvp.send({ type: "state", seq: 2, state: { program: 2 } });
    for (const c of Object.values(clients)) {
      expect(await c.next((m) => m.type === "state" && m.seq === 2)).toEqual({ type: "state", seq: 2, state: { program: 2 } });
    }

    const late = await connectClient(showId, (await mintInvite(showId, secret, "gfx")).token);
    expect(await late.next((m) => m.type === "state")).toEqual({ type: "state", seq: 2, state: { program: 2 } });
    expect(late.frames[0]).toMatchObject({ type: "hello", client: { role: "gfx" }, cvp: "up" });
  });

  it("keeps the latest state across eviction (hibernation)", async () => {
    const { showId, secret, cvp } = await showWith([]);
    cvp.send({ type: "state", seq: 41, state: { program: 4 } });
    await settle();
    await evictDurableObject(env.SHOW_ROOM.getByName(showId));
    const late = await connectClient(showId, (await mintInvite(showId, secret, "td")).token);
    expect(await late.next((m) => m.type === "state")).toMatchObject({ seq: 41 });
  });

  it("sends meters to a1, a2 and producer only", async () => {
    const { cvp, clients } = await showWith(["td", "a1", "a2", "gfx", "producer"]);
    const meters = { type: "meters", seq: 1, t: 0, strips: [{ sourceId: "s1", peakDbfs: -12, rmsDbfs: -20, lufsM: null, lufsS: null, truePeakDbfs: null }], buses: [] };
    cvp.send(meters);
    for (const role of ["a1", "a2", "producer"]) expect(await clients[role].next((m) => m.type === "meters")).toEqual(meters);
    await settle();
    expect(clients.td.ofType("meters")).toHaveLength(0);
    expect(clients.gfx.ofType("meters")).toHaveLength(0);
  });

  it("tells CVP who is connected", async () => {
    const { showId, secret, cvp } = await showWith([]);
    expect(await cvp.next((m) => m.type === "presence")).toEqual({ type: "presence", clients: [] });
    await connectClient(showId, (await mintInvite(showId, secret, "a1", "Pat")).token);
    expect(await cvp.next((m) => m.type === "presence")).toEqual({ type: "presence", clients: [{ id: expect.any(String), name: "Pat", role: "a1", pages: 1, via: "invite" }] });
  });

  it("lists a person once however many pages or devices they have open (owner, 2026-12-21)", async () => {
    const { showId, secret, cvp } = await showWith([]);
    await cvp.next((m) => m.type === "presence");
    const token = (await mintInvite(showId, secret, "td", "Sam")).token;
    await connectClient(showId, token);
    await cvp.next((m) => m.type === "presence" && (m.clients as unknown[]).length === 1);
    await connectClient(showId, token);
    await connectClient(showId, token);
    const last = await cvp.next((m) => m.type === "presence" && (m.clients as { pages: number }[])[0]?.pages === 3);
    expect(last).toEqual({ type: "presence", clients: [{ id: expect.any(String), name: "Sam", role: "td", pages: 3, via: "invite" }] });
  });
});

describe("CVP link", () => {
  it("fails invokes fast with cvp-offline when CVP has never connected", async () => {
    const showId = freshShowId();
    const secret = await provision(showId);
    const td = await connectClient(showId, (await mintInvite(showId, secret, "td")).token);
    expect(td.frames[0]).toMatchObject({ type: "hello", cvp: "down" });
    expect(await td.next((m) => m.type === "link")).toEqual({ type: "link", cvp: "down" });
    await invoke(td, "r1", "transport.cut");
    expect(await td.next((m) => m.type === "result")).toEqual({ type: "result", requestId: "r1", ok: false, error: "cvp-offline" });
  });

  it("broadcasts link down on CVP disconnect, never replays, and link up on return", async () => {
    const { showId, secret, cvp, clients } = await showWith(["td", "a1"]);
    cvp.close();
    for (const c of Object.values(clients)) expect(await c.next((m) => m.type === "link" && m.cvp === "down")).toEqual({ type: "link", cvp: "down" });

    await invoke(clients.td, "while-down", "transport.cut");
    expect(await clients.td.next((m) => m.type === "result")).toMatchObject({ requestId: "while-down", ok: false, error: "cvp-offline" });

    const cvp2 = await connectCvp(showId, secret);
    expect(await clients.td.next((m) => m.type === "link" && m.cvp === "up")).toEqual({ type: "link", cvp: "up", leaseRules: 1 }) // a new CVP: its rules start over;
    await settle();
    expect(cvp2.ofType("invoke")).toHaveLength(0); // nothing queued or replayed
  });

  it("a second CVP connection replaces the first without a link-down", async () => {
    const { showId, secret, cvp, clients } = await showWith(["td"]);
    const cvp2 = await connectCvp(showId, secret);
    expect((await cvp.closed).code).toBe(4000);
    await settle();
    expect(clients.td.ofType("link").filter((l) => l.cvp === "down")).toHaveLength(0);

    await invoke(clients.td, "after", "transport.cut");
    const fwd = await cvp2.next((m) => m.type === "invoke");
    expect(fwd.action).toBe("transport.cut");
    expect(cvp.ofType("invoke")).toHaveLength(0);
  });
});

describe("limits", () => {
  it("closes a browser that sends an oversize frame", async () => {
    const { clients } = await showWith(["td"]);
    clients.td.send({ type: "invoke", requestId: "big", action: "transport.cut", args: ["x".repeat(MAX_CLIENT_FRAME_BYTES)] });
    expect((await clients.td.closed).code).toBe(1009);
  });

  it("rate-limits invokes per connection", async () => {
    const { cvp, clients } = await showWith(["td"]);
    const total = INVOKE_BURST + 20;
    for (let i = 0; i < total; i++) await invoke(clients.td, `r${i}`, "transport.cut");
    await settle(300);
    const limited = clients.td.ofType("result").filter((r) => r.error === "rate-limited");
    const forwarded = cvp.ofType("invoke");
    expect(forwarded.length + limited.length).toBe(total);
    expect(forwarded.length).toBeGreaterThanOrEqual(INVOKE_BURST);
    expect(limited.length).toBeGreaterThan(0);
  });
});

describe("health", () => {
  it("is public in brief and detailed with the show secret", async () => {
    const showId = freshShowId();
    expect(await (await gw(`/show/${showId}/health`)).json()).toMatchObject({ provisioned: false, cvp: "down" });
    const { secret, cvp } = await (async () => {
      const secret = await provision(showId);
      return { secret, cvp: await connectCvp(showId, secret) };
    })();
    await connectClient(showId, (await mintInvite(showId, secret, "a1")).token);
    cvp.send({ type: "state", seq: 9, state: {} });
    await settle();
    const brief = (await (await gw(`/show/${showId}/health`)).json()) as Record<string, unknown>;
    expect(brief).toMatchObject({ provisioned: true, cvp: "up" });
    expect(brief.clients).toBeUndefined();
    const detail = await (await gw(`/show/${showId}/health`, { headers: { Authorization: `Bearer ${secret}` } })).json();
    expect(detail).toMatchObject({ cvp: "up", clients: { a1: 1 }, stateSeq: 9 });
  });
});
