# Platform phase 0: questions service hardening — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** The Cloudflare questions Worker (`questions.iamfatness.us`) never downloads a whole Mukana dataset, never makes a Firebase read per client request, and only serves allowlisted events, with no CoreVideo Pro change.

**Architecture:** Remove the two full-download endpoints. Put every remaining one-shot Firebase read (`panel_onlinelist`, and the `panel_list` fallback) behind one shared, time-limited, single-flight cache that serves the last good value when a read fails or the per-event read budget is spent. Reject events that are not on a configured allowlist in the router, before a Durable Object or a Firebase stream is touched.

**Tech Stack:** TypeScript, Cloudflare Workers + Durable Objects, vitest with `@cloudflare/vitest-pool-workers`, wrangler.

**Spec:** `docs/superpowers/specs/2026-12-19-corevideo-platform-design.md`, section 9.4 "Phase 0" and section 12 row 0 (this repo, branch `docs/corevideo-platform-spec`).

**Target repo:** `iamfatness/MukanaAPI-cloudflare`, code in `worker/`. The local clone `D:\dev\MukanaAPI-local` is one commit behind `origin/main`. Work in a fresh worktree from `origin/main`:
`git -C D:\dev\MukanaAPI-local fetch origin && git -C D:\dev\MukanaAPI-local worktree add -b feat/questions-hardening D:\dev\mukana-hardening origin/main`, then `cd D:\dev\mukana-hardening\worker && npm ci`.
All paths below are relative to `worker/`.

## Global Constraints

- No CoreVideo Pro change. CVP v1.5.0 calls `active-question`, `active-hands`, `panelist` (every 30 s) and `all-hands` (every 60 s), over REST `/<event>/api/<name>` and WebSocket `{"type":"request","endpoint":…}`, plus subscriptions `question-cleared` and `hands-state-all`. All of these keep their exact reply shapes.
- `all-questions` and `dump-all` are removed from REST and WebSocket. Nothing uses them (spec section 3).
- `CLIENT_KEYS` stays unset; the API stays open until phase 3 (owner).
- Allowlist starts as `officehours`. Event names match exactly (Firebase paths are case-sensitive).
- Never log tokens, the session, uids or question text (existing rule, `logs never contain token or question text` test).
- The local Node server (`src/server.ts`, repo root) is out of scope. It is the local fallback, not public.
- Deploy only after the owner says yes (owner step); plain `npx wrangler deploy`, never a gradual deployment.

## Execution

Follows the spec's section 12.1 rules.

| Task | Method | Builds | Reviews | Why |
|---|---|---|---|---|
| 1. Remove `all-questions` / `dump-all` | Native | Opus (session) | whole-branch review | Deletion plus tests in one service; tests prove it |
| 2. Shared reads + budget | Native | Opus (session) | **per-task** fresh reviewer on Fable (`model: "fable"`), given only this task, spec 9.4 and the diff | Concurrency and time-dependent caching: single-flight, stale-on-failure and the budget window are where subtle bugs hide |
| 3. Event allowlist | Native | Opus (session) | whole-branch review | Small router check; fail-closed is tested |
| 4. Ship and verify | **Native only** | session | owner | Production deploy needs the owner's yes; never delegated |
| Whole branch (after Task 3, before the PR) | Fresh subagent | — | Fable (`model: "fable"`) | Independent read of the full diff against the spec and the Review Focus list |

Before starting, confirm Fable is still the most capable model offered; if not, use the one that is.

## Review Focus

1. **CVP's polling during a show:** `panelist` and `all-hands` from several CVP clients at once must cost at most one Firebase read per cache window, not one per client. Test: Task 2 `concurrent panelist requests share one read`.
2. **A WebSocket client asking for a removed endpoint** (an old script) must get an error reply and keep its socket, and its next valid request must still work. Test: Task 1 `ws request for a removed endpoint errors and keeps the socket`.
3. **A Firebase blip during a show:** a failed one-shot read with a cached value must answer 200 with the last good value, not 500. Test: Task 2 `failed refresh serves the last good value`.
4. **A misconfigured or missing allowlist:** unset or empty `EVENT_ALLOWLIST` refuses every event with 404 (fail closed), and whitespace around names is ignored. Test: Task 3 `allowlist parsing and fail-closed`.
5. **A request flood on one event** (one IP under the per-IP limit, or many IPs): Firebase one-shot reads for that event stop at the budget, answers continue from cache, reads resume the next minute. Test: Task 2 `read budget caps one-shot reads per event per minute`.

---

### Task 1: Remove `all-questions` and `dump-all`

