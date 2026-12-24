// SSO for web surfaces, R67 GET /sso/authorize and its one-time codes (docs/reference/platform-api.md
// C9), plus the owner's sign-in limits on R4, R5 and R67 (2026-12-24 ruling 2: per person, with a
// per-IP flood guard of 300 a minute), and the PlatformSso entrypoint (ssoRedeem / ssoAccess /
// ssoRevoke): SSO grants and per-organisation person access tokens narrowed to the client's products.
import { env } from "cloudflare:test";
import { exports } from "cloudflare:workers";
import { afterEach, beforeAll, beforeEach, describe, expect, it, vi } from "vitest";
import "../src/index";
import { signInLimitKey } from "../src/auth/routes";
import { codeHash } from "../src/sso/authorize";
import { SSO_CLIENTS, ssoClient } from "../src/sso/clients";
import { grantHash, personOrgTokens, ssoAccess, ssoRedeem, ssoRevoke } from "../src/sso/grants";
import { SSO_CODE_TTL_S, SSO_GRANT_ABSOLUTE_S, SSO_GRANT_IDLE_S, SSO_MAX_ORGS, type SsoClientId, type SsoGranted, type SsoResult } from "../src/sso/ssoApi";
import { sweep } from "../src/sweep";
import { hmacHex, newId, pkceChallenge, randomToken } from "../src/lib/crypto";
import { ROUTES } from "../src/router";
import { loadSigningKeys } from "../src/tokens/keys";
import { verifyAccessToken } from "../src/verify";
import { mg } from "./helpers";
import { freshWho, me, mustSignIn, sharedIdp, signIn, type FakeIdp } from "./fakeIdp";

let idp: FakeIdp;

beforeAll(async () => {
  idp = await sharedIdp();
});

beforeEach(async () => {
  await env.DB.batch(
    ["sso_codes", "sso_grants", "sessions", "login_states", "platform_roles", "memberships", "sign_ins", "audit", "orgs", "people"].map((t) => env.DB.prepare(`DELETE FROM ${t}`)),
  );
});

afterEach(() => {
  vi.restoreAllMocks();
  // restoreAllMocks also drops the fake IdP's fetch spy; put it back for the next test.
  idp.install();
});

const CB = "https://connect.corevideo.io/auth/callback";

type Params = { client_id?: string | null; redirect_uri?: string | null; state?: string | null; code_challenge?: string | null; code_challenge_method?: string | null; provider?: string | null };

/** A well-formed authorize request with `over` applied (null drops a parameter), in canonical order. */
function query(over: Params = {}): { q: string; state: string; challenge: string } {
  const p: Record<string, string | null> = {
    client_id: "connect",
    redirect_uri: CB,
    state: randomToken(32),
    code_challenge: randomToken(32),
    code_challenge_method: "S256",
    provider: null,
    ...over,
  };
  const sp = new URLSearchParams();
  for (const [k, v] of Object.entries(p)) if (v !== null && v !== undefined) sp.append(k, v);
  return { q: sp.toString(), state: p.state ?? "", challenge: p.code_challenge ?? "" };
}

/** A fresh documentation-range IP no other test uses (rate-limit buckets are per IP). */
function uniqueIp(): string {
  const b = crypto.getRandomValues(new Uint8Array(2));
  return `203.0.${b[0]}.${b[1]}`;
}

function authorize(q: string, opts: { cookie?: string; ip?: string } = {}): Promise<Response> {
  const headers: Record<string, string> = { "cf-connecting-ip": opts.ip ?? uniqueIp() };
  if (opts.cookie) headers.cookie = opts.cookie;
  return mg(`/sso/authorize?${q}`, { headers });
}

async function codeRows(): Promise<{ code_hash: string; client: string; person_id: string; challenge: string; redirect_uri: string; expires_at: number }[]> {
  return (await env.DB.prepare("SELECT * FROM sso_codes").all<{ code_hash: string; client: string; person_id: string; challenge: string; redirect_uri: string; expires_at: number }>()).results;
}

/** A signed-in person (Google), optionally a member of a fresh org with the connect product. */
async function person(label: string, opts: { org?: boolean } = {}): Promise<{ cookie: string; id: string }> {
  const cookie = await mustSignIn(idp, "google", freshWho("google", label));
  const id = (await me(cookie)).person.id;
  if (opts.org) await orgWith(id, `${label} org`);
  return { cookie, id };
}

async function orgWith(person_id: string, name: string): Promise<string> {
  const org_id = newId("o");
  const now = Date.now();
  await env.DB.batch([
    env.DB.prepare("INSERT INTO orgs (id, name, status, founding, created_at) VALUES (?, ?, 'active', 0, ?)").bind(org_id, name, now),
    env.DB.prepare("INSERT INTO memberships (org_id, person_id, org_role, products, status, created_at) VALUES (?, ?, 'member', '[\"connect\"]', 'active', ?)").bind(org_id, person_id, now),
  ]);
  return org_id;
}

/**
 * Rate-limit windows are aligned to the wall clock (60 s). A test that counts to an exact limit
 * starts in a window with at least `needMs` left, so the count never straddles a rollover.
 */
async function freshWindow(needMs: number): Promise<void> {
  const left = 60_000 - (Date.now() % 60_000);
  if (left < needMs) await new Promise((r) => setTimeout(r, left + 250));
}

async function expectRefusedPage(res: Response, status: number): Promise<string> {
  expect(res.status).toBe(status);
  expect(res.headers.get("location")).toBeNull();
  expect(res.headers.get("content-type")).toContain("text/html");
  return res.text();
}

describe("SSO clients", () => {
  it("the registry holds exactly connect with its one redirect URI", () => {
    expect(SSO_CLIENTS).toEqual({ connect: { redirect_uri: CB, products: ["connect"] } });
    expect(ssoClient("connect")).toBe(SSO_CLIENTS.connect);
    for (const id of ["Connect", "", "constructor", "__proto__", "toString", "hasOwnProperty"]) expect(ssoClient(id), id).toBeNull();
    expect(SSO_CODE_TTL_S).toBe(60);
  });
});

