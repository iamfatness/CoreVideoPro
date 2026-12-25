# CoreVideo platform: accounts, organisations, licences and connected services

Status: design, 2026-12-19. Owner-approved decisions are marked **(owner)**; calls made by Claude for the
owner to check are marked **(call)**. This is a programme design. Each phase in section 12 gets its own
implementation plan before it is built.

## 1. Why

On 2026-12-17 Chris Petersen (Mukana) found a Node script on `162.55.189.252` polling the Mukana Firebase
every 5 s and downloading the whole `comments_source/ohtest` question set each time. That server is our old
self-hosted MukanaAPI (the `*.162.55.189.252.sslip.io` instance), and something was calling its
`/api/all-questions` endpoint. CoreVideo Pro (CVP) never calls that endpoint, but the incident showed:

- Our questions service (`questions.iamfatness.us`, Cloudflare Worker) still has the same full-download
  endpoints (`all-questions`, `dump-all`), is open to anyone (no `CLIENT_KEYS` set), accepts any event
  name, and reads Firebase with the owner's personal Mukana session. Anything anyone does through it shows
  up in Chris's logs as the owner.
- CVP's hosted pieces each solve "who is allowed" separately: tally has one shared publish key, questions
  has none, the remote gateway (PR #1474, not deployed) has a real directory with Google sign-in and
  per-show secrets.

The owner's direction: protect the questions service now, then turn the hosted pieces into one CoreVideo
platform. One account signs in CVP, Edge and Volt, licenses them, and lets them find and configure each
other on a show. Customers are in it from day one.

## 2. Goals, non-goals, anti-goals

Goals:

1. **Questions service is cheap for Mukana and closed to outsiders** (phase 0, ships first). Every Firebase
   path we serve is held by one live stream per event and answered from memory. Anything that cannot be
   held that way uses one shared, deduplicated, capped connection. Only CVP may use it **(owner)**; it is
   locked to CVP in phase 3, and stays open (but cheap and allowlisted) until then **(owner)**.
2. **One CoreVideo account** at `manage.corevideo.io`: organisations, people, machines, shows, licences,
   billing, audit.
3. **The account is the licence (owner).** Pro and Edge need a signed-in organisation to run. With a seat
   they run clean; without one they run as an unlimited, watermarked trial (owner, 2026-12-19; section 8.6).
4. **SSO-like experience:** sign in once per machine; tally, questions, remote and Edge configure themselves
   for the show.
5. **Services on `corevideo.io` subdomains (owner):** `questions.`, `tally.`, `remote.`, `manage.`.
6. **You (the owner) can give licences away free to anyone, for as long as you choose (owner).**

Non-goals:

- OBS plugin and ZComms: stay licence-free and untouched **(owner)**.
- Enterprise SSO (a customer's own Okta/Entra SAML): not in v1; the design must allow adding it as one more
  sign-in option.
- Price points and plan tiers: business decisions, set in Stripe, not in code.
- Moving the Zoom OAuth broker. It stays on `https://corevideo.iamfatness.us` (owner ruling 2026-10-25,
  registered with Zoom).

Anti-goals (failure even if it works):

- **A platform, Stripe, Cloudflare or network outage stops or degrades a show that is running.** Licence
  and account checks never act on air.
- **A customer sees another customer's anything** (questions, tally, shows, people, machines).
- **A shipped build points at a host that does not resolve yet** (the `auth.corevideo.io` incident of
  2026-10-25).
- **Existing users get locked out by an upgrade.** v1.x installs keep working until they sign in once.
- **We become a heavy Mukana client again**: repeated full downloads, per-request reads, or reads that
  scale with the number of CVP machines.

## 3. Owner decisions (2026-12-19)

| Topic | Decision |
|---|---|
| Questions API users | CVP only; locked down in phase 3, not before |
| Existing users | Nobody signs in today; accounts are new for every beta tester |
| Onboarding | On first sign-in a person can join an existing organisation or create a new one |
| `all-questions`, `dump-all` | Not used anywhere (checked: CVP main Windows + Mac, every repo under `D:\dev`); remove |
| Caching | Cache everything possible; lightweight connectivity for anything that cannot be cached |
| Identity | One CoreVideo account; CVP, Edge, Volt sign in with it |
| Customers | Customers too; **organisations from day one** |
| Licence | **The account is the licence** |
| Pro licence | **Per machine**, floating: sign out frees the seat, sign in on another machine takes it; cloud instances must be easy |
| Edge licence | Per machine, **counted separately** from Pro |
| Remote crew | **Unlimited**, no seat |
| Volt | Same account and licence; **one licence per organisation** |
| OBS plugin, ZComms | Licence-free, out of scope |
| Billing | **Stripe** |
| Seller of record (2026-12-19) | **Hybrid.** Self-serve buys through Stripe Checkout with **Managed Payments** (Stripe is merchant of record and handles sales tax, VAT and GST); larger customers buy on **quotes and invoices** on standard Stripe Billing with **Stripe Tax** (CoreVideo is the seller for those deals) |
| Invoicing for larger customers (2026-12-19) | **In phase 4**: quotes, net terms, bank transfer |
| Trial (2026-12-19) | **Unlimited, watermarked.** A signed-in organisation with no seat runs Pro and Edge with a watermark on every output; a paid or granted seat removes it. No card, no Stripe trial |
| Free licences | **Only the owner** can give licences, free, to whoever the owner chooses |
| Build approach | **A: build it ourselves on Cloudflare** |
| Hosts | `questions.`, `tally.`, `remote.`, `manage.corevideo.io` |

## 4. Approaches considered

- **A. Build it ourselves on Cloudflare (chosen, owner).** `manage.corevideo.io` grows out of the remote
  gateway's directory (Google OIDC, admin-added accounts, audit log already built in PR #1474). We add
  Microsoft sign-in, organisations, machines, seats, leases and Stripe. The platform issues its own signed
  tokens; every product and service trusts them. For: one platform already in use, no per-user fees
  (unlimited crew), customer accounts stay ours. Against: we own an identity system's security, so a
  security review gates customer launch (section 11).
- **B. Hosted identity provider (WorkOS/Clerk/Auth0) plus our own licence service.** Organisations, invites,
  MFA and enterprise SSO out of the box. Rejected: cost grows with users while crew is unlimited, a second
  vendor in every sign-in, organisations stored in two places.
- **C. Bought licensing (Keygen-style) plus B.** Rejected: floating seats, cloud leases, never-on-air and
  free grants would be bent into someone else's model; three vendors in the path.

## 5. Architecture

```
                    Google / Microsoft (sign-in only)
                                 |
  browser (people) ── manage.corevideo.io ── Stripe (Checkout, Portal, webhooks)
                         |  Platform Worker: orgs, people, machines, seats, grants,
                         |  shows, invites, audit, token + lease issuer, JWKS
                         |  (D1 database; signing keys in Worker secrets)
                         |
            public keys (JWKS), cached by everyone
       ┌─────────────┬───────────────┼───────────────┬──────────────┐
  questions.      tally.         remote.           CVP (Pro)      Edge, Volt
  corevideo.io    corevideo.io   corevideo.io      Win + Mac      servers
  (Mukana         (panelist      (TD/A1 relay,
   streams)        pages)         ShowRoom DOs)
```

- **One Platform Worker** at `manage.corevideo.io` owns all records and issues all tokens and leases. It is
  the only writer of account data.
- **Services verify locally.** questions, tally, remote and the products verify tokens with the platform's
  public keys (JWKS at `https://manage.corevideo.io/.well-known/jwks.json`, ECDSA P-256 / `ES256`, `kid` per key). They
  cache the key set and keep working on the cached keys when the platform is down. Revocation reaches
  services through short access-token lifetimes and a small revocation feed (section 7.4), not through a
  call per request.
- **Separate Workers, separate deploys (call).** A questions or tally deploy can never take down remote or
  sign-in mid-show. Services that need a live platform answer (very few) use a Cloudflare Service Binding,
  never a public round trip.
- **Storage (call):** D1 (SQLite) for platform records, because admin views need cross-organisation queries
  and the remote gateway's single global `Directory` Durable Object would serialise every sign-in and
  lease renewal. Durable Objects stay where live state lives: one `ShowRoom` per show (remote), one event
  object per Mukana event (questions), tally's per-show object. The `Directory` in PR #1474 is migrated
  into the Platform Worker before the gateway is ever deployed, so there is never a second account store.
- **Code home (call):** the CVP monorepo, `services/platform` (new), `services/questions` (moved from
  `iamfatness/MukanaAPI-cloudflare`, history kept), `services/tally`, `services/remote-gateway`. Edge and
  Volt stay in their repos and consume a small shared client spec (section 9).

## 6. Data model

All records except platform-level ones carry `org_id`, and every query is scoped by it (section 11).

| Record | Key fields |
|---|---|
| **Organisation** | id, name, status (active / suspended), created, Stripe customer id |
| **Person** | id, primary email, name; linked sign-ins (provider + subject: Google `sub`, Microsoft `oid`+`tid`) |
| **Membership** | person, org, org role (`owner`, `admin`, `member`), crew role (`td`, `a1`, `a2`, `gfx`, `producer`), product access (Pro, Edge, Volt), optional show allow-list |
| **Platform role** | person, `platform_admin` (support: read any org, act on its behalf, audited), `licence_granter` (owner only; section 8.3) |
| **Machine** | id, org, product (`pro`, `edge`, `volt-server`), name, OS, kind (`venue` / `cloud`), public key thumbprint, signed in by, last seen, status |
| **Seat pool** | org, product, `purchased` (from Stripe), `granted` (sum of active grants), `in_use` (derived from live leases) |
| **Grant** | id, org (or pending invite email), product, quantity, starts, ends (nullable = open-ended), note, created by |
| **Subscription** | org, Stripe subscription id, channel (`self_serve` = Managed Payments Checkout, `invoiced` = quote), status, items (product → quantity), current period end, grace-until, last applied Stripe state (section 8.7) |
| **Billing operation** | org, kind (checkout, seat change, cancel, quote), idempotency key, request parameters, Stripe object id, state; recorded before every Stripe call (section 8.7) |
| **Stripe event** | Stripe event id (unique), type, received, applied; marks an event processed in the same transaction that applies it |
| **Show** | id, org, name, slug (used in tally and remote URLs), Mukana event (nullable), machines assigned, crew allow-list |
| **Integration secret** | org, kind (`mukana-session`), encrypted value, set by, set at |
| **Invite** | org (or new-org), email, membership or grant to apply, expiry, used |
| **Audit** | time, actor (person / machine / platform), org, action, target; never secrets, tokens or question text |

A person can belong to many organisations (a freelance TD); sign-in on a machine and in the browser picks
one.

## 7. Identity and tokens

### 7.1 People

- Sign in at `manage.corevideo.io` with Google or Microsoft (OIDC, code + PKCE, `state`, `nonce`). Reuse the
  remote gateway's OIDC code. Microsoft uses the `common` endpoint so any tenant can sign in; the person is
  matched by `oid`+`tid` after first bind.
- **First sign-in (owner): join or create.** A person who signs in and belongs to no organisation sees
  two choices:
  - **Join an existing organisation**, in one of two ways:
    - an **invite** from an org admin (email or link), which joins at once with the membership the invite
      names;
    - a **join request**: the person enters the organisation's **join code** (shown to its admins in
      `manage`, rotatable), and the request waits until an org admin approves it and picks the role.
      Until then the person is in no organisation and has no access.
  - **Create a new organisation**: the person becomes its `owner`. A new organisation has **no seats**
    until the owner grants some or (from phase 4) it buys them, so creating one costs nothing and unlocks
    nothing by itself (call).
  - No automatic joining by email domain in v1 (call: a shared domain such as gmail.com would let strangers
    in; add later as an opt-in setting per organisation with a verified domain).
- People who sign in from a pending grant or invite skip the choice and land in that organisation.
- An org with members can never be created twice by mistake from the same invite; a person already in one
  organisation can create or join more from the organisation switcher.
- Browser session: HttpOnly, Secure, SameSite=Lax cookie on `manage.corevideo.io`; CSRF token on every
  POST; same-origin checks.
- **Single sign-on to the other web surfaces** (`remote.`, Volt web): they are OIDC clients of the platform
  (authorization code + PKCE against `manage.corevideo.io`). A person already signed in to `manage` goes
  straight through. Each surface keeps its own session cookie on its own host. The first such
  surface is `connect.corevideo.io`: [addendum 2026-12-24](2026-12-24-platform-sso-connect-addendum.md).

### 7.2 Machines (Pro, Edge, Volt server)

- **Device sign-in (call):** the app shows a short code and `manage.corevideo.io/activate`. The person
  opens it on any device, signs in, picks the organisation (and for Pro/Edge, optionally the show), and
  approves. This works on a headless cloud VM and over RDP, and needs no browser on the machine.
  (OAuth 2.0 device authorization grant shape.)
- At sign-in the machine generates a key pair; the private key never leaves it (Windows: DPAPI-protected,
  per user; macOS: Keychain). The platform stores the public key thumbprint. Every token and lease names
  that thumbprint, so **a copied lease or token file does not work on another machine**.
- The machine receives a **refresh credential** (long-lived, rotating on use, bound to the key) and uses
  it to obtain short-lived **access tokens** (1 hour, call) for questions, tally and remote, and to renew
  its **lease** (section 8).
- **Enrolment tokens (call)** for automated cloud images: an org admin creates one in `manage` (product,
  optional show, expiry, max uses). A machine started with it signs itself in and takes a seat, and signs
  out on clean shutdown.
- **Sign out** in the app frees the seat at once. **Release seat** in `manage` (org admin) does the same
  for a machine that is gone.

### 7.3 Access tokens

ECDSA P-256 (`ES256`) signed JWTs, issued only by the platform (call, 2026-12-19: Ed25519 replaced because .NET has no built-in Ed25519; P-256 is native in .NET, CryptoKit, WebCrypto and DPAPI/Keychain). Claims: `iss`, `sub` (person or machine id), `org`,
`kind` (`person` / `machine`), `product`, `roles`, `shows` (allow-list or `*`), `cnf` (machine key
thumbprint, machines only), `iat`, `exp`, `jti`. Services check signature, `exp`, `org`, show access and,
for machine tokens, proof of possession of the key (call: a signed request header such as DPoP; details
left to the builder).

### 7.4 Revocation

- People: suspending a membership ends their `manage` sessions and closes their remote sockets at once
  (the gateway already does this with 4403); their access tokens expire within the hour.
- Machines: revoking a machine stops refresh at once. Services also pull a small **revocation list**
  (machine ids and token `jti`s revoked in the last access-token lifetime) from the platform every minute
  via Service Binding, cached, so a revoked machine loses questions/tally/remote within about a minute.
  If the list cannot be fetched, services keep the last list; they never fail closed on a show.

## 8. Licensing

### 8.1 Leases

- A **lease** is a platform-signed document for one machine: `org`, `machine`, `product`, machine key
  thumbprint, `issued`, `renew_after`, `expires`, `kind`, `tier` (`licensed` or `trial`, section 8.6).
  The app checks it locally against the platform's
  public keys bundled in the build plus the cached JWKS. No network is needed to check it.
- **Venue machines:** lease valid **30 days (owner, 2026-12-20; was a 14-day call)** without contact, renewed quietly in the background
  whenever online (e.g. daily).
- **Cloud machines:** lease valid **a few hours (call: 6 h)**, renewed hourly, so a deleted VM frees its
  seat on its own. Kind is detected at sign-in from cloud metadata services (Azure, AWS, GCP) or set by
  the admin per machine; enrolment-token machines default to cloud.
- A machine holds a seat while its `licensed` lease is unexpired and not released. Seats in use = live
  `licensed` leases. `trial` leases take no seat.

### 8.2 Never on air

- **The licence is only enforced at app launch.** A running app with an expired, revoked or seatless lease
  shows a warning (Studio info bar: "Licence: sign in again before your next launch", with the reason) and
  keeps running every output: Program, stream, record, ISO, NDI, virtual camera, Zoom.
- At launch with no valid lease: the app opens to a sign-in screen and starts no engine. Signed in with a
  `trial` lease, it starts as a watermarked trial (section 8.6). Development builds skip the check and never
  watermark; release builds never skip it.
- **A licence change can only ever make outputs cleaner on air, never worse (call).** A `licensed` machine
  whose seat goes away keeps running clean until it is closed; it starts as a trial at its next launch. A
  `trial` machine that gets a seat (renewal returns a `licensed` lease) drops the watermark at once.
- No reachability check, Stripe call or platform call ever sits on a render, output or Zoom path.

### 8.3 Seats, grants and the owner

- An organisation's available seats per product = Stripe `purchased` + active `granted`.
- Sign-in on a machine takes a seat if one is free; otherwise it gets a `trial` lease (section 8.6), and the
  app says the organisation has no free seats and lists, for org admins, which machines hold them (with
  Release) and how to add seats.
- **Grants are the owner's alone (owner).** `licence_granter` is a separate platform flag held only by the
  owner, not by every platform admin. Platform admins can view and support organisations but cannot create
  seats.
- A grant gives an organisation (or an email that has no organisation yet) N seats of Pro, Edge or Volt,
  open-ended or with an end date, with a note. Granting to a new email sends an invite; their organisation
  is created with the seats already on it on first sign-in, and they never see a payment screen.
- Free and paid stack. Grants are never touched by Stripe events.
- **Founding organisation:** the owner's organisation is created at the owner's first sign-in (bootstrap
  email held as a Worker secret, as in the remote gateway), with `licence_granter` and an open-ended grant
  the owner sets.

### 8.4 Seat count falls below use

Lowering seats (admin change, failed payment, ended grant) never kicks a machine. Machines over the count
cannot renew a `licensed` lease; the org admin chooses which to sign out. Their leases run out naturally,
the never-on-air rule still holds, and at their next launch they start as a trial (section 8.6).

### 8.5 Volt

- One Volt licence per organisation (owner): on or off, unlimited users, any number of servers.
- Self-hosted Volt servers sign in like machines (product `volt-server`, no seat taken) and hold a lease
  with the venue grace, so an on-prem newsroom keeps running when the platform is unreachable.
- Hosted Volt (run by the owner, `VOLT_TENANCY=on`): the tenant is the organisation; the licence switches it
  on.

### 8.6 Trial: unlimited and watermarked (owner, 2026-12-19)

- **Who:** any signed-in organisation with no free seat for the product. Signing in is still required (the
  trial belongs to an organisation, so a seat can be added later without reinstalling). No card, no time
  limit, no Stripe trial, any number of trial machines.
- **What:** the full product. Pro and Edge composite a CoreVideo watermark onto **every output**: Program,
  stream, record, ISO, NDI output, virtual camera, Zoom send (owner confirmed 2026-12-20; incoming NDI sources
  stay clean). Operator monitors and multiview are not outputs and stay clean. Studio shows a persistent info bar: "Trial: outputs are watermarked. Add a seat to remove it."
  with a link to the organisation's billing page.
- **How it is removed:** a paid seat (section 8.7) or an owner grant (section 8.3). Both produce a `licensed`
  lease; there is no other switch.
- **Engine (call):** the watermark is one stage, applied once, after the Program composite and before the
  output fan-out, so every output gets the same mark and no output can be missed. With a `licensed` lease
  the stage does not run at all: licensed outputs stay bit-identical to builds without the stage (outputs
  release gate). ISO recordings take the same stage per ISO feed.
- **Look (owner, 2026-12-20):** a fixed PNG overlay, composited by that one stage; the app offers no way to
  remove, move or hide it. Small, corner-placed, fixed opacity, legible but not show-destroying; the PNG is
  designed with the impeccable skill and approved by the owner before phase 2 merges.
- **On air:** section 8.2. A watermark can appear only at launch and can disappear at any time.
- **Tampering (call):** the trial rests on the signed lease. No anti-tamper or obfuscation work; a patched
  binary is a licence breach, not an engineering problem.
- **Volt** has no trial: it is on or off per organisation (section 8.5).

### 8.7 Billing with Stripe (owner, 2026-12-19)

Planned with Stripe's implementation planner (2026-12-19, sandbox `CoreVideo sandbox`) and adapted to this
platform. Stripe only ever changes `purchased` seat counts; it never touches grants (section 8.3), never sits
on a sign-in, renewal or render path (section 11), and is never called from an app.

**Catalogue (owner sets prices in Stripe, never in code).**

| Stripe product | Price model | Platform meaning |
|---|---|---|
| CoreVideo Pro seat | Per seat, monthly and annual | `purchased` Pro seats = quantity |
| CoreVideo Edge seat | Per seat, monthly and annual | `purchased` Edge seats = quantity |
| CoreVideo Volt | Flat, quantity 1, monthly and annual | Volt licence on |
| CoreVideo Connect user | Per user, monthly and annual (all features) | `purchased` Connect users = quantity; each Pro seat also includes 5 Connect users (owner, 2026-12-24) |
| CoreVideo Connect event pass | One-time; one unit = 10 users for 7 days | Connect users raised by 10 × quantity for 7 days from payment |
| CoreVideo Remote video hours | One-time prepaid pack; one unit = 100 viewer-hours | Pack hours, usable for 12 months from purchase (owner, 2026-12-24) |

- Code finds prices by **lookup key** (`pro_seat_monthly`, `pro_seat_annual`, `edge_seat_monthly`,
  `edge_seat_annual`, `volt_org_monthly`, `volt_org_annual`, `connect_seat_monthly`,
  `connect_seat_annual`, `connect_event_pass`, `remote_hours_100`), so the owner can change a price in the
  Dashboard (new price, move the lookup key) without a deploy. Code knows what a unit contains (100 hours,
  10 users for 7 days), never what it costs. Proposed prices, not final (owner, 2026-12-24): Pro $49/mo or
  $468/yr; Edge $19/mo or $180/yr; Connect $10/user/mo or $96/yr; event pass $29 per 10 users;
  100 viewer-hours $25.
- **Remote video hours (owner, 2026-12-24).** Remote control, tally and the audio-only A1 page are free and
  unmetered. Only Remote video viewers are metered, as viewer-minutes per organisation. Each Pro seat
  includes 20 viewer-hours a month (resets monthly, no roll-over). Each trial organisation also gets a one-time 2 viewer-hours, shared across the organisation, never reset (owner, 2026-12-24). Extra hours are prepaid packs bought by
  one-time Checkout with Managed Payments; pack hours roll over for 12 months from purchase. The month's
  allowance is used first, then the oldest pack. At zero, new video sessions are refused and live ones end
  at the next minute boundary with a status; control and audio keep working, so a show never breaks over
  billing. Manage alerts at 80% used and at 0 and has a Usage view (labels and values only). No usage
  meters and no billing in arrears. Our viewer-minutes are reconciled monthly against Cloudflare Realtime
  usage in a report the owner reads; a drift over 10% flags. Plan: phase 4 landing L5.
- Connect's own seat enforcement lives in CoreVideo Connect; the platform publishes the entitlement it reads.
- Every product carries a product tax code that is eligible for Managed Payments (software / SaaS, business
  use), set by the owner from Stripe's eligible list.
- Subscriptions use Stripe's **flexible billing mode**.

**One Stripe customer per organisation.** Created by the platform on the first billing action (idempotency
key derived from the org id), with `metadata.org_id`; its id is stored on the organisation. One active
subscription per organisation (call): a second Checkout is refused while one is active; changes go
through the existing subscription.

**Self-serve channel: Checkout with Managed Payments.**

- Org `owner` or `admin` chooses products, seat counts and interval on `manage`; the Worker records a
  billing operation, then creates a Checkout Session (`mode: subscription`, `managed_payments.enabled`,
  hosted page, line items by lookup key, adjustable quantity on seat items, `client_reference_id` = org id,
  `subscription_data.metadata.org_id`), and answers with an HTTP 303 to the session URL.
- Managed Payments sets tax, payment methods, receipts, invoices and statement descriptors itself; the
  Worker does not send `automatic_tax`, `tax_id_collection`, `payment_method_types`,
  `subscription_data.invoice_settings` or `custom_text` on these sessions.
- **Seat changes and cancel are on `manage`, not the Customer Portal:** Managed Payments customers manage
  payment details and receipts in Stripe's Link app, so `manage` changes quantities (with proration) and
  cancels at period end through the Subscriptions API. Each change is a recorded billing operation with its
  own idempotency key.

**Invoiced channel: quotes on standard Billing with Stripe Tax.**

- A platform admin starts a quote from the organisation's page on `manage` (so `metadata.org_id` and the
  customer are always right), then finishes and sends it in the Stripe Dashboard. Accepting the quote
  creates the subscription.
