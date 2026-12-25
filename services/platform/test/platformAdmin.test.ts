// Platform admin (R44-R47) and acting mode in the org guards. Every fixture is fresh (new people,
// new orgs), so tests share D1 safely; the platform admins here are inserted straight into D1, as no
// route appoints one (spec 13, call 10).
import { env } from "cloudflare:test";
import { describe, expect, it } from "vitest";
import "../src/index";
import { REVOCATION_WINDOW_MS } from "../src/machines/machines";
import { ROUTES } from "../src/router";
import { freshWho, me, sharedIdp, signIn } from "./fakeIdp";
import { mg } from "./helpers";
import {
  acceptAs,
  call,
  createOrgAs,
  createShowAs,
  expectJson,
  freshSlug,
  inviteAs,
  joinAs,
  joinCodeOf,
  machineCall,
  open,
  platformAdminActor,
  signInActor,
  signInMachine,
  smallOrg,
  type Actor,
  type ShowBody,
} from "./world";

type PlatformOrg = { id: string; name: string; status: string; founding: boolean; members: number; machines: number; seats: { pro: Record<string, number>; edge: Record<string, number>; volt: { on: boolean } } };

async function auditRows(org_id: string): Promise<{ actor_kind: string; actor_id: string | null; action: string; target: string | null }[]> {
  const { results } = await env.DB.prepare("SELECT actor_kind, actor_id, action, target FROM audit WHERE org_id = ? ORDER BY id").bind(org_id).all<{
    actor_kind: string;
    actor_id: string | null;
    action: string;
    target: string | null;
  }>();
  return results;
}

async function sessionRow(person_id: string): Promise<{ current_org: string | null; acting: number }> {
  return (await env.DB.prepare("SELECT current_org, acting FROM sessions WHERE person_id = ?").bind(person_id).first<{ current_org: string | null; acting: number }>()) as {
    current_org: string | null;
    acting: number;
  };
}

async function actAs(pa: Actor, org_id: string): Promise<void> {
  expect(await expectJson(await call(pa, "POST", "/api/platform/act-as", { org_id }), 200)).toEqual({ current_org: org_id, acting: true });
}

