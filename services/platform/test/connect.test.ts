// Connect show settings and Servers over the ConnectAdmin binding (R52-R66,
// docs/reference/platform-api.md C8). The CONNECT binding reaches test/fakeConnect.ts, which
// records every call; CONNECT_FAKE is its control (calls, failure modes).
import { env } from "cloudflare:test";
import { afterEach, beforeAll, describe, expect, it, vi } from "vitest";
import "../src/index";
import { FOUNDING_PRODUCTS } from "../src/auth/bootstrap";
import { crewFor, crewSnapshot, CrewUnavailable } from "../src/connect/crew";
import { newId, randomToken } from "../src/lib/crypto";
import { ALL_PRODUCTS } from "../src/orgs/orgs";
import { ROUTES } from "../src/router";
import { issuePersonAccessToken } from "../src/tokens/issue";
import { loadSigningKeys } from "../src/tokens/keys";
import { PERSON_PRODUCTS, verifyAccessToken } from "../src/verify";
import { freshWho, sharedIdp, signIn } from "./fakeIdp";
import { acceptAs, call, createShowAs, expectJson, inviteAs, platformAdminActor, signInActor, smallOrg, type Actor } from "./world";

/** The guest code in every link URL the fake Connect makes (test/fakeConnect.ts, same value). */
const FAKE_LINK_CODE = "FAKECODEnotsecret0123456789abcdef";

type Call = { method: string; args: unknown[] };
type Crew = ({ person_id: string; name: string; crew_role: string | null; from_invite: string | null } | { invite_id: string; name: string; email: string | null; crew_role: string | null })[];
type PersonEntry = { person_id: string; name: string; crew_role: string | null; from_invite: string | null };
type InviteEntry = { invite_id: string; name: string; email: string | null; crew_role: string | null };

const isPerson = <T extends object>(c: T): c is T & PersonEntry => "person_id" in c;
const isInvite = <T extends object>(c: T): c is T & InviteEntry => "invite_id" in c;

async function calls(key: string): Promise<Call[]> {
  const res = await env.CONNECT_FAKE.fetch(`https://fake/calls?key=${encodeURIComponent(key)}`);
  return ((await res.json()) as { calls: Call[] }).calls;
}

async function mode(key: string, m: "ok" | "throw" | "slow" | { status: number; error: string }): Promise<void> {
  await env.CONNECT_FAKE.fetch("https://fake/mode", { method: "POST", body: JSON.stringify({ key, mode: m }) });
}

async function lastCall(key: string, method: string): Promise<Call> {
  const list = (await calls(key)).filter((c) => c.method === method);
  if (!list.length) throw new Error(`no ${method} call for ${key}`);
  return list[list.length - 1];
}

/** A person straight into D1 with a membership in `org_id` (a target only; never signs in). */
async function person(org_id: string, label: string, m: { products: string[]; shows: string[] | null; status?: string; crew_role?: string | null; person_status?: string }): Promise<string> {
  const id = newId("p");
  const now = Date.now();
  await env.DB.prepare("INSERT INTO people (id, email, name, status, created_at) VALUES (?, ?, ?, ?, ?)").bind(id, `${id}@example.com`, label, m.person_status ?? "active", now).run();
  await env.DB.prepare("INSERT INTO memberships (org_id, person_id, org_role, crew_role, products, shows, status, created_at) VALUES (?, ?, 'member', ?, ?, ?, ?, ?)")
    .bind(org_id, id, m.crew_role ?? null, JSON.stringify(m.products), m.shows === null ? null : JSON.stringify(m.shows), m.status ?? "active", now)
    .run();
  return id;
}

/** An org invite straight into D1 (a fixture only; R19 makes the real ones). Returns its id. */
async function inviteRow(
  org_id: string,
  created_by: string | null,
  f: { email?: string | null; org_role?: string; crew_role?: string | null; products: string[] | string; shows?: string[] | null | string; expires_at?: number; used_by?: string; revoked?: boolean },
): Promise<string> {
  const id = newId("i");
  const now = Date.now();
  await env.DB.prepare(
    "INSERT INTO invites (id, org_id, email, token_hash, org_role, crew_role, products, shows, expires_at, used_at, used_by, revoked_at, created_by, created_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
  )
    .bind(
      id,
      org_id,
      f.email ?? null,
      randomToken(24),
      f.org_role ?? "member",
      f.crew_role ?? null,
      typeof f.products === "string" ? f.products : JSON.stringify(f.products),
      f.shows === undefined || f.shows === null ? null : typeof f.shows === "string" ? f.shows : JSON.stringify(f.shows),
      f.expires_at ?? now + 86_400_000,
      f.used_by ? now : null,
      f.used_by ?? null,
      f.revoked ? now : null,
      created_by,
      now,
    )
    .run();
  return id;
}

/** A fresh lower-case address no other test uses. */
function freshEmail(label: string): string {
  return `${label}-${randomToken(6).toLowerCase().replace(/[^a-z0-9]/g, "x")}@example.com`;
}

/** Collects every console line (log, error, warn) into the returned list until afterEach restores them. */
function captureLogs(): string[] {
  const seen: string[] = [];
  for (const k of ["log", "error", "warn", "info", "debug"] as const) {
    vi.spyOn(console, k).mockImplementation((...a: unknown[]) => void seen.push(a.map(String).join(" ")));
  }
  return seen;
}

const SETTINGS = { region: "us-east-1", guest_slots: 5, starts_at: null, ends_at: null, ifb_duck_db: -12 };
const MEMBER = "mb_abcdefghijklmnop";
const LINK = "gl_abcdefghijklmnop";
const NODE = "abcdefghijklmnop";

