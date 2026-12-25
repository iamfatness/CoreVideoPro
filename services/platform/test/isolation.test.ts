// Cross-organisation isolation: every registered route must say how org B tries to reach org A
// through it, and every attempt must answer the expected refusal without leaking any of org A's
// data. Each later task adds a case for each route it registers. The harness first checks that
// the attempt's method + path really reach the route the case is filed under, so a typo or a
// changed pattern cannot pass as "isolated" on the fallback 404.
import { env } from "cloudflare:test";
import { exports } from "cloudflare:workers";
import { beforeAll, describe, expect, it } from "vitest";
import "../src/index";
import { newId, pkceChallenge, randomToken } from "../src/lib/crypto";
import { matchRoute, register, ROUTES } from "../src/router";
import { mg, ORIGIN } from "./helpers";
import { machineKey } from "./machineKey";
import { buildWorld, platformAdminActor, signInActor, call, DEVICE_GRANT, deviceCode, enrolCall, enrolmentTokenAs, expectJson, freshSlug, headersFor, machineActor, machineCall, secretsOf, signInMachine, type Actor, type MachineActor, type World } from "./world";

export type Attempt = {
  as: Actor | MachineActor;
  method: "GET" | "POST";
  path: string;
  body?: unknown;
  /**
   * The refusal org B must get. Session routes answer 404 for anything outside your org (403 only
   * for a role missing inside your own scope); 400/401 are for credential cross-use (org B's
   * token, proof or code presented against org A).
   */
  expect: 400 | 401 | 403 | 404;
  mustNotLeak: string[];
  /** Org A's own actor: the same request must succeed (2xx) for it, proving the attempt is live. */
  control?: Actor | MachineActor;
  /** Runs just before the attempt (for example, to plant a forged current org in a session). */
  before?: () => Promise<void>;
};

/**
 * Org B's forger (a co-owner of B) with its session forced to name org A as the current org, as a
 * stale or tampered session row would. Every org route must re-check the membership and answer 404.
 */
function forged(w: World): Pick<Attempt, "as" | "before"> {
  return {
    as: w.b.forger,
    before: async () => {
      await env.DB.prepare("UPDATE sessions SET current_org = ? WHERE person_id = ?").bind(w.a.org_id, w.b.forger.person_id).run();
    },
  };
}

/** R52-R63: one org-admin Connect route on A's show, attacked from B four ways. */
function connectCases(id: string, method: "GET" | "POST", suffix: string, body: unknown): Record<string, (w: World) => Attempt[]> {
  return {
    [id]: (w) => {
      const path = `/api/org/shows/${w.a.ids.show}/connect${suffix}`;
      const leaks = secretsOf(w.a);
      return [
        // Controls spread over A's admin, co-owner and owner: each person has 60 POSTs a minute.
        { as: w.b.admin, method, path, body, expect: 404, mustNotLeak: leaks, control: w.a.admin },
        { as: w.b.member, method, path, body, expect: 403, mustNotLeak: leaks, control: w.a.forger },
        { ...forged(w), method, path, body, expect: 404, mustNotLeak: leaks, control: w.a.owner },
        {
          as: w.platform,
          before: async () => {
            await expectJson(await call(w.platform, "POST", "/api/platform/act-as", { org_id: w.b.org_id }), 200);
          },
          method,
          path,
          body,
          expect: 404,
          mustNotLeak: leaks,
        },
      ];
    },
  };
}

/** R64-R66: B's owner, admin and member are refused the platform scope. */
function serverCases(w: World, method: "GET" | "POST", path: string, body?: unknown): Attempt[] {
  const leaks = secretsOf(w.a);
  return [
    { as: w.b.owner, method, path, body, expect: 403, mustNotLeak: leaks, control: w.platform },
    { as: w.b.admin, method, path, body, expect: 403, mustNotLeak: leaks, control: w.platform },
    { as: w.b.member, method, path, body, expect: 403, mustNotLeak: leaks },
  ];
}

/**
 * Route id -> how org B attacks org A through it. "public" = no auth at all. "self-only" = the
 * route takes no org or resource input; its own tests prove it acts only on the caller.
 */