describe("platform admin", () => {
  it("platform admin can list orgs and act as one; every acting write is audited as platform", async () => {
    const pa = await platformAdminActor("pa-list");
    const o = await smallOrg("pa-target");
    const listed = await expectJson<{ orgs: PlatformOrg[] }>(await call(pa, "GET", "/api/platform/orgs"), 200);
    const row = listed.orgs.find((x) => x.id === o.org_id);
    expect(row).toEqual({
      id: o.org_id,
      name: o.name,
      status: "active",
      founding: false,
      members: 3,
      machines: 0,
      seats: { pro: { purchased: 0, granted: 0, in_use: 0, available: 0 }, edge: { purchased: 0, granted: 0, in_use: 0, available: 0 }, volt: { on: false } },
    });

    await actAs(pa, o.org_id);
    const m = await me(pa.cookie);
    expect(m.current_org).toBe(o.org_id);
    expect(m.acting).toBe(true);
    expect(await sessionRow(pa.person_id)).toEqual({ current_org: o.org_id, acting: 1 });

    // Read the org as its support admin.
    const view = await expectJson<{ me: { org_role: string } }>(await call(pa, "GET", "/api/org"), 200);
    expect(view.me.org_role).toBe("admin");
    expect((await call(pa, "GET", "/api/org/people")).status).toBe(200);
    expect((await call(pa, "GET", "/api/org/audit")).status).toBe(200);

    // Every kind of org write, acting.
    await expectJson(await call(pa, "POST", "/api/org", { name: "Renamed by support" }), 200);
    await expectJson(await call(pa, "POST", "/api/org/join-code/rotate"), 200);
    const show = await createShowAs(pa, { name: "Support show" });
    await expectJson<{ show: ShowBody }>(await call(pa, "POST", `/api/org/shows/${show.id}`, { archived: true }), 200);
    await expectJson(await call(pa, "POST", `/api/org/people/${o.member.person_id}`, { crew_role: "td", shows: [show.id] }), 200);
    const inv = await expectJson<{ invite: { id: string } }>(await call(pa, "POST", "/api/org/invites", { org_role: "member", products: ["pro"] }), 201);
    await expectJson(await call(pa, "POST", `/api/org/invites/${inv.invite.id}/revoke`), 200);

    const rows = await auditRows(o.org_id);
    const mine = rows.filter((r) => r.actor_id === pa.person_id);
    expect(mine.map((r) => r.action)).toEqual([
      "platform.act-as",
      "org.rename",
      "org.join-code.rotate",
      "show.create",
      "show.archive",
      "membership.update",
      "invite.create",
      "invite.revoke",
    ]);
    for (const r of mine) expect(r.actor_kind, r.action).toBe("platform");
    expect(mine[0].target).toBe(o.org_id);
    // The org's own admins see the support access in their audit view.
    const seen = await expectJson<{ entries: { action: string; actor_kind: string }[] }>(await call(o.admin, "GET", "/api/org/audit"), 200);
    expect(seen.entries.some((e) => e.action === "platform.act-as" && e.actor_kind === "platform")).toBe(true);

    // Stop: acting ends, the session has no org, and that is audited too.
    expect(await expectJson(await call(pa, "POST", "/api/platform/act-as/stop"), 200)).toEqual({ acting: false });
    expect(await sessionRow(pa.person_id)).toEqual({ current_org: null, acting: 0 });
    expect((await me(pa.cookie)).acting).toBe(false);
    expect((await call(pa, "GET", "/api/org")).status).toBe(404);
    expect((await auditRows(o.org_id)).at(-1)).toMatchObject({ actor_kind: "platform", actor_id: pa.person_id, action: "platform.act-as.stop", target: o.org_id });
    // Stopping again is a no-op, not audited.
    const n = (await auditRows(o.org_id)).length;
    expect(await expectJson(await call(pa, "POST", "/api/platform/act-as/stop"), 200)).toEqual({ acting: false });
    expect((await auditRows(o.org_id)).length).toBe(n);
  });

  it("acting never sees the org's join code (R12 omits it, R14 answers null)", async () => {
    const pa = await platformAdminActor("pa-code");
    const o = await smallOrg("pa-code");
    const code = await joinCodeOf(o.admin);
    await actAs(pa, o.org_id);
    const res = await call(pa, "GET", "/api/org");
    const text = await res.text();
    expect(res.status).toBe(200);
    expect(JSON.parse(text)).not.toHaveProperty("join_code");
    expect(text).not.toContain(code);
    expect(text).not.toContain(code.replace("-", ""));
    // Rotating still works for support (a leaked code can be killed) but the new code is not shown.
    expect(await expectJson(await call(pa, "POST", "/api/org/join-code/rotate"), 200)).toEqual({ join_code: null });
    const fresh = await joinCodeOf(o.admin);
    expect(fresh).not.toBe(code);
    expect(await (await call(pa, "GET", "/api/org")).text()).not.toContain(fresh);
    // The org's own admins still see it.
    expect(await joinCodeOf(o.owner)).toBe(fresh);
  });

  it("acting platform admin is admin, not owner, in the org", async () => {
    const pa = await platformAdminActor("pa-notowner");
    const o = await smallOrg("pa-owner");
    await actAs(pa, o.org_id);
    expect(await expectJson(await call(pa, "POST", `/api/org/people/${o.member.person_id}`, { org_role: "owner" }), 403)).toEqual({ error: "owner-only" });
    expect(await expectJson(await call(pa, "POST", `/api/org/people/${o.owner.person_id}`, { crew_role: "td" }), 403)).toEqual({ error: "owner-only" });
    expect(await expectJson(await call(pa, "POST", `/api/org/people/${o.owner.person_id}/remove`), 403)).toEqual({ error: "owner-only" });
    expect(await expectJson(await call(pa, "POST", "/api/org/invites", { org_role: "owner", products: ["pro"] }), 403)).toEqual({ error: "owner-only" });
    expect(await env.DB.prepare("SELECT org_role FROM memberships WHERE org_id = ? AND person_id = ?").bind(o.org_id, o.member.person_id).first("org_role")).toBe("member");
    // Acting is not a membership: the org is not among the admin's orgs.
    expect((await me(pa.cookie)).orgs.map((x) => x.id)).not.toContain(o.org_id);
  });

  it("removing platform_admin mid-session ends acting access on the next request", async () => {
    const pa = await platformAdminActor("pa-revoked");
    const o = await smallOrg("pa-rev");
    await actAs(pa, o.org_id);
    expect((await call(pa, "GET", "/api/org")).status).toBe(200);
    await env.DB.prepare("DELETE FROM platform_roles WHERE person_id = ?").bind(pa.person_id).run();
    expect(await expectJson(await call(pa, "GET", "/api/org"), 404)).toEqual({ error: "not-found" });
    expect(await sessionRow(pa.person_id)).toEqual({ current_org: null, acting: 0 });
    expect(await expectJson(await call(pa, "POST", "/api/org", { name: "nope" }), 404)).toEqual({ error: "not-found" });
    expect(await expectJson(await call(pa, "GET", "/api/platform/orgs"), 403)).toEqual({ error: "platform-admin-only" });
    expect(await env.DB.prepare("SELECT name FROM orgs WHERE id = ?").bind(o.org_id).first("name")).toBe(o.name);
  });

  it("acting ends when the org is suspended or the admin switches to their own org", async () => {
    const pa = await platformAdminActor("pa-switch");
    const own = await createOrgAs(pa, "Support's own");
    const o = await smallOrg("pa-sw");
    await actAs(pa, o.org_id);
    // R8 to a membership ends acting.
    await open(pa, own);
    expect(await sessionRow(pa.person_id)).toEqual({ current_org: own, acting: 0 });
    expect((await expectJson<{ me: { org_role: string } }>(await call(pa, "GET", "/api/org"), 200)).me.org_role).toBe("owner");
    // Acting in an org that is then suspended: next request is 404 and clears it.
    await actAs(pa, o.org_id);
    await env.DB.prepare("UPDATE orgs SET status = 'suspended' WHERE id = ?").bind(o.org_id).run();
    expect((await call(pa, "GET", "/api/org")).status).toBe(404);
    expect(await sessionRow(pa.person_id)).toEqual({ current_org: null, acting: 0 });
  });

  it("act-as an unknown, malformed or suspended org is 404", async () => {
    const pa = await platformAdminActor("pa-404");
    const o = await smallOrg("pa-404");
    for (const body of [{ org_id: "o_AAAAAAAAAAAAAAAA" }, { org_id: "nope" }, { org_id: 5 }, {}]) {
      expect(await expectJson(await call(pa, "POST", "/api/platform/act-as", body), 404), JSON.stringify(body)).toEqual({ error: "not-found" });
    }
    await expectJson(await call(pa, "POST", `/api/platform/orgs/${o.org_id}/status`, { status: "suspended" }), 200);
    expect(await expectJson(await call(pa, "POST", "/api/platform/act-as", { org_id: o.org_id }), 404)).toEqual({ error: "not-found" });
    expect((await sessionRow(pa.person_id)).acting).toBe(0);
  });

  it("non-platform-admin gets 403 on /api/platform/*", async () => {
    const o = await smallOrg("pa-403");
    const granter = await signInActor("granter-only");
    await env.DB.prepare("INSERT INTO platform_roles (person_id, role) VALUES (?, 'licence_granter')").bind(granter.person_id).run();
    const attempts: [string, string, unknown?][] = [
      ["GET", "/api/platform/orgs"],
      ["POST", "/api/platform/act-as", { org_id: o.org_id }],
      ["POST", "/api/platform/act-as/stop"],
      ["POST", `/api/platform/orgs/${o.org_id}/status`, { status: "suspended" }],
    ];
    for (const actor of [o.owner, o.admin, o.member, granter]) {
      for (const [method, path, body] of attempts) {
        const res = await call(actor, method as "GET" | "POST", path, body);
        const text = await res.text();
        expect(res.status, `${method} ${path}`).toBe(403);
        expect(JSON.parse(text)).toEqual({ error: "platform-admin-only" });
      }
    }
    expect(await env.DB.prepare("SELECT status FROM orgs WHERE id = ?").bind(o.org_id).first("status")).toBe("active");
    expect((await sessionRow(o.owner.person_id)).acting).toBe(0);
    // Signed out is 401; a POST without the CSRF token is 403 csrf.
    expect((await mg("/api/platform/orgs")).status).toBe(401);
    const pa = await platformAdminActor("pa-csrf");
    expect(await expectJson(await call({ ...pa, csrf: "wrong" }, "POST", "/api/platform/act-as", { org_id: o.org_id }), 403)).toEqual({ error: "csrf" });
  });

  it("suspended org: members get 404 on org routes", async () => {
    const pa = await platformAdminActor("pa-susp");
    const o = await smallOrg("pa-susp");
    const show = await createShowAs(o.admin, { name: "Susp show", slug: freshSlug("susp") });
    const res = await expectJson<{ org: { id: string; name: string; status: string; founding: boolean } }>(
      await call(pa, "POST", `/api/platform/orgs/${o.org_id}/status`, { status: "suspended" }),
      200,
    );
    expect(res.org).toEqual({ id: o.org_id, name: o.name, status: "suspended", founding: false });
    for (const actor of [o.owner, o.admin, o.member]) {
      expect(await expectJson(await call(actor, "GET", "/api/org"), 404)).toEqual({ error: "not-found" });
      expect((await sessionRow(actor.person_id)).current_org).toBeNull();
    }
    expect((await call(o.admin, "POST", `/api/org/shows/${show.id}`, { name: "x" })).status).toBe(404);
    expect((await call(o.admin, "POST", "/api/session/org", { org_id: o.org_id })).status).toBe(404);
    // Suspending twice changes nothing more.
    await expectJson(await call(pa, "POST", `/api/platform/orgs/${o.org_id}/status`, { status: "suspended" }), 200);

    // Re-activate: members can open it again.
    const back = await expectJson<{ org: { status: string } }>(await call(pa, "POST", `/api/platform/orgs/${o.org_id}/status`, { status: "active" }), 200);
    expect(back.org.status).toBe("active");
    await open(o.member, o.org_id);
    expect((await call(o.member, "GET", "/api/org")).status).toBe(200);

    const actions = (await auditRows(o.org_id)).filter((r) => r.action.startsWith("org.s") || r.action === "org.activate");
    expect(actions).toEqual([
      { actor_kind: "platform", actor_id: pa.person_id, action: "org.suspend", target: o.org_id },
      { actor_kind: "platform", actor_id: pa.person_id, action: "org.activate", target: o.org_id },
    ]);
    // Validation and unknown orgs.
    for (const body of [{}, { status: "gone" }, { status: 1 }]) {
      expect(await expectJson(await call(pa, "POST", `/api/platform/orgs/${o.org_id}/status`, body), 400)).toEqual({ error: "bad-status" });
    }
    expect(await expectJson(await call(pa, "POST", "/api/platform/orgs/o_AAAAAAAAAAAAAAAA/status", { status: "active" }), 404)).toEqual({ error: "not-found" });
    expect(await expectJson(await call(pa, "POST", "/api/platform/orgs/nope/status", { status: "active" }), 404)).toEqual({ error: "not-found" });
  });

  it("registry: every org-admin/org-owner write made while acting is audited as platform, never person", async () => {
    const pa = await platformAdminActor("pa-registry");
    const o = await smallOrg("pa-registry");
    const show = await createShowAs(o.admin, { name: "Registry show" });
    const invite = await inviteAs(o.admin, { org_role: "member", products: ["pro"] });
    // R69 (New link) gets its own open invite: R20 revokes the first one earlier in the walk.
    const rotatable = await inviteAs(o.admin, { org_role: "member", products: ["pro"] });
    const machine = await signInMachine(o.member);
    await actAs(pa, o.org_id);
    const writes = ROUTES.filter((r) => (r.auth === "org-admin" || r.auth === "org-owner") && r.method !== "GET");
    expect(writes.length).toBeGreaterThanOrEqual(10);
    /** A live id for each path parameter the org routes use today; anything else gets a dummy (a 4xx is fine). */
    async function param(pattern: string, name: string): Promise<string> {
      if (pattern.startsWith("/api/org/people/")) return o.member.person_id;
      if (pattern === "/api/org/invites/:id/rotate") return rotatable.id;
      if (pattern.startsWith("/api/org/invites/")) return invite.id;
      if (pattern.startsWith("/api/org/join-requests/")) return joinAs(await signInActor("pa-registry-req"), await joinCodeOf(o.admin));
      if (pattern.startsWith("/api/org/shows/")) {
        // Connect routes (R52-R63): ids Connect would know; the fake Connect (test/fakeConnect.ts) answers.
        const connectIds: Record<string, string> = { role: "talent", member: "mb_abcdefghijklmnop", link: "gl_abcdefghijklmnop" };
        return connectIds[name] ?? show.id;
      }
      if (pattern.startsWith("/api/org/machines/")) return machine.machine_id;
      return `unknown-${name}`;
    }
    let ok = 0;
    const refused: string[] = [];
    const registryEmail = `registry-${Date.now().toString(36)}@example.com`;
    for (const r of writes) {
      let path = r.pattern;
      for (const seg of r.pattern.split("/").filter((x) => x.startsWith(":"))) path = path.replace(seg, encodeURIComponent(await param(r.pattern, seg.slice(1))));
      const body = {
        name: "Acting registry",
        slug: freshSlug("reg"),
        org_role: "member",
        crew_role: "td",
        products: ["pro"],
        archived: false,
        // R19 and R68 (Add crew: the invite R19 made for this address is extended).
        email: registryEmail,
        // Connect routes (R53-R61): the wrapper shapes Manage checks; Connect validates the rest.
        settings: { region: "us-east-1", guest_slots: 5, starts_at: null, ends_at: null, ifb_duck_db: -12 },
        channels: [],
        feeds: [],
        ifbs: [],
      };
      const res = await call(pa, "POST", path, body);
      expect(res.status, `${r.id} ${path}`).toBeLessThan(500);
      if (res.status < 300) ok++;
      else refused.push(`${r.id} ${res.status}`);
    }
    // Every other write succeeds, so the check below is live: R31 (enrolment token) and R61 (Connect
    // guest link) refuse acting by design (403 acting-not-allowed: support never mints a bearer
    // credential), and R32 gets a dummy token id.
    expect(refused).toEqual(["R31 403", "R32 404", "R61 403"]);
    expect(ok).toBe(writes.length - 3);
    const rows = (await auditRows(o.org_id)).filter((x) => x.actor_id === pa.person_id);
    expect(rows.length).toBeGreaterThanOrEqual(ok);
    expect(rows.filter((x) => x.actor_kind !== "platform")).toEqual([]);
  });

  it("suspending the org (R47) revokes its machines", async () => {
    const pa = await platformAdminActor("pa-machines");
    const o = await smallOrg("pa-machines");
    const m1 = await signInMachine(o.member);
    const m2 = await signInMachine(o.member, { kind_hint: "cloud" });
    const other = await smallOrg("pa-machines-other");
    const bystander = await signInMachine(other.member);
    await expectJson(await call(pa, "POST", `/api/platform/orgs/${o.org_id}/status`, { status: "suspended" }), 200);
    for (const m of [m1, m2]) {
      expect(await env.DB.prepare("SELECT status FROM machines WHERE id = ?").bind(m.machine_id).first("status")).toBe("revoked");
      expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM refresh_credentials WHERE machine_id = ? AND revoked_at IS NULL").bind(m.machine_id).first("n")).toBe(0);
      const rev = await env.DB.prepare("SELECT org_id, expires_at - revoked_at AS window FROM revocations WHERE kind = 'machine' AND value = ?").bind(m.machine_id).first();
      expect(rev).toEqual({ org_id: o.org_id, window: REVOCATION_WINDOW_MS });
    }
    // Reactivating the org does not bring the machines back: they sign in again.
    await expectJson(await call(pa, "POST", `/api/platform/orgs/${o.org_id}/status`, { status: "active" }), 200);
    const res = await machineCall(m1.key, "POST", "/api/machine/token", { body: { grant_type: "refresh_token", refresh_token: m1.refresh } });
    expect(await expectJson(res, 400)).toEqual({ error: "invalid_grant" });
    expect(await expectJson(await machineCall(m2.key, "GET", "/api/machine/me", { access: m2.access }), 403)).toEqual({ error: "machine-revoked" });
    // Audited as the platform admin, one row per machine; another org's machine is untouched.
    const rows = (await auditRows(o.org_id)).filter((r) => r.action === "machine.revoke");
    expect(rows.map((r) => [r.actor_kind, r.actor_id, r.target]).sort()).toEqual(
      [
        ["platform", pa.person_id, m1.machine_id],
        ["platform", pa.person_id, m2.machine_id],
      ].sort(),
    );
    expect(await env.DB.prepare("SELECT status FROM machines WHERE id = ?").bind(bystander.machine_id).first("status")).toBe("active");
    await expectJson(await machineCall(bystander.key, "GET", "/api/machine/me", { access: bystander.access }), 200);
  });
});

