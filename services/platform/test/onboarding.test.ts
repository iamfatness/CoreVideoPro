// Onboarding (R9-R11 and the join-request admin routes R21-R23): join codes, join requests, invites
// by link and by email. Every fixture is fresh (new people, new orgs), so tests share D1 safely.
import { env } from "cloudflare:test";
import { beforeAll, describe, expect, it } from "vitest";
import "../src/index";
import { applyEmailInvites, INVITE_TTL_MS } from "../src/orgs/invites";
import { JOIN_CODE_ALPHABET, newJoinCode, normaliseCode } from "../src/orgs/orgs";
import { newId, randomToken, sha256Hex } from "../src/lib/crypto";
import { freshWho, me, sharedIdp, signIn, type FakeIdp } from "./fakeIdp";
import { acceptAs, call, createOrgAs, createShowAs, expectJson, inviteAs, joinAs, joinCodeOf, signInActor, smallOrg, type Actor } from "./world";

let idp: FakeIdp;
beforeAll(async () => {
  idp = await sharedIdp();
});

type OrgBody = {
  org: { id: string; name: string; status: string; founding: boolean };
  me: { org_role: string; crew_role: string | null; products: string[]; shows: string[] | null };
  join_code?: string;
};

async function auditText(org_id: string): Promise<string> {
  const { results } = await env.DB.prepare("SELECT * FROM audit WHERE org_id = ?").bind(org_id).all();
  return JSON.stringify(results);
}

