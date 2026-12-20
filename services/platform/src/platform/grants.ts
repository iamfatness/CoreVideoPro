// Licence grants (R48-R50; spec 8.3-8.5).
//
// A grant gives an organisation N free seats of Pro or Edge, or switches Volt on, from starts_at
// until ends_at (open-ended when null), with a note. Grants are the owner's alone: only a person
// holding licence_granter creates or ends one (the `licence-granter` guard, src/platform/admin.ts);
// platform admins can list them (R48) but not make seats. A grant to an email with no organisation
// yet is pending (org_id NULL) on a new-organisation invite; accepting that invite's link creates
// the org with the seats already on it (src/orgs/invites.ts). Grants are never deleted, and ending
// one only sets ends_at: it never touches machines or leases (spec 8.4, machines over the count
// simply cannot renew). Every create and end is audited with actor kind `platform`, in the grant's
// org (no org while pending); the detail is `{product, quantity, ends_at}`, never the invite token.

import { audit, type AuditActor } from "../lib/audit";
import { newId } from "../lib/crypto";
import { HttpError, isoTime } from "../lib/http";
import { newOrgInvite, parseInviteEmail } from "../orgs/invites";
import { cleanOrgName } from "../orgs/orgs";
import type { GrantProduct } from "./seats";

export const ORG_ID_RE = /^o_[A-Za-z0-9_-]{16}$/;
export const GRANT_ID_RE = /^g_[A-Za-z0-9_-]{16}$/;
const PRODUCTS: readonly GrantProduct[] = ["pro", "edge", "volt"];
const MAX_NOTE = 500;
const MAX_LISTED = 1000;
const RFC3339_RE = /^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}(\.\d{1,3})?(Z|[+-]\d{2}:\d{2})$/;

export type GrantTarget = { org_id: string } | { email: string; new_org_name: string };
export type GrantInput = GrantTarget & { product: GrantProduct; quantity: number; starts_at: number | null; ends_at: number | null; note: string };

export type GrantView = {
  id: string;
  org_id: string | null;
  product: GrantProduct;
  quantity: number;
  starts_at: string;
  ends_at: string | null;
  note: string;
  created_by: string;
  created_at: string;
  /** Counting at the time of the answer. */
  active: boolean;
  /** For a grant waiting on its new-organisation invite: who it was sent to and the org it makes. */
  pending: { email: string | null; new_org_name: string | null } | null;
};

type Row = {
  id: string;
  org_id: string | null;
  product: GrantProduct;
  quantity: number;
  starts_at: number;
  ends_at: number | null;
  note: string;
  created_by: string;
  created_at: number;
  email: string | null;
  new_org_name: string | null;
};

const SELECT = `SELECT g.id, g.org_id, g.product, g.quantity, g.starts_at, g.ends_at, g.note, g.created_by, g.created_at, i.email, i.new_org_name
  FROM grants g LEFT JOIN invites i ON i.id = g.invite_id`;

function view(r: Row, now: number): GrantView {
  return {
    id: r.id,
    org_id: r.org_id,
    product: r.product,
    quantity: r.quantity,
    starts_at: isoTime(r.starts_at) as string,
    ends_at: isoTime(r.ends_at),
    note: r.note,
    created_by: r.created_by,
    created_at: isoTime(r.created_at) as string,
    active: r.starts_at <= now && (r.ends_at === null || r.ends_at > now),
    pending: r.org_id === null ? { email: r.email, new_org_name: r.new_org_name } : null,
  };
}

/** `{product, quantity, ends_at}` for the audit detail. */
function detail(product: string, quantity: number, ends_at: number | null): string {
  return JSON.stringify({ product, quantity, ends_at: isoTime(ends_at) });
}

/** An optional RFC 3339 time: absent or null = null, else epoch ms; anything else is 400 `code`. */
export function parseTime(v: unknown, code: string): number | null {
  if (v === undefined || v === null) return null;
  if (typeof v !== "string" || !RFC3339_RE.test(v)) throw new HttpError(400, code);
  const ms = Date.parse(v);
  if (!Number.isFinite(ms)) throw new HttpError(400, code);
  return ms;
}

/** R49's body: `{org_id, …}` or `{email, new_org_name, …}` (exactly one), product, quantity, note. */
export function parseGrantInput(b: Record<string, unknown>, now: number): GrantInput {
  const hasOrg = b.org_id !== undefined;
  const hasEmail = b.email !== undefined || b.new_org_name !== undefined;
  if (hasOrg === hasEmail || (hasEmail && (b.email === undefined || b.new_org_name === undefined))) throw new HttpError(400, "bad-target");
  let target: GrantTarget;
  if (hasOrg) {
    if (typeof b.org_id !== "string" || !ORG_ID_RE.test(b.org_id)) throw new HttpError(404, "not-found");
    target = { org_id: b.org_id };
  } else {
    const email = parseInviteEmail(b.email);
    if (!email) throw new HttpError(400, "bad-email");
    const new_org_name = cleanOrgName(b.new_org_name);
    if (!new_org_name) throw new HttpError(400, "bad-name");
    target = { email, new_org_name };
  }
  const product = b.product as GrantProduct;
  if (typeof b.product !== "string" || !PRODUCTS.includes(product)) throw new HttpError(400, "bad-product");
  const q = b.quantity;
  if (typeof q !== "number" || !Number.isInteger(q) || q < 1 || q > 1000 || (product === "volt" && q !== 1)) throw new HttpError(400, "bad-quantity");
  if (typeof b.note !== "string") throw new HttpError(400, "bad-note");
  const note = b.note.trim();
  if (note.length < 1 || note.length > MAX_NOTE || /[\u0000-\u0008\u000b-\u001f\u007f]/.test(note)) throw new HttpError(400, "bad-note");
  const starts_at = parseTime(b.starts_at, "bad-starts-at");
  const ends_at = parseTime(b.ends_at, "bad-ends-at");
  if (ends_at !== null && (ends_at <= now || ends_at <= (starts_at ?? now))) throw new HttpError(400, "bad-ends-at");
  return { ...target, product, quantity: q, starts_at, ends_at, note };
}

