# Trial output watermark: the D3D11 stage, the ISO feeds and the shell side (platform phase 2, Tasks 7 and 8)

**Inactive in v1.6.0:** the release launch gate is `off` (`native-shell/LicenceGate.props`), so licensing is dormant and no launch
asks for the mark ([`cvp-licence.md`](cvp-licence.md) "Build policy"). The stage ships and is tested; it runs only with the gate on.

A trial core marks **every output** and **no monitor**. The protocol (launch-only, sticky, clear for good) is
[`cvp-licence.md`](cvp-licence.md) P2; the image, placement and CPU reference blends are
`native/src/compositor/OutputWatermark.h` (Task 6). This page is the Windows compositor stage, the ISO feeds (Task 8)
and how the shell asks for it and clears it across respawns (Task 8). Since L3 a trial launch sets
`MediaCoreSupervisorOptions.OutputWatermark` (`LaunchLicence.OutputWatermark` through `CreateBridge`, Task 9), and the shell's
`RunningLicence` calls `ClearOutputWatermarkAsync` when a seat is granted while running (Task 11,
[`cvp-licence.md`](cvp-licence.md) "While running"). A licensed or dev launch never sends `outputWatermark: "trial"`.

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

**CPU thumbnail fallbacks (fix round 1; L2 landing C1).** Three outputs fall back to the 320x180 CPU thumbnail when no
NV12 tap is on the frame: a Program recording at any size but the 1080p tap (`MediaFoundationEncoderAdapter`; a 4K
canvas recording is one), NDI Program's last resort (`PREVIEW-THUMBNAIL`) and the FFmpeg raw stream without NV12
(`RtmpOutputSenderAdapter`); the SHM virtual camera publisher's `publish(frame)` and the webcam-framer camera path
(`AsyncVirtualCameraPublisher`, a framer tick without NV12) have the same fallback. `preview` stays clean (it is the
Studio thumbnail), so on a trial the frame an output is handed carries `outputPreview`: a copy of `preview` with the CPU
reference blend at the thumbnail's own size (`markOutputThumbnail`, `Interfaces.h`). It is filled wherever a thumbnail
can come from, buffered **and** unbuffered:

- the D3D11 compositor, when it reads `preview` itself (unbuffered, `!skipCpuReadback`);
- `MediaCore::renderSyntheticTick`, right after `fillSyntheticProgramFramePreview` draws MediaCore's own CPU composite
  (the GPU compositor leaves `preview` empty when buffered, the production default);
- every frame MediaCore hands to outputs: the video output tick's frame (buffered packet or not) and the direct path's
  `work.programFrame` (`markOutputThumbnailForTrial`).

**Buffered (the production default, fix round 2).** The real Program-buffer packet the outputs receive carries **no**
CPU thumbnail and no `programFullBgra`: the compositor reads `preview` only unbuffered and `D3DProgramBuffer` never
sets it. So the fan-out mark is a no-op on it (there is nothing clean to leak either) and covers any future producer
that puts a thumbnail on a packet. What a buffered Program recording muxes, traced and proven end to end
(`D3D11OutputWatermark.BufferedFourKCanvasProgramRecordingThroughTheRealRecorder`: the production D3D11 compositor on
the hardware GPU (WARP misses every 4K playout deadline), real Program buffer,
real Media Foundation recorder, a 3840x2160 canvas):

- at the default recording size, 1920x1080 (`recordingOutputWidth_`), MediaCore routes the slot NV12 (`programNv12`)
  and the writer muxes it: the pinned 1080p scale-blit of the output copy, so marked on a trial and passed through
  byte for byte licensed;
