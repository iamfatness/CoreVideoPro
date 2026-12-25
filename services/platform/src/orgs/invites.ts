// Invites (R11, R18-R20, and email invites at sign-in).
//
// An invite token is 192 random bits (base64url, 32 chars), shown once in the invite URL and stored
// only as SHA-256. It is a bearer link: whoever presents it while it is open joins with the
// membership it names, at once. Single use: acceptance is one conditional UPDATE, so two people
// racing on one link cannot both join; the person who used it gets the same org back on a retry.
// An invite with an email is also accepted at sign-in, but only by a VERIFIED email (Google with
// email_verified). A Microsoft email is never verified ("nOAuth"), so Microsoft accounts join by link
// or join code only. Tokens and their hashes never go into logs, the audit or any answer but R19's.

import { auditWhen, audit, emailLabel, type AuditActor } from "../lib/audit";
import { newId, randomToken, sha256Hex } from "../lib/crypto";
import { HttpError, isoTime } from "../lib/http";
import { assertShowsInOrg } from "../shows/shows";
import type { OrgCtx } from "./guards";
import { addMembership, withProduct, withShow, type MembershipFields } from "./memberships";
import { ALL_PRODUCTS, newJoinCode, normaliseCode } from "./orgs";

export const INVITE_TTL_MS = 14 * 24 * 3600_000;
const TOKEN_BYTES = 24;
export const INVITE_TOKEN_RE = /^[A-Za-z0-9_-]{32}$/;
const MAX_EMAIL = 320;
/** Open email invites accepted per sign-in at most. */
const MAX_EMAIL_INVITES = 20;

export type InviteInput = MembershipFields & { email: string | null };

export type InviteView = {
  id: string;
  email: string | null;
  org_role: string;
  crew_role: string | null;
  products: string[];
  shows: string[] | null;
  expires_at: string | null;
  used_at: string | null;
  revoked_at: string | null;
};

type InviteRow = {
  id: string;
  email: string | null;
  org_role: string;
  crew_role: string | null;
  products: string;
  shows: string | null;
  expires_at: number;
  used_at: number | null;
  revoked_at: number | null;
};

function view(r: InviteRow): InviteView {
  return {
    id: r.id,
    email: r.email,
    org_role: r.org_role,
    crew_role: r.crew_role,
    products: JSON.parse(r.products) as string[],
    shows: r.shows === null ? null : (JSON.parse(r.shows) as string[]),
    expires_at: isoTime(r.expires_at),
    used_at: isoTime(r.used_at),
    revoked_at: isoTime(r.revoked_at),
  };
}

/** Optional invite email: absent/null/"" = none; otherwise a plausible address, lower-cased. */
export function parseInviteEmail(v: unknown): string | null {
  if (v === undefined || v === null || v === "") return null;
  if (typeof v !== "string") throw new HttpError(400, "bad-email");
  const e = v.trim().toLowerCase();
  if (e.length > MAX_EMAIL || !/^[^\s@]+@[^\s@]+\.[^\s@]+$/.test(e)) throw new HttpError(400, "bad-email");
  return e;
}

function personActor(person: { id: string; email: string | null; email_verified: boolean }): AuditActor {
  return { kind: "person", id: person.id, label: emailLabel(person.email, person.email_verified) };
}

/**
 * An open org invite (R11's rule: not used, revoked or expired; orgInviteOk) in org `?1` for the
 * email `?2` at time `?3`. `t` is the alias of the invites row.
 */
function openForEmail(t: string): string {
  return `${t}.org_id = ?1 AND ${t}.email = ?2 AND ${t}.used_at IS NULL AND ${t}.revoked_at IS NULL AND ${t}.expires_at > ?3 AND ${orgInviteOk(t)}`;
}

const INVITE_COLUMNS = "id, email, org_role, crew_role, products, shows, expires_at, used_at, revoked_at";

/**
 * The newest open invite of the guarded org for `email` (as parseInviteEmail returns it), or null.
 * Strictly org-scoped: another org's invites are never read. An email has at most one (R19 refuses
 * a second, R68 extends the one there is).
 */
export async function openInviteFor(db: D1Database, org: OrgCtx, email: string, now: number): Promise<InviteView | null> {
  const r = await db
    .prepare(`SELECT ${INVITE_COLUMNS} FROM invites i WHERE ${openForEmail("i")} ORDER BY i.created_at DESC, i.id DESC LIMIT 1`)
    .bind(org.id, email, now)
    .first<InviteRow>();
  return r ? view(r) : null;
}