export const ISOLATION_CASES: Record<string, (w: World) => Attempt[] | "public" | "self-only"> = {
  R1: () => "public",
  R2: () => "public",
  // Console pages: HTML only; a page that needs a session redirects to sign-in, and every action
  // on it is an API route with its own case below.
  R3: () => "public",
  "R3-privacy": () => "public",
  "R3-terms": () => "public",
  "R3-welcome": () => "public",
  "R3-activate": () => "public",
  "R3-invite": () => "public",
  "R3-org": () => "public",
  "R3-platform": () => "public",
  // The Intercom page and the Servers page check the org/show and platform role themselves
  // (test/pages.test.ts connect_page_404_for_member_and_unknown_show, servers_page_404_without_platform_admin).
  "R3-connect": () => "public",
  "R3-servers": () => "public",
  // Sign-in: no session, no org. The callback's own tests prove a state binds one browser.
  R4: () => "public",
  R5: () => "public",
  // SSO authorize: no org input; a code is only ever for the signed-in person's own id, to the
  // client's one registered redirect URI (sso.test.ts authorize_acting_admin_code_is_for_own_person).
  R67: () => "public",
  // Logout ends the caller's session only (auth.test.ts "logout ... deletes the session").
  R6: () => "self-only",
  // /api/me answers for the caller only ("R7 self-only" below, and auth.test.ts).
  R7: () => "self-only",
  R8: (w) => [
    { as: w.b.admin, method: "POST", path: "/api/session/org", body: { org_id: w.a.org_id }, expect: 404, mustNotLeak: [w.a.name], control: w.a.admin },
    { as: w.b.owner, method: "POST", path: "/api/session/org", body: { org_id: w.a.org_id }, expect: 404, mustNotLeak: [w.a.name], control: w.a.member },
  ],
  // Creates a new org owned by the caller; no other org's id or data is an input.
  R9: () => "self-only",
  // By design a join code reaches another org: B's person presenting A's code gets a pending
  // request and learns only A's name, which is the purpose of a join code (onboarding.test.ts
  // "join by code"). No membership or access follows until A's admin approves.
  R10: () => "self-only",
  // An invite token is a bearer link for one person: A's used invite is 404 to B's owner and still
  // answers its own acceptor (idempotent).
  R11: (w) => [
    { as: w.b.owner, method: "POST", path: "/api/invites/accept", body: { token: w.a.ids.admin_invite_token }, expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.admin },
  ],
  // R51 reads an invite by its token only: A's used invite is 404 to B's owner (no org name or
  // inviter leaks) and still previews for the A admin who used it.
  R51: (w) => [
    { as: w.b.owner, method: "POST", path: "/api/invites/preview", body: { token: w.a.ids.admin_invite_token }, expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.admin },
  ],
  R12: (w) => [{ ...forged(w), method: "GET", path: "/api/org", expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.owner }],
  // The control renames A to its own name, so the world is unchanged (the name is in the body, so
  // it is not on the leak list here).
  R13: (w) => [{ ...forged(w), method: "POST", path: "/api/org", body: { name: w.a.name }, expect: 404, mustNotLeak: secretsOf(w.a).slice(1), control: w.a.admin }],
  R15: (w) => [{ ...forged(w), method: "GET", path: "/api/org/people", expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.admin }],
  R16: (w) => [
    { as: w.b.owner, method: "POST", path: `/api/org/people/${w.a.ids.target}`, body: { crew_role: "td" }, expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.admin },
    // No control: A's owner suspending A's owner is refused (self), by design.
    { as: w.b.owner, method: "POST", path: `/api/org/people/${w.a.owner.person_id}`, body: { status: "suspended" }, expect: 404, mustNotLeak: secretsOf(w.a) },
    { ...forged(w), method: "POST", path: `/api/org/people/${w.a.ids.target}`, body: { crew_role: "a1" }, expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.admin },
  ],
  R17: (w) => [
    { as: w.b.owner, method: "POST", path: `/api/org/people/${w.a.ids.removable}/remove`, expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.owner },
    { ...forged(w), method: "POST", path: `/api/org/people/${w.a.ids.removable2}/remove`, expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.owner },
  ],
  R18: (w) => [{ ...forged(w), method: "GET", path: "/api/org/invites", expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.admin }],
  R19: (w) => [
    { ...forged(w), method: "POST", path: "/api/org/invites", body: { org_role: "member", products: ["pro"] }, expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.admin },
  ],
  // Revoking is idempotent, so both controls succeed on the same invite.
  R20: (w) => [
    { as: w.b.owner, method: "POST", path: `/api/org/invites/${w.a.ids.invite}/revoke`, expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.admin },
    { ...forged(w), method: "POST", path: `/api/org/invites/${w.a.ids.invite}/revoke`, expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.admin },
  ],
  // R69 New link: A's invite is 404 to B (B's owner, B's forger pointed at A, support acting for
  // B), 403 to B's member inside B. No control here (R20's control may have revoked that invite):
  // "R69: B never rotates A's invite" below proves A's admin can, on a fresh invite.
  R69: (w) => {
    const path = `/api/org/invites/${w.a.ids.invite}/rotate`;
    const leaks = secretsOf(w.a);
    return [
      { as: w.b.owner, method: "POST", path, expect: 404, mustNotLeak: leaks },
      { as: w.b.member, method: "POST", path, expect: 403, mustNotLeak: leaks },
      { ...forged(w), method: "POST", path, expect: 404, mustNotLeak: leaks },
      {
        as: w.platform,
        before: async () => {
          await expectJson(await call(w.platform, "POST", "/api/platform/act-as", { org_id: w.b.org_id }), 200);
        },
        method: "POST",
        path,
        expect: 404,
        mustNotLeak: leaks,
      },
    ];
  },
  R21: (w) => [{ ...forged(w), method: "GET", path: "/api/org/join-requests", expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.admin }],
  R22: (w) => [
    {
      as: w.b.owner,
      method: "POST",
      path: `/api/org/join-requests/${w.a.ids.jr_approve}/approve`,
      body: { org_role: "member", products: ["pro"] },
      expect: 404,
      mustNotLeak: secretsOf(w.a),
      control: w.a.admin,
    },
    {
      ...forged(w),
      method: "POST",
      path: `/api/org/join-requests/${w.a.ids.jr_approve2}/approve`,
      body: { org_role: "member", products: ["pro"] },
      expect: 404,
      mustNotLeak: secretsOf(w.a),
      control: w.a.admin,
    },
  ],
  R23: (w) => [
    { as: w.b.owner, method: "POST", path: `/api/org/join-requests/${w.a.ids.join_request}/decline`, expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.admin },
    { ...forged(w), method: "POST", path: `/api/org/join-requests/${w.a.ids.jr_decline2}/decline`, expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.admin },
  ],
  R24: (w) => [{ ...forged(w), method: "GET", path: "/api/org/shows", expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.member }],
  R25: (w) => {
    const slug = freshSlug("iso");
    return [{ ...forged(w), method: "POST", path: "/api/org/shows", body: { name: "Iso show", slug }, expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.admin }];
  },
  R26: (w) => [
    { as: w.b.admin, method: "POST", path: `/api/org/shows/${w.a.ids.show}`, body: { archived: false }, expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.admin },
    { as: w.b.owner, method: "POST", path: `/api/org/shows/${w.a.ids.show}`, body: { slug: freshSlug("steal") }, expect: 404, mustNotLeak: secretsOf(w.a) },
    { ...forged(w), method: "POST", path: `/api/org/shows/${w.a.ids.show}`, body: { archived: false }, expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.admin },
  ],
  R33: (w) => [{ ...forged(w), method: "GET", path: "/api/org/audit", expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.admin }],
  // Machines: B's admin naming A's machine id, and B's forger pointed at A, get 404. R28's control
  // sets A's venue machine to venue (no change); R29 has no control (it would release A's machine:
  // any admin of A may, whatever products they hold, and support acting for A too);
  // "R28/R29 ... A's lease is unchanged" below checks the seat was not touched.
  R27: (w) => [{ ...forged(w), method: "GET", path: "/api/org/machines", expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.admin }],
  R28: (w) => [
    { as: w.b.admin, method: "POST", path: `/api/org/machines/${w.a.ids.machine}`, body: { kind: "venue" }, expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.admin },
    { ...forged(w), method: "POST", path: `/api/org/machines/${w.a.ids.machine}`, body: { kind: "venue" }, expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.admin },
  ],
  R29: (w) => [
    { as: w.b.admin, method: "POST", path: `/api/org/machines/${w.a.ids.machine}/release`, expect: 404, mustNotLeak: secretsOf(w.a) },
    { ...forged(w), method: "POST", path: `/api/org/machines/${w.a.ids.machine}/release`, expect: 404, mustNotLeak: secretsOf(w.a) },
    // Support acting for B counts as B's admin (it may release B's seats), never A's.
    {
      as: w.platform,
      before: async () => {
        await expectJson(await call(w.platform, "POST", "/api/platform/act-as", { org_id: w.b.org_id }), 200);
      },
      method: "POST",
      path: `/api/org/machines/${w.a.ids.machine}/release`,
      expect: 404,
      mustNotLeak: secretsOf(w.a),
    },
  ],
  // Enrolment tokens: B's admin naming A's token id, and B's forger pointed at A, get 404; a token
  // for A's show made by B's admin is 404 (the show is not B's), and support acting for B may not make
  // one at all (403 acting-not-allowed). Revoking is idempotent, so both
  // R32 controls succeed on the same token. R31's controls make A a new token (A's show included).
  R30: (w) => [{ ...forged(w), method: "GET", path: "/api/org/enrolment-tokens", expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.admin }],
  R31: (w) => [
    { ...forged(w), method: "POST", path: "/api/org/enrolment-tokens", body: { product: "pro", expires_in_hours: 1, max_uses: 1 }, expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.admin },
    {
      as: w.b.admin,
      method: "POST",
      path: "/api/org/enrolment-tokens",
      body: { product: "pro", show_id: w.a.ids.show, expires_in_hours: 1, max_uses: 1 },
      expect: 404,
      mustNotLeak: secretsOf(w.a),
      control: w.a.admin,
    },
    // Support acting for B may not mint a machine credential in B, let alone A (403 inside its own scope).
    {
      as: w.platform,
      before: async () => {
        await expectJson(await call(w.platform, "POST", "/api/platform/act-as", { org_id: w.b.org_id }), 200);
      },
      method: "POST",
      path: "/api/org/enrolment-tokens",
      body: { product: "pro", expires_in_hours: 1, max_uses: 1 },
      expect: 403,
      mustNotLeak: [...secretsOf(w.a), "cve_"],
    },
  ],
  R32: (w) => [
    { as: w.b.admin, method: "POST", path: `/api/org/enrolment-tokens/${w.a.ids.et}/revoke`, expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.admin },
    { ...forged(w), method: "POST", path: `/api/org/enrolment-tokens/${w.a.ids.et}/revoke`, expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.admin },
  ],
  // Activation: a pending user code belongs to no org yet (whoever types it approves it into their
  // own current org, by design). Once approved or denied it belongs to that org: B's people, and B's
  // forger pointed at A, get 404 for it, and a lookup only ever names the caller's own org. A's
  // controls succeed: lookup shows the code approved, approve is idempotent, deny is idempotent.
  R34: (w) => [
    { as: w.b.member, method: "POST", path: "/api/activate/lookup", body: { user_code: w.a.ids.user_code }, expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.member },
    { ...forged(w), method: "POST", path: "/api/activate/lookup", body: { user_code: w.a.ids.denied_code }, expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.member },
  ],
  R35: (w) => [
    { as: w.b.member, method: "POST", path: "/api/activate/approve", body: { user_code: w.a.ids.user_code }, expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.member },
    { as: w.b.owner, method: "POST", path: "/api/activate/approve", body: { user_code: w.a.ids.denied_code }, expect: 404, mustNotLeak: secretsOf(w.a) },
  ],
  R36: (w) => [
    { as: w.b.member, method: "POST", path: "/api/activate/deny", body: { user_code: w.a.ids.denied_code }, expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.member },
    { ...forged(w), method: "POST", path: "/api/activate/deny", body: { user_code: w.a.ids.user_code }, expect: 404, mustNotLeak: secretsOf(w.a) },
  ],
  // R37 takes no org or resource input: it opens a code bound to the caller's own key (device.test.ts).
  R37: () => "self-only",
  // A's approved device code collected with B's machine key: 401, and the code is not consumed (A's
  // own key then collects it, the control).
  R38: (w) => [
    {
      as: w.b.machine,
      method: "POST",
      path: "/api/device/token",
      body: { grant_type: DEVICE_GRANT, device_code: w.a.ids.device_code },
      expect: 401,
      mustNotLeak: secretsOf(w.a),
      control: machineActor("", w.a.pending_key, "", ""),
    },
  ],
  // By design an enrolment token reaches its own org from any key: the token is the credential (a
  // cloud image carries it), so B's machine key presenting A's token enrols a new machine in A, and
  // nothing of B changes. No org or resource input besides the token; "R39 ... lands in A" below
  // asserts the machine is A's and B's seats are untouched.
  R39: () => "self-only",
  // A's refresh credential presented with B's machine key: 401, not spent (A's machine then rotates it).
  R40: (w) => [
    {
      as: w.b.machine,
      method: "POST",
      path: "/api/machine/token",
      body: { grant_type: "refresh_token", refresh_token: w.a.machine.refresh },
      expect: 401,
      mustNotLeak: secretsOf(w.a),
      control: w.a.machine,
    },
  ],
  // A's access token presented with B's machine key (a copied token): 401. R41's control renews A's
  // lease; R42 has no control (it would sign A's machine out).
  R41: (w) => [
    { as: machineActor(w.b.machine.machine_id, w.b.machine.key, w.a.machine.access, ""), method: "POST", path: "/api/machine/lease", body: {}, expect: 401, mustNotLeak: secretsOf(w.a), control: w.a.machine },
  ],
  R42: (w) => [{ as: machineActor(w.b.machine.machine_id, w.b.machine.key, w.a.machine.access, ""), method: "POST", path: "/api/machine/sign-out", expect: 401, mustNotLeak: secretsOf(w.a) }],
  // A's access token presented with B's machine key (a copied token): 401.
  R43: (w) => [
    { as: machineActor(w.b.machine.machine_id, w.b.machine.key, w.a.machine.access, ""), method: "GET", path: "/api/machine/me", expect: 401, mustNotLeak: secretsOf(w.a), control: w.a.machine },
  ],
  // Platform routes take an org id from the request, so they are gated on platform_admin: an org
  // owner without platform roles gets 403 (platform scope), and the world's platform admin is the
  // control. R47's body keeps A active, so the control changes nothing.
  R44: (w) => [{ as: w.b.owner, method: "GET", path: "/api/platform/orgs", expect: 403, mustNotLeak: secretsOf(w.a), control: w.platform }],
  R45: (w) => [{ as: w.b.owner, method: "POST", path: "/api/platform/act-as", body: { org_id: w.a.org_id }, expect: 403, mustNotLeak: secretsOf(w.a), control: w.platform }],
  R46: (w) => [{ as: w.b.owner, method: "POST", path: "/api/platform/act-as/stop", expect: 403, mustNotLeak: secretsOf(w.a), control: w.platform }],
  R47: (w) => [
    { as: w.b.owner, method: "POST", path: `/api/platform/orgs/${w.a.org_id}/status`, body: { status: "active" }, expect: 403, mustNotLeak: secretsOf(w.a), control: w.platform },
    { as: w.b.admin, method: "POST", path: `/api/platform/orgs/${w.a.org_id}/status`, body: { status: "suspended" }, expect: 403, mustNotLeak: secretsOf(w.a) },
  ],
  // Grants: R48 is platform-admin (support's view), R49 and R50 are licence-granter. B's owner gets
  // 403 (platform scope) whatever org it names. R49's control grants A one more seat that starts in
  // a year and R50's control ends A's spare grant (which also starts in a year), so A's seats today
  // are unchanged.
  R48: (w) => [{ as: w.b.owner, method: "GET", path: `/api/platform/grants?org_id=${w.a.org_id}`, expect: 403, mustNotLeak: secretsOf(w.a), control: w.platform }],
  R49: (w) => [
    {
      as: w.b.owner,
      method: "POST",
      path: "/api/platform/grants",
      body: { org_id: w.a.org_id, product: "pro", quantity: 1, note: "iso", starts_at: new Date(Date.now() + 365 * 24 * 3600_000).toISOString() },
      expect: 403,
      mustNotLeak: secretsOf(w.a),
      control: w.granter,
    },
    { as: w.platform, method: "POST", path: "/api/platform/grants", body: { org_id: w.b.org_id, product: "pro", quantity: 1, note: "iso" }, expect: 403, mustNotLeak: secretsOf(w.a) },
  ],
  R50: (w) => [
    { as: w.b.owner, method: "POST", path: `/api/platform/grants/${w.a.ids.grant_spare}/end`, expect: 403, mustNotLeak: secretsOf(w.a), control: w.granter },
    { as: w.b.owner, method: "POST", path: `/api/platform/grants/${w.b.ids.grant_pro}/end`, expect: 403, mustNotLeak: secretsOf(w.a) },
  ],
  // Connect show settings (R52-R63, org-admin): B's admin naming A's show, B's forger pointed at
  // A, and support acting for B get 404 (the show is resolved in the caller's org before Connect is
  // called); B's member gets 403 admin-only inside B. A's admin is the control (the fake Connect,
  // test/fakeConnect.ts, answers it).
  ...connectCases("R52", "GET", "", undefined),
  ...connectCases("R53", "POST", "/settings", { settings: { region: "us-east-1", guest_slots: 5, starts_at: null, ends_at: null, ifb_duck_db: -12 } }),
  ...connectCases("R54", "POST", "/channels", { channels: [] }),
  ...connectCases("R55", "POST", "/roles/talent", { assigns: [], feeds: [], ifbs: [], controller: false, all_talk: false }),
  ...connectCases("R56", "POST", "/members/mb_abcdefghijklmnop", { role: null, overrides: { assigns: [], feeds: [], ifbs: [], controller: null, all_talk: null }, tally_pin: null }),
  ...connectCases("R57", "POST", "/guests", { name: "Iso guest", role: null }),
  ...connectCases("R58", "POST", "/guests/mb_abcdefghijklmnop/remove", undefined),
  ...connectCases("R59", "POST", "/feeds", { feeds: [] }),
  ...connectCases("R60", "POST", "/ifbs", { ifbs: [] }),
  ...connectCases("R61", "POST", "/links", { member: "mb_abcdefghijklmnop", expires_at: 2_000_000_000, max_uses: 1 }),
  ...connectCases("R62", "POST", "/links/gl_abcdefghijklmnop/revoke", undefined),
  ...connectCases("R63", "POST", "/start", undefined),
  // R68 Add crew: the same four attacks on A's show (each attempt, and so each of A's controls, adds
  // its own address: a second add of one address is 409 already-crew). The address lookup and a person_id are org-scoped:
  // "R68: org-scoped targets" below.
  R68: (w) =>
    connectCases("R68", "POST", "/crew", null).R68(w).map((a, i) => ({ ...a, body: { email: `iso-add-crew-${i}@example.com`, crew_role: "a1" } })),
  // Connect Servers (R64-R66, platform-admin): every org role of B (the owner included) gets 403
  // platform-admin-only; the world's platform admin is the control.
  R64: (w) => serverCases(w, "GET", "/api/platform/connect/servers"),
  R65: (w) => serverCases(w, "POST", "/api/platform/connect/servers/abcdefghijklmnop/keep_on"),
  R66: (w) => serverCases(w, "POST", "/api/platform/connect/settings", { max_nodes: 4 }),
  // Last on purpose: its control rotates A's join code, which the leak lists above name.
  R14: (w) => [{ ...forged(w), method: "POST", path: "/api/org/join-code/rotate", expect: 404, mustNotLeak: secretsOf(w.a), control: w.a.admin }],
};

