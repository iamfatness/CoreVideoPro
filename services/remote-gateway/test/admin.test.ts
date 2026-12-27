import { env } from "cloudflare:workers";
import { runInDurableObject } from "cloudflare:test";
import { beforeAll, describe, expect, it } from "vitest";
import { DIRECTORY_NAME } from "../src/directory";
import {
  addPerson,
  adminCall,
  auditRows,
  bossSession,
  createShow,
  csrfOf,
  FakeGoogle,
  freshPerson,
  mustSignIn,
  ORIGIN,
  sessionSocket,
  type Admin,
} from "./google";
import { connectClient, connectCvp, freshShowId, gw, openSocket, settle, type Sock } from "./helpers";

let google: FakeGoogle;
let boss: Admin;

beforeAll(async () => {
  google = await new FakeGoogle().init();
  google.install();
  boss = await bossSession(google);
});

async function connected(showId: string, cookie: string): Promise<Sock> {
  const { res, sock } = await sessionSocket(showId, cookie);
  if (!sock) throw new Error(`session socket failed: ${res.status}`);
  return sock;
}

/** Signs in a new person with `role`; returns their cookie and account id. */
async function crew(role: string, extra: Record<string, unknown> = {}): Promise<{ cookie: string; id: string; email: string }> {
  const p = freshPerson(role);
  const id = await addPerson(boss, p.email, role, extra);
  return { cookie: await mustSignIn(google, p), id, email: p.email };
}

describe("admin access", () => {
  it("non-admins get 403 on /admin and every admin API; signed-out browsers get 401", async () => {
    const { cookie } = await crew("td");
    const csrf = await csrfOf(cookie);
    expect((await gw("/admin", { headers: { cookie } })).status).toBe(403);
    const me = { cookie, csrf };
    for (const path of ["people", "shows", "invites", "audit"]) expect((await adminCall(me, "GET", path)).status, path).toBe(403);
    expect((await adminCall(me, "POST", "people", { email: "x@example.com", role: "td" })).status).toBe(403);
    expect((await adminCall(me, "POST", "shows", { id: freshShowId() })).status).toBe(403);
    expect((await gw("/admin/api/people")).status).toBe(401);
  });

  it("the admin page renders for admins with a CSRF meta tag and no inline script", async () => {
    const res = await gw("/admin", { headers: { cookie: boss.cookie } });
    expect(res.status).toBe(200);
    const page = await res.text();
    expect(page).toContain(`<meta name="csrf-token" content="${boss.csrf}">`);
    expect(page).toContain('<script type="module" src="/admin.js"></script>');
    expect(page).not.toMatch(/<script(?![^>]*\bsrc=)/);
    expect(page).toContain("People");
  });
});

describe("CSRF", () => {
  it("rejects state-changing admin requests without the token, with a wrong token, or from a foreign/missing Origin", async () => {
    const body = { email: freshPerson().email, role: "a1" };
    expect((await adminCall(boss, "POST", "people", body, { "x-csrf-token": "" })).status).toBe(403);
    expect((await adminCall(boss, "POST", "people", body, { "x-csrf-token": "nope" })).status).toBe(403);
    expect((await adminCall(boss, "POST", "people", body, { origin: "https://evil.example" })).status).toBe(403);
    const noOrigin = await gw("/admin/api/people", {
      method: "POST",
      headers: { cookie: boss.cookie, "x-csrf-token": boss.csrf, "content-type": "application/json" },
      body: JSON.stringify(body),
    });
    expect(noOrigin.status).toBe(403);
    // Another session's token does not work either.
    const other = await mustSignIn(google, { email: "boss@example.com", sub: "google-sub-boss" });
    expect((await adminCall({ cookie: other, csrf: boss.csrf }, "POST", "people", body)).status).toBe(403);
    // Nothing was created.
    const people = ((await (await adminCall(boss, "GET", "people")).json()) as { people: { email: string }[] }).people;
    expect(people.some((p) => p.email === body.email)).toBe(false);
    // No admin action is reachable by GET.
    expect((await adminCall(boss, "GET", "shows/whatever/rotate")).status).toBe(404);
    expect((await adminCall(boss, "GET", "people/abc/remove")).status).toBe(404);
  });
});

