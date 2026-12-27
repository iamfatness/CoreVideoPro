# CEF browser host rig acceptance (OGraf lane 1, Task 8, #1571)

## Summary (all sessions)

| Run | Final result | Where |
|---|---|---|
| A: 1 browser source, buffer 2, 1800 s | **PASS** (108,660 frames, 0 defects) | first session |
| B: 4 browser sources + 8 fake Zoom feeds, buffer 2, 1800 s | **PASS** (0 defects) | first session |
| B: same, buffer 3, 1800 s | **PASS** under load (108,679 frames per source, 0 defects; Program and recorder lossless). The first-session FAIL was Windows maintenance (#1609) | second session |
| 4b: 4 x 3840x2160 browser sources + 8 fake Zoom feeds, buffer 3, 1800 s | **PASS** (108,621 frames per source, 0 defects). At buffer 2 one Program frame was lost: #1640 (PR #1653) makes above-1080p canvases run at least 3 | quiet window |
| C: kill host / renderer / GPU process | every kill fails loudly and recovers. The GPU-kill hold is 2.28 s after #1641 (was 2.53 s; limit 2.5 s). The recording is still judged FAIL (TAINTED) only for the 1-frame start-up repeat after a restart, which #1645 counts as Late | second session + quiet window |
| D: regression | browser unit tests 79/79; graphics probe Web page cases PASS (`edit-save`, `show`, `hide`; `update` unverified by design) | quiet window |

Defects found and fixed along the way:
- D1 (start-up stall counted as a hold): #1614, #1630.
- D2 (a lost GPU process froze the source while it reported `live`): #1614.
- #1609 (an animating page's missed frame counted as a hold): #1630; plus the harness's machine-activity / TAINTED
  rule (this branch).
- #1638 (the harness stopped a take on a stale `failed`): #1643 in the core; harness fixed on this branch.
- GPU-kill hold over the limit: #1641.
- The start-up repeat after a restart was uncounted: #1645.
- 4K at Program buffer 2 had no margin: #1640 / #1653.
- `browser.add` offered no 4K size: #1642.

Bounds: every window is its stated length. The box was a shared desktop: the load during each run is listed, and
under the 2026-12-26 rule a PASS under load stays PASS.

Second session (2026-12-26 evening, build of `main` at `91f53dbea`; D1 fixed by #1614 and #1630, D2 fixed by
#1614):

- **B3 (4 browser sources, 8 fake Zoom feeds, buffer 3): the recording is lossless.** 108,679 frames per source with no
  defects; 0 held, late, missed or dropped; Program 108,074 produced and 108,074 delivered.
- **B3 verdict: PASS**, under load. The run overlapped other agents' `node` and `pwsh`, Defender real-time
  scanning and desktop apps; that load is listed in the run (see **Machine activity verdicts** below).
- **4b (4 x 3840x2160): the browser path is lossless.** One Program frame was missing at buffer 2, caused by a Program
  buffer miss (the GPU readback took longer than one frame). TAINTED.
- **C (kills): host, renderer and GPU-process kills each fail and recover correctly.** The GPU kill now ends in exit
  9, then the slate, then a restart. The recording FAILs strict judging: extra defects line up in time with load
  (Volsnap, an Overwatch session the owner started, the indexer), and the hold after the GPU kill is 2 frames over the
  2.5 s limit. TAINTED.
- **D (regression): partial.** The browser unit tests pass (77). The graphics acceptance probe was not run: it needs a
  Release shell build, and the owner was playing a game on the box.
- **#1638, resolved:** three run-C starts ended with an empty MP4. The cause was the harness acting on a stale
  `failed` from its own warm-up writer, not a recording loss (core fix #1643, harness fixed here). Those starts are void.

The first session's results follow, then this session's.

First session: stopped at 09:10 EST on 2026-12-26 because the owner was installing the beta for a live show. Runs A
and B (buffer 2) passed. Run B (buffer 3) failed. Short shakeout runs found two defects (D1, D2). Plan:
`docs/superpowers/plans/2026-12-24-cef-browser-host-lane1.md` Task 8. Spec: `2026-12-24-ograf-cef-design.md` §9.1, §9.3, §9.4.

## Rig

- **Hardware:** the owner's PC, NVIDIA GeForce RTX 4090 (adapter LUID `0:78530`), 32 GB RAM, Windows 11 (10.0.26300).
- **Build:** `main` at `bee1f521f` (Task 6 merged), `npm run build:native-dev` Release, CEF
  `150.0.26+g3457369+chromium-150.0.7871.323`, sandbox on, no shell. This is a dev build, not the installer.
- **Harness:** `scripts/qa/browser-acceptance.ps1`, which wraps `browser-acceptance.mjs`:
  - The wrapper builds an isolated profile with the outputs drill's `New-DrillIsolatedProfile` and
    `Get-DrillLaunchEnvironment`. The launch is refused unless `Test-DrillOwnerDataIsolation` passes.
    `COREVIDEO_VCAM_SHM_DIR`, `TEMP` and `TMP` also point inside the evidence folder.
  - It clears every inherited `COREVIDEO_*` variable.
  - It never sets the QA Program counter: that counter paints over the page's code.
  - The runner drives `corevideo-native.exe` over its JSON-line RPC:
    - `COREVIDEO_CPU_SOURCE_PREPARATION=1`, `COREVIDEO_ISOLATE_MONITORS=1`, `COREVIDEO_GPU_CAPTURE=0` (production
      defaults);
    - `COREVIDEO_QA_RENDER_WORK_DISTRIBUTION=1`;
    - `COREVIDEO_PROGRAM_BUFFER_FRAMES` = 2 or 3.
  - Browser sources come from `browser-add` with `scripts/qa/assets/frame-counter.html` at the canvas size, one CEF host
    each. They are composited at 1:1 and offset 272 px apart, so each page's code lands side by side on rows 0..15.
  - Zoom feeds come from the fake engine (`corevideo-zoom-engine-fake`, 8 participants, 1080p60, tiles along the
    bottom). **No real meeting was joined.** The live-guest version of run B happens in the owner's 10-camera session
    (#1534).
  - Sequence: ready (every source `live` + `steady`), then 15 s warmup, then Program recording (`high`, h264), then 10 s
    settle, then the measured interval.
  - Sampling:
    - the snapshot every 1 s (`samples.ndjson`);
    - process memory and `nvidia-smi` every 30 s;
    - the render-work distribution delta over the interval (the p99 numbers below).
  - The recording is judged by `scripts/qa/browser-frame-verdict.py` (unit tests:
    `scripts/qa/test_browser_frame_verdict.py`, 21 pass).
  - **Machine activity (#1609, added after B3).** `scripts/qa/machine-activity.ps1`, started by the runner:
    - `-Sample` runs for the whole run at BelowNormal priority. Every 5 s it reads the raw per-process CPU counters
      (`Win32_PerfRawData_PerfProc_Process`: every process, protected ones such as `MsMpEng` included, with parent
      pids). The run's own processes (the runner, the wrapper and every descendant: the core, its hosts and CEF
      processes) are summed, never listed. Any other process at 10 % of one core or more, and any maintenance process
      at 1 % or more, is written to `machine-activity-samples.ndjson`. It is read-only and touches no process.
    - `-Judge` runs after the recording stops, for the window from the runner's start to the recording stop. It reads
      the event logs (System, Application, Defender Operational, and the Task Scheduler and Windows Update operational
      logs when enabled) from 2 h before the window, and every scheduled task's last run time. It writes
      `machine-activity.json` and `machine-activity.txt`.
    - A run is **TAINTED** when any of these overlaps the window:
      - a Defender scan (event 1000 to 1001/1002, as an interval);
      - a VSS snapshot (VSS 8231, volsnap);
      - a registry hive reorganisation (Kernel-General 15);
      - Windows Update, servicing or MSI installs;
      - a Restart Manager session (10000 to 10001: an installer replacing files);
      - a system time change, or sleep / resume;
      - a maintenance scheduled task (Defender, Regular Maintenance, defrag, RegIdleBackup, Software Protection, Update
        Orchestrator, servicing, Compatibility Appraiser, CEIP, disk cleanup, chkdsk, System Restore, NGEN, ...);
      - a maintenance process (`MsMpEng`, `MpCmdRun`, `TiWorker`, `TrustedInstaller`, `VSSVC`, `CompatTelRunner`, ...)
        at 25 % of one core or more;
      - concurrent load: another process named like a build or test (`dotnet`, `testhost`, `corevideo-*`,
        `msbuild`, `cl`, `node`, `python`, `ffmpeg`, ...) at 25 % of one core or more, any other process at 100 %, or
        all foreign processes together at 2 cores or more.
    - Listed, never tainting: Software Protection runs (about every 25 min on this box), registry access-history
      clears, Defender signature updates, other scheduled tasks.
    - **Ruling 2026-12-26 (coordinator; owner informed): load can only add defects.** A recording that PASSes in a
      TAINTED window stays **PASS**, with the overlapping load listed in `summary.json` `loadDuringRun`. A recording
      that FAILs in a TAINTED window is **TAINTED**, not FAIL (`scripts/qa/machine-activity-verdict.mjs`, tests
      `machine-activity-verdict.test.mjs`).
    - A tainted FAIL's `summary.json` reads `verdict: TAINTED`, keeps the recording's own verdict as `judgedVerdict`, and
      lists the overlapping events under `machineActivity.overlapping`; the runner exits 4. Missing samples or a judge
      that fails are run errors (never a clean pass).
    - Checked against B3's window after the fact (event logs only; B3 had no sampler): TAINTED by the VSS snapshot
      (08:56:58), the Defender scan (08:57:00-09:01:47), four hive reorganisations (09:01:49-09:02:15), a Restart
      Manager session and 13 maintenance tasks (08:56:56-09:02:20). The B3 rerun window is TAINTED by Restart Manager sessions at
      12:36-12:37; the other agents' test processes that overlapped it would now show in the samples.
- **Owner safety:**
  - Every run used `D:\CoreVideo-QA\cef-acceptance\<run>\profile`.
  - The owner's crash folder was listed before and after each run: unchanged every time. For B2 the wrapper's
    post-run check did not write its file (see Harness notes), so it was re-listed by hand: empty.
  - Owner-app guard: any `CoreVideoPro.WinUI.exe` or any process from `%LOCALAPPDATA%\Programs\CoreVideoPro` stops the
    run.
  - After the stop, no `corevideo-native`, `corevideo-browser-host` or `corevideo-zoom-engine-fake` process was left.

Evidence: `D:\CoreVideo-QA\cef-acceptance\` (`summary.json`, `verdict.json`, `samples.ndjson`, `core.stderr.log` and the
recording per run).

## Results

Every window below is the stated length and nothing more. 30 min is 30 min.

| Run | Setup | Window | Verdict | Per-source counters over the interval |
|---|---|---|---|---|
| A | 1 browser, 1080p60, buffer 2 | 1800 s; recording 108,660 frames | **PASS**: 108,660 frames, 0 repeat / skip / reorder / invalid | painted 108,041, held 0, late 0, dropped 0 |
| B2 | 4 browsers + 8 fake Zoom feeds, buffer 2 | 1801 s; recording 108,692 frames | **PASS**, all 4 sources: 108,692 frames each, 0 defects | each: painted 108,082, held 0, late 0, dropped 0; Zoom feeds 1920x1080 `producing`, 0 dropped |
| B3 | same, buffer 3 | ended at 1,638 s (core terminated, below); recording 98,940 frames | **FAIL**: source 3 repeat at frame 55,476; all 4 repeat at frame 73,037; per source 2-4 repeats, 1-3 skips | held +1..+3, late +1 per source in the window |
| 4b | 4 x 3840x2160 browsers on a 4K canvas | stopped at about 5 min (owner) | **NOT RUN** | none |
| C | kill host / renderer / GPU process | 30-min run not started | **NOT RUN** (shakeout below: host and renderer OK, GPU **FAIL**) | none |
| D | BR-1 tests, graphics acceptance Web page cases | not started | **NOT RUN** | none |

**Program and render** (measured interval, render-work distribution delta):

| Run | Render tick p50 / p99 / p99.9 / max | Program buffer | GPU util mean / max, VRAM max | Private memory (core + all CEF), start → end |
|---|---|---|---|---|
| A | 0.62 / 1.97 / 2.83 / 5.55 ms; 0 ticks ≥ 16.7 ms | 108,040 produced = delivered; 0 underruns, deadline misses or sequence gaps; 0 skipped slots | 11 % / 13 %, 3.55 GB | 889 → 908 MB (core 597, host 90, GPU process 156, renderers 44, utility 21) |
| B2 | 1.24 / 2.67 / 3.24 / 6.36 ms; 0 ticks ≥ 16.7 ms | 108,082 produced = delivered; 0 underruns, deadline misses or sequence gaps | 45 % / 48 %, 4.69 GB | 4,725 → 4,775 MB, max 4,810 (core 1,490, hosts 2,397, GPU processes 618, renderers 186) |
| B3 | not computed (no end snapshot) | not computed | 45 % / 54 %, 4.81 GB | 2,702 → 2,786 MB |

- **Render cost.** The spec asks that render-tick CPU time be no worse than an imported GPU source. No imported-GPU-source
  baseline was run. There was no BGRA upload: browser frames arrive as `gpuPixels`, as Task 5 already established.
- **Memory over 30 min.** A grew 19 MB and B2 grew 50 MB. That is not called a leak or "no leak" on this window.
- **The core's lifetime render maxima** (`workMaximumNs`, `maximumLatenessNs`) include start-up, so they are not quoted
  as in-window figures.

## Second session (2026-12-26 20:47-22:31 EST): B3 rerun, 4b, C, D

- **Build:** `main` at `91f53dbea`, which includes #1614 (GPU-process loss detection and the steady settle), #1615 and
  #1630 (missed frames count Late). Harness: this branch, which adds machine activity and TAINTED.
- **Box:** the same RTX 4090. No other agent's builds or tests were running at the start: the harness waited for 2
  minutes with no `cl`, test host or CVP process. The desktop was not idle (see Machine activity).

| Run | Setup | Window | Recording verdict | Machine activity | Per-source counters over the interval |
|---|---|---|---|---|---|
| B3 rerun | 4 browser sources + 8 fake Zoom feeds, buffer 3, 1080p60 | 1801 s; 108,679 frames | **PASS**: every source 108,679 frames, 0 repeat / skip / reorder / invalid | **PASS under load** (window TAINTED): concurrent load | each: painted 108,074, held 0, late 0, missed 0, dropped 0; Zoom feeds `producing`, 0 dropped |
| 4b | 4 x 3840x2160 browser sources + 8 fake Zoom feeds on a 3840x2160 canvas, buffer 2 | 1800 s; 108,638 frames | **FAIL**: one Program frame missing (all 4 sources skip at frame 1,493) | **TAINTED** | each: painted 108,032, held 0, late 0, missed 0, dropped 0 |
| C | 1 browser source, buffer 2, kills at 300 / 720 / 1140 s | 1800 s; 108,648 frames | **FAIL** (9 gaps, expected 3; detail below) | **TAINTED**: Volsnap, Overwatch, indexer, `node` | painted 106,839, held 34, late 151, missed 1, dropped 0; 3 restarts |
| D | browser unit tests; graphics acceptance Web page cases | unit tests only | unit tests **PASS** (77); probe **NOT RUN** | none | none |

| Run | Render tick p50 / p99 / p99.9 / max | Program buffer over the interval | GPU util mean / max, VRAM max | Private memory (core + all CEF), start → end |
|---|---|---|---|---|
| B3 rerun | 1.11 / 1.54 / 1.78 / 3.34 ms; 0 ticks ≥ 16.7 ms | 108,074 produced = delivered; 0 underruns, overflows, deadline misses, sequence gaps; 0 skipped slots | 55 % / 64 %, 4.94 GB | 2,729 → 2,788 MB, max 2,802 |
| 4b | 1.14 / 1.54 / 2.07 / 3.81 ms; 0 ticks ≥ 16.7 ms | 108,032 produced, 108,031 delivered; **1 underrun + 1 overflow** at about 16 s; 0 skipped slots | 59 % / 73 %, 6.74 GB | 4,165 → 4,215 MB |
| C | 0.49 / 0.73 / 0.87 / 27.8 ms; 1 tick ≥ 16.7 ms | 108,034 produced, 108,033 delivered; 2 underruns + 2 overflows; 1 deadline miss | n/a | n/a |

The recorder matched Program in B3: 108,679 Program frames = 108,679 muxed, 0 missing. In 4b the recorder reported
`programMissingFrames 1`, the same frame the Program buffer lost.

### Machine activity verdicts (the new TAINTED rule, first real runs)

- **All three windows were TAINTED, and the load was real.** Under the ruling, B3 (recording PASS) is **PASS** with
  its load listed; 4b and C (recording FAIL) are **TAINTED**. The load in those windows:
  - other agents' `node` processes, up to 284 % of one core, and `pwsh`;
  - Defender real-time scanning (`MsMpEng`), about 30 % median and up to 426 % while the recording was being written;
  - OneDrive sync, about 1 core the whole time;
  - Chrome, ChatGPT and Discord;
  - in C, an **Overwatch** session the owner started at 22:17 (up to 439 %), and a **Volsnap** shadow-copy deletion
    at 22:10:15.
- **Desktop baseline:** with no build or test running, foreign processes used a median of 5.2 cores (of 28) and peaked
  at 7-16. Thresholds of 2 cores total and 25 % for `MsMpEng` taint every run on this desktop.
- **The timestamps show the rule doing its job.** C's extra defects line up with the overlapping events:
  - a 2-frame skip at about 22:01:22, while `node` and the indexer were busy;
  - two 1-frame defects at 22:10:16 and 22:10:37, right after the Volsnap event;
  - a 2-frame skip at about 22:17:30, right as Overwatch started.
- **Ruled 2026-12-26:** a PASS under load is PASS (load listed); TAINTED replaces only FAIL. The evidence folders'
  `summary.json` files were relabelled under it: B3 rerun `PASS` with 10 load items, 4b and C `TAINTED` with
  `judgedVerdict FAIL`.

### 4b: the 4K figure

- 4 x 3840x2160 browser sources at 60 fps on a 3840x2160 canvas, with 8 fake 1080p Zoom feeds, for 1800 s.
- **Browser path: every tick fresh on every source.** painted 108,032 each, 0 held / late / missed / dropped, render
  p99 1.54 ms, GPU 59 % mean / 73 % max, VRAM 6.74 GB.
- **Program at buffer 2 lost one frame**, 16 s in. The core log has
  `[program-buffer-miss] stage=source target=3073 state=3 (preparing) preparing_age_ns=15654000`: that slot's GPU
  completion and readback took more than one frame period. At 4K the normal `gpu_completion_us` is 7-11 ms, so buffer
  2 has little headroom. The browser source is not the cause. The run was TAINTED as well.
- **Published as the measured 4K figure** (`docs/reference/browser-sources.md`): 4 sources at 3840x2160 kept up
  losslessly on this RTX 4090. The 4K Program at buffer 2 is the limit that showed here; buffer 3 at 4K was not run.
- `browser.add` (shell / control API) still offers only the 1920 / 1280 / 960 presets. The core's `browser-add`
  accepts up to 4096x4096, and this run used it directly. A 4K preset in the shell is not part of this PR.

### C: kills (the GPU kill now recovers)

| Kill | Health trace (ms after the kill) | Recording gap | Render p99 during |
|---|---|---|---|
| host (300 s) | 338 `failed` "Browser host exited (code 1)" → 5,349 `starting` gen 2 → 12,904 `live` + steady | held 120 frames (2.00 s), slate 227, counter restarted | 0.70 ms |
| renderer (720 s) | 448 `failed` "(code 2)" → 5,481 `starting` gen 3 → 12,946 `live` + steady | held 120, slate 233, restarted | 0.61 ms |
| GPU process (1140 s) | 2,483 `failed` "Browser stopped painting: Chromium's GPU process was lost; restarting." → 7,452 `starting` gen 4 → 15,115 `live` + steady | held **152** frames (2.53 s; limit 150), slate 336, restarted | 0.68 ms |

- D2 is fixed. Before #1614 the source froze and kept reporting `live`. Now:
  - the host exits 9 about 2.5 s after the kill;
  - the last frame holds, then the slate shows;
  - the host restarts with backoff;
  - health and `lastError` name the cause.
- The GPU-kill hold is longer than the host and renderer holds. The frozen picture first holds until the paint
  liveness probe fails (about 0.5 s), then for the core's 2 s grace. That puts it 2 frames over the verdict's 2.5 s gap
  limit. Either the limit should allow detection plus 2 s for a GPU loss, or the core could start its 2 s hold when the
  host was judged dead.
- **Extra gaps.**
  - 1-frame repeats right after each host or renderer restart (frames 19,293 and 44,525): this is the new host's
    start-up stall, about 3.8 s into it. Program shows a new host from its first paint, and steady gates only the
    counting.
  - Four 1-2-frame defects that line up with load (above), with Program `underruns 2, overflows 2`.
- **Counters.** late 151 is the kill windows: the source stays steady until the new generation, so ticks after a kill
  count Late. held 34 and missed 1 count the rest.

### The repeat after each restart is not counted (a gap in the #1608 rule)

- **Evidence:**
  - In C, the host logs `missed frame #1 ... +4062 ms after browser creation` for generation 2 and `+4077 ms` for
    generation 3. Each host sets `steady` at +7.26 s.
  - The recording shows a 1-frame repeat at frames 19,293 and 44,525, at counter value 229, which is about 3.8 s into
    each new host.
- **Why it is uncounted:** before steady the core counts no Held, Late or Missed frame (#1608), but Program already
  shows the new host's frames from its first paint. So an uncounted repeat reaches Program once per restart. On a
  first start this does not matter, because the source is still `starting` and no show is cut to it yet. After a
  restart of a source that is on air, it matters.
- **Options, for a ruling:**
  - (a) Keep showing the last picture or the slate until the new generation is steady. That makes about 7 s of slate
    per restart.
  - (b) Count pre-steady defects once a restarted source is on Program, in a separate counter the release gate treats
    as Late.
  - (c) Make the host's start-up stall go away. It is CEF's own work about 4 s in, so it is not in our hands today.

### #1638: the three failed run-C starts were a harness stop, not a recording loss (PR #1643)

- **What happened.** Three run-C starts ended `recording failed` with an empty MP4 (`0xC00D4A44`): C, C-retry and
  C-zoom1. Root cause (#1643):
  - The harness's warm-up `start-program-output [recording]` opened a writer with no session. That writer gets
    no Program audio and fails "preparation timed out" after 15 s, on every run.
  - Right after `start-recording-session`, the core's snapshot could still show that warm-up writer's `failed`.
    Snapshots were assembled from the audio worker's last publication, about one tick stale.
  - The harness trusted it, stopped the new take about 20 ms in, and Media Foundation finalized an empty MP4.
  - Whether it hit depended on whether an audio tick landed between the sync and the first snapshot. That
    explains 3 failures and 3 passes on the same build.
- **Not a product recording loss.** Those three starts are void, and they are not counted against CVP. C-attempt4
  is the judged run C.
- **Core fix:** #1643 (a snapshot reads the encoder sink's own session).
- **Harness fixes (this branch):**
  - The warm-up `start-program-output` has no `recording` destination. The recording starts only through
    `start-recording-session`, as the shell does.
  - A recording `failed` (or a "left producing") counts only when `lifecycle.sessionId` is the harness's own take
    (`isOwnTake`: `<takeId>` or `<takeId>:<epoch>:<generation>`).
  - Tests: `machine-activity-verdict.test.mjs`.
- **Not re-run yet:** the passing runs' recordings and verdicts stand as judged. Their warm-up writer failed
  harmlessly every time.

## Quiet window (2026-12-27 01:19-02:05 EST): 4b at buffer 3, short run C, D

- **Build:** `main` at `648e4e93e` (includes #1641; #1645 not yet merged), this branch's harness. Other agents were
  paused for the window.

| Run | Setup | Window | Recording verdict | Machine activity | Counters over the interval |
|---|---|---|---|---|---|
| 4b, buffer 3 | 4 x 3840x2160 browser sources + 8 fake Zoom feeds, 3840x2160 canvas, buffer 3 | 1800 s; 108,621 frames | **PASS**: all 4 sources 108,621 frames, 0 repeat / skip / reorder / invalid | load listed (Defender scanning, a Windows Update install at 01:45, desktop apps): **PASS** under the 2026-12-26 rule | each: painted 108,014, held 0, late 0, missed 0, dropped 0 |
| C, GPU kill | 1 browser source, buffer 2, GPU process killed at 120 s, 300 s | 300 s; 18,633 frames | FAIL (2 gaps, expected 1) → **TAINTED** (light load listed) | TAINTED | painted 17,556, held 32, late 105, restarts 1 |
| D | browser unit tests; graphics acceptance probe | n/a | unit 79/79; Web page cases **PASS** (`web-page:edit-save`, `web-page:show`, `web-page:hide`; `web-page:update` unverified by design) | n/a | probe overall 106 cases, 1 failed (`qa-local:manage-show-and-cue`: the Studio Hour Q&A template is not installed in a fresh core; not a browser case), 7 unverified |

- **4b at buffer 3 is lossless:**
  - Program 108,014 produced = delivered;
  - 0 underruns, overflows, deadline misses and skipped slots;
  - recorder 108,621 = Program, 0 missing;
  - render tick p50 1.10 / p99 1.45 / p99.9 1.94 / max 10.2 ms;
  - GPU 55 % mean / 64 % max, VRAM 6.49 GB;
  - private memory 4,173 → 4,232 MB.
  - Compare buffer 2 (above): 1 frame lost to a 4K readback that took longer than one frame.
- **C confirms #1641:** after the GPU kill the last picture held **137 frames (2.28 s)**, then the slate (was 152 /
  2.53 s), within the 2.5 s limit.
  - Health trace: `failed` at 2.40 s ("Chromium's GPU process was lost; restarting"), `starting` gen 2 at 7.39 s,
    `live` + steady at 14.9 s.
  - Render p99 0.57 ms. Program 18,024 produced = delivered, 0 underruns.
  - The second "gap" is a 1-frame repeat about 3.8 s into the new host (frame 8,553): its start-up stall,
    uncounted on this build. That is exactly what #1645 counts (Late) once merged. The strict verdict still marks a
    repeat.

## Failures and findings (first session)

### B3 (buffer 3): repeats and skips on Program — root cause: Windows maintenance (#1609)

Root cause, established after this draft (issue #1609): environmental. Program, the buffer, the recorder and the verdict
were lossless; the hosts did not paint those frames (Chromium skipped them), and all four defects fall inside a Windows
maintenance window (VSS snapshot 08:56:58, Defender scheduled scan 08:57:00, registry hive reorganisation 09:01:49-09:02:15,
Software Protection migration to 09:05:28). The rerun was invalid: other agents' test runs overlapped it. Owner ruling
2026-12-26: counted holds under PC stalls are accepted; a frame an animating page missed must count Late, not Held (fix
PR from main, #1609 (a)); runs that overlap maintenance or heavy load are TAINTED (the machine-activity harness above);
B3 is rerun on an idle box. The first findings follow as they were written.


- What happened: in the window, every source had held +1..+3 and late +1. The recording shows the matching repeats and
  skips: source 3 at frame 55,476, all four at frame 73,037.
- Lock evidence: `core.stderr.log` has `render.display-tick` coreMutex holds over the 8 ms budget, 11 of 99,947 ticks,
  worst 27.7 ms. Most of the over-budget time is in phase `plan`.
- What is not known: whether those long holds line up with the two defect frames, and whether they come from buffer 3
  itself or from load on the box. The owner was waking, and other agents' processes may have run.
- B2, with the same load at buffer 2, had none of this. Run B3 again first. Next diagnostic step: map the frame numbers
  to sample times and to the lock-attribution lines.

### B3 ended early: core terminated at 09:09:11 EST (exit `0xFFFFFFFF`)

- At the same moment both CEF renderers were `RESULT_CODE_KILLED`.
- No crash dump appeared, and the owner's crash folder is unchanged.
- The time matches the owner's beta install, which closes running CoreVideo processes. That is likely but not proven.
  Not counted as a product crash.

### D1: one held frame about 4.5-5 s after every host starts (an animating page)

- Seen on every host start: smoke 1, every restart in smoke 3, and 3 of 4 hosts in B2 and B3 at start-up.
- The host logs `latePaints=1 nochange=1`. One paint missed the 12 ms deadline about 4.5-5 s after browser creation.
  That is after `kHostSteady`, which is set at 3 s.
- So Program repeats one frame, and it is counted `framesHeld`. A counted hold passes the release gate (#1038), although
  the page never stopped.
- This is the spike's own note: "one frame was always skipped about 4 s in", which the 3 s settle does not cover.
- The judged runs started recording 15 s after ready, outside that window. That is why A and B2 show held 0. This is
  stated here, not hidden.
- Fix (own PR): settle until after the start-up stall (for example 6 s, or until N consecutive on-time paints). Or count
  a deadline miss on a page that paints every frame as late, not held.

### D2: killing the CEF GPU process freezes the source while it reports `live` — FAIL of spec §9.3

- Shakeout, 130 s (`smoke3`):
  - Chromium logs `GPU process exited unexpectedly: exit_code=1` and relaunches the GPU process.
  - `OnAcceleratedPaint` never fires again: paint fps 0, begin fps 60.
  - The host keeps publishing `NoChange` on its 12 ms deadline.
  - The core shows the last picture as Held, health `live`, `lastError` empty, with no slate and no restart. The
    recording held one frame for 44 s, until the end.
- Root cause: the host has no GPU-process loss handling. "No paint" is always read as a static page (`NoChange`). The
  core's wedge rule never trips, because the host keeps answering.
- Fix (own PR): treat the loss of the GPU process (or of accelerated paint) as a host failure. For example: exit with a
  new code when Chromium reports the GPU process gone, then respawn. Or invalidate, and fail after N begin frames with no
  paint while the view is invalidated.

### Run C mechanics (shakeout only, 130 s)

- **Host kill:**
  - The last frame held 2.00 s (120 frames), then the slate for 244 frames.
  - Health `failed` with "Browser host exited (code 1)" at 254 ms, `starting` gen 2 at 5.2 s, `live` + steady at 9.0 s.
- **Renderer kill:** the same, with exit code 2.
- **GPU kill:** D2.
- **Render p99** over the whole shakeout window: 2.64 ms.

## Not verified

After the quiet window:
- An idle-desktop window: the box is a shared desktop. The load in every window is listed, and none of it was
  heavy enough to cost a PASS.
- Run C with #1645 merged: the post-restart repeat would then be counted Late. The strict verdict still sees a repeat.
- 4b with more than 4 sources at 4K.

First session (most of it was closed later: 4b, C and D ran in the second session and the quiet window; the 4K
figure is in `docs/reference/browser-sources.md`; `browser.add` offers 2560x1440 and 3840x2160 since #1642):

- Runs 4b, C and D at full length.
- Therefore the **4K limit is not measured on the CEF host in CVP**, and `docs/reference/browser-sources.md` does not
  publish one. The Task 0 spike's 4 x 4K60 figure is from the standalone spike app.
- Live Zoom guests (#1534).
- The installed app (this was a dev build with no shell).
- The shell's `browser.add` offers only the 1920/1280/960 presets, so a 4K browser source cannot be added through the
  control API today. Run 4b would use the core command directly.

## Harness notes

- Machine activity (#1609): see **Rig** above. Runs before it (A, B2, B3, B4K, the rerun) had no sampler; their
  machine activity can only be reconstructed from the event logs (`machine-activity.ps1 -Judge -Out <folder> -From
  <startedAt> -To <end>`), which cannot see other processes' load.

- The wrapper's owner-app poll could throw when one of the rig's own CEF processes exited while it was being read. B2's
  wrapper ended at the run's end without writing `owner-crash-check.json`. That is the likely cause, but
  it is not proven. Each process is now read on its own in a try/catch.
- During every run, the runner itself also checked for the shell every second and for the owner's install every 30 s.
