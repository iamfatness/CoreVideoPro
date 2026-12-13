# Panelist tally page (#1426)

A panelist keeps `https://tally.iamfatness.us/<show>/` open on a phone, tablet or second screen. The whole screen is
red (ON AIR) when any source carrying their panelist number is on Program, yellow (GET READY) when one is on Preview,
and green (OFF AIR) otherwise. Unknown states are striped grey with words, never a tally colour.

Spec: `docs/superpowers/specs/2026-12-12-tally-page-design.md` (owner approval and answers in §9). Worker, page,
deploy, secrets and health: `services/tally/README.md`. Windows only in the shell; the Mac publisher is a follow-up.

## The chain, end to end

| Hop | Where | What it does |
|---|---|---|
| 1 | Core render thread, `MediaCore::stageProgramTallyFactIfMoved` | Compares the Program and Preview `RenderedProgramSources::revision()` at the end of each tick. Only when one moved does it build `program-tally-fact` (latest wins) |
| 2 | Core stdout drain (the `zoom-roster-fact` lane) | Writes `{"type":"program-tally-fact","coreEpoch":…,"program":{revision,sceneId,sources},"preview":{…}}` |
| 3 | `MediaCoreSupervisor.ProgramTallyFactReceived` → `IMediaCoreBridge.ProgramTallyFactReceived` | Raised on the stdout reader thread, no UI hop |
| 4 | `ProgramTallyInput` | Per bus, accepts a list only when `(coreEpoch, revision)` is newer. The snapshot (`programFrame` / `previewFrame`, about 250 ms) is the backstop when a fact is dropped. An empty list for the same scene is held up to 500 ms (one failed frame must not flash green) |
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
media video with non-zero opacity. Fade to black keeps red. During a cold-cut hold the incoming people stay yellow.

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
tally is turned off. `launch.log` gets one `tally: status <key>` line per status change, never one per publish.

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

The target is 250 ms p95 from the core queuing the fact to the page changing colour. The hops to time: the fact's stdout
write (media-core.log), the shell POST (`TallyPublisher` reply time), and the page's socket message. The snapshot backstop
alone would be about 250 ms plus the network, so a dropped fact still lands within roughly one poll.

## Tests

`ProgramTallyInputTests`, `TallyPublisherTests` (MediaCore.Tests); `PanelistPinDirectoryTests`,
`PanelistTallyReducerTests`, `PanelistTallyServiceTests`, `TallyPreferencesTests`, `SupportBundleExportTests.SupportBundleRedactsTallyKey`
(WinUI.Tests); `contracts/control.fixtures.json` `tally-enabled-set-*`; `services/tally/*.test.mjs` (root vitest).