describe("shows", () => {
  it("create returns the CVP secret once; rotate replaces it and drops CVP; listing never shows it", async () => {
    const showId = freshShowId();
    const res = await adminCall(boss, "POST", "shows", { id: showId, name: "Friday Show" });
    expect(res.status).toBe(201);
    const { showSecret } = (await res.json()) as { showSecret: string };
    expect(showSecret.length).toBeGreaterThanOrEqual(43);
    expect((await adminCall(boss, "POST", "shows", { id: showId })).status).toBe(409);

    const cvp = await connectCvp(showId, showSecret);
    await settle();
    const listText = await (await adminCall(boss, "GET", "shows")).text();
    expect(listText).not.toContain(showSecret);
    const listed = (JSON.parse(listText) as { shows: { id: string; cvp: string; name: string }[] }).shows.find((s) => s.id === showId);
    expect(listed).toMatchObject({ name: "Friday Show", cvp: "up" });

    const rot = await adminCall(boss, "POST", `shows/${showId}/rotate`);
    expect(rot.status).toBe(200);
    const { showSecret: second } = (await rot.json()) as { showSecret: string };
    expect(second).not.toBe(showSecret);
    expect((await cvp.closed).code).toBe(4001);
    expect((await openSocket(`/show/${showId}/cvp?key=${showSecret}`)).res.status).toBe(401);
    (await connectCvp(showId, second)).close();
  });

  it("tells CVP a signed-in person joined with an account, so it never offers an invite revoke for them", async () => {
    const showId = freshShowId();
    const secret = await createShow(boss, showId);
    const cvp = await connectCvp(showId, secret);
    await cvp.next((m) => m.type === "presence");
    const gfx = await crew("gfx");
    const sock = await connected(showId, gfx.cookie);
    await sock.next((m) => m.type === "hello");
    const frame = await cvp.next((m) => m.type === "presence" && (m.clients as unknown[]).length === 1);
    expect(frame).toEqual({ type: "presence", clients: [{ id: gfx.id, name: expect.any(String), role: "gfx", pages: 1, via: "account" }] });
  });

  it("validates show ids and shows who is connected, and kick closes that connection", async () => {
    expect((await adminCall(boss, "POST", "shows", { id: "a b" })).status).toBe(400);
    const showId = freshShowId();
    await createShow(boss, showId);
    const td = await crew("td");
    const sock = await connected(showId, td.cookie);
    await sock.next((m) => m.type === "hello");
    const shows = ((await (await adminCall(boss, "GET", "shows")).json()) as { shows: { id: string; clients: { connId: string; id: string; role: string; via: string }[] }[] }).shows;
    const row = shows.find((s) => s.id === showId);
    expect(row?.clients).toHaveLength(1);
    expect(row?.clients[0]).toMatchObject({ id: td.id, role: "td", via: "account" });
    const kick = await adminCall(boss, "POST", `shows/${showId}/kick`, { connId: row?.clients[0].connId });
    expect(kick.status).toBe(200);
    expect((await sock.closed).code).toBe(4403);
    expect((await adminCall(boss, "POST", `shows/${showId}/kick`, { connId: "gone" })).status).toBe(404);
  });

  it("shows provisioned with ADMIN_TOKEN appear in the directory", async () => {
    const showId = freshShowId();
    const res = await gw(`/show/${showId}/provision`, { method: "POST", headers: { Authorization: "Bearer test-admin-token-not-a-secret-0123456789" } });
    expect(res.status).toBe(201);
    const shows = ((await (await adminCall(boss, "GET", "shows")).json()) as { shows: { id: string }[] }).shows;
    expect(shows.some((s) => s.id === showId)).toBe(true);
  });
});

