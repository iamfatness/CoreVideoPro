# Platform phase 4: Stripe billing Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Organisations buy CoreVideo seats with Stripe, sandbox only. Self-serve buyers pay through Checkout with Managed Payments, and change seats or cancel on `manage.corevideo.io`. Larger customers buy on quotes and invoices with Stripe Tax and use the Customer Portal. A paid Checkout raises the org's `purchased` seats through the webhook with no manual step. A running CVP trial picks the seat up on its next renewal (the 5 min trial loop or Check now) and drops the watermark live.

**Architecture:** Billing is one new area of the existing Worker, `services/platform/src/billing/`. Stripe is reached only through a thin port, `StripeApi` (`src/billing/stripe.ts`), built on `stripe` (stripe-node) with the fetch HTTP client and the SubtleCrypto provider. Tests serve a fake `api.stripe.com` by spying on the global fetch, the same way `test/fakeIdp.ts` fakes the identity providers. The webhook never trusts a payload: it retrieves the object fresh, checks `metadata.org_id` against the org's stored customer, and writes the subscription state, its seat rows and the event id in one D1 batch with compare-and-set. `purchased` is not a stored number. It is SQL over `subscriptions` + `subscription_seats`, evaluated at `now` (`purchasedSql`). It joins `grantedSql` in one `seatsSql`, which the existing conditional lease upsert uses, so grace expiry needs no cron and the race rules of phase 1 hold unchanged. Stripe is never on a sign-in, renewal, lease or render path.

**Tech Stack:** TypeScript 5.9.3, Cloudflare Workers + D1, `stripe` **23.3.0** (pinned; API version `2026-11-18.endive`), vitest 5.1.2 with `@cloudflare/vitest-plugin` 1.13.0, wrangler 4.176.0, Stripe CLI (sandbox E2E only).

**Spec:** `docs/superpowers/specs/2026-12-19-corevideo-platform-design.md`. Section 8.7 and section 12 row "4. Stripe" set the scope. Sections 8.2, 8.3 (Stripe changes only `purchased`, never grants), 8.4 (nobody is kicked), 8.6 (trial), 11 (security, sandbox only) and 12.1 (execution, owner steps) bind. The wire contract this plan extends is `docs/reference/platform-api.md` (C6, C7 R1-R51, "Grants and seat pools", "Leases and seats").

**Target repo:** the CVP monorepo, `services/platform/` (paths below are relative to it unless they start with `docs/`, `native-shell/` or `.github/`). Each landing gets its own worktree from fresh `origin/main`, for example
`git -C D:\dev\cvp-platform-phase4 fetch origin && git -C D:\dev\cvp-platform-phase4 worktree add -b feat/platform-billing-webhook D:\dev\cvp-billing-l1 origin/main`.

**Out of scope:**
- Live mode, live keys, the Managed Payments eligibility review and tax registrations (phase 5).
- The Mac (on hold).
- Interval switching (monthly to annual) on an existing subscription: cancel and buy again, or a new quote.
- Usage-based prices, coupons and Stripe trials. The trial is the watermark (spec 8.6).
- Email sending.

### Stripe facts this plan relies on (checked 2026-12-23)

Verified against docs.stripe.com and the stripe-node 23.3.0 type definitions:
- Managed Payments is enabled per Checkout Session with `managed_payments[enabled]=true`. It needs API version `2025-03-31.basil` or later.
- With Managed Payments, a subscription Checkout must not send `automatic_tax`, `tax_id_collection`, `subscription_data.default_tax_rates`, `payment_method_types`, `payment_method_configuration`, `adaptive_pricing`, `customer_update[name|address]`, `custom_text[submit]`, `subscription_data.invoice_settings` or `invoice_creation`.
- Each product needs a tax code marked "Eligible for Managed Payments".
- Managed Payments subscriptions can only be created through Checkout or Payment Links. The merchant may still update them from the Dashboard or the API. Attached invoice items and one-off invoices outside the billing period are not supported.
- Customers can **cancel or update their subscription in the Link app** on their own. So `customer.subscription.updated` and `.deleted` can come from outside `manage`.
- A customer data-deletion request cancels the customer's Managed Payments subscriptions and deletes their data.
- `subscription.managed_payments.enabled` is on the Subscription object, so the channel can be read from Stripe.
- Flexible billing mode is `billing_mode: {type: "flexible"}` (Checkout: `subscription_data.billing_mode`; Quotes: `subscription_data.billing_mode`). It needs `2025-06-30.basil` or later and has been the default for new subscriptions since `2025-08-27`. It is sent explicitly anyway.
- `stripe.webhooks.constructEventAsync(payload, header, secret, tolerance?, cryptoProvider?)`, `Stripe.createSubtleCryptoProvider()` and `Stripe.createFetchHttpClient()` exist in 23.3.0. The sync `constructEvent` does not work on Workers.
- In the endive API versions, an invoice's subscription is at `invoice.parent.subscription_details.subscription`. An item's period end is `subscription.items.data[].current_period_end`; there is none on the subscription itself.
- `prices.list({lookup_keys: [...]})` takes up to 10 keys.
- Quotes take `collection_method`, `invoice_settings.days_until_due`, `automatic_tax`, `subscription_data.metadata` (copied onto the subscription at acceptance), `subscription_data.billing_mode`, `metadata` and `test_clock`.
- Subscription statuses: `active`, `canceled`, `incomplete`, `incomplete_expired`, `past_due`, `paused`, `trialing`, `unpaid`.

**Not verified; checked in the sandbox by the task that first needs it**, with the fallback named:
- `adjustable_quantity` on a Managed Payments Checkout (Task 5). Fallback: fixed quantities chosen on `/billing`.
- `proration_behavior: "always_invoice"` with `payment_behavior: "pending_if_incomplete"` on a Managed Payments subscription (Task 6). Fallback: `create_prorations` for increases too, so seats rise at once and the proration is billed at the next renewal.
- Managed Payments Checkout for a customer on a test clock (Task 12). Fallback: run the failed-card case on the invoiced channel with a card set to charge automatically.

## Global Constraints

- Stripe only ever changes `purchased`. It never creates, ends or edits a grant (spec 8.3). Available seats per product = `purchased + granted`. No machine is ever kicked when they fall (spec 8.4): only the existing conditional lease upsert decides, now against `seatsSql`.
- Prices live in Stripe. Code names them only by lookup key: `pro_seat_monthly`, `pro_seat_annual`, `edge_seat_monthly`, `edge_seat_annual`, `volt_org_monthly`, `volt_org_annual`. No amount, currency, product id or price id is ever in code, config or a migration.
- One Stripe customer per organisation. It is created on the first billing action with idempotency key `customer:<org_id>` and `metadata.org_id`, and its id is stored on `orgs.stripe_customer_id`.
- Every Stripe write is preceded by a `billing_operations` row, and its idempotency key comes from that row.
- The webhook is `POST /stripe/webhook`. Its signature is checked with `constructEventAsync` on the raw body against `STRIPE_WEBHOOK_SECRET`. Each event's subscription is retrieved fresh and applied with compare-and-set. The event id is written in the same D1 batch. `event.created` is never used for ordering.
- Sandbox only. The Worker accepts only `rk_test_…` / `sk_test_…` keys. Any other value counts as not configured: billing routes answer `503 {"error":"not-configured"}`. An event with `livemode: true` is refused. Phase 5 lifts both on purpose.
- Stripe is never called from a sign-in, device, token, lease, sweep or RPC path, and never from an app (spec 8.7, 11). Leases read D1 only. A Stripe outage changes no lease (spec 11 outage table).
- Who may act:
  - Billing writes on `manage` need org `owner` or `admin` (`org-admin`).
  - A platform admin acting for an org gets `403 {"error":"acting-not-allowed"}` on every billing write, as on R31.
  - Members read the seat summary only.
  - Quotes, the billing overview and alerts need `platform_admin`.
- UI copy: labels, values, actions and status only. No explanatory sentences anywhere, `manage` included (owner, 2026-12-21). Pages follow `src/pages/layout.ts` and `public/*.js`: no inline script or style. The impeccable skill designs them.
- Secrets `STRIPE_SECRET_KEY` (a restricted `rk_test_` key) and `STRIPE_WEBHOOK_SECRET` come from `wrangler secret put` in production and `.dev.vars` locally. They are optional bindings (`src/env.d.ts`, never `secrets.required`): when unset, billing is 503 and everything else deploys and runs.
- Logs and audit never hold a Stripe secret, webhook signature, client secret, Checkout URL, card detail or email beyond the actor columns. A Stripe id in an audit row or log is fine: it is a reference, not a secret.
- Every new route has a row in `docs/reference/platform-api.md` C7 and an `ISOLATION_CASES` entry (`test/isolation.test.ts`). Docs (`README.md`, `platform-api.md`) move with the code in the same task.
- No deploy, secret, webhook endpoint or Dashboard change without the owner's yes, and only in the native deploy tasks.