/** Why an attempt does not exercise route `id` (null when its method + path match that route). */
export function routeProblem(id: string, a: Pick<Attempt, "method" | "path">): string | null {
  const m = matchRoute(a.method, new URL(a.path, ORIGIN).pathname);
  if (!m) return `${a.method} ${a.path} matches no route (case filed under ${id})`;
  if (m.def.id !== id) return `${a.method} ${a.path} matches ${m.def.id}, not ${id}`;
  return null;
}

/** What is wrong with an attempt's outcome: status, leaked secrets, and a control that did not succeed. */
export function outcomeProblems(a: Attempt, got: { status: number; text: string }, controlStatus?: number): string[] {
  const out: string[] = [];
  if (got.status !== a.expect) out.push(`status ${got.status}, expected ${a.expect}`);
  for (const secret of a.mustNotLeak) if (got.text.includes(secret)) out.push(`leaks ${secret}`);
  if (a.control && !(controlStatus !== undefined && controlStatus >= 200 && controlStatus < 300)) {
    out.push(`control got ${controlStatus}, expected 2xx`);
  }
  return out;
}

async function send(as: Actor | MachineActor, a: Attempt): Promise<{ status: number; text: string }> {
  const headers = await headersFor(as, a.method, a.path);
  if (a.body !== undefined) headers["content-type"] = "application/json";
  const res = await mg(a.path, { method: a.method, headers, body: a.body === undefined ? undefined : JSON.stringify(a.body) });
  return { status: res.status, text: await res.text() };
}

