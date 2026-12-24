# Panelist tally page (#1426)

A panelist keeps `https://tally.iamfatness.us/<show>/` open on a phone, tablet or second screen. The whole screen is
red (ON AIR) when any source carrying their panelist number is on Program, yellow (GET READY) when one is on Preview,
and green (OFF AIR) otherwise. Unknown states are striped grey with words, never a tally colour.

Spec: `docs/superpowers/specs/2026-12-12-tally-page-design.md` (owner approval and answers in §9). Worker, page,
deploy, secrets and health: `services/tally/README.md`. Windows only in the shell; the Mac publisher is a follow-up.

## The chain, end to end

| Hop | Where | What it does |
|---|---|---|
| 1 | Core render thread, `MediaCore::stageProgramTallyFactIfMoved` | Compares the Program and Preview `RenderedProgramSources::revision()` at the end of each tick, and the pending Take (below). Only when one moved does it build `program-tally-fact` (latest wins). `program` is the DELIVERED Program frame; `preview` is the tally Preview bus (`TallyPreviewBus`): the rendered Preview plus the pending Take's incoming sources, on its own revision |
| 2 | Core stdout drain (the `zoom-roster-fact` lane) | Writes `{"type":"program-tally-fact","coreEpoch":…,"program":{revision,sceneId,sources},"preview":{…}}` |
| 3 | `MediaCoreSupervisor.ProgramTallyFactReceived` → `IMediaCoreBridge.ProgramTallyFactReceived` | Raised on the stdout reader thread, no UI hop |
| 4 | `ProgramTallyInput` | Per bus, accepts a list only when `(coreEpoch, revision)` is newer. The snapshot (`programFrame` / `tallyPreview`, about 250 ms; `previewFrame` only from a core without `tallyPreview`, never mixed) is the backstop when a fact is dropped. An empty list for the same scene is held up to 500 ms (one failed frame must not flash green) |
| 5 | `PanelistTallyService` | Reduces with the PIN directory and calls `TallyPublisher.Publish` on the same call when the lists or the status changed |
| 6 | `TallyPublisher` | One state in flight, latest wins, 2 s heartbeat, retry 0.25/0.5/1/2/2 s. `POST https://tally.iamfatness.us/<show>/api/publish` |
| 7 | `TallyShow` Durable Object | Sends each page socket its own PIN's state only; at most 200 sockets per show (over that, 429 and the page polls) |

**Epoch rule.** `OfferSnapshot` is passed the snapshot's `graphics.coreEpoch`, which is the same string the core puts in
the fact (`graphicsInstances_.epoch()`). Any other string would reset both buses on every offer.

## Who counts as which PIN

`PanelistPinDirectory` (rebuilt by `StudioViewModel.RebuildPanelistTallyDirectory` on the UI thread, on the same deferred
turn as the Mukana names resolve, so roster, Mukana and panelist-link changes all reach it):

- A panelist link on the hands wall (`MukanaPanelistLinks`) adds its input to that PIN. Only links to **live**
  inputs are passed in, so a link to someone who left reads NOT FOUND, never green. Local inputs get tally only this way.
- Every Zoom participant whose name holds the PIN as a whole 3-8 digit number (`MukanaNames.PinTokens`, the one
  PIN tokenizer in the app) also counts, whether or not the PIN has a link. A link never replaces name matches: Dana on a
  laptop named "Dana 1685" and a phone linked to 1685 are both Dana.
- Several sources for one PIN all count: on air if any one is.
- A Mukana panelist PIN with nobody in the meeting is not `known` (the page says NOT FOUND) and Settings shows
  "Not in meeting".

What counts as "in the picture" is the core's `RenderedProgramSources::isVideo` rule: participant video, screen share and
media video with non-zero opacity. Fade to black keeps red.

**On air only when Program shows it (spec §9, controller ruling 2026-12-13: pending Program Take sources report preview
until Program renders them; no timer).** From the Take press until the delivered
Program frame shows the incoming scene, the incoming scene's sources are on the preview list, so the incoming people stay
yellow and go straight to red; that covers cuts, fades, Tiles walls, the Program buffer's 2-3 frame delivery delay and a
whole cold-media hold. `PendingTakeTally` (`native/src/core/PendingTakeTally.h`) is armed at the Take's scene load (the
same "scene id differs from what is on air" test as the take record) with the sources Preview last rendered for that
scene (or the Preview before it, if Preview already re-rendered). A source leaves the pending list as soon as the
delivered Program shows it; the rest leave when the delivered Program shows the target scene with no transition or hold
running, or at once when the loaded Program scene is no longer the target (cancelled or superseded). There is no timer,
so a real cut-away is never hidden. Before this fix the incoming people read clear (green) for 70-154 ms on most Takes
and through every cold hold (measured 2026-12-13, Task 8).

