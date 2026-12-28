#pragma once
#include "modules/RecordingCloseBounds.h"

#include "core/OutputLifecyclePolicy.h"
#include "modules/EncoderSessionReadPolicy.h"
#include "modules/Interfaces.h"

#include <atomic>
#include <array>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace corevideo::modules {

// Decorator that makes the per-frame encoder path NON-BLOCKING so a slow disk
// (Media Foundation WriteSample) or a stalled recording writer can never wedge
// the audio/output worker that calls submit()/submitAudio() every tick.
//
// WHY: the Phase 2 audio/output worker runs the mix, monitor render, loudness
// meter, encoder submit and output-sender sync under `audioOutputMutex_`. When
// the wrapped encoder's submit blocked on disk I/O under load, the whole worker
// collapsed (soak: 47 -> 0.6 ticks/s) AND — because stop-recording also needs
// `audioOutputMutex_` to finalize the container — the operator could not stop
// the recording for minutes. Draining the encoder onto its own writer thread
// keeps the worker's mutex hold bounded (a cheap enqueue), so it never collapses
// and stop-recording gets the lock promptly.
//
// POLICY:
//   - submit(video): enqueue and return. When the pending-video backlog exceeds
//     `maxVideoQueue`, the OLDEST pending frame is dropped (drop-to-latest) so
//     the recording degrades to a lower effective fps instead of the worker
//     stalling or memory growing without bound.
//     Caps cover ALL queued generations. If older stopped takes hold the entire
//     budget, new incoming media is dropped instead, preserving their tail.
//   - submitAudio: enqueue and return. Audio drops are audible, so the audio cap
//     is generous; beyond `maxAudioQueue` the oldest packet is dropped.
//   - configureRecording / start: NON-BLOCKING. They are re-emitted every sync
//     while recording, so a blocking wait would couple the command thread to the
//     writer's queue drain each tick. Ordering (container open ahead of frames)
//     is preserved by the single FIFO queue; start() returns starting until
//     the writer reports actual output progress.
//   - stopRecording: NON-BLOCKING. The caller holds coreMutex, so it closes the
//     producer gate and enqueues a FIFO barrier. Already-accepted media drains
//     before asynchronous Finalize, preserving the take's A/V tail. The bounded
//     finalize GRACE is enforced at teardown (destructor), where no lock is held.
//   - session(): returns a thread-safe snapshot refreshed at control barriers,
//     drained bursts and a 100ms observation backstop, including idle file work.
//
// The dispatcher owns calls into the wrapped sink. Adapters that opt into
// independent recording queues own file state on dedicated workers and publish
// immutable snapshots; legacy adapters retain dispatcher ownership. All writer-touched state lives in a shared control block so
// teardown can bound its wait: the destructor signals the writer and joins within
// `finalizeGrace`; if the writer is still stuck in a blocking Finalize past the
// grace it is DETACHED — it keeps the shared block (and the wrapped sink) alive
// via its own shared_ptr, so process shutdown never hangs and nothing dangles.
class AsyncEncoderSink final : public IEncoderSink {
 public:
  struct Options {
    // Max pending PROGRAM video frames before drop-to-latest kicks in.
    size_t maxVideoQueue = 6;
    // #1649: while a take's Start is applied (the synchronous Media Foundation
    // open: 233-544 ms measured at 1080p60, i.e. 14-33 frames) and until the
    // backlog it built drains back to maxVideoQueue, Program frames are HELD,
    // not shed. Bounded by frames (96 = 1.6 s at 60 fps, the downstream
    // RecordingTrackWorker's own startup budget) and by bytes (512 MB, the
    // recording queue budget: about 41 frames at 4K NV12). #1656: ISO video too,
    // per source, within the same byte budget (1 GB, owner ruling 2026-12-27).
    size_t maxStartupVideoQueue = 96;
    size_t maxStartupVideoBytes = 1024ull * 1024 * 1024;
    // Short dispatch handoff PER SOURCE. Disk buffering belongs to that file's
    // RecordingTrackWorker, independently of every other writer.
    size_t maxIsoVideoQueuePerSource = 4;
    size_t maxIsoVideoQueue = 256; // legacy adapters without independent file workers
    // Max pending PROGRAM audio packets before the oldest is dropped.
    size_t maxAudioQueue = 96;
    // Retain ISO audio through the synchronous Program open. Dispatch to the
    // per-file workers is cheap; a four-packet cap clipped startup audio.
    // Like Program audio, this budget is bounded to 96 packets.
    size_t maxIsoAudioQueue = 96;
    // Bounded wait for teardown's writer join (the finalize grace at shutdown).
    // #1636: also the no-progress bound for a running close: a close that has
    // made no progress (IEncoderSink::closeProgress) for this long is reported
    // "timeout"; one still progressing is "finalizing" until finalizeCeiling.
    std::chrono::milliseconds finalizeGrace{4000};
    std::chrono::milliseconds finalizeCeiling{recordingFinalizeCeiling()};
    std::chrono::milliseconds preparationTimeout{15000};
  };