async function readGrant(db: D1Database, id: string, now: number): Promise<GrantView | null> {
  const r = await db.prepare(`${SELECT} WHERE g.id = ?`).bind(id).first<Row>();
  return r ? view(r, now) : null;
}

/**
 * R49. With `org_id` the org must exist, active or suspended (404). With `email` + `new_org_name`
 * it creates the new-organisation invite too and returns its URL's token (shown once; R49 answers
 * the URL). Grant, invite and their audit rows land in one batch.
 */
export async function createGrant(db: D1Database, actor: AuditActor, input: GrantInput, now: number): Promise<{ grant: GrantView; invite_token?: string }> {
  if (!actor.id) throw new Error("a grant needs a person");
  const id = newId("g");
  const starts_at = input.starts_at ?? now;
  const statements: D1PreparedStatement[] = [];
  let org_id: string | null = null;
  let invite_id: string | null = null;
  let invite_token: string | undefined;
  if ("org_id" in input) {
    const exists = await db.prepare("SELECT 1 AS x FROM orgs WHERE id = ?").bind(input.org_id).first("x");
    if (!exists) throw new HttpError(404, "not-found");
    org_id = input.org_id;
  } else {
    const inv = await newOrgInvite(db, actor, { email: input.email, new_org_name: input.new_org_name, grant_id: id }, now);
    invite_id = inv.id;
    invite_token = inv.token;
    statements.push(...inv.statements);
  }
  statements.push(
    db
      .prepare("INSERT INTO grants (id, org_id, invite_id, product, quantity, starts_at, ends_at, note, created_by, created_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)")
      .bind(id, org_id, invite_id, input.product, input.quantity, starts_at, input.ends_at, input.note, actor.id, now),
    audit(db, { at: now, org_id, actor, action: "grant.create", target: id, detail: detail(input.product, input.quantity, input.ends_at) }),
  );
  await db.batch(statements);
  const grant = await readGrant(db, id, now);
  if (!grant) throw new Error("grant vanished after insert");
  return invite_token ? { grant, invite_token } : { grant };
}

/**
 * R50. Ends the grant at `ends_at` (now when null; never earlier than now, 400 bad-ends-at). It
 * only ever brings the end closer: a grant already ending sooner is returned as it is, unaudited.
 * 404 when there is no such grant. Nothing else changes (spec 8.4).
 */
export async function endGrant(db: D1Database, actor: AuditActor, id: string, ends_at: number | null, now: number): Promise<GrantView> {
  const at = ends_at ?? now;
  if (at < now) throw new HttpError(400, "bad-ends-at");
  const g = await db.prepare("SELECT product, quantity FROM grants WHERE id = ?").bind(id).first<{ product: string; quantity: number }>();
  if (!g) throw new HttpError(404, "not-found");
  await db.batch([
    db.prepare("UPDATE grants SET ends_at = ?1 WHERE id = ?2 AND (ends_at IS NULL OR ends_at > ?1)").bind(at, id),
    // The grant's org as it is now (a pending grant may have been attached since it was read).
    db
      .prepare(
        `INSERT INTO audit (at, org_id, actor_kind, actor_id, actor_label, action, target, outcome, detail)
         SELECT ?, org_id, ?, ?, ?, 'grant.end', id, 'ok', ? FROM grants WHERE id = ? AND changes() = 1`,
      )
      .bind(now, actor.kind, actor.id, actor.label, detail(g.product, g.quantity, at), id),
  ]);
  const grant = await readGrant(db, id, now);
  if (!grant) throw new HttpError(404, "not-found");
  return grant;
}

/** R48. Every grant (or one org's: 404 when the org does not exist), newest first, at most 1000. */
export async function listGrants(db: D1Database, org_id: string | null, now: number): Promise<GrantView[]> {
  if (org_id !== null) {
    const exists = await db.prepare("SELECT 1 AS x FROM orgs WHERE id = ?").bind(org_id).first("x");
    if (!exists) throw new HttpError(404, "not-found");
    const { results } = await db.prepare(`${SELECT} WHERE g.org_id = ? ORDER BY g.created_at DESC, g.id LIMIT ?`).bind(org_id, MAX_LISTED).all<Row>();
    return results.map((r) => view(r, now));
  }
  const { results } = await db.prepare(`${SELECT} ORDER BY g.created_at DESC, g.id LIMIT ?`).bind(MAX_LISTED).all<Row>();
  return results.map((r) => view(r, now));
}