## Statuses

| Wire `status` | When | Page |
|---|---|---|
| `live` | Core running and in a Zoom meeting | ON AIR / GET READY / OFF AIR / NOT FOUND per PIN |
| `no-core` | Core stopped or recovering (health `Stopped` or `Recovering`, or no core yet) | WAITING |
| `no-meeting` | Snapshot `meetingState` is set and is not `in_meeting` (an empty or missing `meetingState` is unknown and keeps the previous value) | WAITING |
| `off` | Toggle turned off, or a clean app exit (one best-effort publish, bounded to 1 s in `MainWindow.ShutdownAsync`) | TALLY OFF |

The Worker turns a show `stale` (NO SIGNAL) 5 s after the last publish unless it is `off`; the page shows NO SIGNAL on its
own after 6 s without a message.

## Internal stream for CoreVideo Connect (#1544)

CoreVideo Connect shows program / preview tally per crew member. It reads the show's whole state, not one PIN, from
the named entrypoint `TallyInternal` in `services/tally/worker.mjs`, through a Cloudflare service binding
(`{ "binding": "TALLY", "service": "corevideo-tally", "entrypoint": "TallyInternal" }`, same account). A named
entrypoint has no route or custom domain, so nothing on the internet can call it; the public handler on
`tally.iamfatness.us` answers 404 for `/<show>/watch-all` and `/<show>/snapshot` (and the Durable Object's internal
paths are only ever built by `TallyInternal`).

| Route (binding only) | What |
|---|---|
| `GET /<show>/watch-all` | WebSocket. A message on connect, on every publish (change or 2 s heartbeat) and on the stale alarm; send `state` to ask again. At most 16 per show, counted apart from the 200 page sockets; the 17th gets `429 {"error":"too many internal sockets for this show"}` |
| `GET /<show>/snapshot` | The same message as JSON |

Message: `{"v":1,"status":…,"program":[…],"preview":[…],"known":[…],"ageMs":n}`. `status` is the published one (`live`,
`no-core`, `no-meeting`, `off`), `stale` (5 s rule above) or `no-show`. PIN lists are ascending and are sent only while
`live`; every other status sends empty lists, so a consumer never paints a colour from a dead source. Schema and pure
logic: `services/tally/lib/internal.mjs`; one message per status: `services/tally/test-fixtures/tally-watch-all.json`
(Connect keeps a copy at `tests/fixtures/tally-watch-all.json`). Show names follow the same `[A-Za-z0-9_-]{1,64}` rule;
Connect uses the platform show's slug.

Show names are case-sensitive and never normalized: the CVP operator's Settings > Tally show name must equal the platform
show slug exactly, or Connect reads `no-show`. A 429 on `watch-all` is only expected with more than 16 Connect nodes on
one show, or sockets left open by a dead caller (zombies). The internal entrypoint does not strip a trailing slash:
`/<show>/watch-all/` is a 404.

Accepted risk until platform spec 9.5: publishing uses the shared `PUBLISH_KEYS`, so any key holder can publish any show
name, including a Connect show's slug.

## Operator surface (Windows)

Settings > **Tally** (`ProductionSettingsSections` key `tally`):

- **Panelist tally page** toggle, off by default (`TallyEnabled`, preferences v20).
- **Show name** (`TallyShowName`). Empty falls back to the first path segment of a `questions.iamfatness.us` Mukana
  source (`PanelistTallySettings.DefaultShowName`), else the operator fills it in. The box shows that default, but an
  unedited box never stores it: only an explicit edit saves (`PanelistTallySettings.ShowNameEdit`), so an empty stored
  name keeps following the Mukana source. Clearing the box goes back to following it.
- **Tally key**: a password box committed on focus loss or Enter, then cleared. Stored DPAPI-encrypted (`TallyKey` is in
  `ProductionOutputPreferencesSerializer.SecretFieldNames`); never bound back to the UI and never logged.
