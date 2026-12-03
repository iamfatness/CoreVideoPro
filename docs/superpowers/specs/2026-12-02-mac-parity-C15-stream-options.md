# C15 Stream and canvas options: design spec

Verified read-only on 2026-12-02 against `origin/main` 8c80791d and `origin/feat/graphics-operate` 8a460dff.
For this cluster's files the 1.3 branch differs from main only in `RtmpFfmpegArgs.h` (it predates the #1292 pacer fix).
`M/` = `mac-shell/Sources/CoreVideoProShell/`, `W/` = `native-shell/CoreVideoPro.WinUI/`, `N/` = `native/src/`.

## 1. Capabilities to match

| ID | Operator must be able to | Windows | Mac today |
|---|---|---|---|
| IO-27 | Stream H.265; allow Enhanced RTMP | `W/Views/ProductionSettingsWindow.xaml` codec + `StreamAllowEnhancedRtmp`; `W/ViewModels/StudioViewModel.StreamDestinations.cs` | Shell offers H.264 only (`M/AppModel.swift:2848`), rows hard-code `h264` and `allowEnhancedRtmp: false` (`M/StreamDestinations.swift:147-180`). The core already encodes HEVC on Apple (`N/modules/EncoderPolicy.h`, `VideoToolboxGpuVideoEncoder.mm`). |
| IO-28 | Stream at 24/30/50/60 fps | `OutputFpsOptions`, `StudioViewModel.cs:1846` | Every row sends `"fps": 30`; Settings says "Follows the canvas at 30 fps". |
| IO-30 | Stream bitrate 0.5 to 80 Mbps | `NormalizeOutputTargetBitrateMbps` clamp | Slider 1 to 20 (`M/ProductionSettings.swift:77`). Core clamps 0.5 to 80 (`N/core/MediaCore.cpp:2618`). |
| IO-29 | Stream size different from the canvas | "Stream render size" picker | Follows the canvas. See the finding below. |
| IO-26 | Pick a platform preset | `W/Services/StreamingProfileCatalog.cs` (7 entries) | None. |
| IO-46 | 50 fps canvas | Canvas FPS 24/30/50/60 | 60/30/24 (`M/ProductionSettings.swift:76`). |
| IO-24 | HLS push with the https certificate checked | Same shared args builder | HLS works; https is not verified on either platform. |
| IO-45 [OPS-40] | Be told when settings exceed what the machine handles well | `W/Services/GpuTierPolicy.cs` (VRAM bands, refuses unless a switch is on) | Nothing. Chip class exists only in telemetry (`M/TelemetryPayload.swift:96`). |
| IO-17, IO-32 | AV1; encoder choice | NVENC only | os-limited: no AV1 encoder on Apple Silicon, VideoToolbox is the only encoder. Keep the read-only line and the disabled AV1 entry with its reason. |
| status | See how each destination is being encoded and whether pictures are lost | Core publishes it; the Windows shell does not show `encodePath` either | Diagnostics shows status, frames, retries, bitrate (`M/Diagnostics.swift:1383`); not `encodePath`, `framesPacerRejected` or `coalescedFrames`. |

**Finding that changes IO-29.** The core has one Program size. `startProgramOutput` writes `streamOutputProfile`
width, height and fps into `outputWidth_`, `outputHeight_`, `outputFps_` (`N/core/MediaCore.cpp:2614-2617`), the same
fields `set-output-profile` sets, and the sender encodes whatever size the Program frame is
(`RtmpOutputSenderAdapter.cpp:1253`). So on Windows a stream size that differs from the canvas re-sizes Program
for every output when the stream starts. Windows does not have an independent stream size; it has a second
way to set the canvas. Matching the capability honestly needs new core work on both platforms.

