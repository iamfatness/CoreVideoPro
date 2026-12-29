# Recording write-queue specification

Implementation specification, October 7, 2026. Work ranking stays in [BACKLOG](../BACKLOG.md). This document defines the recording-path queue split. It is not a second work queue.

The live Program buffer stays 2 or 3 frames. Recording does not. A disk stall must become latency in the file while a bounded write queue has room, and an explicit drop only after that queue is full. One slow ISO file must not evict Program or another guest.

Pre-roll is out of scope. vMix does not arm a circular buffer on normal program or MultiCorder recording either. Seconds of history belong on a replay path, not on this recorder.

## Why this is a gap

vMix keeps a Recording Memory Buffer (recommended value 10) between the encoder and the disk so a slow write does not become a dropped frame. Instant Replay sizes that cushion in seconds. CoreVideo Pro does not have that split.

Current recording path, from [iso-recording.md](iso-recording.md):

- The approved Program presentation buffer is 2 or 3 frames, default 3, applied after restart. At 60 fps that is 33.333 or 50 ms, with matching Program audio delay. A render overrun absorbed there is diagnostic, not an output failure.
- ISO video is arrival-driven. The render gather appends each newly seen `(sourceId, frameId)` to `pendingIsoVideoQueue_`, capped at `kMaxPendingIsoFramesPerSource = 4`. `renderIsoVideoTick` drains the queue. A late tick adds latency, not lost frames, up to that cap.
- `AsyncEncoderSink` is one dispatcher. Each ISO file has its own `RecordingTrackWorker`, so encode is parallel. Under disk pressure the sink drops ISO video to latest inside its budget. Program is protected by priority, not by a deep write queue.
- The 2026-09-18 eight-ISO 1080p60 run shed 8,482 ISO video items over about 100 seconds and did not recover inside the session. Dispatcher drops and writer drops are already split: `encoderEvidence.isoVideoBySource.<id>.dropped` versus `recording.streams[].droppedFrames`.

That is live-path plumbing with a short cushion. It is not a recorder.

## Outcome

Deliver playable Program and per-source ISO files that keep every gathered frame across a disk hiccup no longer than the write queue. Presentation cadence, the 2–3 frame Program buffer, and Program audio delay do not change. Overflow stays loud and charged to the writer that lost the picture.

Do not add steady-state latency to Program, Preview, multiview, virtual camera, or stream senders. Do not unbounded-queue frames into RAM. Do not implement pre-roll or instant replay in this change.

## Recording start and UI truth

Owner clarification, October 8, 2026: capture need not begin at the button click,
but recording must already be happening when the UI says Recording.

The click requests a take. While the selected pipelines initialize, the UI
reports Preparing; it must not show Recording or start the recording-duration
counter from the request time. Preparation stays off all live media threads.
It does not require pre-roll or a separate operator arm action.

Program and every selected ISO must be ready for the actual source geometry and
recording profile before a single shared capture boundary is selected. Every
required file must then show committed real video and, where configured, audio
from that boundary before the UI publishes Recording. An opened file, accepted
queue item, held first frame or Program-only progress is insufficient evidence.
A missing or failed selected source must surface an explicit preparation failure
or incomplete selection; it must not silently become a successful full take.

The requested time, actual shared capture start, preparation delay and observed
first commits remain distinct evidence. The duration counter uses actual capture
start. Preparation media is outside the promised take; media admitted at or after
that boundary must be preserved under the recording queue contract. Do not move
the boundary after loss or relabel already accepted missing footage to hide it.
All files keep the same epoch and audio remains aligned.

Preparation needs an explicit bounded timeout and operator-visible error/cancel
path. Stop during Preparing cancels preparation without briefly publishing
Recording. Changes to selected sources or profiles invalidate readiness for the
old configuration. After start, existing stalled-writer health remains based on
continuing real file progress.

## Ownership

| Component | Owns | Must not |
|---|---|---|
| Program presentation buffer | 2 or 3 composed frames for on-air delivery | Wait on disk, encoder open, or an ISO writer |
| Gather (`pendingIsoVideoQueue_`) | Arrival dedup and a short handoff into the recorder | Become the disk cushion. Cap stays a gather bound, not the write bound |
| Program recording queue | Bounded FIFO of Program video and Program audio for the program file | Drop while it has room. Evict an ISO frame to save itself by stealing another writer's slot |
| Per-ISO write queue | Bounded FIFO of that source's video frames and audio stem packets, owned by its `RecordingTrackWorker` | Evict Program or another source. Share one global ISO budget that bills the arriving guest for a frame another guest lost |
| Dispatcher | Route a gathered frame onto the owning writer's queue and return | Encode, mux, or block the render thread on disk |

