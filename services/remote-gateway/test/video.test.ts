// Browser video: WHIP ingest from CVP, WHEP-style playback for browsers, and the enable/disable
// frames the ShowRoom sends CVP. The Cloudflare Realtime SFU API is a fetch fake (FakeSfu).
import { env } from "cloudflare:workers";
import { runDurableObjectAlarm, runInDurableObject } from "cloudflare:test";
import { afterEach, describe, expect, it, vi, type Mock } from "vitest";
import { REALTIME_API, realtimeConfig, sdpMids } from "../src/realtime";
import { MAX_WHEP_PER_CLIENT, VIDEO_GRACE_MS } from "../src/show-room";
import { addPerson, bossSession, createShow, FakeGoogle, freshPerson, mustSignIn, sessionSocket } from "./google";
import { connectClient, connectCvp, freshShowId, gw, mintInvite, provision, settle, showWith, type Sock } from "./helpers";

const ORIGIN = "https://gateway.test";
const APP_ID = "9e024fbdbb44d08422b2ea3f9c76848b";
const APP_TOKEN = "test-realtime-token-not-a-secret-0123456789";

// CVP's WHIP offer: one H.264 video and two Opus sections, mids as docs/reference/remote-video-whip.md.
const CVP_OFFER = [
  "v=0",
  "o=- 1 1 IN IP4 127.0.0.1",
  "s=-",
  "t=0 0",
  "a=group:BUNDLE multiview pgm-audio monitor-audio",
  "m=video 9 UDP/TLS/RTP/SAVPF 96",
  "a=mid:multiview",
  "a=sendonly",
  "m=audio 9 UDP/TLS/RTP/SAVPF 111",
  "a=mid:pgm-audio",
  "a=sendonly",
  "m=audio 9 UDP/TLS/RTP/SAVPF 112",
  "a=mid:monitor-audio",
  "a=sendonly",
  "",
].join("\r\n");

type Call = { method: string; path: string; body: Record<string, unknown> | null; auth: string | null };

/** Fake Realtime SFU: answers the session/track API and records every call. */
class FakeSfu {
  calls: Call[] = [];
  private n = 0;
  /** Track names the SFU refuses to publish. */
  refuse = new Set<string>();
  down = false;

  install(fallback?: (input: RequestInfo | URL, init?: RequestInit) => Promise<Response>): this {
    const real = globalThis.fetch;
    vi.spyOn(globalThis, "fetch").mockImplementation(async (input: RequestInfo | URL, init?: RequestInit) => {
      const req = new Request(input, init);
      if (!req.url.startsWith(REALTIME_API)) return fallback ? fallback(input, init) : real(input, init);
      const path = req.url.slice(REALTIME_API.length);
      const text = await req.text();
      const body = text ? (JSON.parse(text) as Record<string, unknown>) : null;
      this.calls.push({ method: req.method, path, body, auth: req.headers.get("Authorization") });
      if (this.down) return new Response("unavailable", { status: 503 });
      if (req.headers.get("Authorization") !== `Bearer ${APP_TOKEN}`) return Response.json({ errorCode: "unauthorized" }, { status: 401 });
      const prefix = `/apps/${APP_ID}/sessions/`;
      if (!path.startsWith(prefix)) return Response.json({ errorCode: "not_found" }, { status: 404 });
      const rest = path.slice(prefix.length);
      if (rest === "new" && req.method === "POST") return Response.json({ sessionId: `sfu-${++this.n}` });
      if (rest.endsWith("/tracks/new") && req.method === "POST") {
        const tracks = (body?.tracks ?? []) as { location: string; mid?: string; trackName: string; sessionId?: string }[];
        if (tracks.every((t) => t.location === "local")) {
          return Response.json({
            sessionDescription: { type: "answer", sdp: "v=0\r\ns=sfu-answer\r\n" },
            tracks: tracks.map((t) =>
              this.refuse.has(t.trackName)
                ? { mid: t.mid, trackName: t.trackName, errorCode: "invalid_track", errorDescription: "refused" }
                : { mid: t.mid, trackName: t.trackName },
            ),
          });
        }
        return Response.json({
          requiresImmediateRenegotiation: true,
          sessionDescription: { type: "offer", sdp: "v=0\r\ns=sfu-offer\r\n" },
          tracks: tracks.map((t, i) => ({ mid: String(i), trackName: t.trackName, sessionId: t.sessionId })),
        });
      }
      if (rest.endsWith("/renegotiate") && req.method === "PUT") return Response.json({});
      if (rest.endsWith("/tracks/close") && req.method === "PUT") {
        return Response.json({ requiresImmediateRenegotiation: false, tracks: ((body?.tracks ?? []) as { mid: string }[]).map((t) => ({ mid: t.mid })) });
      }
      return Response.json({ errorCode: "not_found" }, { status: 404 });
    });
    return this;
  }