describe("Google users on the relay", () => {
  it("are identified by account id and still held to their role's allow-list", async () => {
    const showId = freshShowId();
    const secret = await createShow(boss, showId);
    const cvp = await connectCvp(showId, secret);
    const a1 = await crew("a1");
    const sock = await connected(showId, a1.cookie);
    expect(await sock.next((m) => m.type === "hello")).toMatchObject({ client: { id: a1.id, role: "a1" }, cvp: "up" });

    sock.send({ type: "invoke", requestId: "cut", action: "transport.cut", args: [{}] });
    expect(await sock.next((m) => m.type === "result")).toMatchObject({ requestId: "cut", ok: false, error: "forbidden" });
    sock.send({ type: "invoke", requestId: "fader", action: "audio.strip.set", args: [{ sourceId: "s1", faderDb: -3 }] });
    const fwd = await cvp.next((m) => m.type === "invoke");
    expect(fwd).toMatchObject({ action: "audio.strip.set", client: { id: a1.id, role: "a1" } });
    cvp.send({ type: "result", requestId: fwd.requestId, ok: true, seq: 3 });
    expect(await sock.next((m) => m.type === "result")).toEqual({ type: "result", requestId: "fader", ok: true, seq: 3 });
    await settle();
    expect(cvp.ofType("invoke").map((m) => m.action)).toEqual(["audio.strip.set"]);
  });

  it("refuses a show outside the account's allow-list, a foreign Origin, and a missing session", async () => {
    const showId = freshShowId();
    await createShow(boss, showId);
    const limited = await crew("td", { shows: ["some-other-show"] });
    const { sock } = await sessionSocket(showId, limited.cookie);
    expect((await sock!.closed).code).toBe(4403);
    expect((await sessionSocket(showId, limited.cookie, "https://evil.example")).res.status).toBe(403);
    const anon = await sessionSocket(showId, null);
    expect((await anon.sock!.closed).code).toBe(4401);
    // The landing page lists only allowed shows.
    const page = await (await gw("/", { headers: { cookie: limited.cookie } })).text();
    expect(page).not.toContain(showId);
    // An unknown show is refused even for an unrestricted account.
    const td = await crew("td");
    expect((await (await sessionSocket(freshShowId(), td.cookie)).sock!.closed).code).toBe(4403);
  });

  it("a forged identity header from the browser is ignored", async () => {
    const showId = freshShowId();
    await createShow(boss, showId);
    const forged = JSON.stringify({ accountId: "evil", name: "Evil", role: "td", expiresAt: Date.now() + 1e9, sessionTag: "x" });
    const { res } = await openSocket(`/show/${showId}/client`, { "x-cvp-identity": forged });
    expect(res.status).toBe(401);
    const { sock } = await openSocket(`/show/${showId}/client`, { "x-cvp-identity": forged, origin: ORIGIN });
    expect((await sock!.closed).code).toBe(4401);
  });

  it("landing shows the right buttons per role", async () => {
    const showId = freshShowId();
    await createShow(boss, showId);
    const pages = async (role: string) => {
      const { cookie } = await crew(role);
      const page = await (await gw("/", { headers: { cookie } })).text();
      return [...page.matchAll(/href="\/(td|frame|a1)\?show=([^&"]+)&amp;session=1"/g)].filter((m) => m[2] === showId).map((m) => m[1]);
    };
    expect(await pages("td")).toEqual(["td", "frame"]);
    expect(await pages("gfx")).toEqual(["td"]);
    expect(await pages("a1")).toEqual(["a1"]);
    expect(await pages("a2")).toEqual(["a1"]);
    expect(await pages("producer")).toEqual(["td", "a1"]);
    expect(await pages("eic")).toEqual(["td", "frame", "a1"]);
  });
});

