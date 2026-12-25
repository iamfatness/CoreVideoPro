// Organisations and memberships (R12-R20 and the org guards). Every fixture is fresh (new people,
// new orgs), so tests share D1 safely.
import { env } from "cloudflare:test";
import { describe, expect, it } from "vitest";
import "../src/index";
import type { OrgCtx } from "../src/orgs/guards";
import { removeMembership, updateMembership } from "../src/orgs/memberships";
import { HttpError } from "../src/lib/http";
import { newId, sha256Hex } from "../src/lib/crypto";
import { acceptInvite, revokeInvite, rotateInvite } from "../src/orgs/invites";
import { me } from "./fakeIdp";
import { mg } from "./helpers";
import { acceptAs, call, createOrgAs, createShowAs, expectJson, inviteAs, open, signInActor, smallOrg } from "./world";

type OrgBody = {
  org: { id: string; name: string; status: string; founding: boolean };
  me: { org_role: string; crew_role: string | null; products: string[]; shows: string[] | null };
  join_code?: string;
  seats: { pro: Record<string, number>; edge: Record<string, number>; volt: { on: boolean } };
};
type PersonRow = { person_id: string; email: string; name: string; org_role: string; crew_role: string | null; products: string[]; shows: string[] | null; status: string };

async function auditActions(org_id: string): Promise<string[]> {
  const { results } = await env.DB.prepare("SELECT action FROM audit WHERE org_id = ? ORDER BY id").bind(org_id).all<{ action: string }>();
  return results.map((r) => r.action);
}

async function roleOf(org_id: string, person_id: string): Promise<{ org_role: string; status: string } | null> {
  return env.DB.prepare("SELECT org_role, status FROM memberships WHERE org_id = ? AND person_id = ?").bind(org_id, person_id).first();
}

/** An OrgCtx as the guard would build it (for calling the membership rules directly). */
async function ctxOf(org_id: string, role: OrgCtx["role"]): Promise<OrgCtx> {
  const o = await env.DB.prepare("SELECT id, name, status FROM orgs WHERE id = ?").bind(org_id).first<{ id: string; name: string; status: string }>();
  return { id: org_id, name: o?.name ?? "", status: "active", founding: false, role, crew_role: null, products: [], shows: null, acting: false };
}

async function refusal(p: Promise<unknown>): Promise<{ status: number; code: string }> {
  try {
    await p;
  } catch (err) {
    if (err instanceof HttpError) return { status: err.status, code: err.code };
    throw err;
  }
  throw new Error("expected a refusal");
}

