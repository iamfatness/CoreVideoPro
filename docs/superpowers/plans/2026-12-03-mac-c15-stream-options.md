# Mac C15: Stream and Canvas Options — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** On the Mac, an operator can pick a platform preset, stream H.264 or H.265 at 24, 30 or 60 fps and 0.5 to 80 Mbps, send a stream smaller than the canvas without re-sizing Program, push HLS over https with the certificate checked, see how each destination is encoded and whether pictures are being turned away, and be warned when the settings are heavy for the machine.

**Architecture:** Most of the work is the Mac shell: pure policy types (options, presets, row builder, status line, advisory) with thin `AppModel` wiring and one Settings card. Independent stream size is a small shared-core wire field plus a scaled Metal encoder export and a sender change; Windows ignores it. HLS https is a patch to the pinned ffmpeg plus a pure argument policy. The core's fixed 60 Hz render grid is not changed by this plan, which is why the 50 fps canvas is held (see Lane F and Question 1).

**Tech Stack:** SwiftUI + AppKit (`mac-shell`, harness `COREVIDEO_SHELL_TESTS=1` on the release binary, not XCTest); C++/Objective-C++ core with GoogleTest `corevideo-native-tests` in `native/build-metal`; Metal; VideoToolbox; the bundled LGPL ffmpeg 8.1.3 (`scripts/build-macos-ffmpeg.sh`); Node scripts for stream evidence.

**Spec:** `.superpowers/sdd/parity-inventory/specs/C15-stream-options.md`. Owner decisions: `.superpowers/sdd/parity-inventory/DECISIONS.md` ("C15 stream options spec: APPROVED", decisions 1 and 7, Parity principle). Routing rubric: `ROUTING.md` in the same folder.

Verified read-only against `origin/main` 14afc30f (the spec was written against 8c80791d; every line number below was re-resolved at 14afc30f). `M/` = `mac-shell/Sources/CoreVideoProShell/`, `N/` = `native/src/`, `W/` = `native-shell/CoreVideoPro.WinUI/`.

## Global Constraints

- **Verify before building on a claim.** Every statement about existing code in this plan carries a file and line at 14afc30f, or is labelled **unverified**. An implementer re-checks the lines it depends on before writing; if the code differs, stop and report. A wrong fixture changes the architecture: every test fixture uses a value the product really produces (snapshot node names, capability states, reason codes), and where this plan could not read the real value the task's first step is to capture it from a running core.
- **Lanes, not a stack.** Tasks are grouped into lanes; each lane is its own worktree and its own PR against `main`. Nothing is stacked. Each lane has its **own new test file** with a unique name and its own case-list property; the only shared shell edit is appending one name to the case-list line at `M/ShellTests.swift:4136`. Lane A alone has one more permitted edit in that file (it removes a stale test, Task 3).
- **Mac shell verification, every shell task, before each commit:** `cd mac-shell && swift build -c release`, then `COREVIDEO_SHELL_TESTS=1 .build/release/CoreVideoProShell` (full suite; `COREVIDEO_SHELL_TESTS_FILTER=<prefix>` for the red/green loop), `COREVIDEO_SHELL_SELFCHECK=1 .build/release/CoreVideoProShell`, and `bash scripts/lint-mac-design.sh` from the repo root.
- **Native verification:** `cmake --build native/build-metal --target corevideo-native-tests && native/build-metal/corevideo-native-tests --gtest_filter=<one pattern>`. The runner is custom and takes **one** filter pattern (no colon lists). ctest labels `realtime` and `golden` are excluded on CI, so a test under those labels is not CI cover. A new `.mm` test is added where `tests/MetalEncoderExportTest.mm` is listed (`native/CMakeLists.txt:1219-1220`); where plain `.cpp` tests are listed is **unverified**, follow a neighbouring test.
- **Before every lane's PR:** `native/build-metal/corevideo-native-tests --gtest_filter=ContractParity.*`, `node contracts/generate.mjs --check`, `node scripts/stamp-version.mjs --check`.
- **Shared native code ships on Windows and cannot be compiled on the Mac.** Each such change is marked **SHARED** in its task, kept minimal, and states what Windows CI must prove. No task may merge a SHARED change until the Windows CI job on its PR is green.
- **On air is proven by pixels or decoded audio, never by counters.** A counter reading zero is a diagnostic. Each task says which evidence needs a quiet Mac (no other agent building, no Zoom, nothing playing; record hardware, macOS version, run length), real hardware, a live meeting or a real streaming endpoint. No task claims that evidence without it; missing evidence is written "unverified" in the PR.
- **No 60 fps delivery claim.** The 60 fps picker ships now, gated on the core's `gpu-direct-stream-encode` capability, default 30. Release notes and PR text say "60 fps can be selected", never "delivers 60 fps", until C1 (Program buffer) acceptance passes (owner decision).
- **Never lower quality, resolution or frame rate to pass a test, and never loosen a threshold.** A refused start stays refused with the core's sentence; the shell never rewrites it and never substitutes a lower setting silently. Where a setting is reduced by a rule (a preset above the canvas rate), the card says so in a sentence.
- **Never invent a source; a route with no source renders blank.** Evidence scenes use real test sources already in the harnesses.
- **Core rules (repo `CLAUDE.md` and `docs/reference`):** frame delivery is per frame; lock order is `coreMutex` first; a one-shot command is re-applied on every core generation; a new top-level `sessionState` node must be declared in `contracts/observation.schema.json` and regenerated with `contracts/generate.mjs`. This plan adds **no** top-level node (new evidence goes inside the existing `outputSenderSession.senders[]` rows) and no one-shot command (stream values ride `start-program-output`, which the shell already re-sends in full).
- **Operator-facing text is plain sentences.** Every new sentence is listed in "New operator sentences" at the end for the owner to read before merge. Copy ported from Windows stays verbatim with its source cited in a comment.
- **macOS minimum is 14.2 (owner).** `mac-shell/Package.swift` and `scripts/macos-ffmpeg.lock` (`MACOS_MIN=13.0`) still say 13; raising them belongs to C20. Do not depend on either value here.
- **Parity principle (owner):** match the capability; the workflow is Mac-native. Preset ids, labels and values, the wire fields, the bitrate clamp and the refusal sentences are identical to Windows; the layout is not.

### Code facts this plan stands on

1. **Rows are hard-coded.** `M/StreamDestinations.swift:145-184` sends `fps: 30`, `videoCodec: "h264"` on every row and `allowEnhancedRtmp: false` on RTMP. `M/AppModel.swift:4875-4877` applies `StreamEncoderSettings` to the RTMP and HLS rows only.
2. **The core never clamps a row's bitrate ceiling.** `N/core/MediaCore.cpp:249-250` reads it raw; `N/modules/RtmpOutputSenderAdapter.cpp:851` applies only a 0.5 floor. The 0.5 to 80 clamp exists for the stream profile (`MediaCore.cpp` `startProgramOutput`, from :2644) but an explicit row value wins (#606). The shell's clamp is therefore the only one. (Answers spec section 10.)
3. **H.265 over SRT and HLS needs no opt-in.** `RtmpOutputSenderAdapter.cpp:1651-1660`: SRT and HLS skip the RTMP compatibility check. (Answers spec section 10.)
4. **The capability is real.** `N/core/CoreStateCapture.cpp:275` publishes `profile.capabilityStates["gpu-direct-stream-encode"]` as `{state: "available", detail: "videotoolbox"}` or `{state: "omitted", detail: "no-platform-gpu-encoder" | "compositor-exports-no-encoder-texture"}`.
5. **Sender evidence is real.** In `outputSenderSession.senders[]` (`CoreStateCapture.cpp:829`): `framesPacerRejected` (:2967), `bitrateMbps`, and `encodePath` (:3004) as `{path: "gpu-direct" | "cpu-fallback", reason, codec: "h264" | "hevc" | "av1"}` or `null` before a start. Reason codes (`N/modules/GpuVideoEncoder.h:183-221`, sender): `gpu-direct`, `platform-unsupported`, `forced-off-by-env`, `no-hardware-encoder`, `no-free-encoder-session`, `no-encoder-texture`, `encoder-create-failed`. `coalescedFrames` is global, at `realtimeEvidence.videoOutput` (:1113; the parent path is **unverified**, read it before parsing).
6. **Refusals.** `RtmpOutputSenderAdapter.cpp:1662-1674` writes the admission sentence to the sender's `warning` and `lastError` and the code to `lastResultCode`. What the supervisor then publishes as `lifecycle.state` and `supervisor.reason` for a terminal code is **unverified**; Task 6 captures it.
7. **The stream stays frozen while live for destinations only.** `M/AppModel.swift:703-713` sets and clears `liveStreamDestinations`; bitrate and encoder settings are read live at :4876, so a Record toggle mid-stream re-sends changed values and restarts the encoder.
8. **GPU-direct sizes the encoder from the Program readback, not the encoder texture.** `RtmpOutputSenderAdapter.cpp:1365-1371` uses `videoWidth(frame)` (the `programFullBgra` or NV12 size). The Metal ring is built at the Program target size and filled with a same-size blit (`N/compositor/MetalCompositorAdapter.mm:1292-1339`). Destinations with the same width, height, fps and codec share one encoder (`N/modules/SharedGpuVideoEncoder.cpp:22`).
9. **HLS takes no TLS argument.** `N/modules/RtmpFfmpegArgs.h:190-196` returns before the `rtmps://` TLS block (:198-201); the POSIX sender already sets `tlsCaFile` to the system bundle (`RtmpOutputSenderAdapter.cpp:1585`). The pinned ffmpeg is unpacked at `scripts/build-macos-ffmpeg.sh:223`.
10. **The render loop is a fixed 60 Hz grid.** `N/core/AnchoredFrameDeadlineTracker.h:13` (`kFramesPerSecond = 60`) drives `N/rpc/JsonRpcServer.cpp:740`; `kProgramTickRate` (`GpuVideoEncoder.h:62`) is that constant and the VideoToolbox encoder stamps every picture at `tick / 60`. Canvas fps (`outputFps_`) labels the plan and the recording metadata; it does not change the render rate. A destination slower than 60 is decimated by `ProgramCadenceDecimator` (`N/modules/ProgramStreamClock.h:150-160`). **Consequence:** a "50 fps canvas" would render 60 pictures a second and a 50 fps stream would take five of every six. That is not a 50 fps show. See Lane F.
11. **Stale statements to remove:** `M/AppModel.swift:2859-2866`, `M/SettingsPane.swift:125-128`, the header of `M/OutputProfiles.swift:10-18`, the test at `M/ShellTests.swift:1195-1214` and its case at :3982, and the comment at `M/ProductionSettings.swift:92-97`.
12. **GPU-direct honours the H.264 profile and ignores B-frames.** The encoder config carries `h264Profile` and no B-frame field (`RtmpOutputSenderAdapter.cpp:2152-2160`). Only B-frames is labelled "software path only" (the spec said both).

## Lanes

| Lane | Tasks | PR | Files it owns | Order |
|---|---|---|---|---|
| **A options** | 1-5 | A | `M/StreamOptions.swift` (new), `M/StreamPresets.swift` (new), `M/OutputProfiles.swift`, `M/StreamDestinations.swift`, `M/ProductionSettings.swift`, `M/SettingsPane.swift`, `M/ShellPrefs.swift`, `M/StudioFooter.swift`, `M/AppModel.swift` (stream block), `M/ShellTestsC15Options.swift` (new) | Starts now |
| **B status** | 6 | B | `M/StreamDestinationLine.swift` (new), `M/StreamDestinationsView.swift`, `M/Diagnostics.swift`, `M/ShellTestsC15Status.swift` (new) | Starts now, parallel with A |
| **D HLS https** | 7-10 | D (7-9), D2 (10) | `scripts/build-macos-ffmpeg.sh`, `scripts/patches/` (new), `N/modules/HlsTlsPolicy.h` (new), `N/modules/RtmpFfmpegArgs.h`, `N/modules/RtmpOutputSenderAdapter.cpp`, `native/tests/HlsTlsPolicyTest.cpp` (new), `M/HlsTlsNotice.swift` + `M/ShellTestsC15Hls.swift` (new) | 7-9 start now. Task 10 edits `M/StreamDestinationsView.swift`: **after B merges** |
| **C stream size** | 11-15 | C (11-14), C2 (15) | `N/modules/StreamEncodeSizePolicy.h` (new), `N/modules/Interfaces.h`, `N/core/MediaCore.cpp`, `N/core/CoreStateCapture.cpp`, `N/compositor/MetalCompositorAdapter.mm`, `RtmpOutputSenderAdapter.cpp`, `RtmpFfmpegArgs.h`, two new native test files, `M/ShellTestsC15Size.swift` (new) | 11-14 touch `RtmpFfmpegArgs.h` and `RtmpOutputSenderAdapter.cpp`: **after D (7-9) merges**. Task 15 edits Lane A and B files: **after A, B and C merge** |
| **E advisory** | 16-17 | E (16), E2 (17) | `M/StreamAdvisory.swift` (new), `M/ShellTestsC15Advisory.swift` (new) | 16 starts now. Task 17 adds one line to `M/SettingsPane.swift`: **after A merges** |
| **F 50 fps** | 18 | none (a measurement) | none | Starts now; gates Question 1 |