describe("act-as cannot self-grant a membership", () => {
  async function membership(org_id: string, person_id: string): Promise<{ org_role: string; products: string; status: string } | null> {
    return env.DB.prepare("SELECT org_role, products, status FROM memberships WHERE org_id = ? AND person_id = ?").bind(org_id, person_id).first();
  }

  it("R16 on the acting person's own membership is 409 self, unchanged", async () => {
    const o = await smallOrg("self16");
    const pa = await platformAdminActor("pa-self16");
    await acceptAs(pa, (await inviteAs(o.owner, { org_role: "member", products: [] })).token);
    await actAs(pa, o.org_id);
    for (const patch of [{ org_role: "admin", products: ["pro", "edge", "volt"], crew_role: "td" }, { products: ["pro"] }, { status: "active" }]) {
      expect(await expectJson(await call(pa, "POST", `/api/org/people/${pa.person_id}`, patch), 409), JSON.stringify(patch)).toEqual({ error: "self" });
    }
    expect(await membership(o.org_id, pa.person_id)).toEqual({ org_role: "member", products: "[]", status: "active" });
  });

  it("R17 on the acting person's own membership is 409 self, still there", async () => {
    const o = await smallOrg("self17");
    const pa = await platformAdminActor("pa-self17");
    await acceptAs(pa, (await inviteAs(o.owner, { org_role: "member", products: [] })).token);
    await actAs(pa, o.org_id);
    expect(await expectJson(await call(pa, "POST", `/api/org/people/${pa.person_id}/remove`), 409)).toEqual({ error: "self" });
    expect(await membership(o.org_id, pa.person_id)).toEqual({ org_role: "member", products: "[]", status: "active" });
  });

  it("R22 approving the acting person's own join request is 409 self, no membership", async () => {
    const o = await smallOrg("self22");
    const pa = await platformAdminActor("pa-self22");
    const jr = await joinAs(pa, await joinCodeOf(o.admin));
    await actAs(pa, o.org_id);
    expect(await expectJson(await call(pa, "POST", `/api/org/join-requests/${jr}/approve`, { org_role: "admin", products: ["pro"] }), 409)).toEqual({ error: "self" });
    expect(await membership(o.org_id, pa.person_id)).toBeNull();
    expect(await env.DB.prepare("SELECT status FROM join_requests WHERE id = ?").bind(jr).first("status")).toBe("pending");
    // A real admin still can.
    await expectJson(await call(o.admin, "POST", `/api/org/join-requests/${jr}/approve`, { org_role: "member", products: [] }), 200);
  });

  it("R11: an invite the acting person created is invite-invalid for them, no membership", async () => {
    const o = await smallOrg("self11");
    const pa = await platformAdminActor("pa-self11");
    await actAs(pa, o.org_id);
    const inv = await expectJson<{ url: string }>(await call(pa, "POST", "/api/org/invites", { org_role: "admin", products: ["pro", "edge", "volt"] }), 201);
    const token = inv.url.split("/invite#")[1];
    expect(await expectJson(await call(pa, "POST", "/api/invites/accept", { token }), 404)).toEqual({ error: "invite-invalid" });
    expect(await membership(o.org_id, pa.person_id)).toBeNull();
    expect(await sessionRow(pa.person_id)).toEqual({ current_org: o.org_id, acting: 1 });
    // The invite stays open for someone else.
    const other = await signInActor("self11-other");
    expect(await acceptAs(other, token)).toBe(o.org_id);
  });

  it("R11: an invite you created yourself is never yours to accept, even when not acting", async () => {
    const o = await smallOrg("self11b");
    const inv = await inviteAs(o.admin, { org_role: "admin", products: ["pro"] });
    await expectJson(await call(o.owner, "POST", `/api/org/people/${o.admin.person_id}/remove`), 200);
    expect(await expectJson(await call(o.admin, "POST", "/api/invites/accept", { token: inv.token }), 404)).toEqual({ error: "invite-invalid" });
    expect(await membership(o.org_id, o.admin.person_id)).toBeNull();
    expect(await env.DB.prepare("SELECT used_at FROM invites WHERE id = ?").bind(inv.id).first("used_at")).toBeNull();
  });

  it("an email invite to the acting person's own verified email is not auto-accepted at sign-in", async () => {
    const o = await smallOrg("self-email");
    const who = freshWho("google", "pa-email");
    const pa = await signInActor("pa-email", "google", who);
    await env.DB.prepare("INSERT INTO platform_roles (person_id, role) VALUES (?, 'platform_admin')").bind(pa.person_id).run();
    await actAs(pa, o.org_id);
    const inv = await expectJson<{ invite: { id: string } }>(await call(pa, "POST", "/api/org/invites", { email: who.email, org_role: "admin", products: ["pro"] }), 201);
    const again = await signIn(await sharedIdp(), "google", who);
    expect((await me(again.cookie as string)).orgs).toEqual([]);
    expect(await membership(o.org_id, pa.person_id)).toBeNull();
    expect(await env.DB.prepare("SELECT used_at FROM invites WHERE id = ?").bind(inv.invite.id).first("used_at")).toBeNull();
  });
});