- `collection_method: send_invoice`, net terms (default 30 days, per quote), payment by bank transfer
  (`customer_balance`), ACH or card on Stripe's hosted invoice page; Stripe Tax (`automatic_tax`) with the
  customer's tax ID on the invoice. Invoice reminders on.
- CoreVideo is the seller on these invoices, so the owner registers for tax where invoiced customers are
  (Stripe Tax threshold monitoring warns first).
- Invoiced customers use the **Stripe Customer Portal** for invoice history, tax IDs and payment methods;
  seat changes go through a new quote or the Dashboard, not self-serve.
- Bank transfers land in the customer's cash balance; anything Stripe cannot match automatically shows on
  the owner's billing view to apply by hand.

**Webhooks (one endpoint, `POST /stripe/webhook` on the Platform Worker).**

- Signature checked with `constructEventAsync` on the raw body against `STRIPE_WEBHOOK_SECRET`.
- Events: `checkout.session.completed`, `customer.subscription.created`, `.updated`, `.deleted`,
  `invoice.paid`, `invoice.payment_failed`, `invoice.payment_action_required`, `quote.accepted`; for packs and
  passes also `checkout.session.async_payment_succeeded`, `charge.refunded`, `charge.dispute.created`,
  `charge.dispute.closed` (a refund or dispute removes unused pack hours).