  of(kind: "new" | "publish" | "subscribe" | "renegotiate" | "close"): Call[] {
    return this.calls.filter((c) => {
      if (kind === "new") return c.path.endsWith("/sessions/new");
      if (kind === "renegotiate") return c.path.endsWith("/renegotiate");
      if (kind === "close") return c.path.endsWith("/tracks/close");
      const tracks = (c.body?.tracks ?? []) as { location: string }[];
      if (!c.path.endsWith("/tracks/new")) return false;
      return kind === "publish" ? tracks.every((t) => t.location === "local") : tracks.some((t) => t.location === "remote");
    });
  }
}

afterEach(() => {
  vi.restoreAllMocks();
});

type Enable = { type: string; enabled: boolean; whipUrl: string; bearerToken: string; fps: number; videoKbps: number; tracks: string[] };

async function wantVideo(client: Sock): Promise<void> {
  client.send({ type: "video", want: true });
}

async function nextEnable(cvp: Sock): Promise<Enable> {
  return (await cvp.next((m) => m.type === "video" && m.enabled === true)) as unknown as Enable;
}

function whip(showId: string, token: string | null, opts: { query?: string; body?: string; type?: string } = {}): Promise<Response> {
  const headers: Record<string, string> = { "content-type": opts.type ?? "application/sdp" };
  if (token !== null) headers.Authorization = `Bearer ${token}`;
  return gw(`/show/${showId}/whip${opts.query ?? ""}`, { method: "POST", headers, body: opts.body ?? CVP_OFFER });
}

function whep(showId: string, invite: string | null, tracks?: string): Promise<Response> {
  const headers: Record<string, string> = {};
  if (invite) headers.Authorization = `Bearer ${invite}`;
  return gw(`/show/${showId}/whep${tracks ? `?tracks=${tracks}` : ""}`, { method: "POST", headers });
}

/** Show with CVP, the given roles connected (invites kept), video wanted by the first role and published. */
async function liveShow(roles: string[]) {
  const showId = freshShowId();
  const secret = await provision(showId);
  const cvp = await connectCvp(showId, secret);
  const invites: Record<string, string> = {};
  const clients: Record<string, Sock> = {};
  for (const role of roles) {
    const inv = await mintInvite(showId, secret, role);
    invites[role] = inv.token;
    clients[role] = await connectClient(showId, inv.token);
  }
  await wantVideo(clients[roles[0]]);
  const enable = await nextEnable(cvp);
  const res = await whip(showId, enable.bearerToken);
  expect(res.status).toBe(201);
  return { showId, secret, cvp, clients, invites, enable, location: res.headers.get("location") as string };
}

function meta(showId: string, k: string): Promise<string | null> {
  return runInDurableObject(env.SHOW_ROOM.getByName(showId), (_i, state) => {
    const row = state.storage.sql.exec<{ v: string }>("SELECT v FROM meta WHERE k = ?", k).toArray()[0];
    return row ? row.v : null;
  });
}

function setMeta(showId: string, k: string, v: string): Promise<void> {
  return runInDurableObject(env.SHOW_ROOM.getByName(showId), (_i, state) => {
    state.storage.sql.exec("INSERT INTO meta (k, v) VALUES (?, ?) ON CONFLICT(k) DO UPDATE SET v = excluded.v", k, v);
  });
}

/** Moves the grace deadline into the past and runs the alarm. */
async function expireGrace(showId: string): Promise<void> {
  const at = await meta(showId, "video_disable_at");
  if (at !== null) await setMeta(showId, "video_disable_at", "1");
  await runDurableObjectAlarm(env.SHOW_ROOM.getByName(showId));
}

