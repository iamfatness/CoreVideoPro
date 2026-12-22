// Last fixes before merge (PR #1474 verification round). Each block names its item.
import { env } from "cloudflare:workers";
import { runDurableObjectAlarm, runInDurableObject } from "cloudflare:test";
import { beforeAll, describe, expect, it } from "vitest";
import { sha256Hex } from "../src/crypto";
import { DIRECTORY_NAME } from "../src/directory";
import { OidcError, verifyGoogleIdToken } from "../src/oidc";
import {
  addPerson,
  adminCall,
  auditRows,
  bossSession,
  CLIENT_ID,
  createShow,
  FakeGoogle,
  freshPerson,
  mustSignIn,
  sessionSocket,
  signIn,
  type Admin,
} from "./google";
import { ADMIN, connectClient, connectCvp, freshShowId, gw, provision, settle } from "./helpers";

let google: FakeGoogle;
let boss: Admin;

beforeAll(async () => {
  google = await new FakeGoogle().init();
  google.install();
  boss = await bossSession(google);
});

const dirSql = <T = Record<string, unknown>>(query: string, ...b: unknown[]) =>
  runInDurableObject(env.DIRECTORY.getByName(DIRECTORY_NAME), (_i, state) => state.storage.sql.exec(query, ...b).toArray() as T[]);
const roomSql = <T = Record<string, unknown>>(showId: string, query: string, ...b: unknown[]) =>
  runInDurableObject(env.SHOW_ROOM.getByName(showId), (_i, state) => state.storage.sql.exec(query, ...b).toArray() as T[]);

describe("1. invite sockets close at expiry or revocation without sending anything", () => {
  it("an expired invite's silent socket is closed by the alarm (4003)", async () => {
    const showId = freshShowId();
    await createShow(boss, showId);
    const res = await adminCall(boss, "POST", "invites", { showId, role: "producer", name: "Short guest", ttlHours: 0.0001 }); // 0.36 s
    const token = new URL(((await res.json()) as { url: string }).url).searchParams.get("invite") as string;
    const guest = await connectClient(showId, token);
    // The alarm is armed for the invite's own expiry, so it fires on time with no prompting.
    const closed = await Promise.race([guest.closed, new Promise<null>((r) => setTimeout(() => r(null), 3000))]);
    expect(closed?.code).toBe(4003);
  });

  it("a socket whose invite was marked revoked in storage is closed by the alarm (4003)", async () => {
    const showId = freshShowId();
    await createShow(boss, showId);
    const res = await adminCall(boss, "POST", "invites", { showId, role: "td", name: "Guest" });
    const { invite, url } = (await res.json()) as { invite: { id: string }; url: string };
    const guest = await connectClient(showId, new URL(url).searchParams.get("invite") as string);
    await roomSql(showId, "UPDATE invites SET revoked_at = ? WHERE id = ?", Date.now(), invite.id);
    expect(await runDurableObjectAlarm(env.SHOW_ROOM.getByName(showId))).toBe(true);
    expect((await guest.closed).code).toBe(4003);
  });
});

describe("2. invites that exist only in ShowRoom storage (pre-Directory)", () => {
  async function plantLegacyInvite(showId: string) {
    const id = `legacy${crypto.randomUUID().slice(0, 8)}`;
    const token = `legacy-token-${crypto.randomUUID()}`;
    await roomSql(
      showId,
      "INSERT INTO invites (id, token_hash, role, name, created_at, expires_at, revoked_at) VALUES (?, ?, 'a1', 'Old Guest', ?, ?, NULL)",
      id,
      await sha256Hex(token),
      Date.now(),
      Date.now() + 86_400_000,
    );
    return { id, token };
  }

  it("are backfilled into the admin list and revocable from /admin", async () => {
    const showId = freshShowId();
    await createShow(boss, showId);
    const { id, token } = await plantLegacyInvite(showId);
    const guest = await connectClient(showId, token);
    const listed = ((await (await adminCall(boss, "GET", "invites")).json()) as { invites: { id: string; name: string; connected: number }[] }).invites;
    expect(listed.find((i) => i.id === id)).toMatchObject({ name: "Old Guest", connected: 1 });
    expect((await adminCall(boss, "POST", `invites/${id}/revoke`)).status).toBe(200);
    expect((await guest.closed).code).toBe(4003);
  });

  it("are revocable through the legacy show-secret API", async () => {
    const showId = freshShowId();
    const secret = await provision(showId);
    const { id, token } = await plantLegacyInvite(showId);
    const guest = await connectClient(showId, token);
    const del = await gw(`/show/${showId}/invites/${id}`, { method: "DELETE", headers: { Authorization: `Bearer ${secret}` } });
    expect(del.status, await del.clone().text()).toBe(200);
    expect((await guest.closed).code).toBe(4003);
  });
});

