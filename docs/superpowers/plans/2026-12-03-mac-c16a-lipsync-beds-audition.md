# Mac C16a: Audio Beds, Guest Lip Sync, Audible Audition — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** On the Mac, an operator can put an audio-only clip on air, trim one Zoom guest's lip sync live, and hear a bin asset on the monitor device without it reaching Program.

**Architecture:** Shell-only. The core already plays beds, already owns the lip-sync command and snapshot, and never hears a local audition. Each feature is a pure policy type plus a thin `AppModel` extension and a view, tested through the shell harness; on-air claims are proven by core tests and a recording, not by shell state.

**Tech Stack:** SwiftUI + AppKit + AVFoundation (`mac-shell`, harness `COREVIDEO_SHELL_TESTS=1` on the release binary, not XCTest); GoogleTest `corevideo-native-tests` for the on-air proofs; Node scripts for recording evidence.

**Spec:** `.superpowers/sdd/parity-inventory/specs/C16-audio-media.md`, part **C16a only** (AUD-22, IO-5, IO-7). Owner decisions: `.superpowers/sdd/parity-inventory/DECISIONS.md` ("C16 audio/media spec: APPROVED", decision 13, Parity principle). Routing rubric: `ROUTING.md` in the same folder.

Verified read-only against `origin/main` 8c80791d. `M/` = `mac-shell/Sources/CoreVideoProShell/`, `N/` = `native/src/`, `W/` = `native-shell/CoreVideoPro.WinUI/`.

## Global Constraints

- **No `native/src` change in this plan.** Two tasks add tests under `native/tests/` (Tasks 3 and 10); Windows CI compiles both files and runs Task 10's test. If any task finds it needs `N/`, stop and report: that is a shared change needing Windows CI and an `opus` route.
- Parity principle (owner): "Capability and features need to be matched but the actual workflow needs to make sense for the operator and within OS limitations."
- Lip sync: wire command `set-zoom-guest-av-sync-offset`, payload `{participantId, offsetMs}`, step 10, clamp ±200, session-only, never stored in a show file. Slider applies live (owner). Offered only on live Zoom guest strips in Per-guest ISO mode.
- Audition: plays on the **monitor output device** at the monitor volume, sound **on by default**, **plays even when Monitor is off**, **never reaches Program** (owner, DECISIONS 13).
- Audio bed: cue and Take semantics, refusal text and status text are the existing Windows-ported strings; no new wire field.
- No remote-control action or feedback is added (`contracts/control.manifest.json` unchanged). Nothing new is persisted.
- Deployment target is macOS 13 in `mac-shell/Package.swift` today. Do not use macOS 14-only SwiftUI (`onKeyPress`); keys go through the `NSEvent` monitor pattern in `M/TransportKeys.swift`.
- Copy ported from Windows stays verbatim with its source file cited in a comment. A control that cannot work is dimmed and gives its reason as help text.
- Shell tests follow `M/ShellTestsMedia.swift` / `M/ShellTestsAudioPhase4.swift`: a `[(String, () -> Void)]` case list in an `extension ShellTests`, `expect` / `expectEqual` / `spin(until:limit:)`, fixtures from `cueModel()`, `sceneEditModel()`, `takeModel(FakeTakeCore())`. Run: `cd mac-shell && swift build -c release && COREVIDEO_SHELL_TESTS=1 COREVIDEO_SHELL_TESTS_FILTER=<prefix> ./.build/release/CoreVideoProShell`. Before each commit run the full suite (no filter), `COREVIDEO_SHELL_SELFCHECK=1 ./.build/release/CoreVideoProShell` and `bash scripts/lint-mac-design.sh`.
- Native tests on the Mac: `cmake --build native/build-metal --target corevideo-native-tests && native/build-metal/corevideo-native-tests --gtest_filter=<filter>`.
- One PR per slice: **PR A** = Tasks 1-3 (beds), **PR B** = Tasks 4-6 (lip sync), **PR C** = Tasks 7-10 (audition). The PRs are independent; each adds one line to the case list in `M/ShellTests.swift` `runAndExit()` (expect a trivial merge conflict there).
- Recording and clap evidence runs on a quiet Mac (no other agent building, no Zoom, nothing playing) and records hardware, macOS version and run length.

## Review Focus

1. **A slider drag sends a burst of values.** The guest must end on the last value, with at most one request in flight and no value applied out of order. Test: Task 4 `c16a-sync/drag-coalesces-to-last`.
2. **The core respawns while a guest has a trim.** The shell clears its copy, does not re-send (a new core is a new guest incarnation), and adopts the new core's revision 0. Test: Task 4 `c16a-sync/new-core-clears-and-never-resends`.
3. **The asset being auditioned out loud is taken to Program.** The local player is muted before the next frame of sound; Program's copy is the only one heard. Test: Task 8 `c16a-audition/take-to-program-mutes-first`.
4. **The monitor interface is unplugged mid-audition and the fallback output is the local audio source's device.** Audition follows the fallback and goes silent with the reason. Tests: Task 7 `c16a-audition/policy-fallback-onto-source-device`, Task 8 `c16a-audition/device-change-reroutes`.
5. **A cued bed's file is removed from the bin.** The layer must not read "Active speaker" or draw a box; it reads as missing media and sends no route. Test: Task 2 `c16a-bed/layer-kind`.

---

## PR A: audio-only clips (IO-5)

### Task 1: Cue an audio-only clip

**Files:**
- Modify: `M/AppModel.swift` (`cueRefusalReason`: delete the `MediaBin.audioExtensions` branch and its `fileExtension` local)
- Modify: `M/MediaBin.swift` (add `MediaAsset.isAudioOnly`)
- Modify: `M/ShellTestsMedia.swift` (replace `media-review/cue-refuses-audio-only` and `testCueRefusesAnAudioOnlyAsset`)
- Modify: `CHANGELOG.md` ("Not yet" list: the line pair "WebM playback and audio-only clips ... cannot be cued" becomes "WebM playback: the Media bin accepts `.webm` files, but they do not play.")

**Route:** implementer sonnet — a deletion plus tests from a precise plan; reviewer opus — it changes what a Take puts on Program.