- For each event: find the organisation by `metadata.org_id`, check it matches the organisation stored for
  that Stripe customer (reject and alert on mismatch; a subscription with no `org_id` is rejected and
  alerted, never guessed), **retrieve the subscription fresh from Stripe** and apply that, not the event
  payload. Record the event id in the same D1 transaction that applies it; a repeat is a no-op. Never order
  by `event.created`; the fresh object is the truth, applied with compare-and-set on the stored state.
- If the organisation row is not ready yet, answer an error so Stripe retries.

**Status to seats (call).**

| Subscription status | `purchased` | Note |
|---|---|---|
| `active` | item quantities | |
| `past_due` | item quantities until `grace-until` | `grace-until` = first failure + 14 days (call); `manage` shows a banner to org admins |
| `unpaid`, `canceled`, `incomplete_expired`, past grace | 0 | Machines are never kicked (section 8.4); they renew as trials |
| `incomplete` | 0 | Checkout not finished |

- Revenue recovery: Smart Retries, failed-payment emails and automatic card updates on; after the last retry
  the subscription is marked `unpaid` (so paying the open invoice restores it). Configured in the Dashboard.
- Invoices carry CoreVideo branding (logo, colour, footer) on the invoiced channel.

**Keys and modes.**

- `STRIPE_SECRET_KEY` is a **restricted key** (`rk_`) with only what the Worker uses (Customers, Checkout
  Sessions, Subscriptions, Quotes write; Products, Prices, Invoices read); `STRIPE_WEBHOOK_SECRET` per
  endpoint. Both are Worker secrets, local values in `.dev.vars`; sandbox and live keys never share an
  environment.
