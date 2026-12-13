# Smart move: recorded A/B and performance (2026-12-13)

Task 10 of phase C (#1421, Smart move). Bounded runs on one machine. Nothing here
is a soak, and none of it is a release gate verdict.

## What was run, and how

**Harness.** The Release media core driven headless over its stdin JSON-line protocol,
with the synthetic Zoom engine selected by `COREVIDEO_ZOOM_ENGINE_PATH` (nothing
swapped, the real engine untouched). This is the method of
`scripts/qa/zoom-gap-hold-ab.py` and `scripts/qa/media-take-ab.py`. The WinUI shell
was **not** used. The control API has no action that creates a custom scene or a
Q&A row with a typed question, so "Panel" and "Panel + question" were sent as the
core's own `load-scene-graph` / `set-preview-scene` scene graphs (Tiles walls with
explicit members). Takes were `begin-take-transition {mode, durationMs}`, the same
command the shell sends after `transport.transition.set`. The scripts are kept with
the evidence (`smartmove_drive.py`, `framestep.py`, `perfcmp.py`).

**Isolation.** Every core run had its own fresh `COREVIDEO_APP_DATA_DIR` under
`%TEMP%\cvp-smartmove-qa-*`. Nothing touched `%LOCALAPPDATA%\CoreVideoPro`. Before
each launch the harness confirmed that no `CoreVideoPro.WinUI.exe` or
`corevideo-native.exe` was running. Because no shell ran, there is no
`media-core.log`. The core's stderr, which the shell would write to
`media-core.log`, is saved as `<label>.stderr.log`.

**Build.** Branch `feat/smart-move` at `2a01aae9`, built in the `cvp-oh2-pack`
worktree with `cmake --build native\build-dev --config Release --target
corevideo-native corevideo-zoom-engine-fake`.

| Binary | Bytes | SHA-256 |
|---|---|---|
| `corevideo-native.exe` | 4,993,024 | `EEF27C37…11E915E0` |
| `corevideo-zoom-engine-fake.exe` | 257,536 | `79BEEC30…3FE7E66B` |

The core is a Release build: it imports `VCRUNTIME140.dll` and no debug CRT
(`VCRUNTIME140D` / `MSVCP140D`). The CLAUDE.md size figures (8.3 MB Debug, 2.2 MB
Release) date from 2026-09 and no longer apply to today's core. The Debug exe size was
not measured here.

**Hardware.** Intel Core i7-14700K (20 cores, 28 threads), 31.7 GB RAM, NVIDIA GeForce
RTX 4090 (driver 32.0.16.2147; desktop 2560x1440 at 170 Hz). Also attached: a Parsec
virtual display and two DisplayLink USB adapters. ASUS board, Windows 11 Home
10.0.26300. The owner's desk was otherwise idle; other user processes were not
controlled.