describe("R67 GET /sso/authorize", () => {
  it("authorize_unknown_client_400_no_redirect", async () => {
    const { cookie } = await person("unknown-client");
    const cases = [
      query({ client_id: "evil" }).q,
      query({ client_id: "Connect" }).q,
      query({ client_id: "__proto__" }).q,
      query({ client_id: null }).q,
      `${query().q}&client_id=evil`,
    ];
    for (const q of cases) {
      for (const c of [undefined, cookie]) {
        const text = await expectRefusedPage(await authorize(q, { cookie: c }), 400);
        expect(text, q).not.toContain("connect.corevideo.io");
      }
    }
    expect(await codeRows()).toEqual([]);
  });

  it("authorize_redirect_uri_mismatch_400", async () => {
    const { cookie } = await person("mismatch");
    const bad = [
      `${CB}/x`,
      "https://evil.example/auth/callback",
      "http://connect.corevideo.io/auth/callback",
      `${CB}?x=1`,
      `${CB}#frag`,
      `${CB}/`,
      "https://CONNECT.corevideo.io/auth/callback",
      "https://connect.corevideo.io:443/auth/callback",
      "https://connect.corevideo.io.evil.example/auth/callback",
      "https://evil.example@connect.corevideo.io/auth/callback",
      "",
    ];
    for (const uri of bad) {
      for (const c of [undefined, cookie]) await expectRefusedPage(await authorize(query({ redirect_uri: uri }).q, { cookie: c }), 400);
    }
    await expectRefusedPage(await authorize(query({ redirect_uri: null }).q, { cookie }), 400);
    // A second redirect_uri, before or after the good one, is refused too.
    await expectRefusedPage(await authorize(`${query().q}&redirect_uri=${encodeURIComponent("https://evil.example/cb")}`, { cookie }), 400);
    await expectRefusedPage(await authorize(`redirect_uri=${encodeURIComponent("https://evil.example/cb")}&${query().q}`, { cookie }), 400);
    expect(await codeRows()).toEqual([]);
  });

  it("authorize_bad_challenge_or_method_400", async () => {
    const { cookie } = await person("bad-params");
    const cases: Params[] = [
      { code_challenge_method: "plain" },
      { code_challenge_method: "s256" },
      { code_challenge_method: null },
      { code_challenge: randomToken(32).slice(0, 42) },
      { code_challenge: `${randomToken(32)}A` },
      { code_challenge: `${randomToken(32).slice(0, 42)}=` },
      { code_challenge: `${randomToken(32).slice(0, 42)}+` },
      { code_challenge: null },
      { state: null },
      { state: "" },
      { state: "a".repeat(19) },
      { state: "a".repeat(129) },
      { state: `${"a".repeat(30)}.` },
    ];
    for (const over of cases) {
      for (const c of [undefined, cookie]) await expectRefusedPage(await authorize(query(over).q, { cookie: c }), 400);
    }
    // A repeated state or challenge is ambiguous: refused.
    await expectRefusedPage(await authorize(`${query().q}&state=${randomToken(32)}`, { cookie }), 400);
    await expectRefusedPage(await authorize(`${query().q}&code_challenge=${randomToken(32)}`, { cookie }), 400);
    expect(await codeRows()).toEqual([]);
  });

  it("authorize_signed_out_goes_to_sign_in_with_next", async () => {
    const { q } = query();
    const next = `/sso/authorize?${q}`;
    const plain = await authorize(q);
    expect(plain.status).toBe(303);
    expect(plain.headers.get("location")).toBe(`/?next=${encodeURIComponent(next)}`);
    expect(plain.headers.get("cache-control")).toBe("no-store");
    for (const provider of ["google", "microsoft"] as const) {
      const pq = query({ provider }).q;
      const res = await authorize(pq);
      expect(res.status).toBe(303);
      expect(res.headers.get("location")).toBe(`/auth/${provider}/login?next=${encodeURIComponent(`/sso/authorize?${pq}`)}`);
    }
    // An unknown provider is ignored: the sign-in page, and the provider is not carried on.
    const x = query({ provider: "x" });
    const xRes = await authorize(x.q);
    expect(xRes.status).toBe(303);
    const withoutProvider = new URLSearchParams(x.q);
    withoutProvider.delete("provider");
    expect(xRes.headers.get("location")).toBe(`/?next=${encodeURIComponent(`/sso/authorize?${withoutProvider}`)}`);
    // Extra parameters are not carried into next.
    const extra = await authorize(`${q}&evil=${encodeURIComponent("//evil.example")}`);
    expect(extra.headers.get("location")).toBe(`/?next=${encodeURIComponent(next)}`);
    // A malformed or unknown session cookie is signed out.
    for (const cookie of ["__Host-cvm_session=nope", `__Host-cvm_session=${randomToken(32)}`]) {
      const res = await authorize(q, { cookie });
      expect(res.status).toBe(303);
      expect(res.headers.get("location")).toBe(`/?next=${encodeURIComponent(next)}`);
    }
    expect(await codeRows()).toEqual([]);
  });

  it("authorize_signed_in_issues_code", async () => {
    const { cookie, id } = await person("issue", { org: true });
    const { q, state, challenge } = query({ provider: "microsoft" });
    const before = Date.now();
    const res = await authorize(q, { cookie });
    const after = Date.now();
    expect(res.status).toBe(303);
    expect(res.headers.get("cache-control")).toBe("no-store");
    expect(res.headers.get("referrer-policy")).toBe("no-referrer");
    expect(res.headers.getSetCookie()).toEqual([]);
    const loc = new URL(res.headers.get("location") as string);
    expect(loc.origin + loc.pathname).toBe(CB);
    expect([...loc.searchParams.keys()]).toEqual(["code", "state"]);
    expect(loc.hash).toBe("");
    expect(loc.searchParams.get("state")).toBe(state);
    const code = loc.searchParams.get("code") as string;
    expect(code).toMatch(/^[A-Za-z0-9_-]{43}$/);

    const rows = await codeRows();
    expect(rows).toHaveLength(1);
    const [row] = rows;
    expect(row.code_hash).not.toBe(code);
    expect(row.code_hash).not.toContain(code);
    expect(row.code_hash).toBe(await hmacHex(env.SESSION_KEY, `sso-code:${code}`));
    expect(row.code_hash).toBe(await codeHash(env, code));
    expect(row).toMatchObject({ client: "connect", person_id: id, challenge, redirect_uri: CB });
    expect(row.expires_at - 60_000).toBeGreaterThanOrEqual(before);
    expect(row.expires_at - 60_000).toBeLessThanOrEqual(after);

    const audit = await env.DB.prepare("SELECT actor_kind, actor_id, action, target, outcome, detail, org_id FROM audit WHERE action = 'sso.authorize'").all();
    expect(audit.results).toEqual([{ actor_kind: "person", actor_id: id, action: "sso.authorize", target: "connect", outcome: "ok", detail: null, org_id: null }]);

    // Every call is a new code: never the same one twice.
    const again = new URL((await authorize(q, { cookie })).headers.get("location") as string).searchParams.get("code");
    expect(again).not.toBe(code);
    expect(await codeRows()).toHaveLength(2);
  });

  it("a suspended person's session is signed out: no code", async () => {
    const { cookie, id } = await person("suspended");
    await env.DB.prepare("UPDATE people SET status = 'suspended' WHERE id = ?").bind(id).run();
    const { q } = query();
    const res = await authorize(q, { cookie });
    expect(res.status).toBe(303);
    expect(res.headers.get("location")).toBe(`/?next=${encodeURIComponent(`/sso/authorize?${q}`)}`);
    expect(await codeRows()).toEqual([]);
  });

  it("authorize_acting_admin_code_is_for_own_person", async () => {
    const admin = await person("acting-admin", { org: true });
    const other = await person("acted-for-owner");
    const otherOrg = await orgWith(other.id, "Acted-for org");
    await env.DB.prepare("INSERT INTO platform_roles (person_id, role) VALUES (?, 'platform_admin')").bind(admin.id).run();
    await env.DB.prepare("UPDATE sessions SET current_org = ?, acting = 1 WHERE person_id = ?").bind(otherOrg, admin.id).run();
    expect((await me(admin.cookie)).acting).toBe(true);
    const res = await authorize(query().q, { cookie: admin.cookie });
    expect(res.status).toBe(303);
    const rows = await codeRows();
    expect(rows.map((r) => r.person_id)).toEqual([admin.id]);
    const audit = await env.DB.prepare("SELECT actor_kind, actor_id, org_id FROM audit WHERE action = 'sso.authorize'").all();
    expect(audit.results).toEqual([{ actor_kind: "person", actor_id: admin.id, org_id: null }]);
  });

  it("authorize_rate_limited_per_person", async () => {
    const a = await person("limited-a");
    const b = await person("limited-b");
    const ip = uniqueIp();
    await freshWindow(20_000);
    const statuses: number[] = [];
    for (let i = 0; i < 21; i++) statuses.push((await authorize(query().q, { cookie: a.cookie, ip })).status);
    expect(statuses.slice(0, 20)).toEqual(Array(20).fill(303));
    const refused = await authorize(query().q, { cookie: a.cookie, ip });
    const text = await expectRefusedPage(refused, 429);
    expect(refused.headers.get("retry-after")).toBe("60");
    expect(text).toContain("Slow down");
    expect(statuses[20]).toBe(429);
    // Same address, another person: not limited.
    expect((await authorize(query().q, { cookie: b.cookie, ip })).status).toBe(303);
    expect((await codeRows()).filter((r) => r.person_id === a.id)).toHaveLength(20);
  }, 90_000);

  it("authorize_never_logs_code_or_state", async () => {
    const { cookie } = await person("no-logs");
    const logs: string[] = [];
    vi.spyOn(console, "log").mockImplementation((...args: unknown[]) => void logs.push(args.map(String).join(" ")));
    vi.spyOn(console, "warn").mockImplementation((...args: unknown[]) => void logs.push(args.map(String).join(" ")));
    vi.spyOn(console, "error").mockImplementation((...args: unknown[]) => void logs.push(args.map(String).join(" ")));
    const secrets: string[] = [];
    const ok = query();
    const res = await authorize(ok.q, { cookie });
    secrets.push(ok.state, ok.challenge, new URL(res.headers.get("location") as string).searchParams.get("code") as string);
    const out = query();
    await authorize(out.q);
    secrets.push(out.state, out.challenge);
    for (const over of [{ client_id: "evil" }, { redirect_uri: "https://evil.example/cb" }, { code_challenge_method: "plain" }] as Params[]) {
      const bad = query(over);
      await authorize(bad.q, { cookie });
      secrets.push(bad.state, bad.challenge);
    }
    const auditText = JSON.stringify((await env.DB.prepare("SELECT * FROM audit").all()).results);
    const codeTable = JSON.stringify(await codeRows());
    for (const s of secrets) {
      expect(logs.join("\n"), "logs").not.toContain(s);
      expect(auditText, "audit").not.toContain(s);
    }
    // The code itself is not stored either (only its HMAC).
    expect(codeTable).not.toContain(secrets[2]);
  });
});