`M/AppModel.swift` is edited by A (stream block near :2818-2866 and :4761-4887), by Task 10 (one read in the snapshot path) and by Task 17 (one computed property). They are far apart; rebase, do not stack.

## Review Focus

1. **A setting changed while streaming must not restart the stream.** With Record toggled mid-stream the full-state re-send must carry the values frozen at stream start. Test: Task 3 `c15-options/values-frozen-while-live`.
2. **The shell clamp is the only bitrate ceiling.** A hand-edited prefs file or a preset must never put more than 80 or less than 0.5 on a row. Tests: Task 1 `c15-options/bitrate-clamp`, Task 3 `c15-options/rows-carry-the-options`.
3. **Old prefs survive.** A prefs file with no `streamOptions`, or with a partial one, keeps every other saved value. Test: Task 1 `c15-options/prefs-old-and-partial`.
4. **Program is never re-sized or re-rated by a stream.** `streamOutputProfile` stays the canvas; the core's `outputProfile` is identical before and after a start with a smaller stream size. Tests: Task 3 `c15-options/profile-stays-the-canvas`, Task 11 `StreamEncodeSize.AStreamSizeNeverChangesTheProgramProfile`, Task 14 evidence.
5. **The Metal ring changes size while an encoder holds a surface.** No surface in use is rewritten or freed; the render thread never blocks. Test: Task 12 `MetalEncoderExportScale.AnExportSizeChangeRebuildsOffTheRenderThread`.
6. **Windows behaviour is byte-identical.** With no `width`/`height` on a row and no TLS bundle, every ffmpeg argument string and the encoder texture size are what they are today. Tests: Task 8 and Task 13 "unset is unchanged" cases, run by Windows CI.
7. **A zero is not a proof.** The footer's "lost 0" counts pacer refusals only; its help text says so, and no task cites it as delivery evidence.

---

## Lane A (PR A): stream options in the shell (IO-27, IO-28, IO-30, IO-26)

### Task 1: Stream options model, choices and bitrate clamp

**Files:**
- Create: `M/StreamOptions.swift`, `M/ShellTestsC15Options.swift` (case list `c15OptionsCases`, declared like `quickWinCases` at `M/ShellTestsQuickWins.swift:13`)
- Modify: `M/ProductionSettings.swift` (:77 range, :123-126 restore), `M/ShellPrefs.swift` (new optional field beside `streamEncoder` at :215 and its tolerant decode beside :305), `M/AppModel.swift` (:2845 `streamCodec`, :2859-2866 delete `supportedStreamCodecs` and its comment, add the capability read beside the `media-clip-playback` read at :5933), `M/ShellTests.swift` (:4136 append `+ c15OptionsCases`)

**Route:** implementer sonnet — pure Swift types from a precise plan; reviewer opus — it adds a persisted field and the rule that decides what an operator may pick.

**Interfaces:**
- Consumes: `profile.capabilityStates["gpu-direct-stream-encode"]` (fact 4).
- Produces:
  - `struct StreamOptions: Codable, Equatable { var codec = "h264"; var fps = 30; var allowEnhancedRtmp = false; var presetId = "custom"; init(...); init(from:) /* per key, a missing or unreadable key keeps its default, the MultiviewOverlays shape at M/ProductionSettings.swift:29-35 */; func sanitized(canvasFps: Int) -> StreamOptions }`
  - `struct StreamChoice<Value: Equatable>: Equatable { let value: Value; let label: String; let available: Bool; let reason: String? }`
  - `enum StreamOptionsPolicy { static let fpsValues = [24, 30, 60]; static func fpsChoices(canvasFps: Int, gpuDirect: Bool?) -> [StreamChoice<Int>]; static func codecChoices(gpuDirect: Bool?) -> [StreamChoice<String>]; static func showsEnhancedRtmp(codec: String, rtmpEnabled: Bool) -> Bool; static func enhancedRtmpHint(codec: String, rtmpEnabled: Bool, allowEnhancedRtmp: Bool) -> String? }`
  - `ProductionSettingsPolicy.streamBitrateRange: ClosedRange<Double> = 0.5...80`; `static func normalizedStreamBitrate(_ value: Double) -> Double` (clamp, one decimal, non-finite gives 6.0).
  - `AppModel`: `@Published var streamOptions = StreamOptions()`; `var streamCodec: String { streamOptions.codec }` replaces the stored property (its three readers at `M/ProductionSettings.swift:193,200` and `M/AppModel.swift:7042` keep compiling); `@Published private(set) var coreHasGpuDirectStreamEncode: Bool?` (nil before a core answers); `ShellPrefs.streamOptions: StreamOptions?`.

Rules the signatures do not determine:
- An fps choice is available when `fps <= canvasFps` and (`fps <= 30` or `gpuDirect == true`). 50 is not in `fpsValues` (Lane F).
- H.264 is always available. H.265 is available when `gpuDirect == true`. AV1 is listed and never available.
- `sanitized(canvasFps:)`: an fps outside `fpsValues` becomes 30; an fps above the canvas becomes the largest value not above it; a codec other than `h264`/`h265` becomes `h264`. The capability is **not** an input, so a saved H.265 or 60 survives a launch before the core has answered.
- A new field in a new struct, not new fields on `StreamEncoderSettings`: that struct uses synthesized decoding, so adding a non-optional key would discard every saved encoder setting on upgrade.

- [ ] **Step 1: Failing tests**

```swift
("c15-options/bitrate-clamp", testC15BitrateClamp),
("c15-options/choices", testC15Choices),
("c15-options/sanitize", testC15Sanitize),
("c15-options/prefs-old-and-partial", testC15Prefs),
("c15-options/capability-read", testC15CapabilityRead),

private static func testC15BitrateClamp() {
    typealias P = ProductionSettingsPolicy
    expect(P.streamBitrateRange == 0.5...80, "the Windows range")
    expectEqual(P.normalizedStreamBitrate(4.5), 4.5, "4.5 is reachable (Twitch 1080p30)")
    expectEqual(P.normalizedStreamBitrate(0.1), 0.5, "floor")
    expectEqual(P.normalizedStreamBitrate(500), 80, "ceiling")
    expectEqual(P.normalizedStreamBitrate(12.34), 12.3, "one decimal")
    expectEqual(P.normalizedStreamBitrate(.nan), 6.0, "non-finite falls back")
}

private static func testC15Choices() {
    typealias P = StreamOptionsPolicy
    func open(_ canvas: Int, _ gpu: Bool?) -> [Int] {
        P.fpsChoices(canvasFps: canvas, gpuDirect: gpu).filter(\.available).map(\.value)
    }
    expectEqual(P.fpsChoices(canvasFps: 60, gpuDirect: true).map(\.value), [24, 30, 60], "every value is always listed")
    expectEqual(open(60, true), [24, 30, 60], "60 Hz canvas with the hardware encoder")
    expectEqual(open(60, false), [24, 30], "no hardware encoder: nothing above 30")
    expectEqual(open(60, nil), [24, 30], "no core answer yet reads as not available")
    expectEqual(open(30, true), [24, 30], "never above the canvas")
    expectEqual(open(24, true), [24], "24 canvas")
    expectEqual(P.fpsChoices(canvasFps: 30, gpuDirect: true).last?.reason, "The canvas runs at 30 fps.", "canvas reason wins")
    expectEqual(P.fpsChoices(canvasFps: 60, gpuDirect: false).last?.reason,
                "60 fps streaming needs the hardware stream encoder, which this media core does not report.", "encoder reason")
    let codecs = P.codecChoices(gpuDirect: true)
    expectEqual(codecs.map(\.value), ["h264", "h265", "av1"], "codec order")
    expectEqual(codecs.map(\.available), [true, true, false], "AV1 is never offered")
    expectEqual(codecs[2].reason, "AV1 is not available on Apple Silicon.", "AV1 reason")
    expectEqual(P.codecChoices(gpuDirect: false)[1].reason,
                "H.265 streaming needs the hardware stream encoder, which this media core does not report.", "H.265 reason")
    expect(P.showsEnhancedRtmp(codec: "h265", rtmpEnabled: true), "shown for H.265 with RTMP on")
    expect(!P.showsEnhancedRtmp(codec: "h264", rtmpEnabled: true) && !P.showsEnhancedRtmp(codec: "h265", rtmpEnabled: false), "hidden otherwise")
    expectEqual(P.enhancedRtmpHint(codec: "h265", rtmpEnabled: true, allowEnhancedRtmp: false),
                "H.265 over RTMP needs Enhanced RTMP. Turn it on, or the RTMP destination will not start.", "hint")
    expectEqual(P.enhancedRtmpHint(codec: "h265", rtmpEnabled: true, allowEnhancedRtmp: true), nil, "no hint once on")
}

private static func testC15Sanitize() {
    expectEqual(StreamOptions(codec: "av1", fps: 50).sanitized(canvasFps: 60), StreamOptions(codec: "h264", fps: 30), "unpickable values fall back")
    expectEqual(StreamOptions(codec: "h265", fps: 60).sanitized(canvasFps: 30).fps, 30, "follows the canvas down")
    expectEqual(StreamOptions(fps: 30).sanitized(canvasFps: 24).fps, 24, "24 canvas")
    expectEqual(StreamOptions(codec: "h265", fps: 60, allowEnhancedRtmp: true).sanitized(canvasFps: 60),
                StreamOptions(codec: "h265", fps: 60, allowEnhancedRtmp: true), "a valid choice is untouched without a capability")
}

@MainActor private static func testC15Prefs() {
    let partial = try? JSONDecoder().decode(StreamOptions.self, from: Data(#"{"codec":"h265"}"#.utf8))
    expectEqual(partial, StreamOptions(codec: "h265"), "a partial object keeps the other defaults")
    let before = AppModel()
    before.streamEncoder = StreamEncoderSettings(audioBitrateKbps: 128, keyframeIntervalSeconds: 4, rateControl: "vbr", h264Profile: "main", bFrames: 0)
    before.streamBitrateMbps = 40
    var old = before.currentPrefs(); old.streamOptions = nil
    let upgraded = AppModel(); upgraded.applyRestoredPrefs(old)
    expectEqual(upgraded.streamOptions, StreamOptions(), "an older prefs file keeps the defaults")
    expectEqual(upgraded.streamEncoder, before.streamEncoder, "and loses nothing else")
    expectEqual(upgraded.streamBitrateMbps, 40, "40 Mbps is restored, not clamped to the old 20")
    before.streamOptions = StreamOptions(codec: "h265", fps: 60, allowEnhancedRtmp: true, presetId: "custom")
    let after = AppModel(); after.applyRestoredPrefs(before.currentPrefs())
    expectEqual(after.streamOptions, before.streamOptions, "round trip")
}

@MainActor private static func testC15CapabilityRead() {
    let model = AppModel()
    expect(model.coreHasGpuDirectStreamEncode == nil, "unknown before a core answers")
    model.applySnapshotForTesting(["profile": ["capabilityStates": ["gpu-direct-stream-encode": ["state": "available", "detail": "videotoolbox"]]]])
    expect(model.coreHasGpuDirectStreamEncode == true, "available")
    model.applySnapshotForTesting(["profile": ["capabilityStates": ["gpu-direct-stream-encode": ["state": "omitted", "detail": "no-platform-gpu-encoder"]]]])
    expect(model.coreHasGpuDirectStreamEncode == false, "omitted")
}
```

