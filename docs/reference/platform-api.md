# CoreVideo platform API (manage.corevideo.io)

**Status: not deployed.** `manage.corevideo.io` does not answer yet; no build points at it. Source: [`services/platform/`](../../services/platform/).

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

**Implemented** (`services/platform/src/tokens/issue.ts` issues, `src/verify/accessToken.ts` verifies). The reference verifier is also strict about form: exactly three base64url segments (no padding, canonical), header members `alg`, `typ`, `kid` and nothing else (`crit`, `jwk`, `jku`... are refused), the key taken only from the JWKS by `kid` (a `kid` listed twice counts as unknown), a raw 64-byte `r||s` signature, integer `iat`/`exp` with `iat < exp ≤ iat + 3660` (the 3600 s lifetime plus the 60 s skew), `iss` equal to the issuer, `sub` prefixed `m_`/`p_` to match `kind`, `org` prefixed `o_`, `roles` empty on a machine token, `product` from the lists above, and no `cnf` on a person token. Error reasons: `malformed`, `bad-alg`, `wrong-type`, `unknown-kid`, `bad-signature`, `expired`, `iat-in-future`, `bad-iss`, `bad-claims`.

### C2. Lease (spec 8.1)

Compact JWS. Header `{"alg":"ES256","typ":"cvp-lease+jwt","kid":"<kid>"}`. Claims:
`{"iss","lid","org","machine","product","jkt","issued","renew_after","expires","kind"}`, where `product` ∈ `pro|edge|volt-server` and `kind` ∈ `venue|cloud`.
- venue: `renew_after = issued + 86400`, `expires = issued + 1209600` (14 d)
- cloud: `renew_after = issued + 3600`, `expires = issued + 21600` (6 h)

The app verifies the lease against the keys bundled in the build plus the cached JWKS, using its own clock and no network. It checks `expires` > now and that `jkt` is the thumbprint of its own key. The `typ` values keep the two kinds apart: a lease is never accepted as an access token, and an access token is never accepted as a lease.

**Implemented** (`signLease` in `src/tokens/issue.ts`; `src/verify/lease.ts`). `LEASE` (the per-kind lifetimes above) lives in `src/verify/lease.ts`; the issuer imports it and signs only `renew_after = issued + LEASE[kind].renewAfterS`, `expires = issued + LEASE[kind].ttlS` (anything else throws). The verifier caps the lifetime: it refuses (`bad-claims`) a lease with `expires − issued > LEASE[kind].ttlS` (14 d venue, 6 h cloud) or `renew_after` outside `(issued, expires]`, so a mis-issued long-lived lease never verifies. It also requires ids prefixed `l_`/`o_`/`m_`, and refuses a lease whose `jkt` is not the caller's own thumbprint with `wrong-machine`. It applies no skew to `expires` and does not check `issued` against the local clock (a machine whose clock runs behind still starts).

### C3. Machine keys and DPoP (spec 7.2, 7.3 "proof of possession")

Machine key: **ECDSA P-256** (`ES256`). Windows CNG with DPAPI, macOS Keychain and the Secure Enclave all hold it natively. This is a call (spec section 14, planning calls). Every machine request carries `DPoP: <jwt>` per RFC 9449:
- header `{"typ":"dpop+jwt","alg":"ES256","jwk":{"kty":"EC","crv":"P-256","x","y"}}`, with no `d`
- claims `{"jti" (16-128 chars), "htm" (method), "htu" ("https://manage.corevideo.io" + path, no query), "iat", "ath"}`. `ath` = base64url(SHA-256(access token)) and is required whenever an access token is sent.
- the platform accepts `|iat − now| ≤ 300 s` and remembers `jti` for 602 s, twice the skew plus 2 s (table `dpop_jtis`). A reused `jti` → `401 {"error":"invalid_dpop_proof"}`.
- the thumbprint of `jwk` must equal the machine's stored `jkt` (or the device code's / the token's `cnf.jkt`).
- every 401 for DPoP carries a `Date` header.
- authenticated machine calls send `Authorization: DPoP <access_token>` plus the `DPoP` proof.