describe("sign-in limits (owner ruling 2, 2026-12-24)", () => {
  it("venue_nat_25_people_sign_in_from_one_ip", async () => {
    const ip = uniqueIp();
    const people = await Promise.all(Array.from({ length: 25 }, (_, i) => Promise.resolve(freshWho("google", `venue${i}`))));
    await freshWindow(45_000);
    let sent = 0;
    // The real signed-out path, as Connect starts it: R67 (signed out) -> R4 -> R5 -> R67. Four
    // requests per person against the 300/min address budget: about 75 crew a minute per address.
    for (const who of people) {
      const { q, state } = query({ provider: "google" });
      const next = `/sso/authorize?${q}`;
      const out = await authorize(q, { ip });
      sent += 1;
      expect(out.status, "R67 signed out").toBe(303);
      expect(out.headers.get("location")).toBe(`/auth/google/login?next=${encodeURIComponent(next)}`);
      const r = await signIn(idp, "google", who, { ip, next });
      sent += 2;
      expect(r.login.status, "R4").toBe(302);
      expect(r.res.status, "R5").toBe(303);
      // No org: still back to the client's authorize, not /welcome.
      expect(r.res.headers.get("location")).toBe(next);
      const res = await authorize(q, { cookie: r.cookie as string, ip });
      sent += 1;
      expect(res.status, "R67").toBe(303);
      expect(new URL(res.headers.get("location") as string).searchParams.get("state")).toBe(state);
    }
    expect(sent).toBe(100);
    // Fill the IP's budget to 300 across the three routes (R4 here).
    while (sent < 300) {
      const res = await mg("/auth/google/login", { headers: { "cf-connecting-ip": ip } });
      expect(res.status, `request ${sent + 1}`).toBe(302);
      sent += 1;
    }
    // The 301st request from that address in the minute is refused, on every route of the path.
    const signedIn = await person("venue-late");
    await expectRefusedPage(await authorize(query().q, { cookie: signedIn.cookie, ip }), 429);
    await expectRefusedPage(await mg("/auth/google/login", { headers: { "cf-connecting-ip": ip } }), 429);
    await expectRefusedPage(await mg(`/auth/google/callback?code=c&state=${randomToken(32)}`, { headers: { "cf-connecting-ip": ip } }), 429);
    // Another address is unaffected.
    expect((await mg("/auth/google/login", { headers: { "cf-connecting-ip": uniqueIp() } })).status).toBe(302);
  }, 120_000);

  it("r5_rate_limited_per_person", async () => {
    const who = freshWho("google", "r5-limit");
    await freshWindow(40_000);
    const statuses: number[] = [];
    // Every attempt from a different address: the per-person limit is what refuses the 21st.
    for (let i = 0; i < 21; i++) statuses.push((await signIn(idp, "google", who, { ip: uniqueIp() })).res.status);
    expect(statuses.slice(0, 20)).toEqual(Array(20).fill(303));
    expect(statuses[20]).toBe(429);
    const refusedAudit = await env.DB.prepare("SELECT outcome, detail FROM audit WHERE action = 'sign-in' AND detail = 'rate-limited'").all();
    expect(refusedAudit.results).toEqual([{ outcome: "failed", detail: "rate-limited" }]);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM sessions").first<number>("n")).toBe(20);
    // Another person is not limited.
    expect((await signIn(idp, "google", freshWho("google", "r5-other"), { ip: uniqueIp() })).res.status).toBe(303);
  }, 90_000);

  it("r5_refused_sign_in_writes_nothing", async () => {
    // A known person over the per-person limit: the refusal changes no people or sign_ins row and
    // makes no session (the check runs right after the ID token is verified, before resolvePerson).
    const who = freshWho("google", "r5-quiet");
    await freshWindow(40_000);
    for (let i = 0; i < 20; i++) expect((await signIn(idp, "google", who, { ip: uniqueIp() })).res.status).toBe(303);
    const id = (await env.DB.prepare("SELECT person_id FROM sign_ins WHERE subject = ?").bind(who.sub).first<string>("person_id")) as string;
    const snapshot = async () => ({
      people: (await env.DB.prepare("SELECT * FROM people WHERE id = ?").bind(id).all()).results,
      sign_ins: (await env.DB.prepare("SELECT * FROM sign_ins WHERE person_id = ?").bind(id).all()).results,
      sessions: await env.DB.prepare("SELECT COUNT(*) AS n FROM sessions WHERE person_id = ?").bind(id).first<number>("n"),
      audit: await env.DB.prepare("SELECT COUNT(*) AS n FROM audit").first<number>("n"),
    });
    const before = await snapshot();
    const changed = { ...who, name: "Renamed", email: `renamed-${randomToken(6)}@example.com` };
    const refused = await signIn(idp, "google", changed, { ip: uniqueIp() });
    expect(refused.res.status).toBe(429);
    expect(refused.cookie).toBeNull();
    const after = await snapshot();
    expect(after.people).toEqual(before.people);
    expect(after.sign_ins).toEqual(before.sign_ins);
    expect(after.sessions).toBe(before.sessions);
    // Only the refusal's own audit row.
    expect(after.audit).toBe((before.audit as number) + 1);
    const row = await env.DB.prepare("SELECT actor_kind, actor_id, outcome, detail FROM audit WHERE action = 'sign-in' ORDER BY id DESC LIMIT 1").first();
    expect(row).toEqual({ actor_kind: "person", actor_id: id, outcome: "failed", detail: "rate-limited" });

    // A first sign-in (no person yet) over the limit creates no person and no sign_ins row.
    const fresh = freshWho("google", "r5-quiet-new");
    const key = await signInLimitKey(env.SESSION_KEY, "google", fresh.sub as string);
    expect(key).toMatch(/^id:[0-9a-f]{64}$/);
    expect(key).not.toContain(fresh.sub as string);
    for (let i = 0; i < 20; i++) await env.AUTH_LIMITER.limit({ key });
    const people = await env.DB.prepare("SELECT COUNT(*) AS n FROM people").first<number>("n");
    const res = await signIn(idp, "google", fresh, { ip: uniqueIp() });
    expect(res.res.status).toBe(429);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM sign_ins WHERE subject = ?").bind(fresh.sub).first<number>("n")).toBe(0);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM people").first<number>("n")).toBe(people);
  }, 90_000);

  it("r5_next_round_trip_to_authorize", async () => {
    for (const p of ["google", "microsoft"] as const) {
      const who = freshWho(p, `round-${p}`);
      const state = randomToken(96);
      expect(state).toHaveLength(128);
      const { q } = query({ state });
      // 1. Signed out: to the sign-in page with next.
      const first = await authorize(q);
      expect(first.status).toBe(303);
      const loc = first.headers.get("location") as string;
      const next = new URL(loc, "https://manage.test").searchParams.get("next") as string;
      expect(next).toBe(`/sso/authorize?${q}`);
      expect(next.length).toBeLessThanOrEqual(512);
      // 2. The sign-in page offers the provider with next intact.
      const page = await (await mg(loc)).text();
      expect(page).toContain(`/auth/${p}/login?next=${encodeURIComponent(next)}`);
      // 3. R4 -> fake IdP -> R5: back to the exact authorize URL.
      const r = await signIn(idp, p, who, { next });
      expect(r.res.status).toBe(303);
      expect(r.res.headers.get("location")).toBe(next);
      // 4. Authorize again, signed in: the callback with the same state.
      const done = await mg(next, { headers: { cookie: r.cookie as string, "cf-connecting-ip": uniqueIp() } });
      expect(done.status).toBe(303);
      const cb = new URL(done.headers.get("location") as string);
      expect(cb.origin + cb.pathname).toBe(CB);
      expect(cb.searchParams.get("state")).toBe(state);
    }
    // A member of an org comes back the same way.
    const member = freshWho("google", "round-member");
    const { q } = query({ provider: "google" });
    const first = await authorize(q);
    const login = first.headers.get("location") as string;
    expect(login.startsWith("/auth/google/login?next=")).toBe(true);
    const next = new URL(login, "https://manage.test").searchParams.get("next") as string;
    const once = await signIn(idp, "google", member);
    const id = (await me(once.cookie as string)).person.id;
    await orgWith(id, "Round org");
    const r = await signIn(idp, "google", member, { next });
    expect(r.res.headers.get("location")).toBe(next);
  });
});

