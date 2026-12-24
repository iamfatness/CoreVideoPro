// Sign-in with Google and Microsoft (R4, R5), sessions (R6-R8) and the founding organisation.
// Ported from the remote gateway's auth tests and run for both providers.
import { env } from "cloudflare:test";
import { exports } from "cloudflare:workers";
import { beforeAll, beforeEach, describe, expect, it } from "vitest";
import worker from "../src/index";
import { providerConfigured, type ProviderId } from "../src/auth/providers";
import { safeNext } from "../src/auth/routes";
import { SESSION_ABSOLUTE_MS, SESSION_IDLE_MS, siteOrigin } from "../src/auth/session";
import { hmacHex, newId } from "../src/lib/crypto";
import { mg, ORIGIN } from "./helpers";
import { BOOTSTRAP_EMAIL, CLIENT_IDS, freshIp, freshWho, guid, me, mustSignIn, sharedIdp, signIn, type FakeIdp } from "./fakeIdp";

let idp: FakeIdp;

beforeAll(async () => {
  idp = await sharedIdp();
});

// D1 state is shared by the tests in a file; each test here starts from empty tables.
beforeEach(async () => {
  await env.DB.batch(
    ["sessions", "login_states", "platform_roles", "invites", "join_requests", "memberships", "sign_ins", "audit", "orgs", "people"].map((t) => env.DB.prepare(`DELETE FROM ${t}`)),
  );
});

const AUTH_URLS: Record<ProviderId, string> = {
  google: "https://accounts.google.com/o/oauth2/v2/auth",
  microsoft: "https://login.microsoftonline.com/common/oauth2/v2.0/authorize",
};

type AuditRow = { at: number; org_id: string | null; actor_kind: string; actor_id: string | null; actor_label: string | null; action: string; target: string | null; outcome: string; detail: string | null };

async function auditRows(action?: string): Promise<AuditRow[]> {
  const q = action ? "SELECT * FROM audit WHERE action = ? ORDER BY id DESC" : "SELECT * FROM audit ORDER BY id DESC";
  const stmt = action ? env.DB.prepare(q).bind(action) : env.DB.prepare(q);
  return (await stmt.all<AuditRow>()).results;
}

async function countSessions(person_id: string): Promise<number> {
  return (await env.DB.prepare("SELECT COUNT(*) AS n FROM sessions WHERE person_id = ?").bind(person_id).first<number>("n")) ?? 0;
}

async function currentOrgOf(cookie: string): Promise<string | null> {
  return (await me(cookie)).current_org;
}

/** An org with `person_id` as an active member (orgs are created through routes from Task 4 on). */
async function orgWith(person_id: string, name: string, role = "member", status = "active"): Promise<string> {
  const org_id = newId("o");
  const now = Date.now();
  await env.DB.batch([
    env.DB.prepare("INSERT INTO orgs (id, name, status, founding, created_at) VALUES (?, ?, 'active', 0, ?)").bind(org_id, name, now),
    env.DB.prepare("INSERT INTO memberships (org_id, person_id, org_role, products, status, created_at) VALUES (?, ?, ?, '[\"pro\"]', ?, ?)").bind(
      org_id,
      person_id,
      role,
      status,
      now,
    ),
  ]);
  return org_id;
}

function post(path: string, cookie: string, csrf: string | null, body: unknown, headers: Record<string, string> = {}): Promise<Response> {
  const h: Record<string, string> = { cookie, origin: ORIGIN, "content-type": "application/json", ...headers };
  if (csrf !== null) h["x-csrf-token"] = csrf;
  return mg(path, { method: "POST", headers: h, body: JSON.stringify(body) });
}

