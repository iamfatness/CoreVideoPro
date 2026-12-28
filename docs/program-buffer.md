# Program delivery buffer

The Windows D3D11 production path supports a startup-selected two- or three-frame
Program buffer. Three is the default. The saved preference is passed as
`COREVIDEO_PROGRAM_BUFFER_FRAMES` before launching the native child and remains
fixed across child recovery in the same app session. Changing it requires an app
restart; the Engine button only toggles Zoom capture.

At 60 Hz the added content delay is 33 1/3 or 50 ms. This is not total camera-to-
screen latency. Unsupported compositors report no active buffer and must not
apply the matching audio delay.

## Ownership and timing

Rendering, frame preparation, and scheduled delivery use separate D3D devices
and contexts. A bounded pool retains actual Program pixels; queuing handles to
the old overwritten render target would not buffer frames. Keyed mutexes guard
cross-device ownership. NV12 preparation carries the identity of its GPU frame.
The delivery packet owns its pixels, scene/overlay attribution, and scheduled
timestamp; output consumers must not attach an untagged latest NV12 sample.

The Program display export and the multiview Program cell have separate shared
textures. Preview and source monitoring remain live. A display consumer must not
block recording or network delivery. Display export contention and unconsumed
frames are recorded separately from queued output packets.

Early GPU readiness work uses a private delivery texture, leaving display
exports available to their readers. At the scheduled time the delivery worker
submits short copies to those exports. Submission that outlives its slot is
discarded before queuing the output packet; the timeline records the missed
slots instead of moving the anchor or delivering stale content later.

Commands publish immutable output configuration. The buffered video-output
worker does not acquire the render lock. RTMP, SRT, and NDI have independent
bounded workers; recording retains its separate encoder worker.

Program/master and stream PCM receive a sample-accurate delay of 1,600 or 2,400
sample frames at 48 kHz, crossing the existing 960-sample block boundaries.
Cue monitoring, metering, and ISO audio retain their original timing. Delayed
content keeps the continuous output audio clock; video uses its scheduled
delivery timestamp.

Recording retains the request time across settings updates and repeated start
commands. After its writer is ready, the first eligible scheduled Program frame
sets the shared mux epoch and starts at PTS zero. Startup audio is bounded and
trimmed to that same boundary; ISO tracks share it. Request, writer readiness,
and mux epoch timestamps remain separate diagnostics.
Program audio timestamps travel through the asynchronous writer queue instead
of being replaced with writer-thread arrival time. This prevents negative
opening video timestamps from discarding the first encoded keyframe.

File video is decoded ahead into a bounded queue. The render consumer selects
pixels using its scheduled content timestamp, without waiting for a decoder
worker to wake at the presentation deadline. Audio uses the same media epoch.
Recording proof reports real frames, synthetic preroll/tail frames, and audio
padding separately; padding never counts toward unique-frame acceptance.

## Source readiness wait (#1669)

Each render tick first composes the previous tick's reservation. Before that, it
may wait for the reserved sources: a scheduled capture arrival
(`CapturePresentationWindow`) or a CPU source's GPU preparation. The wait runs
under coreMutex. A capture-clock source (the arrival it named, and that arrival's
preparation) is waited for at most `kProgramSourceReadinessWaitNs` (1.5 ms, in
`PreparedProgramComposition.h`), or until the reservation's slot cutoff when that
comes sooner. The cap does not depend on the buffer depth. Every other source
keeps the depth-derived budget below: CPU-prepared Zoom feeds, clips and browser
frames, and completed GPU captures. The fix therefore adds no held frames on
those sources.