**Files:**
- Modify: `src/restHandlers.ts` (remove the two cases, `dumpAll`, `allQuestions`, `formatAllQuestions`, and both names from `REST_ENDPOINTS`; update the header comment)
- Modify: `src/shapes.ts` (remove `'dump-all'` and `'all-questions'` from `AVAILABLE_ENDPOINTS`)
- Modify: `test/eventDO.test.ts` (rewrite the test at the line starting `it('all-questions, dump-all and panelist use one-shot reads…`)
- Modify: `README.md` (endpoint note), `../API.md` (note at the top of the `/api/all-questions` and `/api/dump-all` sections)

**Interfaces:**
- Produces: `REST_ENDPOINTS` = `current-question`, `active-question`, `active-question-raw`, `vmix/active-question`, `active-hands`, `active-hands-simple`, `all-hands`, `panelist`. `AVAILABLE_ENDPOINTS` = the same set minus `active-question-raw` (unchanged otherwise).

- [ ] **Step 1: Write the failing tests** in `test/eventDO.test.ts`, inside `describe('MukanaEvent REST')` and `describe('MukanaEvent WebSocket')`, using the file's existing `setup`, `defaultFake` and WebSocket helpers:

```ts
it('removed full-download endpoints are 404 and make no reads', async () => {
  const fake = defaultFake();
  const t = await setup({ fake });
  await t.warm();
  const before = fake.oneShots.length;
  for (const name of ['all-questions', 'dump-all']) {
    const r = await t.get(name);           // the file's raw GET helper for /<event>/api/<name>
    expect(r.status).toBe(404);
    expect(await r.json()).toEqual({ error: 'Not found' });
  }
  expect(fake.oneShots.length).toBe(before);
  expect(fake.oneShots.some((p) => p.startsWith('comments_'))).toBe(false);
});

it('ws request for a removed endpoint errors and keeps the socket', async () => {
  // open a socket as in 'ws request active-hands responds'
  // send {type:'request', id:'1', endpoint:'all-questions'}
  // expect a response with id '1', endpoint 'all-questions', data null, error 'Unknown endpoint: all-questions'
  // then send {type:'request', id:'2', endpoint:'active-hands'} and expect id '2' with data and no error
  // and the welcome's availableEndpoints contains neither 'all-questions' nor 'dump-all'
});
```

Replace the old combined test with `panelist uses a cached one-shot read with the Node shape`, keeping only its `panelist` assertions (shape, 5 s cache, re-read after 5 001 ms).

If the file has no raw GET helper returning a `Response`, add one next to `getJson` in the test file.

- [ ] **Step 2: Run to verify they fail**

Run: `npx vitest run test/eventDO.test.ts`
Expected: the two new tests FAIL (200 instead of 404; no error on the WS request).

- [ ] **Step 3: Remove the endpoints** as listed under Files. `runEndpoint`'s `default` still throws `Unknown endpoint`.

- [ ] **Step 4: Run the full suite and typecheck**

Run: `npm test && npm run typecheck`
Expected: all PASS, no type errors (no remaining references to `allQuestions`, `dumpAll`, `formatAllQuestions`).

- [ ] **Step 5: Docs.** `README.md`: after "The endpoints are described in [../API.md]", add: "except `all-questions` and `dump-all`, which this Worker does not serve: they downloaded whole Mukana datasets on every call (removed 2026-12-19)." `../API.md`: add the same one-line note under both section headings.

- [ ] **Step 6: Commit**

```bash
git add src/restHandlers.ts src/shapes.ts test/eventDO.test.ts README.md ../API.md
git commit -m "feat(worker): remove all-questions and dump-all (full Mukana downloads)"
```

### Task 2: Shared, single-flight, budgeted one-shot reads

**Files:**
- Create: `src/sharedReads.ts`
- Create: `test/sharedReads.test.ts`
- Modify: `src/eventDO.ts` (`readOnlineList`, the `DataSource` it builds, `onlineCache` field and its reset, `readOnce` budget check)
- Modify: `src/restHandlers.ts` (`DataSource`: replace `readOnce` with `readPanelList`; the `all-hands` case)
- Modify: `test/eventDO.test.ts`

**Interfaces:**
- Produces, in `src/sharedReads.ts`:
  - `export class ReadBudgetError extends Error {}`
  - `export class SharedReads { constructor(now: () => number); get(key: string, ttlMs: number, load: () => Promise<unknown>): Promise<unknown>; clear(): void }`
    - Fresh value (age < `ttlMs`) → returned, `load` not called.
    - Otherwise one `load()` per key at a time; concurrent callers await the same promise.
    - `load` resolves → cached with the time, returned.
    - `load` rejects → if a cached value exists (any age), return it; else reject with the same error. A failure is never cached, so the next call after the in-flight one settles tries again.
  - `export class ReadBudget { constructor(now: () => number, perMinute: number); take(): boolean }` (fixed one-minute window from the first take; `false` once `perMinute` takes are used in the window)
