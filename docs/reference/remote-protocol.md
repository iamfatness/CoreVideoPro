# CVP Remote — protocol contract (v0, 2026-12-19)

Shared contract for the parallel build lanes. If a lane must change something here, it says so in its PR and the integrator reconciles it. Lanes must not silently diverge.

Rulings: hosted Cloudflare gateway in v1. Framing defaults to this scene only. On Program, framing waits for "Apply on air" (glide). On Preview it is live.

## 1. CVP control actions (shell `/invoke`, also relayed by the gateway)

Existing envelope: `POST /invoke {action, args[]}`. **New:**
- The envelope gains optional `requestId` (string) and `client` (`{id, name, role}`).
- For every action listed below, `args[0]` is a single JSON object.
- Reply: `{requestId, ok, error?, data?, seq}`. `seq` is the `/ws` state sequence number at which the effect is visible. The client shows "pending" until it has a reply and a state frame with that `seq` or later.

| Action | args[0] | Notes |
|---|---|---|
| `transport.cut` | `{}` | Cut Preview to Program regardless of the selected transition |
| `transport.auto` | `{}` | Run the selected transition |
| `transport.transition.set` | `{type: "cut"\|"fade"\|"dip"\|"wipe", durationMs?: 0..5000}` | Extends the existing action. The core already accepts a duration. |
| `input.preview` | `{slot: 1..16}` | Full-frame input to Preview (remotes the UI's `PreviewMultiviewTile`) |
| `input.program` | `{slot: 1..16}` | Full-frame input straight to Program |
| `control.lease.acquire` | `{}` | Succeeds if the lease is free or already held by the caller |
| `control.lease.release` | `{}` | |
| `control.lease.takeover` | `{}` | Always succeeds and is shown to both sides. The local operator at the CVP machine always outranks remote holders. |
| `audio.strip.set` | `{sourceId, faderDb?, mute?, solo?, pan?: -1..1, trimDb?}` | Partial update. The engine ramps gain over about 20 ms. |
| `audio.monitor.source.set` | `{source: "pgm"\|"pfl:<sourceId>"\|"aux-1"\|"aux-2"}` | What the A1 monitor bus carries. A remote caller drives the remote monitor bus `rmon` (#1475); the local operator drives the local monitor. `pfl:` is pre-fader, pre-processing, monitor only. |
| `qa.list` | `{}` | Returns `{items, currentId, nextId}` |
| `qa.approve` | `{id}` | |
| `qa.in` | `{id?}` | `id` omitted means the next approved question |
| `qa.next` | `{}` | Out with the current question, in with the next approved one |
| `qa.out` | `{}` | |
| `scene.route.framing.set` | `{sceneId, routeIndex, scale: 1..4, offsetX: -1..1, offsetY: -1..1, glideMs?: 0..3000, scope?: "scene"\|"source"}` | Writes `SourceRoute.SourceScale` / `SourceOffsetX` / `SourceOffsetY`. `scope` defaults to `"scene"`. `glideMs` is passed to the core as the route's `framingGlideMs`. |

Lease enforcement: when a lease is held, any **switcher** action (`transport.*`, `scene.*`, `input.preview/program`, `graphics.*`, `qa.*`, `scene.route.framing.set`) from a different `client.id` fails with `error: "lease-held"`. Audio actions are not covered by the switcher lease.

## 2. ControlState additions (`/state`, `/ws`)

- `/ws` frames become `{type: "state", seq, state}`. A full snapshot is sent on connect. Pushes stay debounced, but scene-list and playlist structure changes must also trigger a push.
- `state.lease`: `{holderId, holderName, role, since, local: bool}` or `null`.
- `state.inputs[]` gains `online: bool` and `tally: "pgm"|"pvw"|"none"`.
- `state.audioStrips[]`: `{sourceId, name, faderDb, mute, solo, pan, trimDb, locked}`. `locked` is true for screen-share audio, which is always in the mix.
- `state.audioMonitor`: `{source, volumeDb}` (the local monitor).
- `state.remoteMonitor`: `{busId: "rmon", source, pflSourceId, pflLive}` (#1475: what remote A1 clients hear; `pflLive` null while no core meter frame flows).
- `state.qa`: `{items: [{id, text, who, approved}], currentId, nextId}`.
- `state.transition`: `{type, durationMs}`.

## 3. Meters channel

`GET /ws/meters` is a separate socket. It pushes `{type: "meters", seq, t, strips: [{sourceId, peakDbfs, rmsDbfs, lufsM, lufsS, truePeakDbfs, inputPeakDbfs, inputRmsDbfs}], buses: [{busId, peakDbfs, rmsDbfs, lufsM, lufsS, lufsI, truePeakDbfs}]}` at 25 Hz. Strip values are post-fader; `input*` are the pre-fader input (#1475). The core measures them (`docs/reference/audio-pfl-and-meters.md`).

Every field carries the value its name says (issue #1469: `rmsDbfs` currently carries LUFS and must be fixed). Missing values are `null`, never invented.

## 4. Core RPC additions (shell ↔ core stdio JSON)

- `load-scene-graph`: each route may carry optional `framingGlideMs` (0..3000). When a route's scale or offset changes between two scene graphs and `framingGlideMs > 0`, the compositor eases from the old values to the new ones over that time, using ease-in-out cubic(.65,0,.35,1). Otherwise it applies them immediately.
- `set-multiview-output`: `{enabled, url: "srt://...", bitrateKbps, fps}` (video spike). It encodes the multiview render target and sends it out. It must never block or back-pressure the render thread; it drops frames instead.
- `set-participant-transform`: either implemented as framing or removed along with its counter. No stubs.

## 5. Gateway (Cloudflare Worker + one Durable Object per show)

- **CVP connects:** `wss://<host>/show/<showId>/cvp?key=<showSecret>`. CVP dials out, so the venue needs no open ports.
- **Browser connects:** `wss://<host>/show/<showId>/client?invite=<inviteToken>`. The invite resolves to `{role: "td"|"a1"|"a2"|"gfx"|"producer", name}`.
- **Browser → DO:** `{type: "invoke", requestId, action, args}`. The DO adds `client {id, name, role}`, checks the role allow-list, and forwards to CVP.
- **CVP → DO:** `{type: "result", requestId, ...}`, `{type: "state", seq, state}`, `{type: "meters", ...}`. The DO routes results to the requester, fans state out to all browsers, and fans meters out to a1, a2 and producer only. On browser connect it sends the latest state.
- **Role allow-lists:**
  - td: `transport.*`, `scene.*`, `input.preview/program`, `graphics.*`, `qa.*`, `control.lease.*`.
  - gfx: `graphics.*`, `qa.*`.
  - a1: `audio.*`.
  - a2: `audio.*` except `audio.mastering.*` and `audio.masterLimiter.*`.
  - producer: nothing.
- **If CVP disconnects:** the DO broadcasts `{type: "link", cvp: "down"}`, and browsers show the "show is holding" banner. Nothing is replayed or queued: commands sent while CVP is down fail with `cvp-offline`.
- **Admin:** `POST /show/<showId>/invites` (with the show secret) mints invite tokens.
- **Video:** not in v0. Phase C adds WHIP into Cloudflare Realtime and WHEP out to browsers. The DO only hands out session info.

## 6. v0.1 amendments (2026-12-19, from the gateway build; these override sections 1 and 5)

- **`requestId` is opaque.** The gateway rewrites it to `<connId>.<browserRequestId>` on the way to CVP and restores it on the way back. CVP must echo it unchanged and never parse it.
- **`client.id` is the invite id**, which stays the same across page reloads. The lease therefore survives a TD reloading the page.
- **Extra frames.**
  - Browsers receive `{type:"hello", client, cvp:"up"|"down"}` on connect.
  - The gateway sends `{type:"link", cvp:"up"}` when CVP connects or reconnects, as well as `"down"`.
  - CVP receives `{type:"presence", clients:[...]}` whenever someone joins or leaves.
  - Both sides answer `{type:"ping"}` with `{type:"pong"}`.
  - Receivers must ignore unknown frame types.
- **Gateway errors.** In `result.error`: `cvp-offline`, `forbidden` (role), `rate-limited`, `bad-request`. As `{type:"error", error:"bad-json"|"unknown-type"}`.
- **CVP auth** also accepts `Authorization: Bearer <showSecret>`. Prefer it over `?key=`, which puts the secret in URLs.
- **Show secret** is created by `POST /show/<id>/provision` with the Worker's `ADMIN_TOKEN` secret. The secret is returned once. Rotating it closes the CVP socket with code 4001.
- **Lease is CVP-authoritative.** The gateway enforces roles only.
- **Static pages** are served without the `.html` extension: `/td.html` redirects 307 to `/td`. Links between pages should use the extensionless paths.
- **Limits.** Browser invokes: burst of 30, refilling at 30/s. Browser frames over 256 KB close the socket with code 1009. CVP frames over 1 MB are dropped and logged. Invites default to 7 days and last at most 90.

## 7. Hosted gateway amendments (2026-12-19, `services/remote-gateway`; these extend sections 5 and 6)

- **Host.** `remote.corevideo.io` (Cloudflare custom domain; not live until the owner deploys it). Code and runbook: `services/remote-gateway/README.md`.
- **Browser auth, second way.** Besides `?invite=<token>`, a browser signed in with Google connects to `wss://<host>/show/<showId>/client` with no query: the session cookie authenticates it and the Origin must be the site. Pages opened from the landing page use `?show=<id>&session=1`.
- **`client.id`** is the **account id** for signed-in users and the invite id for guests (amends section 6). Both are stable across reloads. One account has one role across all shows.
- **Close codes to browsers.** `4401` signed out / session expired and `4403` access revoked, account suspended or removed, or kicked by an admin: both fatal, the page must not reconnect. `4005` access changed (role or show list): the page reconnects and the new `hello` carries the new role. `4003` invite revoked or expired, as before.
- **Admin.** Shows, show secrets, people and invites are managed on `/admin` (Google sign-in, admin flag). `POST /show/<id>/provision` with `ADMIN_TOKEN` and the show-secret invite API still work.
- **Audit.** The gateway logs switcher and lease invokes it forwards (action, client, role, show, time; never args). CVP needs no change for this.

## 8. Remote video frames (2026-12-19, CVP side: `native-shell/CoreVideoPro.Control/Gateway/GatewayRemoteVideo.cs`)

The gateway turns CVP's WebRTC multiview on and off over the CVP socket. CVP passes it to the core as
`set-remote-video-output` (`docs/reference/remote-video-whip.md`).

- **Gateway → CVP.**
  - `{type:"video", enabled:true, whipUrl, bearerToken, fps, videoKbps, tracks}` when the first viewer
    needs video. The gateway re-sends it after a CVP reconnect while viewers remain. The token is minted
    fresh for each enable.
  - `{type:"video", enabled:false}` after the last viewer leaves.
- **CVP checks before acting.** A request that fails a check is never sent to the core:
  - `whipUrl` must be `https`, on the same host and port as the gateway CVP dialled, and under its path
    prefix. CVP never sends its picture to any other host. The one exception is a local gateway: when
    the configured gateway is `ws://` on loopback (`localhost`, `127.0.0.1` or `::1`, for example
    `wrangler dev`), `http://` is allowed, to that same loopback host and port only.
  - `whipUrl` must also follow the core's own rules (`WhipPolicy.h`): at most 2048 characters, printable
    ASCII, and no space, quote, backslash, `<`, `>` or backtick.
  - `fps` must be 30 or 60 (default 60).
  - `videoKbps` must be 300-20000 (default 6000).
  - `tracks` must be a non-empty subset of `multiview`, `pgm-audio`, `monitor-audio`, with no
    duplicates (default all three).
  - `bearerToken` is optional. If present it must follow the core's rule: 1-4096 characters of
    printable ASCII (0x21-0x7E), so no spaces. A test reads `WhipPolicy.h` and fails if the core's
    limits and the shell's drift apart.
  
  A refused enable also turns off any video already running, and is reported as
  `video-status {state:"failed", reason:"refused-…"}`. The reason ids are `refused-host-mismatch`,
  `refused-not-https`, `refused-whip-url`, `refused-fps`, `refused-bitrate`, `refused-tracks`,
  `refused-token`, `refused-enabled` and `refused-frame`.
- **CVP → gateway.** `{type:"video-status", state, reason, message}`:
  - `state` is the core's: `off`, `starting`, `connecting`, `live`, `reconnecting` or `failed`.
  - `reason` is the core's reason id (`no-free-encoder-session`, `whip-http-401`, `ice-failed`, …), a
    `refused-…` id from above, `core-unavailable` (no media engine running), or null.
  - `message` is the plain sentence Settings > Remote shows, e.g. "Video: failed — No free video
    encoder — close an ISO or stream output".
  - CVP sends it on every (re)connect, on every change of state or reason, and as the reply to every
    `video` frame. A disable while already off is still answered with `off`.
  - It is newest-wins: on a slow uplink an older status is replaced, never queued. Each status is
    numbered when it is computed, and a lower number never replaces a higher one, so statuses never
    go out of order.
- **Never left publishing.** When the gateway link ends (dropped link, Disconnect, "Allow remote crew"
  off, a new show or secret, app exit), CVP sends the core `enabled:false`. The gateway re-enables
  after a reconnect.
- **Enable while already publishing is normal, not an error.** The gateway sends it after every CVP
  reconnect, and to heal a WHIP `401 token-expired` with a fresh token.
  - An identical request, while the core is `starting`, `connecting`, `live` or `reconnecting`, is a
    no-op. CVP just answers with its current `video-status`. It recognises the request by a SHA-256 of
    the request, never by a stored token.
  - Any difference (URL, token, fps, bitrate, tracks), or the same request after a parked failure,
    restarts the publisher. The core DELETEs the old WHIP resource with the token that created it,
    which is still valid for that DELETE after rotation, then POSTs the new offer.
- **WHIP URL and Location.** The gateway's `whipUrl` is `https://<host>/show/<id>/whip` with no query
  (`/whip` refuses one with 400). The core uses the absolute `Location` from the 201 as-is
  (`https://<host>/show/<id>/whip/<resource>`, `resolveWhipLocation`). The shell checks only the
  `whipUrl` against the gateway host.
- **A refused enable is followed by an explicit off.** The core keeps its previous session when it
  refuses a new request, so after a refusal CVP sends `enabled:false` and reports `failed`. Nothing
  keeps publishing while CVP says it failed.
- **Only the newest request counts.** Each request has a generation. A result is applied only if its
  generation is still the newest, so a slow failure from an older request never overwrites a newer
  success.
- **Gateway WHIP answers the core treats as success.**
  - A DELETE answered 404 means the gateway already retired that publish. It is success, with no
    error status and no retry.
  - A POST answered 409 `superseded` means a newer POST from this CVP already won. The old attempt ends
    quietly: the core reports `off` with reason `whip-superseded` (not `failed`), does not retry, and
    does not touch the newer session.
- **No retry loop.** A failure (core refusal, `no-free-encoder-session`, a 4xx from WHIP) is reported
  and parked. The gateway's next `enabled:true` is the retry. A failed disable is retried once; after
  that the core counts as possibly on, so the next link end or shutdown tries again.
- **The token is never logged, stored or shown.** CVP hands it to the core and does not keep it. Log
  lines show the WHIP URL without its query and say `token set`.
- **Program is never affected.** The core encodes the remote picture in its own session. If no encoder
  session is free, the remote video fails, never a Program output.
