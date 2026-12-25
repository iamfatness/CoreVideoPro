// Memberships: validation, adding, updating, suspending and removing.
//
// Rules (docs/reference/platform-api.md R16, R17):
// - only an owner grants `owner`, or changes or removes an owner (403 owner-only);
// - the last active owner cannot be demoted, suspended or removed (409 last-owner), checked inside
//   the same statement that writes, so two racing changes cannot both pass;
// - nobody suspends or removes themselves (409 self), and a platform admin acting for the org
//   changes nothing about their own membership (409 self): acting is support, never a way to a
//   membership;
// - a removed, suspended or demoted person's open invites that they could no longer make are
//   revoked in the same batch (revokeLapsedInvites);
// - writers take the AuditActor from orgActor(ctx) (src/orgs/guards.ts): kind `platform` while acting;
// - a `shows` allow-list may name only this org's shows (400 bad-shows, checked by every writer:
//   R16 here, R19 createInvite, R22 approve; R68 adds only the guarded org's show it resolved);
// - a suspended or removed person loses the org at once: their sessions pointing at it are cleared
//   in the same batch, and getSession / the org guards refuse it on any other session's next request.
// Every statement here binds org_id from OrgCtx.id.

import { auditWhen, type AuditActor } from "../lib/audit";
import { HttpError, isoTime } from "../lib/http";
import { assertShowsInOrg, SHOW_ID_RE } from "../shows/shows";
import type { OrgCtx, OrgRole } from "./guards";
import { ALL_PRODUCTS } from "./orgs";

export const ORG_ROLES: readonly OrgRole[] = ["owner", "admin", "member"];
export const CREW_ROLES = ["td", "a1", "a2", "gfx", "producer"] as const;
export const MAX_SHOWS = 200;


export type MembershipFields = { org_role: OrgRole; crew_role: string | null; products: string[]; shows: string[] | null };
export type MembershipPatch = Partial<MembershipFields> & { status?: "active" | "suspended" };

export type PersonView = {
  person_id: string;
  email: string | null;
  /** Shown beside the email: a Microsoft (or unverified Google) address is only a claim. */
  email_verified: boolean;
  name: string;
  org_role: OrgRole;
  crew_role: string | null;
  products: string[];
  shows: string[] | null;
  status: string;
  last_sign_in_at: string | null;
};

function bad(code: string): never {
  throw new HttpError(400, code);
}

export function parseOrgRole(v: unknown): OrgRole {
  if (typeof v !== "string" || !(ORG_ROLES as readonly string[]).includes(v)) bad("bad-org-role");
  return v as OrgRole;
}

/** crew_role: one of CREW_ROLES or null (absent = null). */
export function parseCrewRole(v: unknown): string | null {
  if (v === undefined || v === null) return null;
  if (typeof v !== "string" || !(CREW_ROLES as readonly string[]).includes(v)) bad("bad-crew-role");
  return v;
}

/** products: a duplicate-free subset of ALL_PRODUCTS ["pro","edge","volt","connect"], returned in that order. */
export function parseProducts(v: unknown): string[] {
  if (!Array.isArray(v) || v.some((p) => typeof p !== "string" || !(ALL_PRODUCTS as readonly string[]).includes(p)) || new Set(v).size !== v.length) {
    bad("bad-products");
  }
  return ALL_PRODUCTS.filter((p) => (v as string[]).includes(p));
}

/** shows: null (every show) or a duplicate-free array of show ids (absent = null). */
export function parseShows(v: unknown): string[] | null {
  if (v === undefined || v === null) return null;
  if (!Array.isArray(v) || v.length > MAX_SHOWS || v.some((s) => typeof s !== "string" || !SHOW_ID_RE.test(s)) || new Set(v).size !== v.length) {
    bad("bad-shows");
  }
  return v as string[];
}

/** The membership an admin picks (R19 invite, R22 approve): org_role and products required. */
export function parseMembershipFields(body: Record<string, unknown>): MembershipFields {
  return { org_role: parseOrgRole(body.org_role), crew_role: parseCrewRole(body.crew_role), products: parseProducts(body.products), shows: parseShows(body.shows) };
}

/** R16 patch: any of org_role, crew_role, products, shows, status; at least one. */
export function parsePatch(body: Record<string, unknown>): MembershipPatch {
  const patch: MembershipPatch = {};
  if ("org_role" in body) patch.org_role = parseOrgRole(body.org_role);
  if ("crew_role" in body) patch.crew_role = parseCrewRole(body.crew_role);
  if ("products" in body) patch.products = parseProducts(body.products);
  if ("shows" in body) patch.shows = parseShows(body.shows);
  if ("status" in body) {
    if (body.status !== "active" && body.status !== "suspended") bad("bad-status");
    patch.status = body.status;
  }
  if (Object.keys(patch).length === 0) bad("nothing-to-change");
  return patch;
}