- Sandbox only until phase 5 closes (section 11). Managed Payments must be enabled in the Dashboard and pass
  Stripe's eligibility review before live mode.

**Tests.** Routes and the webhook handler tested with Stripe mocked: a retried request, a retry after
completion, a duplicate event, an older event after a newer one, an event before the org row exists, a
mismatched `org_id`. End to end in the sandbox with the Stripe CLI forwarding events and **test clocks** for
renewal, failed card, grace expiry and recovery.

## 9. Products and services on the platform

### 9.1 CoreVideo Pro (Windows and Mac)

- First launch of an account-aware build: "Sign in to CoreVideo" with the device code. Existing v1.x
  settings are kept.
- The machine is optionally attached to a show; Settings shows organisation, show, seat status, lease
  expiry and Sign out.
- The tally key field and the planned Mukana Access key field are replaced by the machine token. The Mukana
  source becomes "Questions for this show" (event comes from the show record).
- Remote: CVP dials `remote.corevideo.io` with its machine token instead of a pasted show secret.
- The Zoom sign-in (OAuth broker on `corevideo.iamfatness.us`) is unchanged and separate.

### 9.2 CoreVideo Edge

- Signs in the same way (Edge seat).
- **Auto-config (call):** an Edge attached to the same show publishes its feed endpoints (NDI names, SRT
  addresses, slot map) to the platform; Pro on that show reads them and offers the Edge feeds as sources.
  Discovery is a convenience: Pro keeps working from its last-known config when the platform is
  unreachable, and manual NDI/SRT setup still works.