**Interfaces:**
- Produces: `MediaAsset.isAudioOnly: Bool` (the file extension is in `MediaBin.audioExtensions`). Tasks 2 and 9 use it.
- Unchanged and relied on: the cued layer is `SceneLayer(id: "<scene>-layer-<n>", slotId: nil, x: 0, y: 0, width: 1, height: 1, fitMode: "fill", opacity: 1, mediaAssetId:)`; `buildRoutes` emits it as `mode "fixed"`, `audioRole "mix"`, `mediaAssetKind "audio-bed"`, `mediaAssetLoop false`.

- [ ] **Step 1: Replace the refusal test with these two cases**

```swift
("c16a-bed/cue-adds-layer-and-wire", testCueAddsAnAudioBedLayerAndItsRoute),
("c16a-bed/take-rolls-and-promotes", testTakingACuedBedPromotesItAsPlaying),

static func bedAsset() -> MediaAsset {
    MediaAsset(id: "bed", name: "Bed", kind: "audio-bed", relativePath: "audio-bed/bed.wav",
               filePath: "/b/audio-bed/bed.wav", naturalWidth: 0, naturalHeight: 0)
}

@MainActor private static func testCueAddsAnAudioBedLayerAndItsRoute() {
    let model = cueModel()                                  // Preview s1 (1 slot layer), Program s2
    model.mediaAssets.append(bedAsset()); model.selectedAssetId = "bed"
    expectEqual(model.cueSelectedInPreview(), "Clip playback is unavailable in this build", "no capability: refused")
    model.applySnapshotForTesting(["profile": ["capabilityStates": ["media-clip-playback": ["state": "available"]]]])
    expect(model.canCueSelectedMedia, "Cue is enabled for an audio-only asset")
    expectEqual(model.cueSelectedInPreview(), "Bed cued in Preview; Take to start playback on Program", "status")
    expectEqual(model.scenes[0].layers.count, 2, "one layer added")
    let route = model.buildRoutes(for: "s1").first { $0["mediaAssetId"] as? String == "bed" } ?? [:]
    expectEqual(route["mode"] as? String, "fixed", "fixed route")
    expectEqual(route["audioRole"] as? String, "mix", "audio role")
    expectEqual(route["mediaAssetKind"] as? String, "audio-bed", "kind")
    expectEqual(route["mediaAssetPath"] as? String, "/b/audio-bed/bed.wav", "path")
    expectEqual(route["mediaAssetLoop"] as? Bool, false, "plays once")
    expectEqual(model.cueSelectedInPreview(), "Bed is already cued in Preview", "Windows duplicate refusal")
    expectEqual(model.scenes[0].layers.count, 2, "no second layer")
    expect(bedAsset().isAudioOnly && !model.mediaAssets[0].isAudioOnly, "isAudioOnly: wav yes, mp4 no")
}

@MainActor private static func testTakingACuedBedPromotesItAsPlaying() {
    let core = FakeTakeCore(); let model = takeModel(core)  // Program s2, Preview s1
    model.mediaAssets = [bedAsset()]
    model.scenes[0].layers.append(SceneLayer(id: "s1-layer-1", slotId: nil, mediaAssetId: "bed"))
    _ = mediaRunTake(model)
    let load = (core.bodies.first?["commands"] as? [JSONObject] ?? []).first { $0["type"] as? String == "load-scene-graph" } ?? [:]
    expect((load["routes"] as? [JSONObject] ?? []).contains { $0["mediaAssetId"] as? String == "bed" }, "the bed is on the Program wire")
    expectEqual(model.selectedAssetId, "bed", "the bed that went live is the selection")
    expectEqual(model.mediaStatus, "Playing Bed on Program", "status")
    expectEqual(model.mediaPlaybackButtonLabel, "Pause Program", "the toggle governs the on-air bed")
}
```

- [ ] **Step 2: Run and verify red.** Filter `c16a-bed`. Expected: compile failure (`isAudioOnly`), then after adding it, `cue-adds-layer-and-wire` fails on "Bed is audio only; audio-only assets cannot be cued on Mac yet."
- [ ] **Step 3: Delete the refusal branch in `cueRefusalReason`; add `isAudioOnly`; edit CHANGELOG.**
- [ ] **Step 4: Run green**, then the full suite. `media-cue/*` and `media-take/*` must still pass unchanged.
- [ ] **Step 5: Commit** `feat(mac-media): audio-only clips can be cued and taken (IO-5)`.

### Task 2: Show where a bed is cued

**Files:**
- Create: `M/AudioBedPresentation.swift`
- Modify: `M/SceneCanvas.swift` (`CanvasEditor` box loop; `LayerCard`), `M/ShellApp.swift` (`MediaBinRow`)
- Create: `M/ShellTestsC16a.swift` (case list `c16aCases`); Modify: `M/ShellTests.swift` (append `+ c16aCases` in `runAndExit()`)

**Route:** implementer sonnet — small pure policy and two view edits; reviewer sonnet — display only, no on-air state.

**Interfaces:**
- Consumes: `MediaAsset.isAudioOnly` (Task 1); `MediaRoutePlayback.isRoutedOnProgram(_:programRoutes:)`.
- Produces:
  - `enum SceneLayerKind: Equatable { case source, media(name: String), audioBed(name: String), missingMedia }`
  - `enum SceneLayerPresentation { static func kind(_ layer: SceneLayer, assets: [MediaAsset]) -> SceneLayerKind; static func drawsCanvasBox(_ kind: SceneLayerKind) -> Bool; static let bedGlyph = "speaker.wave.2.fill"; static let bedDetail = "Audio only · no picture" }`
  - `enum MediaBusBadge { static func badge(assetId: String, programRoutes: [JSONObject], previewRoutes: [JSONObject]) -> String? }` returning `"PGM"`, `"PVW"` or nil; Program wins.

View behaviour: `CanvasEditor` draws no box (and no grip) for a layer whose kind is `.audioBed` or `.missingMedia`. `LayerCard` for `.audioBed` shows the glyph, the asset name and `bedDetail`, with no source menu and no fit/opacity controls; Remove stays. `.missingMedia` reads "Missing media" in amber. `MediaBinRow` shows the badge (mono 9, accessibility label "<name> is on Program" / "is cued in Preview") before the Play button.

- [ ] **Step 1: Failing tests**