describe("video enable/disable frames to CVP", () => {
  it("the first viewer enables CVP with exactly the contract frame; browsers see starting, then live", async () => {
    const sfu = new FakeSfu().install();
    const { showId, cvp, clients } = await showWith(["td"]);
    await clients.td.next((m) => m.type === "video" && m.state === "off");
    await wantVideo(clients.td);
    const enable = await nextEnable(cvp);
    expect(Object.keys(enable).sort()).toEqual(["bearerToken", "enabled", "fps", "tracks", "type", "videoKbps", "whipUrl"]);
    expect(enable).toMatchObject({
      type: "video",
      enabled: true,
      whipUrl: `${ORIGIN}/show/${showId}/whip`,
      fps: 60,
      videoKbps: 6000,
      tracks: ["multiview", "pgm-audio", "monitor-audio"],
    });
    expect(enable.bearerToken).toMatch(/^[A-Za-z0-9_-]{43}$/);
    await clients.td.next((m) => m.type === "video" && m.state === "starting");

    const res = await whip(showId, enable.bearerToken);
    expect(res.status).toBe(201);
    expect(res.headers.get("content-type")).toBe("application/sdp");
    expect(await res.text()).toContain("sfu-answer");
    expect(res.headers.get("location")).toMatch(new RegExp(`^${ORIGIN}/show/${showId}/whip/[A-Za-z0-9_-]+$`));
    const live = await clients.td.next((m) => m.type === "video" && m.state === "live");
    expect(live.epoch).toBe(1);

    // The SFU saw the app token (never CVP's) and one local track per CVP mid.
    expect(sfu.calls.every((c) => c.auth === `Bearer ${APP_TOKEN}`)).toBe(true);
    const pub = sfu.of("publish")[0];
    expect(pub.body?.tracks).toEqual([
      { location: "local", mid: "multiview", trackName: "multiview" },
      { location: "local", mid: "pgm-audio", trackName: "pgm-audio" },
      { location: "local", mid: "monitor-audio", trackName: "monitor-audio" },
    ]);
    expect((pub.body?.sessionDescription as { type: string }).type).toBe("offer");
    // The publish token and show secret never reach the SFU.
    expect(JSON.stringify(sfu.calls)).not.toContain(enable.bearerToken);
  });

  it("a second viewer does not re-enable; the last one leaving waits out the grace, then disables", async () => {
    new FakeSfu().install();
    const { showId, cvp, clients } = await showWith(["td", "a1"]);
    await wantVideo(clients.td);
    const enable = await nextEnable(cvp);
    await wantVideo(clients.a1);
    clients.td.close();
    await settle();
    expect(cvp.ofType("video")).toHaveLength(1); // one enable, nothing else
    expect(await meta(showId, "video_disable_at")).toBeNull(); // a1 still watching

    clients.a1.close();
    await settle();
    const at = Number(await meta(showId, "video_disable_at"));
    expect(at).toBeGreaterThan(Date.now() + VIDEO_GRACE_MS - 5000);
    expect(at).toBeLessThanOrEqual(Date.now() + VIDEO_GRACE_MS);
    // An alarm before the deadline does nothing.
    await runDurableObjectAlarm(env.SHOW_ROOM.getByName(showId));
    expect(cvp.ofType("video")).toHaveLength(1);

    await expireGrace(showId);
    const off = await cvp.next((m) => m.type === "video" && m.enabled === false);
    expect(off).toEqual({ type: "video", enabled: false });
    // The token died with the disable.
    expect((await whip(showId, enable.bearerToken)).status).toBe(401);
  });

  it("a viewer coming back inside the grace keeps CVP publishing (no disable, no new token)", async () => {
    new FakeSfu().install();
    const { showId, secret, cvp, clients } = await showWith(["td"]);
    await wantVideo(clients.td);
    await nextEnable(cvp);
    clients.td.close();
    await settle();
    expect(await meta(showId, "video_disable_at")).not.toBeNull();
    const again = await connectClient(showId, (await mintInvite(showId, secret, "td")).token);
    await wantVideo(again);
    await settle();
    expect(await meta(showId, "video_disable_at")).toBeNull();
    await runDurableObjectAlarm(env.SHOW_ROOM.getByName(showId));
    expect(cvp.ofType("video")).toHaveLength(1);
  });

  it("want:false counts as leaving", async () => {
    new FakeSfu().install();
    const { showId, cvp, clients } = await showWith(["td"]);
    await wantVideo(clients.td);
    await nextEnable(cvp);
    clients.td.send({ type: "video", want: false });
    await settle();
    expect(await meta(showId, "video_disable_at")).not.toBeNull();
    await expireGrace(showId);
    await cvp.next((m) => m.type === "video" && m.enabled === false);
  });

  it("re-sends the enable on CVP reconnect with a rotated token; the old token stops working", async () => {
    new FakeSfu().install();
    const { showId, secret, cvp, clients } = await showWith(["td"]);
    await wantVideo(clients.td);
    const first = await nextEnable(cvp);
    const cvp2 = await connectCvp(showId, secret); // replaces the first connection
    const second = await nextEnable(cvp2);
    expect(second.bearerToken).not.toBe(first.bearerToken);
    expect((await whip(showId, first.bearerToken)).status).toBe(401);
    expect((await whip(showId, second.bearerToken)).status).toBe(201);
  });

  it("video wanted while CVP is offline is enabled when CVP connects", async () => {
    new FakeSfu().install();
    const showId = freshShowId();
    const secret = await provision(showId);
    const td = await connectClient(showId, (await mintInvite(showId, secret, "td")).token);
    await wantVideo(td);
    await td.next((m) => m.type === "video" && m.state === "starting");
    const cvp = await connectCvp(showId, secret);
    const enable = await nextEnable(cvp);
    expect(enable.whipUrl).toBe(`${ORIGIN}/show/${showId}/whip`);
  });

  it("every enable rotates the token (disable, then a new viewer)", async () => {
    new FakeSfu().install();
    const { showId, secret, cvp, clients } = await showWith(["td"]);
    await wantVideo(clients.td);
    const first = await nextEnable(cvp);
    clients.td.close();
    await settle();
    await expireGrace(showId);
    await cvp.next((m) => m.type === "video" && m.enabled === false);
    const td2 = await connectClient(showId, (await mintInvite(showId, secret, "td")).token);
    await wantVideo(td2);
    const second = await nextEnable(cvp);
    expect(second.bearerToken).not.toBe(first.bearerToken);
    expect((await whip(showId, first.bearerToken)).status).toBe(401);
  });

  it("a CVP that reconnects after the disable while it was still publishing is told to stop", async () => {
    new FakeSfu().install();
    const { showId, secret, cvp, clients } = await liveShow(["td"]);
    clients.td.close();
    await settle();
    await expireGrace(showId);
    await cvp.next((m) => m.type === "video" && m.enabled === false);
    const cvp2 = await connectCvp(showId, secret);
    expect(await cvp2.next((m) => m.type === "video")).toEqual({ type: "video", enabled: false });
  });

  it("WHEP requests are rate limited per client", async () => {
    new FakeSfu().install();
    const { showId, invites } = await liveShow(["td"]);
    const statuses = (await Promise.all(Array.from({ length: 150 }, () => whep(showId, invites.td)))).map((r) => r.status);
    expect(statuses.filter((s) => s === 201).length).toBeGreaterThanOrEqual(30);
    expect(statuses).toContain(429);
  });

  it("an expired publish token is refused and heals with a fresh enable while viewers remain", async () => {
    new FakeSfu().install();
    const { showId, cvp, clients } = await showWith(["td"]);
    await wantVideo(clients.td);
    const first = await nextEnable(cvp);
    await setMeta(showId, "video_token_expires", "1");
    await setMeta(showId, "video_last_enable_at", "0");
    const res = await whip(showId, first.bearerToken);
    expect(res.status).toBe(401);
    expect(await res.json()).toEqual({ error: "token-expired" });
    const fresh = await nextEnable(cvp);
    expect(fresh.bearerToken).not.toBe(first.bearerToken);
    expect((await whip(showId, fresh.bearerToken)).status).toBe(201);
  });
});

