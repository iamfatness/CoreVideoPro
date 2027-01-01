# One destination failing cannot take the show down (beta slice, PR19 — output supervisor)

_Moved verbatim from `CLAUDE.md` (#737). Paths are relative to the repo root._

Each network destination now has a supervisor with **a generation, a health signal and a
bounded restart policy**. It is a decorator that sits OUTSIDE the per-protocol async writer:

```
CompositeOutputSender -> SupervisedOutputSender -> AsyncOutputSender -> RTMP / SRT / NDI adapter
```

The `ndi` and `ndi-graphics` senders are driven by the independent NDI output flag, not by
Streaming; stream destination edits never restart them (pinned by
`AsyncOutputSender.RemovingTheStreamDestinationNeverInterruptsNdi`).

**Outside, not inside — that is the entire isolation argument.** Every call the supervisor
makes lands on `AsyncOutputSender` (enqueue-and-return; `session()` is a cached snapshot),
so a wedged FFmpeg pipe or a blocked libNDI send cannot block the supervisor, the control
path, or a sibling destination. Restarts run on the supervisor's own thread — never the
render tick, never under `coreMutex`, the same reason `BrowserSourceHostAdapter` spawns on
its own supervisor thread.

- **The ladder is the HOUSE ladder** (`modules/OutputDestinationSupervisorPolicy.h`), adopted
  verbatim from `BrowserHostRestartPolicy` / `PluginHostRespawnPolicy`
  / `MediaCoreSupervisor`: 5→10→20→40→60 s, **give up after 5 consecutive failures**, reset the
  budget after a healthy RUN, and an operator reset (`recover`) always clears give-up.
- **HEALTHY = accepted units advancing, re-evaluated at read time.** `framesSent +
  audioFramesSent` is the only number that can only move when the transport actually took
  bytes from us. A launched FFmpeg child, a non-null `NDIlib_send_create`, or a status string
  reading "live" are all LAUNCHES, and each has been observed to survive the destination
  dying. Rule 7, at the exact point it was ignored.
- **Three budgets, three questions, and they are deliberately different numbers.**
  1000 ms = "is it producing right now?" (the SAME declared value as
  `core::kProducingProgressStaleMs` / the qualification judge's `encoderQueueAgeMs`, so health
  and the truthful lifecycle cannot drift apart); 5000 ms = "is it coming back on its own?"
  — restarting an encoder over a 1.2 s hiccup costs a reconnect and a keyframe for nothing;
  30 s = "has it earned its budget back?"; 15 s = "did it ever come up at all?".
- **Generations are checked by OBJECT IDENTITY, not a counter** (`DestinationEventStamp`
  carries a `weak_ptr` to the run token). the former show-engine supervisor's stated reason (retired, #1424) applies
  exactly: a number-only guard reds nothing when the child object is swapped, and a retired
  FFmpeg child's last snapshot would otherwise vouch for the generation that replaced it.
- **A terminal failure BYPASSES the ladder.** The show engine's exit 78 is the model: an
  unreachable endpoint is retryable, an inadmissible configuration is not.
  `isTerminalResultCode` names them (`endpoint-missing`, `rtmp-settings-{missing,invalid}`,
  `source-name-invalid`, `runtime-missing`, `ffmpeg-missing`, `*-output-unavailable`), and an
  **unknown code is RETRYABLE** — guessing "terminal" would silently stop protecting a
  destination, which is the failure this exists to prevent.
- **The adapter's own restart authority gives up too (#1316).** The RTMP/SRT/HLS sender
  re-opens its own FFmpeg transport through `TransportRestartFloor`, and the supervisor stands
  off while it serves that backoff (`ffmpeg-retry-backoff`). Until January 2027 the floor
  retried at its 60 s top rung forever, and the few units every doomed run accepted into
  FFmpeg's pipe ended each stand-off, so neither authority ever gave up: the owner's show of
  2026-12-31 retried a refused YouTube connect for 15 minutes. The floor now holds the house
  give-up as well: after 5 consecutive failed runs (none a 30 s healthy run) it stops
  re-opening and publishes `ffmpeg-retries-exhausted` with its sentence, which the supervisor
  takes as its own give-up (`isAdapterGaveUpResultCode`). A stream stop/start, `recover` or a
  settings change clears it. A run whose FFmpeg never opened its output ("Error opening
  output") is named `destination-refused`, and its sentence leads with "The RTMP destination
  refused the connection." instead of the broken stdin pipe.
- **Give-up is LOUD, never a private opinion.** The supervisor rewrites the published sender
  record to `status: failed` / `lastResultCode: "supervisor-gave-up"` with its reason, so
  `core::SenderLifecyclePolicy` (which reads `status`/`destinationHealth`) reports it as
  failed everywhere downstream. There is no second status machine.
- **It reaches a support bundle.** `outputSenders.senders[].supervisor` carries generation,
  healthy, gaveUp, consecutiveFailures, restarts, nextAttemptInMs, lastProgressAgeMs,
  acceptedUnits, staleEventsRejected, malformedObservations, failureClass, reason — and
  `/snapshot` serves `sessionState` verbatim, so it is visible immediately.
- **NDI's residual risk is PUBLISHED, not fixed.** `destinationIsolationTraits()` is the one
  place that says which destinations are actually contained: RTMP/SRT are out-of-process
  FFmpeg children in a job object and `interrupt()` ends them; **NDI is in-process** (runtime
  `Processing.NDI.Lib.x64.dll`, `send_send_video_v2` on the writer thread with `clock_video`
  set) and **implements no `interrupt()` at all**, so a wedged libNDI send can be detected,
  published and escalated but NOT released — the writer is detached after
  `AsyncOutputSender`'s 2 s grace and leaks until exit. Moving NDI out of process is PR 20/28.
  The NDI graphics key (`ndi-graphics`, [ndi-graphics-key.md](ndi-graphics-key.md)) has
  the same traits and its own writer and supervisor.
  An UNKNOWN destination is assumed unprotected; never claim isolation that was not established.

Tests: `native/tests/OutputDestinationSupervisorTest.cpp` — the ladder, the health rule, and
a deterministic in-process fault host covering hang, crash, malformed reply, IPC disconnect,
stale completion, restart, terminal failure, and off-caller-thread action.

**Build gotcha this shipped with:** widening `OutputSender` (in `Interfaces.h`, included
almost everywhere) while another agent was building in the same `native/build-dev` left a
test TU compiled against the OLD struct. The symptom was NOT a link error — it was
`FAST_FAIL_STACK_COOKIE_CHECK_FAILURE (0xC0000409)` inside a test that stack-constructs
`MediaCore`, at a different point on each run, which reads exactly like a heap race in
someone else's code. **After changing a widely-included struct, rebuild with `--clean-first`
before believing any crash you see.**

## A stuck writer is not a dead stream (#1718)

The 5 s stall rule judges `acceptedUnits`, which comes from the destination's
snapshot. `AsyncOutputSender`'s writer thread publishes that snapshot, so a writer
stuck in one call freezes it while the transport keeps delivering. The #1716
drill had exactly that: the SRT receiver got every picture while the snapshot
stood still for about 10 s. The supervisor restarted that working stream, and
the reconnect failed, because an SRT listener takes one caller.

Each cycle the supervisor now also reads `liveTransportProgressUnits()`, straight
from the sender's atomics without the writer thread (`-1` for a sender that cannot
say). It counts VIDEO payload only: the GPU path's complete access units, the raw
path's frame bytes. That is the same measure as `acceptedUnits`. It does not count
stdin bytes, because audio and PAT/PMT keep flowing into stdin when the video
path is wedged. If the snapshot is stale past 5 s but the video payload grew
within the last second, it is a stuck writer and nothing is restarted, **for at
most 30 s** (`kStalledWriterCeilingMs`). Past that the ordinary fault is armed
and the destination is restarted whatever the transport says:

- the decision is `writerStalled`, and `outputSupervisor.writerStalled` is set
  in the snapshot;
- the sender shows `status=warning`, `lastResultCode=writer-stalled`, and a
  warning naming how long it has been stalled;
- the log gets one line per episode: `[outputSupervisor] ... NOT restarting`.

When the transport's video stops too, or the stall passes 30 s, the destination
is restarted. A stuck worker call over 1 s is named with its stage and duration by
`AsyncOutputSender` (`[asyncOutput] SLOW worker call`).

## Behind (#1683)

Each `AsyncOutputSender` worker counts the syncs submitted to it and the syncs it applied over
the last full second, and the age of the oldest Program audio still in its queue
(`asyncWorker.syncsSubmittedLastSecond`, `syncsSentLastSecond`, `pendingAudioMs`, `behind`).
It is **behind** when it applied fewer than 90% of at least 10 submitted syncs, or audio has
waited more than 200 ms. Its live senders then read status `warning`, destination health
`warning`, `lastResultCode: output-behind` and a warning such as `Behind: 3 of 60 fps, audio
400 ms`. `output-behind` is not a terminal code, so the supervisor does not restart on it.
"Behind" is judged only once the sender has been live for 1.5 s (`kBehindSettleMs`), and the rate only
from a window that began after it went live: creating the sender (the first sync) or recreating it
(`recover()`) queues audio and leaves a partial window, which never reads as behind. A destination
that is `starting` (live, no receiver yet) keeps that health under the overlay. Program audio the
5 s backlog cap drops is counted in `asyncWorker.droppedAudioMs` and logged
(`[asyncOutput] Program audio backlog over 5 s`); the kept block's start time moves by what was dropped.

NDI clocking and frame grid: the Program and graphics-key senders ask libNDI to clock **neither**
stream (`NdiSendClocking`, `modules/NdiSendApi.h`). Both streams are sent from one serial worker,
and its syncs already arrive on the Program render clock. With audio clocked, a single slow frame
left an audio backlog the clocked send could only drain at real time while new audio kept
arriving: the worker never caught up and NDI Program ran at about 3 fps for the rest of the show
(#1683; the NDI SDK says a sender submitting both from one thread should clock at most one). With
video clocked, a stall that overran a frame could never be caught up, so a frame was lost.
Instead the NDI workers keep up to `kNdiMaxPendingSyncs` (3) pending Program frames and send them
in order, faster than real time after a stall, each with its own timecode (a continuous frame
grid); only beyond that is the oldest superseded, counted in `asyncWorker.droppedSyncs` and logged
(`[asyncOutput] ndi: N pending Program frames; superseding M`). Other destinations keep only the
newest pending frame (`AsyncOutputSender::Options::maxPendingSyncs` = 1). Program audio carries
its media-clock time through the queue (`submitAudioAt`), and NDI audio and video timecodes are
that time in UTC, so audio sent late keeps its own time. The graphics key carries its Program frame's timecode too, so key and fill match frame for frame through a catch-up burst (a downstream keyer pairs them), and it is published at the fill's size (`docs/reference/ndi-graphics-key.md`, "Key and fill are one raster"). The steady-to-UTC offset is read once per process (`ndiSteadyToUtcOffset100ns`), so the fill, the key and audio turn the same media-clock stamp into the same timecode, bit for bit; reading both clocks at each send gave each sender its own offset, a few hundred nanoseconds apart. The price: NDI timecodes follow the steady clock, so over a long show they drift from wall-clock UTC by the two clocks' rate difference, typically a few ppm (about 10-40 ms over 3 hours). They never drift against each other.
