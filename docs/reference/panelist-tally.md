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
| 7 | `TallyShow` Durable Object | Sends each page socket its own PIN's state only |

**Epoch rule.** `OfferSnapshot` is passed the snapshot's `graphics.coreEpoch`, which is the same string the core puts in
the fact (`graphicsInstances_.epoch()`). Any other string would reset both buses on every offer.

## Who counts as which PIN

`PanelistPinDirectory` (rebuilt by `StudioViewModel.RebuildPanelistTallyDirectory` on the UI thread, on the same deferred
turn as the Mukana names resolve, so roster, Mukana and panelist-link changes all reach it):

- A panelist link on the hands wall (`MukanaPanelistLinks`) maps its PIN to that input only. Only links to **live**
  inputs are passed in, so a link to someone who left reads NOT FOUND, never green. Local inputs get tally only this way.
- Otherwise every Zoom participant whose name holds the PIN as a whole 3-8 digit number (`MukanaNames.PinTokens`, the one
  PIN tokenizer in the app).
- Several sources for one PIN all count: on air if any one is.
- A Mukana panelist PIN with nobody in the meeting is not `known` (the page says NOT FOUND) and Settings shows
  "Not in meeting".

What counts as "in the picture" is the core's `RenderedProgramSources::isVideo` rule: participant video, screen share and
media video with non-zero opacity. Fade to black keeps red.

**On air only when Program shows it (fix round 1, spec ruling 2026-12-13).** From the Take press until the delivered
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
`tally: fact received rev=N at=<QPC ms> previewRev=M via=<fact|snapshot|hold|none> status=… program=… preview=… known=… publishAt=<QPC ms>`
line per published change (never per 2 s heartbeat; PINs only, never names). `at` is when the input change that caused the
publish reached `ProgramTallyInput` (`TallyInputChange`, Stopwatch = QueryPerformanceCounter); a publish the input did not cause
(core, meeting, directory or settings change) reads `via=none` with `at` = `publishAt`. The line is written after the service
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
  wire status last handed to the page: `live | no-core | no-meeting | off`. The lists are the PINs last handed to the
  publisher. The control API is loopback only, so PINs there are fine; names are never in it.

`COREVIDEO_TALLY_BASE_URL` overrides the base address for local `wrangler dev` QA only (https, or http to localhost).
It is not shown in the UI.

## Latency measurement

The target is 250 ms p95 from the shell receiving the core's change to the page socket receiving the new state.
`scripts/probe-tally.mjs` measures it on one PC: it runs the Worker under `npx wrangler@4.172.1 dev --local` (never login,
deploy or secret put), opens one `/api/watch` socket per PIN, stamps every message with `process.hrtime` (QPC on Windows, the
same clock as the `at=` in `launch.log`; checked: a Node reading falls between two .NET Stopwatch readings), and pairs each
socket colour change with the publish line that caused it. It prints p50 / p95 / max. Not timed here: the core's render tick
to its stdout write, and the network to a real phone (the Worker ran on the same PC).

### Local end-to-end QA

Launch the app on a fresh profile (`COREVIDEO_APP_DATA_DIR` and the other isolation overrides, see the outputs drill) with
`COREVIDEO_ZOOM_ENGINE_PATH` = `corevideo-zoom-engine-fake.exe`, `COREVIDEO_SYNTHETIC_ZOOM_JOIN=1` and
`COREVIDEO_TALLY_BASE_URL=http://127.0.0.1:8787/`. Then `zoom.join` through the control API joins the synthetic meeting
without a Zoom sign-in (`SyntheticZoomJoin`: both variables are required; the real engine always needs sign-in; the
`launch.log` says `zoom-join: SYNTHETIC join`). The fake engine cannot rename people, so PINs come from panelist links:
`mukana-panelist-links.json` in the profile, `{"MeetingId":"<meeting number>","Links":{"1685":"zoom-name:mv1","2201":"zoom-name:mv2"}}`,
the same file the hands panel's Link writes. Run the shell from the publish folder with the core staged beside it
(`scripts/launch-native.ps1` does this): from `bin/x64/Release/…` the shell does not find `native/build-dev` and reports
"No native media core binary found".

### Measured 2026-12-13 (local only, no deploy)

PC: Intel Core i7-14700K, 32 GB, NVIDIA RTX 4090, Windows 11 Home 10.0.26300; Node 24.13.0, wrangler 4.172.1; Release
shell (publish) and Release dev core (D3D11) from branch `feat/tally-page`; fake engine with 3 participants, no churn;
default Take transition (fade, 300 ms). Each run is 40 Takes through the control API: 5 rounds of a clip Take (cue
`interview` = a fresh copy of the synthetic clip + mv2, and Take at once), a plain Take back, a Tiles Take (`five-up`
wall, routed), a Take back, and four plain Takes alternating mv1 (1685) and mv2 (2201); then a core kill and an app kill.

**With the fix (run C, 13:59:53-14:01:38 UTC, core and shell with `PendingTakeTally`):**

| Check | Result |
|---|---|
| Fact-to-push p95 at most 250 ms | **Pass.** n=70 colour changes, p50 9.6 ms, p95 11.4 ms, max 11.8 ms, all via the fact. The shell hop (fact received to `Publish` called) p95 0.07 ms |
| Right colour sequence for both PINs on every Take | **Pass, 40 of 40.** No clear (green) state between Take press and cut on any Take |
| Incoming PIN stays yellow during a cold hold | **Pass.** 2 real holds (Takes 1 and 9: `takeTransition.status = warming`, the clip in `coldSourceIds`), released 194 and 134 ms after the press; 2201 stayed yellow until the cut, then red. The other 3 clip Takes armed no hold (the clip was ready at the press) and also went straight yellow to red |
| Tiles Takes | **Pass, 5 of 5.** 2201 yellow to red with nothing between; 1685 stayed red |
| Killing the core gives `no-core` within one publish | **Pass.** The first publish after the kill was `no-core` (266 ms after `taskkill`), no `live` publish in between; both sockets showed `no-core` at 275 ms. Back to `live` 1.33 s after the kill |
| Killing the app gives `stale` within 5 s | **Pass.** Both sockets showed `stale` 4.96 s after `taskkill /F` of the shell |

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
`services/tally/*.test.mjs` (root vitest); `scripts/tests/probe-tally.test.mjs` (`npm run test:scripts`).
Native (`corevideo-native-tests`, `MediaCoreCommand.Tally*`): `TallyIncomingStaysPreviewWhileTheProgramBufferDelivers`
(a test compositor delivering 3 frames late, the live defect), `...ThroughAFade`, `...OnACut`, `...IntoATilesWall`,
`TallyColdHoldKeepsTheIncomingSourceOnPreviewUntilTheCut`, `TallyCutAwayIsNeverHiddenByAPendingTake`,
`TallyPreviewRevisionOnlyMovesForwardAndTheSnapshotCarriesTheSameBus`; shell:
`ProgramTallyInputTests.SnapshotBackstopUsesTheTallyPreviewBusWhenTheCoreSendsIt`,
`NativeMediaCoreStateMapperTests.MapperFillsTheTallyPreviewBus`.