**Implemented** (`src/verify/dpop.ts` `verifyDpop`, `src/tokens/checkDpop.ts` `checkDpop`). The proof header must hold exactly `typ`, `alg`, `jwk`, and the `jwk` exactly `kty`, `crv`, `x`, `y`. `htm` is compared exactly (case-sensitive). `htu` must carry no query, fragment, userinfo or whitespace; it is compared with `PUBLIC_ORIGIN` + request path after URL normalisation (host case, default port). `iat` must be an integer. Without an access token, `ath` is ignored. The platform stores `<jkt>.<jti>` (so one key cannot spend another key's `jti`) only after the proof verifies, with `INSERT … ON CONFLICT DO NOTHING`, for 602 s (2 × 300 s skew + 2 s, covering whole-second `iat` against a millisecond clock); the cron deletes rows past `expires_at`. The access token is read only from `Authorization: DPoP <token>` (`dpopAuthorization` in `src/lib/crypto.ts`, scheme name case-insensitive); a `Bearer` header is never read (RFC 9449 section 7.1). The 401 also carries `WWW-Authenticate: DPoP algs="ES256", error="invalid_dpop_proof"`.

Services in phase 3 check signature, `exp`, `org`, `shows`, and for machine tokens `cnf.jkt` against the DPoP proof's `htm`, `htu` (their own host) and `ath`. Their `jti` replay cache is best effort, per isolate.

### C4. JWKS and signing keys (spec 11 "Keys")

`SIGNING_KEYS` (Worker secret, JSON):
```json
{"active":"2026-12-a1","keys":[
  {"kid":"2026-12-a1","private":{"kty":"EC","crv":"P-256","x":"…","y":"…","d":"…"}},
  {"kid":"2026-06-z9","public":{"kty":"EC","crv":"P-256","x":"…","y":"…"},"retire_after":"2027-01-10T00:00:00Z"}]}
```
`GET /.well-known/jwks.json` publishes `{"keys":[{"kty":"EC","crv":"P-256","x","y","kid","alg":"ES256","use":"sig"}]}` for every key whose `retire_after` is absent or in the future, with `cache-control: public, max-age=300`. Rotation: add a new key and make it `active`. Move the old key to `public` with `retire_after` ≥ now + 15 days (the longest lease, 14 d, plus one access-token lifetime, rounded up). `scripts/keygen.mjs` prints a new key entry. If `SIGNING_KEYS` is missing or invalid, every issuing route answers `503 {"error":"not-configured"}` and the JWKS answers 503. Never fall back to anything else.

**Implemented** (R1 `src/tokens/jwksRoute.ts`, `src/tokens/keys.ts`, `scripts/keygen.mjs`). `SIGNING_KEYS` is invalid, as a whole, if it is not JSON, has a member other than those shown (at any level), has no keys or more than 16, repeats a `kid`, has a `kid` outside `[A-Za-z0-9._-]{1,64}`, has an entry with both or neither of `private`/`public`, a key that is not a valid P-256 point, a `private` whose `d` does not sign for its `x`,`y`, a `public` with `d`, a `retire_after` that is not RFC 3339, or an `active` key that is missing, public-only or has a `retire_after`. An empty `ISSUER` also counts as not configured. A non-active entry may hold `private` (to publish a key before making it active).

### C5. Revocation list (spec 7.4)

Reached only through the Service Binding, on the RPC entrypoint `PlatformRpc` (`revocations()` and `jwks()`). There is no public route. Shape:
`{"v":1,"generated_at":"<rfc3339>","window_s":3600,"machines":[{"id":"m_…","revoked_at":"…"}],"jtis":[{"jti":"…","exp":"…"}]}`.
An entry is listed for 3600 s after revocation. Phase 1 writes machine entries (sign-out, release, refresh reuse, org suspension). `jtis` is always present and empty in phase 1; phase 3 person tokens use it. Consumers poll every 60 s and keep the last list if a fetch fails.

### C6. Errors and auth kinds

JSON errors: `{"error":"<code>"}`. The OAuth-shaped endpoints (`/api/device/token`, `/api/machine/token`, `/api/machine/enrol`) use RFC 6749/8628 codes. Auth kinds in the route registry:
`public`, `session` (cookie), `session-csrf` (cookie + Origin + CSRF), `org-member` / `org-admin` / `org-owner` (session-csrf for POST; current org taken from the session), `platform-admin`, `licence-granter`, `dpop` (proof only), `machine` (DPoP access token + proof). 401 = not signed in, 403 = role missing inside your scope (`admin-only`, `owner-only`, `platform-admin-only`, `licence-granter-only`), 404 = not yours or not there, 409 = state conflict, 429 = rate limited (with `retry-after`), 503 = not configured.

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
| R12 | `GET /api/org` | org-member | | `{org:{id,name,status,founding}, me:{org_role,crew_role,products,shows}, join_code? (admins and owners, XXXXX-XXXXX; never while acting), seats:{pro:{purchased,granted,in_use,available}, edge:{…}, volt:{on}}}` (see "Grants and seat pools") | 401, 404 |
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
| R48 | `GET /api/platform/grants?org_id=` | platform-admin | `org_id?` (omitted = every grant) | `{grants:[Grant]}` (newest first, max 1000) | 403 platform-admin-only, 404 (malformed or unknown `org_id`) |
| R49 | `POST /api/platform/grants` | licence-granter | `{org_id, product, quantity, starts_at?, ends_at?, note}` **or** `{email, new_org_name, product, quantity, starts_at?, ends_at?, note}` (`product` `pro`\|`edge`\|`volt`; `quantity` integer 1-1000, exactly 1 for `volt`; `starts_at` default now; `ends_at` null = open-ended, else after now and after `starts_at`; `note` 1-500 chars, trimmed; `new_org_name` as R9) | 201 `{grant:Grant, invite_url?}` (`invite_url` for the email form only: `https://manage.corevideo.io/invite#<token>`, shown once) | 400 bad-json\|bad-target (neither or both forms)\|bad-email\|bad-name\|bad-product\|bad-quantity\|bad-note\|bad-starts-at\|bad-ends-at, 403 licence-granter-only (platform_admin alone too), 404 (malformed or unknown `org_id`), 429 |
| R50 | `POST /api/platform/grants/:id/end` | licence-granter | `{ends_at?}` or no body (default now; never before now) | `{grant:Grant}` (only ever brings the end closer: a grant already ending sooner comes back unchanged and unaudited) | 400 bad-json\|bad-ends-at, 403 licence-granter-only, 404, 429 |

MachineGrant = `{machine_id, org:{id,name}, show:{id,name,slug}|null, kind, access_token, token_type:"DPoP", expires_in:3600, refresh_token, lease}`. `refresh_token` is opaque (`cvr_` + 43 chars), stored only as SHA-256, and rotated on every use. It dies after 90 days unused.

Rate limits (Workers Rate Limiting, period 60 s): `AUTH_LIMITER` 20/IP on R4-R6; `DEVICE_LIMITER` 10/IP on R37, 30/device-code on R38 (plus `slow_down` when polled faster than `interval`); `ACTIVATE_LIMITER` 10/person and 30/IP on R34-R36; `JOIN_LIMITER` 10/person on R10; `ADMIN_LIMITER` 60/person on every other session POST; `MACHINE_LIMITER` 30/machine on R40-R43 and 10/IP on R39.

### Sign-in and sessions (R4-R8, implemented)

- Providers: Google (`sub`) and Microsoft through the `common` endpoint (`tid:oid`; the `iss` must be `https://login.microsoftonline.com/<the token's tid>/v2.0`). Scopes `openid email profile`, `prompt=select_account`, PKCE S256, `state` and `nonce`. The redirect URI is `<origin>/auth/<provider>/callback`, where origin is the request's own only when it is `https://manage.corevideo.io` or `PUBLIC_ORIGIN` (or `http://localhost:8788` when `ALLOW_DEV_ORIGINS` is `"1"`, dev and tests only). `next` must be a same-origin path after URL normalisation (never protocol-relative, never under `/auth/`), else `/`.
- `__Host-cvm_login` holds the state for 10 minutes; D1 keeps `HMAC-SHA256(SESSION_KEY, "login:" + state)` and the row is single use. A provider with a placeholder client id answers R4/R5 with 503.
- A person is matched by `(provider, subject)` only, never by email. Only a Google email with `email_verified` counts as verified. A Microsoft email (`email`, else `preferred_username`) is display only.
- `people.email_verified` (`migrations/0006_people_email_verified.sql`) is set only by a Google sign-in with `email_verified`. R7, R15 and R21 return `email_verified` beside every email, so an admin deciding on a join request can tell a claimed Microsoft address ("nOAuth") from a proven one; the console shows an unverified email as unverified. An unverified address never replaces a verified one at sign-in (a verified one replaces anything; an unverified one replaces only an unverified or missing one). Audit `actor_label` is the email when verified, else `<email> (unverified)`.
- Founding organisation: the first sign-in by the Google account whose verified email equals `BOOTSTRAP_OWNER_EMAIL` (secret; one address, trimmed, lower-cased), while nobody holds `licence_granter`, creates org "CoreVideo" (`founding: 1`), an owner membership with products `["pro","edge","volt"]`, and the roles `platform_admin` + `licence_granter`. It happens once.
- `__Host-cvm_session` (HttpOnly, Secure, SameSite=Lax, Path=/, Max-Age 7 days). D1 keeps `HMAC-SHA256(SESSION_KEY, "session:" + id)`. A session ends after 12 h idle, 7 days absolute, at sign-out, or when its person is suspended. A new session opens the most recently used active membership in an active organisation; if the membership behind `current_org`, or its organisation, stops being active, the next request (any session route, `/api/me` included) clears it.
- Audit actions: `sign-in` (ok, denied `suspended`, failed with the reason), `sign-out`, `person.create`, `org.bootstrap`. Never the state, code, ID token, session id, CSRF token or provider subject.

### Organisations and onboarding (R9-R23, implemented)

- Org routes (`org-member`, `org-admin`, `org-owner`) take the organisation from the session's `current_org` and re-read the caller's membership on every request: it must be `active`, in an org whose `status` is `active`. When it is not (suspended or removed membership, suspended org, stale session), the guard clears `current_org` and answers 404 `not-found`. A role missing inside your own org is 403 `admin-only` (or `owner-only`). Org POSTs need Origin + CSRF like every session POST and count against `ADMIN_LIMITER`.
- Creating an organisation (R9) makes the caller its `owner` with products `["pro","edge","volt"]` and every show, gives it a fresh join code and no seats, and moves the session to it. A person owns at most 20.
- Join codes: 10 characters from `BCDFGHJKLMNPQRSTVWXZ23456789`, shown as `XXXXX-XXXXX` to the org's admins and owners only. Input is upper-cased and spaces and dashes are dropped. R10 creates a pending join request and reveals only the org's name; the person has no access until an admin approves (R22) and picks the membership. One pending request per person per org; a declined person may ask again. `JOIN_LIMITER` allows 10 lookups per person per minute, good or bad. R14 replaces the code at once.
- Invites: a 192-bit token (32 base64url chars) in the fragment of `<origin>/invite#<token>` (browsers never send a fragment, so the token stays out of request logs, Workers Logs and Referer headers; the page posts it to R11), stored only as SHA-256, valid 14 days, single use. The link is a bearer link: whoever accepts it while it is open joins at once with the membership it names, and the same person gets the same org back on a retry. An invite with an `email` (lower-cased) is also accepted automatically at sign-in, but only when that email is verified, which means Google with `email_verified`. A Microsoft email is never verified, so Microsoft accounts join by link or join code only. An existing member gets 409 `already-member` and the invite stays open for its intended person. Revoking is idempotent; a used invite cannot be revoked (409 `already-used`). A new-organisation invite (`org_id` NULL, `new_org_name` set; created by a grant to an email, R49) is accepted by its link only, never by email match at sign-in (Google or Microsoft). Accepting it creates that org with the acceptor as owner and moves the invite's pending grants onto it, all in the batch that consumes the invite, so a retry or a second acceptor never creates a second org or attaches twice.
- Invites follow their creator's standing: removing or suspending a person, or demoting them below what an open invite of theirs needs (owner for an owner invite, admin or owner for any other), revokes those open invites in the same batch, each audited `invite.revoke` by whoever made the change (`detail` `creator-lapsed`). At accept, an owner invite also needs its creator to be an active owner still (else 404 `invite-invalid`).
- Memberships: only an owner grants `owner`, approves or invites an owner, or changes or removes an owner (403 `owner-only`). The last active owner cannot be demoted, suspended or removed (409 `last-owner`); the check is inside the writing statement, so racing changes cannot both pass. Nobody suspends or removes themselves (409 `self`). Suspending or removing someone clears `current_org` on their sessions that point at the org, in the same batch; their next request there is 404, and their other organisations keep working.
- Audit actions: `org.create`, `org.rename`, `org.join-code.rotate`, `membership.add`, `membership.update`, `membership.suspend`, `membership.remove`, `invite.create`, `invite.revoke`, `invite.accept`, `join-request.create`, `join-request.approve`, `join-request.decline`. Each row is written in the same batch as the change and only when the change happened. Never an invite token, its hash or a join code.
- Approving a join request (R22) for a person who already has a membership in the org (any status) is 409 `already-member`: the request stays pending for the admin to decline, the membership is untouched, and nothing is audited.
- An unhandled error is logged with the method and the matched route id and pattern only, never the request path (paths carry ids) or query string.
- Seats in R12 come from `src/platform/seats.ts` (see "Grants and seat pools").

### Shows, audit view, platform admin (R24-R26, R33, R44-R47, implemented)

- Shows belong to one organisation (`shows`, `migrations/0005_shows.sql`, a tenant table). The slug names tally and remote URLs, so it is unique across every organisation: 409 `slug-taken` comes from the unique index, for a new show or a re-slug, whichever org holds it. Slugs are taken as given (capitals are refused, not lower-cased) and must be a DNS-label shape: `^[a-z0-9](?:[a-z0-9]|-(?!-)){1,46}[a-z0-9]$`, 3-48 characters, no leading or trailing hyphen, no `--`. Reserved, exact match, 400 `bad-slug`: `api www admin auth app manage platform tally remote questions edge pro volt corevideo static assets help support status login signin signup invite join org orgs show shows new settings account billing docs mail email healthz` (`RESERVED_SLUGS`, `src/shows/shows.ts`). Shows are archived, never deleted; archiving is audited `show.archive`, other changes `show.update`, creation `show.create`.
- An organisation holds at most 200 shows, archived ones included (`SHOWS_PER_ORG_MAX`): the 201st is 409 `show-limit`, enforced inside the INSERT.
- Slug holds: an archived show keeps its slug. When a show is re-slugged, its old slug is held for that organisation for 90 days (`slug_holds`, a platform-level table read by slug): another organisation creating or re-slugging onto it gets 409 `slug-taken`, the same organisation may reuse it, and an expired hold is ignored. Both checks are inside the writing statement.
- Show access lives on the membership only (its `shows` allow-list; null = every show, `[]` = none). R24 answers owners and admins every show and members their allow-list. Every write that sets an allow-list (R16, R19, R22) refuses an id that is not a show in the caller's org with 400 `bad-shows`, never saying which id, so another org's show id confirms nothing. Archived shows may stay on an allow-list.
- R33 reads the current org's audit rows only, newest first, paged by row id. Rows carry no secrets; `detail` is not returned.
- Platform admin (`platform_admin`, support): R44-R47 are gated on the role, re-read on every request; anyone else (an org owner included) gets 403 `platform-admin-only`. They are the only routes that take an org id from the request. No route appoints platform admins, and `platform_admin` alone cannot grant seats.
- Acting (R45): the session points at the org with `acting = 1`. The org guards then give the person role `admin`, never `owner` (so 403 `owner-only` for making, changing or removing an owner), no products, every show, and never the join code (R12 omits it, R14 answers `null`). Each request re-checks that the person still holds `platform_admin` and that the org is active; when either fails, the next request is 404 and clears `current_org` and `acting`. Every org write made while acting is audited with `actor_kind` `platform` (the person's id and email as the actor): org writers take only an `AuditActor`, built by `orgActor(ctx)`, and a registry-driven test makes every `org-admin`/`org-owner` POST while acting and fails on any `person` row. Acting can never become a membership: changing or removing your own membership while acting is 409 `self`, approving your own join request is 409 `self` (acting or not), and an invite you created is never yours to accept (R11 and the sign-in email path answer 404 `invite-invalid`; the claim UPDATE also requires `created_by` to differ from the acceptor). R8 (switching to one of your own orgs) and R46 end acting; R46 leaves the session with no current org.
- R47 suspends or reactivates an organisation. Its members and any acting admins lose it on their next request (404, `current_org` cleared); its join code and invites stop working; reactivating lets members open it again with R8. Suspending will revoke the org's machines in the same batch once machines exist (`revokeOrgMachines`, a no-op until Task 7).
- Audit actions: `show.create`, `show.update`, `show.archive`, `platform.act-as`, `platform.act-as.stop` (both in the target org's log, so its admins see support access in R33), `org.suspend`, `org.activate`.

### Grants and seat pools (R12 seats, R44 seats, R48-R50, implemented)

- Grant = `{id, org_id, product, quantity, starts_at, ends_at, note, created_by, created_at, active, pending}`: times RFC 3339 (`ends_at` null = open-ended), `org_id` null while pending, `active` = counting at the time of the answer, `pending` = `{email, new_org_name}` while the grant waits on its new-organisation invite, else null. Stored in `grants` (`migrations/0007_grants.sql`).
- Grants are the owner's alone (spec 8.3): R49 and R50 need `licence_granter` (auth kind `licence-granter`, re-read on every request; POSTs count against `ADMIN_LIMITER`), and `platform_admin` alone gets 403 `licence-granter-only`. A granter needs no membership and no act-as: the org id is in the body, as on every platform route. R48 is support's view and needs `platform_admin` (403 `platform-admin-only`, a granter without it included).
- A grant to an org gives it `quantity` seats of `pro` or `edge`, or switches `volt` on (quantity 1), from `starts_at` until `ends_at`. A grant to an email with no organisation yet (`{email, new_org_name}`) creates a new-organisation invite (role owner, products `["pro","edge","volt"]`, every show, 14 days) and a pending grant on it; R49 answers the invite URL once. Whoever accepts that link (R11) gets the org, named `new_org_name`, with the seats already on it and no payment screen. The link is the only way in: a sign-in whose email matches (verified Google, or Microsoft, which is never trusted) claims nothing. Ending a pending grant leaves the invite open; the org then starts with that grant already ended.
- Grants are never deleted. Ending one (R50) only sets `ends_at`; it never touches machines or leases. When seats fall below use nobody is kicked: machines over the count cannot renew and their leases run out (spec 8.4, Task 8).
- Seats (R12 `seats`, R44 `orgs[].seats`): for `pro` and `edge`, `{purchased, granted, in_use, available}` with `purchased` 0 until Stripe (phase 4), `granted` = the sum of the org's active grants (`starts_at <= now < ends_at`; grants stack), `in_use` = live leases (0 until leases land, Task 8), and `available` = `purchased + granted - in_use`, never below 0. `volt` is `{on}`: true while the org has an active `volt` grant. `grantedSql(product)` in `src/platform/seats.ts` is the one definition of `granted`; R44 reads every listed org's grants in one grouped query. An acting platform admin sees the seats and holds no products.
- Audit actions: `grant.create` (in the grant's org; no org while pending), `grant.end`, `grant.attach` (in the new org, by the person accepting the invite), each with `detail` `{product, quantity, ends_at}`; create and end have actor kind `platform`. The email form also audits `invite.create` with no org. Never the invite token or URL.

