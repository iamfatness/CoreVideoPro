# Trial output watermark: the D3D11 stage (platform phase 2, Task 7)

A trial core marks **every output** and **no monitor**. The protocol (launch-only, sticky, clear for good) is
[`cvp-licence.md`](cvp-licence.md) P2; the image, placement and CPU reference blends are
`native/src/compositor/OutputWatermark.h` (Task 6). This page is the Windows compositor stage. In L2 nothing turns it on:
no shell or launch path sends `outputWatermark: "trial"` until L3 (Task 11); only tests set it.

## What carries the mark

The mark is drawn on a **copy** of Program, never on Program. `renderImmediate` decides one `outputSource` after the
composite and the NDI graphics-key pass:

| Reads `outputSource` (marked on a trial) | Reads `renderTarget_` (always clean) |
|---|---|
| virtual camera tap (`exportVcamSharedTexture`), and so the Zoom send | `exportSharedTexture` (the Program monitor, unbuffered) |
| encoder shared texture (`exportEncoderSharedTexture`): stream, recording | `readProgramPixelSignature` (the Studio pixel signature) |
| Program-buffer slot NV12 (`D3DProgramBuffer::submit` output copy): recording, NDI Program, vcam when buffered | `readProgramFramePreview` |
| NDI graphics key: the mark is drawn on the key target (premultiplied), the tap publishes it in straight alpha | the buffer's display copy: shell display branch and multiview branch |
| the CPU thumbnail fallbacks (`ProgramFrame::outputPreview`, below) | `ProgramFrame::preview` (Studio thumbnail, colour sample, preview events) |

**CPU thumbnail fallbacks (fix round 1).** Three outputs fall back to the 320x180 CPU thumbnail when no NV12 tap is on
the frame: a Program recording at any size but the 1080p tap (`MediaFoundationEncoderAdapter`), NDI Program's last
resort (`PREVIEW-THUMBNAIL`) and the FFmpeg raw stream without NV12 (`RtmpOutputSenderAdapter`); the SHM virtual camera
publisher's `publish(frame)` and the webcam-framer camera path (`AsyncVirtualCameraPublisher`, a framer tick without
NV12) have the same fallback. `preview` stays clean (it is the Studio thumbnail), so on a trial
the compositor also fills `outputPreview`: a copy of `preview` with the CPU reference blend at the thumbnail's own size
(`markOutputPreview`, only when `preview` was read: unbuffered, `!skipCpuReadback`). Those adapters read the thumbnail
only through `programOutputThumbnail` / `programOutputFallbackPixels` (`Interfaces.h`), which return `outputPreview`
when it exists and the very same `preview` object otherwise. Licensed: `outputPreview` stays empty, no copy, no blend
(counter `cpuPreviewMarks` stays 0). `OutputWatermark.OnlyMonitorAndUiCodeReadsTheCleanPreview` scans every source file
under `native/src`: a direct `.preview` / `->preview` read is allowed only in an allow-listed producer or monitor/UI file
(each with its reason in the test); anything else is an output and must use the helper.

The Studio key preview (an operator monitor) never reuses a marked key target: on a trial it redraws the clean key
composite (at most every second Program frame, only while the shell holds its lease).

ISO feeds are marked by the encoder (Task 8), each at its own size.

## The stage: `native/src/modules/D3DOutputWatermark.h`

- `prepare(device, image, error)`: immutable premultiplied BGRA image texture (one mip), the compositor's full-viewport
  vertex shader, a bilinear pixel shader and the premultiplied "over" blend (`ONE`, `INV_SRC_ALPHA` on colour and alpha).
  Creation calls only (about 2 ms on WARP, once per process, logged as `[output-watermark] stage prepared ... cost_us=`).
- `apply(context, program, w, h)`: `CopyResource` into the stage's own texture (same format and size; allocated on the
  first trial frame and on a size change), then one quad at `watermarkPlacement(w, h)`. Returns that texture, or
  `nullptr` on any failure.