**Stale Mac statements to remove.** `M/AppModel.swift:2843`, `M/SettingsPane.swift:126`, the header of
`M/OutputProfiles.swift` and the test `testShellOffersOnlyEncodableCodecs` (`M/ShellTests.swift:1203`) all assert
"HEVC is not shipped". The owner reversed that on 2026-09-20 and Apple HEVC shipped in the core on 2026-11-22
(`EncoderPolicy.h` header). The test must be rewritten, not deleted.

## 2. Operator jobs

1. Before a show, set the stream to what the platform asks for (YouTube 1080p60 at 12 Mbps) in one choice.
2. Send a high-bitrate H.265 SRT contribution feed to a venue or a cloud switcher.
3. Run a 50 fps show for a PAL-region client.
4. During the show, see at a glance that each destination is live, on the hardware encoder, and losing nothing.

## 3. macOS constraints and opportunities

- **One encoder family.** VideoToolbox H.264 and HEVC; no AV1 encode. CBR works for both at 1080p60 with
  `RequireHardwareAcceleratedVideoEncoder` (Phase 4 spike E-2, `docs/superpowers/plans/2026-11-22-mac-outputs-ingest-browser-phase4-outcomes.md`).
- **H.265 and AV1 are GPU-direct or refused** on both platforms (`N/modules/StreamStartAdmission.h`). H.264 may fall
  back to the raw pipe. The core reports capability `gpu-direct-stream-encode` (`N/core/CoreStateCapture.cpp:275`).
- **GPU-direct ignores the B-frames setting** (reordering is off; plan D2). Applies to Windows GPU-direct too.
- **No VRAM bands.** Unified memory; the usable class signal is the chip name (`machdep.cpu.brand_string`) and RAM.
- **HLS https cannot be verified by arguments.** ffmpeg 8.1.3 `hlsenc.c set_http_options` forwards no TLS option
  (measured against a throwaway CA, same outcomes doc, "Task 1 note").
