# Aux Buses, Webcam Feed and Talent View Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Two aux buses (Aux 1, Aux 2) and a routable webcam out. Each selects a core-produced feed (Program, Program clean, Preview, Source *N*, Tiles wall, Multiviewer, Talent view) and sends it to NDI and/or fullscreen on a chosen display. Program output stays byte-identical while nothing selects a feed.

**Architecture:** A pure core **feed registry** refcounts consumers (Aux 1, Aux 2, Webcam) per feed. Plan flags then ask the compositor to produce only the selected feeds. **Gated feeds** (Program clean, Tiles wall, Source) are drawn on the render thread from the same resolved layers as Program. A `D3DFeedTap` reads them back on its own device and thread into frame-number-tagged `FeedFrameRing`s, the `GraphicsKeyRing` model, so aux NDI selects the frame rendered with the delayed Program frame. The Program feed reuses `ProgramFrame::programNv12Shared`. **Monitor-grade feeds** (Preview, Multiviewer, Talent view) are produced on the isolated monitor worker. They may shed and say so. Aux NDI uses two new `NdiSenderRole`s, each under its own supervisor. Fullscreen is a core-owned borderless window driven by `corevideo-monitor-presenter`. The webcam keeps its Program tap, which also feeds recording, stream and NDI. A non-Program webcam feed is published from the feed tap's latest-frame sink instead.

**Tech Stack:** C++20 media core (`native/`), D3D11 and Metal compositors, vendored gtest (`corevideo-native-tests`), libNDI (runtime-loaded), `corevideo-monitor-presenter` (DXGI flip-model presenter), WinUI 3 / .NET 9 shell, xUnit, SwiftUI Mac shell, Node contract generator, Python QA judges.

**Spec:** `docs/superpowers/specs/2026-12-14-aux-buses-webcam-feed-design.md`. §8 and §8.1 override §6.1 and §7.1.

## Global Constraints

- **Feed wire names:** `program`, `program-clean`, `preview`, `source:<sourceId>`, `wall`, `wall-graphics`, `multiview` and `talent`. The webcam default is `program`, which keeps today's behaviour. Aux records default to off.
- **Gated feeds** (§8, zero tolerance, never shed): `program`, `program-clean`, `wall`, `wall-graphics` and `source:*`. Every Program frame must be delivered exactly once, frame-tagged to the buffered Program frame.
- **Monitor-grade feeds** (UX tolerance: no hold > 100 ms, omission < 1 %, no torn or reordered pictures; may shed, loudly): `preview`, `multiview` and `talent`. Fullscreen is always monitor-grade, whatever its feed (§6.3).
- **Clean** = every graphic removed: show-wide graphics, Tile names, scene-tied graphics, captions, legacy lower thirds, and graphics mixing through a transition. Clean still follows Fade to black. Clean is a second filtered composite of the **same resolved layers** that Program drew (§8), never a copy taken before graphics.
- **Preview is clean-only in v1.** Its switch is disabled with the copy "Preview has no graphics on aux yet". Multiviewer and Talent view have no switch. Source is always without graphics.
- **Aux NDI:** destinations `ndi-aux1` and `ndi-aux2`, sender ids `ndi:aux1` and `ndi:aux2`, 1920×1080 at the stream output profile fps (the Program NDI resolution policy, §8.1.1). Names default to `<program name> Aux 1` / `<program name> Aux 2`. Names must be unique across every CoreVideo NDI source and at most 64 characters (`NdiSourceName.h`). Audio is `program` (default), `none`, or `source` (allowed only when the feed is `source:*`).
- **Webcam out:** non-Program feeds are not delayed with Program. The UI says exactly "not delayed with Program". OH Framer stays a separate toggle applied after the feed, on the publisher worker. Switching feeds never stops the camera device.
- **Talent view:** 1920×1080. Program with graphics. Waveform and vectorscope of the delivered Program (256×144 analysis at 10 Hz). Mic meter for the person on Program on a dBFS scale with −18 and −6 marks and a peak hold. A small Program mix meter (LUFS-S + true peak). Text and meters update at ≤ 30 Hz. The copy: "No one on Program", "No mic for <source>".
- **Fullscreen:** Esc and Alt+F4 do nothing. It closes only from settings or the control API. A lost display reads `display-missing` and resumes when the display returns. The display the Studio window is on is listed as "<name> (Studio window)" and is not selectable by default.
- **Off means off:** with no aux and the webcam on `program`, every plan flag reads false, no feed target, tap, thread, window or sender exists, and existing tests are unchanged.
- **Render thread:** no readback and no exporter creation on it. New exporters use `D3DDecoupledExport` with `Creation::Deferred` (`docs/reference/shared-texture-export-cost.md`). Readbacks run on their own device and thread. Add no `coreMutex` hold.
- **Control API:** `vcam.feed.set`, `aux.feed.set`, `aux.graphics.set`, `aux.ndi.set` and `aux.fullscreen.set`; state nodes `aux` and `virtualCamera.feed`. Every action is in `contracts/control.manifest.json` and `contracts/control.platforms.json`.
- **Status wording** follows `docs/reference/destination-lifecycle.md` and `docs/reference/honest-reporting.md`: the UI shows a measured state or "unverified", never an invented one. The footer chip reads `AUX 1 · Wall → NDI, Display 2` and turns amber on `shed`, `error` or `display-missing`.
- **Native build:** always Release, from a VS dev shell:
  `cmd /c "\"C:\Program Files\Microsoft Visual Studio\18\Community\Common7\Tools\VsDevCmd.bat\" -arch=amd64 && cmake --build native\build-dev --config Release --target corevideo-native-tests"`, then `native\build-dev\corevideo-native-tests.exe --gtest_filter=<filter>`. After widening `Interfaces.h` structs, add `--clean-first` (`docs/reference/output-supervisor.md` build gotcha).
- **Managed tests:**
  - `dotnet test native-shell\CoreVideoPro.MediaCore.Tests\CoreVideoPro.MediaCore.Tests.csproj --filter <name>`
  - `dotnet test native-shell\CoreVideoPro.Control.Tests\CoreVideoPro.Control.Tests.csproj --filter <name>`
  - `dotnet test native-shell\CoreVideoPro.WinUI.Tests\CoreVideoPro.WinUI.Tests.csproj -p:WindowsAppSDKBootstrapAutoInitializeOptions_Default=false -p:WindowsAppSDKBootstrapAutoInitializeOptions_None=true --filter <name>`
  - Contract: `npm run contract:generate` then `npm run contract:check`.
- **Docs in the same change:** create `docs/reference/aux-buses.md` in Task 1 and grow it in each task. Add its row to the CLAUDE.md reference table. Update `virtual-camera.md`, `webcam-framer.md`, `ndi-graphics-key.md` (sibling senders), `output-supervisor.md` (traits), `source-grading-spec.md` (Program scope target) and `docs/qa/outputs-drill.md` where a task touches them.
- **XAML:** read `docs/reference/winui-crash-class-0xc000027b.md` before any XAML edit. New shell behaviour goes in extracted types, never new logic on `StudioViewModel.cs` (`docs/reference/studioviewmodel-strangler.md`).
- **Commit trailer:** `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`.

## Review Focus

1. **Webcam on a non-Program feed while recording or streaming.** Recording, stream and Program NDI must keep receiving Program. The existing vcam tap feeds them too, so it must never be re-pointed. Task 3 pins this with `MediaCoreCommand.WebcamFeedChangeLeavesRecordingAndNdiOnProgram`.
2. **Program buffer at depth 3 with a gated aux on NDI.** The aux frame must be the one rendered with the delayed Program frame: no lead, and no substitute when the ring misses. Task 2 pins this with `FeedFrameRing.SelectsTheFrameRenderedWithTheDelayedProgramFrame` and `FeedFrameRing.AMissIsCountedNeverSubstituted`, and Task 6 with `MediaCoreCommand.AuxNdiFrameMatchesBufferedProgramFrameNumber`.
3. **A Take transition or FTB mid-flight on a Clean aux.** Graphics fading through the transition must be absent, and the FTB must be present at the same opacity as Program. Task 5 pins this with `D3D11Compositor.CleanFeedDuringFadeHasNoGraphicsButFollowsFtb`.
4. **The chosen source leaves, or the fullscreen display is unplugged.** The output must report it (`source-missing` / `display-missing`), keep its record, and resume on return. It must not silently fall back to Program. Task 3 pins this with `MediaCoreCommand.SourceFeedForDepartedSourceReportsMissingAndResumes`, and Task 11 with `FullscreenPresenter.DisplayLossReportsMissingThenResumes`.
5. **Two consumers select the same feed, then one deselects.** The feed must keep producing for the other, and must be released only when the refcount reaches zero. Task 1 pins this with `FeedRegistry.SharedFeedSurvivesOneConsumerLeaving`, and Task 3 with `MediaCoreCommand.FeedTapReleasedOnlyWhenLastConsumerLeaves`.

---

### Task 1: Feed registry (pure)

**Files:**
- Create: `native/src/core/FeedRegistry.h`
- Create: `native/tests/FeedRegistryTest.cpp`
- Modify: `native/CMakeLists.txt` (add the test beside `tests/GraphicsKeyPixelsTest.cpp` at about line 1045; header-only std code so the portable stub suite builds it)
- Create: `docs/reference/aux-buses.md` (feed list, grades and wire names); add its row to `CLAUDE.md`