/** Every org route R52-R63 on `show`, with a body and the ConnectAdmin method and arguments it must reach. */
function orgRoutes(show: string): { id: string; method: "GET" | "POST"; path: string; body?: unknown; rpc: string; args: unknown[] }[] {
  const base = `/api/org/shows/${show}/connect`;
  const role = { assigns: [{ channel: 1, talk: true, listen: true, level_db: 0, pan: 0 }], feeds: "all", ifbs: [], controller: false, all_talk: false };
  const member = { role: "talent", overrides: { assigns: [], feeds: [], ifbs: [], controller: null, all_talk: null }, tally_pin: 7 };
  return [
    { id: "R52", method: "GET", path: base, rpc: "getShow", args: [] },
    { id: "R53", method: "POST", path: `${base}/settings`, body: { enable: true, settings: SETTINGS }, rpc: "enableShow", args: [SETTINGS] },
    { id: "R53", method: "POST", path: `${base}/settings`, body: { settings: SETTINGS }, rpc: "putSettings", args: [SETTINGS] },
    { id: "R54", method: "POST", path: `${base}/channels`, body: { channels: [{ id: 1, name: "PL", color: "#ff0000" }] }, rpc: "putChannels", args: [[{ id: 1, name: "PL", color: "#ff0000" }]] },
    { id: "R55", method: "POST", path: `${base}/roles/director`, body: role, rpc: "putRole", args: [{ id: "director", ...role }] },
    { id: "R56", method: "POST", path: `${base}/members/${MEMBER}`, body: member, rpc: "putMember", args: [{ member: MEMBER, ...member }] },
    { id: "R57", method: "POST", path: `${base}/guests`, body: { name: "Guest", role: "talent" }, rpc: "addGuest", args: [{ name: "Guest", role: "talent" }] },
    { id: "R58", method: "POST", path: `${base}/guests/${MEMBER}/remove`, rpc: "removeGuest", args: [MEMBER] },
    { id: "R59", method: "POST", path: `${base}/feeds`, body: { feeds: [{ id: 1, name: "PGM", color: "#00ff00", publisher: MEMBER }] }, rpc: "putFeeds", args: [[{ id: 1, name: "PGM", color: "#00ff00", publisher: MEMBER }]] },
    { id: "R60", method: "POST", path: `${base}/ifbs`, body: { ifbs: [{ id: 1, name: "Host", talent: MEMBER }] }, rpc: "putIfbs", args: [[{ id: 1, name: "Host", talent: MEMBER }]] },
    { id: "R61", method: "POST", path: `${base}/links`, body: { member: MEMBER, expires_at: 2_000_000_000, max_uses: 3 }, rpc: "createLink", args: [{ member: MEMBER, expires_at: 2_000_000_000, max_uses: 3 }] },
    { id: "R62", method: "POST", path: `${base}/links/${LINK}/revoke`, rpc: "revokeLink", args: [LINK] },
    { id: "R63", method: "POST", path: `${base}/start`, rpc: "startShow", args: [] },
  ];
}