- [ ] **Step 2: Run red.** Filter `c15-options`. Expected: compile failure (`StreamOptions`).
- [ ] **Step 3: Implement** the types above; the restore at `M/ProductionSettings.swift:123-126` uses `normalizedStreamBitrate`; `restoreProductionSettings` applies `prefs.streamOptions?.sanitized(canvasFps:)` after the canvas fps is restored; `storeProductionSettings` writes it.
- [ ] **Step 4: Run green; full suite; self-check; lint.**
- [ ] **Step 5: Commit** `feat(mac-stream): stream options model, 0.5-80 Mbps, choices gated on the hardware encoder`.

### Task 2: Platform presets

**Files:**
- Create: `M/StreamPresets.swift`
- Test: `M/ShellTestsC15Options.swift`

**Route:** implementer sonnet — a port of `W/Services/StreamingProfileCatalog.cs` with its values as vectors; reviewer sonnet — a pure table and one function.

**Interfaces:**
- Consumes: `StreamOptions`, `StreamEncoderSettings`, `ProductionSettingsPolicy.normalizedStreamBitrate` (Task 1).
- Produces:
  - `struct StreamPreset: Equatable { let id, label, summary: String; let width, height, fps: Int; let codec: String; let bitrateMbps: Double; let audioKbps: Int; let keyframeSeconds: Double; let rateControl, h264Profile: String; let bFrames: Int }`
  - `enum StreamPresets { static let customId = "custom"; static let all: [StreamPreset]; static func find(_ id: String?) -> StreamPreset /* unknown gives custom */ }`
  - `struct StreamValues: Equatable { var options: StreamOptions; var encoder: StreamEncoderSettings; var bitrateMbps: Double }`
  - `enum StreamPresetPolicy { static func apply(_ preset: StreamPreset, to values: StreamValues, canvas: (width: Int, height: Int, fps: Int), gpuDirect: Bool?) -> (values: StreamValues, notes: [String]); static func displayedId(_ values: StreamValues, canvas: (width: Int, height: Int, fps: Int), gpuDirect: Bool?) -> String }`

Rules: the table is the Windows catalog, entry for entry (seven entries: Custom plus six), `label` and `summary` verbatim. `apply` takes no destination config, so it cannot touch a URL or key. Custom changes nothing but `presetId`. A preset sets `allowEnhancedRtmp = false` (all six are H.264). The fps is the preset's, lowered to the highest available choice from `StreamOptionsPolicy.fpsChoices`, with a note. Until Task 15 the size is not applied; a preset whose height differs from the canvas adds a size note. `displayedId` returns the stored `presetId` only while `apply(find(presetId))` would leave `values` unchanged; otherwise `"custom"` (this is how "Custom when any field below is edited" works without tracking edits).

- [ ] **Step 1: Failing tests**

```swift
("c15-options/preset-table", testC15PresetTable),
("c15-options/preset-apply", testC15PresetApply),

private static func testC15PresetTable() {
    expectEqual(StreamPresets.all.map(\.id), ["custom", "youtube-1080p60", "youtube-1080p30", "twitch-1080p60",
                                               "twitch-1080p30", "facebook-1080p30", "linkedin-720p30"], "the Windows seven, in order")
    expectEqual(StreamPresets.all.map(\.label), ["Custom RTMP / RTMPS", "YouTube 1080p60", "YouTube 1080p30", "Twitch 1080p60",
                                                  "Twitch 1080p30", "Facebook Live 1080p30", "LinkedIn Live 720p30"], "labels")
    func row(_ id: String) -> String {
        let p = StreamPresets.find(id)
        return "\(p.width)x\(p.height) \(p.fps) \(p.codec) \(p.bitrateMbps) \(p.audioKbps) \(p.keyframeSeconds) \(p.rateControl) \(p.h264Profile) \(p.bFrames)"
    }
    expectEqual(row("youtube-1080p60"), "1920x1080 60 h264 12.0 128 2.0 cbr high 2", "YouTube 60")
    expectEqual(row("youtube-1080p30"), "1920x1080 30 h264 10.0 128 2.0 cbr high 2", "YouTube 30")
    expectEqual(row("twitch-1080p60"), "1920x1080 60 h264 6.0 160 2.0 cbr high 2", "Twitch 60")
    expectEqual(row("twitch-1080p30"), "1920x1080 30 h264 4.5 160 2.0 cbr high 2", "Twitch 30")
    expectEqual(row("facebook-1080p30"), "1920x1080 30 h264 6.0 128 2.0 cbr high 2", "Facebook")
    expectEqual(row("linkedin-720p30"), "1280x720 30 h264 3.5 128 2.0 cbr baseline 0", "LinkedIn")
    expectEqual(StreamPresets.find("nope").id, "custom", "unknown id is Custom")
}

private static func testC15PresetApply() {
    let start = StreamValues(options: StreamOptions(codec: "h265", fps: 30, allowEnhancedRtmp: true),
                             encoder: StreamEncoderSettings(), bitrateMbps: 6)
    let hd60 = (width: 1920, height: 1080, fps: 60)
    let yt = StreamPresets.find("youtube-1080p60")
    let applied = StreamPresetPolicy.apply(yt, to: start, canvas: hd60, gpuDirect: true)
    expectEqual(applied.values.options, StreamOptions(codec: "h264", fps: 60, allowEnhancedRtmp: false, presetId: "youtube-1080p60"), "options")
    expectEqual(applied.values.bitrateMbps, 12, "bitrate")
    expectEqual(applied.values.encoder, StreamEncoderSettings(audioBitrateKbps: 128, keyframeIntervalSeconds: 2, rateControl: "cbr", h264Profile: "high", bFrames: 2), "encoder")
    expectEqual(applied.notes, [], "nothing reduced")
    expectEqual(StreamPresetPolicy.apply(yt, to: start, canvas: (1920, 1080, 30), gpuDirect: true).notes,
                ["YouTube 1080p60 asks for 60 fps. The canvas runs at 30 fps, so the stream is set to 30 fps."], "canvas note")
    let noGpu = StreamPresetPolicy.apply(yt, to: start, canvas: hd60, gpuDirect: false)
    expectEqual(noGpu.values.options.fps, 30, "no hardware encoder: 30")
    expectEqual(noGpu.notes, ["YouTube 1080p60 asks for 60 fps. This media core does not report the hardware stream encoder, so the stream is set to 30 fps."], "encoder note")
    expectEqual(StreamPresetPolicy.apply(StreamPresets.find("linkedin-720p30"), to: start, canvas: hd60, gpuDirect: true).notes,
                ["LinkedIn Live 720p30 asks for 720p. The stream is sent at the canvas size, 1080p."], "size note until stream size ships")
    let custom = StreamPresetPolicy.apply(StreamPresets.find("custom"), to: applied.values, canvas: hd60, gpuDirect: true)
    var expected = applied.values; expected.options.presetId = "custom"
    expectEqual(custom.values, expected, "Custom changes only the id")
    expectEqual(StreamPresetPolicy.displayedId(applied.values, canvas: hd60, gpuDirect: true), "youtube-1080p60", "still the preset")
    var edited = applied.values; edited.bitrateMbps = 11
    expectEqual(StreamPresetPolicy.displayedId(edited, canvas: hd60, gpuDirect: true), "custom", "an edit reads as Custom")
}
```

- [ ] **Step 2: Run red** (compile failure). **Step 3: Implement.** **Step 4: Run green; full suite.**
- [ ] **Step 5: Commit** `feat(mac-stream): the seven platform presets, identical to Windows`.

### Task 3: Put the options on the wire

**Files:**
- Modify: `M/StreamDestinations.swift` (:145-184), `M/AppModel.swift` (:703-713 freeze, :4790 refusal, :4868-4878 rows), `M/ShellTests.swift` (delete `testShellOffersOnlyEncodableCodecs` at :1195-1214 and its case at :3982; the rewritten test lives in the new file), `M/ShellTestsQuickWins.swift` (:492 message text only), `M/ShellTestsTier0.swift` (:187 message text only)
- Test: `M/ShellTestsC15Options.swift`

**Route:** implementer sonnet — a row builder and wiring with every field listed; reviewer opus — this is what a live stream is started with, and it adds on-air state that must stay frozen.

**Interfaces:**
- Consumes: `StreamValues` (Task 2), `StreamOptions`, `normalizedStreamBitrate`, `coreHasGpuDirectStreamEncode` (Task 1), `StreamEncoderSettings.apply(to:)` and `ownedKeys` (`M/OutputProfiles.swift:116-131`).
- Produces:
  - `StreamDestinationPolicy.destinationSettings(_ c: StreamDestinationsConfig, _ s: StreamDestinationSecrets, values: StreamValues) -> [JSONObject]`. The existing `destinationSettings(_:_:bitrateMbps:)` stays as a one-line forwarder with default options and encoder, so `M/ShellTestsStreaming.swift:111,140,151` pass unchanged.
  - `AppModel.currentStreamValues: StreamValues`; `private(set) var liveStreamValues: StreamValues?` set and cleared at the same two sites as `liveStreamDestinations` (:703, :708); `var activeStreamValues: StreamValues { liveStreamValues ?? currentStreamValues }`; `var streamChangesPending: Bool` (streaming and `liveStreamValues != currentStreamValues`).
  - `StreamDestinationPolicy.optionsRefusal(_ options: StreamOptions, gpuDirect: Bool?) -> String?`, folded into `streamStartRefusal` after the existing destination checks.

Row fields (identical to Windows; fact 1): every row carries `fps = options.fps`, `targetBitrateMbps = normalizedStreamBitrate(bitrate)`, `videoCodec = options.codec`, `encoderMode "auto"`. RTMP adds `allowEnhancedRtmp = options.allowEnhancedRtmp` and the encoder's owned keys; HLS adds the owned keys and no `allowEnhancedRtmp`; SRT carries neither. `streamOutputProfile()` (`M/ProductionSettings.swift:191`) is not changed: width, height and fps stay the canvas.

Refusal, not downgrade: `optionsRefusal` returns `"60 fps streaming needs the hardware stream encoder, which this media core does not report. Choose 30 fps or lower."` when `options.fps > 30 && gpuDirect != true`. H.265 without the capability or without Enhanced RTMP is **not** refused by the shell: the core refuses with its own sentence (`N/modules/StreamStartAdmission.h:72,89`) and the row shows it (Task 6).

- [ ] **Step 1: Failing tests**