describe("organisations", () => {
  it("create org: creator is owner, org has a join code, seats are zero", async () => {
    const p = await signInActor("creator");
    const res = await call(p, "POST", "/api/onboarding/orgs", { name: "Studio One" });
    const body = await expectJson<{ org: { id: string; name: string } }>(res, 201);
    expect(body.org).toEqual({ id: expect.stringMatching(/^o_[A-Za-z0-9_-]{16}$/), name: "Studio One" });
    const org_id = body.org.id;

    const m = await me(p.cookie);
    expect(m.current_org).toBe(org_id);
    expect(m.orgs).toEqual([{ id: org_id, name: "Studio One", org_role: "owner" }]);

    const view = await expectJson<OrgBody>(await call(p, "GET", "/api/org"), 200);
    expect(view.org).toEqual({ id: org_id, name: "Studio One", status: "active", founding: false });
    expect(view.me).toEqual({ org_role: "owner", crew_role: null, products: ["pro", "edge", "volt", "connect"], shows: null });
    expect(view.join_code).toMatch(/^[BCDFGHJKLMNPQRSTVWXZ2-9]{5}-[BCDFGHJKLMNPQRSTVWXZ2-9]{5}$/);
    expect(view.seats.pro.available).toBe(0);
    expect(view.seats).toEqual({
      pro: { purchased: 0, granted: 0, in_use: 0, available: 0 },
      edge: { purchased: 0, granted: 0, in_use: 0, available: 0 },
      volt: { on: false },
    });
    expect(await auditActions(org_id)).toEqual(["org.create"]);
    const auditText = JSON.stringify((await env.DB.prepare("SELECT * FROM audit WHERE org_id = ?").bind(org_id).all()).results);
    expect(auditText).not.toContain((view.join_code as string).replace("-", ""));
  });

  it("a person can create a second org from the switcher", async () => {
    const p = await signInActor("switcher");
    const first = await createOrgAs(p, "First");
    const second = await createOrgAs(p, "Second");
    const m = await me(p.cookie);
    expect(m.current_org).toBe(second);
    expect(m.orgs.map((o) => o.id).sort()).toEqual([first, second].sort());
    await open(p, first);
    expect((await expectJson<OrgBody>(await call(p, "GET", "/api/org"), 200)).org.id).toBe(first);
    // The two orgs have different join codes.
    await open(p, second);
    const c2 = (await expectJson<OrgBody>(await call(p, "GET", "/api/org"), 200)).join_code;
    await open(p, first);
    expect((await expectJson<OrgBody>(await call(p, "GET", "/api/org"), 200)).join_code).not.toBe(c2);

    // 20 owned orgs is the cap.
    const now = Date.now();
    for (let i = 0; i < 18; i++) {
      const id = newId("o");
      await env.DB.batch([
        env.DB.prepare("INSERT INTO orgs (id, name, created_at) VALUES (?, ?, ?)").bind(id, `Filler ${i}`, now),
        env.DB.prepare("INSERT INTO memberships (org_id, person_id, org_role, products, created_at) VALUES (?, ?, 'owner', '[]', ?)").bind(id, p.person_id, now),
      ]);
    }
    expect(await expectJson(await call(p, "POST", "/api/onboarding/orgs", { name: "One too many" }), 409)).toEqual({ error: "too-many-orgs" });
  });

  it("rename needs an admin and a good name", async () => {
    const o = await smallOrg("ren");
    expect(await expectJson(await call(o.admin, "POST", "/api/org", { name: "New Name" }), 200)).toEqual({
      org: { id: o.org_id, name: "New Name", status: "active", founding: false },
    });
    expect((await call(o.admin, "POST", "/api/org", { name: "" })).status).toBe(400);
    expect((await call(o.member, "POST", "/api/org", { name: "Nope" })).status).toBe(403);
    expect((await me(o.member.cookie)).orgs[0].name).toBe("New Name");
    expect(await auditActions(o.org_id)).toContain("org.rename");
  });

  it("member cannot call admin routes (403), outsider gets 404", async () => {
    const o = await smallOrg("roles");
    const outsider = await signInActor("outsider");
    const anyId = newId("p");
    const routes: [("GET" | "POST"), string, unknown][] = [
      ["POST", "/api/org", { name: "x" }],
      ["POST", "/api/org/join-code/rotate", {}],
      ["GET", "/api/org/people", undefined],
      ["POST", `/api/org/people/${anyId}`, { crew_role: "td" }],
      ["POST", `/api/org/people/${anyId}/remove`, {}],
      ["GET", "/api/org/invites", undefined],
      ["POST", "/api/org/invites", { org_role: "member", products: [] }],
      ["POST", `/api/org/invites/${newId("i")}/revoke`, {}],
      ["GET", "/api/org/join-requests", undefined],
      ["POST", `/api/org/join-requests/${newId("jr")}/approve`, { org_role: "member", products: [] }],
      ["POST", `/api/org/join-requests/${newId("jr")}/decline`, {}],
    ];
    for (const [method, path, body] of routes) {
      expect(await expectJson(await call(o.member, method, path, body), 403), `${method} ${path}`).toEqual({ error: "admin-only" });
      expect(await expectJson(await call(outsider, method, path, body), 404), `${method} ${path}`).toEqual({ error: "not-found" });
    }
    // The member may read the org; nobody signed out may.
    expect((await call(o.member, "GET", "/api/org")).status).toBe(200);
    expect((await call(outsider, "GET", "/api/org")).status).toBe(404);
    expect((await mg("/api/org")).status).toBe(401);
    // POSTs need the CSRF token like every session POST.
    expect((await call({ ...o.admin, csrf: "wrong" }, "POST", "/api/org", { name: "x" })).status).toBe(403);
  });

  it("/api/me reports no current org once the org is suspended, and clears it", async () => {
    const o = await smallOrg("me-susp");
    expect((await me(o.member.cookie)).current_org).toBe(o.org_id);
    await env.DB.prepare("UPDATE orgs SET status = 'suspended' WHERE id = ?").bind(o.org_id).run();
    const m = await me(o.member.cookie);
    expect(m.current_org).toBeNull();
    expect(m.orgs).toEqual([]);
    expect(await env.DB.prepare("SELECT current_org FROM sessions WHERE person_id = ?").bind(o.member.person_id).first("current_org")).toBeNull();
  });

  it("a suspended org is 404 on the org routes, clears the current org, and cannot be switched to", async () => {
    const o = await smallOrg("sorg");
    const keep = await createOrgAs(o.member, "Member's own");
    await open(o.member, o.org_id);
    await env.DB.prepare("UPDATE orgs SET status = 'suspended' WHERE id = ?").bind(o.org_id).run();
    for (const actor of [o.owner, o.member]) {
      expect(await expectJson(await call(actor, "GET", "/api/org"), 404)).toEqual({ error: "not-found" });
      expect((await me(actor.cookie)).current_org).toBeNull();
    }
    expect((await call(o.admin, "POST", "/api/org/join-code/rotate")).status).toBe(404);
    expect((await call(o.member, "POST", "/api/session/org", { org_id: o.org_id })).status).toBe(404);
    expect((await me(o.member.cookie)).orgs.map((x) => x.id)).toEqual([keep]);
    expect((await call(o.member, "POST", "/api/session/org", { org_id: keep })).status).toBe(200);
    expect((await expectJson<OrgBody>(await call(o.member, "GET", "/api/org"), 200)).org.id).toBe(keep);
  });
});