**Interfaces (namespace `corevideo::core`):**
- Produces:
  - `enum class FeedKind { Program, ProgramClean, Preview, Source, Wall, WallGraphics, Multiview, Talent };`
  - `struct FeedId { FeedKind kind = FeedKind::Program; std::string sourceId; bool operator==(const FeedId&) const = default; };`
  - `std::optional<FeedId> parseFeedId(std::string_view wire);` accepts the Global Constraints names. `source:` must be followed by a non-empty id.
  - `std::string feedWireName(const FeedId&);`
  - `enum class FeedGrade { Gated, Monitor };` and `FeedGrade feedGrade(FeedKind);`
  - `enum class FeedConsumer { Aux1, Aux2, Webcam };`
  - `std::optional<FeedId> resolveAuxFeed(std::string_view feedChoice, std::string_view sourceId, std::string_view graphics);` maps `program`+`clean` → ProgramClean, `wall`+`with` → WallGraphics and `preview`+any → Preview. It returns nullopt for an unknown choice or for `source` without an id.
  - `class FeedRegistry { void select(FeedConsumer, std::optional<FeedId>); std::optional<FeedId> selection(FeedConsumer) const; int refcount(const FeedId&) const; bool anySelected(FeedKind) const; std::vector<FeedId> selectedFeeds() const; std::vector<std::string> selectedSourceIds() const; uint64_t revision() const; };` `selectedFeeds` is deduped and sorted by kind, then by source id. `revision` increments only on a real change.

- [ ] **Step 1: Write the failing tests:**
  - `FeedRegistry.ParsesEveryWireNameAndRoundTrips`: every Global Constraints name gives `feedWireName(parseFeedId(x)) == x`. `"source:"`, `"Program"` and `"aux"` give nullopt.
  - `FeedRegistry.GradesMatchTheOwnerRuling`: Program, ProgramClean, Source, Wall and WallGraphics are `Gated`. Preview, Multiview and Talent are `Monitor`.
  - `FeedRegistry.ResolveAuxFeedAppliesGraphicsOnlyWhereItExists`: (`program`,`clean`) → ProgramClean; (`program`,`with`) → Program; (`preview`,`with`) → Preview; (`wall`,`with`) → WallGraphics; (`multiview`,`clean`) → Multiview; (`source`,"") → nullopt.
  - `FeedRegistry.SharedFeedSurvivesOneConsumerLeaving`: Aux1 and Webcam on `multiview` give refcount 2. Webcam → nullopt gives refcount 1 and `anySelected(Multiview)` stays true. Aux1 → nullopt gives refcount 0.
  - `FeedRegistry.RevisionMovesOnlyOnChange`: selecting the same feed twice leaves the revision unchanged.
  - `FeedRegistry.NothingSelectedMeansEmpty`: a default registry has empty `selectedFeeds()` and `selectedSourceIds()`.
- [ ] **Step 2: Build and run** `--gtest_filter=FeedRegistry.*`. Expected: compile failure (header missing).
- [ ] **Step 3: Implement** `FeedRegistry.h` (std only, no locks; MediaCore owns it under its existing command serialisation).
- [ ] **Step 4: Run** `--gtest_filter=FeedRegistry.*`. Expected: all pass.
- [ ] **Step 5: Commit** `core: feed registry for aux buses and webcam feed`.

### Task 2: Frame-tagged feed ring and D3D feed tap

**Files:**
- Create: `native/src/modules/FeedFramePixels.h` (pure: ring, selection and the gated miss rule)
- Create: `native/src/modules/D3DFeedTap.h` (the `D3DGraphicsKeyTap` shape: keyed-mutex shared 1920×1080 texture, second device, NV12 convert with the vcam convert shaders in `CompositorShaders.h:365`, recycled pool)
- Modify: `native/src/modules/Interfaces.h` (structs below, next to `GraphicsKeyFrame` at about line 398)
- Test: `native/tests/FeedFramePixelsTest.cpp` (new), `native/tests/D3D11CompositorTest.cpp`

**Interfaces:**
- Produces (namespace `corevideo::modules`):
  - `struct FeedFrame { std::shared_ptr<const std::vector<uint8_t>> nv12; int width = 0, height = 0; int64_t frameNumber = -1; int64_t publishedMs = 0; };`
  - `struct FeedFrameSelection { FeedFrame frame; bool exact = false; bool missing = false; };`
  - `struct FeedTapObservation { bool active = false; uint64_t published = 0, readbackSkipped = 0, selectedExact = 0, selectedMissing = 0; std::string status = "off"; };` `status` is one of `off`, `warming`, `live`, `missing` or `shed`.
  - `class FeedFrameRing { static constexpr std::size_t kCapacity = 6; void arm(int64_t nowMs); void publish(FeedFrame); bool select(int64_t programFrameNumber, int64_t nowMs, FeedFrameSelection& out); FeedFrame latest() const; FeedTapObservation observation() const; };` `select` returns only an **exact** frame-number match. Anything else sets `missing = true` with no pixels and increments `selectedMissing`. Warming (armed < 250 ms ago, nothing published) returns false.
  - `class D3DFeedTap { bool ensure(ID3D11Device*, int srcW, int srcH); void submit(ID3D11DeviceContext*, ID3D11Texture2D* source, int64_t frameNumber); FeedFrameRing& ring(); void setLatestSink(ICompositor::IdentifiedVcamFrameSink); void stop(); };` `submit` scale-blits and copies on the caller's context only. A busy reader increments `readbackSkipped` and never blocks. It uses `GraphicsKeyRetryLatch` for build failures.

- [ ] **Step 1: Write the failing tests:**
  - `FeedFrameRing.SelectsTheFrameRenderedWithTheDelayedProgramFrame`: publish 10..15 and select 12 → exact, `frameNumber == 12`.
  - `FeedFrameRing.AMissIsCountedNeverSubstituted`: publish 10, 11, 13 and select 12 → `missing`, `frame.nv12 == nullptr`, `selectedMissing == 1`.
  - `FeedFrameRing.WarmsThenReportsMissing`: armed at 0, nothing published. At 100 ms `select` is false. At 300 ms it is true with `missing`.
  - `FeedFrameRing.CapacityCoversDeepestBufferPlusLag`: 9 publishes keep the newest 6, and selecting newest−3 is exact.
  - `D3D11Compositor.FeedTapPublishesTaggedNv12OffTheRenderThread` (WARP device): submit a solid red 1920×1080 target with frame 7. Within 500 ms the ring holds frame 7. Y/U/V are within ±2 of BT.709 limited red. The publish thread id differs from the caller's.
  - `D3D11Compositor.FeedTapBusyReaderSkipsAndCounts`: hold the reader, submit 3 frames → `readbackSkipped >= 1`, and `submit` returned in < 2 ms each.
- [ ] **Step 2: Build and run** `--gtest_filter=FeedFrameRing.*:D3D11Compositor.FeedTap*`. Expected: FAIL (compile).
- [ ] **Step 3: Implement** both headers. Match the colour matrix to the existing vcam tap so Program NDI and aux NDI agree.
- [ ] **Step 4: Run** the Step 2 filter plus `--gtest_filter=GraphicsKeyPixels.*`. Expected: pass.
- [ ] **Step 5: Commit** `modules: frame-tagged feed ring and D3D feed tap`.

### Task 3: Webcam feed picker in the core (Program, Source, Multiviewer)

**Files:**
- Modify: `native/src/modules/Interfaces.h`. On `CompositorRenderPlan` (line 712), add `std::vector<std::string> sourceFeedIds; bool multiviewFeed = false;`. On `ICompositor`, add the methods below.
- Modify: `native/src/modules/D3D11CompositorAdapter.cpp`. In `renderImmediate` (after the Program pass, beside `renderGraphicsKeyPass` at about line 594), draw each `sourceFeedIds` entry as a one-layer letterboxed plan into its own feed target and `D3DFeedTap::submit`. The multiview feed tap is fed from `renderMultiview` on the monitor worker's device.
- Modify: `native/src/core/MediaCore.h` / `MediaCore.cpp`. `syncVirtualCamera` (line 3484) reads `feed`. `installCompositorVcamSink` (line 481) gates Program frames on `webcamFeedIsProgram_`. The plan builder near line 6802 sets the new flags from `feedRegistry_`.
- Modify: `native/src/core/CoreStateCapture.cpp` (the `virtualCamera` snapshot node gains `feed`, `feedStatus` and `feedNotDelayed`)
- Test: `native/tests/MediaCoreCommandTest.cpp`, `native/tests/D3D11CompositorTest.cpp`, `native/tests/AsyncVirtualCameraPublisherTest.cpp`