/**
 * R19. Only an owner may invite an owner (403 owner-only). An email that already has an open
 * invite in the org is refused with 409 invite-open: one open invite per email, so one email and
 * show never has two Invited rows in Connect, and kept settings restore unambiguously. The check is
 * the insert's own condition (openInviteFor's rule), so two racing requests cannot both pass.
 */
export async function createInvite(db: D1Database, org: OrgCtx, actor: AuditActor, input: InviteInput, now: number): Promise<{ invite: InviteView; token: string }> {
  if (input.org_role === "owner" && org.role !== "owner") throw new HttpError(403, "owner-only");
  await assertShowsInOrg(db, org.id, input.shows);
  const id = newId("i");
  const token = randomToken(TOKEN_BYTES);
  const row: InviteRow = {
    id,
    email: input.email,
    org_role: input.org_role,
    crew_role: input.crew_role,
    products: JSON.stringify(input.products),
    shows: input.shows === null ? null : JSON.stringify(input.shows),
    expires_at: now + INVITE_TTL_MS,
    used_at: null,
    revoked_at: null,
  };
  // ?1 org, ?2 email, ?3 now (openForEmail's binds), then the row. An invite without an email is never refused.
  const [inserted] = await db.batch([
    db
      .prepare(
        `INSERT INTO invites (id, org_id, email, token_hash, org_role, crew_role, products, shows, expires_at, created_by, created_at)
         SELECT ?4, ?1, ?2, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?3
         WHERE ?2 IS NULL OR NOT EXISTS (SELECT 1 FROM invites o WHERE ${openForEmail("o")})`,
      )
      .bind(org.id, row.email, now, id, await sha256Hex(token), row.org_role, row.crew_role, row.products, row.shows, row.expires_at, actor.id),
    auditWhen(db, { at: now, org_id: org.id, actor, action: "invite.create", target: id, detail: input.org_role }, "changes() = 1"),
  ]);
  if (inserted.meta.changes !== 1) throw new HttpError(409, "invite-open");
  return { invite: view(row), token };
}

/**
 * The statements that create a new-organisation invite for a grant (R49): role owner, every
 * product, `new_org_name`, `email` for the record only (a new-organisation invite is accepted by
 * its link alone, never by email match; see applyEmailInvites), 14 days. Audited `invite.create`
 * with no org (there is none yet). The token goes only into the invite URL R49 returns.
 */
export async function newOrgInvite(
  db: D1Database,
  actor: AuditActor,
  input: { email: string; new_org_name: string; grant_id: string },
  now: number,
): Promise<{ id: string; token: string; statements: D1PreparedStatement[] }> {
  const id = newId("i");
  const token = randomToken(TOKEN_BYTES);
  return {
    id,
    token,
    statements: [
      db
        .prepare(
          "INSERT INTO invites (id, org_id, email, token_hash, org_role, crew_role, products, shows, new_org_name, grant_id, expires_at, created_by, created_at) VALUES (?, NULL, ?, ?, 'owner', NULL, ?, NULL, ?, ?, ?, ?, ?)",
        )
        .bind(id, input.email, await sha256Hex(token), JSON.stringify(ALL_PRODUCTS), input.new_org_name, input.grant_id, now + INVITE_TTL_MS, actor.id, now),
      audit(db, { at: now, org_id: null, actor, action: "invite.create", target: id, detail: "owner" }),
    ],
  };
}

/** R18: the org's invites, newest first. */
export async function listInvites(db: D1Database, org: OrgCtx): Promise<InviteView[]> {
  const { results } = await db
    .prepare(`SELECT ${INVITE_COLUMNS} FROM invites WHERE org_id = ? ORDER BY created_at DESC, id LIMIT 500`)
    .bind(org.id)
    .all<InviteRow>();
  return results.map(view);
}

