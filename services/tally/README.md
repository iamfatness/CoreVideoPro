# corevideo-tally: panelist tally page (#1426)

`https://tally.iamfatness.us/<show>/` is a full-screen page a panelist keeps open on a phone, tablet or
second screen. The whole screen is red when they are on Program, yellow when they are on Preview and
green when they are on neither. It is fed by CoreVideo Pro's real rendered Program and Preview sources.

Spec: `docs/superpowers/specs/2026-12-12-tally-page-design.md` (§5.1 page, §5.6 wire contract, §5.7 Worker).

## Files

| File | What |
|---|---|
| `worker.mjs` | Router (default export), `TallyShow` (one Durable Object per show) and `TallyInternal` (named entrypoint, service binding only) |
| `lib/tallyState.mjs` | Pure publish validation, session rule, per-PIN state |
| `lib/internal.mjs` | Internal stream (binding only): show-wide message, its schema, routing |
| `test-fixtures/tally-watch-all.json` | One internal message per status (shared with CoreVideo Connect) |
| `public/index.html` | The page: one file, inline CSS and JS, no external scripts |
| `public/pageLogic.mjs` | Pure page state machine (watchdog, words, backoff); `lib/pageLogic.mjs` re-exports it for tests |
| `public/manifest.webmanifest` | `display: fullscreen` for "Add to Home Screen" |
| `wrangler.jsonc` | Worker `corevideo-tally`, custom domain `tally.iamfatness.us`, `SHOWS`, `ASSETS`, `RATE_LIMITER` |

Tests run in the root vitest: `npx vitest run services/tally`.

## Links for panelists

