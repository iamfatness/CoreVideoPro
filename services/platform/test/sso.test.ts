// SSO for web surfaces, R67 GET /sso/authorize and its one-time codes (docs/reference/platform-api.md
// C9), plus the owner's sign-in limits on R4, R5 and R67 (2026-12-24 ruling 2: per person, with a
// per-IP flood guard of 300 a minute).
import { env } from "cloudflare:test";
import { afterEach, beforeAll, beforeEach, describe, expect, it, vi } from "vitest";
import "../src/index";
import { codeHash } from "../src/sso/authorize";
import { SSO_CLIENTS, ssoClient } from "../src/sso/clients";
import { SSO_CODE_TTL_S } from "../src/sso/ssoApi";
import { sweep } from "../src/sweep";
import { hmacHex, newId, randomToken } from "../src/lib/crypto";
import { mg } from "./helpers";
import { freshWho, me, mustSignIn, sharedIdp, signIn, type FakeIdp } from "./fakeIdp";

let idp: FakeIdp;

beforeAll(async () => {
  idp = await sharedIdp();
});

beforeEach(async () => {
  await env.DB.batch(
    ["sso_codes", "sessions", "login_states", "platform_roles", "memberships", "sign_ins", "audit", "orgs", "people"].map((t) => env.DB.prepare(`DELETE FROM ${t}`)),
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
    for (const who of people) {
      const { q, state } = query();
      const next = `/sso/authorize?${q}`;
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
    expect(sent).toBe(75);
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