/** R20. Idempotent for an open or revoked invite; 409 already-used for a used one; 404 otherwise. */
export async function revokeInvite(db: D1Database, org: OrgCtx, actor: AuditActor, id: string, now: number): Promise<void> {
  const [updated] = await db.batch([
    db.prepare("UPDATE invites SET revoked_at = ? WHERE org_id = ? AND id = ? AND used_at IS NULL AND revoked_at IS NULL").bind(now, org.id, id),
    auditWhen(db, { at: now, org_id: org.id, actor, action: "invite.revoke", target: id }, "changes() = 1"),
  ]);
  if (updated.meta.changes === 1) return;
  const row = await db.prepare("SELECT used_at FROM invites WHERE org_id = ? AND id = ?").bind(org.id, id).first<{ used_at: number | null }>();
  if (!row) throw new HttpError(404, "not-found");
  if (row.used_at !== null) throw new HttpError(409, "already-used");
}

type Found = {
  id: string;
  org_id: string | null;
  org_role: string;
  crew_role: string | null;
  products: string;
  shows: string | null;
  new_org_name: string | null;
  expires_at: number;
  used_at: number | null;
  used_by: string | null;
  revoked_at: number | null;
  created_by: string | null;
  /** 1 when the invite names an org and that org is active. */
  org_active: number;
  /** 1 when the invite names an org and orgInviteOk holds for it. */
  org_ok: number;
  /** 1 when the caller has a membership (any status) in the invite's org. */
  member: number;
  /** 1 when the caller has an active membership in the invite's org. */
  member_active: number;
  /** The creator's display name, and 1 when the creator made it acting for the org as support. */
  creator_name: string | null;
  created_acting: number;
};

/** An accepted org invite: the org joined and the invite used. */
export type AcceptedInvite = { org_id: string; invite_id: string };
type Accepted = AcceptedInvite | "already-member" | null;

/**
 * The org-level conditions an open org invite needs (R11's claim and R51's preview both use this
 * one fragment): the org is active, and an owner invite's creator is still an active owner of it.
 * `t` is the alias of the invites row.
 */
export function orgInviteOk(t: string): string {
  return `(EXISTS (SELECT 1 FROM orgs ok_o WHERE ok_o.id = ${t}.org_id AND ok_o.status = 'active')
    AND (${t}.org_role <> 'owner' OR EXISTS (SELECT 1 FROM memberships ok_c WHERE ok_c.org_id = ${t}.org_id AND ok_c.person_id = ${t}.created_by
      AND ok_c.status = 'active' AND ok_c.org_role = 'owner')))`;
}

/** The invite behind `token_hash` with its org-level facts for `person_id`. Binds: person_id, token_hash. */
const FIND_SQL = `SELECT i.id, i.org_id, i.org_role, i.crew_role, i.products, i.shows, i.new_org_name, i.expires_at, i.used_at, i.used_by, i.revoked_at, i.created_by,
    (i.org_id IS NOT NULL AND EXISTS (SELECT 1 FROM orgs o WHERE o.id = i.org_id AND o.status = 'active')) AS org_active,
    (i.org_id IS NOT NULL AND ${orgInviteOk("i")}) AS org_ok,
    (i.org_id IS NOT NULL AND EXISTS (SELECT 1 FROM memberships m WHERE m.org_id = i.org_id AND m.person_id = ?1)) AS member,
    (i.org_id IS NOT NULL AND EXISTS (SELECT 1 FROM memberships m WHERE m.org_id = i.org_id AND m.person_id = ?1 AND m.status = 'active')) AS member_active,
    (SELECT p.name FROM people p WHERE p.id = i.created_by) AS creator_name,
    (i.org_id IS NOT NULL AND EXISTS (SELECT 1 FROM audit a WHERE a.org_id = i.org_id AND a.action = 'invite.create' AND a.target = i.id AND a.actor_kind = 'platform')) AS created_acting
  FROM invites i WHERE i.token_hash = ?2`;

function findInvite(db: D1Database, token_hash: string, person_id: string): Promise<Found | null> {
  return db.prepare(FIND_SQL).bind(person_id, token_hash).first<Found>();
}

export type InviteState = "open" | "accepted" | "already-member" | null;

/**
 * The one validity rule for an invite and a caller, shared by R11 (accept, and email invites at
 * sign-in) and R51 (preview), so the two cannot drift:
 * - used: "accepted" only for the person who used it, while its org is active and they are still an
 *   active member of it (an admin who removed or suspended them has the last word); else null;
 * - revoked, expired, or created by the caller: null (an invite you created is never yours to
 *   accept: a platform admin acting for an org must not turn support access into a membership);
 * - an org invite also needs orgInviteOk (org active; an owner invite's creator still an active
 *   owner), else null; a caller with any membership in the org gets "already-member";
 * - otherwise "open".
 */
