// Organisation and onboarding routes R9-R23 (docs/reference/platform-api.md C7).
//
// R9  POST /api/onboarding/orgs                     session-csrf  {name}
// R10 POST /api/onboarding/join                     session-csrf  {code}            JOIN_LIMITER 10/person
// R11 POST /api/invites/accept                      session-csrf  {token}
// R51 POST /api/invites/preview                     session-csrf  {token}  (read-only: what R11 would do)
// R12 GET  /api/org                                 org-member
// R13 POST /api/org                                 org-admin     {name}
// R14 POST /api/org/join-code/rotate                org-admin
// R15 GET  /api/org/people                          org-admin
// R16 POST /api/org/people/:person_id               org-admin     patch
// R17 POST /api/org/people/:person_id/remove        org-admin
// R18 GET  /api/org/invites                         org-admin
// R19 POST /api/org/invites                         org-admin     {email?,org_role,crew_role?,products,shows?}
// R20 POST /api/org/invites/:id/revoke              org-admin
// R69 POST /api/org/invites/:id/rotate              org-admin     (New link: same invite, new token)
// R21 GET  /api/org/join-requests                   org-admin
// R22 POST /api/org/join-requests/:id/approve       org-admin     {org_role,crew_role?,products,shows?}
// R23 POST /api/org/join-requests/:id/decline       org-admin
// R27 GET  /api/org/machines                        org-admin
// R28 POST /api/org/machines/:id                    org-admin     {name?,kind?,show_id?}
// R29 POST /api/org/machines/:id/release            org-admin
// R30 GET  /api/org/enrolment-tokens                org-admin
// R31 POST /api/org/enrolment-tokens                org-admin     {product,show_id?,expires_in_hours,max_uses,note?}
// R32 POST /api/org/enrolment-tokens/:id/revoke     org-admin
//
// Every org route takes the org from the session through the org guard (src/orgs/guards.ts), never
// from the request. Session POSTs other than R10 count against ADMIN_LIMITER (60/person/min; the org
// guard does it for R13-R32). Logs and audit never carry invite tokens, join codes or enrolment tokens.

import { publicOrigin, sessionOf, type SessionCtx } from "../auth/session";
import { callerOf, defer, syncAfterAccept, syncConnect } from "../connect/sync";
import { emailLabel } from "../lib/audit";
import { HttpError, json, readJson } from "../lib/http";
import { overLimit } from "../lib/ratelimit";
import { createEnrolmentToken, listEnrolmentTokens, parseEnrolmentTokenInput, revokeEnrolmentToken } from "../machines/enrolment";
import { listMachines, machineInOrg, machineView, parseMachinePatch, revokeMachine, updateMachine } from "../machines/machines";
import { seatSummary } from "../platform/seats";
import { actingStopAudit } from "../platform/admin";
import type { Ctx, RouteDef } from "../router";
import { orgActor, orgOf } from "./guards";
import { acceptInvite, createInvite, previewInvite, listInvites, parseInviteEmail, revokeInvite, rotateInvite } from "./invites";
import { approve, decline, listJoinRequests, requestJoin } from "./joinRequests";
import { listPeople, parseMembershipFields, parsePatch, removeMembership, updateMembership } from "./memberships";
import { checkOwnedCap, cleanOrgName, createOrg, joinCodeOf, renameOrg, rotateJoinCode } from "./orgs";

const RATE_LIMITED = (): Response => json({ error: "rate-limited" }, 429, { "retry-after": "60" });
const MAX_CODE_INPUT = 64;
const ID_RE = { p: /^p_[A-Za-z0-9_-]{16}$/, i: /^i_[A-Za-z0-9_-]{16}$/, jr: /^jr_[A-Za-z0-9_-]{16}$/, m: /^m_[A-Za-z0-9_-]{16}$/, et: /^et_[A-Za-z0-9_-]{16}$/ };

async function body(ctx: Ctx): Promise<Record<string, unknown>> {
  const b = await readJson(ctx.req);
  if (!b) throw new HttpError(400, "bad-json");
  return b;
}

/** A path id of the expected shape, else 404 (an id that cannot exist is simply not there). */
function idParam(ctx: Ctx, name: string, re: RegExp): string {
  const v = ctx.params[name];
  if (!re.test(v)) throw new HttpError(404, "not-found");
  return v;
}

/**
 * Points the session at `org_id` when the person is an active member of that active org. Landing
 * ends acting; when the session was acting, the acted-for org's log gets `platform.act-as.stop`.
 */
