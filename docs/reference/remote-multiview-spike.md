# Remote multiview spike: multiview → hardware H.264 → SRT (2026-12-19)

CVP Remote, Phase C step 9 (`cvp-remote-design/docs/control-api-gaps-and-plan.md`). The question was
whether the multiview can leave the core as a low-latency encoded stream without hurting
Program, and what that costs. Answer: yes. On the dev rig it costs about 4 % NVENC and one
encode session, and the render thread is unaffected. The measured latency is mostly
receiver and transport buffering, not encoding. This is a spike: there is no shell UI, no
control action and no supervisor restart.

## What was built

- **Core RPC `set-multiview-output {enabled, url, bitrateKbps, fps}`.** It also accepts
  optional `width`/`height`, default 1920x1080. It is a root-level request in
  `JsonRpcServer`, listed in `kCoreRequestTypes`.
  - Fields may sit at the root or under `payload`.
  - Refusals come back as `ok:false` with a reason id: `missing-url`,
    `unsupported-protocol` (only `srt://`), `invalid-url`, `invalid-bitrate` (500-20000),
    `invalid-fps` (10-60) or `invalid-size`.
  - The url becomes one quoted FFmpeg argument, so quotes, backslashes, whitespace,
    control and non-ASCII characters are refused, not escaped (`MultiviewOutputPolicy.h`).
  - The call never waits. It returns at once and the output's own worker applies it.
- **Dev drive without a shell:** set `COREVIDEO_MULTIVIEW_OUTPUT_URL` (optionally with
  `_KBPS` and `_FPS`) before the core starts. The measurement harness below drives the
  output directly.
- **Status lives in the snapshot at `compositor.multiviewOutput`, always present:**
  - `state` (`off` | `starting` | `live` | `failed`), plus `reason`/`error` on failure.
  - The redacted `url`.
  - `fps`/`bitrateKbps` configured; `fpsOut`/`kbpsOut` measured over the last second.
  - `encodeMs {avg, p95, max}`: from the render-side submit to the H.264 access unit
    leaving the MFT.
  - `stalled` after 2 s without an access unit.
  - `drops {submitRefused, unreadReplaced, muxDropped}`.
  - `sessions {liveGpuEncoders, recordingActive, probeCeiling, probeStatus}`.
  - `muxerLog`, the FFmpeg stderr file.
  - It is nested under `compositor` so that `contracts/observation.schema.json` and the
    generated C# model did not change. Promote it to a top-level field with the shell work.
- **Compositor (`D3D11CompositorAdapter::exportMultiviewEncoderTexture`):** a second
  `D3DDecoupledExport` of the multiview render target, labelled `multiview-encoder`.
  - It exists only while `MultiviewEncodeTap::enabled` is set, and is created deferred and
    retired through bounded retirement when disabled.
  - It is exported by the ONE compositor that draws the multiview. With isolated monitors
    (the app default) that is the monitor worker's backend compositor, not the owner
    (rehearsal 2026-12-20: the owner kept the taps and remote video never started). The
    owner's `setMultiviewEncodeTap`/`addMultiviewEncodeTap` only write a
    `MultiviewEncodeTapSet`; exactly one compositor claims it (`claimExporter`), so two
    compositors can never publish to one tap. The backend receives the set at construction.
  - Tap changes (review of #1494): a replaced or cleared tap stops advertising before the
    setter returns. Every assignment moves the lane's generation, and the exporter follows
    generations, not tap identity, so A -> none -> A still starts the lane over; an old
    generation can never publish (`publishIfCurrent`). The exporter sees a change with one
    acquire load. On a change the lane retires its export and starts over: handle, session,
    sequence, cadence, backoff and drop base. Each compositor adopts at one point on its own
    thread: `render()` on an inline owner, the monitor worker's maintenance on a backend (after
    every batch, and when the owner wakes it with `MonitorRenderWorker::requestMaintenance`
    on a real change, so an idle wall still retires the old export).
  - The exporter's hold is an RAII `MultiviewEncodeTapSet::Claim`, released with the
    compositor, also when its constructor throws, so a rebuilt backend can claim again.
    Destroying the compositor withdraws every publication it made and hands its exports to
    bounded retirement (never destroyed on the owner unless retirement stays saturated).
  - `MultiviewEncodeTap::liveExporters` counts exports that hold a shared texture, kept by an
    RAII `LiveExport` held with the export. A failed creation is never counted.
  - Every tap reports who exports it (`exporterStatus`: unknown, none with a reason, or
    ready). With nothing exporting, the output fails `no-multiview-exporter` with that reason
    (for example "the monitor renderer could not start: monitor device unavailable"), not a
    silent `no-multiview-picture`; `multiviewOutput.exporter {state, reason}` reports it
    (`none`, `not-drawing`, `drawing`).
  - It is separate from the shell's multiview export because a keyed mutex has one
    consumer: WinUI and the encoder cannot share key 1.
  - `MultiviewEncodeCadence` picks passes at the output fps, time-based, so a shed monitor
    cadence still feeds every pass.
  - The render thread only copies into a free slot. With no free slot the pass is counted
    in `submitRefused` and never waited for. The exporter's `unreadReplaced` counts
    pictures the encoder never read.
  - Measured worst render tick: ~2.2 ms in every phase below, the same with and without
    the output.