- `drawOnto(context, rtv, w, h)`: the same quad onto another target (the NDI key).
- **Sampling.** The shader does the bilinear itself (four `Load`s, full-precision weights, texel centres aligned,
  clamped at the edge), exactly the CPU reference's sample. The sampler's linear filter has an 8-bit sub-texel fraction
  (the D3D11 minimum; WARP's too) and measured 2 code values from the reference; the explicit bilinear measures within 1.

## Threading and state

- `setOutputWatermark(image)` (command thread, MediaCore under coreMutex): `std::atomic_store` of the image, then a
  revision counter bump. `outputWatermarkState()` (any thread) reads an atomic. Both are documented on `ICompositor`.
- The render thread adopts a new revision **at the start of `renderImmediate`** (`adoptOutputWatermark`): a frame is never
  half marked and the render path takes no lock. Licensed (never set, or cleared and adopted): one atomic load per frame.
- State: `On` once prepared (and while marking), `Off` after a clear, `Unavailable` on any failure. One
  `[output-watermark] state=... reason=...` log line per transition, never per frame.

## Fail open

Any failure (prepare, stage texture, `apply`, the key draw, or a Program buffer that cannot allocate an output copy)
gives: the clean frame on the affected outputs, `frame.warnings += "output-watermark-unavailable"` (on the frame
`render()` returns and, buffered, on the delivered frame), health `degraded`, state `Unavailable`. Never black, never a
stall, no retry storm.

- The state is settled **once per frame**, after every tap of the frame is known (`settleOutputWatermarkFrame`): any
  failure that frame means `Unavailable`, none means `On`. It stays `Unavailable` (one log line) until a frame succeeds,
  so it never flaps within a frame.
- A Program buffer that fails to allocate one slot's output copy latches **the whole buffer generation**
  (`outputCopyUnavailable_`): every slot then carries the clean NV12 and the warning, so the outputs never alternate
  marked and clean, and the failure logs once. A new generation (resize, restart) tries again.
- The stage recovers on the next frame the fault clears.

## The Program buffer split (`D3DProgramBuffer::submit(producer, displayTexture, outputTexture, frame, nv12, ...)`)

- `outputTexture == displayTexture` (licensed), or the frame needs no NV12: exactly as before, one copy, one texture.
- Otherwise the slot also holds an output copy with its own keyed-mutex pair (producer key 0 -> 1, preparation 1 -> 0,
  cycled together with the display copy, including the expired-slot path), allocated on that slot's first trial frame.
  `submitNv12` reads it; the display snapshot (shell and multiview branches) always reads the display copy.
- `submit` returns false when it could not carry the output copy; the frame already carries the warning.

## Memory

A trial adds, per Program size: the stage's copy (1 texture) and, buffered, one output copy per Program-buffer slot
(`depth + 3` = 6 at depth 3). At 1080p that is 7 x 8.3 MB = 58 MB of VRAM; at 4K, 7 x 33 MB = 232 MB. Each slot's
output copy is created on the render thread on that slot's first trial frame (texture, shared open, SRV; no device), and
logs its cost once: `[output-watermark] program-buffer slot output texture WxH generation=N cost_us=`. Licensed: none.

## Tests (`native/tests/D3D11OutputWatermarkTest.cpp`, WARP)

The production compositor on a WARP device (`createD3D11WarpCompositorForTest`) so the goldens do not depend on the GPU.

- `LicensedOutputsMatchPreStageGolden`: SHA-256 of the vcam NV12, the encoder texture and the slot NV12 for a fixed plan
  (bars, a still, a lower third; 1920x1080; buffered and unbuffered). **Captured on the tree before the stage existed**
  (commit `9b732024a`, `.superpowers/.../task-7-golden-capture.log`): `ef27bef3...751926` (both NV12 taps, one shader),
  `c1deb464...bbbf` (both encoder reads).
- `LicensedTakesNoExtraCopyOrAllocation`: test-seam counters (`outputWatermarkCountersForTest`) stay 0.
- `TrialMarksVcamEncoderAndSlotNv12`: inside the rect within 1 of `blendBgraPremultiplied` (+ `convertBgraToNv12` for the
  NV12 taps), every byte outside it identical to licensed.
- `TrialLeavesDisplayTextureAndSignatureClean`: display texture (unbuffered and the buffer's display copy), multiview,
  pixel signature and preview identical to licensed.
- `ClearRemovesMarkOnNextFrame`, `PlacementAt1280x720And3840x2160`, `PrepareFailureFailsOpenWithWarning` (fault seam
  `outputWatermarkFaultForTest`), `GraphicsKeyCarriesMarkOnTrial` (straight alpha within 1, colour within 2 where alpha
  >= 128, the rest of the key unchanged).
- Fix round 1: `TrialMarksTheOutputFallbackThumbnail` (outputPreview = clean preview + CPU blend; preview clean),
  `SlotOutputFailureLatchesUnavailableAndLogsOnce` (fault seam `kWatermarkFaultSlotOutput`: golden NV12 on every
  delivered frame, warning on delivered and returned frames, steady `Unavailable`, two state lines in the whole run),
  `StagePrepareFaultFailsOpenAndLogsOnce` (`kWatermarkFaultPrepare`); counter `stateTransitionsLogged` counts the
  `[output-watermark] state=` lines. Portable: `OutputWatermark.OutputFallbacksReadTheMarkedThumbnailOnATrial`,
  `OutputWatermark.OnlyMonitorAndUiCodeReadsTheCleanPreview` (structural, fix round 2); end to end:
  `EncoderRecordingSession.MediaFoundationThumbnailRecordingMuxesTheMarkedThumbnailOnATrial` and
  `AsyncVirtualCameraPublisher.FramerThumbnailFallbackCarriesTheTrialMark` (fix round 2).
- `DISABLED_RenderCostOnThisGpu`: the measurement below (hand-run, hardware GPU).

Two tap readers now open their reader device on the render device's own adapter (the vcam tap and `D3DGraphicsKeyTap`,
as `D3DProgramBuffer` and `D3DDecoupledExport` already did). Production's render device is the default hardware adapter,
so that is the same device as before; a WARP render device otherwise had no vcam or key tap.

## Render cost (measured)

Measured 2026-12-21 on this PC (the owner's): NVIDIA GeForce RTX 4090, driver 621.47, Release build (Release CRT,
`corevideo-native.exe` 8,041,472 bytes). `D3D11OutputWatermark.DISABLED_RenderCostOnThisGpu`
(`--gtest_also_run_disabled_tests`): the production compositor on the hardware adapter, Program buffer depth 3, the
bars workload at 1080p60 with every output tap on (`fullProgramReadback`), paced at 60 Hz for 120 s (7,200 frames) with
the watermark off, then on. `render_us` is the CPU wall time of `render()` (what the `[d3d-program]` line's `total_us`
measures); `slow` counts frames at or over the 8 ms `[d3d-program]` threshold. Two full runs, back to back:

| Run | Watermark | mean us | p50 | p95 | p99 | max | slow (>= 8 ms) | produced / delivered | underruns | stage copies | slot output textures |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | off | 326.0 | 306.8 | 467.7 | 550.5 | 22,288 | 1 | 7200 / 7195 | 0 | 0 | 0 |
| 1 | on | 341.0 | 321.3 | 478.6 | 557.3 | 29,320 | 1 | 7200 / 7195 | 0 | 7200 | 5 |
| 2 | off | 311.7 | 289.6 | 462.8 | 549.5 | 26,201 | 1 | 7200 / 7195 | 0 | 0 | 0 |
| 2 | on | 326.9 | 299.4 | 501.9 | 603.5 | 23,868 | 1 | 7200 / 7195 | 0 | 7200 | 5 |

- **Off** varies run to run by about 15 us mean (326.0 vs 311.7); it takes no stage copy and allocates nothing.
- **On** adds about 15 us mean and 10 us p50 of render-call CPU time (one `CopyResource` and one quad per frame, 7,200
  copies), 0 underruns, 0 overflows, 0 GPU-not-ready. The 5 slot output textures are the slots this run used (of the
  buffer's `depth + 3` = 6), each allocated once on its first trial frame.
- The one slow frame in every run is frame 1 (the encoder export's first-use wait, `vcam=20-23 ms` in its
  `[d3d-program]` line). On a trial, frame 1 also prepares the stage: `setup=4427` us, logged as
  `[output-watermark] stage prepared 590x156 image cost_us=4407`. That is once per process, at launch.
- The `[d3d-program]` line logs only frames at or over 8 ms, so on this GPU it fired once per run (frame 1) in both
  modes; the distribution above is the evidence.

## Unverified

- GPU execution time of the copy and quad (the bench measures render-call CPU time and buffer delivery, not GPU timestamps).
- The mark on real show frames and a real NDI receiver (Task 13, Task 15 drill). NDI's and the raw stream's thumbnail
  fallbacks are covered by the shared helper and the source scan, not end to end (they need the NDI runtime and FFmpeg).
- The multiview SRT output and the WHIP remote video stay clean: they are treated as monitors (the TD's multiview), not
  Program outputs. An owner ruling would settle it.
- Off versus `main`: the off run is this branch with no image set (one atomic load per frame, byte-identical outputs);
  the bench does not exist on `main`, so no separate `main` run was made.