- **Panelist link** with Copy.
- **Status line** (measured): "Sending · 6 screens watching · updated 0.3 s ago", "Can't reach tally.iamfatness.us,
  retrying (last sent 12 s ago)", "Tally key rejected: check the key", "Another CoreVideo took over this show at 19:02",
  "Connecting to tally.iamfatness.us…" (on, no reply yet), "Off".
- **Matched panelists**: PIN, the Zoom name(s), On air / Preview / Off air / Not in meeting. Local only.

**Studio warning.** While the toggle is on and the publisher is not Sending (Off, no reply yet, counts as not sending)
for 10 s, a Warning InfoBar ("Panelist tally") opens in the Studio footer row and closes itself when sending resumes or
tally is turned off. `launch.log` gets one `tally: status <key>` line per status change, and one
`tally: fact received rev=N at=<QPC ms> previewRev=M via=<fact|snapshot|hold|none> status=… program=… preview=… known=… publishAt=<QPC ms> coreStagedAt=<QPC ms|-> programDeliveredAt=<QPC ms|->`
line per published change (never per 2 s heartbeat; PINs only, never names). `at` is when the input change that caused the
publish reached `ProgramTallyInput` (`TallyInputChange`, Stopwatch = QueryPerformanceCounter); `coreStagedAt` and
`programDeliveredAt` are the core's own stamps from the fact (below), `-` from the snapshot backstop or an older core. A
publish the input did not cause (core, meeting, directory or settings change) reads `via=none` with `at` = `publishAt`
and no core stamps. Lines are queued under the service's lock and written after it, so none is lost. The line is written after the service
releases its lock, after `Publish` was called.

**Threading rules.** `TallyPublisher.StatusChanged` is raised while the publisher holds its configuration gate, so the
service only records, logs and raises its own `Changed`; it never calls Configure, StopAsync or Dispose from it.
Configure can block about 8 s behind a stop, so `ApplySettingsAsync` runs Configure and Stop on one background chain.
The view model marshals `Changed` onto one coalesced low-priority UI turn and updates the readouts and the table there,
signature-gated (0xc000027b rules).

## Control API

- `tally.enabled.set [on]`: the Settings toggle (persists, then configures or stops off the UI thread). Mac: blocked on
  workstream TLY.
- `GET /state` carries `tally: {enabled, status, sentStatus, viewers, lastSentAgeMs, program, preview, known}`. `status`
  is the link: `off | connecting | sending | unreachable | key-rejected | taken-over | misconfigured`. `sentStatus` is the
  last status handed to the publisher: `live | no-core | no-meeting | off`. The lists are the PINs last handed to the
  publisher. The control API is loopback only, so PINs there are fine; names are never in it.

`COREVIDEO_TALLY_BASE_URL` overrides the base address for local `wrangler dev` QA only (https, or http to localhost).
It is not shown in the UI.

## Latency measurement

**Target (spec):** 250 ms p95 from the real Program cut reaching the delivered Program frame to the page socket receiving
the new state.

The core stamps every `program-tally-fact` on `steady_clock` in ms, which on Windows is QueryPerformanceCounter, the same
clock as the shell's Stopwatch (`at=`) and Node's `process.hrtime`: `stagedQpcMs` when the render tick stages the fact, and,
when Program moved, `program.deliveredQpcMs`, when the Program buffer delivered the frame that shows the cut
(`deliveredAt100ns`; absent without the buffer). The shell copies them into the log line. So the probe measures:

| Span | From | To | What it covers |
|---|---|---|---|
| core-to-push (the spec span) | `programDeliveredAt` for a change to red, else `coreStagedAt` | socket arrival | delivered frame (or stage) -> render-tick pickup -> stdout -> shell -> publish -> Worker -> socket |
| fact-to-push (partial) | `at` (shell received) | socket arrival | shell -> publish -> Worker -> socket only |

Not timed: the press-to-delivered part (the 2-3 frame Program buffer and any cold hold are by design, not latency; the
incoming person is yellow then), and the network to a real phone (the Worker ran on the same PC).

