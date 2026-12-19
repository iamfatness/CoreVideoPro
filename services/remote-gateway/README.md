# CVP Remote gateway

Hosted relay between a CoreVideo Pro (CVP) show and its remote crew (TD, A1, A2, GFX, Producer).
A Cloudflare Worker with one Durable Object (`ShowRoom`) per show, using the Hibernatable
WebSockets API. It also serves the remote web app from `public/` as static assets.

The contract is `docs/remote-protocol.md` section 5 in `cvp-remote-design`. CVP dials **out** to the
gateway, so the venue needs no open ports.

```
 browser (td/a1/a2/gfx/producer) ──wss──┐
                                        ├── Worker ── ShowRoom DO (one per showId) ──wss── CVP (dials out)
 browser ...                      ──wss──┘
```

## Endpoints

| Method + path | Auth | Purpose |
|---|---|---|
| `POST /show/<showId>/provision` | `Authorization: Bearer <ADMIN_TOKEN>` | Creates the show and returns `{showId, showSecret}` once. Repeating it returns 409. Body `{"rotate":true}` issues a new secret and disconnects CVP with close code 4001. |
| `WS /show/<showId>/cvp?key=<showSecret>` | show secret (query, or `Authorization: Bearer`) | The CVP connection. Only one per show: a new one replaces the old one, which is closed with 4000. |
| `WS /show/<showId>/client?invite=<token>` | invite token | Browser connection. The invite sets the role and display name. |
| `POST /show/<showId>/invites` | `Bearer <showSecret>` | Body `{role: "td"\|"a1"\|"a2"\|"gfx"\|"producer", name, ttlHours?}`. Returns `{id, token, role, name, expiresAt, clientPath}`. Default TTL is 7 days, maximum 90. |
| `GET /show/<showId>/invites` | `Bearer <showSecret>` | Lists invites (never tokens), with a live connection count for each. |
| `DELETE /show/<showId>/invites/<id>` | `Bearer <showSecret>` | Revokes the invite. Its open sockets close with 4003. |
| `GET /show/<showId>/health` | none / `Bearer <showSecret>` | Public: `{provisioned, cvp: "up"\|"down"}`. With the secret it adds `clients` per role and `stateSeq`. |
| anything else | none | Static files from `public/` |

`showId` must match `[A-Za-z0-9_-]{3,64}`.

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
- `client.id` is the invite id, so it stays the same when a browser reconnects. That lets a lease holder reload the page and keep the lease.
- `{type:"presence", clients:[{id,name,role}]}` is sent when CVP connects and whenever a browser joins or leaves. CVP may ignore it.

**CVP to gateway:** `{type:"result",...}`, `{type:"state", seq, state}` (`seq` must be a number), and `{type:"meters",...}`. Other types are ignored. CVP can keep the link alive with `{"type":"ping"}` as well.

Role allow-lists are in `src/roles.ts`:
- td: `transport.*`, `scene.*`, `input.preview`, `input.program`, `graphics.*`, `qa.*`, `control.lease.*`
- gfx: `graphics.*`, `qa.*`
- a1: `audio.*`
- a2: `audio.*` except `audio.mastering.*` and `audio.masterLimiter.*`
- producer: nothing

The **lease** is enforced by CVP (`lease-held`), not by the gateway, because CVP holds the lease state.

## Security

- The show secret (256-bit) and invite tokens (192-bit) are random. Only their SHA-256 hashes are stored in the Durable Object's SQLite. Comparisons use `crypto.subtle.timingSafeEqual`.
- `ADMIN_TOKEN` is a Worker secret, never in config. It is needed only to provision or rotate a show.
- Logs are structured JSON and contain no secrets, tokens or hashes. `observability.redact_query_string` is on, so `?key=` and `?invite=` never reach request logs. CVP can send the key as `Authorization: Bearer` instead of in the query.
- Frame limits:
  - A browser frame over 256 KB closes that socket with 1009.
  - A CVP frame over 1 MB is dropped and logged, and the link stays up.
  - Binary frames from browsers close the socket with 1003.
- Expired invites are refused at connect. A socket whose invite expires is closed on its next invoke.

## Run locally

```sh
npm ci
cp .dev.vars.example .dev.vars        # then set ADMIN_TOKEN to any long random string
npm run dev                           # wrangler dev, http://127.0.0.1:8787
npm test                              # vitest in the Workers runtime (@cloudflare/vitest-plugin)
npm run typecheck
```

Mint a show and invites (bash; locally `HOST=http://127.0.0.1:8787`):

```sh
HOST=https://remote.example
SHOW=friday-show
# 1. Provision once. Store showSecret in CVP's settings; it is shown only this once.
curl -s -X POST "$HOST/show/$SHOW/provision" -H "Authorization: Bearer $ADMIN_TOKEN"
# 2. Invite the crew
curl -s -X POST "$HOST/show/$SHOW/invites" -H "Authorization: Bearer $SHOW_SECRET" \
     -H 'content-type: application/json' -d '{"role":"a1","name":"Sam (A1)"}'
# 3. List / revoke
curl -s "$HOST/show/$SHOW/invites" -H "Authorization: Bearer $SHOW_SECRET"
curl -s -X DELETE "$HOST/show/$SHOW/invites/<id>" -H "Authorization: Bearer $SHOW_SECRET"
```

### How CVP connects

CVP opens `wss://<host>/show/<showId>/cvp` and sends `Authorization: Bearer <showSecret>`. The
`?key=<showSecret>` query form also works. After that:
- It sends a full `state` frame straight away, then every state push.
- It sends `meters` at 25 Hz.
- It answers every `invoke` with a `result` that echoes the `requestId`.
- It sends `{"type":"ping"}` about every 20 s.
- It reconnects with backoff. A reconnect replaces any half-dead old socket.

## Deploy (for the owner; not done yet)

1. `npx wrangler login`
2. `npx wrangler secret put ADMIN_TOKEN` (enter a long random value at the prompt)
3. `npx wrangler deploy --dry-run`, then `npx wrangler deploy`
4. Custom domain (suggested: `remote.iamfatness.us`). Add it to `wrangler.jsonc`:
   `"routes": [{ "pattern": "remote.iamfatness.us", "custom_domain": true }]`, then deploy again.
   No DNS has been configured.
5. Smoke test: `curl https://remote.iamfatness.us/show/test-show/health`

## Layout

- `src/index.ts`: the Worker router. It validates `showId` and the route, then forwards to the DO.
- `src/show-room.ts`: the `ShowRoom` Durable Object (auth, invites, relay, limits).
- `src/roles.ts`: the role allow-lists.
- `src/crypto.ts`: tokens, hashing, constant-time compare.
- `test/`: Workers-runtime tests (auth, roles, routing, fan-out, link, limits, eviction).
- `public/`: the remote web app, copied from `cvp-remote-design/remote`. Lane 6 owns `*.js`/`*.html`.