describe("sweep", () => {
  it("sweep_deletes_expired_sso_codes", async () => {
    const { id } = await person("sweep");
    const now = Date.now();
    const row = (hash: string, expires: number) =>
      env.DB.prepare("INSERT INTO sso_codes (code_hash, client, person_id, challenge, redirect_uri, expires_at) VALUES (?, 'connect', ?, ?, ?, ?)").bind(hash, id, randomToken(32), CB, expires);
    await env.DB.batch([row("expired", now - 1), row("at-now", now), row("live", now + 60_000)]);
    await sweep(env.DB, now);
    expect((await codeRows()).map((r) => r.code_hash)).toEqual(["live"]);
  });
});

// ---- PlatformSso: ssoRedeem / ssoAccess / ssoRevoke (C9) ----

const HOUR_MS = 3600_000;
const DAY_MS = 24 * HOUR_MS;
const OTHER_CB = "https://other.example/auth/callback";

/** A fresh PKCE verifier (64 base64url characters). */
const newVerifier = () => randomToken(48);

/** A code from R67 for a signed-in browser, bound to the S256 challenge of `verifier`. */
async function codeFor(cookie: string, verifier: string): Promise<string> {
  const res = await authorize(query({ code_challenge: await pkceChallenge(verifier) }).q, { cookie });
  expect(res.status).toBe(303);
  return new URL(res.headers.get("location") as string).searchParams.get("code") as string;
}

/** A code row written straight into D1 (for a client R67 is not asked about, or a shifted clock). */
async function plantCode(person_id: string, client: string, verifier: string, o: { redirect_uri?: string; expires_at?: number } = {}): Promise<string> {
  const code = randomToken(32);
  await env.DB.prepare("INSERT INTO sso_codes (code_hash, client, person_id, challenge, redirect_uri, expires_at) VALUES (?, ?, ?, ?, ?, ?)")
    .bind(await codeHash(env, code), client, person_id, await pkceChallenge(verifier), o.redirect_uri ?? CB, o.expires_at ?? Date.now() + 60_000)
    .run();
  return code;
}

type OrgOpts = {
  name?: string;
  products?: string[] | string;
  shows?: string[] | string | null;
  status?: "active" | "suspended";
  orgStatus?: "active" | "suspended";
  org_role?: string;
  crew_role?: string | null;
  last_used_at?: number | null;
};

/** A fresh org with `person_id` a member (connect, every show, active, by default). */
async function memberOf(person_id: string, o: OrgOpts = {}): Promise<string> {
  const org_id = newId("o");
  const now = Date.now();
  const products = typeof o.products === "string" ? o.products : JSON.stringify(o.products ?? ["connect"]);
  const shows = o.shows === undefined || o.shows === null ? null : typeof o.shows === "string" ? o.shows : JSON.stringify(o.shows);
  await env.DB.batch([
    env.DB.prepare("INSERT INTO orgs (id, name, status, founding, created_at) VALUES (?, ?, ?, 0, ?)").bind(org_id, o.name ?? `Org ${randomToken(4)}`, o.orgStatus ?? "active", now),
    env.DB.prepare(
      "INSERT INTO memberships (org_id, person_id, org_role, crew_role, products, shows, status, created_at, last_used_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
    ).bind(org_id, person_id, o.org_role ?? "member", o.crew_role ?? null, products, shows, o.status ?? "active", now, o.last_used_at ?? null),
  ]);
  return org_id;
}

const redeemArgs = (code: string, verifier: string, client: string = "connect", redirect_uri: string = CB) => ({ client: client as SsoClientId, code, verifier, redirect_uri });

/** A signed-in person with one connect org, redeemed over the binding. */
async function redeemed(label: string, o: OrgOpts = {}): Promise<{ id: string; cookie: string; org_id: string; granted: SsoGranted; verifier: string; code: string }> {
  const p = await person(label);
  const org_id = await memberOf(p.id, o);
  const verifier = newVerifier();
  const code = await codeFor(p.cookie, verifier);
  const r = await exports.PlatformSso.ssoRedeem(redeemArgs(code, verifier));
  if (!r.ok) throw new Error(`redeem failed: ${r.error}`);
  return { ...p, org_id, granted: r.value, verifier, code };
}

type GrantRow = { id_hash: string; client: string; person_id: string; created_at: number; last_used_at: number; expires_at: number };

async function grantRows(): Promise<GrantRow[]> {
  return (await env.DB.prepare("SELECT * FROM sso_grants ORDER BY created_at, id_hash").all<GrantRow>()).results;
}