export function inviteState(inv: Found, person_id: string, now: number): InviteState {
  if (inv.used_at !== null) return inv.used_by === person_id && inv.org_id !== null && inv.org_active === 1 && inv.member_active === 1 ? "accepted" : null;
  if (inv.revoked_at !== null || inv.expires_at <= now) return null;
  if (inv.created_by === person_id) return null;
  if (inv.org_id !== null) {
    if (inv.org_ok !== 1) return null;
    if (inv.member === 1) return "already-member";
  }
  return "open";
}

/**
 * Accepts the invite whose token hashes to `token_hash` for `person`. The claim also requires the
 * invite to still name the membership read just before (role, crew role, products, shows), so an
 * invite extended meanwhile (R68 extendInvite) is never accepted with its old membership; the
 * accept is then retried on the invite as it now is (at most twice more).
 */
async function acceptByHash(db: D1Database, token_hash: string, person: { id: string; email: string | null; email_verified: boolean }, now: number, attempt = 0): Promise<Accepted> {
  const inv = await findInvite(db, token_hash, person.id);
  if (!inv) return null;
  const state = inviteState(inv, person.id, now);
  if (state === null) return null;
  if (state === "accepted") return { org_id: inv.org_id as string, invite_id: inv.id };
  if (state === "already-member") return "already-member";

  const actor = personActor(person);
  // The single-use claim. Every later statement runs only if this one consumed the invite in this
  // batch (used_by = person AND used_at = now).
  const claimed = "EXISTS (SELECT 1 FROM invites WHERE token_hash = ? AND used_by = ? AND used_at = ?)";
  const claimedBinds = [token_hash, person.id, now];
  // Binds: token_hash, now, person.id.
  const open = "token_hash = ? AND used_at IS NULL AND revoked_at IS NULL AND expires_at > ? AND (created_by IS NULL OR created_by <> ?)";
  let org_id: string;
  /** The single-use UPDATE's result. */
  let claim: D1Result;

  if (inv.org_id) {
    org_id = inv.org_id;
    const fields: MembershipFields = {
      org_role: inv.org_role as MembershipFields["org_role"],
      crew_role: inv.crew_role,
      products: JSON.parse(inv.products) as string[],
      shows: inv.shows === null ? null : (JSON.parse(inv.shows) as string[]),
    };
    const batch = await db.batch([
      db
        .prepare(
          `UPDATE invites SET used_at = ?, used_by = ? WHERE ${open} AND org_id = ?
           AND ${orgInviteOk("invites")}
           AND org_role = ? AND crew_role IS ? AND products = ? AND shows IS ?
           AND NOT EXISTS (SELECT 1 FROM memberships WHERE org_id = ? AND person_id = ?)`,
        )
        .bind(now, person.id, token_hash, now, person.id, org_id, inv.org_role, inv.crew_role, inv.products, inv.shows, org_id, person.id),
      auditWhen(db, { at: now, org_id, actor, action: "invite.accept", target: inv.id }, "changes() = 1"),
      ...addMembership(db, { ...fields, org_id, person_id: person.id, last_used_at: now }, actor, now, { sql: claimed, binds: claimedBinds }),
    ]);
    claim = batch[0];
  } else {
    // A new-organisation invite (from a grant, R49): the org is created in the same batch, with
    // the person as owner, and the invite's pending grants move onto it (org_id set), each audited
    // `grant.attach` in the new org. Only the batch that consumed the invite attaches them, so a
    // retry or a second acceptor never creates a second org or attaches twice.
    // The org row goes first (invites.org_id references it), only while the invite is still open;
    // the claim then names it. A D1 batch is one transaction, so a racing accept sees either the
    // open invite or the used one, never half of this.
    org_id = newId("o");
    const name = inv.new_org_name as string;
    const batch = await db.batch([
      db
        .prepare(
          `INSERT INTO orgs (id, name, status, founding, join_code, created_at, created_by) SELECT ?, ?, 'active', 0, ?, ?, ?
           WHERE EXISTS (SELECT 1 FROM invites WHERE ${open} AND org_id IS NULL)`,
        )
        .bind(org_id, name, normaliseCode(newJoinCode()), now, person.id, token_hash, now, person.id),
      db
        .prepare(`UPDATE invites SET used_at = ?, used_by = ?, org_id = ? WHERE ${open} AND org_id IS NULL AND EXISTS (SELECT 1 FROM orgs WHERE id = ?)`)
        .bind(now, person.id, org_id, token_hash, now, person.id, org_id),
      auditWhen(db, { at: now, org_id, actor, action: "org.create", target: org_id }, claimed, claimedBinds),
      auditWhen(db, { at: now, org_id, actor, action: "invite.accept", target: inv.id }, claimed, claimedBinds),
      ...addMembership(db, { org_role: "owner", crew_role: null, products: [...ALL_PRODUCTS], shows: null, org_id, person_id: person.id, last_used_at: now }, actor, now, {
        sql: claimed,
        binds: claimedBinds,
      }),
      db.prepare(`UPDATE grants SET org_id = ? WHERE invite_id = ? AND org_id IS NULL AND ${claimed}`).bind(org_id, inv.id, ...claimedBinds),
      // One audit row per grant just attached (the new org has no other grants). ends_at as RFC 3339,
      // the same as grant.create's detail.
      db
        .prepare(
          `INSERT INTO audit (at, org_id, actor_kind, actor_id, actor_label, action, target, outcome, detail)
           SELECT ?, ?, ?, ?, ?, 'grant.attach', id, 'ok', json_object('product', product, 'quantity', quantity, 'ends_at',
             CASE WHEN ends_at IS NULL THEN NULL ELSE strftime('%Y-%m-%dT%H:%M:%S', ends_at / 1000, 'unixepoch') || '.' || printf('%03d', ends_at % 1000) || 'Z' END)
           FROM grants WHERE invite_id = ? AND org_id = ? AND ${claimed} ORDER BY created_at, id`,
        )
        .bind(now, org_id, actor.kind, actor.id, actor.label, inv.id, org_id, ...claimedBinds),
    ]);
    claim = batch[1];
  }
  if (claim.meta.changes === 1) return { org_id, invite_id: inv.id };

  // Not consumed here: a racing retry by the same person, a membership made meanwhile, a lost race
  // or a change of standing. The shared rule decides, on the row as it is now.
  const again = await findInvite(db, token_hash, person.id);
  const after = again ? inviteState(again, person.id, now) : null;
  if (after === "accepted") return { org_id: again?.org_id as string, invite_id: inv.id };
  if (after === "already-member") return "already-member";
  // Still open: the invite changed between the read and the claim (extended). Accept it as it is now.
  if (after === "open" && attempt < 2) return acceptByHash(db, token_hash, person, now, attempt + 1);
  return null;
}