- Produces, in `src/eventDO.ts`: `export const ONE_SHOT_BUDGET_PER_MIN = 30;`, `export const PANEL_LIST_CACHE_MS = 30_000;` (`ONLINE_CACHE_MS` stays 5 000).
- `DataSource` (restHandlers.ts) becomes: `event`, `state`, `panelListLoaded`, `now()`, `readOnlineList(): Promise<unknown>`, `readPanelList(): Promise<unknown>` (the `panel_list/<event>` fallback through `SharedReads` with `PANEL_LIST_CACHE_MS`). `readOnce` is no longer on `DataSource`.

- [ ] **Step 1: Write the failing unit tests** in `test/sharedReads.test.ts`:

```ts
it('fresh value is served without loading', ...)            // get twice within ttl → load called once
it('concurrent callers share one in-flight load', ...)      // 20 gets before resolve → load called once, all get the value
it('stale value reloads after ttl', ...)                    // advance ttl+1 → load called again
it('failed load with a cached value returns the cached value', ...)
it('failed load with no cached value rejects, and is not cached', ...)  // next get calls load again
it('clear forgets values', ...)
it('budget allows perMinute takes per window and resets after 60 s', ...) // 30 true, 31st false, advance 60_000 → true
```

- [ ] **Step 2: Write the failing Durable Object tests** in `test/eventDO.test.ts`:

```ts
it('concurrent panelist requests share one read', async () => {
  // warm, then Promise.all of 20 getJson('panelist') → all 200, identical data,
  // fake.oneShots.filter(p => p === ONLINE).length === 1
});
it('failed refresh serves the last good value', async () => {
  // getJson('panelist') once (200), make the fake fail ONLINE reads (HTTP 500),
  // advance 5_001 ms, getJson('panelist') → 200 with the same panelists
});
it('all-hands fallback is cached when panel_list is denied', async () => {
  // as in 'panel_list denied stays non-fatal': panel_list stream denied,
  // 5 getJson('all-hands') within 30 s → one one-shot read of panel_list/<EV>; after 30_001 ms → two
});
it('read budget caps one-shot reads per event per minute', async () => {
  // advance the clock 5_001 ms between 40 panelist requests (each would refresh):
  // one-shot reads of ONLINE === 30, every reply is 200 (stale after the budget),
  // a single log line containing 'one-shot read budget' in that minute,
  // after advancing to the next minute a request reads again (31)
});
```

If `fakeFirebase.ts` has no way to make a path's one-shot read fail, add `failOneShot(path: string, status: number)` there.

- [ ] **Step 3: Run to verify they fail**

Run: `npx vitest run test/sharedReads.test.ts test/eventDO.test.ts`
Expected: FAIL (module missing; 20 reads instead of 1; 500 on failure; reads beyond 30).

- [ ] **Step 4: Implement `SharedReads` and `ReadBudget`** in `src/sharedReads.ts` (clock injected; no timers).

- [ ] **Step 5: Wire them into `MukanaEvent`.** One `SharedReads` and one `ReadBudget(ONE_SHOT_BUDGET_PER_MIN)` per instance, both using `this.now()`; cleared/recreated where `onlineCache = null` is reset today (shutdown and restart). `readOnce` calls `budget.take()` first; on `false` it throws `ReadBudgetError` without fetching, and logs `mukana: one-shot read budget spent for this minute` once per window (no path contents, no tokens). `readOnlineList` = `shared.get('online', ONLINE_CACHE_MS, …)`; `readPanelList` = `shared.get('panel_list', PANEL_LIST_CACHE_MS, …)`; the `all-hands` case uses `src.readPanelList()` when `!src.panelListLoaded`. Remove the `onlineCache` field.

- [ ] **Step 6: Run the full suite and typecheck**

Run: `npm test && npm run typecheck`
Expected: all PASS.

- [ ] **Step 7: Commit**

```bash
git add src/sharedReads.ts test/sharedReads.test.ts src/eventDO.ts src/restHandlers.ts test/eventDO.test.ts test/fakeFirebase.ts
git commit -m "feat(worker): single-flight cached one-shot reads with a per-event budget"
```

### Task 3: Event allowlist

**Files:**
- Modify: `src/index.ts` (parse and enforce `EVENT_ALLOWLIST` right after the `EVENT_SEGMENT` check, before the rate limiter, the key check and the Durable Object)
- Modify: `src/eventDO.ts` (`Env`: add `EVENT_ALLOWLIST?: string`)
- Modify: `wrangler.jsonc` (`vars.EVENT_ALLOWLIST = "officehours"`)
- Modify: `test/router.test.ts`, `test/env.d.ts` if the test env type needs the field
- Modify: `README.md` (base-URL paragraph and a row in the Secrets/vars section)

