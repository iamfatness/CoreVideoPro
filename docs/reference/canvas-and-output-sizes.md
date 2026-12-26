# Canvas and output render sizes (#1612)

Owner rulings 2026-12-26: a canvas change never needs a restart; every output scales from whatever size Program renders to
its own render size, up or down, and is never black on a size mismatch; an encode that carries no Program picture is a loud
failure, never "producing" / "healthy".

## The canvas is the canvas

- **One writer.** `set-output-profile` (the shell's `BuildRequestedOutputProfile("canvas", CanvasResolution, ...)` in every
  production sync) is the only command that sets the Program canvas (`MediaCore::outputWidth_/outputHeight_`, snapshot
  `outputProfile`). `start-program-output`'s `streamOutputProfile` sets the **stream render size**
  (`MediaCore::streamOutputWidth_/Height_`) and never the canvas.
- **The #1612 root cause.** Until this change `startProgramOutput` wrote the stream profile's width and height into the
  canvas fields. The shell sends `set-output-profile` and then `start-program-output` in the same batch, so with any output on
  Program ran at the **stream** size while Settings showed the canvas. In the incident (Settings: canvas 4K, stream 4K HEVC
  GPU-direct over E-RTMP) Program ran at 3840x2160 and the RTMP sender encoded at 1920x1080 (the sender sized its encoder
  from the 1080p NV12 tap); the encoder's private BGRA copy was 1080p, `CopyResource` from the 4K Program texture into it
  does nothing at all (D3D11 requires identical sizes), and every frame encoded the copy's untouched black: 598 bytes for
  the first IDR, 84 bytes a frame on average, while the destination said `ok`. Setting the stream to 1080p then "fixed" it
  only because that also dragged Program down to 1080p (and Settings kept saying 4K).
- **Live.** Program follows the canvas on the next frames: the compositor sizes its render target from each plan
  (`ensureRenderTarget`) and the Program buffer rebuilds at the new size (`ensureProgramBuffer`). No restart, with outputs
  stopped or running. While outputs run they keep running at their own sizes (below); the stream holds through the frames
  in which the new encoder export is not ready yet (`RtmpOutputSenderAdapter::resolveGpuEncodePath`: a running GPU-direct
  stream never flips to the CPU path because one frame has no encoder texture - for H.265 that relaunch would be refused
  and latched).
- **Settings shows the running canvas.** The summary under the canvas picker is the size of the frame Program composed
  (`TransportStatusFormatter.RunningCanvasSummary`: "Running · 3840x2160 · 60 fps", "Not running" before the first frame),
  never the saved value. The footer's PROGRAM value is the same composed size.

## Every output scales from Program