- **Earlier ruling:** no 60 fps stream picker until GPU-direct encode exists. It exists now (O4, #1240-#1256), with
  the timestamp fix #1265 and the pacer fix #1292. The 2026-11-26 qualification still found at least one
  missing frame interval in every 60 fps stream run (`docs/qa/2026-11-26-mac-1.0.0-release-qualification.md`);
  that was before #1265 and #1292, and no quiet-machine rerun is recorded.
- **Opportunity:** the encoder export is already a separate blit into an IOSurface ring after the Program pass
  (plan D3). That blit is the natural place to scale for an independent stream size.

## 4. Proposed Mac workflow

Everything stays in the Settings tab; the Stream flyout in the Studio footer stays the live view. No separate
Production Settings window. The single "Outputs" card splits into **Stream** and **Recording**.

```
STREAM
 Preset        [ YouTube 1080p60            v ]   Custom when any field below is edited
 Codec         [ H.264 | H.265 ]  AV1 (not available on Apple Silicon)
 Frame rate    [ 24 | 30 | 50 | 60 ]              never above the canvas rate
 Size          [ Same as canvas v ]               720p / 1080p / 1440p, never above the canvas
 Bitrate       [ 12.0 ] Mbps  (-)(+)              0.5 to 80
 Enhanced RTMP [x]                                shown only for H.265 with an RTMP row enabled
 > Advanced    audio kbps, keyframe, rate control, H.264 profile, B-frames
 Encoder       VideoToolbox (hardware)
 ! This Mac (Apple M2, 8 GB): 4K canvas with a 60 fps stream may drop frames.

CANVAS
 Size [ 1920x1080 v ]   FPS [ 60 | 50 | 30 | 24 ]
```

Footer Stream flyout, one line per destination:

```
RTMP  live   1080p60 H.265  hardware  12.0 Mbps  lost 0
SRT   live   1080p60 H.264  software fallback (no free encoder)  lost 14
```

- **Preset** fills codec, frame rate, size, bitrate, audio kbps, keyframe, rate control, profile, B-frames. It
  never touches the destination URL or key. A preset asking for more than the canvas (1080p60 on a 30 fps
  canvas) fills the canvas value and says so in one line under the picker.
- **Frame rate** is sent as each destination row's `fps`; `streamOutputProfile.fps` stays the canvas rate, so
  Program is never re-rated (plan D5). 60 and 50 are offered only when the canvas runs at that rate.
- **Bitrate** is a number field with a stepper, not a slider: a slider over 0.5 to 80 cannot land on 4.5.
- **Changes while streaming** apply on the next start; the card shows "Applies when the stream next starts".
- **Errors.** A refused start shows the core's sentence on the destination row unchanged. The advisory is a
  yellow line; it never disables a control and there is no override switch (owner decision 7).
- **Keyboard.** Standard form tabbing; pickers are segmented controls or pop-up menus; no new shortcuts.

**Differs from Windows:** fps is per destination row instead of a second render rate; the GPU advisory warns
and never hides choices; H.265 and 60 fps appear only when the core reports GPU-direct; encode path and loss
are shown per destination; B-frames and H.264 profile are labelled "software path only" where true.

## 5. Behaviour that must be identical to Windows

- Preset ids, labels and values (`StreamingProfileCatalog`): the same seven entries.
- Wire fields on destination rows (`fps`, `targetBitrateMbps`, `videoCodec`, `allowEnhancedRtmp`, encoder fields) and
  the SRT row carrying no advanced encoder fields.
- Refuse, never downgrade: result codes and sentences come from `StreamStartAdmission.h`. The Apple sentence for
  `no-hardware-encoder` is already platform-specific in the core; the shell must not reword it.
- Bitrate clamp 0.5 to 80, one decimal. Canvas fps set 24/30/50/60.
- Remote control: the manifest has no stream-option or canvas actions (only `transport.stream.*` and
  `settings.programBuffer.set`, which belongs to C1), so nothing to add.

## 6. What must be built, by layer

- **Mac shell (most of the work).** `M/OutputProfiles.swift`: stream codec, fps, size and Enhanced RTMP join
  `StreamEncoderSettings`. `M/StreamDestinations.swift destinationSettings`: stop hard-coding fps, codec and
  `allowEnhancedRtmp`. `M/ProductionSettings.swift`: fps choices, bitrate range, `streamRecipeLabel` (hard-codes
  "p30 H.264"). `M/SettingsPane.swift`: the cards above. `M/ShellPrefs.swift`: new optional fields.
  `M/StudioFooter.swift`: destination lines; line 473 prints "H.264" for a recording set to H.265.
  New pure files: a preset table and a chip-class advisory policy reusing `TelemetryMachineClass.gpuTier`.
  `M/NdiOutput.swift:98` pins NDI to 30 "until the stream fps picker"; this unblocks IO-38 in C14.
- **Shared core, independent stream size (only if decision 1 says build).** New optional `width`/`height` on a
  destination row; `CompositorRenderPlan` carries an encoder export size. **Shared-code change:** Windows
  ignores the fields until D3D11 adopts them, and the Windows shell would need to stop sending its stream size
  in `streamOutputProfile`.
- **Metal.** Scale in the encoder-export blit (`MetalCompositorAdapter`, the IOSurface ring).
- **Packaging.** If decision 3 picks the patch: `scripts/build-macos-ffmpeg.sh` patches `hlsenc.c` to forward
  `tls_verify`/`ca_file`; the builder passes `tlsCaFile` for `https://` HLS (`N/modules/RtmpFfmpegArgs.h:190`,
  shared file, Mac-only effect while only the Mac passes the bundle).
- **Contracts.** Optional: a shared preset fixture so the two catalogs cannot drift.
- **Mac Zoom engine, remote control:** nothing.

## 7. How it is verified

- Shell tests: every preset produces the expected row fields; fps never exceeds the canvas; bitrate clamps;
  H.265 is offered only with the capability; the advisory policy by chip string (pure).
- Core tests already exist for admission and pacing (`ProgramStreamClockTest`, `RtmpFfmpegArgsTest`); add
  render-plan and wire tests for the stream size if built.
- Stream evidence per combination with `scripts/validate-gpu-encode.mjs` on a quiet Mac: decoded codec, size,
  received frame count, bitrate within tolerance (`--check-bitrate` at 40 and 80 Mbps), `framesPacerRejected` 0,
  `encodePath` gpu-direct. Combinations: H.264 and H.265 at 30/50/60 over RTMP, SRT, HLS.
- 50 fps canvas: `scripts/mac-show-drill.py` at 50 with a stream and a recording; recorded and received rate 50.
- HLS: the throwaway-CA server from the Phase 4 spike must be refused; a valid certificate must upload.
- Independent size: decode the stream and compare a frame to Program scaled; Program size unchanged in the
  snapshot before and after the start.
- **Needs hardware or a live session:** per-frame 60 fps acceptance (after C1); advisory thresholds on a base
  M-series Mac; one real YouTube or Twitch ingest for H.265 over Enhanced RTMP.

## 8. Size, dependencies, order

- **M** for the shell work (presets, codec, fps, bitrate, 50 fps, advisory, status). No dependency; can start now.
- **+M** for independent stream size (core, Metal, a Windows follow-up). **+S** for the HLS patch.
- Claiming 60 fps streaming as accepted waits for C1 (Program buffer). The picker itself does not.
- Unblocks C14 IO-38 (NDI at 60 fps). Suggested order: shell options, then HLS, then stream size.

## 9. Decisions for the owner

1. **Independent stream size.** (a) Build a real one: scale at the encoder export, smaller than or equal to the
   canvas, Mac first, Windows follows. (b) Copy Windows: the stream size re-sizes Program. (c) Leave "same as
   canvas" and record the gap. **Recommend (a)**; (b) changes the recording and every other output mid-show.
2. **60 fps stream picker timing.** (a) Ship it now, shown when the core reports GPU-direct, default stays 30,
   and no 60 fps claim in release notes until C1 acceptance passes. (b) Hold the picker until C1 passes.
   **Recommend (a)**: the earlier ruling's condition is met and H.264 60 fps passed the average gate.
3. **HLS https.** (a) Patch the pinned ffmpeg and verify. (b) Refuse `https://` HLS on Mac with a sentence.
   (c) Keep uploading unverified and say so on the row. **Recommend (a), with (c)'s warning line until it lands**,
   and a Windows issue for the same defect.
4. **Advisory bands.** Proposed: warn on a base chip (M1 to M4, no suffix) or 8 GB RAM for a 4K canvas, a
   1440p-or-larger canvas with a 60 fps stream, or streaming while recording ISOs; no warning on Pro, Max or
   Ultra. These are guesses until measured. **Recommend** shipping the mechanism with these bands and
   correcting them from a drill on a base Mac.
5. **Presets beyond Windows.** Add H.265 or SRT presets on Mac? **Recommend no**: keep the seven, identical.
6. **H.265 without Enhanced RTMP.** Windows refuses at start. Mac could also show the checkbox requirement
   before start. **Recommend** the inline hint plus the same refusal.

## 10. Not verified

- Nothing was built or run for this spec.
- Whether 60 fps streams meet per-frame delivery after #1265 and #1292 on a quiet machine.
- 50 fps on the Metal pacer, with the Program buffer, and with 30/60 fps Zoom sources.
- Whether H.265 is admitted over SRT and HLS on the Mac GPU-direct path the same way as over RTMP (the
  compatibility check read is RTMP-specific).
- Whether the destination row's bitrate is clamped to 80 in `readOutputDestinationSettings`.
- Whether the Mac shell shows the core's refusal sentence verbatim today.
- Whether Windows' ffmpeg verifies https HLS by default.
- Apple encode-engine counts per chip class and any limit on simultaneous VideoToolbox sessions.
- Whether the Windows shell re-sends the canvas profile after a stream start (which would flip Program size back).
- The exact layout of the Mac footer Stream flyout; only its recipe line and the Diagnostics rows were read.