`scripts/probe-tally.mjs` runs the Worker under `npx wrangler@4.172.1 dev --local` (never login, deploy or secret put),
opens one `/api/watch` socket per PIN, and with `--drive` drives the app over the control API (synthetic join, inputs,
tally on, 40 Takes; `--kills` adds the core and app kills). It pairs each socket colour change with the publish line that
caused it and judges the run, **exiting 1 on any failure**: launch log missing or without publish lines; no pairs;
unmatched socket transitions after this run's first publish line above `--max-unmatched` (default 0; earlier ones are the
Worker's state from a previous run, and `stale` / `offline` are the Worker's own timing); core-to-push or fact-to-push p95
above 250 ms; core-to-push unverified (no core stamps) unless `--allow-unverified`; a Take whose colours never settled;
any PIN whose colours between one Take press and the next are not exactly `[]` or `[new colour]` (so preview -> clear ->
program fails); and with `--kills`, a first publish after the core kill that is not `no-core`, a page that does not show
`no-core`, or `stale` later than 5 s after the app kill. It writes `ws.ndjson`, `drive.ndjson` and `verdict.json`.
Unit tests: `scripts/tests/probe-tally.test.mjs`.

### Local end-to-end QA

Launch the app on a fresh profile (`COREVIDEO_APP_DATA_DIR` and the other isolation overrides, see the outputs drill) with
`COREVIDEO_ZOOM_ENGINE_PATH` = `corevideo-zoom-engine-fake.exe`, `COREVIDEO_SYNTHETIC_ZOOM_JOIN=1` and
`COREVIDEO_TALLY_BASE_URL=http://127.0.0.1:8787/`. Then `zoom.join` through the control API joins the synthetic meeting
without a Zoom sign-in. Three gates must all hold: the shell's `SyntheticZoomJoin` (both variables), and in the core the
engine's `auth_ok` must carry `"synthetic":true`, which only the fake engine sends (`ZoomEngineRuntimeState::
requireSyntheticEngine`, armed whenever the init carries the synthetic JWT). A real engine renamed to the fake's file name
is refused ("Synthetic join refused: the Zoom engine did not identify as the synthetic engine."). The `launch.log` says
`zoom-join: SYNTHETIC join`. The fake engine cannot rename people, so PINs come from panelist links:
`mukana-panelist-links.json` in the profile, `{"MeetingId":"<meeting number>","Links":{"1685":"zoom-name:mv1","2201":"zoom-name:mv2"}}`,
the same file the hands panel's Link writes. Run the shell from the publish folder with the core staged beside it
(`scripts/launch-native.ps1` does this): from `bin/x64/Release/…` the shell does not find `native/build-dev` and reports
"No native media core binary found" (BACKLOG follow-up). Then, with the app's PID:

```
node scripts/probe-tally.mjs --show e2e --pins 1685,2201 --out <folder> --launch-log <profile>\launch.log \
     --drive --kills --app-pid <pid> --media media:<clip id> --clips media:<id1>,...,media:<id5>
