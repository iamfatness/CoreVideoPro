# Audio return phase 2 (the Zoom feed) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A second CVP Zoom engine (the feed) joins meeting B as a guest, sends Program video (1080p30, or what Zoom suggests) and a Program-minus return (48 kHz stereo) as its camera and mic, and brings B's sound back as a "Zoom feed" Show Input with its own A1 strip that the feeding return excludes automatically.

**Architecture:** `MediaCore` owns a `ZoomFeedController` beside the main `ZoomEngineRuntime`. The controller owns a second `ZoomEngineRuntime` built with role `feed`, which spawns its own `corevideo-zoom-engine --feed` process with its own `--ipc-token` (so its own pipes and SHM names). The core writes the feed's outbound media into two core-created SHM regions (a Program I420 slot and a 20 ms stereo PCM ring), both stamped with the Program tick clock; the engine's `feed/` module reads them, paces the mic on a 20 ms absolute grid and releases each video frame with the audio block that carries the same timestamp. B's mixed audio returns over the existing audio ring path as mixer source `zoom-feed`.

**Tech Stack:** C++20 core (`native/`), gtest (`corevideo-native-tests`), Zoom Meeting SDK 7.1.5 (Windows engine only), the fake engine (`corevideo-zoom-engine-fake`); .NET 9 WinUI shell, xUnit (`CoreVideoPro.WinUI.Tests`, `CoreVideoPro.Control.Tests`).