describe("every way out of acting writes platform.act-as.stop (I1)", () => {
  type Row = { actor_kind: string; actor_id: string | null; action: string; target: string | null; actor_label: string | null };
  async function stops(org_id: string): Promise<Row[]> {
    const { results } = await env.DB.prepare("SELECT actor_kind, actor_id, actor_label, action, target FROM audit WHERE org_id = ? AND action = 'platform.act-as.stop' ORDER BY id")
      .bind(org_id)
      .all<Row>();
    return results;
  }

  /** A platform admin with an org of their own, acting for `target`. */
  async function actingAdmin(label: string, target: string): Promise<{ pa: Actor; own: string }> {
    const pa = await platformAdminActor(label);
    const own = await createOrgAs(pa, `Own ${label}`);
    expect((await call(pa, "POST", "/api/platform/act-as", { org_id: target })).status).toBe(200);
    expect((await me(pa.cookie)).acting).toBe(true);
    return { pa, own };
  }

  it("R46, R8, R9, R11 and R6 each record the stop in the acted-for org's log, with R46's shape", async () => {
    const o = await smallOrg("stop-paths");
    const expected = (pa: Actor) => ({ actor_kind: "platform", actor_id: pa.person_id, action: "platform.act-as.stop", target: o.org_id });

    // R46, the reference shape.
    const a = await actingAdmin("stop-r46", o.org_id);
    await expectJson(await call(a.pa, "POST", "/api/platform/act-as/stop"), 200);
    const r46 = (await stops(o.org_id)).filter((r) => r.actor_id === a.pa.person_id);
    expect(r46).toHaveLength(1);
    expect(r46[0]).toMatchObject(expected(a.pa));

    // R8: switching to one of your own orgs.
    const b = await actingAdmin("stop-r8", o.org_id);
    await expectJson(await call(b.pa, "POST", "/api/session/org", { org_id: b.own }), 200);
    expect((await me(b.pa.cookie)).acting).toBe(false);
    const r8 = (await stops(o.org_id)).filter((r) => r.actor_id === b.pa.person_id);
    expect(r8).toHaveLength(1);
    expect(r8[0]).toMatchObject(expected(b.pa));

    // R9: creating an org lands in it.
    const c = await actingAdmin("stop-r9", o.org_id);
    await expectJson(await call(c.pa, "POST", "/api/onboarding/orgs", { name: "Created while acting" }), 201);
    expect((await me(c.pa.cookie)).acting).toBe(false);
    expect((await stops(o.org_id)).filter((r) => r.actor_id === c.pa.person_id)).toEqual([expect.objectContaining(expected(c.pa))]);

    // R11: accepting someone else's invite lands in that org.
    const other = await smallOrg("stop-r11-other");
    const d = await actingAdmin("stop-r11", o.org_id);
    await acceptAs(d.pa, (await inviteAs(other.owner, { org_role: "member", products: ["pro"] })).token);
    expect((await me(d.pa.cookie)).acting).toBe(false);
    expect((await stops(o.org_id)).filter((r) => r.actor_id === d.pa.person_id)).toEqual([expect.objectContaining(expected(d.pa))]);

    // R6: signing out while acting.
    const f = await actingAdmin("stop-r6", o.org_id);
    const out = await mg("/auth/logout", {
      method: "POST",
      headers: { cookie: f.pa.cookie, origin: "https://manage.test", "content-type": "application/x-www-form-urlencoded", "cf-connecting-ip": "203.0.113.66" },
      body: new URLSearchParams({ csrf: f.pa.csrf }).toString(),
    });
    expect(out.status).toBe(303);
    expect((await stops(o.org_id)).filter((r) => r.actor_id === f.pa.person_id)).toEqual([expect.objectContaining(expected(f.pa))]);

    // Not acting: R8, R9 and sign-out write no stop row anywhere.
    const before = (await stops(o.org_id)).length;
    await expectJson(await call(o.owner, "POST", "/api/session/org", { org_id: o.org_id }), 200);
    await expectJson(await call(o.owner, "POST", "/api/onboarding/orgs", { name: "Plain new org" }), 201);
    expect((await stops(o.org_id)).length).toBe(before);
    const { n } = (await env.DB.prepare("SELECT COUNT(*) AS n FROM audit WHERE action = 'platform.act-as.stop' AND actor_id = ?").bind(o.owner.person_id).first<{ n: number }>()) as { n: number };
    expect(n).toBe(0);
  });
});
