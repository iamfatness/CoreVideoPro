// Browser video: WHIP ingest from CVP, WHEP-style playback for browsers, and the enable/disable
// frames the ShowRoom sends CVP. The Cloudflare Realtime SFU API is a fetch fake (FakeSfu).
import { env } from "cloudflare:workers";
import { runDurableObjectAlarm, runInDurableObject } from "cloudflare:test";
import { afterEach, describe, expect, it, vi, type Mock } from "vitest";
import { REALTIME_API, realtimeConfig, sdpMids } from "../src/realtime";
import { MAX_SDP_BYTES, MAX_WHEP_PER_CONN, VIDEO_GRACE_MS } from "../src/show-room";
import { addPerson, bossSession, createShow, FakeGoogle, freshPerson, mustSignIn, sessionSocket } from "./google";
import { ADMIN, connectClient, connectCvp, freshShowId, gw, mintInvite, provision, settle, showWith, TEST_DEVICE, type Sock } from "./helpers";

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
  /** When set, the next publish call waits for it (to interleave WHIP POSTs). */
  gate: Promise<void> | null = null;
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
          if (this.gate) {
            const g = this.gate;
            this.gate = null;
            await g;
          }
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

/** Each invite's open page socket (its hello's connId): playback is bound to it. */
const connByInvite = new Map<string, string>();

/** Connects a page socket for the invite and remembers its connId. */
async function page(showId: string, invite: string): Promise<Sock> {
  const sock = await connectClient(showId, invite);
  connByInvite.set(invite, connOf(sock));
  return sock;
}

function connOf(sock: Sock): string {
  const hello = sock.frames.find((f) => f.type === "hello");
  if (!hello || typeof hello.connId !== "string") throw new Error("no connId in hello");
  return hello.connId;
}