Hand off frame references, not pixel copies, until a writer must convert or encode. I420 to NV12 stays off `coreMutex` and off the audio worker, as it does now.

## Queue contract

Default depth is 10 frames of video per writer, Program included. That matches the vMix recording-memory recommendation and is a capacity limit, not intentional latency. At 60 fps a full queue is about 167 ms of file delay, not 167 ms of on-air delay.

On Windows, selected ISO writers open during Preparing, using their source's
native geometry and configuring audio before BeginWriting. Program chooses the
shared capture boundary only after all selected pipelines are ready. Media
between readiness and publication of that boundary is retained and trimmed to
the common epoch; writer initialization is outside the take. Geometry changes
while preparation is pending invalidate that writer's readiness. After readiness,
the existing conformer handles geometry changes without reopening the file.

The UI shows Preparing until Program and every selected ISO have committed real
video and configured audio. Program progress alone cannot publish Recording.
Missing readiness fails after 15 seconds; Stop during preparation cannot publish
Recording. Capture timestamps and the elapsed timer use the actual shared epoch.

Startup retains the existing bounded burst allowance (at most 96 video items,
also subject to the file's byte reservation) until the first committed sample's
backlog drains into the steady-state limit. Codec open may exceed the ten-frame
window. Removing this allowance reproduced a clipped ISO head in the existing
eight-writer test. This is startup admission, not pre-roll; startup loss remains
separate and visible. Steady-state capacity is the configured 4–30 frames.

**Record start loses no Program frames (#1649).** The same allowance exists one
stage earlier, in `AsyncEncoderSink`'s dispatch queue. That queue's Program cap
is 6 frames, and its thread is blocked inside the synchronous writer open
(`openRecordingWriters`, 62–870 ms measured at 1080p60). From `Start` until that
open returns and the backlog it built drains back to the cap, Program frames are
HELD. The hold is bounded by `maxStartupVideoQueue` (96 frames) and
`maxStartupVideoBytes` (1 GB across every queued generation and over Program
AND ISO video, #1656); past either
bound the take's oldest held frame is shed and counted in
`recordingStartupDroppedVideoFrames`.
- **Program-only take:** it starts at the first Program frame scheduled at or
  after the Record request (`RecordingStartBoundary` gets the request time as its
  threshold, at the open and at the independent writers' epoch re-anchor), not at
  writer readiness. The held frames are therefore muxed instead of being
  discarded as startup. Audio is trimmed to the same epoch.
- **Take with ISO tracks (#1656):** starts at the request too, on Program and on
  every stem.
  - The selected ISO encoders open lazily, on each source's first frame (about 1 s
    for eight 1080p writers). Everything produced meanwhile is held: Program video
    and audio in the Program worker, whose work item waits in
    `waitForIsoPreparation` until every ISO is ready or the take closes; each
    stem's video and audio in its own worker, behind that file's preparation, where
    it waits for the shared epoch.
  - Before #1656 the adapter refused all of it, which cost about a second of every
    track at each Record start.
  - The per-source ISO dispatch cap rises to `maxStartupVideoQueue` during the hold.
    Every file's worker has a startup byte budget, `startupBudgetBytes` (1 GB,
    owner ruling 2026-12-27), shared like the steady 512 MB budget. Past it the
    oldest held frame is shed and counted.
  - Each worker keeps its startup budget until its first frame is written AND the
    upstream backlog has drained (`setStartupBacklogPending`).
- **Proof fields are per take:** `recordingStartupDroppedVideoFrames`,
  `recordingStartupDroppedAudioPackets` and `encoderQueueDropped*` report the
  take's own losses. The sink's lifetime counters stay available through its
  accessors.

Audio uses the same time window, sample-counted, on that writer's audio queue. A video queue at 10 frames and an empty audio queue is a bug. Silence-fill on the shared `RecordingPtsClock` epoch stays. A gap is filled, not slid.

Audio headroom (#1656): a file's steady audio limit is at least `RecordingQueuePolicy::audioReserveSamples` (96 x 960 samples, 1.92 s at 48 kHz, already reserved per file in the 512 MiB budget), never only the picture window. Audio arrives ahead of its matching picture, so with the picture window alone (167 ms for Program at depth 10 / 60 fps) a short writer stall under eight ISOs refused 0–4 packets a take while no picture was lost. Audio is bounded by its own sample limit only: the byte budget and the take's startup byte pool are for pictures, and a queue the video keeps full to its byte limit never refuses an audio packet. `lastOverflowReason` names `byte-capacity`, `startup-pool`, `video-capacity` or `audio-capacity`.

Steady hold (#1656): a file switches from its startup budget to its steady budget only after its queue has stayed within the steady budget for `RecordingQueuePolicy::steadyHoldMs` (2 s). Live, every encoder of an 8-ISO take stalls 0.3-0.7 s about a second in, after its first output; switching the moment a queue was within budget overflowed every file at once (1-5 ISO frames a take, Program misses). The old picture-sized audio limit had hidden this by delaying the switch. Every write-queue drop is logged as `[recording-queue-drop]` with the file and the queue's state.

Rules:

1. Enqueue at gather time. PTS is the gather stamp, not the write time. A drain must not collapse a burst onto one instant.
2. The queue is FIFO. Do not drop-to-latest while space remains. Drop-to-latest is the overflow policy only.
3. Program never drops while its queue has room. ISO overflow drops that source's oldest queued picture, charges that source, and leaves every other writer alone.
4. A writer blocked on disk stops accepting only after its own queue is full. The dispatcher does not sit in `WriteSample`.
5. Startup drops stay in `startupDroppedVideo` / `recordingStartupDroppedAudioPackets` until the writer's first committed sample. They must not poison the steady-state loss counter.
6. Stop drains each writer's queue, then finalizes that file. A stop does not discard queued frames to make finalize look fast. Finalize timeout is explicit and counted.

Depth is a setting on the recording session, default 10, range 4–30. It is not the presentation buffer setting. Changing it does not require an app restart unless the encoder session is already open; a change applies on the next Record start.

Memory is bounded. 10 frames of 1080p60 NV12 is about 30 MB per writer before encode. Eight ISOs plus Program is about 270 MB of uncompressed references if every queue is full and frames have not been encoded. Prefer holding compressed access units once the worker has encoded them, and keep at most one uncompressed frame in flight per worker. Report high-water bytes on the recording snapshot. Refuse to raise depth if the projected cap exceeds the existing frame-allocation budget; say so, do not silently shrink.

The Windows implementation uses raw frame references: Media Foundation's sink
writer owns encoding and muxing together. The ten-frame FIFO absorbs a blocked
writer; it is not a separate encoded-packet queue. A recording retention ceiling
of 512 MiB is separate from the GPU preparation pool. Projection includes the
short dispatcher handoff, one in-flight frame per writer, thumbnails and audio;
per-file byte reservations also enforce the ceiling during startup or a source
size change. A byte refusal must remain distinguishable from a full video FIFO.
Each ISO is projected at its own size when known and at the ISO dispatch depth;
a start whose set depth does not fit runs at the deepest depth that does, with a
recording warning, and is refused only when none from 4 fits
(`RecordingQueuePolicy::fittingDepth`, #1521).

**ISO stall ride-through (#1658).** Under load an ISO writer's Media Foundation
write blocked for about 500 ms (two ISOs' writes blocked 503 ms at the same
instant) while the steady 10-frame queue covered 333 ms at 30 fps, and the ISO
dropped frames. The #1656 startup pool covers stalls while a take starts; past
its hold, every ISO's STEADY queue now holds `kIsoStallRideThroughMs` (1000 ms)
of video at the take's frame rate (31 frames at 30 fps, 61 at 60), never fewer
than the set depth. The Program queue keeps the set depth. To pay for it, the
steady budget grows when ISOs are armed (`isoBudgetBytes`): an eighth of
physical memory, between 512 MiB and 2 GiB (a take without ISOs keeps
512 MiB). Eight 1080p Zoom ISOs at 30 fps project to about 0.97 GB, so a
machine with 8 GB of memory or more rides through a full second. A smaller
budget gets the deepest ISO queue it can pay for (never below the set depth),
logged as `[recording] iso steady queue N frames (M ms ...)` and named in
`recording.warning` when it is under the target. Each ISO's steady byte room is
never below what its steady depth needs.

The memory a take can retain, worst case, is therefore bounded by three
separate ceilings: the **set-depth budget** (`RecordingQueuePolicy::budgetBytes`,
512 MiB) that admits the operator's queue depth at Record; the **steady ISO
budget** (`isoBudgetBytes`: an eighth of physical memory, 512 MiB to 2 GiB,
only with ISOs armed) that pays for the 1 s ISO ride-through; and the **startup
pool** (`startupBudgetBytes`, 1 GiB, #1656) shared by every file while a take
starts. Worst-case retention for a take with ISOs is the steady ISO budget
plus the startup pool (up to 2 GiB + 1 GiB on a 16 GiB machine). Each ISO close logs
`video_depth` (the steady FIFO depth in force), `queue_high_water`,
`high_water_bytes`, `byte_capacity` (its steady byte room) and
`last_overflow`. Queue drops are logged for the first 5 per file and then every
100th, each with its running number; the counters stay exact, and a file with
more drops logs one `total drops=...` line when its writer exits, or when
Stop abandons a wedged writer (whichever comes first; the `ABANDONED` line also
carries `dropped_video` and `dropped_audio`). Every recording file's write-side
calls are timed (`RecordingTimedByteStream`): a slow one logs
`[recording-io]`, and a blocked `WriteSample` logs `[recording-writer] ...
WriteSample blocked` with the file's slow-call count at that moment.

## Failure behavior

| Condition | Recording result | Live result |
|---|---|---|
| Disk slower than realtime for less than the queue | Frames land late in the file. No drop counter increment | Unchanged |
| Queue full | That writer drops, charges itself, surfaces `recording.warning` with the source name | Unchanged |
| Program queue full | Program recording warns. ISO queues are not raided to save Program | Unchanged |
| Selected writer open fails | That file is refused and loud; the take cannot claim Recording and preparation times out | Unchanged |
| Core restart mid-record | Existing resume-in-a-new-folder behavior. Queues do not survive the process | Unchanged |

Unknown delivery stays unknown. A queue depth reading is not proof the file is playable. Finalization evidence remains the playable-file check.

## Evidence

Extend the existing recording and encoder evidence. Do not add a parallel status path.

Per writer, Program and each ISO:

- `queueDepth` configured, `queueHighWater`, `queued`, `written`, `dropped`, `startupDropped`
- `oldestQueuedAgeMs` while recording
- `videoWorkUs` and `completedVideo` stay, so a mean over 16,667 µs at 60 fps still means that track cannot hold rate

`session.encoderQueueDroppedVideoFrames` may keep summing dispatcher and writer drops, but the spec requires the split counters above. A single summed number cannot diagnose this change.

Operator surface: if any recording writer is dropping, Health says which file and whether the queue is full. Do not invent a new panel in this slice. A support-bundle field is enough until the owner ranks a UI row.

## Slices

1. Program write queue only. Inject a stalled program writer. Frames that fit are written after the stall. Presentation underruns do not increase. Existing program A/V tests stay green.
2. Per-ISO write queue, replacing global drop-to-latest. An eviction test must charge the source that lost the picture. A fast guest must not be able to empty a slow guest's queue while the slow guest still has room.
3. Evidence and the depth setting. Headless `validate-iso-record.mjs` grows a stall case: eight sources, injected write block shorter than the queue, zero steady-state drops, non-zero high-water.
4. Installed acceptance only after the owner ranks it. A synthetic stall is not a show-night proof.

Slice 1 lands with its test. Do not merge the queue type with no consumer.

## Tests

- A Record request stays Preparing while any selected file is unready; Program
  progress alone cannot publish Recording.
- Recording is published only after all required files commit real media from
  the shared capture boundary, with no lost media inside the take.
- Source/profile changes, preparation failure/timeout, and Stop during Preparing
  cannot leave a false Recording indication.
- Report request-to-start delay separately; the timer uses actual capture start.

- Program queue absorbs a blocked write and commits the held frames in order, PTS unchanged.
- ISO queue full drops only that source. Program `dropped` stays 0.
- Gather cap and write-queue cap are different constants. Filling the write queue does not change `kMaxPendingIsoFramesPerSource`.
- Stop drains, then finalizes. A moov is present. No 0-byte tail.
- Repeated disabled-state Stop before any recording exists leaves recording idle
  (no invented recording snapshot or finalization), and does not reserve the
  encoder generation against a later non-recording output. A synchronous sink's
  returned stopped state is terminal evidence; an asynchronous sink still owns
  its barrier/lifecycle. Repeated Stop after completion retains that outcome.
- Presentation buffer setting still reads 2 or 3 after the recording depth is set to 10.
- The seven `EncoderRecordingSession.*` Windows tests still see exact counts on the wrapped sink. Async snapshot lag stays on `AsyncEncoderSink::session()`, not on the Media Foundation sink.

## Non-goals

- Pre-roll, arm-to-record, or a replay circular buffer.
- Changing Program presentation depth, stream sender queues, or monitor isolation.
- Sharing one hardware encoder across ISO files.
- Raising ISO fidelity above the render gather rate. A source faster than the gather is still capped at about 60 distinct frames per second until `ZoomEngineRuntime` stops publishing latest-only.