describe("3. a live socket follows role and show-list changes made anywhere", () => {
  it("the alarm closes (4005) a socket whose role or allow-list no longer matches", async () => {
    const showId = freshShowId();
    await createShow(boss, showId);
    const p = freshPerson("drift");
    const id = await addPerson(boss, p.email, "td");
    const cookie = await mustSignIn(google, p);
    const a = (await sessionSocket(showId, cookie)).sock!;
    await a.next((m) => m.type === "hello");
    // Changed behind the admin API's back (e.g. another path): the alarm must still catch it.
    await dirSql("UPDATE accounts SET role = 'a1' WHERE id = ?", id);
    expect(await runDurableObjectAlarm(env.SHOW_ROOM.getByName(showId))).toBe(true);
    expect((await a.closed).code).toBe(4005);

    const b = (await sessionSocket(showId, cookie)).sock!;
    expect(await b.next((m) => m.type === "hello")).toMatchObject({ client: { role: "a1" } });
    await dirSql("UPDATE accounts SET shows = ? WHERE id = ?", JSON.stringify(["another-show"]), id);
    expect(await runDurableObjectAlarm(env.SHOW_ROOM.getByName(showId))).toBe(true);
    expect((await b.closed).code).toBe(4005);
  });
});

describe("4. optional hosted-domain restriction (ALLOWED_GOOGLE_HD)", () => {
  const now = () => Math.floor(Date.now() / 1000);
  const token = (extra: Record<string, unknown>) =>
    google.sign({ iss: "https://accounts.google.com", aud: CLIENT_ID, sub: "s", email: "a@corp.example", email_verified: true, nonce: "n", iat: now(), exp: now() + 600, ...extra });
  it("requires a matching hd claim only when configured", async () => {
    await expect(verifyGoogleIdToken(await token({}), { clientId: CLIENT_ID, nonce: "n" })).resolves.toMatchObject({ sub: "s" });
    await expect(verifyGoogleIdToken(await token({ hd: "corp.example" }), { clientId: CLIENT_ID, nonce: "n", hd: "corp.example" })).resolves.toMatchObject({ sub: "s" });
    for (const extra of [{}, { hd: "other.example" }]) {
      const err = await verifyGoogleIdToken(await token(extra), { clientId: CLIENT_ID, nonce: "n", hd: "corp.example" }).catch((e: unknown) => e);
      expect(err).toBeInstanceOf(OidcError);
      expect((err as OidcError).reason).toBe("bad-hd");
    }
  });
});

describe("5. signing in again replaces the browser's previous session", () => {
  it("the old session row is deleted by the new sign-in", async () => {
    const p = freshPerson("again");
    await addPerson(boss, p.email, "td");
    const first = await mustSignIn(google, p);
    const second = await signIn(google, p, { existingSession: first });
    expect(second.res.status).toBe(303);
    const page = await (await gw("/", { headers: { cookie: first } })).text();
    expect(page).toContain("Sign in with Google");
    expect(await (await gw("/", { headers: { cookie: second.cookie as string } })).text()).toContain("Your shows");
  });
});

describe("6. retrying a pending create never rotates a live show", () => {
  it("returns 409 and leaves the connected CVP alone", async () => {
    const showId = freshShowId();
    await dirSql("INSERT INTO shows (id, name, created_at, created_by, ready) VALUES (?, ?, ?, 'x', 0)", showId, showId, Date.now());
    const secret = await env.SHOW_ROOM.getByName(showId).provisionSecret(false);
    const cvp = await connectCvp(showId, secret as string);
    expect((await adminCall(boss, "POST", "shows", { id: showId })).status).toBe(409);
    await settle();
    expect(cvp.closeCode).toBeNull();
    cvp.close();
  });
});

describe("7. ADMIN_TOKEN provision endpoint", () => {
  it("refuses to run with a token shorter than 32 characters", async () => {
    const showId = freshShowId();
    const status = await runInDurableObject(env.SHOW_ROOM.getByName(showId), async (instance) => {
      const room = instance as unknown as { env: { ADMIN_TOKEN: string }; fetch(r: Request): Promise<Response> };
      const saved = room.env.ADMIN_TOKEN;
      room.env.ADMIN_TOKEN = "short-token";
      try {
        const res = await room.fetch(
          new Request("https://gateway.test/x", { method: "POST", headers: { Authorization: "Bearer short-token", "x-cvp-route": "provision", "x-cvp-show-id": showId } }),
        );
        return res.status;
      } finally {
        room.env.ADMIN_TOKEN = saved;
      }
    });
    expect(status).toBe(503);
  });

  it("is rate limited per IP", async () => {
    const statuses: number[] = [];
    for (let i = 0; i < 25; i++) {
      statuses.push((await gw(`/show/${freshShowId()}/provision`, { method: "POST", headers: { Authorization: "Bearer wrong", "cf-connecting-ip": "192.0.2.77" } })).status);
    }
    expect(statuses.slice(0, 20).every((s) => s === 401)).toBe(true);
    expect(statuses).toContain(429);
  });

  it("writes audit rows for provision and rotate", async () => {
    const showId = freshShowId();
    await provision(showId);
    const rot = await gw(`/show/${showId}/provision`, {
      method: "POST",
      headers: { Authorization: `Bearer ${ADMIN}`, "content-type": "application/json", "cf-connecting-ip": "192.0.2.78" },
      body: JSON.stringify({ rotate: true }),
    });
    expect(rot.status).toBe(201);
    const rows = (await auditRows(boss)).filter((r) => r.showId === showId);
    expect(rows.map((r) => r.kind)).toEqual(["show.rotate-secret", "show.provision"]);
    expect(rows[0]).toMatchObject({ actor: "admin token" });
  });
});
