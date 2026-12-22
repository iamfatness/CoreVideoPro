import { exports } from "cloudflare:workers";
import { beforeAll, describe, expect, it } from "vitest";
import { gw, settle } from "./helpers";
import {
  addPerson,
  adminCall,
  auditRows,
  bossSession,
  CLIENT_ID,
  createShow,
  csrfOf,
  FakeGoogle,
  freshIp,
  freshPerson,
  mustSignIn,
  ORIGIN,
  sessionSocket,
  signIn,
  type Admin,
} from "./google";
import { freshShowId } from "./helpers";

let google: FakeGoogle;
let boss: Admin;

beforeAll(async () => {
  google = await new FakeGoogle().init();
  google.install();
  boss = await bossSession(google);
});

async function signedIn(cookie: string): Promise<boolean> {
  const page = await (await gw("/", { headers: { cookie } })).text();
  return page.includes("Your shows");
}

describe("security headers", () => {
  it("are on the landing page, static pages and JSON", async () => {
    for (const path of ["/", "/td", "/cvp.css", "/show/xx/health"]) {
      const res = await gw(path);
      const csp = res.headers.get("content-security-policy") ?? "";
      expect(csp, path).toContain("frame-ancestors 'none'");
      expect(csp, path).toContain("script-src 'self'");
      expect(csp, path).toContain("https://fonts.googleapis.com");
      expect(csp, path).not.toMatch(/script-src[^;]*unsafe-inline/);
      expect(res.headers.get("strict-transport-security"), path).toContain("max-age=");
      expect(res.headers.get("referrer-policy"), path).toBe("no-referrer");
      expect(res.headers.get("x-content-type-options"), path).toBe("nosniff");
      await res.body?.cancel();
    }
  });

  it("signed-out landing offers Sign in with Google and no inline script", async () => {
    const res = await gw("/");
    expect(res.status).toBe(200);
    const page = await res.text();
    expect(page).toContain('href="/auth/login"');
    expect(page).toContain("Sign in with Google");
    expect(page).not.toMatch(/<script(?![^>]*\bsrc=)/);
  });
});

describe("/auth/login", () => {
  it("redirects to Google with PKCE S256, state, nonce and the right scopes; sets a __Host- state cookie", async () => {
    const res = await gw("/auth/login?next=/admin", { headers: { "cf-connecting-ip": freshIp() } });
    expect(res.status).toBe(302);
    const loc = new URL(res.headers.get("location") as string);
    expect(loc.origin + loc.pathname).toBe("https://accounts.google.com/o/oauth2/v2/auth");
    const q = loc.searchParams;
    expect(q.get("client_id")).toBe(CLIENT_ID);
    expect(q.get("redirect_uri")).toBe(`${ORIGIN}/auth/callback`);
    expect(q.get("response_type")).toBe("code");
    expect(q.get("scope")).toBe("openid email profile");
    expect(q.get("code_challenge_method")).toBe("S256");
    expect(q.get("code_challenge")).toMatch(/^[A-Za-z0-9_-]{43}$/);
    expect(q.get("state")?.length).toBeGreaterThanOrEqual(43);
    expect(q.get("nonce")?.length).toBeGreaterThanOrEqual(43);
    expect(q.get("state")).not.toBe(q.get("nonce"));
    const cookie = res.headers.get("set-cookie") ?? "";
    expect(cookie).toMatch(/^__Host-cvp_login=/);
    expect(cookie).toContain("HttpOnly");
    expect(cookie).toContain("Secure");
    expect(cookie).toContain("SameSite=Lax");
    expect(cookie).toContain("Path=/");
    expect(cookie).not.toMatch(/Domain=/i);
  });

  it("is rate limited per IP", async () => {
    const ip = freshIp();
    const statuses: number[] = [];
    for (let i = 0; i < 25; i++) statuses.push((await gw("/auth/login", { headers: { "cf-connecting-ip": ip } })).status);
    expect(statuses.slice(0, 20).every((s) => s === 302)).toBe(true);
    expect(statuses).toContain(429);
    // Another IP is unaffected.
    expect((await gw("/auth/login", { headers: { "cf-connecting-ip": freshIp() } })).status).toBe(302);
  });
});