  explicit AsyncEncoderSink(std::unique_ptr<IEncoderSink> inner);
  AsyncEncoderSink(std::unique_ptr<IEncoderSink> inner, Options options);
  ~AsyncEncoderSink() override;

  AsyncEncoderSink(const AsyncEncoderSink&) = delete;
  AsyncEncoderSink& operator=(const AsyncEncoderSink&) = delete;

  void configureRecording(const RecordingSessionRequest& request) override;
  OutputSession start(const std::vector<std::string>& destinations,
                      const std::vector<std::string>& isoParticipantIds) override;
  void submit(const ProgramFrame& frame) override;
  void submitIsoVideo(const std::vector<IsoSourceVideoFrame>& sources) override;
  void submitIsoAudio(const std::vector<IsoSourceAudio>& sources) override;
  void submitAudio(const float* interleaved, int frameCount, int channels, int sampleRate) override;
  void submitAudioAt(const float* interleaved, int frameCount, int channels, int sampleRate,
                     int64_t timelineTimestamp100ns) override;
  // A3: forwarded straight to the inner sink — the interface contract makes
  // the implementation thread-safe (an atomic store), so no queue item.
  void setAudioContentLatencySamples(int latencySamples) override;
  // Trial watermark: forwarded straight to the inner sink, like the latency
  // above (thread-safe by interface contract), so no queue item.
  void setIsoWatermark(std::shared_ptr<const compositor::WatermarkImage> image) override;
  void stopRecording() override;
  OutputSession session() const override;

  // Test/diagnostic accessors (not part of IEncoderSink).
  // Number of video / audio items dropped by the backlog policy in STEADY
  // STATE. Startup shedding is counted separately (see below) so a clean run
  // does not report steady-state loss it did not have.
  [[nodiscard]] uint64_t droppedVideoFrames() const;
  [[nodiscard]] uint64_t droppedAudioPackets() const;
  // Video items shed while the writer was still applying Start. The Media
  // Foundation open is synchronous and runs as a FIFO item on the writer thread
  // (measured 95-250ms), while the producer keeps submitting at 60Hz because
  // `recording.status` already reads "recording". Those 7-9 frames are a
  // CLIPPED HEAD, not steady-state loss: no frame is missing from the file
  // (muxed count equals submitted count, preroll zero), the first 95-250ms of
  // the show simply is not in it. Audio has had this distinction since
  // recordingStartupDroppedAudioPackets; video did not, so every startup drop
  // landed in droppedVideo and made a fail-closed judge report a false red.
  // Reported, never hidden.
  [[nodiscard]] uint64_t startupDroppedVideoFrames() const;
  // Audio shed while a Start is outstanding (not yet applied), e.g. behind the
  // synchronous open or the capacity-probe wait. Kept out of droppedAudioPackets().
  [[nodiscard]] uint64_t startupDroppedAudioPackets() const;
  // Freshness budget behind `producing` (see core/OutputLifecyclePolicy.h). The
  // default is the qualification policy's declared encoder staleness; tests
  // shorten it so a wedged writer can be proven to decay without a real sleep.
  void setProducingStaleMsForTest(int64_t staleMs);
  // Block until every item enqueued so far has been applied by the writer, or
  // `timeout` elapses. Returns true if fully drained. Lets tests observe the
  // deterministic post-drain session() without sleeping on wall-clock guesses.
  // Final review of #1657: how often the hung-open watchdog woke (tests).
  uint64_t watchdogWakeupsForTest() const { return state_->watchdogWakeups.load(); }
  bool drainForTest(std::chrono::milliseconds timeout);