async function land(db: D1Database, s: SessionCtx, org_id: string, now: number): Promise<void> {
  await db.batch([
    db
      .prepare(
        `UPDATE sessions SET current_org = ?, acting = 0 WHERE id_hash = ?
         AND EXISTS (SELECT 1 FROM memberships m JOIN orgs o ON o.id = m.org_id WHERE m.org_id = ? AND m.person_id = ? AND m.status = 'active' AND o.status = 'active')`,
      )
      .bind(org_id, s.hash, org_id, s.person.id),
    ...actingStopAudit(db, s, now),
    db.prepare("UPDATE memberships SET last_used_at = ? WHERE org_id = ? AND person_id = ? AND status = 'active'").bind(now, org_id, s.person.id),
  ]);
}

// ---- onboarding (session-csrf) ----

async function createOrgRoute(ctx: Ctx): Promise<Response> {
  const s = sessionOf(ctx);
  if (await overLimit(ctx.env.ADMIN_LIMITER, `p:${s.person.id}`)) return RATE_LIMITED();
  const name = cleanOrgName((await body(ctx)).name);
  if (!name) return json({ error: "bad-name" }, 400);
  await checkOwnedCap(ctx.env.DB, s.person.id);
  const org = await createOrg(ctx.env.DB, s.person.id, name, ctx.now, { kind: "person", id: s.person.id, label: emailLabel(s.person.email, s.person.email_verified) });
  await land(ctx.env.DB, s, org.id, ctx.now);
  return json({ org }, 201);
}

async function joinRoute(ctx: Ctx): Promise<Response> {
  const s = sessionOf(ctx);
  // Every lookup counts, good or bad, before anything is read.
  if (await overLimit(ctx.env.JOIN_LIMITER, `p:${s.person.id}`)) return RATE_LIMITED();
  const code = (await readJson(ctx.req))?.code;
  if (typeof code !== "string" || code.length > MAX_CODE_INPUT) return json({ error: "unknown-code" }, 404);
  const r = await requestJoin(ctx.env.DB, s.person, code, ctx.now);
  return json({ request: { id: r.id, org_name: r.org_name, status: "pending" } }, 201);
}

async function acceptRoute(ctx: Ctx): Promise<Response> {
  const s = sessionOf(ctx);
  if (await overLimit(ctx.env.ADMIN_LIMITER, `p:${s.person.id}`)) return RATE_LIMITED();
  const token = (await readJson(ctx.req))?.token;
  const invalid = () => json({ error: "invite-invalid" }, 404);
  if (typeof token !== "string") return invalid();
  const r = await acceptInvite(ctx.env.DB, token, s.person, ctx.now);
  if (!r) return invalid();
  const name = await ctx.env.DB.prepare("SELECT name FROM orgs WHERE id = ?").bind(r.org_id).first<string>("name");
  await land(ctx.env.DB, s, r.org_id, ctx.now);
  // Connect learns the new crew member (and carries their Invited row over) at once, best effort,
  // after the response (src/connect/sync.ts syncAfterAccept).
  await defer(ctx, syncAfterAccept(ctx.env, r, ctx.now));
  return json({ org: { id: r.org_id, name } });
}

/** R51: the invite's organisation, role and inviter, before Accept. The token stays in the body. */
async function previewRoute(ctx: Ctx): Promise<Response> {
  const s = sessionOf(ctx);
  if (await overLimit(ctx.env.ADMIN_LIMITER, `p:${s.person.id}`)) return RATE_LIMITED();
  const token = (await readJson(ctx.req))?.token;
  const preview = typeof token === "string" ? await previewInvite(ctx.env.DB, token, s.person, ctx.now) : null;
  return preview ? json({ invite: preview }) : json({ error: "invite-invalid" }, 404);
}

// ---- the current org ----

async function getOrg(ctx: Ctx): Promise<Response> {
  const org = orgOf(ctx);
  const out: Record<string, unknown> = {
    org: { id: org.id, name: org.name, status: org.status, founding: org.founding },
    me: { org_role: org.role, crew_role: org.crew_role, products: org.products, shows: org.shows },
  };
  // Support (acting) never sees the code: it has no use for it, and it would let a platform admin
  // ask to join quietly. The org's own admins and owners do.
  if (org.role !== "member" && !org.acting) out.join_code = await joinCodeOf(ctx.env.DB, org.id);
  out.seats = await seatSummary(ctx.env.DB, org.id, ctx.now);
  return json(out);
}

async function renameRoute(ctx: Ctx): Promise<Response> {
  const org = orgOf(ctx);
  const name = cleanOrgName((await body(ctx)).name);
  if (!name) return json({ error: "bad-name" }, 400);
  await renameOrg(ctx.env.DB, org.id, orgActor(ctx), name, ctx.now);
  return json({ org: { id: org.id, name, status: org.status, founding: org.founding } });
}

async function rotateRoute(ctx: Ctx): Promise<Response> {
  const org = orgOf(ctx);
  const join_code = await rotateJoinCode(ctx.env.DB, org.id, orgActor(ctx), ctx.now);
  // Acting may rotate a leaked code away but is not shown the new one.
  return json({ join_code: org.acting ? null : join_code });
}

