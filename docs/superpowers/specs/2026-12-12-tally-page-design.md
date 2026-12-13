# Panelist tally page at tally.iamfatness.us (#1426): design

Status: draft for owner approval, 2026-12-12. Nothing built yet.
Plan: `docs/superpowers/plans/2026-12-12-tally-page.md`.

## 1. Intent and the why

Office Hours is a Zoom show. Panelists are Zoom participants, most with their Mukana PIN in their Zoom name
(for example "Dana 1685"). They need to know, without asking anyone, whether they are on air.

Owner ruling, 2026-12-12: drop OHG's panelist tally and instead "build a cloudflare website that will show ... the
whole screen". The site is **tally.iamfatness.us**, hosted on Cloudflare. A panelist opens it on a phone, tablet or second
screen, and the **whole screen** is:

- **Red**: they are on Program
- **Yellow**: they are on Preview
- **Green**: neither

It must be fed from the app's **real** Program and Preview, meaning what is actually being composited and delivered.
OHG's tally failed because it came from the show engine's own model of Program, which started at black and was never
told about native Takes (gap analysis row 20 and row 22; `ShowEngineBridge.cs:151-190`; `tallyUrl` was "parsed and reserved;
nothing posts"). That model is exactly what this design must not repeat.

## 2. Goals, non-goals, anti-goals

**Goals**
1. A panelist opens `https://tally.iamfatness.us/<show>/<PIN>` and the whole screen turns red, yellow or green from the
   real Program and Preview.
2. The colour changes within **250 ms** (p95) of the real Program cut reaching the delivered Program frame. This
   includes a cut released after a lossless cold-cut hold.
3. When the page cannot be sure, it never shows green. Offline, stale, tally switched off, or PIN not found each
   get a distinct, clearly labelled state that is not a tally colour.
4. No names and no roster leave the PC. The cloud sees only PIN numbers and their state.
5. The operator turns it on and checks it in Settings (the window phase A makes reachable). Settings shows live status
   and which PINs are matched to whom.

**Non-goals**
- Companion tally feedback per PIN. That is a follow-up issue; it can read the same control state.
- The Mac shell publisher. The page, the Worker and the core fact are shared, so Mac only needs a publisher and a
  settings field. That is a follow-up issue (§5.9).
- Audio tally ("your mic is live"). A1 decides mutes (memory: routed sources only). The tally is about picture.
- Talkback, chat or any message to panelists.
- Tally for people with no PIN and no operator link (§5.3).

**Anti-goals** (it fails even if it technically works)
- Tally derived from scene *intent*: the loaded scene, `ActiveSceneId`, or what the shell sent. During a cold hold, or
  when a follow-speaker route picks someone, intent and picture differ. Tally must come from the composed frame's layers.
- Green on a dead phone, a dead app or a dead network. A panelist who trusts green and looks away while they are on air
  is the worst outcome.
- A second model of Program that can drift. There is one source: the core's rendered-source attribution.
- Any extra work on the render thread beyond comparing a few strings when the binding list changes.
- Names, Zoom ids or the roster on the public Worker.

## 3. Constraints

- **The host never moves.** `corevideo.iamfatness.us` (OAuth broker) is untouched. The tally Worker is a separate
  Worker with its own custom domain, `tally.iamfatness.us`, on the zone `iamfatness.us`. That zone is already on this
  Cloudflare account: `~/corevideo-site/wrangler.jsonc` routes `corevideo.iamfatness.us/*` with
  `zone_name: "iamfatness.us"`, and `~/MukanaAPI-local/worker/wrangler.jsonc` routes `questions.iamfatness.us`
  with `custom_domain: true`.
- **The app is behind NAT.** Only outbound connections from the PC work.
- **Deploying to Cloudflare faces the outside world.** It is a separate gated task that needs the owner's yes at
  execution time (plan Task 9).
- Windows first. Mac: §5.9.
- Robustness over fragile wins, and failures are loud (memory: no brittle paths). Owner-facing text is plain and written
  from the operator's side of the screen. Show measured values only (`docs/reference/honest-reporting.md`).
- Do not add work on `coreMutex` or the render thread beyond change detection (`docs/reference/realtime-isolation-audit.md`).
- New persisted secrets use DPAPI and need a redaction test (`docs/reference/secrets-and-oauth.md`).

## 4. Approaches considered

### 4a. Where "who is on Program / Preview" comes from

| Option | How | Verdict |
|---|---|---|
| A. Scene routes | `onAirRoutes()` participant ids (`MediaCore.h:956-962`), as the multiview tally does (`MediaCore.cpp:4384-4393`). | Rejected. Routes miss follow-speaker binding: an `active-speaker` route has no participant id, and the speaker is chosen per plan (`MediaCore.cpp:4992-5011`). Routes also miss Tiles and hands-wall members, which are wall slots, not routes (`MediaCore.cpp:5303-5341`). |
| B. **Rendered-source attribution** | `RenderedProgramSources` (`native/src/core/RenderedProgramSources.h`) holds every video layer the last composed Program frame drew, with `sourceId` and `participantId`: routes, the bound speaker, Tiles and hands-wall members (`layer.kind = "participant-video"`, `MediaCore.cpp:5325-5341`), screen shares and clips. It is fed from the delivered frame's plan evidence (`MediaCore.cpp:6639-6654`), so it follows the cold-cut hold. The Preview twin `renderedPreviewSources_` is fed from the Preview plan (`MediaCore.cpp:6821`, `MediaCoreMonitors.cpp:63`). Both are already in the snapshot as `programFrame.videoSources` and `previewFrame.videoSources` (`CoreStateCapture.cpp:758-769, 824-830`). | **Picked (my call).** This is literally what is in the picture. It needs no new model. |
| C. Shell recomputes from its scene model | The shell walks scenes, the wall and the speaker director. | Rejected. This is a second model, the exact OHG failure. |

### 4b. How fast the shell learns of a change

The snapshot poll is 250 ms (`MediaCoreBridgeService.cs:633-634`). `take-tracing.md` notes that the Program tally can
lag the real cut by up to about 250 ms (#1415). A 250 ms poll plus the network cannot meet a 250 ms p95 end to end.

**Picked (my call): a core push fact plus the poll as backstop.** When `RenderedProgramSources` or the Preview twin
actually changes its bindings, the core queues one coalesced `program-tally-fact` line on stdout. This works like
`zoom-roster-fact` (`ZoomEngineRuntime.cpp:1244-1247`), which the shell parses in `CoreProtocolParser.TryParseZoomRosterFact`
(`CoreProtocolParser.cs:11`) and raises from `MediaCoreSupervisor.cs:1364-1367`. Every snapshot still carries the same
lists. Each list gets a monotonic `revision`, so a late snapshot can never undo a newer fact.

### 4c. How the app reaches Cloudflare

| Option | Verdict |
|---|---|
| **HTTPS POST of full state on each change, plus a 2 s heartbeat, to a Durable Object per show** | **Picked (my call).** Every message carries the complete state, so a lost or repeated message cannot corrupt anything and there is no session state machine to break. A keep-alive `HttpClient` costs one round trip per change. It is easy to test with a fake handler. The reply carries a viewer count for the status line. |
| Outbound WebSocket from the app to the DO | It saves a few ms per change but adds reconnect and ordering logic on the PC side. Rejected under "no brittle paths". |
| Worker polls the app | Impossible behind NAT. |
| KV as the store | KV is eventually consistent, with changes taking up to about 60 s. Rejected. |
| Cloudflare Tunnel to a page served by the app | It makes the page depend on the operator PC's tunnel and is not "a cloudflare website". Rejected. |

Pages connect to the DO over WebSocket and receive pushes. If a WebSocket fails twice, the page falls back to polling a
small JSON endpoint once a second.

### 4d. Where the Worker code lives

**Picked (my call): `services/tally/` in this repo**, next to `services/telemetry-ingest/` and `services/ops-monitor/`.
It is plain `.mjs` with a `wrangler.jsonc`, and its tests run in the root vitest (`vitest.config.ts` already includes
`services/**/*.test.mjs`). The publish payload is an app contract, so it should change in the same PR as the app.
MukanaAPI lives in its own repo because it is a separate product with its own Node server. The tally page has no life
outside CoreVideo Pro. The site repo (`~/corevideo-site`) holds the marketing site and the OAuth broker, and mixing a
show-time service into the broker's Worker would put the never-move host at risk.

## 5. The design

### 5.1 What a panelist sees

- **URL:** `https://tally.iamfatness.us/<show>/<PIN>`, for example `https://tally.iamfatness.us/officehours/1685`.
  `<show>` matches `[A-Za-z0-9_-]{1,64}`, the same rule MukanaAPI uses for event names (`worker/README.md`). `<PIN>` is
  1-8 digits.
- `https://tally.iamfatness.us/<show>` with no PIN shows a large number pad: "Enter your panelist number". The PIN
  is remembered in `localStorage` (wrapped in try/catch), and the page then moves to `/<show>/<PIN>`.
- The whole viewport is one colour, with one large word, a smaller line, and the PIN in a corner:

| State | Background | Big word | Small line |
|---|---|---|---|
| program | red `#D7191C` | ON AIR | You are on Program |
| preview | yellow `#FFC20A` (black text) | GET READY | You are on Preview |
| clear | green `#1A9850` | OFF AIR | You are not on Program or Preview |
| not-found | dark grey with diagonal stripes | NOT FOUND | No one in the meeting has 1685 in their Zoom name. Add it to your name, or ask the producer. |
| stale | dark grey with stripes | NO SIGNAL | Lost touch with the studio N s ago. Don't trust this screen. |
| off | dark grey with stripes | TALLY OFF | The studio has not turned tally on |
| no-show | dark grey with stripes | WAITING | The studio hasn't connected yet |
| no-meeting / no-core | dark grey with stripes | WAITING | The studio isn't in the meeting right now |
| offline (page-side) | dark grey with stripes | NO SIGNAL | This device lost its connection. Reconnecting… |

- The page uses words as well as colour (colour-blind safe), and red always wins over yellow.
- **Screen wake lock:** the page calls `navigator.wakeLock.request('screen')`, and asks again on `visibilitychange`.
  If the browser refuses, a small "Keep this screen on: auto-lock is still on" banner appears.
- **Full screen:** tapping the page calls the Fullscreen API where the browser supports it. A web app manifest
  (`display: "fullscreen"`) lets an iPhone "Add to Home Screen" open it full screen.
- On a change to program, Android also vibrates (`navigator.vibrate(200)`); browsers without vibration ignore it.
- **Page watchdog:** if no message arrives for 6 s, the page shows "offline" on its own, whatever the last colour was.
- **Reconnect:** WebSocket with backoff of 0.5, 1, 2, 4 and 5 s. After two failed sockets the page polls
  `GET /<show>/api/state?pin=` every 1 s and keeps trying the socket every 30 s.

### 5.2 What the operator sees (Windows)

There is a new **Tally** section in the production settings window, beside Output, Streaming, Audio, Recording,
Multiviewer and FFmpeg (the menu buttons in `Views/ProductionSettingsWindow.xaml:65-90`). Phase A removes the OHG
button. Phase A also adds the Settings button that opens this window.

- **Panelist tally page** toggle (off by default).
- **Show name** text box. It defaults to the first path segment of the Mukana source when that is a
  `questions.iamfatness.us` address (for example "officehours"). Otherwise it is empty and must be filled in.
- **Tally key** password box, stored with DPAPI (`DpapiSecretProtector`).
- **Panelist link:** `https://tally.iamfatness.us/officehours/` plus "add the panelist number", with a Copy button.
- **Status line** (measured values only):
  - "Sending · 6 screens watching · updated 0.3 s ago"
  - "Can't reach tally.iamfatness.us, retrying (last sent 12 s ago)"
  - "Tally key rejected: check the key"
  - "Another CoreVideo took over this show at 19:02"
  - "Off"
- **Matched panelists** table (local only; names never leave the PC): PIN, the Zoom name(s) matched, and the current
  state (On air / Preview / Off air). A PIN found in Mukana's panelist list with no matching Zoom participant shows
  "Not in meeting".
- **Loud failure:** while the toggle is on and the status is not "Sending" for more than 10 s, Studio shows a warning
  through the same operator status surface the Mukana question source uses for its status. One `launch.log` line is
  written per status change, never one per publish.

The base URL is fixed at `https://tally.iamfatness.us/`. The environment variable `COREVIDEO_TALLY_BASE_URL` overrides
it, for local `wrangler dev` QA only; it is not shown in the UI.

A control action `tally.enabled.set` (bool) and a `tally` node in control state (`enabled`, `status`, `viewers`,
`lastSentAgeMs`, `program`, `preview`, `known`) support headless QA. The control API is loopback only, so PINs there are fine.

### 5.3 Who counts as which PIN

A pure resolver, `PanelistPinDirectory`, is rebuilt on the UI thread whenever the roster, the Mukana panelists or the
panelist links change. It maps **PIN → set of source ids**.

1. **Operator links first.** For each `MukanaPanelistLinks` entry for this meeting, map PIN to the linked live source
   id (`PanelistLinks.Resolve(...)`, `StudioViewModel.MukanaHands.cs:126-127`). A link can name a local input, so a
   local camera linked to a PIN gets tally. These are the only non-Zoom sources that get tally.
2. **Then a number in the Zoom name.** Every Zoom participant whose display name contains the PIN as a whole number
   (the `ContainsWholeNumber` rule, `MukanaHandsMatcher.cs:81-91`) maps to that PIN. Candidate PINs are the Mukana
   panelist PINs (`MukanaPanelist.Pin`, `MukanaApi.cs:16`) when the Mukana source is connected, plus every whole number
   of 3 to 8 digits found in a Zoom display name.
3. **Several sources for one PIN all count.** A panelist on a laptop and a phone is on air if either one is. That is
   deliberate. The hands matcher refuses ambiguity because it must pick one tile; tally has no need to pick.
4. The source id is the key: `ShowInputRosterService.ZoomSourceId(participant.Id)` (`zoom:<id>`) for Zoom, and the
   input id for local sources. This is the same form the core puts in `videoSources[].sourceId`
   (`MediaCore.cpp:5327`, `NativeMediaCoreStateMapperTests.cs:111`).

Phase B (clean names) needs the same PIN-to-participant resolution. **Cross-phase:** phase B should own
`PanelistPinDirectory`, or both phases share it. Whichever phase lands first creates it, and the other consumes it
(§6).

### 5.4 Program / Preview state per PIN

A pure reducer, `PanelistTallyReducer`, takes the latest Program list, the latest Preview list and the directory:

- `program` = PINs with any source whose id appears in the Program `videoSources`
- `preview` = PINs with any such source in Preview `videoSources`, minus those already in `program`
- `known` = every PIN in the directory that maps to at least one source. A Mukana PIN with no participant is not
  known, so the page says NOT FOUND and Settings says "Not in meeting".
- everything else is "not-found" on the page. `clear` = in `known`, in neither list.

What counts as "in the picture" is exactly the core's `RenderedProgramSources::isVideo` rule
(`RenderedProgramSources.h:91-94`): kinds `participant-video`, `screen-share`, `media-video`, with non-zero opacity.
So:

- A routed input, follow-speaker spot, PiP box, Tiles wall member, hands-wall seat or held slot is **red**.
- A **screen share** is red for the sharer (my call: their content is on air).
- **Fade to black** does not clear red (my call: "when in doubt, red". FTB lifts instantly.)
- During a **cold-cut hold**, Program is still the outgoing scene, so the incoming people stay yellow until the cut is
  released. This does NOT follow from source B alone: the Preview bus swaps to the old Program scene at the Take press,
  while Program (the delivered frame) still shows the outgoing scene for the whole hold and for the Program buffer's 2-3
  frames on every Take, so the incoming people were in neither list and read green (measured 2026-12-13, Task 8). The
  core keeps the pending Take's incoming sources on the preview list until Program shows them; see §9, controller
  ruling 2026-12-13.

### 5.5 Core change: revisions and the push fact

- `RenderedProgramSources` gains `uint64_t revision()`. It increments in `publish` only when the bindings change (the
  existing `changed` branch) and in `invalidate`.
- `CoreStateCapture` publishes `revision` in `programFrame` and `previewFrame`.
- When either instance's revision moves during a render tick, `MediaCore` stores one pending
  `program-tally-fact`, latest wins, and the same stdout drain that writes `zoom-roster-fact` writes it out:

```json
{"type":"program-tally-fact","coreEpoch":"…","program":{"revision":41,"sceneId":"two-up","sources":["zoom:16778240","capture:cam-1"]},
 "preview":{"revision":17,"sceneId":"tiles","sources":["zoom:16779264"]}}
```

  `sources` holds the distinct `sourceId`s from `videoSources`. The render thread only compares the revision and builds
  a string list when it has changed, which happens only when someone moves.
- `contracts/observation.schema.json`: `previewFrame` changes from `"typed": "omit"` to `"typed": "include"`
  (currently `:389-393`), so the typed shell snapshot carries Preview sources as the backstop.
  `CoreObservationModel.g.cs` is regenerated by `contracts/observation.mjs`.
- C#: `NativeMediaCoreProgramFrame` gains `Revision`, a new `NativeMediaCorePreviewFrame { SceneId, Revision,
  VideoSources }` record is added, and the snapshot gains `PreviewFrame`.
- **The reducer's input rule:** per bus, accept a list only when `(coreEpoch, revision)` is newer than the one held. A
  new core epoch (respawn) resets the held revisions.

### 5.6 Wire contract: app to Worker

`POST https://tally.iamfatness.us/<show>/api/publish` with `Authorization: Bearer <key>` and
`content-type: application/json`, body at most 16 KB:

```json
{"v":1,"session":"<guid per app run>","seq":123,"status":"live",
 "program":[1685],"preview":[2201],"known":[1685,2201,3310]}
```

- `status` is one of `live`, `no-core` (core stopped or restarting), `no-meeting` (not in a Zoom meeting) or `off`
  (the toggle was turned off, or the app closed cleanly). `no-core` and `no-meeting` reach the page as striped grey
  WAITING with their own text (§5.1).
- The app sends on every state change, and every 2 s as a heartbeat with the same body and the next `seq`.
- Only the latest state is ever in flight. If a newer state arrives while a POST is pending, the newer one goes next and
  the older one is dropped. Retry backoff is 0.25, 0.5, 1, 2 and 2 s.
- **Replies:**
  - `200 {"viewers":n}`
  - `401`: bad key. The app stops sending until the key changes and shows "Tally key rejected".
  - `409 {"error":"superseded"}`: a newer session took the show. The app stops and shows "Another CoreVideo took over".
    The toggle restarts it.
  - `400` or `413`: a bug. Logged loudly, and the app does not retry the same body.
  - `429` or `5xx`: retry with backoff.
- **Session rule in the DO:** the newest `session` to publish owns the show. A POST from an older session returns 409.
  Within a session, an older `seq` is ignored and gets `200`.

### 5.7 Worker and Durable Object

- `services/tally/wrangler.jsonc`:
  - name `corevideo-tally`, `workers_dev: false`, `preview_urls: false`
  - route `{ "pattern": "tally.iamfatness.us", "custom_domain": true }`
  - DO binding `SHOWS` → class `TallyShow` (`new_sqlite_classes`)
  - static assets from `./public` with `run_worker_first: true`
  - a `ratelimits` binding at 600 per 60 s per IP on `/api/state` and WebSocket upgrades, the same shape as MukanaAPI
  - observability on
  - secret `PUBLISH_KEYS`: comma-separated. If unset, every publish returns `500 {"error":"not configured"}`, so the
    service never runs open (the telemetry-ingest rule).
- **Routes:**
  - `GET /` gives a short help page
  - `GET /<show>` and `GET /<show>/<pin>` serve `public/index.html`
  - `POST /<show>/api/publish`
  - `GET /<show>/api/watch?pin=` upgrades to a WebSocket
  - `GET /<show>/api/state?pin=` returns `{"state":…, "ageMs":…}`
  - any other path returns 404
- **`TallyShow` DO (one per show):**
  - Holds the last publish in memory and writes it to DO storage only when the state changes, so it survives eviction.
  - Uses WebSocket hibernation (`acceptWebSocket`, with the PIN stored as the socket's attachment) and
    `setWebSocketAutoResponse` for page pings.
  - On each accepted publish, sends each socket `{"state":"program|preview|clear|not-found|stale|off|no-meeting|no-core|no-show","ageMs":n}`
    for its own PIN only. It never sends the lists. Heartbeats re-send, which feeds the page watchdog.
  - An alarm set 5 s after each publish turns the state to `stale` and pushes it if no publish has arrived.
- **Cost:** one show with a 2 s heartbeat for 3 hours is about 5,400 publishes, plus about 20 sockets × 5,400 small sends.
  The DO stays awake during the show. This is far inside the included Workers Paid usage. The account already runs
  MukanaAPI's always-on DOs, so the plan appears to be Paid; the deploy task confirms it. Between shows the DO sleeps,
  and its storage holds a few hundred bytes.

### 5.8 Privacy

- Only PIN numbers and their states leave the PC. Names, Zoom ids, source ids and the roster never do.
- A viewer only ever receives its own PIN's state. Anyone who knows the show name and a PIN can see that PIN's tally.
  That is the same fact the broadcast itself shows. Rate limiting makes scanning PINs slow, and gives nothing beyond
  on-air or off-air. (Owner question 2.)
- There is no `workers.dev` copy (`workers_dev: false`).

### 5.9 Mac

In this phase the Mac gets the core fact (the core is shared) and nothing in the shell. Follow-up issue: "Mac panelist
tally publisher". It needs a Swift `URLSession` publisher with the same contract, a PIN directory using the Mac hands
matcher, and a Settings field. The Worker and the page need no change.

### 5.10 Failure behaviour (summary)

| Failure | Page shows | Operator sees |
|---|---|---|
| App closed cleanly | TALLY OFF (an `off` publish on shutdown, best effort) | n/a |
| App crashed or PC lost network | NO SIGNAL after 5 s (DO alarm) | "Can't reach …" once back |
| Phone lost network | NO SIGNAL after 6 s (page watchdog) | n/a |
| Core respawning | "The studio isn't in the meeting" grey (`no-core`) | the existing core banner |
| Key wrong | WAITING or NO SIGNAL | "Tally key rejected" + Studio warning |
| Two apps publish one show | the newest app's state | the older app shows "taken over" |
| PIN not in any Zoom name | NOT FOUND with instructions | "Not in meeting" row |
| Worker down | NO SIGNAL | "Can't reach …" + Studio warning after 10 s |

### 5.11 Docs to update (in the same change)

- New `docs/reference/panelist-tally.md`: the contract, the states, the PIN rules, deploy, and the latency measurement.
- A new row in the `CLAUDE.md` reference table.
- `docs/reference/production-endpoints.md`: a new row for `tally.iamfatness.us` / `corevideo-tally` / `services/tally/`.
- `docs/reference/take-tracing.md`: a line saying the panelist tally reads the rendered sources and the push fact.
- `services/tally/README.md`: deploy, secrets and health.
- `docs/BACKLOG.md`: the #1426 row, plus the follow-ups (Mac, Companion).
- `docs/reference/ohg-show-engine-host.md`: say the `tallyUrl` replacement is #1426. Only if phase A has not already
  deleted that doc.

## 6. What's left to the builder

- Where in `MediaCore`'s tick the pending fact is staged and which drain writes it. Follow the roster-fact or
  `ResourceEventStaging` pattern; never under a lock the render thread waits on.
- Whether `PanelistPinDirectory` is created here or consumed from phase B. Check `main` at execution: if phase B
  merged a PIN resolver, use it and drop Task 5's resolver half.
- Exact placement of the Tally section in `ProductionSettingsWindow.xaml` once phase A's layout lands.
- Whether `renderedPreviewSources_` is published while no Preview monitor surface is visible. If Preview sources go empty
  when the Studio Preview is hidden, Preview tally needs the Preview plan published regardless. Verify in Task 3 with a
  test, and fix in the core if needed.
- The page's visual polish within §5.1. It must stay one file with no external scripts.

## 7. Calls I made (not ruled by the owner)

1. Source of truth is the composed frame's rendered sources (`programFrame` / `previewFrame.videoSources`), not routes.
2. A core push fact `program-tally-fact` plus the snapshot as backstop, to meet 250 ms.
3. App → Worker is HTTPS POST of full state plus a 2 s heartbeat, not an app-side WebSocket.
4. One Durable Object per show; pages on WebSocket with polling fallback.
5. Code lives in `services/tally/` in this repo.
6. URL `tally.iamfatness.us/<show>/<PIN>`, plus a number-pad page at `/<show>`; no QR code in v1.
7. One shared publish key (`PUBLISH_KEYS` Worker secret), stored in the app with DPAPI.
8. Viewers need no login and receive only their own PIN's state.
9. A PIN maps to every participant whose Zoom name has it as a whole number, plus operator links; on air if any one is.
10. Candidate PINs are Mukana panelist PINs plus any 3-8-digit whole number in a Zoom name.
11. Non-Zoom sources get tally only through an operator panelist link.
12. Screen share counts as on Program for the sharer.
13. Fade to black keeps Program red.
14. Unknown states are striped grey with words, never a tally colour; page watchdog 6 s, server stale 5 s.
15. Words on the page: ON AIR / GET READY / OFF AIR.
16. Newest app session owns a show; the older one is told and stops.
17. Off by default; show name defaults from the Mukana `questions.iamfatness.us` path.
18. Mac and Companion are follow-up issues.

## 8. Questions only the owner can answer

1. **How does a panelist get their page?** Recommended: the producer sends one link,
   `tally.iamfatness.us/officehours/`, and each panelist types their number once (it is remembered). A personal link
   `…/officehours/1685` also works.
2. **Is it OK that anyone with the show name and a PIN can see that PIN's on-air colour?** No names are shown or sent.
   Recommended: yes. The alternative is a per-show viewer code in the link, which adds one more thing for panelists to get wrong.
3. **Should people without a PIN in their Zoom name get tally?** For example the host, or a local camera. Recommended:
   only through the existing panelist links the operator already makes on the hands wall; otherwise no.

## 9. Owner answers and approval (2026-12-12)

The owner approved this design and its plan on 2026-12-12 through the phase review page. Answers to §8:

1. **One shared link** (`tally.iamfatness.us/officehours/`); each panelist types their PIN once and it is remembered. Personal links still work.
2. **Fine** that anyone with the show name and a PIN can see that PIN's colour (no names are ever sent).
3. People without a PIN get tally **only through the panelist links the operator makes on the hands wall**.

Deploying to Cloudflare (plan Task 9) still waits for the owner's explicit yes at the time it runs.

**Controller ruling 2026-12-13 (Task 8, the green flash):** pending Program Take sources report preview until Program
renders them; no timer. From the Take press until the delivered Program frame shows the incoming scene (cuts, fades,
Tiles walls, the Program buffer delay and a whole cold hold) the incoming scene's sources are on the preview list; a
source on both lists reads program. On air happens only when Program actually shows the source, as typical broadcast
tally does. A blind time hold is not allowed, because it would hide a real cut-away. Implemented in the core
(`PendingTakeTally`, `docs/reference/panelist-tally.md` "On air only when Program shows it").
