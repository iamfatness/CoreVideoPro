# Lossless Cold Cut Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A Take to a media clip that was not cued in Preview keeps the previous shot on Program until the clip's first picture AND first audio are ready, then cuts with the clip starting at its first frame and first sample, for every Take mode and every kind of media.

**Architecture:** The core already has this hold for picture only (#449: `TakeTransitionState::waitingForColdMedia`, armed in `MediaCore::loadSceneGraph`, released in the render tick, 750 ms cap; the incoming clip opens Cued and Resumes at the release). This plan adds an audio-readiness signal from the decoders through `MediaTransports`, makes the release wait for it, extends the hold to fades/dips/wipes, cold loops/backgrounds and audio beds, and moves the consumers that flip at the button press to the real cut.

**Tech Stack:** C++20 media core (`native/`), vendored gtest (`ASSERT_*` does not abort; no `GTEST_SKIP`), WinUI 3 / .NET 9 shell (`native-shell/`), xUnit.

**Spec:** the owner ruling below (2026-12-11 22:45, verbatim) plus the measurements in `docs/reference/persistent-media-source.md` ("What a cold cut still loses").

> Hold the previous shot until the clip is ready. The Take lands about 30–50 ms late for typical clips, up to about 280 ms for 4K ProRes, and the clip's sound always starts at its beginning.

Context the ruling was made on: cold cuts measured on the owner's clips (Media Foundation, Windows): first audio 30-50 ms after the cut (110 ms on a file's first open), first picture 35-60 ms (small H.264), 178 ms (1080p H.264 High), 223-277 ms (4K ProRes HQ), 173-498 ms (1080p AV1).

## Global Constraints

- Branch `feat/lossless-cold-cut` from `main` 6b75b535; worktree `C:\Users\walla\cvp-cold-cut`.
- Build the native tests with `cmake --build native\build-dev --config Release --target corevideo-native-tests` (never without `--config Release`; see CLAUDE.md). On this box the verified build tree is `C:\Users\walla\cvp-oh2-pack` detached at the branch head.
- The hold cap stays `kMaxColdMediaHoldNs = 750'000'000` (covers the measured 498 ms worst case). At the cap the cut happens with whatever is ready, as today, plus one `nativeLogf` line naming the source and which half (picture/audio) was not ready.
- A clip already cued in Preview must still cut on the next render tick: no added delay.
- A decoder that cannot report audio readiness is treated as audio-ready (picture-only rule, as today). The Mac `AVFoundationMediaDecoderAdapter` stays on that default in this plan; file a follow-up issue in Task 7.
- "Audio ready" = at least one 20 ms window (960 frames at 48 kHz) buffered from the clip's start, OR the decoder knows the clip has no audio track, OR its audio open failed (#1407), OR its audio already ended. A file whose audio cannot open never waits for audio.
- No new timeouts or waits beyond the existing 750 ms cap (owner, 2026-12-11: no timing workarounds).
- Every behaviour change updates `docs/reference/persistent-media-source.md` in the same task (CLAUDE.md: docs in the same change). That file's lines 256-260 ("#449 hold still not done") and 295-296 / 317-327 (cold cut opens at go-live) are stale and are rewritten in Task 3.

## Review Focus