export type InvitePreview = {
  /** The organisation the invite joins, or the one it will create (a new-organisation invite). */
  org_name: string;
  new_org: boolean;
  org_role: string;
  crew_role: string | null;
  products: string[];
  /** Names of the allow-listed shows (archived included), or null for every show. */
  shows: string[] | null;
  /** The inviter's display name; null for a new-organisation invite (made by CoreVideo) or no name. */
  invited_by: string | null;
  expires_at: string;
  /** This person already used this invite (accepting again is idempotent). */
  accepted: boolean;
  /** This person is already a member of the org (accepting answers 409 already-member). */
  already_member: boolean;
};

/**
 * R51. What an invite would do for `person`, read-only, so the page can say it before Accept.
 * Decided by inviteState, the same rule R11 uses: null (404 invite-invalid) exactly where R11
 * answers 404, `already_member` exactly where R11 answers 409. Never returns the token, its hash
 * or any id.
 */
export async function previewInvite(db: D1Database, token: string, person: { id: string }, now: number): Promise<InvitePreview | null> {
  if (!INVITE_TOKEN_RE.test(token)) return null;
  const inv = await findInvite(db, await sha256Hex(token), person.id);
  if (!inv) return null;
  const state = inviteState(inv, person.id, now);
  if (state === null) return null;
  const org_id = inv.org_id;
  let org_name: string;
  let showNames: string[] | null = null;
  if (org_id) {
    org_name = (await db.prepare("SELECT name FROM orgs WHERE id = ?").bind(org_id).first<string>("name")) as string;
    if (inv.shows !== null) {
      // json_each, not one bind per id: an allow-list may hold up to 200 shows (D1 binds max 100).
      const { results } = await db
        .prepare("SELECT name FROM shows WHERE org_id = ? AND id IN (SELECT value FROM json_each(?)) ORDER BY name")
        .bind(org_id, inv.shows)
        .all<{ name: string }>();
      showNames = results.map((r) => r.name);
    }
  } else {
    org_name = inv.new_org_name as string;
  }
  // Made by support acting for the org (audited `platform`): "CoreVideo support", never the staff
  // member's own name. A new-organisation invite is CoreVideo's (no inviter shown).
  const invited_by = !org_id ? null : inv.created_acting === 1 ? "CoreVideo support" : inv.creator_name || null;
  return {
    org_name,
    new_org: org_id === null,
    org_role: inv.org_role,
    crew_role: inv.crew_role,
    products: JSON.parse(inv.products) as string[],
    shows: showNames,
    invited_by,
    expires_at: isoTime(inv.expires_at) as string,
    accepted: state === "accepted",
    already_member: state === "already-member",
  };
}