/** Runs one attempt filed under route `id`; returns every problem found (empty = isolated). */
async function runAttempt(id: string, a: Attempt): Promise<string[]> {
  const wrong = routeProblem(id, a);
  if (wrong) return [wrong];
  if (a.before) await a.before();
  const got = await send(a.as, a);
  // The control runs after the attempt, so the attempt sees org A's state untouched.
  const control = a.control ? (await send(a.control, a)).status : undefined;
  return outcomeProblems(a, got, control);
}

describe("isolation", () => {
  let w: World;
  beforeAll(async () => {
    w = await buildWorld();
  });

  it("the world holds two distinct orgs with signed-in owner/admin/member/forger", async () => {
    expect(w.a.org_id).not.toBe(w.b.org_id);
    for (const f of [w.a, w.b]) {
      const role = (person_id: string) =>
        env.DB.prepare("SELECT org_role FROM memberships WHERE org_id = ? AND person_id = ? AND status = 'active'").bind(f.org_id, person_id).first("org_role");
      expect(await role(f.owner.person_id)).toBe("owner");
      expect(await role(f.admin.person_id)).toBe("admin");
      expect(await role(f.member.person_id)).toBe("member");
      expect(await role(f.forger.person_id)).toBe("owner");
      for (const key of ["target", "removable", "removable2"]) expect(await role(f.ids[key])).toBe("member");
      expect(f.ids.join_code).toMatch(/^[BCDFGHJKLMNPQRSTVWXZ2-9]{5}-[BCDFGHJKLMNPQRSTVWXZ2-9]{5}$/);
      const pending = await env.DB.prepare("SELECT COUNT(*) AS n FROM join_requests WHERE org_id = ? AND status = 'pending'").bind(f.org_id).first<number>("n");
      expect(pending).toBe(4);
      const open = await env.DB.prepare("SELECT COUNT(*) AS n FROM invites WHERE org_id = ? AND used_at IS NULL AND revoked_at IS NULL").bind(f.org_id).first<number>("n");
      expect(open).toBe(1);
      expect(await env.DB.prepare("SELECT org_id FROM shows WHERE id = ? AND slug = ?").bind(f.ids.show, f.ids.show_slug).first("org_id")).toBe(f.org_id);
      for (const actor of [f.owner, f.admin, f.member, f.forger]) {
        expect(actor.cookie).toMatch(/^__Host-cvm_session=[A-Za-z0-9_-]{43}$/);
        const n = await env.DB.prepare("SELECT COUNT(*) AS n FROM sessions WHERE person_id = ? AND current_org = ?")
          .bind(actor.person_id, f.org_id)
          .first<number>("n");
        expect(n).toBe(1);
      }
    }
  });

  it("the world's platform admin holds platform_admin only and no membership", async () => {
    const { results } = await env.DB.prepare("SELECT role FROM platform_roles WHERE person_id = ?").bind(w.platform.person_id).all<{ role: string }>();
    expect(results.map((r) => r.role)).toEqual(["platform_admin"]);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM memberships WHERE person_id = ?").bind(w.platform.person_id).first("n")).toBe(0);
  });

  it("R24, R33: B's member and admin see B's shows and audit, never A's", async () => {
    for (const actor of [w.b.member, w.b.admin, w.b.owner]) {
      const res = await call(actor, "GET", "/api/org/shows");
      expect(res.status).toBe(200);
      const text = await res.text();
      expect((JSON.parse(text) as { shows: { id: string }[] }).shows.map((s) => s.id)).toContain(w.b.ids.show);
      for (const secret of [w.a.org_id, ...secretsOf(w.a)]) expect(text, `R24 leaks ${secret}`).not.toContain(secret);
    }
    const res = await call(w.b.admin, "GET", "/api/org/audit?limit=200");
    expect(res.status).toBe(200);
    const text = await res.text();
    const body = JSON.parse(text) as { entries: { id: number }[] };
    const ids = new Set(((await env.DB.prepare("SELECT id FROM audit WHERE org_id = ?").bind(w.b.org_id).all<{ id: number }>()).results).map((r) => r.id));
    expect(body.entries.length).toBeGreaterThan(0);
    for (const e of body.entries) expect(ids.has(e.id)).toBe(true);
    for (const secret of [w.a.org_id, w.a.owner.person_id, w.a.admin.person_id, ...secretsOf(w.a)]) expect(text, `R33 leaks ${secret}`).not.toContain(secret);
  });

  it("the world's licence granter holds licence_granter only and no membership", async () => {
    const { results } = await env.DB.prepare("SELECT role FROM platform_roles WHERE person_id = ?").bind(w.granter.person_id).all<{ role: string }>();
    expect(results.map((r) => r.role)).toEqual(["licence_granter"]);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM memberships WHERE person_id = ?").bind(w.granter.person_id).first("n")).toBe(0);
  });

  it("R12 seats: each org sees its own grants, never the other's", async () => {
    type Pool = { purchased: number; granted: number; in_use: number; available: number };
    const seats = async (actor: Actor) => ((await (await call(actor, "GET", "/api/org")).json()) as { seats: unknown }).seats;
    // In use: A's machine and A's approved code (capped at the code's expiry) hold both A seats; B's
    // machine holds B's one seat, so B's approved code got a trial (no seat).
    const pool = (n: number, used: number): Pool => ({ purchased: 0, granted: n, in_use: used, available: n - used });
    for (const actor of [w.a.owner, w.a.member]) expect(await seats(actor)).toEqual({ pro: pool(2, 2), edge: pool(1, 0), volt: { on: false } });
    for (const actor of [w.b.owner, w.b.admin, w.b.member]) expect(await seats(actor)).toEqual({ pro: pool(1, 1), edge: pool(0, 0), volt: { on: false } });
  });

  it("R7 self-only: A's cookie never shows B's orgs", async () => {
    for (const [mine, theirs] of [
      [w.a, w.b],
      [w.b, w.a],
    ]) {
      for (const actor of [mine.owner, mine.admin, mine.member]) {
        const res = await mg("/api/me", { headers: await headersFor(actor, "GET", "/api/me") });
        expect(res.status).toBe(200);
        const text = await res.text();
        const body = JSON.parse(text) as { person: { id: string }; orgs: { id: string }[]; current_org: string };
        expect(body.person.id).toBe(actor.person_id);
        expect(body.orgs.map((o) => o.id)).toEqual([mine.org_id]);
        expect(body.current_org).toBe(mine.org_id);
        for (const secret of [theirs.org_id, theirs.name, theirs.owner.person_id, theirs.admin.person_id, theirs.member.person_id, theirs.owner.csrf]) {
          expect(text).not.toContain(secret);
        }
      }
    }
  });

  it("R8: a refused switch leaves the attacker's current org as it was", async () => {
    for (const a of ISOLATION_CASES.R8(w) as Attempt[]) {
      expect(await runAttempt("R8", { ...a, control: undefined })).toEqual([]);
      const res = await mg("/api/me", { headers: await headersFor(a.as, "GET", "/api/me") });
      expect(((await res.json()) as { current_org: string }).current_org).toBe(w.b.org_id);
    }
  });

  it("R12, R15, R18, R21 for B's owner answer B's data and nothing of A's", async () => {
    for (const path of ["/api/org", "/api/org/people", "/api/org/invites", "/api/org/join-requests"]) {
      const res = await call(w.b.owner, "GET", path);
      expect(res.status, path).toBe(200);
      const text = await res.text();
      for (const secret of [w.a.org_id, ...secretsOf(w.a), w.a.owner.person_id, w.a.ids.requester]) expect(text, `${path} leaks ${secret}`).not.toContain(secret);
    }
    const people = (await (await call(w.b.owner, "GET", "/api/org/people")).json()) as { people: { person_id: string }[] };
    expect(people.people.map((p) => p.person_id)).toContain(w.b.member.person_id);
    const requests = (await (await call(w.b.owner, "GET", "/api/org/join-requests")).json()) as { requests: { id: string }[] };
    expect(requests.requests.map((r) => r.id)).toContain(w.b.ids.join_request);
  });

  it("a forged current org is cleared by the next org request's 404", async () => {
    const [a] = ISOLATION_CASES.R12(w) as Attempt[];
    expect(await runAttempt("R12", { ...a, control: undefined })).toEqual([]);
    expect(await env.DB.prepare("SELECT current_org FROM sessions WHERE person_id = ?").bind(w.b.forger.person_id).first("current_org")).toBeNull();
    await env.DB.prepare("UPDATE sessions SET current_org = ? WHERE person_id = ?").bind(w.b.org_id, w.b.forger.person_id).run();
  });

  it("R34: a lookup names the caller's own org, never another's", async () => {
    // A pending code (no org yet) looked up by B: the answer names B, never A.
    const code = await deviceCode(await machineKey());
    const text = await (await call(w.b.member, "POST", "/api/activate/lookup", { user_code: code.user_code })).text();
    expect(JSON.parse(text)).toMatchObject({ org: { id: w.b.org_id, name: w.b.name }, can_approve: true });
    for (const secret of [w.a.org_id, ...secretsOf(w.a)]) expect(text, `R34 leaks ${secret}`).not.toContain(secret);
  });

  it("R40, R43: B's machine credentials answer B's machine, never A's", async () => {
    const me = await machineCall(w.b.machine.key, "GET", "/api/machine/me", { access: w.b.machine.access });
    const meText = await me.text();
    expect(me.status).toBe(200);
    expect(JSON.parse(meText)).toMatchObject({ machine: { id: w.b.machine.machine_id }, org: { id: w.b.org_id } });
    const res = await machineCall(w.b.machine.key, "POST", "/api/machine/token", { body: { grant_type: "refresh_token", refresh_token: w.b.machine.refresh } });
    const tokens = await expectJson<{ access_token: string; refresh_token: string }>(res, 200);
    w.b.machine.refresh = tokens.refresh_token;
    w.b.machine.access = tokens.access_token;
    const claims = JSON.parse(atob(tokens.access_token.split(".")[1].replace(/-/g, "+").replace(/_/g, "/"))) as { org: string; sub: string; shows: unknown };
    expect(claims).toMatchObject({ org: w.b.org_id, sub: w.b.machine.machine_id, shows: [w.b.ids.show] });
    for (const secret of [w.a.org_id, ...secretsOf(w.a)]) {
      expect(meText, `R43 leaks ${secret}`).not.toContain(secret);
      expect(JSON.stringify(claims), `R40 leaks ${secret}`).not.toContain(secret);
    }
  });

  it("R27 lists only B's machines", async () => {
    const res = await call(w.b.admin, "GET", "/api/org/machines");
    const text = await res.text();
    expect(res.status).toBe(200);
    expect((JSON.parse(text) as { machines: { id: string }[] }).machines.map((m) => m.id)).toContain(w.b.ids.machine);
    for (const secret of [w.a.org_id, ...secretsOf(w.a)]) expect(text, `R27 leaks ${secret}`).not.toContain(secret);
  });

  /** Every lease row of org A, in a stable order. */
  async function leasesOfA(): Promise<unknown[]> {
    return (await env.DB.prepare("SELECT * FROM leases WHERE org_id = ? ORDER BY machine_id").bind(w.a.org_id).all()).results;
  }

  it("R28/R29: B's admin gets 404 for A's machine and A's lease is unchanged", async () => {
    const before = await leasesOfA();
    expect(before.length).toBe(2);
    for (const id of ["R28", "R29"]) for (const a of ISOLATION_CASES[id](w) as Attempt[]) expect(await runAttempt(id, { ...a, control: undefined }), `${id} ${a.path}`).toEqual([]);
    expect(await leasesOfA()).toEqual(before);
    expect(await env.DB.prepare("SELECT status, kind FROM machines WHERE id = ?").bind(w.a.ids.machine).first()).toEqual({ status: "active", kind: "venue" });
    // B's forger is pointed back at B for the cases that follow.
    await env.DB.prepare("UPDATE sessions SET current_org = ? WHERE person_id = ?").bind(w.b.org_id, w.b.forger.person_id).run();
  });

  it("R41/R42 with B's machines never touch A's leases", async () => {
    const before = await leasesOfA();
    const renewed = await expectJson<{ lease: string; tier: string }>(await machineCall(w.b.machine.key, "POST", "/api/machine/lease", { access: w.b.machine.access, body: {} }), 200);
    expect(renewed.tier).toBe("licensed");
    const claims = JSON.parse(atob(renewed.lease.split(".")[1].replace(/-/g, "+").replace(/_/g, "/"))) as { org: string; machine: string };
    expect(claims).toMatchObject({ org: w.b.org_id, machine: w.b.machine.machine_id });
    // A second B machine (a trial: B's one seat is held) signs out.
    const extra = await signInMachine(w.b.owner, { name: "Extra" });
    expect((await machineCall(extra.key, "POST", "/api/machine/sign-out", { access: extra.access })).status).toBe(204);
    expect(await leasesOfA()).toEqual(before);
    for (const secret of [w.a.org_id, ...secretsOf(w.a)]) expect(JSON.stringify(renewed), `R41 leaks ${secret}`).not.toContain(secret);
  });

  it("R39 self-only: A's enrolment token from B's machine key lands the machine in A; B's seats are untouched", async () => {
    const seatsOf = async (actor: Actor) => ((await (await call(actor, "GET", "/api/org")).json()) as { seats: unknown }).seats;
    const bSeats = await seatsOf(w.b.admin);
    const bMachines = await env.DB.prepare("SELECT COUNT(*) AS n FROM machines WHERE org_id = ?").bind(w.b.org_id).first("n");
    const t = await enrolmentTokenAs(w.a.admin, { max_uses: 1 });
    const res = await enrolCall(w.b.machine.key, t.token);
    const text = await res.text();
    expect(res.status).toBe(200);
    const grant = JSON.parse(text) as { machine_id: string; org: { id: string } };
    expect(grant.org.id).toBe(w.a.org_id);
    expect(await env.DB.prepare("SELECT org_id FROM machines WHERE id = ?").bind(grant.machine_id).first("org_id")).toBe(w.a.org_id);
    expect(await seatsOf(w.b.admin)).toEqual(bSeats);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM machines WHERE org_id = ?").bind(w.b.org_id).first("n")).toBe(bMachines);
    for (const secret of [w.b.org_id, w.b.name, w.b.ids.show]) expect(text, `R39 leaks ${secret}`).not.toContain(secret);
    // A's admin sees it; B's admin does not. A's seats: the new machine is a trial (A's two pro seats are held).
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM leases WHERE machine_id = ?").bind(grant.machine_id).first("n")).toBe(0);
    const bList = await (await call(w.b.admin, "GET", "/api/org/machines")).text();
    expect(bList).not.toContain(grant.machine_id);
  });

  it("R30 lists only B's tokens, never A's", async () => {
    const res = await call(w.b.admin, "GET", "/api/org/enrolment-tokens");
    const text = await res.text();
    expect(res.status).toBe(200);
    expect((JSON.parse(text) as { tokens: { id: string }[] }).tokens.map((t) => t.id)).toContain(w.b.ids.et);
    for (const secret of [w.a.org_id, ...secretsOf(w.a)]) expect(text, `R30 leaks ${secret}`).not.toContain(secret);
  });

  /** A code from R67 for `actor`'s session, redeemed over PlatformSso; the org ids its tokens name. */
  async function ssoOrgs(actor: Actor): Promise<{ orgs: string[]; claimOrgs: string[]; text: string }> {
    const verifier = randomToken(48);
    const q = new URLSearchParams({
      client_id: "connect",
      redirect_uri: "https://connect.corevideo.io/auth/callback",
      state: randomToken(32),
      code_challenge: await pkceChallenge(verifier),
      code_challenge_method: "S256",
    });
    const res = await mg(`/sso/authorize?${q}`, { headers: { cookie: actor.cookie, "cf-connecting-ip": `198.51.100.${1 + Math.floor(Math.random() * 250)}` } });
    expect(res.status).toBe(303);
    const code = new URL(res.headers.get("location") as string).searchParams.get("code") as string;
    const r = await exports.PlatformSso.ssoRedeem({ client: "connect", code, verifier, redirect_uri: "https://connect.corevideo.io/auth/callback" });
    if (!r.ok) throw new Error(r.error);
    const access = await exports.PlatformSso.ssoAccess({ client: "connect", grant: r.value.grant });
    if (!access.ok) throw new Error(access.error);
    const claimOrgs = [...r.value.orgs, ...access.value.orgs].map((o) => JSON.parse(atob(o.token.split(".")[1].replace(/-/g, "+").replace(/_/g, "/"))).org as string);
    return { orgs: [...r.value.orgs, ...access.value.orgs].map((o) => o.org_id), claimOrgs, text: JSON.stringify([r.value, access.value]) };
  }

  it("SSO: a grant of a person in org A never yields a token naming org B", async () => {
    const p = await signInActor("sso-iso-a");
    const now = Date.now();
    await env.DB.batch([
      env.DB.prepare("INSERT INTO memberships (org_id, person_id, org_role, products, status, created_at, last_used_at) VALUES (?, ?, 'member', '[\"connect\"]', 'active', ?, ?)").bind(w.a.org_id, p.person_id, now, now),
      // A suspended membership of B, with connect: never a token for B.
      env.DB.prepare("INSERT INTO memberships (org_id, person_id, org_role, products, status, created_at, last_used_at) VALUES (?, ?, 'member', '[\"connect\"]', 'suspended', ?, ?)").bind(w.b.org_id, p.person_id, now, now + 1),
    ]);
    // Even a session forged to name B as the current org changes nothing.
    await env.DB.prepare("UPDATE sessions SET current_org = ? WHERE person_id = ?").bind(w.b.org_id, p.person_id).run();
    const got = await ssoOrgs(p);
    expect(got.orgs).toEqual([w.a.org_id, w.a.org_id]);
    expect(got.claimOrgs).toEqual([w.a.org_id, w.a.org_id]);
    for (const leak of [w.b.org_id, w.b.name]) expect(got.text).not.toContain(leak);
  });

  it("SSO: an acting platform admin's grant yields only their own memberships", async () => {
    const admin = await platformAdminActor("sso-iso-acting");
    const own = newId("o");
    const now = Date.now();
    await env.DB.batch([
      env.DB.prepare("INSERT INTO orgs (id, name, status, founding, created_at) VALUES (?, 'Admin own org', 'active', 0, ?)").bind(own, now),
      env.DB.prepare("INSERT INTO memberships (org_id, person_id, org_role, products, status, created_at) VALUES (?, ?, 'member', '[\"connect\"]', 'active', ?)").bind(own, admin.person_id, now),
    ]);
    await expectJson(await call(admin, "POST", "/api/platform/act-as", { org_id: w.a.org_id }), 200);
    const got = await ssoOrgs(admin);
    expect(got.orgs).toEqual([own, own]);
    expect(got.claimOrgs).toEqual([own, own]);
    for (const leak of [w.a.org_id, w.a.name, w.b.org_id, w.b.name]) expect(got.text).not.toContain(leak);
  });

  it("R68: org-scoped targets; nothing in A is written by any B call", async () => {
    const aState = async () => {
      const m = await env.DB.prepare("SELECT * FROM memberships WHERE org_id = ? ORDER BY person_id").bind(w.a.org_id).all();
      const i = await env.DB.prepare("SELECT * FROM invites WHERE org_id = ? ORDER BY id").bind(w.a.org_id).all();
      const a = await env.DB.prepare("SELECT * FROM audit WHERE org_id = ? ORDER BY id").bind(w.a.org_id).all();
      return JSON.stringify([m.results, i.results, a.results]);
    };
    const before = await aState();
    const bShow = `/api/org/shows/${w.b.ids.show}/connect/crew`;
    const aShow = `/api/org/shows/${w.a.ids.show}/connect/crew`;
    // A's person picked on B's show: 404, the same as a person id that does not exist.
    for (const person_id of [w.a.member.person_id, "p_AAAAAAAAAAAAAAAA"]) {
      expect(await expectJson(await call(w.b.admin, "POST", bShow, { person_id }), 404)).toEqual({ error: "not-found" });
    }
    // A member's verified address typed on B's show: an ordinary invite in B, shaped exactly like
    // the answer for an address nobody has.
    const verified = await env.DB.prepare("SELECT email_verified FROM people WHERE id = ?").bind(w.a.member.person_id).first<number>("email_verified");
    expect(verified).toBe(1);
    const unknown = `nobody-${randomToken(6).toLowerCase().replace(/[^a-z0-9]/g, "x")}@example.com`;
    const shape = (v: unknown): unknown =>
      Array.isArray(v) ? v.map(shape) : v && typeof v === "object" ? Object.fromEntries(Object.entries(v as Record<string, unknown>).map(([k, x]) => [k, shape(x)])) : typeof v;
    const known = await call(w.b.admin, "POST", bShow, { email: w.a.ids.member_email, crew_role: "td" });
    const knownText = await known.text();
    const fresh = await call(w.b.owner, "POST", bShow, { email: unknown, crew_role: "td" });
    const freshText = await fresh.text();
    expect([known.status, fresh.status]).toEqual([201, 201]);
    const k = JSON.parse(knownText) as { added: string; invite: { email: string; org_role: string; products: string[]; shows: string[] }; url: string | null; connect: unknown };
    const f = JSON.parse(freshText) as typeof k;
    expect(k.added).toBe("invite");
    expect(shape({ ...k, connect: null })).toEqual(shape({ ...f, connect: null }));
    expect({ ...k.invite, id: null, email: null, expires_at: null }).toEqual({ ...f.invite, id: null, email: null, expires_at: null });
    for (const leak of [w.a.org_id, w.a.name, w.a.member.person_id, ...secretsOf(w.a).filter((x) => x !== w.a.ids.member_email)]) expect(knownText, `R68 leaks ${leak}`).not.toContain(leak);
    // A's member whose address is only a claim (unverified) is no different from B's side: the
    // ordinary invite in B, same shape (never A's pick-member answer).
    const unverified = await env.DB.prepare("SELECT email_verified FROM people WHERE id = ?").bind(w.a.ids.target).first<number>("email_verified");
    expect(unverified).toBe(0);
    const claimed = await call(w.b.admin, "POST", bShow, { email: w.a.ids.target_email, crew_role: "td" });
    const claimedText = await claimed.text();
    expect(claimed.status).toBe(201);
    expect(shape({ ...(JSON.parse(claimedText) as typeof f), connect: null })).toEqual(shape({ ...f, connect: null }));
    for (const leak of [w.a.org_id, w.a.ids.target, "pick-member"]) expect(claimedText, `R68 leaks ${leak}`).not.toContain(leak);
    const inB = await env.DB.prepare("SELECT org_id, products, shows FROM invites WHERE email = ? AND org_id = ?").bind(w.a.ids.member_email, w.b.org_id).first();
    expect(inB).toEqual({ org_id: w.b.org_id, products: '["connect"]', shows: JSON.stringify([w.b.ids.show]) });
    // The same audit rows as for the unknown address.
    const bRows = (await env.DB.prepare("SELECT action, detail FROM audit WHERE org_id = ? AND action IN ('invite.create', 'connect.crew.add') ORDER BY id DESC LIMIT 4").bind(w.b.org_id).all()).results;
    expect(bRows.map((r) => r.action)).toEqual(["connect.crew.add", "invite.create", "connect.crew.add", "invite.create"]);
    // Support acting for B on A's show: 404.
    await expectJson(await call(w.platform, "POST", "/api/platform/act-as", { org_id: w.b.org_id }), 200);
    try {
      expect(await expectJson(await call(w.platform, "POST", aShow, { email: unknown }), 404)).toEqual({ error: "not-found" });
    } finally {
      await call(w.platform, "POST", "/api/platform/act-as/stop");
    }
    expect(await aState()).toBe(before);
    // Support acting for A is audited as platform in A.
    await expectJson(await call(w.platform, "POST", "/api/platform/act-as", { org_id: w.a.org_id }), 200);
    try {
      const got = await expectJson<{ invite: { id: string } }>(await call(w.platform, "POST", aShow, { email: unknown }), 201);
      const rows = (await env.DB.prepare("SELECT action, actor_kind FROM audit WHERE org_id = ? AND (target = ? OR (action = 'connect.crew.add' AND detail = ?)) ORDER BY id").bind(w.a.org_id, got.invite.id, `invite:${got.invite.id}`).all()).results;
      expect(rows).toEqual([
        { action: "invite.create", actor_kind: "platform" },
        { action: "connect.crew.add", actor_kind: "platform" },
      ]);
    } finally {
      await call(w.platform, "POST", "/api/platform/act-as/stop");
    }
  });

  it("R69: B never rotates A's invite", async () => {
    const inv = await expectJson<{ invite: { id: string }; url: string }>(await call(w.a.admin, "POST", "/api/org/invites", { org_role: "member", products: ["pro"] }), 201);
    const token = inv.url.split("#")[1];
    const before = await env.DB.prepare("SELECT token_hash, expires_at FROM invites WHERE id = ?").bind(inv.invite.id).first();
    for (const as of [w.b.admin, w.b.owner]) {
      const res = await call(as, "POST", `/api/org/invites/${inv.invite.id}/rotate`);
      expect(res.status).toBe(404);
      expect(await res.text()).not.toContain(w.a.name);
    }
    expect(await env.DB.prepare("SELECT token_hash, expires_at FROM invites WHERE id = ?").bind(inv.invite.id).first()).toEqual(before);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM audit WHERE action = 'invite.rotate' AND target = ?").bind(inv.invite.id).first("n")).toBe(0);
    // A's own admin can (the attempt above is live), and the old token is then gone.
    expect((await call(w.a.admin, "POST", `/api/org/invites/${inv.invite.id}/rotate`)).status).toBe(200);
    expect((await call(w.b.owner, "POST", "/api/invites/preview", { token })).status).toBe(404);
  });

  it("every non-public route has an isolation case", () => {
    for (const r of ROUTES) expect(ISOLATION_CASES[r.id], r.id).toBeDefined();
  });

  it("r67_is_public_in_isolation_suite", () => {
    expect(ISOLATION_CASES.R67(w)).toBe("public");
    expect(ROUTES.find((r) => r.id === "R67")).toMatchObject({ method: "GET", pattern: "/sso/authorize", auth: "public" });
  });

  it("every isolation case names a registered route", () => {
    const ids = new Set(ROUTES.map((r) => r.id));
    for (const id of Object.keys(ISOLATION_CASES)) expect(ids.has(id), id).toBe(true);
  });

  it("a route is marked public exactly when its auth is public", () => {
    for (const r of ROUTES) expect(ISOLATION_CASES[r.id](w) === "public", r.id).toBe(r.auth === "public");
  });

  it("harness self-test: a wrong path, a leaking body and a failed control are all caught", async () => {
    // Throwaway public route answering the fallback's 404 but with org A's id in the body.
    register([
      { id: "RT-leak", method: "GET", pattern: "/test-only/leak/:id", auth: "public", handler: (ctx) => Response.json({ error: "not-found", id: ctx.params.id }, { status: 404 }) },
    ]);
    try {
      const base = { as: w.b.member, method: "GET" as const, expect: 404 as const, mustNotLeak: [w.a.org_id] };
      // (a) A typo'd path answers 404 not-found from the fallback; the harness refuses it anyway.
      expect(await runAttempt("RT-leak", { ...base, path: "/test-only/leakk/x" })).toEqual(["GET /test-only/leakk/x matches no route (case filed under RT-leak)"]);
      expect(await runAttempt("RT-leak", { ...base, method: "POST", path: "/test-only/leak/x" })).toEqual(["POST /test-only/leak/x matches no route (case filed under RT-leak)"]);
      expect(await runAttempt("R1", { ...base, path: "/test-only/leak/x" })).toEqual(["GET /test-only/leak/x matches RT-leak, not R1"]);
      // (b) The right route with the right status but org A's id in the body fails the leak check.
      expect(await runAttempt("RT-leak", { ...base, path: `/test-only/leak/${w.a.org_id}` })).toEqual([`leaks ${w.a.org_id}`]);
      // A clean body passes; a control that does not get 2xx fails.
      expect(await runAttempt("RT-leak", { ...base, path: "/test-only/leak/x" })).toEqual([]);
      expect(await runAttempt("RT-leak", { ...base, path: "/test-only/leak/x", control: w.a.member })).toEqual(["control got 404, expected 2xx"]);
      expect(await runAttempt("R2", { ...base, path: "/healthz", control: w.a.member })).toEqual(["status 200, expected 404"]);
    } finally {
      ROUTES.splice(ROUTES.findIndex((r) => r.id === "RT-leak"), 1);
    }
  });

  it("harness checker: status, leaks and control are reported together", () => {
    const a: Attempt = { as: w.b.member, method: "GET", path: "/x", expect: 404, mustNotLeak: ["secret-1"], control: w.a.member };
    expect(outcomeProblems(a, { status: 200, text: "has secret-1" }, 404)).toEqual(["status 200, expected 404", "leaks secret-1", "control got 404, expected 2xx"]);
    expect(outcomeProblems(a, { status: 404, text: "{}" }, 204)).toEqual([]);
    expect(outcomeProblems({ ...a, expect: 401 }, { status: 401, text: "{}" }, 200)).toEqual([]);
  });

  it("isolation: org B cannot reach org A", async () => {
    for (const [id, make] of Object.entries(ISOLATION_CASES)) {
      const attempts = make(w);
      if (attempts === "public" || attempts === "self-only") continue;
      for (const a of attempts) {
        expect(await runAttempt(id, a), `${id} ${a.method} ${a.path}`).toEqual([]);
      }
    }
  }, 30_000); // several hundred requests (every route, four attackers each for R52-R63)
});