- at the canvas size when it is not 1080p (for example 3840x2160 on a 3840x2160 canvas), MediaCore asks the buffer for
  its **Program-size NV12** (#1521, `programSizeNv12`), converted from the same output copy as the 1080p tap, so it is
  marked on a trial and passed through byte for byte licensed. The recording memory budget prices it as NV12 and each
  ISO at its own size; when the requested queue still does not fit, the recording runs at the deepest queue that does,
  named in the recording warning (`RecordingQueuePolicy::fittingDepth`);
- at any other size (neither 1080p nor the canvas) the packet has no picture the writer can take, so it muxes no
  video, trial and licensed alike: nothing clean reaches the file.

It is idempotent (an existing `outputPreview` is kept) and independent of compositor support (a core with no stage
still marks the CPU fallbacks and the ISO feeds). The adapters read the thumbnail only through `programOutputThumbnail` /
`programOutputFallbackPixels`, which return `outputPreview` when it exists and the very same `preview` object
otherwise. Licensed: one atomic load of a null image per output frame; `outputPreview` stays empty, no copy, no blend
(counter `cpuPreviewMarks` stays 0).

**Two structural guarantees a new output inherits** (`native/tests/OutputWatermarkTest.cpp`):

- `OnlyMonitorAndUiCodeReadsTheCleanPreview` scans every source file under `native/src`: a direct `.preview` /
  `->preview` read is allowed only in an allow-listed producer or monitor/UI file, and in `core/MediaCore.cpp` only in
  three named functions (`enqueueProgramFramePreviewEvent`, `applyColourSample`, `renderSyntheticTick`), each with its
  reason; it also requires the synthetic fill to be followed by the mark and both fan-out points to mark. Anything
  else is an output and must use the helper.
- `CompositorOutputTapsReadOnlyTheOutputSource` scans `D3D11CompositorAdapter.cpp` function by function (one-liner and
  K&R-brace headers included): any use of `renderTarget_` other than a null check (`.get()`, `.Get()`, passing it, an
  alias) is allowed only in `ensureRenderTarget`,
  `readProgramPixelSignature`, `readProgramFramePreview`, `exportSharedTexture` (monitors and signature, clean by
  design), `applyOutputWatermark` (the stage) and, in `renderImmediate`, exactly the licensed `outputSource =
  renderTarget_.get()` and the Program buffer's display argument. The vcam, encoder and buffer NV12 taps must take
  `outputSource`. A new tap that reads the render target directly fails the scan.

The Studio key preview (an operator monitor) never reuses a marked key target: on a trial it redraws the clean key
composite (at most every second Program frame, only while the shell holds its lease).

ISO feeds are marked by the encoder (Task 8), each at its own size: see "ISO feeds" below.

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
- State: `On` as soon as `setOutputWatermark(image)` stores the image (the handshake echo is therefore `trial` before the
  stage exists); the render thread prepares the stage on the next frame and corrects the state to `Unavailable` if that
  fails. `Off` after a clear, `Unavailable` on any failure. One `[output-watermark] state=... reason=...` log line per
  transition, never per frame.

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
- An `apply`, key-draw or slot fault recovers on the next frame the fault clears. A **prepare** failure is not retried:
  the stage stays `Unavailable` (outputs clean, loud warning) for the rest of that core process, until a clear.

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

## Hardware GPU identity (`native/tests/D3D11OutputWatermarkHardwareCaptureTest.cpp`)

WARP goldens prove WARP. `D3D11OutputWatermarkHardware.CaptureTapHashesOnTheDefaultAdapter` repeats the golden plan on
the default hardware adapter and prints every tap's SHA-256. It is opt-in (`COREVIDEO_TEST_HARDWARE_GPU=1`) and skips
on WARP or the Basic Render Driver. The gate: the same harness, built at the commit before the stage existed and at
this branch's HEAD with the watermark off, must print identical hashes.

Run 2026-12-21 on the owner's PC: NVIDIA GeForce RTX 4090 (`0x10de:0x2684`), driver 32.0.16.2147, Release,
`corevideo-native-tests` built serially (one compile job). Baseline `0936b462f` captured twice, candidate `81be64c4`
once (harness SHA-256 `5DEA17DC...2EC6C5` in both trees). All three runs printed the same 5 hashes:

| Tap | SHA-256 |
|---|---|
| unbuffered vcam NV12 | `3e602273efdb4667c09e450e7bb14c78c48cb9c5e059c95035563c8aec210a81` |
| unbuffered encoder BGRA | `e4edbe5ce2b6d13d41fedba5ee1aad10de4de6c940d0faf87373fffd185e64f6` |
| buffered slot NV12 | `3e602273efdb4667c09e450e7bb14c78c48cb9c5e059c95035563c8aec210a81` |
| buffered encoder BGRA | `e4edbe5ce2b6d13d41fedba5ee1aad10de4de6c940d0faf87373fffd185e64f6` |
| NDI graphics key BGRA (1920x1080) | `e1790b9c03e8b6b0b79bd322c1717e5a717d13224775b6e0866013e9d1cf786c` |

This proves frame content only. The captures logged `[program-buffer-miss]` lines (the harness is not paced), so it
says nothing about real-time cost (see Render cost) or where the visible mark sits (Task 13).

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

## ISO feeds (Task 8)

Each ISO feed is marked by its encoder sink, at the size its writer encodes, after the conform and before the encoder.
`native/src/modules/IsoOutputWatermark.h`:

- `IsoWatermarkSlot`: an atomic `shared_ptr` to the image. `IEncoderSink::setIsoWatermark` sets it (MediaCore's command
  thread, at launch; `nullptr` on clear); each ISO writer reads it **once per frame**, when it writes that frame, so a
  clear takes effect on the next frame each writer encodes (frames already written stay as they were).
- Media Foundation (`writeIsoVideo`): a Zoom I420 feed is converted (or conformed, #482) into the file's own NV12 buffer
  at the writer's opened size; on a trial `markIsoNv12` blends it there at `watermarkPlacement(openedWidth,
  openedHeight)`. It is byte for byte `blendI420` on the same picture as I420: luma in place, only the rect's chroma
  blocks de-interleaved into a few-KB scratch and written back. A BGRA capture feed (shared with Program and the
  monitors) is copied into the file's own scratch on a trial and marked with `blendBgraPremultiplied`; licensed it is
  written from the frame itself, as before.
- The stub encoder (`StubRecordingEncoder.cpp`) "encodes" each I420 feed at its own size with `markIsoI420` on a private
  copy, so the portable stub gate covers the I420 stage. It has no writer; the encoder input is visible only through the
  test seam.
- **Licensed:** one atomic load of a null pointer per ISO frame. No blend, no copy, no allocation (counters
  `isoWatermarkCountersForTest` stay 0, and the BGRA feed reaches the encoder from its own frame's address).
- Cost on this PC (Release, CPU): `markIsoNv12` 0.45 ms per 1920x1080 frame, 0.19 ms at 1280x720, 1.7 ms at 3840x2160,
  on that file's own writer thread (never the render, dispatch or audio thread). Eight 1080p60 ISOs: about 27 ms of CPU
  per second each, spread across eight writer threads. A trial BGRA capture feed adds one frame copy per frame.

**Tests** (`native/tests/IsoOutputWatermarkTest.cpp`):

- `OffLeavesIsoBytesIdentical`: the SHA-256 of what each Media Foundation ISO writer hands its encoder (two Zoom I420
  feeds at 1920x1080 and 1280x720, a 640x360 BGRA capture feed, frames 0-2), **captured before any ISO watermark code
  existed** (commit `3d573165c`, `.superpowers/.../task-8-golden-capture.log`): `9bba4309...b584` (1080p),
  `ecc0b14a...898d` (720p), `de96fc19...428a` (capture). Also: zero counters, and the capture feed is not copied.
  The seam is `native/src/modules/IsoEncoderInputSeam.h` (an observer pointer, null in production).
- `EachIsoFeedMarkedAtItsOwnSize`, `OffLeavesStubIsoBytesIdenticalWithNoCopy`, `ClearTakesEffectOnNextIsoFrame`: the
  stub sink (portable, the stub gate).
- `MediaFoundationMarksEachIsoFeedAtItsWriterSize` (each feed's trial bytes equal its licensed bytes plus the CPU
  reference blend at its own size), `MediaFoundationMarksAConformedFeedAtTheWriterSize` (640x360 frames conformed into a
  1280x720 file are marked at 1280x720), `MediaFoundationClearLeavesLaterIsoFramesClean`, and
  `Nv12MarkIsBlendI420ByteForByte` (1080p, 720p, 2160p, 360p).

## The shell side: launch, clear, respawn (Task 8)

- `MediaCoreSupervisorOptions.OutputWatermark` (default false). While it is set and not cleared, every handshake the
  supervisor sends carries `"outputWatermark": "trial"`; licensed handshakes are byte-identical to before.
- **The bootstrap line.** The real core announces itself with an unsolicited `handshake` line at startup, and the
  supervisor adopts that profile without sending its own handshake. A trial supervisor does not: it ignores the bootstrap
  line and sends the explicit handshake at once, so the core always receives the field. That launch handshake is
  `{id, type:"handshake", outputWatermark:"trial"}` and nothing more (fix round 1): a licensed core adopts its bootstrap
  line and is sent no handshake, so it never gets the F.0 `graphicsCatalog: "fetch"` opt-in, and neither does a trial
  (spec 8.6: the full product, only watermarked). Its reply budget is twice `HandshakeRequestTimeoutMs`, the licensed
  path's bootstrap wait plus its explicit handshake.
- `ClearOutputWatermarkAsync(CancellationToken)` (supervisor; `MediaCoreBridgeService` passes it through) marks the
  supervisor cleared for good and, when the running core's handshake carried `trial`, sends it one
  `set-output-watermark {"enabled": false}`. A second call sends nothing. A clear that lands while a trial handshake is
  in flight is sent as soon as that handshake completes, after the call returned: if that send fails, the supervisor
  raises `OutputWatermarkClearFailedStatus` on `StatusChanged` and the next call retries (the core stays marked, never
  clean). It is asynchronous and only writes one command to the core's stdin: no render, output, audio or UI-thread
  path waits on it. If the core refuses or the write times out, it throws, and the next call tries again. It is also on
  `IMediaCoreBridge` (a no-op default for fakes).
**The launch window (spec 8.2, L2 landing I1).** The core's watermark decision closes at the **first** of:

1. an explicit `handshake` (it decides: `trial`, or off when the field is absent);
2. the first command other than `handshake` or `ping` (`JsonRpcServer::handle`);
3. the first Program frame delivered to an output (the video output tick or the direct path, when an output
   destination or a recording takes the frame).

After it closed, a `handshake` asking for `"outputWatermark":"trial"` is refused with `watermark-only-at-launch`, in
every case (asking again while the watermark is already on is answered `trial`, not refused). This holds for a licensed
production core too, which adopts no handshake (the shell takes its bootstrap line) and so used to keep the window open
for its whole life. A Program frame that is only rendered (the render thread runs from startup, before any shell can
handshake) does not close it: closing there would refuse every trial launch. A trial shell always handshakes before any
other command.

- **Respawn.** Each core process decides at its own launch window (above). After a clear, every respawn
  handshakes without the field (the new core starts clean and is never sent a clear); before a clear, a respawn
  handshakes with `trial`, so a crash mid-show never drops the mark.
- `EngineHostBootstrap.CreateBridge(bool interactive, bool outputWatermark)`: every L2 caller passes `false`. A trial
  launch always uses the direct core: the opt-in engine host handshakes the core itself and has no watermark field, so
  the supervisor refuses `EngineHost` together with `OutputWatermark`, and a trial with `COREVIDEO_ENGINE_HOST=1` logs
  one line (`EngineHostBootstrap.TrialSkipsEngineHostLogLine`) and uses the direct core. Carrying the field through the
  host (launch argument, attach-reply state, a licensed shell clearing a still-marked retained core) is a ranked
  `docs/BACKLOG.md` row that blocks #961 shipping and L3 wiring the option.
- Snapshot: `NativeMediaCoreCompositorState.OutputWatermark` (`OutputWatermarkFact { State, Reason }`) parses
  `compositor.outputWatermark`; null from a core before P2.
- Tests: `native-shell/CoreVideoPro.MediaCore.Tests/OutputWatermarkHandshakeTests.cs` (a node fake core that traces every
  request): the handshake carries `trial` only with the option (and a trial does not adopt the bootstrap line), the
  clear is sent once (and not at all by a licensed supervisor or before the core runs), respawn after a clear has no
  field, respawn before a clear has `trial`, and the fact parses every state.

## Unverified

- GPU execution time of the copy and quad (the bench measures render-call CPU time and buffer delivery, not GPU timestamps).
- The mark on real show frames and a real NDI receiver (Task 13, Task 15 drill). NDI's and the raw stream's thumbnail
  fallbacks are covered by the shared helper and the source scan, not end to end (they need the NDI runtime and FFmpeg).
- The multiview SRT output and the WHIP remote video stay clean: they are treated as monitors (the TD's multiview), not
  Program outputs. An owner ruling would settle it.
- Off versus `main`: the off run is this branch with no image set (one atomic load per frame, byte-identical outputs);
  the bench does not exist on `main`, so no separate `main` run was made.
- The Studio key preview on a trial redraws the clean key composite every preview tick (the key target carries the
  mark): trial-only GPU work, not in the render-cost table (the bench had no key destination).
- `unsupported` (a core whose compositor has no stage: the stub, Metal until L4, or a Windows machine where
  `createD3D11Compositor` fails and the factory falls through): the CPU fallbacks and ISO feeds are marked, but the GPU
  Program outputs (vcam, encoder texture, buffer NV12) run clean. Nothing refuses the show yet: since Task 11 a trial whose core
  reports `unsupported` is a loud watermark mismatch (launch.log `licence: WATERMARK MISMATCH`, the Account page), but no gate
  stops it (an open item for L3).
- ISO: the mark in a real recorded ISO file decoded back (the tests check the bytes handed to the encoder, not the
  decoded MP4), the GPU conform path on another GPU, and a real show's eight ISOs at once on a trial.