describe.each(["google", "microsoft"] as const)("%s sign-in", (p) => {
  it("login redirects to the provider with PKCE S256, state, nonce and the registered redirect", async () => {
    const res = await mg(`/auth/${p}/login?next=/org`, { headers: { "cf-connecting-ip": freshIp() } });
    expect(res.status).toBe(302);
    const loc = new URL(res.headers.get("location") as string);
    expect(loc.origin + loc.pathname).toBe(AUTH_URLS[p]);
    const q = loc.searchParams;
    expect(q.get("client_id")).toBe(CLIENT_IDS[p]);
    expect(q.get("redirect_uri")).toBe(`${ORIGIN}/auth/${p}/callback`);
    expect(q.get("response_type")).toBe("code");
    expect(q.get("scope")).toBe("openid email profile");
    expect(q.get("prompt")).toBe("select_account");
    expect(q.get("code_challenge_method")).toBe("S256");
    expect(q.get("code_challenge")).toMatch(/^[A-Za-z0-9_-]{43}$/);
    expect(q.get("state")?.length).toBeGreaterThanOrEqual(43);
    expect(q.get("nonce")?.length).toBeGreaterThanOrEqual(43);
    expect(q.get("state")).not.toBe(q.get("nonce"));
    const cookie = res.headers.get("set-cookie") ?? "";
    expect(cookie).toMatch(/^__Host-cvm_login=/);
    for (const flag of ["HttpOnly", "Secure", "SameSite=Lax", "Path=/", "Max-Age=600"]) expect(cookie).toContain(flag);
    expect(cookie).not.toMatch(/Domain=/i);
    // The state is stored only as a keyed hash.
    const state = q.get("state") as string;
    const rows = (await env.DB.prepare("SELECT state_hash, provider, return_to FROM login_states").all<{ state_hash: string; provider: string; return_to: string }>()).results;
    expect(rows.some((r) => r.provider === p && r.return_to === "/org")).toBe(true);
    expect(rows.some((r) => r.state_hash.includes(state))).toBe(false);

    // A Host header cannot change the redirect: only registered origins are followed.
    const at = async (origin: string) => {
      const r = await exports.default.fetch(new Request(`${origin}/auth/${p}/login`, { redirect: "manual", headers: { "cf-connecting-ip": freshIp() } }));
      return new URL(r.headers.get("location") as string).searchParams.get("redirect_uri");
    };
    expect(await at("https://evil.example")).toBe(`${ORIGIN}/auth/${p}/callback`);
    expect(await at("http://127.0.0.1:8788")).toBe(`${ORIGIN}/auth/${p}/callback`);
    // localhost is a dev origin: followed only when ALLOW_DEV_ORIGINS is "1" (it is in tests).
    expect(await at("http://localhost:8788")).toBe(`http://localhost:8788/auth/${p}/callback`);
    expect(await at("https://manage.corevideo.io")).toBe(`https://manage.corevideo.io/auth/${p}/callback`);
  });

  it("callback creates a new person and lands on /welcome", async () => {
    const who = freshWho(p, "new");
    const r = await signIn(idp, p, who, { next: "/org" });
    expect(r.res.status).toBe(303);
    // No organisation yet: /welcome, whatever next said.
    expect(r.res.headers.get("location")).toBe("/welcome");
    const set = r.setCookies.find((c) => c.startsWith("__Host-cvm_session=")) as string;
    expect(set).toBeDefined();
    for (const flag of ["HttpOnly", "Secure", "SameSite=Lax", "Path=/", `Max-Age=${SESSION_ABSOLUTE_MS / 1000}`]) expect(set).toContain(flag);
    expect(set).not.toMatch(/Domain=/i);
    expect(r.setCookies.some((c) => c.startsWith("__Host-cvm_login=;") && c.includes("Max-Age=0"))).toBe(true);

    const m = await me(r.cookie as string);
    expect(m.person).toMatchObject({ email: who.email, name: who.name });
    expect(m.person.id).toMatch(/^p_[A-Za-z0-9_-]{16}$/);
    expect(m.orgs).toEqual([]);
    expect(m.current_org).toBeNull();
    expect(m.platform_roles).toEqual([]);

    // The session id is stored only as a keyed hash.
    const sessionId = (r.cookie as string).split("=")[1];
    const hashes = (await env.DB.prepare("SELECT id_hash FROM sessions").all<{ id_hash: string }>()).results;
    expect(hashes.some((h) => h.id_hash.includes(sessionId))).toBe(false);

    expect((await auditRows("person.create"))[0]).toMatchObject({ actor_kind: "person", actor_id: m.person.id, outcome: "ok", target: m.person.id, detail: p });
    expect((await auditRows("sign-in"))[0]).toMatchObject({ actor_id: m.person.id, outcome: "ok", detail: p });
    // Audit rows never hold the state, code, session id or the provider subject.
    const text = JSON.stringify(await auditRows());
    for (const secret of [sessionId, r.state as string, who.sub ?? who.oid ?? "never"]) expect(text).not.toContain(secret);
  });

  it("second sign-in with the same subject is the same person; same email different subject is a different person", async () => {
    const who = freshWho(p, "same");
    const first = await me(await mustSignIn(idp, p, who));
    // The provider changed the email: still the same person (matched on subject).
    const again = await me(await mustSignIn(idp, p, { ...who, email: `renamed-${who.email}` }));
    expect(again.person.id).toBe(first.person.id);
    const other = p === "google" ? { ...who, sub: `${who.sub}-other` } : { ...who, oid: guid() };
    const third = await me(await mustSignIn(idp, p, other));
    expect(third.person.id).not.toBe(first.person.id);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM sign_ins WHERE person_id = ?").bind(first.person.id).first<number>("n")).toBe(1);
  });

  const rejects: [string, (now: number) => Record<string, unknown> | undefined, boolean, string][] = [
    ["bad signature", () => undefined, true, "bad-signature"],
    ["wrong aud", () => ({ aud: "someone-else", azp: "someone-else" }), false, "bad-aud"],
    ["wrong iss", () => ({ iss: "https://evil.example" }), false, "bad-iss"],
    ["expired", (now) => ({ exp: now - 3600, iat: now - 7200 }), false, "expired"],
    ["iat in the future", (now) => ({ iat: now + 600 }), false, "iat-in-future"],
    ["nonce mismatch", () => ({ nonce: "not-the-nonce-we-sent" }), false, "bad-nonce"],
  ];
  for (const [label, claims, badSig, reason] of rejects) {
    it(`rejects an ID token with ${label} and creates no session`, async () => {
      const now = Math.floor(Date.now() / 1000);
      const r = await signIn(idp, p, freshWho(p, "rej"), { claims: claims(now), signWith: badSig ? idp.otherKeys.privateKey : undefined });
      expect(r.res.status).toBe(400);
      expect(r.cookie).toBeNull();
      expect(await r.res.text()).toContain("Sign-in didn");
      expect((await auditRows("sign-in"))[0]).toMatchObject({ outcome: "failed", detail: reason, target: p });
      expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM sessions").first<number>("n")).toBe(0);
    });
  }

  it("a token signed with the other provider's key is refused", async () => {
    const other: ProviderId = p === "google" ? "microsoft" : "google";
    const r = await signIn(idp, p, freshWho(p, "x"), { signWith: idp.keys[other].privateKey });
    expect(r.res.status).toBe(400);
    expect(r.cookie).toBeNull();
  });

  it("state cookie mismatch, replayed state and expired state all fail without a session", async () => {
    // No login cookie at all (login CSRF).
    const noCookie = await signIn(idp, p, freshWho(p, "s1"), { loginCookie: null });
    expect(noCookie.res.status).toBe(400);
    expect(noCookie.cookie).toBeNull();
    // Another browser's state in the cookie.
    const mismatch = await signIn(idp, p, freshWho(p, "s2"), { loginCookie: "__Host-cvm_login=AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA" });
    expect(mismatch.res.status).toBe(400);
    expect(mismatch.cookie).toBeNull();
    expect((await auditRows("sign-in"))[0]).toMatchObject({ outcome: "failed", detail: "state-mismatch" });

    // A full sign-in, then its callback replayed.
    const ok = await signIn(idp, p, freshWho(p, "s3"));
    expect(ok.res.status).toBe(303);
    const st = ok.state as string;
    const replay = await mg(`/auth/${p}/callback?code=whatever&state=${st}`, { headers: { cookie: `__Host-cvm_login=${st}`, "cf-connecting-ip": freshIp() } });
    expect(replay.status).toBe(400);
    expect(replay.headers.getSetCookie().some((c) => c.startsWith("__Host-cvm_session=") && !c.includes("Max-Age=0"))).toBe(false);
    expect((await auditRows("sign-in"))[0]).toMatchObject({ outcome: "failed", detail: "state-unknown" });

    // Expired state: the row is older than LOGIN_TTL_MS.
    const login = await mg(`/auth/${p}/login`, { headers: { "cf-connecting-ip": freshIp() } });
    const state = new URL(login.headers.get("location") as string).searchParams.get("state") as string;
    const hash = await hmacHex(env.SESSION_KEY, `login:${state}`);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM login_states WHERE state_hash = ?").bind(hash).first<number>("n")).toBe(1);
    await env.DB.prepare("UPDATE login_states SET expires_at = ?").bind(Date.now() - 1).run();
    const expired = await mg(`/auth/${p}/callback?code=c&state=${state}`, { headers: { cookie: `__Host-cvm_login=${state}`, "cf-connecting-ip": freshIp() } });
    expect(expired.status).toBe(400);
    expect((await auditRows("sign-in"))[0]).toMatchObject({ outcome: "failed", detail: "state-expired" });
    // Single use: the expired row is gone too.
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM login_states WHERE state_hash = ?").bind(hash).first<number>("n")).toBe(0);
    expect(idp.tokenCalls).toBeGreaterThan(0);
  });

  it("a state started for one provider is refused at the other's callback", async () => {
    const other: ProviderId = p === "google" ? "microsoft" : "google";
    const login = await mg(`/auth/${p}/login`, { headers: { "cf-connecting-ip": freshIp() } });
    const state = new URL(login.headers.get("location") as string).searchParams.get("state") as string;
    const res = await mg(`/auth/${other}/callback?code=c&state=${state}`, { headers: { cookie: `__Host-cvm_login=${state}`, "cf-connecting-ip": freshIp() } });
    expect(res.status).toBe(400);
    expect((await auditRows("sign-in"))[0]).toMatchObject({ outcome: "failed", detail: "provider-mismatch" });
  });

  it("the provider's error redirect ends in a retry page, not a session", async () => {
    const res = await mg(`/auth/${p}/callback?error=access_denied&state=abc`, { headers: { "cf-connecting-ip": freshIp() } });
    expect(res.status).toBe(400);
    expect(await res.text()).toContain(`/auth/${p}/login`);
    expect(res.headers.getSetCookie().some((c) => c.startsWith("__Host-cvm_session=") && !c.includes("Max-Age=0"))).toBe(false);
  });

  it("logout needs same Origin and csrf, deletes the session", async () => {
    const cookie = await mustSignIn(idp, p, freshWho(p, "lo"));
    const bystander = await mustSignIn(idp, p, freshWho(p, "by"));
    const { csrf, person } = await me(cookie);
    const form = (token: string) => new URLSearchParams({ csrf: token }).toString();
    const logout = (headers: Record<string, string>, body: string) =>
      mg("/auth/logout", { method: "POST", headers: { cookie, "content-type": "application/x-www-form-urlencoded", "cf-connecting-ip": freshIp(), ...headers }, body });

    expect((await mg("/auth/logout", { headers: { cookie } })).status).toBe(404); // GET is not a route
    expect((await logout({ origin: "https://evil.example" }, form(csrf))).status).toBe(403);
    expect((await logout({}, form(csrf))).status).toBe(403); // no Origin
    expect((await logout({ origin: ORIGIN }, form("wrong"))).status).toBe(403);
    expect((await logout({ origin: ORIGIN }, "")).status).toBe(403);
    expect((await mg("/api/me", { headers: { cookie } })).status).toBe(200);

    const out = await logout({ origin: ORIGIN }, form(csrf));
    expect(out.status).toBe(303);
    expect(out.headers.get("location")).toBe("/");
    expect(out.headers.get("set-cookie")).toMatch(/^__Host-cvm_session=; .*Max-Age=0/);
    expect((await mg("/api/me", { headers: { cookie } })).status).toBe(401);
    expect(await countSessions(person.id)).toBe(0);
    // Only the caller's session ended.
    expect((await mg("/api/me", { headers: { cookie: bystander } })).status).toBe(200);
    expect((await auditRows("sign-out"))[0]).toMatchObject({ actor_id: person.id, outcome: "ok" });
  });
});