**Interfaces:**
- Consumes: `FeedRegistry`, `FeedId` (Task 1); `D3DFeedTap`, `FeedFrameRing`, `FeedTapObservation` (Task 2).
- Produces:
  - Core command `sync-virtual-camera` gains `"feed": "<wire name>"`. A missing feed means `program`. An unknown feed is refused with `virtualCamera.feedStatus = "invalid-feed"` and the previous feed is kept.
  - `ICompositor`: `virtual bool supportsFeeds() const { return false; }`, `virtual void setFeedFrameSink(const std::string& feedWireName, IdentifiedVcamFrameSink sink) {}`, `virtual bool selectFeedFrame(const std::string& feedWireName, int64_t programFrameNumber, int64_t nowMs, FeedFrameSelection& out) { return false; }`, `virtual FeedTapObservation feedObservation(const std::string& feedWireName) const { return {}; }`, `virtual ProgramFrameSharedTexture feedTexture(const std::string& feedWireName) const { return {}; }`.
  - Snapshot: `virtualCamera.feed` (wire name), `virtualCamera.feedStatus` (`live|warming|source-missing|shed|unsupported|invalid-feed`), `virtualCamera.feedNotDelayed` (true when the feed is not `program`).
  - `MediaCore::feedRegistry_` (a `core::FeedRegistry`) and `std::atomic<bool> webcamFeedIsProgram_{true}`.