/**
 * R11. `{org_id, invite_id}` when the person joined (or had already used this invite); null when the token is
 * unknown, used by someone else, revoked, expired or for a suspended org (404 invite-invalid).
 * 409 already-member when the person is already in that org (the invite stays open).
 */
export async function acceptInvite(db: D1Database, token: string, person: { id: string; email: string | null; email_verified: boolean }, now: number): Promise<AcceptedInvite | null> {
  if (!INVITE_TOKEN_RE.test(token)) return null;
  const r = await acceptByHash(db, await sha256Hex(token), person, now);
  if (r === "already-member") throw new HttpError(409, "already-member");
  return r;
}

/**
 * After sign-in: accepts every open org invite whose email equals the person's email, but only when
 * that email is verified (Google with email_verified; never Microsoft). Returns each org joined with
 * the invite used (the Connect sync after acceptance needs both).
 */
export async function applyEmailInvites(db: D1Database, person: { id: string; email: string | null }, emailVerified: boolean, now: number): Promise<AcceptedInvite[]> {
  if (!emailVerified || !person.email) return [];
  const email = person.email.trim().toLowerCase();
  // Cross-org by design: the verified email is the key. Only org invites (org_id set) match here.
  const { results } = await db
    .prepare(
      "SELECT token_hash FROM invites WHERE email = ? AND org_id IS NOT NULL AND used_at IS NULL AND revoked_at IS NULL AND expires_at > ? ORDER BY created_at LIMIT ?",
    )
    .bind(email, now, MAX_EMAIL_INVITES)
    .all<{ token_hash: string }>();
  const joined: AcceptedInvite[] = [];
  for (const { token_hash } of results) {
    const r = await acceptByHash(db, token_hash, { id: person.id, email, email_verified: true }, now);
    if (r && r !== "already-member") joined.push(r);
  }
  return joined;
}

/**
 * R68 for an email that already has an open invite in the org: the invite is extended in place
 * (no new token, so the link already handed out stays the one link): `connect` joins its products,
 * the show its allow-list (null stays null), and `crew_role` is set only when it had none. An owner
 * invite needs an owner (403 owner-only, as R19). `org_role`, when the caller named one, must be the
 * invite's (409 org-role-differs: extending never changes who the link makes the person). An invite
 * that already grants `connect` on the show is 409 already-crew, with nothing written. One guarded
 * UPDATE on the values just read, while the invite is still open: a change, use or revoke meanwhile
 * is 409 conflict. Audited `invite.update` (detail the changed keys).
 */