```

### Measured 2026-12-13 (local only, no deploy)

PC: Intel Core i7-14700K, 32 GB, NVIDIA RTX 4090, Windows 11 Home 10.0.26300; Node 24.13.0, wrangler 4.172.1; Release
shell (publish) and Release dev core (D3D11) from branch `feat/tally-page`; fake engine with 3 participants, no churn;
default Take transition (fade, 300 ms). Each run is 40 Takes through the control API: 5 rounds of a clip Take (cue
`interview` = a fresh copy of the synthetic clip + mv2, and Take at once), a plain Take back, a Tiles Take (`five-up`
wall, routed), a Take back, and four plain Takes alternating mv1 (1685) and mv2 (2201); then a core kill and an app kill.

**With the fix, judged by the committed probe (run D, 14:44:56-14:46:36 UTC, fix round 2 build):**
`node scripts/probe-tally.mjs ... --drive --kills` printed `RESULT: PASS` and exited 0.

| Check | Result |
|---|---|
| Spec span: delivered cut (or core stage) to push, p95 at most 250 ms | **Pass.** core-to-push n=70, p50 19.6 ms, p95 35.3 ms, max 38.1 ms; of which delivered cut -> red n=35, p50 29.5 ms, p95 37.1 ms, max 38.1 ms. Core stage to shell receipt: 0.13-12.6 ms (p50 5.0 ms); delivered frame to core stage 8.5-17.4 ms (p50 16.9 ms, within one 60 Hz tick) |
| Partial span: fact-to-push (shell received -> page) | n=70, p50 9.7 ms, p95 11.7 ms, max 15.6 ms |
| Right colour sequence for both PINs on every Take | **Pass, 40 of 40**, no clear state between press and cut; 0 unmatched socket transitions |
| Incoming PIN stays yellow during a cold hold | **Pass** for the 1 real hold in this run (Take 1, `warming`); the other 4 clip Takes found the clip ready and armed no hold (they also went straight yellow to red). Run C had 2 real holds, both yellow throughout |
| Tiles Takes | **Pass, 5 of 5** |
| Core kill gives `no-core` within one publish | **Pass.** First publish after the kill `no-core` at 272 ms; both pages `no-core` at 282 ms |
| App kill gives `stale` within 5 s | **Pass.** Both pages `stale` 4.13 s after `taskkill /F` |

**Run C (13:59:53-14:01:38 UTC, fix round 1 build, judged by a scratch script before the probe judged runs):** colour
sequence 40 of 40; 2 real cold holds yellow throughout; Tiles 5 of 5; fact-to-push n=70, p50 9.6 / p95 11.4 / max 11.8 ms
(the spec span was not measured then); core kill `no-core` at 275 ms; app kill `stale` at 4.96 s.

**Before the fix (runs A 13:22:45-13:24:32 and B 13:29:24-13:30:52 UTC, same PC and plan):** fact-to-push p50 9.5 / 9.9
ms, p95 11.8 / 12.9 ms, max 13.1 / 25.1 ms (n=105 each); colour sequence **failed** on 35 of 40 Takes in each run (the PIN
entering Program read clear for 70-154 ms, p50 83-84 ms, because the core's fact had it in neither list: `program=1685
preview=-`); all 3 measured cold holds (A Take 1, B Takes 1 and 9) showed the incoming PIN green during the hold; core
kill `no-core` at 275 ms, app kill `stale` at 4.59 s. Studio warning seen live in run B (UIA InfoBar "Panelist tally
warning", on screen, "Panelist tally is not sending: Can't reach 127.0.0.1, retrying (last sent 22 s ago)"); a clean
exit with the Worker down closed in 1.1 s (`off publish did not finish within 1 s at exit`).

Not measured: a real Zoom meeting, real renamed participants (`Dana 1685`), a Mukana source, a real phone or the deployed
Worker, the core's render-to-stdout hop, and the Settings > Tally panel's live UIA tree (it opens only by clicking).
## Tests

`ProgramTallyInputTests`, `TallyPublisherTests` (MediaCore.Tests); `PanelistPinDirectoryTests`,
`PanelistTallyReducerTests`, `PanelistTallyServiceTests`, `TallyPreferencesTests`, `SupportBundleExportTests.SupportBundleRedactsTallyKey`
(WinUI.Tests); `SyntheticZoomJoinTests` (MediaCore.Tests); `contracts/control.fixtures.json` `tally-enabled-set-*`;
`services/tally/*.test.mjs` (root vitest; `internal_*`, `public_fetch_404s_watch_all_and_snapshot`,
`snapshot_matches_fixture_shapes` and `show_name_rule_unchanged` cover the internal stream); `scripts/tests/probe-tally.test.mjs` (`npm run test:scripts`).
Native (`corevideo-native-tests`, `MediaCoreCommand.Tally*`): `TallyIncomingStaysPreviewWhileTheProgramBufferDelivers`
(a test compositor delivering 3 frames late, the live defect), `...ThroughAFade`, `...OnACut`, `...IntoATilesWall`,
`TallyColdHoldKeepsTheIncomingSourceOnPreviewUntilTheCut`, `TallyCutAwayIsNeverHiddenByAPendingTake`,
`TallyPreviewRevisionOnlyMovesForwardAndTheSnapshotCarriesTheSameBus`; shell:
`ProgramTallyInputTests.SnapshotBackstopUsesTheTallyPreviewBusWhenTheCoreSendsIt`,
`NativeMediaCoreStateMapperTests.MapperFillsTheTallyPreviewBus`. Fix round 2: `MediaCoreCommand.TallyFactCarriesTheDeliveredCutAndStageTimesOnTheQpcClock`,
`ZoomEngineRuntimeState.SyntheticJoin*` / `AnOrdinaryJoinIgnoresTheSyntheticField` (the handshake gate),
`ProgramTallyInputTests.ParsesTheCoreTimingStampsAndCarriesThemIntoLastChange`,
`PanelistTallyServiceTests.ConcurrentPublishesNeverLoseALogLine` / `PublishLogLineCarriesTheCoreStampsOrDashes`, and the
probe's judge in `scripts/tests/probe-tally.test.mjs`.