- **`MultiviewSrtOutput` (new module) owns three things, on its own threads:**
  - One `MediaFoundationGpuVideoEncoder`. This is the shipping GPU-direct encoder with a new
    `lowLatency` config: B-frames 0 plus `CODECAPI_AVLowLatencyMode` for H.264, 1 s GOP, CBR.
    It also has `sourceWidth/Height` so the video processor can scale a 4K canvas.
  - One FFmpeg child that only copy-muxes into MPEG-TS over SRT. It runs in a
    kill-on-close job.
  - A bounded writer queue between them (60 access units / 4 MiB). On overflow it drops
    to the next keyframe, counts `muxDropped` and requests an IDR.
- **Every failure is loud and parks the output in `failed`:** `no-multiview-picture` (the
  multiview is not rendering within the request's `pictureWaitMs`, 3 s by default),
  `multiview-export-failed` (the compositor gave up creating its export),
  `muxer-start-failed`, `no-hardware-encoder`, `no-free-encoder-session` (the sentence
  quotes the live GPU encoders, recording state and probe ceiling), `muxer-exited`,
  `muxer-pipe-broken` and `encoder-unhealthy`. A replaced multiview export (canvas resize)
  restarts the pipeline and logs it. Logs are under `[multiview-output]`.
- **Hardware session accounting:** `EncoderCapacityCache::liveEncoderCount()` and
  `recordingActive()`. The probe ceiling is read only AFTER the encoder starts, because a
  lookup miss kicks a probe that would contend for the session being taken.

### Review of #1473: what changed and how it is pinned

1. **A stop can no longer hang.**
   - Before: FFmpeg's stdin and stderr were anonymous inheritable pipes written
     synchronously. A grandchild holding the read end (or any process spawned with
     inherited handles) kept `WriteFile` blocked, so `writer.join()`, the stop and
     `~MediaCore` could wait forever.
   - Now our pipe ends are overlapped named pipes that are never inheritable. Every read or
     write waits on the I/O event OR a stop event, and is cancelled (`CancelIoEx`) on stop.
   - The child's ends are inherited only through `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`
     (stdin, NUL, stderr).
   - Pinned by `MultiviewSrtOutput.StopIsBoundedWhenAGrandchildHoldsTheMuxerPipe`: cmd.exe
     hands its stdin to ping, the 1 MiB pipe is full and the writer is blocked. Stop plus
     destruction measured **1,007 ms**, and **2,023 ms** after round 2 added the bounded 1 s stderr drain. The bound is 4 s.
2. **A session that declares its source size goes unhealthy on a texture of another size.**
   Declaring a source size (`sourceWidth/Height`) means the multiview output or WHIP. The
   encoder logs once and goes unhealthy, so its owner sees `submit()` fail.
   - **A shipping Program stream declares no source size and is byte-identical to main.**
     During a Program resolution change the encoder texture can change size before the
     sender's size-change restart. In that window main encodes stale pixels, and it must
     not turn into an `ffmpeg-write-failed` restart ladder (round 2).
   - Pinned by `MediaFoundationGpuVideoEncoder.AMismatchedTextureForADeclaredSourceMakesTheEncoderUnhealthy`
     and `...AShippingStreamKeepsMainBehaviourOnASizeMismatch` (shipping stays healthy and
     `submit()` keeps succeeding).
3. **The env startup path waits for the first picture.**
   `COREVIDEO_MULTIVIEW_OUTPUT_URL` uses `pictureWaitMs = -1`: it waits indefinitely while
   enabled, in state `starting` with `waitingFor: "multiview-picture"`, and logs every 10 s.
   Pinned by `MultiviewSrtOutput.WaitsForTheFirstPictureWhenAskedToWaitForever`.
4. **Export creation backs off.** `MultiviewEncoderExportBackoff` waits 250 ms, 500, 1 s,
   2 s, 4 s, then gives up after 5 failed creations: `tap.exportFailed` →
   `multiview-export-failed`.
   - A failure counts once per creation attempt. If the bounded retirement refuses the
     failed exporter, it is retried on later passes without burning the budget (round 2).
   - Only a handle that was published is withdrawn, so a failed creation causes no
     generation churn.
   - Pinned by `MultiviewEncoderExportBackoff.BacksOffThenGivesUp`,
     `...ARefusedRetirementDoesNotBurnTheBudget` (it gives up after ≥ 3.75 s, never in five
     16 ms passes) and `MultiviewSrtOutput.AnExportTheCompositorGaveUpOnFailsLoudlyByName`.
5. **A generation restart runs under the revision that started the pipeline.**
   `startPipeline` steps aside when a newer request, including `enabled=false`, is
   waiting. Pinned by `MultiviewSrtOutput.AnExportRestartNeverStartsAStaleRequest`: a newer
   request posted during the restart starts once, and the stale one is not started again.
6. **Drops are reported per session.** `tap.beginSession()` bumps a session id, and the
   compositor re-bases the export's cumulative `unreadReplaced` on it. Pinned by
   `MultiviewEncoderExport.ReportsUnreadPicturesPerSession` on the real D3D11 compositor.
7. **Secrets:**
   - FFmpeg's libsrt takes `passphrase`/`streamid` only as AVOptions. FFmpeg 8.1's
     `-/option file` form refuses them ("Unrecognized option '/passphrase'", measured), so
     they stay on FFmpeg's command line. That is the same exposure the shipping SRT egress
     and the RTMP stream key have: visible to the same user and to administrators.
   - FFmpeg's stderr echoes the url on errors. It is now read through a pipe, and every
     line is redacted (query values plus the raw and decoded secret values) before it is
     written.
   - The reader drains until FFmpeg exits, bounded at 1 s, so FFmpeg's final error lines
     reach the log (round 2).
   - Logs older than 3 days, or beyond the newest 10, are deleted at each start.
   - Pinned by `MultiviewSrtOutput.TheMuxerLogNeverHoldsTheSrtSecrets`: real FFmpeg, nothing
     listening, the log has content and neither secret appears in it.
8. **One FFmpeg resolution order and one kill-on-close output job,** with their loud
   logging: `resolveOutputFfmpegExecutable` and `adoptOutputFfmpegChild`
   (`OutputFfmpegProcess.h`), owned by `RtmpOutputSenderAdapter.cpp`. The duplicates are
   gone.
9. **The AUD placement is a shared layer:** `AnnexBAudPlacement.h`, `moveLeadingAudToEnd`
   for H.264 and HEVC. See below for the shipping-path status.
10. **`SharedGpuVideoEncoderPool` profiles now include `lowLatency` and the source size.**
    Pinned by `SharedGpuVideoEncoder.LowLatencyAndSourceSizeAreProfileFields`, which was
    red before the fix and green after.

### The AUD finding, worth 33 ms at 30 fps

The NVIDIA H.264 MFT starts every access unit with an AUD. FFmpeg's raw H.264 parser ends
an access unit only when the NEXT one starts. So the muxer held every picture one full
frame period, and the receiver's parser did the same.

`moveLeadingAudToEnd` (`AnnexBAudPlacement.h`) drops each access unit's own AUD and
appends a generic one after it: H.264 `primary_pic_type` 7, HEVC `pic_type` 2, both valid
for any picture.

- **Bytes:** across a stream, the result differs from the encoder's only in that the first
  delimiter is gone and one follows the last picture. Pinned by
  `AnnexBAudPlacement.AStreamChangesOnlyByWhereEachDelimiterSits`.
- **Multiview:** measured p50 went from 165 → 131 ms at 30 fps (SRT latency 20 ms). After
  the review fixes it re-measured at **130 ms p50 / 142 ms p95** (20 s window,
  2026-12-19 12:52).

**The shipping sender** (RTMP/SRT/HLS GPU-direct) never moves the AUD today.
- `audAtEndApplies()` allows the move only on a raw, wallclock-stamped elementary stream.
- Shipping H.264 and HEVC ride the timestamped TS envelope (`EncodedVideoTransportStream`).
  There, a PES carries the PTS of the first access unit that starts in it, so a delimiter
  moved to the end of PES N would start access unit N+1 under N's timestamp. The
  wrapper's own leading AUD would also make AUD + picture + AUD, an empty access unit
  (round 2).
- `COREVIDEO_GPU_ENCODE_AUD_AT_END=1` / `kShippingAudAtEndDefault` therefore only logs
  `requested=1 applied=0` for those codecs.
- Pinned through the real wrapper by
  `AnnexBAudPlacement.TheShippingTsEnvelopeStaysConformantWithTheFlagOn`: every PES opens
  with exactly one AUD, with the flag on or off. The test also records the hazard the first
  attempt hit.
- A shipping latency win would need the envelope to be dropped or to carry the delimiter
  differently. That is not attempted here.
- The earlier A/B leg (`MultiviewSrtSpike.ShippingSenderAudPlacementLatency`) only showed
  that the stand-in rig cannot measure it: 10-12 fps at 3-7 s latency in both legs.

## Measurements

**Rig:**
- NVIDIA GeForce RTX 4090 on driver 621.47, 28 logical CPUs, Windows 11.
- Release dev build (`corevideo-native.exe` 5,216,256 bytes).

**Workload (harness):** `native/tests/MultiviewSrtSpikeTest.cpp`, `MultiviewSrtSpike.MeasureLatencyCostAndSessions`.
- It is skipped unless `COREVIDEO_MV_SPIKE=1`. Run it with `scripts/qa/multiview-spike/run-spike.sh <run>` (evidence under `D:\dev\cvp-l3-evidence\<run>`; per-phase GPU via `gpu-phases.py`),
  which isolates LOCALAPPDATA/APPDATA/vcam/TEMP.
- The real D3D11 compositor renders Program plus a 16-tile 1920x1080 multiview at 60 Hz:
  one clock tile and fifteen tiles of per-frame random noise, the worst case for the encoder.
- The real `MultiviewSrtOutput` sends to `srt://127.0.0.1` in caller mode at 4 Mbps.
- A local FFmpeg receiver decodes with `-fflags nobuffer -flags low_delay` (ffplay's
  low-latency flags), `-fps_mode passthrough`, to raw gray.

**The owner's app was running throughout** (camera, virtual camera, no recording or stream,
0 NVENC sessions). So the full app was NOT launched: only one core can hold the devices.
This means:
- The GPU utilization baselines include the owner's app and other build lanes, so read
  them as deltas.
