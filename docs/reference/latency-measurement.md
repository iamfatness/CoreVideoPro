# Glass-to-glass latency measurement (#1572)

`scripts/qa/latency-harness.ps1` measures CVP's video latency per frame, in one clock, and reports p50 / p95 /
max for each path. It runs on a fake engine without a meeting (`-DryRunFakeEngine`) or in a live Zoom meeting
(`-JoinUrl`). Release goal: `docs/release-goals/v1.6.0.md` §2.2.

## What it runs

- **Its own headless media core** from `native\build-dev`, driven over the JSON-line pipe (the core's stdin/stdout,
  like `scripts/measure-program-out-latency.mjs`). Never the owner's app, profile, camera registration or Zoom
  sign-in. Everything it writes goes to a new evidence folder (default `D:\CoreVideo-QA\latency\<utc>`): the core's
  stderr log, the delivery trace, the private camera slot, the recordings, the samples and the report.
- **The Program carries its frame number.** `COREVIDEO_QA_PROGRAM_COUNTER=1` paints the Program frame number as 36
  black/white cells in the top and bottom 32 rows of Program (`docs/reference/virtual-camera.md`, "Independent camera
  pixel receiver"). It changes output pixels: QA only, never a show.
- **The camera slot without an OS camera.** `COREVIDEO_QA_VCAM_SHM_ONLY=1` (with `COREVIDEO_VCAM_SHM_DIR`, a private
  folder) makes the Windows camera publisher write its slot exactly as for a show (same layout, seqlock, history,
  correlation sidecar, publish thread) but skips the registration check and `MFCreateVirtualCamera`
  (`native/src/modules/VirtualCameraQaShmOnly.h`). A development core cannot register the camera (the machine
  registration names the installed app), and a test on the owner's PC must not add a camera device. Refused
  without `COREVIDEO_VCAM_SHM_DIR`.
- **The delivery trace** (`COREVIDEO_DELIVERY_TRACE_PATH`, `docs/reference/delivery-trace.md`): Program submitted
  (stage 3) and delivered (stage 5) by Program number in QPC ticks, and every source request (stage 7) with the
  Program number that drew it and the source picture's arrival stamp. `COREVIDEO_DELIVERY_TRACE=1` adds the vcam
  correlation sidecar (Program number and publish stamp of the picture in the slot).
- **Two engines in one meeting.** The main engine joins as "CVP latency main". The Zoom feed (a second engine,
  `docs/reference/zoom-feed.md`) joins the same meeting and sends Program as its camera at 1080p30. The main engine
  receives the feed participant. That participant is **ISO-recorded, never routed to Program or Preview**, so there
  is no mirror loop; its ISO subscription makes the engine write every picture into its ISO ring with the
  engine's capture stamp (`native/zoom-engine/shared/iso-video-ring.h`). One other participant (the first other
  camera, or `-ProgramParticipant <name>`) is on Program.
- **The probe** (`scripts/qa/latency-probe.cs`, compiled by PowerShell) polls the camera slot and the ISO ring on one
  thread, waiting 0.5 ms on a high-resolution timer between polls, and stamps each new picture with
  `QueryPerformanceCounter`. It keeps the two counter rows of each picture (`samples.bin`); it decodes nothing.
- **The judge** (`scripts/qa/latency_judge.py`) decodes the rows with the recording verdict's decoder
  (`recording-pixel-verdict.py` `decode_rows`, native or scaled layout) and joins everything by Program number.

## One clock

Every time is `QueryPerformanceCounter` on this PC. The trace's Program events are raw QPC ticks (the header carries
the frequency); the engine's capture stamps, the trace's source stamps and the sidecar use MSVC
`std::chrono::steady_clock`, which is QPC in 100 ns units; the probe stamps with QPC. The judge refuses a run whose
trace frequency differs from the probe's. No wall clock, no second machine, no calibration.

## The paths

