// The crew Manage passes to Connect on every call (docs/reference/platform-api.md C8): the active
// members of an active organisation whose products include `connect` and whose show allow-list is
// null (every show) or names the show, with their name from `people`, their crew role and the
// newest org invite they accepted (`from_invite`); then one entry per open org invite whose
// products include `connect` and whose shows allow the show (Connect shows it as an Invited row).
//
// Connect REPLACES its person and invited members with this list (people missing from it are
// removed from the show, invites missing from it leave the grid), so a wrong empty list would wipe
// a show's crew. Everything here therefore fails closed: it throws, and no caller then calls
// Connect, when the organisation is not active, the show is not one of its shows, a membership or
// invite row cannot be read (malformed products or shows JSON), or a show would get more entries
// than Connect accepts. An empty list is returned only when the organisation really has nobody
// with Connect on that show. One read (a D1 batch: one consistent snapshot) serves every show of
// the organisation, so a sync of all shows costs one round trip. Memberships, `invites.used_by`
// (from_invite) and the open invites are read in that same batch: an invite accepted or revoked at
// the same moment is either still an open invite that no person names, or used and named by its
// person's from_invite, never both and never neither (Connect's carry-over relies on it; plan
// Review Focus 6).

import { orgInviteOk } from "../orgs/invites";
import type { CrewEntry, CrewInvite, CrewMember, CrewRole } from "./adminApi";

/**
 * Longest crew list Connect parses (its validate.ts MAX_CREW: a longer list is 400 "crew"). Not the
 * show size: Connect keeps at most 100 members per show (MAX_MEMBERS) and answers a crew that
 * would pass that 409 crew_too_large, which Manage passes through. Above 1000 entries (people and
 * invites together), Manage refuses to send rather than cut the list short.
 */
export const MAX_CREW = 1000;
/** Most Connect members, and separately open Connect invites, a snapshot reads; more is refused, never cut short. */
const MAX_ORG_ROWS = 10_000;
/** Connect's longest crew email (validate.ts MAX_EMAIL). */
const MAX_EMAIL = 320;

export class CrewUnavailable extends Error {}

const CREW_ROLES: ReadonlySet<string> = new Set(["td", "a1", "a2", "gfx", "producer"]);

/** A show of the organisation as Connect gets it (adminApi PlatformShow, from the `shows` row). */
export type CrewShow = { id: string; org_id: string; name: string; slug: string; archived: boolean };

type MemberRow = { person_id: string; name: string | null; crew_role: string | null; shows: string | null; from_invite: string | null };
type InviteRow = { id: string; email: string | null; crew_role: string | null; shows: string | null };
type Member = CrewMember & { from_invite: string | null; shows: string[] | null };
type Invite = CrewInvite & { shows: string[] | null };

/** One consistent read of an organisation's shows, Connect members and open Connect invites. */
export type CrewSnapshot = { org_id: string; shows: CrewShow[]; members: Member[]; invites: Invite[] };

function parseShows(v: string | null): string[] | null {
  if (v === null) return null;
  let list: unknown;
  try {
    list = JSON.parse(v);
  } catch {
    throw new CrewUnavailable("unreadable show allow-list");
  }
  if (!Array.isArray(list) || list.some((s) => typeof s !== "string")) throw new CrewUnavailable("unreadable show allow-list");
  return list as string[];
}

function crewRole(v: string | null): CrewRole | null {
  if (v !== null && !CREW_ROLES.has(v)) throw new CrewUnavailable("unreadable crew role");
  return v as CrewRole | null;
}

/**
 * The invite's email as Connect keys kept settings by it: trimmed and lower-cased, as
 * parseInviteEmail stores it. null when there is none, or when it could not pass Connect's check
 * (one `@`, at most 320 characters), which no address parseInviteEmail accepts can fail.
 */
function crewEmail(v: string | null): string | null {
  if (v === null) return null;
  const e = v.trim().toLowerCase();
  if (!e || e.length > MAX_EMAIL || e.split("@").length !== 2) return null;
  return e;
}

