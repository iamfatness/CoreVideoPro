# CVP Remote — protocol contract (v0, 2026-12-19)

Shared contract for the parallel build lanes. If a lane must change something here, it says so in its PR and the integrator reconciles it. Lanes must not silently diverge.

Rulings: hosted Cloudflare gateway in v1. Framing defaults to this scene only. On Program, framing waits for "Apply on air" (glide). On Preview it is live.

## 1. CVP control actions (shell `/invoke`, also relayed by the gateway)

Existing envelope: `POST /invoke {action, args[]}`. **New:**
- The envelope gains optional `requestId` (string) and `client` (`{id, name, role}`). The gateway always fills `client` for a browser's
  invoke (the caller is remote) and `client.role` is the gateway role. Since 2026-12-20 CVP uses `role` for the target rule above
  (`needs-switcher`); older CVPs ignore it (they read only `id` and `name`), so the field is safe to send to any CVP.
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
| `scene.tiles.crop.set` | `{sceneId, sourceId, cropLeft: 0..45, cropRight: 0..45}` | 2026-12-21. A CoreVideo Tiles member's left/right source crop (percent) in the Tiles scene on Preview; `sceneId` must be that scene and `sourceId` one of its members, else refused. Written to the scene's Tiles overrides like the Tiles editor (pin and order kept, saved with the scene). Switcher (lease) like framing. Tiles members have no move/zoom yet (#1528). |

Lease enforcement: when a lease is held, any **switcher** call from a different `client.id` fails with `error: "lease-held"`. Which calls are switcher calls is the registry: the `Switcher` flag (default covered) and the content allow-lists (`ExemptFields`) in `contracts/control.manifest.json`; the gateway and pages run code generated from it. Owner ruling 2026-12-20: only lower thirds and other overlay play in, play out and take out, Q&A, the scoreboard and clock transport (values only), audio and reads are outside the lease. Everything else is covered, **graphics authoring included** (row saves, cues, templates, slots, ties, clock configuration, captions, data, palette), as are scenes, transitions, Tile names, shot layouts and Preview cues. **The target decides too:** CVP resolves the rowId or instanceId of an exempt call at dispatch, and a call on a Tile names row or plate, a scene-tied row or instance, or a slot group is a switcher call. CVP resolves the target only for the actions the registry marks `TargetChecked` (the exempt graphics, Q&A and headline actions; never audio, reads or control actions), for every remote call of them whether or not the lease is held, on one lease snapshot. A remote caller whose `client.role` can never hold the switcher (anything but the role-table roles allowed `control.lease.*`, i.e. `td`) gets `error: "needs-switcher"` (HTTP 409) for such a call, returned whether or not the lease is held; a `td` follows the lease (`lease-held`). When CVP cannot resolve the target it refuses with `error: "target-unknown"` (HTTP 503, retryable) and logs it. CVP advertises the rules it applies in every state (`leaseRules: 2`); without it (v1.5.0 and older) the gateway and pages keep the v1 rules. The full classification is in [remote-control-api.md](remote-control-api.md#switcher-lease).

## 2. ControlState additions (`/state`, `/ws`)

- `/ws` frames become `{type: "state", seq, state}`. A full snapshot is sent on connect. Pushes stay debounced, but scene-list and playlist structure changes must also trigger a push.
- `state.lease`: `{holderId, holderName, role, since, local: bool}` or `null`.
- `state.leaseRules`: the lease rules CVP applies (2 since 2026-12-20). Absent in v1.5.0 and older, which the gateway and pages treat as 1. The gateway's `hello` to a browser carries the rules it last saw from the connected CVP (`leaseRules`, 1 after a CVP reconnect until its first state).
- `state.inputs[]` gains `online: bool` and `tally: "pgm"|"pvw"|"none"`.
- `state.audioStrips[]`: `{sourceId, name, faderDb, mute, solo, pan, trimDb, locked, audioStatus}`. `locked` is true for screen-share audio, which is always in the mix. `audioStatus` (#1577) is set only on a media strip whose clip is silent for a reason: `none` (no audio track), `converting` (its audio is being converted, see [persistent-media-source.md](persistent-media-source.md)), `unavailable`; otherwise null (and absent from a CVP older than 2026-12-25).
- `state.audioMonitor`: `{source, volumeDb}` (the local monitor).
- `state.remoteMonitor`: `{busId: "rmon", source, pflSourceId, pflLive}` (#1475: what remote A1 clients hear; `pflLive` null while no core meter frame flows).
- `state.audioReturns[]`: `{busId: "ret-1".."ret-4", mode: "program-minus"|"manual", levelDb, muted, exclude: [sourceId]}` (#1538, read-only remotely; `[]` from a CVP without returns). Their meters are the meters channel's `buses[]` entries with the same `busId` (LUFS M/S/I and true peak, like the master). See [audio-returns.md](audio-returns.md).
- `state.zoomFeed`: `{status: "off"|"joining"|"waiting_room"|"live"|"error", error, returnBusId, sendWidth, sendHeight, sendFps, audioBack: "off"|"waiting"|"receiving", audioUnderruns, videoSent}` (#1538 phase 2: CVP's own join of a second meeting, sending Program and the return bus `returnBusId`; sizes and counters are 0 until the feed sends; `{status: "off", ...}` from a CVP without it). Read-only: Join and Leave are local only (Settings > Output > Zoom feed), no control action. See [zoom-feed.md](zoom-feed.md).
- `state.performance`: `{render: {p95Ms, budgetMs, deadlineMisses, level}, cpu: {processPercent, systemPercent, level}, gpu: {percent, usedMb, totalMb, level}, memory: {freeMb, limitMb, level}, droppedLevel}` (2026-12-24: the Studio footer's performance strip, for remote pages to show later; no page reads it yet). Levels are `ok`, `warning`, `error` or `unknown`; values are null until measured. It rides along in every frame and only a level change pushes one. See [studio-status-strip.md](studio-status-strip.md).
- `state.qa`: `{items: [{id, text, who, approved}], currentId, nextId}`.
- `state.transition`: `{type, durationMs}`.
- `state.scenes[]` is in the operator's rail order (scenes can be reordered, #1610). `state.scenes[].key`: the scene's hotkey on Remote TD (`q`..`p`, `""` for none). It belongs to the scene, so it does not change when the operator reorders; pages use it instead of handing keys out by position. Absent from a CVP older than 2026-12-26, where pages keep the positional keys.
- `state.scenes[].placed`: `[{kind: "route"|"tile", routeIndex, layerId, sourceId, x, y, w, h, cropLeftPercent, cropRightPercent}]` or `null` (2026-12-21). The boxes the core drew for the scene on Preview (else Program), in draw order, rects 0..1 of the canvas. Pages crop a person out of the multiview `pvw` tile with them. Null for a scene on neither bus or from an older CVP. Details: [remote-control-api.md](remote-control-api.md#state-additions).

## 3. Meters channel

`GET /ws/meters` is a separate socket. It pushes `{type: "meters", seq, t, strips: [{sourceId, peakDbfs, rmsDbfs, lufsM, lufsS, truePeakDbfs, inputPeakDbfs, inputRmsDbfs}], buses: [{busId, peakDbfs, rmsDbfs, lufsM, lufsS, lufsI, truePeakDbfs}]}` at 25 Hz. Strip values are post-fader; `input*` are the pre-fader input (#1475). The core measures them (`docs/reference/audio-pfl-and-meters.md`).

Every field carries the value its name says (issue #1469: `rmsDbfs` currently carries LUFS and must be fixed). Missing values are `null`, never invented.

## 4. Core RPC additions (shell ↔ core stdio JSON)

- Snapshot `previewPlacement` / `programPlacement` (2026-12-21): `{sceneId, boxes: [{layerId, sourceId, order, x, y, w, h, cropLeftPercent, cropRightPercent}]}`, every video layer of the last Preview / Program plan the core built, as drawn (layout-placed routes and Tiles members included). Rewritten in place each render tick (no allocation in steady state); the JSON is built by the snapshot reader. Always present; empty boxes when the bus shows nothing.

- `load-scene-graph`: each route may carry optional `framingGlideMs` (0..3000). When a route's scale or offset changes between two scene graphs and `framingGlideMs > 0`, the compositor eases from the old values to the new ones over that time, using ease-in-out cubic(.65,0,.35,1). Otherwise it applies them immediately.
- `set-multiview-output`: `{enabled, url: "srt://...", bitrateKbps, fps}` (video spike). It encodes the multiview render target and sends it out. It must never block or back-pressure the render thread; it drops frames instead.
- `set-participant-transform`: either implemented as framing or removed along with its counter. No stubs.

## 5. Gateway (Cloudflare Worker + one Durable Object per show)

- **CVP connects:** `wss://<host>/show/<showId>/cvp?key=<showSecret>`. CVP dials out, so the venue needs no open ports.
- **Browser connects:** `wss://<host>/show/<showId>/client?invite=<inviteToken>`. The invite resolves to `{role: "td"|"a1"|"a2"|"gfx"|"producer"|"eic", name}`.
- **Browser → DO:** `{type: "invoke", requestId, action, args}`. The DO adds `client {id, name, role}`, checks the role allow-list, and forwards to CVP.
- **CVP → DO:** `{type: "result", requestId, ...}`, `{type: "state", seq, state}`, `{type: "meters", ...}`. The DO routes results to the requester, fans state out to all browsers, and fans meters out to a1, a2, producer and eic only. On browser connect it sends the latest state.
- **The gateway state is the remote projection.** CVP sends `ControlState` with `nativeObservation` null (the whole redacted core snapshot, a local diagnostic for `GET /state` and the local `/ws`; no page reads it). A frame still over the size limit is trimmed, not skipped: CVP drops top-level fields largest first (fields no page reads, then page fields outside the essential set) and names them in `trimmed: [field, ...]` beside `state`. A page reads a missing field as empty for that frame. See [remote-gateway.md](remote-gateway.md#frame-size-guard).
- **Role allow-lists:**
  - td: `transport.*`, `scene.*`, `input.preview/program`, `graphics.*`, `qa.*`, `control.lease.*`.
  - gfx: `graphics.*`, `qa.*`, limited to the switcher-lease allow-list (lower thirds, Q&A, scoreboard, clocks, reads), the same whatever lease rules CVP advertises (an older CVP enforces its own lease on top). CVP returns `needs-switcher` (409) for such a call whose target drives the switcher (Tile names, scene ties), whether or not the lease is held, and `target-unknown` (503, retry) when it cannot tell. Never shot layouts, Preview cues, Tile names or authoring.
  - a1: `audio.*`.
  - a2: `audio.*` except `audio.mastering.*` and `audio.masterLimiter.*`.
  - producer: nothing.
  - eic (engineer in charge, owner 2026-12-21): what td, gfx and a1 reach together, loudness included, and the switcher lease (CVP's `ControlSwitcherRoles` is td and eic). An account made eic is always a remote-panel admin (`eic-is-admin`, 409, refuses removing admin while eic); an eic invite gets the controls but no admin. Pages: TD, Framing, A1.
- **If CVP disconnects:** the DO broadcasts `{type: "link", cvp: "down"}`, and browsers show the "show is holding" banner. Nothing is replayed or queued: commands sent while CVP is down fail with `cvp-offline`.
- **Admin:** `POST /show/<showId>/invites` (with the show secret) mints invite tokens.
- **Video:** not in v0. Added by section 8 (WHIP into Cloudflare Realtime, playback out to browsers).

## 6. v0.1 amendments (2026-12-19, from the gateway build; these override sections 1 and 5)

- **`requestId` is opaque.** The gateway rewrites it to `<connId>.<browserRequestId>` on the way to CVP and restores it on the way back. CVP must echo it unchanged and never parse it.
- **`client.id` is the invite id**, which stays the same across page reloads. The lease therefore survives a TD reloading the page.
- **Extra frames.**
  - Browsers receive `{type:"hello", client, cvp:"up"|"down"}` on connect.
  - The gateway sends `{type:"link", cvp:"up"}` when CVP connects or reconnects, as well as `"down"`.
  - CVP receives `{type:"presence", clients:[{id, name, role, pages, via}]}` whenever someone joins or leaves: one entry per person (account or invite), `pages` = their open pages and devices (2026-12-21), `via` = `account` or `invite` (2026-12-24; the Studio REMOTE chip offers Revoke only for an invite, `docs/reference/studio-status-strip.md`). A page silent for 3 minutes (no ping; pages ping every 2.5 s) is closed by the socket check with 4008 (not fatal: a live page reconnects), so a sleeping device or dropped Wi-Fi link stops counting.
  - Both sides answer `{type:"ping"}` with `{type:"pong"}`.
  - Receivers must ignore unknown frame types.
- **Gateway errors.** In `result.error`: `cvp-offline`, `forbidden` (role), `rate-limited`, `bad-request`. As `{type:"error", error:"bad-json"|"unknown-type"}`.
- **CVP auth** also accepts `Authorization: Bearer <showSecret>`. Prefer it over `?key=`, which puts the secret in URLs.
- **Show secret** is created by `POST /show/<id>/provision` with the Worker's `ADMIN_TOKEN` secret. The secret is returned once. Rotating it closes the CVP socket with code 4001.
- **Lease is CVP-authoritative.** The gateway enforces roles only.
- **Static pages** are served without the `.html` extension: `/td.html` redirects 307 to `/td`. Links between pages should use the extensionless paths.
- **Limits.** Browser invokes: burst of 30, refilling at 30/s. Browser frames over 256 KB close the socket with code 1009. CVP frames over 1 MB are dropped and logged (CVP keeps its frames under 900 KB; see section 5). Invites default to 7 days and last at most 90.

## 7. Hosted gateway amendments (2026-12-19, `services/remote-gateway`; these extend sections 5 and 6)

- **Host.** `remote.corevideo.io` (Cloudflare custom domain; not live until the owner deploys it). Code and runbook: `services/remote-gateway/README.md`.
- **Browser auth, second way.** Besides `?invite=<token>`, a browser signed in with Google connects to `wss://<host>/show/<showId>/client` with no query: the session cookie authenticates it and the Origin must be the site. Pages opened from the landing page use `?show=<id>&session=1`.
- **`client.id`** is the **account id** for signed-in users and the invite id for guests (amends section 6). Both are stable across reloads. One account has one role across all shows.
- **Close codes to browsers.** `4401` signed out / session expired and `4403` access revoked, account suspended or removed, or kicked by an admin: both fatal, the page must not reconnect. `4005` access changed (role or show list): the page reconnects and the new `hello` carries the new role. `4003` invite revoked or expired, as before. `4009` invite in use on another device, or released from this one by an admin: fatal (2026-12-23). `4010` an unclaimed invite's socket came without the device cookie: the page reloads once, which claims it.
- **One device per invite** (owner ruling 2026-12-23). An invite link locks to the first browser that opens it: the page load sets the `__Host-cvp_device` cookie and the gateway stores its hash on the invite. The socket and WHEP playback must come from that browser (same origin, the cookie rides along); any other browser gets a 403 page, a `4009` close, or WHEP 403 `{error:"invite-in-use"}`, all shown as "In use on another device". Several pages in the claiming browser keep working. An admin's Release clears the claim for the next device. Signed-in accounts are unaffected.
- **Admin.** Shows, show secrets, people and invites are managed on `/admin` (Google sign-in, admin flag). `POST /show/<id>/provision` with `ADMIN_TOKEN` and the show-secret invite API still work.
- **Audit.** The gateway logs the lease, switcher, graphics and Q&A invokes it forwards (every action except reads and `audio.*`; action, client, role, show, time; never args). CVP needs no change for this.

## 8. Browser video (2026-12-19, `services/remote-gateway`; extends sections 5-7)

CVP publishes its multiview, Program audio and A1 monitor audio over WHIP (`set-remote-video-output`,
[`remote-video-whip.md`](remote-video-whip.md)). The gateway brokers it on top of the **Cloudflare
Realtime SFU** HTTPS API (app `corevideo-remote`): it is the WHIP endpoint for CVP and the playback
endpoint for browsers, and the Realtime app token never leaves the Worker. CVP publishes only while
someone is watching.

**Browser -> DO (on the existing client socket):** `{type:"video", want:true|false}`. A socket that
sent `want:true` is a *viewer* until it sends `want:false` or closes. Pages that show video send it
on every (re)connect. Rate limited with the invoke bucket.

**The hello names the socket and the role's tracks:** `{type:"hello", client, cvp, connId, videoTracks}`.
`videoTracks` lists what this role may play (`multiview`, `pgm-audio`, plus `monitor-audio` for a1,
a2, producer and eic). Pages ask only for those, and `/whep` enforces the same list. Playback sessions belong to
the socket named in their `conn` parameter. They end the moment that socket ends, whoever ends it:
- the page itself;
- an invite revocation or expiry;
- an admin kick;
- a role or show-list change (4005);
- sign-out, suspension or session expiry.

The gateway does this itself and never waits for `webSocketClose`, which is not guaranteed for a close
the server starts. Video demand is recounted on the same paths. A page that reconnects gets a new
`connId` and subscribes again.

**DO -> CVP (on the existing CVP socket).** Exactly these two shapes:
- `{type:"video", enabled:true, whipUrl:"https://remote.corevideo.io/show/<id>/whip", bearerToken:"<publish token>", fps:30, videoKbps:4000, tracks:["multiview","pgm-audio","monitor-audio"]}`
  - Sent when the first viewer arrives, and again (fresh token) every time CVP (re)connects while
    viewers remain or wait.
  - CVP maps it onto `set-remote-video-output` with the same field names. `whipUrl` follows
    `PUBLIC_ORIGIN`, so a test gateway sends its own origin.
- `{type:"video", enabled:false}`
  - Sent when the last viewer has been gone for the 30 s grace (a page reload costs nothing).
  - Also sent once on CVP connect when nobody is watching but CVP was still publishing when it dropped.
- **The publish token.**
  - 256-bit random. It rotates on every enable frame: a new one invalidates the previous one for new
    sessions at once.
  - It opens new WHIP sessions for 15 minutes and is revoked at disable. The gateway stores only its
    SHA-256.
  - A WHIP POST with the *current* token after it expired gets 401 `token-expired`. While viewers
    remain, the gateway then heals by sending a fresh enable frame (at most one per 10 s). So CVP may
    get an enable while it is already publishing: it restarts the publish with the new values.
- **The show secret is never a WHIP credential**: not as the bearer, and no query string is accepted
  on `/whip` at all (400 before auth). Rotating the show secret also revokes the publish token and
  retires the current publish. A CVP holding the new secret reconnects and gets a fresh enable.

**CVP -> gateway (WHIP, RFC 9725, no trickle):**

| Request | Auth | Result |
|---|---|---|
| `POST /show/<id>/whip`, `Content-Type: application/sdp`, the offer | `Bearer <publish token>` | 201, `application/sdp` answer, absolute `Location: https://<host>/show/<id>/whip/<resource>`. 401 (wrong/revoked token or `token-expired`), 400 (any query; SDP with no `a=mid:multiview`, more than three sections or bad mids; not UTF-8), 409 `superseded` (see below), 413 `too-large` (over 64 KB, by `Content-Length` or counted while reading), 415, 502 (SFU unreachable or it refused the video track; CVP retries with backoff), 503 `video-not-configured`. |
| `DELETE <Location>` | the token that created it (even after rotation) | 200. 404 when the gateway already retired that publish (disable, CVP link drop, a newer publish): treat as done. Other methods 405. |

The gateway names each published track after CVP's mid (`multiview`, `pgm-audio`, `monitor-audio`)
and publishes all three in ONE Realtime session (`tracks/new` takes up to 64 tracks per call). A
refused audio track is left out, logged and not offered to browsers; a refused video track fails the
POST.

**When a publish ends:**
- A new publish replaces the previous one. The old SFU tracks are closed, every playback session is
  retired, and the browsers' `epoch` goes up so they re-subscribe.
- **POSTs can overlap**, for example a retry after a timeout. The SFU calls yield, so each POST takes
  a sequence number and commits only if, after its SFU calls:
  - the token it used is still the current one;
  - video is still enabled;
  - no later POST has committed.

  Otherwise its Realtime session is closed and it gets 409 `superseded`.
- **The gateway retires the publish when:**
  - the grace disable fires;
  - the CVP socket ends without being replaced.

  Browsers then see `starting` (or `off`), never a `live` that may be dead. A reconnecting CVP gets a
  fresh enable while viewers remain.
- **The CVP link and the publish are coupled by design.**
  - The CVP shell disables its WHIP output when its gateway link drops (#1487).
  - The gateway retires the publish on the same event.
  - On reconnect, while viewers remain, the gateway sends a fresh enable (new token). CVP publishes
    again, and browsers get `live` under a new `epoch`.
  - So a control-link blip costs a re-subscribe, never a stale picture. Tested in `test/video.test.ts`
    ("a reconnect re-enables and republishes under a fresh epoch").

**DO -> browser:** `{type:"video", state, epoch}`. It is sent on connect (after `link`) and on every
change. `state` is one of:
- `unavailable`: this gateway has no Realtime app configured. Production requires
  `REALTIME_APP_TOKEN` (`secrets.required`), so this is only seen under `wrangler dev` and in tests.
- `off`: nobody wants video.
- `starting`: enabled, CVP not yet publishing.
- `live`: CVP is publishing.

`epoch` counts publishes; a new one means "subscribe again".

**Browser -> gateway (playback, server offer):**

| Request | Auth | Result |
|---|---|---|
| `POST /show/<id>/whep?conn=<connId>&tracks=multiview[,pgm-audio][,monitor-audio]` (empty body; default `multiview`) | invite page: `Authorization: Bearer <invite>`; signed-in page: session cookie + same-site Origin. `conn` must be the caller's own open socket. | 201 JSON `{type:"offer", sdp, tracks:[{trackName, mid}], resource:"/show/<id>/whep/<r>", epoch, iceServers:[{urls:"stun:stun.cloudflare.com:3478"}]}` and `Location: <resource>`. 409 `not-live` (with `state`) or `no-socket`, 401, 403 (`track-not-allowed`, `bad-origin`, not allowed on the show), 400 `bad-tracks`, 429, 502, 503 `video-not-configured`. |
| `PATCH <resource>`, `Content-Type: application/sdp`, the page's answer | same as the POST, same client | 204. Forwarded to Realtime `renegotiate`. 413 over 64 KB, 400 not UTF-8, 429. |
| `DELETE <resource>` | same as the POST, same client | 204. The SFU tracks are closed. 429. |

- **Every role may view.** `monitor-audio` is only for `a1`, `a2`, `producer` and `eic` (`MONITOR_AUDIO_ROLES`
  in `src/roles.ts`). `pgm-audio` is allowed for every role.
- **Limits.**
  - POST, PATCH and DELETE share one bucket per client (30 burst, 30/s). The bucket goes when the
    client's last socket does.
  - One socket holds at most 2 playback sessions. A newer one retires its own oldest, and the page
    hears `{type:"video-evicted", resource}`. The player then stops on that session and shows it;
    it does not retry, so sessions cannot keep evicting each other. Tabs never evict each other,
    because each has its own socket.
- **Why server offer, not RFC WHEP's client offer.** Realtime's documented subscribe flow is "the SFU
  makes the offer, the endpoint answers through `renegotiate`". The browser player is ours, so
  following the documented flow beats depending on an undocumented one-shot.
- **Pages.**
  - They play only while the state is `live`. On any other state they stop at once and show the
    placeholder with an honest note, never a frozen frame labelled LIVE.
  - A new `epoch` restarts playback, except for a page parked by a refusal (401/403), an eviction or
    a gateway without video. That page waits for a reload.
  - A stall watchdog reads the inbound video's `framesDecoded` every second. After about 3 s without
    progress the session is rebuilt with backoff. The backoff resets only once frames advance.
  - Framing from the Preview tile (2026-12-21): Framing and the TD's Quick frame crop each person out of the
    multiview's Preview (or Program) tile (`state.multiview`) with the box the core drew (`state.scenes[].placed`),
    one `<video>` per crop on the same stream (`engine.js` `mountCrop`, `previewcrop.js`). Route boxes keep the
    joystick and `scene.route.framing.set`; a Tiles member gets Slide / Tighten driving `scene.tiles.crop.set`
    (`tilecrop.js`; left/right only until #1528), Tiles scene in Preview only.
  - TD draws its layout boxes on top of the picture. They keep tally, labels, the Preview Frame
    link, quick-frame marks and tap targets; only the placeholder pictures go invisible.
  - TD and Framing subscribe to `multiview` and `pgm-audio` (#1526). The PGM audio button plays
    Program audio as its own stream, not lip-synced, so Chrome never delays the picture.
  - A1/A2 add `monitor-audio`. It is a separate stream, so it does not delay the picture either.

## 9. Remote video, CVP side (2026-12-19, `native-shell/CoreVideoPro.Control/Gateway/`; the gateway side is section 8)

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
- **Who retries what (2026-12-20).** Before, a failed start waited for the gateway's next
  `enabled:true`, which only came on a reconnect, so the operator had to press Connect.
  - **The core** reconnects the WHIP network failures itself, with its own backoff (state
    `reconnecting`: `whip-unreachable`, `whip-no-answer`, `whip-bad-answer`, `whip-http-` 5xx/408/429,
    `ice-failed`, `dtls-failed`, `peer-silent`; remote-video-whip.md "Loud failures"). The shell
    never retries those.
  - **The core decides** whether a parked failure can clear by waiting and says so in its status
    (`remoteVideoOutput.retryable`, WhipPolicy `isRetryableParkedReason`): `no-multiview-picture`
    (just after start), `no-multiview-exporter` (a restarting monitor renderer),
    `multiview-export-failed`, `no-free-encoder-session`,
    `encoder-start-timeout`, `encoder-unhealthy`. A refused token or URL (`whip-http-` other 4xx),
    `whip-no-location`, `no-hardware-encoder`, `no-multiview-encoder` and `webrtc-unavailable` are
    not retryable.
  - **The shell retries**, while the gateway still wants video: a parked failure the core marks
    retryable; a refusal because the media engine is not running (`core-unavailable`); and a media
    core that restarted under an accepted request (`core-restarted`: the output counts core
    instances, and the new core knows nothing of the request). Every other refusal (settings the
    core rejects, an engine that errored or did not answer: `core-error`, `core-timeout`) is
    reported once and parked; the gateway's next `enabled:true` is the retry.
  - **Only this request's failure counts.** An accepted `set-remote-video-output` answers with its
    `requestRevision`, and every status carries the `revision` it describes. A failure from before
    the core processed the request (an older revision, or the reply's own status) is never trusted.
  - Backoff: 2 s, 5 s, 10 s, then every 30 s; a `live` status resets it, and so does a changed gateway
    request or a disable; an identical re-sent enable (a gateway reconnect) keeps it. When the media
    engine starts running again, a retry waiting for it (`core-unavailable`, `core-restarted`) fires at
    once. A stuck or timed-out engine is `core-timeout` (reported once, parked); only an engine that is
    not running is `core-unavailable`, and no disable follows that refusal (nothing is publishing). The
    request carries the core instance read before the call, so a restart during the call is seen. Each retry re-sends the
    gateway's own request (same token) as a new generation. Before firing it checks again: it never
    re-posts after the failure became one that cannot clear, nor after the core recovered on its own.
  - While retrying, CVP keeps reporting `failed` with the reason and the next retry ("… — retrying in
    5 s") to the gateway and Settings, with no `off` in between, and logs once per change, not per
    attempt (a refusal too: once per state and reason). Every change of the retry time is still raised,
    so Settings and the gateway agree. A status that arrived while the worker was busy is judged when it
    finishes. Cancellation from the link's own close is quiet.
  - Any gateway `video` frame, a link end (drop, Disconnect, toggle off) or the client closing cancels
    a pending retry (each has its own cancellation), so the newest-generation and owner rules hold.
  - A failed disable is still retried once; after that the core counts as possibly on, so the next
    link end or shutdown tries again.
- **The token is never logged, stored or shown.** CVP hands it to the core. It keeps it in memory only
  while the gateway wants video, so a failed start can be retried; it drops it on a disable, a link
  end or close. Log lines show the WHIP URL without its query and say `token set`.
- **Program is never affected.** The core encodes the remote picture in its own session. If no encoder
  session is free, the remote video fails, never a Program output.