async function claimsOf(token: string) {
  const k = await loadSigningKeys(env);
  if (!k) throw new Error("no keys");
  const claims = await verifyAccessToken(token, { jwks: k.jwks(Date.now()), issuer: env.ISSUER, nowS: Math.floor(Date.now() / 1000) });
  const raw = JSON.parse(atob(token.split(".")[1].replace(/-/g, "+").replace(/_/g, "/"))) as Record<string, unknown>;
  return { claims, raw };
}

/** A second client, registered for one test only (the registry is code; this is the test's copy). */
async function withOtherClient<T>(fn: () => Promise<T>): Promise<T> {
  const reg = SSO_CLIENTS as Record<string, { redirect_uri: string; products: readonly string[] }>;
  reg.other = { redirect_uri: OTHER_CB, products: ["connect"] };
  try {
    return await fn();
  } finally {
    delete reg.other;
  }
}

const INVALID_GRANT: SsoResult<never> = { ok: false, error: "invalid_grant" };
const INVALID_REQUEST: SsoResult<never> = { ok: false, error: "invalid_request" };

describe("PlatformSso ssoRedeem", () => {
  it("contract_times_are_seconds", async () => {
    const p = await person("times");
    await memberOf(p.id);
    await memberOf(p.id);
    const verifier = newVerifier();
    const code = await codeFor(p.cookie, verifier);
    const r = await exports.PlatformSso.ssoRedeem(redeemArgs(code, verifier));
    if (!r.ok) throw new Error(r.error);
    const nowS = Date.now() / 1000;
    expect(Number.isInteger(r.value.grant_expires_at)).toBe(true);
    expect(Math.abs(r.value.grant_expires_at - (nowS + 604_800))).toBeLessThanOrEqual(10);
    expect(r.value.orgs).toHaveLength(2);
    for (const o of r.value.orgs) {
      expect(Number.isInteger(o.exp)).toBe(true);
      expect(Math.abs(o.exp - (nowS + 3600))).toBeLessThanOrEqual(10);
      expect(o.exp).toBeLessThanOrEqual(r.value.grant_expires_at);
      expect(o.exp).toBe((await claimsOf(o.token)).claims.exp);
    }
    expect(SSO_GRANT_IDLE_S).toBe(43_200);
    expect(SSO_GRANT_ABSOLUTE_S).toBe(604_800);
  });

  it("redeem_happy_path", async () => {
    const p = await person("happy");
    const org_id = await memberOf(p.id, { name: "Happy Org", org_role: "admin", crew_role: "td" });
    const verifier = newVerifier();
    const code = await codeFor(p.cookie, verifier);
    const before = Date.now();
    const r = await exports.PlatformSso.ssoRedeem(redeemArgs(code, verifier));
    const after = Date.now();
    if (!r.ok) throw new Error(r.error);
    const v = r.value;
    expect(Object.keys(v).sort()).toEqual(["grant", "grant_expires_at", "orgs", "person"]);
    expect(v.grant).toMatch(/^[A-Za-z0-9_-]{43}$/);
    expect(v.grant_expires_at).toBeGreaterThanOrEqual(Math.floor((before + 7 * DAY_MS) / 1000));
    expect(v.grant_expires_at).toBeLessThanOrEqual(Math.floor((after + 7 * DAY_MS) / 1000));
    expect(v.person).toEqual({ id: p.id, name: "happy" });
    expect(v.orgs).toHaveLength(1);
    expect(v.orgs[0].org_id).toBe(org_id);
    expect(v.orgs[0].org_name).toBe("Happy Org");
    const { claims, raw } = await claimsOf(v.orgs[0].token);
    expect(claims).toMatchObject({ kind: "person", sub: p.id, org: org_id, product: ["connect"], roles: ["admin", "td"], shows: "*" });
    expect(claims.exp - claims.iat).toBe(3600);
    expect(Object.keys(raw).sort()).toEqual(["exp", "iat", "iss", "jti", "kind", "org", "product", "roles", "shows", "sub"]);
    expect(raw.cnf).toBeUndefined();
    expect(raw.aud).toBeUndefined();

    // The grant row holds only the HMAC; the code row is gone.
    const rows = await grantRows();
    expect(rows).toHaveLength(1);
    expect(rows[0]).toMatchObject({ client: "connect", person_id: p.id, id_hash: await hmacHex(env.SESSION_KEY, `sso-grant:${v.grant}`) });
    expect(rows[0].id_hash).toBe(await grantHash(env, v.grant));
    expect(rows[0].expires_at - rows[0].created_at).toBe(7 * DAY_MS);
    expect(rows[0].last_used_at).toBe(rows[0].created_at);
    expect(Math.floor(rows[0].expires_at / 1000)).toBe(v.grant_expires_at);
    expect(await codeRows()).toEqual([]);
    const audit = await env.DB.prepare("SELECT actor_kind, actor_id, action, target, outcome, detail, org_id FROM audit WHERE action = 'sign-in' AND detail = 'sso:connect'").all();
    expect(audit.results).toEqual([{ actor_kind: "person", actor_id: p.id, action: "sign-in", target: p.id, outcome: "ok", detail: "sso:connect", org_id: null }]);
  });

  it("redeem_code_single_use", async () => {
    const r = await redeemed("single-use");
    expect(await exports.PlatformSso.ssoRedeem(redeemArgs(r.code, r.verifier))).toEqual(INVALID_GRANT);
    expect(await grantRows()).toHaveLength(1);
  });

  it("redeem_races_one_winner", async () => {
    const p = await person("race");
    await memberOf(p.id);
    const verifier = newVerifier();
    const code = await codeFor(p.cookie, verifier);
    const results = await Promise.all(Array.from({ length: 5 }, () => exports.PlatformSso.ssoRedeem(redeemArgs(code, verifier))));
    expect(results.filter((x) => x.ok)).toHaveLength(1);
    expect(results.filter((x) => !x.ok)).toEqual(Array(4).fill(INVALID_GRANT));
    expect(await grantRows()).toHaveLength(1);
  });

  it("redeem_wrong_verifier_burns_code", async () => {
    const p = await person("wrong-verifier");
    await memberOf(p.id);
    const verifier = newVerifier();
    const code = await codeFor(p.cookie, verifier);
    expect(await exports.PlatformSso.ssoRedeem(redeemArgs(code, newVerifier()))).toEqual(INVALID_GRANT);
    expect(await exports.PlatformSso.ssoRedeem(redeemArgs(code, verifier))).toEqual(INVALID_GRANT);
    expect(await grantRows()).toEqual([]);
    const failed = await env.DB.prepare("SELECT actor_kind, actor_id, target, outcome, detail FROM audit WHERE action = 'sso.redeem' ORDER BY id").all();
    expect(failed.results).toEqual([
      { actor_kind: "person", actor_id: p.id, target: "connect", outcome: "failed", detail: "pkce-mismatch" },
      { actor_kind: "system", actor_id: null, target: "connect", outcome: "failed", detail: "unknown-code" },
    ]);
  });

  it("redeem_pkce_plain_and_challenge_as_verifier_refused", async () => {
    const p = await person("plain");
    await memberOf(p.id);
    // The challenge itself presented as the verifier is refused.
    const verifier = newVerifier();
    const challenge = await pkceChallenge(verifier);
    const code = await codeFor(p.cookie, verifier);
    expect(await exports.PlatformSso.ssoRedeem(redeemArgs(code, challenge))).toEqual(INVALID_GRANT);
    // A client that sent its 43-character verifier as the challenge ("plain"): S256 never matches.
    const plainV = randomToken(32);
    const res = await authorize(query({ code_challenge: plainV }).q, { cookie: p.cookie });
    const plainCode = new URL(res.headers.get("location") as string).searchParams.get("code") as string;
    expect(await exports.PlatformSso.ssoRedeem(redeemArgs(plainCode, plainV))).toEqual(INVALID_GRANT);
    expect(await grantRows()).toEqual([]);
  });

  it("redeem_expired_code", async () => {
    const p = await person("expired");
    await memberOf(p.id);
    const verifier = newVerifier();
    const code = await codeFor(p.cookie, verifier);
    expect(await ssoRedeem(env, redeemArgs(code, verifier), Date.now() + 61_000)).toEqual(INVALID_GRANT);
    // Burned too: the expired attempt deleted it.
    expect(await ssoRedeem(env, redeemArgs(code, verifier), Date.now())).toEqual(INVALID_GRANT);
    expect(await grantRows()).toEqual([]);
    expect((await env.DB.prepare("SELECT detail FROM audit WHERE action = 'sso.redeem' ORDER BY id").all()).results.map((r) => r.detail)).toEqual(["expired", "unknown-code"]);
  });

  it("redeem_wrong_redirect_uri", async () => {
    const p = await person("wrong-redirect");
    await memberOf(p.id);
    for (const uri of [`${CB}/`, "https://evil.example/auth/callback", CB.toUpperCase(), `${CB}?x=1`]) {
      const verifier = newVerifier();
      const code = await codeFor(p.cookie, verifier);
      expect(await exports.PlatformSso.ssoRedeem(redeemArgs(code, verifier, "connect", uri)), uri).toEqual(INVALID_GRANT);
      expect(await exports.PlatformSso.ssoRedeem(redeemArgs(code, verifier)), uri).toEqual(INVALID_GRANT);
    }
    // A code row whose stored redirect URI is not the client's (never written by R67) is refused.
    const verifier = newVerifier();
    const code = await plantCode(p.id, "connect", verifier, { redirect_uri: "https://evil.example/cb" });
    expect(await exports.PlatformSso.ssoRedeem(redeemArgs(code, verifier, "connect", "https://evil.example/cb"))).toEqual(INVALID_GRANT);
    expect(await grantRows()).toEqual([]);
  });

  it("redeem_wrong_client", async () => {
    const p = await person("wrong-client");
    await memberOf(p.id);
    await withOtherClient(async () => {
      const verifier = newVerifier();
      const code = await plantCode(p.id, "other", verifier, { redirect_uri: OTHER_CB });
      // Presented as connect (with either redirect URI): refused.
      expect(await ssoRedeem(env, redeemArgs(code, verifier, "connect", CB), Date.now())).toEqual(INVALID_GRANT);
      expect(await ssoRedeem(env, redeemArgs(code, verifier, "connect", OTHER_CB), Date.now())).toEqual(INVALID_GRANT);
      expect(await grantRows()).toEqual([]);
      // The other client's own redemption still works: its row was never touched.
      const ok = await ssoRedeem(env, redeemArgs(code, verifier, "other", OTHER_CB), Date.now());
      expect(ok.ok).toBe(true);
      expect((await grantRows()).map((g) => g.client)).toEqual(["other"]);
    });
  });

  it("redeem_suspended_person_invalid_grant", async () => {
    const p = await person("suspended-redeem");
    await memberOf(p.id);
    const verifier = newVerifier();
    const code = await codeFor(p.cookie, verifier);
    await env.DB.prepare("UPDATE people SET status = 'suspended' WHERE id = ?").bind(p.id).run();
    expect(await exports.PlatformSso.ssoRedeem(redeemArgs(code, verifier))).toEqual(INVALID_GRANT);
    expect(await grantRows()).toEqual([]);
    expect(await codeRows()).toEqual([]);
    expect(await env.DB.prepare("SELECT detail FROM audit WHERE action = 'sso.redeem'").first("detail")).toBe("person-not-active");
  });

  it("redeem_bad_shapes_invalid_request_and_code_kept", async () => {
    const p = await person("shapes");
    await memberOf(p.id);
    const verifier = newVerifier();
    const code = await codeFor(p.cookie, verifier);
    const good = redeemArgs(code, verifier);
    const bad: unknown[] = [
      null,
      "x",
      [],
      {},
      { ...good, client: "evil" },
      { ...good, client: "__proto__" },
      { ...good, client: "toString" },
      { ...good, client: 1 },
      { ...good, code: code.slice(0, 42) },
      { ...good, code: `${code}A` },
      { ...good, code: `${code.slice(0, 42)}=` },
      { ...good, code: 5 },
      { ...good, verifier: "a".repeat(42) },
      { ...good, verifier: "a".repeat(129) },
      { ...good, verifier: `${"a".repeat(50)}.` },
      { ...good, verifier: null },
      { ...good, redirect_uri: 7 },
      { client: "connect", code, verifier },
    ];
    for (const a of bad) expect(await exports.PlatformSso.ssoRedeem(a as never), JSON.stringify(a)).toEqual(INVALID_REQUEST);
    // A shape refusal never reaches the code: it still redeems.
    expect(await codeRows()).toHaveLength(1);
    expect((await exports.PlatformSso.ssoRedeem(good)).ok).toBe(true);
  });
});

