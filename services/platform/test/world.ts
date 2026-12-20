// Two organisations with the same shape, so every route can be tried from one against the other.
// Every actor signs in through FakeIdp (test/fakeIdp.ts), exactly as a browser does. Organisations
// and memberships are written straight into D1 until the onboarding routes exist; each actor then
// opens their organisation with POST /api/session/org.
import { env } from "cloudflare:test";
import { newId, randomToken } from "../src/lib/crypto";
import { freshWho, me, mustSignIn, sharedIdp } from "./fakeIdp";
import { mg, ORIGIN } from "./helpers";

export const SESSION_COOKIE = "__Host-cvm_session";

/** A signed-in person: the Cookie header value and the CSRF token of their session. */
export type Actor = { person_id: string; cookie: string; csrf: string };

/** A machine (later tasks): builds its own Authorization + DPoP headers for one request. */
export type MachineActor = { machine_id: string; auth(method: string, url: string): Promise<Record<string, string>> };

export type OrgFixture = {
  org_id: string;
  /** The org's name (never in another org's answers). */
  name: string;
  owner: Actor;
  admin: Actor;
  member: Actor;
  /** Resource ids in this org (shows, invites, ...), filled as later tasks add resources. */
  ids: Record<string, string>;
};

export type World = { a: OrgFixture; b: OrgFixture };

/** Signs a new Google person in; returns their id, session cookie and CSRF token. */
async function person(label: string): Promise<Actor> {
  const cookie = await mustSignIn(await sharedIdp(), "google", freshWho("google", label));
  const m = await me(cookie);
  return { person_id: m.person.id, cookie, csrf: m.csrf };
}

/** Opens `org_id` in the actor's session (R8). */
async function open(actor: Actor, org_id: string): Promise<void> {
  const res = await mg("/api/session/org", {
    method: "POST",
    headers: { cookie: actor.cookie, origin: ORIGIN, "x-csrf-token": actor.csrf, "content-type": "application/json" },
    body: JSON.stringify({ org_id }),
  });
  if (res.status !== 200) throw new Error(`open org failed: ${res.status} ${await res.text()}`);
}

async function org(label: string): Promise<OrgFixture> {
  const now = Date.now();
  const org_id = newId("o");
  const owner = await person(`${label}-owner`);
  const admin = await person(`${label}-admin`);
  const member = await person(`${label}-member`);
  const membership = env.DB.prepare(
    "INSERT INTO memberships (org_id, person_id, org_role, crew_role, products, shows, status, created_at, created_by) VALUES (?, ?, ?, NULL, '[\"pro\"]', NULL, 'active', ?, ?)",
  );
  await env.DB.batch([
    env.DB.prepare("INSERT INTO orgs (id, name, status, founding, join_code, created_at, created_by) VALUES (?, ?, 'active', 0, ?, ?, ?)").bind(
      org_id,
      `Org ${label} ${org_id}`,
      randomToken(9),
      now,
      owner.person_id,
    ),
    membership.bind(org_id, owner.person_id, "owner", now, owner.person_id),
    membership.bind(org_id, admin.person_id, "admin", now, owner.person_id),
    membership.bind(org_id, member.person_id, "member", now, owner.person_id),
  ]);
  for (const actor of [owner, admin, member]) await open(actor, org_id);
  return { org_id, name: `Org ${label} ${org_id}`, owner, admin, member, ids: {} };
}

export async function buildWorld(): Promise<World> {
  return { a: await org("a"), b: await org("b") };
}

/** Request headers for one attempt: session cookie + Origin + CSRF for people, DPoP for machines. */
export async function headersFor(as: Actor | MachineActor, method: string, path: string): Promise<Record<string, string>> {
  if ("machine_id" in as) return as.auth(method, ORIGIN + path);
  return { cookie: as.cookie, origin: ORIGIN, "x-csrf-token": as.csrf };
}