export async function extendInvite(
  db: D1Database,
  org: OrgCtx,
  actor: AuditActor,
  id: string,
  show_id: string,
  crew_role: string | null,
  now: number,
  org_role: string | null = null,
): Promise<InviteView> {
  const before = await db
    .prepare(`SELECT ${INVITE_COLUMNS} FROM invites i WHERE i.org_id = ? AND i.id = ? AND i.used_at IS NULL AND i.revoked_at IS NULL AND i.expires_at > ?`)
    .bind(org.id, id, now)
    .first<InviteRow>();
  if (!before) throw new HttpError(409, "conflict");
  if (before.org_role === "owner" && org.role !== "owner") throw new HttpError(403, "owner-only");
  if (org_role !== null && org_role !== before.org_role) throw new HttpError(409, "org-role-differs");
  const products = JSON.parse(before.products) as string[];
  const shows = before.shows === null ? null : (JSON.parse(before.shows) as string[]);
  if (products.includes("connect") && (shows === null || shows.includes(show_id))) throw new HttpError(409, "already-crew");
  const nextProducts = withProduct(products, "connect");
  const nextShows = withShow(shows, show_id);
  const nextRole = before.crew_role ?? crew_role;
  const changed = [
    ...(nextRole !== before.crew_role ? ["crew_role"] : []),
    ...(JSON.stringify(nextProducts) !== JSON.stringify(products) ? ["products"] : []),
    ...(JSON.stringify(nextShows) !== JSON.stringify(shows) ? ["shows"] : []),
  ];
  const row: InviteRow = { ...before, products: JSON.stringify(nextProducts), shows: nextShows === null ? null : JSON.stringify(nextShows), crew_role: nextRole };
  const [updated] = await db.batch([
    db
      .prepare(
        `UPDATE invites SET products = ?, shows = ?, crew_role = ?
         WHERE org_id = ? AND id = ? AND used_at IS NULL AND revoked_at IS NULL AND expires_at > ? AND ${orgInviteOk("invites")}
           AND org_role = ? AND products = ? AND shows IS ? AND crew_role IS ?`,
      )
      .bind(row.products, row.shows, row.crew_role, org.id, id, now, before.org_role, before.products, before.shows, before.crew_role),
    auditWhen(db, { at: now, org_id: org.id, actor, action: "invite.update", target: id, detail: changed.join(",") }, "changes() = 1"),
  ]);
  if (updated.meta.changes !== 1) throw new HttpError(409, "conflict");
  return view(row);
}

/**
 * R69 New link: replaces an open org invite's token in place (a lost or leaked link). The invite id,
 * email and membership stay, so Connect's Invited row and its prepared settings are untouched; the
 * old link stops working at once (its hash is gone) and the expiry restarts at 14 days. Only an owner
 * rotates an owner invite (403 owner-only, as R19). One guarded UPDATE while the invite is open
 * (not used, revoked or expired; orgInviteOk) and still carries the token read first: a used
 * invite is 409 already-used, any other closed one 409 invite-closed, a concurrent rotate 409
 * conflict, another org's or an unknown id 404. Audited `invite.rotate` (never the
 * token). The token is returned once, for the URL in R69's answer.
 */
export async function rotateInvite(db: D1Database, org: OrgCtx, actor: AuditActor, id: string, now: number): Promise<{ invite: InviteView; token: string }> {
  const before = await db
    .prepare(`SELECT ${INVITE_COLUMNS}, token_hash FROM invites WHERE org_id = ? AND id = ?`)
    .bind(org.id, id)
    .first<InviteRow & { token_hash: string }>();
  if (!before) throw new HttpError(404, "not-found");
  if (before.org_role === "owner" && org.role !== "owner") throw new HttpError(403, "owner-only");
  if (before.used_at !== null) throw new HttpError(409, "already-used");
  const token = randomToken(TOKEN_BYTES);
  // Guarded on the token just read: a second rotate racing this one gets 409 conflict, never hands
  // out a link that the other rotate has already replaced. The answer is the row as written.
  const [updated] = await db.batch([
    db
      .prepare(
        `UPDATE invites SET token_hash = ?, expires_at = ?
         WHERE org_id = ? AND id = ? AND token_hash = ? AND used_at IS NULL AND revoked_at IS NULL AND expires_at > ? AND org_role = ? AND ${orgInviteOk("invites")}
         RETURNING ${INVITE_COLUMNS}`,
      )
      .bind(await sha256Hex(token), now + INVITE_TTL_MS, org.id, id, before.token_hash, now, before.org_role),
    auditWhen(db, { at: now, org_id: org.id, actor, action: "invite.rotate", target: id }, "changes() = 1"),
  ]);
  const row = (updated.results as InviteRow[])[0];
  if (!row) {
    const after = await db
      .prepare("SELECT used_at, revoked_at, expires_at, token_hash FROM invites WHERE org_id = ? AND id = ?")
      .bind(org.id, id)
      .first<{ used_at: number | null; revoked_at: number | null; expires_at: number; token_hash: string }>();
    if (!after) throw new HttpError(404, "not-found");
    if (after.used_at !== null) throw new HttpError(409, "already-used");
    if (after.revoked_at !== null || after.expires_at <= now || after.token_hash === before.token_hash) throw new HttpError(409, "invite-closed");
    throw new HttpError(409, "conflict");
  }
  return { invite: view(row), token };
}