describe("person tokens from SSO", () => {
  it("tokens_only_memberships_with_connect", async () => {
    const p = await person("only-connect");
    const a = await memberOf(p.id, { name: "A" });
    await memberOf(p.id, { name: "B", products: ["pro", "edge"] });
    await memberOf(p.id, { name: "C", status: "suspended" });
    await memberOf(p.id, { name: "D", orgStatus: "suspended" });
    // An unreadable membership is skipped (and logged without ids), never fatal.
    const logs: string[] = [];
    vi.spyOn(console, "log").mockImplementation((...args: unknown[]) => void logs.push(args.map(String).join(" ")));
    const e = await memberOf(p.id, { name: "E", products: "connect" });
    const f = await memberOf(p.id, { name: "F", shows: "{nope" });
    const g = await memberOf(p.id, { name: "G", shows: "[1]" });
    const tokens = await personOrgTokens(env, p.id, "connect", Date.now());
    expect(tokens.map((t) => t.org_id)).toEqual([a]);
    expect(tokens[0].org_name).toBe("A");
    expect(logs.filter((l) => l.includes("sso-membership-unreadable"))).toHaveLength(3);
    for (const id of [p.id, e, f, g]) expect(logs.join("\n")).not.toContain(id);
  });

  it("unreadable_membership_skips_only_that_org", async () => {
    // Read with the platform's own membership parsers: anything the membership routes would refuse
    // omits that organisation, and the person's other organisations are still tokenised.
    const p = await person("unreadable");
    const s1 = newId("s");
    const good = await memberOf(p.id, { name: "Good", shows: [s1], last_used_at: 9 });
    const logs: string[] = [];
    vi.spyOn(console, "log").mockImplementation((...args: unknown[]) => void logs.push(args.map(String).join(" ")));
    const bad = [
      await memberOf(p.id, { name: "Dup show", shows: [s1, s1], last_used_at: 8 }),
      await memberOf(p.id, { name: "Bad show id", shows: ["s_x"], last_used_at: 7 }),
      await memberOf(p.id, { name: "Empty show id", shows: [""], last_used_at: 6 }),
      await memberOf(p.id, { name: "Dup product", products: ["connect", "connect"], last_used_at: 5 }),
      await memberOf(p.id, { name: "Unknown product", products: ["connect", "volt-server"], last_used_at: 4 }),
      await memberOf(p.id, { name: "Not a list", products: '{"connect":1}', last_used_at: 3 }),
    ];
    const also = await memberOf(p.id, { name: "Also good", last_used_at: 1 });
    const tokens = await personOrgTokens(env, p.id, "connect", Date.now());
    expect(tokens.map((t) => t.org_id)).toEqual([good, also]);
    expect(logs.filter((l) => l.includes("sso-membership-unreadable"))).toHaveLength(bad.length);
    for (const id of [p.id, ...bad]) expect(logs.join("\n")).not.toContain(id);
  });

  it("token_products_narrowed_to_client", async () => {
    const r = await redeemed("narrowed", { products: ["pro", "connect", "volt"] });
    const { claims } = await claimsOf(r.granted.orgs[0].token);
    expect(claims.product).toEqual(["connect"]);
  });

  it("token_shows_follow_allow_list", async () => {
    const p = await person("shows");
    const all = await memberOf(p.id, { shows: null, last_used_at: 2 });
    const showId = newId("s");
    const some = await memberOf(p.id, { shows: [showId], last_used_at: 1 });
    const tokens = await personOrgTokens(env, p.id, "connect", Date.now());
    expect(tokens.map((t) => t.org_id)).toEqual([all, some]);
    expect((await claimsOf(tokens[0].token)).claims.shows).toBe("*");
    expect((await claimsOf(tokens[1].token)).claims.shows).toEqual([showId]);
  });

  it("max_20_orgs_most_recent_first", async () => {
    const p = await person("max20");
    const never = await memberOf(p.id, { last_used_at: null });
    const used: string[] = [];
    for (let i = 1; i <= 22; i++) used.push(await memberOf(p.id, { last_used_at: 1000 + i }));
    const tokens = await personOrgTokens(env, p.id, "connect", Date.now());
    expect(SSO_MAX_ORGS).toBe(20);
    expect(tokens).toHaveLength(20);
    expect(tokens.map((t) => t.org_id)).toEqual([...used].reverse().slice(0, 20));
    expect(tokens.map((t) => t.org_id)).not.toContain(never);
    // Ties on last_used_at order by org id.
    const q = await person("ties");
    const tied = [await memberOf(q.id, { last_used_at: 5 }), await memberOf(q.id, { last_used_at: 5 }), await memberOf(q.id, { last_used_at: 5 })];
    expect((await personOrgTokens(env, q.id, "connect", Date.now())).map((t) => t.org_id)).toEqual([...tied].sort());
  });
});