## Owner prerequisites (Stripe Dashboard, sandbox `CoreVideo sandbox`)

Only the owner can do these (spec 12.1). Each line names the first task that waits on it.

| # | Owner does | First needed by |
|---|---|---|
| O1 | Set the price points (business decision) and create the catalogue. Products: **CoreVideo Pro seat**, **CoreVideo Edge seat**, **CoreVideo Volt**. Each has a monthly and an annual recurring price carrying the six lookup keys above. Volt is flat (licensed quantity 1). Each product has a tax code marked "Eligible for Managed Payments", and the tax behaviour is set. | Task 4 (L1 deploy smoke) |
| O2 | Create the restricted key `rk_test_…` with write on Customers, Checkout Sessions, Subscriptions, Quotes and **Customer portal sessions**, and read on Products, Prices and Invoices. Then `wrangler secret put STRIPE_SECRET_KEY`. (The portal permission is added to the spec 8.7 list; see Rulings.) | Task 4 |
| O3 | Add the webhook endpoint `https://manage.corevideo.io/stripe/webhook` with API version `2026-11-18.endive` and the events `checkout.session.completed`, `customer.subscription.created`, `customer.subscription.updated`, `customer.subscription.deleted`, `invoice.paid`, `invoice.payment_failed`, `invoice.payment_action_required`, `quote.accepted`. Then `wrangler secret put STRIPE_WEBHOOK_SECRET`. | Task 4 |
| O4 | Sign the Stripe CLI in to the sandbox on this PC (`stripe login`), so the agent can run `stripe listen`, `stripe events resend` and test clocks. | Task 4 |
| O5 | Enable Managed Payments (Settings → Managed Payments) and accept its terms. | Task 8 (L2 acceptance) |
| O6 | Checkout settings: terms `https://manage.corevideo.io/terms` and privacy `https://manage.corevideo.io/privacy`. Business support email set (Managed Payments escalations go to it). | Task 8 |
| O7 | Revenue recovery: Smart Retries with a retry window that ends **within 14 days**, then **mark the subscription unpaid**; failed-payment emails on; automatic card updates on. | Task 12 (failed-card case); before Task 8 is better |
| O8 | Invoice settings: branding (logo, colour, footer), default payment methods for invoices (bank transfer `customer_balance`, ACH, card), invoice reminders on. | Task 12 |
| O9 | Stripe Tax: on, origin address set, threshold monitoring on (registrations wait for phase 5). | Task 12 |
| O10 | Customer Portal configuration: invoice history, tax IDs and payment methods on; subscription cancel and update off; default return URL `https://manage.corevideo.io/billing`. | Task 12 |
| O11 | Say yes to each production deploy (L1, L2, L4) and to the CVP beta that carries Task 9. | Tasks 4, 8, 9, 12 |

Before live mode (phase 5, not this plan): pass Managed Payments eligibility, add tax registrations where invoiced customers are, create live keys and a live webhook.

## Rulings made while planning (for the owner to check)

1. **Grace under test clocks.** The `past_due` grace is mainly Stripe's: the retry window (O7) ends within 14 days and marks the subscription `unpaid`, which counts 0 seats. The platform also keeps `grace_until` as a real-time backstop: the first time it sees `past_due`, plus 14 days. Test clocks run Stripe time, not Worker time, so only Stripe's `unpaid` can move in a test-clock run.
2. **Missing or mismatched `org_id`.** The event is answered 409 and not recorded, so Stripe retries for up to 3 days. One alert is raised per Stripe object, not per retry. If the owner fixes the metadata in the Dashboard, the next retry applies it. The org is never guessed.
3. **A second subscription for one org** (two admins paying at once, or a quote accepted beside a self-serve plan). `purchased` sums every counting subscription of the org, so the customer gets what they paid for. An alert asks the owner to refund. A new Checkout first expires the org's previous open session.
4. **`trialing` and `paused` count 0 seats and raise an alert.** The platform never creates either. The spec table does not list them.
5. **The Customer portal permission is added to the restricted key** (O2). The spec 8.7 list lacks it, and the invoiced channel needs it.
6. **A platform admin acting for an org cannot make billing writes** (`acting-not-allowed`). This is support, never purchase, as on R31.
7. **New page `/billing`**, and the CVP links `Add a seat` and `Manage seats` move from `/org` to `/billing` (Task 9, Windows). This is a small CVP change and ships only after `/billing` answers in production.
8. **Seat increases are charged at once** (`always_invoice` + `pending_if_incomplete`), so the new quantity applies only after it is paid. Decreases use `create_prorations`. The sandbox checks this in Task 6, with the fallback above.
9. **Unmatched bank transfers are applied by hand in the Stripe Dashboard.** `/platform` Billing lists the invoiced orgs and alerts, each with a Dashboard link. The platform does no cash application.
10. **A 404 when retrieving a subscription the platform already stores** (data deletion) applies `canceled` (0 seats) and raises an alert. A billing action whose stored customer is gone (`resource_missing`) clears `stripe_customer_id` and creates a new customer.
11. **A test-clock route (R62)**: a platform admin creates an org's Stripe customer on a given test clock, before the org has a customer. It exists only while the key is a test key, else 404.
12. **The webhook gets its own auth kind, `stripe`.** The guard checks the signature, so no handler can run on an unsigned body.

---

## Execution

Follows spec 12.1. "Fable" means the most capable model at execution time; confirm it still is before starting. Reviewers get only the task text, the spec sections it names, the Contract section and the diff, never the implementer's report. The attack brief is: *mint or keep seats without paying, make one org's payment raise another org's seats, replay or reorder events to change seats, make a webhook or billing route act on an unsigned or forged body, make Stripe or the webhook sit on a lease or sign-in path, or leak a secret; report exploits, not style.*

| Task | Method | Builds | Reviews | Why |
|---|---|---|---|---|
| 1. Billing schema, `purchasedSql`, seats math | Subagent-driven | Opus | per-task **Fable, attack** | Seat counting feeds the lease upsert |
| 2. Stripe port, config guard, FakeStripe | Subagent-driven | Opus | per-task Sonnet (spec) | Shared interface for every later task |
| 3. Webhook: verify, resolve, apply | Subagent-driven | Opus | per-task **Fable, attack** (also retries, ordering) | Stripe webhooks |
| 4. L1 deploy and sandbox smoke | **Native only** | session | owner | Production, secrets, webhook endpoint |
| 5. Customer, billing operations, Checkout | Subagent-driven | Opus | per-task **Fable, attack** | Money path, idempotency |
| 6. Seat change, cancel, resume | Subagent-driven | Opus | per-task **Fable** (retries) | Money path, idempotency |
| 7. `/billing` page | Subagent **with impeccable** | Opus | impeccable design review, then Sonnet spec check | UI surface |
| 8. L2 deploy and self-serve acceptance | **Native only** | session | owner | Production, owner verification |
| 9. CVP Windows: `Add a seat` / `Manage seats` open `/billing` | Native | Opus (session) | landing review | Three-line client change with existing tests |
| 10. Quotes and Customer Portal | Subagent-driven | Opus | per-task **Fable, attack** | Cross-org id from a request (platform route) |
| 11. Platform billing view, alerts, test clocks | Subagent **with impeccable** for the page | Opus | per-task Fable + impeccable review | Platform scope, UI |
| 12. L4 deploy and invoiced + failed-card acceptance | **Native only** | session | owner | Production, owner verification |
| 13. Landing review (once per landing) | Fresh subagent | n/a | **Fable**, attack brief + Review Focus | Independent read |

### Landings: merge as we go, never stack (owner)

Each landing branches from fresh `origin/main`, runs Task 13 on its own diff, and merges before the next one starts. Merging is safe because billing is inert until its secrets are set and the owner says yes to the deploy. If `main` goes red after a merge, fix it first. CI stays path-scoped: the existing `platform` job covers L1, L2 and L4, and the Windows jobs cover L3.

| Landing | Branch | Tasks | Leaves working | Gate before merge |
|---|---|---|---|---|
| **L1 Purchased seats + webhook** | `feat/platform-billing-webhook` | 1-3 (+4 after merge) | Any sandbox subscription carrying `metadata.org_id` (made in the Dashboard) raises that org's seats. A trial machine renews licensed. Duplicate events are no-ops. | Task 13; platform job green |
| **L2 Self-serve** | `feat/platform-billing-checkout` | 5-7 (+8 after merge) | A trial org buys by Checkout, changes seats and cancels on `/billing`. The machine drops the watermark live. | Task 13 + impeccable review; platform job green |
| **L3 CVP link** | `feat/cvp-billing-link` | 9 | `Add a seat` and `Manage seats` land on `/billing` | Task 13; Windows jobs green; `/billing` answering in production (Task 8 done) |
| **L4 Invoiced** | `feat/platform-billing-invoiced` | 10-11 (+12 after merge) | A platform admin starts a quote. Accepting it creates seats. The invoiced org opens the portal. Alerts and test clocks are on `/platform`. | Task 13 + impeccable review; platform job green |