describe("WHIP ingest auth (CVP)", () => {
  it("refuses no token, a wrong token, the show secret as bearer, and anything in the query", async () => {
    const sfu = new FakeSfu().install();
    const { showId, secret, cvp, clients } = await showWith(["td"]);
    await wantVideo(clients.td);
    const { bearerToken } = await nextEnable(cvp);
    expect((await whip(showId, null)).status).toBe(401);
    expect((await whip(showId, "not-the-token")).status).toBe(401);
    expect((await whip(showId, secret)).status).toBe(401);
    // The show secret in the URL is never accepted, not even next to a valid token.
    expect((await whip(showId, null, { query: `?key=${secret}` })).status).toBe(400);
    expect((await whip(showId, bearerToken, { query: `?key=${secret}` })).status).toBe(400);
    expect((await whip(showId, bearerToken, { query: `?token=${bearerToken}` })).status).toBe(400);
    expect(sfu.calls).toHaveLength(0);
    // Wrong content type, no multiview section, too many sections.
    expect((await whip(showId, bearerToken, { type: "application/json" })).status).toBe(415);
    expect((await whip(showId, bearerToken, { body: CVP_OFFER.replace("a=mid:multiview", "a=mid:other") })).status).toBe(400);
    expect((await whip(showId, bearerToken, { body: CVP_OFFER + "m=audio 9 x 1\r\na=mid:extra\r\n" })).status).toBe(400);
    expect(sfu.calls).toHaveLength(0);
    // GET is not WHIP.
    expect((await gw(`/show/${showId}/whip`, { headers: { Authorization: `Bearer ${bearerToken}` } })).status).toBe(405);
  });

  it("a token before any viewer exists (never enabled) does not exist", async () => {
    new FakeSfu().install();
    const showId = freshShowId();
    const secret = await provision(showId);
    await connectCvp(showId, secret);
    expect((await whip(showId, secret)).status).toBe(401);
  });

  it("DELETE needs the token that created the resource; then browsers see starting again", async () => {
    const sfu = new FakeSfu().install();
    const { cvp, clients, location, enable } = await liveShow(["td"]);
    const path = new URL(location).pathname;
    expect((await gw(path, { method: "DELETE" })).status).toBe(401);
    expect((await gw(path, { method: "DELETE", headers: { Authorization: "Bearer nope" } })).status).toBe(401);
    expect((await gw(`${path}x`, { method: "DELETE", headers: { Authorization: `Bearer ${enable.bearerToken}` } })).status).toBe(404);
    expect((await gw(path, { method: "PATCH", headers: { Authorization: `Bearer ${enable.bearerToken}` } })).status).toBe(405);
    const res = await gw(path, { method: "DELETE", headers: { Authorization: `Bearer ${enable.bearerToken}` } });
    expect(res.status).toBe(200);
    await clients.td.next((m) => m.type === "video" && m.state === "starting");
    const close = sfu.of("close").at(-1);
    expect(close?.body).toEqual({ tracks: [{ mid: "multiview" }, { mid: "pgm-audio" }, { mid: "monitor-audio" }], force: true });
    expect(cvp.closeCode).toBeNull();
  });

  it("a new publisher replaces the old one (old tracks closed, epoch bumps, viewers re-subscribe)", async () => {
    const sfu = new FakeSfu().install();
    const { showId, clients, enable, invites } = await liveShow(["td"]);
    const play = await whep(showId, invites.td);
    expect(play.status).toBe(201);
    expect((await whip(showId, enable.bearerToken)).status).toBe(201);
    const live = await clients.td.next((m) => m.type === "video" && m.state === "live" && m.epoch === 2);
    expect(live.epoch).toBe(2);
    const closed = sfu.of("close").map((c) => c.path);
    expect(closed.some((p) => p.includes("/sessions/sfu-1/"))).toBe(true); // old publisher
    expect(closed.some((p) => p.includes("/sessions/sfu-2/"))).toBe(true); // the old viewer session
  });

  it("an SFU that refuses the video track fails the publish loudly; a refused audio track is left out", async () => {
    const sfu = new FakeSfu().install();
    const { showId, cvp, clients, invites } = await showWith(["a1"]).then(async (s) => {
      const inv = await mintInvite(s.showId, s.secret, "a1");
      return { ...s, invites: { a1: inv.token } };
    });
    await wantVideo(clients.a1);
    const { bearerToken } = await nextEnable(cvp);
    sfu.refuse.add("multiview");
    expect((await whip(showId, bearerToken)).status).toBe(502);
    sfu.refuse.clear();
    sfu.refuse.add("monitor-audio");
    expect((await whip(showId, bearerToken)).status).toBe(201);
    expect((await whep(showId, invites.a1, "multiview,monitor-audio")).status).toBe(201);
    const sub = sfu.of("subscribe").at(-1);
    expect((sub?.body?.tracks as { trackName: string }[]).map((t) => t.trackName)).toEqual(["multiview"]);
  });

  it("an unreachable SFU is a 502 (CVP retries with backoff)", async () => {
    const sfu = new FakeSfu().install();
    const { showId, cvp, clients } = await showWith(["td"]);
    await wantVideo(clients.td);
    const { bearerToken } = await nextEnable(cvp);
    sfu.down = true;
    expect((await whip(showId, bearerToken)).status).toBe(502);
  });
});