**Spec:** `docs/superpowers/specs/2026-12-23-audio-return-zoom-feed-design.md` §6.3, §7 phase 2, §8 (issue #1538). Phase 1: `docs/superpowers/plans/2026-12-23-audio-return-phase1.md`, `docs/reference/audio-returns.md`.

## Recon (origin/main `cb8a92f68`)

- **One engine slot today.** `MediaCore::zoomEngineRuntime_` (`MediaCore.h:1477`, built in the constructor at `MediaCore.cpp:438`, "created once, never reset"). The runtime reads its config from the environment (`ZoomEngineRuntime::loadConfig`, `COREVIDEO_ZOOM_ENGINE_PATH`, embedded public app key) and the join payload (`sdkJwt`, `userZak`). `ZoomEngineProcessClient` already launches each engine with a unique `--ipc-token` (`makeZoomEngineInstanceToken`) inside a kill-on-close job; pipe and SHM names derive from it (`ipc_shm_prefix`).
- **Join is a guest join already.** `main.cpp:1596-1610` joins with `SDK_UT_WITHOUT_LOGIN` and `JoinParam4WithoutLogin` (`userName`, `psw`, optional `userZAK`). SDK auth (`SDKAuth`, JWT or public app key) authorises the app, not a user, so a guest join with a display name needs no Zoom account. A ZAK makes the join a signed-in user: that is option (b), and it must never be the operator's ZAK (`account-busy-elsewhere`, `EngineConfigurationEvent::onEndOtherMeetingToJoinMeetingNotification`).
- **Own voice.** `JoinParam4WithoutLogin::isMyVoiceInMix` is `true` today. The feed joins with `false`, so B's mixed audio never carries our own send.
- **Mixed audio needs raw-recording rights in B.** The engine's `start_raw_media` (`main.cpp:963-1016`) calls `StartRawRecording` when `CanStartRawRecording` succeeds, else `RequestLocalRecordingPrivilege` (B's host sees a request). Sending (virtual mic, external video source) needs no such right. The feed shows `audioBack: waiting` until the raw-media status is active.
- **Send APIs** (`h/rawdata/`): `IZoomSDKAudioRawDataHelper::setExternalAudioSource(IZoomSDKVirtualAudioMicEvent*)`; `onMicInitialize(IZoomSDKAudioRawDataSender*)`, `onMicStartSend`/`onMicStopSend`; `send(char*, len, 48000, ZoomSDKAudioChannel_Stereo)` (16-bit; 48 kHz stereo is a supported pair). `IZoomSDKVideoSourceHelper::setExternalVideoSource(IZoomSDKVideoSource*)`; `onInitialize(sender, support_cap_list, suggest_cap)`, `onPropertyChange`, `onStartSend`/`onStopSend`; `sendVideoFrame(buf, w, h, len, rotation, FrameDataFormat_I420_LIMITED)` (the Program tap is BT.709 limited, `docs/reference/output-colour.md`).
- **Original sound and stereo** (`setting_service_interface.h`, `IAudioSettingContext`): `EnableMicOriginalInput(true)` first; `EnableStereoAudio(true)` and `EnableHighFidelityMusicMode(true)` are "valid only if mic original input is enabled" (Windows only, `#if defined(WIN32)`); `DisableEchoCancellation(true)` also needs original input. `EnableAutoAdjustMic(false)` and `SetSuppressBackgroundNoiseLevel` are separate. Whether these settings act on a virtual mic is not documented: each call's code is logged and the live check confirms.
- **Virtual-mic pattern** to copy (not edit): `engine-comms.cpp:61-79` (`SilentMic`) and `comms/tx_pacer.{h,cpp}` (absolute 20 ms grid, silence on underrun, send gated on the start/stop window, 1.5 ms spin). The comms files stay byte-identical with CoreVideo Edge; the feed gets its own `engine/feed/`.
- **Program video.** The 60 Hz video tick (`MediaCore::renderVideoOutputTick`, `MediaCore.cpp:~9110`) takes the compositor's 1080p BT.709-limited NV12 tap (`latestProgramNv12_`, read back on the tap thread, never on the render thread or under `coreMutex`) and stamps `frame.timelineTimestamp100ns`. It returns early unless an output is wanted (`:9131`). The recorder pairs that with audio stamped `work.outputTimestamp100ns` and delayed by `programOutputAudioDelay_` (the Program buffer's 2 or 3 frames): the feed copies that pairing.
- **Audio in.** `ZoomEngineRuntime::ingestAudioEventLocked` maps a `meeting-audio-*` stream to mixer source `zoom-mix`; `pollCompositorAudioFrames` returns it plus metadata placeholders for the roster. The feed runtime's `zoom-mix` frame is renamed `zoom-feed`; its placeholders are dropped.
- **Returns.** `work.returns` is copied in `gatherAudioOutputWork` (`:7796`); Program-minus mirroring and the exclude list run in `runAudioOutputWork` (`:8219-8240`), the aux rule uses the same exclude list.
- **Show Input with its own strip:** #1460 (`ShowInputKind.ZoomScreenShare`, fixed strip `zoom-share-audio`, `docs/reference/source-bus.md` "Zoom screen share"). The fader law drops a source with no strip and no sends, so the `zoom-feed` strip is always present, like `zoom-share-audio`.
- **Lock-free commands.** `JsonRpcServer` answers `comms-*` without `coreMutex` (`handleCommsWithoutCore`); the feed commands follow it. The main join has its own lifecycle worker; the feed join runs on the controller's own worker so the two never queue behind each other.

## Global Constraints

- The feed engine is a separate `corevideo-zoom-engine` process with its own `--ipc-token`, pipes and SHM names. A feed engine crash, hang or exit never changes the main runtime, its process, its state or Program.
- Identity: guest join with a display name by default; a second Zoom account (its own ZAK) is the option for meetings that require sign-in. Never the operator's ZAK.
- Video: 1080p30 target, I420 BT.709 limited (`FrameDataFormat_I420_LIMITED`); when Zoom's `suggest_cap` is smaller, send that size (aspect kept) and rate; the sent size is in state.
- Audio: a return bus (default `ret-1`, Program-minus), 48 kHz, stereo, 16-bit, 960 frames per 20 ms send, paced by an absolute 20 ms grid in `engine/feed/`; an underrun sends silence and is counted; sends only inside `onMicStartSend`..`onMicStopSend`.
- Original sound: `EnableMicOriginalInput(true)`, then `EnableStereoAudio(true)`, `EnableHighFidelityMusicMode(true)`, `DisableEchoCancellation(true)`, `EnableAutoAdjustMic(false)`; every return code logged as a `feed_audio_setting` debug line.
- Audio back: B's mixed audio (own voice not in mix: `isMyVoiceInMix=false`), mixer source and strip id `zoom-feed`, Show Input kind "Zoom feed"; the return the feed sends is forced to exclude `zoom-feed` in both modes.
- Lip-sync: the feed's audio is the return delayed by the Program buffer exactly like Program recording audio, stamped `outputTimestamp100ns`; video carries `timelineTimestamp100ns`; the engine sends a video frame with the audio block whose time span holds its timestamp.
- No readback on the render thread or under `coreMutex`; NV12 to I420 runs on the feed's own writer thread; the audio worker only does a wait-free SHM ring write.
- Join/Leave are local only (no remote control action) in phase 2; `state.zoomFeed` is read-only.
- Tests: fake engine and fake process clients only; no real meeting, no SDK keys, no C# MediaCore/EngineHost tests, no outputs drill, no NVENC.
- UI: labels, values, actions and status only (CLAUDE.md UI rules). Mac out of scope (follow-up in `docs/mac-parity-plan.md`). Comms/talkback files untouched.
- Each lane is one PR merged to main before the next starts.

