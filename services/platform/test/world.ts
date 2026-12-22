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
import { freshIp, freshWho, me, mustSignIn, sharedIdp, type Who } from "./fakeIdp";
import { mg, ORIGIN } from "./helpers";
import { machineKey, type MachineKey } from "./machineKey";

export const SESSION_COOKIE = "__Host-cvm_session";

/** A signed-in person: the Cookie header value and the CSRF token of their session. */
export type Actor = { person_id: string; email: string; cookie: string; csrf: string };

/**
 * A signed-in machine: its key, its current access token and refresh credential, and the headers
 * for one request (`Authorization: DPoP <access>` when it has one, plus a DPoP proof made with its
 * key). `access` and `refresh` are plain fields, so a test can swap in another machine's to try a
 * copied credential.
 */
export type MachineActor = {
  machine_id: string;
  key: MachineKey;
  access: string;
  refresh: string;
  auth(method: string, url: string): Promise<Record<string, string>>;
};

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
   * `grant_pro` (and for A `grant_edge`, `grant_spare`: grants on the org), `et` + `et_token` (an
   * enrolment token and its secret), and the emails of the people in it.
   */
  ids: Record<string, string>;
  /** The org's signed-in `pro` machine (on the org's show). */
  machine: MachineActor;
  /** The key that asked for `ids.device_code` (approved, not yet collected). */
  pending_key: MachineKey;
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
  // A fresh client IP per call, so per-IP limits (ACTIVATE_LIMITER) trip only where a test wants.
  const headers: Record<string, string> = { cookie: as.cookie, "cf-connecting-ip": freshIp() };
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

async function org(label: string): Promise<Omit<OrgFixture, "machine" | "pending_key"> & Partial<Pick<OrgFixture, "machine" | "pending_key">>> {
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
  const a = (await org("a")) as OrgFixture;
  const b = (await org("b")) as OrgFixture;
  const granter = await licenceGranterActor("licence-granter");
  a.ids.grant_pro = await grantAs(granter, { org_id: a.org_id, product: "pro", quantity: 2 });
  a.ids.grant_edge = await grantAs(granter, { org_id: a.org_id, product: "edge", quantity: 1 });
  a.ids.grant_spare = await grantAs(granter, { org_id: a.org_id, product: "pro", quantity: 1, starts_at: new Date(Date.now() + 365 * 24 * 3600_000).toISOString() });
  b.ids.grant_pro = await grantAs(granter, { org_id: b.org_id, product: "pro", quantity: 1 });
  for (const f of [a, b]) await machines(f);
  return { a, b, platform: await platformAdminActor("platform-admin"), granter };
}

/**
 * The org's machines, signed in through the device routes by its member: `machine` (a `pro`
 * machine on the org's show, with key, access token and refresh credential), plus two device codes
 * left mid-flow: `user_code` / `device_code` approved into the org but not yet collected (by the key
 * in `pending_key`), and `denied_code` denied by the org; and an enrolment token made by its admin
 * (`et` its id, `et_token` the token).
 */
async function machines(f: OrgFixture): Promise<void> {
  f.machine = await signInMachine(f.member, { name: `Machine ${f.ids.show_name}`, show_id: f.ids.show });
  f.ids.machine = f.machine.machine_id;
  f.pending_key = await machineKey();
  const pending = await deviceCode(f.pending_key, { product: "pro", machine: { name: "Pending", os: "windows", kind_hint: null } });
  await expectJson(await call(f.member, "POST", "/api/activate/approve", { user_code: pending.user_code }), 200);
  f.ids.user_code = pending.user_code;
  f.ids.device_code = pending.device_code;
  const denied = await deviceCode(await machineKey(), { product: "pro", machine: { name: "Denied", os: "macos", kind_hint: null } });
  await expectJson(await call(f.member, "POST", "/api/activate/deny", { user_code: denied.user_code }), 200);
  f.ids.denied_code = denied.user_code;
  // An enrolment token of the org (R31): its id, and the token itself (a secret of the org).
  const et = await expectJson<{ id: string; token: string }>(await call(f.admin, "POST", "/api/org/enrolment-tokens", { product: "pro", expires_in_hours: 24, max_uses: 5, note: "world" }), 201);
  f.ids.et = et.id;
  f.ids.et_token = et.token;
}

export const DEVICE_GRANT = "urn:ietf:params:oauth:grant-type:device_code";

/** A machine actor over `key` with these credentials (both may be "" for a key with no machine yet). */
export function machineActor(machine_id: string, key: MachineKey, access: string, refresh: string): MachineActor {
  const m: MachineActor = {
    machine_id,
    key,
    access,
    refresh,
    async auth(method, url) {
      const h: Record<string, string> = { "cf-connecting-ip": freshIp(), DPoP: await m.key.proof(method, url, m.access ? { accessToken: m.access } : {}) };
      if (m.access) h.authorization = `DPoP ${m.access}`;
      return h;
    },
  };
  return m;
}

