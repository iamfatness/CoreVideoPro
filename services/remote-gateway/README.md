# CVP Remote gateway (remote.corevideo.io)

Hosted home of **CVP Remote**: remote TD / framing / A1 control of a CoreVideo Pro (CVP) show from a
browser. A Cloudflare Worker with:

- **Sign in with Google** (built into the Worker, not Cloudflare Access). Only accounts an admin added get in.
- an **admin area** at `/admin` (people, shows, invites, audit log),
- one global **`Directory`** Durable Object (SQLite): accounts, sessions, pending logins, shows, the invites index, the audit log,
- one **`ShowRoom`** Durable Object per show (hibernatable WebSockets): the relay between that show's CVP and its crew,
- the remote web app in `public/` (td / frame / a1 pages, plus `admin.js` and `app.css`),
- **live video**: CVP publishes its multiview (+ Program and A1-monitor audio) over WHIP to the
  gateway, which publishes it into **Cloudflare Realtime SFU** (app `corevideo-remote`) and plays it
  to the pages over WebRTC. Only while someone is watching.

The protocol contract is [`docs/reference/remote-protocol.md`](../../docs/reference/remote-protocol.md)
(section 5 and the section 6 amendments); the CVP side is
[`docs/reference/remote-control-api.md`](../../docs/reference/remote-control-api.md).
CVP dials **out** to the gateway, so the venue needs no open ports.

```
 browser (signed in, or invite link) ──wss──┐
                                            ├── Worker ── ShowRoom DO (one per show) ──wss── CVP (dials out)
 admin page ──https── Worker ── Directory DO┘

 video:  CVP ──WHIP POST /show/<id>/whip──> Worker/ShowRoom ──Realtime API──> Cloudflare Realtime SFU
         browser ──POST/PATCH /show/<id>/whep──> Worker/ShowRoom ──Realtime API──┘   |
         browser <================ WebRTC media (SFU -> browser) ===================┘
```

