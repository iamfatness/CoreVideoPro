# Frame-pacing patterns applied to the four mac 1.0.0 problems (2026-12-02)

Research only. No product code was changed. Clean-room: no third-party source was read. Patterns are taken from documentation and described in my own words.

Labels: **[V-src]** read in a linked document this session; **[V-local]** checked in this repo or the 2026-12-02 logs; **[BG]** background knowledge, not re-checked; **[Inf]** inference.

## 1. Stream sender drops frames at 60 fps on 60 Hz Program

**Where the loss comes from [V-local].** `RtmpOutputSenderAdapter.cpp:972-975` uses `ProgramCadenceDecimator` (which picks frames by tick) only when `tickRate > configuredFps_`. At 60 on 60 it falls back to the wall-clock `RtmpVideoFramePacer`. That pacer compares millisecond `elapsedMs` against a fractional deadline, with 1 ms of slack. measurements.md A shows pacerRejected equal to the missing pictures, ±1 in every valid run.

**Why it varies [Inf].** The pacer's deadline grid is anchored to whichever tick it saw first. The amount it rejects then depends on that startup phase and on tick jitter relative to the 1 ms slack. That fits the 2-152 spread on identical builds.

**Patterns.**
- **Retime on a timestamp grid, never by wall-clock arrival.** FFmpeg's `fps` filter turns a stream into constant frame rate. It drops or duplicates by rounding each frame's PTS onto the output grid (`round=near` by default). It has no notion of when a frame arrived. [V-src: https://ffmpeg.org/ffmpeg-filters.html#fps, LGPL/GPL project, docs only.] GStreamer `videorate` likewise drops or duplicates from buffer timestamps, and exposes in/out/drop/duplicate counters. [V-src: https://gstreamer.freedesktop.org/documentation/videorate/index.html, LGPL.]
- **Integer frame-rate divisor.** OBS gives an output a divisor of the canvas rate rather than a separate timer. [BG; GPL project, no source read.] `ProgramCadenceDecimator` already implements this idea.
- **Backpressure by queue depth, not by time.** The OBS docs describe frames queued from the graphics thread to a separate output thread, with the last frame duplicated when the queue is full. [V-src: https://docs.obsproject.com/backend-design] The pacer's original purpose was stopping a 50 Hz worker from overfilling a pipe. That is a queue-bound problem, not a timing problem.

**Applies here?** Yes, directly. When destination fps equals the Program rate, every new Program tick is due.

**Latency.** None added. A grid decision only ever selects frames that already exist.

**Recommendation.**
- Use the tick decision at `>=`: `tickRate >= configuredFps_` for GPU-direct.
- For the raw path, decide from the frame's Program tick (or `timelineTimestamp100ns`) rounded onto the destination grid, not from `elapsedMs`.
- Keep overfill protection as a bounded queue and count the frames it drops separately.
- Gate: pacerRejected = 0 at 60/60, and received pictures = sent.
- This is shared C++ and changes Windows behaviour, so it needs Windows CI and a Windows A run.

## 2. Ingest picker loss depends on source/render startup phase

**What the picker does [V-local].** `takeDueZoomVideo` releases the newest frame whose `observedAt` (arrival time) is at least 60 ms old, sampled at render ticks.

The measurements show three things:
- Each run settles at a latency level of about 63, 67 or 72 ms.
- Overwritten % correlates with that level (r = -0.70).
- The 526e9ed0 hold rule did not reach significance (p = 0.12).

That is the textbook two-free-running-clocks problem. When the age threshold sits near an arrival instant, about 1 ms of jitter gives two frames in one tick (overwrite) and none in the next (starve). CLAUDE.md records the same mechanism for the older Windows frame synchronizer.

**Patterns.**
- **Frame synchronizer with hysteresis.**
  - The NDI framesync turns a push source into a pull at the consumer's clock.
  - It tracks the sender's clock internally.
  - It drops or inserts frames using hysteresis, so jitter does not toggle the decision.

  [V-src: https://docs.ndi.video/all/developing-with-ndi/advanced-sdk/ndi-sdk-review/video-formats/frame-synchronization; proprietary SDK, docs only.] Unlocked hardware synchronizers use a variable drop/repeat pattern. [V-src, search summary: Intel VIP Suite frame-buffer guide.]
- **Schedule from a smoothed timestamp, not raw arrival.**
  - WebRTC computes render time as local time plus a delay clamped between a minimum and a maximum playout delay.
  - It estimates jitter with a Kalman filter.
  - It resets its estimator when render timing goes bad.

  [V-src: https://webrtc.googlesource.com/src/+/main/docs/native-code/rtp-hdrext/playout-delay/README.md; the code behaviour comes from search-result excerpts, BSD licence.] GStreamer renders every buffer at running_time plus one pipeline-wide latency. [V-src: https://gstreamer.freedesktop.org/documentation/additional/design/latency.html]
- **Patent caution.** US 12,483,753 B2 covers Kalman-based jitter-buffer adaptation. [V-src, search result.] Prefer a plain linear fit.

**Applies here?** Yes: make the decision insensitive to phase. A fixed hold was rightly rejected (constant extra frame, stale frames after stalls).

**Recommendation: a phase-centred reserve with hysteresis.**
1. **De-jitter arrival times.** Keep a running linear fit of arrival time against frame index per source, giving an arrival grid and a period estimate. Better still, use the engine's own capture timestamp if Zoom provides one. [BG: the SDK may expose one; unverified.]
2. **Centre the cutoff.** Each source gets a phase offset φ in (−T/2, +T/2]. Choose φ so that `now − (60 ms + φ)` lands midway between grid points at render-tick time. Move φ only when the boundary distance stays under about T/4 for N ticks (hysteresis). Mean video age stays at 60 ms, matching audio; the instantaneous deviation is at most ±8.3 ms at 60 fps.
3. **Handle stalls.** If no frame arrives for more than 2T, drop the fit and φ and re-acquire. After a stall the picker shows the newest due frame, never a held one, so the property the hold rule broke survives.
4. **Measure.** Publish φ and the boundary distance in the `[zoom-slot]` window.

**Gate.** The 63/67/72 ms run levels should collapse to one level, with overwritten under 0.5% across 10+ quiet runs.

**Audio/video.** Within the ±8 ms of slip only. [BG: well inside EBU R37 / ITU-R BT.1359 lip-sync tolerances.]

**Unresolved [Inf].** Reconcile with CLAUDE.md's description of `frameSync_` (prime 2, serve 1). Confirm which picker the mac drill actually exercises.

## 3. No Program buffer on Metal

**Patterns.**
- **Decouple rendering from delivery with a bounded queue and a separate output thread.** OBS's graphics thread renders the final texture and queues the frame with its timestamp. Encoders and outputs run on another thread. [V-src: OBS backend design.]
- **One pipeline-wide latency applied at every sink.** All GStreamer sinks render at running_time plus the same latency, so the outputs stay mutually synchronized. [V-src: GStreamer latency design.] This is the same "matching audio delay" contract the spec already states.
- **Deadline timing on macOS.**
  - TN2169 recommends a display link for display sync, `mach_wait_until` for absolute waits, and `THREAD_TIME_CONSTRAINT_POLICY` for a real-time thread, with few such threads and no spin loops. [V-src: https://developer.apple.com/library/archive/technotes/tn2169/_index.html, archived, no longer updated.]
  - os_workgroup interval APIs (`os_workgroup_interval_start`/`update`/`finish`) schedule threads against regular deadlines. Apple documents them for audio. [V-src: https://developer.apple.com/tutorials/data/documentation/os/workgroups.md] Using one for a video thread is [Inf].
  - CAMetalDisplayLink only paces display presentation, not outputs. [BG: page did not render.]
- **Non-blocking GPU readiness.** Metal command-buffer completed handlers or `MTLSharedEvent` mark a slot ready without a CPU wait. [BG]

**Applies here?** Yes, and the 2026-11-27 spec already follows these patterns. It also says correctly that the buffer does not fix problem 1 or 2.

**Latency.** +33.3 ms or +50 ms by design, owner-approved. Audio is delayed to match through the `ProgramStreamClock` anchor.

**Recommendation.** Build it as specified: a 2-3 slot texture ring, a time-constraint delivery thread on absolute `mach_wait_until` deadlines (slot time + depth × T), readiness from completion events, and separate underrun / late-GPU / per-output counters. Sequence it after fixes 1 and 2 so upstream losses do not pollute its counters.

## 4. coreMutex over budget in 28-46% of samples

**Now partly explained [V-local].** The logs attribute the over-budget holds at `render.display-tick` (budget 8 ms) by phase. Across 4 runs (main r1/r6, branch r1/r7), 91-95 of every 93-99 attributed samples are dominated by **`monitors`** at about 6-8.3 ms. `program` is about 0.7-2.5 ms. The pre-read and lock-wait times are about 0. One startup hold had `program` = 16.6 ms. The sample is rate-capped, so the ratio is indicative.

So the monitor (multiview + preview) passes run inside the coreMutex hold. `MonitorShedPolicy` sheds above 90% of the 16.7 ms frame budget, so a roughly 9 ms tick never trips it even though it breaks the 8 ms lock budget. [Inf, from CLAUDE.md's description of the policy.]

**Patterns.**
- **Snapshot under the lock, work outside it.** Copy the immutable render inputs (plan, frame refs) under the lock, then encode and submit without it. Variants are double-buffered state and RCU. [BG]
- **Never hold a lock while pushing data downstream.** GStreamer's design rules say this. [BG]
- **Separate threads per stage.** OBS keeps the graphics, video-output and audio threads separate. [V-src] The repo's own planned monitor-compositor split is this pattern.

**Applies here?** Yes. The monitors phase needs scene state only for planning. GPU encode does not need the lock.

**Latency.** None. It can only reduce latency.

**Recommendation.**
1. **Find out what takes ~7 ms first.** That is a lot of CPU for two monitor encodes on an M3 Max. A blocking wait (drawable acquisition, `waitUntilScheduled`/`waitUntilCompleted`, an IOSurface lock) is the likely suspect. [Inf] Add sub-phase timing inside `monitors`.
2. **Move the monitor encode outside coreMutex.** Plan under the lock, encode after release, in the same tick, on the same thread. The longer-term step is the monitor split.
3. Do not raise the budget and do not shed quality to pass.

**[Inf]** A shorter hold may also reduce the tick jitter behind problems 1 and 2.

## Order

4 (instrument, then move monitors out of the lock), then 1 (`>=` grid decision, small), then 2 (phase-centred picker), then 3 (Program buffer per spec). Every step changes shared C++, so each needs both Windows and mac drills.