/**
 * One machine request: a DPoP proof made with `key` for this method and path, `Authorization: DPoP
 * <access>` when `access` is given (the proof then carries its `ath`), and a JSON body for POST.
 */
export async function machineCall(key: MachineKey, method: "GET" | "POST", path: string, o: { body?: unknown; access?: string; headers?: Record<string, string> } = {}): Promise<Response> {
  const headers: Record<string, string> = { "cf-connecting-ip": freshIp(), DPoP: await key.proof(method, ORIGIN + path, o.access ? { accessToken: o.access } : {}), ...o.headers };
  if (o.access) headers.authorization = `DPoP ${o.access}`;
  if (method === "POST") headers["content-type"] = "application/json";
  return mg(path, { method, headers, body: method === "POST" ? JSON.stringify(o.body ?? {}) : undefined });
}

export type DeviceCodeBody = { device_code: string; user_code: string; verification_uri: string; verification_uri_complete: string; expires_in: number; interval: number };
export type MachineGrantBody = {
  machine_id: string;
  org: { id: string; name: string };
  show: { id: string; name: string; slug: string } | null;
  kind: "venue" | "cloud";
  access_token: string;
  token_type: "DPoP";
  expires_in: number;
  refresh_token: string;
  lease: string;
};

export type DeviceInput = { product: string; machine: { name: string; os: string; kind_hint: "venue" | "cloud" | null } };

/** R37 with `key` (must succeed). */
export async function deviceCode(key: MachineKey, body: DeviceInput = { product: "pro", machine: { name: "Studio PC", os: "windows", kind_hint: null } }): Promise<DeviceCodeBody> {
  return expectJson<DeviceCodeBody>(await machineCall(key, "POST", "/api/device/code", { body }), 200);
}

/** R38 with `key`. */
export function pollToken(key: MachineKey, device_code: string): Promise<Response> {
  return machineCall(key, "POST", "/api/device/token", { body: { grant_type: DEVICE_GRANT, device_code } });
}

/** A whole device sign-in: R37 with a new key, R35 by `approver` (in their current org), R38. */
export async function signInMachine(
  approver: Actor,
  o: { product?: string; name?: string; os?: string; kind_hint?: "venue" | "cloud" | null; show_id?: string } = {},
): Promise<MachineActor & { grant: MachineGrantBody }> {
  const key = await machineKey();
  const code = await deviceCode(key, { product: o.product ?? "pro", machine: { name: o.name ?? "Studio PC", os: o.os ?? "windows", kind_hint: o.kind_hint ?? null } });
  await expectJson(await call(approver, "POST", "/api/activate/approve", { user_code: code.user_code, ...(o.show_id ? { show_id: o.show_id } : {}) }), 200);
  const grant = await expectJson<MachineGrantBody>(await pollToken(key, code.device_code), 200);
  return Object.assign(machineActor(grant.machine_id, key, grant.access_token, grant.refresh_token), { grant });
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
    ids.machine,
    ids.user_code,
    ids.device_code,
    ids.denied_code,
    ids.et,
    ids.et_token,
    f.machine.access,
    f.machine.refresh,
    ...Object.entries(ids)
      .filter(([k]) => k.endsWith("_email") || k.startsWith("grant_"))
      .map(([, v]) => v),
  ];
}

/** Request headers for one attempt: session cookie + Origin + CSRF for people, DPoP for machines. */
export async function headersFor(as: Actor | MachineActor, method: string, path: string): Promise<Record<string, string>> {
  if ("machine_id" in as) return as.auth(method, ORIGIN + path);
  return { cookie: as.cookie, origin: ORIGIN, "x-csrf-token": as.csrf, "cf-connecting-ip": freshIp() };
}

export type EnrolmentTokenInput = { product: string; show_id?: string | null; expires_in_hours: number; max_uses: number; note?: string | null };

/** R31 as `admin`; returns the token id and the token (shown once). */
export async function enrolmentTokenAs(admin: Actor, input: Partial<EnrolmentTokenInput> = {}): Promise<{ id: string; token: string }> {
  return expectJson<{ id: string; token: string }>(await call(admin, "POST", "/api/org/enrolment-tokens", { product: "pro", expires_in_hours: 24, max_uses: 10, ...input }), 201);
}

/** R39 with `key`. */
export function enrolCall(key: MachineKey, enrolment_token: string, machine: { name: string; os: string; kind_hint: "venue" | "cloud" | null } = { name: "Cloud VM", os: "windows", kind_hint: null }, headers: Record<string, string> = {}): Promise<Response> {
  return machineCall(key, "POST", "/api/machine/enrol", { body: { enrolment_token, machine }, headers });
}