describe("memberships", () => {
  it("people list shows the org's members with their details", async () => {
    const o = await smallOrg("people");
    const body = await expectJson<{ people: (PersonRow & { last_sign_in_at: string | null })[] }>(await call(o.admin, "GET", "/api/org/people"), 200);
    expect(body.people.map((p) => p.person_id).sort()).toEqual([o.owner.person_id, o.admin.person_id, o.member.person_id].sort());
    const member = body.people.find((p) => p.person_id === o.member.person_id);
    expect(member).toMatchObject({ email: o.member.email, org_role: "member", crew_role: null, products: ["pro"], shows: null, status: "active" });
    expect(new Date(member?.last_sign_in_at as string).toISOString()).toBe(member?.last_sign_in_at);
  });

  it("an admin updates crew role, products and shows; bad input is 400", async () => {
    const o = await smallOrg("upd");
    const show = (await createShowAs(o.admin, { name: "Upd show" })).id;
    const body = await expectJson<{ person: PersonRow }>(
      await call(o.admin, "POST", `/api/org/people/${o.member.person_id}`, { crew_role: "producer", products: ["edge", "volt"], shows: [show] }),
      200,
    );
    expect(body.person).toMatchObject({ person_id: o.member.person_id, org_role: "member", crew_role: "producer", products: ["edge", "volt"], shows: [show] });
    expect((await expectJson<OrgBody>(await call(o.member, "GET", "/api/org"), 200)).me).toEqual({
      org_role: "member",
      crew_role: "producer",
      products: ["edge", "volt"],
      shows: [show],
    });
    for (const patch of [{}, { org_role: "boss" }, { status: "gone" }, { products: ["x"] }, { shows: "all" }, { crew_role: 3 }]) {
      expect((await call(o.admin, "POST", `/api/org/people/${o.member.person_id}`, patch)).status, JSON.stringify(patch)).toBe(400);
    }
    expect((await call(o.admin, "POST", `/api/org/people/${newId("p")}`, { crew_role: "td" })).status).toBe(404);
    expect(await auditActions(o.org_id)).toContain("membership.update");
  });

  it("admin cannot make an owner; owner can", async () => {
    const o = await smallOrg("own");
    expect(await expectJson(await call(o.admin, "POST", `/api/org/people/${o.member.person_id}`, { org_role: "owner" }), 403)).toEqual({ error: "owner-only" });
    expect(await expectJson(await call(o.admin, "POST", "/api/org/invites", { org_role: "owner", products: [] }), 403)).toEqual({ error: "owner-only" });
    // An admin cannot change or remove an owner either.
    expect(await expectJson(await call(o.admin, "POST", `/api/org/people/${o.owner.person_id}`, { crew_role: "td" }), 403)).toEqual({ error: "owner-only" });
    expect(await expectJson(await call(o.admin, "POST", `/api/org/people/${o.owner.person_id}/remove`), 403)).toEqual({ error: "owner-only" });
    // Nor approve someone as an owner.
    const joiner = await signInActor("wannabe");
    const code = (await expectJson<OrgBody>(await call(o.admin, "GET", "/api/org"), 200)).join_code as string;
    const jr = (await expectJson<{ request: { id: string } }>(await call(joiner, "POST", "/api/onboarding/join", { code }), 201)).request.id;
    expect(await expectJson(await call(o.admin, "POST", `/api/org/join-requests/${jr}/approve`, { org_role: "owner", products: [] }), 403)).toEqual({ error: "owner-only" });
    expect((await roleOf(o.org_id, o.member.person_id))?.org_role).toBe("member");

    expect((await call(o.owner, "POST", `/api/org/people/${o.member.person_id}`, { org_role: "owner" })).status).toBe(200);
    expect((await roleOf(o.org_id, o.member.person_id))?.org_role).toBe("owner");
    expect((await call(o.owner, "POST", "/api/org/invites", { org_role: "owner", products: [] })).status).toBe(201);
  });

  it("last owner cannot be demoted, suspended or removed; nobody can suspend themselves", async () => {
    const o = await smallOrg("last");
    expect(await expectJson(await call(o.owner, "POST", `/api/org/people/${o.owner.person_id}`, { org_role: "admin" }), 409)).toEqual({ error: "last-owner" });
    expect(await expectJson(await call(o.owner, "POST", `/api/org/people/${o.owner.person_id}`, { status: "suspended" }), 409)).toEqual({ error: "self" });
    expect(await expectJson(await call(o.owner, "POST", `/api/org/people/${o.owner.person_id}/remove`), 409)).toEqual({ error: "self" });
    expect(await expectJson(await call(o.admin, "POST", `/api/org/people/${o.admin.person_id}`, { status: "suspended" }), 409)).toEqual({ error: "self" });
    expect(await expectJson(await call(o.admin, "POST", `/api/org/people/${o.admin.person_id}/remove`), 409)).toEqual({ error: "self" });
    expect(await roleOf(o.org_id, o.owner.person_id)).toEqual({ org_role: "owner", status: "active" });
    expect(await auditActions(o.org_id)).not.toContain("membership.update");

    // Another active owner (here acting with the owner role, as a platform admin would) still
    // cannot take the last owner away.
    const asOther = { kind: "person" as const, id: o.admin.person_id, label: o.admin.email };
    const ctx = await ctxOf(o.org_id, "owner");
    expect(await refusal(updateMembership(env.DB, ctx, asOther, o.owner.person_id, { status: "suspended" }, Date.now()))).toEqual({ status: 409, code: "last-owner" });
    expect(await refusal(updateMembership(env.DB, ctx, asOther, o.owner.person_id, { org_role: "member" }, Date.now()))).toEqual({ status: 409, code: "last-owner" });
    expect(await refusal(removeMembership(env.DB, ctx, asOther, o.owner.person_id, Date.now()))).toEqual({ status: 409, code: "last-owner" });
    expect(await roleOf(o.org_id, o.owner.person_id)).toEqual({ org_role: "owner", status: "active" });

    // With a second owner, the first can step down.
    expect((await call(o.owner, "POST", `/api/org/people/${o.admin.person_id}`, { org_role: "owner" })).status).toBe(200);
    expect((await call(o.owner, "POST", `/api/org/people/${o.owner.person_id}`, { org_role: "admin" })).status).toBe(200);
    expect(await roleOf(o.org_id, o.owner.person_id)).toEqual({ org_role: "admin", status: "active" });
    expect(await expectJson(await call(o.admin, "POST", `/api/org/people/${o.admin.person_id}`, { org_role: "member" }), 409)).toEqual({ error: "last-owner" });
  });

  it("suspended membership loses the org on the next request", async () => {
    const o = await smallOrg("susp");
    const c = await createOrgAs(o.member, "Org C");
    await open(o.member, o.org_id);
    expect((await me(o.member.cookie)).current_org).toBe(o.org_id);

    const res = await call(o.owner, "POST", `/api/org/people/${o.member.person_id}`, { status: "suspended" });
    expect((await expectJson<{ person: PersonRow }>(res, 200)).person.status).toBe("suspended");

    expect(await expectJson(await call(o.member, "GET", "/api/org"), 404)).toEqual({ error: "not-found" });
    const m = await me(o.member.cookie);
    expect(m.current_org).toBeNull();
    expect(m.orgs.map((x) => x.id)).toEqual([c]);
    expect((await call(o.member, "POST", "/api/session/org", { org_id: o.org_id })).status).toBe(404);
    expect(await expectJson(await call(o.member, "POST", "/api/session/org", { org_id: c }), 200)).toEqual({ current_org: c });
    expect((await expectJson<OrgBody>(await call(o.member, "GET", "/api/org"), 200)).org.id).toBe(c);
    expect(await auditActions(o.org_id)).toContain("membership.suspend");

    // Reactivated, the org comes back.
    expect((await call(o.owner, "POST", `/api/org/people/${o.member.person_id}`, { status: "active" })).status).toBe(200);
    expect((await call(o.member, "POST", "/api/session/org", { org_id: o.org_id })).status).toBe(200);
  });

  it("a removed member loses the org; their other orgs keep working", async () => {
    const o = await smallOrg("rem");
    const c = await createOrgAs(o.member, "Org C2");
    await open(o.member, o.org_id);
    expect(await expectJson(await call(o.admin, "POST", `/api/org/people/${o.member.person_id}/remove`), 200)).toEqual({ removed: true });
    expect(await roleOf(o.org_id, o.member.person_id)).toBeNull();
    expect((await call(o.member, "GET", "/api/org")).status).toBe(404);
    expect((await me(o.member.cookie)).orgs.map((x) => x.id)).toEqual([c]);
    expect((await call(o.admin, "POST", `/api/org/people/${o.member.person_id}/remove`)).status).toBe(404);
    expect(await auditActions(o.org_id)).toContain("membership.remove");
    // They can be invited back.
    await acceptAs(o.member, (await inviteAs(o.admin, { org_role: "member", products: [] })).token);
    expect((await roleOf(o.org_id, o.member.person_id))?.status).toBe("active");
  });
});