### 9.3 CoreVideo Volt

- "Sign in with CoreVideo" replaces Volt's own Google/Microsoft sign-in (Volt becomes an OIDC client of the
  platform). Org membership and product access are central; Volt keeps its newsroom roles (writer,
  approver, viewer, the existing approval rules) **(call)**.
- A Volt show and a CoreVideo show are the same show record.

### 9.4 questions.corevideo.io (Mukana)

Phase 0 (now, on `questions.iamfatness.us`, no CVP change):

1. Remove `all-questions` and `dump-all` from REST and WebSocket.
2. Every path served is either a live stream or a shared cached read:
   - `qs_liveQ`, `panel_list`, active `panel_hands`: live streams (already).
   - `panelist` (`panel_onlinelist`): stream it while the event is running (call), or keep the existing
     time-limited cache; in both cases concurrent requests share one in-flight read (single-flight).
   - `all-hands` fallback when `panel_list` is permission-denied: time-limited cache plus single-flight,
     never a read per call.
3. **Event allowlist** (`officehours` to start), a Worker variable until the show record exists; unknown
   events get 404 and never open a Firebase stream.
4. Per-event cap on one-shot reads (a fixed budget per minute) on top of the per-IP limiter.
5. Shut down the old Hetzner instance (`162.55.189.252`); whoever holds that host does it.
6. Tell Chris: the server was ours, it is being shut down, and our Cloudflare service holds one stream per
   event.