| Report key | From | To | Includes | Excludes |
|---|---|---|---|---|
| `programToVcam` | Program submitted (render thread, trace stage 3) | the picture visible in the camera slot (probe) | Program buffer, NV12 tap, vcam publisher thread, probe poll (see `vcamPublishToVisible`) | Frame Server, the app reading the camera (Zoom, OBS), its display |
| `programBufferHold` | Program submitted | Program buffer scheduled delivery (stage 5) | the buffer's depth (`-ProgramBufferFrames`, 2 or 3) | |
| `zoomArrivalToRender` | a Program source picture's arrival stamp | the first Program frame that draws it (stage 3) | the 60 ms Zoom lip-sync hold (`ZoomPlayoutTiming.h` `kZoomVideoReserve`), frame sync, compose | see the stamp note below |
| `zoomArrivalToVcam` | the same arrival | that Program frame visible in the camera slot | `zoomArrivalToRender` + `programToVcam`, per frame, same run: the CVP-internal total | |
| `zoomRoundTrip` | Program submitted | the main engine's `onRawDataFrameReceived` stamp of the picture carrying that Program number | Program buffer, NV12 tap, Zoom feed writer (30 fps by timestamp), feed engine (A/V aligner, `sendVideoFrame`), live: Zoom encode, network, Zoom cloud, the receiver's jitter buffer and decode | CVP's render of the received picture (the feed participant is not on Program) |
| `arrivalObserveLag`, `vcamPublishToVisible` | the engine / publisher stamp | the probe saw it | the probe's own poll resolution | |

**Arrival stamp for the Program source.** The trace's source stamp is the frame's `captureTimestamp100ns`: the
engine's `onRawDataFrameReceived` stamp when that participant's ISO ring is read, otherwise the core's read of the
engine's latest-picture SHM, at most about 2 ms after the engine wrote it (the same note as `[zoom-latency]`
`ingest->render`, "+<=2ms upstream poll"). The Program guest is not ISO-recorded, so `zoomArrivalToRender` and
`zoomArrivalToVcam` start at the core's read.

**A full guest-camera-to-viewer figure** is the sum of legs measured separately: the sender's camera capture and
encode, Zoom's network and jitter buffer (both inside `zoomRoundTrip` for CVP's own feed), `zoomArrivalToVcam`, and
the viewer app's camera read and display (not measured). The harness never adds medians across paths into one
number.

Each path needs 20 samples or the run fails. A picture seen twice (an unchanged camera slot re-read, a repeated
Zoom picture) is one sample. A picture whose counter does not decode is counted (`undecoded`), never guessed; a
decoded camera picture that disagrees with the sidecar's Program number fails the run.

## Run it

Build the dev core first (`npm run build:native-dev`, Release). Python runs only the judge (no processes), so the
Microsoft Store Python on this PC is fine.

```powershell
# Fake engine, no meeting: proves the pipeline. -LoopbackDelayMs injects a known "network" delay (0..500).
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\qa\latency-harness.ps1 -DryRunFakeEngine
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\qa\latency-harness.ps1 -DryRunFakeEngine -LoopbackDelayMs 100

# Live meeting (the owner's test meeting, full link with pwd):
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\qa\latency-harness.ps1 `
  -JoinUrl 'https://zoom.us/j/<id>?pwd=<pwd>' -ProgramParticipant '<a guest with camera on>'
