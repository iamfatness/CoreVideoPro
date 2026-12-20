# CoreVideo platform (manage.corevideo.io)

The CoreVideo account service: people sign in (Google or Microsoft), belong to **organisations**,
and organisations hold **licences** (seats) for CoreVideo Pro, Edge and Volt. Machines running the
apps sign in to an organisation and receive short-lived access tokens and offline **leases**. Other
CoreVideo services (questions, tally, remote) verify those tokens against this service's JWKS.

A Cloudflare Worker with one D1 database (`DB`) and the console pages in `public/`.

The API contract that the apps and the other services build against is
[`docs/reference/platform-api.md`](../../docs/reference/platform-api.md). The design is
[`docs/superpowers/specs/2026-12-19-corevideo-platform-design.md`](../../docs/superpowers/specs/2026-12-19-corevideo-platform-design.md).

**Status: not deployed.** `manage.corevideo.io` does not answer yet, the D1 database does not exist
(`database_id` in `wrangler.jsonc` is a placeholder) and no build points at the service. Deploying,
creating the database and setting secrets need the owner's yes.

## What is here so far

- `GET /healthz` (R2) answers `{"ok":true}`.
- Token formats (contract C1-C4): ES256 signing keys from the `SIGNING_KEYS` secret, the JWKS at
  `GET /.well-known/jwks.json` (R1), machine and person access tokens, leases, and DPoP proof
  checks with a replay table (`dpop_jtis`, `migrations/0002_dpop.sql`). Nothing issues tokens over
  HTTP yet. `src/verify/` is the reference verifier that the apps and services copy: it imports
  nothing outside itself.
- The D1 schema for organisations, people, sign-in identities, memberships, platform roles,
  sessions, pending logins and the audit log (`migrations/0001_core.sql`).
- Sign-in with Google or Microsoft (R4 `GET /auth/:provider/login`, R5 `.../callback`): OIDC code
  flow with PKCE, state and nonce (`src/auth/`). A person is matched by provider + subject only
  (Google `sub`, Microsoft `tid:oid`), never by email. Sessions (`__Host-cvm_session`, 12 h idle,
  7 days absolute, CSRF token per session), R6 `POST /auth/logout`, R7 `GET /api/me`, R8
  `POST /api/session/org`. Details: `docs/reference/platform-api.md` "Sign-in and sessions".
- The founding organisation: the first verified Google sign-in by `BOOTSTRAP_OWNER_EMAIL` creates
  org "CoreVideo" with that person as owner, `platform_admin` and `licence_granter`, once.
- Organisations and onboarding (R9-R23, `src/orgs/`, `migrations/0004_onboarding.sql`): create an
  organisation (the creator is its owner; no seats), join one with its join code (a pending request
  an admin approves with the role they pick) or with an invite link (joins at once, single use,
  14 days), and the org console's people, invites and join-request routes. An open email invite is
  accepted at sign-in only for a verified Google email, never a Microsoft one. The org guards
  (`org-member` / `org-admin` / `org-owner`) re-check the membership and the org's status on every
  request and answer 404 (clearing the current org) when either is gone. Details:
  `docs/reference/platform-api.md` "Organisations and onboarding".
- Shows, the org audit view and platform admin (R24-R26, R33, R44-R47, `src/shows/`,
  `src/orgs/auditRoute.ts`, `src/platform/`, `migrations/0005_shows.sql`): shows with platform-wide
  unique slugs (archived, never deleted), members seeing only their allow-listed shows, membership
  allow-lists checked against the org's own shows, the org's audit log paged newest first, and the
  platform admin's org list, act-as (role `admin`, never `owner`; every acting write audited as
  `platform`; the role is re-checked on every request) and organisation suspend/activate. Details:
  `docs/reference/platform-api.md` "Shows, audit view, platform admin".
- Grants and seat pools (R48-R50, R12 and R44 `seats`, `src/platform/grants.ts`,
  `src/platform/seats.ts`, `migrations/0007_grants.sql`): only a `licence_granter` creates or ends a
  grant (`platform_admin` alone gets 403); grants stack, may start later or end, are never deleted,
  and ending one never touches machines. A grant to an email with no organisation sends a
  new-organisation invite link (link only, never email match); accepting it creates the org with the
  seats on it, once. Seats are `purchased` (0 until Stripe) + `granted` - `in_use` (0 until leases,
  Task 8). Details: `docs/reference/platform-api.md` "Grants and seat pools".
- The route registry: every route is declared with its Contract id and auth kind, and a route
  whose auth kind has no guard yet is refused at startup, never served open.
- The cross-organisation isolation harness (`test/isolation.test.ts`, below).

## Run locally

```sh
cd services/platform
npm ci
cp .dev.vars.example .dev.vars   # then fill in the values
npx wrangler d1 migrations apply corevideo-platform --local
npm run dev                      # http://localhost:8788
```

Port 8788, so it never clashes with the remote gateway on 8787. Open `http://localhost:8788`
exactly: `PUBLIC_ORIGIN` in `.dev.vars` names that origin.