/** `next` values that must never become an off-site Location. */
const OFF_SITE_NEXT = [
  "/..//evil.example",
  "/.//evil.example",
  "/%2e%2e//evil.example",
  "/a/..//evil.example/x",
  "/..\\evil.example",
  "/\\evil.example",
  "https://evil.example/x",
  "//evil.example",
];

describe("providers", () => {
  it("the localhost origin is followed only when ALLOW_DEV_ORIGINS is on", () => {
    const req = new Request("http://localhost:8788/auth/google/login");
    const prod = { ...env, PUBLIC_ORIGIN: "https://manage.corevideo.io", ALLOW_DEV_ORIGINS: "0" } as Env;
    expect(siteOrigin(req, prod)).toBe("https://manage.corevideo.io");
    expect(siteOrigin(req, { ...prod, ALLOW_DEV_ORIGINS: undefined } as unknown as Env)).toBe("https://manage.corevideo.io");
    expect(siteOrigin(req, { ...prod, ALLOW_DEV_ORIGINS: "1" } as Env)).toBe("http://localhost:8788");
    expect(siteOrigin(new Request("https://manage.corevideo.io/x"), prod)).toBe("https://manage.corevideo.io");
  });

  it("an unknown provider is 404", async () => {
    for (const path of ["/auth/github/login", "/auth/github/callback?code=a&state=b"]) {
      const res = await mg(path, { headers: { "cf-connecting-ip": freshIp() } });
      expect(res.status, path).toBe(404);
      expect(await res.json()).toEqual({ error: "not-found" });
    }
  });

  it("a provider without a client id, secret or session key is not configured (503)", () => {
    const base = { GOOGLE_CLIENT_ID: "id", GOOGLE_CLIENT_SECRET: "s", MICROSOFT_CLIENT_ID: "id", MICROSOFT_CLIENT_SECRET: "s", SESSION_KEY: "k".repeat(32) } as unknown as Env;
    expect(providerConfigured(base, "google")).toBe(true);
    expect(providerConfigured(base, "microsoft")).toBe(true);
    expect(providerConfigured({ ...base, GOOGLE_CLIENT_ID: "REPLACE_WITH_GOOGLE_CLIENT_ID" }, "google")).toBe(false);
    expect(providerConfigured({ ...base, MICROSOFT_CLIENT_SECRET: "" }, "microsoft")).toBe(false);
    expect(providerConfigured({ ...base, SESSION_KEY: "short" }, "google")).toBe(false);
  });

  it("login is not limited at 20 per IP any more (owner ruling 2026-12-24: 300 a minute per IP)", async () => {
    // The 300 boundary and the per-person limits: test/sso.test.ts (venue_nat_25_people_sign_in_from_one_ip).
    const ip = freshIp();
    const statuses: number[] = [];
    for (let i = 0; i < 25; i++) statuses.push((await mg("/auth/google/login", { headers: { "cf-connecting-ip": ip } })).status);
    expect(statuses).toEqual(Array(25).fill(302));
  });
});

