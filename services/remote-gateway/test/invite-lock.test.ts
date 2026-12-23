// Invite links lock to the first device that opens them (owner ruling 2026-12-23).
import { beforeAll, describe, expect, it } from "vitest";
import { adminCall, auditRows, bossSession, createShow, FakeGoogle, type Admin } from "./google";
import { connectCvp, deviceCookie, freshShowId, gw, mintInvite, openSocket, provision, settle, type Sock } from "./helpers";

let google: FakeGoogle;
let boss: Admin;

beforeAll(async () => {
  google = await new FakeGoogle().init();
  google.install();
  boss = await bossSession(google);
});

const OTHER = deviceCookie("other-device-secret-0123456789abcdef");

function setCookieOf(res: Response): string | null {
  return res.headers.get("set-cookie");
}

/** The device cookie a page response set, as a Cookie header. */
function cookieFrom(res: Response): string {
  const sc = setCookieOf(res);
  const m = /(__Host-cvp_device=[A-Za-z0-9_-]+)/.exec(sc ?? "");
  if (!m) throw new Error(`no device cookie in ${sc}`);
  return m[1];
}

function page(path: string, showId: string, token: string, cookie?: string): Promise<Response> {
  const q = new URLSearchParams({ show: showId, invite: token });
  return gw(`${path}?${q}`, { headers: cookie ? { Cookie: cookie } : {} });
}

async function sock(showId: string, token: string, cookie?: string): Promise<{ res: Response; sock?: Sock }> {
  return openSocket(`/show/${showId}/client?invite=${encodeURIComponent(token)}`, cookie ? { Cookie: cookie } : {});
}

async function helloed(showId: string, token: string, cookie: string): Promise<Sock> {
  const { res, sock: s } = await sock(showId, token, cookie);
  if (!s) throw new Error(`socket failed: ${res.status}`);
  await s.next((m) => m.type === "hello");
  return s;
}

async function setup() {
  const showId = freshShowId();
  const secret = await provision(showId);
  const inv = await mintInvite(showId, secret, "td");
  return { showId, secret, inv };
}