Later (phase 3): moves to `questions.corevideo.io`; requires a machine or person token of the show's
organisation (this is when the API is locked to CVP, owner); the allowlist becomes "events attached to
shows". The Mukana credential is stored as an organisation **integration secret**. Today the only
credential is the owner's personal browser session, copied out with a DevTools script, so **in phase 3
questions works for the founding organisation only (call)**. Questions for other organisations waits
until Mukana (Chris) offers a supported way for a customer to get a credential with read access to the
paths we stream; the integration-secret record is built so that needs no redesign.

### 9.5 tally.corevideo.io

Publishing requires a machine token for the show's organisation instead of the shared `PUBLISH_KEYS`.
Panelist pages stay PIN-only (ruling 2026-12-12). The show slug comes from the show record.

### 9.6 remote.corevideo.io

The gateway's `Directory` moves into the platform (section 5). Crew sign in through the platform (SSO),
are org members with a crew role (unlimited), and can open the organisation's shows their allow-list
permits. Invite links stay as the guest fallback. CVP connects with its machine token.

## 10. Migration and hosts

| Today | New | Plan |
|---|---|---|
| `questions.iamfatness.us` | `questions.corevideo.io` | Both served by the same Worker through a deprecation window; old host keeps phase-0 rules (no key) until no supported build uses it |
| `tally.iamfatness.us` | `tally.corevideo.io` | Same; old host keeps accepting `PUBLISH_KEYS` for v1.4/v1.5 builds; panelist links on either host work |
| `remote.corevideo.io` (not deployed) | same | Deployed with platform sign-in from the start |
| (none) | `manage.corevideo.io` | New |
| `corevideo.iamfatness.us` Zoom broker | unchanged | Never moves |