| Output | Its size | How it gets Program at that size |
|---|---|---|
| Stream (RTMP/RTMPS, SRT, HLS), GPU-direct | the stream render size (`OutputDestinationSettings::width/height`, filled from `streamOutputProfile`; a destination's own size wins) | `MediaFoundationGpuVideoEncoder` copies the Program-sized encoder texture into a private copy **of the texture's size**, rebuilt when the Program size changes, and the video processor scales it into the encoded frame (`gpuEncodeFitRect`: same shape fills the frame; another shape is centred with black bars, never stretched). A size the device cannot process makes the encoder unhealthy (the supervisor restarts the sender), never a black encode. |
| Stream, GPU-direct on macOS | the Program tap's size, as before | VideoToolbox is not yet proven to scale an IOSurface of another size, so the Mac session is not sized from the render size (Mac lane, advisory). |
| Stream, CPU fallback | the stream render size | FFmpeg reads the 1080p NV12 tap and scales it (`RtmpFfmpegArgsConfig::outputWidth/outputHeight`, one `scale=` in the colour filter chain, BT.709 limited kept). |
| Program recording 1920x1080 | 1080p | the 1080p NV12 tap (the Program buffer's shader samples the whole Program into a 1920x1080 target). |
| Program recording, any other size | the recording render size | the Program buffer's sized NV12 tap, made **at the recording's size** (`CompositorRenderPlan::programSizeNv12Width/Height`), scaled from Program. Until #1612 it existed only when the recording equalled the canvas; a 720p recording of a 4K canvas fell back to the 320x180 preview thumbnail. A canvas change mid-recording no longer skips frames. |
| Virtual camera, NDI Program, Zoom feed | 1920x1080 | the 1080p NV12 tap. |
| ISO | per source | the source's own frames; Program size does not apply. |

The 1080p and sized NV12 taps stretch to their target (their shader samples the whole Program); every shipped canvas and
render size is 16:9, so that is the identity of shape. The GPU encoder keeps shape explicitly because a Program texture can
reach it at any size.

## Loud failure: an encode with no Program picture

`modules/EncodedPictureWatch.h` (per GPU-direct sender, pure, unit-tested) looks at the last 3 s:

- the encoded video's average bytes per frame against a floor (2 % of the target's per-frame budget, never under 160 bytes;
  8 Mbps at 60 fps = 333 bytes), and
- the 1080p Program tap's luma, sampled on a 32x18 grid every frame: did it have a picture (not flat black) and was it
  changing.

Verdict (`outputSenderSession.senders[].videoPicture.state`): `ok` (above the floor), `static` (under the floor while Program
was still or black - a slate, a hold, a fade; never flagged), `blank` (under the floor while Program moved), `unknown` (not
enough window). `blank` sets the sender's `destinationHealth` to `warning` (so its lifecycle reads `producing` / `degraded`,
never `healthy`), `lastResultCode` `encoded-picture-blank`, logs one `[stream-picture] ... BLANK` line, and adds the
destination to `operatorAlerts.outputsWithoutPicture`. The Studio footer's STREAM cell reads **No picture** in red; control
state's `alerts.outputsWithoutPicture` lists the destinations. All clear as soon as the encode carries Program again.

A static Program that encodes to black is not caught by bytes (it is indistinguishable from a real slate); the GPU encoder
cannot produce that case any more (its copy always matches the texture, or it goes unhealthy).

## Tests and drill

- Core: `MediaCoreCommand.ACanvasChangeResizesProgramLiveThereAndBack`, `AStreamRenderSizeNeverResizesTheCanvas`,
  `ADestinationsOwnRenderSizeIsNotOverwrittenByTheStreamProfile`, `OutputSenderAdapter.AGpuDirectStreamEncodesAtItsRenderSizeWhateverProgramRenders`,
  `EncoderRecordingSession.ARecordingOfAnotherSizeThanTheCanvasTakesTheSizedTapAtItsOwnSize`, `EncodedPictureWatch.*`,
  `GpuEncodeFitRect.*`.
- Real GPU (Windows, MF encoder build): `MediaFoundationGpuVideoEncoder.A1080pProgramEncodesAsA4kHevcStreamCarryingProgram`
  (the incident's configuration), `A4kProgramEncodesAsA1080pHevcStreamCarryingProgram`, `AnH264StreamScalesAProgramOfAnotherSize`,
  `AProgramStreamKeepsCarryingProgramThroughALiveCanvasChange`: a two-tone Program, each decoded half must read its own gray.
- Shell: `RunningCanvasSummaryTests`, `OperatorAlertsPresenterTests.AnOutputWithoutAPictureRaisesTheAlertAndRecoveryClearsIt`,
  `StudioOutputTelemetryTests.AStreamEncodingNoProgramPictureReadsNoPicture`.
- Outputs drill: `-CanvasResolution`, `-StreamRenderResolution`, `-RecordingRenderResolution` run the mismatch
  configurations. Each output is judged at its own size with its counter scaled from the canvas
  (`recording-pixel-verdict.py --program-width`), and a **Render sizes** row fails the run if Program composed at another size
  than the canvas, a stream encoded at another size than its render size, or any output reported no Program picture
  (`render-sizes.json`).