## Wire (decided here, used by several lanes)

- **Commands (shell -> core, lock-free):** `zoom-feed-join {meetingUrl | meetingNumber, passcode?, displayName, returnBusId: "ret-1".."ret-4", sdkJwt?, userZak?}` and `zoom-feed-leave {}`. Both answer at once with `{ok, zoomFeed}`; the join runs on the controller's worker.
- **Core state:** session snapshot top-level `zoomFeed = {status: "off"|"joining"|"waiting_room"|"live"|"leaving"|"error", error, meetingId, displayName, returnBusId, account: "guest"|"signed-in", engineRunning, mic: "off"|"ready"|"sending", video: "off"|"ready"|"sending", sendWidth, sendHeight, sendFps, suggestWidth, suggestHeight, suggestFps, audioBack: "off"|"waiting"|"receiving", audio: {ticks, sends, underruns, gatedTicks, dropped, maxLateMs}, videoFrames: {written, sent, dropped}}`.
- **Engine -> core:** `{"cmd":"feed_state", ...}` once a second and on change, snake_case of the fields above that the engine owns.
- **Engine argv:** `--feed` (with the existing `--ipc-token <t>`).
- **SHM (core creates and writes, engine opens read-only)** in `native/zoom-engine/shared/feed-ipc.h`: names `ipc_shm_prefix(token) + "feed_out_video"` and `+ "feed_out_audio"`.
  - Audio ring: `FeedAudioRingHeader {uint32 magic='FDA1', slot_count=64, frames_per_slot=960, channels=2, sample_rate=48000; volatile uint32 write_counter}` then 64 x `FeedAudioSlot {volatile uint32 seq; uint32 frames; int64 pts100ns; int16 pcm[960*2]}` (per-slot seqlock: odd while writing).
  - Video slot: `FeedVideoHeader {uint32 magic='FDV1'; volatile uint32 seq; uint32 width, height; int64 pts100ns; uint64 frame_counter}` then I420 planes for up to 1920x1080 (single-slot seqlock, same protocol as `ShmFrameHeader`).

---

## Lane L1: the feed slot and process isolation (PR 1, carries this plan)

### Task 1: Feed role in the runtime and the process client

**Files:**
- Modify: `native/src/modules/ZoomEngineProcess.h/.cpp` (`ZoomEngineProcessOptions::extraArguments`, appended to the command line after `--ipc-token`)
- Modify: `native/src/modules/ZoomEngineRuntime.h/.cpp` (`enum class ZoomEngineRole { Main, Feed }`; constructor `ZoomEngineRuntime(std::shared_ptr<CpuSourcePreparation> = {}, ZoomEngineRole = ZoomEngineRole::Main)`; feed role passes `--feed`, ignores `COREVIDEO_ZOOM_USER_ZAK`/`ON_BEHALF`/`APP_PRIVILEGE` env, never sends `end_other_meeting`, takes `userZak` only from the payload, and its join line carries `"feed":true`; `[[nodiscard]] ZoomEngineRole role() const`)
- Modify: `native/src/modules/ZoomEngineClient.h/.cpp` (`ZoomEngineJoinCommand::feed`; `buildZoomEngineJoinCommand` writes `"feed":true` when set)
- Test: `native/tests/ZoomFeedRuntimeTest.cpp` (new, in `corevideo-native-tests`)