- The RPC and snapshot seam is covered by `MultiviewOutputRpc.*` on the stub core, not by
  a live app.

**Latency method (measured, no photographs):**
- Every source frame carries its own steady-clock microseconds (48 bits plus a 16-bit
  check) as blocks in the top-left tile.
- The receiver reads them back from the decoded picture and subtracts. It is the same
  process and the same clock. The check failed 0 times in every run.
- Coverage: source frame built → GPU upload → multiview render → decoupled export →
  BGRA→NV12 → NVENC → writer → FFmpeg mux → SRT (localhost) → FFmpeg demux/decode → pixels
  in memory.
- **Not included:** the viewer's presentation, vsync, scanout and panel. Estimate +1-2
  display refreshes plus panel lag, about **+15-35 ms** at 60 Hz. That is an estimate,
  not measured.

### Results (30 s windows; GPU columns from `nvidia-smi` sampled every 500 ms)

| Phase | Output | Glass-to-glass p50 / p95 / max (ms) | Encode ms avg / p95 | fps out | GPU util | NVENC util | NVENC sessions | Process CPU (one core) | Muxer CPU |
|---|---|---|---|---|---|---|---|---|---|
| A baseline (compositor only) | off | — | — | — | 47.8 % | 0 % | 0 | 14.0 % | — |
| B multiview 1080p30, 4 Mbps, SRT latency 20 ms | live | **132 / 145 / 158** | 5.5 / 8.4 | 30.0 | 52.4 % | **4.0 %** | 1 | 20.5 % | 1.3 % |
| C ISO-like load: 9 × 1080p30 H.264 8 Mbps (Program rec + 8 ISOs), output off | off | — | — | — | 57.5 % | 34.0 % | 9 | 33.2 % | — |
| D load + multiview | live | **132 / 144 / 156** | 5.4 / 20.4 | 30.0 | 57.8 % | 37.5 % | 10 | 42.2 % | 1.9 % |
| B60 multiview 1080p60, 6 Mbps, SRT 20 ms | live | **91 / 97 / 107** | 6.1 / 9.2 | 60.0 | +2.9 pts vs its own A | 7.4 % | 1 | 21.9 % (A: 8.5 %) | 1.7 % |
| B, SRT latency 120 ms (libsrt default), 30 fps, 15 s | live | 239 / 248 | — | 30 | — | — | 1 | — | — |

