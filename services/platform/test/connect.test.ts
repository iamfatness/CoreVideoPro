// Connect show settings and Servers over the ConnectAdmin binding (R52-R66,
// docs/reference/platform-api.md C8). The CONNECT binding reaches test/fakeConnect.ts, which
// records every call; CONNECT_FAKE is its control (calls, failure modes).
import { env } from "cloudflare:test";
import { afterEach, beforeAll, describe, expect, it, vi } from "vitest";
import "../src/index";
import { FOUNDING_PRODUCTS } from "../src/auth/bootstrap";
import { crewFor, crewSnapshot, CrewUnavailable } from "../src/connect/crew";
import { newId, randomToken } from "../src/lib/crypto";
import type { OrgCtx } from "../src/orgs/guards";
import { acceptInvite, extendInvite } from "../src/orgs/invites";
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
  f: { email?: string | null; org_role?: string; crew_role?: string | null; products: string[] | string; shows?: string[] | null | string; expires_at?: number; used_by?: string; revoked?: boolean; created_at?: number },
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
      f.created_at ?? now,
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
    // Open invites come in creation order (crewSnapshot: ORDER BY created_at, id). Two rows made
    // in the same millisecond would fall back to their random ids (#1579), so the fixture gives
    // them distinct times.
    const createdAt = Date.now();
    const first = await inviteRow(o.org_id, byOwner, { email: ` ${x.toUpperCase()} `, crew_role: "a1", products: ["pro", "connect"], shows: [s.id], created_at: createdAt });
    const linkOnly = await inviteRow(o.org_id, byOwner, { products: ["connect"], shows: null, created_at: createdAt + 1 });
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

  it("crew_orders_open_invites_by_creation_then_id", async () => {
    const o = await smallOrg("crew-order");
    const s = await createShowAs(o.admin, { name: "Ordered show" });
    const at = Date.now();
    const later = await inviteRow(o.org_id, o.owner.person_id, { email: freshEmail("later"), products: ["connect"], created_at: at + 5 });
    const tieA = await inviteRow(o.org_id, o.owner.person_id, { email: freshEmail("tie"), products: ["connect"], created_at: at });
    const tieB = await inviteRow(o.org_id, o.owner.person_id, { email: freshEmail("tie"), products: ["connect"], created_at: at });
    const crew = await crewFor(env.DB, o.org_id, s.id, Date.now());
    const tied = [tieA, tieB].sort((a, b) => (a < b ? -1 : 1));
    expect(crew.filter(isInvite).map((c) => c.invite_id)).toEqual([...tied, later]);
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

describe("R68 add crew", () => {
  type Member = { member: string; kind: string; person: string | null; invite: string | null; restored_at: number | null; name: string };
  type MemberAnswer = { added: "member"; person: { person_id: string; products: string[]; shows: string[] | null; crew_role: string | null }; connect: { members: Member[] } | null };
  type InviteAnswer = { added: "invite"; invite: { id: string; email: string | null; org_role: string; crew_role: string | null; products: string[]; shows: string[] | null }; url: string | null; connect: { members: Member[]; members_total: number } | null };

  afterEach(() => {
    for (const k of ["log", "error", "warn", "info", "debug"] as const) {
      const f = console[k] as unknown as { mockRestore?: () => void };
      f.mockRestore?.();
    }
  });

  const addCrew = (as: Actor, show: string, body: unknown) => call(as, "POST", `/api/org/shows/${show}/connect/crew`, body);

  async function membership(org_id: string, person_id: string) {
    return env.DB.prepare("SELECT products, shows, crew_role, status FROM memberships WHERE org_id = ? AND person_id = ?").bind(org_id, person_id).first();
  }

  async function auditRows(org_id: string): Promise<{ action: string; actor_kind: string; target: string | null; detail: string | null }[]> {
    return (await env.DB.prepare("SELECT action, actor_kind, target, detail FROM audit WHERE org_id = ? ORDER BY id").bind(org_id).all<{ action: string; actor_kind: string; target: string | null; detail: string | null }>()).results;
  }

  /** Everything R68 could change in an org: memberships, invites and audit rows. */
  async function stateOf(org_id: string): Promise<string> {
    const m = await env.DB.prepare("SELECT * FROM memberships WHERE org_id = ? ORDER BY person_id").bind(org_id).all();
    const i = await env.DB.prepare("SELECT * FROM invites WHERE org_id = ? ORDER BY id").bind(org_id).all();
    const a = await env.DB.prepare("SELECT * FROM audit WHERE org_id = ? ORDER BY id").bind(org_id).all();
    return JSON.stringify([m.results, i.results, a.results]);
  }

  /** Stored member rows of the show in (fake) Connect now, from R52. */
  async function membersTotal(as: Actor, show: string): Promise<number> {
    return (await expectJson<{ connect: { members_total: number } }>(await call(as, "GET", `/api/org/shows/${show}/connect`), 200)).connect.members_total;
  }

  async function pad(show: string, visible: number, gone: number): Promise<void> {
    await env.CONNECT_FAKE.fetch("https://fake/pad", { method: "POST", body: JSON.stringify({ key: show, visible, gone }) });
  }

  it("r68_registered_org_admin", () => {
    expect(ROUTES.find((r) => r.id === "R68")).toMatchObject({ method: "POST", pattern: "/api/org/shows/:id/connect/crew", auth: "org-admin" });
  });

  it("existing_member_gets_show_and_connect_without_invite", async () => {
    const o = await smallOrg("r68-member");
    const s = await createShowAs(o.admin, { name: "R68 show" });
    const s2 = await createShowAs(o.admin, { name: "R68 other" });
    const m = await person(o.org_id, "Member M", { products: ["pro"], shows: [s2.id] });
    const invitesBefore = await env.DB.prepare("SELECT COUNT(*) AS n FROM invites WHERE org_id = ?").bind(o.org_id).first<number>("n");
    const got = await expectJson<MemberAnswer>(await addCrew(o.admin, s.id, { person_id: m, crew_role: "a1" }), 200);
    expect(got.added).toBe("member");
    expect(got.person).toMatchObject({ person_id: m, products: ["pro", "connect"], shows: [s2.id, s.id], crew_role: "a1" });
    expect(await membership(o.org_id, m)).toEqual({ products: '["pro","connect"]', shows: JSON.stringify([s2.id, s.id]), crew_role: "a1", status: "active" });
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM invites WHERE org_id = ?").bind(o.org_id).first<number>("n")).toBe(invitesBefore);
    const rows = (await auditRows(o.org_id)).slice(-2);
    expect(rows).toEqual([
      { action: "membership.update", actor_kind: "person", target: m, detail: "crew_role,products,shows" },
      { action: "connect.crew.add", actor_kind: "person", target: s.id, detail: `member:${m}` },
    ]);
    expect(got.connect?.members.find((x) => x.person === m)).toMatchObject({ kind: "person", person: m, name: "Member M" });
  });

  it("member_with_every_show_keeps_null_and_role_is_not_overwritten", async () => {
    const o = await smallOrg("r68-every");
    const s = await createShowAs(o.admin, { name: "Every" });
    const m = await person(o.org_id, "Every M", { products: ["pro"], shows: null, crew_role: "td" });
    const got = await expectJson<MemberAnswer>(await addCrew(o.admin, s.id, { person_id: m, crew_role: "a1" }), 200);
    expect(got.person).toMatchObject({ products: ["pro", "connect"], shows: null, crew_role: "td" });
    expect(await membership(o.org_id, m)).toEqual({ products: '["pro","connect"]', shows: null, crew_role: "td", status: "active" });
    expect((await auditRows(o.org_id)).find((r) => r.action === "membership.update" && r.target === m)?.detail).toBe("products");
    // Every show now has them: the org's other shows are synced too (the allow-list is null).
    const other = await createShowAs(o.admin, { name: "Every other" });
    const m2 = await person(o.org_id, "Every M2", { products: ["pro"], shows: null });
    expect((await addCrew(o.admin, s.id, { person_id: m2 })).status).toBe(200);
    await vi.waitFor(async () => expect(((await lastCall(other.id, "syncCrew")).args[2] as Crew).filter(isPerson).map((c) => c.person_id)).toContain(m2));
  });

  it("already_crew_is_409", async () => {
    const o = await smallOrg("r68-already");
    const s = await createShowAs(o.admin, { name: "Already" });
    const listed = await person(o.org_id, "Listed", { products: ["connect"], shows: [s.id] });
    const every = await person(o.org_id, "Every", { products: ["connect"], shows: null });
    const before = await stateOf(o.org_id);
    for (const p of [listed, every]) expect(await expectJson(await addCrew(o.admin, s.id, { person_id: p, crew_role: "a1" }), 409)).toEqual({ error: "already-crew" });
    expect(await stateOf(o.org_id)).toBe(before);
  });

  it("suspended_member_is_409", async () => {
    const o = await smallOrg("r68-susp");
    const s = await createShowAs(o.admin, { name: "Suspended" });
    const p = await person(o.org_id, "Suspended", { products: ["pro"], shows: null, status: "suspended" });
    const before = await stateOf(o.org_id);
    expect(await expectJson(await addCrew(o.admin, s.id, { person_id: p }), 409)).toEqual({ error: "suspended" });
    // A verified email of a suspended member takes the member path too, and is refused the same way.
    await env.DB.prepare("UPDATE people SET email_verified = 1 WHERE id = ?").bind(p).run();
    const before2 = await stateOf(o.org_id);
    expect(await expectJson(await addCrew(o.admin, s.id, { email: `${p}@example.com` }), 409)).toEqual({ error: "suspended" });
    expect(await stateOf(o.org_id)).toBe(before2);
    expect(before2).toBe(before);
  });

  it("admin_cannot_change_an_owner_and_cannot_invite_an_owner", async () => {
    const o = await smallOrg("r68-owner");
    const s = await createShowAs(o.admin, { name: "Owners" });
    const owner = await person(o.org_id, "Other owner", { products: ["pro"], shows: null });
    await env.DB.prepare("UPDATE memberships SET org_role = 'owner' WHERE org_id = ? AND person_id = ?").bind(o.org_id, owner).run();
    const before = await stateOf(o.org_id);
    expect(await expectJson(await addCrew(o.admin, s.id, { person_id: owner }), 403)).toEqual({ error: "owner-only" });
    expect(await expectJson(await addCrew(o.admin, s.id, { email: freshEmail("new-owner"), org_role: "owner" }), 403)).toEqual({ error: "owner-only" });
    expect(await stateOf(o.org_id)).toBe(before);
    // An owner may do both.
    expect((await addCrew(o.owner, s.id, { person_id: owner })).status).toBe(200);
    const inv = await expectJson<InviteAnswer>(await addCrew(o.owner, s.id, { email: freshEmail("new-owner2"), org_role: "owner" }), 201);
    expect(inv.invite.org_role).toBe("owner");
    // An admin extending an owner's open owner invite is refused too.
    const ownerInviteEmail = freshEmail("owner-inv");
    await inviteAs(o.owner, { email: ownerInviteEmail, org_role: "owner", products: ["pro"] });
    expect(await expectJson(await addCrew(o.admin, s.id, { email: ownerInviteEmail }), 403)).toEqual({ error: "owner-only" });
  });

  it("new_email_makes_preset_invite_and_returns_link_once", async () => {
    const o = await smallOrg("r68-new");
    const s = await createShowAs(o.admin, { name: "New person" });
    const email = freshEmail("new");
    const logs = captureLogs();
    const got = await expectJson<InviteAnswer>(await addCrew(o.admin, s.id, { email: ` ${email.replace(/^n/, "N").toUpperCase()} `, crew_role: "gfx" }), 201);
    expect(got.added).toBe("invite");
    expect(got.invite).toMatchObject({ email, org_role: "member", crew_role: "gfx", products: ["connect"], shows: [s.id] });
    expect(got.url).toMatch(/\/invite#[A-Za-z0-9_-]{32}$/);
    const token = (got.url as string).split("#")[1];
    expect(got.connect?.members.find((m) => m.invite === got.invite.id)).toMatchObject({ kind: "invited", invite: got.invite.id, person: null, name: email, restored_at: null });
    const rows = (await auditRows(o.org_id)).slice(-2);
    expect(rows).toEqual([
      { action: "invite.create", actor_kind: "person", target: got.invite.id, detail: "member" },
      { action: "connect.crew.add", actor_kind: "person", target: s.id, detail: `invite:${got.invite.id}` },
    ]);
    // The token: in this answer only. Never in the audit, the logs, or anything sent to Connect.
    expect(JSON.stringify(await env.DB.prepare("SELECT * FROM audit WHERE org_id = ?").bind(o.org_id).all())).not.toContain(token);
    expect(logs.join("\n")).not.toContain(token);
    expect(JSON.stringify(await calls(s.id))).not.toContain(token);
    // The link works: whoever accepts it joins with the preset membership.
    const p = await signInActor("r68-new-p");
    await acceptAs(p, token);
    expect(await membership(o.org_id, p.person_id)).toEqual({ products: '["connect"]', shows: JSON.stringify([s.id]), crew_role: "gfx", status: "active" });
  });

  it("add_crew_twice_is_one_invite_and_already_crew", async () => {
    const o = await smallOrg("r68-twice");
    const s = await createShowAs(o.admin, { name: "Twice" });
    const other = await createShowAs(o.admin, { name: "Twice other" });
    const email = freshEmail("twice");
    const first = await expectJson<InviteAnswer>(await addCrew(o.admin, s.id, { email, crew_role: "gfx" }), 201);
    const before = await stateOf(o.org_id);
    // The same address again (case differs) on the same show: its invite already grants connect here.
    expect(await expectJson(await addCrew(o.admin, s.id, { email: email.toUpperCase(), crew_role: "a1" }), 409)).toEqual({ error: "already-crew" });
    expect(await stateOf(o.org_id)).toBe(before);
    // On another show it is extended: no new link, the crew role set by the first add kept.
    const second = await expectJson<InviteAnswer>(await addCrew(o.admin, other.id, { email: email.toUpperCase(), crew_role: "a1" }), 201);
    expect(second.url).toBeNull();
    expect(second.invite).toMatchObject({ id: first.invite.id, crew_role: "gfx", shows: [s.id, other.id] });
    const open = await env.DB.prepare("SELECT COUNT(*) AS n FROM invites WHERE org_id = ? AND email = ? AND used_at IS NULL AND revoked_at IS NULL").bind(o.org_id, email).first<number>("n");
    expect(open).toBe(1);
    expect((await auditRows(o.org_id)).slice(-2).map((r) => [r.action, r.target, r.detail])).toEqual([
      ["invite.update", first.invite.id, "shows"],
      ["connect.crew.add", other.id, `invite:${first.invite.id}`],
    ]);
    expect(second.connect?.members.filter((m) => m.kind === "invited").map((m) => m.invite)).toEqual([first.invite.id]);
    // Two at once still make one invite: one adds it, the other finds it already there.
    const email2 = freshEmail("twice-race");
    const both = await Promise.all([addCrew(o.admin, s.id, { email: email2 }), addCrew(o.owner, s.id, { email: email2 })]);
    expect(both.map((r) => r.status).sort()).toEqual([201, 409]);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM invites WHERE org_id = ? AND email = ?").bind(o.org_id, email2).first<number>("n")).toBe(1);
  });

  it("extend_never_changes_the_invites_org_role", async () => {
    const o = await smallOrg("r68-role");
    const s = await createShowAs(o.admin, { name: "Role" });
    const email = freshEmail("role");
    const inv = await inviteAs(o.admin, { email, org_role: "member", products: ["pro"] });
    const before = await stateOf(o.org_id);
    expect(await expectJson(await addCrew(o.admin, s.id, { email, org_role: "admin" }), 409)).toEqual({ error: "org-role-differs" });
    expect(await stateOf(o.org_id)).toBe(before);
    // Naming the invite's own role, or none, extends it.
    expect((await expectJson<InviteAnswer>(await addCrew(o.admin, s.id, { email, org_role: "member" }), 201)).invite.id).toBe(inv.id);
  });

  it("archived_show_is_409_before_connect", async () => {
    const o = await smallOrg("r68-arch");
    const s = await createShowAs(o.admin, { name: "Archived" });
    expect((await call(o.admin, "POST", `/api/org/shows/${s.id}`, { archived: true })).status).toBe(200);
    const m = await person(o.org_id, "Arch M", { products: ["pro"], shows: null });
    await new Promise((r) => setTimeout(r, 100));
    const getShows = (await calls(s.id)).filter((c) => c.method === "getShow").length;
    const before = await stateOf(o.org_id);
    for (const body of [{ email: freshEmail("arch") }, { person_id: m }]) expect(await expectJson(await addCrew(o.admin, s.id, body), 409)).toEqual({ error: "archived" });
    expect(await stateOf(o.org_id)).toBe(before);
    expect((await calls(s.id)).filter((c) => c.method === "getShow").length).toBe(getShows);
  });

  it("connect_without_members_total_is_503", async () => {
    const o = await smallOrg("r68-nototal");
    const s = await createShowAs(o.admin, { name: "No total" });
    await env.CONNECT_FAKE.fetch("https://fake/no-total", { method: "POST", body: JSON.stringify({ key: s.id }) });
    const before = await stateOf(o.org_id);
    expect(await expectJson(await addCrew(o.admin, s.id, { email: freshEmail("nototal") }), 503)).toEqual({ error: "connect-unavailable" });
    expect(await stateOf(o.org_id)).toBe(before);
  });

  it("accept_with_extend_between_read_and_claim_keeps_the_extension", async () => {
    // Deterministic: the accept reads the invite, then (in its first batch) an extension for another
    // show commits before the claim runs. The claim must miss and retry on the extended invite.
    const o = await smallOrg("r68-acc-det");
    const s = await createShowAs(o.admin, { name: "Det race" });
    const s2 = await createShowAs(o.admin, { name: "Det race invite" });
    const inv = await inviteAs(o.admin, { email: freshEmail("det"), org_role: "member", products: ["pro"], shows: [s2.id] });
    const p = await signInActor("r68-acc-det-p");
    const org: OrgCtx = { id: o.org_id, name: o.name, status: "active", founding: false, role: "owner", crew_role: null, products: [], shows: null, acting: false };
    let batches = 0;
    const db = new Proxy(env.DB, {
      get(target, prop) {
        if (prop === "batch") {
          return async (stmts: D1PreparedStatement[]) => {
            if (batches++ === 0) await extendInvite(target, org, { kind: "person", id: o.owner.person_id, label: null }, inv.id, s.id, null, Date.now());
            return target.batch(stmts);
          };
        }
        const v = Reflect.get(target, prop) as unknown;
        return typeof v === "function" ? (v as (...x: unknown[]) => unknown).bind(target) : v;
      },
    });
    const got = await acceptInvite(db, inv.token, { id: p.person_id, email: p.email, email_verified: true }, Date.now());
    expect(got).toEqual({ org_id: o.org_id, invite_id: inv.id });
    expect(batches).toBeGreaterThanOrEqual(2);
    const m = await env.DB.prepare("SELECT products, shows FROM memberships WHERE org_id = ? AND person_id = ?").bind(o.org_id, p.person_id).first<{ products: string; shows: string }>();
    expect(JSON.parse(m?.products ?? "[]")).toEqual(["pro", "connect"]);
    expect(JSON.parse(m?.shows ?? "[]")).toEqual([s2.id, s.id]);
    const accepts = await env.DB.prepare("SELECT COUNT(*) AS n FROM audit WHERE org_id = ? AND action = 'invite.accept' AND target = ?").bind(o.org_id, inv.id).first<number>("n");
    expect(accepts).toBe(1);
    const row = await env.DB.prepare("SELECT used_at, used_by FROM invites WHERE id = ?").bind(inv.id).first<{ used_at: number | null; used_by: string | null }>();
    expect(row?.used_by).toBe(p.person_id);
    expect(row?.used_at).not.toBeNull();
    // Exactly one membership row and one membership.add for the person.
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM audit WHERE org_id = ? AND action = 'membership.add' AND target = ?").bind(o.org_id, p.person_id).first<number>("n")).toBe(1);
  });

  it("accept_racing_extend_never_drops_the_extension", async () => {
    const o = await smallOrg("r68-acc-race");
    const s = await createShowAs(o.admin, { name: "Accept race" });
    const s2 = await createShowAs(o.admin, { name: "Accept race other" });
    for (let round = 0; round < 4; round++) {
      const email = freshEmail(`accrace${round}`);
      const inv = await inviteAs(o.admin, { email, org_role: "member", products: ["pro"], shows: [s2.id] });
      const p = await signInActor(`r68-acc-race-p${round}`);
      const [accepted, added] = await Promise.all([call(p, "POST", "/api/invites/accept", { token: inv.token }), addCrew(o.owner, s.id, { email })]);
      expect(accepted.status).toBe(200);
      expect([200, 201]).toContain(added.status);
      const body = (await added.json()) as InviteAnswer;
      const m = await env.DB.prepare("SELECT products, shows FROM memberships WHERE org_id = ? AND person_id = ?").bind(o.org_id, p.person_id).first<{ products: string; shows: string }>();
      const used = await env.DB.prepare("SELECT products, shows FROM invites WHERE id = ?").bind(inv.id).first<{ products: string; shows: string }>();
      // Whatever the order, the membership is exactly what the used invite says.
      expect(m).toEqual(used);
      if (body.added === "invite" && body.invite.id === inv.id) {
        // The extension won: the person who accepted has connect on the show.
        expect(JSON.parse(m?.products ?? "[]")).toContain("connect");
        expect(JSON.parse(m?.shows ?? "[]")).toContain(s.id);
      } else {
        // The accept won: R68 made a new invite for the address instead.
        expect(JSON.parse(m?.products ?? "[]")).toEqual(["pro"]);
        expect(body.added).toBe("invite");
        expect(body.url).toMatch(/\/invite#/);
      }
    }
  });

  it("open_pro_invite_is_extended_with_connect_and_show", async () => {
    const o = await smallOrg("r68-extend");
    const s = await createShowAs(o.admin, { name: "Extend" });
    const s2 = await createShowAs(o.admin, { name: "Extend other" });
    const email = freshEmail("pro");
    const inv = await inviteAs(o.admin, { email, org_role: "member", products: ["pro"], shows: [s2.id] });
    const got = await expectJson<InviteAnswer>(await addCrew(o.admin, s.id, { email, crew_role: "td" }), 201);
    expect(got.url).toBeNull();
    expect(got.invite).toMatchObject({ id: inv.id, products: ["pro", "connect"], shows: [s2.id, s.id], crew_role: "td" });
    expect((await auditRows(o.org_id)).find((r) => r.action === "invite.update" && r.target === inv.id)?.detail).toBe("crew_role,products,shows");
    // The link already handed out is still the one link, now with the show.
    const p = await signInActor("r68-extend-p");
    await acceptAs(p, inv.token);
    expect(await membership(o.org_id, p.person_id)).toMatchObject({ products: '["pro","connect"]', crew_role: "td" });
  });

  it("add_crew_unverified_email_is_pick_member", async () => {
    const o = await smallOrg("r68-unver");
    const s = await createShowAs(o.admin, { name: "Unverified" });
    // person() writes email_verified 0: a Microsoft address, only a claim. Never matched, and never
    // sent an invite (they are already a member, so the link would be dead): the caller picks them.
    const m = await person(o.org_id, "Microsoft member", { products: ["pro"], shows: null });
    const before = await stateOf(o.org_id);
    expect(await expectJson(await addCrew(o.admin, s.id, { email: `${m}@example.com`.toUpperCase() }), 409)).toEqual({ error: "pick-member", person_id: m });
    expect(await stateOf(o.org_id)).toBe(before);
    // Picking them takes the member path.
    expect((await expectJson<MemberAnswer>(await addCrew(o.admin, s.id, { person_id: m }), 200)).added).toBe("member");
    // An unverified claim never outranks a verified member with the address.
    const email = freshEmail("both");
    const claim = await person(o.org_id, "Claim", { products: ["pro"], shows: null });
    const real = await person(o.org_id, "Real", { products: ["pro"], shows: null });
    await env.DB.prepare("UPDATE people SET email = ? WHERE id IN (?, ?)").bind(email, claim, real).run();
    await env.DB.prepare("UPDATE people SET email_verified = 1 WHERE id = ?").bind(real).run();
    expect((await expectJson<MemberAnswer>(await addCrew(o.admin, s.id, { email }), 200)).person.person_id).toBe(real);
  });

  it("verified_email_selects_the_member", async () => {
    const o = await smallOrg("r68-ver");
    const s = await createShowAs(o.admin, { name: "Verified" });
    // A suspended person (people.status) is never matched by address: the address gets an invite.
    const gone = await person(o.org_id, "Suspended person", { products: ["pro"], shows: null, person_status: "suspended" });
    await env.DB.prepare("UPDATE people SET email_verified = 1 WHERE id = ?").bind(gone).run();
    expect((await expectJson<InviteAnswer>(await addCrew(o.admin, s.id, { email: `${gone}@example.com` }), 201)).added).toBe("invite");
    const got = await expectJson<MemberAnswer>(await addCrew(o.admin, s.id, { email: o.member.email.toUpperCase() }), 200);
    expect(got.added).toBe("member");
    expect(got.person.person_id).toBe(o.member.person_id);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM invites WHERE org_id = ? AND email = ?").bind(o.org_id, o.member.email).first<number>("n")).toBe(0);
  });

  it("two_verified_members_with_the_email_is_ambiguous", async () => {
    const o = await smallOrg("r68-ambig");
    const s = await createShowAs(o.admin, { name: "Ambiguous" });
    const a = await person(o.org_id, "Twin A", { products: ["pro"], shows: null });
    const b = await person(o.org_id, "Twin B", { products: ["pro"], shows: null });
    const email = freshEmail("twin");
    await env.DB.prepare("UPDATE people SET email = ?, email_verified = 1 WHERE id IN (?, ?)").bind(email, a, b).run();
    const before = await stateOf(o.org_id);
    expect(await expectJson(await addCrew(o.admin, s.id, { email }), 409)).toEqual({ error: "ambiguous" });
    expect(await stateOf(o.org_id)).toBe(before);
  });

  it("add_crew_refused_at_capacity_commits_nothing", async () => {
    const o = await smallOrg("r68-cap");
    const s = await createShowAs(o.admin, { name: "Full" });
    const m = await person(o.org_id, "Would be 101", { products: ["pro"], shows: null });
    const total = await membersTotal(o.admin, s.id);
    await pad(s.id, 100 - total, 0);
    expect(await membersTotal(o.admin, s.id)).toBe(100);
    const before = await stateOf(o.org_id);
    expect(await expectJson(await addCrew(o.admin, s.id, { email: freshEmail("full") }), 409)).toEqual({ error: "crew_too_large" });
    expect(await expectJson(await addCrew(o.admin, s.id, { person_id: m }), 409)).toEqual({ error: "crew_too_large" });
    expect(await stateOf(o.org_id)).toBe(before);
    // The show's other calls keep working.
    expect((await call(o.admin, "POST", `/api/org/shows/${s.id}/connect/channels`, { channels: [] })).status).toBe(200);
  });

  it("capacity_counts_gone_rows_like_reconcile", async () => {
    const o = await smallOrg("r68-gone");
    const s = await createShowAs(o.admin, { name: "Gone rows" });
    const total = await membersTotal(o.admin, s.id);
    await pad(s.id, 99 - total, 1);
    const view = await expectJson<{ connect: { members: unknown[]; members_total: number } }>(await call(o.admin, "GET", `/api/org/shows/${s.id}/connect`), 200);
    expect(view.connect.members.length).toBe(99);
    expect(view.connect.members_total).toBe(100);
    const before = await stateOf(o.org_id);
    expect(await expectJson(await addCrew(o.admin, s.id, { email: freshEmail("gone") }), 409)).toEqual({ error: "crew_too_large" });
    expect(await stateOf(o.org_id)).toBe(before);
    // One below the cap is accepted.
    await pad(s.id, 98 - total, 1);
    expect((await addCrew(o.admin, s.id, { email: freshEmail("room") })).status).toBe(201);
  });

  it("connect_down_before_commit_is_503_and_commits_nothing", async () => {
    const o = await smallOrg("r68-down");
    const s = await createShowAs(o.admin, { name: "Down" });
    const m = await person(o.org_id, "Down M", { products: ["pro"], shows: null });
    await mode(s.id, "throw");
    const before = await stateOf(o.org_id);
    expect(await expectJson(await addCrew(o.admin, s.id, { email: freshEmail("down") }), 503)).toEqual({ error: "connect-unavailable" });
    expect(await expectJson(await addCrew(o.admin, s.id, { person_id: m }), 503)).toEqual({ error: "connect-unavailable" });
    expect(await stateOf(o.org_id)).toBe(before);
    // A refusal from Connect keeps its code, and commits nothing either.
    await mode(s.id, { status: 403, error: "forbidden" });
    expect(await expectJson(await addCrew(o.admin, s.id, { person_id: m }), 403)).toEqual({ error: "forbidden" });
    expect(await stateOf(o.org_id)).toBe(before);
    await mode(s.id, "ok");
  });

  it("connect_down_after_commit_answers_with_connect_null", async () => {
    const o = await smallOrg("r68-after");
    const s = await createShowAs(o.admin, { name: "After" });
    await env.CONNECT_FAKE.fetch("https://fake/mode-after", { method: "POST", body: JSON.stringify({ key: s.id, method: "getShow", mode: "throw" }) });
    const email = freshEmail("after");
    const got = await expectJson<InviteAnswer>(await addCrew(o.admin, s.id, { email }), 201);
    expect(got.connect).toBeNull();
    expect(got.url).toMatch(/\/invite#/);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM invites WHERE org_id = ? AND email = ?").bind(o.org_id, email).first<number>("n")).toBe(1);
    expect((await auditRows(o.org_id)).at(-1)).toMatchObject({ action: "connect.crew.add", detail: `invite:${got.invite.id}` });
    await mode(s.id, "ok");
  });

  it("acting_platform_admin_is_audited_as_platform", async () => {
    const o = await smallOrg("r68-acting");
    const s = await createShowAs(o.admin, { name: "Acting" });
    const m = await person(o.org_id, "Acting M", { products: ["pro"], shows: null });
    const pa = await platformAdminActor("r68-acting-pa");
    await expectJson(await call(pa, "POST", "/api/platform/act-as", { org_id: o.org_id }), 200);
    try {
      const inv = await expectJson<InviteAnswer>(await addCrew(pa, s.id, { email: freshEmail("acting") }), 201);
      const mem = await expectJson<MemberAnswer>(await addCrew(pa, s.id, { person_id: m }), 200);
      const rows = await auditRows(o.org_id);
      expect(rows.find((r) => r.action === "invite.create" && r.target === inv.invite.id)?.actor_kind).toBe("platform");
      expect(rows.find((r) => r.action === "membership.update" && r.target === m)?.actor_kind).toBe("platform");
      expect(rows.filter((r) => r.action === "connect.crew.add" && r.target === s.id).map((r) => [r.actor_kind, r.detail])).toEqual([
        ["platform", `invite:${inv.invite.id}`],
        ["platform", `member:${mem.person.person_id}`],
      ]);
      // Support never adds itself.
      expect((await addCrew(pa, s.id, { person_id: pa.person_id })).status).toBe(404);
    } finally {
      await call(pa, "POST", "/api/platform/act-as/stop");
    }
  });

  it("reinvite_after_revoke_audits_restore", async () => {
    const o = await smallOrg("r68-restore");
    const s = await createShowAs(o.admin, { name: "Restore" });
    const email = freshEmail("restore");
    const first = await expectJson<InviteAnswer>(await addCrew(o.admin, s.id, { email }), 201);
    expect((await call(o.admin, "POST", `/api/org/invites/${first.invite.id}/revoke`)).status).toBe(200);
    const again = await expectJson<InviteAnswer>(await addCrew(o.admin, s.id, { email }), 201);
    expect(again.invite.id).not.toBe(first.invite.id);
    expect(again.url).toMatch(/\/invite#/);
    const row = again.connect?.members.find((m) => m.invite === again.invite.id);
    expect(row?.kind).toBe("invited");
    expect(row?.restored_at).not.toBeNull();
    expect((await auditRows(o.org_id)).filter((r) => r.action === "connect.crew.restore")).toEqual([{ action: "connect.crew.restore", actor_kind: "person", target: s.id, detail: again.invite.id }]);
    // Adding the same email again is already-crew and audits no second restore.
    expect(await expectJson(await addCrew(o.admin, s.id, { email }), 409)).toEqual({ error: "already-crew" });
    expect((await auditRows(o.org_id)).filter((r) => r.action === "connect.crew.restore").length).toBe(1);
  });

  it("picked_microsoft_member_takes_member_path", async () => {
    const o = await smallOrg("r68-pick");
    const s = await createShowAs(o.admin, { name: "Pick" });
    const m = await person(o.org_id, "Picked Microsoft", { products: ["pro"], shows: [] });
    const invitesBefore = await env.DB.prepare("SELECT COUNT(*) AS n FROM invites WHERE org_id = ?").bind(o.org_id).first<number>("n");
    const got = await expectJson<MemberAnswer>(await addCrew(o.admin, s.id, { person_id: m }), 200);
    expect(got.added).toBe("member");
    expect(got.person.shows).toEqual([s.id]);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM invites WHERE org_id = ?").bind(o.org_id).first<number>("n")).toBe(invitesBefore);
  });

  it("new_link_keeps_the_invited_row_and_its_settings", async () => {
    const o = await smallOrg("r68-newlink");
    const s = await createShowAs(o.admin, { name: "New link" });
    const got = await expectJson<InviteAnswer>(await addCrew(o.admin, s.id, { email: freshEmail("lost"), crew_role: "a1" }), 201);
    const row = got.connect?.members.find((m) => m.invite === got.invite.id);
    const rotated = await expectJson<{ invite: { id: string }; url: string }>(await call(o.admin, "POST", `/api/org/invites/${got.invite.id}/rotate`), 200);
    expect(rotated.invite.id).toBe(got.invite.id);
    const view = await expectJson<{ connect: { members: Member[] } }>(await call(o.admin, "GET", `/api/org/shows/${s.id}/connect`), 200);
    // Same invite id in the crew list: the same Invited row (member id) in Connect.
    expect(view.connect.members.find((m) => m.invite === got.invite.id)?.member).toBe(row?.member);
    // The new link carries the invite over to the person who accepts it.
    const p = await signInActor("r68-newlink-p");
    await acceptAs(p, rotated.url.split("#")[1]);
    expect((await crewFor(env.DB, o.org_id, s.id, Date.now())).filter(isPerson).find((c) => c.person_id === p.person_id)).toMatchObject({ crew_role: "a1", from_invite: got.invite.id });
  });

  it("revoked_invite_row_leaves_the_grid", async () => {
    const o = await smallOrg("r68-revoke");
    const s = await createShowAs(o.admin, { name: "Revoke" });
    const got = await expectJson<InviteAnswer>(await addCrew(o.admin, s.id, { email: freshEmail("rev") }), 201);
    expect(got.connect?.members.some((m) => m.invite === got.invite.id)).toBe(true);
    expect((await call(o.admin, "POST", `/api/org/invites/${got.invite.id}/revoke`)).status).toBe(200);
    const view = await expectJson<{ connect: { members: Member[] } }>(await call(o.admin, "GET", `/api/org/shows/${s.id}/connect`), 200);
    expect(view.connect.members.some((m) => m.kind === "invited")).toBe(false);
  });

  it("bad_bodies_and_targets", async () => {
    const o = await smallOrg("r68-bad");
    const other = await smallOrg("r68-bad-other");
    const s = await createShowAs(o.admin, { name: "Bad" });
    const before = await stateOf(o.org_id);
    const cases: [unknown, number, string][] = [
      [{}, 400, "bad-target"],
      [{ crew_role: "a1" }, 400, "bad-target"],
      [{ email: freshEmail("both"), person_id: o.member.person_id }, 400, "bad-target"],
      [{ email: "" }, 400, "bad-target"],
      [{ email: null }, 400, "bad-target"],
      [{ email: 5 }, 400, "bad-email"],
      [{ email: "not an email" }, 400, "bad-email"],
      [{ person_id: "p_short" }, 404, "not-found"],
      [{ person_id: other.member.person_id }, 404, "not-found"],
      [{ email: freshEmail("role"), crew_role: "boss" }, 400, "bad-crew-role"],
      [{ email: freshEmail("orgrole"), org_role: "king" }, 400, "bad-org-role"],
    ];
    for (const [body, status, error] of cases) expect(await expectJson(await addCrew(o.admin, s.id, body), status), JSON.stringify(body)).toEqual({ error });
    expect(await expectJson(await addCrew(o.member, s.id, { email: freshEmail("member") }), 403)).toEqual({ error: "admin-only" });
    expect(await stateOf(o.org_id)).toBe(before);
    expect(await stateOf(other.org_id)).not.toContain("connect.crew.add");
  });
});
