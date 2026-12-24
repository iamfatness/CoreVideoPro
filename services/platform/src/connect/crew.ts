// The crew Manage passes to Connect on every call (docs/reference/platform-api.md C8): the active
// members of an active organisation whose products include `connect` and whose show allow-list is
// null (every show) or names the show, with their name from `people` and their crew role.
//
// Connect REPLACES its person members with this list (people missing from it are removed from the
// show), so a wrong empty list would wipe a show's crew. Everything here therefore fails closed:
// it throws, and no caller then calls Connect, when the organisation is not active, the show is not
// one of its shows, a membership row cannot be read (malformed products or shows JSON), or a show
// would get more people than Connect accepts. An empty list is returned only when the organisation
// really has nobody with Connect on that show. One read (a D1 batch: one consistent snapshot)
// serves every show of the organisation, so a sync of all shows costs one round trip.

import type { CrewMember, CrewRole } from "./adminApi";

/**
 * Longest crew list Connect parses (its validate.ts MAX_CREW: a longer list is 400 "crew"). Not the
 * show size: Connect keeps at most 100 members per show (MAX_MEMBERS) and answers a crew that
 * would pass that 409 crew_too_large, which Manage passes through. Above 1000, Manage refuses to
 * send rather than cut the list short.
 */
export const MAX_CREW = 1000;
/** Most Connect members an organisation's snapshot reads; more is refused, never cut short. */
const MAX_ORG_MEMBERS = 10_000;

export class CrewUnavailable extends Error {}

const CREW_ROLES: ReadonlySet<string> = new Set(["td", "a1", "a2", "gfx", "producer"]);

/** A show of the organisation as Connect gets it (adminApi PlatformShow, from the `shows` row). */
export type CrewShow = { id: string; org_id: string; name: string; slug: string; archived: boolean };

type MemberRow = { person_id: string; name: string | null; crew_role: string | null; shows: string | null };
type Member = CrewMember & { shows: string[] | null };

/** One consistent read of an organisation's shows and Connect members. */
export type CrewSnapshot = { org_id: string; shows: CrewShow[]; members: Member[] };

function parseShows(v: string | null): string[] | null {
  if (v === null) return null;
  const list = JSON.parse(v) as unknown;
  if (!Array.isArray(list) || list.some((s) => typeof s !== "string")) throw new CrewUnavailable("unreadable show allow-list");
  return list as string[];
}

/** Reads the snapshot. Throws CrewUnavailable (or the D1 error) instead of answering a partial one. */
export async function crewSnapshot(db: D1Database, org_id: string): Promise<CrewSnapshot> {
  const [org, shows, members] = await db.batch([
    db.prepare("SELECT status FROM orgs WHERE id = ?").bind(org_id),
    db.prepare("SELECT id, org_id, name, slug, archived FROM shows WHERE org_id = ? ORDER BY created_at, id").bind(org_id),
    // json_type / json_each fail the whole statement on a malformed products value (fail closed);
    // a products value that is not an array (a bare "connect") never matches. The shows
    // allow-list is parsed below, where a malformed one throws too.
    db
      .prepare(
        `SELECT m.person_id, p.name, m.crew_role, m.shows
         FROM memberships m JOIN people p ON p.id = m.person_id
         WHERE m.org_id = ? AND m.status = 'active' AND p.status = 'active'
           AND json_type(m.products) = 'array'
           AND EXISTS (SELECT 1 FROM json_each(m.products) WHERE value = 'connect')
         ORDER BY m.created_at, m.person_id LIMIT ?`,
      )
      .bind(org_id, MAX_ORG_MEMBERS + 1),
  ]);
  const status = (org.results[0] as { status?: string } | undefined)?.status;
  if (status !== "active") throw new CrewUnavailable("organisation not active");
  const rows = members.results as MemberRow[];
  if (rows.length > MAX_ORG_MEMBERS) throw new CrewUnavailable("too many members");
  return {
    org_id,
    shows: (shows.results as { id: string; org_id: string; name: string; slug: string; archived: number }[]).map((s) => ({
      id: s.id,
      org_id: s.org_id,
      name: s.name,
      slug: s.slug,
      archived: s.archived === 1,
    })),
    members: rows.map((r) => {
      if (r.crew_role !== null && !CREW_ROLES.has(r.crew_role)) throw new CrewUnavailable("unreadable crew role");
      return { person_id: r.person_id, name: r.name ?? "", crew_role: r.crew_role as CrewRole | null, shows: parseShows(r.shows) };
    }),
  };
}

/** The crew of `show_id` from a snapshot. Throws unless the show is one of the snapshot's org. */
export function crewOf(snap: CrewSnapshot, show_id: string): CrewMember[] {
  if (!snap.shows.some((s) => s.id === show_id)) throw new CrewUnavailable("show not in organisation");
  const crew = snap.members
    .filter((m) => m.shows === null || m.shows.includes(show_id))
    .map(({ person_id, name, crew_role }) => ({ person_id, name, crew_role }));
  if (crew.length > MAX_CREW) throw new CrewUnavailable("crew too large to send");
  return crew;
}

/** The crew of one show of `org_id` (fails closed, see above). */
export async function crewFor(db: D1Database, org_id: string, show_id: string): Promise<CrewMember[]> {
  return crewOf(await crewSnapshot(db, org_id), show_id);
}