describe("join codes", () => {
  it("join codes use the alphabet, 10 chars shown as XXXXX-XXXXX", () => {
    expect(JOIN_CODE_ALPHABET).toBe("BCDFGHJKLMNPQRSTVWXZ23456789");
    const seen = new Set<string>();
    for (let i = 0; i < 200; i++) {
      const c = newJoinCode();
      expect(c).toMatch(/^[BCDFGHJKLMNPQRSTVWXZ2-9]{5}-[BCDFGHJKLMNPQRSTVWXZ2-9]{5}$/);
      seen.add(c);
    }
    expect(seen.size).toBe(200);
  });

  it("join by code: request is pending, person has no org access until approved", async () => {
    const o = await smallOrg("jc");
    const code = await joinCodeOf(o.admin);
    const joiner = await signInActor("joiner");
    const res = await call(joiner, "POST", "/api/onboarding/join", { code });
    const body = await expectJson<{ request: { id: string; org_name: string; status: string } }>(res, 201);
    expect(body.request).toEqual({ id: expect.stringMatching(/^jr_[A-Za-z0-9_-]{16}$/), org_name: o.name, status: "pending" });
    expect(JSON.stringify(body)).not.toContain(o.org_id);

    // No access: no current org, the org route is 404, and the org is not in /api/me.
    expect(await expectJson(await call(joiner, "GET", "/api/org"), 404)).toEqual({ error: "not-found" });
    const m = await me(joiner.cookie);
    expect(m.orgs).toEqual([]);
    expect(m.current_org).toBeNull();
    expect(m.join_requests).toEqual([{ id: body.request.id, org_name: o.name, status: "pending" }]);
    expect((await call(joiner, "POST", "/api/session/org", { org_id: o.org_id })).status).toBe(404);

    // Asking twice, or as a member, is a conflict.
    expect(await expectJson(await call(joiner, "POST", "/api/onboarding/join", { code }), 409)).toEqual({ error: "already-requested" });
    expect(await expectJson(await call(o.member, "POST", "/api/onboarding/join", { code }), 409)).toEqual({ error: "already-member" });

    // The admin sees it with the person's details.
    const list = await expectJson<{ requests: { id: string; person: { id: string; email: string; name: string }; status: string; created_at: string }[] }>(
      await call(o.admin, "GET", "/api/org/join-requests"),
      200,
    );
    const mine = list.requests.find((r) => r.id === body.request.id);
    expect(mine).toMatchObject({ person: { id: joiner.person_id, email: joiner.email }, status: "pending" });
    expect(new Date(mine?.created_at as string).toISOString()).toBe(mine?.created_at);

    // The audit row names the request, never the code.
    const text = await auditText(o.org_id);
    expect(text).toContain("join-request.create");
    expect(text).not.toContain(code.replace("-", ""));
    expect(text).not.toContain(code);
  });

  it("join code is case- and dash-insensitive", async () => {
    expect(normaliseCode("bcdfg hjklm")).toBe("BCDFGHJKLM");
    expect(normaliseCode(" BCDFG-HJKLM ")).toBe("BCDFGHJKLM");
    expect(normaliseCode("b-c-d f\tg")).toBe("BCDFG");
    const o = await smallOrg("ci");
    const code = await joinCodeOf(o.owner);
    const sloppy = ` ${code.slice(0, 3).toLowerCase()} ${code.slice(3).replace("-", " - ").toLowerCase()} `;
    const joiner = await signInActor("sloppy");
    expect((await call(joiner, "POST", "/api/onboarding/join", { code: sloppy })).status).toBe(201);
  });

  it("unknown join code is 404 and rate limited after 10 per minute", async () => {
    const joiner = await signInActor("guesser");
    const statuses: number[] = [];
    let last: Response | null = null;
    for (let i = 0; i < 12; i++) {
      last = await call(joiner, "POST", "/api/onboarding/join", { code: "BBBBB-BBBBB" });
      statuses.push(last.status);
      if (i === 0) expect(await last.clone().json()).toEqual({ error: "unknown-code" });
    }
    expect(statuses.slice(0, 10)).toEqual(Array(10).fill(404));
    expect(statuses.slice(10)).toEqual([429, 429]);
    expect(last?.headers.get("retry-after")).toBe("60");
    // Malformed codes and bodies count too, and the limit is per person.
    expect((await call(joiner, "POST", "/api/onboarding/join", { code: "x" })).status).toBe(429);
    const other = await signInActor("other");
    expect(await expectJson(await call(other, "POST", "/api/onboarding/join", { code: "not a code at all" }), 404)).toEqual({ error: "unknown-code" });
    expect((await call(other, "POST", "/api/onboarding/join", { code: 42 })).status).toBe(404);
  });

  it("a suspended org's join code is unknown", async () => {
    const o = await smallOrg("susp-code");
    const code = await joinCodeOf(o.owner);
    await env.DB.prepare("UPDATE orgs SET status = 'suspended' WHERE id = ?").bind(o.org_id).run();
    const joiner = await signInActor("late");
    expect(await expectJson(await call(joiner, "POST", "/api/onboarding/join", { code }), 404)).toEqual({ error: "unknown-code" });
  });

  it("rotating the join code invalidates the old one", async () => {
    const o = await smallOrg("rot");
    const old = await joinCodeOf(o.admin);
    const rotated = await expectJson<{ join_code: string }>(await call(o.admin, "POST", "/api/org/join-code/rotate"), 200);
    expect(rotated.join_code).toMatch(/^[BCDFGHJKLMNPQRSTVWXZ2-9]{5}-[BCDFGHJKLMNPQRSTVWXZ2-9]{5}$/);
    expect(rotated.join_code).not.toBe(old);
    expect(await joinCodeOf(o.owner)).toBe(rotated.join_code);
    const joiner = await signInActor("rotj");
    expect(await expectJson(await call(joiner, "POST", "/api/onboarding/join", { code: old }), 404)).toEqual({ error: "unknown-code" });
    expect((await call(joiner, "POST", "/api/onboarding/join", { code: rotated.join_code })).status).toBe(201);
    // Members never see the code; the audit records the rotation without it.
    const memberView = await expectJson<OrgBody>(await call(o.member, "GET", "/api/org"), 200);
    expect(memberView.join_code).toBeUndefined();
    const text = await auditText(o.org_id);
    expect(text).toContain("org.join-code.rotate");
    for (const c of [old, rotated.join_code]) {
      expect(text).not.toContain(c);
      expect(text).not.toContain(c.replace("-", ""));
    }
  });

  it("approve sets the role the admin picks; decline leaves no membership", async () => {
    const o = await smallOrg("appr");
    const code = await joinCodeOf(o.admin);
    const yes = await signInActor("yes");
    const no = await signInActor("no");
    const yesId = await joinAs(yes, code);
    const noId = await joinAs(no, code);

    const approved = await expectJson<{ membership: Record<string, unknown> }>(
      await call(o.admin, "POST", `/api/org/join-requests/${yesId}/approve`, { org_role: "admin", crew_role: "a1", products: ["pro", "volt"], shows: null }),
      200,
    );
    expect(approved.membership).toMatchObject({ person_id: yes.person_id, org_role: "admin", crew_role: "a1", products: ["pro", "volt"], shows: null, status: "active" });
    // Approving or declining again is a conflict.
    expect(await expectJson(await call(o.admin, "POST", `/api/org/join-requests/${yesId}/approve`, { org_role: "member", products: [] }), 409)).toEqual({
      error: "not-pending",
    });
    expect(await expectJson(await call(o.admin, "POST", `/api/org/join-requests/${yesId}/decline`), 409)).toEqual({ error: "not-pending" });

    // The approved person can now open the org and sees the role picked for them.
    const m = await me(yes.cookie);
    expect(m.orgs.map((x) => x.id)).toEqual([o.org_id]);
    expect(m.join_requests).toEqual([{ id: yesId, org_name: o.name, status: "approved" }]);
    expect((await call(yes, "POST", "/api/session/org", { org_id: o.org_id })).status).toBe(200);
    const view = await expectJson<OrgBody>(await call(yes, "GET", "/api/org"), 200);
    expect(view.me).toEqual({ org_role: "admin", crew_role: "a1", products: ["pro", "volt"], shows: null });

    expect(await expectJson(await call(o.admin, "POST", `/api/org/join-requests/${noId}/decline`), 200)).toEqual({ declined: true });
    const n = await env.DB.prepare("SELECT COUNT(*) AS n FROM memberships WHERE org_id = ? AND person_id = ?").bind(o.org_id, no.person_id).first<number>("n");
    expect(n).toBe(0);
    expect((await me(no.cookie)).join_requests).toEqual([{ id: noId, org_name: o.name, status: "declined" }]);
    // A declined person may ask again.
    expect((await call(no, "POST", "/api/onboarding/join", { code })).status).toBe(201);

    // Approving someone who is already a member is 409 already-member: the request stays pending
    // (the admin can decline it), their membership is untouched, and nothing is audited.
    const dup = await signInActor("dup");
    const dupId = await joinAs(dup, code);
    await acceptAs(dup, (await inviteAs(o.admin, { org_role: "member", products: [] })).token);
    await env.DB.prepare("UPDATE memberships SET status = 'suspended' WHERE org_id = ? AND person_id = ?").bind(o.org_id, dup.person_id).run();
    const auditBefore = await env.DB.prepare("SELECT COUNT(*) AS n FROM audit WHERE org_id = ?").bind(o.org_id).first<number>("n");
    expect(await expectJson(await call(o.admin, "POST", `/api/org/join-requests/${dupId}/approve`, { org_role: "admin", products: ["pro"] }), 409)).toEqual({
      error: "already-member",
    });
    expect(await env.DB.prepare("SELECT org_role, status FROM memberships WHERE org_id = ? AND person_id = ?").bind(o.org_id, dup.person_id).first()).toEqual({
      org_role: "member",
      status: "suspended",
    });
    expect(await env.DB.prepare("SELECT status FROM join_requests WHERE org_id = ? AND id = ?").bind(o.org_id, dupId).first("status")).toBe("pending");
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM audit WHERE org_id = ?").bind(o.org_id).first<number>("n")).toBe(auditBefore);
    expect(await expectJson(await call(o.admin, "POST", `/api/org/join-requests/${dupId}/decline`), 200)).toEqual({ declined: true });

    // Bad bodies are 400; an unknown id is 404.
    expect((await call(o.admin, "POST", `/api/org/join-requests/${newId("jr")}/approve`, { org_role: "member", products: [] })).status).toBe(404);
    const again = await joinAs(await signInActor("bad"), code);
    expect((await call(o.admin, "POST", `/api/org/join-requests/${again}/approve`, { org_role: "boss", products: [] })).status).toBe(400);
    expect((await call(o.admin, "POST", `/api/org/join-requests/${again}/approve`, { org_role: "member", products: ["obs"] })).status).toBe(400);
    expect((await call(o.admin, "POST", `/api/org/join-requests/${again}/approve`, { org_role: "member", products: [], crew_role: "chef" })).status).toBe(400);
    const text = await auditText(o.org_id);
    expect(text).toContain("join-request.approve");
    expect(text).toContain("join-request.decline");
    expect(text).toContain("membership.add");
  });
});