function parseList(value: string | null): string[] | null {
  return value === null ? null : (JSON.parse(value) as string[]);
}

type PersonRow = Omit<PersonView, "products" | "shows" | "last_sign_in_at" | "email_verified"> & { email_verified: number; products: string; shows: string | null; last_sign_in_at: number | null };

const PERSON_SELECT = `SELECT m.person_id, p.email, p.email_verified, p.name, m.org_role, m.crew_role, m.products, m.shows, m.status, p.last_sign_in_at
  FROM memberships m JOIN people p ON p.id = m.person_id`;

function view(r: PersonRow): PersonView {
  return { ...r, email_verified: r.email_verified === 1, products: parseList(r.products) ?? [], shows: parseList(r.shows), last_sign_in_at: isoTime(r.last_sign_in_at) };
}

/** Everyone in the org (R15). */
export async function listPeople(db: D1Database, org: OrgCtx): Promise<PersonView[]> {
  const { results } = await db.prepare(`${PERSON_SELECT} WHERE m.org_id = ? ORDER BY m.created_at, m.person_id LIMIT 1000`).bind(org.id).all<PersonRow>();
  return results.map(view);
}

/** One person in the org, or null. */
export async function personIn(db: D1Database, org: OrgCtx, person_id: string): Promise<PersonView | null> {
  const r = await db.prepare(`${PERSON_SELECT} WHERE m.org_id = ? AND m.person_id = ?`).bind(org.id, person_id).first<PersonRow>();
  return r ? view(r) : null;
}

/**
 * Statements adding a membership in `org_id` (nothing when the person already has one) and its
 * `membership.add` audit row. `when` (SQL + binds) gates the insert, so it can ride on another
 * write in the same batch (an approved join request, a consumed invite).
 */
export function addMembership(
  db: D1Database,
  m: MembershipFields & { org_id: string; person_id: string; last_used_at?: number | null },
  actor: AuditActor,
  now: number,
  when: { sql: string; binds: unknown[] } = { sql: "1", binds: [] },
): D1PreparedStatement[] {
  return [
    db
      .prepare(
        `INSERT INTO memberships (org_id, person_id, org_role, crew_role, products, shows, status, created_at, created_by, last_used_at)
         SELECT ?, ?, ?, ?, ?, ?, 'active', ?, ?, ? WHERE ${when.sql} ON CONFLICT (org_id, person_id) DO NOTHING`,
      )
      .bind(m.org_id, m.person_id, m.org_role, m.crew_role, JSON.stringify(m.products), m.shows === null ? null : JSON.stringify(m.shows), now, actor.id, m.last_used_at ?? null, ...when.binds),
    auditWhen(db, { at: now, org_id: m.org_id, actor, action: "membership.add", target: m.person_id, detail: m.org_role }, "changes() = 1"),
  ];
}

/** Clears current_org on the person's (non-acting) sessions in this org once they are no longer an active member. */
function dropSessions(db: D1Database, org_id: string, person_id: string): D1PreparedStatement {
  return db
    .prepare(
      "UPDATE sessions SET current_org = NULL WHERE person_id = ? AND current_org = ? AND acting = 0 AND NOT EXISTS (SELECT 1 FROM memberships WHERE org_id = ? AND person_id = ? AND status = 'active')",
    )
    .bind(person_id, org_id, org_id, person_id);
}

/**
 * Open invites in `org_id` created by `person_id` that their creator could no longer make: the
 * creator has no active membership, or is no longer an owner (owner invites) or an admin or owner
 * (any invite). Correlated on `invites`; binds: org_id, person_id, now.
 */
const LAPSED_INVITES = `org_id = ? AND created_by = ? AND used_at IS NULL AND revoked_at IS NULL AND expires_at > ?
  AND NOT EXISTS (SELECT 1 FROM memberships m WHERE m.org_id = invites.org_id AND m.person_id = invites.created_by AND m.status = 'active'
    AND (m.org_role = 'owner' OR (m.org_role = 'admin' AND invites.org_role <> 'owner')))`;

/**
 * Revokes `person_id`'s open invites in the org that outlived their standing (removed, suspended,
 * demoted), each audited `invite.revoke` by whoever made the change. Batched after the membership
 * write, so it sees the membership as it now is; a change that keeps the standing revokes nothing.
 */