describe("Connect over the ConnectAdmin binding (R52-R66)", () => {
  let o: Awaited<ReturnType<typeof smallOrg>>;
  let other: Awaited<ReturnType<typeof smallOrg>>;
  let show: { id: string; name: string; slug: string };
  let pa: Actor;

  beforeAll(async () => {
    o = await smallOrg("conn");
    other = await smallOrg("conn-other");
    show = await createShowAs(o.admin, { name: "Connect show" });
    pa = await platformAdminActor("conn-pa");
  });

  // Only the console spies these tests set: test/fakeIdp.ts keeps its fetch spy for the whole file.
  afterEach(() => {
    for (const k of ["log", "error", "warn", "info", "debug"] as const) {
      const f = console[k] as unknown as { mockRestore?: () => void };
      f.mockRestore?.();
    }
  });

  it("routes_registered_with_auth_kinds", () => {
    const want: [string, string, string, string][] = [
      ["R52", "GET", "/api/org/shows/:id/connect", "org-admin"],
      ["R53", "POST", "/api/org/shows/:id/connect/settings", "org-admin"],
      ["R54", "POST", "/api/org/shows/:id/connect/channels", "org-admin"],
      ["R55", "POST", "/api/org/shows/:id/connect/roles/:role", "org-admin"],
      ["R56", "POST", "/api/org/shows/:id/connect/members/:member", "org-admin"],
      ["R57", "POST", "/api/org/shows/:id/connect/guests", "org-admin"],
      ["R58", "POST", "/api/org/shows/:id/connect/guests/:member/remove", "org-admin"],
      ["R59", "POST", "/api/org/shows/:id/connect/feeds", "org-admin"],
      ["R60", "POST", "/api/org/shows/:id/connect/ifbs", "org-admin"],
      ["R61", "POST", "/api/org/shows/:id/connect/links", "org-admin"],
      ["R62", "POST", "/api/org/shows/:id/connect/links/:link/revoke", "org-admin"],
      ["R63", "POST", "/api/org/shows/:id/connect/start", "org-admin"],
      ["R64", "GET", "/api/platform/connect/servers", "platform-admin"],
      ["R65", "POST", "/api/platform/connect/servers/:node/:action", "platform-admin"],
      ["R66", "POST", "/api/platform/connect/settings", "platform-admin"],
    ];
    for (const [id, method, pattern, auth] of want) {
      expect(ROUTES.find((r) => r.id === id), id).toMatchObject({ method, pattern, auth });
    }
  });

  it("each org route reaches its ConnectAdmin method with the body's arguments", async () => {
    for (const r of orgRoutes(show.id)) {
      const res = await call(o.admin, r.method, r.path, r.body);
      expect(res.status, `${r.id} ${r.rpc}`).toBe(200);
      const c = await lastCall(show.id, r.rpc);
      expect(c.args.slice(3), `${r.id} ${r.rpc}`).toEqual(r.args);
    }
  });

  it("answers wrap Connect's value", async () => {
    const got = await expectJson<{ connect: { enabled: boolean } }>(await call(o.admin, "GET", `/api/org/shows/${show.id}/connect`), 200);
    expect(got.connect.enabled).toBe(true);
    const link = await expectJson<{ link: { id: string; url: string } }>(await call(o.admin, "POST", `/api/org/shows/${show.id}/connect/links`, { member: MEMBER, expires_at: 2_000_000_000, max_uses: 1 }), 200);
    expect(link.link).toEqual({ id: LINK, url: `https://connect.test/j#${FAKE_LINK_CODE}` });
  });

  it("member_gets_403_admin_gets_200", async () => {
    const before = (await calls(show.id)).length;
    for (const r of orgRoutes(show.id)) {
      expect(await expectJson(await call(o.member, r.method, r.path, r.body), 403), r.id).toEqual({ error: "admin-only" });
    }
    expect((await calls(show.id)).length).toBe(before);
    expect((await call(o.admin, "GET", `/api/org/shows/${show.id}/connect`)).status).toBe(200);
    expect((await call(o.owner, "GET", `/api/org/shows/${show.id}/connect`)).status).toBe(200);
  });

  it("other_org_show_404_and_never_calls_connect", async () => {
    const theirs = await createShowAs(other.admin, { name: "Their show" });
    for (const r of orgRoutes(theirs.id)) {
      const res = await call(o.owner, r.method, r.path, r.body);
      expect(res.status, r.id).toBe(404);
      const text = await res.text();
      expect(text).not.toContain(theirs.name);
      expect(text).not.toContain(theirs.slug);
    }
    // Unknown and malformed show ids: 404 too.
    for (const id of ["s_AAAAAAAAAAAAAAAA", "nope"]) expect((await call(o.owner, "GET", `/api/org/shows/${id}/connect`)).status).toBe(404);
    expect(await calls(theirs.id)).toEqual([]);
    expect(await calls("s_AAAAAAAAAAAAAAAA")).toEqual([]);
  });

  it("malformed path ids are 404 and never reach Connect", async () => {
    const s = await createShowAs(o.owner, { name: "Path ids" });
    const base = `/api/org/shows/${s.id}/connect`;
    for (const path of [`${base}/roles/boss`, `${base}/members/mb_x`, `${base}/guests/nobody/remove`, `${base}/links/gl_short/revoke`]) {
      expect((await call(o.owner, "POST", path, {})).status, path).toBe(404);
    }
    expect(await calls(s.id)).toEqual([]);
    for (const path of ["/api/platform/connect/servers/abcdefghijklmnop/explode", "/api/platform/connect/servers/BAD/start"]) {
      expect((await call(pa, "POST", path, {})).status, path).toBe(404);
    }
  });

  it("caller_context_from_session", async () => {
    await call(o.admin, "GET", `/api/org/shows/${show.id}/connect`);
    let c = await lastCall(show.id, "getShow");
    expect(c.args[0]).toEqual({ person_id: o.admin.person_id, org_id: o.org_id, org_role: "admin", platform_roles: [], acting: false });
    expect(c.args[1]).toEqual({ id: show.id, org_id: o.org_id, name: show.name, slug: show.slug, archived: false });
    await call(o.owner, "GET", `/api/org/shows/${show.id}/connect`);
    c = await lastCall(show.id, "getShow");
    expect(c.args[0]).toMatchObject({ person_id: o.owner.person_id, org_role: "owner", acting: false });
  });

  it("acting_admin_audited_as_platform", async () => {
    await expectJson(await call(pa, "POST", "/api/platform/act-as", { org_id: o.org_id }), 200);
    try {
      expect((await call(pa, "POST", `/api/org/shows/${show.id}/connect/channels`, { channels: [] })).status).toBe(200);
      const c = await lastCall(show.id, "putChannels");
      expect(c.args[0]).toEqual({ person_id: pa.person_id, org_id: o.org_id, org_role: "admin", platform_roles: ["platform_admin"], acting: true });
      const row = await env.DB.prepare("SELECT actor_kind, actor_id, target, outcome FROM audit WHERE org_id = ? AND action = 'connect.channels' ORDER BY id DESC").bind(o.org_id).first();
      expect(row).toEqual({ actor_kind: "platform", actor_id: pa.person_id, target: show.id, outcome: "ok" });
      // Support never mints a guest link (a bearer credential), as with join codes and enrolment tokens.
      const links = (await calls(show.id)).filter((c) => c.method === "createLink").length;
      expect(await expectJson(await call(pa, "POST", `/api/org/shows/${show.id}/connect/links`, { member: MEMBER, expires_at: 2_000_000_000, max_uses: 1 }), 403)).toEqual({ error: "acting-not-allowed" });
      expect((await calls(show.id)).filter((c) => c.method === "createLink").length).toBe(links);
    } finally {
      await call(pa, "POST", "/api/platform/act-as/stop");
    }
  });

  it("every org POST is audited connect.<what> with the show as target", async () => {
    const s = await createShowAs(o.owner, { name: "Audited" });
    const want: Record<string, string> = {
      enableShow: "connect.enable",
      putSettings: "connect.settings",
      putChannels: "connect.channels",
      putRole: "connect.role",
      putMember: "connect.member",
      addGuest: "connect.guest.add",
      removeGuest: "connect.guest.remove",
      putFeeds: "connect.feeds",
      putIfbs: "connect.ifbs",
      createLink: "connect.link.create",
      revokeLink: "connect.link.revoke",
      startShow: "connect.start",
    };
    for (const r of orgRoutes(s.id).filter((x) => x.method === "POST")) {
      expect((await call(o.owner, r.method, r.path, r.body)).status).toBe(200);
      const row = await env.DB.prepare("SELECT actor_kind, actor_id, target, outcome FROM audit WHERE org_id = ? AND action = ? ORDER BY id DESC").bind(o.org_id, want[r.rpc]).first();
      expect(row, r.rpc).toEqual({ actor_kind: "person", actor_id: o.owner.person_id, target: s.id, outcome: "ok" });
    }
    // GET is not audited.
    const n = await env.DB.prepare("SELECT COUNT(*) AS n FROM audit WHERE target = ? AND action LIKE 'connect.%'").bind(s.id).first<number>("n");
    expect(n).toBe(12);
  });

  it("Connect's refusals keep their status; a refused POST is audited failed", async () => {
    const s = await createShowAs(o.admin, { name: "Refused" });
    await mode(s.id, { status: 409, error: "crew_too_large" });
    expect(await expectJson(await call(o.admin, "POST", `/api/org/shows/${s.id}/connect/channels`, { channels: [] }), 409)).toEqual({ error: "crew_too_large" });
    expect(await env.DB.prepare("SELECT outcome, detail FROM audit WHERE target = ? AND action = 'connect.channels'").bind(s.id).first()).toEqual({ outcome: "failed", detail: "crew_too_large" });
    // A status outside the contract is not passed through.
    await mode(s.id, { status: 500, error: "boom" });
    expect(await expectJson(await call(o.admin, "GET", `/api/org/shows/${s.id}/connect`), 503)).toEqual({ error: "connect-unavailable" });
  });

  it("bad bodies are 400 and never reach Connect", async () => {
    const s = await createShowAs(o.admin, { name: "Bad bodies" });
    const base = `/api/org/shows/${s.id}/connect`;
    for (const [path, body] of [
      [`${base}/settings`, { enable: true }],
      [`${base}/settings`, { enable: "yes", settings: SETTINGS }],
      [`${base}/channels`, { channels: "all" }],
      [`${base}/feeds`, {}],
      [`${base}/ifbs`, { ifbs: {} }],
    ] as [string, unknown][]) {
      expect((await call(o.admin, "POST", path, body)).status, path).toBe(400);
    }
    expect(await calls(s.id)).toEqual([]);
  });

  it("crew_is_connect_product_and_allow_list", async () => {
    const s = await createShowAs(o.admin, { name: "Crew show" });
    const elsewhere = await createShowAs(o.admin, { name: "Elsewhere" });
    const none = await person(o.org_id, "No product", { products: ["pro"], shows: null });
    const notHere = await person(o.org_id, "Not here", { products: ["connect"], shows: [elsewhere.id] });
    const every = await person(o.org_id, "Every show", { products: ["pro", "connect"], shows: null, crew_role: "a1" });
    const listed = await person(o.org_id, "Listed", { products: ["connect"], shows: [elsewhere.id, s.id], crew_role: "td" });
    // A products value that is a bare string, not an array, never counts.
    const scalar = await person(o.org_id, "Scalar", { products: ["connect"], shows: null });
    await env.DB.prepare("UPDATE memberships SET products = '\"connect\"' WHERE person_id = ?").bind(scalar).run();
    const crew = (await crewFor(env.DB, o.org_id, s.id, Date.now())).filter(isPerson);
    const four = new Set([none, notHere, every, listed, scalar]);
    expect(crew.filter((c) => four.has(c.person_id))).toEqual([
      { person_id: every, name: "Every show", crew_role: "a1", from_invite: null },
      { person_id: listed, name: "Listed", crew_role: "td", from_invite: null },
    ]);
    // The org's owner holds every product (connect included) on every show; the admin and the
    // member were invited with pro only.
    expect(crew.map((c) => c.person_id)).toContain(o.owner.person_id);
    expect(crew.map((c) => c.person_id)).not.toContain(o.admin.person_id);
    // R52 passes exactly that crew.
    await call(o.admin, "GET", `/api/org/shows/${s.id}/connect`);
    expect(((await lastCall(s.id, "getShow")).args[2] as Crew).filter(isPerson)).toEqual(crew);
  });

  it("crew_excludes_suspended", async () => {
    const s = await createShowAs(o.admin, { name: "Suspended crew" });
    const susp = await person(o.org_id, "Suspended member", { products: ["connect"], shows: null, status: "suspended" });
    const gone = await person(o.org_id, "Suspended person", { products: ["connect"], shows: null, person_status: "suspended" });
    const ok = await person(o.org_id, "Active", { products: ["connect"], shows: null });
    const ids = (await crewFor(env.DB, o.org_id, s.id, Date.now())).filter(isPerson).map((c) => c.person_id);
    expect(ids).toContain(ok);
    expect(ids).not.toContain(susp);
    expect(ids).not.toContain(gone);
    // Another org's people are never crew.
    expect(ids).not.toContain(other.owner.person_id);
  });

  it("crew fails closed: a show outside the org, an unreadable membership or a suspended org never yields a crew", async () => {
    const theirs = await createShowAs(other.admin, { name: "Not ours" });
    await expect(crewFor(env.DB, o.org_id, theirs.id, Date.now())).rejects.toThrow();
    const org = await smallOrg("conn-broken");
    const s = await createShowAs(org.admin, { name: "Broken" });
    const p = await person(org.org_id, "Broken row", { products: ["connect"], shows: null });
    await env.DB.prepare("UPDATE memberships SET products = 'not json' WHERE org_id = ? AND person_id = ?").bind(org.org_id, p).run();
    await expect(crewFor(env.DB, org.org_id, s.id, Date.now())).rejects.toThrow();
    // The route answers an error and never calls Connect with a partial crew.
    expect((await call(org.admin, "GET", `/api/org/shows/${s.id}/connect`)).status).toBe(500);
    expect((await call(org.admin, "POST", `/api/org/shows/${s.id}`, { name: "Broken again" })).status).toBe(200);
    await new Promise((r) => setTimeout(r, 200));
    expect(await calls(s.id)).toEqual([]);
    await env.DB.prepare("UPDATE memberships SET products = '[\"connect\"]' WHERE org_id = ? AND person_id = ?").bind(org.org_id, p).run();
    await env.DB.prepare("UPDATE orgs SET status = 'suspended' WHERE id = ?").bind(org.org_id).run();
    await expect(crewFor(env.DB, org.org_id, s.id, Date.now())).rejects.toThrow();
  });

  it("binding_down_503_connect_unavailable", async () => {
    const s = await createShowAs(other.admin, { name: "Down" });
    await mode(s.id, "throw");
    for (const r of orgRoutes(s.id)) {
      expect(await expectJson(await call(other.admin, r.method, r.path, r.body), 503), r.id).toEqual({ error: "connect-unavailable" });
    }
    expect(await env.DB.prepare("SELECT outcome, detail FROM audit WHERE target = ? AND action = 'connect.channels'").bind(s.id).first()).toEqual({ outcome: "failed", detail: "connect-unavailable" });
  });

  it("link_url_not_in_audit_or_logs", async () => {
    const s = await createShowAs(o.admin, { name: "Links" });
    const seen: string[] = [];
    for (const k of ["log", "error", "warn", "info", "debug"] as const) {
      vi.spyOn(console, k).mockImplementation((...a: unknown[]) => void seen.push(a.map(String).join(" ")));
    }
    const res = await call(o.admin, "POST", `/api/org/shows/${s.id}/connect/links`, { member: MEMBER, expires_at: 2_000_000_000, max_uses: 2 });
    expect(await res.text()).toContain(FAKE_LINK_CODE);
    const { results } = await env.DB.prepare("SELECT * FROM audit WHERE org_id = ?").bind(o.org_id).all();
    expect(JSON.stringify(results)).not.toContain(FAKE_LINK_CODE);
    expect(JSON.stringify(results)).not.toContain("connect.test/j");
    expect(seen.join("\n")).not.toContain(FAKE_LINK_CODE);
    const row = await env.DB.prepare("SELECT target, detail FROM audit WHERE action = 'connect.link.create' AND target = ?").bind(s.id).first();
    expect(row).toEqual({ target: s.id, detail: MEMBER });
  });

  it("membership_change_syncs_connect_best_effort", async () => {
    const org = await smallOrg("conn-sync");
    const s = await createShowAs(org.admin, { name: "Sync" });
    const p = await person(org.org_id, "Leaving", { products: ["connect"], shows: null });
    // Connect healthy: R16 taking connect away syncs the show with the reconciled crew.
    const q = await person(org.org_id, "Staying", { products: ["connect"], shows: null });
    expect((await call(org.admin, "POST", `/api/org/people/${q}`, { crew_role: "td" })).status).toBe(200);
    await vi.waitFor(async () => {
      const c = await lastCall(s.id, "syncCrew");
      expect((c.args[2] as Crew).filter(isPerson).find((x) => x.person_id === q)).toEqual({ person_id: q, name: "Staying", crew_role: "td", from_invite: null });
    });
    // Connect down: the platform change still lands, and the failure is logged.
    const errors: string[] = [];
    vi.spyOn(console, "error").mockImplementation((...a: unknown[]) => void errors.push(a.map(String).join(" ")));
    vi.spyOn(console, "log").mockImplementation((...a: unknown[]) => void errors.push(a.map(String).join(" ")));
    await mode(s.id, "throw");
    expect((await call(org.admin, "POST", `/api/org/people/${p}/remove`)).status).toBe(200);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM memberships WHERE org_id = ? AND person_id = ?").bind(org.org_id, p).first("n")).toBe(0);
    await vi.waitFor(() => expect(errors.join("\n")).toContain("connect-sync-failed"));
    // The next Manage call passes the reconciled crew.
    await mode(s.id, "ok");
    expect((await call(org.admin, "GET", `/api/org/shows/${s.id}/connect`)).status).toBe(200);
    const crew = (await lastCall(s.id, "getShow")).args[2] as Crew;
    expect(crew.filter(isPerson).map((c) => c.person_id)).not.toContain(p);
    expect(crew.filter(isPerson).map((c) => c.person_id)).toContain(q);
  });

  it("join-request approval and removal sync every show of the org", async () => {
    const org = await smallOrg("conn-sync-all");
    const s1 = await createShowAs(org.admin, { name: "One" });
    const s2 = await createShowAs(org.admin, { name: "Two" });
    const p = await person(org.org_id, "Removed", { products: ["connect"], shows: [s2.id] });
    expect((await call(org.admin, "POST", `/api/org/people/${p}/remove`)).status).toBe(200);
    await vi.waitFor(async () => {
      for (const s of [s1, s2]) expect((await calls(s.id)).some((c) => c.method === "syncCrew")).toBe(true);
    });
    for (const s of [s1, s2]) {
      const c = await lastCall(s.id, "syncCrew");
      expect((c.args[2] as Crew).filter(isPerson).map((x) => x.person_id)).not.toContain(p);
      expect(c.args[0]).toMatchObject({ person_id: org.admin.person_id, org_id: org.org_id, org_role: "admin" });
    }
  });

  it("show_rename_and_archive_sync", async () => {
    const s = await createShowAs(other.owner, { name: "Before" });
    expect((await call(other.owner, "POST", `/api/org/shows/${s.id}`, { name: "After" })).status).toBe(200);
    await vi.waitFor(async () => expect(((await lastCall(s.id, "syncCrew")).args[1] as { name: string }).name).toBe("After"));
    expect((await call(other.owner, "POST", `/api/org/shows/${s.id}`, { archived: true })).status).toBe(200);
    await vi.waitFor(async () => expect((await lastCall(s.id, "syncCrew")).args[1]).toEqual({ id: s.id, org_id: other.org_id, name: "After", slug: s.slug, archived: true }));
    // A refused show change syncs nothing.
    const n = (await calls(s.id)).length;
    expect((await call(other.owner, "POST", `/api/org/shows/${s.id}`, { slug: "x" })).status).toBe(400);
    await new Promise((r) => setTimeout(r, 200));
    expect((await calls(s.id)).length).toBe(n);
  });

  it("a slow Connect does not hold the platform write; the sync times out and is logged", async () => {
    const s = await createShowAs(other.owner, { name: "Slow" });
    const logs: string[] = [];
    vi.spyOn(console, "error").mockImplementation((...a: unknown[]) => void logs.push(a.map(String).join(" ")));
    vi.spyOn(console, "log").mockImplementation((...a: unknown[]) => void logs.push(a.map(String).join(" ")));
    await mode(s.id, "slow");
    const t0 = Date.now();
    expect((await call(other.owner, "POST", `/api/org/shows/${s.id}`, { name: "Slower" })).status).toBe(200);
    expect(Date.now() - t0).toBeLessThan(2000);
    await vi.waitFor(() => expect(logs.join("\n")).toMatch(/connect-sync-failed.*timeout/), { timeout: 6000 });
    await mode(s.id, "ok");
  }, 15_000);

  it("servers_answer_names_each_show_and_its_org", async () => {
    const pa2 = await platformAdminActor("conn-pa-names");
    const node = (shows: string[], unplaced: string[]) => ({
      id: NODE, region: "us-east-1", name: "n-x", instance_id: null, state: "running", state_since: 0, keep_on: false, flag: null, public_ip: null,
      shows: shows.map((s) => ({ show: s, reserved: 5, sessions: 2 })), unplaced_sessions: unplaced.map((s) => ({ show: s, sessions: 1 })),
      slots: { used: 5, place_limit: 140, cap: 200 }, health: { last_report_age_s: 5, overruns_per_min: 0, cpu: 0.1 }, hours_month: 1, cost_month_usd: null,
    });
    const otherShow = await createShowAs(other.admin, { name: "Other org show" });
    await env.CONNECT_FAKE.fetch("https://fake/nodes", { method: "POST", body: JSON.stringify({ key: pa2.person_id, nodes: [node([show.id, "s_GONEGONEGONEGONE"], [otherShow.id])] }) });
    const body = await expectJson<{ servers: unknown; shows: Record<string, { name: string; org: string }> }>(await call(pa2, "GET", "/api/platform/connect/servers"), 200);
    expect(body.shows).toEqual({ [show.id]: { name: "Connect show", org: o.name }, [otherShow.id]: { name: "Other org show", org: other.name } });
    // Never for anyone but a platform admin (the route's own guard).
    expect((await call(o.owner, "GET", "/api/platform/connect/servers")).status).toBe(403);
  });

  it("servers_routes_platform_admin_only", async () => {
    for (const actor of [o.owner, o.admin, o.member]) {
      expect(await expectJson(await call(actor, "GET", "/api/platform/connect/servers"), 403)).toEqual({ error: "platform-admin-only" });
      expect((await call(actor, "POST", `/api/platform/connect/servers/${NODE}/start`)).status).toBe(403);
      expect((await call(actor, "POST", "/api/platform/connect/settings", { max_nodes: 2 })).status).toBe(403);
    }
    for (const actor of [o.owner, o.admin, o.member]) expect(await calls(actor.person_id)).toEqual([]);
    const servers = await expectJson<{ servers: { nodes: unknown[] }; shows: unknown }>(await call(pa, "GET", "/api/platform/connect/servers"), 200);
    expect(servers.servers.nodes).toEqual([]);
    expect(servers.shows).toEqual({});
    const c = await lastCall(pa.person_id, "listNodes");
    expect(c.args[0]).toMatchObject({ person_id: pa.person_id, platform_roles: ["platform_admin"], acting: false });
    expect(await expectJson(await call(pa, "POST", `/api/platform/connect/servers/${NODE}/keep_on`), 200)).toEqual({ node: { state: "starting" } });
    expect((await lastCall(pa.person_id, "nodeAction")).args.slice(1)).toEqual([NODE, "keep_on"]);
    expect(await expectJson(await call(pa, "POST", "/api/platform/connect/settings", { max_nodes: 4, spare_per_region: 0 }), 200)).toEqual({
      settings: { max_nodes: 4, capacity: null, spare_per_region: 0 },
    });
    expect((await lastCall(pa.person_id, "putFleetSettings")).args[1]).toEqual({ max_nodes: 4, spare_per_region: 0 });
    const rows = (await env.DB.prepare("SELECT org_id, actor_kind, actor_id, action, target, detail FROM audit WHERE actor_id = ? AND org_id IS NULL AND action LIKE 'connect.%' ORDER BY id").bind(pa.person_id).all()).results;
    expect(rows).toEqual([
      { org_id: null, actor_kind: "platform", actor_id: pa.person_id, action: "connect.node", target: NODE, detail: "keep_on" },
      { org_id: null, actor_kind: "platform", actor_id: pa.person_id, action: "connect.fleet", target: null, detail: "max_nodes,spare_per_region" },
    ]);
    // A platform caller carries no org: a placeholder id with the lowest role, so no org method could accept it.
    expect(c.args[0]).toEqual({ person_id: pa.person_id, org_id: "o_platform00000000", org_role: "member", platform_roles: ["platform_admin"], acting: false });
  });

  it("person_products_accept_connect", async () => {
    expect(PERSON_PRODUCTS).toContain("connect");
    expect(ALL_PRODUCTS).toContain("connect");
    const p = await person(o.org_id, "Gets connect", { products: ["pro"], shows: null });
    const body = await expectJson<{ person: { products: string[] } }>(await call(o.admin, "POST", `/api/org/people/${p}`, { products: ["connect", "pro"] }), 200);
    expect(body.person.products).toEqual(["pro", "connect"]);
    const k = await loadSigningKeys(env);
    if (!k) throw new Error("no keys");
    const nowS = Math.floor(Date.now() / 1000);
    const { token } = await issuePersonAccessToken(k, { person_id: "p_DDDDDDDDDDDDDDDD", org_id: "o_BBBBBBBBBBBBBBBB", products: ["connect"], roles: ["member"], shows: "*" }, nowS);
    const claims = await verifyAccessToken(token, { jwks: k.jwks(Date.now()), issuer: "https://manage.corevideo.io", nowS });
    expect(claims.product).toEqual(["connect"]);
  });

  it("founding_products_include_connect", () => {
    expect(FOUNDING_PRODUCTS).toEqual(["pro", "edge", "volt", "connect"]);
    expect([...ALL_PRODUCTS]).toEqual(["pro", "edge", "volt", "connect"]);
  });
});

