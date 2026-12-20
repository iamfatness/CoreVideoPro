// Two organisations with the same shape, so every route can be tried from one against the other.
// Every actor signs in through FakeIdp (test/fakeIdp.ts), exactly as a browser does, and each
// organisation is built through the onboarding routes: the owner creates it (R9), invites the
// admin, the member and a co-owner (R19 + R11), a requester asks to join with the join code (R10),
// and an open email invite is left unused, and the owner creates one show (R25). A few extra
// people, memberships and pending join requests that no test signs in as are written straight into
// D1 (they are only ever targets). The world also holds one platform admin who is not a licence
// granter and belongs to neither org, and one licence granter who is not a platform admin and
// belongs to neither org; both roles are inserted straight into D1, as no route appoints them
// (spec 13, call 10). The granter grants seats through R49: org A has `pro` 2 and `edge` 1 (plus a
// spare `pro` 1 grant that starts in a year, so ending it changes nothing), org B has `pro` 1.
import { env } from "cloudflare:test";
import type { ProviderId } from "../src/auth/providers";
import { newId, randomToken } from "../src/lib/crypto";
import { freshWho, me, mustSignIn, sharedIdp, type Who } from "./fakeIdp";
import { mg, ORIGIN } from "./helpers";

export const SESSION_COOKIE = "__Host-cvm_session";

/** A signed-in person: the Cookie header value and the CSRF token of their session. */
export type Actor = { person_id: string; email: string; cookie: string; csrf: string };

/** A machine (later tasks): builds its own Authorization + DPoP headers for one request. */
export type MachineActor = { machine_id: string; auth(method: string, url: string): Promise<Record<string, string>> };

export type OrgFixture = {
  org_id: string;
  /** The org's name (never in another org's answers). */
  name: string;
  owner: Actor;
  admin: Actor;
  member: Actor;
  /**
   * A second owner of this org, used by the isolation harness as the attacker whose session is
   * forced to name the other org as its current org (a stale or forged current_org).
   */
  forger: Actor;
  /**
   * Resource ids in this org: `join_code` (as shown, XXXXX-XXXXX), `invite` + `invite_token` (an
   * open email invite), `admin_invite_token` (the used invite the admin joined with),
   * `join_request` (pending, by the signed-in `requester`), `jr_approve`, `jr_approve2`,
   * `jr_decline2` (pending, unsigned people), `target` (a member to patch), `removable`,
   * `removable2` (members to remove), `show` + `show_slug` + `show_name` (the org's show),
   * `grant_pro` (and for A `grant_edge`, `grant_spare`: grants on the org), and the emails of the
   * people in it.
   */
  ids: Record<string, string>;
};

export type World = {
  a: OrgFixture;
  b: OrgFixture;
  /** A platform admin (not a licence granter, no membership in either org). */
  platform: Actor;
  /** A licence granter (not a platform admin, no membership in either org). */
  granter: Actor;
};

/** Signs a new person in; returns their id, email, session cookie and CSRF token. */
export async function signInActor(label: string, p: ProviderId = "google", who?: Who): Promise<Actor> {
  const cookie = await mustSignIn(await sharedIdp(), p, who ?? freshWho(p, label));
  const m = await me(cookie);
  return { person_id: m.person.id, email: m.person.email ?? "", cookie, csrf: m.csrf };
}

/** One session request: cookie, and for POST the Origin, CSRF token and a JSON body. */
export function call(as: Actor, method: "GET" | "POST", path: string, body?: unknown): Promise<Response> {
  const headers: Record<string, string> = { cookie: as.cookie };
  if (method === "POST") {
    headers.origin = ORIGIN;
    headers["x-csrf-token"] = as.csrf;
    headers["content-type"] = "application/json";
  }
  return mg(path, { method, headers, body: method === "POST" ? JSON.stringify(body ?? {}) : undefined });
}

/** Asserts the status and returns the JSON body. */
export async function expectJson<T = Record<string, unknown>>(res: Response, status: number): Promise<T> {
  const text = await res.text();
  if (res.status !== status) throw new Error(`expected ${status}, got ${res.status}: ${text}`);
  return JSON.parse(text) as T;
}

/** R9 as `owner`; returns the new org id. */
export async function createOrgAs(owner: Actor, name: string): Promise<string> {
  const body = await expectJson<{ org: { id: string } }>(await call(owner, "POST", "/api/onboarding/orgs", { name }), 201);
  return body.org.id;
}