[The Remote web page](https://remote.corevideo.io/) is reachable. Pair a compatible Pro development build and rehearse each crew role before use. Web availability alone says nothing about media or control readiness.

## Who gets in

- **Accounts.** One role per account across all shows: `td`, `a1`, `a2`, `gfx` or `producer`, plus an
  optional show allow-list (none = every show). **Admin** is a separate flag. Admins add people by
  Google email; the first sign-in binds that email to the Google account's `sub`, and later sign-ins
  match on `sub` (a different Google account presenting the same email is refused).
  **Binding note:** an account that has not signed in yet binds to the *first* Google account that
  proves (`email_verified`) it owns that email. There is no hosted-domain check by default, so add
  people by an address only they control. To limit sign-in to one Google Workspace, set the
  `ALLOWED_GOOGLE_HD` var (e.g. `corevideo.io`): the ID token's `hd` claim must then match.
- **First admin.** `BOOTSTRAP_ADMIN_EMAILS` (comma-separated, a Worker secret so the address is not in
  the repo). While there is **no active admin**, an email on that list with no account becomes an
  admin (role `producer`) on its first Google sign-in. Once an admin exists the list grants nothing,
  so removing a bootstrap account keeps it out. Not hard-coded anywhere.
- **Invite links** stay as the fallback for one-off guests: admins mint them on the admin page
  (role, name, expiry up to 90 days), list and revoke them. A revoked invite's sockets close at once.
- **One device per invite** (owner ruling 2026-12-23): an invite link locks to the first browser
  that opens it. That page load sets `__Host-cvp_device` (a 256-bit random device secret, HttpOnly,
  Secure, SameSite=Lax, one per browser, kept past the longest invite) and the ShowRoom stores only
  its SHA-256 on the invite row (`device_hash`, `claimed_at`). The same browser opens any number of
  pages and tabs on it (TD + A1 side by side). Any other browser gets a plain 403 page "In use on
  another device"; its sockets close with `4009 invite-in-use` and its playback gets 403
  `{error:"invite-in-use"}`, which the pages show as the same state. Admins **Release** a claim on
  the admin page (audited `invite.release`): the claiming device's sockets and playback close
  (4009), the invite stays valid, and the next device to open the link claims it. Invites minted
  before the lock start unclaimed. Signed-in accounts are not affected.
- **Denied** Google accounts see one plain page: "This Google account isn't authorized for CoreVideo
  Remote. Ask your producer to add it." Nothing else is revealed.

What each role opens from the landing page: TD -> TD + Framing; GFX -> TD; A1/A2 -> A1; Producer ->
TD and audio, view only (the gateway's role allow-list decides what is actually allowed).

## Routes

| Method + path | Auth | Purpose |
|---|---|---|
| `GET /` | session (optional) | Signed out: "Sign in with Google". Signed in: the shows you can open, with buttons by role. CVP link state comes from the Directory's cache (ShowRooms push up/down), so no ShowRoom is woken. |
| `GET /auth/login?next=/path` | - | Starts Google OIDC (code + PKCE S256, `state`, `nonce`, scopes `openid email profile`). Rate limited. |
| `GET /auth/callback` | state cookie | Verifies the ID token, signs in or shows the denied page. Rate limited. |
| `POST /auth/logout` | session + Origin + CSRF form field | Ends the session and closes the sockets it opened. |
| `GET /admin` | admin session | Admin page. Signed out -> sign-in; non-admin -> 403. |
| `GET/POST /admin/api/*` | admin session; POSTs need same Origin + `x-csrf-token` | People, shows, invites, audit (below). POSTs rate limited per account. |
| `GET /privacy`, `GET /terms` | - | Plain privacy notice and terms (for the Google consent screen). |
| `WS /show/<id>/client` | session cookie (same Origin) | Signed-in browser. Account must be active and allowed on the show. |
| `GET /td`, `/a1`, `/frame` (`.html` too) `?show=<id>&invite=<token>` | invite + device cookie | Invite page load: claims an unclaimed usable invite for this browser (sets `__Host-cvp_device`); another device's claim -> 403 "In use on another device". An unknown, revoked or expired invite serves the page unchanged (its socket is refused). |
| `WS /show/<id>/client?invite=<token>` | invite + the claiming device's cookie | Guest browser. Another device: closed `4009 invite-in-use`. An unclaimed invite with no device cookie (a page loaded before the lock): closed `4010 device-required`, and the page reloads once, which claims it. A device cookie on an unclaimed invite claims it. |
| `WS /show/<id>/cvp` | show secret (`Authorization: Bearer`, or `?key=`) | CVP. One per show; a new one replaces the old (4000). |
| `POST /show/<id>/provision` | `Bearer <ADMIN_TOKEN>` | Legacy/automation: create (or `{"rotate":true}`) the show secret. The show then appears in the directory and the audit log (`show.provision` / `show.rotate-secret`). Rate limited (20/min per IP). Refuses to run (503, logged) if `ADMIN_TOKEN` is shorter than 32 characters. |
| `POST/GET /show/<id>/invites`, `DELETE /show/<id>/invites/<inviteId>` | `Bearer <showSecret>` | Legacy invite API, same shapes (the listing also has `claimed`, `claimedAt`). Mint and revoke go through the Directory, so these invites appear on `/admin` too (one invite store). Invites minted before the Directory existed are indexed on the first `/admin` invites listing and can always be revoked here. |
| `GET /show/<id>/health` | none / `Bearer <showSecret>` | `{provisioned, cvp}`; with the secret also clients per role and `stateSeq`. |
| `POST /show/<id>/whip` | `Bearer <publish token>` (from the enable frame; never the show secret; no query string accepted) | CVP's WHIP offer -> 201 SDP answer + absolute `Location`. |
| `DELETE /show/<id>/whip/<resource>` | the token that created it | CVP stops publishing. |
| `POST /show/<id>/whep?conn=<connId>&tracks=...` | invite `Bearer` + the claiming device's cookie (else 403 `invite-in-use`), or session cookie + same Origin; `conn` = the caller's own open socket (from its hello) | Browser playback: 201 JSON with the SFU offer. `monitor-audio` only for a1/a2/producer. The session ends with that socket. |
| `PATCH` / `DELETE /show/<id>/whep/<resource>` | the same client | The page's SDP answer / leave. |
| anything else | - | Static files from `public/` (`/td.html` -> 307 `/td`). |

Admin API (`/admin/api/...`, JSON):

| Call | Body | Notes |
|---|---|---|
| `GET people` | | `{people, me}` with role, shows, admin, status, last sign-in, bound |
| `POST people` | `{email, role, shows?, admin?}` | `shows`: array of show ids, or null/omitted = every show |
| `POST people/<id>` | any of `{role, shows, admin, status: "active"\|"suspended", name}` | Suspend deletes the account's sessions and closes its sockets (4403). Role / shows change closes them with 4005 so pages reconnect with the new access. You cannot demote, suspend or remove yourself, or the last admin. |
| `POST people/<id>/remove` | | Deletes the account and its sessions, closes its sockets (4403) |
| `GET shows` | | Each show with `cvp` up/down and who is connected now (`connId`, name, role, via) |
| `POST shows` | `{id, name?}` | Returns `showSecret` **once** |
| `POST shows/<id>/rotate` | | New secret, once; CVP is disconnected (4001) |
| `POST shows/<id>/kick` | `{connId}` | Closes that connection (4403). A signed-in user may reconnect; suspend to keep them out. |
| `GET invites` / `POST invites` / `POST invites/<id>/revoke` | `{showId, role, name, ttlHours?}` | Mint returns `{invite, url}`; the token is only in that URL. The listing has `connected`, `claimed` and `claimedAt` (active invites) |
| `POST invites/<id>/release` | | Clears the invite's device claim (not a revoke): that device's sockets close (4009) and the next device to open the link claims it. Audited `invite.release` |
| `GET audit?before=<id>&limit=<n>` | | Newest first, `nextBefore` for the next page (max 200 per page) |

Close codes the pages see: `4401` signed out / session over and `4403` access revoked or kicked
(both fatal, no auto-reconnect), `4003` invite revoked or expired, `4009` invite in use on another
device or released from this one (fatal), `4010` device cookie required (the page reloads once),
`4005` access changed (reconnects).

## Audit log

Sign-ins (`ok`, `denied` with reason `not-authorized` / `suspended` / `sub-mismatch`, `failed` with the
OIDC reason), sign-outs, every admin change, lease actions (`control.lease.*`) and every other
forwarded invoke except `audio.*` and the reads in `ControlLease.ReadOnlyActionIds` (so switcher,
graphics and Q&A invokes; `auditKind` in `src/roles.ts`): action name, who, role, show and
time, never the arguments. Repeats of the same action from the same connection within 2 s
are one row (joystick drags); value updates that run at rate (clock samples, scoreboard, instance
data pushes: the actions with content allow-lists) are one row per action per minute
(`auditWindowMs`). Audio actions are not logged. The newest 50,000 rows are kept: an
hourly Directory alarm prunes the rest and also deletes expired sessions, logins and stale socket
records.

## Wire protocol

**Browser to gateway:** `{type:"invoke", requestId, action, args}`. `requestId` is a string of 1 to 128 characters and `args` is an array.
Keepalive: send the exact text `{"type":"ping"}` and the gateway answers `{"type":"pong"}` without waking the object.

**Gateway to browser:**
- On connect: `{type:"hello", client:{id,name,role}, cvp:"up"|"down"}`, then the cached latest `{type:"state",...}` if one exists, then `{type:"link", cvp}`.
- `{type:"result", requestId, ok, error?, data?, seq}` goes only to the browser that sent the invoke, with that browser's own `requestId` restored.
- `{type:"state", seq, state}` goes to every browser.
- `{type:"meters", ...}` goes to the a1, a2 and producer roles only.
- `{type:"link", cvp:"down"|"up"}` is sent when CVP drops or comes back.
- Gateway-side failures arrive as `{type:"result", requestId, ok:false, error}`:
  - `forbidden`: the role allow-list refused the action.
  - `cvp-offline`: CVP is not connected. The invoke is never queued or replayed.
  - `rate-limited`: more than 30 invokes burst, refilling at 30/s, per connection.
  - `bad-request`: the invoke envelope is malformed.
- Unparseable frames get `{type:"error", error:"bad-json"|"unknown-type"}`.

**Gateway to CVP:**
- `{type:"invoke", requestId, action, args, client:{id,name,role}}`. The `client` field is always set by the gateway; whatever the browser sent is overwritten. `requestId` is opaque (`<connId>.<browserRequestId>`), and CVP must echo it unchanged in its `result`.
- `client.id` is the account id for signed-in users and the invite id for guests, so it stays the same when a browser reconnects. That lets a lease holder reload the page and keep the lease.
- `{type:"presence", clients:[{id,name,role}]}` is sent when CVP connects and whenever a browser joins or leaves. CVP may ignore it.

**Video** (full contract: `docs/reference/remote-protocol.md` section 8):
- browser -> gateway `{type:"video", want:true|false}` (a viewer);
- gateway -> browser `{type:"video", state:"unavailable"|"off"|"starting"|"live", epoch}`, and
  `{type:"video-evicted", resource}` when a newer session from the same socket retired that one;
  the hello carries `connId`, which playback requests name;
- gateway -> CVP `{type:"video", enabled:true, whipUrl, bearerToken, fps:30, videoKbps:4000, tracks:["multiview","pgm-audio","monitor-audio"]}`
  on the first viewer and on every CVP (re)connect while viewers remain (fresh token each time), and
  `{type:"video", enabled:false}` 30 s after the last viewer leaves.

**CVP to gateway:** `{type:"result",...}`, `{type:"state", seq, state}` (`seq` must be a number), and `{type:"meters",...}`. Other types are ignored. CVP can keep the link alive with `{"type":"ping"}` as well.

Role allow-lists are in `src/roles.ts`:
- td: `transport.*`, `scene.*`, `input.preview`, `input.program`, `graphics.*`, `qa.*`, `control.lease.*`
- gfx: `graphics.*` and `qa.*`, limited to the switcher-lease allow-list (lower thirds, Q&A, scoreboard, clocks) under any rules, so GFX can never cut Program through `graphics.layout.take`. CVP answers a gfx call whose target drives the switcher (a Tile names or scene-tied row) with `needs-switcher` (409), whether or not the lease is held, and `target-unknown` (503, retryable) when it cannot resolve the target
- a1: `audio.*`
- a2: `audio.*` except `audio.mastering.*` and `audio.masterLimiter.*`
- producer: nothing

The **lease** is enforced by CVP (`lease-held`), not by the gateway, because CVP holds the lease state. Which calls
it covers is CVP's registry (`Switcher`, `ReadOnly` and the content allow-lists `ExemptFields` in
`contracts/control.manifest.json`); the roles are `role-table.json`. `npm run contract:generate` writes both into
`src/access-rules.ts` (the gateway: roles, audit) and `public/access-rules.js` (the pages: `isSwitcherAction`, the TD
lock), the same code. CVP advertises the rules it applies in every state (`leaseRules`); the gateway deploys ahead of
CVP releases, so a CVP that does not (v1.5.0 and older, or the window after a CVP reconnect) gets the v1 lease:
graphics and Q&A covered. The gfx role keeps the same allow-list either way (an older CVP enforces its own lease).
The advertised rules are a persisted field of the show (they survive hibernation, are cleared when a CVP connects, and go to
pages in the hello). The full classification is in `docs/reference/remote-control-api.md`
"Switcher lease".

## Security

- **ID token verification** (`src/oidc.ts`): RS256 signature against Google's JWKS (cached per
  `max-age`, refetched on an unknown `kid`), `iss` = accounts.google.com, `aud` = `GOOGLE_CLIENT_ID`,
  `exp` / `iat` (60 s skew), `nonce` = the one sent, `email_verified` true. The authorization code is
  exchanged with the PKCE verifier and the client secret.