Drops in every window: `submitRefused` 0, `muxDropped` 0, `unreadReplaced` 3-8, all at
startup while the encoder opens. Glass-to-glass did not move with ISO-like load (D vs B).
Only the encode p95 rose, from 8 to 20 ms.

**Cost of the output (measured deltas):**
- NVENC +3.5 to 4 % at 1080p30, +7.4 % at 1080p60.
- GPU 3D/copy +3-5 points. This is noisy because the baseline includes other processes.
- Core process CPU +6-13 % of ONE core: the encoder event loop, the writer and the
  export thread. The FFmpeg muxer adds 1-2 % of one core. All of it is under 0.8 % of
  the 28-thread machine.

**Encode sessions (measured):**
- **12 is this driver's ceiling.** With 40 requested, 12 started. Every later
  `set-output-type` was refused, and the multiview output failed loudly with
  `no-free-encoder-session`: "GPU output encoders already running in this core: 12, probed
  session ceiling 9 …".
- **The show math:** Program recording + 8 ISOs = 9, a Program stream = 10, the multiview =
  11. One session is spare for a second stream profile. Zoom's own outbound video, if it
  uses NVENC, would also take one: that is unmeasured.
- Older consumer drivers cap at 3, 5 or 8 sessions. There the multiview output is the
  first thing refused, and it says so.