describe("WHEP playback auth (browsers)", () => {
  it("needs an invite or a session; every role may view; monitor-audio only for a1/a2/producer", async () => {
    new FakeSfu().install();
    const { showId, invites } = await liveShow(["td", "a1", "a2", "gfx", "producer"]);
    expect((await whep(showId, null)).status).toBe(401);
    expect((await whep(showId, "not-an-invite")).status).toBe(401);
    for (const role of ["td", "a1", "a2", "gfx", "producer"]) {
      expect((await whep(showId, invites[role], "multiview")).status, role).toBe(201);
      expect((await whep(showId, invites[role], "multiview,pgm-audio")).status, role).toBe(201);
    }
    for (const role of ["a1", "a2", "producer"]) expect((await whep(showId, invites[role], "multiview,monitor-audio")).status, role).toBe(201);
    for (const role of ["td", "gfx"]) {
      const res = await whep(showId, invites[role], "multiview,monitor-audio");
      expect(res.status, role).toBe(403);
      expect(await res.json()).toEqual({ error: "track-not-allowed" });
      expect((await whep(showId, invites[role], "monitor-audio")).status, role).toBe(403);
    }
    expect((await whep(showId, invites.td, "multiview,bogus")).status).toBe(400);
    expect((await whep(showId, invites.td, "multiview,multiview")).status).toBe(400);
  });

  it("returns the SFU offer, the mid->track map and a resource; PATCH sends the answer; DELETE closes", async () => {
    const sfu = new FakeSfu().install();
    const { showId, invites } = await liveShow(["a1", "td"]);
    const res = await whep(showId, invites.a1, "multiview,monitor-audio");
    expect(res.status).toBe(201);
    const body = (await res.json()) as { type: string; sdp: string; tracks: { trackName: string; mid: string }[]; resource: string; epoch: number; iceServers: unknown };
    expect(body.type).toBe("offer");
    expect(body.sdp).toContain("sfu-offer");
    expect(body.tracks).toEqual([
      { trackName: "multiview", mid: "0" },
      { trackName: "monitor-audio", mid: "1" },
    ]);
    expect(body.epoch).toBe(1);
    expect(body.iceServers).toEqual([{ urls: "stun:stun.cloudflare.com:3478" }]);
    expect(res.headers.get("location")).toBe(body.resource);
    // The subscription points at the publisher's session and track names.
    const sub = sfu.of("subscribe").at(-1);
    expect(sub?.body?.tracks).toEqual([
      { location: "remote", sessionId: "sfu-1", trackName: "multiview" },
      { location: "remote", sessionId: "sfu-1", trackName: "monitor-audio" },
    ]);

    const answer = "v=0\r\ns=browser-answer\r\n";
    // Someone else's invite cannot answer or close it.
    expect((await gw(body.resource, { method: "PATCH", headers: { Authorization: `Bearer ${invites.td}`, "content-type": "application/sdp" }, body: answer })).status).toBe(404);
    expect((await gw(body.resource, { method: "PATCH", headers: { "content-type": "application/sdp", origin: "https://evil.example" }, body: answer })).status).toBe(403); // cookie path from another site
    const ok = await gw(body.resource, { method: "PATCH", headers: { Authorization: `Bearer ${invites.a1}`, "content-type": "application/sdp" }, body: answer });
    expect(ok.status).toBe(204);
    expect(sfu.of("renegotiate").at(-1)?.body).toEqual({ sessionDescription: { type: "answer", sdp: answer } });
    expect((await gw(body.resource, { method: "DELETE", headers: { Authorization: `Bearer ${invites.td}` } })).status).toBe(404);
    expect((await gw(body.resource, { method: "DELETE", headers: { Authorization: `Bearer ${invites.a1}` } })).status).toBe(204);
    expect(sfu.of("close").at(-1)?.body).toEqual({ tracks: [{ mid: "0" }, { mid: "1" }], force: true });
    expect((await gw(body.resource, { method: "DELETE", headers: { Authorization: `Bearer ${invites.a1}` } })).status).toBe(404);
  });

  it("409 not-live before CVP publishes (the page waits); a revoked invite is refused", async () => {
    new FakeSfu().install();
    const showId = freshShowId();
    const secret = await provision(showId);
    const inv = await mintInvite(showId, secret, "td");
    const res = await whep(showId, inv.token);
    expect(res.status).toBe(409);
    expect(await res.json()).toMatchObject({ error: "not-live", state: "off" });
    await gw(`/show/${showId}/invites/${inv.id}`, { method: "DELETE", headers: { Authorization: `Bearer ${secret}` } });
    expect((await whep(showId, inv.token)).status).toBe(401);
  });

  it(`one client holds at most ${MAX_WHEP_PER_CLIENT} playback sessions (the oldest is retired)`, async () => {
    const sfu = new FakeSfu().install();
    const { showId, invites } = await liveShow(["td"]);
    const resources: string[] = [];
    for (let i = 0; i < MAX_WHEP_PER_CLIENT + 1; i++) {
      const res = await whep(showId, invites.td);
      resources.push(((await res.json()) as { resource: string }).resource);
    }
    const rows = await runInDurableObject(env.SHOW_ROOM.getByName(showId), (_i, state) => state.storage.sql.exec("SELECT resource_id FROM whep_sessions").toArray().length);
    expect(rows).toBe(MAX_WHEP_PER_CLIENT);
    expect((await gw(resources[0], { method: "DELETE", headers: { Authorization: `Bearer ${invites.td}` } })).status).toBe(404);
    expect(sfu.of("close").length).toBeGreaterThanOrEqual(1);
  });

  it("a signed-in page plays with its session cookie (same-origin only); role gates monitor-audio", async () => {
    const google = await new FakeGoogle().init();
    google.install();
    const googleImpl = (globalThis.fetch as unknown as Mock).getMockImplementation() as (i: RequestInfo | URL, init?: RequestInit) => Promise<Response>;
    new FakeSfu().install(googleImpl);
    const boss = await bossSession(google);
    const showId = freshShowId();
    const secret = await createShow(boss, showId);
    const cvp = await connectCvp(showId, secret);
    const tdPerson = freshPerson("vtd");
    await addPerson(boss, tdPerson.email, "td");
    const a1Person = freshPerson("va1");
    await addPerson(boss, a1Person.email, "a1");
    const tdCookie = await mustSignIn(google, tdPerson);
    const a1Cookie = await mustSignIn(google, a1Person);
    const { sock } = await sessionSocket(showId, tdCookie);
    await sock?.next((m) => m.type === "hello");
    sock?.send({ type: "video", want: true });
    const enable = await nextEnable(cvp);
    expect((await whip(showId, enable.bearerToken)).status).toBe(201);

    const post = (cookie: string, tracks: string, origin: string | null = ORIGIN) =>
      gw(`/show/${showId}/whep?tracks=${tracks}`, { method: "POST", headers: { cookie, ...(origin ? { origin } : {}) } });
    expect((await post(tdCookie, "multiview")).status).toBe(201);
    expect((await post(tdCookie, "multiview", null)).status).toBe(403); // no Origin: not this site
    expect((await post(tdCookie, "multiview", "https://evil.example")).status).toBe(403);
    expect((await post(tdCookie, "multiview,monitor-audio")).status).toBe(403);
    expect((await post(a1Cookie, "multiview,monitor-audio")).status).toBe(201);
    expect((await gw(`/show/${showId}/whep`, { method: "POST", headers: { origin: ORIGIN } })).status).toBe(401);
  });
});

describe("realtime helpers", () => {
  it("reads mids in order and requires both app id and token", () => {
    expect(sdpMids(CVP_OFFER)).toEqual(["multiview", "pgm-audio", "monitor-audio"]);
    expect(sdpMids("v=0\na=mid:0\na=mid:1\n")).toEqual(["0", "1"]);
    expect(realtimeConfig({ REALTIME_APP_ID: APP_ID, REALTIME_APP_TOKEN: APP_TOKEN })).toEqual({ appId: APP_ID, token: APP_TOKEN });
    expect(realtimeConfig({ REALTIME_APP_ID: APP_ID })).toBeNull();
    expect(realtimeConfig({ REALTIME_APP_ID: "", REALTIME_APP_TOKEN: APP_TOKEN })).toBeNull();
    expect(realtimeConfig({ REALTIME_APP_ID: "bad id!", REALTIME_APP_TOKEN: APP_TOKEN })).toBeNull();
  });
});