function whep(showId: string, invite: string | null, tracks?: string, conn: string | null | undefined = invite ? connByInvite.get(invite) : undefined): Promise<Response> {
  const headers: Record<string, string> = {};
  if (invite) Object.assign(headers, { Authorization: `Bearer ${invite}`, Cookie: TEST_DEVICE });
  const q = new URLSearchParams();
  if (conn) q.set("conn", conn);
  if (tracks) q.set("tracks", tracks);
  const qs = q.toString().replace(/%2C/g, ",");
  return gw(`/show/${showId}/whep${qs ? `?${qs}` : ""}`, { method: "POST", headers });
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
    clients[role] = await page(showId, inv.token);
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
      fps: 30,
      videoKbps: 4000,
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

  it("a CVP that was publishing when it dropped, and comes back after the disable, is told to stop", async () => {
    new FakeSfu().install();
    const { showId, secret, cvp, clients } = await liveShow(["td"]);
    cvp.close();
    await settle();
    clients.td.close();
    await settle();
    await expireGrace(showId);
    const cvp2 = await connectCvp(showId, secret);
    expect(await cvp2.next((m) => m.type === "video")).toEqual({ type: "video", enabled: false });
    // Told once: a later reconnect hears nothing about video.
    cvp2.close();
    await settle();
    const cvp3 = await connectCvp(showId, secret);
    await settle();
    expect(cvp3.ofType("video")).toHaveLength(0);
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
      await page(s.showId, inv.token);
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
    expect((await gw(body.resource, { method: "PATCH", headers: { Cookie: TEST_DEVICE, Authorization: `Bearer ${invites.td}`, "content-type": "application/sdp" }, body: answer })).status).toBe(404);
    expect((await gw(body.resource, { method: "PATCH", headers: { "content-type": "application/sdp", origin: "https://evil.example" }, body: answer })).status).toBe(403); // cookie path from another site
    const ok = await gw(body.resource, { method: "PATCH", headers: { Cookie: TEST_DEVICE, Authorization: `Bearer ${invites.a1}`, "content-type": "application/sdp" }, body: answer });
    expect(ok.status).toBe(204);
    expect(sfu.of("renegotiate").at(-1)?.body).toEqual({ sessionDescription: { type: "answer", sdp: answer } });
    expect((await gw(body.resource, { method: "DELETE", headers: { Cookie: TEST_DEVICE, Authorization: `Bearer ${invites.td}` } })).status).toBe(404);
    expect((await gw(body.resource, { method: "DELETE", headers: { Cookie: TEST_DEVICE, Authorization: `Bearer ${invites.a1}` } })).status).toBe(204);
    expect(sfu.of("close").at(-1)?.body).toEqual({ tracks: [{ mid: "0" }, { mid: "1" }], force: true });
    expect((await gw(body.resource, { method: "DELETE", headers: { Cookie: TEST_DEVICE, Authorization: `Bearer ${invites.a1}` } })).status).toBe(404);
  });

  it("409 not-live before CVP publishes (the page waits); a revoked invite is refused", async () => {
    new FakeSfu().install();
    const showId = freshShowId();
    const secret = await provision(showId);
    const inv = await mintInvite(showId, secret, "td");
    await page(showId, inv.token);
    const res = await whep(showId, inv.token);
    expect(res.status).toBe(409);
    expect(await res.json()).toMatchObject({ error: "not-live", state: "off" });
    await gw(`/show/${showId}/invites/${inv.id}`, { method: "DELETE", headers: { Authorization: `Bearer ${secret}` } });
    expect((await whep(showId, inv.token)).status).toBe(401);
  });

  it(`one page socket holds at most ${MAX_WHEP_PER_CONN} sessions; the evicted page is told; tabs never evict each other`, async () => {
    const sfu = new FakeSfu().install();
    const { showId, invites, clients } = await liveShow(["td"]);
    const tab2 = await connectClient(showId, invites.td); // same invite, second tab
    const tab2Res = await whep(showId, invites.td, "multiview", connOf(tab2));
    const tab2Resource = ((await tab2Res.json()) as { resource: string }).resource;
    const resources: string[] = [];
    for (let i = 0; i < MAX_WHEP_PER_CONN + 1; i++) {
      const res = await whep(showId, invites.td);
      resources.push(((await res.json()) as { resource: string }).resource);
    }
    const rows = await runInDurableObject(env.SHOW_ROOM.getByName(showId), (_i, state) =>
      state.storage.sql.exec<{ conn_id: string }>("SELECT conn_id FROM whep_sessions").toArray(),
    );
    expect(rows.filter((r) => r.conn_id === connOf(clients.td))).toHaveLength(MAX_WHEP_PER_CONN);
    expect(rows.filter((r) => r.conn_id === connOf(tab2))).toHaveLength(1); // untouched
    const evicted = await clients.td.next((m) => m.type === "video-evicted");
    expect(evicted).toEqual({ type: "video-evicted", resource: resources[0] });
    expect(tab2.ofType("video-evicted")).toHaveLength(0);
    expect((await gw(resources[0], { method: "DELETE", headers: { Cookie: TEST_DEVICE, Authorization: `Bearer ${invites.td}` } })).status).toBe(404);
    expect((await gw(tab2Resource, { method: "DELETE", headers: { Cookie: TEST_DEVICE, Authorization: `Bearer ${invites.td}` } })).status).toBe(204);
    expect(sfu.of("close").length).toBeGreaterThanOrEqual(1);
  });

  it("playback needs the caller's own open socket (conn), not someone else's", async () => {
    new FakeSfu().install();
    const { showId, invites, clients } = await liveShow(["td", "a1"]);
    expect((await whep(showId, invites.td, "multiview", null)).status).toBe(409);
    expect(await (await whep(showId, invites.td, "multiview", null)).json()).toMatchObject({ error: "no-socket" });
    expect((await whep(showId, invites.td, "multiview", connOf(clients.a1))).status).toBe(409); // a1's socket
    expect((await whep(showId, invites.td, "multiview", "nope")).status).toBe(409);
    expect((await whep(showId, invites.td, "multiview")).status).toBe(201);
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
    const a1Sock = (await sessionSocket(showId, a1Cookie)).sock as Sock;
    await a1Sock.next((m) => m.type === "hello");
    sock?.send({ type: "video", want: true });
    const enable = await nextEnable(cvp);
    expect((await whip(showId, enable.bearerToken)).status).toBe(201);

    const conns = new Map([
      [tdCookie, connOf(sock as Sock)],
      [a1Cookie, connOf(a1Sock)],
    ]);
    const post = (cookie: string, tracks: string, origin: string | null = ORIGIN) =>
      gw(`/show/${showId}/whep?conn=${conns.get(cookie)}&tracks=${tracks}`, { method: "POST", headers: { cookie, ...(origin ? { origin } : {}) } });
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

/** The whep_sessions rows (conn, client) of a show. */
function whepRows(showId: string): Promise<{ conn_id: string; client_id: string; sfu_session: string }[]> {
  return runInDurableObject(env.SHOW_ROOM.getByName(showId), (_i, state) =>
    state.storage.sql.exec<{ conn_id: string; client_id: string; sfu_session: string }>("SELECT conn_id, client_id, sfu_session FROM whep_sessions").toArray(),
  );
}

function closedSessions(sfu: FakeSfu): string[] {
  return sfu.of("close").map((c) => /\/sessions\/([^/]+)\//.exec(c.path)?.[1] ?? "");
}

describe("review fixes (#1490)", () => {
  it("1. revoking an invite ends its playback at once (rows and SFU subscription)", async () => {
    const sfu = new FakeSfu().install();
    const showId = freshShowId();
    const secret = await provision(showId);
    const cvp = await connectCvp(showId, secret);
    const inv = await mintInvite(showId, secret, "a1");
    const a1 = await page(showId, inv.token);
    await wantVideo(a1);
    const enable = await nextEnable(cvp);
    expect((await whip(showId, enable.bearerToken)).status).toBe(201);
    expect((await whep(showId, inv.token, "multiview,monitor-audio")).status).toBe(201);
    const [row] = await whepRows(showId);
    const res = await gw(`/show/${showId}/invites/${inv.id}`, { method: "DELETE", headers: { Authorization: `Bearer ${secret}` } });
    expect(res.status).toBe(200);
    expect(await whepRows(showId)).toHaveLength(0);
    expect(closedSessions(sfu)).toContain(row.sfu_session);
  });

  it("1. a kick ends that connection's playback; a page closing its socket ends its playback", async () => {
    const sfu = new FakeSfu().install();
    const { showId, invites, clients } = await liveShow(["td", "a1"]);
    expect((await whep(showId, invites.td)).status).toBe(201);
    expect((await whep(showId, invites.a1)).status).toBe(201);
    const rows = await whepRows(showId);
    const tdRow = rows.find((r) => r.conn_id === connOf(clients.td));
    expect(await env.SHOW_ROOM.getByName(showId).kick(connOf(clients.td))).toMatchObject({ role: "td" });
    expect((await whepRows(showId)).map((r) => r.conn_id)).toEqual([connOf(clients.a1)]);
    expect(closedSessions(sfu)).toContain(tdRow?.sfu_session);
    clients.a1.close();
    await settle();
    expect(await whepRows(showId)).toHaveLength(0);
  });

  it("1. a revoked invite found by the alarm, and a role change, end playback; the new role cannot get monitor-audio", async () => {
    new FakeSfu().install();
    const { showId, invites } = await liveShow(["td"]);
    expect((await whep(showId, invites.td)).status).toBe(201);
    await runInDurableObject(env.SHOW_ROOM.getByName(showId), (_i, state) => {
      state.storage.sql.exec("UPDATE invites SET revoked_at = 1");
    });
    await runDurableObjectAlarm(env.SHOW_ROOM.getByName(showId));
    expect(await whepRows(showId)).toHaveLength(0);
  });

  it("1. an account whose role changes loses its playback; as td it cannot take monitor-audio", async () => {
    const google = await new FakeGoogle().init();
    google.install();
    const googleImpl = (globalThis.fetch as unknown as Mock).getMockImplementation() as (i: RequestInfo | URL, init?: RequestInit) => Promise<Response>;
    new FakeSfu().install(googleImpl);
    const boss = await bossSession(google);
    const showId = freshShowId();
    const secret = await createShow(boss, showId);
    const cvp = await connectCvp(showId, secret);
    const person = freshPerson("vrole");
    const accountId = await addPerson(boss, person.email, "a1");
    const cookie = await mustSignIn(google, person);
    const sock = (await sessionSocket(showId, cookie)).sock as Sock;
    await sock.next((m) => m.type === "hello");
    sock.send({ type: "video", want: true });
    const enable = await nextEnable(cvp);
    expect((await whip(showId, enable.bearerToken)).status).toBe(201);
    const post = (conn: string) =>
      gw(`/show/${showId}/whep?conn=${conn}&tracks=multiview,monitor-audio`, { method: "POST", headers: { cookie, origin: ORIGIN } });
    expect((await post(connOf(sock))).status).toBe(201);
    const { adminCall } = await import("./google");
    expect((await adminCall(boss, "POST", `people/${accountId}`, { role: "td" })).status).toBe(200);
    expect((await sock.closed).code).toBe(4005);
    expect(await whepRows(showId)).toHaveLength(0);
    const again = (await sessionSocket(showId, cookie)).sock as Sock;
    await again.next((m) => m.type === "hello");
    expect((await post(connOf(again))).status).toBe(403);
  });

  it("2. CVP going away retires the publish: browsers see starting, playback is refused, SFU tracks closed", async () => {
    const sfu = new FakeSfu().install();
    const { showId, cvp, clients, invites } = await liveShow(["td"]);
    expect((await whep(showId, invites.td)).status).toBe(201);
    cvp.close();
    await clients.td.next((m) => m.type === "video" && m.state === "starting");
    const res = await whep(showId, invites.td);
    expect(res.status).toBe(409);
    expect(await res.json()).toMatchObject({ error: "not-live", state: "starting" });
    expect(closedSessions(sfu)).toEqual(expect.arrayContaining(["sfu-1", "sfu-2"]));
    expect(await whepRows(showId)).toHaveLength(0);
  });

  it("2. after the grace disable the publish is gone; the next enable says starting, never a dead live", async () => {
    new FakeSfu().install();
    const { showId, secret, cvp, clients } = await liveShow(["td"]);
    clients.td.close();
    await settle();
    await expireGrace(showId);
    await cvp.next((m) => m.type === "video" && m.enabled === false);
    const publisher = await runInDurableObject(env.SHOW_ROOM.getByName(showId), (_i, state) => state.storage.sql.exec("SELECT * FROM video_publisher").toArray().length);
    expect(publisher).toBe(0);
    const td = await connectClient(showId, (await mintInvite(showId, secret, "td")).token);
    await wantVideo(td);
    const frame = await td.next((m) => m.type === "video" && m.state !== "off");
    expect(frame.state).toBe("starting");
  });

  it("3. a superseded WHIP POST that finishes last does not win; its SFU session is closed", async () => {
    const sfu = new FakeSfu().install();
    const { showId, cvp, clients } = await showWith(["td"]);
    await wantVideo(clients.td);
    const { bearerToken } = await nextEnable(cvp);
    let release!: () => void;
    sfu.gate = new Promise((r) => (release = r));
    const slow = whip(showId, bearerToken); // takes the gate (sessions sfu-1)
    await settle(50);
    const fast = await whip(showId, bearerToken); // sfu-2
    expect(fast.status).toBe(201);
    release();
    const late = await slow;
    expect(late.status).toBe(409);
    expect(await late.json()).toEqual({ error: "superseded" });
    expect(closedSessions(sfu)).toContain("sfu-1");
    const pub = await runInDurableObject(env.SHOW_ROOM.getByName(showId), (_i, state) => state.storage.sql.exec<{ sfu_session: string }>("SELECT sfu_session FROM video_publisher").toArray()[0]);
    expect(pub.sfu_session).toBe("sfu-2");
  });

  it("3. a WHIP POST still in flight when the token rotates is dropped", async () => {
    const sfu = new FakeSfu().install();
    const { showId, secret, cvp, clients } = await showWith(["td"]);
    await wantVideo(clients.td);
    const { bearerToken } = await nextEnable(cvp);
    let release!: () => void;
    sfu.gate = new Promise((r) => (release = r));
    const slow = whip(showId, bearerToken);
    await settle(50);
    const cvp2 = await connectCvp(showId, secret); // reconnect: rotation
    await nextEnable(cvp2);
    release();
    expect((await slow).status).toBe(409);
    expect(closedSessions(sfu)).toContain("sfu-1");
    await settle();
    expect(clients.td.ofType("video").some((f) => f.state === "live")).toBe(false);
  });

  it("5. a gateway-side close recounts demand at once (no wait for webSocketClose)", async () => {
    new FakeSfu().install();
    const { showId, cvp, clients } = await showWith(["td"]);
    await wantVideo(clients.td);
    await nextEnable(cvp);
    await env.SHOW_ROOM.getByName(showId).kick(connOf(clients.td));
    expect(await meta(showId, "video_disable_at")).not.toBeNull();
  });

  it("7. PATCH and DELETE on playback are rate limited; the client's bucket goes with its last socket", async () => {
    new FakeSfu().install();
    const { showId, invites, clients } = await liveShow(["td"]);
    const statuses = (
      await Promise.all(Array.from({ length: 150 }, () => gw(`/show/${showId}/whep/nope`, { method: "DELETE", headers: { Cookie: TEST_DEVICE, Authorization: `Bearer ${invites.td}` } })))
    ).map((r) => r.status);
    expect(statuses).toContain(429);
    const inviteId = await runInDurableObject(env.SHOW_ROOM.getByName(showId), (_i, state) => state.storage.sql.exec<{ id: string }>("SELECT id FROM invites").toArray()[0].id);
    const hasBucket = () =>
      runInDurableObject(env.SHOW_ROOM.getByName(showId), (instance) => (instance as unknown as { buckets: Map<string, unknown> }).buckets.has(`whep:${inviteId}`));
    expect(await hasBucket()).toBe(true);
    clients.td.close();
    await settle();
    expect(await hasBucket()).toBe(false);
  });

  it("10. SDP bodies are capped in bytes: Content-Length up front, and multi-byte text counted as bytes", async () => {
    const sfu = new FakeSfu().install();
    const { showId, invites, enable } = await liveShow(["td"]);
    const res = await whep(showId, invites.td);
    const { resource } = (await res.json()) as { resource: string };
    const before = sfu.of("renegotiate").length;
    // Under the cap in UTF-16 units, over it in UTF-8 bytes.
    const wide = "v=0\r\n" + "\u00e9".repeat(MAX_SDP_BYTES / 2 + 10);
    expect(wide.length).toBeLessThan(MAX_SDP_BYTES);
    const patch = await gw(resource, { method: "PATCH", headers: { Cookie: TEST_DEVICE, Authorization: `Bearer ${invites.td}`, "content-type": "application/sdp" }, body: wide });
    expect(patch.status).toBe(413);
    expect(sfu.of("renegotiate").length).toBe(before);
    // A declared length over the cap is refused before reading.
    const big = await gw(`/show/${showId}/whip`, {
      method: "POST",
      headers: { Authorization: `Bearer ${enable.bearerToken}`, "content-type": "application/sdp", "content-length": String(MAX_SDP_BYTES + 1) },
      body: "x".repeat(MAX_SDP_BYTES + 1),
    });
    expect(big.status).toBe(413);
    // Not UTF-8: refused.
    const bad = await gw(resource, { method: "PATCH", headers: { Cookie: TEST_DEVICE, Authorization: `Bearer ${invites.td}`, "content-type": "application/sdp" }, body: new Uint8Array([0xff, 0xfe, 0x00]) });
    expect(bad.status).toBe(400);
  });
});

describe("second review fixes (#1490)", () => {
  it("2. rotating the show secret revokes the publish token and retires the publish", async () => {
    const sfu = new FakeSfu().install();
    const { showId, clients, enable } = await liveShow(["td"]);
    const res = await gw(`/show/${showId}/provision`, {
      method: "POST",
      headers: { Authorization: `Bearer ${ADMIN}`, "content-type": "application/json", "cf-connecting-ip": "203.0.113.250" },
      body: JSON.stringify({ rotate: true }),
    });
    expect(res.status).toBe(201);
    await clients.td.next((m) => m.type === "video" && m.state === "starting");
    expect(await meta(showId, "video_token_hash")).toBeNull();
    expect((await whip(showId, enable.bearerToken)).status).toBe(401);
    expect(closedSessions(sfu)).toContain("sfu-1");
  });

  it("4. the CVP link and the publish are coupled: a reconnect re-enables and republishes under a fresh epoch", async () => {
    new FakeSfu().install();
    const { showId, secret, cvp, clients, invites } = await liveShow(["td"]);
    expect((await clients.td.next((m) => m.type === "video" && m.state === "live")).epoch).toBe(1);
    cvp.close();
    await clients.td.next((m) => m.type === "video" && m.state === "starting");
    const cvp2 = await connectCvp(showId, secret);
    const again = await nextEnable(cvp2);
    expect(again.bearerToken).not.toBe("");
    expect((await whip(showId, again.bearerToken)).status).toBe(201);
    const live = await clients.td.next((m) => m.type === "video" && m.state === "live" && m.epoch !== 1);
    expect(live.epoch).toBe(2);
    expect((await whep(showId, invites.td)).status).toBe(201);
  });

  it("7. a rotation's CVP close is handled once (link down once, even when webSocketClose follows)", async () => {
    new FakeSfu().install();
    const { showId, clients } = await liveShow(["td"]);
    await gw(`/show/${showId}/provision`, {
      method: "POST",
      headers: { Authorization: `Bearer ${ADMIN}`, "content-type": "application/json", "cf-connecting-ip": "203.0.113.251" },
      body: JSON.stringify({ rotate: true }),
    });
    await settle(300);
    expect(clients.td.frames.filter((f) => f.type === "link" && f.cvp === "down")).toHaveLength(1);
  });

  it("8. a socket's end is handled once even across hibernation (flag on the socket, not in memory)", async () => {
    new FakeSfu().install();
    const { showId, cvp, clients } = await showWith(["td", "a1"]);
    const before = cvp.ofType("presence").length;
    await runInDurableObject(env.SHOW_ROOM.getByName(showId), async (instance, state) => {
      const room = instance as unknown as { closeClient(ws: WebSocket, c: number, r: string): Promise<boolean>; onSocketGone(ws: WebSocket): Promise<void>; goneConns?: Set<string> };
      const ws = state.getWebSockets("role:td")[0];
      await room.closeClient(ws, 4403, "test");
      room.goneConns?.clear(); // what hibernation does to in-memory state
      await room.onSocketGone(ws);
    });
    await settle();
    expect(cvp.ofType("presence").length - before).toBe(1);
    expect(clients.a1.closeCode).toBeNull();
  });

  it("9. DELETE of a playback session drops the row even without Realtime config", async () => {
    new FakeSfu().install();
    const { showId, invites } = await liveShow(["td"]);
    const { resource } = (await (await whep(showId, invites.td)).json()) as { resource: string };
    const stub = env.SHOW_ROOM.getByName(showId);
    await runInDurableObject(stub, (instance) => {
      const room = instance as unknown as { env: Record<string, unknown> };
      room.env = { ...room.env, REALTIME_APP_TOKEN: "" };
    });
    try {
      const res = await gw(resource, { method: "DELETE", headers: { Cookie: TEST_DEVICE, Authorization: `Bearer ${invites.td}` } });
      expect(res.status).toBe(204);
      expect(await whepRows(showId)).toHaveLength(0);
    } finally {
      await runInDurableObject(stub, (instance) => {
        const room = instance as unknown as { env: Record<string, unknown> };
        room.env = { ...room.env, REALTIME_APP_TOKEN: APP_TOKEN };
      });
    }
  });

  it("10. the hello lists the tracks the role may play", async () => {
    new FakeSfu().install();
    const { clients } = await showWith(["td", "gfx", "a1", "a2", "producer"]);
    const tracksOf = (sock: Sock) => sock.frames.find((f) => f.type === "hello")?.videoTracks;
    for (const role of ["td", "gfx"]) expect(tracksOf(clients[role]), role).toEqual(["multiview", "pgm-audio"]);
    for (const role of ["a1", "a2", "producer"]) expect(tracksOf(clients[role]), role).toEqual(["multiview", "pgm-audio", "monitor-audio"]);
  });
});