export type InviteInput = { email?: string; org_role: string; crew_role?: string | null; products: string[]; shows?: string[] | null };

/** R19 as `admin`; returns the invite id and the token from its URL. */
export async function inviteAs(admin: Actor, input: InviteInput): Promise<{ id: string; token: string; url: string }> {
  const body = await expectJson<{ invite: { id: string }; url: string }>(await call(admin, "POST", "/api/org/invites", input), 201);
  return { id: body.invite.id, token: body.url.split("/invite#")[1], url: body.url };
}

/** R11 as `actor` (must succeed). */
export async function acceptAs(actor: Actor, token: string): Promise<string> {
  const body = await expectJson<{ org: { id: string } }>(await call(actor, "POST", "/api/invites/accept", { token }), 200);
  return body.org.id;
}

/** R12 join code as the org's admin sees it. */
export async function joinCodeOf(admin: Actor): Promise<string> {
  const body = await expectJson<{ join_code: string }>(await call(admin, "GET", "/api/org"), 200);
  return body.join_code;
}

/** R10 as `actor`; returns the join request id. */
export async function joinAs(actor: Actor, code: string): Promise<string> {
  const body = await expectJson<{ request: { id: string } }>(await call(actor, "POST", "/api/onboarding/join", { code }), 201);
  return body.request.id;
}

/** Opens `org_id` in the actor's session (R8). */
export async function open(actor: Actor, org_id: string): Promise<void> {
  await expectJson(await call(actor, "POST", "/api/session/org", { org_id }), 200);
}

export type ShowBody = { id: string; name: string; slug: string; mukana_event: string | null; archived: boolean; machines: { id: string; name: string }[] };

/** A slug no other test uses (slugs are unique across the platform). */
export function freshSlug(label: string): string {
  return `${label}-${randomToken(9).toLowerCase().replace(/[^a-z0-9]/g, "x")}`;
}

/** R25 as `admin`; returns the new show. */
export async function createShowAs(admin: Actor, input: { name: string; slug?: string; mukana_event?: string | null }): Promise<ShowBody> {
  const body = await expectJson<{ show: ShowBody }>(await call(admin, "POST", "/api/org/shows", { slug: freshSlug("show"), ...input }), 201);
  return body.show;
}

/** Signs a new person in and makes them platform_admin (straight into D1; no route appoints one). */
export async function platformAdminActor(label: string): Promise<Actor> {
  const actor = await signInActor(label);
  await env.DB.prepare("INSERT INTO platform_roles (person_id, role) VALUES (?, 'platform_admin')").bind(actor.person_id).run();
  return actor;
}

/** Signs a new person in and makes them licence_granter only (straight into D1; no route appoints one). */
export async function licenceGranterActor(label: string): Promise<Actor> {
  const actor = await signInActor(label);
  await env.DB.prepare("INSERT INTO platform_roles (person_id, role) VALUES (?, 'licence_granter')").bind(actor.person_id).run();
  return actor;
}

/** R49 as `granter`; returns the new grant's id. */
export async function grantAs(granter: Actor, body: Record<string, unknown>): Promise<string> {
  const res = await expectJson<{ grant: { id: string } }>(await call(granter, "POST", "/api/platform/grants", { note: "world", ...body }), 201);
  return res.grant.id;
}

/** A fresh org (through the routes) with a signed-in owner, admin and member, each on it. */
export async function smallOrg(label: string): Promise<{ org_id: string; name: string; owner: Actor; admin: Actor; member: Actor }> {
  const name = `Org ${label} ${randomToken(6)}`;
  const owner = await signInActor(`${label}-owner`);
  const org_id = await createOrgAs(owner, name);
  const admin = await signInActor(`${label}-admin`);
  const member = await signInActor(`${label}-member`);
  await acceptAs(admin, (await inviteAs(owner, { org_role: "admin", products: ["pro"] })).token);
  await acceptAs(member, (await inviteAs(owner, { org_role: "member", products: ["pro"] })).token);
  return { org_id, name, owner, admin, member };
}

/** A person who never signs in (a target only), written straight into D1. */
async function quietPerson(label: string): Promise<{ id: string; email: string }> {
  const id = newId("p");
  const email = `${label}-${randomToken(6).toLowerCase()}@example.com`;
  await env.DB.prepare("INSERT INTO people (id, email, name, status, created_at) VALUES (?, ?, ?, 'active', ?)").bind(id, email, label, Date.now()).run();
  return { id, email };
}