describe("suspend, remove, role change", () => {
  it("suspending kills the account's sessions and live sockets at once", async () => {
    const showId = freshShowId();
    await createShow(boss, showId);
    const td = await crew("td");
    const s1 = await connected(showId, td.cookie);
    await s1.next((m) => m.type === "hello");
    const res = await adminCall(boss, "POST", `people/${td.id}`, { status: "suspended" });
    expect(res.status).toBe(200);
    expect(((await res.json()) as { closedSockets: number }).closedSockets).toBe(1);
    expect((await s1.closed).code).toBe(4403);
    expect(await (await gw("/", { headers: { cookie: td.cookie } })).text()).toContain("Sign in with Google");
    expect((await (await sessionSocket(showId, td.cookie)).sock!.closed).code).toBe(4401);
    // Restore lets them sign in again (the old session stays dead).
    expect((await adminCall(boss, "POST", `people/${td.id}`, { status: "active" })).status).toBe(200);
    expect(await (await gw("/", { headers: { cookie: td.cookie } })).text()).toContain("Sign in with Google");
  });

  it("removing kills sessions and sockets; a role change makes sockets reconnect with the new role", async () => {
    const showId = freshShowId();
    await createShow(boss, showId);
    const p = await crew("td");
    const s1 = await connected(showId, p.cookie);
    await s1.next((m) => m.type === "hello");
    expect((await adminCall(boss, "POST", `people/${p.id}`, { role: "gfx" })).status).toBe(200);
    expect((await s1.closed).code).toBe(4005);
    const s2 = await connected(showId, p.cookie);
    expect(await s2.next((m) => m.type === "hello")).toMatchObject({ client: { id: p.id, role: "gfx" } });

    expect((await adminCall(boss, "POST", `people/${p.id}/remove`)).status).toBe(200);
    expect((await s2.closed).code).toBe(4403);
    expect(await (await gw("/", { headers: { cookie: p.cookie } })).text()).toContain("Sign in with Google");
  });

  it("an admin cannot suspend, demote or remove themselves", async () => {
    const people = ((await (await adminCall(boss, "GET", "people")).json()) as { me: string }).me;
    expect((await adminCall(boss, "POST", `people/${people}`, { status: "suspended" })).status).toBe(409);
    expect((await adminCall(boss, "POST", `people/${people}`, { admin: false })).status).toBe(409);
    expect((await adminCall(boss, "POST", `people/${people}/remove`)).status).toBe(409);
  });

  it("an EIC is always an admin: added as EIC, promoted to EIC, and cannot lose admin while EIC", async () => {
    const added = await crew("eic");
    expect((await gw("/admin", { headers: { cookie: added.cookie } })).status).toBe(200);
    const res = await adminCall(boss, "POST", `people/${added.id}`, { admin: false });
    expect(res.status).toBe(409);
    expect(await res.json()).toMatchObject({ error: "eic-is-admin" });

    const p = await crew("td");
    expect((await gw("/admin", { headers: { cookie: p.cookie } })).status).toBe(403);
    expect((await adminCall(boss, "POST", `people/${p.id}`, { role: "eic" })).status).toBe(200);
    expect((await gw("/admin", { headers: { cookie: p.cookie } })).status).toBe(200);
    // Leaving EIC keeps admin until someone removes it.
    expect((await adminCall(boss, "POST", `people/${p.id}`, { role: "td" })).status).toBe(200);
    expect((await adminCall(boss, "POST", `people/${p.id}`, { admin: false })).status).toBe(200);
    expect((await gw("/admin", { headers: { cookie: p.cookie } })).status).toBe(403);
  });

  it("promotes and demotes admins", async () => {
    const p = await crew("producer");
    expect((await gw("/admin", { headers: { cookie: p.cookie } })).status).toBe(403);
    expect((await adminCall(boss, "POST", `people/${p.id}`, { admin: true })).status).toBe(200);
    expect((await gw("/admin", { headers: { cookie: p.cookie } })).status).toBe(200);
    expect((await adminCall(boss, "POST", `people/${p.id}`, { admin: false })).status).toBe(200);
    expect((await gw("/admin", { headers: { cookie: p.cookie } })).status).toBe(403);
  });
});

describe("invites (fallback for one-off guests)", () => {
  it("admin mints, guest connects with the link, admin revokes", async () => {
    const showId = freshShowId();
    const secret = await createShow(boss, showId);
    const cvp = await connectCvp(showId, secret);
    const res = await adminCall(boss, "POST", "invites", { showId, role: "a2", name: "Guest A2", ttlHours: 12 });
    expect(res.status).toBe(201);
    const { invite, url } = (await res.json()) as { invite: { id: string; expiresAt: number }; url: string };
    const u = new URL(url);
    expect(u.origin + u.pathname).toBe(`${ORIGIN}/a1`);
    expect(u.searchParams.get("show")).toBe(showId);
    const token = u.searchParams.get("invite") as string;
    expect(invite.expiresAt - Date.now()).toBeLessThanOrEqual(12 * 3600_000);

    const guest = await connectClient(showId, token);
    expect(guest.frames[0]).toMatchObject({ client: { id: invite.id, role: "a2", name: "Guest A2" } });
    guest.send({ type: "invoke", requestId: "m", action: "audio.mastering.set", args: [{}] });
    expect(await guest.next((m) => m.type === "result")).toMatchObject({ error: "forbidden" });

    const listed = ((await (await adminCall(boss, "GET", "invites")).json()) as { invites: { id: string; connected: number }[] }).invites;
    expect(listed.find((i) => i.id === invite.id)).toMatchObject({ connected: 1 });
    expect(JSON.stringify(listed)).not.toContain(token);

    expect((await adminCall(boss, "POST", `invites/${invite.id}/revoke`)).status).toBe(200);
    expect((await guest.closed).code).toBe(4003);
    expect((await openSocket(`/show/${showId}/client?invite=${token}`)).res.status).toBe(401);
    expect((await adminCall(boss, "POST", "invites", { showId: "no-such-show", role: "td", name: "x" })).status).toBe(400);
    expect((await adminCall(boss, "POST", "invites", { showId, role: "td", name: "x", ttlHours: 24 * 365 })).status).toBe(400);
    cvp.close();
  });
});

