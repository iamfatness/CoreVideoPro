# macOS (Metal) Program Buffer, Stage 2 (S10a, S4, S5, S8, S6) Implementation Plan, with the Stage 3 outline (S2b, S7, S10b, S9, S11)

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Under `COREVIDEO_MAC_PROGRAM_BUFFER=1`, every in-core Program consumer (Program monitor, multiview PGM cell, recording, RTMP/SRT/HLS, NDI, the virtual-camera core feed) takes its pixels from the frame the buffer delivered at its scheduled deadline, Program audio in files and streams matches that delay at depth 2 and 3, and each output's delivery is counted separately and proven by decoded pixels or decoded audio. Mac stays `unsupported` by default until Stage 3.

**Architecture:** Stage 1 built the schedule, the slots and the delivery thread. Stage 2 attaches consumers to the delivered packet, never to the live render target. Display and the PGM cell read a delivered slot under a `Display` / `Monitor` lease. The stream encoder reads the delivered slot itself under an `Encoder` lease taken by the delivery thread. Recording gets a GPU blit into its own pixel-buffer pool inside the slot's command buffer. Camera NV12 and the CPU picture (NDI, raw stream) are written by the slot's command buffer into per-slot shared buffers and copied once by a new preparation thread, so Ready means "GPU complete and every demanded copy finished". A portable per-output ledger counts eligible, accepted, completed and lost frames for each enabled output.

**Tech Stack:** C++20, Objective-C++ (ARC), Metal, IOSurface, CoreVideo (`CVPixelBuffer`), AVFoundation, VideoToolbox, gtest (vendored, no `GTEST_SKIP`), CMake/Ninja, Node 26 (`node --test`), Python 3.9, the pinned LGPL ffmpeg (`COREVIDEO_FFMPEG_BIN_DIR`).

**Spec:** `docs/superpowers/specs/2026-11-27-mac-program-buffer-design.md` (binding; "6.7" below is a section of it). Stage 1 plan: `docs/superpowers/plans/2026-12-02-mac-program-buffer-s1-s3.md` (its E1..E9 are cited as "S1-E1"). Spec gaps and contradictions found against the merged code are G1..G17, listed at the end.

