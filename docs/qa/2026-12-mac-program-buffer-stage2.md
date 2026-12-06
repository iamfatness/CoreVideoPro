# macOS Program buffer Stage 2: measurement record

Each entry says whether it was **measured** under the quiet-Mac rule (plan constraint 15) or is
**advisory** (run on a busy machine, so its timing is not evidence). Pixel results from a decoded
file are evidence of what the file contains either way; timing-sensitive conclusions are not.

## S4: Quiet-Mac baseline (Task 6)

The ordinary-load matrix produced zero Program underruns across ten buffered runs. A sustained
25 ms synchronous Preview fault caused 57–59 Program underruns in two seconds across the two
buffered depths. Source delivery also missed its 95% gate in every configuration. Task 8 is held
at the S4 stop condition. [Preview fault #1357](https://github.com/iamfatness/CoreVideoPro/issues/1357)
and [source delivery #1356](https://github.com/iamfatness/CoreVideoPro/issues/1356) track the two
findings.

**Setup.** Apple Silicon MacBook Pro on AC, December 4–5, Eastern. Fresh Release Metal build
from the native tree `08620be13baf25b9ff5052d910de6213d9fbb2a6` at main `4b5c56270`. The core
was 5,970,192 bytes, built at 23:35:11 Eastern, SHA-256
`22ea5d746fe47de79aab059c55498f79a97b3cfa2d81edcb4774291fdd735046`. The drill used the fake
engine, isolated HOME and state, and scratch recording targets. The three configurations
alternated for five valid runs each with `--load 8 --seconds 40`. The gate-off run left
`COREVIDEO_MAC_PROGRAM_BUFFER` unset. Buffered runs set it to `1` and set
`COREVIDEO_PROGRAM_BUFFER_FRAMES` to `3` or `2`. A scratch copy of the drill saved the final
`programBuffer` snapshot after timing. The core's stderr was retained in full.

Every listed matrix run started at one-minute load below 2.45 and had no non-test process above
50% mean CPU across ten-second samples. Four excluded runs are recorded below. The coreMutex
column uses the drill's count at the reported worst site or `0 observed` where the drill
logged no over-budget hold. Source delivery is the median of steady windows. The command
threshold remains 100 ms and the source-delivery threshold remains 95%.

### Gate off

| Run | Start Eastern | Load before → after | coreMutex over budget | Source delivery | Command p99 | Drill verdict |
|---|---|---:|---:|---:|---:|---|
| off-01 | 23:39:02 | 2.33 → 1.94 | 1 / 2,572 | 96% | 102.7 ms | Fail, command latency |
| off-03 | 23:49:32 | 2.43 → 1.45 | 1 / 2,312 | 96% | 99.8 ms | Pass |
| off-04 | 23:52:17 | 1.07 → 1.85 | 7 / 2,583 | 74% | 101.5 ms | Fail, source delivery and command latency |
| off-05 | 23:55:03 | 1.18 → 1.51 | 4 / 2,575 | 88% | 97.2 ms | Fail, source delivery |
| off-06 | 23:57:48 | 0.89 → 1.15 | 2 / 2,448 | 73% | 96.4 ms | Fail, source delivery |

Program Buffer telemetry was unsupported with the gate off. Render logs include wait timing for
over-budget ticks. The sampled median / maximum times in microseconds were Program GPU
944 / 1,086 (5 samples), Multiview GPU 4,173 / 5,716 (8), Preview GPU 902.5 / 2,508 (8), and Program
in-flight 6 / 6 (1). Whole-run wait percentiles and per-pass in-flight values without samples
remain unverified. Every matrix run reported zero scratch uploads in the logged stage windows.

### Depth 3

| Run | Start Eastern | Load before → after | coreMutex over budget | Produced / delivered | Wake p99 / max | Source delivery | Command p99 |
|---|---|---:|---:|---:|---:|---:|---:|
| depth3-01 | 23:39:57 | 1.94 → 1.65 | 1 / 474 | 3,105 / 3,102 | 0.066 / 0.072 ms | 83% | 71.0 ms |
| depth3-03 | 23:50:27 | 1.45 → 1.21 | 0 observed | 3,103 / 3,101 | 0.066 / 0.083 ms | 84% | 65.6 ms |
| depth3-04 | 23:53:12 | 1.85 → 1.43 | 0 observed | 3,127 / 3,124 | 0.066 / 0.068 ms | 96% | 70.2 ms |
| depth3-05 | 23:55:58 | 1.51 → 1.28 | 0 observed | 3,127 / 3,125 | 0.066 / 0.073 ms | 94% | 69.9 ms |
| depth3-06 | 23:58:44 | 1.15 → 1.10 | 0 observed | 3,129 / 3,126 | 0.066 / 0.073 ms | 96% | 68.6 ms |

### Depth 2

| Run | Start Eastern | Load before → after | coreMutex over budget | Produced / delivered | Wake p99 / max | Source delivery | Command p99 |
|---|---|---:|---:|---:|---:|---:|---:|
| depth2-03 | 23:51:22 | 1.21 → 1.07 | 0 observed | 3,129 / 3,127 | 0.066 / 0.084 ms | 79% | 62.6 ms |
| depth2-04 | 23:54:07 | 1.43 → 1.18 | 0 observed | 3,132 / 3,130 | 0.066 / 0.090 ms | 83% | 69.6 ms |
| depth2-05 | 23:56:53 | 1.28 → 0.89 | 0 observed | 3,130 / 3,129 | 0.066 / 0.069 ms | 78% | 76.0 ms |
| depth2-06 | 23:59:39 | 1.10 → 1.39 | 1 / 2,453 | 3,128 / 3,126 | 0.066 / 0.089 ms | 94% | 62.6 ms |
| depth2-07 | 00:00:34 | 1.39 → 1.16 | 0 observed | 3,102 / 3,100 | 0.066 / 0.078 ms | 84% | 67.0 ms |

The real-time policy applied in all ten buffered load runs. Each reported zero render-thread
GPU waits, zero Program underruns across all reasons, zero Program delivery deadline misses,
and zero display-busy events. Depth2-06 skipped one Multiview pass and one Preview pass. The
other nine reported zero monitor skips. The observed coreMutex over-budget ratios at the worst
reported site stayed at or below 0.28% with the gate off and 0.22% with the gate on. The earlier
28–46% result came from a different run set.

The full drill failed in all ten buffered runs because the S4 snapshot predates the recording
consumer. It produced unplayable recording artifacts. Eight of the buffered runs also missed
source delivery, including all five depth-2 runs. Three of five valid gate-off runs missed
source delivery. Loss occurred with 461–480 accepted input frames/s in the final sampled windows.
Source-slot overwrites corroborate real selection loss. The relation between buffer mode and
loss rate requires further evidence.

### Preview fault

The disabled diagnostic probe invokes a synchronous 25 ms CPU sleep before each Preview pass.
Each valid trial measured both depths for two seconds. The diagnostic executable exited zero.
Its printed underruns determine the S4 verdict.

| Trial | Start Eastern | Load before → after | Depth 2 produced / delivered / underruns | Depth 3 produced / delivered / underruns |
|---|---|---:|---:|---:|
| 1 | 00:02:09 | 1.54 → 1.89 | 63 / 63 / 57 | 61 / 60 / 59 |
| 4 | 00:03:11 | 2.16 → 2.07 | 62 / 62 / 57 | 61 / 61 / 57 |
| 5 | 00:03:28 | 2.06 → 2.05 | 62 / 62 / 58 | 61 / 60 / 58 |

Every fault underrun was `neverProduced`. All six depth trials reported zero GPU-late,
completion-pending, preparation-late, publication-late, no-capacity, generation-change,
host-sleep and failed misses, zero delivery deadline misses, and zero counted render-thread GPU
waits. The sleep occurs on the render caller before unwaited monitor admission. Installed-show
frequency of a comparable CPU-side Preview stall remains unverified.

### Excluded trials

| Trial | Foreign mean CPU |
|---|---:|
| depth2-01 | `corespotlightd` 74.8% |
| off-02 | `corespotlightd` 53.4% |
| depth3-02 | `corespotlightd` 56.6% |
| depth2-02 | `corespotlightd` 89.9% |
| Preview fault 2 | `spindump` 98.5% |
| Preview fault 3 | `spindump` 95.9% |

Raw evidence is retained locally in `cvp-buffer-s4.ds58BH` under `DARWIN_USER_TEMP_DIR`.
It includes the build logs, run manifest, per-run native stderr, timing and state snapshots,
and host CPU samples.

### S4 rerun after Preview isolation (December 5)

**Preview fault verified. Broader show drill still red.** Candidate `afe1374ec` in
[#1364](https://github.com/iamfatness/CoreVideoPro/pull/1364) produced Program on cadence
through all three quiet Preview fault probes at both depths. All ten buffered ordinary
load runs had zero Program underruns, zero render-thread GPU waits, and zero Program
delivery deadline misses. The 95% source-delivery and 100 ms command p99 gates still had
failures. Recording PR-C remains held.

**Setup.** Fresh Stage 2 Release Metal binaries on AC with isolated HOME/state and the
fake Zoom engine. The core was 5,976,736 bytes and had SHA-256
`0d988be91007eaebfddbc0c5e3ac3130d4b04e50328db50f645d156c7edb9ee4`. The same 15
`--load 8 --seconds 40` drills alternated between gate off and depths 3 and 2. All
15 had one-minute load below 2.45 at start and stayed within the foreign-process CPU
validity rule. Program counters are from the final snapshot. `coreMutex` ratios use
the drill's reported worst site, with `0 observed` when it found no over-budget hold.
Wake p99 is a histogram bucket upper bound, so it can exceed the measured maximum.

#### Gate off

| Run | Start Eastern | Load before → after | coreMutex over budget | Produced / delivered / underruns | Deadline misses / display busy | Wake p99 / max | MV / PV / sheet skips | Scratch uploads | Source delivery | Command p99 |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| off-01 | 19:06:20 | 2.11 → 1.79 | 2/2529 | — | — | — | — | 0 | 72% | 118.3 ms |
| off-02 | 19:10:16 | 2.09 → 2.81 | 3/2771 | — | — | — | — | 0 | 95% | 113.8 ms |
| off-03 | 19:15:21 | 2.05 → 1.96 | 11/2771 | — | — | — | — | 0 | 91% | 94.5 ms |
| off-04 | 19:18:06 | 1.90 → 2.02 | 3/2767 | — | — | — | — | 0 | 91% | 106.1 ms |
| off-05 | 19:20:51 | 2.03 → 1.81 | 1/2749 | — | — | — | — | 0 | 97% | 138.3 ms |

Source delivery passed 2/5. Command p99 passed 1/5.

Over-budget tick wait samples (median / maximum, μs): `mv.gpu-wait` 1510 / 7156 (n=21), `program.gpu-wait` 924 / 1133 (n=5), `program.inflight-wait` 1 / 4 (n=4), `pv.gpu-wait` 845 / 1557 (n=21).

#### Depth 3

| Run | Start Eastern | Load before → after | coreMutex over budget | Produced / delivered / underruns | Deadline misses / display busy | Wake p99 / max | MV / PV / sheet skips | Scratch uploads | Source delivery | Command p99 |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| depth3-01 | 19:07:16 | 1.79 → 1.86 | 1/2338 | 3,128 / 3,125 / 0 | 0 / 0 | 0.066 / 0.068 ms | 2 / 0 / 0 | 0 | 96% | 102.5 ms |
| depth3-02 | 19:13:32 | 2.35 → 2.29 | 1/2687 | 3,104 / 3,101 / 0 | 0 / 0 | 0.066 / 0.068 ms | 0 / 0 / 0 | 0 | 79% | 126.0 ms |
| depth3-03 | 19:16:17 | 1.96 → 2.16 | 0 observed | 3,105 / 3,102 / 0 | 0 / 0 | 0.066 / 0.063 ms | 0 / 0 / 0 | 0 | 96% | 128.1 ms |
| depth3-04 | 19:19:02 | 2.02 → 2.36 | 0 observed | 3,103 / 3,100 / 0 | 0 / 0 | 0.066 / 0.062 ms | 0 / 0 / 0 | 0 | 82% | 128.4 ms |
| depth3-05 | 19:21:46 | 1.81 → 1.67 | 0 observed | 3,129 / 3,127 / 0 | 0 / 1 | 0.066 / 0.075 ms | 2 / 0 / 0 | 0 | 85% | 115.0 ms |

Source delivery passed 2/5. Command p99 passed 0/5.

#### Depth 2

| Run | Start Eastern | Load before → after | coreMutex over budget | Produced / delivered / underruns | Deadline misses / display busy | Wake p99 / max | MV / PV / sheet skips | Scratch uploads | Source delivery | Command p99 |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| depth2-01 | 19:08:11 | 1.86 → 2.99 | 0 observed | 3,103 / 3,101 / 0 | 0 / 0 | 0.066 / 0.063 ms | 0 / 0 / 0 | 0 | 71% | 127.0 ms |
| depth2-02 | 19:14:26 | 2.29 → 2.05 | 1/1163 | 3,104 / 3,102 / 0 | 0 / 0 | 0.066 / 0.068 ms | 0 / 0 / 0 | 0 | 97% | 137.2 ms |
| depth2-03 | 19:17:11 | 2.16 → 1.90 | 0 observed | 3,104 / 3,102 / 0 | 0 / 0 | 0.066 / 0.063 ms | 0 / 0 / 0 | 0 | 88% | 140.5 ms |
| depth2-04 | 19:19:56 | 2.36 → 2.03 | 1/2454 | 3,105 / 3,103 / 0 | 0 / 0 | 0.066 / 0.086 ms | 0 / 0 / 0 | 0 | 96% | 134.5 ms |
| depth2-05 | 19:22:42 | 1.67 → 1.62 | 0 observed | 3,106 / 3,104 / 0 | 0 / 1 | 0.066 / 0.085 ms | 1 / 0 / 0 | 0 | 71% | 132.3 ms |

Source delivery passed 2/5. Command p99 passed 0/5.

The real-time delivery policy applied in all buffered runs and every miss reason was zero.
Measurements for unsampled per-pass waits remain unverified. Gate-on recording artifacts
are still unplayable on this pre-Task 8 build. The 95% source-delivery gate failed in
three of five runs in each configuration. That repeats [#1356](https://github.com/iamfatness/CoreVideoPro/issues/1356).

#### 25 ms synchronous Preview fault

| Trial | Start Eastern | Load before → after | Depth 2 produced / delivered / underruns / skips | Depth 3 produced / delivered / underruns / skips |
|---|---|---:|---:|---:|
| 1 | 19:23:36 | 1.62 → 1.57 | 121 / 119 / 0 / 58 | 121 / 118 / 0 / 58 |
| 2 | 19:23:53 | 1.49 → 1.37 | 121 / 119 / 0 / 58 | 121 / 118 / 0 / 59 |
| 3 | 19:24:09 | 1.59 → 1.62 | 121 / 119 / 0 / 58 | 121 / 118 / 0 / 59 |

Each depth ran a two-second probe. The reported delivered count reflects the delivery depth at the
measurement boundary. All six trials had zero Program underruns by every reason, zero deadline
misses, zero display-busy events, and zero render-thread GPU waits. Preview skip counters recorded
the withheld optional work. The earlier probe delivered 60–63 Program frames and had 57–59
`neverProduced` underruns.

#### Command timing comparison

Exact `main` at `90f82c56a` was rebuilt with the same Stage 2 Release configuration and
tested in the same quiet period, with build order reversed for the second depth-3 comparison.

| Program Buffer mode | Exact main command p99 | #1364 command p99 |
|---|---:|---:|
| Off | 129.3 ms | 120.9 ms |
| Depth 3, pair 1 | 122.4 ms | 104.7 ms |
| Depth 3, pair 2 | 90.2 ms | 121.7 ms |

One exact-main depth-3 trial met 100 ms. The other exact-main depth-3 trial and the
gate-off trial reproduced the command gate failure tracked in
[#1178](https://github.com/iamfatness/CoreVideoPro/issues/1178). In the 122.4 ms baseline
sample, the drill reader received the reply after 6.1 ms and spent 116.1 ms between
line receipt and parsed response publication. The candidate's worst sample (140.5 ms)
spent 131.9 ms in that reader interval.

The diagnostic copy of the drill tagged Python garbage-collection intervals on the exact
`main` build. The worst request measured 134.7 ms. It received the line after 6.6 ms and
spent 128.1 ms in the reader interval, including a 123.7 ms generation-2 collection. A
separate diagnostic released already-consumed responses from the drill's dictionaries
while keeping collection enabled and using the same 100 ms limit. Its command p99 was
20.2 ms, with 96% source delivery in that trial. This was a diagnostic copy of the harness.
The official S4 results above use the unchanged gate and original response retention.

Raw evidence is retained locally in `cvp-s4-1357.nfN5kH` and `cvp-s4-1357-ab.Gv4OSJ`
under `DARWIN_USER_TEMP_DIR`, including exact build receipts, native logs, CPU samples,
original verdicts, and the two Python diagnostic variants.

### S4 qualification after source-delivery and Preview fixes (December 5)

**S4 passed.** Tested on AC with eight synthetic 1080p60 sources, Program and Preview in multiview, and the show drill's local recording attempt. The combined Release tree `842700aa697b8d99ff4abd8d125596795c9cc565` includes both #1356 (source delivery and bounded drill reply lifetime) and #1357 (Preview isolation). Five valid 40-second drills per mode were alternated. All starts met the one-minute load limit, no foreign process exceeded the mean CPU limit, and there were no excluded trials. Raw logs, probe data and executable hashes are under `cvp-1356-1357-s4.Kg23vK` in the OS temporary directory.

| Mode | Median source delivery per trial | Worst source window | Highest source age p50 / p99 | Highest command p99 | Program rate | Program underruns / deadline misses / render-thread GPU waits |
|---|---:|---:|---:|---:|---:|---:|
| Gate off | 98–99% | 96% | 78.3 / 84.3 ms | 21.8 ms | 59.9–60.0 fps | Uninstrumented in this mode |
| Depth 3 | 97–99% | 96% | 78.4 / 84.4 ms | 22.2 ms | 59.9–60.0 fps | 0 / 0 / 0 in all five |
| Depth 2 | 97–98% | 95% | 78.6 / 84.5 ms | 21.3 ms | 60.0–60.1 fps | 0 / 0 / 0 in all five |

The source age budgets stayed at 80.0 / 93.3 ms, the median delivery gate at 95%, and command p99 at 100 ms. All 401 native source accounting windows reconciled. The buffered modes also recorded zero display-busy events, scratch uploads and ordinary monitor skips. Gate-off core mutex exceeded its hold budget 36 times in 13,915 samples (0.26%). The buffered modes recorded no over-budget hold.

All three valid two-second fault probes applied a 25 ms stall for every admitted Preview pass. Each probe produced 121 Program frames at both depths, delivered 119 at depth 2 and 118 at depth 3, and recorded zero Program underruns, delivery deadline misses, display-busy events or render-thread GPU waits. Preview skipped 53–54 passes as its worker stayed occupied.

All five gate-off drill recordings were playable. The separate exact-head #1365 gate-off trial ran a 60-second local recording under the same eight-source workload. Program held 60.0 fps, source delivery reached 99% (worst window 97%), command p99 was 29.1 ms, and ffprobe found a 1920×1080 H.264 track averaging 59.9 fps over 60.12 seconds. The only video PTS interval over 25 ms was the terminal AVFoundation hold sample. The headless trial used synthetic feeds. The raw recording evidence is under `cvp-1356-qualification.nYwftu` in the OS temporary directory.

At both buffered depths the only show-drill failure was the expected unplayable MP4 before the recording consumer is wired. S5a verifies that consumer and its decoded Program-frame identity. The full clear of the S4 gates permits resuming Task 8.

## S5a: Program recording muxes the delivered frame (Task 8)

### The rule being judged (Task 8 review round 1, spec 6.6)

A frame belongs to a recording by COMPOSITION. While a recording runs, every admitted slot is
stamped at render time with the take id and gets its recording derivative; only stamped slots are
the take's. The first slot of the file is therefore the first slot composed after Start (slots
composed before it are not the take's: nothing is counted for them). Stop's RPC returns "stopping"
at once; the video output thread enqueues the encoder's Stop barrier only after the last slot
composed before Stop has been delivered and submitted (bounded by depth + 2 frame periods, after
which it proceeds, logs the reason once, and any stamped slot delivered later is counted
`retired`). Audio already rides the depth-delayed delivery path, so the audio queued ahead of the
barrier covers the drained slots; **exact first/last audio trimming is Task 13.**

The judge (`scripts/qa/mac-buffer-output-verdict.mjs`) therefore declares, gate on:
`BUFFER_DEPTH_TICKS.gateOn = 0` and `WINDOW_TOLERANCES_GATE_ON.endSkewTicks = 0` (the last frame
composited before Stop must be in the file). Both depths agreed in the runs below.

### Required runs (constraint 15): NOT DONE, still owed

Six runs (`--depth 3` x3, `--depth 2` x3, 60 s each) of
`node scripts/qa/mac-buffer-output-verdict.mjs --build-dir native/build-metal --depth N --outputs recording --seconds 60 --out <fresh dir>`
on a quiet Mac. On 2026-12-03 the Mac was never quiet (other agents building; 1-minute load
3.5 to 12.4).

### Advisory runs, review round 1 (2026-12-03, busy Mac: 1-min load 3.5-5.7; pixel evidence valid, timing not)

Core built from the Task 8 review-round-1 tree, Apple Silicon, `--seconds 20`, gate 1. Four runs:
two to measure the gate-on lag before it was declared (exit 2, window unverified), then two with
the declared constants (exit 0).

| run | depth | exit | decoded | identities | missing / repeated | ptsGaps / ptsShort | first - startAfter | last - stopBefore | count - window | row eligible / accepted / completed | drops | inFlight | underruns | poolExhausted |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| measure | 3 | 2 | 1201 | 19..1219 | 0 / 0 | 0 / 0 | 1 | 0 | 0 | 1201 / 1201 / 1201 | all 0 | 0 | 0 | 0 |
| measure | 2 | 2 | 1202 | 18..1219 | 0 / 0 | 0 / 0 | 0 | 1 | 2 | 1202 / 1202 / 1202 | all 0 | 0 | 0 | 0 |
| judged | 3 | **0 (pass)** | 1202 | 18..1219 | 0 / 0 | 0 / 0 | 0 | 0 | 1 | 1202 / 1202 / 1202 | all 0 | 0 | 0 | 0 |
| judged | 2 | **0 (pass)** | 1201 | 19..1219 | 0 / 0 | 0 / 0 | 1 | 0 | 0 | 1201 / 1201 / 1201 | all 0 | 0 | 0 | 0 |

In every run: no `noPicture` at the head, the file ends at (or after) the last tick sampled
before Stop, the decoded count equals the row's `completed`, the row closed after the writer
reported the take terminal (`enabled: false`, final counts kept), `outputLedgerDefects` 0 / 0,
`leaseOverReleases` 0. Superseded: the round-0 advisory runs (head `noPicture` 3 / 2, file ending
1-3 ticks before Stop).

### Memory (Ruling B)

Per buffer generation with the gate on (1080p BGRA, 8,294,400 bytes per surface):

| | slots | display surface | recording pool | total |
|---|---|---|---|---|
| depth 3 | 10 = 82.9 MB | 8.3 MB | 20 = 165.9 MB | **257.1 MB** |
| depth 2 | 9 = 74.6 MB | 8.3 MB | 18 = 149.3 MB | **232.2 MB** |

During a resize two generations coexist, so up to about twice that (depth 3: ~514 MB) transiently.
`core::recordingPoolCapacity(depth)` accounts for admitted slots, the delivery FIFO and its released
frame, the output thread, the recorder queue, the frame being appended, and the writer's retained
frames (`ProgramBufferSchedule.h`).

Fresh-process footprint probes on December 5 allocated the production pool sizes, then wrote every
buffer once. At depth 3, process `phys_footprint` grew by 507,952 bytes at allocation and 166,723,752
bytes after all 20 surfaces were used. At depth 2, it grew by 557,104 bytes at allocation and
150,175,888 bytes after use of all 18 surfaces. The measured probes used CPU writes. Production
fills the surfaces with GPU blits and retains the buffers for the generation.