Sign-in needs OAuth clients. `wrangler.jsonc` holds placeholder client ids, and a provider whose id
starts with `REPLACE` answers 503. The production clients carry only
`https://manage.corevideo.io/auth/google/callback` and `.../auth/microsoft/callback`; never add a
localhost redirect to them. For local use create separate dev clients, register only
`http://localhost:8788/auth/google/callback` and `http://localhost:8788/auth/microsoft/callback` on
those, and put their ids in `.dev.vars` with `ALLOW_DEV_ORIGINS=1` (the var is `"0"` in
`wrangler.jsonc`, so production never follows the localhost origin). The Microsoft apps are
multi-tenant with personal accounts, because sign-in uses the `common` endpoint. `BOOTSTRAP_OWNER_EMAIL` (optional secret) names the founding
owner's Google address.

## Tests

```sh
npm test            # vitest in the Workers runtime (@cloudflare/vitest-plugin), D1 migrated per file
npm run typecheck   # src and test
npm run types       # regenerate worker-configuration.d.ts after changing wrangler.jsonc
```

CI (`platform` job in `.github/workflows/ci.yml`) also checks that the generated types are current
and bundles the Worker with `wrangler deploy --dry-run` (no deploy).

**Isolation.** `test/world.ts` builds two organisations (A and B) through the onboarding routes,
each with a signed-in owner, admin, member and co-owner ("forger"), a join code, an open invite,
pending join requests and a show, plus a platform admin who belongs to neither (the control for the
platform routes, which answer 403 to an org owner without platform roles). Attempts come from B's owner against A's ids, and from B's forger with its
session forced to name A as the current org; a `control` actor from A repeats each attempt and must
succeed, proving the refusal comes from isolation and not from a wrong path. `test/isolation.test.ts` holds `ISOLATION_CASES`: for every registered route id,
how org B tries to reach org A's data through it, the status it must get (404 outside your org, 403
only for a missing role inside it) and the strings that must not appear in the answer. A route
with no case fails the suite, and so does a case for a route that no longer exists. Every task
that adds a route adds its case. Every actor signs in through `test/fakeIdp.ts` (a fake Google and
Microsoft with real RSA keys, JWKS and token endpoints, served by spying on `fetch`).

## Layout

| Path | What |
|---|---|
| `src/index.ts` | Worker entry: `fetch` -> `dispatch`, `scheduled` (housekeeping), `PlatformRpc` export, route registration |
| `src/router.ts` | Route registry, auth guards per kind, dispatch, 404 fallback, security headers |
| `src/auth/` | Sign-in: `providers.ts` (Google, Microsoft), `oidc.ts` (code exchange, ID token checks), `people.ts` (person by provider + subject), `bootstrap.ts` (founding org), `session.ts` (sessions, `session` / `session-csrf` guards), `routes.ts` (R4-R8) |
| `src/orgs/` | Organisations, memberships, invites, join requests, the org guards (acting mode included), R9-R23 and R33 (`auditRoute.ts`) |
| `src/shows/` | Shows: slug rules, allow-list check (`assertShowsInOrg`), `showInOrg`, R24-R26 |
| `src/platform/` | `admin.ts` (`platform-admin` and `licence-granter` guards, act-as, org status, `revokeOrgMachines` stub), `grants.ts` (create, end, list grants), `routes.ts` (R44-R50), `seats.ts` (`grantedSql`, `seatSummary`, batched `seatSummaries`; `in_use` 0 until the `leases` table exists) |
| `src/rpc.ts` | `PlatformRpc` Service Binding entrypoint (C5; placeholder) |
| `src/lib/crypto.ts` | Random tokens, hashes, HMAC, base64url, `newId` (lifted from the remote gateway) |
| `src/lib/http.ts` | JSON/HTML/redirect responses, security headers, cookies, logging (lifted from the remote gateway) |
| `src/lib/audit.ts` | Audit row statement, batched with the write it records |
| `src/lib/db.ts` | `TENANT_TABLES`: tables scoped by `org_id` (`memberships`, `join_requests`, `shows`); `NULLABLE_TENANT_TABLES` (`invites`, `grants`: org id NULL while pending) |
| `src/verify/` | Reference verifiers: access token, lease, DPoP proof, RFC 7638 thumbprint (self-contained) |
| `src/tokens/` | `SIGNING_KEYS` loading, ES256 signing, token and lease issue, `checkDpop`, the JWKS route |
| `scripts/keygen.mjs` | Prints one new signing key entry for `SIGNING_KEYS` (contains a private key) |
| `src/lib/ratelimit.ts` | Workers Rate Limiting; a missing limiter binding counts as limited |
| `migrations/` | D1 migrations |
| `public/` | Static files (served after the Worker, with the security headers) |
| `test/` | `helpers.ts` (`mg()` request helper), `fakeIdp.ts` (fake Google + Microsoft, `signIn()`), `world.ts` (two-org fixture with a platform admin, a licence granter and grants), `setup.ts` (applies migrations), `machineKey.ts` (test machine key and DPoP proofs) |

## Rules

- Every tenant query is scoped by the org id from the verified session or token, never from the
  request. Outside your organisation every route answers `404 {"error":"not-found"}`.
- Logs and the audit log never contain secrets, tokens, codes, cookies or their hashes. Query
  strings are redacted from Workers observability.
- `workers_dev` and `preview_urls` are off: the only origin is `manage.corevideo.io`.