```swift
("c15-options/rows-carry-the-options", testC15Rows),
("c15-options/profile-stays-the-canvas", testC15ProfileStaysCanvas),
("c15-options/sixty-refused-without-encoder", testC15SixtyRefused),
("c15-options/values-frozen-while-live", testC15Frozen),
("c15-options/codecs-offered-follow-the-core", testC15CodecsFollowCore),   // replaces encoder/no-unlicensed-codecs

@MainActor private static func c15StreamModel() -> AppModel {   // every destination valid, as testO1 at ShellTestsQuickWins.swift:470-478
    let model = AppModel()
    model.streamKey = "rtmp-key-1"
    model.streamDestinations.srtEnabled = true
    model.streamDestinations.srtHost = "receiver.example.com"
    model.streamDestinations.srtKeyLength = "16"
    model.srtPassphrase = "srt-passphrase-1"
    model.streamDestinations.hlsEnabled = true
    model.streamDestinations.hlsPlaylistUrl = "https://ingest.example.com/live/playlist.m3u8"
    model.applySnapshotForTesting(["profile": ["capabilityStates": ["gpu-direct-stream-encode": ["state": "available", "detail": "videotoolbox"]]]])
    return model
}

@MainActor private static func testC15Rows() {
    let model = c15StreamModel()
    model.streamOptions = StreamOptions(codec: "h265", fps: 60, allowEnhancedRtmp: true)
    model.streamBitrateMbps = 500                                  // a hand-edited value
    let rows = model.startProgramOutput(recording: false, streaming: true)["destinationSettings"] as? [JSONObject] ?? []
    func row(_ id: String) -> JSONObject { rows.first { $0["id"] as? String == id } ?? [:] }
    expectEqual(rows.map { $0["id"] as? String ?? "" }, ["rtmp", "srt", "hls"], "three rows")
    for id in ["rtmp", "srt", "hls"] {
        expectEqual(row(id)["fps"] as? Int, 60, "\(id) fps")
        expectEqual(row(id)["videoCodec"] as? String, "h265", "\(id) codec")
        expectEqual(row(id)["targetBitrateMbps"] as? Double, 80, "\(id) bitrate is clamped by the shell")
        expectEqual(row(id)["encoderMode"] as? String, "auto", "\(id) encoder mode")
    }
    expectEqual(row("rtmp")["allowEnhancedRtmp"] as? Bool, true, "RTMP carries the checkbox")
    expect(row("hls")["allowEnhancedRtmp"] == nil && row("srt")["allowEnhancedRtmp"] == nil, "only RTMP carries it")
    for key in StreamEncoderSettings.ownedKeys { expect(row("srt")[key] == nil, "the srt row carries no \(key), as on Windows") }
}

@MainActor private static func testC15ProfileStaysCanvas() {
    let model = c15StreamModel()
    model.canvasWidth = 3840; model.canvasHeight = 2160; model.canvasFps = 60
    model.streamOptions = StreamOptions(fps: 30)
    let command = model.startProgramOutput(recording: false, streaming: true)
    let profile = command["streamOutputProfile"] as? JSONObject ?? [:]
    expectEqual(profile["width"] as? Int, 3840, "Program width"); expectEqual(profile["height"] as? Int, 2160, "Program height")
    expectEqual(profile["fps"] as? Int, 60, "Program is never re-rated")
    expectEqual((command["destinationSettings"] as? [JSONObject])?.first?["fps"] as? Int, 30, "the row carries the stream rate")
}

@MainActor private static func testC15SixtyRefused() {
    expectEqual(StreamDestinationPolicy.optionsRefusal(StreamOptions(fps: 60), gpuDirect: false),
                "60 fps streaming needs the hardware stream encoder, which this media core does not report. Choose 30 fps or lower.", "refused")
    expectEqual(StreamDestinationPolicy.optionsRefusal(StreamOptions(fps: 60), gpuDirect: nil) != nil, true, "unknown is refused too")
    expectEqual(StreamDestinationPolicy.optionsRefusal(StreamOptions(fps: 60), gpuDirect: true), nil, "admitted")
    expectEqual(StreamDestinationPolicy.optionsRefusal(StreamOptions(codec: "h265", fps: 30), gpuDirect: false), nil, "H.265 is the core's refusal, not the shell's")
    let model = c15StreamModel(); model.streamOptions = StreamOptions(fps: 60)
    expect(model.streamStartRefusal == nil, "available: no refusal")
    model.applySnapshotForTesting(["profile": ["capabilityStates": ["gpu-direct-stream-encode": ["state": "omitted", "detail": "no-platform-gpu-encoder"]]]])
    expect(model.streamStartRefusal?.hasPrefix("60 fps streaming needs") == true, "omitted: refused before any command is sent")
}
```

`testC15Frozen`: start streaming through the same fake core the streaming suite uses (follow `M/ShellTestsStreaming.swift`; the helper name is **unverified**, read the file first) with bitrate 6 and fps 30; set `streamBitrateMbps = 20` and `streamOptions.fps = 60`; then `startProgramOutput(recording: true, streaming: true)`: the RTMP row still has `targetBitrateMbps == 6` and `fps == 30`, and `streamChangesPending == true`. Stop streaming: `liveStreamValues == nil`, `streamChangesPending == false`, and a fresh `startProgramOutput(recording: false, streaming: true)` carries 20 and 60.

`testC15CodecsFollowCore`: with the capability available `StreamOptionsPolicy.codecChoices(gpuDirect: model.coreHasGpuDirectStreamEncode).filter(\.available).map(\.value) == ["h264", "h265"]`; omitted gives `["h264"]`; AV1 is never available; `AppModel().streamOptions.codec == "h264"` (the default is always encodable).

- [ ] **Step 2: Run red.** Expected: compile failure, then `rows-carry-the-options` fails on `fps` 30.
- [ ] **Step 3: Implement.** Delete the stale test and its case line; reword the two old messages ("keeps the destination's 30 fps (plan D3)" becomes "the default stream rate is 30").
- [ ] **Step 4: Run green; full suite** (`ShellTestsStreaming`, `o1/*` and `tier0/*` must pass with only the two message edits).
- [ ] **Step 5: Commit** `feat(mac-stream): rows carry codec, fps, bitrate and Enhanced RTMP; values frozen while live`.

### Task 4: The Stream, Recording and Canvas cards

**Files:**
- Modify: `M/SettingsPane.swift` (:112-200: the "Outputs" card splits into "Stream" and "Recording"; delete the comment at :125-128 and the line at :138-140), `M/ProductionSettings.swift` (:92-104 `streamRecipeLabel` and its comment), `M/OutputProfiles.swift` (header :10-18 rewritten to the current truth), `M/StudioFooter.swift` (:471-474 recording line, :544-547 recipe call)
- Test: `M/ShellTestsC15Options.swift`

**Route:** implementer sonnet — views over tested models; reviewer sonnet — layout and copy, no on-air state.

**Interfaces:**
- Consumes: everything from Tasks 1-3.
- Produces:
  - `ProductionSettingsPolicy.streamRecipeLabel(bitrateMbps: Double, height: Int = 1080, encoder: StreamEncoderSettings = StreamEncoderSettings(), fps: Int = 30, codec: String = "h264") -> String`, giving `"1080p60 H.265 (VideoToolbox) · 12 Mbps CBR · AAC 128 kbps"`. The two existing callers' assertions (`ShellTestsQuickWins.swift:523`, `ShellTestsTier0.swift:159`) still hold.
  - `StreamOptionsPolicy.codecLabel(_ codec: String) -> String` (`"H.264"`, `"H.265"`, `"AV1"`), used by the recipe and by the recording line at `StudioFooter.swift:473`, which today prints H.264 for an H.265 recording.
  - `AppModel.applyStreamPreset(_ id: String)` (applies `StreamPresetPolicy.apply`, stores the notes in `@Published var streamPresetNotes: [String]`), `AppModel.setStreamFps(_:)`, `setStreamCodec(_:)`, `setStreamBitrate(_:)` (normalizes), and the canvas fps setter at `SettingsPane.swift:65-67` also re-sanitizes `streamOptions` and sets `streamPresetNotes` to the one-line canvas sentence when the stream rate moved.

Layout (spec section 4): **Stream** card rows in this order: Preset (pop-up; shows `displayedId`), Codec (segmented H.264 | H.265, then the AV1 reason as dimmed text), Frame rate (segmented; an unavailable value is dimmed with its reason as help), Size (text "Same as canvas" until Task 15), Bitrate (number field with a 0.5 stepper; commit normalizes; a slider is not used because 0.5 to 80 cannot land on 4.5), Enhanced RTMP (checkbox, shown only when `showsEnhancedRtmp`; the hint under it), an "Advanced" disclosure (audio kbps, keyframe, rate control, H.264 profile, B-frames labelled "B-frames (software path only)"), Encoder ("VideoToolbox (hardware)"). Under the card: each of `streamPresetNotes`, and "Applies when the stream next starts." while `streamChangesPending`. **Recording** card: the existing recording rows, unchanged. **Canvas** card: unchanged, FPS stays 60 | 30 | 24. Every control has an accessibility label. No new shortcut.

- [ ] **Step 1: Failing tests**

```swift
("c15-options/recipe-and-labels", testC15Recipe),
("c15-options/model-setters", testC15Setters),

private static func testC15Recipe() {
    let encoder = StreamEncoderSettings(audioBitrateKbps: 128)
    expectEqual(ProductionSettingsPolicy.streamRecipeLabel(bitrateMbps: 12, height: 1080, encoder: encoder, fps: 60, codec: "h265"),
                "1080p60 H.265 (VideoToolbox) \u{00B7} 12 Mbps CBR \u{00B7} AAC 128 kbps", "recipe from live values")
    expectEqual(ProductionSettingsPolicy.streamRecipeLabel(bitrateMbps: 4.5),
                "1080p30 H.264 (VideoToolbox) \u{00B7} 4.5 Mbps CBR \u{00B7} AAC 160 kbps", "defaults")
    expectEqual(StreamOptionsPolicy.codecLabel("h265"), "H.265", "label"); expectEqual(StreamOptionsPolicy.codecLabel("hevc"), "H.265", "core spelling")
}

@MainActor private static func testC15Setters() {
    let model = c15StreamModel()
    model.applyStreamPreset("youtube-1080p60")
    expectEqual(model.streamOptions.fps, 60, "preset fps"); expectEqual(model.streamBitrateMbps, 12, "preset bitrate")
    expectEqual(model.streamEncoder.audioBitrateKbps, 128, "preset audio")
    expectEqual(StreamPresetPolicy.displayedId(model.currentStreamValues, canvas: (model.canvasWidth, model.canvasHeight, model.canvasFps),
                                               gpuDirect: model.coreHasGpuDirectStreamEncode), "youtube-1080p60", "shown")
    model.setStreamBitrate(123.456)
    expectEqual(model.streamBitrateMbps, 80, "the field cannot leave the range")
    model.canvasFps = 30; model.applyOutputProfile(); model.canvasFpsChanged()
    expectEqual(model.streamOptions.fps, 30, "the stream rate follows the canvas down")
    expectEqual(model.streamPresetNotes, ["The stream frame rate changed to 30 fps to match the canvas."], "and says so")
}
```