- [ ] **Step 1: Write the failing tests:**
  - `MediaCoreCommand.WebcamFeedDefaultsToProgramAndIsByteIdentical`: `sync-virtual-camera {on:true}` without `feed` produces the same plan signature and the same `fullProgramReadback` / `graphicsKeyReadback` / `sourceFeedIds` / `multiviewFeed` values as before the change, and `feedObservation("program").active == false`. This is the "off means off" pin.
  - `MediaCoreCommand.WebcamFeedChangeLeavesRecordingAndNdiOnProgram`: with the vcam on `source:capture:cam1` and recording active, `frame.programNv12Shared` is still the Program tap's buffer (the fake compositor tags it) and the publisher receives only `source:capture:cam1` frames.
  - `MediaCoreCommand.WebcamFeedSwitchKeepsTheCameraStarted`: Program → `source:x` → `multiview` → `program` calls the publisher's `start` exactly once and never `stop`.
  - `MediaCoreCommand.SourceFeedForDepartedSourceReportsMissingAndResumes`: remove the source and `feedStatus == "source-missing"` (the camera keeps its last published frame through the publisher's existing hold). Re-add it and the status is `live`.
  - `MediaCoreCommand.FeedTapReleasedOnlyWhenLastConsumerLeaves`: the fake compositor records `sourceFeedIds`. Webcam on `source:a`, then back to `program`, gives `sourceFeedIds` empty on the next plan.
  - `D3D11Compositor.SourceFeedLetterboxesWithoutGraphics`: a 4:3 red source on a 16:9 canvas plus a graphics instance layer gives black pillar bars, red centre, and no graphics pixels in the feed target.
  - `AsyncVirtualCameraPublisher.FramerAppliesToAnyFeed`: publish NV12 tagged with a non-Program feed while the framer is on. The framer runs and the sequence is preserved.
- [ ] **Step 2: Build and run** `--gtest_filter=MediaCoreCommand.*Feed*:MediaCoreCommand.WebcamFeed*:D3D11Compositor.SourceFeed*:AsyncVirtualCameraPublisher.*`. Expected: new tests FAIL.
- [ ] **Step 3: Implement.**
  - The Program vcam tap (`exportVcamSharedTexture` / `vcamTapLoop`) is untouched: it still serves recording, stream and Program NDI. For a non-Program feed, MediaCore installs `setFeedFrameSink(feed, publisher->publishNv12Identified)` and sets `webcamFeedIsProgram_ = false`, so the Program sink drops frames for the camera only.
  - The buffered-mode vcam path (Program buffer NV12) applies only while the feed is `program`.
  - The multiview feed tap stays on the monitor worker (monitor-grade) and sheds with `MonitorShedPolicy`. Shed sets `feedStatus = "shed"`.
- [ ] **Step 4: Run** the Step 2 filter plus `--gtest_filter=MediaCoreCommand.*:D3DProgramBuffer*:AsyncVirtualCameraPublisher.*:HelperVirtualCameraPublisher.*:GpuWebcamFramer*`. Expected: all pass, with no existing test changed.
- [ ] **Step 5: Docs:** add a "Feed" section to `docs/reference/virtual-camera.md`, covering the Program tap kept for outputs and the feed sink. Add "after the feed" to `webcam-framer.md`. Update the `aux-buses.md` webcam section.
- [ ] **Step 6: Commit** `core: webcam feed picker (Program, Source, Multiviewer)`.

### Task 4: Webcam feed picker in the Windows shell and control API

**Files:**
- Modify: `native-shell/CoreVideoPro.MediaCore/Models/MediaCoreProductionSyncContext.cs` (about line 390: `VirtualCameraFeed`)
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/MediaCoreCommandBuilder.cs` (`BuildVirtualCameraCommand`, line 866: add `["feed"]`)
- Modify: the MediaCore snapshot model and mapper (`VirtualCamera` gains `Feed`, `FeedStatus` and `FeedNotDelayed`)
- Create: `native-shell/CoreVideoPro.MediaCore/Services/WebcamFeedChoices.cs` (pure: the picker list built from Show Inputs, labels, validation)
- Modify: `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.WebcamFramer.cs` (`VirtualCameraFeed` observable, persisted, sync on change; status label)
- Modify: `native-shell/CoreVideoPro.WinUI/Services/ProductionOutputPreferencesStore.cs` (line 161: `public string? VirtualCameraFeed { get; set; }`, additive, absent = `program`)
- Modify: `native-shell/CoreVideoPro.WinUI/Views/StudioWorkspace.xaml` (the virtual-camera flyout at about line 995: a "Feed" `ComboBox` above the OH Framer toggle, plus the "not delayed with Program" note)
- Modify: `native-shell/CoreVideoPro.Control/ControlActionRegistry.cs` (after `transport.virtualcam.mirror.set`, line 94), `ControlState.cs` (`virtualCamera.feed`), `native-shell/CoreVideoPro.WinUI/Services/StudioControlSurface.cs` (dispatch near line 296), `contracts/control.manifest.json`, `contracts/control.fixtures.json`, `contracts/control.platforms.json` (Mac `planned` until Task 13)
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/MediaCoreCommandBuilderTests.cs`, new `WebcamFeedChoicesTests.cs`, `native-shell/CoreVideoPro.Control.Tests/ControlActionRegistryTests.cs`, `native-shell/CoreVideoPro.WinUI.Tests/` (new `WebcamFeedControlTests.cs`)

**Interfaces:**
- Consumes: the core `sync-virtual-camera.feed` and the snapshot fields (Task 3).
- Produces:
  - `public static IReadOnlyList<WebcamFeedChoice> WebcamFeedChoices.Build(IEnumerable<ShowInputSummary> inputs)`, where `record WebcamFeedChoice(string Wire, string Label, bool NotDelayed)`. The order is Program, Program (clean), Tiles wall, Multiviewer, Talent view, then one `Source · <name>` per assigned Show Input. `Program (clean)`, `Tiles wall` and `Talent view` are included but disabled with "Available when <feature> ships" until Tasks 5, 9 and 12 land, and each later task removes its gate.
  - The control action `vcam.feed.set` with args `[feed: string (required), sourceId: string (optional)]`. `["source","cam1"]` and `["source:cam1"]` are equivalent. An unknown feed gives `Failure("Unknown webcam feed. Use program, program-clean, source, wall, multiview or talent.")`.

- [ ] **Step 1: Write the failing tests:**
  - `MediaCoreCommandBuilderTests.VirtualCameraCommandCarriesFeed` (default `program`).
  - `WebcamFeedChoicesTests.ListsProgramFirstAndOneEntryPerAssignedInput` and `.NonProgramChoicesAreMarkedNotDelayed`.
  - `ControlActionRegistryTests.VcamFeedSetIsRegisteredWithFeedAndOptionalSource`.
  - `WebcamFeedControlTests.UnknownFeedIsRefusedAndTheFeedIsUnchanged` and `.FeedSurvivesRestartThroughPreferences`.
- [ ] **Step 2: Run** the three `dotnet test` commands with `--filter "VirtualCameraCommandCarriesFeed|WebcamFeedChoicesTests|VcamFeedSet|WebcamFeedControlTests"`. Expected: FAIL.
- [ ] **Step 3: Implement.** The status label reads "Webcam: <feed label>", and for a non-Program feed it adds " · not delayed with Program". On `feedStatus` `source-missing` / `shed`, it shows "Source not available" / "Webcam feed dropping frames (monitor load)".
- [ ] **Step 4: Run** the Step 2 commands plus `npm run contract:generate` and `npm run contract:check`. Expected: pass.
- [ ] **Step 5: Commit** `shell: webcam feed picker and vcam.feed.set`.

### Task 5: Program clean composite with identity markers

**Files:**
- Modify: `native/src/modules/GraphicsKeyPixels.h` (add the clean predicate beside `graphicsKeyLayerSelected`, line 28)
- Modify: `native/src/modules/Interfaces.h` (`CompositorRenderPlan`: `bool programCleanFeed = false;`)
- Modify: `native/src/modules/D3D11CompositorAdapter.cpp`. Add `drawCleanComposite(plan, layers)`, modelled on `drawGraphicsKeyComposite` (line 4171): it draws the same `layers` into `cleanTarget_` with the Program background clear, skips `cleanFeedLayerExcluded`, and keeps the `programBlackout` layer. Call it from `renderImmediate` right after the Program pass draw loop. Generalise `drawDeliveryCounter()` (line 872) to `drawDeliveryCounter(ID3D11RenderTargetView*, int width, int height)` and run it on the clean target when `qaCounterContext_` is set.
- Modify: `native/src/core/MediaCore.cpp` (`renderPlan.programCleanFeed = feedRegistry_.anySelected(FeedKind::ProgramClean)`)
- Test: `native/tests/GraphicsKeyPixelsTest.cpp`, `native/tests/D3D11CompositorTest.cpp`, `native/tests/MediaCoreCommandTest.cpp`

**Interfaces:**
- Consumes: Tasks 1–3 (`D3DFeedTap`, the `program-clean` wire name, the webcam feed path).
- Produces: `[[nodiscard]] inline bool cleanFeedLayerExcluded(const CompositorRenderPlanLayer& layer)`. It is true for `graphicsKeyLayerSelected(layer)`, for any `hasOverlayContent` layer (legacy lower thirds, captions, Tiles name lines), and for any layer with a non-empty `graphicsTileLayerId` (P4 plates). It is false for `programBlackout`, fills, and video/media/capture layers. The feed is `program-clean` in `feedObservation` / `selectFeedFrame` / `feedTexture`.

- [ ] **Step 1: Write the failing tests:**
  - `GraphicsKeyPixels.CleanExcludesEveryGraphicKindAndKeepsFtbAndVideo`: a table with instance, caption, legacy lower third, tile plate, Tiles name line, FTB blackout, fill, participant video and media layers, each with its expected bool.
  - `D3D11Compositor.CleanFeedMatchesProgramExceptGraphics`: a plan with a red video layer and a white title instance. Program has white pixels in the title rect. In clean that rect is red, and every pixel outside it is equal to Program (exact compare at 1080p).
  - `D3D11Compositor.CleanFeedDuringFadeHasNoGraphicsButFollowsFtb`: plan layers `take-out:` / `take-in:` mid-fade, with a graphics instance on the incoming side and FTB opacity 0.5. Clean has no graphics pixels, and a sampled video pixel equals Program's at the same point (both at 50 % black).
  - `D3D11Compositor.CleanFeedCarriesTheDeliveryCounter`: with `COREVIDEO_QA_PROGRAM_COUNTER=1`, the top-row cells of the clean target decode (the same rule as `scripts/qa/recording-pixel-verdict.py` `decode_rows`) to the Program frame number.
  - `MediaCoreCommand.CleanFlagOnlyWhileSelected`: the webcam on `program-clean` sets `programCleanFeed`, and back on `program` clears it. With the flag off the clean target is released on the next tick (`feedObservation("program-clean").active == false`).
- [ ] **Step 2: Build and run** `--gtest_filter=GraphicsKeyPixels.Clean*:D3D11Compositor.CleanFeed*:MediaCoreCommand.CleanFlag*`. Expected: FAIL.
- [ ] **Step 3: Implement.** In buffered mode the clean pass runs inside the same `renderImmediate` the buffer job calls, so its frame number is the Program sequence. Then `D3DFeedTap::submit(context_, cleanTarget_, frameNumber_)`. Remove the `program-clean` gate from `WebcamFeedChoices` (Task 4).
- [ ] **Step 4: Run** the Step 2 filter plus `--gtest_filter=GraphicsKeyPixels.*:GraphicsKeyPreview*:ProgramBlackout*:D3D11Compositor.*`. Expected: pass.
- [ ] **Step 5: Docs:** add a "Clean" section to `aux-buses.md` with the predicate table. In `ndi-graphics-key.md`, note that the key and clean share the selection rules.
- [ ] **Step 6: Commit** `compositor: Program clean feed (graphics filtered, FTB kept) with QA markers`.

### Task 6: Aux records, aux NDI senders and frame-tagged delivery

**Files:**
- Modify: `native/src/modules/NdiOutputSenderAdapter.cpp`. Extend `enum class NdiSenderRole` (line 49) with `Aux1, Aux2`. Set the destination and sender id per role (lines 297 and 501). Set the default name (line 342) to `<program name> Aux N`. Add an audio mode, and add `createNdiAuxOutputSender(int index)`.
- Create: `native/src/modules/VideoDestination.h`, with `struct VideoDestination { virtual bool start(int width, int height, int fps) = 0; virtual void submit(const FeedFrame&) = 0; virtual void stop() = 0; virtual std::string health() const = 0; virtual ~VideoDestination() = default; };`. This is the card seam (§6.2). `NdiAuxDestination` (a thin adapter in the same file over the aux `IOutputSender`) and Task 11's presenter implement it.
- Modify: `native/src/modules/ModuleComposition.cpp`. In `isNetworkDestination` (line 34), add `ndi-aux1` and `ndi-aux2`. After the key sender (line 551), construct both aux senders with capabilities `ndi-aux1-output` / `ndi-aux2-output`.
- Modify: `native/src/modules/OutputDestinationSupervisor.cpp` (`destinationIsolationTraits`: the aux destinations get the NDI traits)
- Modify: `native/src/modules/Interfaces.h`. Add `struct AuxVideoFrame { std::shared_ptr<const std::vector<uint8_t>> nv12; int width = 0, height = 0; int64_t feedFrameNumber = -1; bool exact = false, missing = false; std::string feed; };` and give `ProgramFrame` (line 420) `std::array<AuxVideoFrame, 2> aux;`. Add `IOutputSender::submitDestinationAudio(const std::string& destination, const float* interleaved, int frameCount, int channels, int sampleRate, int64_t timestamp100ns) {}`.
- Modify: `native/src/core/MediaCore.h` / `MediaCore.cpp`. Add the command `set-aux-bus`, the `AuxBusState auxBuses_[2]`, output-worker stamping after the graphics key block (line 8585), and the per-source audio push for `audio: "source"` from the same PCM as `submitIsoAudio` (line 8397), delayed by the Program audio delay.
- Modify: `native/src/core/CoreStateCapture.cpp` (the snapshot node `aux`)
- Test: `native/tests/MediaCoreCommandTest.cpp`, `native/tests/OutputDestinationSupervisorTest.cpp`, `native/tests/NdiSourceNameTest.cpp`, new `native/tests/AuxBusTest.cpp`

**Interfaces:**
- Consumes: `resolveAuxFeed`, `FeedRegistry` (Task 1); `selectFeedFrame` (Task 3); `program-clean` (Task 5).
- Produces:
  - The core command `set-aux-bus {index: 1|2, feed, sourceId?, graphics: "clean"|"with", ndi: {on, name, audio: "program"|"none"|"source"}, fullscreen: {on, displayId}}`. A partial update keeps omitted fields. An invalid combination is refused with a `reason`: `audio-source-needs-source-feed`, `ndi-name-duplicate`, `ndi-name-too-long` or `unknown-feed`.
  - `struct AuxBusState { int index; std::optional<core::FeedId> feed; std::string feedChoice, sourceId, graphics = "with"; bool ndiOn = false; std::string ndiName, ndiAudio = "program"; bool fullscreenOn = false; std::string displayId; };`
  - The snapshot `aux: [{index, feed, feedChoice, graphics, graphicsAvailable, ndi: {on, name, audio, status, sentFrames, missedFrames}, fullscreen: {on, displayId, status}, feedStatus, grade: "gated"|"monitor"}]`.
  - Output-worker rule per active aux NDI:
    - `program`: copy `frame.programNv12Shared` (the same buffer, so it is in step by construction).
    - Gated: `selectFeedFrame(wire, frame.frameNumber, nowMs, sel)`. On `missing` the aux slot has no pixels, so the sender skips the send and increments `missedFrames` with `lastResultCode = "aux-frame-missing"`.
    - Monitor-grade: `ring().latest()`.

- [ ] **Step 1: Write the failing tests:**
  - `AuxBus.ValidationRefusesSourceAudioWithoutSourceFeedAndDuplicateNames`. The name test uses the program name `Show`, Aux 1 `Show`, and the key `Show Graphics`.
  - `AuxBus.DefaultNamesFollowTheProgramName`: Program `HOST` gives `HOST Aux 1` and `HOST Aux 2`. A name over 64 characters is refused.
  - `MediaCoreCommand.AuxNdiFrameMatchesBufferedProgramFrameNumber`: the fake compositor's feed ring is tagged with frame numbers, the Program buffer depth is 3, and Aux 1 is on `program-clean` → NDI. Each submitted `ProgramFrame` has `aux[0].feedFrameNumber == frame.frameNumber` and `exact`.
  - `MediaCoreCommand.AuxMissingFrameIsSkippedAndCountedNotSubstituted`: the ring lacks N, so `aux[0].missing`, the sender gets no pixels for N, and `missedFrames == 1` in the snapshot.
  - `MediaCoreCommand.AuxProgramFeedReusesProgramNv12`: `aux[0].nv12.get() == frame.programNv12Shared.get()`.
  - `MediaCoreCommand.AuxAudioModes`: `program` gets `submitAudio`, `none` gets nothing, and `source` gets `submitDestinationAudio("ndi-aux1", …)` with that source's PCM.
  - `MediaCoreCommand.NoAuxMeansNoAuxDestinationsAndIdenticalPlan`: no `ndi-aux*` in `outputDestinations_`, every feed flag false, and the plan signature is equal to the baseline.
  - `OutputDestinationSupervisor.WedgedAuxNdiSendNeverStallsProgramOrOtherSenders`: block the `ndi-aux1` send. The Program NDI, the key and `ndi-aux2` keep their accepted units moving. The aux supervisor publishes `supervisor-gave-up` after its ladder.
- [ ] **Step 2: Build and run** (`--clean-first`, because `Interfaces.h` changed) `--gtest_filter=AuxBus.*:MediaCoreCommand.Aux*:MediaCoreCommand.NoAux*:OutputDestinationSupervisor.*`. Expected: FAIL.
- [ ] **Step 3: Implement.** The aux senders are `NdiSenderRole::Aux1`/`Aux2`. They convert NV12 to UYVY with the Program role's converter. Their `runtimeDetail` carries `aux="1" feed="<wire>"` for `ndi-find.py`. A feed shed on a monitor-grade aux sets `ndi.status = "shed"`.
- [ ] **Step 4: Run** the Step 2 filter plus `--gtest_filter=OutputDestinationSupervisor.*:NdiSourceName.*:NdiPixelConvert.*:MediaCoreCommand.*`. Expected: pass.
- [ ] **Step 5: Docs:** add an aux NDI section to `aux-buses.md`. Add the aux traits sentence beside the key's in `output-supervisor.md`, and the sibling senders note to `ndi-graphics-key.md`.
- [ ] **Step 6: Commit** `core: Aux 1/2 records and aux NDI senders in step with buffered Program`.

### Task 7: Aux in the Windows shell: coordinator, control API, Settings → Outputs → Aux, footer chips

**Files:**
- Create: `native-shell/CoreVideoPro.MediaCore/Services/AuxBusCoordinator.cs` (pure: records, validation copy, command payloads, chip text). Create `native-shell/CoreVideoPro.MediaCore/Models/AuxBusSettings.cs`.
- Modify: `MediaCoreCommandBuilder.cs` (`BuildAuxBusCommand(AuxBusSettings)` → `set-aux-bus`), `MediaCoreProductionSyncContext.cs`, the snapshot model and mapper (`Aux` list)
- Modify: `native-shell/CoreVideoPro.WinUI/Services/ProductionOutputPreferencesStore.cs` (`public List<AuxBusSettings> AuxBuses { get; set; } = new();`, additive)
- Create: `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.Aux.cs` (thin forwarders to the coordinator)
- Modify: `native-shell/CoreVideoPro.WinUI/Views/ProductionSettingsWindow.xaml` / `.xaml.cs`. Add a new `Border` "Aux" after "HLS push" (line 551) in the Output area: two cards, each with Feed (ComboBox), a source picker when Source is chosen, Clean / With graphics (RadioButtons, disabled with the spec copy), NDI on + name + audio, and Fullscreen on + display.
- Modify: `native-shell/CoreVideoPro.WinUI/Views/StudioWorkspace.xaml` (footer: one chip per active aux)
- Modify: `ControlActionRegistry.cs`, `ControlState.cs`, `StudioControlSurface.cs`, `contracts/control.manifest.json`, `control.fixtures.json`, `control.platforms.json`
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/AuxBusCoordinatorTests.cs`, `MediaCoreCommandBuilderTests.cs`, `native-shell/CoreVideoPro.Control.Tests/ControlActionRegistryTests.cs`, `native-shell/CoreVideoPro.WinUI.Tests/AuxControlSurfaceTests.cs`

**Interfaces:**
- Consumes: the core `set-aux-bus` and the snapshot `aux` (Task 6).
- Produces:
  - `public sealed record AuxBusSettings(int Index, string Feed = "off", string? SourceId = null, string Graphics = "with", bool NdiOn = false, string? NdiName = null, string NdiAudio = "program", bool FullscreenOn = false, string? DisplayId = null);`
  - `AuxBusCoordinator`: `Validate(AuxBusSettings, IReadOnlyCollection<string> otherNdiNames) -> string?` returns operator copy, for example "Aux 1 NDI name is already used by Program." `ChipText(AuxBusSettings, AuxBusSnapshot?) -> string?` returns null when the aux is off, else `AUX 1 · Wall → NDI, Display 2`. `ChipIsAmber(AuxBusSnapshot?)` is true for `shed`, `error`, `display-missing`, `source-missing` or `missedFrames` increasing. `GraphicsAvailable(feed)` is false for `preview`, `multiview`, `talent` and `source`, with the reason copy.
  - Control actions, where `index` is `int` 1..2:
    - `aux.feed.set [index, feed, sourceId?]`
    - `aux.graphics.set [index, "clean"|"with"]`
    - `aux.ndi.set [index, on, name?, audio?]`
    - `aux.fullscreen.set [index, on, displayId?]`
  - Control state `aux: [{index, feed, graphics, ndi{on,name,audio,status}, fullscreen{on,displayId,status}, feedStatus}]`.

- [ ] **Step 1: Write the failing tests:**
  - `AuxBusCoordinatorTests.ChipTextNamesFeedAndDestinations`. Each case gives a chip text:
    - Wall with NDI and Display 2 → `AUX 1 · Wall → NDI, Display 2`
    - Multiviewer with NDI only → `AUX 2 · Multiviewer → NDI`
    - Off → null
  - `AuxBusCoordinatorTests.ChipGoesAmberOnShedErrorMissing`.
  - `AuxBusCoordinatorTests.PreviewGraphicsIsDisabledWithTheSpecCopy` (it returns "Preview has no graphics on aux yet").
  - `AuxBusCoordinatorTests.DuplicateNdiNameIsRefused` and `.SourceAudioNeedsSourceFeed`.
  - `MediaCoreCommandBuilderTests.AuxBusCommandCarriesEveryField`.
  - `ControlActionRegistryTests.AuxActionsAreRegisteredWithIndexFirst`.
  - `AuxControlSurfaceTests.AuxFeedSetPersistsAndSyncs` and `.IndexOutsideOneOrTwoIsRefused` ("Aux index must be 1 or 2.").
- [ ] **Step 2: Run** the managed filters `AuxBusCoordinatorTests|AuxBusCommandCarriesEveryField|AuxActions|AuxControlSurfaceTests`. Expected: FAIL.
- [ ] **Step 3: Implement.** Read `docs/reference/studio-layout-fit.md` before adding the footer chips. They must fit beside the existing footer controls at the minimum Studio width, or collapse to `AUX 1` with the full text as a tooltip and automation name. The display ComboBox is filled from the snapshot `outputs.displays` (Task 11). Until then it shows "Displays appear when fullscreen output is available".
- [ ] **Step 4: Run** the Step 2 filters, `npm run contract:generate`, `npm run contract:check`, and the Studio footer fit check from `studio-layout-fit.md`. Expected: pass.
- [ ] **Step 5: Commit** `shell: Aux 1/2 settings, control API and footer chips`.

### Task 8: Multiview labels and tally drawn by the core

**Files:**
- Create: `native/src/compositor/MultiviewFeedOverlay.h` (pure plan builder; std + `modules/Interfaces.h`, shared with Metal)
- Modify: `native/src/core/MediaCoreMonitors.cpp`. Near line 55, where `request.tiles` is set, while `feedRegistry_.anySelected(FeedKind::Multiview)` holds, append the overlay layers to `request.multiviewPlan` built from the **same** `request.tiles`. Set `multiviewLabelsBaked_`.
- Modify: `native/src/core/CoreStateCapture.cpp` (`multiview.labelsBaked`)
- Modify: the shell multiview overlay. Its labels and tally borders hide while `labelsBaked` is true, so they are not drawn twice. Find it with `grep -rn "MultiviewShowLabels" native-shell/CoreVideoPro.WinUI/Controls`.
- Test: new `native/tests/MultiviewFeedOverlayTest.cpp`, `native/tests/IsolatedMonitorPixelTest.cpp`, `native-shell/CoreVideoPro.WinUI.Tests/`

**Interfaces:**
- Consumes: `MultiviewTileRect` (`Interfaces.h:277`: `label`, `tally`, `role`, `activeSpeaker`); the `MultiviewShowLabels` / `MultiviewShowTally` preferences sent with the multiview config.
- Produces: `std::vector<modules::CompositorRenderPlanLayer> buildMultiviewFeedOverlay(const std::vector<modules::MultiviewTileRect>& tiles, int canvasWidth, int canvasHeight, bool showLabels, bool showTally);`
  - The label is a text overlay layer at the cell's bottom band, with height `max(20, 0.12 * cell h)`, the Tiles name line primitive (`TilesNameLine.h`) and `holdLastRaster = true`.
  - Tally is four fill layers forming a border: red `#D7191C` for `pgm`, green `#1A9850` for `pvw`, 4 px at 1080p, scaled with the canvas.
  - Layer ids are `mv-label:<slot>` and `mv-tally:<slot>:<edge>`.

- [ ] **Step 1: Write the failing tests:**
  - `MultiviewFeedOverlay.OneLabelPerTileInsideItsCell`.
  - `MultiviewFeedOverlay.TallyBordersFollowTileTally`: `pgm` gives red, `pvw` gives green, `none` gives no border.
  - `MultiviewFeedOverlay.TogglesRemoveLabelsOrTally`.
  - `MultiviewFeedOverlay.EmptyTilesGiveNoLayers`.
  - `IsolatedMonitorPixel.MultiviewFeedLabelsMatchTheTilesOfTheSameRequest`: two consecutive requests with different tally. Each exported multiview frame has the border colour of its own request's tiles, never the previous one's.
  - `IsolatedMonitorPixel.NoMultiviewFeedMeansNoBakedLabels`: with nothing selected, the multiview texture is byte-identical to the baseline.
- [ ] **Step 2: Run** `--gtest_filter=MultiviewFeedOverlay.*:IsolatedMonitorPixel.Multiview*:IsolatedMonitorPixel.NoMultiviewFeed*`. Expected: FAIL.
- [ ] **Step 3: Implement** the builder, the request wiring and the shell hide. The managed test is `MultiviewOverlayHidesWhenLabelsBaked`.
- [ ] **Step 4: Run** the Step 2 filter plus `--gtest_filter=MultiviewLayout.*:IsolatedMonitorPixel.*:MonitorRenderWorker.*` and the managed test. Expected: pass.
- [ ] **Step 5: Commit** `core: multiview feed with core-drawn labels and tally`.

### Task 9: Program scope target on the grade worker

**Files:**
- Modify: `native/src/modules/Interfaces.h` (`GradePreviewDemand`, line 1392: `std::string target = "source"; // "source" | "program"`)
- Modify: `native/src/core/GradePreviewController.h`. Parse `target` (line 158 area). A `program` demand needs no `sourceId`, and its lease is held by the talent view while `talent` is selected, not only by grade editors.
- Modify: `native/src/modules/D3D11CompositorAdapter.cpp`. In the monitor-worker grade loop (lines 1100–1127), a `program` demand calls `renderGradeScopes` from the request's `deliveredProgram` texture, opened on the monitor device, instead of a source frame. It runs at 10 Hz (skip unless 100 ms have passed since the last analysis for that demand).
- Test: `native/tests/D3D11CompositorTest.cpp` or `IsolatedMonitorPixelTest.cpp`, `native/tests/MediaCoreCommandTest.cpp`

**Interfaces:**
- Consumes: `MonitorRenderRequest::deliveredProgram` / `acquireDeliveredProgram` (`Interfaces.h:1442`, `1458`).
- Produces: scope surfaces for `instanceId == "talent-program"` with the same `GradePreviewSurface.scopes` texture shape (1536×512). The talent layout (Task 10) samples it as a source alias `scope:talent-program`.

- [ ] **Step 1: Write the failing tests:**
  - `IsolatedMonitorPixel.ProgramScopeMatchesSourceScopeOnTheSameFrame`: build a source whose frame is exactly the delivered Program, then run a source demand and a `program` demand. The two waveform textures match within ±2 per channel (§7.4.2 "within tolerance").
  - `IsolatedMonitorPixel.ProgramScopeRunsAtTenHz`: 60 requests over 1 s give 9–11 analyses.
  - `MediaCoreCommand.ProgramScopeDemandNeedsNoSource`: a demand with `target:"program"` and no `sourceId` is accepted.
- [ ] **Step 2: Run** `--gtest_filter=IsolatedMonitorPixel.ProgramScope*:MediaCoreCommand.ProgramScope*`. Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** the Step 2 filter plus `--gtest_filter=*GradeScope*:*GradePreview*`. Expected: pass.
- [ ] **Step 5: Docs:** add a "Program scope target" section to `source-grading-spec.md`.
- [ ] **Step 6: Commit** `grade: Program scope target on the grade worker`.

### Task 10: Talent view (mic choice, meters, layout, OH Framer clearance)

**Files:**
- Create: `native/src/core/TalentMic.h` (pure: who is metered)
- Create: `native/src/compositor/TalentLayout.h` (pure: geometry, meter ballistics, plan layers; shared with Metal)
- Modify: `native/src/core/MediaCoreMonitors.cpp`. While `talent` is selected, build the talent plan and add it to the monitor request as `talentPlan`. Inputs: `renderedProgramSources_`, `tallySpeakerId()`, the per-participant pre-mute input RMS/peak (the source of `inputRmsDbfs` / `inputPeakDbfs`, `CoreStateCapture.cpp:1690`), and the master meter (`shortTermLufs`, `truePeakDbfs`, `CoreStateCapture.cpp:2878`). Text and meters re-plan at most every 33 ms.
- Modify: `native/src/modules/Interfaces.h` (`MonitorRenderRequest`: `CompositorRenderPlan talentPlan; bool talentActive = false;`)
- Modify: `native/src/modules/D3D11CompositorAdapter.cpp` (monitor worker: render `talentPlan` into a 1920×1080 talent target. The Program layer samples `deliveredProgram` and the scope layer samples `scope:talent-program`. Submit to the `talent` feed tap.)
- Test: new `native/tests/TalentMicTest.cpp`, new `native/tests/TalentLayoutTest.cpp`, `native/tests/IsolatedMonitorPixelTest.cpp`

**Interfaces:**
- Consumes: the Program scope (Task 9); the feed tap and registry (Tasks 1–3); `webcamFramerPng` (the CMake-embedded `native/assets/OH_New_Framer.png`).
- Produces:
  - `struct TalentProgramSource { std::string sourceId, participantId, kind, displayName, mappedAudioInputId; };`
  - `struct TalentMicInputs { std::vector<TalentProgramSource> onProgram; std::string tallySpeakerId; std::map<std::string, double> peakDbfsLast300ms; };`
  - `enum class TalentMicKind { Person, NoMic, ClipOnly, NobodyOnProgram };`
  - `struct TalentMicChoice { TalentMicKind kind; std::string meterId, label; };`
  - `TalentMicChoice chooseTalentMic(const TalentMicInputs&);` resolves in this order:
    1. Nobody on Program → `NobodyOnProgram`, label "No one on Program".
    2. Only clips on Program → `ClipOnly` (mix meter only).
    3. The tally speaker is among the Program sources → that person.
    4. Several people on Program and no speaker named → the loudest in the last 300 ms.
    5. A non-Zoom source with `mappedAudioInputId` → that input.
    6. Otherwise `NoMic`, labelled "No mic for <displayName>".
  - `class TalentMeterBallistics { void push(double peakDbfs, int64_t nowMs); double barDbfs() const; double holdDbfs() const; };`, with these values:
    - instant attack
    - decay 11.8 dB/s (IEC 60268-10 Type I return)
    - peak hold 2000 ms
    - floor −60 dBFS
  - `struct TalentLayoutRects { Rect program, waveform, vectorscope, name, micMeter, mixMeter; };` and `TalentLayoutRects talentLayout();`
    - Program is 1440×810 at (0,0).
    - The right column is x 1440..1920 (waveform above vectorscope).
    - The bottom band is y 810..1080.
    - The name label starts right of the framer's lower-left LUFS panel.
  - `std::vector<modules::CompositorRenderPlanLayer> buildTalentPlanLayers(const TalentLayoutRects&, const TalentMicChoice&, const TalentMeterBallistics& mic, double mixShortTermLufs, double mixTruePeakDbfs);`
    - Scale marks are at −18 and −6 dBFS.
    - The mix meter shows `LUFS-S` and `TP` text.

- [ ] **Step 1: Write the failing tests:**
  - `TalentMic.TallySpeakerOnProgramIsMetered`.
  - `TalentMic.LoudestInLast300msWhenNoSpeakerNamed`.
  - `TalentMic.NobodyOnProgramReadsTheSpecCopy`.
  - `TalentMic.ClipOnlyShowsMixOnly`.
  - `TalentMic.NonZoomSourceUsesMappedInputElseNoMic` (gives "No mic for Cam 2").
  - `TalentMic.SpeakerOffProgramIsNotMetered`: the tally speaker is not among the Program sources, so the loudest Program person is metered.
  - `TalentLayout.BallisticsHoldThenDecay`: a −6 peak at t=0 has hold −6 at 1999 ms and below −6 after 2001 ms. The bar at 1000 ms is about −17.8 (±0.5).
  - `TalentLayout.ScopesAndMetersAvoidTheFramerOpeningAndLufsPanel`. It decodes `webcamFramerPng` (Windows: the same WIC decode `GpuWebcamFramer.cpp:48` uses). The opening is the bounding box of the pixels with alpha < 16 inside the central region. The test asserts that the waveform, vectorscope, micMeter, mixMeter and name rects do not intersect that box or the framer's lower-left LUFS panel rect.
  - `TalentLayout.ProgramDominatesAndScopesAreReadable`: program area ≥ 55 % of the frame, and each scope ≥ 400×200.
  - `IsolatedMonitorPixel.TalentViewFollowsSpeakerWithin300ms`: change the tally speaker at t0. The talent target's label raster changes in a request whose time is ≤ t0 + 300 ms.
- [ ] **Step 2: Run** `--gtest_filter=TalentMic.*:TalentLayout.*:IsolatedMonitorPixel.TalentView*`. Expected: FAIL.
- [ ] **Step 3: Implement.** If the framer test shows the default geometry intersects the opening, inset the right column (this is the builder's call in spec §9), and record the final rects in `aux-buses.md`. Remove the `talent` gate from `WebcamFeedChoices` (Task 4).
- [ ] **Step 4: Run** the Step 2 filter plus `--gtest_filter=IsolatedMonitorPixel.*:GpuWebcamFramer*:MonitorShedPolicy.*`. Expected: pass.
- [ ] **Step 5: Docs:** add a talent view section (geometry, mic rules, ballistics) to `aux-buses.md`, and the talent interplay to `webcam-framer.md`.
- [ ] **Step 6: Commit** `core: talent confidence view`.

### Task 11: Fullscreen presenter (core-owned, display picker, Esc ignored, display loss)

**Files:**
- Create: `native/src/modules/FullscreenPresenter.h` / `.cpp` (Windows only). It owns a thread, a borderless `WS_POPUP | WS_EX_TOPMOST | WS_EX_TOOLWINDOW` window on the chosen monitor's rect, its own D3D11 device and a flip-model swapchain. It presents the feed's shared texture through `cv_monitor_create` / `cv_monitor_snapshot` from `native/monitor-presenter/MonitorPresenter.h`. It implements `VideoDestination` (Task 6).
- Create: `native/src/modules/DisplayList.h` (pure: stable display ids from the DXGI output `DeviceName` plus the adapter LUID, friendly names, "(Studio window)" marking)
- Modify: `native/CMakeLists.txt` (link `corevideo-monitor-presenter` into the core on Windows; it is already built at line 42)
- Modify: `native/src/core/MediaCore.cpp` (the `set-aux-bus` `fullscreen` fields start and stop a presenter per aux; the snapshot `outputs.displays` comes from a 1 Hz off-lock display watcher on the presenter thread)
- Modify: shell. `AuxBusCoordinator` marks the Studio window's display. The shell sends `studioDisplayId` with each `set-aux-bus`, from `MonitorFromWindow` on the Studio window. The Settings display ComboBox is filled from it.
- Test: new `native/tests/FullscreenPresenterTest.cpp` (beside `NativeMonitorPresenterTest.cpp`, CMake line 1297), new `native/tests/DisplayListTest.cpp`, `AuxBusCoordinatorTests.cs`

**Interfaces:**
- Consumes: `feedTexture(wire)` (Task 3); `VideoDestination` (Task 6).
- Produces:
  - `struct DisplayInfo { std::string id, name; int width, height, refreshHz; bool primary; };`
  - `std::vector<DisplayInfo> enumerateDisplays();`
  - `class FullscreenPresenter : public VideoDestination` with `bool open(const std::string& displayId, std::function<ProgramFrameSharedTexture()> feed); void close(); std::string status() const;`. `status()` is one of `off`, `opening`, `live`, `display-missing`, `shed` or `error:<reason>`.
  - `CvMonitorStats` is mirrored into the snapshot `aux[i].fullscreen.stats` (`presents`, `gapsOver33Ms`, `gapsOver50Ms` and `maximumGapQpc`).
  - The window procedure returns 0 for `WM_KEYDOWN VK_ESCAPE`, `WM_SYSKEYDOWN VK_F4` and `WM_CLOSE` unless `close()` posted the private `WM_APP+1`.

- [ ] **Step 1: Write the failing tests:**
  - `DisplayList.IdsAreStableAcrossEnumeration`.
  - `DisplayList.StudioDisplayIsMarkedAndNotSelectableByDefault` (shell side: `AuxBusCoordinatorTests.StudioDisplayIsLabelledAndDisabled`, with the label `<name> (Studio window)`).
  - `FullscreenPresenter.EscAndAltF4DoNotClose`: post `WM_KEYDOWN VK_ESCAPE`, `WM_SYSKEYDOWN VK_F4` and `WM_CLOSE`. The window still exists and `status() == "live"`.
  - `FullscreenPresenter.CloseFromApiCloses`.
  - `FullscreenPresenter.DisplayLossReportsMissingThenResumes`: inject an enumeration seam that drops the display. The status is `display-missing` and the window is hidden, not destroyed. When the display is restored the status is `live` again.
  - `FullscreenPresenter.PresentsTheFeedTexture`: a red shared texture gives a red probe pixel (`cv_monitor_probe_pixel`).
- [ ] **Step 2: Build and run** `--gtest_filter=DisplayList.*:FullscreenPresenter.*`. Expected: FAIL.
- [ ] **Step 3: Implement.** Never create the window or device on the render thread or under `coreMutex`.
- [ ] **Step 4: Run** the Step 2 filter plus `--gtest_filter=NativeMonitorPresenter*` and the managed `AuxBusCoordinatorTests`. Expected: pass.
- [ ] **Step 5: Docs:** add a fullscreen section to `aux-buses.md`, including the quality bar (UX tolerance, not the output gate).
- [ ] **Step 6: Commit** `core: fullscreen aux presenter on a chosen display`.

### Task 12: Tiles wall feed composite

**Files:**
- Modify: `native/src/core/MediaCore.cpp`. Add `buildWallFeedPlan(bool withGraphics) const -> std::optional<modules::CompositorRenderPlan>`. It is a one-layer scene containing the chosen wall, expanded like the Program bus and animated with `tilesWallSources_.find(wallId)->applyLatest(plan, wallId)`, so the feed never advances the wall. Set `renderPlan.wallFeedPlan` while `wall` or `wall-graphics` is selected.
- Modify: `native/src/modules/Interfaces.h` (`CompositorRenderPlan`: `std::shared_ptr<const CompositorRenderPlan> wallFeedPlan;`)
- Modify: `native/src/modules/D3D11CompositorAdapter.cpp` (render thread, after Program: draw `wallFeedPlan` into `wallTarget_` through `resolveLayers` + `drawLayer`, save and restore `targetWidth_` / `targetHeight_` as `renderMultiview` does, draw the delivery counter with the Program frame number, then `D3DFeedTap::submit(…, frameNumber_)`)
- Test: `native/tests/TilesRenderPlanTest.cpp`, `native/tests/TilesWallSourceTest.cpp`, `native/tests/D3D11CompositorTest.cpp`, `native/tests/MediaCoreCommandTest.cpp`

**Interfaces:**
- Consumes: `TilesWallSource::applyLatest` (`core/TilesWallSource.h:49`); feed taps (Task 2); `cleanFeedLayerExcluded` (Task 5).
- Produces: the wall choice rule `std::string MediaCore::wallFeedWallId() const`. It returns the wall in the Program scene. If Program has none, it returns the last wall that was on Program. If no wall was ever on Program, it returns the first scene (rail order) that has one. Otherwise it returns empty, and `feedStatus` reads `no-wall` ("This show has no Tiles wall"). `wall-graphics` adds only the Program plan's graphics layers whose `graphicsTileLayerId` names a tile of that wall. While the wall is off Program the status reads `live` and the note reads "Tile names show while the wall is on Program".

- [ ] **Step 1: Write the failing tests:**
  - `TilesRenderPlan.WallFeedPlanHasOnlyTheWallLayers`.
  - `TilesWallSource.WallFeedNeverAdvancesTheAnimation`: build the feed plan 100 times and `generation()` and the animation phase are unchanged.
  - `MediaCoreCommand.WallFeedChoosesProgramWallThenLastThenFirst`.
  - `MediaCoreCommand.WallGraphicsAddsOnlyThatWallsTileNames`.
  - `D3D11Compositor.WallFeedCarriesProgramFrameCounter`.
  - `MediaCoreCommand.WallFeedUnselectedLeavesPlanIdentical` (`wallFeedPlan == nullptr`).
- [ ] **Step 2: Run** `--gtest_filter=TilesRenderPlan.WallFeed*:TilesWallSource.WallFeed*:MediaCoreCommand.WallFeed*:MediaCoreCommand.WallGraphics*:D3D11Compositor.WallFeed*`. Expected: FAIL.
- [ ] **Step 3: Implement.** Log the wall composite's cost into the existing `[d3d-program]` stage line as `wall=` µs, so Task 14 can report it. Remove the `wall` gate from `WebcamFeedChoices`.
- [ ] **Step 4: Run** the Step 2 filter plus `--gtest_filter=Tiles*:MediaCoreCommand.*`. Expected: pass.
- [ ] **Step 5: Commit** `core: Tiles wall feed composite`.

### Task 13: Mac lane

**Files:**
- Modify: `native/src/compositor/MetalCompositorAdapter.mm`
  - Program clean: the filtered pass with the same predicate.
  - Source and wall feeds.
  - An NV12 feed tap with the same `FeedFrameRing` contract, modelled on the vcam tap at line 519.
  - `supportsFeeds()` returns true.
  - Labels and tally reuse `buildMultiviewFeedOverlay`, and the talent view reuses `buildTalentPlanLayers`.
- Modify: `native/src/modules/ModuleComposition.cpp` (aux NDI senders on macOS, now that the Metal compositor supplies feeds)
- Modify: `mac-shell/Sources/CoreVideoProShell/VirtualCamera.swift` (feed picker and "not delayed with Program"), `NdiOutput.swift` / `NdiOutputViews.swift` (aux NDI settings), `ProductionSettings.swift` (Aux cards), `StudioFooter.swift` (chips)
- Create: `mac-shell/Sources/CoreVideoProShell/AuxFullscreenWindow.swift` (shell-hosted borderless `NSWindow` at `.screenSaver` level on the chosen `NSScreen`, presenting the feed IOSurface from `feedTexture(...).iosurfaceId`; Esc and ⌘W ignored; closes only from settings or the control API)
- Modify: `contracts/control.platforms.json` (move each new id from `planned` to `supported`, or keep `planned` with a reason for any Metal path that is deferred)
- Modify: `docs/mac-parity-plan.md` (one row per feature: clean, source, wall, multiview labels, talent, aux NDI, fullscreen, each with its state)
- Test: `native/tests/MetalCompositorTest.cpp`, `native/tests/MetalProgramBufferOutputsTest.mm`, `mac-shell/Sources/CoreVideoProShell/ShellTests.swift`

**Interfaces:** It consumes every pure header above unchanged: `FeedRegistry.h`, `FeedFramePixels.h`, `MultiviewFeedOverlay.h`, `TalentLayout.h`, `TalentMic.h` and the clean predicate. The Mac shell reads the same snapshot fields and sends the same core commands as Windows.

- [ ] **Step 1: Write the failing tests:**
  - `MetalCompositor.CleanFeedMatchesProgramExceptGraphics` (the Task 5 assertions).
  - `MetalProgramBufferOutputs.AuxFeedFrameMatchesBufferedProgramFrame`.
  - `MetalCompositor.SourceFeedLetterboxesWithoutGraphics`.
  - ShellTests:
    - `VirtualCameraReadModel` parses `feed` and `feedNotDelayed`.
    - The aux chip text is equal to the Windows coordinator's for the same three cases.
    - The fullscreen window ignores Esc.
- [ ] **Step 2: Verify** on Mac CI (`native-stub-macos` and the Mac shell job). The new tests should fail. There is no local Mac build on this box.
- [ ] **Step 3: Implement.** Mark any Metal path not delivered here (for example the talent scopes) as `planned` in the parity plan and in `control.platforms.json`, with the reason. Do not leave it silently missing.
- [ ] **Step 4: Verify** on Mac CI. Expected: green.
- [ ] **Step 5: Commit** `mac: aux buses, webcam feed and fullscreen (parity rows for deferred paths)`.

### Task 14: 30-minute qualification with the outputs drill

**Files:**
- Modify: `scripts/qa/outputs-drill.ps1`. Add `-AuxFeeds` and `-AuxCleanCompare` switches and validate them in `Test-DrillParameters` (line 221).
- Create: `scripts/qa/aux-feed-verdict.py`, with modes `gated` and `monitor`, and its test `scripts/qa/test_aux_feed_verdict.py`
  - `gated` decodes the QA counter (reusing `recording-pixel-verdict.py` `decode_rows`) from the `ndi-receive.py` frames and requires the exact Program frame-number sequence of the Program recording over the same span: each number once, in order, with no gap.
  - `monitor` checks no hold > 100 ms, omission < 1 % and no reorder, using the monitor counter.
- Create: `scripts/qa/aux-clean-compare.py`, with its test `scripts/qa/test_aux_clean_compare.py`. For frame-number pairs it computes the per-pixel difference outside a given title rect, which must be 0 after decode, and the difference inside it, which must be > 0 while the title is on air.
- Modify: `docs/qa/outputs-drill.md` (the two switches, judges and verdict rows)
- Create: `docs/qa/aux-buses-qualification-2026-12.md` (the record)

**Interfaces:** It consumes the control actions from Tasks 4 and 7 on `127.0.0.1:8011`, the snapshot nodes `aux`, `virtualCamera.feed` and `outputs.displays`, `ndi-find.py` (names from `runtimeDetail aux="N"`), `ndi-receive.py`, `camera-pixel-receiver.mjs`, `desktop-picture-cadence.py` and `perf.log`.

- [ ] **Step 1: Write the judge tests** (`python -m pytest scripts/qa/test_aux_feed_verdict.py scripts/qa/test_aux_clean_compare.py`):
  - `test_gated_fails_on_one_missing_number`
  - `test_gated_fails_on_repeat`
  - `test_gated_passes_exact_sequence`
  - `test_monitor_fails_hold_over_100ms`
  - `test_clean_compare_fails_on_pixel_outside_title`

  Run them and see them FAIL, implement the judges, then run them and see them pass.
- [ ] **Step 2: Build a matched Release shell and core pair.** Check the core exe size against the Debug size (CLAUDE.md). Run the drill in an isolated profile (`COREVIDEO_APP_DATA_DIR`). The app must be closed first, and the drill uses `-CameraReceiver` (memory: outputs drill lessons).
- [ ] **Step 3: §7.1 run.** Command: `powershell -ExecutionPolicy Bypass -File scripts\qa\outputs-drill.ps1 -Seconds 1800 -AuxFeeds -FillWallWithTestPatterns 8 -CameraReceiver native\build-dev\corevideo-shared-camera-receiver.exe -MeetingUrl <test meeting link>`. Setup: Aux 1 is the Tiles wall (clean) → NDI and Aux 2 is the Multiviewer → NDI, while Program records and streams a different scene at 1080p60. Expected:
  - Program, ISO, webcam and stream pass the existing per-frame gate.
  - Aux 1 `aux-feed-verdict.py gated` passes, with `missedFrames == 0` and `readbackSkipped == 0`.
  - Aux 2 `monitor` passes.
- [ ] **Step 4: A/B.** Repeat for 5 minutes with no aux, then with Aux 1 on `program-clean`, then with Aux 1 on `wall`, and then at a 4K canvas with two gated aux. Compare the render mean and p95 from `perf.log`: within 10 % of the no-aux baseline when the wall and clean are unselected. Report the clean and wall costs (`wall=` stage) as measured numbers.
- [ ] **Step 5: §7.2 run.** `-AuxCleanCompare` sets Aux 1 to Program clean and Aux 2 to Program with graphics, both → NDI, with a lower third shown for 10 s. `aux-clean-compare.py` passes.
- [ ] **Step 6: §7.3 webcam run.** Through the control API, `vcam.feed.set` cycles `source` → `multiview` → `talent` → `program` with OH Framer on. Expected:
  - `camera-pixel-receiver.mjs` keeps the device open throughout.
  - Each change is visible within 2 frames, measured by counter or colour.
  - The framer pixels are present on every feed.
- [ ] **Step 7: §7.4 talent run** in the test meeting with active speaker on Program. Speaker changes move the label and meter within 300 ms, measured from the `program-tally-fact` time to the talent frame. The scopes match a grade-screen Program scope on the same frame (Task 9 tolerance).
- [ ] **Step 8: §7.5 fullscreen soak.** Run 30 min on a second display and judge it with `desktop-picture-cadence.py` (UX tolerance). Unplug and replug the display: the status moves `display-missing` → `live`. Press Esc and Alt+F4: nothing happens.
- [ ] **Step 9: §7.7 isolation.** Kill the Aux 1 NDI receiver, and block its send with the supervisor fault seam (`docs/reference/fault-injection-seams.md`). Program and every other output keep passing.
- [ ] **Step 10: Write the record** `docs/qa/aux-buses-qualification-2026-12.md`. Include the exact hardware, build sizes, workload, durations, every verdict, and any failure. State that it is a bounded run; it does not establish an unlimited guarantee. Commit `qa: aux buses qualification record`, then open the PR to `main`.

---

## Self-review notes

- **Spec coverage:**
  - §4.1 aux: Tasks 6, 7, 11 and 12.
  - §4.2 webcam: Tasks 3, 4, 5, 10 and 12.
  - §4.3 talent view: Tasks 9 and 10.
  - §4.4 card seam: `VideoDestination` in Tasks 6 and 11.
  - §4.5 control API and persistence: Tasks 4 and 7.
  - §4.6 Mac: Task 13.
  - §6.5 audio: Task 6.
  - §6.7 UI: Tasks 4, 7 and 13.
  - §7.1–7.7: Task 14 (with §7.6 also in Tasks 3, 6 and 12).
  - §8 clean, gates, rings and labels: Tasks 2, 5, 6 and 8.
  - §8.1: resolution in Task 6, Preview clean-only in Tasks 1 and 7, non-Zoom mic in Task 10.
- **Spec decisions this plan makes:**
  1. The webcam's Program vcam tap is never re-pointed, because it also feeds recording, stream and Program NDI. A non-Program webcam feed is published from that feed's tap. This replaces the literal wording of §6.6.
  2. Clean excludes every overlay layer and tile plate, not only the inverse of `graphicsKeyLayerSelected`, which would miss legacy lower thirds and captions.
  3. Preview is monitor-grade (produced on the monitor worker; §8 lists it in neither set), but it is not shed while selected (§6.1).
  4. The wall choice rule and the meaning of `wall-graphics` (that wall's Tile names only) are set in Task 12.
  5. Multiview labels are baked into the multiview texture only while the feed is selected, and the shell hides its own labels then.
  6. Settings persist in `ProductionOutputPreferencesStore`, because no per-show production file exists.
  7. Source's own audio is delayed by the Program audio delay.
  8. Alt+F4 is ignored as well as Esc, and Mac fullscreen is shell-hosted.
  9. The meter ballistics values.
  10. Aux NDI is fixed at 1080p, like Program NDI.