describe("invites follow their creator's standing", () => {
  type InviteState = { revoked_at: number | null; used_at: number | null };
  const inviteState = (id: string) => env.DB.prepare("SELECT revoked_at, used_at FROM invites WHERE id = ?").bind(id).first<InviteState>();
  const revokeAudits = (org_id: string, id: string) =>
    env.DB.prepare("SELECT actor_id, actor_kind FROM audit WHERE org_id = ? AND action = 'invite.revoke' AND target = ?").bind(org_id, id).all<{ actor_id: string; actor_kind: string }>();

  it("removing, suspending or demoting an admin revokes their open invites in the same change, audited as the changer", async () => {
    for (const change of ["remove", "suspend", "demote"] as const) {
      const o = await smallOrg(`creator-${change}`);
      const open1 = await inviteAs(o.admin, { org_role: "admin", products: ["pro"] });
      const open2 = await inviteAs(o.admin, { email: `x-${change}@example.com`, org_role: "member", products: [] });
      const used = await inviteAs(o.admin, { org_role: "member", products: [] });
      const joiner = await signInActor(`creator-${change}-joiner`);
      await acceptAs(joiner, used.token);
      const others = await inviteAs(o.owner, { org_role: "member", products: [] });

      const res =
        change === "remove"
          ? await call(o.owner, "POST", `/api/org/people/${o.admin.person_id}/remove`)
          : await call(o.owner, "POST", `/api/org/people/${o.admin.person_id}`, change === "suspend" ? { status: "suspended" } : { org_role: "member" });
      expect(res.status, change).toBe(200);

      for (const inv of [open1, open2]) {
        expect((await inviteState(inv.id))?.revoked_at, `${change} ${inv.id}`).not.toBeNull();
        expect((await revokeAudits(o.org_id, inv.id)).results, change).toEqual([{ actor_id: o.owner.person_id, actor_kind: "person" }]);
      }
      // Used invites and other people's invites are untouched.
      expect(await inviteState(used.id)).toMatchObject({ revoked_at: null });
      expect(await inviteState(others.id)).toEqual({ revoked_at: null, used_at: null });
      const late = await signInActor(`creator-${change}-late`);
      expect(await expectJson(await call(late, "POST", "/api/invites/accept", { token: open1.token }), 404)).toEqual({ error: "invite-invalid" });
      expect(await roleOf(o.org_id, late.person_id)).toBeNull();
    }
  });

  it("an owner demoted to admin loses only their open owner invites", async () => {
    const o = await smallOrg("creator-owner");
    const second = await signInActor("creator-owner-2");
    await acceptAs(second, (await inviteAs(o.owner, { org_role: "owner", products: ["pro"] })).token);
    const ownerInv = await inviteAs(second, { org_role: "owner", products: ["pro"] });
    const adminInv = await inviteAs(second, { org_role: "admin", products: ["pro"] });
    await expectJson(await call(o.owner, "POST", `/api/org/people/${second.person_id}`, { org_role: "admin" }), 200);
    expect((await inviteState(ownerInv.id))?.revoked_at).not.toBeNull();
    expect((await inviteState(adminInv.id))?.revoked_at).toBeNull();
    // A change that keeps the standing (crew role) revokes nothing.
    await expectJson(await call(o.owner, "POST", `/api/org/people/${second.person_id}`, { crew_role: "td" }), 200);
    expect((await inviteState(adminInv.id))?.revoked_at).toBeNull();
  });

  it("at accept, an owner invite needs a creator who is still an active owner (404 invite-invalid)", async () => {
    const o = await smallOrg("creator-accept");
    const second = await signInActor("creator-accept-2");
    await acceptAs(second, (await inviteAs(o.owner, { org_role: "owner", products: ["pro"] })).token);
    const ownerInv = await inviteAs(second, { org_role: "owner", products: ["pro"] });
    const memberInv = await inviteAs(second, { org_role: "member", products: [] });
    // Demoted behind the routes' back (no revoke ran): the accept itself must refuse.
    await env.DB.prepare("UPDATE memberships SET org_role = 'admin' WHERE org_id = ? AND person_id = ?").bind(o.org_id, second.person_id).run();
    const taker = await signInActor("creator-accept-taker");
    expect(await expectJson(await call(taker, "POST", "/api/invites/accept", { token: ownerInv.token }), 404)).toEqual({ error: "invite-invalid" });
    expect(await roleOf(o.org_id, taker.person_id)).toBeNull();
    expect(await inviteState(ownerInv.id)).toEqual({ revoked_at: null, used_at: null });
    // A non-owner invite is not bound this way.
    expect(await acceptAs(taker, memberInv.token)).toBe(o.org_id);
    // An owner invite from a creator who is still an owner works.
    const ok = await inviteAs(o.owner, { org_role: "owner", products: ["pro"] });
    const taker2 = await signInActor("creator-accept-taker2");
    expect(await acceptAs(taker2, ok.token)).toBe(o.org_id);
  });
});