(`canvasFpsChanged()` is the name this plan gives the setter hook; the picker's `set` closure calls it after `applyOutputProfile()`.)

- [ ] **Step 2: Run red. Step 3: Implement.**
- [ ] **Step 4: Run green; full suite; self-check; lint.** Capture `COREVIDEO_SHELL_TAB_SNAPSHOT` of Settings with (a) defaults, (b) H.265 with RTMP on and Enhanced RTMP off, (c) a preset note showing, and of the footer Stream flyout. Attach all four to the PR.
- [ ] **Step 5: Commit** `feat(mac-settings): Stream card with preset, codec, frame rate and bitrate; Recording card split out`.

### Task 5: Stream evidence for the combinations the shell now offers

**Files:**
- Modify: `scripts/validate-gpu-encode.mjs` only if `--fps 24` is rejected today (the header documents `--fps 30|60`; whether 24 is refused is **unverified**)

**Route:** implementer opus — measurement runs on a quiet Mac with a judgement call when a leg fails; reviewer none (results reviewed by the controller; a script diff, if any, gets a sonnet review).

**Interfaces:**
- Consumes: `node scripts/validate-gpu-encode.mjs --build-dir native/build-metal --seconds 30 --fps <n> --codec <h264|hevc> --sink-protocol <rtmp|srt|hls> --bitrate <mbps> [--check-bitrate]` (flags verified in the script header at 14afc30f).

- [ ] **Step 1: Run the matrix on a quiet Mac:** H.264 and H.265, at 24, 30 and 60, over RTMP, SRT and HLS (18 runs), 30 s each at 12 Mbps. Then `--check-bitrate` at `--bitrate 40` and `--bitrate 80` for H.264 and H.265 over SRT at 60.
- [ ] **Step 2: Pass criteria per run, from the decoded stream and the snapshot:** decoded codec is the one asked for; decoded size is the canvas; the received frame count is the script's own gate (do not edit it); bitrate within the script's tolerance on the `--check-bitrate` legs; `encodePath.path == "gpu-direct"`; `framesPacerRejected == 0`. Whether the local RTMP sink accepts H.265 over Enhanced RTMP is **unverified**; if it does not, record that leg as "not measurable locally" and leave it to Step 4.
- [ ] **Step 3: Record** every result, the hardware, macOS version and run length in the PR. A failing leg is reported as failing; it is not retried until green and no gate is changed. A failing 60 fps leg does not block this PR (the picker ships without a delivery claim) but is filed as a `backlog` issue with the numbers.
- [ ] **Step 4: Needs a real endpoint (owner):** one H.265 stream over Enhanced RTMP to a real YouTube or Twitch ingest from the built app, confirming the platform shows the stream. Until done, the PR says "H.265 over Enhanced RTMP to a real platform: unverified".
- [ ] **Step 5: Commit** (only if the script changed) `test(gpu-encode): accept --fps 24`.

---

## Lane B (PR B): per-destination encode status

### Task 6: Show how each destination is encoded

**Files:**
- Create: `M/StreamDestinationLine.swift`, `M/ShellTestsC15Status.swift` (case list `c15StatusCases`)
- Modify: `M/StreamDestinationsView.swift` (`row(_:)` from :54: one line under the status), `M/Diagnostics.swift` (sender loop from :1382: three items), `M/ShellTests.swift` (:4136 append `+ c15StatusCases`)

**Route:** implementer sonnet — a pure projection of fields the core already publishes; reviewer opus — the operator reads this line on air, and a wrong word here hides a failing stream.

**Interfaces:**
- Consumes: `outputSenderSession.senders[]` (fact 5); `DestinationStatusProjection.sender(_:in:)` (`M/StreamDestinations.swift:275`); `DestinationTone`.
- Produces:
  - `struct StreamDestinationLine: Equatable { let text: String; let tone: DestinationTone; let help: String }`
  - `enum StreamDestinationLinePolicy { static func line(_ sender: JSONObject?) -> StreamDestinationLine?; static func pathWords(path: String, reason: String) -> String; static let lostHelp: String }`

Rules: no sender, or `encodePath` null or absent, gives nil (nothing is shown before a start: absent means unknown, never healthy). Text is `"<codec> · <path words> · <bitrate> Mbps · lost <n>"` with the codec from `encodePath.codec` (`h264` "H.264", `hevc` "H.265", `av1` "AV1"), the bitrate from the sender's `bitrateMbps` to one decimal, and `n` from `framesPacerRejected`. Path words: `gpu-direct` is `"hardware"`; `cpu-fallback` is `"software fallback (<why>)"` with `no-free-encoder-session` "no free encoder", `no-hardware-encoder` "no hardware encoder", `no-encoder-texture` "no encoder picture", `encoder-create-failed` "the encoder did not start", `forced-off-by-env` "turned off for testing", `platform-unsupported` "not supported here"; an unknown code is shown as it is. Tone: warn when the path is `cpu-fallback` or `n > 0`, else neutral. Size and frame rate are **not** on this line yet: the core does not publish them per sender (Task 13 adds them, Task 15 shows them). The line never reads the shell's own settings, which may have changed since the start.

Diagnostics adds, per sender: "  encode path" (`path` and `reason`), "  pacer refused" (`framesPacerRejected`, warn when above 0), and once, outside the loop, "video-out coalesced" (`coalescedFrames`; read its real parent path at `N/core/CoreStateCapture.cpp:1113` first, fact 5).

- [ ] **Step 1: Capture the real fixtures.** Run the Mac core once through `scripts/validate-gpu-encode.mjs --build-dir native/build-metal --keep` for (a) an H.264 stream, (b) the same with `--force-raw`, and (c) an H.265 RTMP start with Enhanced RTMP off (a refused start; if the script cannot ask for that, send the `start-program-output` by hand over the core's stdin). Save one `outputSenderSession.senders[]` row from each into the test file as literals, with the command that produced it in a comment. These three rows are the fixtures; do not hand-write them.
- [ ] **Step 2: Failing tests**

```swift
("c15-status/hardware-line", testC15HardwareLine),          // fixture (a): "H.264 · hardware · 6.0 Mbps · lost 0", tone .neutral
("c15-status/fallback-line", testC15FallbackLine),          // fixture (b): text contains "software fallback (turned off for testing)", tone .warn
("c15-status/lost-warns", testC15LostWarns),                // fixture (a) with framesPacerRejected 14: ends "lost 14", tone .warn
("c15-status/nothing-before-a-start", testC15NoLine),       // nil sender, and a row whose encodePath is NSNull: nil
("c15-status/path-words", testC15PathWords),                // every code listed above, and "mystery-code" passes through
("c15-status/refusal-is-the-cores-sentence", testC15Refusal),
```

`testC15Refusal` uses fixture (c): `DestinationStatusProjection.project(fixtureC, desired: true).detail` must contain exactly `"H.265 over RTMP needs Enhanced RTMP; enable it in Stream settings or choose H.264."` (`N/modules/StreamStartAdmission.h:72`). If it does not on today's code, the projection is fixed in this task so the detail prefers the sender's `lastError` over the supervisor's reason for a refused start, and the test is the proof. (This lane then also edits `M/StreamDestinations.swift` :210-272, a Lane A file: tell the controller, and rebase onto A if A merged first.)

- [ ] **Step 3: Run red. Step 4: Implement** the policy, the row line (mono 10, secondary colour, `.help(line.help)`, accessibility label "<name> encoding: <text>") and the Diagnostics items.
- [ ] **Step 5: Run green; full suite; self-check; lint; `COREVIDEO_SHELL_TAB_SNAPSHOT`** of the footer Stream flyout and Diagnostics with a live sender fixture. Attach both.
- [ ] **Step 6: Commit** `feat(mac-stream): each destination shows codec, encode path, bitrate and pacer losses`.

---

## Lane D (PR D, then D2): HLS over https with the certificate checked (IO-24)

### Task 7: Patch the pinned ffmpeg so the HLS muxer forwards TLS options

**Files:**
- Create: `scripts/patches/ffmpeg-8.1.3-hlsenc-tls-options.patch`
- Modify: `scripts/build-macos-ffmpeg.sh` (apply after the unpack at :223; audit from :45; `--source-bundle` from about :147; the provenance block from about :243), `scripts/macos-ffmpeg.lock` (add `FFMPEG_PATCH_SHA256`)

**Route:** implementer opus — security-sensitive (certificate checking) and a change to a licensed, published source bundle; reviewer opus, plus a fable pass before release.

**Interfaces:**
- Produces: a bundled `ffmpeg` whose `-h muxer=hls` lists `tls_verify` and `ca_file`, and which passes both to the http/tls protocol for the playlist and every segment.

Design: in `libavformat/hlsenc.c` add two muxer options to `HLSContext` and its option table (`tls_verify` int, default -1 meaning "not set"; `ca_file` string) and forward each, when set, in `set_http_options` beside `user_agent`/`headers`. The outcomes doc places `set_http_options` at line 333 and lists what it forwards (`docs/superpowers/plans/2026-11-22-mac-outputs-ingest-browser-phase4-outcomes.md:130-132`); the exact source text is **unverified** here (the tarball was not unpacked). Write the patch against the SHA-pinned tarball, not from memory.

- [ ] **Step 1: Write the failing audit first.** In `audit()`: `ffmpeg -hide_banner -h muxer=hls` must contain `tls_verify` and `ca_file`; otherwise print `audit: hls muxer cannot verify https (missing tls_verify/ca_file)` and fail. Run `scripts/build-macos-ffmpeg.sh --audit <the cached binary>`: expected to fail with that line.
- [ ] **Step 2: Write the patch; apply it in the build** with `patch -p1 --forward` right after the unpack, after checking the patch file's SHA-256 against the lock. A patch that does not apply cleanly stops the build.
- [ ] **Step 3: Keep the licence story true.** `--source-bundle` copies the patch file and lists it in `SHA256SUMS`; the provenance text names the patch and says the binary is built from the patched source. (The LGPL corresponding source must include the modification.)
- [ ] **Step 4: Build and audit.** `scripts/build-macos-ffmpeg.sh` (the lock change forces a rebuild); the audit passes; the existing audit checks (arm64, LGPL, system libraries only, pinned OpenSSL) still pass.
- [ ] **Step 5: Commit** `build(mac-ffmpeg): hlsenc forwards tls_verify and ca_file (patch pinned, shipped in the source bundle)`.

### Task 8: Ask for verification on https HLS and say whether it is in force

**Files:**
- Create: `N/modules/HlsTlsPolicy.h`, `native/tests/HlsTlsPolicyTest.cpp`
- Modify: `N/modules/RtmpFfmpegArgs.h` (the HLS branch at :190-196), `N/modules/RtmpOutputSenderAdapter.cpp` (runtime probe near :855-859; the sender record), `N/modules/Interfaces.h` (`OutputSender`: one optional string), `N/core/CoreStateCapture.cpp` (emit it beside `encodePath` at :3004)

**Route:** implementer opus — **SHARED** native code, and security-sensitive; reviewer opus, plus a fable pass before release.

**Interfaces:**
- Produces:
  - `enum class HlsTlsVerification { NotApplicable, Verified, Unverified };`
  - `[[nodiscard]] inline HlsTlsVerification hlsTlsVerification(const std::string& endpoint, const std::string& tlsCaFile, bool muxerForwardsTlsOptions);` — `NotApplicable` unless the endpoint starts with `https://`; `Verified` only when the bundle path is non-empty **and** the muxer forwards the options.
  - `[[nodiscard]] inline bool hlsMuxerForwardsTlsOptions(const std::string& muxerHelpText);` — true when the text contains both `tls_verify` and `ca_file`.
  - `RtmpFfmpegArgsConfig::hlsTlsVerify` (bool, default false). When true the HLS branch emits ` -tls_verify 1 -ca_file <quoted bundle>` before `-f hls`.
  - Snapshot: `outputSenderSession.senders[].tlsVerification` = `"verified"` or `"unverified"`, present only for an https HLS sender (inside an existing node: no schema change).

Rules: the muxer help text is read **once per ffmpeg executable** in the runtime probe, which already runs only when the binary directory changes (`RtmpOutputSenderAdapter.cpp:855-859`), never per frame. With an unpatched ffmpeg the arguments are not sent and the sender reports `"unverified"`; the stream still starts (owner decision: warn meanwhile). Nothing here refuses a start.

**SHARED, Windows:** the Windows sender never sets `tlsCaFile` (`RtmpOutputSenderAdapter.cpp:1582-1586` is `#if !defined(_WIN32)`), so `hlsTlsVerify` stays false and every Windows argument string is unchanged; an https HLS sender on Windows now publishes `tlsVerification: "unverified"`, which the Windows shell does not read. **Windows CI must prove:** the build; `HlsTlsPolicy.*`; `HlsFfmpegArgs.*` and `RtmpFfmpegArgs.*` unchanged and green.

- [ ] **Step 1: Failing tests** in `native/tests/HlsTlsPolicyTest.cpp` (platform-neutral, no Apple guard):
  - `TEST(HlsTlsPolicy, OnlyHttpsWithABundleAndAPatchedMuxerIsVerified)`: `("https://o.example/live/p.m3u8", "/etc/ssl/cert.pem", true)` is `Verified`; the same with `false` is `Unverified`; with an empty bundle is `Unverified`; `"http://o.example/live/p.m3u8"` is `NotApplicable` in every combination.
  - `TEST(HlsTlsPolicy, MuxerHelpTextNeedsBothOptions)`: text with both names is true; with only `ca_file` false; empty false.
  - `TEST(HlsTlsPolicy, VerifiedHlsArgumentsCarryBothOptionsBeforeTheMuxer)`: build arguments for an https HLS config with `hlsTlsVerify = true` and `tlsCaFile = "/etc/ssl/cert.pem"`; the string contains ` -tls_verify 1 -ca_file ` followed by the bundle, and that text comes before ` -f hls `.
  - `TEST(HlsTlsPolicy, UnsetIsByteIdenticalToToday)`: the same config with `hlsTlsVerify = false` equals the string built at 14afc30f (paste today's output of the builder as the expected literal). This is the Windows guarantee.
- [ ] **Step 2: Run red** (`--gtest_filter=HlsTlsPolicy.*`). **Step 3: Implement.**
- [ ] **Step 4: Run green**, then `--gtest_filter=HlsFfmpegArgs.*`, `--gtest_filter=RtmpFfmpegArgs.*`, `--gtest_filter=ContractParity.*`, `node contracts/generate.mjs --check`.
- [ ] **Step 5: Commit** `feat(hls): verify the https certificate when the muxer can; publish verified or unverified`.

### Task 9: Prove a bad certificate is refused and a good one uploads

**Files:**
- Modify: `scripts/validate-hls-output.mjs` (add `--https-untrusted`)

**Route:** implementer opus — a security proof with a real negative control; reviewer opus.

- [ ] **Step 1: Binary level (both directions, no core).** Start a local https origin whose certificate chains to a throwaway CA made for the run (`openssl req -x509`, as in the Phase 4 spike). With the **patched** ffmpeg: `-tls_verify 1 -ca_file /etc/ssl/cert.pem` to that origin must fail with a certificate error and upload nothing; `-tls_verify 1 -ca_file <throwaway CA>` must upload a playlist and segments. This shows the patch forwards both options.
- [ ] **Step 2: Through the core (the refusal).** `--https-untrusted`: the script serves the same origin and starts the product's HLS sender at it. Pass: zero PUTs received in 24 s, the sender's `tlsVerification` is `"verified"`, and its `lastError` names a certificate failure. Run with `COREVIDEO_NATIVE_BUILD_DIR=native/build-metal` and the patched ffmpeg as the sender's `ffmpegBinDirectory`.
- [ ] **Step 3: Control.** The existing `node scripts/validate-hls-output.mjs --seconds 24` (plain http) still passes and decodes.
- [ ] **Step 4: Needs a real endpoint (owner or a real https HLS origin with a publicly trusted certificate):** one upload through the core with `tlsVerification: "verified"` and segments received. No local server can stand in for this, because the product trusts only the system bundle and this plan adds no way to override it. Until done the PR says "valid-certificate upload through the core: unverified".
- [ ] **Step 5: Open a `backlog` issue for Windows** ("HLS over https is not certificate-checked on Windows": the same muxer defect; whether Windows' ffmpeg verifies by default is unverified). The spec approved filing it.
- [ ] **Step 6: Commit** `test(hls): an untrusted https origin receives nothing`.

### Task 10: The HLS row says when the certificate is not checked

**Files:**
- Create: `M/HlsTlsNotice.swift`, `M/ShellTestsC15Hls.swift` (case list `c15HlsCases`)
- Modify: `M/StreamDestinationsView.swift` (`row(_:)`: one line for `id == "hls"`), `M/ShellTests.swift` (:4136 append `+ c15HlsCases`)

**Order:** after Lane B merges (same view file) and after Tasks 7-8 merge (the field must exist).

**Route:** implementer sonnet — one pure function and one line of view; reviewer opus — a security warning the operator relies on.

**Interfaces:**
- Consumes: `outputSenderSession.senders[].tlsVerification` (Task 8).
- Produces: `enum HlsTlsNotice { static func notice(playlistUrl: String, sender: JSONObject?) -> String? }`.

Rules: a non-https URL gives nil. An https URL with a sender reporting `"verified"` gives nil. An https URL with `"unverified"`, **or with no sender yet**, gives `"This HLS address uses https, but the server's certificate is not checked on this Mac."` (before a start the shell cannot know, so it warns; it never says "checked" without the core saying so).

- [ ] **Step 1: Failing tests** `c15-hls/notice`: `("http://o/p.m3u8", nil)` is nil; `("https://o/p.m3u8", nil)` is the sentence; with a sender row `["destination": "hls", "tlsVerification": "unverified"]` the sentence; with `"verified"` nil. The two sender rows are copied from a real snapshot taken in Task 9, not hand-written.
- [ ] **Step 2: Run red. Step 3: Implement** (amber, wrapped, under the HLS row). **Step 4: Run green; full suite; self-check; lint; tab snapshot** of the Stream flyout with an https HLS row.
- [ ] **Step 5: Commit** `feat(mac-stream): warn when an https HLS certificate is not checked`.

---

## Lane C (PR C, then C2): a real independent stream size (IO-29)

Owner decision: build a real one, core and Metal, Windows follows. The stream may be smaller than or equal to the canvas, never larger. Program, the recording, NDI and the virtual camera keep the canvas size. **Order:** Tasks 11-14 start after Lane D's Tasks 7-9 merge (shared files).

### Task 11: Wire field, size policy and render-plan field

**Files:**
- Create: `N/modules/StreamEncodeSizePolicy.h`, `native/tests/StreamEncodeSizeTest.cpp`
- Modify: `N/modules/Interfaces.h` (`OutputDestinationSettings` at :1142: `int width = 0; int height = 0;`; `CompositorRenderPlan` beside `encoderTextureExport` at :678: `int encoderExportWidth = 0; int encoderExportHeight = 0;`), `N/core/MediaCore.cpp` (`readOutputDestinationSettings` at :219; the plan at :6334)

**Route:** implementer opus — **SHARED** native code on the path that feeds every stream; reviewer opus.

**Interfaces:**
- Produces:
  - Wire: optional `width` and `height` on a `destinationSettings` row. Absent or 0 means "the Program size".
  - `struct StreamEncodeSize { int width = 0; int height = 0; bool followsProgram = true; std::string warning; };`
  - `[[nodiscard]] inline StreamEncodeSize resolveStreamEncodeSize(int programWidth, int programHeight, const std::vector<OutputDestinationSettings>& rows);`
  - `CompositorRenderPlan::encoderExportWidth/Height` (0 = the Program target size).

Rules: only rows that are stream destinations (`rtmp`, `srt`, `hls`, by the same test as `MediaCore.cpp:6334`) are read; the NDI row is ignored. The first stream row with both values above 0 sets the size. It is forced even (round down) and must be at least 320x180. A size wider or taller than Program is **not** scaled up: the result follows Program and `warning` is `"Stream size <w>x<h> is larger than the canvas; the stream is sent at the canvas size."`. A later stream row asking for a different size keeps the first and sets `warning` to `"Stream destinations ask for different sizes; all are sent at <w>x<h>."` (one encoder export per core). The resolved size is computed in `startProgramOutput` under `coreMutex` and copied to the plan on the render tick, which already holds `coreMutex`; no new lock. Warnings go to the existing `sceneValidationWarnings_`-style deduped path or `outputSenderSession.warnings` (which exists: `M/Diagnostics.swift:1410` reads it; the core site that fills it is **unverified**, find it first).

**SHARED, Windows:** the Windows shell sends no `width`/`height` on a row, so the policy returns "follows Program" and both plan fields stay 0. The D3D11 compositor does not read them (it is not edited). **Windows CI must prove:** the build; `StreamEncodeSize.*`; `MediaCoreCommand.*` unchanged.

- [ ] **Step 1: Failing tests** (`native/tests/StreamEncodeSizeTest.cpp`, no platform guard)
  - `TEST(StreamEncodeSize, NoSizeOnAnyRowFollowsProgram)`: rows `rtmp` and `srt` with 0x0 on a 3840x2160 Program: `followsProgram`, 0x0, no warning.
  - `TEST(StreamEncodeSize, ASmallerSizeIsUsedExactly)`: `rtmp` 1920x1080 on 3840x2160: 1920x1080, not following, no warning. 1280x720 on 1920x1080 likewise.
  - `TEST(StreamEncodeSize, EqualToProgramFollowsProgram)`: 1920x1080 on 1920x1080: `followsProgram` (the unscaled path, byte for byte).
  - `TEST(StreamEncodeSize, LargerThanProgramIsNeverScaledUp)`: 2560x1440 on 1920x1080: follows Program with the first warning sentence exactly.
  - `TEST(StreamEncodeSize, DisagreeingRowsKeepTheFirstAndSaySo)`: `rtmp` 1920x1080 and `srt` 1280x720 on 3840x2160: 1920x1080 with the second sentence exactly.
  - `TEST(StreamEncodeSize, OddAndTinySizesAreMadeLegal)`: 1281x721 gives 1280x720; 100x100 follows Program.
  - `TEST(StreamEncodeSize, TheNdiRowIsIgnored)`: an `ndi` row with 1280x720 alone: follows Program.
  - `TEST(StreamEncodeSize, AStreamSizeNeverChangesTheProgramProfile)`: through `MediaCore` (the stub-module harness `MediaCoreCommandTest.cpp` uses): `set-output-profile` 3840x2160@60, then `start-program-output` with `streamOutputProfile` 3840x2160@60 and an `rtmp` row carrying `width 1920, height 1080`: the state's `outputProfile` is 3840x2160 before and after, and the next render plan has `encoderExportWidth == 1920`, `encoderExportHeight == 1080`, `width == 3840`, `height == 2160`.
- [ ] **Step 2: Run red** (`--gtest_filter=StreamEncodeSize.*`). **Step 3: Implement.** **Step 4: Run green**, then `--gtest_filter=MediaCoreCommand.*`.
- [ ] **Step 5: Commit** `feat(core): a stream destination may ask for a size smaller than Program`.

### Task 12: Scale in the Metal encoder export

**Files:**
- Modify: `N/compositor/MetalCompositorAdapter.mm` (`exportEncoderTextureOnce` :1280-1357, `buildEncoderRing` :1234; the call at :455 passes the plan's export size)
- Create: `native/tests/MetalEncoderExportScaleTest.mm` (register beside `MetalEncoderExportTest.mm`, `native/CMakeLists.txt:1219-1220`)

**Route:** implementer opus — Metal resource lifetime on the render thread, and these pixels go on air; reviewer opus, adversarial; escalate either seat to fable after two failed review rounds.

**Interfaces:**
- Consumes: `CompositorRenderPlan::encoderExportWidth/Height` (Task 11).
- Produces: `ProgramFrame::encoderSharedTexture` whose `width`/`height` and IOSurface are the export size.

Rules:
- The ring is built at the export size (the Program target size when the plan's fields are 0). "Size changed" compares the ring with the wanted export size, so a new stream size rebuilds the ring through the existing off-thread builder; the render thread never waits, exports nothing while the ring is building, and does not count that as a shed.
- **Equal sizes keep today's blit** (`copyFromTexture`, :1339) so the unscaled path is unchanged, bit for bit.
- **Different sizes draw a scaled pass** into the slot texture (it already has render-target usage, :1251). The filter must cover the whole source footprint of each output pixel (an area or mip-based filter). Plain 2x2 bilinear is not acceptable above a 2:1 reduction: it aliases at 3:1 (2160p to 720p). The aspect ratio is not changed; the picker only offers 16:9 sizes on a 16:9 canvas, and a non-matching aspect is letterboxed, never stretched.
- Publication is unchanged: the slot advertises `-2` while being rewritten and the frame number only in the command buffer's completion handler. A surface an encoder holds (`IOSurfaceIsInUse`) is never rewritten or freed.
- The Program target, `programFullBgra`, the virtual-camera tap and the preview are not touched.

- [ ] **Step 1: Failing pixel tests** (copy `metalOrNull`, `MAKE_COMPOSITOR_OR_SKIP`, `renderUntilExported` and `lookup` from `MetalEncoderExportTest.mm:29-86`; each test reads the IOSurface bytes)
  - `TEST(MetalEncoderExportScale, ASmallerExportSizeIsWhatTheRingHolds)`: plan 3840x2160 filled `#C87828`, export 1920x1080: `encoderSharedTexture.width == 1920`, `height == 1080`, `IOSurfaceGetWidth == 1920`; the centre pixel is B 40, G 120, R 200, each within 1; `frame.width == 3840` and `frame.height == 2160`.
  - `TEST(MetalEncoderExportScale, ThePictureIsScaledNotCropped)`: plan 3840x2160 with a left-half layer `#FF0000` (rect 0,0,0.5,1) and a right-half layer `#0000FF`; export 1920x1080: pixel (480, 540) is red, (1440, 540) is blue, each channel within 2; the colour changes between x 958 and x 961.
  - `TEST(MetalEncoderExportScale, AThreeToOneReductionDoesNotAlias)`: a 3840x2160 BGRA source frame of one-pixel vertical stripes, white then black, drawn full canvas (feed it as a `VideoFrame` the way `MetalZeroCopyTest.mm` or `MetalCompositorTest.cpp` does; the helper is **unverified**, read it first); export 1280x720: every sampled pixel on row 360 has each channel in [80, 175]. Pure white or pure black anywhere means the filter skipped source pixels.
  - `TEST(MetalEncoderExportScale, EqualSizeIsTheUnscaledPath)`: export fields 0, and again 640x360 on a 640x360 plan: the result equals `ExportsTheComposedFrameIntoTheRing` (640x360, B 40, G 120, R 200 within 1).
  - `TEST(MetalEncoderExportScale, AnExportSizeChangeRebuildsOffTheRenderThread)`: export at 1920x1080 until a surface appears and hold it in use (`IOSurfaceIncrementUseCount`); switch the plan to 1280x720: the next `render` returns within 5 ms with `iosurfaceId == 0`, `encoderExportShedFrames()` is unchanged, the held surface is still 1920x1080 with its pixels intact, and within 50 renders a 1280x720 surface appears.
- [ ] **Step 2: Run red** (`--gtest_filter=MetalEncoderExportScale.*`). **Step 3: Implement.**
- [ ] **Step 4: Run green**, then `--gtest_filter=MetalEncoderExport.*` (the four existing tests unchanged) and `--gtest_filter=MetalProgramBuffer*`.
- [ ] **Step 5: Commit** `feat(metal): the encoder export scales to the stream size; Program is untouched`.

### Task 13: The sender encodes at the export size and says what it encodes

**Files:**
- Modify: `N/modules/RtmpOutputSenderAdapter.cpp` (:1365-1373 size choice; the sender record), `N/modules/RtmpFfmpegArgs.h` (raw path: an output scale), `N/modules/Interfaces.h` (`OutputSender`: an optional `encode` record), `N/core/CoreStateCapture.cpp` (emit beside `encodePath`, :3004)
- Test: `native/tests/StreamEncodeSizeTest.cpp`

**Route:** implementer opus — **SHARED** sender code that decides the size of every stream; reviewer opus.

**Interfaces:**
- Consumes: the row's `width`/`height` (Task 11), the frame's `encoderSharedTexture.width/height` (Task 12).
- Produces:
  - A pure helper in `StreamEncodeSizePolicy.h`: `struct SenderVideoSize { int inputWidth, inputHeight, outputWidth, outputHeight; }; [[nodiscard]] inline SenderVideoSize chooseSenderVideoSize(bool gpuDirect, int encoderTextureWidth, int encoderTextureHeight, int readbackWidth, int readbackHeight, int requestedWidth, int requestedHeight);`
  - `RtmpFfmpegArgsConfig::outputWidth/outputHeight` (0 = same as input). On the raw path only, when set and different from the input, the arguments gain ` -vf scale=<w>:<h>:flags=lanczos` before the codec arguments.
  - Snapshot: `outputSenderSession.senders[].encode` = `{width, height, fps}`, the size and rate the running encoder was started with; absent until an encoder starts.

Rules: on GPU-direct the encoder is configured from the encoder texture's size (it is the picture the encoder is handed), so a scaled ring and the encoder always agree; a texture size change restarts the sender exactly as a size change does today (:1373). On the raw path (H.264 admitted on the CPU fallback) the input is the Program readback and ffmpeg scales to the requested size, so the fallback never silently sends the canvas size. A request larger than the input is ignored (never scaled up). Destinations that share a size, rate and codec still share one encoder (fact 8).

**SHARED, Windows:** with no requested size, and with the D3D11 encoder texture at the Program size (`N/modules/D3D11CompositorAdapter.cpp:2809-2810`), `chooseSenderVideoSize` returns the same numbers `videoWidth`/`videoHeight` give today and no `-vf` is emitted. **Windows CI must prove:** the build; `StreamEncodeSize.*`; `RtmpFfmpegArgs.*`, `HlsFfmpegArgs.*`, `SharedGpuVideoEncoder.*` and `StreamStartAdmission.*` unchanged; and one run of `node scripts/validate-gpu-encode.mjs` on a Windows machine with a GPU (the CI runner has none; ask the owner or the Windows lane) showing the decoded size still equals the canvas.

- [ ] **Step 1: Failing tests**
  - `TEST(StreamEncodeSize, GpuDirectUsesTheEncoderTextureSize)`: `chooseSenderVideoSize(true, 1920, 1080, 3840, 2160, 1920, 1080)` is input 1920x1080, output 1920x1080.
  - `TEST(StreamEncodeSize, GpuDirectWithNoRequestIsTodaysNumbers)`: `(true, 1920, 1080, 1920, 1080, 0, 0)` is 1920x1080 in and out (the Windows case).
  - `TEST(StreamEncodeSize, TheRawPathScalesInFfmpeg)`: `(false, 0, 0, 3840, 2160, 1920, 1080)` is input 3840x2160, output 1920x1080.
  - `TEST(StreamEncodeSize, TheRawPathNeverScalesUp)`: `(false, 0, 0, 1280, 720, 1920, 1080)` is 1280x720 in and out.
  - `TEST(StreamEncodeSize, RawArgumentsCarryTheScaleOnlyWhenAsked)`: raw-path arguments for a 3840x2160 input with `outputWidth 1920, outputHeight 1080` contain ` -vf scale=1920:1080:flags=lanczos`; with 0x0 the string equals today's builder output for the same config (paste it as the literal).
- [ ] **Step 2: Run red. Step 3: Implement. Step 4: Run green**, then `--gtest_filter=RtmpFfmpegArgs.*`, `--gtest_filter=SharedGpuVideoEncoder.*`, `--gtest_filter=ContractParity.*`, `node contracts/generate.mjs --check`.
- [ ] **Step 5: Commit** `feat(stream): encode at the stream size on both paths; publish the encoded size and rate`.

### Task 14: Evidence: the stream is smaller and Program is not

**Files:**
- Modify: `scripts/validate-gpu-encode.mjs` (add `--canvas <WxH>` and `--stream-size <WxH>`)

**Route:** implementer opus — a measurement on a quiet Mac that compares decoded pictures; reviewer sonnet for the script diff (results reviewed by the controller).

- [ ] **Step 1: Add the flags.** `--canvas` sends `set-output-profile` at that size; `--stream-size` puts `width`/`height` on the destination row. The scene is four solid quadrants of different colours from the script's existing test sources (do not add a source that does not exist). The script also records Program for the same window.
- [ ] **Step 2: Gates, from decoded pictures:** `ffprobe` on the received stream reports exactly the stream size; `ffprobe` on the recording reports exactly the canvas size; the snapshot's `outputProfile` is the canvas before the start, during the stream and after the stop; the sender's `encode` node is the stream size; in a decoded stream frame each quadrant's mean colour is within 6 per channel of the same quadrant in the recording frame, and the quadrant boundaries are within 2 pixels of half the width and half the height.
- [ ] **Step 3: Run on a quiet Mac:** `--canvas 3840x2160 --stream-size 1920x1080`, `--canvas 3840x2160 --stream-size 1280x720`, `--canvas 1920x1080 --stream-size 1280x720`, each for H.264 over SRT at 30 fps for 30 s; then one with `--force-raw` (the ffmpeg scale leg). And a control with no `--stream-size`: stream size equals the canvas.
- [ ] **Step 4: Record** results, hardware, macOS version and run length in the PR. This run proves size and geometry. It proves nothing about per-frame delivery and the PR must not say it does.
- [ ] **Step 5: Commit** `test(gpu-encode): --canvas and --stream-size; decoded stream size with Program unchanged`.

### Task 15: The Size picker, and the size on the status line

**Files:**
- Modify: `M/StreamOptions.swift` (size field and choices), `M/StreamPresets.swift` (a preset now sets the size), `M/StreamDestinations.swift` (rows carry `width`/`height`), `M/SettingsPane.swift` (the Size row), `M/StreamDestinationLine.swift` (size and rate from the `encode` node)
- Create: `M/ShellTestsC15Size.swift` (case list `c15SizeCases`); Modify: `M/ShellTests.swift` (:4136 append)

**Order:** after Lanes A, B and C (Tasks 11-14) have merged.

**Route:** implementer sonnet — shell work from a precise plan over a core that now exists; reviewer opus — it changes the picture size a live stream is started with and adds a persisted field.

**Interfaces:**
- Produces:
  - `StreamOptions.height: Int?` (nil = same as canvas; decoded per key like the others). `StreamOptionsPolicy.sizeChoices(canvasHeight: Int) -> [StreamChoice<Int?>]`: "Same as canvas", then 720p (1280x720), 1080p (1920x1080), 1440p (2560x1440), each available only when **smaller than** the canvas height (equal is "Same as canvas"). `StreamOptionsPolicy.size(height: Int) -> (width: Int, height: Int)`.
  - Rows: `width` and `height` are present only when `options.height` is non-nil and below the canvas height; otherwise both keys are absent (Program size, as today).
  - `StreamPresetPolicy.apply` sets `height` to the preset's when it is below the canvas, nil when equal, and nil with the note `"<label> asks for <h>p. The canvas is <c>p, so the stream is sent at <c>p."` when above. The interim note from Task 2 is deleted.
  - `StreamDestinationLinePolicy.line` prefixes `"<h>p<fps> "` when the sender has an `encode` node: `"1080p60 H.265 · hardware · 12.0 Mbps · lost 0"`.
  - `sanitized(canvasFps:canvasHeight:)`: a height not offered, or not below the canvas, becomes nil.

- [ ] **Step 1: Capture a real sender row** with the `encode` node from a Task 14 run and use it as the line fixture.
- [ ] **Step 2: Failing tests**
  - `c15-size/choices`: canvas 2160 offers [nil, 720, 1080, 1440] all available; canvas 1080 has only nil and 720 available; canvas 720 only nil; an unavailable choice's reason is `"Never larger than the canvas."`.
  - `c15-size/rows`: canvas 3840x2160, `height: 1080`: every stream row has `width 1920`, `height 1080`; `streamOutputProfile` is still 3840x2160; with `height: nil` no row has a `width` or `height` key; the NDI row never has them.
  - `c15-size/preset`: LinkedIn on a 1080 canvas sets `height == 720` with no note; YouTube 1080p60 on a 1080 canvas sets nil with no note; on a 720 canvas sets nil with `"YouTube 1080p60 asks for 1080p. The canvas is 720p, so the stream is sent at 720p."`.
  - `c15-size/sanitize-and-prefs`: `height: 1440` on a 1080 canvas becomes nil; a prefs object without `height` decodes to nil; round trip keeps 720.
  - `c15-size/line-shows-size-and-rate`: the captured row gives a line starting with its real `"<h>p<fps> "`; the Task 6 fixtures (no `encode` node) are unchanged.
- [ ] **Step 3: Run red. Step 4: Implement. Step 5: Run green; full suite; self-check; lint; tab snapshot** of the Stream card on a 4K canvas with 1080p chosen.
- [ ] **Step 6: Commit** `feat(mac-stream): stream size smaller than the canvas; the status line shows size and rate`.

---

## Lane E (PR E, then E2): a warning when the settings are heavy for this Mac (IO-45)

Owner decision 7: warn by chip class, never refuse, no override switch. The bands are provisional until measured.

### Task 16: The advisory policy

**Files:**
- Create: `M/StreamAdvisory.swift`, `M/ShellTestsC15Advisory.swift` (case list `c15AdvisoryCases`)
- Modify: `M/ShellTests.swift` (:4136 append `+ c15AdvisoryCases`)

**Route:** implementer sonnet — a pure function with every case listed; reviewer sonnet — advisory text only, it disables nothing.

**Interfaces:**
- Consumes: `MachineClassProbe.gpuTier(brandString:)` (`M/TelemetryPayload.swift:96`, giving `"apple-m2"`, `"apple-m3-pro"`, or nil), `MachineClassProbe.ramGigabytes(_:)` (:78).
- Produces:
  - `struct MachineForAdvisory: Equatable { let chipName: String  /* "Apple M2" */; let gpuTier: String?; let ramGigabytes: Int; static func probe() -> MachineForAdvisory }`
  - `struct StreamWorkload: Equatable { let canvasHeight: Int; let streamFps: Int; let streaming: Bool; let recordingIsos: Bool }`
  - `enum StreamAdvisoryPolicy { static func isConstrained(_ m: MachineForAdvisory) -> Bool; static func advisory(_ m: MachineForAdvisory, _ w: StreamWorkload) -> String? }`

Rules (spec section 9, decision 4): a Mac is constrained when its tier is exactly `apple-m1`, `apple-m2`, `apple-m3` or `apple-m4` (no Pro, Max or Ultra suffix), **or** it has 8 GB of memory or less. A nil tier with more than 8 GB is not constrained (an unknown chip gets no guess). On a constrained Mac, first match wins: canvas height 2160 or more; canvas height 1440 or more with a 60 fps stream; streaming while recording ISOs. Otherwise nil. The sentence begins `"This Mac (<chip>, <n> GB): "`.

- [ ] **Step 1: Failing tests** (base machine `("Apple M2", "apple-m2", 8)`)
  - `c15-advisory/constrained`: `apple-m1`..`apple-m4` are constrained at 16 GB; `apple-m2-pro` at 16 GB is not; `apple-m3-max` at 8 GB is (memory rule); nil tier at 36 GB is not; `apple-m5` at 16 GB is not (outside the provisional band).
  - `c15-advisory/sentences`: 2160 canvas, 30 fps stream: `"This Mac (Apple M2, 8 GB): a 4K canvas may drop frames."`; 1440 canvas with a 60 fps stream: `"This Mac (Apple M2, 8 GB): a 1440p canvas with a 60 fps stream may drop frames."`; 1080 canvas, streaming and recording ISOs: `"This Mac (Apple M2, 8 GB): streaming while recording ISOs may drop frames."`; 1080 canvas, 60 fps, no ISOs: nil; 2160 canvas on `("Apple M3 Pro", "apple-m3-pro", 36)`: nil.
  - `c15-advisory/order`: 2160 canvas, 60 fps, streaming with ISOs gives the 4K sentence (first match).
- [ ] **Step 2: Run red. Step 3: Implement. Step 4: Run green; full suite.**
- [ ] **Step 5: Commit** `feat(mac-settings): chip-class advisory policy (provisional bands, warns only)`.

### Task 17: Show the advisory on the Stream card

**Files:**
- Modify: `M/SettingsPane.swift` (one line at the foot of the Stream card), `M/AppModel.swift` (a computed `streamAdvisory: String?` and a test seam `machineForAdvisoryProvider`)
- Test: `M/ShellTestsC15Advisory.swift`

**Order:** after Lane A merges.

**Route:** implementer sonnet — one computed property and one line of view; reviewer sonnet — display only.

**Interfaces:**
- Consumes: `StreamAdvisoryPolicy` (Task 16); `streamOptions.fps`, `canvasHeight`, `streamingDesired`, `isoRecordingEnabled` (`M/AppModel.swift:682`), `recordingDesired`.
- Produces: `AppModel.streamAdvisory: String?`; `var machineForAdvisoryProvider: () -> MachineForAdvisory = { .probe() }` (probed once and cached).

The line is yellow, wrapped, with a warning glyph and the accessibility label "Performance advisory". It disables nothing and there is no switch.

- [ ] **Step 1: Failing test** `c15-advisory/model`: provider returns the base machine; `canvasHeight = 2160` gives the 4K sentence; `canvasHeight = 1080`, `streamOptions.fps = 60` gives nil; with streaming desired, recording desired and `isoRecordingEnabled = true` gives the ISO sentence; switching the provider to the M3 Pro machine gives nil; every picker on the card is still enabled (the choices from `StreamOptionsPolicy` are unchanged by the advisory).
- [ ] **Step 2: Run red. Step 3: Implement. Step 4: Run green; full suite; self-check; lint; tab snapshot** with the line showing.
- [ ] **Step 5: Needs real hardware (owner or a base M-series Mac with 8 GB):** run `python scripts/mac-show-drill.py --seconds 40 --load 8` at each warned workload and at one unwarned workload, and record whether frames were lost. The bands stay labelled provisional in the PR until this is done; correcting them is a follow-up to Task 16's table, not a threshold change in any gate.
- [ ] **Step 6: Commit** `feat(mac-settings): the Stream card warns when settings are heavy for this Mac`.

---

## Lane F: the 50 fps canvas (IO-46) is held

### Task 18: Measure what a 50 fps canvas does today

**Files:** none (a measurement; results go to the owner through the controller)

**Route:** implementer opus — a measurement on a quiet Mac that settles a design question; reviewer none.

Why this is not a picker change: fact 10. The render loop and the stream timestamps are fixed at 60 Hz, on both platforms. Adding "50" to `canvasFpsChoices` would label the canvas 50 while Program still renders 60 pictures a second; a 50 fps stream would take five ticks of every six, and the recording would hold 60 fps pictures under a 50 fps label. That would pass a frame-count test and still not be a 50 fps show, so this plan does not add it.

- [ ] **Step 1:** On a quiet Mac, drive the Metal core with `set-output-profile` at `fps: 50`, record Program for 30 s and stream over SRT with the row at `fps: 50` (`scripts/mac-show-drill.py --stream-srt <port>` if it accepts a canvas rate; whether it does is **unverified**, otherwise send the commands by hand).
- [ ] **Step 2:** From the files, with `ffprobe -show_frames`: the recording's frame count and timestamp spacing; the stream's frame count and timestamp spacing (expected from the code: 20 ms steps with one 16.7 ms-apart picture missing in every six). From the snapshot: the render loop's completed slots per second.
- [ ] **Step 3:** Report the numbers with hardware, macOS version and run length. If the measurement contradicts fact 10, say so plainly; the picker change is then one line in `M/ProductionSettings.swift:76` plus `StreamOptionsPolicy.fpsValues`, in a follow-up to Lane A.

---

## New operator sentences (for the owner to read before merge)

Settings, Stream card:
1. "AV1 is not available on Apple Silicon."
2. "H.265 streaming needs the hardware stream encoder, which this media core does not report."
3. "60 fps streaming needs the hardware stream encoder, which this media core does not report."
4. "The canvas runs at 30 fps." (the number is the canvas rate; shown as the reason a higher stream rate is dimmed)
5. "H.265 over RTMP needs Enhanced RTMP. Turn it on, or the RTMP destination will not start."
6. "Applies when the stream next starts."
7. "The stream frame rate changed to 30 fps to match the canvas."
8. "YouTube 1080p60 asks for 60 fps. The canvas runs at 30 fps, so the stream is set to 30 fps." (preset name and numbers vary)
9. "YouTube 1080p60 asks for 60 fps. This media core does not report the hardware stream encoder, so the stream is set to 30 fps."
10. "LinkedIn Live 720p30 asks for 720p. The stream is sent at the canvas size, 1080p." (interim, Task 2; removed by Task 15)
11. "YouTube 1080p60 asks for 1080p. The canvas is 720p, so the stream is sent at 720p." (Task 15)
12. "Never larger than the canvas." (reason on a dimmed size)
13. Labels: "Preset", "Codec", "Frame rate", "Size", "Same as canvas", "Bitrate", "Enhanced RTMP", "Advanced", "B-frames (software path only)", "Encoder", "VideoToolbox (hardware)".

Starting a stream:
14. "60 fps streaming needs the hardware stream encoder, which this media core does not report. Choose 30 fps or lower."

Destination rows (footer flyout and Settings):
15. "H.264 · hardware · 6.0 Mbps · lost 0" and "H.264 · software fallback (no free encoder) · 6.0 Mbps · lost 14" (pattern; with Task 15, "1080p60 " in front). The fallback reasons: "no free encoder", "no hardware encoder", "no encoder picture", "the encoder did not start", "turned off for testing", "not supported here".
16. Help on that line: "Lost counts pictures the stream pacer turned away since this stream started. Zero does not prove every picture reached the viewer."
17. "This HLS address uses https, but the server's certificate is not checked on this Mac."

Advisory:
18. "This Mac (Apple M2, 8 GB): a 4K canvas may drop frames."
19. "This Mac (Apple M2, 8 GB): a 1440p canvas with a 60 fps stream may drop frames."
20. "This Mac (Apple M2, 8 GB): streaming while recording ISOs may drop frames."

Core (shown in Diagnostics and the destination row; English only, also compiled on Windows):
21. "Stream size 2560x1440 is larger than the canvas; the stream is sent at the canvas size."
22. "Stream destinations ask for different sizes; all are sent at 1920x1080."

Unchanged and shown verbatim from the core: "H.265 over RTMP needs Enhanced RTMP; enable it in Stream settings or choose H.264." and the Apple "needs the GPU-direct hardware encoder, which is not available on this Mac" sentence (`N/modules/StreamStartAdmission.h:72,89-91`).

## Notes for the controller

**What the spec says that the code contradicts** (each is reflected above):
- **50 fps canvas.** The spec treats it as a picker value. The core renders on a fixed 60 Hz grid on both platforms and the Mac stream encoder stamps pictures at `tick / 60` (fact 10). Held; Task 18 measures it; Question 1.
- "60 and 50 are offered only when the canvas runs at that rate": the canvas rate is a label, not the render rate. The rule is kept as the shell rule the spec approved (stream never above the canvas value).
- "H.264 profile ... software path only": GPU-direct honours the profile; only B-frames is ignored (fact 12).
- Spec section 10 items now answered: a row's bitrate is not clamped to 80 by the core (fact 2); H.265 over SRT and HLS is admitted without an opt-in (fact 3). Still unverified: whether the shell shows the core's refusal sentence verbatim (Task 6 captures and fixes it).
- "Same seven presets": the Windows catalog is Custom plus six platform entries.
- The spec's stale-statement list is right, and line numbers have moved; the current ones are in fact 11.
- The spec puts the footer line at "1080p60 H.265 hardware ...". The core publishes no per-destination size or rate today, so Lane B ships the line without them and Task 15 adds them from a new `encode` node.

**Things the plan decided that the spec left open:**
- Stream settings are frozen at stream start (the spec's "applies on the next start"). Today a Record toggle mid-stream re-sends a changed bitrate and restarts the encoder; Task 3 stops that.
- 60 fps without the hardware encoder is refused by the shell with a sentence, not lowered to 30.
- One encoder export size per core: destinations cannot have different sizes from each other (the Stream card has one Size anyway).
- H.264 on the CPU fallback is still admitted by the core at any rate, 60 included, when the hardware encoder cannot be had at start. The status line then reads "software fallback" with its losses. Changing that admission is shared code and is not in this plan.
- NDI's rate (`M/NdiOutput.swift:99`, pinned to 30) is left alone; C14 owns it and can now read `AppModel.streamOptions.fps`.
- `scripts/macos-ffmpeg.lock` still has `MACOS_MIN=13.0`; C20 owns the 14.2 change. Task 7's lock edit will rebuild ffmpeg either way.

**Needs hardware, a quiet Mac or a real endpoint:** Task 5 (quiet Mac; one real YouTube or Twitch ingest for H.265 over Enhanced RTMP), Task 9 (a real https HLS origin with a public certificate for the passing upload), Task 13 (one Windows machine with a GPU for the unchanged-size run), Task 14 (quiet Mac), Task 17 (a base M-series Mac with 8 GB for the bands), Task 18 (quiet Mac). Per-frame 60 fps acceptance is not in this plan; it waits for C1.

**Routing mix:** implementer sonnet on 9 tasks (1, 2, 3, 4, 6, 10, 15, 16, 17), opus on 9 (5, 7, 8, 9, 11, 12, 13, 14, 18). Reviewer opus on 11, sonnet on 5 (2, 4, 14, 16, 17), none on the two pure measurement tasks (5, 18). Tasks 7 and 8 need a fable pass before release (security). The final whole-branch review of C15 is fable.

**Open questions for the owner:**
1. **50 fps.** A true 50 fps show needs the Program clock itself to run at 50 Hz: the render pacer, the Program buffer, the stream timestamps and the audio delay, on both platforms. That is real-time core work and deserves its own spec after C1. The alternative is to offer "50" as five of every six 60 Hz pictures, which a PAL client would see as a stutter. Which do you want: (a) a 50 Hz Program clock as new work, (b) the decimated 50 with a sentence saying what it is, or (c) leave 50 off the Mac and record the gap? Windows offers 50 today on the same 60 Hz core, so it has this defect already; say whether to file it.
2. **The "lost" figure.** The footer line says "dropped N" as the spec drew it, but N counts only pictures the pacer turned away. Is "lost" the word you want with the help sentence beside it, or a narrower word?
3. **An M5 or later base chip** is outside the approved band (M1 to M4) and gets no warning. Extend the band to "any base chip", or wait for the measurement?