- **No build ships a host until that host answers in production** (release gate; extend the
  production-endpoints check that already guards the Zoom broker).
- **Existing users:** nobody signs in today (owner), so there are no accounts to migrate. The first
  account-aware release asks every user, beta testers included, to sign in and join or create an
  organisation (section 7.1). The owner grants seats to testers' organisations (or invites them by email
  with a grant). Builds before that release keep working on the old hosts during the deprecation window.
- **Beta builds are release builds (call):** packaged `beta-*` and `vX.Y.Z` builds enforce the licence; only
  local developer builds (a compile-time flag, never set by the packaging scripts) skip it.
- The deprecation window ends, and old keys are removed, only when the owner says so.

## 11. Security and resilience

- **Tenant isolation:** every data query is scoped by `org_id` from the verified token, never from the
  request body. A test suite tries every endpoint with another organisation's token and must get 404/403.
- **Keys:** ES256 (P-256) signing keys in Worker secrets, `kid` per key, rotation with overlap (old key stays in
  JWKS for the longest lease lifetime). Builds bundle the current public keys.
- **Secrets at rest:** integration secrets (Mukana sessions) encrypted with a Worker-secret key; never
  logged, never returned after being set.
- **Rate limits:** sign-in, device-code polling, activation, admin writes, lease renewal.
- **Audit:** every sign-in, grant, seat change, machine sign-in/out/release, show change, integration secret
  change, platform-admin action on another org, billing operation, applied Stripe event, quote started.
- **Security review gates paid launch (call):** beta testers create or join organisations from phase 2
  on, but those organisations only get seats from the owner's grants. An independent review of the
  platform (identity, tokens, leases, isolation, Stripe webhooks) must close before Stripe takes live
  payments or self-serve sign-up is announced publicly. Before that, the isolation suite (above) must be
  green for every release.

Outage behaviour (must hold, and is tested):

| Down | Running show | Next launch |
|---|---|---|
| Platform | Unaffected; services verify on cached keys | Starts on the cached lease (within grace) |
| Stripe | Unaffected | Unaffected (Stripe is never on the sign-in or renewal path) |
| A service (e.g. questions) | That feature degrades as today (hands/questions stale); Program unaffected | Unaffected |
| Internet at venue | Unaffected; connected features degrade | Starts on the cached lease |

## 12. Phases

Each phase ends with something working that the owner can test, and gets its own plan.

| Phase | Delivers | Done when |
|---|---|---|
| **0. Questions hardening** | Section 9.4 phase 0 on `questions.iamfatness.us`; Hetzner box off | Owner's show runs questions and hands normally; Worker logs show no one-shot reads per request; full-download endpoints return 404 |
| **1. Platform core** | `manage.corevideo.io`: Google + Microsoft sign-in, join-or-create onboarding (invites, join codes, new orgs), organisations, people, roles, shows, audit, owner grants, machines, device sign-in, tokens, leases, JWKS; founding org | Owner signs in, grants seats to a test org; a second person joins it by join code and a third creates their own org; a test client completes device sign-in and gets a lease; isolation suite green |
| **2. CVP sign-in and licence** | Windows then Mac: device sign-in, lease cache, launch gate, Settings, Sign out, never-on-air, watermarked trial (section 8.6) | Fresh install cannot start without sign-in; a signed-in org with no seat runs with the watermark on every output, and gaining a seat removes it live; licensed outputs pass the outputs release gate unchanged; a signed-in machine survives 30 days offline (clock-shifted test) and a platform outage mid-show (drill) with zero output impact |
| **3. Services on the platform** | questions, tally, remote on `corevideo.io` with token checks; per-org Mukana secret; old hosts in deprecation mode | CVP on the founding org drives tally, questions and remote with no pasted keys; a second org's token sees nothing |
| **4. Stripe** | Section 8.7: catalogue by lookup key, Checkout with Managed Payments, seat change and cancel on `manage`, quotes and invoices with Stripe Tax, Customer Portal for invoiced customers, webhooks, failed-payment grace | In the sandbox: a trial org buys Pro seats by Checkout and its machine drops the watermark; it changes seat count on `manage`; a second org accepts a quote and pays its invoice by bank transfer (test); a failed card on a test clock follows the grace table and the machine starts as a trial at next launch; duplicate and out-of-order events change nothing |
| **5. Security review and paid launch** | Independent review, fixes, Google consent screen published, Managed Payments eligibility passed, Stripe live mode | Review findings closed; first paying organisation |
| **6. Edge** | Edge sign-in (Edge seat), show attach, auto-config into Pro | An Edge on the same show appears as Pro sources with nothing typed |
| **7. Volt** | Sign in with CoreVideo, org licence, server leases, hosted tenancy mapped to orgs | A Volt server signs in to an org; its users sign in with CoreVideo accounts |
| **8. Retire** | Old hosts and keys removed on owner's word | — |