describe("PlatformSso ssoAccess and ssoRevoke", () => {
  it("access_refreshes_and_reflects_new_membership", async () => {
    const r = await redeemed("refresh", { name: "First", last_used_at: 2 });
    const t0 = (await grantRows())[0].last_used_at;
    const b = await memberOf(r.id, { name: "Second", last_used_at: 1 });
    await new Promise((res) => setTimeout(res, 5));
    const a = await exports.PlatformSso.ssoAccess({ client: "connect", grant: r.granted.grant });
    if (!a.ok) throw new Error(a.error);
    expect(Object.keys(a.value).sort()).toEqual(["orgs", "person"]);
    expect(a.value.person).toEqual({ id: r.id, name: "refresh" });
    expect(a.value.orgs.map((o) => o.org_id)).toEqual([r.org_id, b]);
    for (const o of a.value.orgs) expect((await claimsOf(o.token)).claims.org).toBe(o.org_id);
    expect((await grantRows())[0].last_used_at).toBeGreaterThan(t0);
    // A membership suspended after sign-in drops out of the next answer.
    await env.DB.prepare("UPDATE memberships SET status = 'suspended' WHERE org_id = ?").bind(r.org_id).run();
    const again = await exports.PlatformSso.ssoAccess({ client: "connect", grant: r.granted.grant });
    expect(again.ok && again.value.orgs.map((o) => o.org_id)).toEqual([b]);
  });

  it("access_idle_12h_and_absolute_7d_expire", async () => {
    // Idle: used within 12 h keeps it; 12 h without use ends it and deletes the row.
    const p = await person("idle");
    await memberOf(p.id);
    const t0 = Date.now();
    const v1 = newVerifier();
    const g1 = await ssoRedeem(env, redeemArgs(await plantCode(p.id, "connect", v1), v1), t0);
    if (!g1.ok) throw new Error(g1.error);
    const t1 = t0 + 12 * HOUR_MS - 1;
    expect((await ssoAccess(env, { client: "connect", grant: g1.value.grant }, t1)).ok).toBe(true);
    expect(await ssoAccess(env, { client: "connect", grant: g1.value.grant }, t1 + 12 * HOUR_MS)).toEqual(INVALID_GRANT);
    expect(await grantRows()).toEqual([]);
    expect(await ssoAccess(env, { client: "connect", grant: g1.value.grant }, t1 + 1000)).toEqual(INVALID_GRANT);

    // Absolute: used every 11 h, it still ends 7 days after the redeem.
    const v2 = newVerifier();
    const g2 = await ssoRedeem(env, redeemArgs(await plantCode(p.id, "connect", v2), v2), t0);
    if (!g2.ok) throw new Error(g2.error);
    let t = t0;
    while (t + 11 * HOUR_MS < t0 + 7 * DAY_MS) {
      t += 11 * HOUR_MS;
      expect((await ssoAccess(env, { client: "connect", grant: g2.value.grant }, t)).ok, `at +${(t - t0) / HOUR_MS} h`).toBe(true);
    }
    expect((await ssoAccess(env, { client: "connect", grant: g2.value.grant }, t0 + 7 * DAY_MS - 1)).ok).toBe(true);
    expect(await ssoAccess(env, { client: "connect", grant: g2.value.grant }, t0 + 7 * DAY_MS)).toEqual(INVALID_GRANT);
    expect(await grantRows()).toEqual([]);
    expect((await env.DB.prepare("SELECT detail FROM audit WHERE action = 'sso.access' ORDER BY id").all()).results.map((r) => r.detail)).toEqual([
      "idle",
      "unknown-grant",
      "expired",
    ]);
  }, 30_000);

  it("access_suspended_person_deletes_grant", async () => {
    const r = await redeemed("suspended-access");
    await env.DB.prepare("UPDATE people SET status = 'suspended' WHERE id = ?").bind(r.id).run();
    expect(await exports.PlatformSso.ssoAccess({ client: "connect", grant: r.granted.grant })).toEqual(INVALID_GRANT);
    expect(await grantRows()).toEqual([]);
    // Reinstating the person does not bring the grant back.
    await env.DB.prepare("UPDATE people SET status = 'active' WHERE id = ?").bind(r.id).run();
    expect(await exports.PlatformSso.ssoAccess({ client: "connect", grant: r.granted.grant })).toEqual(INVALID_GRANT);
    expect(await env.DB.prepare("SELECT detail FROM audit WHERE action = 'sso.access' ORDER BY id LIMIT 1").first("detail")).toBe("person-not-active");
  });

  it("access_and_revoke_bad_shapes_invalid_request", async () => {
    const r = await redeemed("access-shapes");
    const g = r.granted.grant;
    for (const a of [null, {}, { client: "connect" }, { client: "evil", grant: g }, { client: "__proto__", grant: g }, { client: "connect", grant: g.slice(1) }, { client: "connect", grant: `${g}=` }, { client: "connect", grant: 1 }]) {
      expect(await exports.PlatformSso.ssoAccess(a as never), JSON.stringify(a)).toEqual(INVALID_REQUEST);
      expect(await exports.PlatformSso.ssoRevoke(a as never), JSON.stringify(a)).toEqual(INVALID_REQUEST);
    }
    expect(await grantRows()).toHaveLength(1);
    // An unknown, well-formed grant is invalid_grant.
    expect(await exports.PlatformSso.ssoAccess({ client: "connect", grant: randomToken(32) })).toEqual(INVALID_GRANT);
  });

  it("revoke_then_access_invalid_grant", async () => {
    const r = await redeemed("revoke");
    expect(await exports.PlatformSso.ssoRevoke({ client: "connect", grant: r.granted.grant })).toEqual({ ok: true, value: null });
    expect(await grantRows()).toEqual([]);
    expect(await exports.PlatformSso.ssoAccess({ client: "connect", grant: r.granted.grant })).toEqual(INVALID_GRANT);
    expect(await exports.PlatformSso.ssoRevoke({ client: "connect", grant: r.granted.grant })).toEqual(INVALID_GRANT);
    const audit = await env.DB.prepare("SELECT actor_kind, actor_id, target, outcome, detail FROM audit WHERE action = 'sso.revoke' ORDER BY id").all();
    expect(audit.results).toEqual([
      { actor_kind: "person", actor_id: r.id, target: "connect", outcome: "ok", detail: null },
      { actor_kind: "system", actor_id: null, target: "connect", outcome: "failed", detail: "unknown-grant" },
    ]);
    // The Manage session is separate (owner ruling 3): still signed in.
    expect((await me(r.cookie)).person.id).toBe(r.id);
  });

  it("revoke_other_clients_grant_refused", async () => {
    const r = await redeemed("revoke-other");
    await withOtherClient(async () => {
      expect(await ssoRevoke(env, { client: "other" as SsoClientId, grant: r.granted.grant }, Date.now())).toEqual(INVALID_GRANT);
    });
    expect(await grantRows()).toHaveLength(1);
    expect((await exports.PlatformSso.ssoAccess({ client: "connect", grant: r.granted.grant })).ok).toBe(true);
  });

  it("cross_client_access_and_redeem_invalid_grant", async () => {
    const p = await person("cross");
    await memberOf(p.id);
    const verifier = newVerifier();
    const code = await codeFor(p.cookie, verifier);
    await withOtherClient(async () => {
      // A connect code presented by the other client (with either redirect URI): refused, row kept.
      expect(await ssoRedeem(env, redeemArgs(code, verifier, "other", OTHER_CB), Date.now())).toEqual(INVALID_GRANT);
      expect(await ssoRedeem(env, redeemArgs(code, verifier, "other", CB), Date.now())).toEqual(INVALID_GRANT);
      expect(await codeRows()).toHaveLength(1);
    });
    const ok = await exports.PlatformSso.ssoRedeem(redeemArgs(code, verifier));
    if (!ok.ok) throw new Error(ok.error);
    const before = await grantRows();
    await withOtherClient(async () => {
      // A connect grant presented by the other client: refused, row untouched (not even its last use).
      expect(await ssoAccess(env, { client: "other" as SsoClientId, grant: ok.value.grant }, Date.now() + 1000)).toEqual(INVALID_GRANT);
      expect(await ssoRevoke(env, { client: "other" as SsoClientId, grant: ok.value.grant }, Date.now())).toEqual(INVALID_GRANT);
    });
    expect(await grantRows()).toEqual(before);
    expect((await exports.PlatformSso.ssoAccess({ client: "connect", grant: ok.value.grant })).ok).toBe(true);
  });

  it("rpc_never_returns_or_logs_grant_hash", async () => {
    const logs: string[] = [];
    for (const m of ["log", "warn", "error", "info", "debug"] as const) vi.spyOn(console, m).mockImplementation((...args: unknown[]) => void logs.push(args.map(String).join(" ")));
    const r = await redeemed("no-leak");
    const secrets = [r.granted.grant, r.code, r.verifier, await pkceChallenge(r.verifier), ...r.granted.orgs.map((o) => o.token)];
    const hash = await grantHash(env, r.granted.grant);
    const access = await exports.PlatformSso.ssoAccess({ client: "connect", grant: r.granted.grant });
    if (!access.ok) throw new Error(access.error);
    secrets.push(...access.value.orgs.map((o) => o.token));
    // Failures too: a wrong verifier, a replay, an unknown grant.
    const v = newVerifier();
    const c = await codeFor(r.cookie, v);
    secrets.push(c, v, await codeHash(env, c), await codeHash(env, r.code));
    await exports.PlatformSso.ssoRedeem(redeemArgs(c, newVerifier()));
    await exports.PlatformSso.ssoRedeem(redeemArgs(r.code, r.verifier));
    const stranger = randomToken(32);
    secrets.push(stranger);
    await exports.PlatformSso.ssoAccess({ client: "connect", grant: stranger });
    await exports.PlatformSso.ssoRevoke({ client: "connect", grant: r.granted.grant });

    expect(JSON.stringify(r.granted)).not.toContain(hash);
    expect(JSON.stringify(access)).not.toContain(hash);
    const auditText = JSON.stringify((await env.DB.prepare("SELECT * FROM audit").all()).results);
    for (const s of [...secrets, hash]) {
      expect(logs.join("\n"), "logs").not.toContain(s);
      expect(auditText, "audit").not.toContain(s);
    }
    // D1 holds only HMACs: no raw secret appears in any SSO row.
    const d1 = JSON.stringify([await codeRows(), await grantRows()]);
    for (const s of [r.granted.grant, r.code, r.verifier, c, v, stranger]) expect(d1).not.toContain(s);
  });

  it("platform_sso_not_reachable_over_http", async () => {
    for (const path of ["/sso/redeem", "/sso/token", "/sso/access", "/sso/revoke", "/api/sso/redeem", "/token", "/oauth/token", "/PlatformSso/ssoRedeem", "/ssoRedeem"]) {
      for (const method of ["GET", "POST"]) {
        const res = await mg(path, { method });
        expect(res.status, `${method} ${path}`).toBe(404);
      }
    }
    for (const r of ROUTES) expect(r.pattern, r.id).not.toMatch(/redeem|\/sso\/(?!authorize$)|^\/(oauth\/)?token$/i);
    // PlatformRpc is unchanged: it has no SSO methods.
    const rpc = exports.PlatformRpc as unknown as Record<string, (...a: unknown[]) => Promise<unknown>>;
    for (const m of ["ssoRedeem", "ssoAccess", "ssoRevoke"]) await expect(Promise.resolve().then(() => rpc[m]({}))).rejects.toThrow();
  });
});

describe("sweep (grants)", () => {
  it("sweep_deletes_expired_and_idle_sso_grants", async () => {
    const { id } = await person("sweep-grants");
    const now = Date.now();
    const row = (hash: string, last: number, expires: number) =>
      env.DB.prepare("INSERT INTO sso_grants (id_hash, client, person_id, created_at, last_used_at, expires_at) VALUES (?, 'connect', ?, ?, ?, ?)").bind(hash, id, now - DAY_MS, last, expires);
    await env.DB.batch([
      row("expired", now - 1000, now - 1),
      row("at-now", now - 1000, now),
      row("idle", now - 12 * HOUR_MS, now + DAY_MS),
      row("live", now - 12 * HOUR_MS + 1000, now + DAY_MS),
    ]);
    await sweep(env.DB, now);
    expect((await grantRows()).map((r) => r.id_hash)).toEqual(["live"]);
  });
});
