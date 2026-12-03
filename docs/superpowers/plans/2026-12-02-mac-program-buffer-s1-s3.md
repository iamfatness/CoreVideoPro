# macOS (Metal) Program Buffer, Stage 1 (S1 to S3) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Give the Metal compositor a real, scheduled, per-frame Program buffer (depth 2 or 3, default 3) that delivers rendered slots on a fixed monotonic deadline. It stays behind `COREVIDEO_MAC_PROGRAM_BUFFER=1`, so Mac keeps reporting `programBuffer.status = "unsupported"` by default.

**Architecture:** The spec's approach B. A portable, clock-injected `ProgramBufferSchedule` holds every admission, expiry, miss and release rule, with GPU-free tests that run on every platform. A thin `MetalProgramBuffer` supplies IOSurface slot textures, `MTLSharedEvent` completion and a delivery thread. The Metal adapter renders the Program pass straight into a free slot and overrides the `ICompositor` buffer methods, but only when the gate is set at configure time. A Mach time-constraint waiter (S2) then replaces the portable waiter.

**Tech Stack:** C++20, Objective-C++ (ARC), Metal, IOSurface, Mach (`mach_wait_until`, `thread_policy_set`), gtest (vendored, no `GTEST_SKIP`), CMake/Ninja.

**Spec:** `docs/superpowers/specs/2026-11-27-mac-program-buffer-design.md` (on `origin/main`). Read it with this plan. Section numbers below (for example "6.4") refer to it.

**Base:** `origin/main` 04520066 (2026-12-02). Code citations are to that commit.

## Global Constraints

- Apple Silicon only.
- Depth is **2 or 3, default 3**, latched once per process (owner decision, 2026-12-02; same as Windows and CLAUDE.md "Frame-delivery acceptance"). Depth 1 is out of scope. See "What reaching 1 frame would require" at the end.
- Do not preclude depth 1 later. Depth is normalized in exactly one function, `core::normalizeProgramBufferDepth`. No schedule arithmetic may hard-code 2 or 3. Slot and FIFO capacities are formulas of depth.
- Default-off gate: Metal `programBufferFrames()` returns 0 unless `COREVIDEO_MAC_PROGRAM_BUFFER` equals exactly `"1"` when `configureProgramBuffer` runs (spec section 2). Every merge before S11 leaves Mac `unsupported` by default.
- No Windows behaviour change. Do not edit `D3DProgramBuffer.h`, `D3D11CompositorAdapter.cpp`, `ProgramPlayoutTimeline.h`, `ProgramAudioDelay.h` or `StreamAudioAlignmentPolicy.h`. The only shared-code edit is Task 7, which is additive and needs Windows CI plus a Windows reviewer.
- Deadline rule (copied from Windows): deadline of slot s = anchor + (s + depth) periods at 60 Hz, rationally rounded. Use `core::ProgramPlayoutTimeline` for it; never re-derive it. A stall never moves the anchor.
- An expired slot is never delivered. A frame that misses its deadline is never delivered late. Every skipped slot counts as one underrun.
- Render never blocks on a slot, the GPU or a consumer. The delivery thread never allocates, logs, formats or encodes Metal work. Reading `MTLSharedEvent.signaledValue` is allowed (see spec error E4).
- One leaf lock guards the schedule. Never hold it across Metal calls, callbacks, copies, allocation or logging. It is a LEAF: it may be taken while `coreMutex` is held (the render tick calls `beginFrame`/`commitFrame` and the snapshot calls `diagnostics()` under `coreMutex`), but no lock of any kind, `coreMutex` and `audioOutputMutex_` included, may be taken while holding it. (Review correction: the earlier wording "never take it together with `coreMutex`" is impossible, because the render tick runs under `coreMutex`.)
- `ProgramFrame` timestamps stay in the `std::chrono::steady_clock` domain. The render anchor is `steady_clock` (`JsonRpcServer.cpp:731`).
- No silent fallback to unbuffered after a failure. `programBufferFrames()` keeps returning the configured depth after failure, so audio delay does not change mid-session (spec 6.11, D3D11 parity at `D3D11CompositorAdapter.cpp:367`).
- New test seams must be structurally unreachable from env, commands or config. The gate is the only labelled exception. Follow the `CompositorFaultInjection.h` posture.
- Build and test on Mac with the configure line from `docs/superpowers/plans/2026-11-21-mac-streaming-phase2.md:92` into `native/build-metal`. If the Xcode linker fails with "tapi error", use `DEVELOPER_DIR=/Library/Developer/CommandLineTools` (local toolchain issue, not a code bug).
- Test rule (from `docs/superpowers/plan-authoring-rules.md`): a passing test is not evidence. Every task lists mutations. The implementer must apply each one, confirm the named test goes red, and put the results in the report. When a supplied test contradicts a reasonable implementation, suspect the test first and say so.

## Review Focus

1. **Production slot jumps.** The render loop catches up at most 3 slots and then skips. Laptop sleep or a long GPU stall can also jump `cadence.slotIndex()`. Expected: every skipped slot is counted once as an underrun, the anchor never moves, and no slot is delivered twice. Pinned in Task 1 (`StallLongerThanDepthCountsEverySkippedSlot`) and in Tasks 1 and 5. Owner ruling: slots missed during host sleep count as underruns with reason `HostSleep`, on the same anchor (`SleptSlotsAreHostSleepUnderruns...`, `UnskippedSleepIsCounted...`, and the Task 5 `pmset` check).
2. **Renders with no production timing, or a repeated slot.** Tests, pre-cadence renders and `renderDisplayTick()` with its defaults pass slot -1 and anchor 0. Expected: the frame still renders and is never queued; a repeated slot is refused and counted. Pinned in Task 1 (`AdmissionRefusalsAreCountedByReason`) and Task 4 (`UntimedRenderStillRendersAndIsNotQueued`).
3. **A stalled video-out consumer.** Example: a recorder blocks `takeDeliveredProgramFrame` for seconds. Expected: the FIFO drops oldest (counted), slots are never pinned by FIFO entries, and render never refuses for capacity because of it. Pinned in Task 3 (`StalledConsumerDropsOldestAndNeverPinsSlots`).
4. **Shutdown while GPU work and a completion handler are in flight**, and a handler that runs after the buffer is destroyed. Expected: stop is bounded, idempotent and keeps counters, and a late handler touches no freed memory. Pinned in Task 6 (`StopWithGpuWorkInFlightIsBoundedAndLateHandlerIsSafe`).
5. **Canvas resize mid-session.** Expected: a new generation, prepared off the render thread. Renders during preparation are refused and counted, and packets of the old generation stay valid while held. Pinned in Task 6 (`ResizeStartsANewGenerationPreparedOffTheRenderThread`).

---

## Where S0 stands (checked on `origin/main` 04520066 and open PRs)