function revokeLapsedInvites(db: D1Database, org_id: string, person_id: string, actor: AuditActor, now: number): D1PreparedStatement[] {
  return [
    db
      .prepare(
        `INSERT INTO audit (at, org_id, actor_kind, actor_id, actor_label, action, target, outcome, detail)
         SELECT ?, ?, ?, ?, ?, 'invite.revoke', id, 'ok', 'creator-lapsed' FROM invites WHERE ${LAPSED_INVITES}`,
      )
      .bind(now, org_id, actor.kind, actor.id, actor.label, org_id, person_id, now),
    db.prepare(`UPDATE invites SET revoked_at = ? WHERE ${LAPSED_INVITES}`).bind(now, org_id, person_id, now),
  ];
}

/** SQL (binds: org_id, person_id) true when another active owner remains besides person_id. */
const ANOTHER_OWNER = "EXISTS (SELECT 1 FROM memberships o WHERE o.org_id = ? AND o.org_role = 'owner' AND o.status = 'active' AND o.person_id <> ?)";

type Current = { org_role: OrgRole; status: string };

async function current(db: D1Database, org: OrgCtx, person_id: string): Promise<Current | null> {
  return db.prepare("SELECT org_role, status FROM memberships WHERE org_id = ? AND person_id = ?").bind(org.id, person_id).first<Current>();
}

/** 409 last-owner when the row still looks as it did; 409 conflict when it changed meanwhile. */
async function refuseChanged(db: D1Database, org: OrgCtx, person_id: string, before: Current): Promise<never> {
  const now = await current(db, org, person_id);
  if (!now) throw new HttpError(404, "not-found");
  if (now.org_role !== before.org_role || now.status !== before.status) throw new HttpError(409, "conflict");
  throw new HttpError(409, "last-owner");
}

/** R16. Returns the person as they are after the change. */
export async function updateMembership(db: D1Database, org: OrgCtx, actor: AuditActor, person_id: string, patch: MembershipPatch, now: number): Promise<PersonView> {
  if (org.acting && person_id === actor.id) throw new HttpError(409, "self");
  const before = await current(db, org, person_id);
  if (!before) throw new HttpError(404, "not-found");
  if ((patch.org_role === "owner" || before.org_role === "owner") && org.role !== "owner") throw new HttpError(403, "owner-only");
  if (person_id === actor.id && patch.status === "suspended") throw new HttpError(409, "self");
  if (patch.shows !== undefined) await assertShowsInOrg(db, org.id, patch.shows);

  const sets: string[] = [];
  const binds: unknown[] = [];
  if (patch.org_role !== undefined) (sets.push("org_role = ?"), binds.push(patch.org_role));
  if (patch.crew_role !== undefined) (sets.push("crew_role = ?"), binds.push(patch.crew_role));
  if (patch.products !== undefined) (sets.push("products = ?"), binds.push(JSON.stringify(patch.products)));
  if (patch.shows !== undefined) (sets.push("shows = ?"), binds.push(patch.shows === null ? null : JSON.stringify(patch.shows)));
  if (patch.status !== undefined) (sets.push("status = ?"), binds.push(patch.status));

  // The row must still be what the checks above saw; taking away an active owner needs another one.
  const losesOwner = before.org_role === "owner" && before.status === "active" && ((patch.org_role ?? "owner") !== "owner" || patch.status === "suspended");
  let where = "org_id = ? AND person_id = ? AND org_role = ? AND status = ?";
  const whereBinds: unknown[] = [org.id, person_id, before.org_role, before.status];
  if (losesOwner) {
    where += ` AND ${ANOTHER_OWNER}`;
    whereBinds.push(org.id, person_id);
  }
  const suspending = patch.status === "suspended" && before.status !== "suspended";
  const action = suspending ? "membership.suspend" : "membership.update";
  const [updated] = await db.batch([
    db.prepare(`UPDATE memberships SET ${sets.join(", ")} WHERE ${where}`).bind(...binds, ...whereBinds),
    auditWhen(db, { at: now, org_id: org.id, actor, action, target: person_id, detail: Object.keys(patch).sort().join(",") }, "changes() = 1"),
    dropSessions(db, org.id, person_id),
    ...revokeLapsedInvites(db, org.id, person_id, actor, now),
  ]);
  if (updated.meta.changes !== 1) await refuseChanged(db, org, person_id, before);
  return (await personIn(db, org, person_id)) as PersonView;
}

