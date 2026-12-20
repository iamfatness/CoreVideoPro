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
`public`, `session` (cookie), `session-csrf` (cookie + Origin + CSRF), `org-member` / `org-admin` / `org-owner` (session-csrf for POST; current org taken from the session), `platform-admin`, `licence-granter`, `dpop` (proof only), `machine` (DPoP access token + proof). 401 = not signed in, 403 = role missing inside your scope, 404 = not yours or not there, 409 = state conflict, 429 = rate limited (with `retry-after`), 503 = not configured.

### C7. Routes

Body fields marked `?` are optional. `products` ⊆ `["pro","edge","volt"]`. `org_role` ∈ `owner|admin|member`. `crew_role` ∈ `td|a1|a2|gfx|producer` or null. `shows` is an array of show ids, or null for every show.

| # | Method + path | Auth | Request | 2xx response | Errors |
|---|---|---|---|---|---|
| R1 | `GET /.well-known/jwks.json` | public | | 200 JWKS (C4) | 503 not-configured |
| R2 | `GET /healthz` | public | | 200 `{ok:true}` | |
| R3 | `GET /`, `/privacy`, `/terms`, `/welcome`, `/activate`, `/invite/:token`, `/org`, `/platform` | public (pages redirect to sign-in when needed) | | 200 HTML | |
| R4 | `GET /auth/:provider/login?next=` | public | provider `google`\|`microsoft` | 302 to the IdP, sets `__Host-cvm_login` | 404, 429, 503 |
| R5 | `GET /auth/:provider/callback` | login cookie | `code`, `state` | 303 to `next`, or `/welcome` when the person has no org | 400 page, 403 page (person suspended), 429 |
| R6 | `POST /auth/logout` | session-csrf (form) | `csrf` | 303 `/` | 401 (no session), 403 csrf/bad-origin, 429 |
| R7 | `GET /api/me` | session | | `{person:{id,email,name}, platform_roles, orgs:[{id,name,org_role}], current_org, acting, join_requests:[{id,org_name,status}], csrf}` (`orgs` = active memberships; `join_requests` is `[]` until onboarding lands) | 401 |
| R8 | `POST /api/session/org` | session-csrf | `{org_id}` | `{current_org}` (ends acting) | 400 bad-json, 404, 429 |
| R9 | `POST /api/onboarding/orgs` | session-csrf | `{name}` (1-80 chars) | 201 `{org:{id,name}}` | 400 bad-name, 409 too-many-orgs (20 owned), 429 |
| R10 | `POST /api/onboarding/join` | session-csrf | `{code}` | 201 `{request:{id,org_name,status:"pending"}}` | 404 unknown-code, 409 already-member\|already-requested, 429 |
| R11 | `POST /api/invites/accept` | session-csrf | `{token}` | `{org:{id,name}}` (idempotent for the same person) | 404 invite-invalid |
| R12 | `GET /api/org` | org-member | | `{org:{id,name,status,founding}, me:{org_role,crew_role,products,shows}, join_code? (admins), seats:{pro:{purchased,granted,in_use,available}, edge:{…}, volt:{on}}}` | 401, 404 |
| R13 | `POST /api/org` | org-admin | `{name}` | `{org}` | 400 |
| R14 | `POST /api/org/join-code/rotate` | org-admin | | `{join_code}` | |
| R15 | `GET /api/org/people` | org-admin | | `{people:[{person_id,email,name,org_role,crew_role,products,shows,status,last_sign_in_at}]}` | |
| R16 | `POST /api/org/people/:person_id` | org-admin (owner to grant or remove `owner`) | any of `{org_role,crew_role,products,shows,status:"active"\|"suspended"}` | `{person}` | 403 owner-only, 404, 409 last-owner\|self |
| R17 | `POST /api/org/people/:person_id/remove` | org-admin | | `{removed:true}` | 404, 409 last-owner\|self |
| R18 | `GET /api/org/invites` | org-admin | | `{invites:[{id,email,org_role,crew_role,products,shows,expires_at,used_at,revoked_at}]}` | |
| R19 | `POST /api/org/invites` | org-admin | `{email?,org_role,crew_role?,products,shows?}` | 201 `{invite, url}` (url `https://manage.corevideo.io/invite/<token>`, 192-bit token, 14 d) | 400, 403 owner-only (inviting an owner) |
| R20 | `POST /api/org/invites/:id/revoke` | org-admin | | `{revoked:true}` | 404 |
| R21 | `GET /api/org/join-requests` | org-admin | | `{requests:[{id,person:{id,email,name},created_at,status}]}` | |
| R22 | `POST /api/org/join-requests/:id/approve` | org-admin | `{org_role,crew_role?,products,shows?}` | `{membership}` | 404, 409 not-pending |
| R23 | `POST /api/org/join-requests/:id/decline` | org-admin | | `{declined:true}` | 404, 409 |
| R24 | `GET /api/org/shows` | org-member (allow-listed shows only; admins see all) | | `{shows:[{id,name,slug,mukana_event,archived,machines:[{id,name}]}]}` | |
| R25 | `POST /api/org/shows` | org-admin | `{name,slug,mukana_event?}` (slug `[a-z0-9-]{3,48}`, unique across the platform) | 201 `{show}` | 400, 409 slug-taken |
| R26 | `POST /api/org/shows/:id` | org-admin | any of `{name,slug,mukana_event,archived}` | `{show}` | 404, 409 slug-taken |
| R27 | `GET /api/org/machines` | org-admin | | `{machines:[{id,name,product,os,kind,status,show_id,signed_in_by,last_seen_at,lease:{expires,renew_after}\|null}]}` | |
| R28 | `POST /api/org/machines/:id` | org-admin | any of `{name,kind,show_id}` (applies at next token/lease) | `{machine}` | 404 |
| R29 | `POST /api/org/machines/:id/release` | org-admin | | `{released:true}` (frees the seat now; spec 7.2) | 404 |
| R30 | `GET /api/org/enrolment-tokens` | org-admin | | `{tokens:[{id,product,show_id,expires_at,max_uses,uses,revoked_at,note}]}` | |
| R31 | `POST /api/org/enrolment-tokens` | org-admin | `{product,show_id?,expires_in_hours (1-2160),max_uses (1-1000),note?}` | 201 `{id, token}` (`cve_…`, shown once) | 400, 404 show |
| R32 | `POST /api/org/enrolment-tokens/:id/revoke` | org-admin | | `{revoked:true}` | 404 |
| R33 | `GET /api/org/audit?before=&limit=` | org-admin | | `{entries:[{id,at,actor_kind,actor,action,target,outcome}], next_before}` (max 200) | |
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
| R44 | `GET /api/platform/orgs` | platform-admin | | `{orgs:[{id,name,status,founding,members,seats}]}` | 403 |
| R45 | `POST /api/platform/act-as` | platform-admin | `{org_id}` | `{current_org, acting:true}` | 403, 404 |
| R46 | `POST /api/platform/act-as/stop` | platform-admin | | `{acting:false}` | |
| R47 | `POST /api/platform/orgs/:id/status` | platform-admin | `{status:"active"\|"suspended"}` | `{org}` (suspending revokes its machines' refresh) | 403, 404 |
| R48 | `GET /api/platform/grants?org_id=` | platform-admin | | `{grants:[…]}` | 403 |
| R49 | `POST /api/platform/grants` | licence-granter | `{org_id, product, quantity, ends_at?, note}` **or** `{email, new_org_name, product, quantity, ends_at?, note}` | 201 `{grant, invite_url?}` | 400, 403, 404 |
| R50 | `POST /api/platform/grants/:id/end` | licence-granter | `{ends_at?}` (default now) | `{grant}` | 403, 404 |

MachineGrant = `{machine_id, org:{id,name}, show:{id,name,slug}|null, kind, access_token, token_type:"DPoP", expires_in:3600, refresh_token, lease}`. `refresh_token` is opaque (`cvr_` + 43 chars), stored only as SHA-256, and rotated on every use. It dies after 90 days unused.

Rate limits (Workers Rate Limiting, period 60 s): `AUTH_LIMITER` 20/IP on R4-R6; `DEVICE_LIMITER` 10/IP on R37, 30/device-code on R38 (plus `slow_down` when polled faster than `interval`); `ACTIVATE_LIMITER` 10/person and 30/IP on R34-R36; `JOIN_LIMITER` 10/person on R10; `ADMIN_LIMITER` 60/person on every other session POST; `MACHINE_LIMITER` 30/machine on R40-R43 and 10/IP on R39.

### Sign-in and sessions (R4-R8, implemented)

- Providers: Google (`sub`) and Microsoft through the `common` endpoint (`tid:oid`; the `iss` must be `https://login.microsoftonline.com/<the token's tid>/v2.0`). Scopes `openid email profile`, `prompt=select_account`, PKCE S256, `state` and `nonce`. The redirect URI is `<origin>/auth/<provider>/callback`, where origin is the request's own only when it is `https://manage.corevideo.io` or `PUBLIC_ORIGIN` (or `http://localhost:8788` when `ALLOW_DEV_ORIGINS` is `"1"`, dev and tests only). `next` must be a same-origin path after URL normalisation (never protocol-relative, never under `/auth/`), else `/`.
- `__Host-cvm_login` holds the state for 10 minutes; D1 keeps `HMAC-SHA256(SESSION_KEY, "login:" + state)` and the row is single use. A provider with a placeholder client id answers R4/R5 with 503.
- A person is matched by `(provider, subject)` only, never by email. Only a Google email with `email_verified` counts as verified. A Microsoft email (`email`, else `preferred_username`) is display only.
- Founding organisation: the first sign-in by the Google account whose verified email equals `BOOTSTRAP_OWNER_EMAIL` (secret; one address, trimmed, lower-cased), while nobody holds `licence_granter`, creates org "CoreVideo" (`founding: 1`), an owner membership with products `["pro","edge","volt"]`, and the roles `platform_admin` + `licence_granter`. It happens once.
- `__Host-cvm_session` (HttpOnly, Secure, SameSite=Lax, Path=/, Max-Age 7 days). D1 keeps `HMAC-SHA256(SESSION_KEY, "session:" + id)`. A session ends after 12 h idle, 7 days absolute, at sign-out, or when its person is suspended. A new session opens the most recently used active membership; if the membership behind `current_org` stops being active, the next request clears it.
- Audit actions: `sign-in` (ok, denied `suspended`, failed with the reason), `sign-out`, `person.create`, `org.bootstrap`. Never the state, code, ID token, session id, CSRF token or provider subject.
