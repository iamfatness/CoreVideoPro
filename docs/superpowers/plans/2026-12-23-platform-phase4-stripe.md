# Platform phase 4: Stripe billing Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Organisations buy CoreVideo seats with Stripe, sandbox only. Self-serve buyers pay through Checkout with Managed Payments, and change seats or cancel on `manage.corevideo.io`. Larger customers buy on quotes and invoices with Stripe Tax and use the Customer Portal. A paid Checkout raises the org's `purchased` seats through the webhook with no manual step. A running CVP trial picks the seat up on its next renewal (the 5 min trial loop or Check now) and drops the watermark live. Landing L5 (amendment 2026-12-24) meters Remote **video** viewers as viewer-minutes per organisation against a monthly allowance per Pro seat and prepaid hour packs bought by one-time Checkout, pauses video (never control or audio) at zero, reconciles our minutes with Cloudflare Realtime every month, and adds the Connect catalogue (per-user seats, a 7-day event pass, 5 Connect users per Pro seat).

**Architecture:** Billing is one new area of the existing Worker, `services/platform/src/billing/`. Stripe is reached only through a thin port, `StripeApi` (`src/billing/stripe.ts`), built on `stripe` (stripe-node) with the fetch HTTP client and the SubtleCrypto provider. Tests serve a fake `api.stripe.com` by spying on the global fetch, the same way `test/fakeIdp.ts` fakes the identity providers. The webhook never trusts a payload: it retrieves the object fresh, checks `metadata.org_id` against the org's stored customer, and writes the subscription state, its seat rows and the event id in one D1 batch with compare-and-set. `purchased` is not a stored number. It is SQL over `subscriptions` + `subscription_seats`, evaluated at `now` (`purchasedSql`). It joins `grantedSql` in one `seatsSql`, which the existing conditional lease upsert uses, so grace expiry needs no cron and the race rules of phase 1 hold unchanged. Stripe is never on a sign-in, renewal, lease or render path.

**Tech Stack:** TypeScript 5.9.3, Cloudflare Workers + D1, `stripe` **23.3.0** (pinned; API version `2026-11-18.endive`), vitest 5.1.2 with `@cloudflare/vitest-plugin` 1.13.0, wrangler 4.176.0, Stripe CLI (sandbox E2E only).

**Spec:** `docs/superpowers/specs/2026-12-19-corevideo-platform-design.md`. Section 8.7 and section 12 row "4. Stripe" set the scope. Sections 8.2, 8.3 (Stripe changes only `purchased`, never grants), 8.4 (nobody is kicked), 8.6 (trial), 11 (security, sandbox only) and 12.1 (execution, owner steps) bind. The wire contract this plan extends is `docs/reference/platform-api.md` (C6, C7 R1-R51, "Grants and seat pools", "Leases and seats").

**Target repo:** the CVP monorepo, `services/platform/` (paths below are relative to it unless they start with `docs/`, `native-shell/` or `.github/`). Each landing gets its own worktree from fresh `origin/main`, for example
`git -C D:\dev\cvp-platform-phase4 fetch origin && git -C D:\dev\cvp-platform-phase4 worktree add -b feat/platform-billing-webhook D:\dev\cvp-billing-l1 origin/main`.

**Out of scope:**
- Live mode, live keys, the Managed Payments eligibility review and tax registrations (phase 5).
- The Mac (on hold).
- Interval switching (monthly to annual) on an existing subscription: cancel and buy again, or a new quote.
- Usage-based prices (Stripe usage meters, billing in arrears), coupons and Stripe trials. The trial is the watermark (spec 8.6). Remote video hours are prepaid packs, never metered prices (owner 2026-12-24, L5).
- Connect's own seat enforcement (who may join a Connect show once the org's Connect users are used up). It lives in iamfatness/CoreVideo-Connect. This plan only publishes the entitlement Connect reads (L5, Task 15 `connectEntitlement`).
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
- Prices live in Stripe. Code names them only by lookup key: `pro_seat_monthly`, `pro_seat_annual`, `edge_seat_monthly`, `edge_seat_annual`, `volt_org_monthly`, `volt_org_annual`, and from L5 `connect_seat_monthly`, `connect_seat_annual`, `connect_event_pass`, `remote_hours_100`. No amount, currency, product id or price id is ever in code, config or a migration. Code may hold what one unit **contains** (`remote_hours_100` = 6000 viewer-minutes; `connect_event_pass` = 10 users for 7 days), never what it costs.
- Remote video hours (L5): only Remote **video** viewers are metered. Control, tally and the audio-only A1 page are free and unmetered, and are never refused or paused for billing. A show never breaks over billing: at zero only new video sessions are refused and live ones end at the next minute boundary. A platform outage refuses nothing and loses no minute (fail open; the gateway keeps minutes until they are reported).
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
| O11 | Say yes to each production deploy (L1, L2, L4, L5) and to the CVP beta that carries Task 9. | Tasks 4, 8, 9, 12, 19 |
| O12 | Set the L5 price points and create: **CoreVideo Connect user** (per seat, recurring monthly `connect_seat_monthly` and annual `connect_seat_annual`), **CoreVideo Connect event pass** (one-time, `connect_event_pass`; one unit = 10 users for 7 days), **CoreVideo Remote video hours** (one-time, `remote_hours_100`; one unit = 100 viewer-hours). Each has a tax code marked "Eligible for Managed Payments". Proposed, not final: Pro $49/mo or $468/yr; Edge $19/mo or $180/yr; Connect $10/user/mo or $96/yr; event pass $29 per 10 users; 100 viewer-hours $25. | Task 17 (sandbox check) |
| O13 | Add the events `checkout.session.async_payment_succeeded`, `charge.refunded`, `charge.dispute.created`, `charge.dispute.closed` to the webhook endpoint (O3), and **read on Charges** to the restricted key (O2). | Task 19 |
| O14 | Create a Cloudflare API token with **Account Analytics: Read** only, then `wrangler secret put CF_ANALYTICS_TOKEN` on the platform Worker. | Task 18 (sandbox check); Task 19 |
| O15 | Read the first monthly reconciliation report on `/platform` and confirm or change the 10% threshold and the bitrates it assumes (Ruling 26). | the first 1st of a month after Task 19 |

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

### Owner rulings 2026-12-24 (binding; L5)

