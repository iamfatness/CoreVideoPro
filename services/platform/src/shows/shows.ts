// Shows (R24-R26) and the membership show allow-list check.
//
// A show belongs to one organisation. Its slug names tally and remote URLs, so it is unique across
// every organisation (spec 13, call 9): 409 slug-taken comes from the UNIQUE index, never from a
// read-then-write. Who may open a show lives on the membership only (its `shows` allow-list, null =
// every show; spec 13, call 2); the show itself has no crew list. Owners and admins (and a platform
// admin acting for the org) see every show; members see their allow-list. Shows are archived, never
// deleted. Every statement here binds org_id from OrgCtx.id (or the org id a caller verified).

import { auditWhen, type AuditActor } from "../lib/audit";
import { newId } from "../lib/crypto";
import { HttpError } from "../lib/http";
import type { OrgCtx } from "../orgs/guards";
import { cleanOrgName } from "../orgs/orgs";

export const SLUG_RE = /^[a-z0-9-]{3,48}$/;
/** A Mukana event key (spec 9.4: `officehours` to start). */
export const MUKANA_EVENT_RE = /^[A-Za-z0-9_-]{1,64}$/;
export const SHOW_ID_RE = /^s_[A-Za-z0-9_-]{16}$/;
const MAX_SHOWS_LISTED = 1000;

export type ShowRow = { id: string; org_id: string; name: string; slug: string; mukana_event: string | null; archived: number; created_at: number };

/** R24 shape. `machines` is filled once machines exist (Task 7); until then it is always empty. */
export type ShowView = { id: string; name: string; slug: string; mukana_event: string | null; archived: boolean; machines: { id: string; name: string }[] };

export type ShowInput = { name: string; slug: string; mukana_event: string | null };
export type ShowPatch = Partial<ShowInput> & { archived?: boolean };

function bad(code: string): never {
  throw new HttpError(400, code);
}

function parseName(v: unknown): string {
  return cleanOrgName(v) ?? bad("bad-name");
}

function parseSlug(v: unknown): string {
  if (typeof v !== "string" || !SLUG_RE.test(v)) bad("bad-slug");
  return v;
}

/** absent/null = none. */
function parseMukanaEvent(v: unknown): string | null {
  if (v === undefined || v === null) return null;
  if (typeof v !== "string" || !MUKANA_EVENT_RE.test(v)) bad("bad-mukana-event");
  return v;
}

/** R25 body: `{name, slug, mukana_event?}`. */
export function parseShowInput(body: Record<string, unknown>): ShowInput {
  return { name: parseName(body.name), slug: parseSlug(body.slug), mukana_event: parseMukanaEvent(body.mukana_event) };
}

/** R26 body: any of `{name, slug, mukana_event, archived}`, at least one. */
export function parseShowPatch(body: Record<string, unknown>): ShowPatch {
  const patch: ShowPatch = {};
  if ("name" in body) patch.name = parseName(body.name);
  if ("slug" in body) patch.slug = parseSlug(body.slug);
  if ("mukana_event" in body) patch.mukana_event = parseMukanaEvent(body.mukana_event);
  if ("archived" in body) {
    if (typeof body.archived !== "boolean") bad("bad-archived");
    patch.archived = body.archived;
  }
  if (Object.keys(patch).length === 0) bad("nothing-to-change");
  return patch;
}

function view(r: Pick<ShowRow, "id" | "name" | "slug" | "mukana_event" | "archived">): ShowView {
  return { id: r.id, name: r.name, slug: r.slug, mukana_event: r.mukana_event, archived: r.archived === 1, machines: [] };
}

function isSlugTaken(err: unknown): boolean {
  return err instanceof Error && /UNIQUE constraint failed: shows\.slug/i.test(err.message);
}

/** The show `show_id` in `org_id`, or null (another org's show is simply not there). */
export async function showInOrg(db: D1Database, org_id: string, show_id: string): Promise<ShowRow | null> {
  if (!SHOW_ID_RE.test(show_id)) return null;
  return db
    .prepare("SELECT id, org_id, name, slug, mukana_event, archived, created_at FROM shows WHERE org_id = ? AND id = ?")
    .bind(org_id, show_id)
    .first<ShowRow>();
}