describe("microsoft", () => {
  it("microsoft issuer must match the token tid", async () => {
    const who = freshWho("microsoft", "iss");
    const r = await signIn(idp, "microsoft", who, { claims: { iss: `https://login.microsoftonline.com/${guid()}/v2.0` } });
    expect(r.res.status).toBe(400);
    expect(r.cookie).toBeNull();
    expect((await auditRows("sign-in"))[0]).toMatchObject({ outcome: "failed", detail: "bad-iss", target: "microsoft" });
    // A tid that is not a GUID is refused even when the issuer is built from it.
    const bad = await signIn(idp, "microsoft", { ...who, tid: "common" });
    expect(bad.res.status).toBe(400);
    expect((await auditRows("sign-in"))[0]).toMatchObject({ outcome: "failed", detail: "bad-iss" });
  });

  it("microsoft subject is tid:oid", async () => {
    const who = freshWho("microsoft", "sub");
    const m = await me(await mustSignIn(idp, "microsoft", who));
    const row = await env.DB.prepare("SELECT provider, subject, email, email_verified FROM sign_ins WHERE person_id = ?").bind(m.person.id).first();
    expect(row).toEqual({ provider: "microsoft", subject: `${who.tid}:${who.oid}`, email: who.email, email_verified: 0 });
    // Same oid in another tenant is another person.
    const elsewhere = await me(await mustSignIn(idp, "microsoft", { ...who, tid: guid() }));
    expect(elsewhere.person.id).not.toBe(m.person.id);
  });

  it("microsoft email falls back to preferred_username and is never verified", async () => {
    const who = { ...freshWho("microsoft", "upn"), email: undefined, username: "Upn.Person@Contoso.example" };
    const m = await me(await mustSignIn(idp, "microsoft", who));
    expect(m.person.email).toBe("upn.person@contoso.example");
    expect(await env.DB.prepare("SELECT email_verified FROM sign_ins WHERE person_id = ?").bind(m.person.id).first<number>("email_verified")).toBe(0);
  });
});