describe("one open invite per email (R19)", () => {
  it("r19_refuses_a_second_open_invite_for_an_email", async () => {
    const o = await smallOrg("inv-open");
    const other = await smallOrg("inv-open-other");
    const email = `x-${newId("p").slice(2).toLowerCase()}@example.com`;
    const first = await inviteAs(o.admin, { email, org_role: "member", products: ["pro"] });
    // Case and spaces do not make a second address.
    expect(await expectJson(await call(o.admin, "POST", "/api/org/invites", { email: ` ${email.toUpperCase()} `, org_role: "member", products: ["connect"] }), 409)).toEqual({ error: "invite-open" });
    const open = await env.DB.prepare("SELECT COUNT(*) AS n FROM invites WHERE org_id = ? AND email = ? AND used_at IS NULL AND revoked_at IS NULL").bind(o.org_id, email).first<number>("n");
    expect(open).toBe(1);
    // Nothing audited for the refusal.
    const creates = await env.DB.prepare("SELECT COUNT(*) AS n FROM audit WHERE org_id = ? AND action = 'invite.create'").bind(o.org_id).first<number>("n");
    expect(creates).toBe(3);
    // Another org may invite the same address (the rule is per org).
    expect((await call(other.admin, "POST", "/api/org/invites", { email, org_role: "member", products: ["pro"] })).status).toBe(201);
    // Invites without an email are never refused.
    for (let i = 0; i < 2; i++) expect((await call(o.admin, "POST", "/api/org/invites", { org_role: "member", products: ["pro"] })).status).toBe(201);
    // Once the open invite is revoked, a new one can be made.
    expect((await call(o.admin, "POST", `/api/org/invites/${first.id}/revoke`)).status).toBe(200);
    expect((await call(o.admin, "POST", "/api/org/invites", { email, org_role: "member", products: ["pro"] })).status).toBe(201);
  });

  it("r19_racing_requests_for_one_email_make_one_invite", async () => {
    const o = await smallOrg("inv-race");
    const email = `race-${newId("p").slice(2).toLowerCase()}@example.com`;
    const answers = await Promise.all([0, 1, 2].map(() => call(o.admin, "POST", "/api/org/invites", { email, org_role: "member", products: ["pro"] })));
    expect(answers.map((r) => r.status).sort()).toEqual([201, 409, 409]);
    const n = await env.DB.prepare("SELECT COUNT(*) AS n FROM invites WHERE org_id = ? AND email = ?").bind(o.org_id, email).first<number>("n");
    expect(n).toBe(1);
  });
});

