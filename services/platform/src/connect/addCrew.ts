// R68 POST /api/org/shows/:id/connect/crew (org-admin): Add crew to a show's Intercom
// (docs/reference/platform-api.md C7 R68; platform addendum 2026-12-24-platform-add-crew-addendum.md).
//
// Body: {email} or {person_id} (exactly one), crew_role, and org_role for a new invite (default
// member). In this order:
// 1. the show: the guarded org's show :id, else 404 (another org's show, acting included, and an
//    unknown or malformed id are the same 404; nothing else is read or written);
// 2. the body: exactly one target (400 bad-target), the email through parseInviteEmail, the
//    person id by shape (404 when it cannot exist), crew_role and org_role; an archived show is
//    409 archived;
// 3. capacity, before anything commits: Connect's getShow; unavailable, or a view without a
//    numeric `members_total`, is 503 connect-unavailable; `members_total` (every stored member
//    row, gone included, Connect's own reconcile count) already at 100 is 409 crew_too_large;
// 4. the target, strictly within the guarded org (one read, active people only): a person id must
//    be the org's member (404); an email selects an existing member only through a VERIFIED email
//    (platform Q4), two such members are 409 ambiguous; an email that only an unverified member
//    claims is 409 pick-member {person_id} (never matched, never an invite they could not use);
//    an email of anyone outside this org (verified or not) is an ordinary invite here, the same
//    answer, statements and audit rows as an unknown address, so nothing confirms who is in
//    another org;
// 5. member path (addShowToMembership) or invite path (extend the email's open invite in place,
//    409 already-crew when it already grants connect on the show and 409 org-role-differs when a
//    named org_role is not the invite's; else a new invite preset to connect and this show,
//    through createInvite's rules);
// 6. after that batch, one `connect.crew.add` audit row (target the show, detail `member:<person id>` or
//    `invite:<invite id>`), by orgActor (kind `platform` while acting);
// 7. a fresh getShow with the new crew for the answer (`connect` null when it fails: the change
//    stands); when the invite's new Invited row was restored from kept settings, a
//    `connect.crew.restore` audit row (detail the invite id). A change that reaches every show
//    (an allow-list of null) also syncs the org's other shows, best effort.
// The invite token is in the 201 answer's `url` only (a new invite; null when one was extended):
// never logged, audited, stored or sent to Connect.

import { publicOrigin } from "../auth/session";
import { audit } from "../lib/audit";
import { HttpError, json, readJson } from "../lib/http";
import { orgActor, orgOf } from "../orgs/guards";
import { createInvite, extendInvite, openInviteFor, parseInviteEmail, type InviteView } from "../orgs/invites";
import { addShowToMembership, parseCrewRole, parseOrgRole, personIn, type PersonView } from "../orgs/memberships";
import type { Ctx } from "../router";
import { showInOrg } from "../shows/shows";
import type { AdminShow, PlatformShow } from "./adminApi";
import { crewFor } from "./crew";
import { callerOf, connectCall, defer, ROUTE_TIMEOUT_MS, syncConnect } from "./sync";

/** Connect's MAX_MEMBERS: stored member rows per show, gone ones included. */
export const MAX_SHOW_MEMBERS = 100;
const PERSON_ID_RE = /^p_[A-Za-z0-9_-]{16}$/;

type Target = { kind: "person"; person_id: string } | { kind: "email"; email: string };

function parseTarget(b: Record<string, unknown>): Target {
  const hasEmail = b.email !== undefined;
  const hasPerson = b.person_id !== undefined;
  if (hasEmail === hasPerson) throw new HttpError(400, "bad-target");
  if (hasPerson) {
    if (typeof b.person_id !== "string" || !PERSON_ID_RE.test(b.person_id)) throw new HttpError(404, "not-found");
    return { kind: "person", person_id: b.person_id };
  }
  const email = parseInviteEmail(b.email);
  if (email === null) throw new HttpError(400, "bad-target");
  return { kind: "email", email };
}

/** getShow with the crew as it is now; null when Connect or the crew read is unavailable. */
async function viewNow(ctx: Ctx, show: PlatformShow): Promise<{ ok: true; value: AdminShow } | { ok: false; status: number; error: string } | null> {
  const org = orgOf(ctx);
  const crew = await crewFor(ctx.env.DB, org.id, show.id, ctx.now);
  const caller = callerOf(ctx);
  const r = await connectCall(ctx.env, ROUTE_TIMEOUT_MS, (api) => api.getShow(caller, show, crew));
  if ("unavailable" in r) return null;
  return r;
}

/**
 * Who `email` names in the guarded org, in one org-scoped read (active people only): the verified
 * members (at most two kept: two are ambiguous), and the first member whose address is only a claim
 * (a Microsoft or unverified Google email), whom the caller must pick instead.
 */
async function membersByEmail(db: D1Database, org_id: string, email: string): Promise<{ verified: string[]; unverified: string | null }> {
  const { results } = await db
    .prepare(
      `SELECT m.person_id, p.email_verified FROM memberships m JOIN people p ON p.id = m.person_id
       WHERE m.org_id = ? AND p.status = 'active' AND p.email IS NOT NULL AND lower(trim(p.email)) = ?
       ORDER BY p.email_verified DESC, m.created_at, m.person_id LIMIT 3`,
    )
    .bind(org_id, email)
    .all<{ person_id: string; email_verified: number }>();
  return {
    verified: results.filter((r) => r.email_verified === 1).map((r) => r.person_id),
    unverified: results.find((r) => r.email_verified !== 1)?.person_id ?? null,
  };
}

