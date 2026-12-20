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
import { addMembership, type MembershipFields } from "./memberships";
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

/** R19. Only an owner may invite an owner (403 owner-only). */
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
  await db.batch([
    db
      .prepare(
        "INSERT INTO invites (id, org_id, email, token_hash, org_role, crew_role, products, shows, expires_at, created_by, created_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
      )
      .bind(id, org.id, row.email, await sha256Hex(token), row.org_role, row.crew_role, row.products, row.shows, row.expires_at, actor.id, now),
    audit(db, { at: now, org_id: org.id, actor, action: "invite.create", target: id, detail: input.org_role }),
  ]);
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
    .prepare("SELECT id, email, org_role, crew_role, products, shows, expires_at, used_at, revoked_at FROM invites WHERE org_id = ? ORDER BY created_at DESC, id LIMIT 500")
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
};

type Accepted = { org_id: string } | "already-member" | null;

/** Accepts the invite whose token hashes to `token_hash` for `person`. */
async function acceptByHash(db: D1Database, token_hash: string, person: { id: string; email: string | null; email_verified: boolean }, now: number): Promise<Accepted> {
  const find = () =>
    db
      .prepare("SELECT id, org_id, org_role, crew_role, products, shows, new_org_name, expires_at, used_at, used_by, revoked_at, created_by FROM invites WHERE token_hash = ?")
      .bind(token_hash)
      .first<Found>();
  const inv = await find();
  if (!inv) return null;
  if (inv.used_at !== null) return inv.used_by === person.id && inv.org_id ? { org_id: inv.org_id } : null;
  if (inv.revoked_at !== null || inv.expires_at <= now) return null;
  // An owner invite (org) also needs its creator to be an active owner still, checked in the claim.
  // An invite you created is never yours to accept (a platform admin acting for an org must not
  // turn support access into a membership). Checked here and again inside every claim below.
  if (inv.created_by === person.id) return null;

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
           AND EXISTS (SELECT 1 FROM orgs WHERE id = ? AND status = 'active')
           AND NOT EXISTS (SELECT 1 FROM memberships WHERE org_id = ? AND person_id = ?)
           AND (org_role <> 'owner' OR EXISTS (SELECT 1 FROM memberships c WHERE c.org_id = invites.org_id AND c.person_id = invites.created_by
             AND c.status = 'active' AND c.org_role = 'owner'))`,
        )
        .bind(now, person.id, token_hash, now, person.id, org_id, org_id, org_id, person.id),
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
  if (claim.meta.changes === 1) return { org_id };

  // Not consumed here: a retry by the same person, an existing member, or a lost race.
  const again = await find();
  if (again?.used_at !== null && again?.used_by === person.id && again.org_id) return { org_id: again.org_id };
  if (inv.org_id && again?.used_at === null) {
    const member = await db.prepare("SELECT 1 AS x FROM memberships WHERE org_id = ? AND person_id = ?").bind(inv.org_id, person.id).first("x");
    if (member) return "already-member";
  }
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
 * R51. What an open invite would do for `person`, read-only, so the page can say it before Accept.
 * Null (404 invite-invalid) exactly where R11 would refuse it: unknown, used by someone else,
 * revoked, expired, created by the caller, an org that is not active, or an owner invite whose
 * creator is no longer an active owner. Never returns the token, its hash or any id.
 */
export async function previewInvite(db: D1Database, token: string, person: { id: string }, now: number): Promise<InvitePreview | null> {
  if (!INVITE_TOKEN_RE.test(token)) return null;
  const inv = await db
    .prepare("SELECT id, org_id, org_role, crew_role, products, shows, new_org_name, expires_at, used_at, used_by, revoked_at, created_by FROM invites WHERE token_hash = ?")
    .bind(await sha256Hex(token))
    .first<Found>();
  if (!inv) return null;
  const accepted = inv.used_at !== null && inv.used_by === person.id;
  if (inv.used_at !== null && !accepted) return null;
  if (!accepted && (inv.revoked_at !== null || inv.expires_at <= now)) return null;
  if (inv.created_by === person.id) return null;
  let org_name: string;
  let already_member = false;
  let showNames: string[] | null = null;
  const org_id = inv.org_id;
  if (org_id) {
    const org = await db.prepare("SELECT name FROM orgs WHERE id = ? AND status = 'active'").bind(org_id).first<string>("name");
    if (org === null) return null;
    if (!accepted && inv.org_role === "owner") {
      const creatorOwner = await db
        .prepare("SELECT 1 AS x FROM memberships WHERE org_id = ? AND person_id = ? AND status = 'active' AND org_role = 'owner'")
        .bind(org_id, inv.created_by)
        .first("x");
      if (!creatorOwner) return null;
    }
    org_name = org;
    if (!accepted) already_member = (await db.prepare("SELECT 1 AS x FROM memberships WHERE org_id = ? AND person_id = ?").bind(org_id, person.id).first("x")) !== null;
    const ids = inv.shows === null ? null : (JSON.parse(inv.shows) as string[]);
    if (ids) {
      if (ids.length === 0) showNames = [];
      else {
        const { results } = await db
          .prepare(`SELECT name FROM shows WHERE org_id = ? AND id IN (${ids.map(() => "?").join(",")}) ORDER BY name`)
          .bind(org_id, ...ids)
          .all<{ name: string }>();
        showNames = results.map((r) => r.name);
      }
    }
  } else {
    if (accepted) return null;
    org_name = inv.new_org_name as string;
  }
  const invited_by = org_id && inv.created_by ? ((await db.prepare("SELECT name FROM people WHERE id = ?").bind(inv.created_by).first<string>("name")) || null) : null;
  return {
    org_name,
    new_org: org_id === null,
    org_role: inv.org_role,
    crew_role: inv.crew_role,
    products: JSON.parse(inv.products) as string[],
    shows: showNames,
    invited_by,
    expires_at: isoTime(inv.expires_at) as string,
    accepted,
    already_member,
  };
}

/**
 * R11. `{org_id}` when the person joined (or had already used this invite); null when the token is
 * unknown, used by someone else, revoked, expired or for a suspended org (404 invite-invalid).
 * 409 already-member when the person is already in that org (the invite stays open).
 */
export async function acceptInvite(db: D1Database, token: string, person: { id: string; email: string | null; email_verified: boolean }, now: number): Promise<{ org_id: string } | null> {
  if (!INVITE_TOKEN_RE.test(token)) return null;
  const r = await acceptByHash(db, await sha256Hex(token), person, now);
  if (r === "already-member") throw new HttpError(409, "already-member");
  return r;
}

/**
 * After sign-in: accepts every open org invite whose email equals the person's email, but only when
 * that email is verified (Google with email_verified; never Microsoft). Returns the org ids joined.
 */
export async function applyEmailInvites(db: D1Database, person: { id: string; email: string | null }, emailVerified: boolean, now: number): Promise<string[]> {
  if (!emailVerified || !person.email) return [];
  const email = person.email.trim().toLowerCase();
  // Cross-org by design: the verified email is the key. Only org invites (org_id set) match here.
  const { results } = await db
    .prepare(
      "SELECT token_hash FROM invites WHERE email = ? AND org_id IS NOT NULL AND used_at IS NULL AND revoked_at IS NULL AND expires_at > ? ORDER BY created_at LIMIT ?",
    )
    .bind(email, now, MAX_EMAIL_INVITES)
    .all<{ token_hash: string }>();
  const joined: string[] = [];
  for (const { token_hash } of results) {
    const r = await acceptByHash(db, token_hash, { id: person.id, email, email_verified: true }, now);
    if (r && r !== "already-member") joined.push(r.org_id);
  }
  return joined;
}