describe("founding organisation", () => {
  it("bootstrap: verified google BOOTSTRAP_OWNER_EMAIL creates the founding org once", async () => {
    const owner = { sub: `gsub-owner-${Date.now()}`, email: BOOTSTRAP_EMAIL, name: "Owner" };
    const r = await signIn(idp, "google", owner, { next: "/platform" });
    expect(r.res.status).toBe(303);
    expect(r.res.headers.get("location")).toBe("/platform");
    const m = await me(r.cookie as string);
    expect(m.platform_roles).toEqual(["licence_granter", "platform_admin"]);
    expect(m.orgs).toHaveLength(1);
    expect(m.orgs[0]).toMatchObject({ name: "CoreVideo", org_role: "owner" });
    expect(m.current_org).toBe(m.orgs[0].id);
    const org = await env.DB.prepare("SELECT name, status, founding FROM orgs WHERE id = ?").bind(m.current_org).first();
    expect(org).toEqual({ name: "CoreVideo", status: "active", founding: 1 });
    const ms = await env.DB.prepare("SELECT org_role, products, status FROM memberships WHERE org_id = ?").bind(m.current_org).all();
    expect(ms.results).toEqual([{ org_role: "owner", products: '["pro","edge","volt","connect"]', status: "active" }]);
    const boot = await auditRows("org.bootstrap");
    expect(boot).toHaveLength(1);
    expect(boot[0]).toMatchObject({ org_id: m.current_org, actor_id: m.person.id, outcome: "ok" });

    // Signing in again changes nothing.
    await mustSignIn(idp, "google", owner);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM orgs WHERE founding = 1").first<number>("n")).toBe(1);

    // A second Google account with the bootstrap email (different sub) is an ordinary new person.
    const second = await signIn(idp, "google", { ...owner, sub: `${owner.sub}-second` });
    expect(second.res.headers.get("location")).toBe("/welcome");
    const m2 = await me(second.cookie as string);
    expect(m2.person.id).not.toBe(m.person.id);
    expect(m2.platform_roles).toEqual([]);
    expect(m2.orgs).toEqual([]);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM orgs WHERE founding = 1").first<number>("n")).toBe(1);
    expect(await auditRows("org.bootstrap")).toHaveLength(1);
  });

  it("microsoft email never matches bootstrap", async () => {
    for (const who of [
      { ...freshWho("microsoft", "ms-owner"), email: BOOTSTRAP_EMAIL },
      { ...freshWho("microsoft", "ms-owner"), email: undefined, username: BOOTSTRAP_EMAIL },
    ]) {
      const r = await signIn(idp, "microsoft", who);
      expect(r.res.headers.get("location")).toBe("/welcome");
      const m = await me(r.cookie as string);
      expect(m.platform_roles).toEqual([]);
      expect(m.orgs).toEqual([]);
    }
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM orgs").first<number>("n")).toBe(0);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM platform_roles").first<number>("n")).toBe(0);
    // The real owner can still bootstrap afterwards.
    const owner = await me(await mustSignIn(idp, "google", { sub: `gsub-owner-late-${Date.now()}`, email: BOOTSTRAP_EMAIL }));
    expect(owner.platform_roles).toEqual(["licence_granter", "platform_admin"]);
  });

  it("google unverified email never matches bootstrap", async () => {
    for (const verified of [false, "false" as unknown as boolean]) {
      const r = await signIn(idp, "google", { sub: `gsub-unverified-${crypto.randomUUID()}`, email: BOOTSTRAP_EMAIL, verified });
      expect(r.res.status).toBe(303);
      const m = await me(r.cookie as string);
      expect(m.platform_roles).toEqual([]);
      expect(m.orgs).toEqual([]);
    }
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM orgs").first<number>("n")).toBe(0);
  });

  it("a verified Google account with another email is not the owner", async () => {
    const m = await me(await mustSignIn(idp, "google", { sub: `gsub-${crypto.randomUUID()}`, email: `x${BOOTSTRAP_EMAIL}` }));
    expect(m.platform_roles).toEqual([]);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM orgs").first<number>("n")).toBe(0);
  });
});