L2 does not wait on L4: self-serve Checkout, the webhook and seat change or cancel all land and deploy before the invoiced channel exists. L3 can merge any time after Task 8.

## Review Focus

1. **Two admins buy at once, or one double-clicks Buy.** Expected: a double submit with the same `op` gets the same Checkout Session (one billing operation, one Stripe idempotency key). A second admin's Checkout expires the first open session. If two subscriptions still land, seats sum and one alert is raised. Tests: Task 5 `same op twice: one session, same 303`, `new checkout expires the previous open session`; Task 3 `second subscription for an org sums and alerts once`.
2. **The buyer is back on `/billing` before the webhook arrives**, or the webhook beats the success redirect. Expected: the page shows `Processing` while the operation is `open`, polls R52, and shows the seats once applied. It never shows the seats as bought from the redirect alone. Tests: Task 5 `R52 pending_checkout while the session is open`; Task 7 `billing model: open checkout renders Processing, applied renders seats`.
3. **The customer cancels or changes quantity in the Link app**, outside `manage`. Expected: `customer.subscription.updated` (or `.deleted`) applies the fresh quantities or `canceled`. A cancel at period end keeps the seats until the period ends. Tests: Task 3 `update made outside manage applies fresh quantities`, `cancel_at_period_end keeps seats until status canceled`.
4. **Seats are lowered below use** (seat change, failed payment past grace, cancel). Expected: no lease is shortened. Licensed machines keep running and their renewals turn trial (`seats-over-limit`). A trial machine finds no seat. `/billing` shows the in-use count before the change is confirmed. Tests: Task 1 `purchased drop: live licensed rows untouched, renewal answers trial seats-over-limit`; Task 6 `lowering below in_use is allowed and kicks nobody`.
5. **Stripe objects deleted under us** (a customer's data-deletion request), or Stripe is down when an admin clicks Buy. Expected: a 404 on the fresh retrieve of a known subscription applies `canceled` and alerts. A missing customer is recreated on the next action. A Stripe 5xx or timeout leaves the operation `started` and answers `502 {"error":"stripe-unavailable"}`, and a retry with the same `op` reuses the idempotency key. Leases are never affected. Tests: Task 3 `fresh retrieve 404 applies canceled and alerts`; Task 5 `resource_missing customer is recreated`, `stripe 5xx: op stays started, retry reuses the key`.

---

## Contract

Task 1 adds the section "Billing (R52-R62, phase 4)" to `docs/reference/platform-api.md` from this one, and each task keeps its rows current there. Ids: `bo_` billing operation, `ba_` billing alert (added to `newId` prefixes).

### B1. Tables (`migrations/0011_billing.sql`, times epoch ms)

- `orgs.stripe_customer_id TEXT` (new column) with `CREATE UNIQUE INDEX orgs_stripe_customer ON orgs (stripe_customer_id) WHERE stripe_customer_id IS NOT NULL`.
- `subscriptions` (tenant): `id TEXT PK` (Stripe `sub_…`), `org_id NOT NULL`, `customer_id NOT NULL`, `channel CHECK IN ('self_serve','invoiced')`, `status NOT NULL`, `interval CHECK IN ('month','year')`, `current_period_end INTEGER`, `cancel_at_period_end INTEGER 0/1`, `past_due_since INTEGER`, `grace_until INTEGER`, `state_hash TEXT NOT NULL`, `applied_at INTEGER NOT NULL`. Index `(org_id)`.
- `subscription_seats` (tenant): `subscription_id`, `org_id NOT NULL`, `product CHECK IN ('pro','edge','volt')`, `quantity CHECK (quantity BETWEEN 1 AND 1000)`, PK `(subscription_id, product)`, `CHECK (product <> 'volt' OR quantity = 1)`. Index `(org_id, product)`.
- `billing_operations` (tenant): `id "bo_…" PK`, `org_id NOT NULL`, `kind CHECK IN ('customer','checkout','seat-change','cancel','resume','portal','quote')`, `op TEXT NOT NULL` (the client nonce), `idempotency_key TEXT UNIQUE NOT NULL`, `params TEXT NOT NULL` (JSON, never a secret), `stripe_object_id TEXT`, `state CHECK IN ('started','open','done','failed')`, `error TEXT`, `expires_at INTEGER` (Checkout only), `created_by NOT NULL`, `created_at`, `updated_at`. `UNIQUE (org_id, kind, op)`.
- `stripe_events` (platform-level): `id TEXT PK` (Stripe `evt_…`), `type`, `org_id` (nullable), `received_at`, `applied_at`, `apply_token TEXT NOT NULL`.
- `billing_alerts` (platform-level): `id "ba_…" PK`, `at`, `kind CHECK IN ('org-mismatch','no-org-id','second-subscription','unexpected-status','subscription-gone','livemode')`, `org_id` (nullable), `stripe_object_id NOT NULL`, `resolved_at`, `resolved_by`, `UNIQUE (kind, stripe_object_id)`.
- `TENANT_TABLES` gains `subscriptions`, `subscription_seats`, `billing_operations`. `stripe_events` and `billing_alerts` are platform-level (comment in `src/lib/db.ts`, as `revocations`).

### B2. Status to seats (`purchasedSql`, spec 8.7 table + Ruling 4)

A subscription row **counts** at `now` when `status = 'active'`, or when `status = 'past_due' AND grace_until > now`. Every other status counts 0. An org's `purchased` for a product = the sum of `subscription_seats.quantity` over its counting subscriptions. Volt is on when `granted volt > 0 OR purchased volt > 0`. `grace_until = past_due_since + 14 d`. `past_due_since` is set the first time an apply sees `past_due` and cleared by any apply that sees another status (Ruling 1).

### B3. Routes

| # | Method + path | Auth | Request | 2xx response | Errors |
|---|---|---|---|---|---|
| R52 | `GET /api/org/billing` | org-member | | `{seats (R12 shape), can_manage, subscription:{id,channel,status,interval,items:{pro,edge,volt},current_period_end,cancel_at_period_end,grace_until}\|null, pending_checkout:boolean, catalogue?:[{lookup_key,product,interval,unit_amount,currency}]}` (`catalogue` and `subscription` only for owners and admins; `can_manage` false while acting; a catalogue read failure gives `catalogue: null`, never an error) | 401, 404 |
| R53 | `POST /api/org/billing/checkout` | org-admin (form: `csrf`, `op`, `interval` `month`\|`year`, `pro` 0-1000, `edge` 0-1000, `volt` `0`\|`1`; at least one non-zero) | | **303** to the Checkout Session URL | 400 bad-request, 403 acting-not-allowed, 409 subscription-active, 502 stripe-unavailable, 503 not-configured |
| R54 | `POST /api/org/billing/seats` | org-admin | `{op, pro, edge, volt}` (the new totals; at least one non-zero) | `{subscription}` (R52 shape, as stored; quantities change when the webhook applies) | 400 bad-request\|nothing-to-change, 403 acting-not-allowed, 409 no-subscription\|invoiced-channel\|not-active, 502, 503 |
| R55 | `POST /api/org/billing/cancel` | org-admin | `{op}` | `{subscription}` | 403, 409 no-subscription\|invoiced-channel, 502, 503 |
| R56 | `POST /api/org/billing/resume` | org-admin | `{op}` | `{subscription}` | 403, 409 no-subscription\|invoiced-channel\|not-cancelling, 502, 503 |
| R57 | `POST /api/org/billing/portal` | org-admin (form: `csrf`, `op`) | | **303** to the portal session URL | 403, 409 not-invoiced, 502, 503 |
| R58 | `POST /stripe/webhook` | stripe (signature) | raw Stripe event | 200 `{received:true}` | 400 bad-signature (also over 256 KiB), 409 org-mismatch\|no-org-id, 503 not-configured\|org-not-ready\|conflict |
| R59 | `GET /api/platform/billing` | platform-admin | | `{orgs:[{org_id,name,channel,status,grace_until,items,customer_id,dashboard_url}], alerts:[{id,at,kind,org_id,stripe_object_id,dashboard_url}]}` (open alerts first, then resolved, max 200) | 403 platform-admin-only |
| R60 | `POST /api/platform/orgs/:id/quote` | platform-admin | `{op, interval, pro, edge, volt, days_until_due? (1-120, default 30)}` | 201 `{quote_id, dashboard_url}` (a draft quote; the owner finalises and sends it in the Dashboard) | 400 bad-request, 403, 404, 409 subscription-active, 502, 503 |
| R61 | `POST /api/platform/billing/alerts/:id/resolve` | platform-admin | | `{resolved:true}` (idempotent) | 403, 404 |
| R62 | `POST /api/platform/orgs/:id/test-clock` | platform-admin; 404 unless the key is a test key | `{test_clock}` (`clock_…`) | 201 `{customer_id}` | 400 bad-request, 403, 404, 409 customer-exists, 502, 503 |

`dashboard_url` = `https://dashboard.stripe.com/test/<customers|quotes|subscriptions|events>/<id>`. R3 gains `R3-billing` (`GET /billing`). Rate limits: R53-R57, R60-R62 count against `ADMIN_LIMITER` (the org and platform guards already apply it to POSTs). R58 has no limiter; the signature check is first and cheap. Auth kind `stripe` is added to C6.

### B4. Audit actions

- `billing.customer.create`.
- `billing.checkout.start` (detail `{interval, pro, edge, volt}`).
- `billing.seats.change` (detail `{from, to}`).
- `billing.cancel`, `billing.resume`, `billing.portal.open`.
- `billing.quote.start` (actor kind `platform`).
- `billing.apply` (actor `{kind:"system", id:null, label:"Stripe"}`, target the subscription id, detail `{status, pro, edge, volt}`; one row per applied event that changed the stored state).
- `billing.alert` (no org, or the org named).

None of these holds a URL, a client secret or a signature.

---

### Task 1: Billing schema, `purchasedSql`, seats math

**Files:**
- Create: `migrations/0011_billing.sql` (B1)
- Modify: `src/platform/seats.ts` (add `purchasedSql`, `seatsSql`, `voltOnSql`; `pool` takes `purchased`; `seatSummary` / `seatSummaries` read purchased in their existing reads, grouped for R44)
- Modify: `src/leases/leases.ts:45-51` (`seatUpsert` compares against `seatsSql(seat, p)`, and Volt against `voltOnSql(p)`)
- Modify: `src/lib/db.ts` (`TENANT_TABLES` + the platform-level comment), `src/lib/crypto.ts` (`newId` prefixes `bo`, `ba`)
- Modify: `docs/reference/platform-api.md` (new "Billing" section from the Contract; "Grants and seat pools": `purchased` is defined there now), `README.md`
- Test: `test/billingSeats.test.ts`, `test/router.test.ts` (tenant tables)

**Interfaces:**
- Produces, `src/platform/seats.ts`:
  - `purchasedSql(product: GrantProduct, p: { org: string; now: string }): string`: the B2 sum, `COALESCE(...,0)`. `product` is inlined only from the fixed set, as in `grantedSql`.
  - `seatsSql(product: SeatProduct, p): string` = `(${grantedSql} + ${purchasedSql})`.
  - `voltOnSql(p): string` = `(${grantedSql("volt",p)} > 0 OR ${purchasedSql("volt",p)} > 0)`.
  - `SeatCounts.purchased` is now real.
  - `seatSummary` and `seatSummaries` keep their signatures. R44 stays one grouped read for grants, one for leases and **one** for purchased.
- Produces, test helper `test/billingWorld.ts`: `putSubscription(db, {id, org_id, customer_id, channel, status, interval, items: Partial<Record<GrantProduct, number>>, past_due_since?, grace_until?, cancel_at_period_end?}, now): Promise<void>`. It writes the rows directly, for tests that only need seats.

- [ ] **Step 1: Write the failing tests** (`test/billingSeats.test.ts`):

```ts
it('active subscription adds purchased', ...)              // org with grant pro 2 + active sub pro 3 → R12 pro {purchased:3, granted:2, available:5-in_use}
it('past_due counts until grace_until, 0 after', ...)      // seatSummary at grace_until-1 → purchased 3; at grace_until → 0
it.each(['unpaid','canceled','incomplete','incomplete_expired','trialing','paused'])('%s counts 0', ...)
it('two counting subscriptions sum', ...)                  // Ruling 3
it('purchased volt switches volt on', ...)                 // no volt grant + active sub volt 1 → seats.volt.on true; a volt-server lease renews (R41) instead of 409 volt-off
it('trial machine renews licensed once purchased appears', ...) // pro machine on trial lease (no seats) → putSubscription pro 1 → R41 answers tier licensed
it('purchased drop: live licensed rows untouched, renewal answers trial seats-over-limit', ...) // 2 licensed via purchased 2 → sub status canceled → rows' expires_at unchanged, R41 tier trial reason seats-over-limit
it('concurrent takes on the last purchased seat: exactly one wins', ...) // purchased 1, grant 0, two R41 at once → one licensed, one trial
it('R44 reads purchased in one grouped query for many orgs', ...) // 30 orgs, mixed subs → every summary right
it('grants are untouched by subscription rows', ...)       // grant rows identical before/after putSubscription and status changes
```

- [ ] **Step 2: Run to verify they fail**

Run: `cd services/platform && npx vitest run test/billingSeats.test.ts`
Expected: FAIL (no table `subscriptions`; `purchased` is 0).

- [ ] **Step 3: Write `migrations/0011_billing.sql` (B1) and the seats functions.** Add the B1 tables with the comments the other migrations carry. In `purchasedSql`, `now` is bound in epoch ms like `grantedSql`'s. Change `pool(purchased, granted, in_use)`.

- [ ] **Step 4: Point `seatUpsert` at `seatsSql` / `voltOnSql`.** This is the only change in `src/leases/leases.ts`. `src/machines/device.ts:219` reads `summary.volt.on`, so it follows by itself.

- [ ] **Step 5: Run the whole suite**

Run: `npx vitest run && npm run typecheck`
Expected: PASS, the existing leases, grants, enrolment and isolation suites included.

- [ ] **Step 6: Docs and commit.** In `platform-api.md`, add the Billing section with B1, B2 and the B3 table marked "not yet implemented" row by row until each task lands. In "Grants and seat pools", replace "`purchased` 0 until Stripe (phase 4)" with the B2 rule.

```bash
git add migrations/0011_billing.sql src/platform/seats.ts src/leases/leases.ts src/lib/db.ts src/lib/crypto.ts test/billingSeats.test.ts test/billingWorld.ts test/router.test.ts README.md ../../docs/reference/platform-api.md
git commit -m "Platform billing: subscription tables and purchased seats in the seat math"
```

### Task 2: Stripe port, config guard, FakeStripe

**Files:**
- Modify: `package.json`, `package-lock.json` (`"stripe": "23.3.0"` exact, in `dependencies`)
- Create: `src/billing/stripe.ts`, `src/billing/config.ts`
- Modify: `src/env.d.ts` (`STRIPE_SECRET_KEY?`, `STRIPE_WEBHOOK_SECRET?` on `OptionalBindings`), `.dev.vars.example`, `vitest.config.ts` (test key `rk_test_fake…` and webhook secret `whsec_test…` bindings, both synthetic)
- Create: `test/fakeStripe.ts`
- Test: `test/stripePort.test.ts`

**Interfaces:**
- Produces, `src/billing/config.ts`: `billingConfig(env: Env): { key: string; webhookSecret: string; mode: "test" } | null`. It returns null unless the key matches `^(rk|sk)_test_[A-Za-z0-9]{10,}$` and a webhook secret matches `^whsec_`. `requireBilling(env)` throws `HttpError(503, "not-configured")`.
- Produces, `src/billing/stripe.ts`:
  - `STRIPE_API_VERSION = "2026-11-18.endive"`.
  - `type StripeApi`, with methods each taking `idempotencyKey` where they write:
    - `createCustomer({org_id, name, test_clock?}, key)`
    - `retrieveCustomer(id)`
    - `pricesByLookupKeys(keys: string[])` → `{lookup_key, id, product, interval, unit_amount, currency}[]`
    - `createCheckoutSession(params, key)`
    - `expireCheckoutSession(id)`
    - `retrieveCheckoutSession(id)`
    - `retrieveSubscription(id)` → `Stripe.Subscription | "missing"`
    - `updateSubscription(id, params, key)`
    - `retrieveInvoice(id)`
    - `retrieveQuote(id)`
    - `createQuote(params, key)`
    - `createPortalSession({customer, return_url}, key)`
    - `constructEvent(raw: string, signature: string)` → `Promise<Stripe.Event>` (`constructEventAsync` with `createSubtleCryptoProvider()`)
  - `stripeApi(env): StripeApi` builds `new Stripe(key, {apiVersion: STRIPE_API_VERSION, httpClient: Stripe.createFetchHttpClient(), maxNetworkRetries: 1, timeout: 10000})`.
  - `StripeUnavailable` (5xx, timeout, network) and `StripeMissing` (`resource_missing`) are the two error classes callers branch on. Every other Stripe error is a `StripeRejected` carrying its `code` only, never its message to the client.
- Produces, `test/fakeStripe.ts`:
  - `class FakeStripe`, which spies on `fetch` for `https://api.stripe.com/v1/*`. It holds customers, prices (the six lookup keys), checkout sessions, subscriptions, invoices and quotes in memory, and honours `Idempotency-Key` (same key + same params → same object; same key + different params → 400 `idempotency_error`).
  - Helpers: `complete(sessionId)` (makes the subscription, `managed_payments.enabled` true), `setStatus(subId, status)`, `setItems(subId, items)`, `delete(objId)`, `failNext(path, status)`.
  - `signedEvent(type, object): Promise<{body, signature}>`, made with `stripe.webhooks.generateTestHeaderStringAsync` and the test webhook secret.
  - `calls(path)` for assertions.

- [ ] **Step 1: Write the failing tests** (`test/stripePort.test.ts`):

```ts
it('billingConfig refuses live and malformed keys', ...)   // 'rk_live_x…', 'sk_live_x…', '', 'pk_test_…' → null; 'rk_test_…' + 'whsec_…' → {mode:'test'}
it('billing routes answer 503 not-configured without keys', ...) // filled by Tasks 3/5: placeholder asserts requireBilling throws HttpError 503
it('sends the pinned API version and the idempotency key', ...) // FakeStripe sees Stripe-Version 2026-11-18.endive and Idempotency-Key on createCustomer
it('5xx and timeouts surface as StripeUnavailable', ...)
it('resource_missing surfaces as StripeMissing', ...)
it('constructEvent accepts a FakeStripe-signed body and refuses a changed byte', ...)
it('no Stripe secret appears in logs', ...)                 // console spy across the suite: no 'rk_test_' or 'whsec_' substring
```

- [ ] **Step 2: Run to verify they fail.** `npx vitest run test/stripePort.test.ts`, Expected: FAIL (modules missing).

- [ ] **Step 3: Implement `src/billing/config.ts`, `src/billing/stripe.ts` and `test/fakeStripe.ts`.** The port is the only file that imports `stripe`. Confirm that the Worker bundle builds: `npx wrangler deploy --dry-run --outdir dist` succeeds and prints a size under 3 MiB gzip.

- [ ] **Step 4: Run tests.** `npx vitest run && npm run typecheck`, Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add package.json package-lock.json src/billing src/env.d.ts .dev.vars.example vitest.config.ts test/fakeStripe.ts test/stripePort.test.ts
git commit -m "Platform billing: Stripe port (stripe-node 23.3.0, fetch client, sandbox-only key guard) and FakeStripe"
```

### Task 3: Webhook: verify, resolve, apply

**Files:**
- Create: `src/billing/webhook.ts` (route R58 + `stripeGuard`), `src/billing/apply.ts`, `src/billing/alerts.ts`
- Modify: `src/router.ts` (`AuthKind` += `"stripe"`, `GUARDS.stripe = stripeGuard`, `Ctx.stripeEvent?: Stripe.Event`), `src/index.ts` (register `BILLING_WEBHOOK_ROUTES`)
- Modify: `test/isolation.test.ts` (R58 `"public"`; the cross-org case is its own test below), `docs/reference/platform-api.md` (C6 auth kind `stripe`, R58 row, implemented)
- Test: `test/webhook.test.ts`

**Interfaces:**
- Consumes: `StripeApi`, `FakeStripe` (Task 2); B1 tables (Task 1).
- Produces, `src/billing/apply.ts`:
  - `subscriptionIdFor(api: StripeApi, event: Stripe.Event): Promise<string | null>`. It reads:
    - `checkout.session.completed`: the session retrieved fresh, then `.subscription`; a `mode` other than `subscription` gives null.
    - `customer.subscription.*`: `data.object.id`.
    - `invoice.*`: the invoice retrieved fresh, then `.parent?.subscription_details?.subscription`.
    - `quote.accepted`: the quote retrieved fresh, then `.subscription`.
    - Anything else: null.
  - `applySubscription(db: D1Database, api: StripeApi, event: {id, type}, subId: string, now: number): Promise<ApplyResult>`, where `ApplyResult = "applied" | "unchanged" | "duplicate" | {reject: "org-mismatch" | "no-org-id" | "org-not-ready" | "conflict"}`.
  - `rowFromSubscription(sub: Stripe.Subscription, stored: StoredSub | null, now: number): StoredSub`. It sets:
    - `channel` = `sub.managed_payments?.enabled ? "self_serve" : "invoiced"`;
    - `items` mapped from `price.lookup_key` (an unknown lookup key throws: alert `unexpected-status`, nothing applied);
    - `interval` from the price's recurring interval;
    - `current_period_end` = the min over items;
    - the `past_due_since` / `grace_until` rule (B2);
    - `state_hash` = SHA-256 of the canonical JSON of the stored fields except `applied_at`.
- Produces, `src/billing/alerts.ts`: `raiseAlert(db, {kind, org_id, stripe_object_id}, now): D1PreparedStatement[]` (`INSERT … ON CONFLICT (kind, stripe_object_id) DO NOTHING` plus a `billing.alert` audit row only when inserted).

The apply algorithm. The order matters, and the tests pin it.

```text
1. guard: body ≤ 256 KiB; constructEvent(raw, stripe-signature) else 400 bad-signature; event.livemode → alert livemode, 400.
2. SELECT stripe_events WHERE id → present: 200 (duplicate).
3. subId = subscriptionIdFor(event); null → INSERT stripe_events (applied_at now), 200.
4. sub = retrieveSubscription(subId).
   "missing": if a stored row exists → apply status 'canceled' (seats 0) + alert subscription-gone; else record event, 200.
5. org_id = sub.metadata.org_id; absent → alert no-org-id, 409 (not recorded: Stripe retries).
6. org = SELECT orgs WHERE id = org_id; none → 503 org-not-ready (not recorded).
   org.stripe_customer_id !== sub.customer → alert org-mismatch, 409 (not recorded).
7. stored = SELECT subscriptions WHERE id = subId; row = rowFromSubscription(sub, stored, now).
   status trialing|paused → alert unexpected-status (row still applied: counts 0).
   another counting subscription of the org with a different id → alert second-subscription.
8. one D1 batch, token = random:
   a. INSERT INTO stripe_events (id,type,org_id,received_at,applied_at,apply_token)
        SELECT … WHERE NOT EXISTS (SELECT 1 FROM stripe_events WHERE id=?)
        AND (SELECT state_hash FROM subscriptions WHERE id=?sub) IS ?stored_hash   -- compare-and-set
   b. upsert subscriptions, DELETE + INSERT subscription_seats, billing.apply audit (only when state_hash changed),
      alert inserts, checkout op → 'done' (Task 5 adds this) — every statement guarded by
        (SELECT apply_token FROM stripe_events WHERE id=?event) = ?token
9. a wrote nothing: event row present → 200 duplicate; else (lost the CAS) → back to step 4, at most 3 times, then 503 conflict.
```

- [ ] **Step 1: Write the failing tests** (`test/webhook.test.ts`). Each test uses FakeStripe and an org from `buildWorld` whose `stripe_customer_id` is set in D1.

```ts
it('unsigned, wrongly signed or oversized body is 400 and changes nothing', ...)
it('livemode event is refused and alerted', ...)
it('checkout.session.completed applies the fresh subscription', ...)      // payload says pro 1, Stripe now says pro 4 → purchased 4
it('duplicate event is a no-op', ...)                                     // same evt twice → one stripe_events row, one billing.apply audit
it('older event after a newer one changes nothing', ...)                  // evt1 (qty 2) delivered after evt2 (qty 5): purchased stays 5 (fresh retrieve), no second audit
it('concurrent deliveries of two events: one CAS loser retries and both record', ...)
it('event before the org row exists is 503 and not recorded', ...)        // metadata.org_id = unknown o_… → 503 org-not-ready; resend after insert → applied
it('mismatched org_id is 409, alerted once, not recorded', ...)           // org A's customer with metadata.org_id = org B → 409; B's seats unchanged; one alert across 3 retries
it('subscription without org_id is 409 and alerted, never guessed', ...)
it('invoice.payment_failed → past_due keeps seats until grace_until', ...) // now+14d-1 → counted, now+14d → 0 (seatSummary with injected now)
it('invoice.paid after past_due restores active and clears grace', ...)
it('unpaid, canceled, incomplete_expired count 0; machines keep leases', ...)
it('update made outside manage applies fresh quantities', ...)            // FakeStripe.setItems (Link-app change) + customer.subscription.updated
it('cancel_at_period_end keeps seats until status canceled', ...)
it('fresh retrieve 404 applies canceled and alerts', ...)
it('second subscription for an org sums and alerts once', ...)
it('trialing counts 0 and alerts unexpected-status', ...)
it('unknown lookup key applies nothing and alerts', ...)
it('a webhook never touches grants or leases', ...)                       // row snapshots of grants and leases identical before/after any apply
it('no webhook path calls Stripe during a lease renewal', ...)            // FakeStripe.calls() unchanged across R41/R38/R40
```

- [ ] **Step 2: Run to verify they fail.** `npx vitest run test/webhook.test.ts`, Expected: FAIL (route 404).

- [ ] **Step 3: Implement `stripeGuard` in `src/billing/webhook.ts`.** It reads `await ctx.req.text()` once, checks the size, calls `requireBilling` and `constructEvent`, and sets `ctx.stripeEvent`. The handler runs steps 2-9. Log the event id, type and result only.

- [ ] **Step 4: Implement `src/billing/apply.ts` and `src/billing/alerts.ts`** to the algorithm above.

- [ ] **Step 5: Run tests.** `npx vitest run && npm run typecheck`, Expected: PASS, isolation suite included.

- [ ] **Step 6: Docs and commit.** Fill in the R58 row and an "Applying Stripe events" paragraph in `platform-api.md`, which restates the algorithm's rules, not its code.

```bash
git add src/billing src/router.ts src/index.ts test/webhook.test.ts test/isolation.test.ts ../../docs/reference/platform-api.md README.md
git commit -m "Platform billing: Stripe webhook with fresh retrieve, compare-and-set apply and alerts"
```

### Task 4: L1 deploy and sandbox smoke (native, after L1 merges)

Needs O1-O4 and O11. Run from merged `main`.

- [ ] **Step 1:** With the owner's yes: `npx wrangler d1 migrations apply corevideo-platform --remote`, then `npx wrangler deploy`. Check `GET https://manage.corevideo.io/healthz` → 200 and `POST /stripe/webhook` with no signature → 400.
- [ ] **Step 2:** The owner confirms that O2 and O3 are in place. The Dashboard endpoint delivers the events, so no `stripe listen` is needed; watch them with `stripe events list --limit 5`.
- [ ] **Step 3:** Set up a test org.
  - Create it on `manage`. Sign a test machine in with `scripts/device-client.mjs` so that it runs on a `trial` lease.
  - Set its customer: create a customer in the sandbox with `metadata.org_id`, and write that id to `orgs.stripe_customer_id` with `wrangler d1 execute --remote` (L1 has no customer route yet; R62/Task 5 replace this).
  - In the Dashboard, create a **non-Managed-Payments** subscription for that customer: `pro_seat_monthly` × 1 with `metadata.org_id`.
- [ ] **Step 4:** Check the result.
  - R12 for the org shows `pro.purchased` 1.
  - The test machine's next R41 answers `licensed`.
  - `stripe events resend <evt_id>` writes no second `billing.apply` row.
  - Cancelling the subscription in the Dashboard brings `purchased` to 0, and the machine's lease row is unchanged.
- [ ] **Step 5:** Record the run (event ids, times) in `services/platform/README.md` "Status" and update memory `cvp-platform-design-2026-12-19.md`.

### Task 5: Customer, billing operations, Checkout

**Files:**
- Create: `src/billing/operations.ts`, `src/billing/customer.ts`, `src/billing/catalogue.ts`, `src/billing/routes.ts` (R52, R53)
- Modify: `src/billing/apply.ts` (step 8b marks the org's `open` checkout op whose `stripe_object_id` is the completed session `done`), `src/lib/http.ts:18` (`form-action 'self' https://checkout.stripe.com https://billing.stripe.com`, because a 303 after a form POST is checked against `form-action`), `src/index.ts`
- Modify: `test/isolation.test.ts` (R52, R53), `docs/reference/platform-api.md`
- Test: `test/checkout.test.ts`

**Interfaces:**
- Consumes: `StripeApi`, `requireBilling`, `orgOf`, `orgActor` (`src/orgs/guards.ts`).
- Produces, `src/billing/operations.ts`:
  - `startOperation(db, {org_id, kind, op, params, actor}, now): Promise<Operation>`. It inserts on `UNIQUE (org_id, kind, op)` or returns the existing row. `idempotency_key` = `${kind}:${org_id}:${op}`.
  - `finishOperation(db, id, {state, stripe_object_id?, expires_at?, error?}, now)`.
  - `OP_RE = /^[A-Za-z0-9_-]{16,64}$/`. The page makes `op` with `crypto.randomUUID()` per form render.
- Produces, `src/billing/customer.ts`: `ensureCustomer(db, api, org: {id, name}, actor, now): Promise<string>`.
  - It uses the stored id, else `createCustomer` with key `customer:<org_id>`. The id is written with `UPDATE orgs SET stripe_customer_id = ? WHERE id = ? AND stripe_customer_id IS NULL`, and the batch is audited.
  - If it was already set by a racer, the stored value wins.
  - On `StripeMissing` from a later call, `clearCustomer` nulls the column, and the caller retries once.
- Produces, `src/billing/catalogue.ts`: `catalogue(api): Promise<CatalogueEntry[] | null>`. It caches per isolate for 300 s and returns null on any Stripe error. `priceIdFor(entries, product, interval)` throws `HttpError(503, "not-configured")` when a lookup key is missing.
- R53 Checkout parameters, exactly:
  - `mode: "subscription"`, `customer`, `client_reference_id: org_id`, `managed_payments: {enabled: true}`;
  - `line_items`: per non-zero product, `{price, quantity}`, and for `pro` and `edge` `adjustable_quantity: {enabled: true, minimum: 1, maximum: 1000}`;
  - `subscription_data: {metadata: {org_id}, billing_mode: {type: "flexible"}}`;
  - `success_url: ${PUBLIC_ORIGIN}/billing?checkout=done`, `cancel_url: ${PUBLIC_ORIGIN}/billing`;
  - `expires_at: now + 30 min`.
  - **None** of the Managed Payments unsupported parameters listed above.

- [ ] **Step 1: Write the failing tests** (`test/checkout.test.ts`):

```ts
it('owner or admin gets a 303 to the session URL', ...)            // Location = FakeStripe session url; op row state 'open', expires_at set
it('member is 403 admin-only; acting platform admin is 403 acting-not-allowed', ...)
it('session parameters are exactly the Managed Payments set', ...)  // FakeStripe captured body: managed_payments[enabled]=true, billing_mode flexible, metadata org_id, client_reference_id; no automatic_tax, tax_id_collection, payment_method_types, custom_text, subscription_data[invoice_settings]
it('prices come from lookup keys, never from the request', ...)     // a body with price=price_x is 400 bad-request
it('same op twice: one session, same 303', ...)                    // one createCheckoutSession call
it('retry after completion: op done → 409 subscription-active', ...)
it('new checkout expires the previous open session', ...)          // second op → expireCheckoutSession(first) then create
it('refused while a counting subscription exists', ...)            // 409 subscription-active
it('first action creates one customer with metadata.org_id; racing first actions keep one', ...)
it('resource_missing customer is recreated', ...)
it('stripe 5xx: op stays started, retry reuses the key', ...)      // 502 stripe-unavailable; retry sends the same Idempotency-Key
it('missing lookup key is 503 not-configured', ...)
it('no keys: 503 not-configured', ...)
it('R52 pending_checkout while the session is open', ...)          // true after R53, false after the completed webhook marks op done, false after expires_at
it('R52: members see seats only; admins see subscription and catalogue', ...)
it('catalogue failure gives catalogue null, R52 still 200', ...)
it('form-action allows the Stripe hosts', ...)                     // CSP header contains form-action 'self' https://checkout.stripe.com https://billing.stripe.com
```

- [ ] **Step 2: Run to verify they fail.** `npx vitest run test/checkout.test.ts`, Expected: FAIL.

- [ ] **Step 3: Implement** `operations.ts`, `customer.ts`, `catalogue.ts`, R52 and R53, and the `done` marking in `apply.ts`. R53 reads the form with the same reader R6 uses for `csrf`.

- [ ] **Step 4: Sandbox check (needs O1, O2, O5; local `wrangler dev` with `.dev.vars` sandbox keys):** create one real Checkout Session with `adjustable_quantity`. If Stripe refuses it with Managed Payments, drop `adjustable_quantity` (the quantities on `/billing` decide), note it in `platform-api.md`, and adjust the test.

- [ ] **Step 5: Run tests.** `npx vitest run && npm run typecheck`, Expected: PASS.

- [ ] **Step 6: Commit**

```bash
git add src/billing src/lib/http.ts src/index.ts test/checkout.test.ts test/isolation.test.ts ../../docs/reference/platform-api.md
git commit -m "Platform billing: Stripe customer per org, billing operations, Checkout with Managed Payments"
```

### Task 6: Seat change, cancel, resume

**Files:**
- Modify: `src/billing/routes.ts` (R54, R55, R56), `test/isolation.test.ts`, `docs/reference/platform-api.md`
- Test: `test/seatChange.test.ts`

**Interfaces:**
- Consumes: `startOperation`, `finishOperation`, `catalogue`/`priceIdFor` (Task 5), `retrieveSubscription`/`updateSubscription` (Task 2).
- Every route works on the org's one counting `self_serve` subscription. `invoiced` → 409 `invoiced-channel`; none → 409 `no-subscription`.
- R54 retrieves the subscription fresh, then sends one `updateSubscription` that names every item:
  - a changed item is `{id, quantity}`;
  - a removed product is `{id, deleted: true}`;
  - an added product is `{price: priceIdFor(product, sub interval), quantity}`.
  - Proration: when any quantity rises, `proration_behavior: "always_invoice"`, `payment_behavior: "pending_if_incomplete"`; otherwise `proration_behavior: "create_prorations"` (Ruling 8).
  - Answer the stored subscription (not the requested numbers). Seats change when the webhook applies.
- R55 sends `cancel_at_period_end: true`. R56 sends `cancel_at_period_end: false` (409 `not-cancelling` when it is not set).

- [ ] **Step 1: Write the failing tests** (`test/seatChange.test.ts`):

```ts
it('raise pro 2→5: always_invoice + pending_if_incomplete, seats follow the webhook', ...)
it('lower pro 5→2: create_prorations', ...)
it('add edge to a pro-only subscription uses the subscription interval price', ...)
it('remove volt deletes its item', ...)
it('lowering below in_use is allowed and kicks nobody', ...)     // 3 licensed, lower to 1 → leases unchanged; renewals trial seats-over-limit after apply
it('same op twice sends one update', ...)
it('nothing-to-change is 400', ...)
it('invoiced subscription is 409 invoiced-channel', ...)
it('cancel then resume flip cancel_at_period_end; resume without cancel is 409', ...)
it('acting platform admin is 403 acting-not-allowed on R54-R56', ...)
it('a past_due subscription can lower seats but not raise them', ...) // raise → 409 not-active
```

- [ ] **Step 2: Run to verify they fail.** Expected: FAIL.
- [ ] **Step 3: Implement R54-R56.**
- [ ] **Step 4: Sandbox check:** on a real sandbox Managed Payments subscription, raise a quantity with `always_invoice` + `pending_if_incomplete`. If Stripe refuses either parameter for Managed Payments, use `create_prorations` for raises (Ruling 8 fallback), and record that in `platform-api.md` and in the test.
- [ ] **Step 5: Run tests.** `npx vitest run && npm run typecheck`, Expected: PASS.
- [ ] **Step 6: Commit** `git commit -m "Platform billing: seat change, cancel and resume on manage"`.

### Task 7: `/billing` page

**Files:**
- Create: `src/pages/billing.ts`, `public/billing.js`, `public/billing-model.js`
- Modify: `src/pages/routes.ts` (`R3-billing`, `GET /billing`, redirect signed-out visitors as `/org` does), `src/pages/layout.ts` (nav entry `Billing`), `src/pages/org.ts` + `public/org.js` (Overview seats get a `Billing` link), `public/manage.css`, `test/pages.test.ts`
- Test: `test/billingModel.test.ts` (pure model, as `public/org-model.js` is tested)

**Interfaces:**
- Consumes: R52-R56 (and R57 once L4 lands: the button renders only for `channel: "invoiced"`).
- Produces, `public/billing-model.js`: `billingView(r52, query) → { seats: rows, plan: {status, interval, items, renews_at, cancel_at}|null, state: "none"|"processing"|"active"|"past-due"|"cancelling"|"invoiced", actions: string[], banner: {kind, text}|null }`.

Exact copy: labels, values, actions and status only. No sentences.
- Headings: `Billing`, `Seats`, `Plan`.
- Seat row: `Pro` / `Edge`, then `<in_use> of <purchased+granted> in use`, `Purchased <n>`, `Granted <n>`. Volt row: `Volt` `On`/`Off`.
- Status pills: `Active`, `Processing`, `Past due · until <date>`, `Cancels <date>`, `Invoiced`.
- Actions: `Buy seats`, `Monthly` / `Annual` (interval toggle), quantity inputs `Pro seats` / `Edge seats`, checkbox `Volt`, `Continue to payment`, `Change seats`, `Cancel plan`, `Resume plan`, `Invoices and payment` (R57).
- Confirm dialogs show values only: `Pro seats 5 → 2`, `In use 3`, `Cancel plan`, `Ends <date>`. Cancel is focused, and Escape cancels.
- Members see `Seats` only, plus the pill `Admin only` on `Plan`. While acting there are no actions.
- `?checkout=done` shows `Processing` and polls R52 every 3 s for up to 2 min while `pending_checkout`, then removes the query from the address bar.

- [ ] **Step 1: Write the failing tests:** in `test/billingModel.test.ts`, `none renders Buy seats`, `open checkout renders Processing, applied renders seats`, `past_due renders Past due until date`, `cancel_at_period_end renders Cancels date and Resume plan`, `invoiced renders Invoices and payment and no Change seats`, `member sees seats only`, `acting sees no actions`. In `test/pages.test.ts`: `/billing redirects signed out to /?next=/billing`, `/billing has no inline script or style`, `no page sentence on /billing` (the rendered HTML text nodes outside labels contain no `.`-terminated sentence of more than 6 words).
- [ ] **Step 2: Run to verify they fail.** Expected: FAIL.
- [ ] **Step 3: Design with the impeccable skill, then implement.** Match the `/org` look. The page builds its R53 form with `csrf` and a fresh `op` per render.
- [ ] **Step 4: Run tests, the a11y scan (memory "Run a11y scans"), and a screenshot at 360 px and 1280 px width.** Expected: PASS, no a11y violations, no horizontal scroll.
- [ ] **Step 5: Commit** `git commit -m "Platform billing: /billing page"`.

### Task 8: L2 deploy and self-serve acceptance (native, after L2 merges)

Needs O1-O7 and O11.

- [ ] **Step 1:** With the owner's yes, deploy from merged `main` (migrations first if any). `GET /billing` signed out → 303.
- [ ] **Step 2: Trial org buys.**
  - Set up a new test org with a Windows CVP machine (phase 2 build) signed in on a trial lease. The watermark shows on Program out.
  - On `/billing`: `Buy seats`, Pro 1, Monthly, then Checkout with card `4242 4242 4242 4242`.
  - Within one renewal (the 5 min trial loop, or `Check now`), the running CVP drops the watermark with no relaunch, no email and no manual step. Record the time from payment to clean output.
- [ ] **Step 3: Change and cancel.**
  - `Change seats` Pro 1 → 3: `/billing` shows 3 after the webhook.
  - Pro 3 → 1 with 1 in use: nothing kicked.
  - `Cancel plan`: `Cancels <date>`, seats unchanged. `Resume plan`: cleared.
- [ ] **Step 4: Replays.** `stripe events resend` of the completed event and of an older `customer.subscription.updated`: no change, no new `billing.apply` row.
- [ ] **Step 5:** Update `README.md` Status and memory. Tell the owner L3 can merge.

### Task 9: CVP Windows: `Add a seat` and `Manage seats` open `/billing` (L3)

Ships only after Task 8 (`/billing` answers in production; spec 10).

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/ViewModels/AccountViewModel.cs` (the `ManageCommand` target: origin + `/billing`; its doc comment)
- Modify tests: `native-shell/CoreVideoPro.WinUI.Tests/AccountViewModelTests.cs:363`, `AppLaunchGateTests.cs:239`, `TrialBarsTests.cs:133` (expect `https://manage.corevideo.io/billing`), `native-shell/CoreVideoPro.WinUI/Services/StudioWorkspaceLayoutProbe.cs:2044-2046`
- Modify: `docs/reference/cvp-licence.md` (lines naming `/org` for `Manage seats` and `Add a seat`; the R29 release line stays `/org`)

- [ ] **Step 1:** Change the three test expectations and the probe to `/billing`. Run `dotnet test native-shell/CoreVideoPro.WinUI.Tests --filter "AccountViewModelTests|AppLaunchGateTests|TrialBarsTests"`. Expected: FAIL (still `/org`).
- [ ] **Step 2:** Change `ManageCommand`'s path. Re-run. Expected: PASS.
- [ ] **Step 3:** Build the matched shell and core pair (memory "Matched build before code hunt") and run the layout probe. Expected: `Add a seat -> live view model -> https://manage.corevideo.io/billing`.
- [ ] **Step 4:** Commit `git commit -m "CVP licence: Add a seat and Manage seats open manage.corevideo.io/billing"`, open the PR, and merge when the Windows jobs are green (Mac advisory).

### Task 10: Quotes and Customer Portal

**Files:**
- Create: `src/billing/quotes.ts` (R60), modify `src/billing/routes.ts` (R57), `src/platform/routes.ts` (register R60), `test/isolation.test.ts`, `docs/reference/platform-api.md`
- Test: `test/quotes.test.ts`

**Interfaces:**
- Consumes: `ensureCustomer`, `startOperation`, `priceIdFor`, `applySubscription` (its `quote.accepted` resolution is from Task 3).
- R60 (platform-admin; `ORG_ID_RE` as R47; the org must be active, else 404):
  - `quotes.create` with `customer`, `collection_method: "send_invoice"`, `invoice_settings: {days_until_due}`, `automatic_tax: {enabled: true}`, and `line_items` by `priceIdFor`;
  - `subscription_data: {metadata: {org_id}, billing_mode: {type: "flexible"}}`, `metadata: {org_id}`;
  - idempotency key from a `quote` billing operation; audited `billing.quote.start` with actor kind `platform`.
  - The answer is a draft. The owner finalises and sends it in the Dashboard, and the bank-transfer, ACH and card methods come from O8.
- R57 (org-admin, form): only for an org whose counting subscription is `invoiced` (else 409 `not-invoiced`). `createPortalSession({customer, return_url: PUBLIC_ORIGIN + "/billing"})` → 303. It is audited `billing.portal.open`.

- [ ] **Step 1: Write the failing tests** (`test/quotes.test.ts`):

```ts
it('platform admin starts a draft quote with org metadata on quote and subscription_data', ...)
it('quote parameters: send_invoice, days_until_due default 30, automatic_tax on, flexible billing', ...)
it('org owner (not platform admin) is 403 platform-admin-only; unknown org 404', ...)
it('quote.accepted applies the subscription as invoiced', ...)        // FakeStripe accept → webhook → channel invoiced, purchased set
it('invoice.paid on an invoiced subscription keeps it active', ...)
it('portal: invoiced org admin gets 303; self_serve org is 409 not-invoiced', ...)
it('portal and quote URLs never reach logs or audit', ...)
it('a quote for org A can never raise org B', ...)                    // quote created for A, metadata tampered to B in FakeStripe → 409 org-mismatch
```

- [ ] **Step 2: Run to verify they fail.** Expected: FAIL.
- [ ] **Step 3: Implement R60 and R57.**
- [ ] **Step 4: Run tests.** `npx vitest run && npm run typecheck`, Expected: PASS.
- [ ] **Step 5: Commit** `git commit -m "Platform billing: quotes with Stripe Tax and the Customer Portal for invoiced orgs"`.

### Task 11: Platform billing view, alerts, test clocks

**Files:**
- Create: `src/billing/platformRoutes.ts` (R59, R61, R62)
- Modify: `src/platform/routes.ts` or `src/index.ts` (register), `src/pages/platform.ts` + `public/platform.js` (a `Billing` section: org rows and alerts, `Start quote` form per org, `Resolve`), `test/isolation.test.ts`, `test/pages.test.ts`, `docs/reference/platform-api.md`, `README.md`
- Test: `test/platformBilling.test.ts`

**Interfaces:**
- R59 reads only D1, never Stripe. It builds the Dashboard links from the ids (B3).
- R62 is registered always, but answers 404 unless `billingConfig(env)?.mode === "test"`. It calls `createCustomer({org_id, name, test_clock}, "customer:<org_id>:<clock>")` only when the org has no `stripe_customer_id`.
- Page copy: headings `Billing`, `Alerts`. Columns `Organisation`, `Channel`, `Status`, `Grace until`, `Pro`, `Edge`, `Volt`. Actions `Open in Stripe`, `Start quote`, `Resolve`. Alert kinds are shown as labels: `Org mismatch`, `No org id`, `Second subscription`, `Unexpected status`, `Subscription gone`, `Live event`. No sentences.

- [ ] **Step 1: Write the failing tests:** `R59 lists billed orgs and open alerts first`, `R59 never calls Stripe`, `R61 resolves once and is idempotent`, `R62 creates the customer on the clock`, `R62 409 customer-exists`, `R62 is 404 with a live-shaped key`, `non-platform-admin 403 on R59-R62`, `platform page renders Billing for platform_admin only`.
- [ ] **Step 2: Run to verify they fail.** Expected: FAIL.
- [ ] **Step 3: Implement the routes, then the page with the impeccable skill.**
- [ ] **Step 4: Run tests and the a11y scan.** Expected: PASS.
- [ ] **Step 5: Commit** `git commit -m "Platform billing: platform billing view, alerts and sandbox test clocks"`.

### Task 12: L4 deploy and invoiced + failed-card acceptance (native, after L4 merges)

Needs O7-O11. These are the remaining phase-4 "done when" lines (spec 12).

- [ ] **Step 1:** With the owner's yes, deploy from merged `main`.
- [ ] **Step 2: Quote and bank transfer.**
  - On `/platform` Billing: `Start quote` for a second test org (Pro 2, Annual, net 30).
  - The owner finalises and sends the quote in the Dashboard and accepts it (Dashboard or quote PDF flow).
  - The org shows `Invoiced`, with `purchased` pro 2.
  - Pay the invoice by test bank transfer (`stripe test_helpers customers fund_cash_balance`, or the hosted-invoice-page test transfer). `invoice.paid` keeps it active.
  - `Invoices and payment` on `/billing` opens the portal.
- [ ] **Step 3: Failed card on a test clock.**
  - Create a test clock in the sandbox (`stripe test_helpers test_clocks create`).
  - Create a third test org and use R62 to put its customer on the clock. Buy Pro 1 by Checkout (if Managed Payments Checkout refuses a test-clock customer, use a quote with `charge_automatically` instead, as the fallback above).
  - Attach card `4000 0000 0000 0341` (attaches, then declines). Advance the clock past the renewal, then through the retry window (O7).
  - Record `past_due` (seats kept, `/billing` shows `Past due · until <date>`), then `unpaid` (purchased 0). The CVP machine keeps running clean, and at its next launch it starts as a trial with the watermark.
  - Pay the open invoice with `4242…`. The status goes back to active, and the next renewal is licensed.
- [ ] **Step 4: Duplicates and order.** Resend every event of steps 2-3 once, in reverse order. Seats and `billing.apply` rows are unchanged.
- [ ] **Step 5:** Close phase 4 in `README.md` Status, `platform-api.md` ("Status") and memory. Report to the owner: each spec 12 phase-4 "done when" line with its evidence, and the phase-5 items (security review including the Stripe webhook, Managed Payments eligibility, live keys).

### Task 13: Landing review (once per landing)

- [ ] **Step 1:** Dispatch a fresh reviewer on the most capable model with: this plan's Global Constraints, Contract, Review Focus and the landing's task texts; spec 8.3, 8.4, 8.7 and 11; and the PR diff. Use the attack brief from Execution, and for L2 and L4 an impeccable design review of the pages as well.
- [ ] **Step 2:** Fix Critical and Important findings on the PR, re-run `npx vitest run && npm run typecheck` (L3: the Windows test filter of Task 9), and merge only when green.

---

## Self-review (2026-12-23)

- **Spec coverage:**

  | Spec requirement | Where |
  |---|---|
  | 8.7 catalogue by lookup key | Task 5 `catalogue`; O1 |
  | Managed Payments Checkout (303, parameter set) | Task 5 |
  | Flexible billing mode | Tasks 5, 10 |
  | One customer per org (idempotency key, metadata) | Task 5 `ensureCustomer` |
  | One subscription per org | Task 5 409 `subscription-active`; Ruling 3 |
  | Seat change and cancel on `manage` with proration and op keys | Task 6 |
  | Quotes, net terms, bank transfer, Stripe Tax | Task 10; O8, O9 |
  | Customer Portal for invoiced customers | Task 10 R57; O10 |
  | Unmatched transfers on the owner's view | Task 11 + Ruling 9 |
  | Webhook: one endpoint, `constructEventAsync`, 8 events, fresh retrieve, org check, same-transaction event id, no `event.created` ordering, retry when the org is not ready | Task 3 |
  | Status to seats table and 14-day grace | Task 1 B2 + Task 3; Ruling 1 |
  | Revenue recovery, branding | O7, O8 |
  | Restricted key, sandbox only | Task 2 guard; O2 |
  | Tests: retried request, retry after completion, duplicate, older after newer, before the org row, mismatched org | Tasks 3 and 5 |
  | Sandbox E2E with the CLI and test clocks | Tasks 4, 8, 12 |
  | 8.3 grants untouched | Task 1, Task 3 tests |
  | 8.4 nobody kicked | Task 1, Task 6 tests |
  | 8.6 trial drops the watermark live | Task 1 test, Task 8 step 2 |
  | 11 audit of billing operations, applied events, quote started | B4 |
  | 11 isolation | every task's `ISOLATION_CASES` |
  | Phase 4 "done when" lines | Tasks 8 and 12 |
  | Owner tasks of 12.1 | O1-O11 |

- **Gaps found and fixed inline:**
  - CSP `form-action` would have blocked the 303 to Stripe (Task 5).
  - The restricted key lacked the portal permission (O2, Ruling 5).
  - Test clocks cannot move a real-time grace (Ruling 1).
- **Types:** `purchasedSql`/`seatsSql`/`voltOnSql` (Task 1), `StripeApi`/`billingConfig`/`requireBilling` (Task 2), `applySubscription`/`subscriptionIdFor`/`raiseAlert` (Task 3) and `startOperation`/`ensureCustomer`/`catalogue`/`priceIdFor` (Task 5) are the names every later task uses.