/**
 * 400 bad-shows unless every id in a membership allow-list is a show in `org_id` (archived shows
 * count). The same rule as showInOrg, in one statement for the whole list. null (every show) and []
 * (no show) always pass. The answer never says which id failed, so nothing about another
 * organisation's shows is confirmed.
 */
export async function assertShowsInOrg(db: D1Database, org_id: string, shows: string[] | null): Promise<void> {
  if (shows === null || shows.length === 0) return;
  if (shows.some((s) => !SHOW_ID_RE.test(s)) || new Set(shows).size !== shows.length) bad("bad-shows");
  const n = await db
    .prepare("SELECT COUNT(*) AS n FROM shows WHERE org_id = ? AND id IN (SELECT value FROM json_each(?))")
    .bind(org_id, JSON.stringify(shows))
    .first<number>("n");
  if (n !== shows.length) bad("bad-shows");
}

/** R24: every show for owners and admins; the allow-list for members (null = every show). */
export async function listShows(db: D1Database, org: OrgCtx): Promise<ShowView[]> {
  const all = org.role === "owner" || org.role === "admin" || org.shows === null;
  if (!all && (org.shows as string[]).length === 0) return [];
  const stmt = all
    ? db.prepare("SELECT id, name, slug, mukana_event, archived FROM shows WHERE org_id = ? ORDER BY created_at, id LIMIT ?").bind(org.id, MAX_SHOWS_LISTED)
    : db
        .prepare("SELECT id, name, slug, mukana_event, archived FROM shows WHERE org_id = ? AND id IN (SELECT value FROM json_each(?)) ORDER BY created_at, id LIMIT ?")
        .bind(org.id, JSON.stringify(org.shows), MAX_SHOWS_LISTED);
  const { results } = await stmt.all<ShowRow>();
  return results.map(view);
}

/** R25. 409 slug-taken when any organisation already uses the slug. */
export async function createShow(db: D1Database, org: OrgCtx, actor: AuditActor, input: ShowInput, now: number): Promise<ShowView> {
  const id = newId("s");
  try {
    await db.batch([
      db
        .prepare("INSERT INTO shows (id, org_id, name, slug, mukana_event, archived, created_at, created_by) VALUES (?, ?, ?, ?, ?, 0, ?, ?)")
        .bind(id, org.id, input.name, input.slug, input.mukana_event, now, actor.id),
      auditWhen(db, { at: now, org_id: org.id, actor, action: "show.create", target: id, detail: input.slug }, "changes() = 1"),
    ]);
  } catch (err) {
    if (isSlugTaken(err)) throw new HttpError(409, "slug-taken");
    throw err;
  }
  return view({ id, ...input, archived: 0 });
}

/** R26. Archiving (archived false -> true) is audited as `show.archive`, anything else `show.update`. */
export async function updateShow(db: D1Database, org: OrgCtx, actor: AuditActor, show_id: string, patch: ShowPatch, now: number): Promise<ShowView> {
  const before = await showInOrg(db, org.id, show_id);
  if (!before) throw new HttpError(404, "not-found");
  const sets: string[] = [];
  const binds: unknown[] = [];
  if (patch.name !== undefined) (sets.push("name = ?"), binds.push(patch.name));
  if (patch.slug !== undefined) (sets.push("slug = ?"), binds.push(patch.slug));
  if (patch.mukana_event !== undefined) (sets.push("mukana_event = ?"), binds.push(patch.mukana_event));
  if (patch.archived !== undefined) (sets.push("archived = ?"), binds.push(patch.archived ? 1 : 0));
  const action = patch.archived === true && before.archived === 0 ? "show.archive" : "show.update";
  try {
    await db.batch([
      db.prepare(`UPDATE shows SET ${sets.join(", ")} WHERE org_id = ? AND id = ?`).bind(...binds, org.id, show_id),
      auditWhen(db, { at: now, org_id: org.id, actor, action, target: show_id, detail: Object.keys(patch).sort().join(",") }, "changes() = 1"),
    ]);
  } catch (err) {
    if (isSlugTaken(err)) throw new HttpError(409, "slug-taken");
    throw err;
  }
  const after = await showInOrg(db, org.id, show_id);
  if (!after) throw new HttpError(404, "not-found");
  return view(after);
}