/** Reads the snapshot. Throws CrewUnavailable (or the D1 error) instead of answering a partial one. */
export async function crewSnapshot(db: D1Database, org_id: string, now: number): Promise<CrewSnapshot> {
  const [org, shows, members, invites] = await db.batch([
    db.prepare("SELECT status FROM orgs WHERE id = ?").bind(org_id),
    db.prepare("SELECT id, org_id, name, slug, archived FROM shows WHERE org_id = ? ORDER BY created_at, id").bind(org_id),
    // json_type / json_each fail the whole statement on a malformed products value (fail closed);
    // a products value that is not an array (a bare "connect") never matches. The shows
    // allow-list is parsed below, where a malformed one throws too.
    db
      .prepare(
        `SELECT m.person_id, p.name, m.crew_role, m.shows,
           (SELECT i.id FROM invites i WHERE i.org_id = m.org_id AND i.used_by = m.person_id ORDER BY i.used_at DESC, i.id LIMIT 1) AS from_invite
         FROM memberships m JOIN people p ON p.id = m.person_id
         WHERE m.org_id = ? AND m.status = 'active' AND p.status = 'active'
           AND json_type(m.products) = 'array'
           AND EXISTS (SELECT 1 FROM json_each(m.products) WHERE value = 'connect')
         ORDER BY m.created_at, m.person_id LIMIT ?`,
      )
      .bind(org_id, MAX_ORG_ROWS + 1),
    // Open org invites by R11's rule (not used, revoked or expired; orgInviteOk) that grant connect.
    db
      .prepare(
        `SELECT i.id, i.email, i.crew_role, i.shows FROM invites i
         WHERE i.org_id = ? AND i.used_at IS NULL AND i.revoked_at IS NULL AND i.expires_at > ? AND ${orgInviteOk("i")}
           AND json_type(i.products) = 'array'
           AND EXISTS (SELECT 1 FROM json_each(i.products) WHERE value = 'connect')
         ORDER BY i.created_at, i.id LIMIT ?`,
      )
      .bind(org_id, now, MAX_ORG_ROWS + 1),
  ]);
  const status = (org.results[0] as { status?: string } | undefined)?.status;
  if (status !== "active") throw new CrewUnavailable("organisation not active");
  const rows = members.results as MemberRow[];
  if (rows.length > MAX_ORG_ROWS) throw new CrewUnavailable("too many members");
  const open = invites.results as InviteRow[];
  if (open.length > MAX_ORG_ROWS) throw new CrewUnavailable("too many invites");
  return {
    org_id,
    shows: (shows.results as { id: string; org_id: string; name: string; slug: string; archived: number }[]).map((s) => ({
      id: s.id,
      org_id: s.org_id,
      name: s.name,
      slug: s.slug,
      archived: s.archived === 1,
    })),
    members: rows.map((r) => ({ person_id: r.person_id, name: r.name ?? "", crew_role: crewRole(r.crew_role), from_invite: r.from_invite, shows: parseShows(r.shows) })),
    invites: open.map((r) => {
      const email = crewEmail(r.email);
      return { invite_id: r.id, name: email ?? "Invite link", email, crew_role: crewRole(r.crew_role), shows: parseShows(r.shows) };
    }),
  };
}

/**
 * The crew of `show_id` from a snapshot: people first, then invites. Throws unless the show is one
 * of the snapshot's org. Connect refuses two invite entries with one email (keeping settings by
 * email would be ambiguous). R19 and R68 keep one open invite per email; should older rows hold
 * two, only the oldest is sent.
 */
export function crewOf(snap: CrewSnapshot, show_id: string): CrewEntry[] {
  if (!snap.shows.some((s) => s.id === show_id)) throw new CrewUnavailable("show not in organisation");
  const allowed = (shows: string[] | null) => shows === null || shows.includes(show_id);
  const crew: CrewEntry[] = snap.members.filter((m) => allowed(m.shows)).map(({ person_id, name, crew_role, from_invite }) => ({ person_id, name, crew_role, from_invite }));
  const emails = new Set<string>();
  for (const { invite_id, name, email, crew_role, shows } of snap.invites) {
    if (!allowed(shows)) continue;
    if (email !== null) {
      if (emails.has(email)) continue;
      emails.add(email);
    }
    crew.push({ invite_id, name, email, crew_role });
  }
  if (crew.length > MAX_CREW) throw new CrewUnavailable("crew too large to send");
  return crew;
}

/** The crew of one show of `org_id` (fails closed, see above). */
export async function crewFor(db: D1Database, org_id: string, show_id: string, now: number): Promise<CrewEntry[]> {
  return crewOf(await crewSnapshot(db, org_id, now), show_id);
}