describe("Connect crew with invites and sync after accept (C8)", () => {
  afterEach(() => {
    for (const k of ["log", "error", "warn", "info", "debug"] as const) {
      const f = console[k] as unknown as { mockRestore?: () => void };
      f.mockRestore?.();
    }
  });

  it("crew_lists_open_connect_invites_for_the_show", async () => {
    const o = await smallOrg("crew-inv");
    const s = await createShowAs(o.admin, { name: "Invited show" });
    const elsewhere = await createShowAs(o.admin, { name: "Other show" });
    const x = freshEmail("x");
    const used = await signInActor("crew-inv-used");
    const byOwner = o.owner.person_id;
    // A second owner who makes an owner invite, then is demoted (straight in D1, so the invite
    // stays unrevoked and only orgInviteOk drops it).
    const demoted = await person(o.org_id, "Demoted owner", { products: ["pro"], shows: null });
    await env.DB.prepare("UPDATE memberships SET org_role = 'owner' WHERE org_id = ? AND person_id = ?").bind(o.org_id, demoted).run();
    const first = await inviteRow(o.org_id, byOwner, { email: ` ${x.toUpperCase()} `, crew_role: "a1", products: ["pro", "connect"], shows: [s.id] });
    const linkOnly = await inviteRow(o.org_id, byOwner, { products: ["connect"], shows: null });
    await inviteRow(o.org_id, byOwner, { email: freshEmail("pro"), products: ["pro"], shows: null });
    await inviteRow(o.org_id, byOwner, { email: freshEmail("revoked"), products: ["connect"], revoked: true });
    await inviteRow(o.org_id, byOwner, { email: freshEmail("expired"), products: ["connect"], expires_at: Date.now() - 1000 });
    await inviteRow(o.org_id, byOwner, { email: freshEmail("used"), products: ["connect"], used_by: used.person_id });
    await inviteRow(o.org_id, byOwner, { email: freshEmail("elsewhere"), products: ["connect"], shows: [elsewhere.id] });
    await inviteRow(o.org_id, demoted, { email: freshEmail("lapsed"), org_role: "owner", products: ["connect"] });
    await env.DB.prepare("UPDATE memberships SET org_role = 'member' WHERE org_id = ? AND person_id = ?").bind(o.org_id, demoted).run();

    const crew = await crewFor(env.DB, o.org_id, s.id, Date.now());
    expect(crew.filter(isInvite)).toEqual([
      { invite_id: first, name: x, email: x, crew_role: "a1" },
      { invite_id: linkOnly, name: "Invite link", email: null, crew_role: null },
    ]);
    // People first, then invites.
    const kinds = crew.map((c) => (isPerson(c) ? "person" : "invite"));
    expect(kinds.indexOf("invite")).toBeGreaterThan(kinds.lastIndexOf("person"));
    // R52 sends exactly that list.
    await call(o.admin, "GET", `/api/org/shows/${s.id}/connect`);
    expect((await lastCall(s.id, "getShow")).args[2]).toEqual(crew);
    // An expired invite leaves the list as time passes.
    const later = await crewFor(env.DB, o.org_id, s.id, Date.now() + 2 * 86_400_000);
    expect(later.filter(isInvite)).toEqual([]);
  });

  it("crew_sends_one_invite_per_email", async () => {
    // Two open invites with one email (older rows; R19 now refuses a second): only the oldest is
    // sent, since Connect refuses the list otherwise.
    const o = await smallOrg("crew-dup");
    const s = await createShowAs(o.admin, { name: "Dup show" });
    const x = freshEmail("dup");
    const older = await inviteRow(o.org_id, o.owner.person_id, { email: x, products: ["connect"] });
    await new Promise((r) => setTimeout(r, 5));
    await inviteRow(o.org_id, o.owner.person_id, { email: x, products: ["connect"] });
    expect((await crewFor(env.DB, o.org_id, s.id, Date.now())).filter(isInvite).map((c) => c.invite_id)).toEqual([older]);
    expect((await call(o.admin, "GET", `/api/org/shows/${s.id}/connect`)).status).toBe(200);
  });

  it("crew_names_the_accepted_invite_as_from_invite", async () => {
    const o = await smallOrg("crew-from");
    const s = await createShowAs(o.admin, { name: "From show" });
    const inv = await inviteAs(o.admin, { org_role: "member", crew_role: "gfx", products: ["connect"], shows: [s.id] });
    expect((await crewFor(env.DB, o.org_id, s.id, Date.now())).filter(isInvite).map((c) => c.invite_id)).toEqual([inv.id]);
    const p = await signInActor("crew-from-p");
    await acceptAs(p, inv.token);
    const crew = await crewFor(env.DB, o.org_id, s.id, Date.now());
    expect(crew.filter(isPerson).find((c) => c.person_id === p.person_id)).toEqual({ person_id: p.person_id, name: "crew-from-p", crew_role: "gfx", from_invite: inv.id });
    expect(crew.filter(isInvite).map((c) => c.invite_id)).not.toContain(inv.id);
    // The owner and admin joined without a connect invite of their own: the owner's from_invite is null.
    expect(crew.filter(isPerson).find((c) => c.person_id === o.owner.person_id)?.from_invite).toBeNull();
  });

  it("crew_unreadable_invite_shows_fails_closed", async () => {
    const o = await smallOrg("crew-badinv");
    const s = await createShowAs(o.admin, { name: "Bad invite" });
    const id = await inviteRow(o.org_id, o.owner.person_id, { email: freshEmail("bad"), products: ["connect"], shows: "not json" });
    await expect(crewFor(env.DB, o.org_id, s.id, Date.now())).rejects.toBeInstanceOf(CrewUnavailable);
    expect((await call(o.admin, "GET", `/api/org/shows/${s.id}/connect`)).status).toBe(500);
    await env.DB.prepare("UPDATE invites SET shows = NULL, products = 'not json' WHERE id = ?").bind(id).run();
    await expect(crewFor(env.DB, o.org_id, s.id, Date.now())).rejects.toThrow();
    expect(await calls(s.id)).toEqual([]);
  });

  it("crew_snapshot_reads_memberships_and_invites_in_one_batch", async () => {
    // Review Focus 6: an accept or revoke racing a snapshot must never be read half before and half
    // after. Every statement of the snapshot goes through one db.batch, and nothing else is read.
    const o = await smallOrg("crew-batch");
    await createShowAs(o.admin, { name: "Batch show" });
    const seen: string[] = [];
    const db = new Proxy(env.DB, {
      get(target, prop) {
        const v = Reflect.get(target, prop) as unknown;
        if (prop === "batch") return (stmts: D1PreparedStatement[]) => (seen.push(`batch:${stmts.length}`), target.batch(stmts));
        if (prop === "prepare") return (sql: string) => {
          const stmt = target.prepare(sql);
          return new Proxy(stmt, {
            get(st, k) {
              const f = Reflect.get(st, k) as unknown;
              if (k === "first" || k === "all" || k === "run" || k === "raw") return (...a: unknown[]) => (seen.push(`direct:${String(k)}`), (f as (...x: unknown[]) => unknown).apply(st, a));
              if (k === "bind") return (...a: unknown[]) => {
                const bound = (f as (...x: unknown[]) => D1PreparedStatement).apply(st, a);
                return new Proxy(bound, {
                  get(b, kk) {
                    const g = Reflect.get(b, kk) as unknown;
                    if (kk === "first" || kk === "all" || kk === "run" || kk === "raw") return (...x: unknown[]) => (seen.push(`direct:${String(kk)}`), (g as (...y: unknown[]) => unknown).apply(b, x));
                    return typeof g === "function" ? (g as (...y: unknown[]) => unknown).bind(b) : g;
                  },
                });
              };
              return typeof f === "function" ? (f as (...x: unknown[]) => unknown).bind(st) : f;
            },
          });
        };
        return typeof v === "function" ? (v as (...x: unknown[]) => unknown).bind(target) : v;
      },
    });
    const snap = await crewSnapshot(db, o.org_id, Date.now());
    expect(snap.members.length).toBeGreaterThan(0);
    expect(seen).toEqual(["batch:4"]);
  });

  it("concurrent_accept_and_revoke_only_one_wins", async () => {
    for (let round = 0; round < 3; round++) {
      const o = await smallOrg(`crew-race${round}`);
      const s = await createShowAs(o.admin, { name: "Race show" });
      const inv = await inviteAs(o.admin, { org_role: "member", products: ["connect"], shows: [s.id] });
      const p = await signInActor(`crew-race-p${round}`);
      await Promise.all([call(p, "POST", "/api/invites/accept", { token: inv.token }), call(o.admin, "POST", `/api/org/invites/${inv.id}/revoke`)]);
      const row = await env.DB.prepare("SELECT used_by, revoked_at FROM invites WHERE id = ?").bind(inv.id).first<{ used_by: string | null; revoked_at: number | null }>();
      const member = await env.DB.prepare("SELECT COUNT(*) AS n FROM memberships WHERE org_id = ? AND person_id = ?").bind(o.org_id, p.person_id).first<number>("n");
      const crew = await crewFor(env.DB, o.org_id, s.id, Date.now());
      expect(crew.filter(isInvite).map((c) => c.invite_id)).not.toContain(inv.id);
      const mine = crew.filter(isPerson).find((c) => c.person_id === p.person_id);
      if (row?.used_by === p.person_id) {
        expect(row.revoked_at).toBeNull();
        expect(member).toBe(1);
        expect(mine?.from_invite).toBe(inv.id);
      } else {
        expect(row?.used_by).toBeNull();
        expect(row?.revoked_at).not.toBeNull();
        expect(member).toBe(0);
        expect(mine).toBeUndefined();
      }
    }
  });

  it("accept_syncs_invite_shows_as_its_creator", async () => {
    const o = await smallOrg("acc-creator");
    const s = await createShowAs(o.admin, { name: "Accept show" });
    const other = await createShowAs(o.admin, { name: "Not on the invite" });
    const inv = await inviteAs(o.admin, { org_role: "member", crew_role: "a1", products: ["connect"], shows: [s.id] });
    const p = await signInActor("acc-creator-p");
    await acceptAs(p, inv.token);
    await vi.waitFor(async () => {
      const c = await lastCall(s.id, "syncCrew");
      expect(c.args[0]).toEqual({ person_id: o.admin.person_id, org_id: o.org_id, org_role: "admin", platform_roles: [], acting: false });
      expect((c.args[2] as Crew).filter(isPerson).find((x) => x.person_id === p.person_id)).toEqual({ person_id: p.person_id, name: "acc-creator-p", crew_role: "a1", from_invite: inv.id });
    });
    expect((await calls(other.id)).some((c) => c.method === "syncCrew")).toBe(false);
    // The accept itself is audited as the person who accepted.
    const row = await env.DB.prepare("SELECT actor_id FROM audit WHERE org_id = ? AND action = 'invite.accept' AND target = ?").bind(o.org_id, inv.id).first<string>("actor_id");
    expect(row).toBe(p.person_id);
  });

  it("accept_syncs_as_oldest_owner_when_creator_lost_standing", async () => {
    const o = await smallOrg("acc-lost");
    const s = await createShowAs(o.admin, { name: "Lost standing" });
    const inv = await inviteAs(o.admin, { org_role: "member", products: ["connect"], shows: null });
    // Straight in D1, so the invite stays open (R16 would revoke it with the demotion).
    await env.DB.prepare("UPDATE memberships SET org_role = 'member' WHERE org_id = ? AND person_id = ?").bind(o.org_id, o.admin.person_id).run();
    // A newer owner does not become the caller: the oldest active owner does.
    const newer = await person(o.org_id, "Newer owner", { products: ["pro"], shows: null });
    await env.DB.prepare("UPDATE memberships SET org_role = 'owner' WHERE org_id = ? AND person_id = ?").bind(o.org_id, newer).run();
    const p = await signInActor("acc-lost-p");
    await acceptAs(p, inv.token);
    await vi.waitFor(async () => expect((await lastCall(s.id, "syncCrew")).args[0]).toEqual({ person_id: o.owner.person_id, org_id: o.org_id, org_role: "owner", platform_roles: [], acting: false }));
  });

  it("accept_syncs_when_creator_is_support", async () => {
    const o = await smallOrg("acc-support");
    const s = await createShowAs(o.admin, { name: "Support invite" });
    const pa = await platformAdminActor("acc-support-pa");
    await expectJson(await call(pa, "POST", "/api/platform/act-as", { org_id: o.org_id }), 200);
    let inv: { id: string; token: string };
    try {
      inv = await inviteAs(pa, { org_role: "member", products: ["connect"], shows: [s.id] });
    } finally {
      await call(pa, "POST", "/api/platform/act-as/stop");
    }
    const p = await signInActor("acc-support-p");
    await acceptAs(p, inv.token);
    await vi.waitFor(async () => {
      const c = await lastCall(s.id, "syncCrew");
      expect(c.args[0]).toEqual({ person_id: o.owner.person_id, org_id: o.org_id, org_role: "owner", platform_roles: [], acting: false });
      expect((c.args[2] as Crew).filter(isPerson).map((x) => x.person_id)).toContain(p.person_id);
    });
  });

  it("accept_skips_sync_only_without_an_active_owner", async () => {
    const o = await smallOrg("acc-noowner");
    const s = await createShowAs(o.admin, { name: "No owner" });
    // The creator (an admin) is suspended and the only owner too: nobody may authorise the call.
    const inv = await inviteAs(o.admin, { org_role: "member", products: ["connect"], shows: [s.id] });
    await env.DB.prepare("UPDATE memberships SET status = 'suspended' WHERE org_id = ? AND person_id IN (?, ?)").bind(o.org_id, o.owner.person_id, o.admin.person_id).run();
    const logs = captureLogs();
    const p = await signInActor("acc-noowner-p");
    await acceptAs(p, inv.token);
    await vi.waitFor(() => expect(logs.join("\n")).toContain("connect-sync-skipped"));
    await new Promise((r) => setTimeout(r, 200));
    expect((await calls(s.id)).some((c) => c.method === "syncCrew")).toBe(false);
  });

  it("from_invite_is_newest_used_invite", async () => {
    const o = await smallOrg("from-newest");
    const s = await createShowAs(o.admin, { name: "Newest" });
    const p = await signInActor("from-newest-p");
    const i1 = await inviteAs(o.admin, { org_role: "member", products: ["connect"], shows: [s.id] });
    await acceptAs(p, i1.token);
    expect((await call(o.admin, "POST", `/api/org/people/${p.person_id}/remove`)).status).toBe(200);
    await new Promise((r) => setTimeout(r, 5));
    const i2 = await inviteAs(o.admin, { org_role: "member", products: ["connect"], shows: [s.id] });
    await acceptAs(p, i2.token);
    const mine = (await crewFor(env.DB, o.org_id, s.id, Date.now())).filter(isPerson).find((c) => c.person_id === p.person_id);
    expect(mine?.from_invite).toBe(i2.id);
  });

  it("email_invite_at_sign_in_syncs_too", async () => {
    const o = await smallOrg("acc-email");
    const s = await createShowAs(o.admin, { name: "Email accept" });
    const who = freshWho("google", "acc-email-p");
    const inv = await inviteAs(o.admin, { email: who.email, org_role: "member", crew_role: "td", products: ["connect"], shows: [s.id] });
    const r = await signIn(await sharedIdp(), "google", who);
    expect(r.cookie).not.toBeNull();
    await vi.waitFor(async () => {
      const c = await lastCall(s.id, "syncCrew");
      expect(c.args[0]).toMatchObject({ person_id: o.admin.person_id, org_role: "admin" });
      const entry = (c.args[2] as Crew).filter(isPerson).find((x) => x.from_invite === inv.id);
      expect(entry).toMatchObject({ crew_role: "td", from_invite: inv.id });
    });
  });
});
