// Two organisations with the same shape, so every route can be tried from one against the other.
// Sign-in arrives in a later task; until then sessions are written straight into D1 exactly as the
// session code will store them (HMAC-SHA256(SESSION_KEY, id), CSRF token alongside).
import { env } from "cloudflare:test";
import { hmacHex, newId, randomToken } from "../src/lib/crypto";
import { ORIGIN } from "./helpers";

export const SESSION_COOKIE = "__Host-cvm_session";

/** A signed-in person: the Cookie header value and the CSRF token of their session. */
export type Actor = { person_id: string; cookie: string; csrf: string };

/** A machine (later tasks): builds its own Authorization + DPoP headers for one request. */
export type MachineActor = { machine_id: string; auth(method: string, url: string): Promise<Record<string, string>> };

export type OrgFixture = {
  org_id: string;
  owner: Actor;
  admin: Actor;
  member: Actor;
  /** Resource ids in this org (shows, invites, ...), filled as later tasks add resources. */
  ids: Record<string, string>;
};

export type World = { a: OrgFixture; b: OrgFixture };

const DAY = 86_400_000;

async function person(label: string, now: number): Promise<string> {
  const id = newId("p");
  await env.DB.batch([
    env.DB.prepare("INSERT INTO people (id, email, name, status, created_at, last_sign_in_at) VALUES (?, ?, ?, 'active', ?, ?)").bind(
      id,
      `${label}.${id.slice(2, 8).toLowerCase()}@example.com`,
      label,
      now,
      now,
    ),
    env.DB.prepare("INSERT INTO sign_ins (provider, subject, person_id, email, email_verified, created_at) VALUES ('google', ?, ?, NULL, 0, ?)").bind(
      `sub-${id}`,
      id,
      now,
    ),
  ]);
  return id;
}

async function signedIn(person_id: string, org_id: string, now: number): Promise<Actor> {
  const sessionId = randomToken(32);
  const csrf = randomToken(32);
  const idHash = await hmacHex(env.SESSION_KEY, sessionId);
  await env.DB.prepare(
    "INSERT INTO sessions (id_hash, person_id, current_org, acting, csrf, created_at, last_seen_at, expires_at) VALUES (?, ?, ?, 0, ?, ?, ?, ?)",
  )
    .bind(idHash, person_id, org_id, csrf, now, now, now + 7 * DAY)
    .run();
  return { person_id, cookie: `${SESSION_COOKIE}=${sessionId}`, csrf };
}

async function org(label: string): Promise<OrgFixture> {
  const now = Date.now();
  const org_id = newId("o");
  const owner = await person(`${label}-owner`, now);
  const admin = await person(`${label}-admin`, now);
  const member = await person(`${label}-member`, now);
  const membership = env.DB.prepare(
    "INSERT INTO memberships (org_id, person_id, org_role, crew_role, products, shows, status, created_at, created_by) VALUES (?, ?, ?, NULL, '[\"pro\"]', NULL, 'active', ?, ?)",
  );
  await env.DB.batch([
    env.DB.prepare("INSERT INTO orgs (id, name, status, founding, join_code, created_at, created_by) VALUES (?, ?, 'active', 0, ?, ?, ?)").bind(
      org_id,
      `Org ${label} ${org_id}`,
      randomToken(9),
      now,
      owner,
    ),
    membership.bind(org_id, owner, "owner", now, owner),
    membership.bind(org_id, admin, "admin", now, owner),
    membership.bind(org_id, member, "member", now, owner),
  ]);
  return {
    org_id,
    owner: await signedIn(owner, org_id, now),
    admin: await signedIn(admin, org_id, now),
    member: await signedIn(member, org_id, now),
    ids: {},
  };
}

export async function buildWorld(): Promise<World> {
  return { a: await org("a"), b: await org("b") };
}

/** Request headers for one attempt: session cookie + Origin + CSRF for people, DPoP for machines. */
export async function headersFor(as: Actor | MachineActor, method: string, path: string): Promise<Record<string, string>> {
  if ("machine_id" in as) return as.auth(method, ORIGIN + path);
  return { cookie: as.cookie, origin: ORIGIN, "x-csrf-token": as.csrf };
}