```

Options: `-Seconds` (default 60, 20..1800), `-WarmupSeconds` (10), `-ProgramBufferFrames` (2 or 3, default 3),
`-FeedName` (the feed's name in the meeting, default "CVP latency feed"), `-Out`, `-BuildDir`, `-Python`.
`python scripts\qa\latency_judge.py <evidence folder>` re-judges a folder. Exit 0 = every path has 20 samples and
the evidence is consistent; 1 = a judged failure (listed under the table); 2 = the run could not be judged.

**Live credentials.** The main engine needs an SDK JWT and a user ZAK; the feed joins as a guest with the same SDK
JWT. They come from the outputs drill's own Zoom sign-in (`D:\CoreVideo-QA\drill-credentials\zoom-oauth.json`,
created once with `scripts\qa\outputs-drill.ps1 -SignInZoom`; `-ZoomCredentialFolder` to move it). When
`COREVIDEO_ZOOM_SDK_JWT` is not already set, the harness re-runs itself through
`scripts\qa\zoom-signed-in-validator --exec`, which refreshes that sign-in in place and puts the JWT and ZAK in the
child's environment only (never a file, never a command line, never the core's environment: the harness sends them
in the join payloads). It never reads the owner's sign-in. A meeting that refuses guests needs the feed's own ZAK in
`COREVIDEO_LATENCY_FEED_USER_ZAK` (`docs/reference/zoom-feed.md`, Feed account).

**Live prerequisites.** The meeting host lets "CVP latency main" record locally (raw video for the ISO ring and the
Program guest). One guest with camera on besides the two CVP engines. The run makes the Zoom feed show the
Program, including the counter rows, to everyone in the meeting.

## The fake engine's loopback

`COREVIDEO_FAKE_FEED_LOOPBACK=<name>` (set by `-DryRunFakeEngine`) turns the two synthetic engines into a synthetic
Zoom cloud (`native/zoom-engine/fake/fake-feed-loopback.h`, tests `FakeFeedLoopbackTest.cpp`): the `--feed` fake
writes every picture its real `feed::Runner` hands to the camera sink into a 16-picture ring stamped at the send;
the main fake adds participant 190 "CVP latency loopback" and emits the newest sent picture that is
`COREVIDEO_FAKE_FEED_LOOPBACK_DELAY_MS` old (0..500) on its producer tick (30 fps), through the same SHM and ISO
ring protocol as every fake participant. So the dry run's `zoomRoundTrip` is CVP's send side + the injected delay
+ up to one 33 ms producer tick, with no encode, network or decode.

## Dry-run results (fake engine, 2026-12-25)

JOHN4090 (i7-14700K, RTX 4090, QPC 10 MHz), main at 18c46fd plus this change, Release dev core, Program 1080p60,
Program buffer 3, the fake Program guest at 1080p60, 60 s measured after 10 s warm-up, Program and ISO recording
running. Every path passed its 20-sample floor; no undecoded picture, no sidecar mismatch, no trace loss.

| Path | `-LoopbackDelayMs 0` p50 / p95 / max (n) | `-LoopbackDelayMs 100` p50 / p95 / max (n) |
|---|---|---|
| Program -> virtual camera | 34.1 / 34.8 / 43.5 ms (3601) | 34.2 / 34.9 / 48.1 ms (3601) |
| of which Program buffer | 33.1 / 33.4 / 34.1 ms | 33.1 / 33.4 / 33.8 ms |
| Zoom arrival -> Program render | 84.8 / 86.5 / 88.2 ms (3600) | 83.2 / 85.2 / 87.3 ms (3600) |
| Zoom arrival -> virtual camera (CVP total) | 118.9 / 120.7 / 125.0 ms (3598) | 117.4 / 119.5 / 130.5 ms (3598) |
| Program -> feed -> loopback -> CVP receive | 63.0 / 64.3 / 65.1 ms (1801) | 165.2 / 182.0 / 183.4 ms (1802) |
| probe poll gap | 1.03 / 1.27 / 10.7 ms | 1.03 / 1.29 / 18.1 ms |
| core `[zoom-latency]` ingest->render tick (cross-check) | median p50 67.2 ms, max p99 75.1 ms | median p50 65.5, max p99 74.4 ms |

What this proves: the counter survives every output path and decodes from the camera slot and the engine's ISO
ring; the joins by Program number work in one clock (the sidecar's Program number agreed with every decoded
picture); an injected 100 ms comes back as +102 ms at p50 (the rest is the main fake's 16.7 ms producer tick); the
Program buffer adds two frame periods (33 ms) at depth 3 between submit and delivery; Program to the camera slot
adds about 1 ms more. `Zoom arrival -> Program render` is one Program frame (about 16.7 ms) above the core's own
`[zoom-latency]` counter because the counter stamps the render tick that takes the frame and the trace stamps the
Program frame's submit; both are reported.

What it does not prove: anything about Zoom. The loopback has no encode, network, Zoom cloud, jitter buffer or
decode, so the dry run's round trip is CVP's send side (Program buffer, NV12 tap, the feed writer's 30 fps and the
feed engine's A/V aligner, about 46 ms beyond the Program buffer here) plus the fake's tick. The Program guest's
arrival stamp is the core's SHM read, not the engine callback. No OS camera, Frame Server or consuming app is in
any number. One machine, one 60 s window per case: not a fleet and not a soak.

The live numbers (real Zoom, release goal §2.2) are owed: run `-JoinUrl` against the owner's test meeting.

## Traps

- Windows PowerShell 5.1 starts a child's stdin writer in the console encoding, which can begin with a UTF-8
  byte-order mark; the core answers that first line "Invalid JSON value". `CoreClient` writes raw UTF-8 bytes,
  starts under a BOM-less input encoding and sends one empty line first.
- `isoSourceIds` wins over `isoParticipantIds` in `set-recording-targets` / `start-program-output`, even when empty:
  send only `isoSourceIds` (`zoom:<id>`).
- The synthetic meeting joins with `meetingNumber`; a bare id in `meetingUrl` fails ("did not include a numeric
  meeting id").
- A Release `corevideo-native.exe` is about 8.2 MB in 2026-12, so size no longer tells Debug from Release; the
  harness refuses a core that imports the debug C runtime.
- The camera slot files keep the production DACL (no delete). The harness gives its `vcam` folder a protected
  current-user FullControl so the evidence folder can be deleted; a folder from an older run needs
  `icacls <folder>\vcam\* /grant %USERNAME%:F` first.
- The trace is finalized only when the core exits on stdin EOF; a killed core leaves an unfinalized trace and the
  judge refuses it.