- **OR-1.** Remote control, tally and the audio-only A1 page are free and unmetered. Only Remote **video** viewers are metered, as viewer-minutes per organisation.
- **OR-2.** Each Pro seat includes 20 video viewer-hours per month. The allowance resets monthly and does not roll over.
- **OR-3.** Extra hours are **prepaid packs** bought by one-time Checkout (Managed Payments supports one-time payments), e.g. 100 viewer-hours. Pack hours roll over for 12 months from purchase. Consume the allowance first, then the oldest pack first.
- **OR-4.** At zero remaining, video pauses: new video sessions are refused, live ones end at the next minute boundary with a status. Control and audio keep working: a show never breaks over billing. Manage alerts at 80% used and at 0.
- **OR-5.** No metered or arrears Stripe billing (no usage meters).
- **OR-6.** Manage gets a Usage view: hours used, included, trial hours remaining, pack hours remaining, expiry. Labels and values only; no explanatory prose in any UI.
- **OR-7.** Monthly reconciliation of our viewer-minutes against Cloudflare Realtime usage (Cloudflare GraphQL analytics or the dashboard), with a report the owner reads; a drift over 10% flags.
- **OR-8.** The Connect catalogue (per seat, all features, plus a 7-day event pass; owner ruling 2026-12-19) gets lookup keys too. Each Pro seat includes 5 Connect users.
- **OR-10.** Each trial organisation gets a **one-time allowance of 2 free Remote video viewer-hours** (120 minutes), shared across the whole organisation (owner, 2026-12-24). It never resets and never expires. Consumption order: monthly Pro allowance, then the trial allowance, then the oldest pack. An org that later buys a seat keeps any unused trial minutes.
- **OR-9.** New lookup keys `connect_seat_monthly`, `connect_seat_annual`, `connect_event_pass`, `remote_hours_100`. Prices are set by the owner in Stripe, never in code (the O12 figures are proposed, not final).

### Rulings made while planning L5 (for the owner to check)