describe("audit log", () => {
  it("records sign-ins, admin changes, lease and switcher invokes (no payloads), newest first and paginated", async () => {
    const showId = freshShowId();
    const secret = await createShow(boss, showId);
    const cvp = await connectCvp(showId, secret);
    const td = await crew("td");
    const sock = await connected(showId, td.cookie);
    await sock.next((m) => m.type === "hello");
    sock.send({ type: "invoke", requestId: "l", action: "control.lease.takeover", args: [{}] });
    sock.send({ type: "invoke", requestId: "c", action: "transport.cut", args: [{ secretPayload: "do-not-log-me" }] });
    sock.send({ type: "invoke", requestId: "c2", action: "transport.cut", args: [{}] }); // coalesced
    await cvp.next((m) => m.type === "invoke" && m.requestId !== undefined && String(m.requestId).endsWith(".c2"));
    await settle(200);

    const rows = await auditRows(boss);
    const mine = rows.filter((r) => r.showId === showId);
    expect(mine.find((r) => r.kind === "lease")).toMatchObject({ target: "control.lease.takeover", actorId: td.id, role: "td" });
    expect(mine.filter((r) => r.kind === "invoke" && r.target === "transport.cut")).toHaveLength(1);
    expect(mine.find((r) => r.kind === "show.create")).toMatchObject({ actor: "boss@example.com" });
    expect(rows.some((r) => r.kind === "account.add" && r.target === td.email)).toBe(true);
    expect(rows.some((r) => r.kind === "sign-in" && r.outcome === "ok" && r.actor === td.email)).toBe(true);
    expect(JSON.stringify(rows)).not.toContain("do-not-log-me");
    // Newest first.
    const ids = rows.map((r) => r.id as number);
    expect([...ids].sort((a, b) => b - a)).toEqual(ids);

    // Pagination.
    const page1 = (await (await adminCall(boss, "GET", "audit?limit=3")).json()) as { entries: { id: number }[]; nextBefore: number };
    expect(page1.entries).toHaveLength(3);
    const page2 = (await (await adminCall(boss, "GET", `audit?limit=3&before=${page1.nextBefore}`)).json()) as { entries: { id: number }[] };
    expect(page2.entries[0].id).toBeLessThan(page1.entries[2].id);

    // Session ids are stored only as keyed hashes.
    const cookieValue = td.cookie.split("=")[1];
    const dump = await runInDurableObject(env.DIRECTORY.getByName(DIRECTORY_NAME), (_i, state) =>
      JSON.stringify(state.storage.sql.exec("SELECT * FROM sessions").toArray()),
    );
    expect(dump).not.toContain(cookieValue);
  });

  it("admin POSTs are rate limited per account", async () => {
    const admin = await crew("producer", { admin: true });
    const me = { cookie: admin.cookie, csrf: await csrfOf(admin.cookie) };
    // ADMIN_LIMITER is 60 per 60 s, and the limiter runs before body validation, so each invalid
    // POST (400) counts. Its window is fixed and aligned to the wall clock (miniflare and Cloudflare
    // both bucket by floor(now / period)), so a burst that crosses a minute boundary starts a
    // fresh window part-way (#1664). The burst takes seconds, so it crosses at most one boundary:
    // two windows admit at most 120, and request 121 is refused whatever the timing. Within one
    // window the refusal is exactly request 61.
    const windowOf = () => Math.floor(Date.now() / 60_000);
    const firstWindow = windowOf();
    const statuses: number[] = [];
    while (statuses.length < 121 && !statuses.includes(429)) {
      statuses.push((await adminCall(me, "POST", "people", { email: "bad" })).status);
    }
    const sameWindow = windowOf() === firstWindow;
    const refusedAt = statuses.indexOf(429);
    expect(refusedAt).toBeGreaterThanOrEqual(60);
    expect(statuses.slice(0, refusedAt).every((s) => s === 400)).toBe(true);
    if (sameWindow) expect(refusedAt).toBe(60);
  });
});