- **Login CSRF**: `state` is also in a `__Host-cvp_login` cookie (10 min) and must match; each state is
  single use. **OAuth redirect URI**: `<origin>/auth/callback`, where origin is the request's own origin
  only if it is registered on the Google client (`https://remote.corevideo.io`, `http://localhost:8787`),
  else `PUBLIC_ORIGIN`. A Host header can never steer the redirect.
- **Sessions**: a 256-bit random id in `__Host-cvp_session` (HttpOnly, Secure, SameSite=Lax, Path=/,
  no Domain). The Directory stores only `HMAC-SHA256(SESSION_KEY, id)`. 12 h idle, 7 days absolute.
  Logout, suspension and removal delete the session server-side and close its live sockets, on the
  shows that session or account actually connected to (the Directory records them).
  Live signed-in sockets are re-checked every 5 minutes by a ShowRoom alarm: the Directory confirms
  the session still exists and is active, and refreshes its last-seen (a connected page, even a
  view-only one, is in use). An expired, deleted or suspended session's sockets close with 4401; a
  socket whose account role or show list changed closes with 4005 and reconnects under the new
  access. Invite sockets are checked the same way (and exactly at their invite's expiry): expired
  or revoked closes with 4003, even if the page never sends anything.
  Signing in again in a browser ends that browser's previous session first.
- **Post-login redirect** (`next`): only a same-origin path, with no control characters, whitespace
  or backslashes, resolved with `new URL` and checked against the site origin.
- **Browser sockets**: the Worker resolves the session and the account's show access, then passes the
  identity to the ShowRoom in an `x-cvp-identity` header. Every client-supplied `x-cvp-*` header is
  deleted first, and the ShowRoom is reachable only through the Worker, so a browser cannot forge it.
  The Origin must be this site (cross-site WebSocket hijacking). `client.id` sent to CVP is the stable
  account id (or the invite id), so a lease survives page reloads.
- **CSRF**: every admin POST and logout checks the Origin header and a per-session CSRF token
  (constant-time). No state changes on GET.
- **Rate limits** (Workers Rate Limiting binding): `/auth/*` 20/min per IP, admin POSTs 60/min per
  account, `/show/<id>/provision` 20/min per IP; browser invokes 30 burst / 30 per s per connection (ShowRoom).
- **Headers on every response**: CSP (`script-src 'self'`; styles self + Google Fonts, inline styles
  allowed because the remote pages use them; `frame-ancestors 'none'`; `connect-src 'self'`),
  HSTS, `Referrer-Policy: no-referrer` (invite tokens live in page URLs), nosniff, X-Frame-Options DENY.
- **Secrets** (`ADMIN_TOKEN`, `GOOGLE_CLIENT_SECRET`, `SESSION_KEY`, `REALTIME_APP_TOKEN`, `BOOTSTRAP_ADMIN_EMAILS`) are Worker
  secrets, never in `wrangler.jsonc`. The show secret (256-bit) and invite tokens (192-bit) are stored
  only as SHA-256 hashes. Logs are structured JSON without secrets, tokens, codes or cookies, and
  `observability.redact_query_string` keeps `?key=`, `?invite=` and `?code=` out of request logs.
- **Video**: the Realtime app token (`REALTIME_APP_TOKEN`) stays in the Worker. CVP gets a 256-bit
  publish token per enable (stored hashed, rotated on every enable, 15 min to open sessions, revoked
  at disable; the creating token stays valid only for DELETE of its own resource). Overlapping WHIP
  POSTs commit newest-first; a superseded one has its Realtime session closed (409).
- **Video, browsers:**
  - Playback uses the page's invite or session. The signed-in path shares
    `resolveSessionIdentity` with the socket route, so the Origin is checked the same way.
  - Every playback session is bound to the page's own open socket and ends with it, whoever closes
    it: revocation, kick, role change, sign-out, expiry.
  - POST/PATCH/DELETE share the 30/s per-client bucket. A socket holds at most 2 sessions.
  - SDP bodies are capped at 64 KB in bytes: by `Content-Length` before reading, and counted while
    streaming. They must be UTF-8.
  - Tokens and SDP are never logged.
- Frame limits: browser frame over 256 KB closes with 1009; CVP frame over 1 MB is dropped and logged;
  binary browser frames close with 1003.

## Run locally

```sh
npm ci
cp .dev.vars.example .dev.vars   # fill in: the client secret, a random SESSION_KEY and ADMIN_TOKEN, your email
npm run dev                      # wrangler dev on http://localhost:8787 (open exactly that; 127.0.0.1 cannot sign in)
npm test                         # 138 Workers-runtime tests (vitest + @cloudflare/vitest-plugin) + 46 page tests (node:test)
npm run typecheck
```

`wrangler dev` presents requests to the Worker as `http://remote.corevideo.io/...` (the custom-domain
route), including the Origin header. That origin is not registered on the Google client, so the
gateway falls back to `PUBLIC_ORIGIN`, which `.dev.vars` sets to `http://localhost:8787`; the redirect
URI is then `http://localhost:8787/auth/callback`, which is registered.

Tests use a fake Google (generated RSA keys, a JWKS and a token endpoint that checks PKCE) and a fake
Realtime SFU (`test/video.test.ts`), both by spying on `fetch`; nothing talks to Google or Cloudflare.
Locally, video needs `REALTIME_APP_TOKEN` in `.dev.vars`; without it the pages say video is not set up.

## Deployment reference for the service owner

The Google OAuth client already exists: project `corevideo-remote`, client "CoreVideo Remote web"
(web application), client id in `wrangler.jsonc`, authorized origins `https://remote.corevideo.io`
and `http://localhost:8787`, redirect URIs `https://remote.corevideo.io/auth/callback` and
`http://localhost:8787/auth/callback`.

1. `cd services/remote-gateway && npm ci && npx wrangler login`
2. Secrets (each prompts for the value; never put them on the command line):
   - `npx wrangler secret put GOOGLE_CLIENT_SECRET` - the downloaded client secret
   - `npx wrangler secret put SESSION_KEY` - 32+ random characters (e.g. `openssl rand -base64 48`)
   - `npx wrangler secret put ADMIN_TOKEN` - at least 32 random characters (only for `/show/<id>/provision` automation; shorter tokens are refused)
   - `npx wrangler secret put BOOTSTRAP_ADMIN_EMAILS` - the owner's Google email (comma-separate several)
3. `npx wrangler deploy --dry-run`, then `npx wrangler deploy`. The `custom_domain` route makes
   Cloudflare create the `remote.corevideo.io` DNS record and certificate in the corevideo.io zone.
4. Verify **before any CVP build points at it**: `https://remote.corevideo.io` loads the sign-in page,
   `curl -sI https://remote.corevideo.io/ | grep -i content-security-policy` shows the CSP, and
   `https://remote.corevideo.io/privacy` and `/terms` load.
5. Sign in with the bootstrap Google account (the consent screen is in Testing mode with the owner as
   the only test user, which is enough for this). Open `/admin`, create the first show, paste its
   secret into CoreVideo Pro, add the crew.
6. **Publish the consent screen** (Google Cloud console > Google Auth Platform > Audience > Publish app)
   so crew accounts other than test users can sign in. On the Branding page set the home page
   `https://remote.corevideo.io`, privacy policy `https://remote.corevideo.io/privacy` and terms
   `https://remote.corevideo.io/terms`. The scopes are `openid email profile` only (non-sensitive).
7. Optional: once the owner has signed in, `npx wrangler secret delete BOOTSTRAP_ADMIN_EMAILS`.

### Live video (Cloudflare Realtime): done

The Realtime SFU app exists and the gateway is wired to it. Nothing else to create:
- **App:** `corevideo-remote`, created by the owner in the dashboard (Realtime > SFU), App ID
  `9e024fbdbb44d08422b2ea3f9c76848b`. The ID is public and set as `REALTIME_APP_ID` in `wrangler.jsonc`.
- **Token:** the app token is already set by the owner as the Worker secret `REALTIME_APP_TOKEN` on
  `cvp-remote-gateway`. It is listed in `secrets.required` in `wrangler.jsonc`, so a deploy without it
  fails loudly instead of shipping a gateway with no video. `wrangler dev` reads it from `.dev.vars`.
  Only there, and in tests, may it be missing: the pages then say video is not set up.
- **Billing:** Realtime is activated on the account. It is usage-based on egress, and the first
  1,000 GB a month is free.

To re-create from scratch, for reference:
1. Dashboard > Realtime > SFU > Create application.
2. Put its App ID in `REALTIME_APP_ID`.
3. Run `npx wrangler secret put REALTIME_APP_TOKEN` and paste the app token.
4. Deploy.

To rotate the token, generate a new one in the dashboard, then run
`npx wrangler secret put REALTIME_APP_TOKEN`. CVP and the browsers never see it.

After deploying, check video end to end:
- A browser on `/td` shows "No video yet — waiting for CoreVideo Pro".
- A CVP build with the WHIP publisher and the gateway `video` frame handler shows the multiview within
  a few seconds of the page opening.
- `compositor.remoteVideoOutput.state` reads `live`.

Rollback: `npx wrangler rollback`. The `v2` migration adds the `Directory` class; it does not touch
existing `ShowRoom` data.

## Layout

- `src/index.ts`: Worker router, Google sign-in, sessions, admin API, socket identity.
- `src/oidc.ts`: Google OIDC (authorization URL, code exchange, ID token verification, JWKS cache).
- `src/directory.ts`: `Directory` Durable Object (accounts, sessions, logins, shows, invites index, audit).
- `src/show-room.ts`: `ShowRoom` Durable Object (relay, invites, limits, invoke audit, admin RPC, video:
  viewer demand, CVP enable/disable, WHIP and playback endpoints).
- `src/realtime.ts`: Cloudflare Realtime SFU API client (sessions, publish, subscribe, renegotiate, close).
- `src/pages.ts`: server-rendered landing, denied, admin shell, privacy and terms (no inline script).
- `src/http.ts`: security headers, cookies, responses. `src/crypto.ts`: tokens, hashes, HMAC, PKCE.
- `src/roles.ts`: the role check and the audit kind. `src/access-rules.ts` (generated from `role-table.json` and CVP's manifest): the role table and CVP's lease rules, the same code as `public/access-rules.js`. `src/validate.ts`: shared validators.
  `src/env.d.ts`: optional bindings `wrangler types` cannot see.
- `public/`: the remote pages (canonical copy from `cvp-remote-design/remote`, plus session mode
  `?show=<id>&session=1`), `admin.js`, `app.css`. `logo.svg` and `favicon.svg` are CoreVideo Pro's app
  mark (traced from `native-shell/CoreVideoPro.WinUI/Assets/Square150x150Logo.png`); every remote page and
  the landing, admin and legal pages use them.
- `test/`: `gateway.test.ts` (relay, the original 22), `auth.test.ts`, `admin.test.ts`,
  `review.test.ts` and `final.test.ts` (PR #1474 review fixes), `video.test.ts` (video, with a fake
  Realtime SFU), `google.ts` (fake Google), and the page tests under `pages/` (node:test, listed in
  `test:pages`): `transport.test.js` (page client), `video.test.js` (WHEP player state machine with a fake
  RTCPeerConnection), `mvlayout.test.js` (the multiview layout), `mv-tap.test.js` (multiview taps with a
  10-guest show) and the rehearsal and review regressions.
- **TD page (`td.html`, `td.js`): CoreVideo Pro's own Studio page** (design approved 2026-12-21,
  `cvp-remote-design/remote/td-studio-mirror.html`). Title bar (Studio / Framing / A1, link, video,
  on-air clock), a show bar, Scenes on the left (tap = Preview, tap again = Take; join toasts), the
  MULTIVIEWER in the centre (clock, Quick frame, Pop out, Graphics, the switcher lease pill and its lock
  band), Graphics on the right (on air, overlay rows such as Logo and LIVE bug, Participant names, lower
  thirds In/Out, Q&A approve / in / next / out), and an OUTPUTS strip with the Take bar (LT in/out,
  Cut, Take, transition, FTB) and a stats row at the bottom. Record, stream, virtual camera and NDI start
  and stop behind a confirmation. Laptop and iPad landscape collapse Graphics to a column that opens
  over the picture; portrait puts the multiview on top and Scenes and Graphics side by side; 1080p fits
  without scrolling. Demo: `?demo=1` (`&role=gfx|producer`, `&novideo=1` for the page before video).
  - **The multiview is the switcher.** Tap an input = Preview, tap it again (or tap Preview) = Take.
    The tiles are CVP's own (`state.multiview`), or the same layout computed from the inputs
    (`public/mvlayout.js` `multiviewTiles`, a port of the core's `computeMultiviewLayout`) before CVP
    reports geometry, with video or without it: never a different grid. Inputs CVP draws no tile for
    sit in a strip under the picture.
  - **Tap targets are never rebuilt by a state frame.** They are built only when the tile structure
    changes (`structureKey`) and painted in place. Rebuilding them per frame lost every tap that a
    state frame landed in (2026-12-20, 10 Zoom guests: "nothing changes"); `mv-tap.test.js`.
- `public/video.js`: the WHEP player (no library). It plays only while the gateway says `live`,
  otherwise it stops and shows the placeholder. A stall watchdog rebuilds the session when no new
  frame is decoded for about 3 s.
- `engine.js` `mountVideo` puts the player on three pages:
  - **TD:** the multiview plays under the tiles, which keep tally, names, keys, flags, pending marks,
    Quick-frame marks and tap targets, inside the picture's object-fit box. The page's own stand-in
    pictures and graphics are drawn only in the demo, never over CVP's video (#1512). Without video the
    same tiles show empty with names and a status line above the picture.
  - **Framing:** in the side panel.
  - **A1:** a small picture plus a "Monitor audio" listen button. The picture is played in sync with the
    monitor audio (one stream: `syncSdp` rewrites the SFU offer), so it runs as late as the audio; TD and
    Framing keep the fastest picture.
- The tracks a page asks for come from the hello's `videoTracks`.
- CI: the `remote-gateway` job in `.github/workflows/ci.yml` (types check, typecheck, tests, dry-run bundle).