describe("/auth/callback", () => {
  it("valid sign-in sets a __Host- session cookie (HttpOnly, Secure, SameSite=Lax) and lands on next", async () => {
    const r = await signIn(google, { email: "boss@example.com", sub: "google-sub-boss" }, { next: "/admin" });
    expect(r.res.status).toBe(303);
    expect(r.res.headers.get("location")).toBe("/admin");
    const set = r.setCookies.find((c) => c.startsWith("__Host-cvp_session=")) as string;
    expect(set).toBeDefined();
    expect(set).toContain("HttpOnly");
    expect(set).toContain("Secure");
    expect(set).toContain("SameSite=Lax");
    expect(set).toContain("Path=/");
    expect(set).not.toMatch(/Domain=/i);
    expect(set).toMatch(/Max-Age=\d+/);
    // The login state cookie is cleared, and the session id appears nowhere but the cookie.
    expect(r.setCookies.some((c) => c.startsWith("__Host-cvp_login=;") && c.includes("Max-Age=0"))).toBe(true);
    const sessionId = (r.cookie as string).split("=")[1];
    expect(r.res.headers.get("location")).not.toContain(sessionId);
    expect(await signedIn(r.cookie as string)).toBe(true);
  });

  const rejects: [string, Record<string, unknown> | undefined, boolean, string][] = [
    ["bad signature", undefined, true, "bad-signature"],
    ["wrong aud", { aud: "someone-else.apps.googleusercontent.com", azp: "someone-else.apps.googleusercontent.com" }, false, "bad-aud"],
    ["wrong iss", { iss: "https://evil.example" }, false, "bad-iss"],
    ["expired", { exp: Math.floor(Date.now() / 1000) - 3600, iat: Math.floor(Date.now() / 1000) - 7200 }, false, "expired"],
    ["nonce mismatch", { nonce: "not-the-nonce-we-sent" }, false, "bad-nonce"],
    ["unverified email", { email_verified: false }, false, "email-unverified"],
  ];
  for (const [label, claims, badSig, reason] of rejects) {
    it(`rejects an ID token with ${label} and creates no session`, async () => {
      const r = await signIn(google, { email: "boss@example.com", sub: "google-sub-boss" }, { claims, signWith: badSig ? google.otherKeys.privateKey : undefined });
      expect(r.res.status).toBe(400);
      expect(r.cookie).toBeNull();
      expect(await r.res.text()).toContain("Sign-in didn");
      // Failed for this reason, not some other one (the audit keeps the reason, never the token).
      expect((await auditRows(boss))[0]).toMatchObject({ kind: "sign-in", outcome: "failed", detail: reason });
    });
  }

  it("refuses an email nobody authorized with the plain 'not authorized' page", async () => {
    const r = await signIn(google, { email: "stranger@example.com", sub: "google-sub-stranger" });
    expect(r.res.status).toBe(403);
    expect(r.cookie).toBeNull();
    const page = await r.res.text();
    expect(page).toContain("This Google account isn't authorized for CoreVideo Remote");
    expect(page).not.toContain("stranger@example.com"); // no account enumeration
  });

  it("refuses a suspended account", async () => {
    const p = freshPerson();
    const id = await addPerson(boss, p.email, "a1");
    await mustSignIn(google, p);
    expect((await adminCall(boss, "POST", `people/${id}`, { status: "suspended" })).status).toBe(200);
    const r = await signIn(google, p);
    expect(r.res.status).toBe(403);
    expect(r.cookie).toBeNull();
    expect(await r.res.text()).toContain("isn't authorized");
  });

  it("requires the state cookie and never accepts a state twice", async () => {
    const login = await gw("/auth/login", { headers: { "cf-connecting-ip": freshIp() } });
    const state = new URL(login.headers.get("location") as string).searchParams.get("state") as string;
    // No cookie (login CSRF).
    expect((await gw(`/auth/callback?code=x&state=${state}`, { headers: { "cf-connecting-ip": freshIp() } })).status).toBe(400);
    // A full sign-in, then replaying its callback.
    const r = await signIn(google, { email: "boss@example.com", sub: "google-sub-boss" });
    expect(r.res.status).toBe(303);
    const loc = new URL(r.login.headers.get("location") as string);
    const st = loc.searchParams.get("state") as string;
    const replay = await gw(`/auth/callback?code=whatever&state=${st}`, { headers: { cookie: `__Host-cvp_login=${st}`, "cf-connecting-ip": freshIp() } });
    expect(replay.status).toBe(400);
  });

  it("Google's error redirect ends in a retry page, not a session", async () => {
    const res = await gw("/auth/callback?error=access_denied&state=abc", { headers: { "cf-connecting-ip": freshIp() } });
    expect(res.status).toBe(400);
    expect(res.headers.getSetCookie().some((c) => c.startsWith("__Host-cvp_session=") && !c.includes("Max-Age=0"))).toBe(false);
  });
});