  // Process-lifetime counters, explicitly distinct from media written. Array
  // order: configure, start, program-video, iso-video, program-audio, iso-audio,
  // stop. Completed calls include exceptions and may be no-ops; only writer
  // counters prove progress. Times are steady-clock milliseconds (not UTC),
  // zero means unobserved. Written counts are the inner sink's reported Program
  // counts, not durable bytes or ISO progress. No per-frame history is retained.
  // ISO-3 (fidelity): per-source ISO VIDEO accounting. `framesWritten` on an
  // ISO stream is an APPEND count and says nothing about how many DISTINCT
  // source pictures reached the file, which made any change to the ISO cadence
  // unverifiable. These are counted at the two places that can tell the
  // difference: the producer-side (sourceId, frameId) dedup, and the writer.
  struct IsoVideoSourceEvidence {
    uint64_t submitted = 0;          // distinct (sourceId, frameId) accepted into the queue
    uint64_t duplicateRejected = 0;  // re-submissions of a frame id already accepted
    uint64_t dropped = 0;            // shed by the backlog policy before the writer saw them
    uint64_t written = 0;            // items the writer applied for this source
  };

  struct Evidence {
    std::array<uint64_t, 7> enqueued{}, completedCalls{}, queuedByKind{};
    uint64_t generation = 0, operationGeneration = 0, operationSequence = 0;
    std::string operation = "idle";
    std::string lifecycleState = "unavailable";
    int64_t operationStartedMs = 0, operationAgeMs = 0;
    uint64_t queueDepth = 0;
    uint64_t droppedVideo = 0, droppedAudio = 0;
    // Startup shedding, kept OUT of droppedVideo (see startupDroppedVideoFrames).
    uint64_t startupDroppedVideo = 0;
    std::map<std::string, IsoVideoSourceEvidence> isoVideoBySource;
    int64_t oldestQueuedAgeMs = 0, lastWriterProgressMs = 0;
    int64_t programVideoWritten = 0, programAudioPacketsWritten = 0;
    uint64_t writtenGeneration = 0;
    uint64_t stopGeneration = 0;
    int64_t stopRequestedMs = 0, finalizeStartedMs = 0, finalizeFinishedMs = 0;
    // not-requested | pending | running | finalizing (past finalizeGrace, still
    // progressing, #1636) | timeout | returned | failed
    std::string finalizeResult = "not-requested";
    uint64_t finalizeTimeouts = 0;
    // #1636: a Start accepted while the previous take's close was still
    // running waits for it on the writer lane. True while it waits; the last
    // such wait, in ms, once it applied.
    bool startWaitingForClose = false;
    int64_t startWaitedForCloseMs = 0;
    std::string firstFailure;
    uint64_t firstFailureGeneration = 0;
    int64_t firstFailureMs = 0;
  };
  [[nodiscard]] Evidence evidence() const;

 private:
  enum class Kind { Configure, Start, Video, IsoVideo, Audio, IsoAudio, StopRecording };

  struct Item {
    Kind kind;
    uint64_t seq = 0;
    uint64_t generation = 0;
    int64_t enqueuedMs = 0;
    // Configure
    RecordingSessionRequest request;
    // Start
    std::vector<std::string> destinations;
    std::vector<std::string> isoParticipantIds;
    // Video
    ProgramFrame frame;
    // IsoVideo (zero-copy: each entry's payload is a shared_ptr)
    std::vector<IsoSourceVideoFrame> isoSources;
    // IsoAudio (ISO-2: per-source raw-stem PCM for this tick)
    std::vector<IsoSourceAudio> isoAudioSources;
    // Audio
    std::vector<float> audioPcm;
    int audioFrameCount = 0;
    int audioChannels = 0;
    int audioSampleRate = 0;
    int64_t audioTimelineTimestamp100ns = 0;
    std::optional<uint64_t> audioSamplePosition;
  };