async function peopleRoute(ctx: Ctx): Promise<Response> {
  return json({ people: await listPeople(ctx.env.DB, orgOf(ctx)) });
}

/**
 * After a committed membership change (R16, R17, R22): Connect's crews follow, best effort, after
 * the response (src/connect/sync.ts). The change never waits on or fails with Connect. R11 (a
 * person accepting an invite) syncs the invite's shows through syncAfterAccept instead.
 */
function afterMembershipChange(ctx: Ctx): Promise<void> {
  return defer(ctx, syncConnect(ctx.env, callerOf(ctx), "all", ctx.now));
}

async function updatePersonRoute(ctx: Ctx): Promise<Response> {
  const person_id = idParam(ctx, "person_id", ID_RE.p);
  const patch = parsePatch(await body(ctx));
  const person = await updateMembership(ctx.env.DB, orgOf(ctx), orgActor(ctx), person_id, patch, ctx.now);
  await afterMembershipChange(ctx);
  return json({ person });
}

async function removePersonRoute(ctx: Ctx): Promise<Response> {
  const person_id = idParam(ctx, "person_id", ID_RE.p);
  await removeMembership(ctx.env.DB, orgOf(ctx), orgActor(ctx), person_id, ctx.now);
  await afterMembershipChange(ctx);
  return json({ removed: true });
}

async function invitesRoute(ctx: Ctx): Promise<Response> {
  return json({ invites: await listInvites(ctx.env.DB, orgOf(ctx)) });
}

async function createInviteRoute(ctx: Ctx): Promise<Response> {
  const b = await body(ctx);
  const input = { ...parseMembershipFields(b), email: parseInviteEmail(b.email) };
  const { invite, token } = await createInvite(ctx.env.DB, orgOf(ctx), orgActor(ctx), input, ctx.now);
  // The token rides in the fragment: browsers never send it to the server, so it stays out of
  // request logs and Referer headers. The /invite page reads location.hash and posts it to R11.
  return json({ invite, url: `${publicOrigin(ctx.env)}/invite#${token}` }, 201);
}

async function revokeInviteRoute(ctx: Ctx): Promise<Response> {
  const id = idParam(ctx, "id", ID_RE.i);
  await revokeInvite(ctx.env.DB, orgOf(ctx), orgActor(ctx), id, ctx.now);
  return json({ revoked: true });
}

/** R69 New link: the same invite (its Connect row untouched) with a new token, shown once. */
async function rotateInviteRoute(ctx: Ctx): Promise<Response> {
  const id = idParam(ctx, "id", ID_RE.i);
  const { invite, token } = await rotateInvite(ctx.env.DB, orgOf(ctx), orgActor(ctx), id, ctx.now);
  return json({ invite, url: `${publicOrigin(ctx.env)}/invite#${token}` });
}

async function joinRequestsRoute(ctx: Ctx): Promise<Response> {
  return json({ requests: await listJoinRequests(ctx.env.DB, orgOf(ctx)) });
}

async function approveRoute(ctx: Ctx): Promise<Response> {
  const id = idParam(ctx, "id", ID_RE.jr);
  const b = await body(ctx);
  const membership = await approve(ctx.env.DB, orgOf(ctx), orgActor(ctx), id, parseMembershipFields(b), ctx.now);
  await afterMembershipChange(ctx);
  return json({ membership });
}

async function declineRoute(ctx: Ctx): Promise<Response> {
  const id = idParam(ctx, "id", ID_RE.jr);
  await decline(ctx.env.DB, orgOf(ctx), orgActor(ctx), id, ctx.now);
  return json({ declined: true });
}

// ---- machines (spec 7.2, 8.3) ----

async function machinesRoute(ctx: Ctx): Promise<Response> {
  return json({ machines: await listMachines(ctx.env.DB, orgOf(ctx).id, ctx.now) });
}

async function updateMachineRoute(ctx: Ctx): Promise<Response> {
  const id = idParam(ctx, "id", ID_RE.m);
  const org = orgOf(ctx);
  // 404 before reading the body, so another org's machine id is never distinguished by a 400.
  await machineView(ctx.env.DB, org.id, id, ctx.now);
  const patch = parseMachinePatch(await body(ctx));
  return json({ machine: await updateMachine(ctx.env.DB, org.id, orgActor(ctx), id, patch, ctx.now) });
}

/**
 * R29 Release seat: signs the machine out from here (status `released`, refresh revoked, revocation
 * entry, seat freed now; idempotent). Any org admin or owner may, whatever products their membership
 * holds (spec 8.3, 8.4: products are a usage allow-list, not an admin right); a platform admin
 * acting for the org counts as an admin and is audited as `platform` (orgActor).
 */