describe("people", () => {
  it("suspended person is refused with the denied page and no session", async () => {
    const who = freshWho("google", "susp");
    const cookie = await mustSignIn(idp, "google", who);
    const { person } = await me(cookie);
    await env.DB.prepare("UPDATE people SET status = 'suspended' WHERE id = ?").bind(person.id).run();
    // The live session stops working at once.
    expect((await mg("/api/me", { headers: { cookie } })).status).toBe(401);
    const r = await signIn(idp, "google", who);
    expect(r.res.status).toBe(403);
    expect(r.cookie).toBeNull();
    const page = await r.res.text();
    expect(page).toContain("can&#39;t sign in");
    expect(page).not.toContain(who.email as string);
    expect(r.setCookies.some((c) => c.startsWith("__Host-cvm_login=;"))).toBe(true);
    expect(await countSessions(person.id)).toBe(0);
    expect((await auditRows("sign-in"))[0]).toMatchObject({ actor_id: person.id, outcome: "denied", detail: "suspended" });
  });
});

describe("sessions", () => {
  it("/api/me requires a session and returns csrf, orgs and platform roles", async () => {
    expect((await mg("/api/me")).status).toBe(401);
    expect((await mg("/api/me", { headers: { cookie: "__Host-cvm_session=AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA" } })).status).toBe(401);
    expect((await mg("/api/me", { headers: { cookie: "__Host-cvm_session=../../etc" } })).status).toBe(401);

    const cookie = await mustSignIn(idp, "google", freshWho("google", "me"));
    const first = await me(cookie);
    const orgA = await orgWith(first.person.id, "Alpha", "admin");
    await orgWith(first.person.id, "Suspended membership", "member", "suspended");
    const stranger = (await me(await mustSignIn(idp, "google", freshWho("google", "other")))).person.id;
    const strangers = await orgWith(stranger, "Strangers");
    const m = await me(cookie);
    expect(m.csrf).toMatch(/^[A-Za-z0-9_-]{32,}$/);
    expect(m.orgs).toEqual([{ id: orgA, name: "Alpha", org_role: "admin" }]);
    expect(JSON.stringify(m)).not.toContain(strangers);
    expect(m).toMatchObject({ platform_roles: [], acting: false, join_requests: [], current_org: null });
    expect(Object.keys(m).sort()).toEqual(["acting", "csrf", "current_org", "join_requests", "orgs", "person", "platform_roles"]);
  });

  it("signing in lands on next and opens the most recently used organisation", async () => {
    const who = freshWho("google", "multi");
    const { person } = await me(await mustSignIn(idp, "google", who));
    const a = await orgWith(person.id, "A");
    const b = await orgWith(person.id, "B");
    const c1 = await signIn(idp, "google", who, { next: "/org?tab=people" });
    expect(c1.res.headers.get("location")).toBe("/org?tab=people");
    const m1 = await me(c1.cookie as string);
    expect([a, b]).toContain(m1.current_org);
    // Switch to the other one; the next sign-in opens it.
    const other = m1.current_org === a ? b : a;
    expect((await post("/api/session/org", c1.cookie as string, m1.csrf, { org_id: other })).status).toBe(200);
    const c2 = await signIn(idp, "google", who, { next: "//evil.example/x" });
    expect(c2.res.headers.get("location")).toBe("/");
    expect(await currentOrgOf(c2.cookie as string)).toBe(other);
    // Dot segments that normalise into a protocol-relative path never leave this origin.
    for (const next of OFF_SITE_NEXT) {
      const r = await signIn(idp, "google", who, { next });
      expect(r.res.headers.get("location"), next).toBe("/");
    }
  });

  it("safeNext keeps only a same-origin path, as the URL parser normalises it", () => {
    for (const next of OFF_SITE_NEXT) expect(safeNext(next, ORIGIN), next).toBe("/");
    expect(safeNext("/org?tab=people#x", ORIGIN)).toBe("/org?tab=people#x");
    expect(safeNext("/a/../org", ORIGIN)).toBe("/org"); // the parsed path, not the raw input
    expect(safeNext("/auth/google/login", ORIGIN)).toBe("/");
    expect(safeNext(null, ORIGIN)).toBe("/");
  });

  it("signing in again in the same browser ends the previous session", async () => {
    const who = freshWho("microsoft", "re");
    const first = await mustSignIn(idp, "microsoft", who);
    const { person } = await me(first);
    const second = await signIn(idp, "microsoft", who, { existingSession: first });
    expect(second.cookie).not.toBeNull();
    expect((await mg("/api/me", { headers: { cookie: first } })).status).toBe(401);
    expect(await countSessions(person.id)).toBe(1);
  });

  it("POST /api/session/org to an org the person is not in is 404 and leaves current_org unchanged", async () => {
    const cookie = await mustSignIn(idp, "google", freshWho("google", "sw"));
    const { person, csrf } = await me(cookie);
    const mine = await orgWith(person.id, "Mine");
    const suspended = await orgWith(person.id, "Suspended", "member", "suspended");
    const stranger = (await me(await mustSignIn(idp, "google", freshWho("google", "st")))).person.id;
    const theirs = await orgWith(stranger, "Theirs secret name");

    const ok = await post("/api/session/org", cookie, csrf, { org_id: mine });
    expect(ok.status).toBe(200);
    expect(await ok.json()).toEqual({ current_org: mine });
    for (const org_id of [theirs, suspended, "o_AAAAAAAAAAAAAAAA", "not-an-id", 42]) {
      const res = await post("/api/session/org", cookie, csrf, { org_id });
      expect(res.status, String(org_id)).toBe(404);
      const text = await res.text();
      expect(text).toBe('{"error":"not-found"}');
    }
    expect(await currentOrgOf(cookie)).toBe(mine);

    // Session-csrf: no csrf, wrong csrf, wrong Origin, no session.
    expect((await post("/api/session/org", cookie, null, { org_id: mine })).status).toBe(403);
    expect((await post("/api/session/org", cookie, "wrong", { org_id: mine })).status).toBe(403);
    expect((await post("/api/session/org", cookie, csrf, { org_id: mine }, { origin: "https://evil.example" })).status).toBe(403);
    expect((await post("/api/session/org", "__Host-cvm_session=AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA", csrf, { org_id: mine })).status).toBe(401);
    expect((await post("/api/session/org", cookie, csrf, "not an object")).status).toBe(400);
  });

  it("a membership suspended mid-session clears the current org on the next request", async () => {
    const cookie = await mustSignIn(idp, "google", freshWho("google", "mid"));
    const { person, csrf } = await me(cookie);
    const org = await orgWith(person.id, "Org");
    const keep = await orgWith(person.id, "Keep");
    expect((await post("/api/session/org", cookie, csrf, { org_id: org })).status).toBe(200);
    await env.DB.prepare("UPDATE memberships SET status = 'suspended' WHERE org_id = ? AND person_id = ?").bind(org, person.id).run();
    const m = await me(cookie);
    expect(m.current_org).toBeNull();
    expect(m.orgs.map((o) => o.id)).toEqual([keep]);
    expect(await env.DB.prepare("SELECT current_org FROM sessions WHERE person_id = ?").bind(person.id).first("current_org")).toBeNull();
  });

  it("sessions end after 12 h idle or 7 days absolute", async () => {
    const idle = await mustSignIn(idp, "google", freshWho("google", "idle"));
    const idleId = (await me(idle)).person.id;
    await env.DB.prepare("UPDATE sessions SET last_seen_at = ? WHERE person_id = ?").bind(Date.now() - SESSION_IDLE_MS - 1, idleId).run();
    expect((await mg("/api/me", { headers: { cookie: idle } })).status).toBe(401);
    expect(await countSessions(idleId)).toBe(0);

    const old = await mustSignIn(idp, "google", freshWho("google", "old"));
    const oldId = (await me(old)).person.id;
    await env.DB.prepare("UPDATE sessions SET expires_at = ? WHERE person_id = ?").bind(Date.now() - 1, oldId).run();
    expect((await mg("/api/me", { headers: { cookie: old } })).status).toBe(401);
    expect(await countSessions(oldId)).toBe(0);
  });

  it("a session cookie is only valid on this service's key (stored hash is keyed)", async () => {
    const cookie = await mustSignIn(idp, "google", freshWho("google", "k"));
    const row = await env.DB.prepare("SELECT id_hash FROM sessions").first<string>("id_hash");
    // The stored hash used as a cookie is not a session.
    expect((await mg("/api/me", { headers: { cookie: `__Host-cvm_session=${row}` } })).status).toBe(401);
    expect((await mg("/api/me", { headers: { cookie } })).status).toBe(200);
  });

  it("the cron sweeps expired sessions and login states", async () => {
    const cookie = await mustSignIn(idp, "google", freshWho("google", "sweep"));
    await mg("/auth/google/login", { headers: { "cf-connecting-ip": freshIp() } });
    await env.DB.batch([
      env.DB.prepare("UPDATE sessions SET last_seen_at = ?").bind(Date.now() - SESSION_IDLE_MS - 1),
      env.DB.prepare("UPDATE login_states SET expires_at = ?").bind(Date.now() - 1),
    ]);
    await worker.scheduled({ cron: "*/15 * * * *", scheduledTime: Date.now(), noRetry() {} } as ScheduledController, env);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM sessions").first<number>("n")).toBe(0);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM login_states").first<number>("n")).toBe(0);
    expect((await mg("/api/me", { headers: { cookie } })).status).toBe(401);
  });
});