  // All state the (possibly-detached) writer thread touches. Held by shared_ptr
  // so a stuck writer keeps it alive after the owning sink is destroyed.
  struct State {
    std::unique_ptr<IEncoderSink> inner;
    // #1030: a sink that abandoned a still-running file writer thread (one
    // blocked inside Media Foundation past its bounded join) is leaked rather
    // than destroyed under that thread. Process exit reclaims it.
    ~State() {
      if (inner && inner->mustOutliveTeardown()) (void)inner.release();
    }
    bool independentRecordingQueues = false;

    std::mutex queueMutex;
    std::condition_variable queueCv;    // writer waits for work
    std::condition_variable appliedCv;  // control ops wait for apply
    std::deque<Item> queue;
    uint64_t nextSeq = 1;
    uint64_t appliedSeq = 0;
    uint64_t generation = 0;
    uint64_t audioSourceSamplePosition = 0;
    Evidence evidence;
    std::string configuredSessionId = "recording";
    // Separate from active: a failed writer still needs one cleanup/finalize.
    bool stopRequested = true;
    std::string epoch = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    bool applying = false;
    bool stop = false;
    bool writerDone = false;
    // #529: how often the writer re-reads `inner->session()`. Writer-thread
    // only — never touched from a producer — so it needs no lock of its own.
    EncoderSessionReadGate sessionReadGate;

    // Producer-side held-frame suppression. MediaCore intentionally re-submits
    // the latest Program/ISO frame from the audio tick; letting those identical
    // frames enter the bounded queue made them look like real drops and could
    // keep the writer permanently busy with work the mux clock would discard.
    bool hasLastProgramFrameNumber = false;
    int64_t lastProgramFrameNumber = 0;
    std::map<std::string, int64_t> lastIsoFrameIdBySource;
    // ISO-3 fidelity counters, guarded by queueMutex.
    std::map<std::string, IsoVideoSourceEvidence> isoVideoBySource;

    // Weighted fairness for the single writer. Strict Program priority starved
    // every ISO whenever Program audio/video arrived continuously (the live
    // eight-source failure wrote one ISO frame, then never serviced ISO again).
    size_t consecutiveProgramItems = 0;
    uint64_t generationDroppedVideoBase = 0, generationDroppedAudioBase = 0;
    // #1649: the counters below are lifetime totals; a take's recording proof
    // reports only its own losses. Bases are taken at Start, read by session()
    // without queueMutex, hence atomics.
    std::atomic<uint64_t> takeDroppedVideoBase{0}, takeDroppedAudioBase{0};
    std::atomic<uint64_t> takeStartupDroppedVideoBase{0}, takeStartupDroppedAudioBase{0};

    // True from the moment a Start is enqueued until the writer has APPLIED it
    // (the synchronous Media Foundation open). Video shed inside that window is
    // a clipped head, not steady-state loss — see startupDroppedVideoFrames.
    // Guarded by queueMutex, like the rest of the queue bookkeeping.
    bool videoStartupPhase = false;
    // #1649: the startup hold. Set with videoStartupPhase at Start; cleared only
    // once the startup phase is over AND this take's queued Program video is back
    // within maxVideoQueue, so the frames held through the open are written, not
    // shed by the steady-state cap the moment the first frame commits.
    bool videoStartupHold = false;
    // #1649: the inner sink was told a startup backlog is pending (writer thread only).
    bool startupBacklogSignalled = false;
    // Review of #1657: the writer open of this take overran the preparation timeout
    // and the take was failed (its held frames released). Reset by Start.
    // Final review of #1657: the generations whose open the watchdog failed and
    // whose Start has not returned yet (queueMutex). Per generation, so a newer
    // take's Start can never make an older take's late-returning open look like
    // its own, and each such late writer is closed when its open returns.
    std::vector<uint64_t> openTimedOutGenerations;
    bool openTimedOut(uint64_t generation) const {
      return std::find(openTimedOutGenerations.begin(), openTimedOutGenerations.end(), generation) !=
             openTimedOutGenerations.end();
    }
    std::atomic<uint64_t> watchdogWakeups{0};  // for the no-spin test
    // Review of #1657: wakes the watchdog (new take / shutdown). Guarded by queueMutex.
    std::condition_variable watchdogCv;
    bool watchdogStop = false;