- [ ] Step 1: tests `FeedJoinLineCarriesFeedAndNoTakeover` (payload with `endOtherMeeting:true`: line has `"feed":true`, no `end_other_meeting`), `FeedIgnoresOperatorZakFromEnvironment` (env `COREVIDEO_ZOOM_USER_ZAK=operator`, payload without `userZak`: no `user_zak` in the line), `FeedUsesSecondAccountZakFromPayload`, `MainJoinLineUnchanged` (no `feed` key), `FeedProcessArgumentsIncludeFeedFlag` (`zoomEngineCommandLineForTest(options)` contains `--ipc-token <t> --feed`).
- [ ] Step 2: build `corevideo-native-tests`, run `--gtest_filter=ZoomFeedRuntime*`; expect compile failure.
- [ ] Step 3: implement.
- [ ] Step 4: run, expect PASS; run `ZoomEngineRuntime*` too (no regressions).
- [ ] Step 5: commit.

### Task 2: `ZoomFeedController`, MediaCore slot, commands and state

**Files:**
- Create: `native/src/modules/ZoomFeedController.h/.cpp`
- Modify: `native/src/core/MediaCore.h/.cpp` (`std::unique_ptr<modules::ZoomFeedController> zoomFeed_` built in the constructor; `rpc::Json zoomFeedCommand(const std::string& type, const rpc::Json& payload)`; `rpc::Json zoomFeedState() const`; `zoomFeedForTest()`)
- Modify: `native/src/rpc/JsonRpcServer.cpp` (`zoom-feed-join` / `zoom-feed-leave` answered lock-free, beside `comms-*`)
- Modify: `native/src/core/CoreStateCapture.cpp` (top-level `zoomFeed` in both session builders), `contracts/observation.schema.json` (`zoomFeed`: typed/qualification/control include)
- Test: `native/tests/ZoomFeedRuntimeTest.cpp`