**Interfaces:**
- Produces: `export function parseAllowlist(raw: string | undefined): Set<string>` in `src/index.ts` (comma-separated, trimmed, empty items dropped; unset or empty → empty set).
- Behaviour: an event not in the set → `404 {"error":"Not found"}`, same body as a bad name, so the reply does not reveal which events exist. Empty set → every event 404. `GET /` and `OPTIONS` unchanged.

- [ ] **Step 1: Write the failing tests** in `test/router.test.ts`. Change `mk` to take an optional allowlist as a second argument, defaulting to `'ev,officehours'`, so the existing tests (which use `/ev/…`) keep passing unchanged:

```ts
it('allowlisted event reaches its Durable Object', ...)        // /officehours/api/active-question → 200, calls[0].name 'officehours'
it('event not on the allowlist is 404 without touching a Durable Object', ...) // /ohtest/api/active-question and /OfficeHours/ → 404, calls.length 0
it('allowlist parsing and fail-closed', () => {
  expect([...parseAllowlist(' officehours , ohtest ,, ')]).toEqual(['officehours', 'ohtest']);
  expect(parseAllowlist(undefined).size).toBe(0);
  expect(parseAllowlist('').size).toBe(0);
  // with EVENT_ALLOWLIST unset: /officehours/api/active-question → 404, calls.length 0
});
it('an unlisted event is refused before the rate limiter and the key check', ...) // RATE_LIMITER spy not called; with CLIENT_KEYS set, an unlisted event gets 404 not 401
```

- [ ] **Step 2: Run to verify they fail**

Run: `npx vitest run test/router.test.ts`
Expected: FAIL (unlisted event returns 200).

- [ ] **Step 3: Implement** `parseAllowlist` and the check in `src/index.ts`; add the var to `Env` and `wrangler.jsonc`. Update the root help object only if it lists events (it does not today).

- [ ] **Step 4: Run the full suite, typecheck and a config dry run**

Run: `npm test && npm run typecheck && npx wrangler deploy --dry-run`
Expected: all PASS; dry run lists `EVENT_ALLOWLIST: "officehours"` among the vars.

- [ ] **Step 5: Docs.** `README.md` base-URL paragraph: "`<event>` must be on the `EVENT_ALLOWLIST` var in `wrangler.jsonc` (comma-separated; today `officehours`). Other names get 404. An unset or empty list refuses every event." Add an `EVENT_ALLOWLIST` row (var, not secret) next to the Secrets table.

- [ ] **Step 6: Commit**

```bash
git add src/index.ts src/eventDO.ts wrangler.jsonc test/router.test.ts test/env.d.ts README.md
git commit -m "feat(worker): event allowlist (officehours), unlisted events 404"
```

### Task 4: Ship and verify (owner yes required)

**Files:** none changed unless verification fails.

- [ ] **Step 1: Push and open a PR** on `iamfatness/MukanaAPI-cloudflare` from `feat/questions-hardening` to `main`, body summarising Tasks 1–3 and the verification plan below. Ending line: `🤖 Generated with [Claude Code](https://claude.com/claude-code)`.

- [ ] **Step 2: Ask the owner for the deploy yes.** Do not deploy without it.

- [ ] **Step 3: Merge, then deploy** from `worker/` on the merged `main`: `npx wrangler deploy`.

- [ ] **Step 4: Verify in production**

```bash
curl -s -o /dev/null -w "%{http_code}\n" https://questions.iamfatness.us/officehours/api/active-question   # 200
curl -s -o /dev/null -w "%{http_code}\n" https://questions.iamfatness.us/officehours/api/panelist          # 200
curl -s -o /dev/null -w "%{http_code}\n" https://questions.iamfatness.us/officehours/api/all-hands         # 200
curl -s -o /dev/null -w "%{http_code}\n" https://questions.iamfatness.us/officehours/api/all-questions     # 404
curl -s -o /dev/null -w "%{http_code}\n" https://questions.iamfatness.us/officehours/api/dump-all          # 404
curl -s -o /dev/null -w "%{http_code}\n" https://questions.iamfatness.us/ohtest/api/active-question        # 404
curl -s https://questions.iamfatness.us/officehours/api/health                                            # state "live" within ~10 s of a data request
```

Then, with CVP running on the owner's show PC pointed at `https://questions.iamfatness.us/officehours/`, confirm in Studio that the Mukana source is live and hands/clean names update, and run `npx wrangler tail mukana-questions` for 2 minutes: no `one-shot read budget` lines, and one-shot reads no more often than once per 5 s (panelist) and 30 s (all-hands fallback).

- [ ] **Step 5: Hand the owner the two remaining owner steps** in one message: shut down the old Hetzner MukanaAPI host (`162.55.189.252`), and a draft note for Chris: "That server was ours, an old copy of MukanaAPI. It's being shut down. Our live service now holds one Firebase stream per event and never downloads the whole question set."