async function releaseMachineRoute(ctx: Ctx): Promise<Response> {
  const id = idParam(ctx, "id", ID_RE.m);
  const org = orgOf(ctx);
  const m = await machineInOrg(ctx.env.DB, org.id, id);
  if (!m) return json({ error: "not-found" }, 404);
  await revokeMachine(ctx.env.DB, org.id, m.id, "released", orgActor(ctx), ctx.now);
  return json({ released: true });
}

// ---- enrolment tokens (spec 7.2 "Enrolment tokens") ----

async function enrolmentTokensRoute(ctx: Ctx): Promise<Response> {
  return json({ tokens: await listEnrolmentTokens(ctx.env.DB, orgOf(ctx).id) });
}

/**
 * R31: the token is in this answer only (201 `{id, token}`). Any org admin or owner, whatever
 * products they hold. Never a platform admin acting for the org (403 acting-not-allowed): acting is
 * support, never a way to a membership, a seat or a machine credential (as R14, R16, R35). R30 and
 * R32 stay open to support: the list never shows a token, and revoking only takes access away.
 */
async function createEnrolmentTokenRoute(ctx: Ctx): Promise<Response> {
  if (orgOf(ctx).acting) return json({ error: "acting-not-allowed" }, 403);
  const input = parseEnrolmentTokenInput(await body(ctx));
  return json(await createEnrolmentToken(ctx.env.DB, orgOf(ctx), orgActor(ctx), input, ctx.now), 201);
}

async function revokeEnrolmentTokenRoute(ctx: Ctx): Promise<Response> {
  const id = idParam(ctx, "id", ID_RE.et);
  await revokeEnrolmentToken(ctx.env.DB, orgOf(ctx).id, orgActor(ctx), id, ctx.now);
  return json({ revoked: true });
}

export const ORG_ROUTES: RouteDef[] = [
  { id: "R9", method: "POST", pattern: "/api/onboarding/orgs", auth: "session-csrf", handler: createOrgRoute },
  { id: "R10", method: "POST", pattern: "/api/onboarding/join", auth: "session-csrf", handler: joinRoute },
  { id: "R11", method: "POST", pattern: "/api/invites/accept", auth: "session-csrf", handler: acceptRoute },
  { id: "R51", method: "POST", pattern: "/api/invites/preview", auth: "session-csrf", handler: previewRoute },
  { id: "R12", method: "GET", pattern: "/api/org", auth: "org-member", handler: getOrg },
  { id: "R13", method: "POST", pattern: "/api/org", auth: "org-admin", handler: renameRoute },
  { id: "R14", method: "POST", pattern: "/api/org/join-code/rotate", auth: "org-admin", handler: rotateRoute },
  { id: "R15", method: "GET", pattern: "/api/org/people", auth: "org-admin", handler: peopleRoute },
  { id: "R16", method: "POST", pattern: "/api/org/people/:person_id", auth: "org-admin", handler: updatePersonRoute },
  { id: "R17", method: "POST", pattern: "/api/org/people/:person_id/remove", auth: "org-admin", handler: removePersonRoute },
  { id: "R18", method: "GET", pattern: "/api/org/invites", auth: "org-admin", handler: invitesRoute },
  { id: "R19", method: "POST", pattern: "/api/org/invites", auth: "org-admin", handler: createInviteRoute },
  { id: "R20", method: "POST", pattern: "/api/org/invites/:id/revoke", auth: "org-admin", handler: revokeInviteRoute },
  { id: "R69", method: "POST", pattern: "/api/org/invites/:id/rotate", auth: "org-admin", handler: rotateInviteRoute },
  { id: "R21", method: "GET", pattern: "/api/org/join-requests", auth: "org-admin", handler: joinRequestsRoute },
  { id: "R22", method: "POST", pattern: "/api/org/join-requests/:id/approve", auth: "org-admin", handler: approveRoute },
  { id: "R23", method: "POST", pattern: "/api/org/join-requests/:id/decline", auth: "org-admin", handler: declineRoute },
  { id: "R27", method: "GET", pattern: "/api/org/machines", auth: "org-admin", handler: machinesRoute },
  { id: "R28", method: "POST", pattern: "/api/org/machines/:id", auth: "org-admin", handler: updateMachineRoute },
  { id: "R29", method: "POST", pattern: "/api/org/machines/:id/release", auth: "org-admin", handler: releaseMachineRoute },
  { id: "R30", method: "GET", pattern: "/api/org/enrolment-tokens", auth: "org-admin", handler: enrolmentTokensRoute },
  { id: "R31", method: "POST", pattern: "/api/org/enrolment-tokens", auth: "org-admin", handler: createEnrolmentTokenRoute },
  { id: "R32", method: "POST", pattern: "/api/org/enrolment-tokens/:id/revoke", auth: "org-admin", handler: revokeEnrolmentTokenRoute },
];
