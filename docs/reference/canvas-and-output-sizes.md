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
- **Live, without a gap (review of #1615).** No restart, with outputs stopped or running. Until the review the Program
  buffer was rebuilt synchronously on the render thread: the old buffer and the up-to-3 frames it still held were dropped,
  `render()` returned an empty "warming" frame while the new buffer (several devices and textures) was created, and the
  stream's encoder export waited up to 250 ms for its new size - every output missed those slots. Now
  (`D3D11CompositorAdapter::adoptOrStartLiveResize`): a valid buffer of another size keeps serving while its replacement
  is built on a worker thread; Program keeps composing at the serving size meanwhile (so no output ever gets a frame of
  a size it was not built for); on the first tick the replacement is ready it becomes current and the old buffer
  **retires** - the outputs take every frame it still holds before the new buffer's (`takeDeliveredProgramFrame`). The
  encoder export at the new size is pre-warmed when the build starts. Program reaches the new size a build time after
  the change, not on the next frame: measured 432-545 ms in the outputs drill (build 116-166 ms), with **0 Program slots
  lost, 0 buffer underruns** across 1080p -> 4K -> 1080p. The GPU-direct stream re-opens the new-size texture and
  switches its input stage at each switch. **Continuous frame grid (#1684, owner rulings #1038 / #1674):** until #1684
  the encode thread rebuilt the whole input stage (the BGRA copy at the new size plus the video-processor scaler) itself,
  ~50 ms, so ~3 Program slots (6 under a forced 50 ms render stall) got no picture and the stream had a timestamp gap.
  Now (`MediaFoundationGpuVideoEncoder`): the input stage for a new size is built on a stage builder thread as soon as
  `submit()` sees the new texture size (device calls only, free-threaded), kept per size (up to three, so a switch back
  is instant), and the encode thread only applies it (a few context calls); every slot missed meanwhile is encoded as an
  **explicit repeat of the previous picture at its own time on the grid** (`programRepeatPlan`, bounded at 2 s of
  slots; beyond that a counted gap). Counted in `outputSenderSession.senders[].videoPicture.heldFrames`
  (`GpuVideoEncoder::skippedProgramFrames`; `repeatedProgramFrames` of them were encoded as repeats) and logged
  (`[gpu-encode] repeated the previous picture over N of M missed Program frame(s)`, `input stage for WxH built off the
  encode thread in N ms`). `longestInputStepMs` reports the longest open / stage switch on the encode thread. Test:
  `MediaFoundationGpuVideoEncoder.ALiveCanvasChangeKeepsAContinuousFrameGridWithCountedRepeats`, `ProgramRepeatPlan.*`.
  **Measured (outputs drill, staged build, `-LiveCanvasChange -GraphicsFtb -StreamCodec hevc`, 2026-12-28):** the stage
  for the new size built off the encode thread in 0.3-0.5 ms, so the stage was never the whole cost: 3 Program slots per
  switch (8 and 6 with `-ForceSwitchStallMs 50`) still reach the encoder with no new picture, and each is now an explicit
  counted repeat. No stall: FTB Stream PASS, the Stream's 6 repeats excused as counted holds
  (`D:\CoreVideo-QA\drills\20261228-1330-1684-no-stall`). Forced 50 ms stall: the encoder's 14 repeats are continuous,
  but the stream keeps one 1-slot PTS gap at the first switch: the #538 slot clock moved the delivery grid 1 slot at the
  stall (`[stream-clock] ... delivery grid moved 1 slot(s) ... video PTS follows`, then `moved back 1 slot(s); held`), and
  its shift never decreased (`D:\CoreVideo-QA\drills\20261228-125926-1684-forced-stall`, FTB Stream NOT JUDGED). **Slot clock
  (coordinator decision 2026-12-28, in #1684):** the stream must keep both a continuous video PTS grid and an A/V offset
  that returns to 0. Every destination shares one GPU encoder (`SharedGpuVideoEncoderPool`), and the pool lets one destination's
  submit through per frame, so the grid must be the encoder SESSION's, never a destination's (review of #1690: a
  per-destination offset reached the encoder for one destination only and the others lost their correction). So an
  encoder that `appliesGridSlotOffset()` (Media Foundation; Shared forwards) keeps one `ProgramGridClock` for its
  session from each buffered frame's delivery deadline (`GpuVideoEncoderFrame::deliveryTimeline100ns`), anchored on the
  first one, and folds the slots the grid has moved since into its frame numbers (`programGridDecision`). A move forward
  is a gap in those numbers, filled with counted repeats; a move back lands a picture on a slot already encoded, which
  is **absorbed** (not encoded, counted in `GpuVideoEncoder::absorbedProgramFrames` and `videoPicture.absorbedFrames`),
  so the offset is transient and returns to 0; moves never accumulate. Every destination gets the same continuous
  encoded grid; a destination whose audio anchored on another K (it joined after the grid moved) adds only the
  CONSTANT `slotsSinceAnchor(gridAnchorK100ns(), its anchor K)` at its mux, latched once per run
  (`[stream-clock] destination=... shares the encoder's session grid; constant offset N slot(s)`), never a per-frame
  correction. Each stream run starts fresh: the destination's audio anchor and the latch are reset at run start
  (`SessionGridShift::beginRun`), so a restarted stream on the same sender recomputes the constant from its new anchors.
  **Lock order:** the shared encoder pool's lock may be held while a sink takes the sender's bitstream queue lock (an
  encoder can publish synchronously inside the pool's submit), so the bitstream lock is never held while taking the pool
  lock: the sink thread reads only `SessionGridShift`'s atomics, and the encoder is asked whether it keeps a grid (run
  start) and for its anchor (after a submit, only until it has one: `needsSessionAnchor`) on the sender thread. Tests: `SessionGridShift.*`. Logged `[gpu-encode] session delivery grid moved +N slot(s) at frame F (offset now M); ...` and
  `[gpu-encode] absorbed Program frame F`. Every other encoder (VideoToolbox) keeps the #538 PTS shift. Tests:
  `ProgramGridDecision.*` (forward then back: no gap, 1 repeat, 1 absorbed, offset 0; ten moves do not accumulate; a
  lasting move keeps its offset without a gap), `ProgramGridClock.*` (the session clock; two destinations, one joining
  mid-move, both end with A/V offset 0), `SharedGpuVideoEncoder.DestinationsSharingAnEncoderGetOneContinuousSessionGrid`
  (alternating submitters, a destination joining mid-session and one leaving: one continuous grid, 1 repeat, 1 absorbed)
  and the live encoder test (frames 30-59 delivered one slot late). The 1080p recording showed every frame in order. Evidence and per-output table:
  `docs/qa/canvas-mismatch-drills-2026-12-26.md`. The outputs drill judge applies owner ruling #1038 to it: the stream's
  missing frames at a live switch pass only when they lie in the switch window and equal the sender's counted holds
  (`outputs-drill-judge.py apply_counted_switch_holds`). Counted in `programBuffer`: `liveResizes`,
  `retiringFramesTaken`, `resizeBuilding`; any slot that is still missed is the buffer's own `underruns` /
  `deadlineMisses`, never silent. A failed buffer still rebuilds synchronously, as before.
- **Program buffer depth follows the canvas (#1640, outputs zero-tolerance ruling 2026-12-27).**
  - **Rule:** above 1080p (wider than 1920 or taller than 1080) Program runs at least 3 frames, whatever the setting.
    At or below 1080p the operator's 2 or 3 stands (`modules/ProgramBufferDepth.h`,
    `effectiveProgramBufferFrames`).
  - **Why:** CEF rig run 4b (#1571) at 3840x2160 lost one Program frame in 30 min at 2 frames: one GPU completion
    plus readback took longer than a frame (4K readbacks are normally 7-11 ms of the 16.7 ms frame). At 3 frames it
    lost none in 30 min (`docs/qa/2026-12-cef-browser-host-acceptance.md`).
  - **Cost:** one frame of output latency (16.7 ms at 60 fps), only above 1080p. Program audio follows the depth.
  - **Live canvas change:** a change across 1080p also changes the depth. The replacement buffer is built at the new
    size **and** depth off the render thread, and the retired buffer drains first, so no slot is lost.
  - **Reporting:**
    - snapshot `programBuffer.requestedFrames` is the setting and `programBuffer.effectiveFrames` the depth Program
      runs at (`activeFrames` as before);
    - the core logs `[program-buffer] depth A -> B frames at WxH (requested N)` at each change;
    - the shell writes `[program-buffer] running=N requested=M` to perf.log when the running depth changes;
    - Settings > Output shows `Running` with the running depth beside the setting.
  - **Tests:**
    - `ProgramBufferDepth.*`;
    - `D3DProgramBuffer.AFourKCanvasStartsAtThreeFrames` (4K at setting 2 runs 3);
    - `D3DProgramBuffer.TheDepthFollowsTheCanvasAcrossALiveChange` (setting 2: 1080p 2 -> 4K 3 -> 1080p 2, 0 gaps);
    - shell `ProgramBufferRunningFramesTests`.
- **Control API:** `output.canvas.set` makes the same live change as the Settings picker (refused for a size the picker
  does not offer on this machine); the outputs drill uses it for `-LiveCanvasChange`.
- A running GPU-direct stream never flips to the CPU path because one frame has no encoder texture
  (`RtmpOutputSenderAdapter::resolveGpuEncodePath`) - for H.265 that relaunch would be refused and latched.
- **Upgrade effect.** A show saved with canvas 4K and stream 1080p composited at 1080p on air before #1612 (the stream
  size replaced the canvas); it now composites at 4K. At load, `launch.log` writes
  `WARNING canvas-upgrade canvas=... streamRender=... aboveStreamRender=yes|no aboveTierCeiling=yes|no` for a saved canvas
  above the saved stream render size or above the GPU tier's ceiling (`GpuTierPolicy.FormatCanvasUpgradeLog`). No UI copy.
- **Settings shows the running canvas.** The summary under the canvas picker is the size of the frame Program composed
  (`TransportStatusFormatter.RunningCanvasSummary`: "Running · 3840x2160 · 60 fps", "Not running" before the first frame),
  never the saved value. The footer's PROGRAM value is the same composed size.

## Every output scales from Program

| Output | Its size | How it gets Program at that size |
|---|---|---|
| Stream (RTMP/RTMPS, SRT, HLS), GPU-direct | the stream render size (`OutputDestinationSettings::width/height`, filled from `streamOutputProfile`; a destination's own size wins) | `MediaFoundationGpuVideoEncoder` copies the Program-sized encoder texture into a private copy **of the texture's size**, rebuilt when the Program size changes, and the video processor scales it into the encoded frame (`gpuEncodeFitRect`: same shape fills the frame; another shape is centred with black bars, never stretched). A size the device cannot process makes the encoder unhealthy (the supervisor restarts the sender), never a black encode. |
| Stream, GPU-direct on macOS | the Program tap's size, as before | VideoToolbox is not yet proven to scale an IOSurface of another size, so the Mac session is not sized from the render size (Mac lane, advisory). |
| Stream, CPU fallback | the stream render size (a 4K CPU stream is an FFmpeg upscale of the 1080p tap; Settings shows it as "CPU · H.264 · 1080p source · 3840x2160", `encodePath.source`/`sourceWidth`/`encodeWidth`) | FFmpeg reads the 1080p NV12 tap and scales it (`RtmpFfmpegArgsConfig::outputWidth/outputHeight`, one `scale=` in the colour filter chain, BT.709 limited kept). |
| Program recording 1920x1080 | 1080p | the 1080p NV12 tap (the Program buffer's shader samples the whole Program into a 1920x1080 target). |
| Program recording, any other size | the recording render size | the Program buffer's sized NV12 tap, made **at the recording's size** (`CompositorRenderPlan::programSizeNv12Width/Height`), scaled from Program. Until #1612 it existed only when the recording equalled the canvas; a 720p recording of a 4K canvas fell back to the 320x180 preview thumbnail. A canvas change mid-recording leaves the tap at the recording's size (no geometry skips); a live switch while recording at a non-1080p size was not drilled. The tap box-filters a downscale (`kNv12BoxYPixelShader`: one linear sample per pixel aliased at 3:1, e.g. 4K to 720p). An allocation failure retries every 2 s instead of turning the tap off for the show. |
| Virtual camera, NDI Program, Zoom feed | 1920x1080 | the 1080p NV12 tap. |
| ISO | per source | the source's own frames; Program size does not apply. |

**Arming a tap serves the frames already in flight (#1655).** Both taps are requested per frame
at submit (`renderPlan.fullProgramReadback`, `programSizeNv12`). In the shell's Record batch an
output is armed in the same sync as Record, so the 2-3 frames already in the Program buffer were
submitted without a tap. They are delivered after the request, inside the take, but carried no
pixels, and the first take after arming lost them. On the submit that arms a tap,
`D3DProgramBuffer` now gives it to every undelivered slot:
- A slot not yet prepared gains the flag.
- A slot already being prepared, or prepared (Ready, or Delivering while it waits for its
  deadline), gets the same NV12 pass late, on the preparation thread, once it is Ready. The
  result is attached to its frame under the buffer mutex only if the slot is still unpublished;
  delivery never waits for it. The slot is pinned meanwhile, so it is never reused under the pass.
- Display first: late work waits while a following frame is already Preparing, and the whole pass
  (staging, flush and both maps) ends 4 ms before this slot's deadline and 12 ms before the
  deadline of every frame still to prepare.
- A pass needs 8 ms before its slot's deadline to start: 4 ms of work and 4 ms to spare. Re-arming
  a tap while its pass runs never repeats or double-counts that pass.
- A slot without that time, or already published, goes without the tap. A failed key release or
  a removed device fails the buffer, like preparation.

`programBuffer.lateNv12` / `lateNv12Skipped` count per tap (1080p and Program-size separately):
each requested late tap is either attached or skipped.

The 1080p and sized NV12 taps stretch to their target (their shader samples the whole Program); every shipped canvas and
render size is 16:9, so that is the identity of shape. The GPU encoder keeps shape explicitly because a Program texture can
reach it at any size.

## Loud failure: an encode with no Program picture

`modules/EncodedPictureWatch.h` (per GPU-direct sender, pure, unit-tested) looks at the last 3 s and asks one question:
**are Program pictures reaching the encoder while it encodes?** (#1679)

- **The flow:** Program pictures taken into the encoder in the window, per encoded access unit. The count is the GPU
  encoder's own (`GpuVideoEncoder::programPicturesTaken`: Media Foundation counts each Program texture it copies into its
  input, which always matches the texture's size since #1612); where an encoder cannot say (-1), the sender's count of
  Program textures it submitted. Under 0.1 per encoded unit while at least a second's worth of units were encoded is
  `blank`. No flow evidence is never `blank`.
- **Evidence only:** the encoded bytes per frame against a floor (2 % of the target's per-frame budget, 160 to 600 bytes;
  8 Mbps at 60 fps = 333 bytes) separates `ok` from `static`; the 1080p Program tap's luma (32x18 grid: picture, changing)
  is reported as `programChangingRatio`. Neither raises `blank`.
- **Why not size (#1679):** the first version called a small encode of a moving Program `blank`. In the #1674 drill
  (2026-12-27) a graphics fade to black raised "no Program picture in srt": the fade moves the tap while the encode
  collapses, because black encodes tiny. A black Program is a valid picture.

Verdict (`outputSenderSession.senders[].videoPicture.state`, with `programFlowRatio`, -1 when there is no evidence): `ok`
(pictures flowing, above the floor), `static` (pictures flowing, under the floor: a slate, a hold, a fade, black; never
flagged), `blank` (encoding with no Program pictures reaching the encoder), `unknown` (not enough window). `blank` sets the
sender's `destinationHealth` to `warning` (so its lifecycle reads `producing` / `degraded`, never `healthy`),
`lastResultCode` `encoded-picture-blank`, logs one `[stream-picture] ... BLANK` line with the flow, and adds the destination
to `operatorAlerts.outputsWithoutPicture` (with `programFlowRatio`). The Studio footer's STREAM cell reads **No picture** in
red; control state's `alerts.outputsWithoutPicture` lists the destinations. All clear as soon as Program pictures reach the
encoder again.

Tests: `EncodedPictureWatch.AFadeToBlackNeverAlerts`, `ASustainedBlackProgramNeverAlerts`,
`EncodingWithNoProgramPicturesReachingTheEncoderIsBlank`, `AFullSizeEncodeWithNoProgramPicturesIsStillBlank`,
`PartialFlowIsNotBlank`, `NoFlowEvidenceIsNeverBlank` and the rest of `EncodedPictureWatch.*`.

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