```swift
("c16a-bed/layer-kind", testSceneLayerKind),
("c16a-bed/bus-badge", testMediaBusBadge),

private static func testSceneLayerKind() {
    let assets = [bedAsset(), MediaAsset(id: "logo", name: "Logo", kind: "lower-third", relativePath: "lower-third/l.png",
                                         filePath: "/b/lower-third/l.png", naturalWidth: 0, naturalHeight: 0)]
    func kind(_ id: String?) -> SceneLayerKind {
        SceneLayerPresentation.kind(SceneLayer(id: "x", slotId: nil, mediaAssetId: id), assets: assets)
    }
    expectEqual(kind(nil), .source, "a slot or speaker layer")
    expectEqual(kind("logo"), .media(name: "Logo"), "a picture asset")
    expectEqual(kind("bed"), .audioBed(name: "Bed"), "an audio-only asset")
    expectEqual(kind("gone"), .missingMedia, "an asset no longer in the bin")
    expect(SceneLayerPresentation.drawsCanvasBox(.source) && SceneLayerPresentation.drawsCanvasBox(.media(name: "Logo")), "boxes")
    expect(!SceneLayerPresentation.drawsCanvasBox(.audioBed(name: "Bed")) && !SceneLayerPresentation.drawsCanvasBox(.missingMedia), "no box")
}

private static func testMediaBusBadge() {
    let on: [JSONObject] = [["mode": "fixed", "mediaAssetId": "bed"]]
    expectEqual(MediaBusBadge.badge(assetId: "bed", programRoutes: on, previewRoutes: on), "PGM", "Program wins")
    expectEqual(MediaBusBadge.badge(assetId: "bed", programRoutes: [], previewRoutes: on), "PVW", "cued")
    expectEqual(MediaBusBadge.badge(assetId: "bed", programRoutes: [], previewRoutes: []), nil, "neither")
}
```

- [ ] **Step 2: Run red** (compile failure). **Step 3: Implement the two enums and the view edits.**
- [ ] **Step 4: Run green; full suite; lint.** Capture `COREVIDEO_SHELL_TAB_SNAPSHOT` of the Media tab with a cued bed and of the scene editor, and attach both to the PR.
- [ ] **Step 5: Commit** `feat(mac-media): a cued audio bed is visible in the bin and the layer list`.

### Task 3: Prove the bed's sound reaches Program and its picture does not

**Files:**
- Modify: `native/tests/MediaCoreCommandTest.cpp` (new test inside the existing `#if !COREVIDEO_STUB && COREVIDEO_WITH_AVF_MEDIA_DECODER` block, after `ARealClipsToneReachesMasterThroughTheMediaStripAndMuteSilencesIt`)
- Modify: `scripts/validate-record-audio.mjs` (add `--media-bed` and `--no-bed`)

**Route:** implementer sonnet — one test modelled on its neighbour and a script flag; reviewer opus — native test code that is the on-air proof. Evidence run (Step 5): opus on a quiet Mac, results reviewed by the controller.

**Interfaces:**
- Consumes: `corevideo::testing::writeToneOnlyAudio(path, millis, toneHz)` (`.wav` writes 16-bit LPCM, amplitude 0.5), `shellAudioStrip`, `shellAudioMix`, `shellMediaRouting`, `peakOfSamples`, `leftChannelToneHz`, `applyUntil`, `audioMixParticipant`.
- Already proven, do not redo: Program pixels under a bed (`AvfMediaPixelTest` `AnAudioBedOnProgramDrawsNothingOverTheSceneAndEnds`); a bed outliving the stall backstop (`MediaTransports.AnAudioOnlyBedOutlivesTheNoNewFrameBackstop`).
- Fact that changes the spec's wording: the strip fader is clamped to ±24 dB in the shell (`M/AppModel.swift` strip wire) and the core (`N/core/MediaCore.cpp` `manualGainDb`). A fader cannot silence; Mute does. The test asserts both honestly.

- [ ] **Step 1: Write the failing-first native test** `TEST(MediaCoreCommand, AnAudioBedCuedByTheMacShellReachesMasterAndTheMediaStripGovernsIt)`:
  - Fixture: 5000 ms 440 Hz `.wav`; scene `load-scene-graph` with exactly the Mac wire route: `routeId "s1-layer-1"`, `mode "fixed"`, `audioRole "mix"`, `fitMode "fill"`, `opacity 1`, `zIndex 1`, `mediaAssetId "bed"`, `mediaAssetName "Bed"`, `mediaAssetKind "audio-bed"`, `mediaAssetPath`, `mediaAssetLoop false`, `rect {0,0,1,1}`; console `shellAudioMix({shellAudioStrip("media"), shellAudioStrip("zoom-mix")})` and `shellMediaRouting()`.
  - Assert: within 4000 ms `peakOfSamples(programAudioTapPcm()) > 0.3` and `audioBusTapPcm("stream")` peak `> 0.05`; `leftChannelToneHz(master)` is `440 ± 15`; the `"media"` strip's `outputLevel > 0`; record `unityPeak`.
  - Fader: resend the mix with the media strip's `manualGainDb` at `-24`; within 2000 ms the master peak is in `[unityPeak * 0.040, unityPeak * 0.090]` (−24 dB is ×0.063).
  - Mute: resend with `shellAudioStrip("media", true)`; master and stream peaks `< 0.001`.
  - The fader leg needs a strip with a gain: add an overload `shellAudioStrip(const std::string& participantId, bool muted, double manualGainDb)` beside the existing helper.
- [ ] **Step 2: Run.** `--gtest_filter=MediaCoreCommand.AnAudioBed*`. This test is expected to pass on first run (the core work is done); prove it can fail by temporarily routing kind `"audio-bed"` to a path that does not exist and seeing the 4000 ms assertion fire, then restore.
- [ ] **Step 3: Add `--media-bed` to `validate-record-audio.mjs`.** It implies the `--media` leg with these differences: the generated asset is an audio-only 440 Hz `.wav` (`ffmpeg -f lavfi -i sine=frequency=440`), `mediaAssetKind: "audio-bed"`, and the scene also carries a flat green still as `background` so luma is meaningful. It prints `programYavg=<mean of ffmpeg signalstats YAVG over the recording>`. `--media-bed --no-bed` records the same scene without the route and must report silent audio. Failures: recorded audio not dominated by 440 Hz; `--no-bed` audio not silent.
- [ ] **Step 4: Run both legs** with `COREVIDEO_BUILD_DIR=native/build-metal`. Expected: bed leg PASS with 440 Hz dominant; `|programYavg(bed) − programYavg(no-bed)| ≤ 0.5`.
- [ ] **Step 5: Record the evidence** (both outputs, hardware, macOS version) in the PR description.
- [ ] **Step 6: Commit** `test(media): an audio bed's tone reaches master and the recording; picture unchanged`.