    std::atomic<bool> active{false};
    // Evidence behind the `producing` state, published as atomics so session()
    // can re-decide freshness at READ time without touching queueMutex — which
    // is exactly what makes a WEDGED writer observable: a writer blocked inside
    // the wrapped sink applies no further items, so a snapshot that only ever
    // changed on an applied item would report the last good state forever.
    std::atomic<bool> startApplied{false};
    std::atomic<bool> everProgressed{false};
    std::atomic<bool> allRecordingWritersCommitted{false};
    std::atomic<int64_t> preparationRequestedAtMs{0};
    // #1636: the writer is applying a StopRecording (closing a take's files).
    // A newer take's preparation clock does not run while it does.
    std::atomic<bool> closeRunning{false};
    // When the running close began, and the most a close may hold a newer
    // take's preparation clock. A wrapped sink with no progress signal (the
    // legacy, non-independent writer) that never returns from Stop would
    // otherwise hold it forever; past the ceiling the timeout applies again.
    std::atomic<int64_t> closeStartedMs{0};
    int64_t finalizeCeilingMs = 60000;
    bool closeHoldsPreparation(int64_t nowMs) const {
      return closeRunning.load(std::memory_order_acquire) &&
             nowMs - closeStartedMs.load(std::memory_order_acquire) < finalizeCeilingMs;
    }
    int64_t closeProgressSeen = 0;      // queueMutex: last closeProgress() value read
    int64_t closeProgressChangedMs = 0; // queueMutex: when it last changed
    int64_t preparationTimeoutMs = 15000;
    std::atomic<int64_t> lastProgressAtMs{0};
    std::atomic<bool> degradedWarning{false};
    std::atomic<int64_t> producingStaleMs{::corevideo::core::kProducingProgressStaleMs};
    std::atomic<uint64_t> droppedVideo{0};
    std::atomic<uint64_t> droppedAudio{0};
    std::atomic<uint64_t> startupDroppedVideo{0};
    // Audio shed while a Start is OUTSTANDING (!startApplied: enqueued, inner->start
    // not yet returned), e.g. while the writer waits for the encoder-capacity probe.
    // Kept OUT of droppedAudio so it never raises mediaLost. Unlike video it is NOT
    // keyed on videoStartupPhase: once the writers are open, an audio queue that
    // overflows behind a stuck first WriteSample is real loss (#1030 class).
    std::atomic<uint64_t> startupDroppedAudio{0};

    std::mutex snapshotMutex;
    OutputSession snapshot;

    size_t maxVideoQueue = 6;
    size_t maxStartupVideoQueue = 96;
    size_t maxStartupIsoVideoQueuePerSource = 96;  // #1656
    size_t maxStartupVideoBytes = 1024ull * 1024 * 1024;
    size_t maxIsoVideoQueue = 256;
    size_t maxIsoVideoQueuePerSource = 4;
    size_t maxAudioQueue = 96;
    size_t maxIsoAudioQueue = 96;
  };

  // Enqueue `item`, assigning it a seq. Applies the drop policy for Video/Audio.
  // Returns the assigned seq.
  uint64_t enqueue(Item&& item);
  // Wait until the writer has applied the item with seq >= `seq`, or `timeout`.
  bool waitApplied(uint64_t seq, std::chrono::milliseconds timeout);
  static void writerLoop(std::shared_ptr<State> state);
  // Review of #1657: fails a take whose writer open overran the preparation timeout,
  // on a timer, so it fails even when no producer submits meanwhile.
  static void watchdogLoop(std::shared_ptr<State> state);
  // The hung-open failure. Caller holds queueMutex; returns true if it fired.
  static bool failHungOpenLocked(State& state);
  // Re-decide an ACTIVE lifecycle against the clock. Pure decision delegated to
  // core::OutputLifecyclePolicy; this only supplies the observed evidence.
  static void refreshActiveLifecycle(const State& state, contracts::OutputLifecycle& lifecycle);

  Options options_;
  std::shared_ptr<State> state_;
  std::thread writer_;
  std::thread watchdog_;
};

}  // namespace corevideo::modules