describe("invite locks to the first device", () => {
  it("the first page load claims it with a __Host- HttpOnly device cookie; the same device opens every page", async () => {
    const { showId, inv } = await setup();
    const first = await page("/td", showId, inv.token);
    expect(first.status).toBe(200);
    const sc = setCookieOf(first) ?? "";
    expect(sc).toMatch(/^__Host-cvp_device=[A-Za-z0-9_-]{40,}; Path=\/; Secure; HttpOnly; SameSite=Lax; Max-Age=\d+$/);
    expect(first.headers.get("cache-control")).toBe("no-store");
    const mine = cookieFrom(first);
    expect((await page("/td", showId, inv.token, mine)).status).toBe(200);
    expect((await page("/a1", showId, inv.token, mine)).status).toBe(200);
    expect((await page("/frame", showId, inv.token, mine)).status).toBe(200);
  });

  it("any other browser gets the plain in-use page (403), with or without a device cookie", async () => {
    const { showId, inv } = await setup();
    await page("/td", showId, inv.token);
    for (const cookie of [undefined, OTHER]) {
      const res = await page("/td", showId, inv.token, cookie);
      expect(res.status).toBe(403);
      expect(setCookieOf(res)).toBeNull();
      const body = await res.text();
      expect(body).toContain("In use on another device");
      expect(body).not.toContain(inv.token);
    }
    expect((await page("/a1.html", showId, inv.token, OTHER)).status).toBe(403);
  });

  it("a browser that already has a device cookie claims with it (one device id per browser)", async () => {
    const { showId, secret, inv } = await setup();
    const res = await page("/td", showId, inv.token, OTHER);
    expect(res.status).toBe(200);
    expect(cookieFrom(res)).toBe(OTHER);
    const second = await mintInvite(showId, secret, "a1");
    expect((await page("/a1", showId, second.token, OTHER)).status).toBe(200);
  });

  it("an unusable invite (unknown, revoked) serves the page unchanged and claims nothing", async () => {
    const { showId, secret, inv } = await setup();
    const unknown = await page("/td", showId, "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
    expect(unknown.status).toBe(200);
    expect(setCookieOf(unknown)).toBeNull();
    await gw(`/show/${showId}/invites/${inv.id}`, { method: "DELETE", headers: { Authorization: `Bearer ${secret}` } });
    const revoked = await page("/td", showId, inv.token);
    expect(revoked.status).toBe(200);
    expect(setCookieOf(revoked)).toBeNull();
  });

  it("signed-in pages and plain pages set no device cookie", async () => {
    expect(setCookieOf(await gw("/td?show=x&session=1"))).toBeNull();
    expect(setCookieOf(await gw("/frame"))).toBeNull();
  });

  it("sockets: the claiming device opens several (TD + A1); another device is closed 4009 invite-in-use", async () => {
    const { showId, secret, inv } = await setup();
    const cvp = await connectCvp(showId, secret);
    const mine = cookieFrom(await page("/td", showId, inv.token));
    const td = await helloed(showId, inv.token, mine);
    const a1 = await helloed(showId, inv.token, mine);
    for (const cookie of [OTHER, undefined]) {
      const { sock: s } = await sock(showId, inv.token, cookie);
      expect(s).toBeDefined();
      expect(await s!.closed).toEqual({ code: 4009, reason: "invite-in-use" });
      expect(s!.ofType("hello")).toHaveLength(0);
    }
    await settle();
    expect(td.closeCode).toBeNull();
    expect(a1.closeCode).toBeNull();
    td.close();
    a1.close();
    cvp.close();
  });

  it("a socket with a device cookie claims an unclaimed invite; one with none is told 4010 device-required", async () => {
    const { showId, inv } = await setup();
    const { sock: bare } = await sock(showId, inv.token);
    expect(await bare!.closed).toEqual({ code: 4010, reason: "device-required" });
    const s = await helloed(showId, inv.token, OTHER);
    expect((await page("/td", showId, inv.token, OTHER)).status).toBe(200);
    expect((await page("/td", showId, inv.token)).status).toBe(403);
    s.close();
  });

  it("a wrong token is still a plain 401, whatever the cookie", async () => {
    const { showId } = await setup();
    expect((await sock(showId, "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA", OTHER)).res.status).toBe(401);
  });

  it("video playback from another device is 403 invite-in-use", async () => {
    const { showId, inv } = await setup();
    const mine = cookieFrom(await page("/td", showId, inv.token));
    const s = await helloed(showId, inv.token, mine);
    const conn = (s.frames.find((f) => f.type === "hello") as { connId: string }).connId;
    for (const cookie of [OTHER, undefined]) {
      const headers: Record<string, string> = { Authorization: `Bearer ${inv.token}` };
      if (cookie) headers.Cookie = cookie;
      const res = await gw(`/show/${showId}/whep?conn=${conn}`, { method: "POST", headers });
      expect(res.status).toBe(403);
      expect(await res.json()).toEqual({ error: "invite-in-use" });
      const patch = await gw(`/show/${showId}/whep/abc`, { method: "DELETE", headers });
      expect(patch.status).toBe(403);
    }
    s.close();
  });
});

describe("admin release", () => {
  it("lists the claim, releases it (closing that device's sockets, audited), and the next device claims", async () => {
    const showId = freshShowId();
    const secret = await createShow(boss, showId);
    const cvp = await connectCvp(showId, secret);
    const minted = (await (await adminCall(boss, "POST", "invites", { showId, role: "td", name: "Guest TD" })).json()) as {
      invite: { id: string };
      url: string;
    };
    const id = minted.invite.id;
    const token = new URL(minted.url).searchParams.get("invite") as string;

    type Listed = { id: string; claimed: boolean; claimedAt: number | null; connected: number };
    const listed = async () => ((await (await adminCall(boss, "GET", "invites")).json()) as { invites: Listed[] }).invites.find((i) => i.id === id)!;
    expect(await listed()).toMatchObject({ claimed: false, claimedAt: null });

    const before = Date.now();
    const mine = cookieFrom(await page("/td", showId, token));
    const s = await helloed(showId, token, mine);
    const l = await listed();
    expect(l).toMatchObject({ claimed: true, connected: 1 });
    expect(l.claimedAt).toBeGreaterThanOrEqual(before);

    const res = await adminCall(boss, "POST", `invites/${id}/release`);
    expect(res.status).toBe(200);
    expect(await res.json()).toMatchObject({ ok: true, closedSockets: 1 });
    expect(await s.closed).toEqual({ code: 4009, reason: "invite-in-use" });
    expect(await listed()).toMatchObject({ claimed: false, claimedAt: null });
    const audit = await auditRows(boss);
    expect(audit.find((a) => a.kind === "invite.release" && String(a.target).includes(id))).toBeDefined();

    // Not revoked: the next device to open the link claims it, and the old one is now the other device.
    expect((await page("/td", showId, token, OTHER)).status).toBe(200);
    expect((await page("/td", showId, token, mine)).status).toBe(403);
    const again = await helloed(showId, token, OTHER);
    again.close();

    expect((await adminCall(boss, "POST", "invites/nope/release")).status).toBe(404);
    cvp.close();
  });

  it("the legacy show-secret listing reports the claim", async () => {
    const { showId, secret, inv } = await setup();
    await page("/td", showId, inv.token);
    const res = await gw(`/show/${showId}/invites`, { headers: { Authorization: `Bearer ${secret}` } });
    const { invites } = (await res.json()) as { invites: { id: string; claimed: boolean; claimedAt: number | null }[] };
    expect(invites.find((i) => i.id === inv.id)).toMatchObject({ claimed: true });
    expect(JSON.stringify(invites)).not.toMatch(/device|hash/i);
  });
});