---

## PR B: guest lip sync (AUD-22)

### Task 4: Lip-sync controller, command and model wiring

**Files:**
- Create: `M/GuestAvSync.swift`
- Modify: `M/CoreCommands.swift` (add the builder; do **not** add the type to `payloadWrappedTypes`: the core's guard text is "requires a bare Zoom participantId", which the `payloadWrappedTypesFromCoreSource()` test does not match, and adding it turns that test red)
- Modify: `M/AppModel.swift` (`applySnapshot`: feed the controller; `onConnected()`: `guestAvSync.coreGenerationChanged()`; `applyZoom` at the existing `meetingHasEnded` branch: `guestAvSync.clearSession()`; `selectAudioStrip` and `setZoomAudioMode`: `guestAvSync.refresh()`)
- Test: `M/ShellTestsC16a.swift`

**Route:** implementer sonnet — a port of `W/ViewModels/GuestAvSyncController.cs` with its two tests as vectors; reviewer opus — it delays a guest's audio or picture on air and has async ordering.

**Interfaces:**
- Produces:
  - `CoreCommands.setZoomGuestAvSyncOffset(participantId: String, offsetMs: Int) -> JSONObject` = `["type": "set-zoom-guest-av-sync-offset", "payload": ["participantId": …, "offsetMs": …]]`
  - `struct GuestAvSyncAck: Equatable { let offsetMs: Int; let revision: Int64; static func decode(_ response: JSONObject) -> GuestAvSyncAck? }` reading `response["setting"]` (`offsetMs`, `revision`).
  - `enum GuestAvSyncPolicy { static let stepMs = 10; static let limitMs = 200; static func clamp(_ ms: Int) -> Int }`
  - `@MainActor final class GuestAvSyncController: ObservableObject`
    - `init(send: @escaping (String, Int) async throws -> GuestAvSyncAck, selectedId: @escaping () -> String?, perGuestIso: @escaping () -> Bool, zoomLive: @escaping () -> Bool, isZoomGuest: @escaping (String) -> Bool)`
    - `var canAdjust: Bool`, `var offsetMs: Int` (applied, selected guest), `var targetMs: Int` (pending target if any, else applied: what the slider shows), `var label: String`, `var explanation: String`, `@Published private(set) var status: String`, `var isIdle: Bool`
    - `func nudge(_ deltaMs: Int)`, `func set(_ ms: Int)`, `func reset()`, `func refresh()`, `func clearSession()`, `func coreGenerationChanged()`, `func applySnapshot(revision: Int64, settings: [(participantId: String, offsetMs: Int)])`
  - `AppModel.guestAvSync: GuestAvSyncController` wired with `selectedId = { effectiveAudioStrip?.id }`, `perGuestIso = { zoomAudioMode == .perGuestIso }`, `zoomLive = { Self.isInMeeting(meetingState) }`, `isZoomGuest = { AudioConsolePolicy.isZoomParticipantChannel($0) && zoomAudioSourceIds.contains($0) }`, `send` through `captureRequestForSync`. `AppModel.guestAvSyncSendForTesting: ((String, Int) async throws -> GuestAvSyncAck)?` overrides `send`.

Behaviour the signatures do not determine:
- Strings, verbatim from `GuestAvSyncController.cs`: label `"Guest sync unavailable"` / `"Audio +N ms later"` / `"Video N ms later"` / `"Lip sync 0 ms"`; explanation `"Join a Zoom meeting before adjusting a source."` / `"Per-guest ISO audio is required; Zoom program mix cannot isolate a guest."` / `"Select a Zoom guest channel to adjust lip sync."` / `"Positive delays this guest's audio. Negative delays this guest's video."`; status `"<id>: audio delayed N ms"` / `"<id>: video delayed N ms"` / `"<id>: lip sync reset"` / `"Lip sync not applied: <error>"`.
- **Live apply with coalescing (the Mac difference):** `nudge`/`set`/`reset` return at once. They record one pending target per guest (`nudge` computes from the pending target if there is one, else from applied). A single drain loop sends the latest pending target, awaits the ack, then sends again only if the target moved. At most one request is in flight.
- Ack and snapshot gating as Windows: an ack or snapshot with `revision < lastRevision` is ignored; `applySnapshot` replaces the whole applied map (this is how a rejoin clears a trim); a session generation drops an ack that lands after `clearSession()`.
- `coreGenerationChanged()`: clear applied and pending, `lastRevision = -1`, bump the session generation, **send nothing**.

- [ ] **Step 1: Failing tests** (fixture rule: ids are bare numeric strings; the fake `send` echoes the requested offset with `revision` incremented per call unless stated)

```swift
("c16a-sync/isolated-clamped-reset", testSyncIsolatedClampedReset),        // W SelectedGuestNudgesAreIsolatedClampedAndReset
("c16a-sync/program-mix-and-snapshot-repair", testSyncProgramMixAndRepair), // W ProgramMixCannotPretend…
("c16a-sync/drag-coalesces-to-last", testSyncDragCoalesces),
("c16a-sync/two-nudges-before-ack", testSyncTwoNudgesBeforeAck),
("c16a-sync/new-core-clears-and-never-resends", testSyncNewCore),
("c16a-sync/only-live-zoom-guests", testSyncOnlyGuests),
("c16a-sync/wire-and-model-hooks", testSyncWireAndHooks),
```

Assertions, one line each:
  - `isolated-clamped-reset`: select "101", `nudge(-10)` → `offsetMs == -10`, label contains `"Video 10 ms"`; select "202" → 0; `set(250)` → 200, label contains `"Audio +200 ms"`; select "101" → −10; `reset()` → 0; sends `== [("101",-10),("202",200),("101",0)]`.
  - `program-mix-and-snapshot-repair`: `perGuestIso` false: `set(80)` sends nothing and `explanation` contains `"program mix"`. Then true: `applySnapshot(revision: 1, [("101",-70)])` → −70; `nudge(10)` (ack revision 2) → −60; `applySnapshot(revision: 1, [("101",-70)])` → still −60; `applySnapshot(revision: 3, [])` → 0 (rejoin cleared it); `clearSession()` → 0 and `status == ""`.
  - `drag-coalesces-to-last`: the fake holds its first call until released. `set(10)`, `set(20)`, `set(30)`, `set(40)` with no run-loop turn; `targetMs == 40` at once; release; `spin(until: { c.isIdle })`; sends `== [("101",10),("101",40)]`, `offsetMs == 40`.
  - `two-nudges-before-ack`: held first call; `nudge(10)`, `nudge(10)`; release; sends `== [("101",10),("101",20)]`, `offsetMs == 20`.
  - `new-core-clears-and-never-resends`: after an ack at revision 7 with offset 30, `coreGenerationChanged()` → `offsetMs == 0`, send count unchanged; `applySnapshot(revision: 0, [("101",50)])` → 50. Also: a held call released after `coreGenerationChanged()` leaves `offsetMs == 0`.
  - `only-live-zoom-guests`: for each of `"local-machine-audio"`, `"media"`, `"zoom-mix"`, `"capture:cam"`, and `"303"` (bare id not in the guest set): `canAdjust == false`, `label == "Guest sync unavailable"`, `nudge(10)` sends nothing. With `zoomLive` false: explanation is the "Join a Zoom meeting" sentence.
  - `wire-and-model-hooks`: `CoreCommands.setZoomGuestAvSyncOffset(participantId: "101", offsetMs: 10)` equals the dictionary above; `GuestAvSyncAck.decode(["setting": ["participantId": "101", "offsetMs": 10, "revision": 3, "speakerEpoch": 1]])` is `(10, 3)`. On a real `AppModel` (in meeting, `zoomAudioSourceIds = ["101"]`, strip "101" selected): `applySnapshotForTesting(["zoomGuestAvSyncRevision": 4, "zoomGuestAvSync": [["participantId": "101", "offsetMs": 30]]])` → `guestAvSync.offsetMs == 30`; `applyZoomForTesting(["meetingState": "ended"])` → 0; set 30 again by snapshot revision 5, then `onConnected()` → 0 and `guestAvSyncSendForTesting` was never called.
- [ ] **Step 2: Run red** (filter `c16a-sync`; compile failure). **Step 3: Implement.**
- [ ] **Step 4: Run green; full suite** (the payload-wrapper contract test that compares `payloadWrappedTypes` with `JsonRpcServer.cpp` must stay green).
- [ ] **Step 5: Commit** `feat(mac-audio): guest lip-sync controller (live apply, coalesced; cleared on rejoin and new core)`.

### Task 5: Lip-sync button and popover

**Files:**
- Modify: `M/GuestAvSync.swift` (add `GuestLipSyncButton`, `GuestLipSyncPopover`), `M/AudioWorkspace.swift` (rack: replace the comment "the guest lip-sync button and flyout land here in Task 7" with the button), `M/AppModel.swift` (`@Published var guestLipSyncPopoverOpen = false`)
- Test: `M/ShellTestsC16a.swift`

**Route:** implementer sonnet — a view over a tested model; reviewer sonnet — layout and copy only.

**Interfaces:**
- Consumes: `GuestAvSyncController` (Task 4).
- Produces: `enum GuestLipSyncCopy { static func title(guestName: String) -> String  /* "GUEST LIP SYNC · <name>" */; static let leftCaption = "Audio later"; static let rightCaption = "Video later"; static let footnote = "Cleared when the guest rejoins."; static func sliderValue(targetMs: Int) -> Double; static func targetMs(sliderValue: Double) -> Int }`. `AppModel.guestLipSyncPopoverOpen` is the hook C18's strip context-menu item "Lip Sync…" will set; this plan does not add the menu item.

Layout (spec section 4 mockup): a full-width small button in the rack under the channel name, title `guestAvSync.label`, disabled unless `canAdjust`, `.help(guestAvSync.explanation)`. Popover 290 wide: title; a slider −200…200 step 10 between `leftCaption` and `rightCaption`; a row `−10`, the value (`"+40 ms"`, `"0 ms"`, `"−40 ms"`), `+10`; the `label` and a `Reset` button; `status` when non-empty; `footnote`. The slider's left end is **audio later** (positive offsets), per the mockup, so the slider value is the negated target. Keys while the popover is open: Left/Right call `nudge` toward that side (`.onMoveCommand`), Option-0 is `Reset` (`.keyboardShortcut("0", modifiers: .option)`), Esc closes.

- [ ] **Step 1: Failing test**

```swift
("c16a-sync/popover-copy-and-slider-direction", testLipSyncCopy),
private static func testLipSyncCopy() {
    expectEqual(GuestLipSyncCopy.title(guestName: "Dana R."), "GUEST LIP SYNC · Dana R.", "title")
    expectEqual(GuestLipSyncCopy.sliderValue(targetMs: 40), -40, "audio later sits on the left")
    expectEqual(GuestLipSyncCopy.targetMs(sliderValue: -43), 40, "snaps to the 10 ms step")
    expectEqual(GuestLipSyncCopy.targetMs(sliderValue: 999), -200, "clamped")
    expectEqual(GuestLipSyncCopy.footnote, "Cleared when the guest rejoins.", "footnote")
}
```

- [ ] **Step 2: Run red. Step 3: Implement.**
- [ ] **Step 4: Run green; full suite; lint; `COREVIDEO_SHELL_TAB_SNAPSHOT`** of Audio > SHOW with a guest strip selected (button enabled) and in Zoom program mix (button dimmed). Attach both.
- [ ] **Step 5: Commit** `feat(mac-audio): guest lip-sync popover in the channel rack`.

### Task 6: Evidence that the trim moves real A/V skew

**Files:**
- Modify: `scripts/validate-av-clap.mjs` (add `--guest-av-offset-ms <n>`)

**Route:** implementer opus — a measurement run on a quiet Mac with a judgement call if the audio leg cannot be measured; reviewer sonnet — the script diff only (results reviewed by the controller).

**Interfaces:**
- Consumes: the wire command from Task 4's verified shape; the harness's fake participant `"101"`.
- Known limit (verified by reading): the harness subscribes participant 101 as `meeting-audio`, and `native/zoom-engine/fake/fake-engine.cpp` contains no per-participant audio path, while a **positive** offset delays only a guest's own PCM (`N/core/GuestAvSync.h`). So the spec's "+40 gives −40 ± 17" cannot be shown by this script as it stands. The **negative** (video) leg can.

- [ ] **Step 1: Add the flag.** After participant 101 is live, send `{type: "set-zoom-guest-av-sync-offset", payload: {participantId: "101", offsetMs: n}}`; fail if the reply's `setting.offsetMs !== n`. Print the offset beside the skew.
- [ ] **Step 2: Run** with `--build-dir native/build-metal`, once at 0 and once at `-40`. Expected: `skew(−40) − skew(0) = +40 ms ± 17 ms` (video minus audio; one frame at 60 fps).
- [ ] **Step 3: Audio leg.** Run at `+40`. If the skew moves by `−40 ± 17`, record it. If it does not move, record the audio leg as **unverified end to end** in the PR, cite `GuestAvSyncTest` (`native/tests/GuestAvSyncTest.cpp`) as the unit-level cover, and open a `backlog` issue "fake engine: per-participant clap audio" (a `native/zoom-engine` change, outside this plan).
- [ ] **Step 4: Owner step** (needs a live meeting): trim a real guest by ear; confirm the popover reads 0 after that guest leaves and rejoins.
- [ ] **Step 5: Commit** `test(av-clap): --guest-av-offset-ms; Mac guest lip-sync skew evidence`.

---

## PR C: audible audition (IO-7)

### Task 7: The "may this audition be heard" policy

**Files:**
- Create: `M/MediaAudition.swift`
- Modify: `M/MonitorOutputDevice.swift` (add `MonitorOutputDevices.defaultOutputUID() -> String?` reading `kAudioHardwarePropertyDefaultOutputDevice` then its UID)
- Test: `M/ShellTestsC16a.swift`

**Route:** implementer sonnet — a pure function with every case listed; reviewer opus — this rule is what keeps audition out of Program.

**Interfaces:**
- Consumes: `MonitorDevicePolicy.Resolution` (`deviceId` "" = system default, `deviceName`).
- Produces:
  - `struct AuditionAudibility: Equatable { let audible: Bool; let deviceUID: String?  /* nil = system default output */; let volume: Float; let reason: String?; let routeLabel: String }`
  - `enum AuditionPolicy { static func resolve(soundOn: Bool, assetName: String, assetOnProgram: Bool, monitor: MonitorDevicePolicy.Resolution, defaultOutputUID: String?, monitorVolume: Double, monitorFeedbackRisk: Bool, programInputDeviceUIDs: Set<String>) -> AuditionAudibility }`
- `monitorEnabled` is deliberately **not** a parameter (owner: audition plays when Monitor is off).

Rules, first match wins; every silent result has `audible == false`:
1. `!soundOn` → `reason nil`.
2. `assetOnProgram` → `"<name> is on Program; the monitor already carries it."`
3. `monitorFeedbackRisk` → `"Audition is silent: the monitor output is being captured into Program."`
4. Effective device UID = `monitor.deviceId`, or `defaultOutputUID` when that is empty. If it is in `programInputDeviceUIDs` → `"Audition is silent: <monitor.deviceName> is also the local audio source, so the sound would reach Program."`
5. Effective UID unknown (`monitor.deviceId` empty and `defaultOutputUID` nil) while `programInputDeviceUIDs` is non-empty → `"Audition is silent: the output device could not be confirmed while a local audio source is on."`
6. Otherwise audible: `deviceUID = monitor.deviceId.isEmpty ? nil : monitor.deviceId`, `volume = Float(min(max(monitorVolume, 0), 1))`.
`routeLabel` is always `"on <monitor.deviceName> (monitor)"`.

- [ ] **Step 1: Failing tests** (`c16a-audition/policy-*`; base case: `soundOn true`, asset "Sting" off Program, monitor `("motu-uid", "MOTU M2")`, default output `"builtin-uid"`, volume 0.7, no risk, no inputs)
  - `policy-audible-on-monitor-device`: `audible`, `deviceUID == "motu-uid"`, `volume == 0.7`, `reason == nil`, `routeLabel == "on MOTU M2 (monitor)"`.
  - `policy-system-default`: monitor `("", "System default output")` → `audible`, `deviceUID == nil`.
  - `policy-sound-off`: `soundOn false` → silent, `reason == nil`.
  - `policy-on-program`: silent, `reason == "Sting is on Program; the monitor already carries it."`
  - `policy-feedback-risk`: silent with rule 3's sentence.
  - `policy-monitor-is-source-device`: inputs `["motu-uid"]` → silent with rule 4's sentence naming "MOTU M2".
  - `policy-fallback-onto-source-device`: monitor `("", "System default output")` (the fallback after an unplug), default `"builtin-uid"`, inputs `["builtin-uid"]` → silent with rule 4's sentence naming "System default output".
  - `policy-unknown-default-fails-closed`: monitor `""`, default nil, inputs `["x"]` → silent with rule 5's sentence; with no inputs → audible.
  - `policy-volume-clamped`: volume 1.4 → `1.0`; −1 → `0`.
- [ ] **Step 2: Run red. Step 3: Implement. Step 4: Run green; full suite.**
- [ ] **Step 5: Commit** `feat(mac-media): audition audibility policy (monitor device, never into Program)`.

### Task 8: Audition engine and model wiring

**Files:**
- Modify: `M/MediaAudition.swift` (engine), `M/MediaPreviewPlayer.swift` (take the engine's player instead of creating a muted one; drop the two `isMuted = true` lines and the "muted" accessibility text), `M/AppModel.swift` (state and `refreshAudition()` call sites), `M/ShellApp.swift` (`MediaSelectedCard` passes the engine)
- Test: `M/ShellTestsC16a.swift`

**Route:** implementer sonnet — wiring a tested policy to one AVPlayer behind a fake; reviewer opus — an ordering mistake here is sound in the control room that also reaches Program.

**Interfaces:**
- Consumes: `AuditionPolicy.resolve`, `AuditionAudibility` (Task 7); `MonitorOutputDevices.defaultOutputUID()`; `monitorDeviceTarget()`.
- Produces:
  - `protocol AuditionOutput: AnyObject { var isMuted: Bool { get set }; var volume: Float { get set }; var audioOutputDeviceUniqueID: String? { get set }; func play(); func pause(); func seekToStart(); var positionSeconds: Double { get }; var durationSeconds: Double? { get } }` with `extension AVPlayer: AuditionOutput`.
  - `@MainActor final class MediaAuditionEngine: ObservableObject { init(makeOutput: @escaping (URL) -> AuditionOutput = { AVPlayer(url: $0) }); private(set) var output: AuditionOutput?; var avPlayer: AVPlayer? { get }; @Published private(set) var positionSeconds: Double; @Published private(set) var durationSeconds: Double?; var onEnded: (() -> Void)?; func update(url: URL?, playing: Bool, audibility: AuditionAudibility) }`
  - `AppModel`: `@Published var auditionSoundOn = true` (session state, not persisted), `let audition: MediaAuditionEngine`, `var auditionAudibility: AuditionAudibility`, `func refreshAudition()`, `func setAuditionSound(_ on: Bool)`, test seam `var defaultOutputUIDForTesting: (() -> String?)?`.

Rules the signatures do not determine:
- **Order inside `update`:** for a new URL, create the output and set `isMuted = true` before anything else. Then, when audible: set `audioOutputDeviceUniqueID`, `volume`, `isMuted = false`, then `play()`. When not audible: set `isMuted = true` **first**, then play or pause for the picture. `update` with nothing changed calls nothing.
- `auditionAudibility` passes `assetOnProgram: mediaAssetIsOnProgram(selectedAssetId)`, `monitor: monitorDeviceTarget()`, `programInputDeviceUIDs: localAudio.enabled && !localAudio.deviceId.isEmpty ? [localAudio.deviceId] : []` (the shell's audio input id is the Core Audio UID: the core resolves it against `kAudioDevicePropertyDeviceUID` in `N/modules/CoreAudioCaptureSourceAdapter.cpp`).
- `refreshAudition()` runs at the end of: `playMediaAsset`, `selectMediaAsset`, `setAuditionSound`, `setMonitor`, `applyMonitorOutputDevices`, `setLocalAudio`, the local half of a Take (after `promoteMediaSelectionAfterLocalTake`), and `applySnapshot` (after `applyMediaReadModels` and the `monitorFeedbackRisk` read). It sends nothing to the core.
- Leaving the Media tab while auditioning off Program stops the audition: `selectedMediaPlaying = false`, status `"<name> audition paused"`. At the end of the file (`onEnded`), off Program only: flag false, `seekToStart()`, status `"<name> audition ended"`.
- The picture keeps playing for a clip on Program exactly as today; only the sound rule changed.

- [ ] **Step 1: Failing tests** (a `FakeAuditionOutput` records an ordered call log such as `["mute:true", "device:motu-uid", "volume:0.7", "mute:false", "play"]`; the model is built with `MediaAuditionEngine(makeOutput: { _ in fake })`)
  - `c16a-audition/engine-audible-order`: `update(url, playing: true, audible on "motu-uid" at 0.7)` → the log above exactly.
  - `c16a-audition/engine-silent-mutes-before-play`: not audible → log `["mute:true", "play"]`; `isMuted` true throughout.
  - `c16a-audition/engine-idempotent`: the same `update` twice adds nothing to the log.
  - `c16a-audition/default-on-and-monitor-off`: `cueModel()`, `monitorEnabled == false`, `playMediaAsset("clip")` → `auditionAudibility.audible`, fake `isMuted == false`, status `"Auditioning Sting"`. `setAuditionSound(false)` → `isMuted == true` and the picture still plays (no `pause` logged).
  - `c16a-audition/take-to-program-mutes-first`: audition "clip" audibly; append the clip layer to Preview and run `mediaRunTake`; the first log entry after the Take is `"mute:true"`, `auditionAudibility.reason == "Sting is on Program; the monitor already carries it."`.
  - `c16a-audition/device-change-reroutes`: monitor choice "motu-uid" present, auditioning; `applyMonitorOutputDevices([])` (unplugged) with `defaultOutputUIDForTesting = { "builtin-uid" }` → fake `audioOutputDeviceUniqueID == nil`, still audible; then `setLocalAudio(enabled: true, device: AudioInputDevice(id: "builtin-uid", name: "Built-in"))` → `isMuted == true` with rule 4's sentence.
  - `c16a-audition/feedback-risk-snapshot-mutes`: auditioning; `applySnapshotForTesting` with the mix node carrying `monitorFeedbackRisk: true` (same node shape `applySnapshot` already reads) → `isMuted == true`.
  - `c16a-audition/leaving-tab-and-end-stop`: `selectedTab = .audio` → flag false, `"pause"` logged, status `"Sting audition paused"`; `audition.onEnded?()` while auditioning → flag false, `"seekToStart"` logged, status `"Sting audition ended"`.
  - Update `media-play/off-program-tap-is-local-audition`: its assertions stay; it must still pass with the engine in place.
- [ ] **Step 2: Run red. Step 3: Implement.**
- [ ] **Step 4: Run green; full suite.**
- [ ] **Step 5: Commit** `feat(mac-media): audition plays on the monitor device; muted the moment it could reach Program`.

### Task 9: Audition controls, audio player, Space

**Files:**
- Modify: `M/ShellApp.swift` (`MediaPane` action row and help text; `MediaSelectedCard` audio branch), `M/MediaAudition.swift` (`AuditionCopy`, `MediaKeys`), `M/TransportKeys.swift` (reuse `TransportHotkeyMonitor` for a second instance active on the Media tab), `M/AppModel.swift` (install/remove with `selectedTab`)
- Test: `M/ShellTestsC16a.swift`

**Route:** implementer sonnet — views and one pure key decision from a precise plan; reviewer sonnet — no on-air state.

**Interfaces:**
- Consumes: `AppModel.auditionAudibility`, `auditionSoundOn`, `setAuditionSound`, `audition` (Task 8); `MediaAsset.isAudioOnly` (Task 1); `TransportKeyEvent`, `TransportKeys.event(from:isStudioTab:firstResponder:)`.
- Produces:
  - `enum AuditionCopy { static func position(_ seconds: Double, duration: Double?) -> String  /* "0:07 / 1:32", or "0:07" when unknown */; static func soundToggleLabel(on: Bool) -> String  /* "Audition sound on" / "Audition sound off" */; static let help = "Pause or resume the clip on Program; off Program, audition it on the monitor output" }`
  - `enum MediaKeyDecision: Equatable { case ignore, swallow, toggleAudition }`; `enum MediaKeys { static func decide(_ event: TransportKeyEvent, isMediaTab: Bool, hasSelection: Bool) -> MediaKeyDecision }`: plain Space on the Media tab with a selection and no text-entry focus is `toggleAudition` (`swallow` on repeat); everything else `ignore`.

Layout (spec section 4): `[ Audition ]` then a speaker toggle (`speaker.wave.2.fill` / `speaker.slash.fill`, accessibility label from `soundToggleLabel`), then `auditionAudibility.routeLabel` in the secondary style, spacer, `Cue in Preview`. When `auditionAudibility.reason` is non-nil it is shown under the row in amber. For `isAudioOnly` assets `MediaSelectedCard` shows a compact player: the speaker glyph, the name, and `AuditionCopy.position(audition.positionSeconds, duration: audition.durationSeconds)`. `toggleAudition` calls `toggleSelectedMediaPlayback()`.

- [ ] **Step 1: Failing tests**
  - `c16a-audition/copy`: `position(7, duration: 92) == "0:07 / 1:32"`, `position(7, duration: nil) == "0:07"`, both toggle labels, and `help` contains `"monitor output"` and not `"muted"`.
  - `c16a-audition/space-key`: plain Space, Media tab, selection → `.toggleAudition`; repeat → `.swallow`; text-entry focus → `.ignore`; Cmd+Space → `.ignore`; Studio tab (`isMediaTab false`) → `.ignore`; no selection → `.ignore`; Return → `.ignore`.
  - `c16a-audition/space-monitor-lifecycle`: the Media key monitor `isInstalled` only while `selectedTab == .media` (same shape as `keys/monitor-lifecycle`).
- [ ] **Step 2: Run red. Step 3: Implement.**
- [ ] **Step 4: Run green; full suite; lint; `COREVIDEO_SHELL_TAB_SNAPSHOT`** of the Media tab with a clip selected, with an audio file selected, and with a silent reason showing. Attach all three.
- [ ] **Step 5: Commit** `feat(mac-media): audition sound toggle, monitor-device label, audio player, Space`.

### Task 10: Prove audition never reaches Program

**Files:**
- Modify: `M/ShellTestsC16a.swift` (wire test)
- Modify: `native/tests/MediaCoreCommandTest.cpp` (platform-neutral test beside `TwoMediaClipsBothSumThroughTheOneMediaStrip`; **Windows CI builds and runs it**)

**Route:** implementer sonnet — two tests with stated assertions; reviewer opus — native test code that is the "never reaches Program" proof. Hardware run (Step 4): opus on a quiet two-device Mac, results reviewed by the controller.

**Interfaces:**
- Consumes: `takeModel(FakeTakeCore())` and `core.bodies` (every batch the shell sent); native `SolidMediaFrameSource` (`reset()`, `audioPollCount`), `mediaFactoryOf`, `shellAudioMix`, `shellAudioStrip`, `shellMediaRouting`, `peakOfSamples`.
- Fact: an audition's only core traffic is the selection, `set-media-playback`, riding the scene batch (`selectMediaAsset` / `playMediaAsset` call `syncScenes()`); `MediaCore::setMediaPlayback` is selection only. The spec's "sends nothing to the core" is true of transports and routes, which is what these tests pin.

- [ ] **Step 1: Shell wire test** `c16a-audition/sends-no-transport-and-no-route`: on `takeModel(core)` with the bed and a clip in the bin and neither in any scene: `playMediaAsset("bed")`, `playMediaAsset("bed")`, `playMediaAsset("clip")`, `setAuditionSound(false)`, `setAuditionSound(true)`; `spin` 0.3 s. Across **every** command in `core.bodies`: none has `type == "set-media-transport"`; no `load-scene-graph` or `set-preview-scene` has a route or a `background` whose `mediaAssetId` is `"bed"` or `"clip"`; no command type other than those the same model sends for a plain `selectMediaAsset("clip")` appears (compare the sets of command types).
- [ ] **Step 2: Native test** `TEST(MediaCoreCommand, SelectingAMediaAssetAloneStartsNoTransportAndPutsNothingOnMaster)`: `SolidMediaFrameSource` factory; `load-scene-graph` with no media route; the shell console (`shellAudioMix({shellAudioStrip("media")})`, `shellMediaRouting()`); then `{"type": "set-media-playback", "mediaAssetId": "aud", "mediaAssetName": "Aud", "mediaAssetKind": "audio-bed", "mediaAssetPath": "/tmp/aud.wav"}`. Apply 60 empty batches. Assert: `SolidMediaFrameSource::audioPollCount == 0`; `peakOfSamples(programAudioTapPcm()) < 0.001f` and the `"stream"` bus tap likewise on every batch; the state's `mediaSources` has no row whose `mediaAssetId` is `"aud"`. Then add the same asset as a Program route and assert the master peak rises above `0.1` within 10 s (the control leg: the fixture can make sound, so the silence above means something).
- [ ] **Step 3: Run** both; the native one on the Mac build, and confirm it is not inside any Apple-only guard.
- [ ] **Step 4: Hardware evidence** (two output devices; a loopback device such as BlackHole as the **monitor** device, the built-in output as system default; no local audio source enabled). In the built app: record Program for 20 s while auditioning a 440 Hz file with sound on and Monitor **off**. Expected: `ffmpeg -af volumedetect` on the Program recording reports `mean_volume` at or below `-80 dB`; a simultaneous `ffmpeg -f avfoundation` capture of the loopback device is dominated by 440 Hz; nothing is heard on the built-in output. Then enable the local audio source on the loopback device: the audition goes silent with rule 4's sentence. Record results, hardware and macOS version in the PR. The spec's further proof "with system audio enabled (the shell is excluded from the tap)" belongs to C16b and is **not** claimed here.
- [ ] **Step 5: Commit** `test(media): audition never starts a transport and never reaches master`.

---

## Notes for the controller

- **Spec corrections found while verifying** (each is reflected above): a Program pixel test for beds already exists; the fader cannot silence a strip (±24 dB clamp), Mute does; the clap harness can show the video leg of the trim, not the audio leg; the bin has no existing "cued" indicator, so Task 2 adds a small badge; "audition sends nothing to the core" is true of transports and routes, the selection still rides the scene batch.
- **Owner call worth raising:** audition rule 4 is implemented as the spec states it (monitor device equals the local audio source's device → silent). An ordinary audio interface is one Core Audio device for both its microphone input and its headphone output, so an operator using one interface for both (the spec's own "MOTU M2" example) gets a silent audition with the reason shown. Narrowing the rule to loopback devices only is a product decision, not made here.
- Windows defects named in the spec (audition on the default output; lip sync on non-guest strips) are not filed by this plan: DECISIONS says to ask the owner first.
- `M/SceneCanvas.swift` (Task 2) is also in the C06 scene-builder lane; land Task 2 early or rebase onto C06, whichever merges first.