- Shared link (the owner's choice): `https://tally.iamfatness.us/officehours/`. The panelist types their
  number once on the number pad, and the page remembers it (`localStorage`) and moves to `/<show>/<PIN>`.
  "Change number" in the corner forgets it.
- Personal link: `https://tally.iamfatness.us/officehours/1685` works directly.

`<show>` is `[A-Za-z0-9_-]{1,64}`. A PIN is 1-8 digits.

## API

| Route | What |
|---|---|
| `GET /` | Short help page |
| `GET /<show>`, `GET /<show>/<pin>` | The page |
| `POST /<show>/api/publish` | App publish (below). `Authorization: Bearer <key>`, body at most 16 KB |
| `GET /<show>/api/watch?pin=` | WebSocket, at most 200 per show (the 201st upgrade gets `429 {"error":"too many viewers for this show"}`, and the page falls back to polling `/api/state`). Each message is `{"state":…,"ageMs":…}` for that PIN only. Send `ping` for `pong` (answered by the runtime) and `state` to ask again |
| `GET /<show>/api/state?pin=` | `{"state":…,"ageMs":…}` for that PIN only (polling fallback) |

Anything else is 404, including the internal paths below. `/api/state` and `/api/watch` are rate limited to 600 per
60 s per client IP (429).

### Internal stream (CoreVideo Connect, #1544)

Served only by the named entrypoint `TallyInternal`, which a Worker in the same Cloudflare account reaches through
`"services": [{ "binding": "TALLY", "service": "corevideo-tally", "entrypoint": "TallyInternal" }]`. It has no route,
so it is not reachable from the internet; the public handler 404s these paths. The host in the request URL is ignored.

| Route | What |
|---|---|
| `GET /<show>/watch-all` | WebSocket, at most 16 per show (separate from the 200 page sockets; the 17th gets `429 {"error":"too many internal sockets for this show"}`). A message on connect, on every publish (change or heartbeat) and on the stale alarm. Send `state` to ask again |
| `GET /<show>/snapshot` | The same message as JSON |

```json
{"v":1,"status":"live","program":[1685],"preview":[2201],"known":[1685,2201,3310],"ageMs":0}
```

`status` is `live`, `no-core`, `no-meeting`, `off`, `stale` (a non-`off` show silent for more than 5 s) or `no-show`
(nothing published). PIN lists are ascending and only sent while `live`; every other status has empty lists.
`test-fixtures/tally-watch-all.json` holds one message per status. Not a WebSocket: 426; not GET: 405.

Show names are case-sensitive and never normalized: the CVP operator's tally show name must equal the platform show slug
exactly. A 429 is only expected with more than 16 Connect nodes on one show, or zombie sockets from a dead caller. Unlike
the public router, the internal entrypoint does not strip a trailing slash (`/<show>/snapshot/` is 404).

Publish body:

```json
{"v":1,"session":"<guid per app run>","seq":123,"status":"live",
 "program":[1685],"preview":[2201],"known":[1685,2201,3310]}
```

`status` is `live`, `no-core`, `no-meeting` or `off`. Replies:

| Reply | Meaning |
|---|---|
| `200 {"viewers":n}` | Accepted (or an older `seq` in the same session, ignored) |
| `400` / `413` | Bad body / over 16 KB: an app bug, not retried |
| `401` | Wrong key |
| `409 {"error":"superseded"}` | A newer app session took this show |
| `500 {"error":"not configured"}` | `PUBLISH_KEYS` is not set: the service never runs open |

Only integer PINs and their states reach the Worker. No names, Zoom ids or source ids, ever.

## States

| State | Screen | Word |
|---|---|---|
| `program` | red `#D7191C` | ON AIR |
| `preview` | yellow `#FFC20A`, black text | GET READY |
| `clear` | green `#1A9850` | OFF AIR |
| `not-found` | grey stripes | NOT FOUND |
| `stale` | grey stripes | NO SIGNAL (studio silent for more than 5 s) |
| `off` | grey stripes | TALLY OFF (never goes stale) |
| `no-show` | grey stripes | WAITING (nothing ever published) |
| `no-meeting`, `no-core` | grey stripes | WAITING |
| `offline` (page only) | grey stripes | NO SIGNAL (no message for 6 s) |

Timing: the Durable Object sets an alarm 5 s after each accepted publish and pushes `stale` if nothing newer
arrived. The page's own watchdog shows `offline` after 6 s without any message, and never keeps a colour for
more than 6 s without a state message. It reconnects with backoff 0.5, 1, 2, 4 and 5 s. After two failed sockets
it polls `/api/state` every 1 s and retries the socket every 30 s. When it comes back from the background it
shows no colour until a fresh state arrives.

Storage: the Durable Object writes its state (including the last 16 superseded sessions) only when it changes.
A 2 s heartbeat with the same content updates memory and re-sends to sockets, without a storage write.

## Secrets

`PUBLISH_KEYS`: comma-separated publish keys (one shared key, stored in the app with DPAPI). Never in
`wrangler.jsonc` or the repo.

## Local development

```sh
cd services/tally
printf 'PUBLISH_KEYS=local-dev-key\n' > .dev.vars     # git-ignored
npx wrangler dev --local
curl -X POST localhost:8787/officehours/api/publish -H "authorization: Bearer local-dev-key" \
  -H "content-type: application/json" \
  -d '{"v":1,"session":"dev","seq":1,"status":"live","program":[1685],"preview":[],"known":[1685]}'
# open http://localhost:8787/officehours/1685
```

The app can publish to a local Worker with `COREVIDEO_TALLY_BASE_URL=http://127.0.0.1:8787/`.

Dry-run build (no upload): `npx wrangler deploy --dry-run --outdir ../../artifacts/tally-dry`.

The internal stream needs a caller Worker with the `TALLY` binding: run both with
`npx wrangler dev -c <caller>/wrangler.jsonc -c services/tally/wrangler.jsonc --local` (the first config is served).

## Deploy (owner-gated)

Deploying faces the outside world and needs the owner's explicit yes when it runs (plan Task 9). Never touch
`corevideo.iamfatness.us`, which is the OAuth broker.

1. `npx wrangler login` (the account that holds the `iamfatness.us` zone).
2. `npx wrangler secret put PUBLISH_KEYS` and paste the key.
3. `npx wrangler deploy`. This creates the custom domain `tally.iamfatness.us` and the `TallyShow` class (migration `v1`).
4. Check: `curl https://tally.iamfatness.us/` returns the help page, and `curl https://tally.iamfatness.us/x/api/state?pin=1`
   returns `{"state":"no-show","ageMs":0}`. `workers_dev` and `preview_urls` are off, so there is no `workers.dev` copy.

Health: Workers observability is on (`wrangler tail corevideo-tally` or the dashboard). A publish that gets 500
means the secret is missing.

## Cost

One show with a 2 s heartbeat for 3 hours is about 5,400 publishes, 5,400 alarm sets and about 20 sockets × 5,400
small sends. The Durable Object stays awake during the show and sleeps between shows, with a few hundred bytes of
storage. This is well inside the included Workers Paid usage; the deploy task confirms the plan.