Phases 0 and 1 can run in parallel. The remote programme (#1470 to #1475) keeps merging as planned (call),
but its gateway is not deployed until phase 1 provides accounts: phase 1 lifts the gateway's Google OIDC,
session and audit code into `services/platform`, and the gateway is switched to platform tokens before its
first deploy, so it never ships with its own account store.

### 12.1 How each piece gets built (owner, 2026-12-19)

Every phase plan has an **Execution** section that says, per task, whether it is built **native** (by the
session itself) or **subagent-driven** (a fresh implementer per task, a fresh reviewer per task), and which
model does the building and the reviewing. The rules:

| Kind of task | Method | Builds | Reviews |
|---|---|---|---|
| Small, test-first change inside one service, few interfaces with other tasks, mistakes caught by tests and live checks | Native | session model (Opus) | one fresh whole-branch reviewer on the most capable model (Fable today) |
| Concurrency, caching, retries, anything time-dependent | Native or subagent, per plan | Opus | add a **per-task** fresh reviewer on the most capable model |
| Security-critical: sign-in, tokens, leases, keys, proof of possession, tenant isolation, Stripe webhooks, licence enforcement in the apps | **Subagent-driven** | Opus | fresh per-task reviewer on the most capable model, briefed to attack (not to confirm), plus the whole-branch review |
| Many tasks that share interfaces (a new service, a new app surface) | **Subagent-driven** | Opus | per task (Sonnet for spec-compliance checks), whole branch on the most capable model |
| Mechanical: docs, config, copy, renames, fixture updates | Folded into the task that needs it; if separate, subagent | Sonnet | covered by the task or branch review |
| UI surfaces (`manage`, sign-in screens, Settings) | Subagent with the impeccable skill | Opus | design review with impeccable, then the branch review |
| Production deploys, DNS, owner-facing verification, anything needing the owner's yes | **Native only, never delegated** | session | owner |
| Search and lookups (where is X used) | Explore subagent | Haiku or Sonnet | n/a |

- "Most capable model" means the strongest model available at execution time; the plan names it, and the
  executor checks it is still the strongest before starting.
- Reviewers never receive the implementer's conclusions, only the task, the spec section and the diff.
- **Merge as we go, never stack (owner, 2026-12-19).** A phase lands on `main` in a few PRs, each branched
  from fresh `main`, reviewed and merged before the next starts. A PR is never based on another open PR.
  Landing undeployed code is safe because deploys are separate and need the owner's yes. Main that is red
  after a merge is fixed before anything new starts.
- Phase 5 (security review) is never done by the agents that built the code: fresh reviewers on the most
  capable model per area (identity, tokens and leases, isolation, Stripe), then an external human review.

Owner steps (only the owner can do these; plans wait on them, call):

- Confirm the `corevideo.io` zone is on the Workers account (step 1 of the production-endpoints checklist;
  `ops.` and `telemetry.` do not resolve yet).
- Create the Microsoft Entra multi-tenant app registration (publisher verification when available).
- Publish the Google consent screen (`/privacy`, `/terms` live) before outside testers sign in.
- Say yes to each production deploy and DNS change, as for tally today.
- Shut down the old Hetzner MukanaAPI host (or ask whoever holds it to).
- Stripe (before phase 4 testing): set price points and create the catalogue in the sandbox (section 8.7),
  enable Managed Payments in the Dashboard and accept its terms, set invoice branding and revenue-recovery
  settings, create the restricted key and put it in with `wrangler secret put`. Before live mode (phase 5):
  pass Managed Payments eligibility, add tax registrations for where invoiced customers are, live keys.
- Approve the trial watermark design (section 8.6) before phase 2 merges.

## 13. Left to the builder

- D1 schema details, migrations, indexing.
- Exact device-code UX copy and polling intervals (within the rate limits).
- Proof-of-possession mechanism for machine tokens (DPoP or a simpler signed header), as long as a copied
  token or lease does not work on another machine.
- Cloud detection specifics.
- Revocation-list format.
- How the `manage` web app is built (follow the remote gateway's plain HTML/JS pattern unless there is a
  reason not to), designed with the impeccable skill.
- Test harness for clock-shifted lease tests and outage drills.

### Calls made while planning phase 1 (2026-12-19)

Gaps found when the phase 1 plan was written, settled as calls for the owner to check:

1. **Signing is ES256 (P-256), not Ed25519.** .NET has no built-in Ed25519; P-256 is native in .NET,
   CryptoKit, WebCrypto, DPAPI/CNG, Keychain and the Secure Enclave. Machine keys are P-256 too.
2. **Show access lives on the membership only** (its show allow-list). The show record has no separate
   crew list.
3. **No email sending in phase 1.** Invites and grants to an email produce a link that the admin (or the
   owner) sends. Email delivery can come later.
4. **Only Google-verified emails are matched** against invites, pending grants and the bootstrap owner.
   Microsoft sign-ins join by invite link or join code, because Microsoft does not guarantee the email
   claim.
5. **Over the seat count:** while seats in use exceed seats available for a product, no machine of that
   product renews until an org admin releases enough (section 8.4 made exact).
6. **"No free seats" is shown on `/activate`**, with the holders and a Release button for org admins,
   because device approval happens in the browser. Since the trial ruling (2026-12-19, section 8.6) the
   activation still completes, with a `trial` lease, and the page offers adding seats.
7. **Person tokens** carry a `products` array and no `aud`; nothing issues them until phase 3.
8. **Refresh credentials expire after 90 days unused.**
9. **Show slugs are unique across all organisations,** because they name tally and remote URLs.
10. **No route to appoint other platform admins in phase 1**; the owner is the only one.

## 14. Open questions

None blocking. Recorded for later phases:

- Mukana customer credentials (phase 3, with Chris).
- Price points and plan tiers (Stripe configuration, before phase 4; the product shape is settled in
  section 8.7).
- Managed Payments eligibility review outcome (before phase 5). If Stripe declines, the self-serve channel
  falls back to Checkout with Stripe Tax and the Customer Portal; nothing else in section 8.7 changes.
- Enterprise SSO (after paid launch, on demand).