The old limit came from the depth: (depth − 1) × 16.7 − 8.33 ms, about 8 ms at
depth 2 and 25 ms at depth 3. Every canvas above 1080p runs depth 3 (#1640). On
the owner's 4K show (2026-12-27), a 59.94 capture card against the 60 Hz render
clock held the render thread 8-15 ms on about a third of the ticks.

A capture still missing at the cap is presented as a hold of the newest arrival
before it. Its admission evidence reads `state=held reason=capture-arrival-late`,
with `requestedFrameId` the scheduled frame. That frame counts as a held frame
(#1038). The capture clock then steps back by the same distance, so the next slot
names the late arrival. A source slower than its declared rate costs one repeated
frame each time its drift reaches the cap, instead of a wait on every tick.
A capture that stops publishing is held for at most `kProgramHeldExpiryTicks`
consecutive frames (300, about 5 s). That is the same bound after which admission
forgets a held picture. After it the layer is unavailable, so the picture goes
black (owner dropout ruling 2026-09-19: hold, then black). The first frame that
arrives again is shown at once. A source replaced with a new epoch is never held
across the change. A card that drops frames (a gap in its frame ids within the
same epoch) moves on to the next frame that arrives, and the clock moves forward
with it. That is neither a hold nor a black frame.
`[program-capture-hold]` logs at most once a second with the running total.
`[lock-hold-attribution]` reports the wait as its own phase, `program-ready-wait`;
`program` is compose and delivery only.

`[program-buffer-prepare]` logs one line every 10 s:
`window_s samples gpu_completion_us=[p50 p95 max] readback_copy_us=[p50 p95 max]`.
It used to log single slots of 10 ms or more, so a median of those lines was a
median of outliers.

## Missed slots are counted held repeats (#1674)

A slot that reaches its delivery deadline with no picture ready used to reach no
output at all. The recording then wrote a timestamp gap (variable frame rate), and
NDI and the raw FFmpeg path did not count it. Now the delivery worker delivers it
anyway, as a copy of the last delivered picture:
- the copy is flagged `ProgramFrame::programBufferHeld`, with `heldFromSlot` naming
  the slot whose picture it repeats;
- it carries the missed slot's own timeline timestamp and the next
  `deliverySequence`;
- it is counted in `programBuffer.heldDeliveries`.

Every buffered output then keeps a continuous frame grid and counts the repeat:
- the recording writes it as a repeated picture and counts it in its
  `heldFrames`;
- NDI and the raw FFmpeg stream/SRT path send it and count it in the sender's
  `programHeldFrames`;
- the virtual camera publishes it, and the drill excuses the repeat it sees only
  against `heldDeliveries`.

The GPU-direct encoder reads the render thread's encoder export, not the buffer.
It counts its own holds (`skippedProgramFrames`) and ignores buffer repeats.

Every slot a late deadline covered is repeated, a long stall included. The
delivered queue bounds real pictures (`depth + 2`, the oldest dropped when the
outputs stall) and held repeats (`kProgramHeldExpiryTicks`) separately, so the
real picture after a burst never trims the burst before the outputs take it.

At a live resize every slot has one owner. The replaced buffer owns every slot
it produced or already delivered when it retires (a repeat before retirement
included); the compositor reserves only in the replacement from then on. That
boundary is fixed at retirement, and a burst of repeats re-checks it on every
slot. While it drains, the replaced buffer repeats only its own slots it misses,
never a later one. One whose last reserved composition was cancelled still owes
that slot: the outputs keep reading it until the slot's deadline has passed,
and it delivers the slot as a repeat. A second live change before the outputs
drained the first replaced buffer queues the next one behind it; the outputs
drain them oldest first. A replacement retired before its own first picture
(still at its seam) still covers its seam up to its boundary, which is never
below its predecessor's, so the next replacement's seam starts right after. The replacement owns every later slot. Until it
delivers a picture of its own, its repeats copy the replaced buffer's latest
delivered picture, and its first repeats start right after the replaced
buffer's last slot (the seam). So the outputs see neither a hole nor a slot
twice, a render stall at the switch included. The compositor also hands the
replaced buffer's last picture to the replacement at adoption and when it
releases the drained buffer, so the repeat survives the outputs draining and
releasing the replaced buffer first. A synchronous rebuild hands over the old
buffer's last picture the same way.

The producer-side dedup in `AsyncEncoderSink` lets repeats through, and a repeat
never becomes its dedup identity.

A raw FFmpeg stream counts a repeat the wall pacer refuses as held too. A burst
arrives faster than the destination rate, and FFmpeg's constant-rate output
repeats the same picture over those slots.

Repeats stop after `kProgramHeldExpiryTicks` (300) in a row, because a producer
that stopped is an outage, not a late frame. A buffer that a live resize replaced
repeats only its own slots, so it drains and the outputs move to its replacement.

Every buffer build logs its slowest steps as `[program-buffer-build]`. A live
resize builds the replacement on a worker while Program runs, and that build has
stalled the render thread's GPU submission for 30-50 ms.

## Acceptance

CPU render overruns are diagnostic when buffered delivery still succeeds.
Acceptance requires zero buffer underruns and zero missed scheduled output
deadlines, with GPU readiness and every enabled destination measured separately.
A repeated image is emergency continuity, not a unique delivered frame.

`session.programBuffer` and `[program-buffer]` logs report buffer state and failure
counters. `deadlineMisses` measures retained Program GPU readiness against the
scheduled delivery deadline. Display-export work and actual presentation are
separate observations; a ready GPU frame does not prove on-time scanout.
`generation` changes when a replacement buffer is created, invalidating a
measurement interval that spans the replacement. These are internal observations, not proof of physical display or
destination completion. The strict QA validator fails closed when that evidence
is absent. Preserve source telemetry and exact hardware, workload, enabled
destinations, process/session identity, and interval alongside test results.

Required validation covers both depths: initial prefill, retained pixel/metadata
identity, audio delay across block boundaries, short absorbed stalls, longer
underruns, recovery without accumulating latency, source/Take/key transitions,
slow destination isolation, resolution-generation ownership, and shutdown.
Live acceptance and independent latency/A-V measurements remain necessary after
unit tests and builds pass.

## Current validation boundary

The native suite covers retained GPU/NV12 pixel identity, resource replacement,
independent draining, and actual multiview pixel progress at two fixed consumer
phases. The internal smoke runner measures each depth in a separate native
process and rejects generation changes, missing evidence, underruns, overflows,
readiness misses, and output sequence gaps.

Neither test establishes physical presentation. The WinUI surface currently
counts `Present` submissions; it does not correlate native Program identity
with displayed-frame completion. Strict display acceptance requires that
correlation and presentation evidence. A successful internal smoke report must
continue to set `framePerformancePassed` to false.

## Validation snapshot — 2026-09-07

The offline Windows candidate passed 684 native tests, 856 WinUI tests, and 68
JavaScript evidence tests. The opt-in real 1080p60 H.264 source test was also run
explicitly: all eight flash onsets and widths matched the source cadence.

Finalized recordings at both depths decoded from PTS zero with matching native,
packet, and decoded-frame counts. Worst source-corrected A/V offsets were
13.44 ms (two frames) and 11.34 ms (three frames). Neither recording interval
increased buffer underruns, overflows, GPU readiness misses, or output sequence
gaps. The longest interior recorded frame interval was 16.667 ms. No synthetic
video padding was needed in these two files; audio padding remains explicit.
The same binary also passed 30-second internal smoke intervals at each depth:
1,800 and 1,801 delivered packets respectively, with zero failure-counter
increments (`smoke-06.json`).

These measurements used an RTX 4090 with an older app instance still running
on the user's PC. They are bounded recording/internal checks, not an isolated
GPU benchmark, a live-meeting soak, or physical display/network acceptance.
The artifact report is `recorded-av-1788757375777-19b9af0c/report.json` under the
ignored `artifacts/program-buffer-final` directory. Native SHA-256:
`A7A24BD7C46907201326B4795C31B75DAB48B61F8D20CD0A9018AC1E3AD7110C`.
Earlier failing reports are retained. Merge acceptance remains pending.