- The probe reports `sessions<=9`, its own discovery cap, not the driver limit.

**Where the 132 ms goes at 30 fps (decomposition):**
- Measured: encode 5.5 ms and SRT latency 20 ms.
- Measured by changing one thing at a time:
  - SRT latency 1 → 20 → 120 ms moved p50 1:1.
  - 30 → 60 fps cut 41 ms, about 2.5 frame periods at 30 fps. So about 2.5 frame
    periods of the total are FFmpeg-side frame buffering.
  - A pure-FFmpeg control (`scripts/qa/multiview-spike/pipeline-probe.py`, NVENC ull → MPEG-TS
    → UDP → the same receiver) bottoms out at ~103 ms at 30 fps. Most of that buffering
    is the FFmpeg receiver, not CVP.
- Estimated remainder: ~10-20 ms of pipe and process hops.

## Recommendation for the WHIP production path

1. **Encode: keep it.** Use the `lowLatency` MF H.264 session on the dedicated multiview
   export. At 1080p30 it costs ~4 % NVENC and 5-6 ms. Prefer **60 fps** for the TD
   multiview: −40 ms for +3.4 % NVENC. Send PGM as a second session only if the browser
   needs it at full quality; otherwise PGM is already a tile.
2. **Transport: drop FFmpeg and SRT for the browser path.**
   - Every ffmpeg-side frame of buffering above disappears with an in-core WHIP client
     (WebRTC RTP packetization of the same Annex-B access units, with Opus for PGM/A1
     audio) into Cloudflare Realtime, then WHEP to browsers. WebRTC's receiver plays a
     frame as soon as it is complete, behind a small adaptive jitter buffer.
   - Expected glass-to-glass over a good WAN is roughly encode 6 + network RTT/2 + jitter
     buffer 20-50 + decode/present 20-30, about **80-150 ms**. That is an estimate, not
     measured.
   - Keep SRT (`set-multiview-output`) as the pro and venue path. SRT at libsrt's default
     120 ms latency measured 239 ms here.
3. **Sessions are the real constraint:**
   - The multiview needs one session. Admission must reserve it, or say before the show
     that ISO 8 + streams + multiview exceed the ceiling.
   - The probe must discover past 9: it stopped at 9 while the driver gave 12.
   - Publish only while a WHEP viewer is subscribed (plan item 11), so the session is held
     only when someone is watching.
4. **Carry over unchanged:**
   - The dedicated decoupled export and the cadence: render-thread cost was unmeasurable.
   - The bounded writer queue that drops to the next IDR.
   - The loud `failed` states.
   - The embedded-clock harness, as the WHIP gate. The browser can read the same blocks
     from a canvas.
5. **Follow-up for the shipping stream:** apply and measure the AUD finding in
   `RtmpOutputSenderAdapter`'s GPU-direct bitstream path. It is a likely 1-frame latency
   win on every RTMP/SRT stream.

## Not done or not measured

- The full app with real sources and the photographed or screen-captured ffplay method.
  The owner's app was in use. The embedded clock replaces the photograph but excludes the
  display.
- Real ISO recording: phase C/D load is 9 MF hardware H.264 sessions fed noise at
  1080p30/8 Mbps through the same encoder class, not the ISO sink writer.
- WAN SRT, packet loss, and receivers other than FFmpeg.
- Audio (the spike is video only).
- Supervisor restart after a failure: a failure parks the output until the next
  `set-multiview-output`.
- The macOS path: the Metal compositor publishes no encoder export, so the output fails
  `no-multiview-picture` there. Even with an export, the muxer start refuses with a
  sentence saying the spike is Windows-only.
