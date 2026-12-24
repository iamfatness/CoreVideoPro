# Platform addendum: single sign-on for connect.corevideo.io (phase 3, first slice)

Addendum to `2026-12-19-corevideo-platform-design.md` sections 7.1 ("Single sign-on to the other web
surfaces"), 7.3 (person tokens), 7.4, 11 and 12. Written 2026-12-24 with the Connect plan
`CoreVideo-Connect docs/superpowers/plans/2026-12-24-connect-signed-in-joins.md`. It is the first
slice of platform phase 3 and the first issuer of person access tokens.

## Owner decisions (2026-12-24)

- Crew sign in to `connect.corevideo.io` with their CoreVideo account: Google or Microsoft only, the
  providers `manage` already has. Crew without those accounts keep using guest links.
- After sign-in a person lands on their shows, live first.
- The crew of a show is the platform's existing assignment: an active membership whose `products`
  include `connect` and whose `shows` allow-list is null or names the show. Nothing is assigned per
  episode.
- Join is offered for live shows, and for scheduled shows from 2 h before their start; an
  unscheduled show only once it has been started in `manage`. Other shows list their next time only.
- Sign-in is rate limited per person, with a per-IP flood guard of 300 a minute, on the whole SSO path
  including `manage` R4/R5 (was 20 a minute per IP), so a venue full of crew behind one address can
  sign in together.
- `manage` and Connect sign-outs are separate.

## Flow (calls)

1. `connect.corevideo.io/auth/signin` (Connect's Worker) makes `state` and a PKCE verifier, keeps them
   in its own D1 behind a `__Host-` login cookie, and redirects the browser to
   `manage.corevideo.io/sso/authorize?client_id=connect&redirect_uri=…&state=…&code_challenge=…&code_challenge_method=S256[&provider=google|microsoft]`.
2. `manage` checks the client and that `redirect_uri` is exactly the client's registered URI
   (`https://connect.corevideo.io/auth/callback`); anything else is an error page on `manage`, never a
   redirect. A signed-out browser goes through the normal sign-in (R4/R5, straight to the named
   provider when `provider` is given) and comes back. A signed-in one gets a one-time code (256-bit,
   60 s, single use, only its HMAC stored, bound to client, redirect URI, person and the PKCE
   challenge) and a 303 to the callback with `code` and `state`.
3. Connect's callback checks `state` against its login cookie, then redeems the code **over the
   service binding** to a separate `PlatformSso` entrypoint (`ssoRedeem`, `ssoAccess`, `ssoRevoke`),
   bound only by SSO clients; `PlatformRpc` (revocations, JWKS) is unchanged with the verifier. There is no public token endpoint:
   every SSO client is a Worker in the same account, so the code is useless to anyone who cannot call
   the binding, and PKCE still stops a stolen code being injected into another browser's callback.
4. The answer is an opaque **SSO grant** (the surface's refresh credential) plus one **person access
   token per organisation** where the person has an active membership with the client's product.
   Connect keeps both server-side, sealed, behind its own HttpOnly session cookie. The browser never
   sees a token or the grant.

## Person access tokens from SSO (C1 made exact)

- Claims as C1. `product` is the membership's products **intersected with the client's products**
  (Connect: `["connect"]`), so a token Connect holds is worth nothing at questions, tally or remote.
- No `cnf` and no `aud` (C1 unchanged): the token never leaves the client Worker.
- At most 20 organisations per answer, most recently used memberships first.
- Every time in the SSO contract (`exp`, `grant_expires_at`) is Unix seconds.
- An acting platform admin's grant covers only their own memberships; acting is a `manage` session
  state and never crosses to another surface.

## SSO grant

- Lifetime as a `manage` session: ends after 12 h unused or 7 days, at the client's sign-out
  (`ssoRevoke`), or when the person is suspended (checked on every use; the grant is deleted). A
  suspended membership or organisation drops out of the next answer.
- Signing out of `manage` does not end grants (owner 2026-12-24: sign-outs are separate).
- Stored as `HMAC(SESSION_KEY, "sso-grant:" + grant)`. Every use, failure and revoke is audited
  (`sign-in` with detail `sso:<client>`, `sso.redeem` failures with the reason, `sso.revoke`); never
  the code, grant, verifier or token.

## Never on air

A grant or token only gates new joins. Losing the `manage` session, the grant, or the token's expiry
never disconnects a connected Connect member (Connect spec 10). If the platform is unreachable,
Connect keeps using a cached person token until it expires (at most one hour), verified with the last good
JWKS it keeps in its own D1 (so a fresh isolate can verify too), and guest links keep
working. Outage table row: *Platform down: Connect running show unaffected; signed-in joins work on
cached tokens for up to an hour, then only guest links.*

## Rejected alternatives

- Public OIDC token endpoint with a client secret: needless for same-account Workers; the binding is a
  stronger client authentication than a shared secret.
- Token or code in a URL fragment for the browser to post: puts a bearer token in the page's reach.
- Connect computing crew from its own synced members alone: the sync is best effort; the token is the
  platform's answer at mint time.
- Re-authorising through a top-level redirect every hour instead of a grant: a reconnect mid-show
  would need a page navigation.

## Phase 3 done-when (this slice)

A founding-org crew member signs in at `connect.corevideo.io` with Google and with Microsoft, sees the
live show first, joins it with one click, and a person in a second organisation sees none of the first
organisation's shows; signing out of Connect or of `manage` never drops a connected member.