/** R17. */
export async function removeMembership(db: D1Database, org: OrgCtx, actor: AuditActor, person_id: string, now: number): Promise<void> {
  if (org.acting && person_id === actor.id) throw new HttpError(409, "self");
  const before = await current(db, org, person_id);
  if (!before) throw new HttpError(404, "not-found");
  if (before.org_role === "owner" && org.role !== "owner") throw new HttpError(403, "owner-only");
  if (person_id === actor.id) throw new HttpError(409, "self");
  const losesOwner = before.org_role === "owner" && before.status === "active";
  const [deleted] = await db.batch([
    db
      .prepare(`DELETE FROM memberships WHERE org_id = ? AND person_id = ? AND org_role = ? AND status = ?${losesOwner ? ` AND ${ANOTHER_OWNER}` : ""}`)
      .bind(org.id, person_id, before.org_role, before.status, ...(losesOwner ? [org.id, person_id] : [])),
    auditWhen(db, { at: now, org_id: org.id, actor, action: "membership.remove", target: person_id }, "changes() = 1"),
    dropSessions(db, org.id, person_id),
    ...revokeLapsedInvites(db, org.id, person_id, actor, now),
  ]);
  if (deleted.meta.changes !== 1) await refuseChanged(db, org, person_id, before);
}

/**
 * `products` with `product` added: the known products in ALL_PRODUCTS order, then any other value
 * the row already held, unchanged (nothing is dropped).
 */
export function withProduct(products: string[], product: string): string[] {
  const all = new Set([...products, product]);
  const known = ALL_PRODUCTS.filter((p) => all.has(p)) as string[];
  return [...known, ...products.filter((p) => !(ALL_PRODUCTS as readonly string[]).includes(p))];
}

/** `shows` with `show_id` added: null (every show) stays null; at most MAX_SHOWS (400 bad-shows). */
export function withShow(shows: string[] | null, show_id: string): string[] | null {
  if (shows === null || shows.includes(show_id)) return shows;
  if (shows.length >= MAX_SHOWS) bad("bad-shows");
  return [...shows, show_id];
}

type CrewTarget = { org_role: OrgRole; status: string; products: string; shows: string | null; crew_role: string | null };

/**
 * R68 for an existing member: the show joins their allow-list (null stays null) and `connect` their
 * products, and `crew_role` is set only when they had none (an org-wide role is never overwritten).
 * Refused before anything is written: acting on yourself (409 self), not in the org (404), a
 * suspended membership (409 suspended), an owner target for a non-owner (403 owner-only, as R16),
 * already `connect` crew of this show (409 already-crew). One guarded UPDATE on the values just
 * read, so a change made meanwhile is 409 conflict and never overwritten. Audited
 * `membership.update` (detail the changed keys) in the same batch. `show_id` must be a show of the
 * guarded org (the caller resolved it with showInOrg).
 */
export async function addShowToMembership(
  db: D1Database,
  org: OrgCtx,
  actor: AuditActor,
  person_id: string,
  show_id: string,
  crew_role: string | null,
  now: number,
): Promise<PersonView> {
  if (org.acting && person_id === actor.id) throw new HttpError(409, "self");
  const before = await db
    .prepare("SELECT org_role, status, products, shows, crew_role FROM memberships WHERE org_id = ? AND person_id = ?")
    .bind(org.id, person_id)
    .first<CrewTarget>();
  if (!before) throw new HttpError(404, "not-found");
  if (before.status !== "active") throw new HttpError(409, "suspended");
  if (before.org_role === "owner" && org.role !== "owner") throw new HttpError(403, "owner-only");
  const products = parseList(before.products) ?? [];
  const shows = parseList(before.shows);
  if (products.includes("connect") && (shows === null || shows.includes(show_id))) throw new HttpError(409, "already-crew");

  const nextProducts = withProduct(products, "connect");
  const nextShows = withShow(shows, show_id);
  const nextRole = before.crew_role ?? crew_role;
  const changed = [
    ...(nextRole !== before.crew_role ? ["crew_role"] : []),
    ...(JSON.stringify(nextProducts) !== JSON.stringify(products) ? ["products"] : []),
    ...(JSON.stringify(nextShows) !== JSON.stringify(shows) ? ["shows"] : []),
  ];
  const [updated] = await db.batch([
    db
      .prepare(
        `UPDATE memberships SET products = ?, shows = ?, crew_role = ?
         WHERE org_id = ? AND person_id = ? AND status = 'active' AND org_role = ? AND products = ? AND shows IS ? AND crew_role IS ?`,
      )
      .bind(
        JSON.stringify(nextProducts),
        nextShows === null ? null : JSON.stringify(nextShows),
        nextRole,
        org.id,
        person_id,
        before.org_role,
        before.products,
        before.shows,
        before.crew_role,
      ),
    auditWhen(db, { at: now, org_id: org.id, actor, action: "membership.update", target: person_id, detail: changed.join(",") }, "changes() = 1"),
  ]);
  if (updated.meta.changes !== 1) throw new HttpError(409, "conflict");
  return (await personIn(db, org, person_id)) as PersonView;
}