**Base:** `origin/main` 167c4cdc6 (2026-12-03, after PR #1320). Every file and line citation is to that commit. Line numbers in `MetalCompositorAdapter.mm` and `MediaCore.cpp` will have moved by the time a later task starts: find the code by the quoted symbol, not the number.

## Where I cut Stage 2 and why

Stage 2 is everything that lives in the native core and can be proven with headless processes on this Mac: S10a (verifiers first), S4, S5a, S5b, S5c, S8 and S6. It ends with one independently testable state, merged behind the gate: **with the gate on, no enabled output reads the live render target, each has a ledger row and pixel or decoded-audio evidence, and A/V is aligned at both depths.**

Stage 3 (outline only, same rigour on order) is S2b, S7, S10b, S9 and S11. I cut there because each of those needs something Stage 2 cannot have or must produce first:
- S7 changes the camera system extension. It needs a signed installed build, an activation the owner approves, and the macOS 26.3 sandbox crash loop accounted for. No agent may do that.
- S10b's receivers need S7 (camera) and the Stage 2 outputs to exist; S11's judge needs S10b.
- S9 unblocks an operator-visible setting. The spec says to unblock it only when the buffer is on by default, so it merges last.
- S2b and S11 are measurement on a quiet Mac and the owner's live session, and they depend on the numbers Stage 2 produces.

## Global Constraints

Carried from Stage 1 (still binding): Apple Silicon only, macOS 14.2+. Depth 2 or 3, default 3, latched per process; normalized only in `core::normalizeProgramBufferDepth`; no arithmetic hard-codes 2 or 3; every capacity is a formula of depth. Deadline of slot s = anchor + (s + depth) periods through `core::ProgramPlayoutTimeline`; a stall never moves the anchor. An expired slot is never delivered; a late frame is never delivered late; every skipped slot is one underrun. Render never blocks on a slot, the GPU or a consumer. The delivery thread never allocates, frees, logs, formats or encodes Metal work. The schedule lock is a leaf. No silent fallback to unbuffered. `ProgramFrame` timestamps stay in the `steady_clock` domain. Test seams are structurally unreachable from env, commands or config. Build line and toolchain: `.superpowers/sdd/2026-12-02-mac-release-1.0.0/global-constraints.md` (`$B`); the test runner takes one `--gtest_filter` at a time.

New for Stage 2:

1. **Gate.** Every merge leaves Mac `unsupported` with the gate unset, and the gate-off render path byte-for-byte unchanged. `MetalProgramBufferAdapter.GateOffIsUnsupportedAndUnchanged` must stay green in every PR. Two env values are labelled QA exceptions: the gate, and `COREVIDEO_QA_PROGRAM_COUNTER=1` (Task 1), which already exists on Windows.
2. **The anti-goal is a test.** "An `active` status while any enabled output still taps the live render target" (spec 1). Each S5 task removes one live tap from the buffered path and extends `MetalProgramBufferAdapter.NoEnabledOutputReadsTheLiveTargetWhenBuffered` (created in Task 3). After Task 12 that test covers every output.
3. **Slot-pin budget (G8).** Slots pinned by leases are bounded: `Display` at most 1, `Monitor` at most 1, `Encoder` at most `core::kEncoderSlotHeadroom` (2). FIFO entries, recording, camera and CPU-picture consumers never hold a slot: they hold their own buffers. A stalled consumer of any kind must never make `beginFrame` refuse. Every task that adds a lease adds a test with that consumer stalled for 30 paced slots and `underruns == 0`, `refusals[NoCapacity] == 0`.
4. **Windows.** Do not edit `D3DProgramBuffer.h`, `D3D11CompositorAdapter.cpp`, `ProgramPlayoutTimeline.h` or `ProgramAudioDelay.h`. Shared files this stage edits additively: `modules/Interfaces.h`, `modules/GpuVideoEncoder.h`, `core/StreamAudioAlignmentPolicy.h` (one defaulted parameter; this lifts the Stage 1 ban for that parameter only, G9), `modules/ProgramStreamClock.h`, `modules/RtmpOutputSenderAdapter.cpp`, `modules/NdiOutputSenderAdapter.cpp`, `core/MediaCore.cpp`, `core/CoreStateCapture.cpp`. Shared code cannot be compiled on this Mac for Windows. Each such task states what Windows CI must prove, and its PR waits for green Windows CI and a Windows reviewer.
5. **Windows' published node does not change.** The `programBuffer` key set D3D11 publishes is pinned by `ProgramBufferIntegration.UnmeasuredTelemetryKeepsThePreviousNodeShape`. Any new key is published only when `telemetryMeasured` is true (Metal, gate on).
6. **Unmeasured is absent.** A value nothing measured is published as JSON `null` or omitted, with a `...Measured` flag in the C++ struct. Never 0. This applies to new keys and to the Windows keys Metal cannot measure (G5, Task 7).
7. **Schema.** A new top-level `sessionState` key must be declared in `contracts/observation.schema.json` and regenerated. Stage 2 adds none (everything nests under `programBuffer`), but every task that touches `CoreStateCapture.cpp` runs `node contracts/generate.mjs --check` and `native/build-metal/corevideo-native-tests --gtest_filter='ContractParity.*'` before its PR. A PR failed CI on exactly this.
8. **Tests use the manual clock.** GPU-speed and wall-clock claims fail on GitHub's shared macOS runners (a paravirtual GPU took 43 ms for a 1.3 ms pass). Tests drive time with `corevideo::testing::ManualDeliveryClock` (`native/tests/ProgramDeliveryTestClock.h`) through `MetalProgramBufferTestAccess::setDeliveryWaiterFactoryForTest`, wait for the GPU with `waitForCompletions`, and use real time only as a ceiling (`eventually`). A real-clock variant, when a task wants one, goes in `COREVIDEO_REALTIME_TEST_FILTER` (`native/CMakeLists.txt`, the `realtime` label) with a comment saying what it claims.
9. **Tests reach behaviour through the production path.** Each task names that path. A test may not call a function production never calls to observe the result (Stage 1 passed a test on a retired buffer's `diagnostics()` for the wrong reason). Adapter behaviour is observed through `ICompositor` (`render`, `takeDeliveredProgramFrame`, `latestDeliveredProgramFrame`, `programBufferDiagnostics`) or through the sink the product calls.
10. **Generations.** Counters are cumulative across a resize. Every slot is delivered once or counted once across generations. A failure in a retiring generation fails the current one. Every new counter joins `MetalCompositor::addCounters` and gets a line in `MetalProgramBufferAdapter.ResizeKeepsMissTelemetryCumulative` or a sibling test. Every new lease, pool and thread is released or joined by `finishStop()` of the generation that owns it, never on the render thread.
11. **Logging.** One line per event, never per generation (share `LogKeys`), never from the delivery, render or a Metal completion thread while a lock is held. A per-frame loss is counted, not logged; the first occurrence may log once.
12. **Evidence rule.** Anything on air is proven by pixels or decoded audio: the QA counter burned into Program and decoded from the output, recordings judged by decoded frames, a clap for A/V. Counters only reconcile with that evidence; they never replace it. Each task says what needs a quiet Mac, what needs the owner's live session, and what cannot be had.
13. **What cannot be had.** No capture hardware (capture is proven by synthetic devices only). No real streaming endpoint: local listeners only, never a third-party service. The camera extension cannot be installed or activated by an agent.
14. **What agents may not do.** Put the Mac to sleep; launch or quit the owner's apps; write under `~/Library`; use Keychain or Zoom credentials; join a real meeting. Headless `corevideo-native` with `corevideo-zoom-engine-fake` is allowed. Recordings go to a scratchpad folder passed as the recording target, never the default folder.
15. **Quiet-Mac rule for measurements.** AC power, 1-minute load below 2.45, no other build or agent running, `caffeinate -is` for the run only, a `ps` sample every 10 s; a run with a foreign process above 50 % mean CPU is invalid and is reported as such, not discarded.
16. **Fixtures have the product's shape.** A JSON or media fixture is produced by the emitter (the core, the encoder) and committed verbatim, or the test builds it by calling the emitter. The step that creates a fixture says which emitter line it came from.
17. **Mutations.** A passing test is not evidence (`docs/superpowers/plan-authoring-rules.md`). Every task lists mutations; the implementer applies each, confirms the named test goes red, reverts, and reports. When a supplied test contradicts a reasonable implementation, suspect the test first and say so.
18. **PRs.** CI macOS capacity is scarce (jobs queue for an hour). Tasks are grouped into the PRs named in "PR grouping and order" at the end. A task is a review unit; a PR is a landing unit. Do not open one PR per task.

## Review Focus

1. **A consumer that outlives its frame.** The stream encoder holds a delivered slot for up to two encodes; the recorder holds a pool buffer through its queue; a monitor pass holds a slot until its command buffer completes. Expected: pixels never change under a holder, a holder never blocks render, and every hold is released exactly once on every path (taken, FIFO-dropped, carried over a resize, dropped at stop). Pinned in Tasks 3, 5, 8, 9.
2. **A stalled or failed optional consumer.** Display export hung, monitor queue hung, recorder not ready, encoder at its in-flight limit, camera sink slow, NDI send blocking. Expected: Program delivery is untouched (`underruns == 0`), the loss is counted on that output's ledger row only, and nothing falls back to a thumbnail, a repeat or the live target. Pinned in Tasks 3, 4, 8, 9, 11, 12.
3. **An underrun seen from each output.** Expected: the output receives nothing for that slot: a PTS gap in the file and the stream, no camera frame, the monitor holds. No output repeats or pads. Pinned in Tasks 8, 10, 11 and the Task 2 judge.
4. **Derivatives that belong to another frame.** A slot is reused after a miss while preparation is still copying; a pool buffer is returned while the writer still reads it. Expected: bytes attached to a packet were written by that packet's command buffer and nothing else. Pinned in Tasks 8 and 11 (revision check, pixel identity after reuse).
5. **Audio that moves when video does not.** Recording start, a buffer failure mid-session, an underrun, a resize. Expected: the delay follows the configured depth, the file's audio PTS comes from producer timestamps, and the measured skew is inside the budget at both depths. Pinned in Tasks 13 and 14.

---

## Where things stand (checked on `origin/main` 167c4cdc6)

| Item | State |
|---|---|
| Stage 1 Tasks 1 to 7 | Merged (#1296, #1305, #1308, #1320). Gate off by default |
| Under the gate today | `render()` commits the slot, then `dispatchVcamTap()` and `exportEncoderTexture()` read that slot at render time (`MetalCompositorAdapter.mm:462`, `:472`). So the camera and the GPU stream carry render-time pixels with delayed audio. Recording gets nothing: `skipCpuReadback` is true when buffered (`MediaCore.cpp:6307`), so `programFullBgra` is empty and `AVFoundationEncoderSink::submit` returns uncounted (`AVFoundationEncoderAdapter.mm:786`). Program monitor and PGM cell are blank (S1-E5) |
| S0 (a) `coalescedFrames`, `framesPacerRejected` | Merged (#1289). Pacer fixed for GPU-direct at the Program rate (#1292, 853c287f) |
| S0 (a) AVF not-ready drop and empty-tap skip | **Still uncounted** (`AVFoundationEncoderAdapter.mm:217`, `:302`, `:786`). Closed by Task 8 |
| S0 (a) VideoToolbox `framesSkipped()` | **Still unpublished** (declared `VideoToolboxGpuVideoEncoder.h:49`; no reader in `native/src`). Closed by Task 9 |
| S0 (b) per-frame ingest age | Not built. Does not block Stage 2 (the buffer sits after the compositor). Blocks S11's source-to-output judgement |
| S0 (c) render-thread GPU waits | Instrumented (#1294). No recorded measurement. Task 6 records it |
| S1-E1 slot-clock double shift | **Still present**: `slotClock_.observe(frame->frameNumber, ...)` when `deliverySequence > 0` (`RtmpOutputSenderAdapter.cpp:1002`), `kFor(chunk.frameNumber)` (`:2611`). Closed by Task 10 |
| Owed from Stage 1 | Forced sleep / lid-close check; the app at 1080p60 on the Mach waiter; the multi-generation simultaneous-retire path |
| Open PRs on nearby files | #1315, #1318 (Mac stream status and options: shell, and possibly `RtmpOutputSenderAdapter.cpp`). Rebase Task 10 after they merge |

## File map

| File | Responsibility | Task |
|---|---|---|
| `native/src/compositor/MetalCompositorAdapter.mm` (modify; **hot**) | QA counter; monitor queue; PGM marker; derivative encoding into the slot's command buffer; remove live taps when buffered | 1, 3, 4, 5, 8, 9, 11, 12 |
| `native/src/compositor/MetalProgramBuffer.h/.mm`, `MetalProgramBufferTestAccess.h` (modify; **hot**) | Display export thread and lease; monitor image; encoder lease; preparation thread; camera hand-off thread | 3, 5, 9, 11 |
| `native/src/compositor/MetalRecordingPool.h/.mm` (create) | Fixed pool of IOSurface-backed BGRA `CVPixelBuffer`s with Metal textures | 8 |
| `native/src/core/ProgramOutputLedger.h` (create, portable) | Per-output eligible / accepted / completed / drops, lock-free | 7 |
| `native/src/modules/Interfaces.h` (modify, shared) | Additive fields on `ProgramFrame`, `ProgramFrameSharedTexture`, `CompositorRenderPlan`, `ProgramBufferDiagnostics`, `OutputSession`, `OutputSender`; two defaulted virtuals | 7, 8, 9, 10, 12 |
| `native/src/core/MediaCore.cpp` (modify, shared; **hot**) | Plan flags; ledger calls in `renderVideoOutputTick`; `gpuTapBuffered` | 7, 8, 10, 12 |
| `native/src/core/CoreStateCapture.cpp` (modify, shared) | `programBuffer.outputs[]`, nulls for unmeasured keys | 7, 9 |
| `native/src/modules/AVFoundationEncoderAdapter.mm` (modify) | Pixel-buffer append, counted loss, producer-timestamp audio, start boundary | 8, 13 |
| `native/src/modules/VideoToolboxGpuVideoEncoder.h/.mm`, `GpuVideoEncoder.h` (modify) | Hold the slot lease through the encode; publish skips | 9 |
| `native/src/modules/RtmpOutputSenderAdapter.cpp`, `ProgramStreamClock.h`, `core/StreamAudioAlignmentPolicy.h` (modify, shared) | Slot-clock policy, audio startup skip input, raw path from the CPU picture | 10, 12 |
| `native/src/modules/NdiOutputSenderAdapter.cpp` (modify, shared) | CPU picture; no thumbnail for a Metal buffered frame | 12 |
| `native/tests/MetalProgramBufferOutputsTest.mm` (create, ObjC++, the `COREVIDEO_WITH_METAL AND NOT COREVIDEO_STUB` block) | Stage 2 adapter tests, so `MetalProgramBufferAdapterTest.mm` (1400 lines) stops growing. Reuse its helpers by moving `make`, `GateGuard`, `renderTimed`, `ManualClockScope`, `gpuDone`, `advanceAndDeliver`, `plainPlan`, `sizedPlan` into `native/tests/MetalProgramBufferTestSupport.h` in Task 1 (a move, no behaviour change) | 1, 3, 4, 5, 8, 9, 11, 12 |
| `scripts/qa/mac-buffer-output-verdict.mjs`, `scripts/qa/recording-pixel-verdict.py`, `scripts/tests/*.test.mjs` | The per-output pixel judge | 2, 8, 10, 12 |
| `docs/qa/2026-12-mac-program-buffer-stage2.md` (create) | Measurement record (Tasks 6 and 14), labelled measured / unverified | 6, 14 |

Fixture constants used by the tests below. `ManualDeliveryClock::kStartNs` is 1'000'000'000. With `anchor = 1'020'000'000`:

| | slot 0 | slot 1 | slot 2 | slot 3 |
|---|---|---|---|---|
| depth 3 deadline (ns) | 1'070'000'000 | 1'086'666'667 | 1'103'333'334 | 1'120'000'000 |
| depth 2 deadline (ns) | 1'053'333'334 | 1'070'000'000 | 1'086'666'667 | 1'103'333'334 |
| depth 3 `timelineTimestamp100ns` | 10'700'000 | 10'866'666 | 11'033'333 | 11'200'000 |

Colours as `MetalProgramBufferTestAccess::centerPixel` reads them (little-endian BGRA load): red `0xFFFF0000`, green `0xFF00FF00`, blue `0xFF0000FF`. The compositor's clear colour `(0.047, 0.067, 0.094, 1)` reads `0xFF0C1118`.

---
### Task 1: The QA Program counter in the Metal Program pass (S10a; PR-A)

**Files:**
- Modify: `native/src/compositor/MetalCompositorAdapter.mm` (`renderPassInto`, the Program pass only; the latch beside `configureProgramBuffer`)
- Create: `native/tests/MetalProgramBufferTestSupport.h` (helpers moved out of `MetalProgramBufferAdapterTest.mm`, unchanged), `native/tests/MetalProgramBufferOutputsTest.mm`
- Modify: `native/src/compositor/MetalProgramBufferTestAccess.h` / `MetalProgramBuffer.mm` (one reader), `native/CMakeLists.txt` (the new test file, `-fobjc-arc`, next to `MetalProgramBufferAdapterTest.mm`)

**Route:** implementer sonnet — a port of a 12-line Windows function (`D3D11CompositorAdapter.cpp` `drawDeliveryCounter`) and a mechanical helper move; reviewer opus — it draws into the Program pass, so a wrong latch would put QA bars on air.

**Interfaces:**
- Consumes: `modules::kDeliveryCounterCells` (36) and `modules::deliveryCounterBit(uint32_t sequence, int cell)` (`modules/DeliveryCounterPattern.h`); `programTick_`.
- Produces:
  - Latch: `qaCounter_ = env COREVIDEO_QA_PROGRAM_COUNTER == "1"`, read once when the compositor is created (a const member initializer; the class has no constructor today), compared as a string. One log line at latch: `[delivery-counter] QA synthetic pixel markers enabled` (the Windows text).
  - `void drawDeliveryCounter(id<MTLRenderCommandEncoder>)`: after the last layer of a pass whose `currentPass_ == MonitorPass::Program`, with `cellWidth = (targetWidth_ / 36) & ~1`; nothing if `cellWidth < 4 || targetHeight_ < 64`. For each cell, an opaque rect rows `[0, 32)` white when the bit is set, black otherwise, and rows `[targetHeight_ - 32, targetHeight_)` with the complement. Solid pipeline with a scissor rect; no new pipeline, no allocation per frame.
  - **Identity is `programTick_`, not `frameNumber_` (G13).** Windows paints the render count. On Metal the tick keeps the slots the render loop skipped, so "every identity once, in order" in an output proves no slot was missed. A slot that was never rendered leaves no gap in a render count.
  - `static std::vector<std::uint8_t> MetalProgramBufferTestAccess::bgraRow(MetalProgramBuffer&, std::int64_t productionSlot, int y);` (width × 4 bytes of the slot holding that production slot; empty if none).
- Production path under test: `ICompositor::render` (gate off) and `render` → `takeDeliveredProgramFrame` (gate on).

- [ ] **Step 1: Move the helpers** into `MetalProgramBufferTestSupport.h` and include it from `MetalProgramBufferAdapterTest.mm`. Run `--gtest_filter='MetalProgramBufferAdapter.*'`; expected: the same test count as before, all PASS. Commit: `test(mac): share the Program-buffer adapter test helpers`.
- [ ] **Step 2: Write the failing tests.** `lightCells(row, width)` is test-local: for cell c it samples byte `(c * cellWidth + cellWidth / 2) * 4 + 1` (green) and returns the set of cells whose value is above 192. With width 1920, `cellWidth` is 52.

```cpp
TEST(MetalProgramBufferOutputs, QaCounterIsOffUnlessTheEnvIsExactlyOne) {
  // env unset, then "true": make(); one untimed render (plainPlan); IOSurfaceLookup(frame.sharedTexture.iosurfaceId);
  // the pixel at (26, 16) reads 0xFF0C1118 (the clear colour) in both cases.
}
TEST(MetalProgramBufferOutputs, QaCounterPaintsTheProgramTickWithItsComplementRow) {
  // env "1", gate off. Three untimed renders: after the third (tick 3 = 0b11),
  //   lightCells(row 16)   == {0, 2, 3, 35}
  //   lightCells(row 1064) == every cell in 0..35 except {0, 2, 3, 35}
  // Then setProgramProductionTiming(9, steadyNowNs()) and one render (tick 10 = 0b1010):
  //   lightCells(row 16)   == {0, 3, 5, 35};  frame.programTick == 10
  // Row 40 (below the band) has no light cell.
}
TEST(MetalProgramBufferOutputs, QaCounterTravelsWithTheDeliveredSlot) {
  // env "1", gate "1", depth 3, ManualClockScope, anchor 1'020'000'000. renderTimed slots 0, 1, 2; gpuDone(c, 3);
  // advanceAndDeliver to 1'103'333'334, delivered 3. take three frames: programTick == 1, 2, 3 and
  // lightCells(bgraRow(of(c), slot, 16)) == {0, 2, 35}, {0, 3, 35}, {0, 2, 3, 35}.
}
```
- [ ] **Step 3: Run, verify fail.** `cmake --build native/build-metal --target corevideo-native-tests && native/build-metal/corevideo-native-tests --gtest_filter='MetalProgramBufferOutputs.QaCounter*'`. Expected: build FAIL (`bgraRow` undeclared); with a stub, the second and third tests FAIL (no light cell), the first passes.
- [ ] **Step 4: Implement.**
- [ ] **Step 5: Run, verify pass.** The filter above, then `MetalCompositor*`, `MetalProgramBufferAdapter.*` and the golden label (`ctest --test-dir native/build-metal -L golden`): unchanged, because the env is unset there.
- [ ] **Step 6: Mutations.** Read the env on every render instead of latching (add a line to the first test: set the env after `make()`, expect the clear colour; it goes red). Paint `frameNumber_` (the tick-10 assertion goes red: it would read 4). Paint in every pass (add an assertion that a `renderPreview` surface has no light cell at row 16; it goes red). Swap the rows (the complement assertion goes red).
- [ ] **Step 7: Commit.** `feat(mac): QA Program counter in the Metal Program pass (COREVIDEO_QA_PROGRAM_COUNTER=1)`

### Task 2: The per-output pixel judge (S10a; PR-A)

**Files:**
- Create: `scripts/qa/mac-buffer-output-verdict.mjs`, `scripts/tests/mac-buffer-output-verdict.test.mjs`, `scripts/tests/fixtures/mac-program-buffer-snapshot.json`
- Modify: `scripts/qa/recording-pixel-verdict.py` (parameters only)

**Route:** implementer sonnet — a script from a precise contract; reviewer sonnet — but the controller checks the fixture against the emitter (constraint 16) before approving.

**Interfaces:**
- Consumes: the `programBuffer` node (`CoreStateCapture.cpp:863-908`); `scripts/validate-gpu-encode.mjs`'s core spawner and local sink (reuse it by export; do not write a third spawner); `decode_rows` in `recording-pixel-verdict.py`.
- Produces:
  - `recording-pixel-verdict.py`: new options `--width` (default 1920), `--height` (default 1080), `--step` (default 1; 2 for a 30 fps stream of a 60 Hz Program), `--allow-container ts|flv|mp4` (default mp4). The crop rows become `16` and `height - 16`; the read size becomes `width * 2`; "missing" is `max(0, delta / step - 1)` and a delta that is not a multiple of `step` counts as `invalid`. Defaults reproduce today's output byte for byte (Windows uses this script).
  - `mac-buffer-output-verdict.mjs` exports:
    - `judgeIdentities({ identities, ptsNs, step = 1, periodNs = 16_666_667 }) -> { count, first, last, missing, repeated, reordered, invalid, ptsGaps }`. `ptsGaps` counts PTS deltas above 1.5 × `periodNs * step`.
    - `judgeRun({ before, after, depth, outputs, pixels }) -> { verdict: 'pass' | 'fail' | 'unverified', reasons: string[], rows: [...] }` where `before`/`after` are `programBuffer` nodes and `pixels[output]` is a `judgeIdentities` result or absent.
  - Rules of `judgeRun`, in this order:
    1. **fail** if `after.status !== 'running'`, or `after.requestedFrames !== depth`, or `after.activeFrames !== depth`, or `after.generation !== before.generation`.
    2. **fail** if any of `underruns`, `deadlineMisses`, `overflows`, `outputSequenceGaps` grew between `before` and `after`. The reason names the counter and the delta.
    3. For each requested output: **fail** if its pixel result has any of `missing`, `repeated`, `reordered`, `invalid`, `ptsGaps` above 0, or `count === 0`.
    4. For each requested output: **unverified** if it has no pixel result, or `after.outputs` has no row for it (before Task 7), or the row's `completionEvidence` is `"unverified"`.
    5. **fail** if a row's `completed` delta differs from the pixel `count` (after stop, nothing is in flight).
    6. Otherwise **pass**.
  - CLI: `--build-dir`, `--depth 2|3`, `--outputs recording[,srt,rtmp,hls,ndi,camera]`, `--seconds` (default 30), `--out <dir>` (required; recordings and captures go there), `--ffmpeg-bin-dir`. It sets `COREVIDEO_MAC_PROGRAM_BUFFER=1`, `COREVIDEO_QA_PROGRAM_COUNTER=1`, `COREVIDEO_PROGRAM_BUFFER_FRAMES=<depth>`, `COREVIDEO_FAKE_ENGINE_FPS=60`. Exit 0 pass, 1 fail, 2 unverified. In Task 2 only `recording` is wired; an output not wired yet is reported `unverified`, never skipped.

- [ ] **Step 1: Make the fixture from the emitter.** Build the core, run it with the three env values above and the fake engine for 5 s, request a snapshot over the core's stdio RPC (the way `validate-gpu-encode.mjs` does), and commit the `programBuffer` object verbatim as the fixture. Record the commit and the command in the fixture's sibling `README` line inside the test file header.
- [ ] **Step 2: Write the failing tests** (`node --test scripts/tests/mac-buffer-output-verdict.test.mjs`).

```js
test('identities: one gap, one repeat, one reorder are each counted once', () => {
  const r = judgeIdentities({ identities: [1, 2, 3, 5, 6, 6, 4], ptsNs: [0, 1, 2, 3, 4, 5, 6].map(i => i * 16_666_667) });
  assert.deepEqual([r.count, r.first, r.last, r.missing, r.repeated, r.reordered, r.invalid], [7, 1, 4, 1, 1, 1, 0]);
});
test('a 30 fps stream expects every second identity', () => {
  const r = judgeIdentities({ identities: [2, 4, 6, 10, 11], ptsNs: [0, 1, 2, 4, 5].map(i => i * 33_333_333), step: 2 });
  assert.deepEqual([r.missing, r.invalid], [1, 1]);   // 6 -> 10 misses one; 10 -> 11 is off the grid
});
test('a PTS hole with consecutive identities is still a gap', () => {
  assert.equal(judgeIdentities({ identities: [1, 2, 3], ptsNs: [0, 16_666_667, 50_000_001] }).ptsGaps, 1);
});
test('counters that moved fail even when the pixels are clean', () => {
  const before = fixture, after = { ...fixture, underruns: fixture.underruns + 1 };
  const clean = { count: 60, first: 1, last: 60, missing: 0, repeated: 0, reordered: 0, invalid: 0, ptsGaps: 0 };
  const v = judgeRun({ before, after, depth: fixture.requestedFrames, outputs: ['recording'], pixels: { recording: clean } });
  assert.equal(v.verdict, 'fail'); assert.match(v.reasons[0], /underruns \+1/);
});
test('an output with no pixel evidence is unverified, never pass', () => {
  const v = judgeRun({ before: fixture, after: fixture, depth: fixture.requestedFrames, outputs: ['recording'], pixels: {} });
  assert.equal(v.verdict, 'unverified');
});
test('status other than running fails', () => {
  assert.equal(judgeRun({ before: fixture, after: { ...fixture, status: 'failed' }, depth: fixture.requestedFrames, outputs: [], pixels: {} }).verdict, 'fail');
});
```
  Fixture invariants the test asserts first, so a stale fixture fails loudly: `fixture.status === 'running'`, `fixture.requestedFrames === fixture.activeFrames`, `typeof fixture.misses.hostSleep === 'number'`.
- [ ] **Step 3: Run, verify fail** (module missing). **Step 4: Implement.** **Step 5: Run, verify pass**; also run the existing tests of `recording-pixel-verdict.py` (`git grep -l recording-pixel-verdict origin/main -- scripts`), unchanged.
- [ ] **Step 6: Run it against today's core** (not a timing run; any load): `node scripts/qa/mac-buffer-output-verdict.mjs --build-dir native/build-metal --depth 3 --outputs recording --seconds 10 --out <scratchpad>`. Expected: exit 1, reason `recording: count 0` (nothing is recorded under the gate yet). Keep the output: it is the red evidence for Task 8.
- [ ] **Step 7: Mutations.** Drop rule 2 (the "counters that moved" test goes red). Return `pass` for a missing pixel result (the "unverified" test goes red). Compute `missing` without dividing by `step` (the 30 fps test goes red).
- [ ] **Step 8: Commit and open PR-A (Tasks 1 and 2).** `feat(qa): per-output pixel judge for the Mac Program buffer`

### Task 3: Display export: the Program monitor shows delivered frames (S4, part 1; PR-B)

**Files:**
- Modify: `native/src/compositor/MetalProgramBuffer.h/.mm`, `MetalProgramBufferTestAccess.h`, `native/src/compositor/MetalCompositorAdapter.mm`, `native/src/compositor/MetalCompositorTestHooks.h`
- Test: `native/tests/MetalProgramBufferOutputsTest.mm`

**Route:** implementer opus — a new thread, a slot lease taken on the delivery thread and a cross-process surface; reviewer opus, adversarial (Review Focus 1 and 2); escalate to fable after two failed review rounds.

**Interfaces:**
- Consumes: `schedule.retain/release(ticket, ProgramLeaseKind::Display)`; the graveyard rule; `MediaCore`'s buffered branch, which reads `latestDeliveredProgramFrame` and follows only when `deliverySequence` advances (`MediaCore.cpp:6402-6438`; "a peek is not an observation"). `MediaCore` is not edited.
- Produces:
  - `MetalProgramBufferConfig::displayExport` (`bool`, default false). When true, `create()` also allocates **one global BGRA IOSurface of the slot size with its texture, and one `MTLCommandQueue` for the export**, and starts the export thread (owned by the outer buffer, joined by `finishStop()`). The surface belongs to the generation and is released by `~Shared`. It is a separate surface from the adapter's `program_`, which stays the fallback render target for untimed, refused and failed renders (G1).
  - Delivery thread, inside the leaf-lock section that runs `decide`: on `Deliver`, if the export is idle, `retain(ticket, Display)` and mark it busy; otherwise `++displayBusy` (Windows meaning: an export refused because the branch was busy). After the FIFO push it hands `{ticket, DeliveredRef}` to a one-entry mailbox and notifies. No allocation.
  - Export thread: blit slot texture → display texture on the export queue, commit, wait for completion **on this thread**. On `Completed`: publish the ref as `displayed` under the take mutex, then under the leaf lock `release(ticket, Display)` and mark idle. On an error or a 2 s timeout: count `displayExportFailures`, keep the previous `displayed`, release the lease, stay enabled.
  - `latest()` with the export enabled returns `displayed` (false before the first completed export), stamped like `take()`, with `sharedTexture = {"", displayIosurfaceId, width, height, "B8G8R8A8_UNORM", frameNumber}`. With the export disabled it behaves as in Stage 1. `take()` is unchanged: its frames carry `sharedTexture.iosurfaceId == 0`.
  - `ProgramBufferDiagnostics`: `displayBusy` filled; additive `uint64_t displayExported = 0, displayExportFailures = 0;` (published by Task 7). Both join `addCounters`.
  - Adapter: sets `displayExport = true` on every buffer it creates (startup and `prepareGenerationJob`).
  - **Holder inventory (spec 6.2: "to be proven by the holder inventory"; G8).** `core::kProgramSlotHeadroom` goes from 3 to **4**, with this comment at the constant: 1 slot being written, 1 `Display`, 1 `Monitor` (Task 5), 1 spare for a command buffer that completes late and keeps its slot (spec 6.4). With `kEncoderSlotHeadroom` 2, `programSlotCapacity(2)` becomes 8 and `programSlotCapacity(3)` becomes 9. Without the spare, depth waiting + 1 writing + 4 leased is exactly depth + 5: one late GPU completion while a stream, the monitor and the multiview are all reading would refuse the next render. Update the Stage 1 assertions that pin 7 and 8 (`ProgramBufferSchedule.DepthNormalizesOnlyToTwoOrThreeAndCapacityFollowsDepth`; `MetalProgramBufferAdapterTest.mm:372` 7 → 8; `MetalProgramBufferTest.mm:239` 8 → 9; any `slotBytes` product computed from the slot count: 8'294'400 × 9 = 74'649'600 at 1080p, depth 3). This file is portable: **Windows CI must run `ProgramBufferSchedule.*` green.**
  - Test access: `static std::function<void()> holdDisplayExport(MetalProgramBuffer&);` (the export thread pauses before its next blit until released), `static std::uint64_t displayExported(MetalProgramBuffer&);`, `static std::uint32_t displaySurfaceId(MetalProgramBuffer&);`.
  - `MetalCompositorTestHooks.h`: `struct BufferedLiveReads { std::uint64_t preview = 0, fullRes = 0, encoder = 0, camera = 0; }; BufferedLiveReads bufferedLiveReadsForTest(modules::ICompositor&);` Each counter increments when that tap encodes a read of `programTarget()` during a `render()` whose slot was admitted.
- Production path under test: `render` → delivery thread → export thread → `latestDeliveredProgramFrame`.

- [ ] **Step 1: Write the failing tests.** All use `GateGuard`, `ManualClockScope`, depth 3, anchor 1'020'000'000, and a solid-colour plan per slot (`solidPlan(id, rgba)`: one full-canvas layer).

```cpp
TEST(MetalProgramBufferOutputs, LatestIsTheNewestDisplayCompleteFrameOnItsOwnSurface) {
  // render slots 0 red, 1 green, 2 blue; gpuDone 3. Before any advance: latestDeliveredProgramFrame is false.
  // advanceAndDeliver(1'070'000'000, 1); eventually displayExported == 1.
  // latest: deliverySequence 1, sharedTexture.iosurfaceId == displaySurfaceId(of(c)) != 0, width 1920, height 1080,
  //   timelineTimestamp100ns 10'700'000. IOSurfaceLookup of that id: centre pixel 0xFFFF0000.
  // The id differs from the id an untimed render returns (program_ is not the display surface).
  // auto release = holdDisplayExport(of(c)); advanceAndDeliver(1'086'666'667, 2); advanceAndDeliver(1'103'333'334, 3).
  // latest is still deliverySequence 1 (red). diagnostics.displayBusy == 1 (sequence 3 was refused while 2 was held).
  // release(); eventually displayExported == 2. latest: deliverySequence 2, centre pixel 0xFF00FF00.
  // take() three times: sequences 1, 2, 3, each with sharedTexture.iosurfaceId == 0.
}
TEST(MetalProgramBufferOutputs, AHeldDisplayExportKeepsItsPixelsAndNeverStarvesRender) {
  // slot 0 red delivered and held in the export (holdDisplayExport before the advance).
  // Then 30 more slots of other colours, each rendered and delivered on the manual clock at its own deadline.
  // Nothing is taken, so the FIFO (capacity 5) drops 26. Diagnostics: produced 31, delivered 31, underruns 0, overflows 26.
  // displayBusy == 30. Release: the display surface centre pixel is 0xFFFF0000 (the leased slot was never rewritten).
}
TEST(MetalProgramBufferOutputs, StopWithTheDisplayExportHeldIsBounded) {
  // hold the export with one frame in it; stopProgramDelivery() on a helper thread returns within eventually(5 s);
  // diagnostics.status "stopped"; releasing the hold afterwards touches nothing freed (run once under ASan, Step 4).
}
TEST(MetalProgramBufferOutputs, NoEnabledOutputReadsTheLiveTargetWhenBuffered) {
  // gate on; plan with skipCpuReadback = false and fullProgramReadback = true (a caller that forgot the buffered rule);
  // render 3 timed slots. bufferedLiveReadsForTest(c): preview == 0 and fullRes == 0.
  // (Tasks 9 and 11 add encoder == 0 and camera == 0 with their plan flags set.)
}
```
- [ ] **Step 2: Run, verify fail.** `--gtest_filter='MetalProgramBufferOutputs.*'`. Expected: build FAIL (new API), then the first test FAIL at `sharedTexture.iosurfaceId != 0`, and the last FAIL (`preview == 1`: the full tick reads the slot today).
- [ ] **Step 3: Implement.** In `render()`, when a slot was admitted, skip the `fullTick` branch whatever the plan says: no `readPreviewViaGpuDownscale`, no `harvestAndKickFullResTap`, no `waitUntilCompleted`.
- [ ] **Step 4: Run, verify pass.** The filter, then `MetalProgramBuffer*` and `ProgramBufferIntegration.*`. Once in the ASan build dir (Stage 1 Task 6, Step 4): `MetalProgramBufferOutputs.*` with no report.
- [ ] **Step 5: Mutations.** Return the newest delivered frame from `latest()` (the "still sequence 1" assertion goes red). Skip the `Display` retain (the held-pixels test reads another colour). Retain `Display` after releasing `Delivered` (same test: `retain` is refused on a Free ticket, so the surface never updates). Join the export thread in `beginStop()` (the bounded-stop test goes red). Destroy the displaced `displayed` frame on the delivery thread (`MetalProgramBuffer.DeliveryThreadNeverRunsAFrameDestructor` goes red).
- [ ] **Step 6: Commit.** `feat(mac): display export from delivered Program slots; latest() follows the displayed frame`

### Task 4: No GPU wait on the render thread when buffered; monitors on their own queue (S4, part 2; PR-B)

**Files:**
- Modify: `native/src/compositor/MetalCompositorAdapter.mm` (`buildPipelineLocked`, `renderSecondaryPass`, `renderPassInto`, `acquireUploadSlot`, `recordSourceRead`), `native/src/compositor/MetalCompositorTestHooks.h`
- Test: `native/tests/MetalProgramBufferOutputsTest.mm`

**Route:** implementer opus — it changes which queue samples source textures and removes the waits that today hide GPU contention; reviewer opus, adversarial (source-slot fences across two queues; torn source pixels on Program).

**Interfaces:**
- Consumes: `SourceSlotFence` (`compositor/SourceUploadRing.h`): a slot is written only after every recorded reader command buffer completed, whatever queue it ran on. `compositor/CompositorFaultInjection.h` (today only included by Metal, never consulted).
- Produces, **only while the Program buffer is enabled and not failed** (`bufferEnabled_ && programBuffer_ && !programBuffer_->failed()`; gate off and failed keep today's behaviour exactly):
  - `monitorQueue_` (`[device_ newCommandQueue]`, created with the pipeline). Multiview, Preview and source-sheet passes encode on it.
  - `renderSecondaryPass(..., waitForCompletion, ...)` ignores `waitForCompletion`: it never calls `waitUntilCompleted`. The in-flight bound becomes non-blocking: `dispatch_semaphore_wait(monitorInflight_, DISPATCH_TIME_NOW)` on a semaphore of 2; when it is not available the pass is **skipped**: no encode, `monitorPassesSkipped_` + 1, and the previous `ProgramFrameSharedTexture` of that target is returned.
  - The returned `frameNumber` of a monitor surface is the frame number of the **last pass that completed** on that target (an atomic stored by the completion handler), not of the pass just encoded (G2). The surface id is stable; the shell samples it as it does today. A monitor can tear; that is UX scope and stays `displayPresentationVerified = false`.
  - `acquireUploadSlot`: the `Wait` action returns -1 instead of waiting (the existing scratch-upload fallback in `drawLayer` then uploads this frame's pixels to a transient texture; `stats_.scratchUploads` counts it). `recordSourceRead`: when the fence is full it returns false instead of waiting (same fallback). `sourceRingWaits_` must not grow while buffered (G3).
  - The monitor passes consult the fault seam: `if (compositor::monitorRenderStallArmed()) compositor::invokeMonitorRenderStall(compositor::MonitorPass::Multiview)` (and `Preview`) at the top of each pass, as `D3D11CompositorAdapter.cpp:694` and `:793` do. Gate on or off.
  - Hooks: `std::function<void()> stallMetalMonitorQueueForTest(modules::ICompositor&);` (as `stallMetalCompositorQueueForTest`, on `monitorQueue_`), `std::uint64_t metalRenderThreadGpuWaitsForTest(modules::ICompositor&);` (every `waitUntilCompleted` and every blocking semaphore wait executed inside `render`, `renderMultiview`, `renderPreview`, `renderSourceSheet`), `std::uint64_t metalMonitorPassesSkippedForTest(modules::ICompositor&);`, `bool waitForMonitorPassesForTest(modules::ICompositor&, std::uint64_t completed, int timeoutMs);` (real time as a ceiling only).
- Production path under test: `ICompositor::render` / `renderMultiview` / `renderPreview` as `MediaCore::renderProgramFrame` calls them.

- [ ] **Step 1: Write the failing tests.**

```cpp
TEST(MetalProgramBufferOutputs, MonitorPassesNeverWaitOnTheGpuWhenBuffered) {
  // gate on, ManualClockScope. auto release = stallMetalMonitorQueueForTest(c).
  // On a helper thread: 10 x { renderTimed(slot i); renderMultiview(mvPlan, frames); renderPreview(pvPlan, frames); }.
  // eventually(done, 2 s) is true (with a wait it never returns: the queue is held).
  // metalRenderThreadGpuWaitsForTest(c) == 0. metalMonitorPassesSkippedForTest(c) == 18 (20 passes issued, 2 admitted, none completes).
  // release(). gpuDone(c, 10): every Program slot still completed (Program is on the other queue).
}
TEST(MetalProgramBufferOutputs, AFullSourceRingFallsBackToAScratchUploadNotAWait) {
  // gate on. One CPU BGRA source with a new frameId on every tick, drawn by Program and by Multiview.
  // Hold the monitor queue and the Program GPU (holdGpu(of(c))) so no reader completes.
  // 6 ticks: metalSourceRingForTest(c, id).ringWaits == 0; sourceTexStats().scratchUploads >= 1;
  // release both; the delivered slot of the LAST tick shows that tick's source colour at its centre (not an older frame).
}
TEST(MetalProgramBufferOutputs, GateOffKeepsTheMonitorWaits) {
  // gate off: renderMultiview on a stalled queue_ does not return until released (assert via the helper-thread
  // pattern: not done after 200 ms, done after release). metalMonitorPassesSkippedForTest(c) == 0.
}
```
  The 18 depends on `monitorInflight_` starting at 2; the test names that constant (`kMonitorInflight`) rather than repeating the literal.
- [ ] **Step 2: Run, verify fail.** Expected: build FAIL (hooks), then the first test hangs to its 2 s ceiling and fails.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run, verify pass.** The filter; `MetalCompositor*`; `Metal*Pixel*`; the golden label. Also add `MetalProgramBufferOutputs.DISABLED_MonitorStallReport` (measurement only, used by Task 6): a 2 s loop on the real clock at 60 Hz, depth 2 then 3, with the fault seam stalling Preview by 25 ms on every pass; prints produced, delivered, underruns by reason and monitor passes skipped.
- [ ] **Step 5: Mutations.** Keep `waitForCompletion` for Preview (first test hangs). Make the in-flight wait blocking again (first test hangs). Wait in `acquireUploadSlot` (second test hangs). Apply the no-wait rule with the gate off (third test goes red). Encode monitors on `queue_` (first test's last line: Program slots do not complete while the stalled queue is shared).
- [ ] **Step 6: Commit.** `feat(mac): buffered render tick never waits on the GPU; monitor passes on their own queue`

### Task 5: The multiview PGM cell samples the delivered frame (S4, part 3; PR-B)

**Files:**
- Modify: `native/src/compositor/MetalProgramBuffer.h/.mm`, `MetalProgramBufferTestAccess.h`, `native/src/compositor/MetalCompositorAdapter.mm` (`drawLayer` / `resolveLayers`)
- Test: `native/tests/MetalProgramBufferOutputsTest.mm`

**Route:** implementer opus — a second lease kind taken on the delivery thread and a texture sampled across queues; reviewer opus, adversarial.

**Interfaces:**
- Consumes: the marker layer `MediaCore::buildMultiviewRenderPlan` emits when `programBufferFrames() > 0`: `layerId == "multiview-pgm:buffer-cell"`, `rect` = the PGM cell, `hasClipRect`, `borderStyle "none"` (`MediaCore.cpp:4089-4099`). Metal draws nothing for it today.
- Produces:
  - Buffer: at `Deliver`, in the `decide` leaf-lock section, if no monitor read is in progress: `release` the `Monitor` lease on the previously held ticket and `retain(ticket, Monitor)` on this one; otherwise leave the held ticket and `++displayBusy` (Windows counts both export branches there). So at most one slot carries a `Monitor` lease.
  - `struct MonitorImage { id<MTLTexture> texture = nil; std::int64_t frameNumber = 0; std::uint64_t deliverySequence = 0; std::int64_t deliveredAt100ns = 0; };`
  - `bool beginMonitorRead(MonitorImage& out);` (render thread; false before the first delivery, after stop and after failure; increments a reader count under the leaf lock). `void endMonitorRead();` (any thread: the monitor pass's completion handler; decrements). `finishStop()` releases the held lease.
  - Adapter: a layer whose id is exactly `multiview-pgm:buffer-cell` draws `MonitorImage.texture` into its rect with the textured pipeline at identity grade, and calls `endMonitorRead` from that pass's completion handler. With no image, it draws nothing (the cell shows the clear colour). The identity and age used are kept for diagnostics: `lastPgmCellSequence_`, `lastPgmCellAge100ns_`.
  - Test access: `static std::uint64_t monitorSequence(MetalProgramBuffer&);` (the delivery sequence of the held image, 0 if none).
- Production path under test: `renderMultiview` with the plan shape `MediaCore` emits.

- [ ] **Step 1: Write the failing tests.** The multiview plan is 1280x720 with one layer: id `multiview-pgm:buffer-cell`, rect `{0.5, 0, 0.5, 0.5}`, `hasClipRect` true with the same clip rect, `borderStyle "none"`, `order 0`. This is the shape `MediaCore.cpp:4092-4099` builds; state that in the test comment.

```cpp
TEST(MetalProgramBufferOutputs, PgmCellShowsTheDeliveredFrameNotTheProducedOne) {
  // slot 0 red: rendered, GPU done, delivered at 1'070'000'000. slot 1 green: rendered and GPU done, NOT yet due.
  // renderMultiview(marker plan); wait for that pass (waitForMonitorPassesForTest(c, 1, 5000)).
  // Multiview surface: pixel (960, 180) == 0xFFFF0000 (delivered red, although green is already rendered);
  //                    pixel (320, 540) == 0xFF0C1118 (outside the cell).
  // advanceAndDeliver(1'086'666'667, 2); renderMultiview; wait: pixel (960, 180) == 0xFF00FF00. monitorSequence == 2.
}
TEST(MetalProgramBufferOutputs, AMonitorReadInFlightKeepsItsSlotAndPinsOnlyOne) {
  // deliver slot 0 red. Stall the monitor queue; renderMultiview (a read is now in flight on the red slot).
  // 30 more paced slots delivered: every render admitted, underruns 0; monitorSequence stays 1.
  // release: pixel (960, 180) == 0xFFFF0000. Next delivery: monitorSequence follows it.
}
TEST(MetalProgramBufferOutputs, PgmCellIsEmptyBeforeTheFirstDeliveryAndAfterFailure) {
  // before any delivery: pixel (960, 180) == 0xFF0C1118. After failNextCompletion + one render: beginMonitorRead false,
  // the cell keeps the clear colour, renderMultiview still returns a surface.
}
```
- [ ] **Step 2: Run, verify fail** (build, then the first test reads the clear colour at (960, 180)).
- [ ] **Step 3: Implement.** **Step 4: Run, verify pass**; rerun Task 3's "never starves render" test with a monitor read also held: with `Display` and `Monitor` both pinned, 30 paced slots are still admitted (constraint 3).
- [ ] **Step 5: Mutations.** Sample `programTarget()` or the newest rendered slot (first test reads green). Take the `Monitor` lease per read instead of at `Deliver` (second test: the slot is Free and rewritten, the pixel is not red). Swap the held ticket while a read is in flight (second test). Leave the lease held after `finishStop()` (add `schedule` lease-count assertion through `scheduleCounters().occupancy == 0` after stop).
- [ ] **Step 6: Commit.** `feat(mac): multiview PGM cell samples the delivered Program slot under a monitor lease`. Open **PR-B (Tasks 3, 4, 5)**. PR body: what the monitor and PGM cell show under the gate, that tearing is possible and unverified, the lease budget, and the manual check below.
- [ ] **Step 7: Manual check (any load; record in the PR).** Run the app from the build with the gate on. Program monitor and PGM cell show Program; a Take reaches both about 50 ms later than Preview; `[program-buffer]` shows `status=running` and `displayBusy` near 0. Label: observed, not a performance verdict.

### Task 6: Measure S4 on a quiet Mac (S4 exit, S0 (c); results in PR-C)

**Files:**
- Create: `docs/qa/2026-12-mac-program-buffer-stage2.md` (section "S4")

**Route:** implementer opus — measurement on a quiet Mac, with validity rules to apply honestly; reviewer: the controller reads the raw logs against the table.

**Interfaces:**
- Consumes: PR-B merged; `scripts/mac-show-drill.py --load 8 --seconds 40` through a wrapper that sets the env (the wrapper pattern in `.superpowers/sdd/2026-12-02-mac-release-1.0.0/measurements.md`); the `[render]` stage lines of #1294 (`InflightWait`, `GpuWait`, `Upload`, `Encode` per pass); the `programBuffer` node of the core snapshot (the drill already reads it).
- Produces: one table per configuration (gate off; gate on depth 3; gate on depth 2), 5 valid runs each, alternating. Columns: start time, load before/after, valid, render `GpuWait` and `InflightWait` p50/max per pass, `coreMutex` over-budget share, `programBuffer` produced / delivered / underruns by reason / `deadlineMisses` / `displayBusy`, wake lateness p99 and max, `realtimePolicyApplied`, monitor passes skipped, scratch uploads.

- [ ] **Step 1.** Apply constraint 15. Build Release (`$B`); check the binary is the one just built (size and mtime).
- [ ] **Step 2.** Run the 15 drills. Then `native/build-metal/corevideo-native-tests --gtest_also_run_disabled_tests --gtest_filter='MetalProgramBufferOutputs.DISABLED_MonitorStallReport'` three times.
- [ ] **Step 3.** Write the section. State plainly, with numbers: (a) whether render-thread `GpuWait` is 0 in every buffered run (the claim Task 4 makes); (b) the `coreMutex` over-budget share with and without the gate (28 to 46 % was measured without it); (c) what a 25 ms Preview stall costs Program at depth 2 and 3 (the Windows unbuffered figure was 121 → 77 per 2 s); (d) any underrun, by reason. Missing evidence is written "unverified", with why.
- [ ] **Step 4.** If any buffered run has underruns on a valid quiet run, stop and report before Task 8: it is a finding about S4, not something S5 should build on.
- [ ] **Step 5: Commit** on the PR-C branch. `docs(qa): Mac Program buffer S4 measurements`

### Task 7: The per-output ledger and honest nulls (S8 skeleton; PR-C; shared code)

**Files:**
- Create: `native/src/core/ProgramOutputLedger.h` (header-only, portable C++17: no designated initializers), `native/tests/ProgramOutputLedgerTest.cpp`
- Modify: `native/src/modules/Interfaces.h` (`ProgramBufferDiagnostics`), `native/src/core/MediaCore.h/.cpp` (`renderVideoOutputTick`), `native/src/core/CoreStateCapture.cpp` (the `programBuffer` node), `native/src/compositor/MetalProgramBuffer.mm` (flags), `native/tests/ProgramBufferIntegrationTest.cpp`, `native/CMakeLists.txt`

**Route:** implementer opus — shared `native/src` code that ships on Windows, written on a Mac that cannot compile it for Windows; reviewer opus. **Windows CI must prove:** the whole native suite, and specifically `ProgramBufferIntegration.UnmeasuredTelemetryKeepsThePreviousNodeShape` (the D3D11 key set and every value type unchanged), `node --test scripts/tests/program-buffer-smoke.test.mjs` and `ContractParity.*`.

**Interfaces:**
- Consumes: `ProgramFrame::deliverySequence`, `timelineTimestamp100ns` (the scheduled deadline); the buffered branch of `MediaCore::renderVideoOutputTick` (`MediaCore.cpp:7970-8162`); Task 3's `displayExported`.
- Produces (`namespace corevideo::core`):
  - `enum class ProgramOutputId : std::uint8_t { Recording, Rtmp, Srt, Hls, Ndi, VirtualCamera, Display, MultiviewPgm, Count };` `const char* programOutputName(ProgramOutputId);` returning exactly `"recording"`, `"rtmp"`, `"srt"`, `"hls"`, `"ndi"`, `"virtualCamera"`, `"display"`, `"multiviewPgm"`.
  - `enum class ProgramOutputDrop : std::uint8_t { NoPicture, PoolExhausted, ConsumerQueueFull, ConsumerNotReady, EncoderBusy, AppendFailed, PacerRejected, Count };` with camelCase names (`"noPicture"`, ...).
  - `inline constexpr std::int64_t kProgramOutputAcceptBudget100ns = 166'667;` One 60 Hz period rounded up: "accepted before the next slot's deadline" (spec 6.7, decision D8). The only place the number appears.
  - `struct ProgramOutputRow { bool enabled = false; std::uint64_t eligible = 0, accepted = 0, completed = 0, missedDeadline = 0; std::array<std::uint64_t, std::size_t(ProgramOutputDrop::Count)> drops{}; std::int64_t maxLateness100ns = 0; std::int64_t firstFailureSequence = -1; const char* firstFailureReason = ""; std::int64_t lastSequence = 0; bool completedMeasured = false; const char* completionEvidence = "unverified"; std::uint64_t inFlight() const; };` `inFlight()` is `eligible - completed - sum(drops)`, 0 when `!completedMeasured`.
  - `class ProgramOutputLedger` (all atomics; one writer thread per method group, any reader):
    - `void setEnabled(ProgramOutputId, bool);` Enabling starts a new session: every count of that row returns to 0.
    - `void eligible(ProgramOutputId, std::int64_t deliverySequence);` Ignored while disabled.
    - `void accepted(ProgramOutputId, std::int64_t deliverySequence, std::int64_t timelineTimestamp100ns, std::int64_t acceptedAt100ns);` Lateness is `acceptedAt - timeline`. It is a missed deadline when lateness is **greater than** `kProgramOutputAcceptBudget100ns`.
    - `void dropped(ProgramOutputId, ProgramOutputDrop, std::int64_t deliverySequence, std::uint64_t count = 1);`
    - `void setCompleted(ProgramOutputId, std::uint64_t completedThisSession, const char* evidence);` The output's own counter, read at snapshot time; sets `completedMeasured`.
    - `void setConsumerDrops(ProgramOutputId, ProgramOutputDrop, std::uint64_t totalThisSession);` For losses the consumer counts itself (a sink queue drop); absolute, not incremental.
    - `ProgramOutputRow row(ProgramOutputId) const;`
    - The first failure is the first of: a missed deadline (`"missedDeadline"`) or any drop (its camelCase name).
  - `MediaCore`: owns one ledger. In the buffered branch, for each frame taken: `eligible` for each enabled output, then `accepted` after the call that hands the frame to that output returns (`encoder->submit`, `outputSender->sync`). Enabled sets follow `programOutputConfiguration_` and the recording state. No call is added to the unbuffered branch.
  - `ProgramBufferDiagnostics` additive: `bool displayUnconsumedMeasured = true, preparationMeasured = true, queueWaitMeasured = true;` (defaults keep D3D11 as it is). Metal sets `displayUnconsumedMeasured = false` (no keyed mutex: the shell's consumption cannot be seen, G5), `queueWaitMeasured = false`, and `preparationMeasured = false` until Task 11.
  - JSON, inside `programBuffer`:
    - `displayUnconsumed`, `prepared`, `lastPreparationMs`, `maxPreparationMs`, `lastQueueWaitMs`, `maxQueueWaitMs` become `null` when their flag is false. With the flags at their defaults the node is byte-identical to today.
    - Only when `telemetryMeasured`: `"displayExported"`, `"displayExportFailures"`, and `"outputs": [ ... ]`, one object per **enabled** output plus `display` and `multiviewPgm`: `{"id", "enabled", "eligible", "accepted", "completed" (null unless measured), "missedDeadline", "drops": {seven camelCase keys}, "maxLatenessMs" (null when `accepted == 0`), "firstFailure": {"sequence", "reason"} | null, "lastSequence", "inFlight" (null unless `completed` is measured), "completionEvidence"}`.
    - The `display` row: `eligible = delivered`, `completed = displayExported`, `drops.consumerNotReady = displayBusy`, `completionEvidence = "export-complete"`. `displayPresentationVerified` stays false.
- Production path under test: `MediaCore::renderVideoOutputTick` → `MediaCore::sessionState()` with the `BufferedCompositor` fake of `ProgramBufferIntegrationTest.cpp`.

- [ ] **Step 1: Write the failing tests.**

```cpp
TEST(ProgramOutputLedger, CountsLatenessDropsAndInFlightForOneSession) {
  ProgramOutputLedger l; const auto id = ProgramOutputId::Recording;
  l.eligible(id, 1);                                   // disabled: ignored
  l.setEnabled(id, true);
  for (std::int64_t s = 1; s <= 5; ++s) l.eligible(id, s);
  const auto t = [](std::int64_t s) { return 10'700'000 + (s - 1) * 166'667; };
  l.accepted(id, 1, t(1), t(1) + 100'000);
  l.accepted(id, 2, t(2), t(2) + 166'667);             // exactly on the budget: not a miss
  l.accepted(id, 3, t(3), t(3) + 166'668);             // 100 ns over: a miss
  l.accepted(id, 4, t(4), t(4) + 1);
  l.dropped(id, ProgramOutputDrop::NoPicture, 5);
  auto r = l.row(id);
  EXPECT_EQ(r.eligible, 5u); EXPECT_EQ(r.accepted, 4u); EXPECT_EQ(r.missedDeadline, 1u);
  EXPECT_EQ(r.maxLateness100ns, 166'668); EXPECT_EQ(r.lastSequence, 5);
  EXPECT_EQ(r.firstFailureSequence, 3); EXPECT_STREQ(r.firstFailureReason, "missedDeadline");
  EXPECT_FALSE(r.completedMeasured); EXPECT_EQ(r.inFlight(), 0u); EXPECT_STREQ(r.completionEvidence, "unverified");
  l.setCompleted(id, 3, "writer-append");
  r = l.row(id);
  EXPECT_EQ(r.completed, 3u); EXPECT_EQ(r.inFlight(), 1u);   // 5 eligible - 3 completed - 1 dropped
  l.setEnabled(id, false); l.setEnabled(id, true);
  EXPECT_EQ(l.row(id).eligible, 0u); EXPECT_EQ(l.row(id).firstFailureSequence, -1);
}
TEST(ProgramOutputLedger, NamesAreStable) {
  EXPECT_STREQ(programOutputName(ProgramOutputId::VirtualCamera), "virtualCamera");
  EXPECT_STREQ(programOutputName(ProgramOutputId::MultiviewPgm), "multiviewPgm");
}
```
  And in `ProgramBufferIntegrationTest.cpp`:
  - `OutputsAreAbsentUnlessTelemetryIsMeasured`: the fake reports `telemetryMeasured = false` and delivers 3 frames with recording on; `programBuffer` has no `outputs` key, and `displayUnconsumed` is the number 0 (the D3D11 shape).
  - `OutputsRowFollowsDeliveredFramesWhileRecording`: the fake reports `telemetryMeasured = true`, `displayUnconsumedMeasured = false`, and delivers frames with `deliverySequence` 1..3 and `timelineTimestamp100ns` 10'700'000, 10'866'666, 11'033'333; recording is started before the first; three `renderVideoOutputTick` calls. Then `programBuffer.outputs` has a row with `id == "recording"`, `eligible == 3`, `accepted == 3`, `lastSequence == 3`, `completed == null`, `inFlight == null`, `completionEvidence == "unverified"`; `displayUnconsumed == null`; and every key the previous-shape test pins is still present.
  - `ADisabledOutputHasNoRow`: no recording, no destinations: `outputs` holds only `display` and `multiviewPgm`.
- [ ] **Step 2: Run, verify fail** (`--gtest_filter='ProgramOutputLedger.*'`, then `ProgramBufferIntegration.*`): build FAIL, header missing.
- [ ] **Step 3: Implement.** **Step 4: Run, verify pass**: the two filters, the whole binary, `node contracts/generate.mjs --check`, `ContractParity.*`, `node --test scripts/tests/program-buffer-smoke.test.mjs`.
- [ ] **Step 5: Mutations.** Use `>=` for the deadline (the "exactly on the budget" line goes red). Count `eligible` while disabled. Publish `completed` as 0 when unmeasured (integration test: `completed == null` goes red). Publish `outputs` without `telemetryMeasured` (first integration test goes red). Publish `displayUnconsumed` as 0 on Metal.
- [ ] **Step 6: Commit.** `feat(core): per-output Program delivery ledger; unmeasured buffer fields publish null`

### Task 8: Recording consumes the delivered frame (S5a, S0 AVF counters; PR-C)

**Files:**
- Create: `native/src/compositor/MetalRecordingPool.h/.mm` (the `if(APPLE)` source list and the `-fobjc-arc` list; body under the same `#if` as `MetalProgramBuffer.mm`)
- Modify: `native/src/modules/Interfaces.h` (`CompositorRenderPlan`, `ProgramFrame`, `OutputSession`), `native/src/core/MediaCore.cpp` (one plan flag; the ledger pull), `native/src/compositor/MetalCompositorAdapter.mm`, `native/src/modules/AVFoundationEncoderAdapter.mm`
- Test: `native/tests/MetalProgramBufferOutputsTest.mm`, `native/tests/AvfEncoderRecordingTest.cpp` (uses `native/tests/AvfMp4Decode.h`)

**Route:** implementer opus — Metal and CoreVideo resource lifetime across the render thread, the FIFO, the sink queue and the writer, and it decides what is in the file; reviewer opus, adversarial (Review Focus 1, 3, 4); fable after two failed rounds. **Windows CI must prove:** the suite compiles and passes with the three additive `Interfaces.h` fields and the one `MediaCore.cpp` line (D3D11 ignores the flag).

**Interfaces:**
- Consumes: `AsyncEncoderSink::Options::maxVideoQueue` (6, `AsyncEncoderSink.h:66`); `RecordingPtsClock::videoPts`; Task 7's ledger.
- Produces:
  - `CompositorRenderPlan::programRecordingDerivative` (`bool`, default false). `MediaCore::renderProgramFrame` sets it when `recordingStatus_` is `"recording"` or `"warning"`, next to `fullProgramReadback`.
  - `ProgramFrame::recordingPixelBuffer` (`std::shared_ptr<const void>`, default null): on macOS a retained `CVPixelBufferRef` holding this frame's Program at canvas size, BGRA. In-process only, never serialized. Cleared by nothing in the buffer: it travels with the stored frame and its copies.
  - `core::recordingPoolCapacity(int depth)` in `ProgramBufferSchedule.h`: `deliveredFifoCapacity(depth) + kRecorderQueueDepth + 2` with `inline constexpr int kRecorderQueueDepth = 6;` (FIFO entries, the sink queue, one in the writer, one being written). Depth 3 gives 13; depth 2 gives 12.
  - `class MetalRecordingPool`: `static std::shared_ptr<MetalRecordingPool> create(id<MTLDevice>, int width, int height, int capacity, std::string& error);` (allocates every buffer now: `CVPixelBufferCreate` with `kCVPixelBufferIOSurfacePropertiesKey` and `kCVPixelBufferMetalCompatibilityKey`, and one `MTLTexture` per buffer over its IOSurface). `struct Lease { id<MTLTexture> texture = nil; std::shared_ptr<const void> pixelBuffer; }; std::optional<Lease> acquire();` (render thread; never blocks, never allocates a buffer; nullopt when all are out). The `pixelBuffer`'s last release returns the buffer to the pool, from any thread, without touching Metal. `std::uint64_t exhausted() const; std::size_t bytes() const;`
  - Adapter: the pool belongs to the buffer generation and is created with it (startup, and `prepareGenerationJob` off the render thread). In `render()`, when a slot was admitted and `renderPlan.programRecordingDerivative`: `acquire()`; on success encode one blit, slot texture → pool texture, **into the slot's command buffer before `commitFrame`**, and set `frame.recordingPixelBuffer`. On nullopt the frame is committed without it and `recordingPoolExhausted` + 1 (additive `ProgramBufferDiagnostics` field; joins `addCounters`; published in the `recording` row as `drops.poolExhausted`). So one GPU completion proves the Program pass and the recording copy.
  - `OutputSession` additive: `int64_t recordingDroppedNotReady = 0, recordingDroppedNoPicture = 0, recordingAppendFailures = 0;` reset by `start()` with the rest of `session_`.
  - `AVFoundationEncoderSink::submit(const ProgramFrame&)`:
    - **Buffered frame** (`frame.recordingPixelBuffer` set): PTS = `clock_.videoPts(frame.timelineTimestamp100ns, frame.frameNumber)`; append the pixel buffer itself with `AvfMp4Writer::appendPixelBuffer(CVPixelBufferRef, int64_t pts100ns, std::string& error)` (no copy; the writer scales only if the sizes differ, as today).
    - **Buffered frame with no picture** (`frame.deliverySequence > 0 && frame.programTick > 0` and no pixel buffer): `recordingDroppedNoPicture` + 1; nothing is written. Never the preview, never `programFullBgra` of another frame.
    - **Writer not ready** (`readyForMoreMediaData == NO`), buffered or not: wait on the writer thread up to `kWriterReadyWaitMs = 8` in 1 ms steps, then drop and `recordingDroppedNotReady` + 1 (D8: bounded wait, then a counted drop). The existing `return true` at `:217` and `:302` becomes this.
    - **Unbuffered empty tap** (`:786`): `recordingDroppedNoPicture` + 1 except on the first submit after `start()` (the tap publishes one frame late by design; that one is not a loss).
    - An append failure also counts `recordingAppendFailures`.
  - `MediaCore` snapshot path: `ledger.setCompleted(Recording, session.recordingVideoFrameCount, "writer-append")`, and `setConsumerDrops` for `ConsumerNotReady`, `NoPicture`, `AppendFailed` from the three new fields and `ConsumerQueueFull` from the async sink's dropped-video count for this session.
- Production path under test: `render` → `takeDeliveredProgramFrame` → `AsyncEncoderSink::submit` → `AVFoundationEncoderSink::submit`.

- [ ] **Step 1: Write the failing tests.**

```cpp
TEST(MetalProgramBufferOutputs, RecordingDerivativeCarriesTheDeliveredFramesPixels) {
  // gate on, depth 3; every plan has programRecordingDerivative = true. Slots 0 red, 1 green, 2 blue; deliver; take 3.
  // Each frame: recordingPixelBuffer != nullptr; CVPixelBufferGetWidth/Height == 1920/1080; format kCVPixelFormatType_32BGRA;
  //   centre pixel 0xFFFF0000 / 0xFF00FF00 / 0xFF0000FF. Keep frame 0; render and deliver 12 more slots; its centre pixel is still red.
  // A plan WITHOUT the flag: recordingPixelBuffer == nullptr and no pool buffer is taken.
}
TEST(MetalProgramBufferOutputs, RecordingPoolExhaustionCostsOnlyTheRecordingPicture) {
  // depth 3 (pool 13). Deliver 14 slots, taking each frame and keeping all of them. Frames 1..13 carry a pixel buffer;
  // frame 14 does not. diagnostics: delivered 14, underruns 0, recordingPoolExhausted 1.
  // Drop frame 1; the next delivered frame carries a pixel buffer again.
}
TEST(MetalProgramBufferOutputs, ResizeGivesTheNewGenerationItsOwnPool) {
  // deliver 2 at 1920x1080, keep one frame; render 1280x720 until a delivered frame is 1280 wide (GenerationClockScope);
  // its pixel buffer is 1280x720; the kept 1080p pixel buffer is still readable and still its colour.
}
```
  In `AvfEncoderRecordingTest.cpp` (no wall-clock assertion; if a run takes over 2 s, move it to `COREVIDEO_REALTIME_TEST_FILTER` and say so):
  - `BufferedFramesAreMuxedOnceEachWithDeadlinePts`: build 30 BGRA `CVPixelBuffer`s, 1920x1080, each painted with the counter bands for identity i = 1..30 (`deliveryCounterBit`; white 255, black 0). Submit 30 `ProgramFrame`s with `recordingPixelBuffer`, `frameNumber = programTick = deliverySequence = i`, `timelineTimestamp100ns = 10'700'000 + (i - 1) * 166'667` (the last one 15'533'343), through an `AsyncEncoderSink` wrapping the real sink; stop. `decodeMp4VideoToBgra`: 30 frames; the identity decoded from frame k (rows 16 and 1064, threshold 128) is k + 1. `mp4TrackExtents(...).video`: `samples == 30`, `lastPts - firstPts` within 1 ms of 0.4833343 s. Session: `recordingDroppedNoPicture == 0`, `recordingDroppedNotReady == 0`.
  - `ABufferedFrameWithNoPictureIsCountedNotFilled`: as above but frames 10 and 11 carry no pixel buffer (and a 320x180 `preview` filled with white). 28 samples; decoded identities are 1..9 then 12..30; no decoded frame is the white thumbnail; `recordingDroppedNoPicture == 2`; the PTS gap between identities 9 and 12 is 50 ms ± 1 ms (three periods).
  - `AnUnbufferedEmptyTapIsCountedAfterTheFirstFrame`: gate-off shaped frames (`deliverySequence == 0`), the first and the fifth with an empty `programFullBgra`: `recordingDroppedNoPicture == 1`.
- [ ] **Step 2: Run, verify fail.** Build FAIL (new fields), then with stubs: the first adapter test fails at `recordingPixelBuffer != nullptr`; the AVF test has 0 samples.
- [ ] **Step 3: Implement.** **Step 4: Run, verify pass**: `MetalProgramBufferOutputs.*`, `AvfEncoderRecording*`, the `realtime` label once locally (`ctest --test-dir native/build-metal -L realtime`), `ProgramBufferIntegration.*`.
- [ ] **Step 5: Evidence on a quiet Mac (constraint 15), recorded in `docs/qa/2026-12-mac-program-buffer-stage2.md` "S5a".** `node scripts/qa/mac-buffer-output-verdict.mjs --build-dir native/build-metal --depth 3 --outputs recording --seconds 60 --out <scratchpad>`, then `--depth 2`; three valid runs each. Required for each: exit 0; identities consecutive (the counter is the Program tick); `count` equals the row's `completed`; `ptsGaps == 0`. A run that fails is recorded with its reasons, not rerun until green. This replaces the red output kept in Task 2 Step 6.
- [ ] **Step 6: Mutations.** Blit after `[cb commit]` in a second command buffer (the retained-pixel assertion can pass by luck: instead assert with `holdGpu` that the pixel buffer is not readable as that colour before the slot completes; write that assertion and confirm it goes red). Hold a slot lease instead of a pool buffer (add: 30 paced slots with every frame kept → `underruns == 0`; it goes red). Fall back to `preview` when there is no picture (the thumbnail test goes red). Stamp PTS with arrival time (the 0.4833343 s span goes red). Drop the not-ready wait to an immediate drop: confirm by code reading only (no deterministic test can force AVAssetWriter back-pressure; say so in the report).
- [ ] **Step 7: Commit and open PR-C (Tasks 6, 7, 8).** `feat(mac): Program recording muxes delivered frames from a pixel-buffer derivative; writer loss is counted`

### Task 9: The stream encoder reads the delivered slot under a lease (S5b, part 1; PR-D)

**Files:**
- Modify: `native/src/compositor/MetalProgramBuffer.h/.mm`, `MetalProgramBufferTestAccess.h`, `native/src/compositor/MetalCompositorAdapter.mm`, `native/src/modules/Interfaces.h` (`ProgramFrameSharedTexture`, `ProgramBufferDiagnostics`, `OutputSender`), `native/src/modules/GpuVideoEncoder.h`, `native/src/modules/VideoToolboxGpuVideoEncoder.h/.mm`, `native/src/modules/RtmpOutputSenderAdapter.cpp` (`submitFrameToGpuEncoder`, the snapshot), `native/src/core/CoreStateCapture.cpp`
- Test: `native/tests/MetalProgramBufferOutputsTest.mm`, `native/tests/VideoToolboxGpuVideoEncoderTest.mm`

**Route:** implementer opus — a slot lease handed across four threads (delivery, video-out, encoder queue, VideoToolbox callback); a leak pins a slot for good, a double release rewrites pixels under the encoder; reviewer opus, adversarial; fable after two failed rounds. **Windows CI must prove:** the suite compiles and passes with `lease` added to two structs and `framesSkipped()` added to `GpuVideoEncoder` with a default.

**Interfaces:**
- Consumes: `schedule.retain/release(ticket, ProgramLeaseKind::Encoder)`; `core::kEncoderSlotHeadroom` (2) and VideoToolbox's `kMaxInFlight` (2); the encoder's existing protocol: it waits until `publishedFrameNumber >= frameNumber`, takes an IOSurface use count, and rechecks `== frameNumber` (`VideoToolboxGpuVideoEncoder.mm:199-231`).
- Produces:
  - `MetalProgramBuffer::CommitOptions { bool encoderSurface = false; };` and `void commitFrame(const Slot&, id<MTLCommandBuffer>, modules::ProgramFrame, CommitOptions = {});` The adapter passes `encoderSurface = renderPlan.encoderTextureExport`.
  - Each slot has one `std::shared_ptr<std::atomic<std::int64_t>> published`, allocated at `create()`: set to `-2` in `beginFrame`, set to the frame's `frameNumber` by the completion handler.
  - **Grant, on the delivery thread, in the `decide` leaf-lock section, before the FIFO push:** if the frame asked for an encoder surface and fewer than `kEncoderSlotHeadroom` encoder leases are outstanding, `retain(ticket, Encoder)` and mark the `DeliveredRef` granted; otherwise `encoderLeaseRefusals` + 1. No allocation.
  - `stamp()` (consumer thread) turns a granted ref into `out.encoderSharedTexture = {"", slotIosurfaceId, width, height, "B8G8R8A8_UNORM", frameNumber, published}` plus `out.encoderSharedTexture.lease`, a `std::shared_ptr<const void>` whose last release calls `Shared::releaseEncoderLease(ticket)` (leaf lock; valid after the buffer object is gone). A granted ref that is never stamped (FIFO drop, carry-over drop, stop drain) is released by the buffer, after it has left the take mutex. **Exactly one release on every path.**
  - `ProgramFrameSharedTexture::lease` and `GpuVideoEncoderFrame::lease` (`std::shared_ptr<const void>`, in-process, not serialized). `submitFrameToGpuEncoder` copies it. `VideoToolboxGpuVideoEncoder` keeps it in its `FrameContext` and drops it in the output callback, or at once on every skip path.
  - `GpuVideoEncoder`: `[[nodiscard]] virtual std::optional<std::int64_t> framesSkipped() const { return std::nullopt; }` VideoToolbox overrides it (its existing counter). `OutputSender::encoderFramesSkipped` (`std::optional<std::int64_t>`), published next to `framesPacerRejected` only when it has a value. The stream rows of the ledger pull `drops.encoderBusy = encoderFramesSkipped` and `drops.pacerRejected = framesPacerRejected`; `completed = framesSent`, `completionEvidence = "encoder-input-accepted"` (local acceptance only; `destinationCompletionVerified` stays false).
  - `ProgramBufferDiagnostics` additive: `encoderLeasesGranted`, `encoderLeaseRefusals` (join `addCounters`; published in `programBuffer` when measured). A refusal is a lost stream picture and goes to each enabled stream row as `drops.encoderBusy` too.
  - Adapter: when a slot was admitted, `exportEncoderTexture` does not run (no ring blit, no ring build). `encoderExporting()` reports whether the newest delivered frame was granted a lease. The three-slot ring stays for the gate-off path.
- Production path under test: `render` → `takeDeliveredProgramFrame` → `RtmpOutputSender::sync` → `GpuVideoEncoder::submit`.

- [ ] **Step 1: Write the failing tests.** Plans have `encoderTextureExport = true`.

```cpp
TEST(MetalProgramBufferOutputs, AStalledStreamConsumerPinsAtMostTwoSlots) {
  // depth 3. Deliver 7 slots (red, green, then five other colours) without taking: the FIFO (5) drops sequences 1 and 2.
  // Grants happen before the push, so: granted 1 and 2, refused 3, 4, 5 and 6 (two still out), granted 7 (1 was dropped).
  // diagnostics: encoderLeasesGranted 3, encoderLeaseRefusals 4, underruns 0, overflows 2.
  // take five frames (sequences 3..7): only sequence 7 has encoderSharedTexture.iosurfaceId != 0 and a lease;
  //   its publishedFrameNumber->load() == its frameNumber. Then 30 more paced slots: every render admitted.
}
TEST(MetalProgramBufferOutputs, TheLeasedSlotKeepsItsPixelsUntilTheLeaseIsDropped) {
  // deliver slot 0 red; take it, keep the frame. 12 more paced slots delivered and taken (their leases dropped at once).
  // IOSurfaceLookup(kept.encoderSharedTexture.iosurfaceId): centre pixel 0xFFFF0000; published == kept.frameNumber.
  // Drop the kept frame; after 8 more slots that surface has been rewritten (published != the kept frameNumber).
}
TEST(MetalProgramBufferOutputs, EncoderLeasesAreReleasedByStopAndAcrossAResize) {
  // (a) deliver 2 with leases, never take, stopProgramDelivery(): no crash, status "stopped".
  // (b) GenerationClockScope: deliver 2 with leases untaken, resize to 1280x720; the carried-over frames, once taken,
  //     still carry their leases and their 1080p pixels; dropping them returns the old generation's leases.
}
```
  Extend `NoEnabledOutputReadsTheLiveTargetWhenBuffered`: with `encoderTextureExport = true`, `bufferedLiveReadsForTest(c).encoder == 0` and `encoderExportShedFrames()` does not move.
  Add `HolderInventoryFitsCapacityAtBothDepths`, for depth 2 and depth 3: pin every optional holder at once (`holdDisplayExport` with a frame in it, a monitor read in flight on a stalled monitor queue, two taken frames kept with their encoder leases). Then 30 slots in the worst-case order: slot s is **rendered first** at manual time `anchor + s * 1e9 / 60`, and only then is the clock advanced to that same instant's due deadline (slot s - depth). Every render is admitted (`missesOf(c, NoCapacity) == 0`, `underruns == 0`). Then hold one slot's GPU completion (which also holds every later command buffer on that queue) until its deadline has been decided, with all four still pinned; render the next slot, and only then release the hold and advance: exactly one underrun (`GpuLate`), and that next render was admitted (the spare). With `kProgramSlotHeadroom` put back to 3, that last assertion goes red; list it as a mutation.
  In `VideoToolboxGpuVideoEncoderTest.mm`: `TheLeaseIsHeldThroughTheEncodeAndReleasedOnce` (a lease whose deleter increments a counter; counter 0 until the encoded chunk for that frame is delivered to the sink, then 1) and `ASkippedFrameReleasesItsLeaseAtOnceAndIsCounted` (three submits with the encoder's queue blocked: the third returns true, `*framesSkipped() == 1`, its lease counter is 1 immediately).
- [ ] **Step 2: Run, verify fail.** **Step 3: Implement.** **Step 4: Run, verify pass**: the two files' filters, `MetalProgramBuffer*`, and once under ASan.
- [ ] **Step 5: Mutations.** Grant after the FIFO push (the 7-slot fixture gives granted 4, refused 3). Let FIFO entries keep leases with no cap (the 30-slot tail refuses renders). Release the lease in `submit()` instead of the output callback (VideoToolbox test: counter 1 before the chunk). Do not release on FIFO drop (granted stays 2 in the 7-slot fixture). Release twice (ASan or the schedule's lease count: add `scheduleCounters().occupancy == 0` after everything is dropped). Keep the ring blit when buffered (`encoder == 0` goes red).
- [ ] **Step 6: Commit.** `feat(mac): GPU stream encodes the delivered Program slot under a bounded encoder lease`

### Task 10: Stream timing with a buffered Metal tap (S5b, part 2; S1-E1; PR-D; shared code)

**Files:**
- Modify: `native/src/modules/ProgramStreamClock.h`, `native/src/core/StreamAudioAlignmentPolicy.h`, `native/src/modules/RtmpOutputSenderAdapter.cpp` (`:1002`, `:1785`), `native/src/modules/Interfaces.h` (`OutputDestinationSettings`, `ICompositor`), `native/src/core/MediaCore.cpp` (`:2664`), `native/src/compositor/MetalCompositorAdapter.mm` (one override), `scripts/validate-gpu-encode.mjs`, `scripts/qa/mac-buffer-output-verdict.mjs`
- Test: `native/tests/ProgramStreamClockTest.cpp`, `native/tests/StreamAudioAlignmentPolicyTest.cpp`, the sender test file that already calls `setGpuVideoEncoderFactoryForTest` (`git grep -l setGpuVideoEncoderFactoryForTest origin/main -- native/tests`)

**Route:** implementer opus — shared stream-timing code; a wrong sign puts audio and video apart on air on either platform; reviewer opus, adversarial. **Windows CI must prove:** every existing `StreamAudioAlignmentPolicy.*`, `ProgramStreamClock.*` and sender test passes unchanged (the new parameter defaults to today's behaviour; D3D11 frames have `programTick == 0`, so the slot clock still runs for them).

**Interfaces:**
- Consumes: `ProgramSlotClock` (`ProgramStreamClock.h:210`); `chooseStreamVideoPacing`; VideoToolbox PTS = `programTick / 60` (already keeps skipped slots).
- Produces:
  - `[[nodiscard]] inline bool useDeliverySlotClock(std::int64_t deliverySequence, std::int64_t programTick) { return deliverySequence > 0 && programTick == 0; }` in `ProgramStreamClock.h`. The `observe` call at `RtmpOutputSenderAdapter.cpp:1002` is guarded by it. A frame stamped with a Program tick already carries its skipped slots; observing it would shift video a second time after any skipped slot (S1-E1). With nothing observed, `kFor` returns nullopt and `applySlotCorrection` does nothing.
  - `gpuStreamAudioStartupSkipSamples(bool gpuDirect, int programBufferFrames, int sampleRate, int channels, bool gpuTapBuffered = false)`: returns 0 when `gpuTapBuffered`. The comment is rewritten: the skip exists because the Windows GPU encoder reads the live texture; a tap that carries buffered pixels is already delayed like the audio.
  - `ICompositor::encoderTextureIsBuffered() const` (default false; Metal returns `bufferEnabled_`). `OutputDestinationSettings::gpuTapBuffered` (default false), set by `MediaCore` beside `programBufferFrames` (`MediaCore.cpp:2664`). The sender passes it at `:1785`.
  - `validate-gpu-encode.mjs`: new flags `--program-buffer 2|3` (sets the gate and the depth env) and `--pixel-identity` (sets the counter env and judges the received capture with `recording-pixel-verdict.py --allow-container ts|flv --step <60/fps>`). It prints the stream row of `programBuffer.outputs`. `mac-buffer-output-verdict.mjs` wires `srt`, `rtmp`, `hls` to it.
- Production path under test: `RtmpOutputSender::sync` → encoder submit; and the local-sink run.

- [ ] **Step 1: Write the failing tests.**

```cpp
TEST(ProgramStreamClock, TheSlotClockRunsOnlyForBufferedFramesWithoutAProgramTick) {
  EXPECT_FALSE(useDeliverySlotClock(7, 9));   // Metal buffered: the tick is the timestamp
  EXPECT_TRUE(useDeliverySlotClock(7, 0));    // D3D11 buffered: unchanged
  EXPECT_FALSE(useDeliverySlotClock(0, 0));   // unbuffered
  EXPECT_FALSE(useDeliverySlotClock(0, 9));
}
TEST(ProgramStreamClock, ObservingTickStampedFramesWouldShiftVideoTwice) {
  // Documents the defect the guard prevents. Frames 1, 2, 3 delivered at ticks 1, 2, 5 (two slots skipped):
  // timeline100ns = 10'700'000, 10'866'666, 11'366'666 (depth 3, anchor 1'020'000'000, slots 0, 1, 4).
  // K = timeline - frame * 10'000'000 / 60: 10'533'334, 10'533'333 (same slot as frame 1: not stored), 10'866'666.
  ProgramSlotClock clock;
  clock.observe(1, 10'700'000, 60); clock.observe(2, 10'866'666, 60); clock.observe(3, 11'366'666, 60);
  EXPECT_EQ(*clock.kFor(3) - *clock.kFor(2), 333'332);   // two slots: the shift VideoToolbox's tick PTS already carries
  // With the guard nothing is observed for tick-stamped frames, so the sender's clock stays empty:
  ProgramSlotClock guarded;
  if (useDeliverySlotClock(1, 1)) guarded.observe(1, 10'700'000, 60);
  if (useDeliverySlotClock(2, 2)) guarded.observe(2, 10'866'666, 60);
  if (useDeliverySlotClock(3, 5)) guarded.observe(3, 11'366'666, 60);
  EXPECT_FALSE(guarded.kFor(3).has_value());
}
TEST(StreamAudioAlignmentPolicy, ABufferedGpuTapSkipsNoStartupAudio) {
  EXPECT_EQ(gpuStreamAudioStartupSkipSamples(true, 3, 48000, 2), 4800u);         // Windows: unchanged
  EXPECT_EQ(gpuStreamAudioStartupSkipSamples(true, 3, 48000, 2, true), 0u);
  EXPECT_EQ(gpuStreamAudioStartupSkipSamples(true, 2, 48000, 2, false), 3200u);
  EXPECT_EQ(gpuStreamAudioStartupSkipSamples(true, 2, 48000, 2, true), 0u);
  EXPECT_EQ(gpuStreamAudioStartupSkipSamples(false, 3, 48000, 2, true), 0u);
}
```
  Sender level, if `sync()` reaches the encoder submit with the fake encoder in that test file: three frames shaped as above with `programTick` 1, 2, 5 leave the published slot-shift count (`RtmpOutputSenderAdapter.cpp:3469`) at 0; the same three with `programTick = 0` raise it to 1. If the harness cannot get past the FFmpeg-runtime early returns, say so in the report: the two unit tests above are then the unit proof and Step 4 plus Task 14 are the production-path proof.
- [ ] **Step 2: Run, verify fail.** **Step 3: Implement.**
- [ ] **Step 4: Evidence on a quiet Mac, recorded under "S5b".** For each of `h264`/SRT/60, `hevc`/RTMP/60 and `h264`/SRT/30, at depth 3 and depth 2, three valid runs: `COREVIDEO_FAKE_ENGINE_FPS=60 node scripts/validate-gpu-encode.mjs --build-dir native/build-metal --codec <c> --sink-protocol <p> --fps <f> --program-buffer <d> --pixel-identity --keep`. Required: received identities consecutive (step 1 at 60, step 2 at 30), `ptsGaps == 0`, `framesPacerRejected == 0`, `encoderFramesSkipped == 0`, `encoderLeaseRefusals == 0`, `programBuffer.underruns` flat. Local listeners only. The frames after the last received picture (0 to 13 in the 2026-12-02 runs) are reported, not excused.
- [ ] **Step 5: Mutations.** Guard with `programTick > 0` inverted (first unit test). Return the skip when `gpuTapBuffered` (third test). Default the parameter to true (the Windows line `4800u` goes red).
- [ ] **Step 6: Commit and open PR-D (Tasks 9, 10).** `fix(stream): tick-stamped buffered frames bypass the slot clock; a buffered GPU tap skips no startup audio`

### Task 11: Preparation thread; the camera feed leaves at delivery (S5c, part 1; PR-E)

**Files:**
- Modify: `native/src/compositor/MetalProgramBuffer.h/.mm`, `MetalProgramBufferTestAccess.h`, `native/src/compositor/MetalCompositorAdapter.mm`, `native/src/core/MediaCore.cpp` (ledger pull for the camera row only)
- Test: `native/tests/MetalProgramBufferOutputsTest.mm`

**Route:** implementer opus — two new threads, Ready now depends on CPU work, and bytes are copied from buffers the GPU rewrites when a slot is reused; reviewer opus, adversarial (Review Focus 3 and 4); fable after two failed rounds.

**Interfaces:**
- Consumes: the schedule's `GpuComplete` → `Ready` split and its `PreparationLate` miss (built in Stage 1, unused until now); the camera kernel `vcamBgraToNv12` and its 1920x1080 BT.601 video-range output with GPU mirror (`MetalCompositorAdapter.mm`, the vcam tap); `ICompositor::IdentifiedVcamFrameSink(nv12, width, height, programSequence, deliveredAt100ns)`.
- Produces:
  - `struct ProgramDerivatives { modules::ICompositor::VcamFrameBuffer cameraNv12; std::shared_ptr<const std::vector<std::uint8_t>> cpuBgra; int cpuWidth = 0, cpuHeight = 0; };`
  - `using PrepareFn = std::function<bool(ProgramDerivatives& out)>;` added to `CommitOptions` as `prepare`. Null means Ready at GPU completion, as before.
  - **Preparation thread** (owned by the outer buffer, joined by `finishStop()`; serial; in commit order, which is slot order): the completion handler calls `gpuCompleted` and, when the ticket has a `prepare`, queues the ticket in a fixed ring and wakes this thread instead of calling `ready`. The thread runs `prepare(out)` with no lock held, then under the leaf lock: **only if the ticket's revision is unchanged and it is still `GpuComplete`**, it stores `out` beside the stored frame and calls `ready(ticket, now)`. Otherwise the result is dropped: the slot was decided as a miss and may already be rendering another frame (Review Focus 4). `prepared`, `lastPreparationMs`, `maxPreparationMs` are filled and `preparationMeasured` becomes true.
  - A frame whose preparation is not finished at its deadline is a `PreparationLate` miss for every output (spec 6.4). A `prepare` that returns false makes the frame Ready without that derivative; the output that wanted it counts `noPicture`.
  - **Camera hand-off thread** (owned and joined the same way): `using CameraSink = std::function<void(const modules::ICompositor::VcamFrameBuffer&, std::int64_t frameNumber, std::int64_t deliveredAt100ns)>; void setCameraSink(CameraSink);` (before the first admission). At `Deliver` the delivery thread copies the frame's `cameraNv12` pointer (a refcount, no allocation) into a fixed ring of `deliveredFifoCapacity(depth)` entries and notifies; when the ring is full it counts `cameraHandoffDrops` and drops the newest. The hand-off thread calls the sink and destroys what it displaced. The delivery thread itself never calls the sink: the publisher's latest-slot replace frees a 3 MB frame in its caller (G6).
  - The camera NV12 is **never** put in `ProgramFrame::programNv12Shared`: it is mirrored, 1080p and BT.601, and NDI and the raw stream would pick it up as Program (spec 6.2).
  - Adapter: per-slot-index derivative buffers (`id<MTLBuffer>`, shared storage: NV12 3'110'400 bytes; BGRA `width * height * 4`), allocated off the render thread by the preparer worker the first time a plan asks, and released with the generation. Until they exist, frames carry no derivative and nothing is counted (the same rule as today's camera preparation). When a slot was admitted, `renderPlan.vcamNv12Tap` is set, a sink is installed and the buffers exist: encode the camera kernel into **the slot's command buffer** targeting that slot's NV12 buffer, and give `commitFrame` a `prepare` that copies it once into an immutable vector taken from a recycling pool (no per-frame 3 MB allocation). `dispatchVcamTap()` is not called for an admitted slot. The buffer's `CameraSink` calls the installed vcam sink under `vcamSinkMutex_` with `frameNumber` and `deliveredAt100ns`.
  - Ledger `virtualCamera` row: `eligible` pushed by `MediaCore` per delivered frame while the camera is enabled; `completed` pulled from the camera sink's enqueue-accepted count, `completionEvidence = "cmio-enqueue"`; `drops.consumerQueueFull` = `cameraHandoffDrops` + the publisher's replaced count + the sink's queue-full count; `drops.noPicture` from false `prepare`s.
  - Test access: `static std::function<void()> holdPreparation(MetalProgramBuffer&);` (the preparation thread pauses before its next `prepare`), `static std::uint64_t preparedCount(MetalProgramBuffer&);`.
- Production path under test: `setIdentifiedVcamFrameSink` + `render` → delivery → the sink, as `MediaCore::installCompositorVcamSink` wires it.

- [ ] **Step 1: Write the failing tests.** Gate on, counter env on, mirror off, canvas 1920x1080 (the kernel's exact path), depth 3, manual clock, plans with `vcamNv12Tap = true`. The test sink records `{programSequence, deliveredAt100ns, clock.nowNs() at the call, decodeDeliveryCounter(Y plane, 1920, 1080, stride 1920)}`. Render one warm-up tick first and wait until the derivative buffers exist (`eventually`), so slot numbering below starts after preparation.

```cpp
TEST(MetalProgramBufferOutputs, CameraFramesLeaveAtDeliveryWithTheirOwnPixels) {
  // six slots s0..s5 rendered, GPU done, preparedCount == 6. Before any advance the sink has no call.
  // Advance to each deadline in turn. The sink gets exactly six calls, in order; for call i:
  //   programSequence == frameNumber of slot i; the decoded counter == that frame's programTick;
  //   the recorded clock at the call >= that slot's deadline; deliveredAt100ns * 100 >= deadline - 100.
  // vcamDispatchSkipped() == 0. bufferedLiveReadsForTest(c).camera == 0.
}
TEST(MetalProgramBufferOutputs, AnUnderrunSendsTheCameraNothingForThatSlot) {
  // holdGpu on slot 2's commit; release it after its deadline has been decided. The sink receives slots 0, 1, 3, 4, 5:
  // five calls, no repeat, no late slot 2. diagnostics: underruns 1.
}
TEST(MetalProgramBufferOutputs, PreparationLateIsAMissForEveryOutput) {
  // auto release = holdPreparation(of(c)); slot 0 rendered, GPU done; advance past its deadline.
  // misses: missPreparationLate == 1 (missesOf(c, PreparationLate)); take(f, 20) false; the sink has no call.
  // release(): still nothing delivered for slot 0 (never late).
}
TEST(MetalProgramBufferOutputs, AReusedSlotNeverGetsAnotherFramesDerivative) {
  // hold preparation on slot 0 (tick T0); let it miss; render and deliver 8 more slots WITHOUT camera demand so the
  // preparation thread stays parked and slot 0's index is re-admitted; then one slot WITH demand on that index (tick T9).
  // Release the hold. The only camera calls are for the later frame, and its decoded counter == T9, never T0.
}
TEST(MetalProgramBufferOutputs, ASlowCameraSinkNeverDelaysDelivery) {
  // the sink blocks on a test latch. 30 paced slots: delivered 30, underruns 0, cameraHandoffDrops == 30 - 1 - 5
  // (one in the sink, five in the ring of deliveredFifoCapacity(3)) == 24. Release: the sink drains without a crash.
}
```
- [ ] **Step 2: Run, verify fail.** **Step 3: Implement.** **Step 4: Run, verify pass**: the filter, `MetalCompositor.VcamTap*` (gate off: unchanged), `SinkVirtualCameraPublisher*`, ASan once.
- [ ] **Step 5: Evidence.** Core level only: the sink-side decode above is the pixel proof that the camera feed carries delivered frames. What reaches a camera **client** goes through CMIO and the extension's own 60 Hz timer (spec 4.2) and stays **unverified** until S7 and S10b. No agent installs or activates the extension.
- [ ] **Step 6: Mutations.** Call the sink from the render tick (`clock at the call >= deadline` goes red). Skip the revision check (the reused-slot test decodes T0 or a torn value). Call the sink on the delivery thread (add `std::this_thread::get_id() != deliveryThreadId(of(c))` to the first test; it goes red). Mark Ready in the completion handler when a `prepare` exists (the preparation-late test delivers). Put the camera NV12 in `programNv12Shared` (add `frame.programNv12Shared == nullptr` on a taken frame).
- [ ] **Step 7: Commit.** `feat(mac): Program derivatives prepared off the render thread; camera feed leaves at scheduled delivery`

### Task 12: NDI and the raw stream consume the delivered CPU picture (S5c, part 2; PR-E; shared code)

**Files:**
- Create: `native/src/modules/ProgramPictureSource.h` (portable), `native/tests/ProgramPictureSourceTest.cpp`
- Modify: `native/src/modules/Interfaces.h` (`ProgramFrame`, `CompositorRenderPlan`, `IOutputSender`, `OutputSender`), `native/src/core/MediaCore.cpp` (one plan flag), `native/src/modules/NdiOutputSenderAdapter.cpp`, `native/src/modules/RtmpOutputSenderAdapter.cpp` (`videoFrameBytes`, `hasProgramFullBgra`, `videoSourceUsable`), `native/src/compositor/MetalCompositorAdapter.mm`, `native/src/compositor/MetalProgramBuffer.mm` (`stamp`)
- Test: the two above, `native/tests/MetalProgramBufferOutputsTest.mm`

**Route:** implementer opus — shared sender code on both platforms, and it decides whether a thumbnail can reach air; reviewer opus, adversarial. **Windows CI must prove:** every NDI, sender and `ProgramBufferIntegration` test unchanged; the new selector returns today's choice for every D3D11-shaped frame (the test table below has those rows).

**Interfaces:**
- Consumes: Task 11's `ProgramDerivatives::cpuBgra` and preparation thread.
- Produces:
  - `ProgramFrame`: `std::shared_ptr<const std::vector<uint8_t>> programFullBgraShared; int programFullBgraSharedWidth = 0, programFullBgraSharedHeight = 0;` and accessors `programFullBgraBytes()`, `programFullBgraWidth()`, `programFullBgraHeight()` that prefer the shared buffer and fall back to `programFullBgra`. `stamp()` sets the shared fields from the stored derivatives.
  - `CompositorRenderPlan::programCpuPicture` (default false). `IOutputSender::needsCpuProgramPicture() const` (default false; lock-free). NDI's Program sender returns true while it is started; the FFmpeg sender returns true while it runs on the raw path (`!useGpuDirect_`); the composite ORs its children. `MediaCore::renderProgramFrame` copies it into the plan.
  - Adapter: when a slot was admitted and the flag is set: blit slot → that slot's shared BGRA buffer in the slot's command buffer, and extend `prepare` to copy it once into a recycled immutable vector (`cpuPicturePoolCapacity(depth) = deliveredFifoCapacity(depth) + 4`; when none is free the frame has no CPU picture and `cpuPicturePoolExhausted` + 1).
  - `enum class ProgramPictureSource : uint8_t { Nv12, FullBgra, Preview, None };` and `ProgramPictureSource chooseProgramPicture(const ProgramFrame&);`: `Nv12` when the NV12 tap is present; else `FullBgra` when `programFullBgraBytes()` is non-empty; else `None` when the frame is a Metal buffered frame (`deliverySequence > 0 && programTick > 0`); else `Preview` when the preview is non-empty; else `None`. Both senders use it. For a Metal buffered frame the thumbnail is never sent: the frame is skipped and `OutputSender::framesSkippedNoPicture` (`std::optional<int64_t>`) + 1.
  - Ledger rows `ndi` and the raw-path streams: `completed = framesSent` (`"send-video-returned"` for NDI, `"pipe-write-complete"` for raw), `drops.noPicture = framesSkippedNoPicture`, `drops.pacerRejected = framesPacerRejected`.
- Production path under test: `render` → `takeDeliveredProgramFrame` → the selector the senders call.

- [ ] **Step 1: Write the failing tests.**

```cpp
TEST(ProgramPictureSource, ABufferedMetalFrameNeverFallsBackToTheThumbnail) {
  ProgramFrame f; f.preview.width = 320; f.preview.height = 180; f.preview.bgra.assign(320 * 180 * 4, 255);
  EXPECT_EQ(chooseProgramPicture(f), ProgramPictureSource::Preview);            // unbuffered, no tap: today's behaviour
  f.deliverySequence = 4;
  EXPECT_EQ(chooseProgramPicture(f), ProgramPictureSource::Preview);            // D3D11 buffered (programTick 0): unchanged
  f.programTick = 9;
  EXPECT_EQ(chooseProgramPicture(f), ProgramPictureSource::None);               // Metal buffered: skip, counted
  f.programFullBgraShared = std::make_shared<const std::vector<uint8_t>>(1920 * 1080 * 4, 7);
  f.programFullBgraSharedWidth = 1920; f.programFullBgraSharedHeight = 1080;
  EXPECT_EQ(chooseProgramPicture(f), ProgramPictureSource::FullBgra);
  f.programNv12Width = 1920; f.programNv12Height = 1080;
  f.programNv12Shared = std::make_shared<const std::vector<uint8_t>>(1920 * 1080 * 3 / 2, 16);
  EXPECT_EQ(chooseProgramPicture(f), ProgramPictureSource::Nv12);               // Windows tap still wins
}
TEST(MetalProgramBufferOutputs, TheCpuPictureIsTheDeliveredFramesPixels) {
  // gate on, counter on, plans with programCpuPicture = true; slots red, green, blue; deliver; take.
  // Each: programFullBgraBytes().size() == 8'294'400, width 1920, height 1080; centre pixel as BGRA load = that colour;
  // the counter decoded from its rows 16 and 1064 == programTick. programFullBgra (the by-value field) is empty.
  // A plan without the flag: no shared picture.
}
TEST(MetalProgramBufferOutputs, CpuPicturePoolExhaustionCostsOnlyThatPicture) {
  // depth 3 (pool 9): keep 9 taken frames; the 10th has no CPU picture; delivered 10, underruns 0, cpuPicturePoolExhausted 1.
}
```
- [ ] **Step 2: Run, verify fail.** **Step 3: Implement.** **Step 4: Run, verify pass**: the filters, `NdiPixelConvert*`, the sender tests, `ProgramBufferIntegration.*`.
- [ ] **Step 5: Evidence on a quiet Mac, recorded under "S5c".** Raw path: `validate-gpu-encode.mjs --force-raw --codec h264 --sink-protocol srt --fps 60 --program-buffer 3 --pixel-identity --keep`, three valid runs. Required: no thumbnail-sized or invalid picture, identities in order, `framesSkippedNoPicture == 0`. **Expected and reported, not hidden:** the raw path still uses the wall-clock pacer (`chooseStreamVideoPacing` returns `WallClock` when not GPU-direct), so at 60 fps it can refuse frames; each is counted in `drops.pacerRejected` and the run then fails the per-frame gate. Whether the raw fallback is inside acceptance is owner question Q2. NDI: the proof in this stage is the picture at the sender's input; a **received** NDI picture needs the S10b receiver and is unverified until then.
- [ ] **Step 6: Mutations.** Return `Preview` for a Metal buffered frame. Prefer `FullBgra` over `Nv12` (the last line goes red: Windows order changed). Copy the CPU picture on the render thread (add to the second test: `MetalProgramBufferTestAccess::lastPrepareThread(of(c)) == preparationThreadId(of(c))`, two readers added by this task; it goes red).
- [ ] **Step 7: Commit and open PR-E (Tasks 11, 12).** `feat(mac): NDI and raw stream take the delivered CPU picture; a buffered frame is never thumbnailed`. After this PR, `NoEnabledOutputReadsTheLiveTargetWhenBuffered` sets every plan flag (`encoderTextureExport`, `vcamNv12Tap`, `programRecordingDerivative`, `programCpuPicture`, `fullProgramReadback`) and requires all four counters at 0.

### Task 13: Recording audio on producer timestamps and one start epoch (S6, part 1; PR-F)

**Files:**
- Modify: `native/src/modules/AVFoundationEncoderAdapter.mm`, `docs/reference/iso-recording.md` (one paragraph)
- Test: `native/tests/AvfEncoderRecordingTest.cpp`

**Route:** implementer opus — it sets where audio sits against picture in every Mac recording, buffered or not; reviewer opus, adversarial (the unbuffered path changes too).

**Interfaces:**
- Consumes: `RecordingStartBoundary` and `RecordingPtsClock` (`modules/RecordingPtsClock.h`), exactly as `MediaFoundationEncoderAdapter.cpp:2483`, `:2943-2951` uses them; `RecordingSessionRequest::captureEpoch100ns`; `AsyncEncoderSink`, which already calls `inner->submitRecordingAudioAt(...)` with the producer timestamp (`AsyncEncoderSink.cpp:703`). Today the AVF sink overrides only `submitAudio`, so that timestamp is discarded and PTS comes from writer-thread arrival (`:817`).
- Produces:
  - Overrides in `AVFoundationEncoderSink`: `submitAudioAt(const float*, int frameCount, int channels, int sampleRate, int64_t timelineTimestamp100ns)` and `submitRecordingAudioAt(..., int64_t timestamp100ns, std::optional<uint64_t> samplePosition)`. `submitAudio` forwards with `now100ns()` (legacy callers). Audio before the epoch is trimmed with `clock_.trimAudioToEpoch`; PTS comes from `clock_.audioPts(timestamp, ...)`.
  - `recordingStart_.begin(request_.captureEpoch100ns, readyAt)` when the writer has begun writing (`readyAt = now100ns()` there). `submit(frame)`: `if (!recordingStart_.select(scheduled)) return;` where `scheduled` is `frame.timelineTimestamp100ns` (the delivery deadline for a buffered frame); at the first selected frame `clock_.reset(*recordingStart_.epoch())`. Frames before the epoch are not losses and are not counted in `recordingDroppedNoPicture`. `session_.recordingRequestedAt100ns`, `recordingWriterReadyAt100ns`, `recordingMuxEpoch100ns` are filled as on Windows.
  - ISO writers share that epoch (`clock_` is shared already). ISO content is not delayed, so a picture sits one buffer depth earlier in an ISO than in Program on the shared timeline; the doc paragraph says so, with the two numbers (33.333 and 50 ms).
- Production path under test: `AsyncEncoderSink::submitAudioAt` / `submit` → the AVF sink.

- [ ] **Step 1: Write the failing tests** (through `AsyncEncoderSink` over the real sink; decode with `mp4TrackExtents`). `base` is `steadyNow100ns() + 5'000'000` taken after `start()` returns, so every timestamp is after writer readiness; the request's `captureEpoch100ns` is `base`.
  - `AudioPtsFollowsTheProducerTimestampNotArrival`: video frames at `base + i * 166'667`, i = 0..59 (pixel buffers as in Task 8). Audio: 50 blocks of 960 frames, the first stamped `base + 1'000'000` (100 ms after the epoch), each next 200'000 later, all submitted back to back with no sleep. Extents: `video.firstPts` within 1 ms of 0; `audio.firstPts` within 1 ms of 0.100 s. (Arrival timing would put the first audio sample within a few ms of 0.)
  - `TheEpochIsTheFirstScheduledFrameAtOrAfterTheRequest`: two frames stamped `base - 333'334` and `base - 166'667`, then 30 from `base`. 30 video samples; the session's `recordingMuxEpoch100ns == base`; `recordingDroppedNoPicture == 0`.
  - `AudioStraddlingTheEpochKeepsOnlyItsTail`: one audio block of 960 frames stamped `base - 100'000` (10 ms early) before the first frame, then blocks from `base + 100'000`. The audio track's first PTS is within one sample (20.8 µs) of 0, and its sample count is 480 fewer than was submitted (`trimAudioToEpoch`: 100'000 × 48000 / 10'000'000 = 480).
  - `AnIsoFrameSharesTheProgramEpoch`: after 30 Program frames from `base` (so the epoch is `base`), one ISO source frame stamped `base + 500'000`: its file's first video PTS is within 1 ms of 0.050 s.
  - Rerun `AvfProgramTail.*` (the `realtime` label): unchanged.
- [ ] **Step 2: Run, verify fail** (the first test: `audio.firstPts` near 0). **Step 3: Implement.** **Step 4: Run, verify pass**: `AvfEncoderRecording*`, `EncoderRecordingSession*`, the `realtime` label once.
- [ ] **Step 5: Mutations.** Use `now100ns()` in `submitRecordingAudioAt` (first test). Select the epoch from the first frame regardless of the request (second test: 32 samples). Do not trim (third test: 960 more samples and a negative first PTS clamp). Give ISO its own epoch (fourth test: PTS 0).
- [ ] **Step 6: Commit.** `fix(mac): recording audio PTS from producer timestamps; one start epoch for Program and ISO`

### Task 14: A/V alignment at both depths, measured (S6, part 2; results in PR-F)

**Files:**
- Modify: `docs/qa/2026-12-mac-program-buffer-stage2.md` (section "S6"); `scripts/validate-av-clap.mjs` or `scripts/qa/program-buffer-recorded-av.mjs` only if a Windows-only assumption stops them on macOS (each such fix is listed in the PR with the line it replaced)

**Route:** implementer opus — measurement on a quiet Mac and a judgement about what the tools prove on macOS; reviewer: the controller, against the raw decode output.

**Interfaces:**
- Consumes: `scripts/validate-av-clap.mjs` (`--seconds`, `--budget-ms`, `--build-dir`, `--program-buffer 2`, `--rtmp-local`; the fake engine's clap: one white frame and a full-scale burst armed from one instant, `COREVIDEO_FAKE_CLAP_MS`); `scripts/qa/program-buffer-recorded-av.mjs` (`--native-core`, `--output-dir`, `--depth`); `core::ProgramAudioDelay` (1600 samples at depth 2, 2400 at depth 3, 48 kHz).
- Produces: a table of skew = video minus audio, in ms, per run: gate off (baseline), depth 2, depth 3; for the finalized recording and for the locally received stream (`--rtmp-local`). Three valid runs per cell.

- [ ] **Step 1.** Run both tools once with the gate on at any load and read what they assume. Record every Windows-only assumption found (device ids, paths, `windowsHide`, a 1080p pin). Fix only what blocks the run; do not change a threshold.
- [ ] **Step 2.** Constraint 15. Then, with `COREVIDEO_MAC_PROGRAM_BUFFER=1` exported for the buffered cells: `node scripts/validate-av-clap.mjs --seconds 24 --budget-ms 50 --build-dir native/build-metal [--program-buffer 2|3] [--rtmp-local]`, and `node scripts/qa/program-buffer-recorded-av.mjs --native-core native/build-metal/corevideo-native --output-dir <scratchpad> --depth 2|3`.
- [ ] **Step 3. Pass rule, fixed before the runs.** For recording and for stream, at depth 2 and at depth 3: every run's absolute skew is at most 50 ms (the tool's budget), and the median differs from the gate-off median by at most one frame period (16.7 ms). The second condition is the delay check: video moved by 33.333 or 50 ms, so if audio had not moved by 1600 or 2400 samples the skew would move by that much. A cell that cannot be measured is written "unverified" with the reason. Digital silence in a received stream is a failed measurement, not a pass (the 2026-11-26 streams were silent).
- [ ] **Step 4.** Also record, from each buffered run's snapshot: `programBuffer` counters, the `recording` and stream ledger rows, and `recordingMuxEpoch100ns - recordingRequestedAt100ns`.
- [ ] **Step 5: Commit** the results on the PR-F branch and open **PR-F (Tasks 13, 14)**. `docs(qa): Mac Program buffer A/V alignment at depth 2 and 3`

### Stage 2 exit review

**Route:** reviewer fable — the whole stage against the spec, after PR-F's tasks are approved and before PR-F merges.

- [ ] Read the six PRs as one change. Check, with file and line: constraint 2's test sets every plan flag and passes; constraint 3 holds with `Display`, `Monitor` and two `Encoder` leases pinned at once (`HolderInventoryFitsCapacityAtBothDepths`: at depth 2, capacity 8 = 2 waiting + 1 writing + 4 leased + 1 spare); every new thread is joined by `finishStop()` and never by the render thread; every new counter is in `addCounters`; the D3D11 node shape test is untouched; no log line is emitted from the delivery, render or completion threads under a lock.
- [ ] Rerun `mac-buffer-output-verdict.mjs --outputs recording,srt` at both depths on a quiet Mac and attach the two reports. `ndi` and `camera` must read `unverified`, not pass.
- [ ] List what Stage 2 leaves unverified (camera client, received NDI, physical display, raw-path per-frame, lid-close sleep, hardware other than this M3 Max) in the PR body.

---

## Stage 3 outline: S2b, S7, S10b, S9, S11 (ordered; dependencies in brackets)

Each item becomes tasks in the Stage 3 plan, written after Stage 2's measurements exist. The same constraints apply.

1. **S2b scheduling A/B** [Task 6 numbers; independent of S7 and S9]. *Route: opus measurement; shell part sonnet with opus review (on-air state).*
   - Render and audio threads have no declared policy on macOS: `core::ScopedVideoScheduling` does nothing off Windows (`JsonRpcServer.cpp:708`). A/B on a quiet Mac, 5 valid runs per arm: none / `QOS_CLASS_USER_INTERACTIVE` / time-constraint for the render thread (period 16'666'667 ns), measured by render deadline misses, `GpuLate` and `NeverProduced` misses, wake lateness and audio underruns. Adopt only an arm that is better on every run; otherwise leave it and record the result.
   - Shell: hold `ProcessInfo.beginActivity` (latency-critical, idle system sleep disabled) while a show is live (Engine on, recording or any destination), released when idle. No activity assertion exists in `mac-shell/Sources` today (searched). Test with an injected activity provider: begins once on the first live state, ends once on the last.
   - Evidence: the A/B table. Owner session: nothing.
2. **S7 camera extension forwards on arrival** [Task 11; owner decision D2 accepted by ruling R11; owner question Q1]. *Route: extension Swift opus/opus adversarial (real-time, what a meeting sees); core part opus/opus; activation and install: owner only.*
   - Today: `SinkStream.swift` consumes and keeps the newest buffer; `SourceStream.swift:153` serves `store.programBuffer(atNanoseconds:)` from its own 60 Hz `DispatchSourceTimer` and restamps. Two free-running 60 Hz clocks resample Program (spec 4.2).
   - Change: the source stream forwards each consumed Program buffer once, in order, on arrival, with the producer's host time; the timer stays only for hold and slate. Counters: consumed, served, replaced, repeated; read by the core and added to the `virtualCamera` ledger row with `completionEvidence = "extension-served"`.
   - Core: `SinkVirtualCameraPublisher::publishNv12IdentifiedOnWorker` discards `deliveredAt100ns` and stamps `hostClockNs_()` at enqueue (`SinkVirtualCameraPublisher.cpp:101`, `:139`). Pass the scheduled deadline instead, converted from the `steady_clock` domain to host time with `core::steadyDeadlineToHostTicks` (the two differ by all time slept since boot: 572'996 s on the measured Mac; G7). Test on the manual clock with a sleep offset.
   - New extension version behind the existing version gate (`CameraExtensionActivation.swift`). Any sandbox or activation change must be checked against the macOS 26.3 `cmioextension.sb` defect (an `absolute-path.read-only` rule fails to compile and the extension crash-loops; the cause of installers 3 and 4). No entitlement or sandbox edit unless a test on 26.3 or later shows the extension starts.
   - Evidence: unit tests of the forwarding policy (`CameraExtensionKit/FrameSelector.swift`) on a fake clock; the installed check needs a signed build and the owner approving the extension update: **owner session**. An agent never installs, activates or replaces the system extension.
3. **S10b verifiers and drill gates** [PR-E, S7]. *Route: tools sonnet from a precise contract, opus review of each receiver's own-loss proof; drill change is shared (Windows rows) opus/opus.*
   - Each receiver is first proven lossless against a known-good source, or its verdicts are worthless (spec risk 5): feed it a pre-rendered counter sequence at 60 fps and require zero missing over 5 minutes before it may judge the product.
   - NDI receiver: a headless tool on the core's existing NDI receive path (the code under `NdiReceiveCaptureIntegrationTest`), decoding the counter from received UYVY; wired as `--outputs ndi`. Needs the NDI runtime on the Mac; absent, the row stays `unverified`.
   - Camera client: an AVFoundation capture client that opens the installed CoreVideo Pro camera and decodes the counter; wired as `--outputs camera`. Runs only where the extension is installed: owner's machine, with the owner's consent for that session.
   - A/V: `validate-av-clap.mjs` and `program-buffer-recorded-av.mjs` at both depths become rows of one qualification report.
   - `scripts/mac-show-drill.py`: add `--program-buffer-frames 2|3`; when given, **fail** unless `programBuffer.status == "running"` with that depth, and fail on any underrun, deadline miss, overflow or sequence gap in the window; print the ledger. Today its two buffer rows (`:301-302`) read zeros from an `unsupported` node and pass. Mirror on shared drill code so Windows rows keep their meaning. `validate-gpu-encode.mjs`: gate per received frame interval (no gap above 33.4 ms), not only average fps.
   - A separate source-to-delivery latency row (spec 6.10): source arrival to scheduled delivery, beside the existing source-to-render budget.
4. **S9 shell setting and control action** [Stage 2 merged; **merges last before S11**, may be built in parallel with S7 and S10b]. *Route: sonnet from a precise plan; opus review (persistence, and a value that changes on-air latency).*
   - `ShellPrefs.programBufferFrames: Int?` (optional key, so older prefs files still load; `ShellPrefs.swift:176`), normalized to 2 or 3, default 3.
   - Latch once per app launch; pass `COREVIDEO_PROGRAM_BUFFER_FRAMES` to every core the shell spawns, respawns included (`MediaCoreBridge.swift:168-172` builds the child environment). An explicit value already in the shell's environment (a test harness) wins and is shown as such.
   - Settings picker with the spec's wording; show saved value, this session's value, restart-needed, and the core's `activeFrames` and `status`. A `failed` status gets an operator sentence and a visible state on the Program monitor (G15, Q4). New operator sentences are read by the owner before merge.
   - `settings.programBuffer.set` on the Mac control surface with the Windows rules (exactly 2 or 3; fractions rejected; state published only after the atomic save; no live change); `contracts/control.platforms.json:105` from `blocked` to `supported`; regenerate (`node contracts/generate.mjs`), `ContractParity.*`; `/state` fields `programBufferRequestedFrames`, `programBufferSessionRequestedFrames`, `programBufferRestartRequired` with the casing of the contract fixtures.
   - Tests: prefs round trip with and without the key; a 2 saved mid-session leaves the running core at 3 and sets restart-required; respawn passes the latched value, not the saved one.
5. **S11 on by default and qualified** [everything above]. *Route: gate removal opus/opus (it changes every Mac output at once); qualification runs opus on a quiet Mac, controller review; final review fable; release decision: owner.*
   - Delete the gate (`MetalCompositorAdapter.mm:186-190`): `bufferEnabled_` is true whenever `configureProgramBuffer` ran. Keep one emergency env to turn it off only if the owner asks for one (default: none; a hidden fallback contradicts "no silent fallback").
   - Update every test that assumed `unsupported` by default; `GateOffIsUnsupportedAndUnchanged` becomes a test of the unconfigured compositor.
   - Qualification, declared before the runs: 30-minute full workload (8 Zoom + 2 capture synthetic sources at 1080p60, recording + ISO + one GPU stream to a local listener + NDI + camera), both depths, AC power, installed signed build, nothing reset or discarded; window declared beforehand, startup counts beside it; machine, macOS, binary hashes recorded. Pass = the S10b judge passes for every enabled output with pixel evidence and the counters reconcile. One fix round is planned; a second means re-planning.
   - Owed checks folded in: forced sleep and lid close (owner's hands: `misses.hostSleep` ≈ slept seconds × 60 ± 2, one `host-sleep` line, delivery resumes with underruns flat; if `steady_clock` does not advance across a lid-close sleep, stop and take Stage 1's Q5 to the owner); the multi-generation retire path under a canvas change mid-recording; hardware other than the M3 Max if the owner names one (Q3).
   - The owner's live test of the installed build, then the owner's word, before anything is published.

## PR grouping and order

| PR | Tasks | Why one PR | Needs before it |
|---|---|---|---|
| PR-A | 1, 2 | The verifiers; the judge needs the counter | nothing |
| PR-B | 3, 4, 5 | S4. All three rewrite the same regions of `MetalCompositorAdapter.mm` and `MetalProgramBuffer.mm` | PR-A (counter not required, but the shared test support header is) |
| PR-C | 6 (doc), 7, 8 | The ledger skeleton lands with its first real row, recording (BACKLOG foundation rule) | PR-B |
| PR-D | 9, 10 | The stream path: lease plus timing; Task 10's evidence needs Task 9 | PR-C (ledger rows) |
| PR-E | 11, 12 | Preparation thread with both of its consumers | PR-D (same `commitFrame` options) |
| PR-F | 13, 14 (doc) | Audio in the file, then the measurement that judges it | PR-C (same sink file); measured after PR-E |

Order: A → B → C → D → E → F. Six PRs for fourteen tasks. PR-C, PR-D, PR-E and PR-F each contain shared code and wait for green Windows CI and a Windows reviewer. Every PR leaves Mac `unsupported` by default.

## What can run in parallel, and what cannot

- **Sequential, one lane, in order:** Tasks 3, 4, 5, 8 (adapter part), 9, 11, 12 (adapter part). They all edit `MetalCompositorAdapter.mm` and `MetalProgramBuffer.mm`, mostly `render()`, `commitFrame`, the delivery loop and `stamp()`. Two worktrees here produce conflicts in exactly the code where a bad merge is hardest to see.
- **Sequential on `MediaCore.cpp`:** Tasks 7, 8, 10, 12 each add a line or a small block (`renderProgramFrame` plan flags, `renderVideoOutputTick`, `:2664`). Keep them in PR order; other lanes (roles #1302, stream options #1315/#1318) also touch this file, so rebase before each task starts.
- **Sequential on `AVFoundationEncoderAdapter.mm`:** Task 8 then Task 13.
- **Parallel with the main lane, own worktrees:**
  - PR-A (Tasks 1 and 2) alongside the start of Task 3, once Step 1 of Task 1 (the helper move) has merged or been cherry-picked.
  - Task 7's portable ledger header and its unit test (not the `MediaCore` wiring) while PR-B is in review.
  - Task 10's two policy headers and their unit tests while Task 9 is built; they join the PR-D branch.
  - Task 12's `ProgramPictureSource.h` and its test while Task 11 is built.
  - Task 13's tests (written against the current sink) while PR-D and PR-E are in flight; its implementation waits for PR-C.
- **Never in parallel with anything:** the measurement tasks (6, the evidence steps of 8, 10, 12, and 14). They need a quiet Mac; any running build or agent invalidates them.
- **Stage 3:** S2b, S7 and S9 are independent of each other (core measurement, extension, shell). S10b waits for S7 and PR-E. S11 waits for all.

## Spec gaps and contradictions found against the merged code

- **G1 (6.6 against Stage 1's adapter).** The spec keeps "one stable global IOSurface, written by the display-export thread". Under the gate, `program_` (that surface today) is also the render target for untimed, refused and failed renders (`MetalCompositorAdapter.mm:356`, `:415`). Sharing it would show undelivered pixels. Task 3 gives each generation its own display surface; the shell sees a new id after a resize, which it already handles.
- **G2 (6.6).** "Publish monitor surfaces on completion" has no meaning for a single stable IOSurface that the shell re-attaches from a 60 Hz `Timer` (`ShellApp.swift:1427`). Task 4 stamps identity on completion; the picture itself can tear. Reported as presentation unverified.
- **G3 (4.2 misses a wait).** The source upload ring calls `waitUntilCompleted` on the render thread when all three slots are still being read, and when eight readers are pending (`MetalCompositorAdapter.mm:2218`, `:2250`). The spec's table of render waits does not list it. With monitors unwaited on a second queue it would fire more often. Task 4 takes the existing scratch-upload fallback instead.
- **G4 (6.6).** `MediaCore` sets `skipCpuReadback = false` for a render that is not `videoOnly` (`MediaCore.cpp:6307`). Under the gate that takes the full-tick branch on a slot: a GPU wait and a readback of the slot on the render thread. Task 3 skips that branch whenever a slot was admitted.
- **G5 (6.12 against "unmeasured is absent").** "Keep every Windows field with the same meaning": Metal cannot measure `displayUnconsumed` (no keyed mutex, so the shell's consumption is invisible) or queue wait, and has no preparation until Task 11, yet the node publishes them as 0 (`CoreStateCapture.cpp:873-879`). Task 7 publishes null for those on Metal.
- **G6 (6.5 against itself).** The delivery thread is to "call camera sink outside the lock" and also to do no allocation or I/O. `AsyncVirtualCameraPublisher`'s latest-slot replace releases the displaced 3 MB frame in its caller. Task 11 adds a hand-off thread.
- **G7 (6.7, camera `deliveredAt`).** The Mac sink publisher ignores `deliveredAt100ns` and stamps host time at enqueue (`SinkVirtualCameraPublisher.cpp:101`, `:139`); and a `steady_clock` deadline is not a CoreMediaIO host time after any sleep (Outcome A: the two differ by the total time slept). Left to S7, with the conversion named.
- **G8 (6.2 slot count; refines S1-E2).** depth + 5 has no spare: depth waiting + 1 writing + `Display` + `Monitor` + 2 `Encoder` is exactly depth + 5, and a late command buffer keeps its slot (6.4). Windows has the same arithmetic at depth + 3. Task 3 raises the headroom by one and Task 9 proves the inventory.
- **G9 (6.8 against Stage 1's constraint).** The spec wants `gpuStreamAudioStartupSkipSamples` to take an explicit input; Stage 1 banned edits to `StreamAudioAlignmentPolicy.h`. Stage 2 lifts the ban for one defaulted parameter (Task 10).
- **G10 (6.2, 6.7 against `ProgramFrame`).** The packet is to carry a recording `CVPixelBuffer` and immutable CPU bytes, but `ProgramFrame` has no field for either, `programFullBgra` is a by-value vector, and `AsyncEncoderSink::Item` copies the whole frame (`AsyncEncoderSink.h:189`): 8.3 MB per copy. Tasks 8 and 12 add shared-pointer fields.
- **G11 (6.2 against the senders' picker).** "Camera NV12 must not be reused as recording or NDI input", but NDI and the raw stream prefer `programNv12` first (`NdiOutputSenderAdapter.cpp:552`, `RtmpOutputSenderAdapter.cpp:1271`). Putting the camera derivative in the Windows-shaped field would send mirrored BT.601 1080p as Program. Task 11 keeps it out of the frame.
- **G12 (6.13 tool state).** `recording-pixel-verdict.py` requires 1920x1080, 60/1 and an MP4, while spec 2 requires Mac recording at canvas size and 6.13 wants the same judge on stream captures. Task 2 parameterises it.
- **G13 (6.13 counter identity).** Porting the Windows counter as-is paints the render count. A slot that was never rendered leaves no gap in a render count, so "every identity once, in order" would not see a `NeverProduced` underrun. Task 1 paints the Program tick, and the judge also checks PTS spacing.
- **G14 (6.7 raw stream).** The raw path is paced by the wall-clock pacer whenever it is not GPU-direct (`chooseStreamVideoPacing`, `ProgramStreamClock.h:189`). At 60 fps it refuses frames (measured 2 to 152 per 30 s on the GPU path before #1292). With delivered pixels the raw path becomes correct but still not per-frame. Counted in Task 12; owner question Q2.
- **G15 (6.11 failure visibility).** After a failure the adapter keeps rendering into `program_` and adds `program-buffer-failed` to the **produced** frame, but in buffered mode `MediaCore` publishes only the **delivered** frame (`MediaCore.cpp:6392-6438`), so that warning never reaches the snapshot. With S4 the monitor then holds its last delivered picture. The only signal is `programBuffer.status == "failed"`. S9 must surface it; Q4.
- **G16 (6.2 memory).** The spec sizes slots only. With the pools this plan needs, depth 3 at 1080p is about 75 MB of slots + 108 MB recording pool + about 150 MB for CPU pictures (per-slot buffers plus the immutable copies) + about 55 MB for the camera, when all are demanded: close to 390 MB. At 4K: about 300 + 431 + 600 + 55 MB, close to 1.4 GB. Published through `slotBytes` and the pool `bytes()`; unmeasured under load.
- **G17 (order).** The Stage 1 outline put the preparation thread in S5a. Recording needs no CPU work (its copy is a GPU blit proven by the slot's own completion), so the thread would land with no consumer. It lands in Task 11 with the camera and the CPU picture. Also still true from Stage 1: S1-E1 (closed by Task 10), and the S0 AVF and VideoToolbox counters (closed by Tasks 8 and 9).

## Risks that could make the buffer miss "on by default and qualified"

1. **Zero underruns for 30 minutes is unproven and may not be reachable as built.** Nothing so far has run the buffer under the full workload. The render tick held `coreMutex` over budget in 28 to 46 % of samples on 2026-12-02, with the monitors inside the hold; Task 4 removes the GPU waits but not the encode time. If a tick overruns by more than the depth, that is an underrun and a failed gate.
2. **A second command queue is not GPU isolation.** Monitor, grade-preview and derivative work share one GPU with Program. A burst can make Program's command buffer complete late (`GpuLate`). Shedding exists for monitors only.
3. **The camera chain may never be exact-once.** Even after S7, the client application has its own timing, and S7 needs an extension update only the owner can activate, on an OS with a known extension-sandbox defect.
4. **Ingest loss is still there.** The picker fix was deferred (1.5 to 5 % of source frames overwritten in some runs) and per-frame ingest age was never built. S11's source-to-output judge can fail with a perfect buffer.
5. **AVAssetWriter back-pressure.** The 8 ms bounded wait is a starting number. At 4K or under disk pressure the writer may not be ready, and every counted drop fails the recording row.
6. **VideoToolbox at its in-flight limit.** HEVC or 4K encodes that take longer than two periods produce `encoderBusy` drops. The buffer does not fix encoder throughput.
7. **Verifiers that lose frames.** The local FFmpeg listener and the decode step can drop or merge frames and blame the product. 0 to 13 trailing frames were already unexplained in the 2026-12-02 runs.
8. **Only one machine.** Every number is from an M3 Max with 128 GB. A base M-series Mac has fewer performance cores and a smaller GPU; the time-constraint thread may behave differently.
9. **Monitor tearing.** The display surface is written without cross-process synchronisation. If the owner's UX check rejects it, the fix is a leased surface ring and a shell protocol change, not in this plan.
10. **Hot files and scarce CI.** Seven tasks edit `MetalCompositorAdapter.mm` in sequence while other lanes edit it and `MediaCore.cpp`. Four PRs need Windows CI for code that cannot be compiled here. Each failed round costs about an hour of queue.
11. **Sleep.** Only maintenance sleeps were measured. A lid-close sleep that stops `steady_clock` would put the Outcome B path in play, which needs an owner decision.
12. **This plan's tests were written without being run.** Fixture constants (grant order, pool sizes, deadlines) were derived by hand. The mutation steps and "suspect the test first" are the defence; expect at least one fixture correction per PR.
13. **Memory at 4K** (G16): about 1.4 GB of buffers at depth 3 with every output on; about 390 MB at 1080p.

## Open questions for the owner

Only what the spec and the recorded decisions do not answer.

- **Q1.** Is per-frame delivery to a camera **client** (through the system extension) required for Mac 1.0.0? S7 needs a new extension version that you must approve on your Mac, and it may still not reach exact-once because the client has its own clock. If it does not, does 1.0.0 wait, or ship with the camera reported against a stated tolerance?
- **Q2.** Is the software (raw) stream fallback inside per-frame acceptance? Under the buffer it will carry the right pictures but still lose frames to its wall-clock pacer at 60 fps. Fixing that is a shared change to stream pacing on both platforms. Or: acceptance is stated for GPU-direct streams only, and the fallback is labelled as not qualified.
- **Q3.** Which Mac is "the lowest Mac you intend to support" for acceptance (decision D7), and can it be made available for S11? If none, the qualification will say "M3 Max only".
- **Q4.** When the buffer fails mid-show, outputs stop until restart (decision D4). What should the operator see on the Program monitor: the last delivered picture frozen under a banner, or black under a banner? The sentence itself comes to you in S9.
- **Q5.** For NDI, is a receiver on the same Mac acceptable as "received" evidence, or do you want a second machine on the network for the qualification run?
- **Needs your hands, not a decision:** a forced sleep and a lid close during a buffered run; approving the camera extension update; the live test of the installed build.