describe("Google sub binding", () => {
  it("binds the sub on first sign-in, matches on sub afterwards, refuses another Google account with that email", async () => {
    const p = freshPerson("bind");
    const id = await addPerson(boss, p.email, "td");
    let people = ((await (await adminCall(boss, "GET", "people")).json()) as { people: { id: string; bound: boolean; lastSignInAt: number | null }[] }).people;
    expect(people.find((x) => x.id === id)?.bound).toBe(false);

    await mustSignIn(google, p);
    people = ((await (await adminCall(boss, "GET", "people")).json()) as { people: { id: string; bound: boolean; lastSignInAt: number | null }[] }).people;
    expect(people.find((x) => x.id === id)).toMatchObject({ bound: true });
    expect(people.find((x) => x.id === id)?.lastSignInAt).toBeGreaterThan(0);

    // Same email, different Google account: denied.
    const other = await signIn(google, { email: p.email, sub: `${p.sub}-impostor` });
    expect(other.res.status).toBe(403);
    expect(other.cookie).toBeNull();

    // Same Google account whose email changed at Google: still this account (matched on sub).
    const renamed = await signIn(google, { email: `renamed-${p.email}`, sub: p.sub });
    expect(renamed.res.status).toBe(303);
    const page = await (await gw("/", { headers: { cookie: renamed.cookie as string } })).text();
    expect(page).toContain(p.email);

    const rows = await auditRows(boss);
    expect(rows.some((r) => r.kind === "sign-in" && r.outcome === "denied" && r.detail === "sub-mismatch")).toBe(true);
  });
});

describe("sessions", () => {
  it("logout needs POST, same Origin and the CSRF token; it ends the session and its live sockets", async () => {
    const p = freshPerson("lo");
    const showId = freshShowId();
    await createShow(boss, showId);
    await addPerson(boss, p.email, "td");
    const cookie = await mustSignIn(google, p);
    const csrf = await csrfOf(cookie);
    const { sock } = await sessionSocket(showId, cookie);
    expect(sock).toBeDefined();
    await sock!.next((m) => m.type === "hello");

    expect((await gw("/auth/logout", { headers: { cookie } })).status).toBe(405);
    const form = (token: string) => new URLSearchParams({ csrf: token }).toString();
    const post = (headers: Record<string, string>, body: string) =>
      gw("/auth/logout", { method: "POST", headers: { cookie, "content-type": "application/x-www-form-urlencoded", ...headers }, body });
    expect((await post({ origin: "https://evil.example" }, form(csrf))).status).toBe(403);
    expect((await post({ origin: ORIGIN }, form("wrong"))).status).toBe(403);
    expect(await signedIn(cookie)).toBe(true);

    const out = await post({ origin: ORIGIN }, form(csrf));
    expect(out.status).toBe(303);
    expect(out.headers.get("set-cookie")).toMatch(/^__Host-cvp_session=; .*Max-Age=0/);
    expect(await signedIn(cookie)).toBe(false);
    expect((await sock!.closed).code).toBe(4401);
    expect((await auditRows(boss)).some((r) => r.kind === "sign-out" && r.actor === p.email)).toBe(true);
  });

  it("a forged or missing session cookie is just signed out", async () => {
    expect(await signedIn("__Host-cvp_session=AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA")).toBe(false);
    expect(await signedIn("__Host-cvp_session=../../etc")).toBe(false);
  });

  it("the admin area sends a signed-out browser to sign in", async () => {
    const res = await gw("/admin");
    expect(res.status).toBe(303);
    expect(res.headers.get("location")).toBe("/auth/login?next=%2Fadmin");
    await settle(1);
  });
});

describe("OAuth origin", () => {
  const loginAt = async (origin: string) => {
    const res = await exports.default.fetch(new Request(`${origin}/auth/login`, { redirect: "manual", headers: { "cf-connecting-ip": freshIp() } }));
    return new URL(res.headers.get("location") as string).searchParams.get("redirect_uri");
  };
  it("follows the request origin only when it is registered on the Google client", async () => {
    expect(await loginAt("http://localhost:8787")).toBe("http://localhost:8787/auth/callback");
    expect(await loginAt("https://remote.corevideo.io")).toBe("https://remote.corevideo.io/auth/callback");
    expect(await loginAt(ORIGIN)).toBe(`${ORIGIN}/auth/callback`); // PUBLIC_ORIGIN in tests
    // A spoofed host never steers the redirect: it falls back to PUBLIC_ORIGIN.
    expect(await loginAt("https://evil.example")).toBe(`${ORIGIN}/auth/callback`);
    expect(await loginAt("http://127.0.0.1:8787")).toBe(`${ORIGIN}/auth/callback`);
  });
});

describe("privacy and terms", () => {
  it("are public, plain pages linked from the landing page", async () => {
    const privacy = await gw("/privacy");
    expect(privacy.status).toBe(200);
    const text = await privacy.text();
    for (const word of ["email", "sub", "Sessions", "audit log", "No advertising, analytics"]) expect(text).toContain(word);
    expect((await gw("/terms")).status).toBe(200);
    const landing = await (await gw("/")).text();
    expect(landing).toContain('href="/privacy"');
    expect(landing).toContain('href="/terms"');
    expect((await gw("/privacy", { method: "POST" })).status).toBe(405);
  });
});
