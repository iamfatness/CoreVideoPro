# Platform phase 1: platform core (`manage.corevideo.io`) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A new Cloudflare Worker, `services/platform`, serving `manage.corevideo.io`. People sign in with Google or Microsoft, then join or create organisations. Owners and admins manage people, roles, shows and machines. The owner alone grants seats. Machines sign in with a device code and receive DPoP-bound access tokens and signed leases. Services can verify all of it offline against a published JWKS. A tenant-isolation suite covers every route.

**Architecture:** One Worker. D1 (SQLite) holds every record. The router is a single route registry, so the isolation suite can see every route. Each area (auth, orgs, shows, grants, machines, leases) has a service module whose functions take `(db, …, now)` and a routes module that reads `Date.now()` once and checks auth. Signing uses ECDSA P-256 (`ES256`) keys from a Worker secret, so CVP (.NET `ECDsa`, Swift CryptoKit `P256`) verifies with built-in crypto. Issuing code is in `src/tokens/`. The verifiers live in `src/verify/` and import nothing else from the service, so phase 2 (CVP) and phase 3 (services) can port or import them unchanged. The `manage` web app follows the remote gateway: HTML rendered on the server, `public/` JS, no inline script.

**Tech Stack:** TypeScript 5.9.3, Cloudflare Workers + D1 + Workers Rate Limiting + a `WorkerEntrypoint` RPC class, WebCrypto (ECDSA P-256, HMAC, SHA-256), vitest 5.1.2 with `@cloudflare/vitest-plugin` 1.13.0, wrangler 4.176.0 (the same pins as `services/remote-gateway`).

**Spec:** `docs/superpowers/specs/2026-12-19-corevideo-platform-design.md`. Section 12 row 1 sets the scope. Sections 5 to 8, 11 and 12.1 are binding.

**Target repo:** the CVP monorepo, new directory `services/platform`. Work in a fresh worktree from `origin/main` (or from `docs/corevideo-platform-spec` if that branch has not merged yet):
`git -C D:\dev\cvp-platform-spec fetch origin && git -C D:\dev\cvp-platform-spec worktree add -b feat/platform-core D:\dev\cvp-platform-core origin/main`.
Code is lifted from the remote gateway: from `services/remote-gateway` on `main` once PR #1474 has merged (preferred), otherwise from `D:\dev\cvp-remote-gateway-repo\services\remote-gateway` at commit `afc10543` on branch `feat/remote-gateway`. Copy the files; do not import across services. Paths below are relative to `services/platform/` unless they start with `docs/` or `.github/`.

**Out of scope:** Stripe (phase 4; `purchased` is always 0 here), CVP/Edge/Volt app changes (phase 2, 6, 7), moving questions/tally/remote (phase 3), integration secrets (phase 3), the OIDC *provider* endpoints that `remote.` and Volt use for single sign-on (phase 3/7; the person access-token format is fixed here so they can build against it), email sending (none in phase 1: invite links are shown to the admin, who sends them).

## Global Constraints

- Host `https://manage.corevideo.io`; JWKS at `https://manage.corevideo.io/.well-known/jwks.json`; `iss` = `https://manage.corevideo.io` (the `ISSUER` var).
- Tokens: ECDSA P-256 (`alg: "ES256"`) JWS with a `kid` per key. Access tokens last **3600 s**. A venue lease is valid **14 days** with `renew_after` at 1 day. A cloud lease is valid **6 h** with `renew_after` at 1 h. Machines with an enrolment token default to `cloud`.
- Every tenant query is scoped by an `org_id` taken from the verified session or token, never from a request body or query string. Platform-level routes (`/api/platform/*`) are the only routes that take an org id from the request, and they are gated on platform roles.
- Outside your organisation, every route answers **404 `{"error":"not-found"}`**. It never answers 403, because 403 would confirm that the resource exists. 403 is only for a missing role inside your own organisation or platform scope.
- Grants: only `licence_granter` may create or end them. `platform_admin` alone cannot.
- Join: no automatic joining by email domain. Creating an organisation gives it no seats.
- A person is matched by `(provider, subject)`. For Google the subject is `sub`. For Microsoft it is `tid:oid`, from the `common` endpoint. Email is used for matching (invites by email, pending grants, bootstrap) only when it is verified, which means Google with `email_verified: true`. A Microsoft email is never trusted for matching (see Review Focus 1).
- Session cookie `__Host-cvm_session` (HttpOnly, Secure, SameSite=Lax, Path=/). D1 stores only `HMAC-SHA256(SESSION_KEY, id)`. Sessions end after 12 h idle or 7 days absolute (lifted). Every POST needs the same Origin plus a CSRF token: the `x-csrf-token` header for JSON, the `csrf` form field for forms.
- Logs and audit never contain secrets, tokens, codes, cookies, refresh credentials, enrolment tokens, user codes or their hashes.
- Machine endpoints never sit on a render, output or Zoom path (spec 8.2). Nothing in this phase changes CVP.
- No deploy, D1 creation, secret or DNS change without the owner's yes, and only in Task 14.
- `workers_dev: false`, `preview_urls: false`. The custom domain `manage.corevideo.io` is not used by any build until it answers in production (spec 10).
- Docs move with the code in the same task: `README.md` and `docs/reference/platform-api.md` (the contract that phases 2, 3, 6 and 7 build against).

## Execution

Follows spec section 12.1. "Fable" means the most capable model at execution time. Before starting, confirm it still is; if not, use the one that is. Reviewers get only the task text, the spec sections named in the task, the Contract section of this plan and the diff, never the implementer's report. "Attack" reviewers are briefed: *find a way to sign in as someone else, act in another organisation, mint or extend a seat, reuse a token, lease or credential on another machine, or make the service fail open; report exploits, not style.*

| Task | Method | Builds | Reviews | Why |
|---|---|---|---|---|
| 1. Scaffold, schema, route registry, isolation harness | Subagent-driven | Opus | per-task Sonnet (spec compliance) | A new service: every later task builds on its interfaces, and the isolation harness shape is fixed here |
| 2. Signing keys, JWS, access tokens, leases, DPoP, JWKS | Subagent-driven | Opus | per-task **Fable, attack** | Tokens, keys, proof of possession |
| 3. Google + Microsoft sign-in, sessions, founding org | Subagent-driven | Opus | per-task **Fable, attack** | Sign-in |
| 4. Organisations, memberships, onboarding (invites, join codes) | Subagent-driven | Opus | per-task **Fable, attack** | Tenant isolation and role checks |
| 5. Shows, audit view, platform admin (act-as, org status) | Subagent-driven | Opus | per-task **Fable, attack** | Tenant isolation; act-as crosses tenants |
| 6. Grants and seat pools | Subagent-driven | Opus | per-task **Fable, attack** | Grants (owner-only seat creation) |
| 7. Machines: device sign-in, refresh credentials, machine access tokens | Subagent-driven | Opus | per-task **Fable, attack** | Device flow, key binding, refresh rotation |
| 8. Leases: take, renew, sign-out, release seat | Subagent-driven | Opus | per-task **Fable, attack** (also time-dependent and concurrent) | Leases; atomic seat counting |
| 9. Enrolment tokens, revocation list RPC, sweeps | Subagent-driven | Opus | per-task **Fable, attack** | Enrolment = unattended sign-in; revocation |
| 10. Test device client + end-to-end test | Native | Opus (session) | whole-branch review | A client of finished APIs; caught by its own e2e test |
| 11. Web UI: sign-in, welcome, activate, invite | Subagent **with the impeccable skill** | Opus | impeccable design review (fresh subagent), then branch review | UI surface |
| 12. Web UI: organisation console, platform console | Subagent **with the impeccable skill** | Opus | impeccable design review (fresh subagent), then branch review | UI surface |
| 13. Whole-branch review | Fresh subagent | n/a | **Fable**, attack brief + Review Focus list | Independent read of the full diff against spec 5 to 8 and 11 |
| 14. Owner steps, deploy, phase-1 acceptance | **Native only** | session | owner | Production resources, secrets, DNS, the owner's yes |

Tasks run in order: each task's Interfaces block consumes the ones before it. Tasks 11 and 12 can start after Task 9.

### Landing: merge as we go, never stack (owner, 2026-12-19)

Phase 1 lands on `main` in four PRs. Each is branched from fresh `origin/main`, merged when green, and merged **before the next one starts**. No PR is based on another PR's branch, and no landing waits on a later one. Merging is safe because nothing deploys: `workers_dev: false`, no route, no D1, until Task 14.

| Landing | Tasks | Gate before merge |
|---|---|---|
| L1 Core | 1, 2 | per-task reviews + Fable review of the PR diff |
| L2 People | 3, 4, 5 | per-task reviews + Fable review of the PR diff |
| L3 Licensing and machines | 6, 7, 8, 9, 10 | per-task reviews + Fable review of the PR diff |
| L4 Web UI | 11, 12 | impeccable design review + Fable review of the PR diff |

- Task 13 (whole-branch review) runs once per landing, on that PR's diff, with the Review Focus lines that landing owns. Critical and Important findings are fixed on the PR before merge.
- Keep each PR's CI path-scoped to `services/platform/**` so a landing does not rebuild the Windows/macOS apps.
- If CI fails on main after a merge, fix that first. Do not start the next landing until main is green again.
- Task 14 deploys from merged `main`.

## Review Focus

1. **Microsoft email used to claim something it does not own.** Microsoft `email`/`preferred_username` claims are not verified, the "nOAuth" class of attack. A Microsoft sign-in must never accept an invite by email, receive a pending grant by email, or become the bootstrap owner. Only links and join codes work for Microsoft accounts. Test: Task 3 `microsoft email never matches bootstrap`, Task 4 `microsoft email never auto-accepts an email invite`, Task 6 `pending grant ignores a microsoft sign-in with the same email`.
2. **Two machines racing for the last seat.** Two approvals or two enrolments race for one free seat: exactly one gets a lease, and the other gets `409 no-free-seats`. Test: Task 8 `concurrent takes on the last seat: exactly one wins`, Task 9 `concurrent enrolments respect seats and max_uses`.
3. **A lost refresh response on a venue network.** The machine retries with the credential it already sent. This must not revoke the machine. A real reuse later must revoke it. Test: Task 7 `retry within 120 s of rotation is not reuse` and `reuse after the successor was used revokes the machine`.
4. **A session whose membership is suspended or removed mid-session.** The next request in that organisation is 404, the current org is cleared, and other memberships keep working. Test: Task 4 `suspended membership loses the org on the next request`.
5. **A venue machine with a skewed clock.** DPoP `iat` 4 minutes off is accepted. Ten minutes off is rejected with `invalid_dpop_proof` and a `Date` response header, so the client can correct and retry. The lease check in the app uses expiry only. Test: Task 2 `dpop iat skew: 300 s accepted, 301 s rejected`, Task 7 `dpop failure responses carry a Date header`.

---

## Contract

Task 1 copies this section into `docs/reference/platform-api.md`. Each task then keeps its rows current there. Times are NumericDate seconds in tokens and RFC 3339 strings in JSON bodies. Ids are `<prefix>_<16 base64url chars>` (96 bits): `o_` org, `p_` person, `m_` machine, `s_` show, `g_` grant, `i_` invite, `jr_` join request, `et_` enrolment token, `l_` lease.

### C1. Access token (spec 7.3)

Compact JWS. Header `{"alg":"ES256","typ":"at+jwt","kid":"<kid>"}`. Claims, exactly these:

| Claim | Machine token | Person token (format only; first issued in phase 3) |
|---|---|---|
| `iss` | `https://manage.corevideo.io` | same |
| `sub` | machine id `m_…` | person id `p_…` |
| `org` | org id | org id |
| `kind` | `"machine"` | `"person"` |
| `product` | `"pro"` \| `"edge"` \| `"volt-server"` | array of the membership's products, e.g. `["pro","volt"]` |
| `roles` | `[]` | `[org_role]` plus `crew_role` when set, e.g. `["admin","td"]` |
| `shows` | `[show_id]` if the machine is attached to a show, else `"*"` | membership allow-list array, or `"*"` |
| `cnf` | `{"jkt":"<RFC 7638 SHA-256 thumbprint of the machine P-256 key>"}` | absent |
| `iat`, `exp` | `exp = iat + 3600` | same |
| `jti` | 22-char random (128 bits) | same |