describe("R69 new invite link", () => {
  const rotate = (as: Parameters<typeof call>[0], id: string) => call(as, "POST", `/api/org/invites/${id}/rotate`);

  it("rotate_replaces_the_token_in_place", async () => {
    const o = await smallOrg("rot");
    const s = await createShowAs(o.admin, { name: "Rotate" });
    const email = `rot-${newId("p").slice(2).toLowerCase()}@example.com`;
    const inv = await inviteAs(o.admin, { email, org_role: "member", crew_role: "gfx", products: ["connect"], shows: [s.id] });
    await env.DB.prepare("UPDATE invites SET expires_at = ? WHERE id = ?").bind(Date.now() + 3600_000, inv.id).run();
    const t0 = Date.now();
    const got = await expectJson<{ invite: { id: string; email: string; crew_role: string; products: string[]; shows: string[]; expires_at: string }; url: string }>(await rotate(o.admin, inv.id), 200);
    expect(got.invite).toMatchObject({ id: inv.id, email, crew_role: "gfx", products: ["connect"], shows: [s.id] });
    expect(got.url).toMatch(/\/invite#[A-Za-z0-9_-]{32}$/);
    const token = got.url.split("#")[1];
    expect(token).not.toBe(inv.token);
    // Expiry reset to 14 days from now.
    expect(Date.parse(got.invite.expires_at)).toBeGreaterThanOrEqual(t0 + 14 * 24 * 3600_000 - 1000);
    // One invite, same id; audited invite.rotate without the token.
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM invites WHERE org_id = ? AND email = ?").bind(o.org_id, email).first<number>("n")).toBe(1);
    const row = await env.DB.prepare("SELECT actor_kind, detail FROM audit WHERE org_id = ? AND action = 'invite.rotate' AND target = ?").bind(o.org_id, inv.id).first();
    expect(row).toEqual({ actor_kind: "person", detail: null });
    const all = JSON.stringify((await env.DB.prepare("SELECT * FROM audit WHERE org_id = ?").bind(o.org_id).all()).results);
    expect(all).not.toContain(token);
    // The old link stops at once; the new one joins with the invite's settings.
    const p = await signInActor("rot-p");
    expect((await call(p, "POST", "/api/invites/accept", { token: inv.token })).status).toBe(404);
    expect(await acceptAs(p, token)).toBe(o.org_id);
    const m = await env.DB.prepare("SELECT crew_role, products, shows FROM memberships WHERE org_id = ? AND person_id = ?").bind(o.org_id, p.person_id).first();
    expect(m).toEqual({ crew_role: "gfx", products: '["connect"]', shows: JSON.stringify([s.id]) });
    // A used invite cannot be rotated.
    expect(await expectJson(await rotate(o.admin, inv.id), 409)).toEqual({ error: "already-used" });
  });

  it("rotate_refusals", async () => {
    const o = await smallOrg("rot-no");
    const other = await smallOrg("rot-no-other");
    const revoked = await inviteAs(o.admin, { org_role: "member", products: ["pro"] });
    expect((await call(o.admin, "POST", `/api/org/invites/${revoked.id}/revoke`)).status).toBe(200);
    expect(await expectJson(await rotate(o.admin, revoked.id), 409)).toEqual({ error: "invite-closed" });
    const expired = await inviteAs(o.admin, { org_role: "member", products: ["pro"] });
    await env.DB.prepare("UPDATE invites SET expires_at = ? WHERE id = ?").bind(Date.now() - 1000, expired.id).run();
    expect(await expectJson(await rotate(o.admin, expired.id), 409)).toEqual({ error: "invite-closed" });
    const owner = await inviteAs(o.owner, { org_role: "owner", products: ["pro"] });
    expect(await expectJson(await rotate(o.admin, owner.id), 403)).toEqual({ error: "owner-only" });
    expect((await rotate(o.owner, owner.id)).status).toBe(200);
    const open = await inviteAs(o.admin, { org_role: "member", products: ["pro"] });
    expect(await expectJson(await rotate(o.member, open.id), 403)).toEqual({ error: "admin-only" });
    expect(await expectJson(await rotate(other.admin, open.id), 404)).toEqual({ error: "not-found" });
    for (const id of ["i_AAAAAAAAAAAAAAAA", "nope"]) expect((await rotate(o.admin, id)).status).toBe(404);
    // The old token still works after refused rotations.
    const p = await signInActor("rot-no-p");
    expect(await acceptAs(p, open.token)).toBe(o.org_id);
  });

  it("rotate_by_acting_platform_admin_is_audited_platform", async () => {
    const o = await smallOrg("rot-pa");
    const inv = await inviteAs(o.admin, { org_role: "member", products: ["pro"] });
    const pa = await signInActor("rot-pa-admin");
    await env.DB.prepare("INSERT INTO platform_roles (person_id, role) VALUES (?, 'platform_admin')").bind(pa.person_id).run();
    await expectJson(await call(pa, "POST", "/api/platform/act-as", { org_id: o.org_id }), 200);
    try {
      expect((await rotate(pa, inv.id)).status).toBe(200);
    } finally {
      await call(pa, "POST", "/api/platform/act-as/stop");
    }
    expect(await env.DB.prepare("SELECT actor_kind FROM audit WHERE org_id = ? AND action = 'invite.rotate' AND target = ?").bind(o.org_id, inv.id).first("actor_kind")).toBe("platform");
  });
});

describe("R69 races (deterministic)", () => {
  /** env.DB whose first batch() first runs `before` (another request landing between read and write). */
  function racing(before: () => Promise<unknown>): D1Database {
    let first = true;
    return new Proxy(env.DB, {
      get(target, prop) {
        if (prop === "batch") {
          return async (stmts: D1PreparedStatement[]) => {
            if (first) {
              first = false;
              await before();
            }
            return target.batch(stmts);
          };
        }
        const v = Reflect.get(target, prop) as unknown;
        return typeof v === "function" ? (v as (...x: unknown[]) => unknown).bind(target) : v;
      },
    });
  }
  async function setup(label: string) {
    const o = await smallOrg(label);
    const inv = await inviteAs(o.admin, { org_role: "member", products: ["pro"] });
    const org = await ctxOf(o.org_id, "admin");
    const actor = { kind: "person" as const, id: o.admin.person_id, label: null };
    return { o, inv, org, actor };
  }
  const tokenHash = async (id: string) => env.DB.prepare("SELECT token_hash FROM invites WHERE id = ?").bind(id).first<string>("token_hash");

  it("two_rotates_the_second_is_409_conflict", async () => {
    const { inv, org, actor } = await setup("rot-race2");
    let firstToken = "";
    const db = racing(async () => (firstToken = (await rotateInvite(env.DB, org, actor, inv.id, Date.now())).token));
    expect(await refusal(rotateInvite(db, org, actor, inv.id, Date.now()))).toEqual({ status: 409, code: "conflict" });
    // The link the first rotate handed out is the live one.
    expect(await tokenHash(inv.id)).toBe(await sha256Hex(firstToken));
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM audit WHERE action = 'invite.rotate' AND target = ?").bind(inv.id).first("n")).toBe(1);
  });

  it("rotate_vs_revoke_revoke_wins_rotate_is_closed", async () => {
    const { inv, org, actor } = await setup("rot-racerev");
    const db = racing(() => revokeInvite(env.DB, org, actor, inv.id, Date.now()));
    expect(await refusal(rotateInvite(db, org, actor, inv.id, Date.now()))).toEqual({ status: 409, code: "invite-closed" });
    expect(await tokenHash(inv.id)).toBe(await sha256Hex(inv.token));
  });

  it("rotate_vs_old_token_accept_exactly_one_wins", async () => {
    // Accept lands first: the rotate is refused, the person joined with the old link.
    let r = await setup("rot-raceacc1");
    const p1 = await signInActor("rot-raceacc1-p");
    let db = racing(() => acceptInvite(env.DB, r.inv.token, { id: p1.person_id, email: p1.email, email_verified: true }, Date.now()));
    expect(await refusal(rotateInvite(db, r.org, r.actor, r.inv.id, Date.now()))).toEqual({ status: 409, code: "already-used" });
    expect(await env.DB.prepare("SELECT used_by FROM invites WHERE id = ?").bind(r.inv.id).first("used_by")).toBe(p1.person_id);
    // Rotate lands first: the old-token accept finds nothing; the new link is the live one.
    r = await setup("rot-raceacc2");
    const p2 = await signInActor("rot-raceacc2-p");
    let rotated = "";
    db = racing(async () => (rotated = (await rotateInvite(env.DB, r.org, r.actor, r.inv.id, Date.now())).token));
    expect(await acceptInvite(db, r.inv.token, { id: p2.person_id, email: p2.email, email_verified: true }, Date.now())).toBeNull();
    expect(await env.DB.prepare("SELECT used_at FROM invites WHERE id = ?").bind(r.inv.id).first("used_at")).toBeNull();
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM memberships WHERE org_id = ? AND person_id = ?").bind(r.o.org_id, p2.person_id).first("n")).toBe(0);
    expect(await tokenHash(r.inv.id)).toBe(await sha256Hex(rotated));
  });

  it("rotate_answer_is_the_row_as_written", async () => {
    const { inv, org, actor } = await setup("rot-answer");
    const now = Date.now();
    const got = await rotateInvite(env.DB, org, actor, inv.id, now);
    const row = await env.DB.prepare("SELECT expires_at FROM invites WHERE id = ?").bind(inv.id).first<number>("expires_at");
    expect(Date.parse(got.invite.expires_at as string)).toBe(row);
    expect(row).toBe(now + 14 * 24 * 3600_000);
  });
});