async function org(label: string): Promise<OrgFixture> {
  const name = `Org ${label} ${randomToken(9)}`;
  const owner = await signInActor(`${label}-owner`);
  const org_id = await createOrgAs(owner, name);
  const admin = await signInActor(`${label}-admin`);
  const member = await signInActor(`${label}-member`);
  const forger = await signInActor(`${label}-forger`);
  const adminInvite = await inviteAs(owner, { org_role: "admin", products: ["pro"] });
  await acceptAs(admin, adminInvite.token);
  await acceptAs(member, (await inviteAs(owner, { org_role: "member", products: ["pro"] })).token);
  await acceptAs(forger, (await inviteAs(owner, { org_role: "owner", products: ["pro"] })).token);
  for (const actor of [owner, admin, member, forger]) await open(actor, org_id);

  const join_code = await joinCodeOf(owner);
  const requester = await signInActor(`${label}-requester`);
  const join_request = await joinAs(requester, join_code);
  const open_invite = await inviteAs(admin, { email: `invitee-${label}-${randomToken(6).toLowerCase()}@example.com`, org_role: "member", products: ["pro"] });
  const show = await createShowAs(owner, { name: `Show ${label} ${randomToken(9)}`, slug: freshSlug(`show-${label}`) });

  const now = Date.now();
  const ids: Record<string, string> = {
    join_code,
    invite: open_invite.id,
    invite_token: open_invite.token,
    admin_invite_token: adminInvite.token,
    join_request,
    requester: requester.person_id,
    requester_email: requester.email,
    owner_email: owner.email,
    admin_email: admin.email,
    member_email: member.email,
    show: show.id,
    show_slug: show.slug,
    show_name: show.name,
  };
  for (const key of ["target", "removable", "removable2"]) {
    const p = await quietPerson(`${label}-${key}`);
    await env.DB.prepare("INSERT INTO memberships (org_id, person_id, org_role, products, status, created_at) VALUES (?, ?, 'member', '[\"pro\"]', 'active', ?)")
      .bind(org_id, p.id, now)
      .run();
    ids[key] = p.id;
    ids[`${key}_email`] = p.email;
  }
  for (const key of ["jr_approve", "jr_approve2", "jr_decline2"]) {
    const p = await quietPerson(`${label}-${key}`);
    const id = newId("jr");
    await env.DB.prepare("INSERT INTO join_requests (id, org_id, person_id, status, created_at) VALUES (?, ?, ?, 'pending', ?)").bind(id, org_id, p.id, now).run();
    ids[key] = id;
    ids[`${key}_email`] = p.email;
  }
  return { org_id, name, owner, admin, member, forger, ids };
}

export async function buildWorld(): Promise<World> {
  const a = await org("a");
  const b = await org("b");
  const granter = await licenceGranterActor("licence-granter");
  a.ids.grant_pro = await grantAs(granter, { org_id: a.org_id, product: "pro", quantity: 2 });
  a.ids.grant_edge = await grantAs(granter, { org_id: a.org_id, product: "edge", quantity: 1 });
  a.ids.grant_spare = await grantAs(granter, { org_id: a.org_id, product: "pro", quantity: 1, starts_at: new Date(Date.now() + 365 * 24 * 3600_000).toISOString() });
  b.ids.grant_pro = await grantAs(granter, { org_id: b.org_id, product: "pro", quantity: 1 });
  return { a, b, platform: await platformAdminActor("platform-admin"), granter };
}

/** Everything of `f` that must never appear in another org's answers. */
export function secretsOf(f: OrgFixture): string[] {
  const { ids } = f;
  return [
    f.name,
    ids.join_code,
    ids.join_code.replace("-", ""),
    ids.invite_token,
    ids.admin_invite_token,
    ids.show,
    ids.show_slug,
    ids.show_name,
    ...Object.entries(ids)
      .filter(([k]) => k.endsWith("_email") || k.startsWith("grant_"))
      .map(([, v]) => v),
  ];
}

/** Request headers for one attempt: session cookie + Origin + CSRF for people, DPoP for machines. */
export async function headersFor(as: Actor | MachineActor, method: string, path: string): Promise<Record<string, string>> {
  if ("machine_id" in as) return as.auth(method, ORIGIN + path);
  return { cookie: as.cookie, origin: ORIGIN, "x-csrf-token": as.csrf };
}