There is no `aud`: one token works for questions, tally and remote (spec 5). A verifier must reject a token with `typ` ≠ `at+jwt`, an unknown `kid`, an `alg` other than `ES256`, `exp` ≤ now − 60 s, `iat` > now + 60 s, or `kind: "machine"` without `cnf.jkt`.

### C2. Lease (spec 8.1)

Compact JWS. Header `{"alg":"ES256","typ":"cvp-lease+jwt","kid":"<kid>"}`. Claims:
`{"iss","lid","org","machine","product","jkt","issued","renew_after","expires","kind"}`, where `product` ∈ `pro|edge|volt-server` and `kind` ∈ `venue|cloud`.
- venue: `renew_after = issued + 86400`, `expires = issued + 1209600` (14 d)
- cloud: `renew_after = issued + 3600`, `expires = issued + 21600` (6 h)

The app verifies the lease against the keys bundled in the build plus the cached JWKS, using its own clock and no network. It checks `expires` > now and that `jkt` is the thumbprint of its own key. The `typ` values keep the two kinds apart: a lease is never accepted as an access token, and an access token is never accepted as a lease.

### C3. Machine keys and DPoP (spec 7.2, 7.3 "proof of possession")

Machine key: **ECDSA P-256** (`ES256`). Windows CNG with DPAPI, macOS Keychain and the Secure Enclave all hold it natively. This is a call (spec section 14, planning calls). Every machine request carries `DPoP: <jwt>` per RFC 9449:
- header `{"typ":"dpop+jwt","alg":"ES256","jwk":{"kty":"EC","crv":"P-256","x","y"}}`, with no `d`
- claims `{"jti" (16-128 chars), "htm" (method), "htu" ("https://manage.corevideo.io" + path, no query), "iat", "ath"}`. `ath` = base64url(SHA-256(access token)) and is required whenever an access token is sent.
- the platform accepts `|iat − now| ≤ 300 s` and remembers `jti` for 602 s, twice the skew plus 2 s (table `dpop_jtis`). A reused `jti` → `401 {"error":"invalid_dpop_proof"}`.
- the thumbprint of `jwk` must equal the machine's stored `jkt` (or the device code's / the token's `cnf.jkt`).
- every 401 for DPoP carries a `Date` header.
- authenticated machine calls send `Authorization: DPoP <access_token>` plus the `DPoP` proof.

Services in phase 3 check signature, `exp`, `org`, `shows`, and for machine tokens `cnf.jkt` against the DPoP proof's `htm`, `htu` (their own host) and `ath`. Their `jti` replay cache is best effort, per isolate.

### C4. JWKS and signing keys (spec 11 "Keys")

`SIGNING_KEYS` (Worker secret, JSON):
```json
{"active":"2026-12-a1","keys":[
  {"kid":"2026-12-a1","private":{"kty":"EC","crv":"P-256","x":"…","y":"…","d":"…"}},
  {"kid":"2026-06-z9","public":{"kty":"EC","crv":"P-256","x":"…","y":"…"},"retire_after":"2027-01-10T00:00:00Z"}]}
```
`GET /.well-known/jwks.json` publishes `{"keys":[{"kty":"EC","crv":"P-256","x","y","kid","alg":"ES256","use":"sig"}]}` for every key whose `retire_after` is absent or in the future, with `cache-control: public, max-age=300`. Rotation: add a new key and make it `active`. Move the old key to `public` with `retire_after` ≥ now + 15 days (the longest lease, 14 d, plus one access-token lifetime, rounded up). `scripts/keygen.mjs` prints a new key entry. If `SIGNING_KEYS` is missing or invalid, every issuing route answers `503 {"error":"not-configured"}` and the JWKS answers 503. Never fall back to anything else.

### C5. Revocation list (spec 7.4)

Reached only through the Service Binding, on the RPC entrypoint `PlatformRpc` (`revocations()` and `jwks()`). There is no public route. Shape:
`{"v":1,"generated_at":"<rfc3339>","window_s":3600,"machines":[{"id":"m_…","revoked_at":"…"}],"jtis":[{"jti":"…","exp":"…"}]}`.
An entry is listed for 3600 s after revocation. Phase 1 writes machine entries (sign-out, release, refresh reuse, org suspension). `jtis` is always present and empty in phase 1; phase 3 person tokens use it. Consumers poll every 60 s and keep the last list if a fetch fails.

### C6. Errors and auth kinds

JSON errors: `{"error":"<code>"}`. The OAuth-shaped endpoints (`/api/device/token`, `/api/machine/token`, `/api/machine/enrol`) use RFC 6749/8628 codes. Auth kinds in the route registry:
`public`, `session` (cookie), `session-csrf` (cookie + Origin + CSRF), `org-member` / `org-admin` / `org-owner` (session-csrf for POST; current org taken from the session), `platform-admin`, `licence-granter`, `dpop` (proof only), `machine` (DPoP access token + proof). 401 = not signed in, 403 = role missing inside your scope, 404 = not yours or not there, 409 = state conflict, 429 = rate limited (with `retry-after`), 503 = not configured.

### C7. Routes

Body fields marked `?` are optional. `products` ⊆ `["pro","edge","volt"]`. `org_role` ∈ `owner|admin|member`. `crew_role` ∈ `td|a1|a2|gfx|producer` or null. `shows` is an array of show ids, or null for every show.