13. **A viewer-minute is a UTC minute.** A metered session is charged one minute for every UTC calendar minute it is open in. The first is charged when the session opens (in advance). A 10 s view costs 1 minute; a view across a minute boundary costs 2. Every session of a show shares the same boundaries, so the gateway ticks once a minute per show, and months split cleanly on UTC minutes. Org time zones play no part.
14. **Metered = a playback session that carries `multiview`.** A session with only `pgm-audio` / `monitor-audio` (the A1 page, or a page's audio fallback) is recorded for reconciliation with `metered: false` and is never refused, charged or paused.
15. **Pause is per org, shown per show, and pages fall back to audio.** At zero the gateway sends `{type:"video", state:"paused", epoch}` to the pages of the show, ends each metered session at its next minute boundary with `{type:"video-paused", resource}`, and refuses a new metered session with `402 {"error":"video-hours"}`. A page that was playing video re-requests its audio tracks only. CVP keeps publishing while any listener remains.
16. **Overdraft is written off.** Remaining is checked at each boundary before the next minute is charged, so several viewers can take the last minutes together and end a few minutes below zero (at most one per open session). Those minutes count as used in the month and show in reconciliation; packs never go negative and the next month's allowance is not reduced.
17. **Allowance follows current seats.** A month's allowance = 1200 minutes × the org's Pro seats (`purchased + granted`) at the moment the usage is applied. A seat bought mid-month raises it at once; a cancelled one lowers it. Granted seats count. An org with no Pro seat has no monthly allowance; it has only its one-time 120-minute trial allowance (OR-10) and any packs (any org may buy one, a trial org included).
18. **Fail open.** When the platform cannot be reached, or does not know the show (gateway shows become platform shows in phase 3), the gateway allows video, keeps the minutes in its outbox and reports them when it can. Reports carry absolute totals per interval and month, so a retry or a late report never double counts.
19. **A dead viewer stops costing.** A tick does not charge a new minute to a session whose page has been silent for 75 s; the stale sweep (3 min, `STALE_SOCKET_MS`) then ends it. A playback row whose socket is gone (object restart, deploy) is ended by the next tick. An interval's total never goes down.
20. **Pack expiry** = the payment instant plus 12 calendar months in UTC, the day clamped to the month's last day (paid 2028-02-29T10:00Z → expires 2029-02-28T10:00Z). A minute is taken from a pack only while the pack is unexpired at the moment the usage is applied. Expired pack minutes are gone.
21. **Refunds and disputes.** A refund removes `ceil(pack minutes × amount_refunded / amount)` minutes, capped at the unused minutes. An open dispute removes every unused minute; a dispute closed `won` puts back what the dispute removed (never past expiry). An event pass refunded in full or disputed ends at once. All of it is recomputed from the fresh charge each time, so repeats change nothing.
22. **Alerts.** Used = viewer-minutes used this UTC month. 80% fires when `used >= 0.8 × (used + remaining)`; 0 fires when `remaining <= 0`. Each fires once per org per month (a pack bought after it does not re-arm it that month), shows as a pill on `/billing` and `/org`, and is audited. No email (out of scope).
23. **Connect users** an org may have = 5 × Pro seats (`purchased + granted`) + `purchased` Connect seats + the users of its event passes running now (10 × quantity each, for 7 × 24 h from payment). Connect seats are items on the org's one subscription (like Edge), bought and changed through R53/R54. Enforcing it is Connect's job (Out of scope).
24. **Members see Usage** (values only). Buying packs and passes needs org `owner` or `admin`, like every billing write.
25. **Numbering drift on `main`.** Since this plan was written, R52-R67 were taken by Connect (C8) and SSO (C9), and `migrations/0011_sso.sql` exists. Phase 4's routes are renumbered from the next free R number when L1 starts, and L1's migration takes the next free migration number. L5's routes are named H1-H4 below and take the next free R numbers when L5 starts; its migration takes the next free number then.
26. **Reconciliation compares bytes.** Realtime bills SFU egress in bytes, not minutes. Expected egress = the sum over intervals of minutes × 60 s × the interval's kbps / 8, where `multiview` is 4000 kbps (`VIDEO_KBPS`) and each audio track 102 kbps (measured, `docs/reference/remote-video-whip.md`). Drift = (Cloudflare egress − expected) / expected; |drift| > 10% flags. Congestion step-downs make real egress lower, so the owner tunes the first reports (O15).
27. **Event passes and hour packs need no subscription.** Both are one-time Checkouts and may be bought by any org, with or without a plan.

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
| 14. Video usage ledger and consumption | Subagent-driven | Opus | per-task **Fable, attack** | Money: allowance, packs, expiry |
| 15. Platform RPC: `videoUsage`, `connectEntitlement` | Subagent-driven | Opus | per-task **Fable, attack** (cross-org) | Gateway-to-platform trust, idempotency |
| 16. Gateway metering, refusal and pause | Subagent-driven | Opus | per-task **Fable** (crash, alarm, order) | On the show path: must never break a show |
| 17. Packs, event passes and Connect seats in Stripe | Subagent-driven | Opus | per-task **Fable, attack** | Money path, webhook |
| 18. Usage view, alerts, reconciliation | Subagent **with impeccable** for the pages | Opus | per-task Fable + impeccable review | UI, platform scope |
| 19. L5 deploy and sandbox acceptance | **Native only** | session | owner | Production, owner verification |

### Landings: merge as we go, never stack (owner)

Each landing branches from fresh `origin/main`, runs Task 13 on its own diff, and merges before the next one starts. Merging is safe because billing is inert until its secrets are set and the owner says yes to the deploy. If `main` goes red after a merge, fix it first. CI stays path-scoped: the existing `platform` job covers L1, L2 and L4, and the Windows jobs cover L3.

| Landing | Branch | Tasks | Leaves working | Gate before merge |
|---|---|---|---|---|
| **L1 Purchased seats + webhook** | `feat/platform-billing-webhook` | 1-3 (+4 after merge) | Any sandbox subscription carrying `metadata.org_id` (made in the Dashboard) raises that org's seats. A trial machine renews licensed. Duplicate events are no-ops. | Task 13; platform job green |
| **L2 Self-serve** | `feat/platform-billing-checkout` | 5-7 (+8 after merge) | A trial org buys by Checkout, changes seats and cancels on `/billing`. The machine drops the watermark live. | Task 13 + impeccable review; platform job green |
| **L5 Remote video hours + Connect catalogue** | `feat/platform-video-hours` | 14-18 (+19 after merge) | Remote video viewers use the org's monthly allowance, then prepaid packs bought on `/billing`; at zero video pauses and audio and control carry on. Connect seats and event passes are bought like seats and packs. `/billing` shows Usage; `/platform` shows the monthly reconciliation. | Task 13 + impeccable review; platform job and remote-gateway job green |
| **L3 CVP link** | `feat/cvp-billing-link` | 9 | `Add a seat` and `Manage seats` land on `/billing` | Task 13; Windows jobs green; `/billing` answering in production (Task 8 done) |
| **L4 Invoiced** | `feat/platform-billing-invoiced` | 10-11 (+12 after merge) | A platform admin starts a quote. Accepting it creates seats. The invoiced org opens the portal. Alerts and test clocks are on `/platform`. | Task 13 + impeccable review; platform job green |

L2 does not wait on L4: self-serve Checkout, the webhook and seat change or cancel all land and deploy before the invoiced channel exists. L3 can merge any time after Task 8.

L5 comes right after L2 and needs only L1 and L2 on `main` (it extends the webhook, R52-R54 and `/billing`). It does not wait on L3 or L4, and they do not wait on it. It merges on its own: the platform part is inert until its events and keys exist (O12-O14), and the gateway part is inert until the gateway is deployed with the `PLATFORM` binding (phase 3; until then the gateway is not deployed, spec 12). CI: the `platform` job and the remote-gateway job.

## Review Focus

1. **Two admins buy at once, or one double-clicks Buy.** Expected: a double submit with the same `op` gets the same Checkout Session (one billing operation, one Stripe idempotency key). A second admin's Checkout expires the first open session. If two subscriptions still land, seats sum and one alert is raised. Tests: Task 5 `same op twice: one session, same 303`, `new checkout expires the previous open session`; Task 3 `second subscription for an org sums and alerts once`.
2. **The buyer is back on `/billing` before the webhook arrives**, or the webhook beats the success redirect. Expected: the page shows `Processing` while the operation is `open`, polls R52, and shows the seats once applied. It never shows the seats as bought from the redirect alone. Tests: Task 5 `R52 pending_checkout while the session is open`; Task 7 `billing model: open checkout renders Processing, applied renders seats`.
3. **The customer cancels or changes quantity in the Link app**, outside `manage`. Expected: `customer.subscription.updated` (or `.deleted`) applies the fresh quantities or `canceled`. A cancel at period end keeps the seats until the period ends. Tests: Task 3 `update made outside manage applies fresh quantities`, `cancel_at_period_end keeps seats until status canceled`.
4. **Seats are lowered below use** (seat change, failed payment past grace, cancel). Expected: no lease is shortened. Licensed machines keep running and their renewals turn trial (`seats-over-limit`). A trial machine finds no seat. `/billing` shows the in-use count before the change is confirmed. Tests: Task 1 `purchased drop: live licensed rows untouched, renewal answers trial seats-over-limit`; Task 6 `lowering below in_use is allowed and kicks nobody`.
5. **Stripe objects deleted under us** (a customer's data-deletion request), or Stripe is down when an admin clicks Buy. Expected: a 404 on the fresh retrieve of a known subscription applies `canceled` and alerts. A missing customer is recreated on the next action. A Stripe 5xx or timeout leaves the operation `started` and answers `502 {"error":"stripe-unavailable"}`, and a retry with the same `op` reuses the idempotency key. Leases are never affected. Tests: Task 3 `fresh retrieve 404 applies canceled and alerts`; Task 5 `resource_missing customer is recreated`, `stripe 5xx: op stays started, retry reuses the key`.

**L5 (video hours):**

6. **The platform is down or slow mid-show.** Expected: video keeps playing and new viewers are let in; minutes wait in the gateway outbox and are reported when the platform answers; no minute is lost or counted twice. Tests: Task 16 `platform unreachable: session allowed, minutes kept, reported once when back`; Task 15 `same report twice and out of order apply once`.
7. **A tab closes without a goodbye** (laptop lid, crash, network gone, object restart). Expected: no new minute is charged after 75 s of silence, the session ends at the stale sweep or the next tick, and its interval is closed. Tests: Task 16 `silent page is not charged a new minute`, `orphan playback row is ended by the next tick`, `alarm after object restart closes open intervals without recharging`.
8. **The org runs out mid-show with an A1 operator and a TD watching.** Expected: the TD's video ends at the next minute boundary with `video-paused` and its page goes on with audio; the A1 page never notices; control frames keep flowing. Tests: Task 16 `pause at boundary: metered sessions end, audio-only sessions stay`, `control keeps working while paused`.
9. **The same purchase reaches the webhook twice, or by two events** (`checkout.session.completed` then `async_payment_succeeded`). Expected: one pack. Tests: Task 17 `same event twice credits once`, `completed and async_payment_succeeded for one session credit once`.
10. **A show runs across midnight UTC on the last day of the month.** Expected: minutes before 00:00 come from the old month, after from the new month's fresh allowance. Tests: Task 14 `UTC month boundary splits minutes and resets the allowance`; Task 16 `interval across midnight reports two months`.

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

### B5. L5: video hours, packs, Connect (added 2026-12-24)

Ids: `vp_` video pack, `cp_` Connect pass. Minutes are integers; months are `YYYY-MM` in UTC; times epoch ms.

**Tables** (`migrations/<next>_video_hours.sql`, Ruling 25):
- `video_intervals` (tenant): `id TEXT` (`<show_id>:<resource_id>`), `month TEXT`, `org_id NOT NULL`, `show_id NOT NULL`, `metered INTEGER 0/1`, `kbps INTEGER NOT NULL`, `minutes INTEGER NOT NULL CHECK (minutes >= 0)`, `updated_at`. PK `(id, month)`. Index `(org_id, month)`.
- `video_months` (tenant): `org_id`, `month`, `included_used`, `pack_used`, `overdraft` (all `INTEGER NOT NULL DEFAULT 0`). PK `(org_id, month)`.
- `video_packs` (tenant): `id "vp_…" PK`, `org_id NOT NULL`, `checkout_session_id TEXT UNIQUE NOT NULL`, `payment_intent_id TEXT UNIQUE NOT NULL`, `minutes INTEGER NOT NULL`, `paid_at`, `expires_at`, `used INTEGER NOT NULL DEFAULT 0`, `removed INTEGER NOT NULL DEFAULT 0` (refund), `dispute_removed INTEGER NOT NULL DEFAULT 0`, `CHECK (used + removed + dispute_removed <= minutes)`. Index `(org_id, paid_at)`.
- `connect_passes` (tenant): `id "cp_…" PK`, `org_id NOT NULL`, `checkout_session_id TEXT UNIQUE NOT NULL`, `payment_intent_id TEXT UNIQUE NOT NULL`, `users INTEGER NOT NULL`, `starts_at`, `ends_at`. Index `(org_id, ends_at)`.
- `video_trial` (tenant): `org_id PK`, `minutes INTEGER NOT NULL DEFAULT 120`, `used INTEGER NOT NULL DEFAULT 0`, `CHECK (used <= minutes)`. Created lazily on an org's first `applyUsage` or `usageView` (OR-10); never reset.
- `video_ledger` (tenant): `org_id PK`, `version INTEGER NOT NULL` (the compare-and-set token for every write to `video_months` and `video_packs.used`).
- `video_alerts` (tenant): `org_id`, `month`, `level CHECK IN ('80','0')`, `at`. PK `(org_id, month, level)`.
- `usage_reconciliations` (platform-level): `month PK`, `run_at`, `metered_minutes`, `audio_minutes`, `expected_bytes`, `cloudflare_bytes` (nullable), `drift REAL` (nullable), `source CHECK IN ('graphql','manual')` (nullable), `status CHECK IN ('ok','drift','no-token','unavailable')`.
- Widened checks (SQLite cannot alter a CHECK, so the migration rebuilds the table and copies its rows, in one migration): `subscription_seats.product` adds `'connect'`; `billing_operations.kind` adds `'pack'`; `billing_alerts.kind` adds `'usage-drift'`.

**Units** (`src/billing/units.ts`, the only place they live): `MINUTES_PER_SEAT_MONTH = 1200`; `TRIAL_MINUTES_PER_ORG = 120` (OR-10, one-time); `CONNECT_USERS_PER_PRO_SEAT = 5`; `UNIT_CONTENTS = { remote_hours_100: { kind: "hours", minutes: 6000 }, connect_event_pass: { kind: "event-pass", users: 10, ms: 7 * 86_400_000 } }`; lookup keys `connect_seat_monthly` / `connect_seat_annual` map to product `connect`.

**Consumption** (`applyUsage`, Task 14). For each month with a positive delta, oldest month first:
```text
left_included = max(0, 1200 × pro_seats(org, now) − included_used(M))
take min(d, left_included) into included_used(M)
then the one-time trial allowance: take min(rest, 120 − video_trial.used) into video_trial.used   (OR-10)
then, packs with paid_at <= now < expires_at and minutes − used − removed − dispute_removed > 0,
  ordered by paid_at, id: take from each in turn into used
whatever is left: overdraft(M) += it   (Ruling 16)
```
`remaining(org, now)` = `max(0, 1200 × pro_seats − included_used(current month))` + `(120 − video_trial.used)` + the unused minutes of packs unexpired at `now`. State: `remaining > 0` → `ok`, else `paused`.

**Gateway RPC** (on `PlatformRpc`, `src/rpc.ts`; phase 3 binds it in the gateway as `PLATFORM`):
- `videoUsage({show_id, intervals: {id, month, minutes, metered, kbps}[]}): Promise<{state: "ok" | "paused" | "unknown-show", remaining_minutes: number | null}>`. At most 500 intervals per call; `id` is `<resource_id>` (`^[A-Za-z0-9_-]{8,64}$`), `month` `^\d{4}-(0[1-9]|1[0-2])$`, `minutes` 0-50000, `kbps` 1-20000; a bad item rejects the call (`bad-request`). `minutes` is the interval's **absolute** total for that month; the platform stores `MAX(stored, sent)` and charges only the difference. The show resolves to its org through `shows` (archived shows included). An unknown show: nothing is stored, `unknown-show`.
- `connectEntitlement(org_id: string): Promise<{users: number, included: number, purchased: number, passes: number}>` (Ruling 23). Connect reads it; Connect enforces it (Out of scope).

**Routes** (numbers at execution, Ruling 25):

| # | Method + path | Auth | Request | 2xx response | Errors |
|---|---|---|---|---|---|
| H1 | `GET /api/org/billing/usage` | org-member | | `{month, used_minutes, included_minutes, overdraft_minutes, pack_left_minutes, remaining_minutes, state:"ok"\|"low"\|"paused", packs:[{id, minutes, left_minutes, paid_at, expires_at}], connect:{users, included, purchased, passes:[{users, ends_at}]}, can_buy}` (`low` = the 80% alert holds this month) | 401, 404 |
| H2 | `POST /api/org/billing/packs` | org-admin (form: `csrf`, `op`, `item` `hours`\|`event-pass`, `quantity` 1-20) | | **303** to the Checkout Session URL | 400 bad-request, 403 acting-not-allowed, 502 stripe-unavailable, 503 not-configured |
| H3 | `GET /api/platform/billing/usage` | platform-admin | | `{reconciliations:[{month, run_at, metered_minutes, audio_minutes, expected_bytes, cloudflare_bytes, drift, source, status}] (newest first, max 24), orgs:[{org_id, name, used_minutes, remaining_minutes, state}]}` | 403 |
| H4 | `POST /api/platform/billing/reconciliation` | platform-admin | `{month, cloudflare_bytes?}` (with `cloudflare_bytes`: the dashboard figure, `source: manual`) | `{reconciliation}` | 400, 403, 409 month-not-over |

H2 Checkout parameters, exactly: `mode: "payment"`, `customer` (`ensureCustomer`), `client_reference_id: org_id`, `managed_payments: {enabled: true}`, `line_items: [{price: priceIdFor(lookup key), quantity}]`, `metadata: {org_id, item}`, `payment_intent_data: {metadata: {org_id}}`, `success_url: ${PUBLIC_ORIGIN}/billing?pack=done`, `cancel_url: ${PUBLIC_ORIGIN}/billing`, `expires_at: now + 30 min`, and none of the Managed Payments unsupported parameters.

**Audit**: `billing.pack.start` (detail `{item, quantity}`), `billing.pack.credit` (actor Stripe; detail `{item, minutes|users}`), `billing.pack.remove` (detail `{minutes|ends_at, reason: "refund"|"dispute"|"dispute-won"}`), `billing.video.alert` (detail `{month, level}`), `billing.reconcile` (platform-level, detail `{month, status}`).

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

- [ ] **Step 1:** Dispatch a fresh reviewer on the most capable model with: this plan's Global Constraints, Contract, Review Focus and the landing's task texts; spec 8.3, 8.4, 8.7 and 11; and the PR diff. Use the attack brief from Execution (L5: plus its own brief), and for L2, L4 and L5 an impeccable design review of the pages as well. For L5 add spec 9.6 and `docs/reference/remote-protocol.md`.
- [ ] **Step 2:** Fix Critical and Important findings on the PR, re-run `npx vitest run && npm run typecheck` (L3: the Windows test filter of Task 9; L5: also `cd services/remote-gateway && npx vitest run && npm run typecheck`), and merge only when green.

---

## Landing L5: Remote video hours + Connect catalogue (amendment 2026-12-24)

Branch `feat/platform-video-hours` from fresh `origin/main` once L2 has merged. Tasks 14-18, Task 13 on the diff, merge, then Task 19. Owner rulings OR-1 to OR-9 and Rulings 13-27 bind; Contract B5 is the interface. The attack brief for this landing adds: *use video without being charged, charge one org for another org's viewers, credit a pack twice or keep pack hours after a refund, make a billing state stop a show's control or audio.*

### Task 14: Video usage ledger and consumption

**Files:**
- Create: `migrations/<next>_video_hours.sql` (B5 tables and the widened checks), `src/billing/units.ts`, `src/billing/usage.ts`
- Modify: `src/lib/db.ts` (`TENANT_TABLES` += `video_intervals`, `video_months`, `video_packs`, `connect_passes`, `video_ledger`, `video_alerts`; `usage_reconciliations` platform-level), `src/lib/crypto.ts` (`newId` prefixes `vp`, `cp`), `test/billingWorld.ts` (`putPack(db, {org_id, minutes, paid_at, used?, removed?})`), `docs/reference/platform-api.md` (Billing section: B5 tables, units, consumption)
- Test: `test/videoUsage.test.ts`

**Interfaces:**
- Consumes: `seatSummary` (Task 1) for Pro `purchased + granted`.
- Produces, `src/billing/usage.ts`:
  - `utcMonth(t: number): string` (`"2027-01"`); `addUtcMonths(t: number, n: number): number` (Ruling 20 clamp).
  - `applyUsage(db: D1Database, org_id: string, deltas: Record<string, number>, now: number): Promise<void>`: the B5 consumption, written in one D1 batch guarded by `video_ledger.version` (compare-and-set; on a lost race re-read and retry, at most 3 times, then throw `HttpError(503, "conflict")`). Also inserts `video_alerts` rows and their `billing.video.alert` audit when a threshold is crossed (Ruling 22).
  - `usageView(db: D1Database, org_id: string, now: number): Promise<UsageView>`, the H1 body without `can_buy`. `remaining(db, org_id, now): Promise<number>` = `usageView(...).remaining_minutes`.

- [ ] **Step 1: Write the failing tests** (`test/videoUsage.test.ts`; `now` injected, an org with grant Pro 1 = 1200 included minutes unless stated):

```ts
it('allowance first: 100 minutes use included only', ...)            // included_used 100, pack.used 0, remaining = 1100 + pack
it('then oldest pack first', ...)                                     // packs A (paid Jan 2) and B (paid Jan 9), 6000 each; usage 1200+6100 → included 1200, A.used 6000, B.used 100
it('allowance does not roll over', ...)                               // Jan uses 200; Feb view: included_minutes 1200, used 0
it('UTC month boundary splits minutes and resets the allowance', ...) // deltas {'2027-01': 1250, '2027-02': 30} on Pro 1 + pack 6000 → Jan included 1200 + pack 50; Feb included 30, pack untouched by Feb
it('month is UTC whatever the org', ...)                              // utcMonth(Date.UTC(2027,0,31,23,59,59)) === '2027-01'; utcMonth(Date.UTC(2027,1,1,0,0,0)) === '2027-02'
it('pack expires 12 months after payment', ...)                       // paid 2027-01-15T10:00Z → expires_at === Date.UTC(2028,0,15,10); usage at expires_at-1 takes from it, at expires_at does not
it('expiry clamps to the end of a short month', ...)                  // addUtcMonths(Date.UTC(2028,1,29,10), 12) === Date.UTC(2029,1,28,10)
it('expired minutes are gone from remaining', ...)                    // pack 6000 used 100, now = expires_at → remaining excludes it
it('zero remaining: overdraft written off, packs never negative', ...) // remaining 2, delta 5 → overdraft 3, every pack used <= minutes, state paused
it('allowance follows current seats', ...)                            // Pro 1, used 1200; grant Pro 2 more → remaining +2400 at once
it('org with no Pro seat has only the trial allowance', ...)          // trial org, no pack, nothing used → remaining 120; after 120 used → remaining 0, state paused
it('trial allowance is one-time: never resets in a new month', ...)   // Jan uses 120 of trial; Feb view: trial_remaining 0
it('order: monthly allowance, then trial, then oldest pack', ...)     // Pro 1 + trial 120 + pack 6000; usage 1300 → included 1200, trial 100, pack 0
it('trial minutes survive buying a seat', ...)                        // trial org uses 50; buys Pro 1 → trial_remaining 70, included 1200
it('concurrent applies both land', ...)                               // two applyUsage at once of 10 each → included_used 20 (CAS retry)
it('80% alert once per month, 0 alert once per month', ...)           // cross 80% twice in Jan → one row + one audit; Feb crosses again → second row
it('a pack bought after the 80% alert does not re-arm it that month', ...)
it('ledger never touches grants, subscriptions or leases', ...)
```

- [ ] **Step 2: Run to verify they fail.** `cd services/platform && npx vitest run test/videoUsage.test.ts`. Expected: FAIL (no tables, no module).
- [ ] **Step 3: Write the migration** (B5 tables with the comments the other migrations carry; the three table rebuilds copy every row and keep the indexes) **and `units.ts`.**
- [ ] **Step 4: Implement `utcMonth`, `addUtcMonths`, `applyUsage`, `usageView`** to B5. Pro seats come from `seatSummary` at `now`.
- [ ] **Step 5: Run the whole suite.** `npx vitest run && npm run typecheck`. Expected: PASS, the L1/L2 billing suites included (the rebuilt tables keep their behaviour).
- [ ] **Step 6: Commit**

```bash
git add migrations src/billing/units.ts src/billing/usage.ts src/lib/db.ts src/lib/crypto.ts test/videoUsage.test.ts test/billingWorld.ts test/router.test.ts ../../docs/reference/platform-api.md
git commit -m "Platform billing: video usage ledger, allowance then oldest pack, 12-month expiry"
```

### Task 15: Platform RPC `videoUsage` and `connectEntitlement`

**Files:**
- Modify: `src/rpc.ts` (two methods), `src/billing/usage.ts` (`recordIntervals`), `src/platform/seats.ts` (`connectUsersSql`, `SeatSummary.connect`), `docs/reference/platform-api.md` (C5: the two methods; R12/R44 `seats.connect`)
- Test: `test/videoRpc.test.ts`

**Interfaces:**
- Consumes: `applyUsage`, `remaining` (Task 14).
- Produces: `recordIntervals(db, show_id, intervals, now): Promise<{org_id: string, deltas: Record<string, number>} | null>`: upserts `video_intervals` with `minutes = MAX(minutes, excluded.minutes)` and returns the metered deltas by month (null for an unknown show). `PlatformRpc.videoUsage` = validate → `recordIntervals` → `applyUsage` → `{state, remaining_minutes}`. The interval upsert and the ledger write are one batch (the interval rows are part of the CAS batch, so a lost race recomputes the deltas).
- Produces: `PlatformRpc.connectEntitlement(org_id)` and `SeatSummary.connect = {included, purchased, passes, users}` (Ruling 23; `purchased` from `subscription_seats` product `connect` with B2's counting rule; `passes` = sum of `users` of `connect_passes` with `starts_at <= now < ends_at`).

- [ ] **Step 1: Write the failing tests** (`test/videoRpc.test.ts`, calling the entrypoint as the service binding does):

```ts
it('a report charges its minutes to the show\'s org', ...)          // show of org A, interval 3 min metered → A included_used 3; org B unchanged
it('same report twice and out of order apply once', ...)           // send {m:5} then {m:3} then {m:5} → stored 5, included_used 5
it('totals only grow: a report lower than stored changes nothing', ...)
it('audio-only intervals are stored and never charged', ...)        // metered:false, 60 min → video_intervals row, included_used 0
it('returns remaining and paused at zero', ...)                    // remaining 2, report +2 → {state:'paused', remaining_minutes:0}
it('unknown show: nothing stored, unknown-show', ...)
it('archived show still charges its org', ...)
it('bad item rejects the whole call', ...)                         // month '2027-13', minutes -1, 501 intervals, id with '/' → bad-request, nothing stored
it('connectEntitlement = 5 per Pro seat + Connect seats + running passes', ...) // Pro 2 granted, sub connect 3, pass 10 ending tomorrow, pass 10 ended yesterday → users 23
it('connect users on R12 seats for admins', ...)
```

- [ ] **Step 2: Run to verify they fail.** `npx vitest run test/videoRpc.test.ts`. Expected: FAIL.
- [ ] **Step 3: Implement** `recordIntervals`, the two RPC methods and `connectUsersSql`.
- [ ] **Step 4: Run tests.** `npx vitest run && npm run typecheck`. Expected: PASS.
- [ ] **Step 5: Commit** `git commit -m "Platform billing: videoUsage and connectEntitlement on PlatformRpc"`.

### Task 16: Gateway metering, refusal and pause

**Files:**
- Create: `services/remote-gateway/src/metering.ts` (pure: `minutesByMonth`, tick decisions)
- Modify: `services/remote-gateway/src/show-room.ts` (table `video_usage`; one `endWhep(row, reason, now)` for every `whep_sessions` delete, replacing the five delete sites: `dropWhep`, eviction in `whepPost`, `whepResource` DELETE, `retirePublisher` via `dropWhep`, `releaseInviteById`; the refusal in `whepPost`; `meterTick` in `alarm()`; `VideoState` += `"paused"`), `services/remote-gateway/src/env.d.ts` + `wrangler.jsonc` (`services: [{binding: "PLATFORM", service: "corevideo-platform", entrypoint: "PlatformRpc"}]`), `services/remote-gateway/public/video.js` (state `paused`, frame `video-paused`, audio fallback), the pages that show the player state (`Video paused` pill), `services/remote-gateway/README.md`, `docs/reference/remote-protocol.md` (the `paused` state, `video-paused`, 402 `video-hours`), `docs/reference/remote-video-whip.md` ("Gateway contract": metering)
- Test: `services/remote-gateway/test/metering.test.ts`, `services/remote-gateway/test/pages/video.test.js`

**Interfaces:**
- Consumes: `PLATFORM.videoUsage` (Task 15). Tests use a fake `PLATFORM` binding that records calls, answers a set `remaining`, and can throw or hang.
- Produces, `src/metering.ts`:
  - `minutesByMonth(start: number, end: number): Record<string, number>`: the UTC minutes `[floor(start/60000), floor((end−1)/60000)]` grouped by the UTC month of each minute; `end <= start` counts the first minute (Ruling 13).
  - Constants: `METER_TICK_MS = 60_000`, `METER_SILENT_MS = 75_000`, `AUDIO_TRACK_KBPS = 102`, `PLATFORM_TIMEOUT_MS = 2_000`, `MAX_REPORT = 500`.
- DO storage: `video_usage (resource_id PK, started_at, charged_through INTEGER /* last charged UTC minute index */, ended_at, metered, kbps, minutes_json /* {month: total} */, reported_json)`; meta `hours_state` (`ok`|`paused`|`unknown`) and `hours_at`.
- Rules:
  - Open (`whepPost`, after the SFU answers): metered and `hours_state === "paused"` (from a report under 60 s old) → `402 {"error":"video-hours"}` and the SFU session closed. Otherwise insert the `video_usage` row charging the current minute. `hours_state` older than 60 s or absent → report first (2 s timeout); no answer → allow (Ruling 18).
  - `meterTick(now)` at each UTC minute boundary while any `video_usage` row is open or unreported: (1) end rows whose `whep_sessions` row or socket is gone (`ended_at = now`, nothing more charged); (2) report every row whose totals differ from `reported_json` (absolute totals) and store the answer; (3) answer `paused` → end every metered session with `{type:"video-paused", resource}` and broadcast `{type:"video", state:"paused"}`, charging no new minute; else charge the new minute to every open metered and audio row whose socket pinged within `METER_SILENT_MS`; (4) delete rows that are ended and fully reported. The platform failing leaves rows unreported for the next tick. `alarm()` arms the next boundary as one more deadline beside the existing ones.
  - `hours_state` back to `ok` (a pack bought) → broadcast the normal video frame; pages request video again.
  - Control frames, presence and the CVP link never read `hours_state`.

- [ ] **Step 1: Write the failing tests** (`test/metering.test.ts`, with the fake `PLATFORM` and the existing DO test helpers; time moved with `vi.setSystemTime`):

```ts
it('minutesByMonth counts UTC minutes touched', ...)                  // (00:00:10, 00:00:20) → 1; (00:00:50, 00:01:10) → 2; (t, t) → 1
it('interval across midnight reports two months', ...)               // 2027-01-31T23:59:30Z → 2027-02-01T00:00:30Z → {'2027-01':1,'2027-02':1}
it('start and stop: open charges the first minute, ticks one per minute, stop charges none after', ...) // open 10:00:20, ticks 10:01, 10:02, DELETE at 10:02:30 → total 3, one final report of 3
it('every whep delete closes its interval', ...)                     // each of: DELETE, eviction, client gone, publisher retired, invite released → ended_at set, no further charge
it('silent page is not charged a new minute', ...)                   // no ping for 80 s → next tick does not charge it; stale sweep ends it
it('orphan playback row is ended by the next tick', ...)             // whep row with no live socket → ended at tick, total unchanged
it('alarm after object restart closes open intervals without recharging', ...) // re-create the DO over the same storage, fire alarm → rows ended, totals equal before/after, reported once
it('same totals are never reported twice; a failed report is retried with the same totals', ...)
it('platform unreachable: session allowed, minutes kept, reported once when back', ...) // PLATFORM throws for 3 ticks → sessions continue; on recovery one call carries the full totals
it('platform slow: open waits at most 2 s, then allows', ...)
it('refusal at zero: new metered session is 402 video-hours, audio-only is 201', ...)
it('pause at boundary: metered sessions end, audio-only sessions stay', ...) // answer paused at 10:05 tick → multiview session gets video-paused and its SFU tracks close; pgm-audio-only session untouched; no minute charged at 10:05
it('control keeps working while paused', ...)                       // a TD control frame reaches CVP and state frames reach pages while hours_state paused
it('a pack bought resumes video', ...)                              // next answer ok → video frame state live/starting again; new metered session 201
it('unknown-show is allowed and logged', ...)
it('a minute is never charged twice across tick and close in the same minute', ...)
```

In `test/pages/video.test.js`: `paused state stops video and requests audio tracks only`, `video-paused for its own resource falls back to audio`, `paused shows the pill Video paused and no sentence`.

- [ ] **Step 2: Run to verify they fail.** `cd services/remote-gateway && npx vitest run test/metering.test.ts test/pages/video.test.js`. Expected: FAIL.
- [ ] **Step 3: Implement `src/metering.ts`, then `endWhep` (refactor only: the existing gateway suites stay green), then the open-time refusal and `meterTick`, then the page changes.**
- [ ] **Step 4: Run the whole gateway suite.** `npx vitest run && npm run typecheck`. Expected: PASS, `video.test.ts`, `final.test.ts` and `invite-lock.test.ts` included.
- [ ] **Step 5: Docs and commit.**

```bash
git add services/remote-gateway docs/reference/remote-protocol.md docs/reference/remote-video-whip.md
git commit -m "Remote gateway: meter video viewer-minutes, refuse at zero, pause at the minute boundary"
```

### Task 17: Packs, event passes and Connect seats in Stripe

**Files:**
- Modify: `src/billing/stripe.ts` (`retrieveCheckoutSessionWithItems(id)`, `retrieveCharge(id)` with `dispute` expanded), `test/fakeStripe.ts` (payment-mode sessions, line items, charges, refunds, disputes, the four new lookup keys), `src/billing/routes.ts` (H2; R53/R54 accept `connect` 0-1000), `src/billing/apply.ts` (`subscriptionIdFor` routes payment-mode sessions and charge events away; `rowFromSubscription` maps the Connect lookup keys to `connect`), `src/billing/webhook.ts`
- Create: `src/billing/purchases.ts`
- Modify: `test/isolation.test.ts` (H2), `docs/reference/platform-api.md`
- Test: `test/purchases.test.ts`

**Interfaces:**
- Consumes: `startOperation`, `ensureCustomer`, `catalogue`/`priceIdFor` (Task 5), the webhook's org checks (Task 3 steps 5-6), `UNIT_CONTENTS`, `addUtcMonths`.
- Produces, `src/billing/purchases.ts`:
  - `applyPurchase(db, api, event: {id, type}, sessionId: string, now): Promise<ApplyResult>`: session retrieved fresh with line items; `mode !== "payment"` or `payment_status !== "paid"` → record the event, 200; org checks as Task 3; one batch: `INSERT … ON CONFLICT (checkout_session_id) DO NOTHING` into `video_packs` (`minutes = 6000 × quantity`, `paid_at = now`, `expires_at = addUtcMonths(now, 12)`) or `connect_passes` (`users = 10 × quantity`, `starts_at = now`, `ends_at = now + 7 d`), the `stripe_events` row, `billing.pack.credit` audit only when inserted, the `pack` op → `done`.
  - `applyChargeChange(db, api, event, chargeId, now)`: charge retrieved fresh; its `payment_intent` finds a pack or pass (none → record, 200: a subscription invoice charge is not ours); sets `removed` / `dispute_removed` / `ends_at` to the Ruling 21 values computed from the fresh charge.
  - Webhook routing: `checkout.session.completed` (mode `payment`) and `checkout.session.async_payment_succeeded` → `applyPurchase`; `charge.refunded`, `charge.dispute.created`, `charge.dispute.closed` → `applyChargeChange`; the subscription path of Task 3 is unchanged.

- [ ] **Step 1: Write the failing tests** (`test/purchases.test.ts`):

```ts
it('H2: admin gets a 303 to a payment-mode Managed Payments session', ...) // captured body: mode=payment, managed_payments[enabled]=true, metadata[org_id], payment_intent_data[metadata][org_id], line item price = remote_hours_100's id; none of the unsupported parameters
it('H2: member 403, acting platform admin 403 acting-not-allowed', ...)
it('H2: price comes from the lookup key only; quantity 0 or 21 is 400', ...)
it('H2: same op twice gives one session', ...)
it('paid session credits 6000 minutes per unit, expiring in 12 months', ...) // quantity 2 → 12000, expires_at = addUtcMonths(paid_at, 12)
it('same event twice credits once', ...)                                     // one video_packs row, one billing.pack.credit audit
it('completed and async_payment_succeeded for one session credit once', ...)
it('unpaid completed session credits nothing; async success later credits', ...)
it('pack for org A can never credit org B', ...)                             // metadata.org_id = B on A's customer → 409 org-mismatch, nothing credited
it('event pass gives 10 users per unit for 7 days', ...)                     // connectEntitlement +20 now, +0 at starts_at + 7 d
it('full refund removes every unused minute', ...)                           // pack 6000 used 1000 → removed 5000, remaining drops 5000
it('partial refund removes its share, capped at unused', ...)               // refund 50% of a pack used 4000 → removed 2000 (ceil(6000×0.5)=3000 capped at 2000)
it('refund event twice removes once', ...)
it('dispute removes unused minutes; dispute won puts them back', ...)
it('refund or dispute of an event pass ends it now', ...)
it('a charge that is not a pack or pass is recorded and ignored', ...)
it('connect seats: checkout with connect 3 sets purchased connect 3', ...)  // R53 form connect=3 → line item connect_seat_monthly × 3; webhook → seats.connect.purchased 3
it('seat change can add and lower connect seats', ...)                       // R54 connect 3 → 5 uses always_invoice; 5 → 1 create_prorations
```

- [ ] **Step 2: Run to verify they fail.** `npx vitest run test/purchases.test.ts`. Expected: FAIL.
- [ ] **Step 3: Implement** the port additions, FakeStripe additions, `purchases.ts`, H2 and the R53/R54 `connect` fields.
- [ ] **Step 4: Sandbox check (needs O12; local `wrangler dev` with sandbox keys):** create one real payment-mode Checkout Session with `managed_payments[enabled]=true` for `remote_hours_100`. If Stripe refuses a parameter, drop that parameter and record it in `platform-api.md` and the test. If Stripe refuses Managed Payments for one-time payments at all, stop and ask the owner (the alternative changes who the seller is).
- [ ] **Step 5: Run tests.** `npx vitest run && npm run typecheck`. Expected: PASS.
- [ ] **Step 6: Commit** `git commit -m "Platform billing: prepaid video hour packs, Connect event passes and Connect seats"`.

### Task 18: Usage view, alerts and monthly reconciliation

**Files:**
- Create: `src/billing/reconcile.ts`, `src/billing/usageRoutes.ts` (H1, H3, H4)
- Modify: `src/index.ts` (`scheduled` runs `reconcileMonth` for the previous UTC month when `controller.cron === "0 6 1 * *"`), `wrangler.jsonc` (`"crons": ["*/15 * * * *", "0 6 1 * *"]`; var `CF_ACCOUNT_ID`; optional secret `CF_ANALYTICS_TOKEN` in `src/env.d.ts`), `src/pages/billing.ts` + `public/billing.js` + `public/billing-model.js` (Usage section, `Buy hours`, `Buy event pass`, Connect row), `src/pages/org.ts` + `public/org.js` (pill), `src/pages/platform.ts` + `public/platform.js` (Usage section), `test/isolation.test.ts`, `test/pages.test.ts`, `docs/reference/platform-api.md`, `README.md`
- Test: `test/reconcile.test.ts`, `test/billingModel.test.ts`

**Interfaces:**
- Consumes: `usageView` (Task 14), `video_intervals` (Task 15), `raiseAlert` (Task 3).
- Produces, `src/billing/reconcile.ts`: `expectedBytes(intervals: {minutes, kbps}[]): number` (Ruling 26: `Σ minutes × 60 × kbps × 1000 / 8`); `reconcileMonth(env, month: string, now: number, manualBytes?: number): Promise<Reconciliation>` (upserts `usage_reconciliations`; status `drift` raises `billing_alerts` kind `usage-drift` for that month; no token → `no-token`; a GraphQL error → `unavailable`).
- Cloudflare query (not verified; checked in Step 4): `POST https://api.cloudflare.com/client/v4/graphql`, dataset `callsUsageAdaptiveGroups` filtered by `appId = REALTIME_APP_ID` and the month's dates, `sum { egressBytes }`. Fallback: H4 with the dashboard's Realtime egress for the month (`source: manual`).

Exact copy (labels, values, actions, status only):
- `/billing` Usage: heading `Usage`; rows `Video hours used` `<h.h>`, `Included` `<h.h>`, `Pack hours` `<h.h>`, `Expires` `<date>` (the soonest pack), `Remaining` `<h.h>`; pills `80% used`, `Video paused`; actions `Buy hours` (quantity `Packs of 100 hours`), `Buy event pass` (quantity `Packs of 10 users`). Connect row: `Connect users` `<users>`, `Included` `<n>`, `Purchased` `<n>`, `Event pass` `<users> · until <date>`. Members: values, no actions.
- `/org` Overview: the pill `80% used` or `Video paused` beside `Billing`.
- `/platform` Usage: heading `Reconciliation`; columns `Month`, `Viewer minutes`, `Audio minutes`, `Expected`, `Cloudflare`, `Drift`, `Source`, `Status`; status labels `OK`, `Drift`, `No token`, `Unavailable`; action `Run`, `Enter dashboard figure`.

- [ ] **Step 1: Write the failing tests.** `test/reconcile.test.ts`:

```ts
it('expected bytes from minutes and kbps', ...)              // 60 min × 4102 kbps → 60*60*4102*1000/8
it('within 10% is ok, beyond flags drift and alerts once', ...) // cloudflare = expected × 1.09 → ok; × 1.11 → drift + one usage-drift alert across two runs
it('no token is no-token, GraphQL error is unavailable', ...)
it('cron on the 1st reconciles the previous UTC month', ...)   // scheduled at 2027-02-01T06:00Z → month '2027-01'
it('H4 manual figure records source manual; current month is 409 month-not-over', ...)
it('H1: member sees values; admin can_buy; acting cannot buy', ...)
it('H3 and H4 are platform-admin only', ...)
```

`test/billingModel.test.ts`: `usage renders hours with one decimal`, `80% renders the pill 80% used`, `paused renders Video paused`, `soonest expiry shown`, `member sees no Buy hours`. `test/pages.test.ts`: `no page sentence on /billing` (extends the Task 7 check to the Usage section), `/platform Usage renders for platform_admin only`.
- [ ] **Step 2: Run to verify they fail.** Expected: FAIL.
- [ ] **Step 3: Implement the routes and `reconcile.ts`, then the page sections with the impeccable skill** (match `/billing` and `/platform`).
- [ ] **Step 4: Sandbox check (needs O14):** introspect the GraphQL schema for the Realtime SFU dataset and run the query for the current month. If the dataset or field names differ, use the real ones and update this plan's line and `platform-api.md`. If no SFU dataset exists, keep the manual path only and say so in `README.md` Status.
- [ ] **Step 5: Run tests and the a11y scan; screenshots at 360 px and 1280 px.** Expected: PASS, no violations, no horizontal scroll.
- [ ] **Step 6: Commit** `git commit -m "Platform billing: Usage view, video hour alerts and monthly Realtime reconciliation"`.

### Task 19: L5 deploy and sandbox acceptance (native, after L5 merges)

Needs O11-O14. The gateway part is accepted only where the gateway runs with the `PLATFORM` binding (phase 3); until then Step 3 runs against `wrangler dev` of both Workers with the sandbox keys.

- [ ] **Step 1:** With the owner's yes: migrations, then deploy the platform Worker. `GET /api/org/billing/usage` signed out → 401.
- [ ] **Step 2: Buy.** On a test org with Pro 1: `Buy hours` × 1 with `4242…` → `Pack hours 100.0`, `Expires <date + 12 months>`. `stripe events resend` of the completed event → still one pack. `Buy event pass` × 1 → `Connect users` +10 until `+7 days`. Refund half the pack in the Dashboard → pack hours drop by 50.0 (or the unused part).
- [ ] **Step 3: Watch and pause.** Use a sandbox org with no Pro seat and no pack, or set `included_used` near the allowance with `wrangler d1 execute`. Open a TD page and an A1 page on a test show. Expected: TD video refused (`Video paused`), A1 audio plays, control works. Buy a pack → video starts within one minute. Drain it again → TD video ends at the next minute boundary; A1 carries on. Record the times.
- [ ] **Step 4: Crash.** Kill a TD browser tab mid-minute; after the stale sweep its interval is closed and its total did not grow after the last ping.
- [ ] **Step 5: Reconciliation.** `Run` for the previous month on `/platform`; record status and drift; the owner reads it (O15).
- [ ] **Step 6:** Update `README.md` Status, `platform-api.md` Status and memory `cvp-platform-design-2026-12-19.md`.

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
  | 8.7 Remote video hours (amendment 2026-12-24): only video metered (OR-1) | Task 16 (`multiview` = metered, Ruling 14) |
  | 20 viewer-hours per Pro seat per month, no roll-over (OR-2) | Task 14 |
  | Prepaid packs by one-time Checkout, 12-month roll-over, allowance then oldest pack (OR-3) | Tasks 14, 17 |
  | Pause at zero, control and audio unaffected, alerts at 80% and 0 (OR-4) | Tasks 14, 16, 18 |
  | No usage meters (OR-5) | Out of scope; H2 is `mode: payment` |
  | Usage view, values only (OR-6) | Task 18 |
  | Monthly reconciliation, 10% drift flag (OR-7) | Task 18; O14, O15 |
  | Connect catalogue, 5 users per Pro seat, entitlement for Connect (OR-8, OR-9) | Tasks 15, 17; O12 |
- **Gaps found and fixed inline in the L5 amendment:**
  - A playback row can be deleted by five paths; Task 16 funnels them through one `endWhep` so no interval stays open.
  - Realtime bills bytes, not minutes (Ruling 26).
  - Route and migration numbers collided with Connect and SSO work on `main` (Ruling 25).
  - The widened CHECKs need table rebuilds (B5).

- **Gaps found and fixed inline:**
  - CSP `form-action` would have blocked the 303 to Stripe (Task 5).
  - The restricted key lacked the portal permission (O2, Ruling 5).
  - Test clocks cannot move a real-time grace (Ruling 1).
- **Types:** `purchasedSql`/`seatsSql`/`voltOnSql` (Task 1), `StripeApi`/`billingConfig`/`requireBilling` (Task 2), `applySubscription`/`subscriptionIdFor`/`raiseAlert` (Task 3) and `startOperation`/`ensureCustomer`/`catalogue`/`priceIdFor` (Task 5) are the names every later task uses.