**Interfaces:**
- Produces:
  - `class ZoomFeedController { explicit ZoomFeedController(std::function<std::unique_ptr<ZoomEngineRuntime>()> makeRuntime); rpc::Json join(const rpc::Json& payload); rpc::Json leave(); rpc::Json state() const; std::string returnBusId() const; bool live() const; ZoomEngineRuntime* runtimeForTest(); }` (`join` validates synchronously: meeting id via `meetingIdFromJoinInput`, `returnBusId` via `isAudioReturnBusId`, display name non-empty after trim, max 64 chars; then queues to its own worker and returns `state()`).
  - Published state under the controller's own `std::mutex` (never `EngineMutex`), refreshed by the worker and by `state()` reading the runtime snapshot outside any core lock; `live()` and `returnBusId()` are atomics/copies safe under `coreMutex`.
  - Status mapping from the runtime snapshot `meetingState`: `in-meeting` -> `live`, `waiting_room` -> `waiting_room`, `error` -> `error` (with the runtime's warning as `error`), engine process gone -> `error` "Feed engine stopped".

- [ ] Step 1: tests:
  - `FeedEngineCrashLeavesMainRuntimeUntouched`: main runtime with `FakeZoomEngineProcessClient` joined (`in-meeting`, 3 participants); feed controller's runtime with its own fake client joined; the feed fake reports `running()==false` and the reader applies the loss; assert the feed state is `error`, the main runtime snapshot (`meetingState`, participants, process generation, pending sends) is unchanged and the main fake client was never stopped or written to.
  - `FeedAndMainUseDifferentInstanceTokens` (real `ZoomEngineProcessOptions` built by both runtimes: tokens differ, so pipe names and `ipc_shm_prefix` differ).
  - `FeedJoinValidatesBeforeQueuing` (bad meeting id, `ret-9`, empty name -> `ok:false`, status stays `off`, nothing sent).
  - `FeedLeaveIsIdempotentAndResetsToOff`.
  - `SessionStateCarriesZoomFeed` (MediaCore snapshot has `zoomFeed.status == "off"`, `returnBusId == "ret-1"`).
  - `ZoomFeedCommandsAreAnsweredWithoutCoreLock` (JsonRpcServer test: `zoom-feed-join` returns while a test holds `coreMutex`).
- [ ] Step 2: run, expect FAIL.
- [ ] Step 3: implement.
- [ ] Step 4: run `ZoomFeed*:ZoomEngineRuntime*:JsonRpcServer*`; expect PASS.
- [ ] Step 5: fake engine `--feed` (`fake-engine.cpp`): with `--feed` it sends no roster, no video and no participant audio; `join` answers `joined`; `subscribe_audio` of a `meeting-audio-*` uuid writes a 550 Hz stereo tone (the main fake's mix is 330 Hz). Process test `FakeFeedEngineKilledMidShowLeavesMainEngine` (spawns two real fake-engine processes when `corevideo-zoom-engine-fake` sits next to the test binary, else `GTEST_SKIP`; `TerminateProcess` the feed; the main still answers a ping and its SHM still advances).
- [ ] Step 6: docs: new `docs/reference/zoom-feed.md` (slot, isolation, commands, state), CLAUDE.md row, `native/zoom-engine/README.md` (`--feed`), `docs/mac-parity-plan.md` follow-up; commit, PR, merge.

## Lane L2: the engine side (PR 2)

### Task 3: Feed SHM layout, pacer and A/V aligner (SDK-free)

**Files:**
- Create: `native/zoom-engine/shared/feed-ipc.h` (layout above; `feed_audio_ring_region_size()`, `feed_video_region_size()`, `feed_audio_region_name(token)`, `feed_video_region_name(token)`; reader helpers `feed_read_audio_slot(...)`, `feed_read_video(...)` returning copies, seqlock retry)
- Create: `native/zoom-engine/engine/feed/feed_pacer.h/.cpp` (`class FeedPacer`; sink interface `FeedAudioSink { virtual bool CanSend()=0; virtual bool Send(const int16_t* stereo, int frames)=0; }`; source interface `FeedAudioSource { virtual bool Pop(FeedAudioBlock&)=0; virtual size_t Backlog() const=0; }`; `FeedAudioBlock {int64_t pts100ns; int16_t pcm[960*2];}`; observer `std::function<void(int64_t ptsSent100ns, bool silence)>`; `RunTicksForTest(int n, ManualClock&)`; stats `{ticks, sends, underruns, gated_ticks, dropped, send_errors, max_late_ms}`; backlog above 6 blocks (120 ms) drops the oldest down to 2 and counts `dropped`)
- Create: `native/zoom-engine/engine/feed/feed_av_aligner.h` (`class FeedAvAligner { void pushVideo(FeedVideoFrame); std::vector<FeedVideoFrame> releaseForAudio(int64_t blockPts100ns); std::vector<FeedVideoFrame> releaseByWallClock(int64_t now100ns); }`; a frame releases when `pts < blockPts + 20 ms`; queue capped at 8 (oldest dropped, counted); with no audio block for 200 ms, frames release `now >= arrival + 60 ms`)
- Create: `native/zoom-engine/engine/feed/feed_scale.h` (`FeedSendSize chooseFeedSendSize(suggestW, suggestH, suggestFps)` -> 1920x1080@30 capped by the suggestion, even dims, 16:9 kept; `void scaleI420Box(...)`)
- Modify: `native/CMakeLists.txt` (`corevideo_feed_core` static lib from `feed/*.cpp`, linked by the real engine, the fake and the tests)
- Test: `native/tests/ZoomFeedPacerTest.cpp`, `native/tests/ZoomFeedAvAlignTest.cpp`

- [ ] Step 1: tests:
  - `PacerSendsEvery20msOnAbsoluteGrid` (manual clock; one tick runs late by 15 ms; tick N+1 is still due at start + (N+1)*20 ms; 50 ticks = 50 sends of 960 frames, stereo, 48000).
  - `UnderrunSendsSilenceAndCounts` (source empty for 5 ticks: 5 sends of all-zero PCM, `underruns==5`, never a skipped send).
  - `GatedTicksAreCountedNotSent`, `BacklogAbove120msDropsOldest`, `SendErrorIsCountedAndPacingContinues`.
  - `FeedAudioRingRoundTrip`, `TornSlotIsRetriedNotRead`.
  - `VideoReleasesWithMatchingAudioBlock` (frames at pts 0, 33.3, 66.7 ms; audio blocks at 0, 20, 40, 60, 80 ms: frame 0 with block 0, 33.3 with block 20, 66.7 with block 60; every release |videoPts - blockPts| < 20 ms).
  - `VideoFallsBackToWallClockWithoutAudio`, `VideoQueueCapDropsOldest`.
  - `SendSizeFollowsSuggestion` (suggest 1280x720@30 -> 1280x720@30; 1920x1080@60 -> 1920x1080@30; 0x0 -> 1920x1080@30; 640x480 -> 640x360).
- [ ] Step 2-4: fail, implement, pass (`--gtest_filter=ZoomFeed*`).
- [ ] Step 5: commit.

### Task 4: Engine feed mode (SDK)

**Files:**
- Create: `native/zoom-engine/engine/engine-feed.h/.cpp` (`class EngineFeed`: `FeedMic : IZoomSDKVirtualAudioMicEvent`, `FeedVideoSource : IZoomSDKVideoSource`; `install()` before Join: `setExternalAudioSource`, `setExternalVideoSource`, the original-sound settings; a reader thread opens the two regions by token, feeds the pacer and the aligner; `sendVideoFrame(..., 0, FrameDataFormat_I420_LIMITED)`; `feed_state` line every second and on change; `shutdown()` before `CleanUPSDK`)
- Modify: `native/zoom-engine/engine/main.cpp` (`--feed`: no `EngineComms` start or line routing; `install()` before Join; join with `isMyVoiceInMix=false`; after `joined`, `start_raw_media("feed_joined")`; teardown order)
- Modify: `native/zoom-engine/fake/fake-engine.cpp` (`--feed`: the same `feed/` pacer and aligner over a fake sink; emits `feed_state` with send counters and a scripted suggestion `COREVIDEO_FAKE_FEED_SUGGEST=1280x720x30`)
- Modify: `native/src/modules/ZoomEngineClient.h/.cpp` (`ZoomEngineEventKind::FeedState`, parsed into `std::shared_ptr<const rpc::Json> feedState`), `ZoomEngineRuntime` (keeps the last `feed_state`, `feedState()` accessor)
- Test: `native/tests/ZoomFeedRuntimeTest.cpp` (`FeedStateEventIsParsedAndHeld`)

- [ ] Steps: parser test first; implement; build `corevideo-zoom-engine` (real) and the fake; PR; merge. The real engine's behaviour is the owner's live check.

## Lane L3: core wiring (PR 3)

### Task 5: Outbound media writer

**Files:**
- Create: `native/src/modules/ZoomFeedOutbound.h/.cpp` (`class ZoomFeedOutbound`: `open(token)` creates both regions; `pushAudio(const float* stereo, size_t frames, int64_t pts100ns)` wait-free, converts to int16 with clamp, 960-frame slots; `offerVideo(std::shared_ptr<const std::vector<uint8_t>> nv12, int w, int h, int64_t pts100ns)` latest-wins hand-off to its own writer thread, which decimates to 30 fps by pts (keep a frame when `pts >= lastKept + 33.333 ms - 2 ms`), converts NV12 to I420 and writes the slot; counters `written`, `skipped`)
- Test: `native/tests/ZoomFeedOutboundTest.cpp`

- [ ] Tests: `AudioRingCarriesTickPtsAndStereoPcm`, `PartialTickIsCarriedToNextSlot`, `Nv12ToI420MatchesReference` (4x2 and 1920x1080 planes), `VideoDecimates60To30ByPts`, `OfferVideoNeverBlocksWhileWriterIsBusy` (writer stalled 200 ms; 20 offers each < 1 ms).

### Task 6: MediaCore wiring, audio back and auto-exclude

**Files:**
- Modify: `MediaCore.cpp`: `renderVideoOutputTick` counts the feed as a wanted output and calls `zoomFeed_->offerVideo(...)` with the tap and `frame.timelineTimestamp100ns` after `videoOutputMutex_` work, never under `coreMutex`; `gatherAudioOutputWork` copies `feedReturnBusId` and the outbound pointer when the feed is live and appends `zoom-feed` to that return's `excludeStripIds`; `runAudioOutputWork` erases crosspoints whose strip is `zoom-feed` into the feed's return (manual mode), then pushes that return through `feedReturnAudioDelay_` (`ProgramAudioDelay`, `work.programBufferFrames`) with `work.outputTimestamp100ns`; `pollZoomAudioUnlocked` appends the feed's `zoom-mix` frame renamed `zoom-feed` (placeholders dropped).
- Modify: `ZoomFeedController` (opens the outbound regions with the runtime's instance token before `join`; after `joined`, `start_media` and `subscribe_audio` uuid `meeting-audio-feed`; `audioBack` from the raw-media status and PCM arrival; counters merged into `state()`).
- Modify: `JsonRpcServer.cpp` (`zoom-mix`/`zoom-share-audio` synthetic-id list gains `zoom-feed`).
- Test: `native/tests/ZoomFeedToneTest.cpp`

- [ ] Tests (phase 1 `AudioReturnToneTest` harness):
  - `ToneProof_FeedReturnExcludesZoomFeedStrip`: strip A 1 kHz to master; `zoom-feed` 440 Hz to master (its default sends); feed live on `ret-1` with an empty operator exclude list; Goertzel over the last 0.5 s: `ret-1` 1 kHz within 0.1 dB of master's, 440 Hz at or below -90 dBFS; master has both at -20 ± 0.5 dBFS.
  - `ManualFeedReturnDropsZoomFeedCrosspoint`; `OtherReturnsStillCarryZoomFeed` (`ret-2` has 440 Hz); `AuxCarryingZoomFeedIsNotMirroredIntoFeedReturn`.
  - `FeedAudioIsTheReturnStampedWithTheTick` (the feed ring carries the feed's return as 960-frame blocks stamped with the tick clock, monotonic, no loss; the delay itself is the same `ProgramAudioDelay` Program recording uses, so a stub compositor without a Program buffer cannot measure it).
  - `FeedMixAudioArrivesAsZoomFeedSource` (feed runtime fed a `meeting-audio-feed` audio event: the worker's frames contain `zoom-feed`, no feed roster placeholders).
  - `FeedOffNoOutboundWork` (no feed: no regions, video tick unchanged).

## Lane L4: shell (PR 4)

### Task 7: Zoom feed row, credentials and `state.zoomFeed`

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/ViewModels/ZoomFeedViewModel.cs` (`MeetingLink`, `DisplayName` (default "CoreVideo Pro"), `ReturnBusId` (`ret-1` default), `UseFeedAccount`, `FeedAccountSignedIn`, `Status` text from `zoomFeed.status` (`Off`, `Joining`, `Waiting room`, `Live`, `Error · <reason>`), `SendingResolution` ("1920×1080 · 30"), `AudioBack` (`Waiting for recording permission`, `Receiving`), `CanJoin`, `CanLeave`, `JoinCommand`, `LeaveCommand`)
- Create: `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.ZoomFeed.cs` (builds the payload: `sdkJwt` from the operator's `ZoomOAuthService` credentials, never their `UserZak`; with `UseFeedAccount`, `sdkJwt` + `userZak` from a second `ZoomOAuthService` over its own token file `zoom-feed-account`; parses `zoomFeed` from the core snapshot)
- Modify: `MediaCoreSupervisor.cs` / `MediaCoreBridgeService.cs` (`ZoomFeedJoinAsync`, `ZoomFeedLeaveAsync`; `zoom-feed-join`/`zoom-feed-leave`), `CoreProtocolModels.cs` (`MediaCoreZoomFeedState`)
- Modify: `Views/ProductionSettingsWindow.xaml(.cs)` Output panel: "Zoom feed" section (meeting link, display name, return picker RET 1..4, Guest / Feed account toggle with Sign in, Join / Leave, status (red on error), sending resolution, audio back)
- Modify: `ProductionOutputPreferencesStore.cs` (additive `ZoomFeed {DisplayName, ReturnBusId, UseFeedAccount}`; the link is not stored)
- Modify: `native-shell/CoreVideoPro.Control/ControlState.cs` (`ControlZoomFeedState(Status, Error, ReturnBusId, SendWidth, SendHeight, SendFps, AudioBack, AudioUnderruns, VideoSent)` as `ZoomFeed`), WinUI control adapter
- Test: `native-shell/CoreVideoPro.WinUI.Tests/ZoomFeedViewModelTests.cs`, Control state test

- [ ] Tests: `JoinPayloadNeverCarriesOperatorZak`, `FeedAccountPayloadCarriesItsOwnZak`, `StatusTextFromCoreState` (each status, error reason), `SendingResolutionText`, `JoinDisabledWithoutLinkOrName`, `PreferencesRoundTripWithoutLink`, `ControlStateCarriesZoomFeed`.

### Task 8: "Zoom feed" Show Input and A1 strip

**Files:**
- Modify: `Models/ShowInputModels.cs` (`ShowInputKind.ZoomFeed` appended last; audio only, no picture), `Services/ShowInputRosterService.cs` (source id `zoom-feed`, one per show, never a layer source), `ShowInputSlotViewModel.cs`, `MixerChannelSetPolicy.cs` (`ZoomFeedSourceId = "zoom-feed"`, not a participant channel), `StudioViewModel.cs` (`AlwaysPresentAudioSourceIds` adds `zoom-feed`, fixed matrix row "Zoom feed", default Program sends master, pgm-l, pgm-r, stream, mon, the same operator-owns-routing rule as `zoom-share-audio`), `GuestAvSyncController.cs` (refuses `zoom-feed`), the A1 return card shows the forced exclusion (`Exclude (n)` counts it, its check is on and disabled while the feed is live on that return)
- Test: `ShowInputRosterTests`, `StudioViewModelAudioStatusTests` (`ZoomFeedStripAlwaysPresentWithProgramSends`), `AudioReturnsViewModelTests` (`FeedReturnShowsZoomFeedExcludedAndLocked`)

- [ ] Steps: fail, implement, pass (`dotnet test native-shell\CoreVideoPro.WinUI.Tests -c Release -p:Platform=x64`, `dotnet test native-shell\CoreVideoPro.Control.Tests -c Release`); docs (`zoom-feed.md` shell section, `docs/reference/remote-protocol.md` `state.zoomFeed`, `source-bus.md` "Zoom feed" kind); commit, PR, merge.

## Review Focus

- The feed engine dies while the operator is mid-Take: the main runtime, Program and the audio worker never wait on it (`FeedEngineCrashLeavesMainRuntimeUntouched`, `FakeFeedEngineKilledMidShowLeavesMainEngine`, `OfferVideoNeverBlocksWhileWriterIsBusy`).
- The operator excludes nothing on `ret-1` and routes the Zoom feed strip by hand into it (manual mode): B must still not hear itself (`ManualFeedReturnDropsZoomFeedCrosspoint`).
- B's host never grants recording: the feed still sends picture and sound and says it is waiting (`audioBack: waiting`; `FeedStateEventIsParsedAndHeld`, the status text test).
- Audio arrives in bursts (a 100 ms worker stall): the pacer never sends faster than real time and never sends stale audio for long (`BacklogAbove120msDropsOldest`).
- Zoom suggests 640x480 or 0x0: the send stays 16:9 and never upscales (`SendSizeFollowsSuggestion`).

## Owed live checks (owner, spec §7 phase 2)

- The feed in meeting B (guest; and a second account for a sign-in meeting): a guest in B sees and hears Program.
- Mix-minus: a guest in B is heard on the Zoom feed strip and in Program; B's recording has no delayed copy of that guest.
- Lip-sync: a flash-beep clip on Program measures -60..+40 ms in B's recording (EBU R37).
- Soak: 60 minutes, no audio send gaps (pacer counters), no change to the main meeting's wall; main-engine CPU with and without the feed.
- Main-meeting outputs drill: zero lost frames while the feed runs.
- Isolation: kill the feed engine mid-show; the main meeting and Program keep running; the feed row goes red.
- SDK behaviour no test can show: whether original sound, stereo and high fidelity act on a virtual mic; the sent resolution Zoom accepts; the raw-recording request in B.