| # | Method + path | Auth | Request | 2xx response | Errors |
|---|---|---|---|---|---|
| R1 | `GET /.well-known/jwks.json` | public | | 200 JWKS (C4) | 503 not-configured |
| R2 | `GET /healthz` | public | | 200 `{ok:true}` | |
| R3 | `GET /`, `/privacy`, `/terms`, `/welcome`, `/activate`, `/invite` (the token is in the URL fragment, read by the page and posted to R11), `/org`, `/platform` | public (pages redirect to sign-in when needed) | | 200 HTML | |
| R4 | `GET /auth/:provider/login?next=` | public | provider `google`\|`microsoft` | 302 to the IdP, sets `__Host-cvm_login` | 404, 429, 503 |
| R5 | `GET /auth/:provider/callback` | login cookie | `code`, `state` | 303 to `next`, or `/welcome` when the person has no org | 400 page, 403 page (person suspended), 429 |
| R6 | `POST /auth/logout` | session-csrf (form) | `csrf` | 303 `/` | 401 (no session), 403 csrf/bad-origin, 429 |
| R7 | `GET /api/me` | session | | `{person:{id,email,email_verified,name}, platform_roles, orgs:[{id,name,org_role}], current_org, acting, join_requests:[{id,org_name,status}], csrf}` (`orgs` = active memberships in active orgs; `join_requests` = the caller's own, newest first, max 50; `email_verified` is true only for a Google email with `email_verified`, never for Microsoft) | 401 |
| R8 | `POST /api/session/org` | session-csrf | `{org_id}` | `{current_org}` (ends acting; active membership in an active org only) | 400 bad-json, 404, 429 |
| R9 | `POST /api/onboarding/orgs` | session-csrf | `{name}` (1-80 chars, trimmed, no control characters) | 201 `{org:{id,name}}` (the session moves to the new org) | 400 bad-json\|bad-name, 409 too-many-orgs (20 owned), 429 |
| R10 | `POST /api/onboarding/join` | session-csrf | `{code}` (case-insensitive; spaces and dashes ignored) | 201 `{request:{id,org_name,status:"pending"}}` | 404 unknown-code (also a malformed body or a suspended org's code), 409 already-member\|already-requested, 429 (every call counts) |
| R11 | `POST /api/invites/accept` | session-csrf | `{token}` | `{org:{id,name}}` (idempotent for the same person; the session moves to the org) | 404 invite-invalid (unknown, used by another, revoked, expired, org suspended, created by the caller, an owner invite whose creator is no longer an active owner, or a malformed body), 409 already-member (invite stays open), 429 |
| R12 | `GET /api/org` | org-member | | `{org:{id,name,status,founding}, me:{org_role,crew_role,products,shows}, join_code? (admins and owners, XXXXX-XXXXX; never while acting), seats:{pro:{purchased,granted,in_use,available}, edge:{…}, volt:{on}}}` | 401, 404 |
| R13 | `POST /api/org` | org-admin | `{name}` | `{org:{id,name,status,founding}}` | 400 bad-json\|bad-name |
| R14 | `POST /api/org/join-code/rotate` | org-admin | | `{join_code}` (the old code stops working at once; `null` while acting, so support never sees a code) | |
| R15 | `GET /api/org/people` | org-admin | | `{people:[{person_id,email,email_verified,name,org_role,crew_role,products,shows,status,last_sign_in_at}]}` | |
| R16 | `POST /api/org/people/:person_id` | org-admin (owner to grant `owner` or to change an owner) | any of `{org_role,crew_role,products,shows,status:"active"\|"suspended"}`, at least one (`shows` ids must be shows in this org, else 400 bad-shows; also R19, R22) | `{person}` (R15 shape; suspending, or demoting below the role an open invite needs, revokes that person's open invites in the org, as R17 does) | 400 bad-json\|nothing-to-change\|bad-org-role\|bad-crew-role\|bad-products\|bad-shows\|bad-status, 403 owner-only, 404, 409 last-owner\|self (also any change to your own membership while acting)\|conflict |
| R17 | `POST /api/org/people/:person_id/remove` | org-admin (owner to remove an owner) | | `{removed:true}` (the person's open invites in the org are revoked in the same change) | 403 owner-only, 404, 409 last-owner\|self (also while acting)\|conflict |
| R18 | `GET /api/org/invites` | org-admin | | `{invites:[{id,email,org_role,crew_role,products,shows,expires_at,used_at,revoked_at}]}` (newest first) | |
| R19 | `POST /api/org/invites` | org-admin | `{email?,org_role,crew_role?,products,shows?}` | 201 `{invite, url}` (url `https://manage.corevideo.io/invite#<token>`: the token is in the fragment, so it never reaches the server, its logs or a Referer; 192-bit token, 14 d) | 400 bad-json\|bad-email\|bad-org-role\|bad-crew-role\|bad-products\|bad-shows, 403 owner-only (inviting an owner) |
| R20 | `POST /api/org/invites/:id/revoke` | org-admin | | `{revoked:true}` (idempotent) | 404, 409 already-used |
| R21 | `GET /api/org/join-requests` | org-admin | | `{requests:[{id,person:{id,email,email_verified,name},created_at,status}]}` (pending first, then newest; an unverified email is a claim only, see "Sign-in and sessions") | |
| R22 | `POST /api/org/join-requests/:id/approve` | org-admin (owner to approve as `owner`) | `{org_role,crew_role?,products,shows?}` | `{membership}` (R15 shape) | 400, 403 owner-only, 404, 409 self (your own request)\|not-pending\|already-member (the person already has a membership in the org; the request stays pending, nothing changes or is audited) |
| R23 | `POST /api/org/join-requests/:id/decline` | org-admin | | `{declined:true}` | 404, 409 not-pending |
| R24 | `GET /api/org/shows` | org-member (allow-listed shows only; owners and admins see all) | | `{shows:[{id,name,slug,mukana_event,archived,machines:[{id,name}]}]}` (oldest first, archived shows included and flagged; `machines` is `[]` until machines land, Task 7) | |
| R25 | `POST /api/org/shows` | org-admin | `{name,slug,mukana_event?}` (name 1-80 chars, trimmed, no control characters; slug `^[a-z0-9](?:[a-z0-9]\|-(?!-)){1,46}[a-z0-9]$` (3-48 chars, no leading or trailing hyphen, no `--`), not a reserved word, unique across the platform and not held by another org; mukana_event `[A-Za-z0-9_-]{1,64}` or null) | 201 `{show}` (R24 shape) | 400 bad-json\|bad-name\|bad-slug\|bad-mukana-event, 403 admin-only, 409 slug-taken\|show-limit (200 shows per org, archived included) |
| R26 | `POST /api/org/shows/:id` | org-admin | any of `{name,slug,mukana_event,archived}` (archived boolean), at least one | `{show}` (a re-slug holds the old slug for this org for 90 days) | 400 bad-json\|nothing-to-change\|bad-name\|bad-slug\|bad-mukana-event\|bad-archived, 404, 409 slug-taken |
| R27 | `GET /api/org/machines` | org-admin | | `{machines:[{id,name,product,os,kind,status,show_id,signed_in_by,last_seen_at,lease:{expires,renew_after}\|null}]}` | |
| R28 | `POST /api/org/machines/:id` | org-admin | any of `{name,kind,show_id}` (applies at next token/lease) | `{machine}` | 404 |
| R29 | `POST /api/org/machines/:id/release` | org-admin | | `{released:true}` (frees the seat now; spec 7.2) | 404 |
| R30 | `GET /api/org/enrolment-tokens` | org-admin | | `{tokens:[{id,product,show_id,expires_at,max_uses,uses,revoked_at,note}]}` | |
| R31 | `POST /api/org/enrolment-tokens` | org-admin | `{product,show_id?,expires_in_hours (1-2160),max_uses (1-1000),note?}` | 201 `{id, token}` (`cve_…`, shown once) | 400, 404 show |
| R32 | `POST /api/org/enrolment-tokens/:id/revoke` | org-admin | | `{revoked:true}` | 404 |
| R33 | `GET /api/org/audit?before=&limit=` | org-admin | `before` = a row id (exclusive), `limit` 1-200 (default 50) | `{entries:[{id,at,actor_kind,actor:{id,label},action,target,outcome}], next_before}` (newest first; `next_before` is the last entry's id when the page is full, else null) | 400 bad-query |
| R34 | `POST /api/activate/lookup` | session-csrf | `{user_code}` (case-insensitive; spaces and dashes ignored) | `{request:{product,machine_name,os,kind,expires_at}, org:{id,name,seats:{in_use,available}, holders?:[{id,name,os,last_seen_at,lease_expires}] (org admins only)}, can_approve, reason?}` (org = the session's current org) | 404 unknown-code, 410 expired, 429 |
| R35 | `POST /api/activate/approve` | session-csrf + current org member with the product | `{user_code, show_id?}` | `{machine:{id,name}}` (seat taken here, see Task 8) | 403 no-product-access, 404, 409 no-free-seats, 410 expired |
| R36 | `POST /api/activate/deny` | session-csrf | `{user_code}` | `{denied:true}` | 404, 410 |
| R37 | `POST /api/device/code` | dpop (binds the key) | `{product, machine:{name (1-80), os (1-40), kind_hint:"venue"\|"cloud"\|null}}` | `{device_code, user_code:"XXXX-XXXX", verification_uri:"https://manage.corevideo.io/activate", verification_uri_complete:"…/activate?code=XXXX-XXXX", expires_in:900, interval:5}` | 400 invalid_request, 401 invalid_dpop_proof, 429 |
| R38 | `POST /api/device/token` | dpop (same key) | `{grant_type:"urn:ietf:params:oauth:grant-type:device_code", device_code}` | MachineGrant | 400 authorization_pending\|slow_down\|access_denied\|expired_token\|invalid_grant, 401 invalid_dpop_proof |
| R39 | `POST /api/machine/enrol` | dpop (binds the key) | `{enrolment_token, machine:{name,os,kind_hint}}` | MachineGrant (product from the token) | 401 invalid_grant, 409 no-free-seats, 429 |
| R40 | `POST /api/machine/token` | dpop (machine key) | `{grant_type:"refresh_token", refresh_token}` | `{access_token, token_type:"DPoP", expires_in:3600, refresh_token}` | 400 invalid_grant, 401 invalid_dpop_proof, 403 machine-revoked\|org-suspended |
| R41 | `POST /api/machine/lease` | machine | `{}` | `{lease, renew_after, expires}` | 401, 403 machine-revoked\|org-suspended, 409 no-free-seats\|seats-over-limit |
| R42 | `POST /api/machine/sign-out` | machine | | 204 | 401 |
| R43 | `GET /api/machine/me` | machine | | `{machine:{id,name,product,kind,show:{id,name,slug}\|null}, org:{id,name}, lease:{expires,renew_after}\|null}` | 401, 403 |
| R44 | `GET /api/platform/orgs` | platform-admin | | `{orgs:[{id,name,status,founding,members,seats}]}` (`members` = active memberships; `seats` R12 shape; oldest first, max 1000) | 403 platform-admin-only |
| R45 | `POST /api/platform/act-as` | platform-admin | `{org_id}` | `{current_org, acting:true}` (role `admin` in that org, never `owner`) | 403 platform-admin-only, 404 (unknown, malformed or suspended org; also a malformed body) |
| R46 | `POST /api/platform/act-as/stop` | platform-admin | | `{acting:false}` (the session then has no current org; a no-op when not acting) | 403 platform-admin-only |
| R47 | `POST /api/platform/orgs/:id/status` | platform-admin | `{status:"active"\|"suspended"}` | `{org:{id,name,status,founding}}` (idempotent; suspending revokes its machines' refresh, from Task 7) | 400 bad-json\|bad-status, 403 platform-admin-only, 404 |
| R48 | `GET /api/platform/grants?org_id=` | platform-admin | | `{grants:[…]}` | 403 |
| R49 | `POST /api/platform/grants` | licence-granter | `{org_id, product, quantity, ends_at?, note}` **or** `{email, new_org_name, product, quantity, ends_at?, note}` | 201 `{grant, invite_url?}` | 400, 403, 404 |
| R50 | `POST /api/platform/grants/:id/end` | licence-granter | `{ends_at?}` (default now) | `{grant}` | 403, 404 |

MachineGrant = `{machine_id, org:{id,name}, show:{id,name,slug}|null, kind, access_token, token_type:"DPoP", expires_in:3600, refresh_token, lease}`. `refresh_token` is opaque (`cvr_` + 43 chars), stored only as SHA-256, and rotated on every use. It dies after 90 days unused.

Rate limits (Workers Rate Limiting, period 60 s): `AUTH_LIMITER` 20/IP on R4-R6; `DEVICE_LIMITER` 10/IP on R37, 30/device-code on R38 (plus `slow_down` when polled faster than `interval`); `ACTIVATE_LIMITER` 10/person and 30/IP on R34-R36; `JOIN_LIMITER` 10/person on R10; `ADMIN_LIMITER` 60/person on every other session POST; `MACHINE_LIMITER` 30/machine on R40-R43 and 10/IP on R39.

---

### Task 1: Scaffold, schema, route registry, isolation harness

**Files:**
- Create: `package.json`, `package-lock.json`, `tsconfig.json`, `test/tsconfig.json`, `vitest.config.ts`, `wrangler.jsonc`, `worker-configuration.d.ts` (`npm run types`), `.dev.vars.example`, `.gitignore`, `README.md`
- Create: `src/index.ts` (fetch → `dispatch`, `scheduled` stub, re-export `PlatformRpc` placeholder), `src/router.ts`, `src/env.d.ts`
- Create (lifted, unchanged apart from imports): `src/lib/crypto.ts` (from the gateway's `crypto.ts`, plus `newId`), `src/lib/http.ts` (from `http.ts`; CSP `connect-src 'self'`, `form-action 'self'` kept)
- Create: `src/lib/audit.ts`, `src/lib/db.ts`, `src/lib/ratelimit.ts`
- Create: `migrations/0001_core.sql` (orgs, people, sign_ins, memberships, platform_roles, sessions, login_states, audit)
- Create: `test/setup.ts` (applies D1 migrations), `test/helpers.ts` (`mg(path, init)` like the gateway's `gw`, origin `https://manage.test`), `test/world.ts`, `test/isolation.test.ts`, `test/router.test.ts`
- Create: `docs/reference/platform-api.md` (the Contract section above, verbatim, plus a "Status: not deployed" line)
- Modify: `.github/workflows/ci.yml` (job `platform`, a copy of the gateway's `remote-gateway` job with `working-directory: services/platform`)
- Modify: `docs/reference/production-endpoints.md` (row: `manage.corevideo.io`, Worker `corevideo-platform`, `services/platform/`, "not deployed; no build points at it")

**Interfaces:**
- Produces, `src/router.ts`:
  - `type AuthKind = "public"|"session"|"session-csrf"|"org-member"|"org-admin"|"org-owner"|"platform-admin"|"licence-granter"|"dpop"|"machine"`
  - `type RouteDef = { id: string; method: "GET"|"POST"; pattern: string; auth: AuthKind; handler: Handler }` where `pattern` uses `:name` segments and `id` is the Contract row (`"R12"`)
  - `type Ctx = { req: Request; env: Env; url: URL; params: Record<string,string>; now: number; session?: SessionCtx; org?: OrgCtx; machine?: MachineCtx }` (the context types are filled by Tasks 3, 4, 7)
  - `export const ROUTES: RouteDef[]`; `export function register(defs: RouteDef[]): void`; `export async function dispatch(req: Request, env: Env, ectx: ExecutionContext): Promise<Response>`. Anything unmatched → static asset or 404 `{"error":"not-found"}`. Every response passes `withSecurityHeaders`. `now = Date.now()` is read once here.
  - `export function authGuard(kind: AuthKind): (ctx: Ctx) => Promise<Response | null>`, a stub table that later tasks fill in. An auth kind with no guard yet throws at registration (fail loud, never open).
- Produces, `src/lib/crypto.ts`: lifted exports plus `newId(prefix: "o"|"p"|"m"|"s"|"g"|"i"|"jr"|"et"|"l"): string`.
- Produces, `src/lib/audit.ts`: `type AuditActor = { kind: "person"|"machine"|"platform"|"system"; id: string|null; label: string|null }`; `audit(db: D1Database, e: { at: number; org_id: string|null; actor: AuditActor; action: string; target?: string|null; outcome?: "ok"|"denied"|"failed"; detail?: string|null }): D1PreparedStatement` (returned so callers batch it with their write).
- Produces, `src/lib/ratelimit.ts`: `overLimit(limiter: RateLimit|undefined, key: string): Promise<boolean>` (lifted; an unbound limiter is not limited in tests only when `env.TEST_NO_LIMITS === "1"`, otherwise unbound = limited).
- Produces, `test/world.ts`: `buildWorld(): Promise<World>`. `World = { a: OrgFixture; b: OrgFixture }`, and each `OrgFixture` has `{org_id, owner, admin, member: Actor, ids: Record<string,string>}`, where `Actor = { person_id, cookie, csrf }`. Later tasks add fields (shows, machines, invites, grants…) by extending `OrgFixture` and `buildWorld`.
- Produces, `test/isolation.test.ts`: `ISOLATION_CASES: Record<string /*route id*/, (w: World) => Attempt[] | "public" | "self-only">`. `Attempt = { as: Actor|MachineActor; method; path; body?; expect: 403|404; mustNotLeak: string[] }`. `"self-only"` marks routes with no org or resource input; their case still checks that they act only on the caller.
- wrangler.jsonc: `name: "corevideo-platform"`, `main: "src/index.ts"`, `compatibility_date: "2026-12-18"`, `compatibility_flags: ["nodejs_compat"]`, `routes: [{pattern:"manage.corevideo.io", custom_domain:true}]`, `workers_dev:false`, `preview_urls:false`, `assets {directory:"./public", binding:"ASSETS", run_worker_first:true}`, `d1_databases: [{binding:"DB", database_name:"corevideo-platform", database_id:"00000000-0000-0000-0000-000000000000", migrations_dir:"migrations"}]` (placeholder id filled in Task 14), `vars {PUBLIC_ORIGIN:"https://manage.corevideo.io", ISSUER:"https://manage.corevideo.io"}`, ratelimits namespace ids `4201`-`4206` as in Contract, `observability {enabled:true, head_sampling_rate:1, redact_query_string:true}`, `secrets.required: ["SESSION_KEY","SIGNING_KEYS","GOOGLE_CLIENT_SECRET","MICROSOFT_CLIENT_SECRET"]`, `triggers.crons: ["*/15 * * * *"]`. Dev port **8788** (`wrangler dev --ip localhost --port 8788`), so it never clashes with the gateway on 8787.

- [ ] **Step 1: Write the failing tests** (`test/router.test.ts`, `test/isolation.test.ts`):

```ts
it('healthz answers with security headers', ...)          // GET /healthz → 200 {ok:true}; CSP has frame-ancestors 'none', HSTS, nosniff
it('unknown paths are 404 not-found JSON', ...)          // GET /api/nope, POST /api/org/zzz → 404 {error:'not-found'}
it('migrations applied: every tenant table has org_id', async () => {
  // PRAGMA table_info for each table in TENANT_TABLES (exported from src/lib/db.ts) includes org_id NOT NULL
});
it('every non-public route has an isolation case', () => {
  for (const r of ROUTES) expect(ISOLATION_CASES[r.id], r.id).toBeDefined();
});
it('every isolation case names a registered route', ...) // no stale ids
it('isolation: org B cannot reach org A', async () => {
  // for every case/attempt: status === attempt.expect; body text contains none of attempt.mustNotLeak
});
```

`ROUTES` holds `R2 GET /healthz` (public) only. `R1`/`R3` are added by the tasks that build them.

- [ ] **Step 2: Run to verify they fail**

Run: `cd services/platform && npm ci && npx vitest run`
Expected: FAIL (modules missing).

- [ ] **Step 3: Implement** the files listed. Lift `crypto.ts`/`http.ts` from the gateway at commit `afc10543` with `git -C D:\dev\cvp-remote-gateway-repo show afc10543:services/remote-gateway/src/crypto.ts`. `migrations/0001_core.sql` holds: `orgs(id PK, name, status CHECK in ('active','suspended'), founding INTEGER DEFAULT 0, join_code UNIQUE, created_at, created_by)`, `people(id PK, email, name, status, created_at, last_sign_in_at)`, `sign_ins(provider, subject, person_id, email, email_verified, created_at, PRIMARY KEY(provider, subject))`, `memberships(org_id, person_id, org_role, crew_role, products TEXT JSON, shows TEXT JSON NULL, status, created_at, created_by, PRIMARY KEY(org_id, person_id))`, `platform_roles(person_id, role CHECK in ('platform_admin','licence_granter'), PRIMARY KEY(person_id, role))`, `sessions(id_hash PK, person_id, current_org NULL, acting INTEGER DEFAULT 0, csrf, created_at, last_seen_at, expires_at)`, `login_states(state_hash PK, provider, verifier, nonce, return_to, expires_at)`, `audit(id INTEGER PK AUTOINCREMENT, at, org_id NULL, actor_kind, actor_id, actor_label, action, target, outcome, detail)` with an index on `(org_id, id)`. `TENANT_TABLES` = `["memberships"]` now; each later migration adds its tables to the list.

- [ ] **Step 4: Run the suite, typecheck, types check, dry run**

Run: `npm test && npm run typecheck && npx wrangler types --strict-vars=false --check && npx wrangler deploy --dry-run --outdir dist`
Expected: all PASS; the dry run lists `DB`, the six limiters and the vars.

- [ ] **Step 5: README** (what it is, "Status: not deployed", run locally on `http://localhost:8788`, tests, layout, link to `docs/reference/platform-api.md`), and **commit**

```bash
git add services/platform .github/workflows/ci.yml docs/reference/platform-api.md docs/reference/production-endpoints.md
git commit -m "feat(platform): scaffold manage.corevideo.io Worker, D1 schema, route registry, isolation harness"
```

### Task 2: Signing keys, JWS, access tokens, leases, DPoP, JWKS

**Files:**
- Create: `src/verify/jwk.ts`, `src/verify/jws.ts`, `src/verify/accessToken.ts`, `src/verify/lease.ts`, `src/verify/dpop.ts`, `src/verify/index.ts`. These import nothing outside `src/verify/`.
- Create: `src/tokens/keys.ts`, `src/tokens/sign.ts`, `src/tokens/issue.ts`, `src/tokens/jwksRoute.ts`
- Create: `migrations/0002_dpop.sql` (`dpop_jtis(jti PK, expires_at)`)
- Create: `scripts/keygen.mjs`
- Create: `test/tokens.test.ts`, `test/dpop.test.ts`, `test/machineKey.ts` (test helper: P-256 key pair, `proof(method, url, {ath?, iat?, jti?})`)
- Modify: `vitest.config.ts` (test `SIGNING_KEYS` with two generated keys, one retired-in-future and one retired-in-past, generated at config load with `node:crypto`), `docs/reference/platform-api.md` (C1-C4 marked implemented)

**Interfaces:**
- Produces, `src/verify/` (the phase 2/3 contract in code):
  - `type Jwks = { keys: { kty:"EC"; crv:"P-256"; x:string; y:string; kid:string; alg:"ES256"; use:"sig" }[] }`
  - `type AccessClaims = { iss; sub; org; kind:"person"|"machine"; product: string|string[]; roles: string[]; shows: string[]|"*"; cnf?: {jkt:string}; iat:number; exp:number; jti:string }`
  - `type LeaseClaims = { iss; lid; org; machine; product:"pro"|"edge"|"volt-server"; jkt; issued:number; renew_after:number; expires:number; kind:"venue"|"cloud" }`
  - `class TokenError extends Error { reason: "malformed"|"bad-alg"|"wrong-type"|"unknown-kid"|"bad-signature"|"expired"|"iat-in-future"|"bad-iss"|"bad-claims"|"wrong-machine" }`
  - `verifyAccessToken(jwt: string, o: { jwks: Jwks; issuer: string; nowS: number }): Promise<AccessClaims>`
  - `verifyLease(jws: string, o: { jwks: Jwks; issuer: string; nowS: number; jkt: string }): Promise<LeaseClaims>`
  - `jwkThumbprint(jwk: {kty:"EC";crv:"P-256";x:string;y:string}): Promise<string>` (RFC 7638)
  - `verifyDpop(proof: string, o: { method: string; htu: string; nowS: number; accessToken?: string; expectedJkt?: string; maxSkewS?: number /*default 300*/ }): Promise<{ jkt: string; jti: string; jwk: JsonWebKey; iat: number }>`. It throws `DpopError(reason)` and does no replay check; the caller does that.
- Produces, `src/tokens/`:
  - `loadSigningKeys(env: Env): Promise<SigningKeys | null>` (null when missing or invalid); `SigningKeys = { activeKid: string; sign(payload: object, typ: "at+jwt"|"cvp-lease+jwt"): Promise<string>; jwks(nowMs: number): Jwks }`
  - `ACCESS_TTL_S = 3600`, `LEASE = { venue: { renewAfterS: 86_400, ttlS: 1_209_600 }, cloud: { renewAfterS: 3_600, ttlS: 21_600 } }`
  - `issueMachineAccessToken(keys, m: { machine_id; org_id; product; shows: string[]|"*"; jkt }, nowS): Promise<{ token: string; jti: string; exp: number }>`
  - `issuePersonAccessToken(keys, p: { person_id; org_id; products: string[]; roles: string[]; shows: string[]|"*" }, nowS)` (used only by tests in phase 1)
  - `signLease(keys, l: Omit<LeaseClaims,"iss">): Promise<string>`
  - `checkDpop(ctx: Ctx, o: { accessToken?: string; expectedJkt?: string }): Promise<{ jkt; jwk } | Response>`, which runs `verifyDpop`, then inserts the `jti` into `dpop_jtis` (`INSERT … ON CONFLICT DO NOTHING`, 0 rows changed = replay). It returns `401 {"error":"invalid_dpop_proof"}` with a `Date` header on any failure.
- Registers `R1`; isolation case `"public"`.

- [ ] **Step 1: Write the failing tests**

```ts
// tokens.test.ts
it('jwks lists active and not-yet-retired keys only, cacheable', ...) // 2 keys; past-retired kid absent; kty EC crv P-256 alg ES256; no 'd'; cache-control public, max-age=300
it('jwks and issuing are 503 not-configured without SIGNING_KEYS', ...) // env override with SIGNING_KEYS='' and with '{"active":"x","keys":[]}'
it('machine access token has exactly the spec 7.3 claims', async () => {
  // keys of payload sorted === ['cnf','exp','iat','iss','jti','kind','org','product','roles','shows','sub']
  // header {alg:'ES256', typ:'at+jwt', kid: active}; exp - iat === 3600; iss 'https://manage.corevideo.io'; cnf.jkt === thumbprint
});
it('person access token has no cnf and product is an array', ...)
it('verifyAccessToken rejects: tampered payload, unknown kid, alg none, alg HS256, typ cvp-lease+jwt, exp past by 61 s, iat 61 s in future, machine without cnf', ...)
it('verifyAccessToken accepts exp 59 s past (skew)', ...)
it('lease claims and lifetimes', ...) // venue: expires-issued === 1209600, renew_after-issued === 86400; cloud: 21600 / 3600; header typ 'cvp-lease+jwt'
it('verifyLease rejects another machine key (wrong-machine), an access token (wrong-type), and expires <= now', ...)
it('a lease signed by a retired-but-listed key still verifies; removed key → unknown-kid', ...)
it('rfc 7638 thumbprint matches the RFC 7638 section 3.1 style vector computed with node:crypto', ...)
// dpop.test.ts
it('valid proof returns the jkt', ...)
it('dpop iat skew: 300 s accepted, 301 s rejected', ...)  // both directions
it('rejects: wrong htm, wrong htu, query string in htu, missing ath with access token, wrong ath, jwk with d, alg ES384, typ jwt, bad signature', ...)
it('checkDpop refuses a replayed jti with 401 invalid_dpop_proof and a Date header', ...)
```

- [ ] **Step 2: Run to verify they fail**

Run: `npx vitest run test/tokens.test.ts test/dpop.test.ts`
Expected: FAIL (modules missing).

- [ ] **Step 3: Implement** with WebCrypto only (`{name:"ECDSA", namedCurve:"P-256"}` with `hash:"SHA-256"`, for platform signing and DPoP alike). ES256 signatures are raw `r||s` (64 bytes); reject any other length. Parse the JSON header and payload strictly (objects only), as the gateway's `decodeJson` does. `scripts/keygen.mjs` prints one `{"kid":"YYYY-MM-xxxx","private":{…}}` entry to stdout and nothing else, so it can be piped to `wrangler secret put` after editing.

- [ ] **Step 4: Run the suite and typecheck**

Run: `npm test && npm run typecheck`
Expected: all PASS.

- [ ] **Step 5: Commit**

```bash
git add services/platform docs/reference/platform-api.md
git commit -m "feat(platform): ES256 signing keys, JWKS, access token, lease and DPoP formats with verifiers"
```

### Task 3: Google + Microsoft sign-in, sessions, founding organisation

**Files:**
- Create (lifted and generalised from the gateway's `oidc.ts`): `src/auth/oidc.ts`, `src/auth/providers.ts`
- Create: `src/auth/session.ts`, `src/auth/routes.ts`, `src/auth/people.ts`, `src/auth/bootstrap.ts`
- Create: `test/fakeIdp.ts` (the gateway's `FakeGoogle` generalised into `FakeIdp` for both providers), `test/auth.test.ts`
- Modify: `test/world.ts` (actors now sign in through `FakeIdp`), `test/isolation.test.ts` (cases for R4-R8), `.dev.vars.example`, `vitest.config.ts` (test client ids and secrets, `BOOTSTRAP_OWNER_EMAIL`), `wrangler.jsonc` (vars `GOOGLE_CLIENT_ID`, `MICROSOFT_CLIENT_ID`), `README.md`

**Interfaces:**
- Produces, `src/auth/providers.ts`: `type ProviderId = "google"|"microsoft"`; `PROVIDERS: Record<ProviderId, { authUrl; tokenUrl; jwksUrl; checkIssuer(iss: string, claims): boolean; subject(claims): string; email(claims): { email: string; verified: boolean } }>`.
  - Google: the lifted URLs; issuer `https://accounts.google.com` or `accounts.google.com`; subject = `sub`; verified = `email_verified === true || "true"`.
  - Microsoft: `https://login.microsoftonline.com/common/oauth2/v2.0/authorize`, `…/common/oauth2/v2.0/token`, `…/common/discovery/v2.0/keys`. Issuer must equal `https://login.microsoftonline.com/${claims.tid}/v2.0` (tid a GUID). Subject = `${tid}:${oid}`. Email = `email ?? preferred_username`, with `verified: false` always. Scopes `openid email profile`, `prompt=select_account`.
- Produces, `src/auth/oidc.ts`: `authorizationUrl(p: ProviderId, o: { clientId; redirectUri; state; nonce; challenge })`, `exchangeCode(p, o)`, `verifyIdToken(p, idToken, { clientId; nonce; nowMs? }): Promise<{ subject; email; emailVerified; name }>`, `clearJwksCache()`. The JWKS cache is per provider.
- Produces, `src/auth/people.ts`: `resolvePerson(db, id: { provider; subject; email; emailVerified; name }, now): Promise<{ person_id: string; created: boolean } | { denied: "suspended" }>`. It matches on `(provider, subject)` and otherwise creates a new person. It never matches on email.
- Produces, `src/auth/bootstrap.ts`: `maybeBootstrap(db, env, person_id, id, now): Promise<boolean>`. Conditions: the provider is Google, the email is verified, the email is in `BOOTSTRAP_OWNER_EMAIL` (lower-cased, trimmed, a single address), and nobody holds `licence_granter` yet. When all hold, one `db.batch` creates org "CoreVideo" with `founding = 1`, an owner membership with products `["pro","edge","volt"]`, and platform roles `platform_admin` + `licence_granter`, plus audit `org.bootstrap`. Grants are not created here: the owner sets the open-ended grant in Task 6/12.
- Produces, `src/auth/session.ts`: `SessionCtx = { hash; person: {id,email,name}; csrf; current_org: string|null; acting: boolean; platform_roles: string[] }`; `getSession(ctx)`; `createSession(db, env, person_id, now): Promise<{ cookie: string }>`; `endSession`; guards `session`, `session-csrf`. Lifted constants: `SESSION_IDLE_MS = 12*3600_000`, `SESSION_ABSOLUTE_MS = 7*24*3600_000`, `LOGIN_TTL_MS = 10*60_000`.
- Registers R4-R8. R5 redirects to `/welcome` when the person has no active membership, otherwise to the safe `next` (same-origin path only, lifted `safeNext`). It sets `current_org` to the most recently used active membership.
- Audit: `sign-in` ok/denied/failed (reason), `sign-out`, `person.create`, `org.bootstrap`.

- [ ] **Step 1: Write the failing tests** (`test/auth.test.ts`; port the gateway's `auth.test.ts` cases for state, PKCE, nonce, `iss`/`aud`/`exp`/`iat`, cookie flags, CSRF and logout to both providers with `describe.each(['google','microsoft'])`):

```ts
it('login redirects to the provider with PKCE S256, state, nonce and the registered redirect', ...)
  // redirect_uri === `${ORIGIN}/auth/${p}/callback`; a Host header cannot change it
it('callback creates a new person and lands on /welcome', ...)
it('second sign-in with the same subject is the same person; same email different subject is a different person', ...)
it('microsoft issuer must match the token tid', ...)  // iss for another tid → failed, audit outcome 'failed' reason 'bad-iss'
it('microsoft subject is tid:oid', ...)
it('bootstrap: verified google BOOTSTRAP_OWNER_EMAIL creates the founding org once', async () => {
  // org founding=1, membership owner, platform_roles ['licence_granter','platform_admin'], audit 'org.bootstrap'
  // a second bootstrap-email google account (different sub) signs in → no second founding org, no roles
});
it('microsoft email never matches bootstrap', ...)    // microsoft account with email === BOOTSTRAP_OWNER_EMAIL → ordinary person, no roles
it('google unverified email never matches bootstrap', ...)
it('suspended person is refused with the denied page and no session', ...)
it('/api/me requires a session and returns csrf, orgs and platform roles', ...)
it('POST /api/session/org to an org the person is not in is 404 and leaves current_org unchanged', ...)
it('logout needs same Origin and csrf, deletes the session', ...)
it('state cookie mismatch, replayed state and expired state all fail without a session', ...)
```

Isolation cases: R7 `"self-only"` (A's cookie never shows B's orgs); R8 B's admin → `{org_id: A}` → 404, `mustNotLeak: [A org name]`.

- [ ] **Step 2: Run to verify they fail**

Run: `npx vitest run test/auth.test.ts test/isolation.test.ts`
Expected: FAIL.

- [ ] **Step 3: Implement** by lifting `login`/`callback`/`logout`/`currentSession` from the gateway's `index.ts` and replacing the Directory with D1 statements. `OAUTH_ORIGINS = ["https://manage.corevideo.io", "http://localhost:8788"]`. Cookies: `__Host-cvm_session`, `__Host-cvm_login`.

- [ ] **Step 4: Run the suite and typecheck**

Run: `npm test && npm run typecheck`
Expected: all PASS.

- [ ] **Step 5: Commit**

```bash
git add services/platform
git commit -m "feat(platform): Google and Microsoft sign-in, sessions, founding organisation bootstrap"
```

### Task 4: Organisations, memberships, onboarding

**Files:**
- Create: `migrations/0003_onboarding.sql` (`invites(id PK, org_id NULL, email NULL, token_hash UNIQUE, org_role, crew_role, products, shows, new_org_name NULL, grant_id NULL, expires_at, used_at, used_by, revoked_at, created_by, created_at)`, `join_requests(id PK, org_id, person_id, status CHECK in ('pending','approved','declined'), created_at, decided_by, decided_at)` with a partial unique index on `(org_id, person_id) WHERE status='pending'`)
- Create: `src/orgs/orgs.ts`, `src/orgs/memberships.ts`, `src/orgs/invites.ts`, `src/orgs/joinRequests.ts`, `src/orgs/routes.ts`, `src/orgs/guards.ts`
- Create: `test/orgs.test.ts`, `test/onboarding.test.ts`
- Modify: `test/world.ts` (each org gets an invite, a join code and a pending join request), `test/isolation.test.ts` (R9-R23), `src/lib/db.ts` (`TENANT_TABLES` += `join_requests`; `invites` has a nullable `org_id`, which is checked separately)

**Interfaces:**
- Produces, `src/orgs/guards.ts`: `OrgCtx = { id; name; status; founding: boolean; role: "owner"|"admin"|"member"; crew_role; products: string[]; shows: string[]|null; acting: boolean }`. Guards `org-member`, `org-admin` and `org-owner` resolve `session.current_org` → the active membership in an active org (or `acting` for platform admins, Task 5). When there is none: clear `current_org` and return 404.
- Produces, `src/orgs/orgs.ts`: `createOrg(db, person_id, name, now): Promise<{ id; name }>` (owner membership, all products, a fresh join code, audit `org.create`); `JOIN_CODE_ALPHABET = "BCDFGHJKLMNPQRSTVWXZ23456789"`; `newJoinCode(): string` (10 chars shown as `XXXXX-XXXXX`); `normaliseCode(s: string): string` (upper-case; spaces and dashes removed).
- Produces, `src/orgs/memberships.ts`: `addMembership(db, m, actor, now)`, `updateMembership(db, org: OrgCtx, actor, person_id, patch, now)`, `removeMembership(…)`. Rules:
  - only an owner can grant `owner` or change or remove an owner (403 owner-only)
  - the last active owner cannot be demoted, suspended or removed (409 last-owner)
  - you cannot suspend or remove yourself (409 self)
  - suspending deletes the person's sessions whose `current_org` is this org. The person's other sessions keep working and lose this org on their next request.
- Produces, `src/orgs/invites.ts`: `createInvite(db, org, actor, input, now): Promise<{ invite; token }>` (192-bit token, `INVITE_TTL_MS = 14*24*3600_000`); `acceptInvite(db, token, person, now): Promise<{ org_id } | null>`. Acceptance is single use: `UPDATE … SET used_at=?, used_by=? WHERE token_hash=? AND used_at IS NULL AND revoked_at IS NULL AND expires_at>?`. When 0 rows change and `used_by` is this person, return the same org (idempotent). Otherwise return null → 404 invite-invalid. A `new_org_name` invite (from a grant, Task 6) creates the org in the same batch. `applyEmailInvites(db, person, emailVerified, now)` runs after sign-in and accepts open org invites whose `email` equals the verified email. Microsoft emails are never verified.
- Produces, `src/orgs/joinRequests.ts`: `requestJoin(db, person, code, now)`, `approve(db, org, actor, id, membership, now)`, `decline(…)`.
- Registers R9-R23. R12 seat numbers come from `seatSummary` (Task 6). Until Task 6 lands, R12 returns zeros from a stub in `src/platform/seats.ts` that Task 6 replaces.
- Audit: `org.create`, `org.rename`, `org.join-code.rotate`, `membership.add|update|suspend|remove`, `invite.create|revoke|accept`, `join-request.create|approve|decline`.

- [ ] **Step 1: Write the failing tests**

```ts
it('create org: creator is owner, org has a join code, seats are zero', ...)  // R12 seats.pro.available === 0
it('join by code: request is pending, person has no org access until approved', ...) // GET /api/org → 404 (no current org)
it('join code is case- and dash-insensitive', ...)    // 'bcdfg hjklm' matches 'BCDFG-HJKLM'
it('unknown join code is 404 and rate limited after 10 per minute', ...)
it('rotating the join code invalidates the old one', ...)
it('approve sets the role the admin picks; decline leaves no membership', ...)
it('invite link joins at once with the invited membership', ...)
it('invite is single use: a second person gets 404, the same person gets the same org', ...)
it('expired and revoked invites are 404', ...)
it('google verified email auto-accepts an open email invite at sign-in', ...)
it('microsoft email never auto-accepts an email invite', ...)
it('admin cannot make an owner; owner can', ...)
it('last owner cannot be demoted, suspended or removed; nobody can suspend themselves', ...)
it('suspended membership loses the org on the next request', async () => {
  // member has orgs A and C; owner of A suspends them; member's next GET /api/org with current A → 404,
  // /api/me shows current_org null; POST /api/session/org {C} → 200 and GET /api/org → C
});
it('member cannot call admin routes (403), outsider gets 404', ...)
it('a person can create a second org from the switcher', ...)
```

Isolation cases: for each of R12-R23, B's owner (current org B) targets A's ids (person, invite, join request) → 404, `mustNotLeak` = A's names, emails and join code. R10 with A's join code from B is allowed by design: it creates a pending request and leaks only A's name, the purpose of a join code. Record it as `"self-only"` with a comment.

- [ ] **Step 2: Run to verify they fail**

Run: `npx vitest run test/orgs.test.ts test/onboarding.test.ts test/isolation.test.ts`
Expected: FAIL.

- [ ] **Step 3: Implement** the files listed. Every SQL statement touching `memberships`, `join_requests` or org-owned `invites` has `org_id = ?` bound from `OrgCtx.id`.

- [ ] **Step 4: Run the suite and typecheck**

Run: `npm test && npm run typecheck`
Expected: all PASS.

- [ ] **Step 5: Commit**

```bash
git add services/platform docs/reference/platform-api.md
git commit -m "feat(platform): organisations, memberships, invites, join codes and requests"
```

### Task 5: Shows, audit view, platform admin

**Files:**
- Create: `migrations/0004_shows.sql` (`shows(id PK, org_id, name, slug UNIQUE, mukana_event NULL, archived INTEGER DEFAULT 0, created_at, created_by)`)
- Create: `src/shows/shows.ts`, `src/shows/routes.ts`, `src/platform/admin.ts`, `src/platform/routes.ts`, `src/orgs/auditRoute.ts`
- Create: `test/shows.test.ts`, `test/platformAdmin.test.ts`
- Modify: `src/orgs/guards.ts` (acting mode), `test/world.ts` (a show per org; a platform admin who is not a granter, inserted directly), `test/isolation.test.ts` (R24-R26, R33, R44-R47), `src/lib/db.ts` (`TENANT_TABLES` += `shows`)

**Interfaces:**
- Produces, `src/shows/shows.ts`: `SLUG_RE = /^[a-z0-9-]{3,48}$/`; `listShows(db, org: OrgCtx)`. It filters by `org.shows` unless the role is owner or admin. Membership `shows` is the crew allow-list; a show has no list of its own. `createShow`, `updateShow` and `showInOrg(db, org_id, show_id): Promise<ShowRow|null>`, used by Tasks 7 and 9.
- Produces, `src/platform/admin.ts`: `actAs(db, session, org_id, now)` sets `sessions.current_org` and `acting = 1`, audit `platform.act-as` with `org_id` = target. In acting mode, `OrgCtx.role = "admin"` (never `owner`) with `acting: true`, and every write the guard lets through adds an audit row with `actor.kind = "platform"`. `setOrgStatus(db, actor, org_id, status, now)`: suspending runs `revokeOrgMachines` (Task 7 provides it; until then a no-op stub with a test marked `it.todo` that Task 7 turns on).
- Registers R24-R26, R33, R44-R47. `GET /api/org/audit` is scoped by `org_id`. `GET /api/platform/orgs` uses `seatSummary` (Task 6 stub).
- Audit: `show.create|update|archive`, `platform.act-as|act-as.stop`, `org.suspend|activate`.

- [ ] **Step 1: Write the failing tests**

```ts
it('admin creates a show; slug is unique across all orgs (409 slug-taken)', ...)
it('member sees only allow-listed shows; admin sees all', ...)
it('slug rules: lower-case, 3-48, [a-z0-9-]', ...)
it('org audit lists only this org, newest first, paged by before', ...)
it('platform admin can list orgs and act as one; every acting write is audited as platform', ...)
it('acting platform admin is admin, not owner, in the org', ...) // cannot make an owner → 403 owner-only
it('non-platform-admin gets 403 on /api/platform/*', ...)
it('suspended org: members get 404 on org routes', ...)
```

Isolation cases: R24 B member → A's shows are never listed. R26 B admin → A's show id → 404. R33 → no A rows. R44-R47 for an org owner without platform roles → 403.

- [ ] **Step 2: Run to verify they fail**, `npx vitest run test/shows.test.ts test/platformAdmin.test.ts test/isolation.test.ts`. Expected: FAIL.

- [ ] **Step 3: Implement** the files listed.

- [ ] **Step 4: Run the suite and typecheck**, `npm test && npm run typecheck`. Expected: all PASS.

- [ ] **Step 5: Commit**

```bash
git add services/platform docs/reference/platform-api.md
git commit -m "feat(platform): shows, org audit view, platform admin act-as and org status"
```

### Task 6: Grants and seat pools

**Files:**
- Create: `migrations/0005_grants.sql` (`grants(id PK, org_id NULL, invite_id NULL, product CHECK in ('pro','edge','volt'), quantity INTEGER CHECK (quantity BETWEEN 1 AND 1000), starts_at, ends_at NULL, note, created_by, created_at)`)
- Create: `src/platform/grants.ts`, `src/platform/seats.ts` (replaces the stub), `test/grants.test.ts`
- Modify: `src/platform/routes.ts` (R48-R50), `src/orgs/invites.ts` (a `new_org_name` invite attaches its pending grants to the new org in the same batch), `test/world.ts` (org A has `pro` 2 and `edge` 1 granted; org B has `pro` 1), `test/isolation.test.ts`

**Interfaces:**
- Produces, `src/platform/seats.ts`:
  - `SEAT_PRODUCTS = ["pro","edge"] as const`; `productForMachine = { pro:"pro", edge:"edge", "volt-server":"volt" }`
  - `grantedSql(product)`, the shared SQL fragment `COALESCE((SELECT SUM(quantity) FROM grants WHERE org_id = :org AND product = :product AND starts_at <= :now AND (ends_at IS NULL OR ends_at > :now)),0)`. Task 8 uses it inside its conditional insert. Phase 4 adds `purchased` to this one fragment.
  - `seatSummary(db, org_id, now): Promise<{ pro: Pool; edge: Pool; volt: { on: boolean } }>`, where `Pool = { purchased: 0; granted: number; in_use: number; available: number }` and `available = purchased + granted − in_use`, floored at 0. `in_use` counts live leases (Task 8; 0 until the `leases` table exists, guarded by a table check).
- Produces, `src/platform/grants.ts`: `createGrant(db, actor, input, now): Promise<{ grant; invite_url?: string }>`. With `org_id`, the org must exist (404). With `email` + `new_org_name`, it creates a `new_org_name` invite (role owner, all products) and a grant with `org_id NULL, invite_id` set. For `volt`, `quantity` must be 1. `endGrant(db, actor, id, ends_at, now)`. Grants are never deleted.
- Guard `licence-granter`: the session person holds `licence_granter`. `platform_admin` alone → 403.
- Audit: `grant.create`, `grant.end` (detail `{product, quantity, ends_at}`; never the invite token).

- [ ] **Step 1: Write the failing tests**

```ts
it('only licence_granter creates or ends grants; platform_admin alone gets 403', ...)
it('grant to an org raises available seats; an ended grant stops counting at ends_at', ...)
it('free grants stack: two grants of 2 and 3 → granted 5', ...)
it('grant with a future starts_at does not count yet', ...)
it('grant to a new email: first sign-in via the invite creates the org with the seats on it', async () => {
  // invite_url accepted by a fresh google person → org named new_org_name, person owner,
  // GET /api/org seats.pro.granted === quantity, no /welcome choice shown (R5 redirects to '/')
});
it('the same grant invite accepted twice never creates two orgs', ...)
it('pending grant ignores a microsoft sign-in with the same email', ...) // only the link works
it('volt grant quantity must be 1; volt.on reflects an active volt grant', ...)
it('ending a grant never touches machines (no lease changes)', ...) // spec 8.4
```

Isolation cases: R48-R50 for an org owner of B → 403. R12 seats in B never reflect A's grants.

- [ ] **Step 2: Run to verify they fail**, `npx vitest run test/grants.test.ts test/isolation.test.ts`. Expected: FAIL.

- [ ] **Step 3: Implement** the files listed.

- [ ] **Step 4: Run the suite and typecheck**, `npm test && npm run typecheck`. Expected: all PASS.

- [ ] **Step 5: Commit**

```bash
git add services/platform docs/reference/platform-api.md
git commit -m "feat(platform): owner-only licence grants and seat pools"
```

### Task 7: Machines: device sign-in, refresh credentials, machine access tokens

**Files:**
- Create: `migrations/0006_machines.sql`:
  - `machines(id PK, org_id, product, name, os, kind CHECK in ('venue','cloud'), jkt, public_jwk, show_id NULL, signed_in_by, status CHECK in ('pending','active','signed_out','released','revoked','abandoned'), created_at, last_seen_at)`
  - `device_codes(device_code_hash PK, user_code UNIQUE, product, machine_name, os, kind_hint, jkt, public_jwk, status CHECK in ('pending','approved','denied','consumed'), org_id NULL, show_id NULL, machine_id NULL, approved_by NULL, interval_s, last_poll_at NULL, expires_at, created_at)`
  - `refresh_credentials(id PK, machine_id, org_id, family_id, token_hash UNIQUE, created_at, used_at NULL, successor_id NULL, expires_at, revoked_at NULL)`
  - `revocations(kind CHECK in ('machine','jti'), value, org_id, revoked_at, expires_at, PRIMARY KEY(kind, value))`
- Create: `src/machines/device.ts`, `src/machines/machines.ts`, `src/machines/refresh.ts`, `src/machines/guard.ts`, `src/machines/routes.ts`, `src/activate/routes.ts`
- Create: `test/device.test.ts`, `test/refresh.test.ts`
- Modify: `src/platform/admin.ts` (real `revokeOrgMachines`; turn the Task 5 `it.todo` on), `test/world.ts` (each org gets a signed-in `pro` machine with key, refresh and access token: `MachineActor = { machine_id, key, access, refresh }`), `test/isolation.test.ts` (R34-R38, R40, R43), `src/lib/db.ts` (`TENANT_TABLES` += `machines`, `refresh_credentials`)

**Interfaces:**
- Produces, `src/machines/device.ts`:
  - `DEVICE_CODE_TTL_S = 900`, `POLL_INTERVAL_S = 5`, `USER_CODE_ALPHABET = "BCDFGHJKLMNPQRSTVWXZ"` (8 chars, shown `XXXX-XXXX`)
  - `startDevice(db, input, jwk, jkt, now)`
  - `lookup(db, user_code, org: OrgCtx|null, now)`
  - `approve(db, org: OrgCtx, person, user_code, show_id|null, now): Promise<{ machine_id } | { error: "no-product-access"|"no-free-seats"|"expired"|"not-found" }>`. It creates the machine with `status 'pending'` and takes the seat through `takeSeat` (Task 8) with `expiresAtCap = device code expiry`. Until Task 8 lands, `takeSeat` and `renewLease` come from `src/leases/leases.ts` as stubs (`takeSeat` always succeeds; `renewLease` signs a lease without counting seats), and Task 8 replaces them with the real versions behind the same signatures.
  - `deny(…)`
  - `pollToken(db, keys, device_code, jkt, now): Promise<MachineGrant | { error: RFC8628Error }>`. It enforces `slow_down` (poll sooner than `interval_s` → `interval_s += 5`, error `slow_down`), checks `jkt` against the code's (mismatch → 401 invalid_dpop_proof), and on approved: machine `active`, then `renewLease` (Task 8) for the full lifetime, refresh credential, access token, status `consumed`, all in one batch. A consumed code → `invalid_grant`.
- Approval eligibility: an active member of the current org whose `products` includes `productForMachine[product]`. `show_id` must pass `showInOrg` and the member's allow-list.
- Produces, `src/machines/refresh.ts`: `REFRESH_IDLE_TTL_MS = 90*24*3600_000`, `REUSE_GRACE_MS = 120_000`; `issueRefresh(db, machine, family_id|null, now): Promise<string /* cvr_… */>`; `rotate(db, token, jkt, now): Promise<{ machine; refresh: string } | { error: "invalid_grant"|"machine-revoked"|"org-suspended" }>`. Rules:
  - unknown or expired token → invalid_grant
  - `jkt` ≠ the machine's → invalid_dpop_proof
  - used token whose successor is unused and `now − used_at ≤ 120 s` → treated as a retry: the successor is revoked and a new successor issued
  - any other used token → **reuse**: revoke the family, set the machine `revoked`, add a `revocations` row (`kind 'machine'`, `expires_at = now + 3600 s`), audit `machine.refresh-reuse`, return invalid_grant
  - machine status not `active` → machine-revoked
  - org suspended → org-suspended
- Produces, `src/machines/machines.ts`: `revokeMachine(db, org_id, machine_id, status: "signed_out"|"released"|"revoked", actor, now)` releases the lease (Task 8 hook), revokes the refresh family, writes the `revocations` row and audits. `revokeOrgMachines(db, org_id, actor, now)` does the same for every active machine of the org.
- Produces, `src/machines/guard.ts`: guard `machine` → `MachineCtx = { machine_id; org_id; product; jkt; shows: string[]|"*" }`. It runs `verifyAccessToken` with our own JWKS, then `checkDpop({accessToken, expectedJkt: cnf.jkt})`, then requires that the machine is `active`, the machine id is not in `revocations`, and the org is active. It updates `last_seen_at` at most once per 5 min. Guard `dpop` → `checkDpop` only.
- Registers R34-R38, R40, R43. R40 returns a new access token whose `shows` follow the machine's current `show_id`.
- Audit: `machine.device-code` (no codes), `machine.approve|deny`, `machine.sign-in`, `machine.refresh-reuse`, `machine.revoke`.

- [ ] **Step 1: Write the failing tests**

```ts
it('device code: shape, 900 s, interval 5, user code XXXX-XXXX from the RFC 8628 alphabet', ...)
it('device code requires a DPoP proof and binds its key', ...)          // no proof → 401 invalid_dpop_proof
it('poll before approval is authorization_pending; polling faster than interval is slow_down and raises interval by 5', ...)
it('lookup normalises the user code (lower-case, spaces, dashes)', ...)
it('approve needs product access in the current org (403 no-product-access)', ...)
it('approve with a show from another org is 404', ...)
it('deny → access_denied; expired → expired_token; consumed → invalid_grant', ...)
it('token poll with a different key is 401 invalid_dpop_proof and does not consume the code', ...)
it('approved poll returns a MachineGrant whose access token and lease name this key', async () => {
  // verifyAccessToken: kind 'machine', org, product 'pro', cnf.jkt === thumbprint(key), exp-iat 3600
  // verifyLease(lease, {jkt}) ok; kind from kind_hint ('venue' default when null)
});
it('a copied access token fails with another key (DPoP jkt mismatch → 401)', ...)
it('a copied refresh credential fails with another key', ...)
it('refresh rotates: old credential is spent, new one works', ...)
it('retry within 120 s of rotation is not reuse', ...)            // machine stays active
it('reuse after the successor was used revokes the machine', ...) // status revoked; revocations row; next /api/machine/me → 403 machine-revoked
it('refresh unused for 90 days is invalid_grant', ...)            // call rotate() with now + 90 d + 1 ms
it('suspending the org (R47) revokes its machines', ...)          // Task 5 todo now live
it('dpop failure responses carry a Date header', ...)
```

Isolation cases: R34-R36 with B's session on A's user code → 404, and no A org data in the lookup (`org` is always the caller's current org). R43 and R40 with B's machine credentials never return A data. A's refresh credential presented with B's machine key → 401. R38 with A's device code from B's key → 401.

- [ ] **Step 2: Run to verify they fail**, `npx vitest run test/device.test.ts test/refresh.test.ts test/isolation.test.ts`. Expected: FAIL.

- [ ] **Step 3: Implement** the files listed. Device codes and refresh credentials are random 256-bit values stored only as SHA-256 hex. User codes are compared after `normaliseCode`.

- [ ] **Step 4: Run the suite and typecheck**, `npm test && npm run typecheck`. Expected: all PASS.

- [ ] **Step 5: Commit**

```bash
git add services/platform docs/reference/platform-api.md
git commit -m "feat(platform): device sign-in with DPoP key binding, rotating refresh credentials, machine tokens"
```

### Task 8: Leases: take, renew, sign-out, release seat

**Files:**
- Create: `migrations/0007_leases.sql` (`leases(machine_id PK, lid, org_id, product, kind, issued_at, renew_after, expires_at, released_at NULL)` with an index on `(org_id, product, expires_at)`)
- Create: `src/leases/leases.ts`, `src/leases/routes.ts`, `test/leases.test.ts`
- Modify: `src/machines/device.ts` (real `takeSeat`), `src/machines/machines.ts` (release hook), `src/platform/seats.ts` (`in_use` from `leases`), `src/orgs/routes.ts` (R27-R29), `test/isolation.test.ts` (R27-R29, R41, R42), `src/lib/db.ts` (`TENANT_TABLES` += `leases`)

**Interfaces:**
- Produces, `src/leases/leases.ts`:
  - `takeSeat(db, m: { machine_id; org_id; product; kind }, now, expiresAtCap?: number): Promise<boolean>`
  - `renewLease(db, keys, machine: MachineRow, now): Promise<{ lease: string; renew_after: number; expires: number } | { error: "no-free-seats"|"seats-over-limit" }>`
  - `releaseLease(db, machine_id, now)`
- Seat rule (spec 8.1, 8.3, 8.4) as one atomic statement per take or renew. `volt-server` skips the count but requires `volt.on`.

```sql
-- take or renew: upsert this machine's lease only if the OTHER live leases for (org, product) < available
INSERT INTO leases (machine_id, lid, org_id, product, kind, issued_at, renew_after, expires_at, released_at)
SELECT :machine, :lid, :org, :product, :kind, :now, :renew_after, :expires, NULL
WHERE (SELECT COUNT(*) FROM leases
       WHERE org_id = :org AND product = :product AND released_at IS NULL
         AND expires_at > :now AND machine_id <> :machine)
      < (/* grantedSql(product) from Task 6 */)
ON CONFLICT(machine_id) DO UPDATE SET lid=excluded.lid, kind=excluded.kind, issued_at=excluded.issued_at,
  renew_after=excluded.renew_after, expires_at=excluded.expires_at, released_at=NULL;
-- 0 rows changed → refused. Error: 'seats-over-limit' if this machine still holds a live lease, else 'no-free-seats'.
```

  So when seats drop below use, **no** machine of that product renews until an admin releases enough machines. Their leases run out naturally and nobody is kicked (spec 8.4).
- `kind` comes from `machines.kind` at each renewal (an admin change via R28 applies at the next renewal).
- R41: `renewLease` for the guard's machine. It never shortens a live lease when refused. R42: `revokeMachine(…, "signed_out")` → 204. R29: `revokeMachine(…, "released")`.
- R27 lists machines with `lease = {expires, renew_after}` while live.
- Audit: `lease.take`, `lease.release`, `lease.refused` (with reason). Renewals are not audited: hourly cloud renewals would flood the log, and a renewal is not a seat change.

- [ ] **Step 1: Write the failing tests**

```ts
it('approval takes a seat; in_use and available follow', ...)          // org A pro 2: after one approve, in_use 1 available 1
it('no free seat: approve is 409 no-free-seats; lookup shows holders to admins only', ...)
it('concurrent takes on the last seat: exactly one wins', async () => {
  // org with pro 1; two device codes approved via Promise.all → one 200, one 409; in_use === 1
});
it('venue lease renews for 14 days, cloud for 6 h', ...)   // expires - issued === 1209600 / 21600
it('admin kind change applies at next renewal', ...)
it('expired lease frees the seat without any call', ...)     // takeSeat for another machine at now + 6 h + 1 s (cloud) → true
it('seat count below use: nobody renews, nobody is kicked', async () => {
  // pro 2 with 2 live; end one grant → both renewals 409 seats-over-limit; their old leases still verify until expires;
  // admin releases one → the other renews 200
});
it('sign-out frees the seat at once and kills refresh', ...) // 204; in_use drops; refresh → invalid_grant; revocations row
it('release seat (admin) does the same for a gone machine', ...)
it('released machine cannot renew (403 machine-revoked) and its old lease is not extended', ...)
it('volt-server takes no seat but needs volt on', ...)
it('device code that expires unconsumed holds no seat after expiry', ...) // pending lease capped at code expiry
```

Isolation cases: R28/R29 B admin → A's machine id → 404 (and A's lease unchanged). R41/R42 with B's machine never touch A's leases. R27 lists only B's machines.

- [ ] **Step 2: Run to verify they fail**, `npx vitest run test/leases.test.ts test/isolation.test.ts`. Expected: FAIL.

- [ ] **Step 3: Implement** the files listed. Use the statement above with D1 `prepare().bind()` (named parameters as `?N`). The lease JWS is signed *after* the row is written, with the row's `lid`, `issued`, `renew_after` and `expires`.

- [ ] **Step 4: Run the suite and typecheck**, `npm test && npm run typecheck`. Expected: all PASS.

- [ ] **Step 5: Commit**

```bash
git add services/platform docs/reference/platform-api.md
git commit -m "feat(platform): leases with atomic seat counting, renewal, sign-out and release seat"
```

### Task 9: Enrolment tokens, revocation list RPC, sweeps

**Files:**
- Create: `migrations/0008_enrolment.sql` (`enrolment_tokens(id PK, org_id, token_hash UNIQUE, product, show_id NULL, expires_at, max_uses, uses DEFAULT 0, note, created_by, created_at, revoked_at NULL)`)
- Create: `src/machines/enrolment.ts`, `src/revocations.ts`, `src/rpc.ts`, `src/sweep.ts`, `test/enrolment.test.ts`, `test/revocations.test.ts`
- Modify: `src/index.ts` (`export { PlatformRpc } from "./rpc"`, `scheduled` → `sweep`), `src/orgs/routes.ts` (R30-R32), `src/machines/routes.ts` (R39), `test/isolation.test.ts`, `src/lib/db.ts` (`TENANT_TABLES` += `enrolment_tokens`), `vitest.config.ts` (a self service binding so tests can call the RPC entrypoint, if the plugin needs one)

**Interfaces:**
- Produces, `src/machines/enrolment.ts`: `createEnrolmentToken(db, org, actor, input, now): Promise<{ id; token /* cve_… 256-bit */ }>`; `enrol(db, keys, token, input, jwk, jkt, now): Promise<MachineGrant | { error: "invalid_grant"|"no-free-seats" }>`. The default kind is `cloud` unless `kind_hint === "venue"`. `signed_in_by = "et_…"`. A use is counted only when the seat was taken: take the seat first, then `UPDATE enrolment_tokens SET uses = uses + 1 WHERE id = ? AND uses < max_uses AND revoked_at IS NULL AND expires_at > ?`. When that changes 0 rows, release the lease, delete the pending machine and return invalid_grant.
- Produces, `src/revocations.ts`: `revocationList(db, now): Promise<RevocationList>` (C5 shape, entries with `expires_at > now`).
- Produces, `src/rpc.ts`: `export class PlatformRpc extends WorkerEntrypoint<Env> { revocations(): Promise<RevocationList>; jwks(): Promise<Jwks> }`. There is no HTTP route for either. Phase 3 binds `services: [{ binding: "PLATFORM", service: "corevideo-platform", entrypoint: "PlatformRpc" }]`.
- Produces, `src/sweep.ts`: `sweep(db, now)` deletes expired `login_states`, `dpop_jtis` and `revocations`, plus `device_codes` expired more than 1 day ago. It marks `pending` machines whose code expired as `abandoned`, and deletes `refresh_credentials` revoked or expired more than 30 days ago. It never touches `audit`, `grants` or live `leases`.
- Audit: `enrolment-token.create|revoke`, `machine.enrol` (with token id, never the token).

- [ ] **Step 1: Write the failing tests**

```ts
it('enrolment token is shown once; list never returns it', ...)
it('enrol: machine is cloud by default, takes a seat, gets a 6 h lease', ...)
it('enrol with an expired, revoked or used-up token is invalid_grant', ...)
it('concurrent enrolments respect seats and max_uses', async () => {
  // max_uses 2, seats 5: three parallel enrols → 2 ok, uses === 2
  // max_uses 5, 1 free seat: two parallel → 1 ok, uses === 1
});
it('enrolment token for a show of another org is 404 at creation', ...)
it('revocation list has signed-out, released and reuse-revoked machines for one hour, then drops them', ...)
it('PlatformRpc.revocations and jwks are not reachable over HTTP', ...) // GET /revocations, /api/revocations → 404
it('sweep removes expired rows and leaves audit, grants and live leases alone', ...)
```

Isolation cases: R30-R32 B admin → A's token id → 404. R39 enrolling with A's token from B's key works by design, because the token is the credential. Record it as `"self-only"` with a comment, and assert the machine lands in A and that B's seats are untouched.

- [ ] **Step 2: Run to verify they fail**, `npx vitest run test/enrolment.test.ts test/revocations.test.ts test/isolation.test.ts`. Expected: FAIL.

- [ ] **Step 3: Implement** the files listed.

- [ ] **Step 4: Run the suite, typecheck and dry run**, `npm test && npm run typecheck && npx wrangler deploy --dry-run --outdir dist`. Expected: all PASS; the dry run shows the cron trigger.

- [ ] **Step 5: Commit**

```bash
git add services/platform docs/reference/platform-api.md
git commit -m "feat(platform): enrolment tokens, revocation list over RPC, scheduled sweep"
```

### Task 10: Test device client and end-to-end test

**Files:**
- Create: `scripts/device-client.mjs` (Node 22, no dependencies). Commands:
  - `sign-in --base <url> --product pro --name <n> [--kind venue|cloud]` prints the user code and verification URI, polls, then saves `{key (JWK incl. d), machine_id, refresh, access, lease}` to a file under `--state <path>` (default `./.device-client.json`, git-ignored).
  - `lease` renews.
  - `check` verifies the saved lease **offline** against a JWKS fetched once and saved next to it (exit 0 valid, 2 invalid, and prints `expires`).
  - `sign-out`.
- Create: `test/e2e.test.ts`
- Modify: `README.md` ("Try a device sign-in locally"), `.gitignore`

**Interfaces:**
- Consumes: R1, R37, R38, R40-R42, and `verifyLease` from `src/verify/` (the script imports `../src/verify/index.ts` through Node's type stripping: `node --experimental-strip-types`, or a small copied JS build in `scripts/`. Pick whichever runs on Node 22 in CI without a build step.)

- [ ] **Step 1: Write the failing test** (`test/e2e.test.ts`, in the Workers runtime through `mg`, with the same calls the script makes):

```ts
it('device sign-in end to end: code → approve in browser session → token → lease verifies offline → renew → sign-out', ...)
it('a lease copied to another key fails verifyLease (wrong-machine)', ...)
it('lease keeps verifying with the platform unreachable (JWKS from cache only)', ...)
```

- [ ] **Step 2: Run to verify it fails**, `npx vitest run test/e2e.test.ts`. Expected: FAIL until the helpers exist.

- [ ] **Step 3: Implement** the script and the test.

- [ ] **Step 4: Run against a local Worker.** Run `npm run dev` with `.dev.vars` filled from `.dev.vars.example`, local D1 `npx wrangler d1 migrations apply corevideo-platform --local`, and real Google test credentials only when the owner has provided them (otherwise skip this manual step and rely on the e2e test). Then run `node scripts/device-client.mjs sign-in --base http://localhost:8788 --product pro --name test-box`, approve at `http://localhost:8788/activate`, and finish with `node scripts/device-client.mjs check`.
Expected: `lease valid, expires <date>`; `npm test` PASS.

- [ ] **Step 5: Commit**

```bash
git add services/platform
git commit -m "feat(platform): test device client and end-to-end device sign-in test"
```

### Task 11: Web UI: sign-in, welcome, activate, invite

Built by a subagent that loads the **impeccable** skill first (spec 12.1). Design review: a fresh subagent with impeccable, given the pages and spec 7.1/7.2, never the builder's notes.

**Files:**
- Create: `src/pages/layout.ts`, `src/pages/signIn.ts`, `src/pages/welcome.ts`, `src/pages/activate.ts`, `src/pages/invite.ts`, `src/pages/legal.ts` (privacy/terms, adapted from the gateway's `pages.ts`)
- Create: `public/manage.css`, `public/welcome.js`, `public/activate.js`, `public/invite.js`
- Create: `test/pages.test.ts`
- Modify: R3 page routes in the registry (`/`, `/privacy`, `/terms`, `/welcome`, `/activate`, `/invite`; Task 12 adds `/org`, `/platform`); `test/isolation.test.ts` (R3 `"public"`)

**Interfaces:**
- Consumes: R4-R11, R34-R36, R12 (seat state on activate).
- Pages: `/` signed out offers "Continue with Google" and "Continue with Microsoft" and nothing else. `/welcome` offers three choices: join with a code, an open invite (if any), or create an organisation, plus a waiting state for a pending join request. `/activate?code=` lets the person enter or confirm the code, shows the machine (name, OS, product, kind), switches org, picks a show optionally, and has Approve / Deny. With no free seat, Approve is disabled with "No free Pro seats in <org>". Admins also see the holders with Release, which calls R29 and refreshes. `/invite#<token>` reads the token from `location.hash` (never sent to the server), shows Accept and posts `{token}` to R11 (signed out → sign in, then back, keeping the fragment). Copy is plain and short. No mention of "native Zoom" anywhere.

- [ ] **Step 1: Write the failing tests** (`test/pages.test.ts`):

```ts
it('no page has an inline script; every script is same-origin', ...)   // as the gateway's test
it('signed-out / offers both providers and links /privacy and /terms', ...)
it('/welcome, /activate, /org redirect signed-out visitors to / with next', ...)
it('/activate?code= pre-fills the code; approve posts with x-csrf-token', ...) // static check of activate.js request shape
it('escapes org, machine and person names', ...)                      // name '<img src=x onerror=1>' rendered inert
```

- [ ] **Step 2: Run to verify they fail**, `npx vitest run test/pages.test.ts`. Expected: FAIL.

- [ ] **Step 3: Build the pages** with impeccable (load the skill first; plain HTML/CSS/JS, the CSP from `http.ts`, light and dark, keyboard and screen-reader usable, phone width). Run the a11y scan the owner's rules require (`chrome-devtools-mcp:a11y-debugging` or an axe run against `npm run dev`).

- [ ] **Step 4: Run the tests and the design review.** `npm test && npm run typecheck` PASS; the impeccable reviewer's findings are fixed or answered.

- [ ] **Step 5: Commit**

```bash
git add services/platform
git commit -m "feat(platform): sign-in, welcome, device activation and invite pages"
```

### Task 12: Web UI: organisation console, platform console

Same method as Task 11.

**Files:**
- Create: `src/pages/org.ts`, `src/pages/platform.ts`, `public/org.js`, `public/platform.js`
- Modify: `test/pages.test.ts`, the R3 registry entries (`/org`, `/platform`)

**Interfaces:**
- Consumes: R7, R8, R12-R33, R44-R50.
- `/org` has sections: Overview (seats per product, join code with Rotate for admins), People, Join requests, Invites (create shows the link once, with Copy), Shows, Machines (lease state, kind, show, Release), Enrolment tokens (create shows the token once), Audit. The organisation switcher sits in the header. Members see only Overview and Shows.
- `/platform` is visible only with platform roles. It has Organisations (status, seats, Act as) and Grants (create to org or to email, end). The grant form is hidden without `licence_granter`. An "Acting as <org>" banner with Stop shows on every page while acting.
- Every email the consoles show (People, Join requests, the header) renders `email_verified: false` visibly as unverified (for example a "not verified" tag beside the address), never like a verified one: a Microsoft address is only a claim (Review Focus 1, L2 review I1).

- [ ] **Step 1: Write the failing tests**

```ts
it('/org hides admin sections from members', ...)
it('/platform is 404 for people without platform roles', ...)        // the page, not just the API
it('grant form only renders for licence_granter', ...)
it('acting banner renders on /org while acting', ...)
```

- [ ] **Step 2: Run to verify they fail**, `npx vitest run test/pages.test.ts`. Expected: FAIL.

- [ ] **Step 3: Build the pages** with impeccable; run the a11y scan.

- [ ] **Step 4: Run the tests and the design review.** `npm test && npm run typecheck` PASS.

- [ ] **Step 5: Commit**

```bash
git add services/platform
git commit -m "feat(platform): organisation and platform consoles"
```

### Task 13: Whole-branch review

- [ ] **Step 1:** Confirm Fable is still the most capable model. Dispatch one fresh reviewer (`model: "fable"`) with spec sections 5-8, 11 and 12.1, this plan's Contract and Review Focus, and `git diff origin/main...feat/platform-core`. Use the attack brief from the Execution section and add: *check that every SQL statement on a table in `TENANT_TABLES` binds `org_id` from `OrgCtx`/`MachineCtx`, and that no route reads `org_id` from a body outside `/api/platform/*`.*
- [ ] **Step 2:** Fix each finding test-first in the task area it belongs to, or answer it in the PR with a reason. Re-run `npm test && npm run typecheck && npx wrangler deploy --dry-run --outdir dist`.
- [ ] **Step 3:** Open the PR (base `main`). The body has the task list, the isolation suite count (routes covered / routes registered, which must be equal), the owner steps from Task 14, and ends with `🤖 Generated with [Claude Code](https://claude.com/claude-code)`. CI job `platform` must be green.

### Task 14: Owner steps, deploy, phase-1 acceptance (native only, owner's yes)

Nothing in this task runs without the owner's explicit yes at the time it runs.

**Owner steps phase 1 waits on** (send them to the owner as one message when Task 13 is green):

1. **`corevideo.io` zone** on the same Cloudflare account as the Workers (production-endpoints checklist step 1). Without it, the custom domain cannot be created.
2. **Microsoft Entra app registration**, multi-tenant ("Accounts in any organizational directory and personal Microsoft accounts"), Web platform, redirect URIs `https://manage.corevideo.io/auth/microsoft/callback` and `http://localhost:8788/auth/microsoft/callback`, scopes `openid email profile`, a client secret (note its expiry), and publisher verification when available. The owner gives us the client id (it goes in `wrangler.jsonc` as `MICROSOFT_CLIENT_ID`) and enters the secret themselves.
3. **Google OAuth client:** on the existing "CoreVideo Remote web" client (project `corevideo-remote`), or a new "CoreVideo manage web" client in the same project (owner's choice), add the authorised origin `https://manage.corevideo.io` and the redirects `https://manage.corevideo.io/auth/google/callback` and `http://localhost:8788/auth/google/callback`. Branding home page `https://manage.corevideo.io`, privacy `/privacy`, terms `/terms`. While the consent screen is in Testing, add the two test people from step 7 as test users; publishing it is a spec 12.1 owner step that is required before outside testers sign in.
4. **Secrets** (each typed by the owner into `npx wrangler secret put <NAME>` in `services/platform`): `SESSION_KEY` (`openssl rand -base64 48`), `SIGNING_KEYS` (from `node scripts/keygen.mjs`, wrapped as `{"active":"<kid>","keys":[<entry>]}`), `GOOGLE_CLIENT_SECRET`, `MICROSOFT_CLIENT_SECRET`, `BOOTSTRAP_OWNER_EMAIL` (the owner's Google address).
5. **Yes to create the D1 database and deploy.**

- [ ] **Step 1: After the yes, create D1 and apply migrations:** `npx wrangler d1 create corevideo-platform`. Put the id in `wrangler.jsonc`, commit it on the PR branch, merge the PR, then run `npx wrangler d1 migrations apply corevideo-platform --remote` from merged `main`.
- [ ] **Step 2: Deploy** from merged `main`: `npx wrangler deploy --dry-run`, then `npx wrangler deploy` (plain deploy, not gradual).
- [ ] **Step 3: Verify in production**

```bash
curl -s -o /dev/null -w "%{http_code}\n" https://manage.corevideo.io/healthz                  # 200
curl -s https://manage.corevideo.io/.well-known/jwks.json                                     # one EC P-256 key, the active kid
curl -sI https://manage.corevideo.io/ | grep -i content-security-policy                       # present
curl -s -o /dev/null -w "%{http_code}\n" https://manage.corevideo.io/privacy                  # 200
curl -s -o /dev/null -w "%{http_code}\n" -X POST https://manage.corevideo.io/api/org          # 401 or 403, never 200
```

- [ ] **Step 4: Phase-1 acceptance with the owner** (spec section 12, row 1):
  1. The owner signs in with Google (bootstrap). The founding org exists, and `/platform` shows Grants.
  2. The owner creates a test org grant: either a grant to a new email (the invite link goes to tester 1) or a test org plus a grant of `pro` 2.
  3. A second person signs in (Microsoft preferred, so both providers are proven), enters the test org's join code, and the test org's owner approves.
  4. A third person signs in and creates their own org, which has 0 seats.
  5. `node scripts/device-client.mjs sign-in --base https://manage.corevideo.io --product pro --name accept-box`. A member of the test org approves at `/activate`. `check` prints a valid lease; `sign-out` frees the seat (visible in `/org` Machines).
  6. The isolation suite is green on the deployed commit (CI on `main`).
- [ ] **Step 5: Docs.** In `docs/reference/production-endpoints.md`, change the `manage.corevideo.io` row to "live (date)". In `services/platform/README.md`, change Status to deployed and keep the owner deploy steps. Update `CLAUDE.md` where it lists hosted services (memory rule: docs in the same change). Commit as a follow-up PR.
- [ ] **Step 6:** Tell the owner what is live, what stays for phase 2 (CVP sign-in and the launch gate, which bundles the JWKS published now), and remind them that `BOOTSTRAP_OWNER_EMAIL` can be deleted after first sign-in (`npx wrangler secret delete BOOTSTRAP_OWNER_EMAIL`). Bootstrap also refuses to run once a `licence_granter` exists.