| S0 item (spec section 3) | State | Blocks S1 to S3? |
|---|---|---|
| (a) video-out coalescing counter `coalescedFrames`, sender `framesPacerRejected`, `validate-gpu-encode.mjs` printing them | **PR #1289 open, not merged** | No |
| (a) 60 fps pacer refusals | **Fixed, merged** (#1292, 853c287f). Mac GPU-direct at the Program rate now picks by Program tick | No |
| (a) AVF `readyForMoreMediaData == NO` drop and empty-tap skip | **Still uncounted** (`AVFoundationEncoderAdapter.mm:217`, `:302` return true) | No, but blocks S5a |
| (a) VideoToolbox `framesSkipped()` published | **Not published** (only declared, `VideoToolboxGpuVideoEncoder.h:49`) | No, but blocks S5b |
| (a) rerun SRT/HEVC on a quiet Mac with the counters | **Not run** (PR #1292 body: "not verified live yet") | No |
| (b) per-frame ingest age at fetch | **Not found.** Only the aggregate `[zoom-slot]` log (`ZoomEngineRuntime.cpp:901`) | No |
| (c) render-thread hold against GPU waits | **Instrumented** (#1294: per-pass `InflightWait`/`GpuWait`/`Upload`/`Encode`, `MetalCompositorAdapter.mm:1152-1160`). No recorded measurement found | No, but needed before S4 |

**No remaining S0 item blocks S1 to S3.** The gate keeps all output paths unchanged by default. S0 does block S5 and every qualification run. Merge-order hazard: the in-progress monitor upload change (`fix/mac-monitor-upload-hold`: `SourceUploadRing.h`, `MetalCompositorTestHooks.h`, +276 lines in `MetalCompositorAdapter.mm`) touches the same file as Task 4. Start Task 4 only after that branch merges, then rebase. Reuse its `stallMetalCompositorQueueForTest` seam if it lands; do not duplicate it.

## Spec errors and stale statements found against current code

- **E1 (stale), 6.9 and S5b.** The 30 fps timestamp branch is merged: `ProgramFrame::programTick` (`Interfaces.h:440-445`), `programClockTick()`, and tick pacing (`RtmpOutputSenderAdapter.cpp:975-977`). The slot-clock conflict the spec predicts is **still present**: `slotClock_.observe(frame->frameNumber, ...)` runs when `deliverySequence > 0` (`RtmpOutputSenderAdapter.cpp:995-996`), and `kFor(chunk.frameNumber)` is applied at `:2603`. S5b must still fix it before the gate is ever on with a stream.
- **E2 (gap), 6.2.** "Slot count depth + 5" assumes delivered FIFO entries do not hold slots. If packets carried slot leases, a stalled consumer would pin up to depth + 2 FIFO entries plus depth in flight plus 1 being written, which is 2·depth + 3 and exceeds depth + 5 at depth 3. It would also turn a slow consumer into Program loss, which contradicts 6.2's own "a slow consumer must pin its own pool". **This plan: FIFO entries never lease a slot** (Task 3). S5b must take an encoder lease at delivery, capped at the VideoToolbox in-flight limit of 2, and count a skip when the cap is reached.
- **E3 (gap), 6.12 against 6.4.** Section 6.4 requires "GPU not finished" and "completed but handler had not run" as separate miss reasons. Section 6.12's list has no name for the second. This plan adds `completionPending`.
- **E4 (inconsistency), 6.4 against 6.5.** Section 6.4 has delivery read the shared event's signalled value. Section 6.5 says delivery makes no Metal calls. Resolved here: delivery may read `signaledValue` (a property read) but may not encode, commit, wait or allocate Metal objects.
- **E5 (gap), 6.6 in S3.** `latestDeliveredProgramFrame` is specified as "newest delivered packet whose shell-display copy has completed", but display export is S4. In S3 it returns the newest delivered packet. S4 must tighten it. Under the gate in S3, the Program monitor and the multiview PGM cell are blank: packets clear `sharedTexture` (Windows parity, `D3DProgramBuffer.h:726`), and Metal does not draw the `multiview-pgm:buffer-cell` marker (`MediaCore.cpp:4057`).
- **E6 (minor), 4.2.** The spec says macOS already passes slot and anchor through `renderDisplayTick`. True (`JsonRpcServer.cpp:801`), but Metal discards the anchor (`MetalCompositorAdapter.mm:146`). Task 4 keeps it.
- **E7 (landing order), section 7.** S3 "depends on S2" conflicts with the BACKLOG rule that a foundation lands only with its consumer: S2 alone has no consumer. This plan lands S3 first with a portable waiter. S2 (Task 5) then replaces it, and its consumer is already on main.
- **E8 (gap), 6.11.** The 2 s watchdog and "stop never waits without a bound on the GPU" give no number for stop. This plan uses the same 2 s.
- **E9 (parity detail), Windows `overflows`.** Windows increments `overflows` for admission refusals (expired, not monotonic, no capacity), for expired-ready retirement, for late publication and for FIFO drops (`D3DProgramBuffer.h:101-164`, `555`, `663`, `716`, `731`). The spec does not spell this out. Task 1 copies it, so the field keeps its Windows meaning.

## Landing units

Tasks are review units: each gets its own review gate. Merges follow the BACKLOG foundation rule.

| Landing unit (one PR) | Tasks | Why grouped | Mac default after merge |
|---|---|---|---|
| L1 | 1, 2, 3, 4 | The schedule and buffer are a foundation; the gated adapter wiring (Task 4) is their first real consumer | `unsupported`, byte-for-byte unchanged |
| L2 | 5 | S2. Its consumer (the buffer's delivery thread) is on main after L1 | `unsupported` |
| L3 | 6 | Lifecycle and GPU fault hardening of an existing consumer | `unsupported` |
| L4 | 7 | Additive telemetry skeleton (shared code; Windows CI and a Windows reviewer) | `unsupported` |

L2, L3 and L4 can merge independently in any order after L1. Tasks 1 to 3 cannot merge alone without breaking the foundation rule. That is a deliberate deviation from "each task independently mergeable" (owner question Q1).

## File map

| File | Responsibility | Task |
|---|---|---|
| `native/src/core/ProgramBufferSchedule.h/.cpp` (create) | Pure rules: admit, readiness, decide, leases, failure, generation. No threads, clocks or GPU types; no per-frame allocation | 1, 2 |
| `native/tests/ProgramBufferScheduleTest.cpp` (create) | Fake-clock tests plus the Windows scenario table | 1, 2 |
| `native/src/core/ProgramDeliveryClock.h` (create) | `IProgramDeliveryWaiter`, steady waiter, clock-pair conversion, sleep detector, wake-lateness stats | 3, 5 |
| `native/src/core/MachDeliveryWaiter.h/.cpp` (create, APPLE) | Time-constraint thread policy and `mach_wait_until` waiter | 5 |
| `native/tests/ProgramDeliveryClockTest.cpp` (create) | Portable conversion and statistics tests, plus Mac waiter tests | 3, 5 |
| `native/src/compositor/MetalProgramBuffer.h/.mm` (create) | Slots, completion, delivery thread, FIFO, diagnostics, stop | 3, 5, 6 |
| `native/src/compositor/MetalProgramBufferTestAccess.h` (create) | Test-only seams (GPU hold gate, slot pixel read, fault injection) | 3, 6 |
| `native/tests/MetalProgramBufferTest.mm` (create, ObjC++, `COREVIDEO_WITH_METAL AND NOT COREVIDEO_STUB` test block) | Real-GPU buffer tests | 3, 6 |
| `native/src/compositor/MetalCompositorAdapter.mm` (modify) | Gate, `ICompositor` overrides, render into slot | 4, 6 |
| `native/tests/MetalProgramBufferAdapterTest.mm` (create, ObjC++, same test block) | Adapter tests under and without the gate. A new file avoids conflicts in `MetalCompositorTest.cpp`. ObjC++ because it includes `MetalProgramBufferTestAccess.h` (`holdGpu`, `of()`), whose types name Metal objects | 4, 6 |
| `native/CMakeLists.txt` (modify) | Sources: `.cpp` in `corevideo_native`, `.mm` in the `if(APPLE)` list at `:206-227` with `-fobjc-arc`; portable tests in `corevideo-native-tests`, ObjC++ Metal tests in its `COREVIDEO_WITH_METAL AND NOT COREVIDEO_STUB` block (`:1185`) | 1, 3, 5 |
| `native/src/modules/Interfaces.h`, `native/src/core/CoreStateCapture.cpp`, `native/tests/ProgramBufferIntegrationTest.cpp` (modify) | Additive diagnostics fields and their JSON | 7 |

---

### Task 1: `ProgramBufferSchedule`: admission, readiness and the deadline decision (S1, part 1)

**Files:**
- Create: `native/src/core/ProgramBufferSchedule.h`, `native/src/core/ProgramBufferSchedule.cpp`
- Modify: `native/CMakeLists.txt`: add the `.cpp` to `corevideo_native` sources and the test to `corevideo-native-tests` next to `tests/ProgramPlayoutTimelineTest.cpp` (`:1119`)
- Test: `native/tests/ProgramBufferScheduleTest.cpp`

**Interfaces:**
- Consumes: `core::ProgramPlayoutTimeline` (`ProgramPlayoutTimeline.h`): `isExpired`, `deadlineNs`, `nextDeadlineNs`, `takeDue`, `nextSlot`. It is created lazily at the first admission as `ProgramPlayoutTimeline(depth, anchorNs, productionSlot)`, as in `D3DProgramBuffer.h:98`.
- Produces (namespace `corevideo::core`):
  - `int normalizeProgramBufferDepth(int requested);` returns 2 for 2 and 3 for anything else. This is the only place depth is narrowed.
  - `constexpr int kProgramSlotHeadroom = 3; constexpr int kEncoderSlotHeadroom = 2;`
  - `constexpr int programSlotCapacity(int depth)` returns `depth + kProgramSlotHeadroom + kEncoderSlotHeadroom`.
  - `constexpr int deliveredFifoCapacity(int depth)` returns `depth + 2`.
  - `enum class ProgramAdmitRefusal : uint8_t { None, Stopped, NoTiming, AnchorMismatch, Expired, NotMonotonic, NoCapacity, GenerationChange, Count };` `GenerationChange` is recorded only through `refuse()`, by the adapter during a resize (Task 6).
  - `enum class ProgramMissReason : uint8_t { NeverProduced, GpuLate, CompletionPending, PreparationLate, PublicationLate, NoCapacity, GenerationChange, HostSleep, Failed, Count };` `HostSleep` is the owner-ruled reason for slots missed while the Mac slept (B1). It is defined here so that Task 5 needs no schedule change.
  - `struct ProgramTicket { int index = -1; uint64_t revision = 0; int64_t slot = -1; bool valid() const; };`
  - `struct ProgramAdmission { ProgramTicket ticket; ProgramAdmitRefusal refusal = ProgramAdmitRefusal::None; int64_t deadlineNs = 0; };`
  - `struct ProgramMissRecord { int64_t slot = -1, deadlineNs = 0, observedNs = 0; ProgramMissReason reason = ProgramMissReason::NeverProduced; };`
  - `struct ProgramDecision { enum class Kind : uint8_t { Idle, Wait, Deliver, Miss } kind = Kind::Idle; ProgramTicket ticket; int64_t slot = -1, deadlineNs = 0, untilNs = 0, skippedSlots = 0; ProgramMissReason reason = ProgramMissReason::NeverProduced; uint64_t deliverySequence = 0; };`
  - `struct ProgramScheduleCounters { uint64_t admitted = 0, submitted = 0, delivered = 0, underruns = 0, overflows = 0, deadlineMisses = 0, lateGpuCompletions = 0, fifoDrops = 0; std::array<uint64_t, size_t(ProgramMissReason::Count)> misses{}; std::array<uint64_t, size_t(ProgramAdmitRefusal::Count)> refusals{}; bool anyMiss = false; ProgramMissRecord firstMiss, latestMiss; int occupancy = 0; };`
  - `class ProgramBufferSchedule` with:
    - `ProgramBufferSchedule(int depth, int capacity);` The caller passes a depth that is already normalized. Capacity must be in [depth + 1, 64]. All storage is allocated here.
      - Throws `std::invalid_argument` if `ProgramPlayoutTimeline(depth, 1).bufferFrames() != depth` (review J8). The timeline silently turns any depth other than 2 into 3, so without this check a future depth 1 would run depth-3 deadlines without complaint. The check makes that failure loud.
    - `ProgramAdmission admit(int64_t productionSlot, int64_t anchorNs, uint64_t unavailableMask = 0);` Bit i set means ticket i may not be chosen (the slot's IOSurface is in use).
    - `void submitted(const ProgramTicket&, uint64_t gpuSignalValue, int64_t submittedNs);`
    - `void gpuCompleted(const ProgramTicket&, int64_t completedNs, bool ok);` (`ok == false` is handled in Task 2; in Task 1 treat it as `ok`.)
    - `void ready(const ProgramTicket&, int64_t readyNs);`
    - `void abandon(const ProgramTicket&);`
    - `ProgramDecision decide(int64_t nowNs, uint64_t gpuSignalledValue);`
    - `void release(const ProgramTicket&, ProgramLeaseKind);` Declare `enum class ProgramLeaseKind : uint8_t { Delivered, Display, Encoder, Monitor, Count };` now. Task 1 implements only `Delivered`.
    - `void countFifoDrop();` (increments `fifoDrops` and `overflows`)
    - `void refuse(int64_t productionSlot, ProgramAdmitRefusal reason);` Only `GenerationChange` is valid here. Any other reason is a programming error: assert in debug builds, ignore in release. It increments `refusals[reason]` and `overflows`, and records the slot in the refused-slot ring.
    - `void relabelHostSleep(int64_t fromNs, int64_t toNs);` Use this for **outcome A** of the Task 5 Step 0 measurement, where `steady_clock` advances during sleep. It records one pending interval, and later calls widen it. At the next `decide` that reaches those slots, every slot whose deadline lies in `[fromNs, toNs]` is classified `HostSleep`, whatever its ticket state, instead of its usual reason. Any ticket goes Terminal with one overflow, as usual. The interval is dropped once `nextDeadline > toNs`. The anchor is unchanged, and there is no restart.
    - `void countUnskippedHostSleep(int64_t slots);` Use this for **outcome B**, where `steady_clock` stops during sleep, so the timeline sees no gap. It adds `slots` to `underruns` and to `misses[HostSleep]` immediately. It does not touch the timeline. It is ignored before the first admission and after stop or failure.
    - `std::optional<int64_t> nextDeadlineNs() const; int64_t slotDeadlineNs(int64_t slot) const; bool isFree(int index) const; ProgramScheduleCounters counters() const; int depth() const; int capacity() const;`

Rules the implementation must follow (copied from Windows `D3DProgramBuffer.h:90-170, 646-735`; E9):

- **Admit:**
  - Refuse `NoTiming` when slot < 0 or anchor ≤ 0.
  - Refuse `Stopped` when the schedule is stopped.
  - The first admission creates the timeline.
  - Refuse `AnchorMismatch` when the anchor differs from the timeline's.
  - Refuse `Expired` when `isExpired(slot)`.
  - Refuse `NotMonotonic` when slot ≤ the last admitted slot.
  - Refuse `NoCapacity` when no Free ticket is outside `unavailableMask`.
  - **Refused-slot ring.** `NoCapacity` and `GenerationChange` refusals record `{slot, reason}` in a fixed ring of `capacity` entries that overwrites its oldest entry. This replaces the single "last no-capacity slot" (review J6): with only one slot remembered, two refusals inside one decide window would leave the earlier one labelled `NeverProduced`. Slots refused `AnchorMismatch`, `NotMonotonic` or `Expired` are not recorded and are later counted `NeverProduced`. That is deliberate, and documented in the header comment.
  - `Expired`, `NotMonotonic`, `NoCapacity` and `AnchorMismatch` increment `overflows`. `NoTiming` and `Stopped` do not.
  - Every refusal increments `refusals[reason]`.
- **Ticket states:** Free, Admitted, Submitted, GpuComplete, Ready, Delivering, Terminal. A Terminal ticket becomes Free once its GPU work is complete (or it was never submitted) and every lease has been released.
- **Decide:**
  - Return `Idle` before the first admission or when stopped.
  - Return `Wait{untilNs = nextDeadline}` while now < nextDeadline.
  - Otherwise call `takeDue(now)`, then classify each skipped slot and then the target slot:
    - A Ready ticket for the target delivers. Set the `Delivering` state, take an implicit `Delivered` lease, set `deliverySequence = ++delivered`, and add `skippedSlots` to `underruns`.
    - Otherwise the target is a miss, and `underruns` increases by skipped + 1. Classify each missed slot by the first rule below that applies:
      - Deadline inside a pending host-sleep interval means `HostSleep`, whatever the ticket state.
      - Ready means `PublicationLate`.
      - GpuComplete means `PreparationLate`.
      - **Submitted** with `gpuSignalledValue >= ticket.signal` means `CompletionPending`.
      - Admitted (never submitted) or Submitted otherwise means `GpuLate`, which also increments `deadlineMisses`. An Admitted ticket has no signal value, so it can never be `CompletionPending`. `UnavailableMaskSkips...` exercises this, because it decides with signalled value 0.
      - No ticket, and the slot is in the refused-slot ring: the recorded reason (`NoCapacity` or `GenerationChange`).
      - No ticket otherwise means `NeverProduced`.
      - A Ready ticket also delivers only if its slot is not inside a pending host-sleep interval. A frame due while the Mac was asleep is never delivered late.
  - The sum of `misses` must always equal `underruns`.
  - A ticket whose slot was decided without delivery becomes Terminal and increments `overflows` exactly once.
  - A ticket that completes on the GPU after its slot was decided increments `lateGpuCompletions` (published as `gpuNotReady` in Task 3).
- **Allocation:** none after construction. Tickets live in a fixed array. Skipped-slot classification must be O(capacity), not O(skipped): a sleep can skip thousands of slots.

- [ ] **Step 1: Write the failing tests.** The constants come from the timeline rule. With depth 3 and anchor 1000: deadline(0) = 50'001'000, deadline(1) = 66'667'667, deadline(6) = 100'001'000 + 50'000'000 = 150'001'000, deadline(7) = 166'667'667. With depth 2 and anchor 0: deadline(0) = 33'333'334, deadline(1) = 50'000'000.

```cpp
#include "core/ProgramBufferSchedule.h"
#include <gtest/gtest.h>
using namespace corevideo::core;
using K = ProgramDecision::Kind;
namespace {
size_t r(ProgramMissReason x) { return static_cast<size_t>(x); }
size_t a(ProgramAdmitRefusal x) { return static_cast<size_t>(x); }
ProgramTicket readyAt(ProgramBufferSchedule& s, int64_t slot, uint64_t signal, int64_t anchor = 1000) {
  auto adm = s.admit(slot, anchor);
  EXPECT_EQ(adm.refusal, ProgramAdmitRefusal::None);
  s.submitted(adm.ticket, signal, 0);
  s.gpuCompleted(adm.ticket, 1, true);
  s.ready(adm.ticket, 1);
  return adm.ticket;
}
}  // namespace

TEST(ProgramBufferSchedule, DepthNormalizesOnlyToTwoOrThreeAndCapacityFollowsDepth) {
  EXPECT_EQ(normalizeProgramBufferDepth(2), 2);
  EXPECT_EQ(normalizeProgramBufferDepth(3), 3);
  EXPECT_EQ(normalizeProgramBufferDepth(1), 3);  // depth 1 is out of scope (owner, 2026-12-02)
  EXPECT_EQ(normalizeProgramBufferDepth(0), 3);
  EXPECT_EQ(normalizeProgramBufferDepth(4), 3);
  EXPECT_EQ(programSlotCapacity(2), 7);
  EXPECT_EQ(programSlotCapacity(3), 8);
  EXPECT_EQ(deliveredFifoCapacity(3), 5);
}
TEST(ProgramBufferSchedule, DeliversReadyFrameExactlyAtItsDeadline) {
  ProgramBufferSchedule s(3, 8);
  const auto adm = s.admit(0, 1000);
  EXPECT_EQ(adm.deadlineNs, 50'001'000);
  s.submitted(adm.ticket, 1, 2000); s.gpuCompleted(adm.ticket, 10'000'000, true); s.ready(adm.ticket, 10'000'000);
  auto d = s.decide(50'000'999, 1);
  EXPECT_EQ(d.kind, K::Wait); EXPECT_EQ(d.untilNs, 50'001'000);
  d = s.decide(50'001'000, 1);
  ASSERT_EQ(d.kind, K::Deliver);
  EXPECT_EQ(d.slot, 0); EXPECT_EQ(d.deadlineNs, 50'001'000); EXPECT_EQ(d.deliverySequence, 1u);
  s.release(d.ticket, ProgramLeaseKind::Delivered);
  EXPECT_EQ(s.counters().delivered, 1u); EXPECT_EQ(s.counters().underruns, 0u);
  EXPECT_EQ(s.counters().occupancy, 0);
}
TEST(ProgramBufferSchedule, GpuNotFinishedAtDeadlineIsGpuLateAndNeverDeliveredLater) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket; s.submitted(t, 1, 0);
  auto d = s.decide(50'001'000, 0);
  ASSERT_EQ(d.kind, K::Miss); EXPECT_EQ(d.reason, ProgramMissReason::GpuLate);
  s.gpuCompleted(t, 55'000'000, true); s.ready(t, 55'000'000);
  d = s.decide(60'000'000, 1);
  EXPECT_EQ(d.kind, K::Wait); EXPECT_EQ(d.untilNs, 66'667'667);
  // Decide the NEXT deadline too: a late Ready ticket must not be handed out for slot 1.
  d = s.decide(66'667'667, 1);
  ASSERT_EQ(d.kind, K::Miss); EXPECT_EQ(d.slot, 1); EXPECT_EQ(d.reason, ProgramMissReason::NeverProduced);
  const auto c = s.counters();
  EXPECT_EQ(c.delivered, 0u); EXPECT_EQ(c.underruns, 2u); EXPECT_EQ(c.deadlineMisses, 1u);
  EXPECT_EQ(c.lateGpuCompletions, 1u); EXPECT_EQ(c.overflows, 1u); EXPECT_TRUE(s.isFree(t.index));
}
TEST(ProgramBufferSchedule, SignalledButHandlerNotRunIsCompletionPendingNotADeadlineMiss) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket; s.submitted(t, 7, 0);
  const auto d = s.decide(50'001'000, 7);
  ASSERT_EQ(d.kind, K::Miss); EXPECT_EQ(d.reason, ProgramMissReason::CompletionPending);
  EXPECT_EQ(s.counters().deadlineMisses, 0u);
  EXPECT_EQ(s.counters().misses[r(ProgramMissReason::CompletionPending)], 1u);
}
TEST(ProgramBufferSchedule, GpuCompleteButNotReadyIsPreparationLate) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket; s.submitted(t, 1, 0); s.gpuCompleted(t, 2, true);
  EXPECT_EQ(s.decide(50'001'000, 1).reason, ProgramMissReason::PreparationLate);
}
TEST(ProgramBufferSchedule, ReadyFrameDecidedAtTheNextDeadlineIsPublicationLate) {
  ProgramBufferSchedule s(3, 8);
  readyAt(s, 0, 1);
  const auto d = s.decide(66'667'667, 1);  // late wake: slot 0 skipped, slot 1 is the target
  ASSERT_EQ(d.kind, K::Miss);
  EXPECT_EQ(d.slot, 1); EXPECT_EQ(d.skippedSlots, 1);
  const auto c = s.counters();
  EXPECT_EQ(c.misses[r(ProgramMissReason::PublicationLate)], 1u);
  EXPECT_EQ(c.misses[r(ProgramMissReason::NeverProduced)], 1u);
  EXPECT_EQ(c.underruns, 2u); EXPECT_EQ(c.overflows, 1u); EXPECT_EQ(c.delivered, 0u);
}
TEST(ProgramBufferSchedule, StallLongerThanDepthCountsEverySkippedSlot) {
  ProgramBufferSchedule s(3, 8);
  readyAt(s, 0, 1);
  const auto d = s.decide(150'001'000, 1);
  ASSERT_EQ(d.kind, K::Miss);
  EXPECT_EQ(d.slot, 6); EXPECT_EQ(d.skippedSlots, 6);
  const auto c = s.counters();
  EXPECT_EQ(c.underruns, 7u);
  EXPECT_EQ(c.misses[r(ProgramMissReason::PublicationLate)], 1u);
  EXPECT_EQ(c.misses[r(ProgramMissReason::NeverProduced)], 6u);
  EXPECT_EQ(*s.nextDeadlineNs(), 166'667'667);  // anchor never moved
}
TEST(ProgramBufferSchedule, OverrunShorterThanDepthIsAbsorbed) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket; s.submitted(t, 1, 0);
  s.gpuCompleted(t, 45'000'000, true); s.ready(t, 45'000'000);  // about 2.7 periods late, before the deadline
  EXPECT_EQ(s.decide(50'001'000, 1).kind, K::Deliver);
  EXPECT_EQ(s.counters().underruns, 0u);
}
TEST(ProgramBufferSchedule, AdmissionRefusalsAreCountedByReason) {
  ProgramBufferSchedule s(3, 4);
  EXPECT_EQ(s.admit(-1, 1000).refusal, ProgramAdmitRefusal::NoTiming);
  EXPECT_EQ(s.admit(0, 0).refusal, ProgramAdmitRefusal::NoTiming);
  for (int64_t slot = 0; slot < 4; ++slot) EXPECT_EQ(s.admit(slot, 1000).refusal, ProgramAdmitRefusal::None);
  EXPECT_EQ(s.admit(3, 1000).refusal, ProgramAdmitRefusal::NotMonotonic);
  EXPECT_EQ(s.admit(4, 2000).refusal, ProgramAdmitRefusal::AnchorMismatch);
  EXPECT_EQ(s.admit(4, 1000).refusal, ProgramAdmitRefusal::NoCapacity);
  const auto c = s.counters();
  EXPECT_EQ(c.refusals[a(ProgramAdmitRefusal::NoTiming)], 2u);
  EXPECT_EQ(c.overflows, 3u);  // NotMonotonic + AnchorMismatch + NoCapacity; NoTiming is not an overflow
  EXPECT_EQ(c.admitted, 4u);
}
TEST(ProgramBufferSchedule, UnavailableMaskSkipsInUseSlotsAndAnExpiredSlotIsRefused) {
  ProgramBufferSchedule s(3, 8);
  const auto first = s.admit(0, 1000, /*unavailable*/ 0b1);
  EXPECT_EQ(first.ticket.index, 1);
  (void)s.decide(150'001'000, 0);  // decides through slot 6
  EXPECT_EQ(s.admit(5, 1000).refusal, ProgramAdmitRefusal::Expired);
}
TEST(ProgramBufferSchedule, NoCapacityMissIsAttributedToTheRefusedSlot) {
  ProgramBufferSchedule s(3, 4);
  for (int64_t slot = 0; slot < 4; ++slot) s.submitted(s.admit(slot, 1000).ticket, slot + 1, 0);
  EXPECT_EQ(s.admit(4, 1000).refusal, ProgramAdmitRefusal::NoCapacity);
  (void)s.decide(116'667'667, 0);  // deadline(4) = 1000 + ceil(7e9/60) = 116'667'667
  EXPECT_EQ(s.counters().misses[r(ProgramMissReason::NoCapacity)], 1u);
}
TEST(ProgramBufferSchedule, TwoFrameDepthUsesItsOwnDeadlines) {
  ProgramBufferSchedule s(2, 7);
  const auto adm = s.admit(0, 1);
  EXPECT_EQ(adm.deadlineNs, 33'333'335);
  s.submitted(adm.ticket, 1, 0); s.gpuCompleted(adm.ticket, 1, true); s.ready(adm.ticket, 1);
  EXPECT_EQ(s.decide(33'333'334, 1).kind, K::Wait);
  EXPECT_EQ(s.decide(33'333'335, 1).kind, K::Deliver);
}
TEST(ProgramBufferSchedule, ADepthTheTimelineWouldRewriteIsRefusedLoudly) {
  EXPECT_THROW(ProgramBufferSchedule(1, 8), std::invalid_argument);  // timeline maps 1 -> 3
  EXPECT_THROW(ProgramBufferSchedule(4, 9), std::invalid_argument);
  EXPECT_NO_THROW(ProgramBufferSchedule(2, 7));
}
TEST(ProgramBufferSchedule, TwoRefusedSlotsInOneWindowKeepTheirOwnReason) {
  ProgramBufferSchedule s(3, 4);
  for (int64_t slot = 0; slot < 4; ++slot) s.submitted(s.admit(slot, 1000).ticket, slot + 1, 0);
  EXPECT_EQ(s.admit(4, 1000).refusal, ProgramAdmitRefusal::NoCapacity);
  EXPECT_EQ(s.admit(5, 1000).refusal, ProgramAdmitRefusal::NoCapacity);
  const auto d = s.decide(133'334'334, 0);  // deadline(5) = 1000 + ceil(8e9/60); slots 0..4 skipped
  ASSERT_EQ(d.kind, K::Miss); EXPECT_EQ(d.slot, 5); EXPECT_EQ(d.reason, ProgramMissReason::NoCapacity);
  const auto c = s.counters();
  EXPECT_EQ(c.misses[r(ProgramMissReason::NoCapacity)], 2u);
  EXPECT_EQ(c.misses[r(ProgramMissReason::GpuLate)], 4u);
  EXPECT_EQ(c.underruns, 6u);
}
TEST(ProgramBufferSchedule, GenerationChangeRefusalIsItsOwnMissReason) {
  ProgramBufferSchedule s(3, 8);
  readyAt(s, 0, 1);
  s.refuse(1, ProgramAdmitRefusal::GenerationChange);
  const auto first = s.decide(50'001'000, 1);
  ASSERT_EQ(first.kind, K::Deliver); s.release(first.ticket, ProgramLeaseKind::Delivered);
  const auto d = s.decide(66'667'667, 1);
  ASSERT_EQ(d.kind, K::Miss); EXPECT_EQ(d.reason, ProgramMissReason::GenerationChange);
  EXPECT_EQ(s.counters().refusals[a(ProgramAdmitRefusal::GenerationChange)], 1u);
  EXPECT_EQ(s.counters().overflows, 1u);
}
TEST(ProgramBufferSchedule, SleptSlotsAreHostSleepUnderrunsAndTheAnchorStays) {  // outcome A
  ProgramBufferSchedule s(3, 8);
  readyAt(s, 0, 1);
  const auto first = s.decide(50'001'000, 1);
  ASSERT_EQ(first.kind, K::Deliver); s.release(first.ticket, ProgramLeaseKind::Delivered);
  readyAt(s, 1, 2);                              // ready, but its deadline (66'667'667) falls in the sleep
  s.relabelHostSleep(60'000'000, 150'000'000);   // covers deadlines of slots 1..5, not slot 6 (150'001'000)
  const auto d = s.decide(150'001'000, 2);
  ASSERT_EQ(d.kind, K::Miss); EXPECT_EQ(d.slot, 6); EXPECT_EQ(d.reason, ProgramMissReason::NeverProduced);
  const auto c = s.counters();
  EXPECT_EQ(c.misses[r(ProgramMissReason::HostSleep)], 5u);   // slots 1..5, including the Ready slot 1
  EXPECT_EQ(c.misses[r(ProgramMissReason::PublicationLate)], 0u);
  EXPECT_EQ(c.underruns, 6u); EXPECT_EQ(c.delivered, 1u);
  EXPECT_EQ(*s.nextDeadlineNs(), 166'667'667);              // anchor 1000 unchanged, no restart
}
TEST(ProgramBufferSchedule, UnskippedSleepIsCountedWithoutMovingTheTimeline) {  // outcome B
  ProgramBufferSchedule s(3, 8);
  s.countUnskippedHostSleep(300);                // before the first admission: ignored
  EXPECT_EQ(s.counters().underruns, 0u);
  readyAt(s, 0, 1);
  s.countUnskippedHostSleep(300);
  const auto c = s.counters();
  EXPECT_EQ(c.underruns, 300u); EXPECT_EQ(c.misses[r(ProgramMissReason::HostSleep)], 300u);
  EXPECT_EQ(*s.nextDeadlineNs(), 50'001'000);
  EXPECT_EQ(s.decide(50'001'000, 1).kind, K::Deliver);  // the frame before the sleep still delivers
}
```

  Add two more tests:
  - **`ReconciliationHoldsForEveryOutcomeMix`.** Quantify over depth ∈ {2, 3} × 600 slots × outcomes drawn from a fixed `std::mt19937(1234)` over {ready-on-time, gpu-late, completion-pending, never-produced}. Count the fixture's ready-on-time slots in the test, independently of the schedule, as `expectedDelivered`. Assert `delivered == expectedDelivered`, `delivered + underruns == 600`, and `sum(misses) == underruns`. The fixture must complete every gpu-late and completion-pending ticket's GPU work (`gpuCompleted`) right after its slot is decided, and release every `Delivered` lease after each Deliver. Otherwise tickets stay held, capacity runs out, later ready-on-time slots are refused `NoCapacity`, and `delivered < expectedDelivered` for a reason the test did not intend.
  - **`SixtyMinutesOfSlotsKeepExactRationalDeadlines`.** Depth 3, anchor 0, 216'000 slots, each made ready and decided exactly at `slotDeadlineNs(s)`, releasing the `Delivered` lease after each Deliver (capacity 8 would otherwise run out at slot 8). Assert `delivered == 216000`, `underruns == 0`, and that the last delivered deadline equals the fixture constant `3'600'033'333'334`.

- [ ] **Step 2: Run the tests to verify they fail.**
  Run: `cmake --build native/build-metal --target corevideo-native-tests && native/build-metal/corevideo-native-tests --gtest_filter='ProgramBufferSchedule.*'`
  Expected: build FAIL with `core/ProgramBufferSchedule.h: No such file`.

- [ ] **Step 3: Implement the interfaces above in `ProgramBufferSchedule.h/.cpp`.** Store the timeline in `std::optional<ProgramPlayoutTimeline>`.

- [ ] **Step 4: Run the tests to verify they pass.** Same command; expected PASS. Also run `--gtest_filter='ProgramPlayoutTimeline.*'` and expect it unchanged.

- [ ] **Step 5: Mutations (apply each, confirm red, revert, report).**
  - Deliver a Ready ticket after its slot was decided. `GpuNotFinishedAtDeadline...` should go red.
  - Add `skippedSlots` to `underruns` without the +1 on a miss. `StallLonger...` and `Reconciliation...` should go red.
  - Classify a signalled-but-not-completed ticket as `GpuLate`. `SignalledButHandlerNotRun...` should go red.
  - Replace `ProgramPlayoutTimeline` with a constant 16'666'667 ns period. `SixtyMinutes...` should go red.
  - Stop counting `NotMonotonic` as an overflow. `AdmissionRefusals...` should go red.
  - Remember only the last refused slot instead of the ring. `TwoRefusedSlots...` should go red.
  - Ignore the host-sleep interval when classifying. `SleptSlots...` should go red (5 becomes 0, with `PublicationLate` 1).
  - Deliver a Ready ticket whose deadline lies inside the sleep interval. `SleptSlots...` should go red.
  - Let `countUnskippedHostSleep` move `nextSlot`. `UnskippedSleep...` should go red.
  - Remove the constructor depth check. `ADepthTheTimeline...` should go red.

- [ ] **Step 6: Commit.**
```bash
git add native/src/core/ProgramBufferSchedule.h native/src/core/ProgramBufferSchedule.cpp native/tests/ProgramBufferScheduleTest.cpp native/CMakeLists.txt
git commit -m "feat(core): portable Program buffer schedule (admission, deadline decision, miss reasons)"
```

### Task 2: `ProgramBufferSchedule`: leases, failure, watchdog and stop (S1, part 2)

**Files:**
- Modify: `native/src/core/ProgramBufferSchedule.h/.cpp`
- Test: `native/tests/ProgramBufferScheduleTest.cpp`

**Interfaces:**
- Consumes: Task 1.
- Produces:
  - `bool retain(const ProgramTicket&, ProgramLeaseKind);` Succeeds only while the ticket's revision is unchanged and the ticket is not Free. In practice that means while its `Delivered` lease or another lease is still held. It returns false for a stale or freed ticket, so a late caller can never pin a slot that render has reused (review J5). `release` now honours every kind; releasing a stale ticket is ignored. A per-ticket count per kind lives in a fixed array.
  - `void gpuCompleted(..., bool ok)` with `ok == false`: calls `fail(...)` and quarantines that ticket, so it never becomes Free again.
  - `bool checkWatchdog(int64_t nowNs);` Any ticket whose GPU work was submitted and has not completed, with `nowNs - submittedNs >= 2'000'000'000`, fails the schedule with `ProgramFailure::GpuTimeout` and is quarantined. Returns true if it failed now. This includes a **Terminal** ticket whose slot was already decided as a miss (spec 6.4: "no completion in 2 s"). A hung command buffer is decided `GpuLate` about 50 ms after submission, long before 2 s, so a watchdog that looked only at the Submitted state would never fire in production. (Review correction.)
  - `enum class ProgramFailure : uint8_t { None, GpuError, GpuTimeout, Internal };` `void fail(ProgramFailure, int64_t nowNs);` `ProgramFailure failure() const;` `bool failed() const;`
    - On failure, the failing ticket's slot, if not yet decided, counts one `misses[Failed]` and one underrun.
    - After failure, `decide` returns `Idle`, `admit` refuses `Stopped`, and no further misses are counted (Windows parity: `D3DProgramBuffer.h:616`).
  - `void stop();` Idempotent. Rejects admission, keeps counters, and counts nothing afterwards (spec 6.11: "Stop-after-intent slots are not underruns"). `bool stopped() const;`
  - `restartGeneration()` is **removed** (review response to B1 and J2). Host sleep is now counted on the same anchor (Task 1), and a resize builds a whole new `MetalProgramBuffer` (Task 6). That left no production caller, and an API with no caller is a foundation with no consumer. The counters carry no `generation`: it is the buffer's config generation.

- [ ] **Step 1: Write the failing tests.**

```cpp
TEST(ProgramBufferSchedule, TicketIsFreeOnlyAfterGpuCompletionAndEveryLease) {
  ProgramBufferSchedule s(3, 8);
  const auto t = readyAt(s, 0, 1);
  const auto d = s.decide(50'001'000, 1);
  ASSERT_EQ(d.kind, ProgramDecision::Kind::Deliver);
  s.retain(t, ProgramLeaseKind::Display);
  s.release(t, ProgramLeaseKind::Delivered);
  EXPECT_FALSE(s.isFree(t.index));
  s.release(t, ProgramLeaseKind::Display);
  EXPECT_TRUE(s.isFree(t.index));
}
TEST(ProgramBufferSchedule, LateCommandBufferKeepsItsSlotUntilItCompletes) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket; s.submitted(t, 1, 0);
  (void)s.decide(50'001'000, 0);
  EXPECT_FALSE(s.isFree(t.index));
  s.gpuCompleted(t, 70'000'000, true);
  EXPECT_TRUE(s.isFree(t.index));
}
TEST(ProgramBufferSchedule, GpuErrorFailsCountsOneMissAndQuarantinesTheSlot) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket; s.submitted(t, 1, 0);
  s.gpuCompleted(t, 2, /*ok*/ false);
  EXPECT_TRUE(s.failed()); EXPECT_EQ(s.failure(), ProgramFailure::GpuError);
  EXPECT_EQ(s.counters().misses[r(ProgramMissReason::Failed)], 1u);
  EXPECT_EQ(s.counters().underruns, 1u);
  EXPECT_EQ(s.decide(500'000'000, 1).kind, ProgramDecision::Kind::Idle);
  EXPECT_EQ(s.counters().underruns, 1u);  // nothing counted after failure
  EXPECT_EQ(s.admit(1, 1000).refusal, ProgramAdmitRefusal::Stopped);
  EXPECT_FALSE(s.isFree(t.index));
}
TEST(ProgramBufferSchedule, WatchdogFailsAtExactlyTwoSecondsWithoutCompletion) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket; s.submitted(t, 1, 1'000'000);
  EXPECT_FALSE(s.checkWatchdog(2'000'999'999));
  EXPECT_TRUE(s.checkWatchdog(2'001'000'000));
  EXPECT_EQ(s.failure(), ProgramFailure::GpuTimeout);
  s.gpuCompleted(t, 3'000'000'000, true);  // completion after quarantine
  EXPECT_FALSE(s.isFree(t.index));
}
TEST(ProgramBufferSchedule, WatchdogCoversACommandBufferWhoseSlotWasAlreadyDecided) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket; s.submitted(t, 1, 1'000'000);
  ASSERT_EQ(s.decide(50'001'000, 0).kind, ProgramDecision::Kind::Miss);  // Terminal, GPU still running
  EXPECT_TRUE(s.checkWatchdog(2'001'000'000));
  EXPECT_EQ(s.failure(), ProgramFailure::GpuTimeout);
  EXPECT_EQ(s.counters().underruns, 1u);  // slot already decided: no second (Failed) underrun
  EXPECT_FALSE(s.isFree(t.index));
}
TEST(ProgramBufferSchedule, StopRejectsAdmissionKeepsCountersAndCountsNothingMore) {
  ProgramBufferSchedule s(3, 8);
  readyAt(s, 0, 1); (void)s.decide(50'001'000, 1);
  s.stop(); s.stop();
  EXPECT_EQ(s.admit(1, 1000).refusal, ProgramAdmitRefusal::Stopped);
  EXPECT_EQ(s.decide(900'000'000, 1).kind, ProgramDecision::Kind::Idle);
  EXPECT_EQ(s.counters().delivered, 1u); EXPECT_EQ(s.counters().underruns, 0u);
}
TEST(ProgramBufferSchedule, RetainOfAFreedOrReusedTicketIsRefused) {
  ProgramBufferSchedule s(3, 8);
  const auto t = readyAt(s, 0, 1);
  const auto d = s.decide(50'001'000, 1);
  ASSERT_EQ(d.kind, ProgramDecision::Kind::Deliver);
  s.release(d.ticket, ProgramLeaseKind::Delivered);   // now Free
  EXPECT_FALSE(s.retain(t, ProgramLeaseKind::Display));
  EXPECT_TRUE(s.isFree(t.index));
  const auto again = s.admit(1, 1000, ~(uint64_t{1} << t.index));  // force reuse of the same index
  ASSERT_EQ(again.ticket.index, t.index);
  EXPECT_FALSE(s.retain(t, ProgramLeaseKind::Display));             // stale revision
  EXPECT_TRUE(s.retain(again.ticket, ProgramLeaseKind::Display));
}
```

  Also add **`WindowsScenarioTable`**: a table-driven test. Each row names the Windows test or code line it mirrors and is driven through `admit/submitted/gpuCompleted/ready/decide`. Rows:
  - `LateReadyHeadDoesNotStealTheFollowingDeadline` (`D3DProgramBufferTest.cpp:996`): slot 0 ready after deadline(0), slot 1 ready on time. Slot 1 delivers at deadline(1) with sequence 1.
  - `FailedProducerKeepsEmptyOutputReadsPaced` (`:1046`): covered at the Metal layer, so record the row as "Metal, Task 3".
  - `ExplicitStopPreservesRealMissesAndCeasesFurtherAdmission` (`:86`).
  - Expired-before-prepare retirement (`D3DProgramBuffer.h:538-561`): counts an overflow, not a second underrun.
  - FIFO drop (`:731`): `countFifoDrop` increments `overflows`.

  Each row asserts fixture constants for `delivered`, `underruns` and `overflows`.

- [ ] **Step 2: Run, verify fail.** `... --gtest_filter='ProgramBufferSchedule.*'`. Expected: compile errors for `retain`, `checkWatchdog`, `ProgramFailure`.
- [ ] **Step 3: Implement the Task 2 interfaces.**
- [ ] **Step 4: Run, verify pass.** Expected: all `ProgramBufferSchedule.*` PASS.
- [ ] **Step 5: Mutations.**
  - Free a ticket on decide without waiting for GPU completion. `LateCommandBufferKeepsItsSlot...` should go red.
  - Let the watchdog fire at `>` instead of `>=`. `WatchdogFailsAtExactly...` should go red.
  - Let the watchdog check only Submitted tickets. `WatchdogCoversACommandBuffer...` should go red.
  - Let `retain` succeed on a Free ticket. `RetainOfAFreed...` should go red.
  - Keep counting misses after `stop()`. `StopRejects...` should go red.
- [ ] **Step 6: Commit.** `git commit -m "feat(core): schedule leases, GPU failure, watchdog, stop and generations"`

### Task 3: `MetalProgramBuffer`: slots, GPU completion, delivery thread, FIFO (S3, part 1)

**Files:**
- Create: `native/src/core/ProgramDeliveryClock.h` (portable waiter interface and steady implementation only; Task 5 adds the rest)
- Create: `native/src/compositor/MetalProgramBuffer.h`, `native/src/compositor/MetalProgramBuffer.mm`, `native/src/compositor/MetalProgramBufferTestAccess.h`
- Modify: `native/CMakeLists.txt`: add the `.mm` to the `if(APPLE)` sources and to the `-fobjc-arc` property list (`:206-227`). That list also compiles in Apple stub builds, so gate the body of `MetalProgramBuffer.mm` with `#if COREVIDEO_WITH_METAL`, as `MetalCompositorAdapter.mm` is. Add `tests/MetalProgramBufferTest.mm` to the `if(COREVIDEO_WITH_METAL AND NOT COREVIDEO_STUB)` test block (`:1185`) with `-fobjc-arc`, next to `MetalOverlayRasterTest.mm`.
- Test: `native/tests/MetalProgramBufferTest.mm`. It must be Objective-C++: the API and the test helper use `id<MTLDevice>`, `id<MTLCommandBuffer>` and render passes, which a `.cpp` cannot compile. (Review correction: this was `.cpp`; `MetalCompositorTest.cpp` is C++ only because it touches nothing but `ICompositor`.) Use the device-skip pattern from `MetalCompositorTest.cpp:37-60` (no `GTEST_SKIP`).

**Interfaces:**
- Consumes: Tasks 1 and 2 (`ProgramBufferSchedule`, `programSlotCapacity`, `deliveredFifoCapacity`, `normalizeProgramBufferDepth`), `ProgramFrame`, `ProgramBufferDiagnostics` (`Interfaces.h:297-310`).
- Produces:
  - In `core/ProgramDeliveryClock.h`:
    - `class IProgramDeliveryWaiter { public: virtual ~IProgramDeliveryWaiter() = default; virtual int64_t nowNs() = 0; virtual void waitUntil(int64_t deadlineNs) = 0; virtual void wake() = 0; virtual bool realtimePolicyApplied() const { return false; } };` Time is `steady_clock` ns since epoch. `waitUntil` returns at or after the deadline, or early after `wake()`. It must never block longer than 20 ms per call, so stop stays bounded.
    - `std::unique_ptr<IProgramDeliveryWaiter> makeSteadyDeliveryWaiter();` (condition variable and `steady_clock`).
  - In `compositor/MetalProgramBuffer.h` (namespace `corevideo::compositor`):
    - `struct MetalProgramBufferConfig { int depth = 3; int width = 1920; int height = 1080; uint64_t generation = 1; };`
    - `class MetalProgramBuffer` with:
      - `static std::shared_ptr<MetalProgramBuffer> create(id<MTLDevice>, const MetalProgramBufferConfig&, std::unique_ptr<core::IProgramDeliveryWaiter>, std::string& error);`
        - Allocates `programSlotCapacity(depth)` in-process (non-global) BGRA IOSurfaces with `MTLTexture`s (RenderTarget | ShaderRead, `storageModeShared`), plus one `MTLSharedEvent`.
        - Starts the delivery thread, which idles until the first admission.
        - Starts no clock and produces no frame (`prepareProgramBuffer` contract, `Interfaces.h:1482-1484`).
        - Returns null with `error` set on any allocation failure.
      - `struct Slot { core::ProgramTicket ticket; id<MTLTexture> texture; uint32_t iosurfaceId = 0; };`
      - `std::optional<Slot> beginFrame(int64_t productionSlot, int64_t anchorNs);` Render thread; never blocks. Builds the `unavailableMask` from `IOSurfaceIsInUse`.
      - `void commitFrame(const Slot&, id<MTLCommandBuffer>, ProgramFrame frame);` Call it **after** the caller has finished building `frame` and **before** `[commandBuffer commit]` (review B2, option (a): commit after build). "Finished" means `warnings`, `health`, `graphicsFacts`, `renderPlanEvidence`, `gpuComposed`, `frameNumber` and `programTick` all hold their final values. The buffer never edits the frame's content afterwards, so Ready (GPU completion) always means a complete frame, and a degraded frame cannot be delivered as `live`. It:
        - encodes `encodeSignalEvent:value:` with the next signal value;
        - adds a completed handler that captures `std::shared_ptr<Shared>` and the ticket, and calls `gpuCompleted(ticket, steadyNowNs, status == MTLCommandBufferStatusCompleted)` then `ready(...)` (S3 has no derivatives, so GPU-ready equals Ready);
        - calls `schedule.submitted(...)`;
        - stores the frame as `shared_ptr<const ProgramFrame>` after `frame.releaseGraphicsPreparationLeases()`, clearing `sharedTexture`, `encoderSharedTexture` and `preview`, and setting `gpuOwner` to the shared state.
      - `void abandonFrame(const Slot&);`
      - `bool latest(ProgramFrame&) const;` (newest delivered; see E5). It stamps the same delivery fields as `take()` (`deliverySequence`, `deliveredAt100ns`, `timelineTimestamp100ns`, `productionSlot`, `productionAnchorNs`). `MediaCore`'s buffered branch keys scene attribution on `latest().deliverySequence` (`MediaCore.cpp:6294`); an unstamped peek would freeze `programFrame.sceneId`, the 2026-09-09 defect. (Review correction.)
      - `bool take(ProgramFrame&, int timeoutMs);` FIFO pop. Copy the frame outside any lock the delivery thread takes. Honour the timeout in every state, including stopped and failed.
      - `ProgramBufferDiagnostics diagnostics() const;`
      - `void beginStop();` Non-blocking, so it is safe on the render thread under `coreMutex`. It calls `schedule.stop()` under the leaf lock and `waiter.wake()`. From then on no admission is accepted and no miss is counted.
      - `void finishStop();` Blocking. It joins the delivery thread and, from Task 6, waits up to 2 s for in-flight command buffers. **Never call it on the render thread.**
      - `void stop();` Equivalent to `beginStop(); finishStop();`. Idempotent.
      - `bool matches(int width, int height, int depth) const; int slotCount() const; size_t slotBytes() const;`
- Ownership and memory (review J1):
  - The delivery thread is owned by the outer `MetalProgramBuffer`, never by `Shared`, and `finishStop()` joins it. `~Shared` never joins anything, so dropping the last `gpuOwner` or completion-handler reference on any thread is safe. `~Shared` releases Metal objects only.
  - **The delivery thread never runs a `ProgramFrame` destructor.** Every `shared_ptr<const ProgramFrame>` it displaces (the dropped oldest FIFO entry, the replaced `latest`) is moved into a fixed graveyard ring of `2 * programSlotCapacity(depth)` entries.
    - The bound holds by construction: each Deliver displaces at most 2 pointers, and Delivers between two drains cannot exceed the slots admitted, which is at most the capacity.
    - The ring is drained by `beginFrame` (render thread, every tick) and by `take()`. Each swaps the ring out under the lock into a local fixed array and destroys the entries after unlocking.
    - If the ring is ever full anyway, assert in debug builds. In release builds, keep the displaced pointer in the slot's stored-frame field, so nothing is freed on the delivery thread.
  - `take()`/`latest()` hand-off (review J3): the delivery thread holds the take mutex only to move a `shared_ptr` and stamp three integers, and it calls `notify_one()` **after** unlocking. `take()` pops under that mutex and copies the `ProgramFrame` after unlocking.
- Delivery loop:
  - `decide(waiter.nowNs(), event.signaledValue)`.
  - `Wait`: `waitUntil(untilNs)`.
  - `Idle`: `waitUntil(now + 20 ms)`.
  - `Deliver`: copy the stored `shared_ptr` into a fixed ring of `deliveredFifoCapacity(depth)` entries `{frame, deliverySequence, deliveredAt100ns, timelineTimestamp100ns = deadlineNs / 100}`. If the ring is full, drop the oldest and call `countFifoDrop()`. Update latest, release the `Delivered` lease, and notify `take`.
  - `Miss`: no work. Counters already moved.
  - On each wake, call `checkWatchdog(now)`.
  - **FIFO entries never retain a slot** (E2). `take()` stamps `deliverySequence`, `deliveredAt100ns`, `timelineTimestamp100ns`, `productionSlot` and `productionAnchorNs` onto the copied frame.
- Diagnostics mapping (Windows field names keep their meaning; E9):
  - `requestedFrames` = depth.
  - `activeFrames` = depth while priming or running, 0 once stopped or failed.
  - `capacity` = slot count. `occupancy` = `counters.occupancy`.
  - `produced` = `submitted`. `delivered`, `underruns`, `overflows` and `deadlineMisses` come straight from the counters.
  - `gpuNotReady` = `lateGpuCompletions` (GPU completed after its slot was decided).
  - `generation` = config generation.
  - `status`: `"priming"` until the first Deliver or Miss, then `"running"`, then `"stopping"`/`"stopped"`, or `"failed"`.
  - `displayUnconsumed` and `displayBusy` stay 0 until S4 adds display export, which increments them.
- `MetalProgramBufferTestAccess` (test-only, declared in its own header, defined in the `.mm`):
  - `static std::function<void()> holdGpu(MetalProgramBuffer&);` The **next** `commitFrame` only (one-shot) encodes `encodeWaitForEvent:` on a test event before its signal. Calling the returned function signals it. This is the `armPassGateForTest` pattern (`MetalPixelBufferTextures.h:79`). Completion really is late, never faked. Because one command queue executes in commit order and the shared event's value is monotonic, holding one command buffer also holds every later one on that queue. No test may expect a later slot to complete while an earlier slot is held. (Review correction: was "every later `commitFrame`", and the fixture below expected slot 2 to complete while slot 1 was held.)
  - `static void armRetainOnDeliver(MetalProgramBuffer&, int64_t productionSlot);` When that slot is delivered, the delivery thread calls `retain(ticket, Display)` **before** it releases `Delivered`. This is how S4's display export will hold a slot. Retaining after `take()` would hit a Free ticket, which Task 2's `retain` refuses (review J5). `static void releaseDelivered(MetalProgramBuffer&, int64_t productionSlot);` drops that `Display` lease.
  - `static std::thread::id deliveryThreadId(MetalProgramBuffer&);`
  - `static uint32_t centerPixel(MetalProgramBuffer&, int64_t productionSlot);` reads the slot holding that production slot and returns the 4 BGRA bytes as a little-endian `uint32_t` load, so opaque red (R=255, G=0, B=0, A=255) reads `0xFFFF0000`.

- [ ] **Step 1: Write the failing tests.** Shared helper: `commitSolid(buffer, device, queue, slot, anchor, rgba)` calls `beginFrame`, then a clear-colour render pass into `slot.texture` with `rgba`, then `commitFrame` with a `ProgramFrame` whose `frameNumber = slot + 1` and `programTick = slot + 1`, then `[cb commit]`. Use `anchor = steadyNowNs() + 20'000'000`. Expected deadline for slot s at depth d: `anchor + ceil((s + d) * 1e9 / 60)`. Compute it in the test with integer arithmetic, not by calling the timeline.

  Two fixture rules apply to every test below (review corrections):
  - **Pace commits beyond capacity.** No slot frees before its deadline (about 50 ms after its production time at depth 3), so committing more than `slotCount()` slots back to back is refused `NoCapacity`. Any test that commits more than 8 slots commits slot s no earlier than `anchor + s * 1e9 / 60` (its production time), like the real render loop.
  - **Stop before reading counters.** As on Windows, once the first frame is admitted the delivery loop counts a `NeverProduced` underrun for every later deadline with nothing committed. Every test that asserts `underruns`, `delivered` or `overflows` calls `stop()` right after its last expected take (or after polling `diagnostics()` until the expected `delivered` count, with a 2 s cap), and reads the counters after `stop()`.

```cpp
TEST(MetalProgramBuffer, DeliversEachCommittedFrameOnceInSlotOrderAtItsDeadline) {
  // depth 3; commit slots 0..5; take six frames with a 200 ms timeout each.
  // For each i: deliverySequence == i+1, productionSlot == i, programTick == i+1,
  // timelineTimestamp100ns == expectedDeadline(i)/100, (deliveredAt100ns + 1) * 100 > expectedDeadline(i)
  // (deliveredAt100ns truncates to 100 ns, so `deliveredAt100ns*100 >= deadline` can fail on an on-time wake),
  // sharedTexture.iosurfaceId == 0, gpuOwner != nullptr.
  // stop(); diagnostics: delivered 6, underruns 0, capacity 8.
}
TEST(MetalProgramBuffer, HeldGpuCompletionIsAMissNeverALateDelivery) {
  // Commit slot 0. Arm holdGpu (one-shot), commit slot 1, commit slot 2.
  // Release slot 1's gate 2 ms after expectedDeadline(1). Slot 2 queues behind slot 1 and can only
  // complete after that, still before expectedDeadline(2).
  // take() returns slots 0 then 2, never 1. stop().
  // diagnostics: deadlineMisses 1, underruns 1, gpuNotReady 1, delivered 2.
}
TEST(MetalProgramBuffer, RetainedSlotKeepsItsPixelsAfterLaterRenders) {
  // armRetainOnDeliver(0); commit slot 0 solid (255,0,0,255); take it.
  // Commit slots 1..12 with other colours, paced at production time, forcing slot reuse at capacity 8; take them.
  // centerPixel(0) == 0xFFFF0000 (see centerPixel); then releaseDelivered(0).
}
TEST(MetalProgramBuffer, NoFreeSlotRefusesImmediatelyWithoutBlocking) {
  // holdGpu; beginFrame+commit slots 0..7 succeed; beginFrame(8) returns nullopt in < 2 ms.
  // diagnostics.overflows == 1; release the gate.
}
TEST(MetalProgramBuffer, StalledConsumerDropsOldestAndNeverPinsSlots) {
  // depth 3: commit 30 consecutive slots, paced at production time, without calling take;
  // poll diagnostics until delivered == 30 (2 s cap), then stop().
  // Every beginFrame succeeded (no nullopt).
  // take() yields exactly deliverySequence 26..30, then false.
  // diagnostics: delivered 30, overflows 25 (FIFO drops), underruns 0.
}
TEST(MetalProgramBuffer, StopIsIdempotentKeepsCountersAndTakeStillHonoursItsTimeout) {
  // Deliver 2, stop(), stop(); status "stopped", activeFrames 0, delivered 2;
  // take(f, 20) returns false after >= 18 ms; beginFrame returns nullopt.
}
TEST(MetalProgramBuffer, StopIsBoundedWhileWaitingOnAFarDeadline) {
  // Commit slot 0 with anchor = steadyNow + 10 s, so the delivery thread waits on a deadline about 10 s away.
  // stop() returns in < 50 ms. The bound comes from the waiter's 20 ms cap per waitUntil
  // (mach_wait_until cannot be interrupted by wake()).
}
TEST(MetalProgramBuffer, DeliveryThreadNeverRunsAFrameDestructor) {
  // Every committed frame's renderPlanEvidence is a shared_ptr<const CompositorRenderPlan> with a custom deleter
  // that records std::this_thread::get_id() into a test-owned vector (pre-reserved; guarded by a mutex).
  // Commit 30 slots paced at production time without calling take (forces 25 FIFO drops and 30 latest replacements);
  // poll until delivered == 30; then take() everything; stop(); drop the buffer.
  // Every recorded thread id != deliveryThreadId(buffer); the vector has 30 entries (every frame was destroyed somewhere).
}
TEST(MetalProgramBuffer, BeginStopIsNonBlockingAndCountsNothingAfter) {
  // holdGpu; commit slot 0; beginStop() returns in < 1 ms; wait past expectedDeadline(3);
  // underruns unchanged since beginStop; release the gate; finishStop() returns within 2.2 s.
}
TEST(MetalProgramBuffer, BufferDoesNotRetainGraphicsPreparationLeases) {
  // ProgramFrame with graphicsFacts[0].preparedResource = make_shared<const GraphicsPreparedResource>();
  // keep a weak_ptr. After commitFrame and the test dropping its copy, weak.expired() is true.
}
```

  Write each body in full from the comments; the assertions listed are the required ones.

- [ ] **Step 2: Run, verify fail.** `cmake --build native/build-metal --target corevideo-native-tests && native/build-metal/corevideo-native-tests --gtest_filter='MetalProgramBuffer.*'`. Expected: build FAIL (missing header).
- [ ] **Step 3: Implement `ProgramDeliveryClock.h` (waiter interface and steady waiter) and `MetalProgramBuffer` per the interfaces.** Guard the schedule with one leaf lock (`os_unfair_lock` recommended). `take`'s wait may use its own `std::mutex`/`condition_variable`. The delivery thread holds that mutex only to push a `shared_ptr` and notify.
- [ ] **Step 4: Run, verify pass.** Run the filter three times on a quiet machine; all must PASS each time.
- [ ] **Step 5: Mutations.**
  - Have FIFO entries hold a `Display` lease. `StalledConsumer...` should go red with refusals.
  - Mark Ready at commit instead of in the completion handler. `HeldGpuCompletion...` should go red.
  - Stamp `timelineTimestamp100ns` with delivery wall time. `DeliversEach...` should go red.
  - Skip `releaseGraphicsPreparationLeases`. `BufferDoesNotRetain...` should go red.
  - Reset displaced FIFO and `latest` pointers in place instead of moving them to the graveyard. `DeliveryThreadNeverRuns...` should go red.
  - Join the delivery thread inside `beginStop()`. `BeginStopIsNonBlocking...` should go red.
  - Pick slots without the `IOSurfaceIsInUse` mask. Write a test where the test holds `IOSurfaceIncrementUseCount` on slot 0's surface and assert it is not chosen; it should go red under this mutation.
- [ ] **Step 6: Commit.** `git commit -m "feat(mac): MetalProgramBuffer slots, GPU-proven readiness and scheduled delivery"`

### Task 4: Wire the adapter behind `COREVIDEO_MAC_PROGRAM_BUFFER=1` (S3, part 2; first consumer, closes L1)

**Files:**
- Modify: `native/src/compositor/MetalCompositorAdapter.mm`. Members are near `:2069-2084`. The overrides go beside `setProgramProductionTiming` (`:146`). Touch points: `render()` (`:148-270`) and `renderPassInto` (`:1095-1150`).
- Test: `native/tests/MetalProgramBufferAdapterTest.mm` (create; add to the CMake `if(COREVIDEO_WITH_METAL AND NOT COREVIDEO_STUB)` test block with `-fobjc-arc`)

**Interfaces:**
- Consumes: Task 3's `MetalProgramBuffer` API, plus `makeSteadyDeliveryWaiter()` (Task 5 swaps the waiter).
- Produces (`ICompositor` overrides, `Interfaces.h:1476-1490`):
  - `configureProgramBuffer(int frames)`: latches `const char* gate = std::getenv("COREVIDEO_MAC_PROGRAM_BUFFER"); bufferEnabled_ = gate && std::string_view(gate) == "1";` (a string comparison, not a pointer comparison) and `requestedDepth_ = normalizeProgramBufferDepth(frames)`. A later env change has no effect.
  - `prepareProgramBuffer(w, h)`: if enabled, creates the buffer at `ensurePipeline()`'s device with `MetalProgramBufferConfig{requestedDepth_, w, h, 1}`. On failure, logs `[program-buffer-failure] stage=prepare error=...` and leaves status `failed`.
  - `programBufferFrames()` returns `bufferEnabled_ ? requestedDepth_ : 0`. It stays non-zero after failure (spec 6.11).
  - `setProgramProductionTiming(slot, anchorNs)` now stores both (E6).
  - `latestDeliveredProgramFrame` and `takeDeliveredProgramFrame` forward to the buffer. With no buffer, take sleeps `timeoutMs` and returns false (D3D11 parity, `D3D11CompositorAdapter.cpp:375-378`).
  - `programBufferDiagnostics()` forwards to the buffer. With no buffer: when **disabled** it returns a default-constructed `ProgramBufferDiagnostics{}`, exactly what Metal returns today (`requestedFrames` 3, status `"unsupported"`). Returning `requestedFrames = programBufferFrames()` (0) would change the published `programBuffer.requestedFrames` with the gate off. (Review correction.) When **enabled** with no buffer it returns `requestedFrames = programBufferFrames()` and status `"failed"`.
  - `stopProgramDelivery()` calls `buffer->stop()`.
- Render-path rules when enabled, buffered, with timing (slot ≥ 0 and anchor > 0):
  - **Commit after build (review B2, option (a)).** The order inside `render()` is:
    1. `beginFrame`;
    2. encode the Program pass into `slot.texture` **without committing**. Split `renderPassInto` so the buffered Program pass returns its uncommitted `id<MTLCommandBuffer>`; the GPU-timing completed handler is still added;
    3. build the frame completely, as `render()` does today at `:198-237` (overlay warnings, `health`, graphics preparations and facts, `renderPlanEvidence`, `gpuComposed`);
    4. `buffer->commitFrame(slot, cb, frame)` with a copy of that frame;
    5. `[cb commit]`;
    6. only then the taps that read the slot: `dispatchVcamTap`, `exportEncoderTexture`, and the preview/readback on full ticks. They commit after the Program pass on the same queue, so they still read this frame's pixels.
  - The unbuffered path keeps today's order exactly.
  - The buffered Program pass skips `dispatch_semaphore_wait(inflight_)` and its signal in the handler. Slot availability is the back-pressure (spec 6.4).
  - Every other reader of the Program texture in that tick reads the **current slot**, not `program_`: `exportEncoderTexture`, `dispatchVcamTap`, `readPreviewViaGpuDownscale`, `harvestAndKickFullResTap` and the readback at `:1071`. Do this through one accessor, `PassTarget& programTarget()`. They encode on the same queue after the Program pass, so GPU order makes them read this frame's pixels.
  - Grep for every `program_` use and record each one's disposition in the PR (spec 6.2: "Anything that assumes a stable Program texture or ID must be found in S3").
- `beginFrame` refused, or no timing: render into `program_` exactly as today. The frame is not queued.
- Disabled: no buffer object, no thread, no behaviour change.

- [ ] **Step 1: Write the failing tests.** Every test calls `unsetenv("COREVIDEO_MAC_PROGRAM_BUFFER")` in setup and teardown.

```cpp
TEST(MetalProgramBufferAdapter, GateOffIsUnsupportedAndUnchanged) {
  // configureProgramBuffer(3); prepareProgramBuffer(1920,1080);
  // programBufferFrames()==0; diagnostics.status=="unsupported"; capacity==0; requestedFrames==3 (today's default, unchanged);
  // three renders with setProgramProductionTiming(s, now) return the same nonzero sharedTexture.iosurfaceId (stable program_);
  // takeDeliveredProgramFrame(f, 20) is false and takes >= 18 ms.
}
TEST(MetalProgramBufferAdapter, GateIsLatchedAtConfigure) {
  // configure(3) with the env unset; then setenv("COREVIDEO_MAC_PROGRAM_BUFFER","1",1); programBufferFrames()==0.
  // Separately: setenv value "true" -> configure(3) -> programBufferFrames()==0 (exactly "1" only).
}
TEST(MetalProgramBufferAdapter, GateOnDeliversRenderedSlotsOnTheScheduleTimeline) {
  // setenv "1"; configure(2) -> programBufferFrames()==2; prepare(1920,1080) -> status "priming", capacity 7.
  // anchor = steadyNow+20ms; render 8 plans (skipCpuReadback=true) with setProgramProductionTiming(s, anchor),
  // rendering slot s no earlier than anchor + s*1e9/60. Capacity is 7, so 8 back-to-back renders would refuse slot 7.
  // take 8: productionSlot==s, productionAnchorNs==anchor, programTick==s+1, frameNumber strictly increasing,
  // timelineTimestamp100ns == (anchor + ceil((s+2)e9/60))/100, sharedTexture.iosurfaceId==0. delivered==8.
}
TEST(MetalProgramBufferAdapter, DeliveredPacketCarriesTheRenderedFramesHealthWarningsAndEvidence) {
  // gate on, depth 3, prepared. Slot 0: a plan with one overlay layer whose raster is cold, so render() returns
  // "graphics-preparing" in warnings and health "degraded" (MetalCompositorAdapter.mm:202-204), and
  // observeGraphicsSubjects = true (so renderPlanEvidence is set). Keep the returned frame R0.
  // Slot 1: a plain plan, no overlay; keep R1 (health "live").
  // take both. For slot 0: health == "degraded" == R0.health; warnings == R0.warnings (contains "graphics-preparing");
  // renderPlanEvidence != nullptr and its renderPlanId == R0.renderPlanId; graphicsFacts.size() == R0.graphicsFacts.size().
  // For slot 1: health == "live". The fixture constants are "degraded", "graphics-preparing" and "live", not values read back from the buffer.
}
TEST(MetalProgramBufferAdapter, DepthOtherThanTwoNormalizesToThree) {
  // setenv "1"; configure(5) -> 3; configure(1) on a fresh compositor -> 3.
}
TEST(MetalProgramBufferAdapter, UntimedRenderStillRendersAndIsNotQueued) {
  // gate on, prepared; render with setProgramProductionTiming(-1, 0): frame.gpuComposed true;
  // diagnostics.produced unchanged; take(f, 20) false.
}
TEST(MetalProgramBufferAdapter, BufferedProgramPassNeverWaitsOnTheInflightSemaphore) {
  // gate on; holdGpu(buffer) through the test access (expose the adapter's buffer via MetalProgramBufferTestAccess::of(ICompositor&));
  // render 5 timed frames: each render() returns in < 10 ms (the old path blocks ~1 s at the 4th); release the gate.
}
TEST(MetalProgramBufferAdapter, StopProgramDeliveryStopsAndKeepsDepth) {
  // gate on; deliver 2; stopProgramDelivery(); status "stopped"; programBufferFrames() still 2.
}
```

- [ ] **Step 2: Run, verify fail.** `--gtest_filter='MetalProgramBufferAdapter.*'`. Expected: the gate-on tests FAIL (`programBufferFrames()` is 0), and the gate-off test passes. Gate-off passing before the change is expected; its value is as a regression guard.
- [ ] **Step 3: Implement the overrides and the buffered render path.** Also add `static std::shared_ptr<MetalProgramBuffer> of(ICompositor&)` to `MetalProgramBufferTestAccess`, implemented in the adapter `.mm`.
- [ ] **Step 4: Run, verify pass.** Run the new filter, the full `MetalCompositor*`, `Metal*Pixel*`, `ProgramBufferIntegration.*` and `ProgramBufferSchedule.*` filters, then the whole `corevideo-native-tests` binary. Expected: all PASS, with no change in pre-existing test counts.
- [ ] **Step 5: Manual check, gate off and gate on (record in the PR).**
  - Build the core and run the app with the gate unset. The `[program-buffer]` verbose log shows `status=unsupported`.
  - With `COREVIDEO_MAC_PROGRAM_BUFFER=1`, 60 s idle: `status=running`, `underruns=0`, and `delivered` grows by about 60 per second.
  - The Program monitor and PGM cell are blank under the gate (E5, expected until S4).
  - Recording is not expected to work under the gate (S5a).
- [ ] **Step 6: Mutations.**
  - Read the gate in `programBufferFrames()` instead of latching it. `GateIsLatched...` should go red.
  - Restore the inflight acquire on the buffered pass. `BufferedProgramPassNeverWaits...` should go red.
  - Call `commitFrame` straight after encoding, before the warnings and evidence are filled. `DeliveredPacketCarries...` should go red (slot 0 delivered as `live`, with no evidence).
  - Leave `exportEncoderTexture` reading `program_`. Add an assertion to `GateOnDelivers...` that the encoder ring is untouched under the gate when no stream is enabled, and confirm by reading the grep table. This is confirmatory: no S3 test can see it. S5b pins it with pixels.
- [ ] **Step 7: Commit and open PR L1 (Tasks 1 to 4).** `git commit -m "feat(mac): gate the Metal Program buffer behind COREVIDEO_MAC_PROGRAM_BUFFER=1 (default unsupported)"`. The PR body states: default behaviour unchanged, depth 2|3, what is blank under the gate, and the `program_` disposition table.

### Task 5: Delivery clock, real-time thread, clock domains and sleep (S2; L2)

**Files:**
- Modify: `native/src/core/ProgramDeliveryClock.h`
- Create: `native/src/core/MachDeliveryWaiter.h`, `native/src/core/MachDeliveryWaiter.cpp` (in `if(APPLE)` sources; plain C++ using `<mach/mach_time.h>`, `<mach/thread_policy.h>`)
- Modify: `native/src/compositor/MetalProgramBuffer.mm`: use `makeMachDeliveryWaiter()` on Apple, record wake lateness, handle discontinuity
- Test: `native/tests/ProgramDeliveryClockTest.cpp`

**Interfaces:**
- Consumes: Task 3's `IProgramDeliveryWaiter`; Task 1's `relabelHostSleep(fromNs, toNs)` and `countUnskippedHostSleep(slots)`. Step 0 decides which of the two is called.
- Produces (portable, `core/ProgramDeliveryClock.h`):
  - `struct HostTimebase { uint32_t numer = 1, denom = 1; };`
  - `struct ClockPair { int64_t steadyNs = 0; uint64_t hostTicks = 0; };`
  - `uint64_t steadyDeadlineToHostTicks(int64_t deadlineNs, ClockPair pair, HostTimebase tb);` Rounds **up**, so the wake is never early. A deadline at or before `pair.steadyNs` returns `pair.hostTicks`.
  - `class SleepDiscontinuityDetector { public: bool observe(uint64_t absoluteTicks, uint64_t continuousTicks, HostTimebase tb); int64_t lastJumpNs() const; };` The first call primes and returns false. It returns true when `(continuous - absolute)` grew by ≥ 1'000'000 ns since the previous call (time spent asleep).
  - `class WakeLatenessStats { public: void record(int64_t latenessNs); uint64_t count() const; uint64_t earlyWakes() const; int64_t maxNs() const; int64_t percentileUpperBoundNs(double p) const; };` Uses fixed power-of-two nanosecond buckets and no allocation. A percentile returns the upper bound of the bucket holding the ⌈p·count⌉-th sample.
- Produces (Apple, `core/MachDeliveryWaiter.h`): `std::unique_ptr<IProgramDeliveryWaiter> makeMachDeliveryWaiter();`
  - On the first `waitUntil` from a thread, it applies `THREAD_TIME_CONSTRAINT_POLICY`: period 16'666'667 ns, computation 500'000 ns, constraint 1'000'000 ns, preemptible, converted to host ticks. `realtimePolicyApplied()` reports whether that succeeded.
  - `waitUntil` samples a `ClockPair` immediately before each sleep, then calls `mach_wait_until(min(deadline, now + 20 ms))`.
- `MetalProgramBuffer` additions:
  - Record `now - targetDeadline` after every `Wait` wake into `WakeLatenessStats`.
  - **Host sleep (owner decision 2026-12-02, review B1): slept slots are underruns with reason `HostSleep`. The anchor is unchanged and there is no restart.** On every wake, **before** `decide`, the delivery thread calls `SleepDiscontinuityDetector::observe(mach_absolute_time(), mach_continuous_time(), tb)`. On true, with `sleptNs = lastJumpNs()` and `now = waiter.nowNs()`, it calls exactly one of these, fixed at compile time by the Step 0 result (a constant `kSteadyClockAdvancesDuringSleep` in `MachDeliveryWaiter.h`, with the measurement cited in its comment):
    - **Outcome A** (`steady_clock` advanced across the sleep): `schedule.relabelHostSleep(now - sleptNs, now)`. `takeDue` skips those slots by itself, and the relabel names them `HostSleep`.
    - **Outcome B** (`steady_clock` stopped): `schedule.countUnskippedHostSleep(sleptNs * 60 / 1'000'000'000)`. Nothing is skipped in the steady domain, so the count comes from the slept time. **Owner confirmation is needed before B ships (Q5)**, because output timestamps will show no gap for slots counted as missed.
  - It sets a flag. The diagnostics poll, off the delivery thread, logs `[program-buffer] host-sleep slept_ns=... slots=... outcome=A|B` once, because the delivery thread does no I/O.
  - Accessors for Task 7: `bool realtimePolicyApplied() const; WakeLatenessStats wakeLateness() const;`

- [ ] **Step 0 (run first; the sleep design depends on it): settle whether `steady_clock` advances while the Mac sleeps.**
  - Build a throwaway program in the session scratchpad, outside the repo:
    `clang++ -std=c++20 -O2 sleepclock.cpp -o sleepclock`.
  - Every 500 ms it prints `steady_clock` ns, `mach_absolute_time`, `mach_continuous_time` (converted to ns) and `clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW)`.
  - Run it, then `pmset sleepnow`. Wake after about 60 s by the wall clock and read the line pair that straddles the sleep.
  - **Outcome A:** the `steady_clock` delta ≈ the `mach_continuous_time` delta (about 60 s).
  - **Outcome B:** the `steady_clock` delta ≈ the `mach_absolute_time` delta (about 0.5 s).
  - Anything else (partial advance, a backward step) stops this task: report it. Record the macOS version, the hardware and both deltas in the PR and in the comment on `kSteadyClockAdvancesDuringSleep`.
  - If `pmset sleepnow` needs privileges, ask the owner to sleep the machine from the menu. Do not guess the outcome.
  - Task 1 already supports both outcomes, so nothing earlier depends on this result.

- [ ] **Step 1: Write the failing tests.** These are portable and run on every platform.

```cpp
TEST(ProgramDeliveryClock, DeadlineConvertsToHostTicksRoundingUp) {
  const ClockPair pair{1'000'000'000, 24'000'000};
  EXPECT_EQ(steadyDeadlineToHostTicks(1'016'666'667, pair, {125, 3}), 24'400'001u);  // 50'000'001/125 = 400'000.008 -> 400'001
  EXPECT_EQ(steadyDeadlineToHostTicks(1'016'666'667, pair, {1, 1}), 40'666'667u);
  EXPECT_EQ(steadyDeadlineToHostTicks(999'999'999, pair, {125, 3}), 24'000'000u);  // already due
}
TEST(ProgramDeliveryClock, SleepDetectorFiresOnlyWhenContinuousTimeOutrunsAbsolute) {
  SleepDiscontinuityDetector d;
  EXPECT_FALSE(d.observe(0, 0, {1, 1}));
  EXPECT_FALSE(d.observe(16'666'667, 16'666'667, {1, 1}));
  EXPECT_FALSE(d.observe(33'333'334, 33'333'334 + 999'999, {1, 1}));
  EXPECT_TRUE(d.observe(50'000'000, 5'050'000'000, {1, 1}));
  EXPECT_EQ(d.lastJumpNs(), 5'000'000'000 - 999'999);
}
TEST(ProgramDeliveryClock, WakeLatenessStatsUseBucketUpperBoundsAndExactMax) {
  WakeLatenessStats s;
  for (int i = 0; i < 98; ++i) s.record(100'000);
  s.record(2'000'000); s.record(9'000'000); s.record(-5);
  EXPECT_EQ(s.count(), 101u); EXPECT_EQ(s.earlyWakes(), 1u); EXPECT_EQ(s.maxNs(), 9'000'000);
  EXPECT_EQ(s.percentileUpperBoundNs(0.50), 131'072);
  EXPECT_EQ(s.percentileUpperBoundNs(0.99), 2'097'152);
}
```

  Mac-only tests (`#if defined(__APPLE__)`):
  - **`MachWaiterNeverWakesEarlyAndReportsItsPolicy`**: 60 waits to deadlines spaced 16'666'667 ns apart. Every return has `steady now >= deadline`. `realtimePolicyApplied()` is true. A false result is a finding to report; do not weaken the assert.
  - **`DISABLED_MachWaiterWakeLatencyReport`**: 3600 waits; prints p50, p99 and max.
  - **`DISABLED_SteadyVersusHostClocksReport`**: samples `steady_clock`, `mach_absolute_time` and `mach_continuous_time` every 100 ms for 10 s; prints offset and drift. This answers the spec's unverified clock-source question.

- [ ] **Step 2: Run, verify fail.** `--gtest_filter='ProgramDeliveryClock.*'`. Expected: build FAIL.
- [ ] **Step 3: Implement.** The conversion must avoid 64-bit overflow for deadlines up to 10 days ahead: use `__int128` or split the multiply.
- [ ] **Step 4: Run, verify pass.** Then run `MetalProgramBuffer.*` and `MetalProgramBufferAdapter.*` again; all PASS.
- [ ] **Step 5: Measure on a quiet Mac, on AC power (record in the PR, labelled "measured").**
  - `native/build-metal/corevideo-native-tests --gtest_also_run_disabled_tests --gtest_filter='ProgramDeliveryClock.DISABLED_*'`. Record p50, p99 and max wake lateness, plus the clock offsets and drift.
  - Repeat the latency report with a parallel load: `scripts/qa/gpu-contention` if it builds, or the app at 1080p60 with outputs off.
  - Sleep check: run the core with the gate on, run `pmset sleepnow`, sleep about 60 s, wake.
    - Expect exactly one `host-sleep` log line.
    - Expect `misses.hostSleep` (Task 7; before L4 lands, the schedule counters in a debug log) ≈ slept seconds × 60, within ±2.
    - Expect no `neverProduced` burst for that interval, the generation unchanged, and delivery resuming with `underruns` flat afterwards.
    - If `pmset` needs privileges, mark this item unverified rather than skipping silently.
  - The render and audio thread QoS A/B and the `NSProcessInfo` activity assertion are **not** in this task (see S2b in the outline).
- [ ] **Step 6: Mutations.**
  - Round the conversion down. `DeadlineConverts...` should go red.
  - Use `mach_absolute_time` for both detector inputs at the `MetalProgramBuffer` call site. This is confirmatory: `SleepDetector...` feeds the detector its own values and cannot see the call site. Only the Step 5 `pmset` sleep check catches it, so record that result for this mutation.
  - Remove the 20 ms cap on a single `waitUntil` in the Mach waiter. Task 3's `StopIsBoundedWhileWaitingOnAFarDeadline` should go red from the stop latency. (`StopIsIdempotent...` asserts no stop latency, so it cannot catch this.)
- [ ] **Step 7: Commit and open PR L2.** `git commit -m "feat(mac): time-constraint delivery thread, host-clock conversion and host-sleep underruns"`

### Task 6: Lifecycle and GPU fault hardening: failure, watchdog, stop in flight, resize (S3, part 3; L3)

**Files:**
- Modify: `native/src/compositor/MetalProgramBuffer.mm`, `native/src/compositor/MetalProgramBufferTestAccess.h`, `native/src/compositor/MetalCompositorAdapter.mm`
- Test: `native/tests/MetalProgramBufferTest.mm`, `native/tests/MetalProgramBufferAdapterTest.mm`

**Interfaces:**
- Consumes: Tasks 2 to 4.
- Produces:
  - **Failure.** A command-buffer status other than `Completed`, or the watchdog, makes the buffer `failed`:
    - `activeFrames` 0;
    - one log line, emitted off the delivery thread: `[program-buffer-failure] stage=gpu-error|gpu-timeout|prepare generation=N slot=S`;
    - renders keep rendering into `program_` and carry a warning `program-buffer-failed` with health `degraded`;
    - `programBufferFrames()` is unchanged;
    - no automatic rebuild (D4 parity).
  - **Stop.** `stop()` stops admission, wakes and joins delivery, and waits up to 2 s for in-flight command buffers. After that it quarantines them and logs `[program-buffer] stop quarantined=K`. Completion handlers hold `shared_ptr<Shared>`, so a handler after destruction is safe.
  - **Resize (review J2).**
    - When `render()` sees a plan size that differs from `buffer->matches(...)`, it posts a preparation job to a dedicated worker thread owned by the adapter.
    - Until the job completes, each timed render goes to `program_` and calls `oldBuffer->refuseSlot(productionSlot)`. That forwards to `schedule.refuse(slot, GenerationChange)`, so those slots are counted as `GenerationChange` misses, not `NoCapacity`.
    - When the job completes, the render thread swaps pointers, calls `oldBuffer->beginStop()` (non-blocking), and posts the old buffer back to the worker. The worker calls `finishStop()` (up to 2 s for in-flight GPU work) and drops it. **The render thread never waits on the GPU or joins a thread under `coreMutex`.**
    - The new buffer's generation is the old one + 1. Old packets stay valid through `gpuOwner` (`~Shared` never joins; see Task 3).
    - The adapter keeps `retiredTotals`, the final counters of every stopped generation, and `programBufferDiagnostics()` adds them to the current buffer's counters. A resize therefore never resets `delivered`/`underruns` in the snapshot. `generation` shows the current generation.
  - Test access:
    - `static void failNextCompletion(MetalProgramBuffer&);` The handler treats the next completion as an error. This is the fault seam (spec 6.15).
    - `static uint64_t lateHandlerRuns();` A process-wide atomic counter of handlers that ran after their buffer's `stop()` returned.

- [ ] **Step 1: Write the failing tests.**

```cpp
TEST(MetalProgramBuffer, GpuErrorFailsLoudlyAndStaysDown) {
  // failNextCompletion; commit slot 0; wait 100 ms. status "failed", activeFrames 0,
  // beginFrame -> nullopt, take(f,20) false after >= 18 ms, underruns 1.
}
TEST(MetalProgramBuffer, WatchdogQuarantinesAfterTwoSeconds) {
  // holdGpu; commit slot 0; wait 2.2 s. status "failed". Release the gate; wait 50 ms; no crash;
  // slotCount() unchanged; the quarantined slot is never chosen again (beginFrame -> nullopt because failed).
}
TEST(MetalProgramBuffer, StopWithGpuWorkInFlightIsBoundedAndLateHandlerIsSafe) {
  // holdGpu; commit slots 0..2; t0; stop(); stop returns in <= 2.2 s; reset the shared_ptr (destroy the buffer);
  // release the gate; wait 100 ms; lateHandlerRuns() increased by 3; no crash (run under -fsanitize=address once, see Step 4).
}
TEST(MetalProgramBufferAdapter, GpuErrorKeepsDepthAndDegradesHealth) {
  // gate on, prepared; failNextCompletion(of(compositor)); render 1 timed frame; poll until diagnostics.status
  // == "failed" (500 ms cap: failure arrives from the completion handler, asynchronously); render 2 more timed frames;
  // programBufferFrames()==3; diagnostics.status "failed"; the last render's warnings contain "program-buffer-failed".
}
TEST(MetalProgramBufferAdapter, ResizeNeverBlocksTheRenderThreadOnTheOldBuffersGpuWork) {
  // gate on, prepared 1920x1080; holdGpu(of(compositor)) on the next commit; render 1 timed frame (held);
  // then render timed 1280x720 frames: no render() call exceeds 10 ms, even though the old buffer's finishStop
  // waits on the held command buffer; release the gate after the swap.
  // diagnostics: misses for the preparation-window slots appear as GenerationChange (Task 7 field), and
  // delivered/underruns never decrease across the swap (retiredTotals).
}
TEST(MetalProgramBufferAdapter, ResizeStartsANewGenerationPreparedOffTheRenderThread) {
  // gate on, prepared at 1920x1080 (generation 1); deliver 3; take one and keep it (old packet).
  // Render timed 1280x720 frames until a delivered frame has width 1280 (cap 2 s).
  // diagnostics.generation == 2; no render() call took > 10 ms; the kept packet's gpuOwner is still non-null
  // and old-buffer diagnostics are no longer reported.
}
```

- [ ] **Step 2: Run, verify fail.** `--gtest_filter='MetalProgramBuffer*'`. Expected: the new tests FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run, verify pass.** Also configure a second build dir with `-DCMAKE_CXX_FLAGS=-fsanitize=address -DCMAKE_OBJCXX_FLAGS=-fsanitize=address` and run `MetalProgramBuffer*` there once. Expected: PASS with no ASan report.
- [ ] **Step 5: Mutations.**
  - Capture a raw `this` in the completion handler. The ASan run of `StopWithGpuWork...` should go red.
  - Allocate the new generation inline in `render()`. The 10 ms bound in `Resize...` should go red at 4K; also run that test with a 3840x2160 plan.
  - Make `stop()` wait unbounded. `StopWithGpuWork...` should time out.
- [ ] **Step 6: Commit and open PR L3.** `git commit -m "feat(mac): Program buffer failure, watchdog, bounded stop and resize generations"`

### Task 7: Telemetry skeleton: miss reasons, policy, slot bytes, wake lateness (S8 skeleton; L4, shared code)

**Files:**
- Modify: `native/src/modules/Interfaces.h:297-310` (additive fields only)
- Modify: `native/src/core/CoreStateCapture.cpp:853-871`: add the fields to the `programBuffer` node
- Modify: `native/src/compositor/MetalProgramBuffer.mm` (fill them)
- Test: `native/tests/ProgramBufferIntegrationTest.cpp`: the existing `BufferedCompositor` fake overrides `programBufferDiagnostics()`
- Check: `contracts/control.fixtures.json:661-725` and `contracts/observation.schema.json:214`. The schema only lists the top-level `programBuffer` key as `include`, so no schema edit is expected. Confirm the fixtures do not pin an exact key set, and run their tests.

**Interfaces:**
- Consumes: Task 1 counters, Task 5 stats.
- Produces, appended to `ProgramBufferDiagnostics` with zero or empty defaults, so D3D11 is unchanged:
  - `uint64_t missNeverProduced = 0, missGpuLate = 0, missCompletionPending = 0, missPreparationLate = 0, missPublicationLate = 0, missNoCapacity = 0, missGenerationChange = 0, missHostSleep = 0, missFailed = 0;` These appear in JSON `misses` as `generationChange` and `hostSleep`. Also document `gpuNotReady`'s Metal meaning in the `ProgramBufferDiagnostics` comment (owner Q4).
  - `int64_t firstMissSlot = -1, latestMissSlot = -1; std::string firstMissReason, latestMissReason;`
  - `bool realtimePolicyApplied = false; uint64_t slotBytes = 0; double wakeLatenessP99Ms = 0, wakeLatenessMaxMs = 0;`
- JSON additions inside `programBuffer`:
  - `"misses": {neverProduced, gpuLate, completionPending, preparationLate, publicationLate, noCapacity, failed}`
  - `"firstMiss": {slot, reason}`, `"latestMiss": {slot, reason}`
  - `"realtimePolicyApplied"`, `"slotBytes"`, `"wakeLateness": {p99Ms, maxMs}`
  - Reason strings are exactly the camelCase names above.

- [ ] **Step 1: Write the failing test.** `ProgramBufferIntegration.DiagnosticsPublishMissReasonsAdditively`: the fake returns `missGpuLate = 2`, `missNeverProduced = 5`, `latestMissSlot = 41`, `latestMissReason = "gpuLate"`, `slotBytes = 8'294'400`, `status = "running"`. Assert that `MediaCore::sessionState()`'s `programBuffer` node (emitted at `CoreStateCapture.cpp:853`; confirm the accessor) has `misses.gpuLate == 2`, `misses.neverProduced == 5`, `latestMiss.slot == 41`, `latestMiss.reason == "gpuLate"`, `slotBytes == 8294400`, and every pre-existing key unchanged (`underruns`, `deadlineMisses`, `displayPresentationVerified == false`).
- [ ] **Step 2: Run, verify fail.** `--gtest_filter='ProgramBufferIntegration.*'`
- [ ] **Step 3: Implement.** Fill the fields in `MetalProgramBuffer::diagnostics()` (slotBytes = width × height × 4 × slotCount).
- [ ] **Step 4: Run, verify pass.** Run the whole native test binary, plus `node --test scripts/tests/program-buffer-smoke.test.mjs scripts/qa/runtime-snapshot-qualification.test.mjs` and the contract fixture tests. Expected: PASS. Windows CI must be green before merge.
- [ ] **Step 5: Mutation.** Emit `latestMissReason` from `firstMissReason`; the test should go red.
- [ ] **Step 6: Commit and open PR L4.** `git commit -m "feat(core): additive Program buffer miss-reason and timing telemetry"`. Request a Windows reviewer.

---

## Outline: S4 to S11 (ordered; dependencies in brackets)

1. **S0 remainder** [none; run in parallel with L1]: merge #1289; count the AVF not-ready and empty-tap skips; publish VideoToolbox `framesSkipped`; per-frame ingest age at fetch; rerun SRT/HEVC on a quiet Mac; record the #1294 GPU-wait measurement. Each fix is its own PR.
2. **S10a verifiers start** [L1]: port `COREVIDEO_QA_PROGRAM_COUNTER` into Metal's Program pass; reuse `recording-pixel-verdict.py`. These should exist before S5 so every consumer lands with pixel evidence.
3. **S4 render-thread waits and monitors** [L1, S0(c)]:
   - second command queue for Multiview, Preview and source sheet; no `waitUntilCompleted` on the render thread in buffered mode;
   - display-export thread writing the stable global shell IOSurface from delivered slots;
   - `latestDeliveredProgramFrame` tightened to "display copy complete" (E5), with `displayBusy`/`displayUnconsumed` incremented;
   - Metal handling of `multiview-pgm:buffer-cell` with a read lease;
   - `CompositorFaultInjection` in the Metal monitor passes and a shed re-measurement.
4. **S5a recording** [L1, S0 AVF counters]: add the preparation thread; a `CVPixelBufferPool` recording derivative in the slot's command buffer; counted writer loss with a bounded wait (D8).
5. **S5b streams** [L1, E1 fix, S0]:
   - an encoder lease taken at delivery, capped at 2 (E2);
   - disable the `ProgramSlotClock` correction when `programTick > 0`;
   - `gpuStreamAudioStartupSkipSamples` returns 0 for a buffered GPU tap, as an explicit input;
   - raw stream from the CPU derivative.
6. **S5c camera core feed and NDI** [L1]: camera NV12 derivative and a delivery callback with `deliveredAt`; NDI from the CPU picture with the preview fallback removed.
7. **S8 per-output ledger** [Task 7; each S5 slice adds its `outputs[]` row].
8. **S6 audio and A/V** [S5a, S5b]: AVF `submitAudioAt` and `submitRecordingAudioAt`; `RecordingStartBoundary`; alignment tests at both depths.
9. **S2b scheduling A/B** [L2]: QoS or policy for the render and audio threads, measured; `NSProcessInfo` latency-critical activity in the shell while live.
10. **S7 camera extension** [S5c; D2 accepted]: forward on arrival with the producer host time, counters, new extension version. Mind the macOS 26.3 sandbox crash loop.
11. **S10b verifiers** [S5, S7]: camera capture client, NDI receiver, A/V judges, drill gates (`mac-show-drill.py` fails when the buffer is expected and not `running`). Each receiver must first be proven lossless.
12. **S9 shell setting and control action** [S3; merge last]: optional `ShellPrefs.programBufferFrames` (2|3), restart latch, `COREVIDEO_PROGRAM_BUFFER_FRAMES` passed to every spawned core, and `settings.programBuffer.set`, unblocked only at S11.
13. **S11 enable by default** [all]: delete the gate. Run qualification at both depths over the 30-minute full workload, then one fix round.

## What reaching 1 frame would require (not in this work; owner goal "competing with hardware switchers")

These must become true, in roughly this order, before depth 1 can be offered.

1. **The owner amends the acceptance rule.** CLAUDE.md "Frame-delivery acceptance" says 2 or 3. Windows and its tests pin the same values.
2. **Shared code stops mapping 1 to something else.** Each of these is a silent failure today, not a compile error:
   - `ProgramPlayoutTimeline` turns 1 into 3 (`ProgramPlayoutTimeline.h:21`). It is also used by `MonitorCaptureCadence.h:24`, `PreparedProgramComposition.h:35` and D3D11.
   - `ProgramAudioDelay` gives **zero** delay for depth 1 (`ProgramAudioDelay.h:13`). Audio would lead video by 16.7 ms.
   - `StreamAudioAlignmentPolicy.h:18` behaves the same way.
   - `MediaCore` parses only `"2"` and treats everything else as 3 (`MediaCore.cpp:6779-6780`).
   - D3D11 clamps 1 to 3 in `configureProgramBuffer` (`D3D11CompositorAdapter.cpp:359`) and in the `D3DProgramBuffer` constructor.
   - The Windows shell, the control action and the contracts accept exactly 2 or 3.
   - This plan's `normalizeProgramBufferDepth` is the only Mac change needed. The schedule, slot capacity (depth + 5) and FIFO (depth + 2) are already formulas of depth.
3. **One period covers everything.** At depth 1 a frame has 16.67 ms from render start to delivery, covering render CPU, GPU, derivative copies and handoff. That means:
   - S4 is done: no render-thread GPU waits, and monitors isolated.
   - The S5 derivative copies (an 8 MB blit plus one copy at 1080p, four times that at 4K) fit inside that window.
   - The Task 7 GPU-slack distribution shows its worst case with margin at depth 2 over a 30-minute full workload first.
   - The render loop's 3-slot catch-up stops helping: any render overrun becomes an underrun.
4. **Delivery wake lateness** p100 stays well under one period under full load (Task 5 measurement), on the lowest supported Mac (D7).
5. **The Windows source-budget path** reserves 8.33 ms for readiness (`PreparedProgramComposition.h:36`). At depth 1 that leaves 8.33 ms for source readiness. Windows needs its own redesign and qualification.
6. **Latency budget honesty.** Zoom sources already carry the 60 ms hold (`ZoomPlayoutTiming.h`). Depth 1 saves 16.7 to 33.3 ms of Program latency, not source-to-air latency. A hardware-switcher claim needs the separate source-to-delivery measurement (spec 6.10).

## Questions only the owner can answer

**Answered by the owner, 2026-12-02** (recorded at review):
- Q1: yes. A gated adapter path counts as the first consumer.
- Q2: a blank monitor is acceptable, under the developer gate only.
- Q3: slots missed during sleep **are counted as underruns, with their own reason**. Resolved: `ProgramMissReason::HostSleep` (Task 1), counted on the same anchor with no restart (Task 5, after its Step 0 clock measurement).
- Q4: keep the name `gpuNotReady` on Metal and document how its meaning differs from Windows.

- **Q1.** L1 bundles Tasks 1 to 4 into one PR to satisfy the "foundation lands with its consumer" rule. Is a gated adapter path an acceptable "first real consumer", or do you want L1 to wait for S4 as well?
- **Q2.** Under the gate in S3, the Program monitor and PGM cell are blank, and recording and streams degrade, until S4 and S5. Is that acceptable for a developer-only gate, or must S3 keep the monitor alive with a production-time copy? That copy would be labelled as not delivered.
- **Q5 (open; only if Task 5 Step 0 finds outcome B).** If `steady_clock` stops while the Mac sleeps, slept slots are counted from the slept time (`countUnskippedHostSleep`), but recordings and streams show no timestamp gap for them. The counter and the media would then disagree. Is that acceptable, or should the anchor be re-based on wake (a design change)?