**Evidence folder:** `D:\CoreVideo-QA\smart-move-20261213-0206\` (a local folder on this machine, not durable: it is not in the repo or any backup).

**Sample size.** Each mode ran once (n=1) in each comparison below; run-to-run spread was not measured, so differences are single-run readings.

## 1. Recorded A/B (Panel ↔ Panel + question)

Workload: 8 fake participants at 1080p60 (`COREVIDEO_FAKE_NO_CHURN=1`), 1920x1080 at
60 fps output, a 3-frame Program buffer and a Program recording (hardware H.264).
- **Panel:** a Tiles wall, full frame, members 101, 102, 103, 104.
- **Panel + question:** a Tiles wall in the top 2/3 (`h 0.6667`), members 101, 102,
  103 and 105.
- **The question:** a `compact-solid` lower third reading "Q: What does Smart move
  do to the wall?", tied **Only** to Panel + question (`scope: scene`,
  `followScene`), with a 300 ms fade in and a 300 ms fade out. This stands in for the
  Q&A row. The Q&A pack template and the shell's question queue were not used (see
  Unverified).

Sequence, with about 3 s between Takes: Fade 300 there and back, then Smart move
300 there and back, then Smart move 500 there and back.

Recording: `D:\CoreVideo-QA\smart-move-20261213-0206\rec-ab\ab-20261213-020609\Program.mp4`
(19.78 s, 1920x1080, 60 fps, 1,185 video packets, every PTS step exactly 1/60 s).

### Counts (snapshot `takeTransition.smartMove` and the `[take-smart-move]` lines)

```
[take-smart-move] op=sm300-there matched=4 in=1 out=1 faded=0 stayed=0 clearMs=0 T=300
[take-smart-move] op=sm300-back matched=4 in=1 out=1 faded=0 stayed=0 clearMs=300 T=300
[take-smart-move] op=sm500-there matched=4 in=1 out=1 faded=0 stayed=0 clearMs=0 T=500
[take-smart-move] op=sm500-back matched=4 in=1 out=1 faded=0 stayed=0 clearMs=300 T=500
```

The final snapshot agrees: `smartMove {matched 4, slidIn 1, slidOut 1, faded 0,
stayed 0, clearMs 300}`, phase `settled`. The brief expected `matched 3`. The fourth
match is the wall background (`tiles-bg:`), which take-tracing.md defines as one
reserved Move identity. The three people match as expected, one person slides out and
one slides in. The two Fade Takes logged no `[take-smart-move]` line, which is
correct. `clearMs` is 300 exactly when the tied question had to leave (the "back"
Takes) and 0 when nothing was leaving.

### The question enters after Settle and leaves before the move back (frame-stepped)

`framestep.py` measures every recorded frame in three regions: the question's text
line, a bottom-right patch (a tile in Panel, empty background in Panel + question)
and a top-left patch on tile 1. Frame numbers are recording frames at 60 fps.

| Take | Wall moves (frames) | Question | Verdict |
|---|---|---|---|
| Fade 300 there | f100–f119, a cross-fade | fades in **during** the cross-fade (f100–f120) | Fade behaviour, no gate (expected) |
| Fade 300 back | f281–f299 | fades out during the cross-fade | expected |
| Smart move 300 there | f465–f481 (17 frames) | first question pixel at **f482**, full at f499 | **Pass**: no question pixel in any moving frame |
| Smart move 300 back | f663 onward | fades out f645–f661, gone at **f662** | **Pass**: gone one frame before the tiles first move |
| Smart move 500 there | f828–f855 (28 frames) | first question pixel at **f856** | **Pass** |
| Smart move 500 back | f1026 onward | fades out f1007–f1023, gone at **f1024** | **Pass**: gone 2 frames before the first move |

Snapshot timeline (50 ms poll): during each "there" move the row reads
`awaiting-composition` with `entranceHeld: true` and
`graphics.sceneTies.entrancesHeld: true`. It reads `entering` at the first
`settled` poll. On each "back" Take the phase is `clearing` while the row is
`exiting`, then `moving`. No watchdog line and no clear-cap line was logged.

### Delivery during the A/B

From the recording's start to its end: `programBuffer` underruns 0, deadline misses
0, gpuNotReady 0, overflows 0, outputSequenceGaps 0. Render work per slot: mean 441 µs,
p95 ≤ 599 µs, p99 ≤ 727 µs, over 1,088 slots. The render worker's own
`deadlineMisses` counter reads **1** for the whole process. It happened at t≈3.3 s,
while the scenes and the graphic were being loaded, before the recording and before
any Take. It did not move during the recorded window. The Program buffer absorbed it
(0 underruns, 0 output deadline misses), which CLAUDE.md classes as a diagnostic, not
an output failure. It is recorded here so that it is not silently dropped.

## 2. Performance: Smart move vs Fade

Workload: 17 fake participants at 1080p60. A 16-member wall pair: wall A is full
frame with members 101–116, and wall B is the top 2/3 with members 102–117. Every
Take therefore matches 15 people plus the wall background (`matched=16`), and one
person slides out or in. A Take ran every 2 s for 300 s at 1920x1080 60 fps with
Program recording on, a 3-frame buffer and snapshot polls every 50 ms. The same
harness ran with Fade (300 ms) and with Smart move (500 ms, the default). Each mode
ran in its own fresh core process, one after the other, with nothing else changed.

**Instrument.** The brief names `perf.log`, but `perf.log` is written by the shell
and holds only Zoom transport samples, not render work. Render work comes from the
core's own `realtimeEvidence.render`: `workTotalNs / completedSlots` for the mean, and
the `workDistribution` histogram (`COREVIDEO_QA_RENDER_WORK_DISTRIBUTION=1`, 1 µs
buckets) for the quantiles. Both are differenced between the snapshot taken after
the recording started and the final snapshot. This is **CPU time on the render
thread per slot**. GPU execution time is not measured (`gpuCompletionVerified: false`).

| Run | Takes | Slots | Mean µs | p50 µs | p95 µs | p99 µs | Buffer underruns | Output deadline misses | Recording |
|---|---|---|---|---|---|---|---|---|---|
| 1080p60 Fade, 300 s | 149 | 18,001 | 690.1 | ≤666 | ≤973 | ≤1162 | 0 | 0 | 18,100 frames, every step 1/60 s |
| 1080p60 Smart move 500, 300 s | 149 | 18,003 | 678.3 | ≤667 | ≤894 | ≤1082 | 0 | 0 | 18,102 frames, every step 1/60 s |
| **Smart move vs Fade** | | | **−1.7 %** | +0.2 % | **−8.1 %** | −6.9 % | | | |

**Result: within the spec §5.8 budget (within 10 % of Fade).** Smart move's render
work is no higher than Fade's on this machine. The p95 difference is within the
run-to-run spread of a 5-minute run, so read it as "the same", not "cheaper".
- **Delivery, 1080p60:** both runs had 0 underruns, 0 output deadline misses, 0
  gpuNotReady, 0 overflows and 0 output sequence gaps in the measured window. The
  render worker skipped no slots and missed no deadlines in that window. Over the
  whole Smart move process the render worker's `deadlineMisses` reads 6. All 6
  happened at t≈3.3–3.4 s, while the 16-source wall was loading, before the
  recording and before the first Take. The Program buffer absorbed them (0
  underruns). The Fade process had 0.
- All 149 Smart move Takes logged a `[take-smart-move]` line: 75 with `matched=16
  in=0 out=1` and 74 with `matched=16 in=1 out=0`, all with `clearMs=0 T=500`. There
  was no watchdog line and no clear-cap line in any run.

**4K: not verified.** The 4K runs sent `set-output-profile 3840x2160` as their first
command. Both 4K recordings came out at **1920x1080**, and the encoder workload in
their manifests reads `h264 1920x1080@60`. The Program canvas had already been sized
when the core's render worker started (`prepareProgramBuffer` at worker start), so
those runs almost certainly rendered at 1080p. Their numbers are therefore not 4K
evidence, and this record makes no claim about Smart move at 4K. For the record:
Smart move vs Fade was mean +0.8 % and p95 −3.7 %. The **Program buffer had 3
underruns (Fade run) and 2 underruns (Smart move run)**, all before t≈3.2 s, before
any Take and before the recording. The 1080p runs, which sent the same command with
an unchanged size, had none. The likely cause is changing the output profile on a
running core. That is not proven here. It is unrelated to Smart move, and it needs its
own issue (CLAUDE.md: any underrun fails acceptance for the configuration that
produced it).

Recordings:
- `D:\CoreVideo-QA\smart-move-20261213-0206\rec-perf1080-fade\perf1080-fade-20261213-020806\Program.mp4`
- `D:\CoreVideo-QA\smart-move-20261213-0206\rec-perf1080-sm\perf1080-sm-20261213-021322\Program.mp4`
- `D:\CoreVideo-QA\smart-move-20261213-0206\rec-perf4k-fade\perf4k-fade-20261213-021838\Program.mp4` (1080p, see above)
- `D:\CoreVideo-QA\smart-move-20261213-0206\rec-perf4k-sm\perf4k-sm-20261213-021955\Program.mp4` (1080p, see above)

Per-run snapshot slices (`<label>.jsonl`), core stderr (`<label>.stderr.log`) and
summaries (`<label>.summary.json`) are in the same folder.

## Verified / unverified

**Verified on this machine, in these bounded runs (about 20 s of A/B, 2 x 5 min at 1080p60):**
- Smart move counts. A/B: `matched 4` (3 people plus the wall background), `slidIn 1`,
  `slidOut 1`. Perf pair: `matched 16`. Each also appears in the snapshot and in a
  `[take-smart-move]` line, one per Take.
- Clear: `clearMs = 300` (the tied question's fade out) on the way back, 0 on the way
  there.
- Frame-stepped recording: in all four Smart move Takes, the tied question first
  draws on the frame after the last moving frame and is fully gone before the first
  moving frame back. With Fade it cross-fades with the scene, as before.
- Render work: Smart move within 10 % of Fade at 1080p60 (mean −1.7 %, p95 −8.1 %; one
  run per mode, spread not measured).
- Delivery at 1080p60 in the measured windows: 0 underruns, 0 output deadline
  misses. The render worker's own `deadlineMisses` counter was not zero over the whole
  processes (1 in the A/B, 6 in the Smart move perf run); all happened while scenes were
  loading, before any Take or recording (see sections 1 and 2). Recordings have continuous 60 fps timestamps.

**Unverified:**
- **4K** (see section 2): the runs did not render at 4K, so there is no 4K evidence.
  The underruns seen at the profile change need their own issue.
- **The WinUI shell end to end.** No Release shell was built or launched. That covers
  the Take picker, `transport.transition.set` over the HTTP control API at
  127.0.0.1:8011, the shell writing scenes, and the shell's `media-core.log`. The
  control API cannot create custom scenes or Q&A rows. Driving the core directly
  avoided UI Automation and fit the time box. The core received the same
  `begin-take-transition {mode, durationMs}` that the shell sends. Task 7's unit
  tests cover the control mapping.
- **The real Q&A row.** The question was a `compact-solid` lower third with a fixed
  text, tied Only to Panel + question. The shell's local question queue, the Q&A
  pack template and "Next" were not exercised.
- **The real Zoom engine and a real meeting.** Only the fake engine was used. The real
  engine was not swapped or touched.
- **ISO recordings, virtual camera and stream outputs.** Only the Program recording was
  examined. Audio continuity across Takes was not measured.
- **Per-frame re-match cost after a mid-move roster change.** Fake-engine roster churn
  was off (`COREVIDEO_FAKE_NO_CHURN=1`).
- **GPU time.** Render work above is render-thread CPU time. GPU execution and
  presentation were not measured, and the Studio monitor cells were not judged.
- **Duration.** These are minutes-long bounded runs on one machine, not a soak. They
  establish nothing about longer shows or other hardware.