describe("invites", () => {
  it("invite link joins at once with the invited membership", async () => {
    const o = await smallOrg("link");
    const inv = await inviteAs(o.admin, { org_role: "admin", crew_role: "td", products: ["pro", "edge"], shows: null });
    // The token rides in the fragment, which never reaches the server, its logs or a Referer.
    expect(inv.url).toMatch(/^https:\/\/manage\.test\/invite#[A-Za-z0-9_-]{32}$/);
    expect(inv.url).not.toContain("/invite/");
    const joiner = await signInActor("linked");
    const body = await expectJson<{ org: { id: string; name: string } }>(await call(joiner, "POST", "/api/invites/accept", { token: inv.token }), 200);
    expect(body.org).toEqual({ id: o.org_id, name: o.name });
    // Joined at once and landed in the org.
    const m = await me(joiner.cookie);
    expect(m.current_org).toBe(o.org_id);
    const view = await expectJson<OrgBody>(await call(joiner, "GET", "/api/org"), 200);
    expect(view.me).toEqual({ org_role: "admin", crew_role: "td", products: ["pro", "edge"], shows: null });

    const list = await expectJson<{ invites: { id: string; used_at: string | null; expires_at: string; email: string | null }[] }>(
      await call(o.admin, "GET", "/api/org/invites"),
      200,
    );
    const row = list.invites.find((i) => i.id === inv.id);
    expect(row?.used_at).toEqual(expect.any(String));
    expect(row?.email).toBeNull();
    expect(Date.parse(row?.expires_at as string) - Date.now()).toBeGreaterThan(INVITE_TTL_MS - 60_000);
    // The token is stored only as its hash and never reaches the list or the audit.
    expect(JSON.stringify(list)).not.toContain(inv.token);
    const stored = await env.DB.prepare("SELECT token_hash FROM invites WHERE id = ?").bind(inv.id).first<string>("token_hash");
    expect(stored).toBe(await sha256Hex(inv.token));
    const text = await auditText(o.org_id);
    expect(text).toContain("invite.create");
    expect(text).toContain("invite.accept");
    expect(text).not.toContain(inv.token);
    expect(text).not.toContain(stored);
  });

  it("invite is single use: a second person gets 404, the same person gets the same org", async () => {
    const o = await smallOrg("single");
    const inv = await inviteAs(o.admin, { org_role: "member", products: ["pro"] });
    const first = await signInActor("first");
    const second = await signInActor("second");
    expect(await acceptAs(first, inv.token)).toBe(o.org_id);
    expect(await acceptAs(first, inv.token)).toBe(o.org_id);
    const res = await call(second, "POST", "/api/invites/accept", { token: inv.token });
    expect(await expectJson(res, 404)).toEqual({ error: "invite-invalid" });
    expect((await me(second.cookie)).orgs).toEqual([]);
    // Junk tokens are 404 too.
    for (const token of ["", "x", 7, randomToken(24)]) {
      expect((await call(second, "POST", "/api/invites/accept", { token })).status).toBe(404);
    }
    // An existing member does not burn an invite meant for someone else.
    const spare = await inviteAs(o.admin, { org_role: "member", products: [] });
    expect(await expectJson(await call(o.member, "POST", "/api/invites/accept", { token: spare.token }), 409)).toEqual({ error: "already-member" });
    expect(await acceptAs(second, spare.token)).toBe(o.org_id);
  });

  it("expired and revoked invites are 404", async () => {
    const o = await smallOrg("dead");
    const expired = await inviteAs(o.admin, { org_role: "member", products: [] });
    const revoked = await inviteAs(o.admin, { org_role: "member", products: [] });
    await env.DB.prepare("UPDATE invites SET expires_at = ? WHERE id = ? AND org_id = ?").bind(Date.now() - 1, expired.id, o.org_id).run();
    expect(await expectJson(await call(o.admin, "POST", `/api/org/invites/${revoked.id}/revoke`), 200)).toEqual({ revoked: true });
    // Revoking again is idempotent; an unknown id is 404.
    expect(await expectJson(await call(o.admin, "POST", `/api/org/invites/${revoked.id}/revoke`), 200)).toEqual({ revoked: true });
    expect((await call(o.admin, "POST", `/api/org/invites/${newId("i")}/revoke`)).status).toBe(404);
    const joiner = await signInActor("late");
    for (const inv of [expired, revoked]) {
      expect(await expectJson(await call(joiner, "POST", "/api/invites/accept", { token: inv.token }), 404)).toEqual({ error: "invite-invalid" });
    }
    expect((await me(joiner.cookie)).orgs).toEqual([]);
    // A used invite cannot be revoked.
    const used = await inviteAs(o.admin, { org_role: "member", products: [] });
    await acceptAs(joiner, used.token);
    expect(await expectJson(await call(o.admin, "POST", `/api/org/invites/${used.id}/revoke`), 409)).toEqual({ error: "already-used" });
    expect(await auditText(o.org_id)).toContain("invite.revoke");
  });

  it("an invite to a suspended org is 404", async () => {
    const o = await smallOrg("susp-inv");
    const inv = await inviteAs(o.admin, { org_role: "member", products: [] });
    await env.DB.prepare("UPDATE orgs SET status = 'suspended' WHERE id = ?").bind(o.org_id).run();
    const joiner = await signInActor("sj");
    expect((await call(joiner, "POST", "/api/invites/accept", { token: inv.token })).status).toBe(404);
  });

  it("invite input is validated", async () => {
    const o = await smallOrg("val");
    for (const body of [
      { org_role: "boss", products: [] },
      { org_role: "member", products: ["pro", "pro"] },
      { org_role: "member", products: "pro" },
      { org_role: "member", products: [], email: "not-an-email" },
      { org_role: "member", products: [], shows: ["nope"] },
      { org_role: "member", products: [], crew_role: "chef" },
    ]) {
      expect((await call(o.admin, "POST", "/api/org/invites", body)).status, JSON.stringify(body)).toBe(400);
    }
    const inv = await inviteAs(o.admin, { email: "  Mixed.Case@Example.COM ", org_role: "member", products: ["volt"], shows: [(await createShowAs(o.admin, { name: "Val show" })).id] });
    const email = await env.DB.prepare("SELECT email FROM invites WHERE id = ?").bind(inv.id).first<string>("email");
    expect(email).toBe("mixed.case@example.com");
  });

  it("google verified email auto-accepts an open email invite at sign-in", async () => {
    const o = await smallOrg("auto");
    const who = freshWho("google", "auto");
    const inv = await inviteAs(o.admin, { email: (who.email as string).toUpperCase(), org_role: "member", crew_role: "gfx", products: ["edge"] });
    const r = await signIn(idp, "google", who, { next: "/org" });
    expect(r.res.status).toBe(303);
    expect(r.res.headers.get("location")).toBe("/org");
    const m = await me(r.cookie as string);
    expect(m.orgs.map((x) => x.id)).toEqual([o.org_id]);
    expect(m.current_org).toBe(o.org_id);
    const used = await env.DB.prepare("SELECT used_by FROM invites WHERE id = ?").bind(inv.id).first<string>("used_by");
    expect(used).toBe(m.person.id);
    const row = await env.DB.prepare("SELECT org_role, crew_role, products FROM memberships WHERE org_id = ? AND person_id = ?").bind(o.org_id, m.person.id).first();
    expect(row).toEqual({ org_role: "member", crew_role: "gfx", products: '["edge"]' });

    // An unverified Google email does not.
    const unverified = { ...freshWho("google", "unv"), verified: false };
    const inv2 = await inviteAs(o.admin, { email: unverified.email, org_role: "member", products: [] });
    const r2 = await signIn(idp, "google", unverified);
    expect(r2.res.headers.get("location")).toBe("/welcome");
    expect((await me(r2.cookie as string)).orgs).toEqual([]);
    expect(await env.DB.prepare("SELECT used_at FROM invites WHERE id = ?").bind(inv2.id).first("used_at")).toBeNull();
  });

  it("microsoft email never auto-accepts an email invite", async () => {
    const o = await smallOrg("ms");
    const viaEmail = freshWho("microsoft", "msmail");
    const viaUsername = { ...freshWho("microsoft", "msuser"), email: undefined, username: `msuser-${randomToken(6).toLowerCase()}@example.com` };
    const inv1 = await inviteAs(o.admin, { email: viaEmail.email, org_role: "admin", products: ["pro"] });
    const inv2 = await inviteAs(o.admin, { email: viaUsername.username, org_role: "admin", products: ["pro"] });
    // Even a claim that says verified is ignored for Microsoft.
    const r1 = await signIn(idp, "microsoft", viaEmail, { claims: { email_verified: true } });
    const r2 = await signIn(idp, "microsoft", viaUsername);
    for (const r of [r1, r2]) {
      expect(r.res.headers.get("location")).toBe("/welcome");
      expect((await me(r.cookie as string)).orgs).toEqual([]);
    }
    for (const inv of [inv1, inv2]) {
      expect(await env.DB.prepare("SELECT used_at FROM invites WHERE id = ?").bind(inv.id).first("used_at")).toBeNull();
    }
    // The function itself refuses an unverified email.
    const person = (await me(r1.cookie as string)).person;
    expect(await applyEmailInvites(env.DB, { id: person.id, email: viaEmail.email as string }, false, Date.now())).toEqual([]);
    // The link still works for a Microsoft account.
    const msActor: Actor = { person_id: person.id, email: person.email ?? "", cookie: r1.cookie as string, csrf: (await me(r1.cookie as string)).csrf };
    expect(await acceptAs(msActor, inv1.token)).toBe(o.org_id);
  });

  it("a new-organisation invite creates the org with the person as owner, once", async () => {
    const token = randomToken(24);
    const id = newId("i");
    const now = Date.now();
    await env.DB.prepare(
      "INSERT INTO invites (id, org_id, email, token_hash, org_role, crew_role, products, shows, new_org_name, expires_at, created_at) VALUES (?, NULL, NULL, ?, 'owner', NULL, '[\"pro\",\"edge\",\"volt\"]', NULL, ?, ?, ?)",
    )
      .bind(id, await sha256Hex(token), "Granted Co", now + INVITE_TTL_MS, now)
      .run();
    const founder = await signInActor("founder");
    const org_id = await acceptAs(founder, token);
    expect(await acceptAs(founder, token)).toBe(org_id);
    const view = await expectJson<OrgBody>(await call(founder, "GET", "/api/org"), 200);
    expect(view.org).toMatchObject({ id: org_id, name: "Granted Co", founding: false, status: "active" });
    expect(view.me.org_role).toBe("owner");
    expect(view.join_code).toMatch(/^[BCDFGHJKLMNPQRSTVWXZ2-9]{5}-[BCDFGHJKLMNPQRSTVWXZ2-9]{5}$/);
    const other = await signInActor("other-founder");
    expect((await call(other, "POST", "/api/invites/accept", { token })).status).toBe(404);
    const orgs = await env.DB.prepare("SELECT COUNT(*) AS n FROM orgs WHERE name = 'Granted Co'").first<number>("n");
    expect(orgs).toBe(1);
  });
});

describe("onboarding orgs", () => {
  it("creating an org needs a good name and lands the creator in it", async () => {
    const p = await signInActor("maker");
    for (const name of ["", "   ", "x".repeat(81), 12, "bad\u0000name"]) {
      expect(await expectJson(await call(p, "POST", "/api/onboarding/orgs", { name }), 400)).toEqual({ error: "bad-name" });
    }
    const org_id = await createOrgAs(p, "  Trimmed Name  ");
    const view = await expectJson<OrgBody>(await call(p, "GET", "/api/org"), 200);
    expect(view.org).toEqual({ id: org_id, name: "Trimmed Name", status: "active", founding: false });
  });
});
