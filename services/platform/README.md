# CoreVideo platform (manage.corevideo.io)

The web console supports sign-in. The machine and service flows below describe the server contract. Check each client release before assuming enrolment or automatic connection.

The CoreVideo account service: people sign in (Google or Microsoft), belong to **organisations**,
and organisations hold **licences** (seats) for CoreVideo Pro, Edge and Volt. Machines running the
apps sign in to an organisation and receive short-lived access tokens and offline **leases**. Other
CoreVideo services (questions, tally, remote) verify those tokens against this service's JWKS.

A Cloudflare Worker with one D1 database (`DB`) and the console pages in `public/`.

The API contract that the apps and the other services build against is
[`docs/reference/platform-api.md`](../../docs/reference/platform-api.md). The design is
[`docs/superpowers/specs/2026-12-19-corevideo-platform-design.md`](../../docs/superpowers/specs/2026-12-19-corevideo-platform-design.md).

**Status: deployed 2026-12-20** at `https://manage.corevideo.io` (custom domain; D1 `corevideo-platform`;
cron sweep every 15 min). Google uses the CoreVideo Remote web client (project `corevideo-remote`;
consent screen "CoreVideo", published to production 2026-12-20, basic scopes only, so any Google
account can sign in). Microsoft uses the Entra app "CoreVideo" (any Entra tenant plus personal
accounts; a work or school tenant's admin must consent for their organisation until the app is
publisher-verified). Secrets (`wrangler secret put`): `SESSION_KEY`,
`SIGNING_KEYS`, `GOOGLE_CLIENT_SECRET`, `MICROSOFT_CLIENT_SECRET`, `BOOTSTRAP_OWNER_EMAIL` (delete it after
the owner's first sign-in). No CVP build points at the service yet (phase 2).

## What is here so far

- `GET /healthz` (R2) answers `{"ok":true}`.
- Token formats (contract C1-C4): ES256 signing keys from the `SIGNING_KEYS` secret, the JWKS at
  `GET /.well-known/jwks.json` (R1), machine and person access tokens, leases, and DPoP proof
  checks with a replay table (`dpop_jtis`, `migrations/0002_dpop.sql`). Machine access tokens and
  leases are issued by the device sign-in and refresh routes (below). `src/verify/` is the reference verifier that the apps and services copy: it imports
  nothing outside itself.
- The D1 schema for organisations, people, sign-in identities, memberships, platform roles,
  sessions, pending logins and the audit log (`migrations/0001_core.sql`).
- Sign-in with Google or Microsoft (R4 `GET /auth/:provider/login`, R5 `.../callback`): OIDC code
  flow with PKCE, state and nonce (`src/auth/`). A person is matched by provider + subject only
  (Google `sub`, Microsoft `tid:oid`), never by email. Sessions (`__Host-cvm_session`, 12 h idle,
  7 days absolute, CSRF token per session), R6 `POST /auth/logout`, R7 `GET /api/me`, R8
  `POST /api/session/org`. Details: `docs/reference/platform-api.md` "Sign-in and sessions".
- SSO for web surfaces (R67 `GET /sso/authorize`, `src/sso/`, `migrations/0011_sso.sql`): authorization
  code + PKCE S256 for `connect.corevideo.io`, a fixed redirect URI per client, 60 s single-use codes
  stored only as an HMAC. Codes are redeemed only over the `PlatformSso` service binding
  (`src/sso/entrypoint.ts`, `src/sso/grants.ts`: `ssoRedeem` / `ssoAccess` / `ssoRevoke`) for an
  SSO grant (12 h idle, 7 days, stored as an HMAC) and one person access token per organisation,
  products narrowed to the client's (the first person tokens the platform issues). Sign-in is
  limited per person with a 300/min per-IP flood guard on R4, R5 and R67. Details:
  `docs/reference/platform-api.md` C9.
- The founding organisation: the first verified Google sign-in by `BOOTSTRAP_OWNER_EMAIL` creates
  org "CoreVideo" with that person as owner, `platform_admin` and `licence_granter`, once.
- Organisations and onboarding (R9-R23, R51 invite preview, `src/orgs/`, `migrations/0004_onboarding.sql`): create an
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
- CoreVideo Connect (R52-R66, R68, `src/connect/`): each show's Connect settings for org admins
  (channels, roles, crew overrides, guests and guest links, feeds, IFBs, start), Add crew (R68: an
  existing member gets the show and `connect`, anyone else an invite preset to `connect` and the
  show, shown once; `src/connect/addCrew.ts`) and the Connect Servers data for platform admins,
  over the `CONNECT` service binding to Connect's `ConnectAdmin` entrypoint. Every call carries the
  caller, the platform show and its crew (members with the `connect` product on that show, each
  with the invite they accepted, then the open `connect` invites for it; one D1 batch; fails
  closed); membership and show changes and accepted invites sync Connect's crew best effort after
  the response. Details: `docs/reference/platform-api.md` C8.
- Grants and seat pools (R48-R50, R12 and R44 `seats`, `src/platform/grants.ts`,
  `src/platform/seats.ts`, `migrations/0007_grants.sql`): only a `licence_granter` creates or ends a
  grant (`platform_admin` alone gets 403); grants stack, may start later or end, are never deleted,
  and ending one never touches machines. A grant to an email with no organisation sends a
  new-organisation invite link (link only, never email match); accepting it creates the org with the
  seats on it, once. Seats are `purchased` (0 until Stripe) + `granted` - `in_use` (live licensed
  leases). Details: `docs/reference/platform-api.md` "Grants and seat pools".
- Machines (R34-R38, R40, R43, `src/machines/`, `src/activate/`, `migrations/0008_machines.sql`):
  device sign-in (RFC 8628) with the app's P-256 key bound by DPoP: the app asks for a code (R37),
  a signed-in person looks it up and approves or denies it in their current organisation (R34-R36,
  product access and show allow-list checked; a member with an allow-list must pick a show; an
  acting platform admin cannot approve), and the app
  collects a MachineGrant with the same key (R38): access token, lease and a rotating refresh
  credential (`cvr_`, SHA-256 only, 90 days idle). R40 rotates it (one retry within 120 s is not
  reuse; a second, or any real reuse, revokes the machine), R43 answers the machine itself. Per-IP rate limits key
  IPv6 clients on their /64 (`ipLimitKey`). The `machine` auth kind
  checks the access token, the DPoP proof with its `ath`, the machine's status, the revocation list
  and the org's status. Suspending an organisation (R47) revokes its machines and frees their seats.
  Details: `docs/reference/platform-api.md` "Machines".
- Leases and seats (R27-R29, R41, R42, R43 `lease`, `src/leases/`, `migrations/0009_leases.sql`): a
  lease (contract C2) carries `tier` `licensed` (holds a seat) or `trial` (no seat; the app
  watermarks its outputs, spec 8.6). Approval takes a seat when one is free; with none it still
  completes and the machine signs in on a trial. Every take and renewal of a Pro or Edge seat is one
  conditional upsert, so two machines racing for the last seat get one licensed and one trial lease.
  A refused renewal changes no row: when seats fall below use nobody renews licensed until enough
  leases are released or expire, and nobody is kicked (spec 8.4). A trial machine that finds a free
  seat renews licensed at once. `volt-server` takes no seat, needs Volt on and has no trial (409
  `volt-off`). R41 renews (venue 30 days, cloud 6 h, kind read at each renewal), R42 signs out,
  R27-R29 list, edit and release machines (any org admin or owner, and a platform admin acting
  for the org, audited as `platform`). Details: `docs/reference/platform-api.md` "Leases and
  seats".
- Enrolment tokens (R30-R32, R39, `src/machines/enrolment.ts`, `migrations/0010_enrolment.sql`): an
  org admin (never support acting for the org: 403 `acting-not-allowed`) makes a token for one product, optionally one show, with
  an expiry and a maximum number of uses; it is shown once (`cve_`, SHA-256 only). A machine started
  with it signs itself in (R39, DPoP-bound key, 10 per IP per minute): `cloud` unless it says
  `venue`, on the token's show, in the token's org. The seat is taken first (a `trial` lease when
  none is free, spec 8.6), then the use is counted by one conditional UPDATE that writes the machine
  only when it counted, so racing enrolments never pass `max_uses` and a refused one leaves nothing
  behind. A show archived since the token was made refuses the enrolment. Details:
  `docs/reference/platform-api.md` "Enrolment tokens".
- The console pages (R3, `src/pages/`, `public/`): `/` (sign in with Google or Microsoft, with a
  "Sign in to approve your machine" variant when `next` is `/activate`; signed in, the current
  organisation, Activate a machine, and Switch to for your other organisations), `/welcome` (join
  with a code, open an invite link, or create an organisation; pending join requests wait there),
  `/activate?code=` (the organisation the approval goes into, with Change; the machine, a live code
  expiry, the seat state and the show picker; Approve names the organisation), `/invite#<token>`
  (who invited you, to which organisation, as what, before Accept; R51; Accept appears only once that preview has loaded), `/org/shows/:id/connect` (a show's Intercom for org admins: Connect channels, the crew grid and overrides, roles, guests and links, feeds, IFB, tally PINs, start) and `/platform/servers` (Connect Servers, platform admins), and `/privacy`, `/terms`.
  Pages are server-rendered; their behaviour is same-origin modules in `public/` (no inline script or
  style anywhere, so the CSP is `script-src 'self'; style-src 'self'; font-src 'self'`). With no
  free seat Approve still works and a short notice says first that the machine will run as a
  watermarked trial and how to free or add a seat. Below the decision, a disclosure says when the
  watermark goes once a seat is free (when the machine next checks in: within a day for a venue
  machine, within the hour for a cloud machine; no new sign-in) and lists, for org admins, the
  machines holding seats, oldest first, with Release (R29, confirmed in the row; a show running on
  the machine keeps going). A member with a show allow-list
  must pick a show (Approve asks for one first). An acting platform admin gets no Approve. Feedback
  appears next to the control that caused it and is repeated in a screen-reader live region. The
  invite token and a pending activation code stay in the browser (`sessionStorage`, never a URL
  query): the token is sent only in the R51 and R11 bodies, and a code survives sign-in and
  `/welcome` so a first-time person comes back to `/activate` with it; `/invite-gate.js` sends a
  first-time person who lands on `/welcome` with a pending invite back to `/invite`.
  `SUPPORT_CONTACT` (optional var, `mailto:` or `https:` only) is linked from the trial notice and
  named on `/privacy`; unset, the pages name no address. Look: the corevideo.io family (Space
  Grotesk and IBM Plex Mono, self-hosted under `public/fonts/`, both SIL Open Font License; the
  site's palette in dark mode, a matching light mode).
- The consoles (R3 `/org` and `/platform`, `src/pages/org.ts`, `src/pages/platform.ts`,
  `public/org.js`, `public/platform.js`, `public/org-model.js`). `/org` is the current
  organisation, with a switcher in the header (R8) and one section at a time named by the URL
  fragment: Overview (seats per product: purchased, granted, in use, available; over the count it
  says nobody is kicked and licensed machines run until their lease ends; the join code with
  Change code; rename), People, Join requests, Invites, Shows, Machines (tier shown plainly:
  Licensed, or Trial with a watermark; Release with Task 11's wording), Enrolment tokens and the
  Audit log (paged by R33's `next_before`). Members, including show-restricted ones, get Overview
  and Shows only. Every email the consoles show (header, People, Join requests) carries a "not
  verified" tag when `email_verified` is false. An invite link, enrolment token or grant owner link is
  shown once, titled "Copy this … now"; Done asks first if it wasn't copied, then removes it, and
  nothing stores it. Destructive confirms focus Cancel and Escape cancels; Act as and Suspend ask
  first (Suspend with member and machine counts from R44). `/platform` is 404 without a
  platform role: Organisations (platform_admin: seats, Act as, suspend or reactivate) and Grants
  (the list for platform_admin; the form and End for licence_granter only; Volt is fixed at 1; a
  grant to an email shows its invite link once; ending a grant never touches machines). While a
  platform admin acts for an organisation, every page shows an "Acting as" bar with Stop acting
  (`public/acting.js`); the join code is hidden and the enrolment token form is replaced by a
  message (R31 refuses support).
- The revocation list (contract C5) over the Service Binding only: `PlatformRpc` (`src/rpc.ts`)
  `revocations()` (entries still inside their hour) and `jwks()`. No HTTP route reaches either.
- The sweep (`src/sweep.ts`, cron every 15 minutes): expired sessions and SSO grants, login states, SSO codes, DPoP jtis and
  revocation entries; device codes an hour past expiry; refresh credentials a day past their expiry (never
  an unexpired one, so a cancelled credential is still caught as reuse); approved-but-never-collected and
  stalled enrolment machines marked `abandoned`, with any seat they still hold freed. It never
  touches audit, grants, enrolment tokens or a live machine's lease. Details: `docs/reference/platform-api.md` "Sweep".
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

`npm run dev` runs `scripts/dev.mjs`: `wrangler dev` on the production config minus its
custom-domain route (written to the git-ignored `wrangler.dev.generated.jsonc` beside
`wrangler.jsonc`). With the route, `wrangler dev` handed the Worker the `manage.corevideo.io` host
and rewrote the browser's `Origin` to it, so every session POST answered 403 `bad-origin`. Without
it the Worker sees `http://localhost:8788` on both, which `PUBLIC_ORIGIN` in `.dev.vars` names, and
session POSTs, sign-in redirects and the console all work locally. No check in the Worker is
relaxed: production config and code are unchanged, and `ALLOW_DEV_ORIGINS` stays `"0"` there
(tested: with it `"0"` or unset, a mismatched Origin is still `bad-origin`).

Sign-in needs OAuth clients. `wrangler.jsonc` holds placeholder client ids, and a provider whose id
starts with `REPLACE` answers 503. The production clients carry only
`https://manage.corevideo.io/auth/google/callback` and `.../auth/microsoft/callback`; never add a
localhost redirect to them. For local use create separate dev clients, register only
`http://localhost:8788/auth/google/callback` and `http://localhost:8788/auth/microsoft/callback` on
those, and put their ids in `.dev.vars` with `ALLOW_DEV_ORIGINS=1` (the var is `"0"` in
`wrangler.jsonc`, so production never follows the localhost origin). The Microsoft apps are
multi-tenant with personal accounts, because sign-in uses the `common` endpoint. `BOOTSTRAP_OWNER_EMAIL` (optional secret) names the founding
owner's Google address.

## Try a device sign-in locally

`scripts/device-client.mjs` is a test machine: it signs in the way the apps do (device code, DPoP
key binding, refresh, lease) and checks its lease offline. Node 22.15 or later, no dependencies, no
build step (it loads `scripts/lib/deviceClient.ts` and `src/verify/` as TypeScript through a small
`module.registerHooks` hook, `scripts/lib/loadTs.mjs`, leaving the shared verifiers untouched).

With the local server running (above; `SIGNING_KEYS` filled from `node scripts/keygen.mjs`, dev
OAuth clients in `.dev.vars`, and an organisation of yours with a `pro` grant):

```sh
node scripts/device-client.mjs sign-in --base http://localhost:8788 --product pro --name test-box
#   prints the code; approve it at http://localhost:8788/activate while signed in
node scripts/device-client.mjs check      # offline: "lease valid, expires <date>, tier licensed" (exit 0; 2 if invalid)
node scripts/device-client.mjs lease      # renews the lease (R41), refreshing the access token when needed (R40)
node scripts/device-client.mjs sign-out   # R42: frees the seat, deletes the state file
```

`--kind venue|cloud` sets the kind hint, `--state <path>` the state file (default
`./.device-client.json`), `--issuer` the expected lease issuer (default `https://manage.corevideo.io`,
the `ISSUER` var, which `wrangler dev` keeps). The state file holds the machine's **private key**,
refresh credential and access token; the JWKS is cached beside it as `.device-client.jwks.json` at
sign-in and on every `lease`, and `check` reads only those two files (no network). Both are
git-ignored; never paste them anywhere. The script never prints the key, the refresh credential or
the access token. `node scripts/device-client.mjs --help` lists everything.

`test/e2e.test.ts` runs the same protocol code (`scripts/lib/deviceClient.ts`) against the Worker in
the test runtime: sign-in, approve, offline check (a `licensed` lease), renew, refresh, sign-out; a
lease copied to another key (`wrong-machine`); and the offline check with the platform unreachable
(cached JWKS only, no fetch).

## Lease conformance vectors for the apps

CoreVideo Pro ports `src/verify/jws.ts` and `lease.ts` to C# (`native-shell/CoreVideoPro.Licensing`).
`scripts/lease-vectors.mjs` proves the port: it makes two throwaway signing keys (never the
production ones), signs about 40 good and bad leases with `loadSigningKeys(env).sign` (or raw
bytes, for headers the platform never writes), runs this `verifyLease` on each to record the
expected outcome, and writes the public JWKS, the tokens and the outcomes:

```sh
node services/platform/scripts/lease-vectors.mjs --out native-shell/CoreVideoPro.Licensing.Tests/Fixtures/lease-vectors.json
```

Regenerate it after any change to `src/verify/`; `LeaseVectorTests` then checks the C# verifier
reaches the same outcome on every case, and `LeaseLifetimeParityTests` reads `LEASE` from
`src/verify/lease.ts` so the two lifetimes cannot drift apart.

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
pending join requests, a show, a signed-in `pro` machine on that show (key, access token, refresh
credential), two device codes left mid-flow (one approved, one denied) and an enrolment token, plus a platform admin who belongs to neither (the control for the
platform routes, which answer 403 to an org owner without platform roles). Attempts come from B's owner against A's ids, and from B's forger with its
session forced to name A as the current org, and from B's machine key presenting A's device code,
refresh credential or access token (401); a `control` actor from A repeats each attempt and must
succeed, proving the refusal comes from isolation and not from a wrong path. `test/isolation.test.ts` holds `ISOLATION_CASES`: for every registered route id,
how org B tries to reach org A's data through it, the status it must get (404 outside your org, 403
only for a missing role inside it) and the strings that must not appear in the answer. A route
with no case fails the suite, and so does a case for a route that no longer exists. Every task
that adds a route adds its case. Every actor signs in through `test/fakeIdp.ts` (a fake Google and
Microsoft with real RSA keys, JWKS and token endpoints, served by spying on `fetch`).

## Layout

| Path | What |
|---|---|
| `src/index.ts` | Worker entry: `fetch` -> `dispatch`, `scheduled` -> `sweep`, `PlatformRpc` and `PlatformSso` exports, route registration |
| `src/router.ts` | Route registry, auth guards per kind, dispatch, 404 fallback, security headers |
| `src/auth/` | Sign-in: `providers.ts` (Google, Microsoft), `oidc.ts` (code exchange, ID token checks), `people.ts` (person by provider + subject), `bootstrap.ts` (founding org), `session.ts` (sessions, `session` / `session-csrf` guards), `routes.ts` (R4-R8) |
| `src/orgs/` | Organisations, memberships, invites, join requests, the org guards (acting mode included), R9-R23, R27-R32, R33 (`auditRoute.ts`) and R51 (invite preview) |
| `src/shows/` | Shows: slug rules, allow-list check (`assertShowsInOrg`), `showInOrg`, R24-R26 |
| `src/platform/` | `admin.ts` (`platform-admin` and `licence-granter` guards, act-as, org status; suspension calls `revokeOrgMachines`), `grants.ts` (create, end, list grants), `routes.ts` (R44-R50), `seats.ts` (`grantedSql`, `seatSummary`, batched `seatSummaries`; `in_use` = live licensed leases) |
| `src/machines/` | `device.ts` (device codes, lookup, approve, deny, token poll), `refresh.ts` (refresh credentials: issue, rotate, retry and reuse rules), `machines.ts` (machine row, access token, `revokeMachine`, `revokeOrgMachines`, R27/R28 list and update), `guard.ts` (`dpop` and `machine` auth kinds), `enrolment.ts` (enrolment tokens: create, list, revoke, `enrol`), `routes.ts` (R37-R40, R43) |
| `src/pages/` | Console pages (R3): `layout.ts` (shell, header, notices, `pageSession` redirect to `/?next=`, provider buttons, `messagePage` for sign-in outcomes), `signIn.ts` (`/`), `welcome.ts`, `activate.ts`, `invite.ts`, `legal.ts` (privacy, terms), `org.ts` (`/org`), `platform.ts` (`/platform`), `routes.ts` (ids `R3`, `R3-privacy`, ..., `R3-org`, `R3-platform`) |
| `public/` (console) | `manage.css` (tokens, light and dark), `console.js` (API helper with the CSRF header, DOM helpers), `home.js`, `welcome.js`, `activate.js` with `activate-model.js` (what a lookup shows: trial, holders, show picker, acting; tested directly), `activate-store.js` (the pending code in `sessionStorage`), `signin.js` (stores a code riding in `next`), `invite.js` with `invite-store.js` (the pending token in `sessionStorage`; R51 preview), `invite-gate.js` (classic head script on `/welcome`), `org.js` and `platform.js` with `org-model.js` (seats, tiers, states, error wording; tested directly), `acting.js` (the "Acting as" bar's Stop), `org-switch.js` (the header switcher), `fonts/` |
| `src/connect/` | `adminApi.ts` (verbatim copy of Connect's ConnectAdmin contract), `crew.ts` (`crewFor`, `crewSnapshot`: the crew, fail closed), `sync.ts` (`callerOf`, `connectCall`, `syncConnect`, `syncAfterAccept`), `addCrew.ts` (R68), `routes.ts` (R52-R66, R68) |
| `src/sso/` | SSO for web surfaces (C9): `ssoApi.ts` (the contract, copied verbatim by Connect), `clients.ts` (`SSO_CLIENTS`, `ssoClient`), `authorize.ts` (R67, `codeHash`), `grants.ts` (`ssoRedeem`, `ssoAccess`, `ssoRevoke`, `personOrgTokens`, `grantHash`), `entrypoint.ts` (`PlatformSso`, bound only by SSO clients) |
| `src/activate/` | `routes.ts` (R34-R36: the person's side of device sign-in, in the session's current org) |
| `src/leases/` | `leases.ts` (the atomic seat upsert: `takeSeat`, `renewLease` with licensed/trial tiers, `releaseLeaseStatements`, `releaseLease`, `releaseOrgLeases`, `liveLease`), `routes.ts` (R41, R42) |
| `src/rpc.ts` | `PlatformRpc` Service Binding entrypoint (C5): `revocations()`, `jwks()`; no HTTP route |
| `src/revocations.ts` | `revocationList`: the C5 list from `revocations` rows still inside their window |
| `src/sweep.ts` | `sweep(db, now)`: the cron's housekeeping batch |
| `src/lib/crypto.ts` | Random tokens, hashes, HMAC, base64url, `newId` (lifted from the remote gateway) |
| `src/lib/http.ts` | JSON/HTML/redirect responses, security headers, cookies, logging (lifted from the remote gateway) |
| `src/lib/audit.ts` | Audit row statement, batched with the write it records |
| `src/lib/db.ts` | `TENANT_TABLES`: tables scoped by `org_id` (`memberships`, `join_requests`, `shows`, `machines`, `refresh_credentials`, `leases`, `enrolment_tokens`); `NULLABLE_TENANT_TABLES` (`invites`, `grants`, `device_codes`: org id NULL while pending); `revocations` is platform-level |
| `src/verify/` | Reference verifiers: access token, lease, DPoP proof, RFC 7638 thumbprint (self-contained) |
| `src/tokens/` | `SIGNING_KEYS` loading, ES256 signing, token and lease issue, `checkDpop`, the JWKS route |
| `scripts/keygen.mjs` | Prints one new signing key entry for `SIGNING_KEYS` (contains a private key) |
| `scripts/dev.mjs` | `npm run dev`: `wrangler dev` on `wrangler.jsonc` minus the custom-domain route (see "Run locally") |
| `scripts/device-client.mjs` | Test device client (sign-in, lease, offline check, sign-out); see "Try a device sign-in locally" |
| `scripts/lib/deviceClient.ts` | Its protocol code (DPoP proofs, R1, R37, R38, R40-R42, offline lease check), fetch injected; also run by `test/e2e.test.ts` |
| `src/lib/ratelimit.ts` | Workers Rate Limiting; a missing limiter binding counts as limited. `STRICT_LIMITER` (10/min) carries every 10-per-minute limit under its own key prefix; `MACHINE_IP_LIMITER` (120/min) is the per-IP bucket on R38 and R40. Per-IP keys come from `ipLimitKey` (`src/lib/http.ts`: IPv4 exact, IPv6 /64) |
| `migrations/` | D1 migrations |
| `public/` | Static files (served after the Worker, with the security headers); the console's CSS, scripts and fonts |
| `test/` | `pages.test.ts` (console pages: CSP, no inline script, redirects, escaping, the activate model, the invite token through sign-in, the consoles' sections by role, the acting bar, unverified tags, secrets shown once), `helpers.ts` (`mg()` request helper), `fakeIdp.ts` (fake Google + Microsoft, `signIn()`), `world.ts` (two-org fixture with a platform admin, a licence granter, grants and a signed-in `pro` machine per org; machine request helpers), `setup.ts` (applies migrations), `machineKey.ts` (test machine key and DPoP proofs) |

## Rules

- Every tenant query is scoped by the org id from the verified session or token, never from the
  request. Outside your organisation every route answers `404 {"error":"not-found"}`.
- Logs and the audit log never contain secrets, tokens, codes, cookies or their hashes. Query
  strings are redacted from Workers observability.
- `workers_dev` and `preview_urls` are off: the only origin is `manage.corevideo.io`.
