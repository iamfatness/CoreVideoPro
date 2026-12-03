# Mac 1.0.0 Release Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Qualify, build and publish CoreVideo Pro for macOS 1.0.0 from current `main`.

**Architecture:** Remove the two things that would stop or mislabel a release build, make the unexplained
frame loss countable, fix only what the counters prove, then re-qualify on a quiet Mac and ship a
notarized `.pkg`.

**Tech Stack:** C++20 media core (`native/`, CMake + Ninja), Swift shell (`mac-shell/`, SwiftPM), Metal,
VideoToolbox, bundled LGPL ffmpeg, bash release scripts, Python/Node drills.

**Spec:** `docs/superpowers/plans/2026-12-02-mac-finish-roadmap.md` and
`docs/qa/2026-11-26-mac-1.0.0-release-qualification.md`

## Global Constraints

- Version `1.0.0`, build number `3100`. Apple Silicon only. `.pkg` only. Signed and notarized.
- No GitHub release or tag until the owner has live-tested the installed build and said to publish.
- Crash upload (#1254) is not included.
- Never lower resolution, quality, audio continuity or enabled outputs to pass a gate. Never loosen a threshold.
- `native/src` changes are shared with Windows: Windows CI must be green before merge.
- Toolchain: `DEVELOPER_DIR=/Library/Developer/CommandLineTools`,
  `SDKROOT=/Library/Developer/CommandLineTools/SDKs/MacOSX26.5.sdk`, `PATH="$HOME/Library/Python/3.9/bin:$PATH"`.
- Performance verdicts: AC power, 1-minute load below 2.45, no other build or agent running.
- Notarization needs an unlocked screen. Check "status: Accepted" and `stapler validate`; do not trust exit codes.
- One branch per task off `origin/main`, one PR each. Ask the owner before merging.

Test build used below (call it `$B`):

```bash
cmake -S native -B native/build-metal -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCOREVIDEO_STUB=OFF -DCOREVIDEO_ENABLE_DEV_ADAPTERS=ON -DCOREVIDEO_WITH_METAL=ON \
  -DCOREVIDEO_WITH_AVF_ENCODER=ON -DCOREVIDEO_WITH_AVF_MEDIA_DECODER=ON -DCOREVIDEO_WITH_COREAUDIO=ON \
  -DCOREVIDEO_WITH_AVF_CAPTURE=ON -DCOREVIDEO_WITH_SCK=ON -DCOREVIDEO_WITH_RTMP_OUTPUT=ON \
  -DCOREVIDEO_WITH_MAC_VIRTUALCAM=ON -DCOREVIDEO_WITH_NDI_OUTPUT=ON
cmake --build native/build-metal
```

The test runner is custom: use one `--gtest_filter` pattern at a time and loop in the shell to repeat.

## Review Focus

- A 60 fps source whose frames sit exactly on the 60 ms playout boundary: no frame skipped or shown twice (Task 4).
- A real render stall: stale video is still discarded, never replayed late (Task 4, existing test unchanged).
- A release run with `COREVIDEO_RELEASE_VERSION` unset or malformed: unchanged default, or refuse before the 20-minute build (Task 1).
- A golden regenerated from a broken render: a person looks at every new image before it is committed (Task 2).
- Quitting while recording and streaming on the installed build: files play, the guest account leaves the meeting (Task 8 checklist).

---

### Task 1: Release version override

**Files:**
- Modify: `scripts/release-macos.sh` (the `VERSION=` line, about 146), `scripts/make-macos-shell-bundle.sh` (about 87), `scripts/make-macos-engine-bundle.sh` (line 57)
- Create: `scripts/macos-version.sh`, `scripts/test-macos-version.sh`

**Interfaces:**
- Produces: `scripts/macos-version.sh` prints one line: `$COREVIDEO_RELEASE_VERSION` if set, else `package.json`'s `version`. Exit 2 with `error: COREVIDEO_RELEASE_VERSION must be X.Y.Z` when set and not three dot-separated integers. All three scripts get `VERSION` from it.

- [ ] **Step 1: Write the failing test** (`scripts/test-macos-version.sh`)

```bash
#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
pkg="$(node -p "require('./package.json').version")"
[ "$(env -u COREVIDEO_RELEASE_VERSION scripts/macos-version.sh)" = "$pkg" ]
[ "$(COREVIDEO_RELEASE_VERSION=1.0.0 scripts/macos-version.sh)" = "1.0.0" ]
for bad in v1.0.0 1.0 "1.0.0 beta"; do
  rc=0; COREVIDEO_RELEASE_VERSION="$bad" scripts/macos-version.sh >/dev/null 2>&1 || rc=$?
  [ "$rc" = 2 ]
done
echo PASS
```

- [ ] **Step 2:** `bash scripts/test-macos-version.sh` fails: `scripts/macos-version.sh: No such file`.
- [ ] **Step 3:** Write `scripts/macos-version.sh`; replace the three `VERSION=` derivations with it; add the variable to the header comment of `release-macos.sh`.
- [ ] **Step 4:** `bash scripts/test-macos-version.sh` prints `PASS`. `grep -n "package.json').version" scripts/*macos*` shows only `macos-version.sh`.
- [ ] **Step 5:** Commit `fix(mac): let a Mac release set its own version`.

### Task 2: Mac graphics goldens (54 missing)

**Files:**
- Modify: `native/tests/golden/metal-graphics/` (PNGs and `manifest.json`)

**Interfaces:**
- Consumes: `GraphicsRasterGolden.MacMatchesMacGoldens` in `native/tests/MetalGraphicsParityTest.mm`.

Do this on the owner's Mac. If #1285 has merged first, there are 91 fixtures, not 77.

- [ ] **Step 1:** Build `$B`, then `native/build-metal/corevideo-native-tests --gtest_filter='GraphicsRasterGolden.*'`. Expected: FAIL with `no golden (regenerate)` lines. Save the list. Any failure on one of the 23 existing goldens is a rendering change: stop and explain it before overwriting.
- [ ] **Step 2:** `COREVIDEO_WRITE_MAC_GOLDENS=1 COREVIDEO_GOLDEN_COMMIT=$(git rev-parse --short HEAD) native/build-metal/corevideo-native-tests --gtest_filter='GraphicsRasterGolden.MacMatchesMacGoldens'`. Expected: exactly one failure, `goldens written ... review the diff`. Any `state` other than `ready` is a bug to fix first.
- [ ] **Step 3:** Review every new or changed PNG beside its `native/tests/golden/windows-graphics/` twin. Publish the side-by-side sheet for the owner to approve.
- [ ] **Step 4:** Re-run Step 1. Expected: PASS. Run `--gtest_filter='GraphicsRasterParity.*'` and record the verdict.
- [ ] **Step 5:** Commit `test(mac): Mac goldens for the 1.2 graphics fixtures`.

### Task 3: Count the two uncounted stream stages

**Files:**
- Modify: `native/src/core/MediaCore.cpp` (`renderVideoOutputTick`, about 7798), `native/src/core/MediaCore.h`, `native/src/core/CoreStateCapture.cpp` (about 1092, `videoOutput` object), `native/src/modules/Interfaces.h` (beside `framesSent`, about 1023), `native/src/modules/RtmpOutputSenderAdapter.cpp` (about 975), `scripts/validate-gpu-encode.mjs`
- Create: `native/src/core/ProgramPublishCoalescing.h`
- Test: `native/tests/ProgramPublishCoalescingTest.cpp` (add to `corevideo-native-tests`)

**Interfaces:**
- Produces: `uint64_t corevideo::core::coalescedProgramFrames(uint64_t lastSeenSeq, uint64_t currentSeq)`; snapshot `realtimeEvidence.videoOutput.coalescedFrames`; sender field `int64_t framesPacerRejected`, serialized wherever `framesSent` is.
- Contract: counted only while a video output is wanted; `framesPacerRejected` resets with `framesSent`. No behaviour change.

- [ ] **Step 1: Failing tests**

```cpp
TEST(ProgramPublishCoalescing, CountsOnlyFramesReplacedBeforeTheyWereTaken) {
  using corevideo::core::coalescedProgramFrames;
  EXPECT_EQ(coalescedProgramFrames(0, 5), 0u);   // first observation
  EXPECT_EQ(coalescedProgramFrames(5, 5), 0u);   // idle wake
  EXPECT_EQ(coalescedProgramFrames(5, 6), 0u);   // one new frame
  EXPECT_EQ(coalescedProgramFrames(5, 8), 2u);
  EXPECT_EQ(coalescedProgramFrames(8, 3), 0u);   // sequence restarted
}
```

- [ ] **Step 2:** Build; expected: compile error, header missing.
- [ ] **Step 3:** Implement the helper, the two counters and their serialization; make `validate-gpu-encode.mjs` print both beside `framesSent` and received count, without gating on them.
- [ ] **Step 4:** `--gtest_filter='ProgramPublishCoalescing.*'` and `--gtest_filter='RtmpVideoFramePacer.*'` pass; contract tests (`npm test`) pass.
- [ ] **Step 5:** Commit `feat(core): count program frames lost before the stream sender`.
- [ ] **Step 6 (quiet Mac):** `COREVIDEO_FAKE_ENGINE_FPS=60 node scripts/validate-gpu-encode.mjs --build-dir native/build-metal --codec h264 --sink-protocol srt --fps 60`, then `--codec hevc --sink-protocol rtmp`, three runs each. Record missing frames against the two counters in `docs/qa/2026-12-mac-1.0.0-stream-attribution.md`. If the counters explain the loss, open one fix PR for the guilty stage with a failing test first. If they do not, record that and take it to Task 6's decision. Do not guess a fix.

### Task 4: Ingest picker holds a frame on the playout boundary

**Files:**
- Modify: `native/src/modules/ZoomPlayoutTiming.h`
- Test: `native/tests/ZoomEngineRuntimeTest.cpp` (beside the `ZoomFramePlayout` tests, about 2320)

**Interfaces:**
- `takeDueZoomVideo(std::deque<Frame>&, TimePoint, Frame&)` keeps its signature.
- Produces: `inline constexpr auto kZoomPlayoutPhaseSlack = std::chrono::milliseconds(4);`

This tests a hypothesis from the qualification report (drill delivery 65-91%, with `overwritten` and
`starved` rising together). The test shows the mechanism exists; Step 6 shows whether it was the cause.

Checked on 2026-12-02 with a standalone simulation of the picker (not the repo's test binary): current code
skips 298 frames on this test's timing, the Step 3 rule skips 0 with a 77 ms maximum age, and the timing of
all four existing tests still passes.

- [ ] **Step 1: Failing test**

```cpp
TEST(ZoomFramePlayout, TickJitterOnTheReserveBoundaryLosesNoFrames) {
  using std::chrono::microseconds;
  const auto at = [](long long us) { return std::chrono::steady_clock::time_point{} + microseconds(us); };
  std::deque<PlayoutTestFrame> queue;
  PlayoutTestFrame current;
  std::size_t skipped = 0;
  int next = 0;
  int shown = -1;
  int fresh = 0;
  for (int n = 0; n < 600; ++n) {
    // 60 Hz renderer, 60 Hz source, content age straddling 60 ms by +/-0.6 ms.
    const long long now = n * 16667LL + 9999 + (n % 2 ? 600 : -600);
    while (next * 16667LL <= now) { queue.push_back({next, at(next * 16667LL)}); ++next; }
    skipped += corevideo::modules::takeDueZoomVideo(queue, at(now), current);
    if (current.frameId < 0) continue;
    EXPECT_LE(std::chrono::duration_cast<std::chrono::milliseconds>(at(now) - current.observedAt).count(), 93);
    if (current.frameId != shown) { ++fresh; shown = current.frameId; }
  }
  EXPECT_EQ(skipped, 0u);
  EXPECT_GE(fresh, 594);
}
```

- [ ] **Step 2:** `--gtest_filter='ZoomFramePlayout.*'`. Expected: the new test FAILS with `skipped` in the hundreds; the other four pass.
- [ ] **Step 3: Implement.** The one exception to "skip to the newest due frame": when exactly two frames are due on entry and the newer became due less than the slack ago, keep it for the next tick.

```cpp
const auto cutoff = now - kZoomVideoReserve;
const bool twoDue = queued.size() > 1 && queued[1].observedAt <= cutoff &&
                    !(queued.size() > 2 && queued[2].observedAt <= cutoff);
const bool phaseJitter = twoDue && queued[1].observedAt > cutoff - kZoomPlayoutPhaseSlack;
while (!phaseJitter && queued.size() > 1 && queued[1].observedAt <= cutoff) { /* existing body */ }
```

- [ ] **Step 4:** All `ZoomFramePlayout.*` pass with the existing four unchanged, then the full suite. If one cannot pass unchanged, stop and report.
- [ ] **Step 5:** Commit `fix(ingest): do not drop a frame when tick jitter straddles the playout reserve`.
- [ ] **Step 6 (quiet Mac):** five alternating runs each of main and this branch: `python3 scripts/mac-show-drill.py --core <build>/corevideo-native --load 8 --seconds 40`. Record delivery, `[zoom-slot]` overwritten %, and p50/p99. The drill's p50 limit must still pass. Merge only if Windows CI is green; state in the PR that Windows playout shares this code.

### Task 5: Quit leaves the meeting

**Files:**
- Modify: `native/zoom-engine/engine/main-macos.mm` (quit path, about 2530); reference `native/zoom-engine/engine/main.cpp` about 1670
- Test: `scripts/macos-engine-live-test.py` (extend) and the live check in Task 8

**Interfaces:**
- Contract: on `quit` or stdin EOF, in order: stop raw media, leave the meeting, wait for the SDK's ended state for at most 3 s, `unInitSDK`, exit. With no meeting joined, exit as today.

- [ ] **Step 1:** Read the Mac shell and core quit paths and write down whether any already sends a leave first. If every path does, close this task with that evidence and no code change.
- [ ] **Step 2:** Add a smoke case: start the engine, send `quit` without joining, assert exit within 5 s with code 0. Run it; it should pass before and after.
- [ ] **Step 3:** Implement the ordering in the contract.
- [ ] **Step 4:** Build `corevideo-zoom-engine`; run the smoke case.
- [ ] **Step 5:** Commit `fix(mac): leave the meeting before the Zoom engine exits`.

### Task 6: Re-qualification

**Files:**
- Create: `docs/qa/2026-12-mac-1.0.0-release-qualification.md`

**Interfaces:**
- Consumes: Tasks 2-5 merged.

- [ ] **Step 1: Owner rules on pass/fail before any run** (roadmap D1). Recommended: all 60 fps and 30 fps gates in the 2026-11-26 report, unchanged thresholds, each run three times with all three passing; the release notes state that the Mac has no Program buffer and that per-frame presentation is unverified. Any gate the owner chooses to ship despite is named in the notes as a known limitation. This departs from `CLAUDE.md`'s standard, so only the owner can make it.
- [ ] **Step 2:** Clean build from `origin/main`; full `ctest -j 6` including `realtime` and `golden`. Expected: 100% passed.
- [ ] **Step 3:** `cd mac-shell && swift build -c release`, then `COREVIDEO_SHELL_TESTS=1` and `COREVIDEO_SHELL_SELFCHECK=1` on `.build/release/CoreVideoProShell`, and `bash scripts/lint-mac-design.sh`. The two `.m4a` failures at `ShellTestsMedia.swift` (duration probe on macOS 27) must be root-caused here: fix, or file an issue with the cause. "Known" is not a cause.
- [ ] **Step 4:** Drills, three runs each: baseline, `--graphics-cue`, `--lower-third`, `--tiles`, `--media`, `--stream-srt 9710`.
- [ ] **Step 5:** `validate-gpu-encode.mjs` without `--fps` (runs 30 and 60) for h264 RTMP, h264 SRT, HEVC RTMP; plus `--slow-sink`.
- [ ] **Step 6:** One stream and one recording with audible test audio: check level, dropouts and the A/V clap gate (the last report only had silence).
- [ ] **Step 7:** Write the report with a QUALIFIED or NOT QUALIFIED verdict; commit. NOT QUALIFIED ends the plan here and goes to the owner.

### Task 7: Release notes and licences

**Files:**
- Modify: `CHANGELOG.md` (`[macOS 1.0.0]` section)

- [ ] **Step 1:** Rewrite from what is on `main`. "Not yet on the Mac" must list: Graphics Builder and Designer, the 1.2/1.3 graphics operator controls, Program buffer, 10 source slots, Comms (hidden), browser sources, SRT/RTMP ingest, system audio, crash upload. Remove claims that Tiles, virtual camera, SRT output are absent and that FFmpeg is not bundled.
- [ ] **Step 2:** Verify each line against the shell (open the screen or name the file). Record the verdicts in the PR body.
- [ ] **Step 3:** Owner reads the NDI licence and either approves the attribution text or turns `-DCOREVIDEO_WITH_NDI_OUTPUT=ON` off in `release-macos.sh` (roadmap D6).
- [ ] **Step 4:** Commit `docs: Mac 1.0.0 release notes`.

### Task 8: Build, accept, publish

**Interfaces:**
- Consumes: a QUALIFIED report from Task 6, Task 1's variable.

- [ ] **Step 1:** Screen unlocked. `COREVIDEO_RELEASE_VERSION=1.0.0 COREVIDEO_BUILD_NUMBER=3100 scripts/release-macos.sh`. Expected: `dist/macos/1.0.0/CoreVideoPro-1.0.0-arm64.pkg`.
- [ ] **Step 2:** `xcrun stapler validate <pkg>` and `spctl -a -vv -t install <pkg>` both accept. `manifest.json` shows the intended commit, not dirty.
- [ ] **Step 3:** Owner installs. Run `scripts/qa/verify-installed-12.sh` after fixing its split on the space in `CoreVideo Pro.app` (the script is uncommitted in worktree `mac-integration-12`; commit it with the fix).
- [ ] **Step 4: Owner live meeting**, `docs/qa/macos-1.0-owner-acceptance.md` plus: guests above 640x360 (`scripts/qa/check-zoom-receive-resolution.sh`); virtual camera in another app; webcam multiview tile; record and stream together, quit mid-show, files play and the account has left the meeting.
- [ ] **Step 5:** Only on the owner's explicit OK: tag `mac-v1.0.0` (check no workflow triggers on it), create the GitHub release, upload the `.pkg`, its `.sha256`, and the three LGPL source tarballs plus build script that `release-macos.sh` stages (about lines 359-462). Verify the notice's URL resolves to them.
- [ ] **Step 6:** Close #1214-#1219 with the evidence from this run; record what stays open.
