# Parity inventory: media, inputs and outputs (prefix IO)

Read-only inventory. Refs: Windows 1.2 = `origin/main` 8c80791d (2026-12-02); Windows 1.3 =
`origin/feat/graphics-operate` 8a460dff; Mac = `origin/main` `mac-shell/`, `native/` Apple adapters,
`scripts/release-macos.sh`. Paths are relative to the repo root. "W:" is
`native-shell/CoreVideoPro.WinUI/`, "M:" is `mac-shell/Sources/CoreVideoProShell/`.

What the Mac release core is built with (`scripts/release-macos.sh:181-191`): Metal, AVF encoder,
AVF media decoder, CoreAudio, AVF capture, SCK, `COREVIDEO_WITH_RTMP_OUTPUT` (RTMP/RTMPS, SRT and HLS
through one FFmpeg sender, with bundled LGPL FFmpeg), `COREVIDEO_WITH_MAC_VIRTUALCAM`,
`COREVIDEO_WITH_NDI_OUTPUT`. It does **not** set `SRT_INGEST`, `RTMP_INGEST`, `NDI_INGEST`,
`BROWSER_HOST`, `DECKLINK` or `AJA`. Windows dev/beta core (`scripts/build-native-dev.ps1:147-170`)
sets SRT/RTMP ingest, NDI output and ingest, UVC, WGC, virtual camera and the browser host.

## 1. Capability table