/** R68. */
export async function addCrewRoute(ctx: Ctx): Promise<Response> {
  const org = orgOf(ctx);
  const row = await showInOrg(ctx.env.DB, org.id, ctx.params.id);
  if (!row) throw new HttpError(404, "not-found");
  const show: PlatformShow = { id: row.id, org_id: row.org_id, name: row.name, slug: row.slug, archived: row.archived === 1 };

  const b = await readJson(ctx.req);
  if (!b) throw new HttpError(400, "bad-json");
  const target = parseTarget(b);
  const crew_role = parseCrewRole(b.crew_role);
  const named_org_role = b.org_role === undefined ? null : parseOrgRole(b.org_role);
  const org_role = named_org_role ?? "member";
  if (show.archived) throw new HttpError(409, "archived");

  // Capacity first: nothing commits on a show Connect would refuse to grow. A view without a
  // numeric members_total (a Connect that predates it) is unavailable, never a pass.
  const before = await viewNow(ctx, show);
  if (!before) return json({ error: "connect-unavailable" }, 503);
  if (!before.ok) return json({ error: before.error }, before.status);
  const total = (before.value as { members_total?: unknown }).members_total;
  if (typeof total !== "number" || !Number.isFinite(total)) return json({ error: "connect-unavailable" }, 503);
  if (total >= MAX_SHOW_MEMBERS) return json({ error: "crew_too_large" }, 409);

  let person_id: string | null = null;
  if (target.kind === "person") {
    if (!(await personIn(ctx.env.DB, org, target.person_id))) throw new HttpError(404, "not-found");
    person_id = target.person_id;
  } else {
    const found = await membersByEmail(ctx.env.DB, org.id, target.email);
    if (found.verified.length > 1) throw new HttpError(409, "ambiguous");
    // An org member whose address is only a claim: never matched, and never sent a link they could
    // not use (they are already a member). The caller picks them (person_id) instead.
    if (found.verified.length === 0 && found.unverified) return json({ error: "pick-member", person_id: found.unverified }, 409);
    person_id = found.verified[0] ?? null;
  }

  const actor = orgActor(ctx);
  let added: { added: "member"; person: PersonView } | { added: "invite"; invite: InviteView; url: string | null };
  let reachesEveryShow: boolean;
  if (person_id !== null) {
    const person = await addShowToMembership(ctx.env.DB, org, actor, person_id, show.id, crew_role, ctx.now);
    added = { added: "member", person };
    reachesEveryShow = person.shows === null;
  } else {
    const email = (target as { email: string }).email;
    if (org_role === "owner" && org.role !== "owner") throw new HttpError(403, "owner-only");
    const extend = async (id: string) => ({ added: "invite" as const, invite: await extendInvite(ctx.env.DB, org, actor, id, show.id, crew_role, ctx.now, named_org_role), url: null });
    const create = async () => {
      const { invite, token } = await createInvite(ctx.env.DB, org, actor, { email, org_role, crew_role, products: ["connect"], shows: [show.id] }, ctx.now);
      return { added: "invite" as const, invite, url: `${publicOrigin(ctx.env)}/invite#${token}` };
    };
    // The email's open invite is extended, else a new one is made. A race changes which: the open
    // invite used or revoked meanwhile (extend: 409 conflict) means a new one; another request's
    // new invite (create: 409 invite-open) means extending that. Decided again, at most twice more.
    let result: Awaited<ReturnType<typeof create>> | Awaited<ReturnType<typeof extend>> | null = null;
    for (let attempt = 0; result === null; attempt++) {
      const open = await openInviteFor(ctx.env.DB, org, email, ctx.now);
      try {
        result = open ? await extend(open.id) : await create();
      } catch (e) {
        const raced = e instanceof HttpError && ((open && e.code === "conflict") || (!open && e.code === "invite-open"));
        if (!raced || attempt >= 2) throw e;
      }
    }
    added = result;
    reachesEveryShow = added.invite.shows === null;
  }
  const detail = added.added === "member" ? `member:${added.person.person_id}` : `invite:${added.invite.id}`;
  await audit(ctx.env.DB, { at: ctx.now, org_id: org.id, actor, action: "connect.crew.add", target: show.id, detail }).run();

  // The answer's view, with the new crew. The change has committed: a failure here is `connect: null`.
  let connect: AdminShow | null = null;
  try {
    const after = await viewNow(ctx, show);
    if (after?.ok) connect = after.value;
  } catch {
    connect = null;
  }
  if (connect && added.added === "invite") {
    const invite_id = added.invite.id;
    // Restored by this call: the row is new in this answer and carries restored_at.
    const wasThere = before.value.members.some((m) => m.invite === invite_id);
    const restored = !wasThere && connect.members.some((m) => m.kind === "invited" && m.invite === invite_id && m.restored_at !== null);
    if (restored) await audit(ctx.env.DB, { at: ctx.now, org_id: org.id, actor, action: "connect.crew.restore", target: show.id, detail: invite_id }).run();
  }
  if (reachesEveryShow) await defer(ctx, syncConnect(ctx.env, callerOf(ctx), "all", ctx.now));
  return json({ ...added, connect }, added.added === "member" ? 200 : 201);
}