1. **A clip with no audio, or audio that cannot open (#1407 fpcm), cut cold.** Expect the cut as soon as the picture is ready, never the 750 ms cap. Pinned in Task 1 (decoder) and Task 3 (`AColdClipWithoutAudioCutsOnItsFirstPicture`).
2. **A second Take pressed while the first is still holding.** Expect today's behaviour (`SecondTakeDuringWarmupStartsFromTheSceneStillOnAir`) with the audio condition included. Task 3 adds the audio-gated variant.
3. **A clip cued in Preview, then Taken.** Expect the cut on the next tick, exactly as today. Task 3 asserts the release tick in `ACuedClipTakenToProgramNeverShowsThePlaceholder`'s new sibling.
4. **Graphics riders and Fade To Black pressed with a cold Take.** Expect riders and FTB to appear at the real cut, not over the held old shot. Task 6.
5. **A looping background shared by both scenes.** Expect no restart and no flicker (`ASharedBackgroundDoesNotFlickerAcrossATake` keeps passing). Task 4.

---

### Task 1: Decoders report audio readiness

**Files:**
- Modify: `native/src/modules/MediaVideoPresentation.h` (`IMediaVideoPrefetch`)
- Modify: `native/src/modules/MediaClipDecoder.h`, `native/src/modules/MediaClipDecoder.cpp`
- Modify: `native/src/modules/MediaFoundationMediaFrameSourceAdapter.cpp`
- Test: `native/tests/MediaClipDecoderTest.cpp`, `native/tests/MediaFrameSourceCompatibilityTest.cpp`

**Interfaces:**
- Produces: `virtual bool IMediaVideoPrefetch::mediaAudioReady() const { return true; }` — true when the decoder's first audio window is buffered from the clip start, or it knows there is no audio track, or the audio open failed, or audio ended. Default true (cannot say).

- [ ] **Step 1: Write the failing tests** in `MediaClipDecoderTest.cpp`, using the existing fixture readers (a gated/pending audio reader as in `MediaPlaybackTimelineTest.cpp`'s `PendableAudioReaders`, an audio-absent reader, an audio-open-failure reader):
  - `MediaClipDecoder.AudioIsNotReadyWhileItsReaderIsPending`: cued request, `primeMediaAudio` called with the reader Pending → `EXPECT_FALSE(decoder.mediaAudioReady())`.
  - `MediaClipDecoder.AudioIsReadyOnceItsFirstWindowIsPrimed`: release the gate, prime again → `EXPECT_TRUE(decoder.mediaAudioReady())`.
  - `MediaClipDecoder.AClipWithoutAudioIsAudioReady`: audio-absent reader, after one prime → `EXPECT_TRUE`.
  - `MediaClipDecoder.AClipWhoseAudioCannotOpenIsAudioReady`: open-failure reader, after one prime → `EXPECT_TRUE`.
- [ ] **Step 2: Run** `corevideo-native-tests.exe --gtest_filter=MediaClipDecoder.*Audio*Ready*` — expect compile failure (`mediaAudioReady` not a member).
- [ ] **Step 3: Implement** `mediaAudioReady()` in `MediaClipDecoder` from its existing state (`audioAbsent`, `audioOpenFailed`, `audioEnded`, `audioWindows.bufferedThrough() >= 960` frames at the clip start). Implement it in the MF adapter from `state.audioPrimed` and `state.audioWindows.bufferedThrough()`, plus its open-failure/no-track state. Note: the MF prime returns early for `kind != "media-video"` (line ~648); a background (`kind` "background") must report ready only once primed — extend the prime to backgrounds there (Task 4 depends on it).
- [ ] **Step 4: Extend** `MediaFrameSourceCompatibility.MediaFoundationPrimedWhileCuedIsHeardFromItsFirstSample`: assert `mediaAudioReady()` is false before the first `primeMediaAudio` and true within its existing 400 ms prime loop.
- [ ] **Step 5: Run** `--gtest_filter=MediaClipDecoder.*:MediaFrameSourceCompatibility.*` — all pass.
- [ ] **Step 6: Commit** `media: decoders report when a cued clip's first audio is ready`.

### Task 2: MediaTransports exposes per-source readiness

**Files:**
- Modify: `native/src/core/MediaTransports.h`
- Test: `native/tests/MediaPlaybackTimelineTest.cpp`

**Interfaces:**
- Consumes: `IMediaVideoPrefetch::mediaAudioReady()` (Task 1).
- Produces: `bool MediaTransports::firstAudioReady(const std::string& sourceId) const` — true when the entry exists and its worker has seen `mediaAudioReady()` true; true for an unknown id (nothing to wait for). `Entry::audioReady` (bool, under `Entry::mutex`), set by the worker after each `primeMediaAudio` call and kept true once set; reset on `restartRequested`.

- [ ] **Step 1: Write the failing test** `MediaTransports.ACuedClipReportsItsFirstAudioReadyOnlyAfterItsReaderDelivers`: `LockstepTransport` with `PendableAudioReaders`, open cued, `gate->pending = true`, step 50 → `EXPECT_FALSE(rig.t.firstAudioReady("media:test"))`; `gate->pending = false`, step until ready (bounded 200 steps) → `EXPECT_TRUE`.
- [ ] **Step 2: Run** it — fails to compile.
- [ ] **Step 3: Implement** the field, the worker update right after the existing `primeMediaAudio` call (`if (prefetchDecoder && !playing && !playedOnce)`), and the accessor (takes `mutex_` then the entry mutex, like `snapshot()`).
- [ ] **Step 4: Run** `--gtest_filter=MediaTransports.*` — all pass.
- [ ] **Step 5: Commit** `media: transports report each source's first-audio readiness`.

### Task 3: The cold-cut hold waits for audio too (cuts, beds, guarded layouts)

**Files:**
- Modify: `native/src/core/MediaCore.cpp` (hold arming in `loadSceneGraph` ~2437-2459; release in the render tick ~5872-5890)
- Modify: `native/src/core/GuardedLayoutTake.cpp` (~152-159)
- Modify: `docs/reference/persistent-media-source.md`
- Test: `native/tests/ProgramPixelContinuityTest.cpp`, `native/tests/MediaCoreCommandTest.cpp`, `native/tests/AudioBedDrawsNothingTest.cpp`

**Interfaces:**
- Consumes: `MediaTransports::firstAudioReady(sourceId)` (Task 2).
- Produces: `TakeTransitionState::coldAudioOnlySourceIds` (`std::vector<std::string>`): cold audio beds, which wait for audio only. Helper `bool MediaCore::coldMediaReady(const std::vector<modules::VideoFrame>& frames) const`, used by the render-tick release and (via the same predicate on `take.coldSources`) by `observeGuardedLayoutWarmup`.

- [ ] **Step 1: Write the failing tests** (in `ProgramPixelContinuityTest.cpp` unless noted), each with a cold clip whose audio reader is gated Pending while its picture decodes:
  - `NeverCuedClipHoldsOutgoingProgramUntilItsFirstAudioIsReady`: picture ready, audio pending → Program pixels are still the outgoing scene after 10 ticks; release the audio → the next tick shows the clip.
  - `ANeverCuedClipIsHeardFromItsFirstSampleAtTheCut` (in `MediaCoreCommandTest.cpp`, timecoded fixture audio as in `MediaPlaybackTimelineTest`): the first non-silent Program media window after the cut carries media ms 0.
  - `AColdClipWithoutAudioCutsOnItsFirstPicture`: audio-absent fixture → cut on the tick its picture arrives (well under 750 ms).
  - `FailedColdClipCannotHoldOutgoingProgramForever` (existing): still cuts at 750 ms with audio pending forever; add an assertion that one `[take-cold-hold] cap` log line names the source and `audio`.
  - `SecondTakeDuringWarmupStartsFromTheSceneStillOnAir` (existing): add an audio-pending variant `SecondTakeDuringAnAudioWarmupStartsFromTheSceneStillOnAir`.
  - `ACuedClipTakenToProgramCutsOnTheNextTick`: a clip cued in Preview (primed) → the cut renders on the first tick after the Take.
  - `AudioBedDrawsNothingTest.cpp`: `ABedCutCold...IsHeardFromItsFirstSample` — an audio-only clip cut cold holds the outgoing scene until its audio is ready and is heard from media ms 0.
  - `MediaCoreCommandTest.cpp`: `GuardedShotLayoutWaitsForTheColdClipsFirstAudio` — receipt stays `warming` while audio is pending, `ready` after.
- [ ] **Step 2: Run** them — the new ones fail (cut happens on picture; bed cuts immediately).
- [ ] **Step 3: Implement:** arm audio-only routes into `coldAudioOnlySourceIds` (no picture requirement); release when every cold id has a content frame AND `firstAudioReady`, and every audio-only id is `firstAudioReady`, or at the cap with the log line; use the same predicate in `GuardedLayoutTake.cpp`.
- [ ] **Step 4: Run** `--gtest_filter=ProgramPixelContinuity.*:MediaCoreCommand.*:AudioBedDrawsNothing.*:MediaTransports.*` — all pass, including every test named in the plan's Review Focus.
- [ ] **Step 5: Update** `persistent-media-source.md`: replace the stale #449 "not done" lines and the cold-cut-at-go-live lines with the hold rule (picture + audio, beds audio only, 750 ms cap and its log line).
- [ ] **Step 6: Commit** `media: a cold cut holds the old shot until the clip's first picture and sound are ready`.

### Task 4: Cold loops and backgrounds wait and start from their beginning

**Files:**
- Modify: `native/src/core/MediaTransportPolicy.h` (`MediaTransportDesired`, `decideMediaTransport`)
- Modify: `native/src/core/MediaCore.cpp` (`syncMediaTransportsDesired` ~2508-2575)
- Test: `native/tests/MediaTransportPolicyTest.cpp`, `native/tests/ProgramPixelContinuityTest.cpp`

**Interfaces:**
- Produces: `bool MediaTransportDesired::holdCued = false;` — a loop/background that is only on the incoming scene of a held Take opens Cued (not Live) and Resumes at the release. Policy: `wantsLive = onProgram || (loop && !holdCued)`.

- [ ] **Step 1: Write the failing tests:**
  - `MediaTransportPolicy.AHeldIncomingLoopOpensCuedAndResumesAtTheCut`: absent + `{loop, holdCued}` → `OpenCued`; then `{loop, onProgram}` → `Resume`.
  - `ProgramPixelContinuity.AColdLoopingBackgroundIsSilentDuringTheHoldAndStartsFromItsBeginningAtTheCut`: a cold Take to a scene whose background loops with timecoded audio → no window from that background is popped during the hold; the first one after the cut carries media ms 0.
  - Existing `ASharedBackgroundDoesNotFlickerAcrossATake` and `MediaCoreCommand.ALoopBackgroundIgnoresPauseAndSurvivesATake` stay green (a loop already live on the outgoing scene or on Preview is never `holdCued`).
- [ ] **Step 2: Run** — the new tests fail (loop opens Live and is heard).
- [ ] **Step 3: Implement:** in the waiting branch of `syncMediaTransportsDesired`, add the outgoing and Preview rows first, then the incoming rows; an incoming row gets `holdCued = true` only when its id was not already added by the outgoing or Preview sets. Arm cold loops/backgrounds into the hold (they need Task 1's background prime).
- [ ] **Step 4: Run** `--gtest_filter=MediaTransportPolicy.*:ProgramPixelContinuity.*:MediaCoreCommand.*` — all pass.
- [ ] **Step 5: Commit** `media: a cold looping clip or background starts from its beginning at the cut`.

### Task 5: Fades, dips and wipes hold too

**Files:**
- Modify: `native/src/core/MediaCore.cpp` (`beginTakeTransition` ~1631-1670, arming condition ~2441, `advanceTakeTransition` ~4723, `applyTakeTransition` ~4602-4720)
- Test: `native/tests/MediaCoreCommandTest.cpp`

**Interfaces:**
- Consumes: Task 3's release predicate.
- Produces: the hold arms for every `takeTransition_.mode`, not only `"cut"`; `advanceTakeTransition` does not add `elapsedMs` while `waitingForColdMedia`; the transition starts at the release tick.

- [ ] **Step 1: Write the failing tests:**
  - `MediaCoreCommand.AFadeToANeverCuedClipStartsAfterItsFirstPictureAndAudio`: fade 500 ms to a cold clip with audio pending → Program is the outgoing plan and `elapsedMs == 0` while holding; after the release, the fade progresses from 0 and the clip's audio starts at media ms 0.
  - `MediaCoreCommand.AWipeToANeverCuedClipNeverShowsTheWarmingSlate`: no rendered frame during the wipe contains `kWarmingSlateRgba`.
  - Existing `TakeTransitionTracksOneEdgeTriggeredOperationToCompletion` stays green.
- [ ] **Step 2: Run** — new tests fail.
- [ ] **Step 3: Implement** the three changes listed under Produces.
- [ ] **Step 4: Run** `--gtest_filter=MediaCoreCommand.*:ProgramPixelContinuity.*` — all pass.
- [ ] **Step 5: Commit** `media: transitions to a cold clip start when it is ready`.

### Task 6: Everything that reports Program follows the real cut

**Files:**
- Modify: `native/src/core/MediaCore.cpp` (multiview tally `programKeys` ~4282-4287; speaker floor `captureLinked(sceneRoutes_)` ~5970; graphics rider promotion in `beginTakeTransition` ~1670 and the global-scope pass ~4594)
- Modify: `native/src/core/CoreStateCapture.cpp` (~787 `sceneId`, ~1338 `mediaSources[]`)
- Modify: `native/src/core/MediaCore.h` (`onAirRoutes()` helper)
- Test: `native/tests/MediaCoreCommandTest.cpp`, `native/tests/GraphicsSceneTiesTest.cpp`

**Interfaces:**
- Produces: `const std::vector<SceneRouteState>& MediaCore::onAirRoutes() const` (outgoing routes while `waitingForColdMedia`, else `sceneRoutes_`) and `const std::string& onAirSceneId() const`. Snapshot gains `onAirSceneId` (string); `sceneId` keeps its meaning (the loaded scene) because the shell's sync and `NativeControlEvidence` compare it to what they sent.

- [ ] **Step 1: Write the failing tests** (cold Take held by a pending audio reader):
  - `MediaCoreCommand.ColdTakeKeepsTheMultiviewTallyOnTheSceneStillOnAir`: `programKeys` lists the outgoing scene's sources until the release.
  - `MediaCoreCommand.ColdTakeReportsOnAirSceneIdAtTheRealCut`: snapshot `onAirSceneId` is the outgoing id while holding, the new id after; `sceneId` is the new id throughout.
  - `MediaCoreCommand.ColdTakeKeepsTheIncomingClipOffProgramInMediaSourcesUntilTheCut`: `mediaSources[]` entry `onProgram` false while holding, true after.
  - `MediaCoreCommand.ACuedGraphicsRiderAppearsAtTheRealCutNotOverTheHeldShot`: a rider cued with the Take is not in the held frames' graphics pass and is in the first released frame.
  - `MediaCoreCommand.ColdTakeKeepsTheSpeakerFloorOnTheSceneStillOnAir`.
- [ ] **Step 2: Run** — they fail.
- [ ] **Step 3: Implement** with `onAirRoutes()`/`onAirSceneId()` at each listed site; defer rider promotion to the release (call it from the release block in the render tick when a hold was active, else from `beginTakeTransition` as today). Fade To Black is not a rider; check it already composites over the on-air plan and add an assertion to the rider test that FTB pressed during the hold covers the held frames.
- [ ] **Step 4: Run** the full native suite — all pass (the known on-box GPU timing flake `D3DProgramBuffer.MultiviewProgramPixelsAdvanceAtFixedConsumerPhases` excepted, which must pass on rerun).
- [ ] **Step 5: Add** `onAirSceneId` to the control contract fixtures (`npm run test:control-contract` must pass) and to `docs/reference/take-tracing.md`.
- [ ] **Step 6: Commit** `core: tally, snapshot, speaker floor and riders follow the real cut`.

### Task 7: The shell shows a Take that is waiting

**Files:**
- Modify: `native-shell/CoreVideoPro.MediaCore/` snapshot model (add `OnAirSceneId`, `TakeTransitionStatus` if not already parsed)
- Modify: `native-shell/CoreVideoPro.WinUI/ViewModels/Transport/TransportCoordinator.cs` and the Take button binding in the Studio footer
- Test: `native-shell/CoreVideoPro.WinUI.Tests/` (new `ColdTakeIndicatorTests.cs`), `native-shell/CoreVideoPro.MediaCore.Tests/`

**Interfaces:**
- Consumes: snapshot `onAirSceneId`, `takeTransition.status == "warming"` (exists, `CoreStateCapture.cpp:872-874`).
- Produces: `StudioViewModel.IsTakeWarming` (bool). While true the Take button reads "Taking…" and `CommandStatus` reads "Waiting for <clip name> to be ready". Program scene tally colours in the scene rail follow `OnAirSceneId` when present.

- [ ] **Step 1: Write the failing tests:** snapshot parse of `onAirSceneId`; `IsTakeWarming` true for a warming snapshot and false after; the status text names the clip; the rail's Program tally follows `OnAirSceneId`.
- [ ] **Step 2: Run** `dotnet test native-shell/CoreVideoPro.WinUI.Tests ... --filter ColdTakeIndicator` — fail.
- [ ] **Step 3: Implement.** Read `docs/reference/winui-crash-class-0xc000027b.md` first (bound UI state from snapshot callbacks).
- [ ] **Step 4: Run** the full MediaCore and WinUI test projects — all pass.
- [ ] **Step 5: File** a GitHub issue (label `backlog`) "Mac: AVFoundation decoder reports first-audio readiness for the lossless cold cut" and add its row to `docs/BACKLOG.md`.
- [ ] **Step 6: Commit** `shell: show a Take that is waiting for its clip`.

### Task 8: Real-clip verification through the app's cut path

**Files:**
- Modify: `native/tests/MediaFrameSourceCompatibilityTest.cpp` (`MeasureColdCutOpenTimesOfRealClips`)
- Modify: `docs/reference/persistent-media-source.md`

- [ ] **Step 1: Extend** the opt-in measurement with a second mode (`COREVIDEO_MEASURE_CLIP_MODE=hold`) that drives the hold path: open the clip Cued (as the hold does), wait until a content frame and `firstAudioReady`, record that time as `take_lands_ms`, then go Live and record the media ms of the first audible window (`first_heard_media_ms`).
- [ ] **Step 2: Run** it on the six owner clips listed in the doc (5 runs each). Expected: `first_heard_media_ms` 0 for every clip with readable audio; `take_lands_ms` within the 750 ms cap; the #1407 file lands on its picture.
- [ ] **Step 3: Record** the table in `persistent-media-source.md`.
- [ ] **Step 4: Commit** `docs: measured Take delay and first-heard sample for cold cuts`.

### Task 9: Installed-app check (owner-visible)

- [ ] **Step 1:** Build the app from the branch (`npm run build:native-dev`, then `npm run app -- -StubOnly`), with the owner's permission to close and relaunch CoreVideo.
- [ ] **Step 2:** Through the control API (`127.0.0.1:8011`), with Program recording on: cold-cut to `flash-beep.mp4`, to `OH2_EarthBG_03-HQ.mov` with a fade, and to a scene with a cold looping background. Stop recording.
- [ ] **Step 3:** In the Program recording, confirm with `ffmpeg` (`silencedetect` / first non-silent sample after the cut frame) that each clip's sound starts at its first sample and its first frame is the clip's frame 0, and that no warming slate frame appears.
- [ ] **Step 4:** Report results with the recording path; anything unchecked is reported as unverified.