| ID | Capability (what the operator can do) | Since | Windows evidence | Mac status | Mac evidence / what is missing | macOS limits or differences |
|---|---|---|---|---|---|---|
| IO-1 | Import video, still and audio files into a media bin; remove them recoverably (moved to `.trash`) | 1.0 | `native-shell/CoreVideoPro.WinUI/Services/MediaBinService.cs:22-23` (extensions), `ImportFiles` :40, `DeleteAsset` :86 | have | M:`MediaBin.swift` (`supportedExtensions`, same classifier and asset ids, `moveToTrash`); M:`AppModel.swift:5680 importMedia`, `:5962 removeMediaAsset` | none |
| IO-2 | Put a video clip on Preview/Program and play, pause and restart it; a cued clip rolls from frame 0 when taken, one decoder and clock across both buses | 1.0 | W:`Services/MediaRoutePlaybackService.cs`, `Services/MediaTransportGestureLedger.cs`, `Views/MediaPage.xaml` (`ToggleSelectedMediaPlaybackCommand`, `AddSelectedMediaAssetToPreviewCommand`); core `native/src/core/MediaTransports.h` | have | M:`MediaPlayback.swift` (ports of the Windows decisions; reads `mediaSources[]`), M:`AppModel.swift:5765 playMediaAsset`, `:5803` sends `set-media-transport`; core `MediaTransports.h` shared, AVF decoder built (`release-macos.sh:186`) | none |
| IO-3 | Loop a background clip (scene background or looping bin kind) | 1.0 | `mediaAssetLoop` from `MediaRoutePlaybackService.IsLoopingAsset` (CLAUDE.md "Media is a persistent source") | have | M:`AppModel.swift:3648,3694,3716,3747` (`mediaAssetLoop` on routes, background, bug) | none |
| IO-4 | Use a still image as a source or background | 1.0 | `native/src/modules/StillMediaFrameCache.cpp` (WIC on Windows) | have | Same file, ImageIO on Apple (`native/CMakeLists.txt` "StillMediaFrameCache decodes stills via ImageIO on Apple"); M:`SourcesWorkspace.swift` `.still` | none |
| IO-5 | Play an audio-only clip (audio bed) on air | 1.0 | Classified `audio-bed` (`native-shell/CoreVideoPro.MediaCore/Services/MediaBinClassifier.cs`); CHANGELOG 1.0 "An audio bed that stalls can recover. An audio-only clip..." | partial | Core supports it (`native/src/modules/MediaClipDecoder.cpp:77-79,187-194`, AVF `noVideoTrack`), but the shell refuses: M:`AppModel.swift:5852-5854` "audio-only assets cannot be cued on Mac yet". CHANGELOG macOS "Not yet": audio-only clips cannot be cued | none known |
| IO-6 | Play ProRes clips, including ProRes 4444 with alpha | 1.0 | `native/src/modules/MediaFoundationMediaFrameSourceAdapter.cpp:227-230` (FFmpeg compatibility decoder for ProRes HQ/4444, outputs 1080p BGRA) | have | `native/src/modules/AVFoundationMediaDecoderAdapter.mm:163 trackContainsAlpha`, `:505-509` (ProRes 4444 arrives as straight alpha; test `AvfMediaDecoder.AProRes4444AlphaClipReachesTheOwnerAsStraightAlpha`) | Native VideoToolbox decode, no FFmpeg. Windows alpha survival through its FFmpeg path not verified (see section 3) |
| IO-7 | Audition the selected bin asset locally, with sound, without putting it on air | 1.0 | W:`Controls/MediaAssetPreviewHost.xaml.cs` (MediaPlayerElement; no mute set) | partial | M:`MediaPreviewPlayer.swift:1-6`: local AVKit preview exists but is **muted with no control to unmute** (plan default D4) | Deliberate Mac design choice, not an OS limit |
| IO-8 | Load, preview and take a Volt rundown of staged clips | 1.0 | W:`ViewModels/StudioViewModel.VoltRundown.cs`; `contracts/control.manifest.json` `media.rundown.*` | have | M:`VoltRundown.swift`; `contracts/control.platforms.json` `media.rundown.load/preview/take` = supported; `MediaBin.voltRundownFolder` | none |
| IO-9 | Add a web page (URL) as a live source; remove and reload it | 1.0 (1.3 Web page graphics rows also depend on it) | `native/browser-host/main.cpp` (WebView2), `native/src/modules/BrowserSourceHostAdapter.cpp`; W:`Services/StudioControlSurface.cs:92,715` (`browser.add/remove/reload`) | missing | A WKWebView twin exists (`native/browser-host/main-macos.mm`, `native/CMakeLists.txt` `COREVIDEO_WITH_BROWSER_HOST AND APPLE`) but `release-macos.sh` does not build it; no browser UI in `mac-shell/`; `control.platforms.json` `browser.*` = blocked (BRW); CHANGELOG macOS "Not yet: Browser sources and browser overlays" | WKWebView offscreen is the planned equivalent |
| IO-10 | Key a browser overlay over Program as a downstream key, independent of the scene | 1.0 (1.3 converts browser overlays to Web page rows) | W:`Services/BrowserOverlayProgramService.cs:9-37` | missing | Depends on IO-9; nothing in `mac-shell/` | as IO-9 |
| IO-11 | Receive SRT streams as sources (up to 16, listener ports 10000-10015) | 1.1 (16) | `native/src/modules/SrtIngestCaptureAdapter.cpp`; W:`ViewModels/StudioViewModel.SrtIngest.cs:12` (port 10000+n), `Models/SrtIngestSource.cs`; CHANGELOG 1.1 | missing | Adapter has POSIX code paths (`SrtIngestCaptureAdapter.cpp:99,348`) but `COREVIDEO_WITH_SRT_INGEST` is not set in `release-macos.sh:181-191`; no shell UI (`ControlSourceId.swift:53` only maps a source-kind label) | FFmpeg-based; bundled Mac FFmpeg would need SRT demux support (not checked) |
| IO-12 | Receive RTMP pushes as sources (listener, up to 16) | 1.1 (16) | `SrtIngestCaptureAdapter.cpp:1292` (RTMP listener), W:`ViewModels/StudioViewModel.RtmpIngest.cs:16-25`, `Services/RtmpIngestSourceStore.cs` | missing | `COREVIDEO_WITH_RTMP_INGEST` not set in `release-macos.sh`; no shell UI | Same as IO-11 |
| IO-13 | Receive NDI sources as inputs | 1.1 or earlier | `native/src/modules/NdiReceiveCaptureAdapter.cpp:19` (`COREVIDEO_WITH_NDI_INGEST && defined(_WIN32)`), `ModuleComposition.cpp:590` | missing | Adapter is `_WIN32`-only; not built; no shell UI. CHANGELOG macOS "Not yet: NDI receive" | Needs a dlopen path for libndi on macOS (output already does this) |
| IO-14 | Use a capture card (Blackmagic, AJA, Elgato) as a video source | 1.0 | Through the OS camera stack: W shell bridge (`Services/CaptureDeviceFrameReaderService.cs`) and native UVC (`native/src/modules/UvcCaptureDeviceAdapter.cpp`). Native DeckLink/AJA SDK adapters are probe-only and published "omitted / no-live-pixels" (`ModuleComposition.cpp:599-605`) | have | AVF capture with `AVCaptureDeviceTypeExternal` (`native/src/modules/AvfCaptureDeviceAdapter.mm:375-377`), built (`release-macos.sh:188`) | Mac sets every device `vendor = "avfoundation"` (`AvfCaptureDeviceAdapter.mm:404`), so the "Capture card" label in M:`SourcesWorkspace.swift:26-27` never fires; cards read as "Camera". Embedded SDI/HDMI audio and input selection unverified (section 3) |
| IO-15 | Record Program to a file in a chosen folder with a filename prefix; open the folder | 1.0 | W:`Views/ProductionSettingsWindow.xaml` (Target folder, Filename prefix, Open folder); `native/src/modules/MediaFoundationEncoderAdapter.cpp:2262-2281` (`<prefix>-<ts>/Program.mp4`) | have | M:`SettingsPane.swift` (Filename prefix, Recording folder Browse/Open/Use default), M:`RecordingFolder.swift`; `native/src/modules/AVFoundationEncoderAdapter.mm`; shared naming `native/src/modules/RecordingArtifactNaming.h` | none |
| IO-16 | Choose the recording codec (H.264 or H.265) | 1.0 | W:`ViewModels/StudioViewModel.cs:1854-1859` `VideoCodecOptions`; MF HEVC `MediaFoundationEncoderAdapter.cpp:72-80` | have | M:`OutputProfiles.swift` `RecordingProfile.codecs`; `AVFoundationEncoderAdapter.mm:83-84` (HEVC as hvc1) | none |
| IO-17 | Record or stream in AV1 | 1.0 | `VideoCodecOptions` lists AV1; `native/src/modules/EncoderPolicy.h:65,73` (`av1_nvenc`, RTX 40+ only) | os-limited | AV1 shown disabled with reason (M:`OutputProfiles.swift` `av1Unavailable`); `AVFoundationEncoderAdapter.mm:87-88` refuses; `EncoderPolicy.h` "no AV1 encoder exists on Apple Silicon" | Apple Silicon media engine cannot encode AV1 |
| IO-18 | Set recording render size (720p to 4K) independently of the canvas, plus recording video and audio bitrate | 1.0 | `ProductionSettingsWindow.xaml:215-229` (Recording render size), `StudioViewModel.cs:1838-1844`, bitrate clamp 0.5-80 (`StudioViewModel.cs:9947-9948`) | have | M:`SettingsPane.swift` "Recording size", "Recording bitrate" (1-80 Mbps), "Recording audio kbps"; M:`OutputProfiles.swift` `RecordingProfile` | Mac bitrate is whole Mbps (core truncates to int on both) |
| IO-19 | Record ISO files per source (up to 8) alongside Program, selected per input | 1.0 | W:`ViewModels/StudioViewModel.cs:169,262` ("Program + ISOs"), `ShowInputsCoordinator` ISO selection; `MediaFoundationEncoderAdapter.cpp:2421-2445` (`ISO-NN-<name>.mp4`) | have | M:`RecordingIsoSelection.swift` (port, cap 8), M:`AppModel.swift:679-687,2677-2682,4617-4663`; AVF ISO writers `AVFoundationEncoderAdapter.mm:632-723`; CHANGELOG macOS "ISO recordings of up to 8 inputs" | none |
| IO-20 | Stop recording/streaming safely on quit: the app asks, finishes the files, then closes (bounded wait) | 1.0 | W:`Services/OutputShutdownCoordinator.cs:28-32` (T1.8, `FinishTimeout`) | have | M:`QuitGuard.swift:22` (`finishTimeout = 15`), `:145-165` | none |
| IO-21 | See a truthful recording state (starting, recording, stopping/finalizing, completed, failed) rather than "stopped" before the file is done | 1.0 | `native/src/core/OutputLifecyclePolicy.h` (shared), W `TransportStatusFormatter` | have | M:`RecordingLifecycleReadModel.swift`, M:`Lifecycle.generated.swift` | none |
| IO-22 | Stream to RTMP or RTMPS (server certificate verified on RTMPS) | 1.0 | `native/src/modules/RtmpOutputSenderAdapter.cpp`, W:`ViewModels/StudioViewModel.StreamDestinations.cs:94-117` | have | M:`StreamDestinations.swift` (rtmp row), M:`StreamDestinationsView.swift`; `RtmpFfmpegArgs.h:107-110,198-201` + `RtmpOutputSenderAdapter.cpp:1585` (system CA bundle, `-tls_verify 1`) | FFmpeg bundled in the app (`release-macos.sh:59-67`) |
| IO-23 | Stream over SRT (caller/listener/rendezvous, latency, stream ID, AES 16/24/32 with passphrase) | 1.0 | W:`ViewModels/StudioViewModel.StreamDestinations.cs:20-30,118+`, `Services/StudioStreamOutputValidation.cs` | have | M:`StreamDestinations.swift:38-110,155-170` (port of ValidateSrt and payload), passphrase in Keychain (M:`StreamKeychain.swift`) | none |
| IO-24 | Push HLS (HTTP PUT playlist and segments) to an origin | 1.0 | W:`ViewModels/Transport/HlsOutputSettingsViewModel.cs`; `ProductionSettingsWindow.xaml` "HLS push"; `RtmpFfmpegArgs.h:191-197` | partial | Row exists (M:`StreamDestinations.swift:113-128,172-180`). **Missing: certificate verification for https:// HLS.** The HLS branch returns before the `-tls_verify` clause (`RtmpFfmpegArgs.h:191-201`), and the bundled static OpenSSL "VERIFIES NOTHING" by default (`RtmpFfmpegArgs.h:107-110`). Roadmap open decision D7 | Windows: checked through the core WinHTTP relay since #1329 (section 3) |
| IO-25 | Stream to RTMP, SRT and HLS at the same time | 1.0 | `StudioViewModel.StreamDestinations.cs:8-40` (one of each) | have | M:`StreamDestinations.swift` `enabledDestinations` / `destinationSettings` | none |
| IO-26 | Pick a platform preset (YouTube 1080p60/30, Twitch, Facebook, LinkedIn) that fills encoder settings | 1.0 | W:`Services/StreamingProfileCatalog.cs:28-73`; "Platform profile" in `ProductionSettingsWindow.xaml` | missing | No preset catalog in `mac-shell/` (no match for `StreamingProfile`/`platformProfile`) | none |
| IO-27 | Choose the stream codec (H.264, H.265, AV1) and allow Enhanced RTMP for HEVC/AV1 | 1.0 | `ProductionSettingsWindow.xaml:354` (codec), `:413` (`StreamAllowEnhancedRtmp`); `EncoderPolicy.h:63-66` (Windows h264/h265/av1) | partial | Shell offers H.264 only (M:`AppModel.swift:2848-2850 supportedStreamCodecs`); every row hard-codes `"videoCodec": "h264"`, `"allowEnhancedRtmp": false` (M:`StreamDestinations.swift:147-180`). The core can encode HEVC on Mac (`EncoderPolicy.h` `__APPLE__` h265 → `hevc_videotoolbox`; `VideoToolboxGpuVideoEncoder.mm:296-300`), so H.265 is missing in the shell only | AV1 is os-limited (IO-17) |
| IO-28 | Choose the stream frame rate (24/30/50/60) | 1.0 | `ProductionSettingsWindow.xaml:347` (`OutputFpsOptions`, `StudioViewModel.cs:1846-1852`) | missing | Fixed 30 fps: M:`SettingsPane.swift` "Follows the canvas at 30 fps"; `"fps": 30` on every row (M:`StreamDestinations.swift:149,166,176`). CHANGELOG macOS "Not yet: Stream codec and frame rate choices" | Mac `OutputProfiles.swift` header gives the reason (avoid 1080p60 BGRA over the CPU pipe); since then the VideoToolbox GPU encoder exists |
| IO-29 | Set the stream render size independently of the canvas | 1.0 | `ProductionSettingsWindow.xaml:340` ("Stream render size") | missing | Stream size follows the canvas (M:`SettingsPane.swift` "Stream size") | none |
| IO-30 | Set the stream bitrate across the full range (0.5-80 Mbps) | 1.0 | `StudioViewModel.cs:9947-9951` (clamp 0.5-80) | partial | Slider is 1-20 Mbps (M:`SettingsPane.swift` "Stream bitrate", `in: 1...20`). Missing: anything above 20 Mbps (for example 4K or high-bitrate SRT contribution) | none |
| IO-31 | Tune stream keyframe interval, rate control, H.264 profile, B-frames and audio kbps | 1.0 | `ProductionSettingsWindow.xaml:339-412` | have | M:`OutputProfiles.swift` `StreamEncoderSettings`, M:`SettingsPane.swift` (Keyframe interval, Rate control, H.264 profile, B-frames, Stream audio kbps) | none |
| IO-32 | Choose the hardware encoder (NVENC, QuickSync, AMF, CPU) | 1.0 | `StudioViewModel.cs:1861-1868` `StreamEncoderModeOptions` | os-limited | M:`SettingsPane.swift` "Hardware encoder: VideoToolbox" (read-only) | VideoToolbox is the only encoder on Apple Silicon |
| IO-33 | Point the app at an FFmpeg install when it cannot find one | 1.0 | `ProductionSettingsWindow.xaml` "FFmpeg bin folder" / "Encoder location" | have | Not needed: FFmpeg is bundled and resolved from the app first (`release-macos.sh:59-67,194-197,282-300`) | Different workflow, same outcome |
| IO-34 | A failed destination reconnects on its own (5/10/20/40/60 s, gives up after 5) without affecting other destinations | 1.0 | `native/src/modules/OutputDestinationSupervisor.cpp`, `OutputDestinationSupervisorPolicy.h` (shared core) | have | Same core files are in the shared library list (`native/CMakeLists.txt:149`); M:`StreamDestinations.swift:236-300` projects "Reconnecting in N s" / "Stopped retrying" from `supervisor` | none |
| IO-35 | See each output's real state (live only when media is accepted; interrupted, failed, reconnecting) | 1.0 | W `StudioOutputTelemetry` / footer reading the projected `status` (`OutputLifecyclePolicy.h publishedSenderStatus`) | have | M:`StreamDestinations.swift` `DestinationStatusProjection` (lifecycle + supervisor), M:`StudioFooter.swift`, M:`StudioHealth.swift`, `StreamHealthLine` (child guard) | none |
| IO-36 | Configure RTMP and SRT destinations remotely (control API / Companion) and start/stop stream and record remotely | 1.0 | `contracts/control.manifest.json` `transport.stream.*`, `transport.record.*` | have | M:`ControlSurface.swift:98-110,162-164`; `control.platforms.json` = supported | none |
| IO-37 | Send Program as an NDI source with a chosen name and group, independent of streaming | 1.0 | `native/src/modules/NdiOutputSenderAdapter.cpp`; W:`Views/NdiOutputControls.cs`; `StudioViewModel.StreamDestinations.cs:51-90` | have | M:`NdiOutput.swift`, M:`NdiOutputViews.swift`; built with `COREVIDEO_WITH_NDI_OUTPUT=ON` (`release-macos.sh:191`); libNDI dlopen'd (`NdiOutputSenderAdapter.cpp:19-31`) | Operator installs NDI Tools; runtime not bundled (M:`NdiOutput.swift:10-11`). NDI licence question open (roadmap D6) |
| IO-38 | Send NDI at the stream frame rate (up to 60 fps) | 1.0 | NDI row takes `streamProfile.Fps` (`StudioViewModel.StreamDestinations.cs:63-75`) | partial | Fixed 30 fps: M:`NdiOutput.swift:99` `ndiStreamFps { 30 }` | none |
| IO-39 | Send an NDI graphics key (fill + key of on-air graphics) as a second NDI source | 1.0 | `StudioViewModel.StreamDestinations.cs:76-86`, CHANGELOG 1.0 "NDI graphics key (fill+key) output" | missing | M:`NdiOutput.swift:36` `graphicsKeyUnavailable`; `control.platforms.json` `transport.ndi.graphicsKey.set` = notApplicable "out of scope for macOS 1.0" (a 1.0 scope call, not an owner parity exclusion) | none |
| IO-40 | Turn NDI output on/off remotely and read its state (control API, Companion, OSC) | 1.0 | `contracts/control.manifest.json` `transport.ndi.set/toggle`, feedback `ndi` | missing | Not in M:`ControlSurface.swift` action list (`:246-267`); `control.platforms.json` `transport.ndi.*` and feedback `ndi` = blocked (OUT) | none |
| IO-41 | Offer Program to other apps as a virtual camera, with name and mirror, controllable remotely | 1.0 | `native/src/modules/VirtualCameraPublisher.cpp` (Win11 MF), `COREVIDEO_WITH_VIRTUALCAM` | have | CMIO camera extension (M:`VirtualCamera.swift`, `mac-shell/Sources/CoreVideoProCamera/`), `CmioVirtualCameraSink.mm`, built (`release-macos.sh:190`); `control.platforms.json` `transport.virtualcam.*` = supported | macOS approval prompt; app must be in /Applications. Live acceptance pending (#1218, roadmap) |
| IO-42 | Choose a Program buffer of 2 or 3 frames (with matching Program audio delay) that absorbs a late render | 1.0 | `native/src/modules/D3DProgramBuffer.h`; W:`ViewModels/StudioViewModel.ProgramBuffer.cs:12` (`[2, 3]`); `ProductionSettingsWindow.xaml:133` | missing | CHANGELOG macOS "The Mac has no Program buffer"; `control.platforms.json` `settings.programBuffer.set` = blocked (STU); design only, `docs/superpowers/specs/2026-11-27-mac-program-buffer-design.md` | Requires a Metal equivalent; Windows requires D3D11 |
| IO-43 | Every Program frame is delivered on time to each enabled output (per-frame acceptance standard) | 1.0 | Program buffer + per-output delivery evidence (CLAUDE.md "Frame-delivery acceptance") | unverified | Mac last qualification NOT QUALIFIED (`docs/qa/2026-11-26-mac-1.0.0-release-qualification.md`, CHANGELOG macOS "Known issue: frames are sometimes lost"); counters added since (#1289 stream loss counters merged 2026-12-02) with no re-run | Without IO-42 a zero underrun count on Mac says nothing (CHANGELOG). Windows is not proven unlimited either |
| IO-44 | Render at 4K canvas, and record at 4K | 1.0 | `StudioViewModel.cs:1838-1844` (4K option, GPU-tier gated); core clamp 3840x2160 (`MediaCore.cpp:418-419,1807-1808`) | have | M:`SettingsPane.swift` Canvas size offers 3840x2160; `RecordingProfile.sizes` includes 4K; same core clamp | 4K60 performance on Metal unmeasured (section 3) |
| IO-45 | Canvas and render limits follow the GPU's tier (VRAM bands set default canvas and tile ceiling, with an "allow above recommended" override and a notice) | 1.0 | W:`Services/GpuTierPolicy.cs` (#439), `StudioViewModel.cs:12190-12203`, xaml "Allow settings above this GPU's recommended limits" | os-limited | No tier policy in `mac-shell/` (only a telemetry `gpuTier` string, M:`TelemetryPayload.swift:96-114`); 4K always offered | Apple Silicon has unified memory, no dedicated VRAM band; an equivalent would key on chip class / memory, and none exists |
| IO-46 | Run the canvas at 50 fps | 1.0 | Not offered on Windows either since #1310 (2027-01): `OutputFpsChoices` is 24/30/60 and a saved 50 loads as 60, because the 60 Hz Program clock delivered five of every six pictures | missing | M:`SettingsPane.swift` Canvas FPS picker offers 60, 30, 24 only | a real 50 Hz Program clock |

Windows controls with **no operator effect** found in code (not counted as capabilities):
- Recording quality High/Standard/Archive: stored as `recordingQuality` metadata only
  (`MediaCore.cpp:2730,2893`, `MediaFoundationEncoderAdapter.cpp:1621,1721`); no encoder use found.
- Recording container MOV/MKV: the Windows writer always writes `.mp4`
  (`MediaFoundationEncoderAdapter.cpp:2275,2281,2445`); `format` is only recorded in session state.
- Recording FPS picker: Mac's `OutputProfiles.swift` header says neither writer decimates (Windows MF
  sets the frame rate as metadata). Not confirmed on the Windows side here.
- "Chapter markers" on the Media page is a static placeholder (W:`Views/MediaPage.xaml:198-203`).
- Media in/out points: not found in Windows 1.2 or 1.3 code; not a Windows capability.
- Native DeckLink/AJA SDK capture: Windows adapters are enumeration-only and published as omitted
  (`ModuleComposition.cpp:599-605`); cards work through the OS camera stack (IO-14).

Out of scope by owner decision (not inventoried): WebM fallback (Mac refuses `.webm` loudly,
`AVFoundationMediaDecoderAdapter.mm:44-45,425`), Zoom ISO feed, Auto director / Set & Forget, OHG show
engine, EngineHost, VST3 hosting.

## 2. Mac-only capabilities

- **Real MOV recording container.** Mac writes QuickTime `.mov` when chosen
  (`AVFoundationEncoderAdapter.mm:114-117`; M:`SettingsPane.swift` "Recording format"). Windows offers
  MOV in the picker but writes `.mp4`.
- **Per-destination Retry after give-up.** M:`StreamDestinationsView.swift:69-72` →
  M:`AppModel.swift:4820-4828` sends `recover-output-sender`. No Windows shell sender of that command
  was found (`git grep recover-output-sender native-shell` is empty).
- **Per-destination status from lifecycle + supervisor** ("Not confirmed", "Unsupervised",
  "Reconnecting in N s", "Stopped retrying"), M:`StreamDestinations.swift:236-300`; Windows reads the
  projected `status` string.
- **FFmpeg bundled and child-guarded**; no operator FFmpeg setup (`release-macos.sh:59-67,284-300`).
- **ProRes 4444 alpha kept at full resolution through native decode**; Windows' FFmpeg path publishes
  1080p BGRA (`MediaFoundationMediaFrameSourceAdapter.cpp:227-230`).

## 3. Could not verify

- **Capture-card embedded audio and input selection on Mac (IO-14).** AVF devices are created with
  `inputHasEmbeddedAudio = {false}` (`AvfCaptureDeviceAdapter.mm:407`); whether SDI/HDMI audio arrives
  through another path (CoreAudio device of the card) was not traced. Windows equivalent also not traced.
- **Windows audio-bed on-air playback end to end (IO-5).** Evidence is the classifier and a CHANGELOG
  fix; `MediaTransports.h:761-763` says MF decoders report `mediaHasVideo()` true, so the Windows path
  differs from the Mac core's audio-bed path. Not traced through the MF adapter.
- **Windows ProRes alpha (IO-6).** The FFmpeg compatibility decoder outputs BGRA; whether it requests an
  alpha pixel format was not checked.
- **https HLS certificate checking on Windows (IO-24).** Determined 2027-01-01 (#1329): the Windows
  FFmpeg checked nothing. Windows now uploads https HLS through the core's WinHTTP relay
  (`modules/HlsUploadRelay.h`), which checks against the Windows certificate store.
- **Bundled Mac FFmpeg demux support for SRT/RTMP ingest (IO-11/12).** `scripts/build-macos-ffmpeg.sh`
  configure flags not read for demuxers/listen mode.
- **4K60 on Metal (IO-44).** Offered in UI; no Mac measurement found. CLAUDE.md also notes a Windows
  non-1080p recording path that once letterboxed (Program NV12 tap pinned to 1080p); current state not
  rechecked.
- **Virtual camera on current macOS (IO-41).** Code and build present; live acceptance (#1218) pending,
  and a macOS 26.3 camera-extension sandbox failure is recorded in project memory as a lead (not
  re-verified here).
- **NDI runtime bundling on Windows (IO-37).** Both platforms runtime-probe libNDI; whether the Windows
  installer ships it was not checked.
- **Recording FPS effect on Windows** (see "no operator effect" list).

## 4. Counts

46 rows.

| Status | Count | IDs |
|---|---|---|
| have | 24 | IO-1, 2, 3, 4, 6, 8, 14, 15, 16, 18, 19, 20, 21, 22, 23, 25, 31, 33, 34, 35, 36, 37, 41, 44 |
| partial | 6 | IO-5, 7, 24, 27, 30, 38 |
| missing | 12 | IO-9, 10, 11, 12, 13, 26, 28, 29, 39, 40, 42, 46 |
| os-limited | 3 | IO-17, 32, 45 |
| unverified | 1 | IO-43 |
