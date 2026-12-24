#pragma once

#include "modules/Interfaces.h"
#include "modules/CpuIsoArrivalQueue.h"
#include "modules/ZoomEngineClient.h"
#include "modules/ZoomCameraFrameRatePolicy.h"
#include "modules/ZoomPlayoutTiming.h"
#include "modules/ZoomEngineProcess.h"
#include "modules/ZoomEngineState.h"
#include "modules/EngineMutexGuardrail.h"
#include "modules/ZoomSubscriptionChurnPolicy.h"
#include "rpc/Json.h"
#include <atomic>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace corevideo::modules {

class ZoomHandoffCpuScope;

// #1037: what the render tick reads from the roster, in one engine-mutex hold.
struct ZoomRenderView {
  std::vector<ZoomEngineParticipant> floorParticipants;  // == state_.floorParticipants()
  std::string directedSpeakerId;                          // after advanceActiveSpeaker(now)
};

// Main = the operator's meeting (meeting A). Feed = the Zoom feed (#1538 phase
// 2, docs/reference/zoom-feed.md): the same engine executable started with
// `--feed` as its own process (own IPC token, pipes and SHM names); it joins
// meeting B as a guest (or a second account's ZAK from the join payload, never
// the operator's from the environment) and never asks to end another meeting.
enum class ZoomEngineRole { Main, Feed };

class ZoomEngineRuntime {
 public:
  explicit ZoomEngineRuntime(std::shared_ptr<CpuSourcePreparation> preparation = {},
                             ZoomEngineRole role = ZoomEngineRole::Main);
  [[nodiscard]] ZoomEngineRole role() const { return role_; }
  // The engine command-line arguments for a role, after `--ipc-token <t>`.
  [[nodiscard]] static std::vector<std::string> engineArgumentsForRole(ZoomEngineRole role) {
    return role == ZoomEngineRole::Feed ? std::vector<std::string>{"--feed"} : std::vector<std::string>{};
  }
  ~ZoomEngineRuntime();

  ZoomEngineRuntime(const ZoomEngineRuntime&) = delete;
  ZoomEngineRuntime& operator=(const ZoomEngineRuntime&) = delete;

  [[nodiscard]] bool configured() const;
  // Size selected at meeting join, independent of what the SDK delivers.
  [[nodiscard]] std::pair<int, int> cameraMaxDimensions() const;
  [[nodiscard]] rpc::Json join(const rpc::Json& payload, const std::function<bool()>& cancelled = {});
  [[nodiscard]] rpc::Json leave();
  // Capture-off: stop raw media in the engine WITHOUT leaving the meeting.
  // Enqueues the engine `stop_media` command (engine command loop runs
  // stop_raw_media: StopRawRecording — which clears Zoom's participant-facing
  // recording indicator — plus unsubscribe_all across video/share/audio),
  // clears the local media-started + subscription-dedup state so a later
  // capture-on re-arms from scratch, and returns the current snapshot.
  // Non-blocking: pipe I/O rides the dedicated sender thread.
  [[nodiscard]] rpc::Json stopCapture();
  [[nodiscard]] rpc::Json snapshot();
  // True while this runtime's engine process is up. Takes mutex_.
  [[nodiscard]] bool engineProcessRunning();
  // The current engine process's IPC token ("" before one started). The Zoom
  // feed names its outbound regions from it. Takes mutex_.
  [[nodiscard]] std::string instanceTokenForFeed();
  [[nodiscard]] rpc::Json syncSpine(const rpc::Json& payload, double elapsedMs);
  // Per-source subscription churn: a generation that increments on every real
  // re-subscribe, a cumulative churn count, and the reason for the last change.
  // Always an object, whether or not an engine is running (a node that appears
  // only once something interesting happens is absent in exactly the case worth
  // detecting). Takes mutex_; call it from a snapshot boundary, never per frame.
  [[nodiscard]] rpc::Json subscriptionChurnState();
  // Lock-free total across every source, for the per-take delta. Cheap enough
  // to read on the render tick.
  [[nodiscard]] std::uint64_t subscriptionChurnTotal() const {
    return subscriptionChurnTotal_.load(std::memory_order_relaxed);
  }
  // The DIRECTED speaker (the speaker director's choice among sources), "" when
  // none. Cheap: one lock, no snapshot build. Read on the render tick by the
  // follow-speaker route binding (#478 R2).
  [[nodiscard]] std::string directedSpeakerId();
  [[nodiscard]] std::vector<ZoomEngineParticipant> floorParticipants();
  [[nodiscard]] std::shared_ptr<const ZoomParticipantDisplayNames> participantDisplayNames() const {
    return state_.participantDisplayNames();
  }
  // #1030: the meeting roster's SDK ids, or nullopt when no engine is
  // configured. Takes mutex_: call it OUTSIDE coreMutex (the audio worker reads
  // it before its gather, like pollCompositorAudioFrames).
  [[nodiscard]] std::optional<std::vector<std::uint32_t>> rosterIdsIfConfigured();
  // #1037: ONE mutex_ acquisition for everything the render tick needs from
  // the roster: the floor participants and the directed speaker, read after the
  // director is advanced (what a snapshot did for the multiview tally). Call it
  // OUTSIDE coreMutex (MediaCore::prepareRenderEngineInputsUnlocked).
  // nullopt = no engine configured.
  [[nodiscard]] std::optional<ZoomRenderView> renderViewIfConfigured();
  // Moves whenever the meeting session changes under the core: join, leave,
  // Engine off (stopCapture) and every new engine process. A follow-speaker
  // route forgets its speaker history when it moves (#478 N2). Lock-free.
  // C03 review: moves on every meeting JOIN only (never on leave, Engine off or
  // a new engine process), so a held screen-share picture survives those but
  // is never carried into the next meeting. Lock-free; safe under coreMutex.
  [[nodiscard]] std::uint64_t joinEpoch() const {
    return joinEpoch_.load(std::memory_order_relaxed);
  }
  [[nodiscard]] std::uint64_t speakerEpoch() const {
    return speakerEpoch_.load(std::memory_order_relaxed);
  }
  [[nodiscard]] std::vector<rpc::Json> drainFrameEvents();
  // Comms (Zoom talkback, docs/reference/comms-talkback.md). One comms-*
  // request from the shell: validated by ZoomCommsRelay against the meeting
  // phase and the last engine report, then queued for the sender thread.
  // Returns {"ok":true} or {"ok":false,"error":<operator text>}. Takes mutex_
  // briefly; never touches coreMutex or the engine pipe.
  [[nodiscard]] rpc::Json commsCommand(const std::string& type, const rpc::Json& payload);
  // The last engine comms report, camelCase (nullopt until reported).
  [[nodiscard]] std::optional<rpc::Json> commsState() const;
  // The Zoom feed engine's last feed_state line, as sent (nullopt until
  // reported; cleared on Leave and when the engine process goes away).
  [[nodiscard]] std::optional<rpc::Json> feedEngineState() const;
  // Optional CPU UI images are independent of full-resolution media ingestion.
  void setThumbnailDemand(bool enabled) { thumbnailDemand_.store(enabled, std::memory_order_relaxed); }
  // Returns the latest decoded BGRA frame per participant, carrying real pixels,
  // WITHOUT consuming the pending stdout/event queue (drainFrameEvents) that
  // feeds the WinUI multiview tiles. Used by the compositor tick to ingest real
  // pixels into RealZoomCaptureSource.
  [[nodiscard]] std::vector<VideoFrame> latestDecodedVideoFrames(int64_t timestampMs);
  void setVideoConsumerDemand(const std::vector<SourceVideoDemand>& demands);
  void appendCpuVideoFrames(std::vector<VideoFrame>& destination);
  static constexpr bool independentIsoVideoSupported() {
#if defined(__APPLE__)
    return false; // The separate macOS SDK helper has not adopted this transport.
#else
    return true;
#endif
  }
  [[nodiscard]] std::vector<VideoFrame> pollCompositorVideoFrames(int64_t timestampMs);
  [[nodiscard]] std::vector<AudioFrame> pollCompositorAudioFrames(int64_t timestampMs);

  // TEST SEAM (phase 2 increment 3): installs a (fake) engine process client and
  // starts the outbound sender thread WITHOUT launching a real subprocess or the
  // reader thread. Mirrors ensureStarted's restart semantics: bumps the
  // process generation, purges lines queued for the previous process, and clears
  // the subscription dedup so the new process is subscribed from scratch.
  // The join status while a shipped core checks the engine's signature: "checking" (past 2 s), "retrying"
  // (the one automatic retry after a timed-out check), or "".
  std::string engineCheckStatus() const;
  void installEngineProcessForTest(std::shared_ptr<ZoomEngineProcessClient> process);
  // TEST SEAM: lines queued but not yet handed to the sender thread.
  [[nodiscard]] std::size_t pendingEngineSendCountForTest();
  // TEST SEAM: cumulative lines dropped (dead/replaced process, purge, shutdown).
  [[nodiscard]] std::uint64_t droppedEngineSendCountForTest() const;
  // TEST SEAM: feeds one parsed engine event through the exact path the reader
  // thread uses (state apply + frame/audio shared-memory ingest), so tests can
  // exercise the SHM audio ingest without a live engine subprocess.
  void applyEngineEventForTest(const ZoomEngineEvent& event);
  // TEST SEAM: what the reader thread does when the engine process dies.
  void reportEngineLossForTest(const std::string& message);
  // TEST SEAM (#1037): the participant ids holding an ISO CPU arrival queue,
  // i.e. the Zoom ISO video demand the engine has applied. Takes mutex_.
  [[nodiscard]] std::vector<std::string> isoArrivalDemandIdsForTest();
  // TEST SEAM (#1049): publishes one decoded camera frame exactly as the video
  // ingest thread's publish phase does (frame sync queue when enabled, else the
  // latest-wins slot), stamped as observed at `observedAt`. Takes mutex_.
  void publishDecodedVideoFrameForTest(const std::string& participantId, std::int64_t frameId,
      std::shared_ptr<const std::vector<std::uint8_t>> i420, int width, int height,
      std::chrono::steady_clock::time_point observedAt);
  void publishDecodedVideoFrameForTest(const std::string& key, std::int64_t frameId,
      std::shared_ptr<const std::vector<std::uint8_t>> i420, int width, int height,
      std::chrono::steady_clock::time_point observedAt, std::uint64_t shareGeneration);
  // TEST SEAM (C03): the same publish, keyed the way the ingest keys a frame
  // from stream `sourceUuid` (zoomDecodedFrameKey: "share:<pid>" for a share).
  void publishDecodedVideoFrameForTest(const std::string& sourceUuid, const std::string& participantId,
      std::int64_t frameId, std::shared_ptr<const std::vector<std::uint8_t>> i420, int width, int height,
      std::chrono::steady_clock::time_point observedAt);
  // TEST SEAM (C03): erases one decoded key's slot and frame-sync queue, as a
  // subscription retire does. Takes mutex_.
  void retireDecodedVideoFrameForTest(const std::string& key);

 private:
  std::atomic<bool> thumbnailDemand_{true}; // legacy clients retain CPU previews
  friend struct ZoomEngineRuntimeTestAccess;
  // A new engine process, join or capture cycle starts a new subscription set;
  // the ledger describes THAT set, so it is cleared with the dedup map.
  void resetSubscriptionChurnLocked();
  // Terminal lifecycle transition, serialized with incoming events and worker creation.
  void beginShutdown();
  bool shuttingDown_ = false;  // guarded by mutex_

  struct Config {
    std::string executablePath;
    std::string sdkJwt;
    std::string publicAppKey;
    std::string passcode;
    std::string onBehalfToken;
    std::string userZak;
    std::string appPrivilegeToken;
    int connectTimeoutMs = 30000;
    int joinWaitMs = 7000;
  };

  // One JSON line bound for the engine subprocess stdin, queued for the dedicated
  // sender thread (phase 2 increment 3: engine pipe I/O must never run under
  // coreMutex/mutex_ — a slow or wedged pipe previously stalled the whole command
  // path). `generation` pins the line to the process instance it was built for so
  // a restart drops stale lines instead of replaying them into the new process.
  struct PendingEngineSend {
    std::string line;
    std::string context;  // error-report stage: "init", "join", "subscribe", ...
    std::uint64_t generation = 0;
  };

  [[nodiscard]] static Config loadConfig();
  // loadConfig() minus what only the operator's own join may use (feed role).
  [[nodiscard]] Config loadConfigForRole() const;
  const ZoomEngineRole role_ = ZoomEngineRole::Main;
  // Ensures a running engine process. Takes mutex_ ITSELF, in phases: the
  // blocking CreateProcess + IPC connect runs UNLOCKED (a generation guard
  // discards a superseded spawn) so per-tick frame polls never stall behind it.
  [[nodiscard]] bool ensureStarted(const std::function<bool()>& cancelled);
  void startReaderLocked();
  void readerLoop();
  void reportEngineLossLocked(const std::string& message);
  void applyEvent(const ZoomEngineEvent& event, std::optional<std::uint64_t> generation = {});
  void stopReader();
  void startSenderLocked();
  void senderLoop();
  // Signals the sender thread to stop and drops (with a log) anything still
  // queued. Join happens in the destructor AFTER stopReader() has terminated the
  // engine process — process death breaks the pipe and unblocks an in-flight send.
  void signalSenderStopAndDropQueue();
  // Requires mutex_ held. Queues one line for the sender thread (lock order:
  // mutex_ OUTER → sendMutex_ INNER; the reverse nesting never happens).
  void enqueueEngineSendLocked(std::string context, std::string line);
  // Requires mutex_ held. Drops queued lines that target a previous process
  // generation (engine restart / test process swap).
  void purgeQueuedEngineSendsLocked(const char* reason);
  void noteDroppedEngineSends(std::size_t count, const char* reason);
  [[nodiscard]] rpc::Json rawCaptureSnapshotLocked();
  [[nodiscard]] rpc::Json spineSnapshotLocked(const rpc::Json& payload, double elapsedMs);
  void enqueueFrameEventLocked(const ZoomEngineEvent& event);
  void ingestAudioEventLocked(const ZoomEngineEvent& event);
  bool ensureMediaStartedLocked();
  void applyJoinCredentialsFromPayload(const rpc::Json& payload);
  // Requires mutex_. Reject all late events until a fresh helper is installed.
  void retireTimedOutJoinLocked(const char* stage, const char* message);
  [[nodiscard]] double runtimeElapsedMs() const;

  Config config_;
  // shared_ptr so the sender thread can hold the client alive across a blocking
  // sendLine while ensureStarted replaces process_ after a crash — the old
  // client is destroyed only when the last reference drops.
  std::atomic<long long> engineVerificationStartedMs_{0};
  std::atomic<bool> engineCheckRetrying_{false};
  std::shared_ptr<ZoomEngineProcessClient> process_;
  ZoomEngineRuntimeState state_;
  mutable EngineMutex mutex_;
  // Lock-free mirror of !config_.executablePath.empty() for configured() (#1030).
  std::atomic<bool> configuredMirror_{false};
  std::thread reader_;
  bool readerRunning_ = false;
  bool initialized_ = false;
  bool acceptJoinEvents_ = true;
  bool restartBeforeJoin_ = false;
  // Non-zero while a helper retired by a join/auth TIMEOUT may still deliver
  // the SDK's real verdict for that join (the generation it was retired from).
  // The reader keeps reading that helper only to take this one failure report;
  // everything else it says stays quarantined. Cleared by the verdict, by
  // Leave, and by the next join (which terminates the helper).
  std::uint64_t lateJoinTruthGeneration_ = 0;
  bool mediaStarted_ = false;
  // Monotonic engine-process instance counter (guarded by mutex_). Bumped every
  // time a new process client is installed; queued sends carry the generation
  // they were built for and are dropped if the process has been replaced.
  std::uint64_t processGeneration_ = 0;
  // Per-instance IPC token of the current engine process (read back from the
  // process client after start). Used to derive SHM region names that match what
  // the engine creates. Guarded by mutex_.
  std::string instanceToken_;

  // Outbound engine-command queue + dedicated sender thread (increment 3). All
  // engine stdin writes happen ONLY on sender_, so no caller ever blocks on the
  // engine pipe while holding coreMutex or mutex_. FIFO drain by a single thread
  // preserves command ordering. Lock order: mutex_ → sendMutex_ (enqueue/purge);
  // the sender takes them strictly sequentially, never nested the other way.
  mutable std::mutex sendMutex_;
  std::condition_variable sendCv_;
  std::deque<PendingEngineSend> sendQueue_;
  std::thread sender_;
  bool senderRunning_ = false;  // guarded by sendMutex_
  std::atomic<std::uint64_t> droppedEngineSends_{0};
  // Mirror of the summed per-source churn counts, so the render tick can take a
  // delta across a take without touching mutex_.
  std::atomic<std::uint64_t> subscriptionChurnTotal_{0};
  // Bus routes the last spine payload asked for at 1080P but the concurrency cap
  // held at 720P (#478 R4). Guarded by mutex_.
  int fullResolutionDemoted_ = 0;
  std::atomic<int> cameraMaxResolution_{2};  // captured once from each join payload
  int cameraMaxFps_ = 60;  // local camera playout ceiling, captured on join
  std::atomic<std::uint64_t> speakerEpoch_{0};
  std::atomic<std::uint64_t> joinEpoch_{0};
  // Operator opted in to raw capture (Studio "Engine On"). Raw recording /
  // recording-rights request only starts once this is set, so it no longer
  // fires automatically on meeting join.
  bool captureRequested_ = false;
  std::uint64_t captureGeneration_ = 0;
  // Last subscription set sent to the engine (sourceUuid -> resolution), so the
  // per-tick spine sync only sends a subscribe/unsubscribe command when the set
  // actually CHANGES. Previously it re-sent every subscription on every spine
  // tick, flooding the engine command pipe and timing out the 4s spine round-trip
  // — which jammed the whole bridge (roster + multiview layout couldn't get
  // through). Dedup is keyed at ENQUEUE time (guarded by mutex_): the sender
  // thread delivers asynchronously but strictly in FIFO order, so "marked sent"
  // means "queued exactly once, will reach the engine in order". Cleared on
  // leave/rejoin AND whenever a new engine process is installed
  // (ensureStarted), so a restarted engine is re-subscribed from scratch.
  std::map<std::string, int> sentSubscriptions_;
  // SUBSCRIPTION CHURN LEDGER (live-show instrument, 2026-09-09).
  //
  // Survives an unsubscribe on purpose: the question worth answering is "was
  // this source torn down and rebuilt", and a ledger that is erased along with
  // the subscription cannot answer it. Keyed by sourceUuid, like the dedup map
  // above, and cleared exactly where that map is (leave / rejoin / a new engine
  // process), because those genuinely start a new engine's subscription set.
  struct SubscriptionChurn {
    std::string participantId, kind, purpose;
    int resolution = -1;             // last requested key (-1 = audio, no resolution)
    bool subscribed = false;         // currently in sentSubscriptions_
    std::uint64_t generation = 0;    // ++ on every real (re)subscribe or teardown
    std::uint64_t churn = 0;         // cumulative DISRUPTIVE changes (excl. initial)
    std::string lastReason = "initial";
    double lastChangeMs = -1.0;
  };
  std::map<std::string, SubscriptionChurn> subscriptionChurn_;
  int fallbackTick_ = 0;
  std::chrono::steady_clock::time_point startedAt_;
  std::vector<rpc::Json> pendingFrameEvents_;
  // Metadata-only, latest-wins facts for Sources Format cells. Kept separate
  // from the throttled BGRA thumbnail queue so format refresh adds no pixels.
  std::map<std::string, rpc::Json> pendingSourceFormatEvents_;
  std::optional<rpc::Json> pendingRosterFact_;
  // Comms: the engine's last comms_state, re-keyed (guarded by mutex_). It
  // rides drainFrameEvents as a latest-wins "zoom-comms-state" fact; that lane
  // may drop under thumbnail pressure, so the fact is repeated every second
  // while a report is held. Cleared (and a comms:null fact sent) on Leave and
  // whenever the engine process goes away: a stale report must never keep a
  // talk key looking live.
  std::optional<rpc::Json> commsState_;
  std::optional<rpc::Json> feedState_;  // guarded by mutex_
  bool commsDirty_ = false;
  double commsLastEmitMs_ = -1.0;
  void clearCommsLocked();

  struct DecodedFrame {
    // Full-resolution I420 planes (Y + U + V tightly packed). The compositor
    // uploads these to the GPU and converts to RGB in-shader.
    std::shared_ptr<const std::vector<std::uint8_t>> i420;
    std::shared_ptr<CpuSourceGpuView> preparedGpu;
    uint64_t sourceEpoch = 0;
    uint64_t sourceGeneration = 0;
    // C03: the engine share generation this frame was ingested under (share
    // slots only; 0 for a camera or an engine that sends none).
    uint64_t shareGeneration = 0;
    int width = 0;   // luma width
    int height = 0;  // luma height
    std::int64_t frameId = 0;
    // When the ingest thread first OBSERVED this frame in shared memory. The
    // render thread fetches decoded frames on its own 16.7ms cadence, so this is
    // what makes the ingest->render handoff latency measurable. Cross-process
    // stamping would need a wire change to ShmFrameHeader, which would break an
    // already-built engine binary — so the unmeasured head of the path is bounded
    // by the ingest poll interval instead (see kVideoIngestPollMs).
    std::chrono::steady_clock::time_point observedAt{};
    // Has the render thread taken THIS frame yet? The map below is a latest-wins
    // slot, so a publish into an unfetched slot destroys a decoded frame that
    // never reached the compositor. That is the only place frames can be lost
    // once ingest is keeping up, so it must be counted, not inferred.
    bool fetched = false;
  };
  // Latest decoded I420 frame per participantId, tapped alongside the stdout
  // event queue so the compositor can read real pixels without draining the
  // multiview event path.
  std::map<std::string, DecodedFrame> latestDecodedFrames_;
  std::map<std::string, std::unique_ptr<CpuIsoArrivalQueue>> isoArrivalQueues_;
  struct IsoRingReader {
    uint32_t epoch = 0, next = 0;
    uint32_t worker = 0;
    uint64_t lost = 0;
    ZoomIsoRingReadEvidence reads;
    uint64_t formatRejected = 0, maximumDispatchUs = 0, maximumCopyUs = 0;
    std::shared_ptr<void> region;
  };
  std::map<std::string, IsoRingReader> isoRingReaders_;

  // Source-video playout matches Zoom's retained audio reserve in milliseconds,
  // independent of the incoming camera rate. The Program output buffer follows
  // this source alignment unchanged. COREVIDEO_FRAME_SYNC=0 bypasses the reserve.
  struct FrameSyncQueue {
    std::deque<DecodedFrame> frames;
#if defined(__APPLE__)
    ZoomMacCameraPlayout cameraPlayout;
#endif
  };
  std::map<std::string, FrameSyncQueue> frameSync_;
  bool frameSyncEnabled_ = true;

  void publishDecodedFrameLocked(const std::string& key, DecodedFrame incoming);
  void retireDecodedFrameLocked(const std::string& key);
  void clearDecodedFramesLocked();
  void clearMeetingMediaLocked();
  long long pendingDecodedFramesLocked() const;

  // Handoff accounting under mutex_. A held image only increments starved.
  long long slotPublished_ = 0;
  long long slotQueueEvicted_ = 0;
  long long slotCoalesced_ = 0;
  long long slotReplaced_ = 0;
  long long slotRetired_ = 0;
  long long slotPendingAtStart_ = 0;
  long long slotFresh_ = 0;
  long long slotStarved_ = 0;
  std::vector<double> handoffLatencySamples_;
  std::chrono::steady_clock::time_point handoffWindowBegan_ = std::chrono::steady_clock::now();

  // Pending real PCM per participantId. The reader thread appends a chunk on
  // every engine audio event (snapshot-read from the per-source audio SHM
  // region); the audio worker drains the WHOLE buffer once per tick via
  // pollCompositorAudioFrames as ONE coalesced AudioFrame per source, so
  // multiple 10ms Zoom packets per ~20ms tick reach the mixer as contiguous
  // samples instead of overlap-summing. Bounded (~1s per source, drop-oldest).
  // Guarded by mutex_.
  std::map<std::string, ZoomEnginePendingAudio> pendingAudio_;
  // Z2b: persistently-open audio ring regions, drained on the 50Hz poll (the
  // per-pipe-event open/drain/close cycle lost hundreds of packets/source at
  // 500 events/s - the soak harness ring telemetry caught it). Keyed by the
  // stream source uuid; pendingKey routes chunks to the right mixer channel.
  // Region held opaquely (engine-ipc.h with its windows.h stays out of this
  // public header); the .cpp reinterprets to ShmRegion.
  struct AudioStreamRef {
    std::string pendingKey;
    void* regionOpaque = nullptr;  // owned ShmRegion*, destroyed on close
  };
  std::map<std::string, AudioStreamRef> audioStreams_;
  std::string mixStreamUuid_;  // the ONE live mixed-audio stream (see ingest)
  std::string shareStreamUuid_;  // #1460: the ONE live share-audio stream
  void drainAudioStreamLocked(const std::string& uuid, AudioStreamRef& ref);
  void closeAudioStreamLocked(const std::string& uuid);
  void closeAudioStreamsLocked();
  // Video-beacon fix (soak-measured queue drowning: per-frame events at 30fps
  // x N sources each did a full I420 copy + CPU thumbnail under the lock).
  // Frame events now REGISTER streams; frames are read on the render poll,
  // gated by a header-sequence peek (unchanged frame = 16-byte read).
  struct VideoStreamRef {
    std::uint32_t participantId = 0;
    std::uint64_t sourceGeneration = 0;
    std::uint64_t sourceEpoch = 0;
    std::uint64_t preparationLifetime = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t lastSequence = 0;
    // C03: the share generation of the last Frame event for this share stream
    // (what shared-memory content read from now on is attributed to).
    std::uint64_t shareGeneration = 0;
    // Thumbnail-event pacing (2026-07-19 system-audio clicking): every ingested
    // frame used to emit a 640x360 base64 event; the zoom pump stringified
    // ~30/s/participant (~1.2MB each) and latest-wins dropped most of them —
    // a full core of allocator/memory churn that glitched OTHER apps' audio.
    // -1 = nothing emitted yet (first frame emits immediately so first-frame
    // validation stays fast); thereafter ~2/s.
    std::int64_t lastThumbnailEmitMs = -1;
    std::int64_t lastFormatEmitMs = -1;
    ZoomCameraFrameRatePolicy::Budget frameRateBudget;
    // shared_ptr so the UNLOCKED snapshot phase can hold the mapping alive
    // while leave/reset paths release their reference under the lock.
    std::shared_ptr<void> regionOpaque;
    // Consecutive failed shm opens for this stream, for a rate-limited LOUD
    // warning. A silently retrying open is how the resolution-ramp freeze
    // stayed invisible from the core side.
    int regionOpenFailures = 0;
    // First successfully decoded frame is sampled off-lock so live meetings
    // tell us whether Zoom honored the requested BT.709 full-range mode.
    bool lumaRangeProbed = false;
  };
  std::map<std::string, VideoStreamRef> videoStreams_;
  // C03 share generations (see applyEvent). Both under mutex_.
  void dropShareFramesOlderThanLocked(std::uint32_t participantId, std::uint64_t shareGeneration);
  [[nodiscard]] bool shareFrameIsStaleLocked(std::uint32_t participantId, std::uint64_t shareGeneration) const;
  std::shared_ptr<CpuSourcePreparation> i420Preparation_;
  std::uint64_t staleVideoPublications_ = 0;
  std::uint64_t videoPublishedSinceLog_ = 0;
  std::chrono::steady_clock::time_point videoPublishLogStamp_ = std::chrono::steady_clock::now();
  // Three-phase video drain (audio-starvation fix: frame copies + thumbnail
  // conversion must NEVER run under mutex_ - they blocked the audio poll and
  // halved the worker tick rate). Peek/publish lock briefly; snapshot runs
  // unlocked on seqlock-protected regions.
  // Private hooks let tests deterministically interleave stream replacement at
  // either unlocked boundary; production callers supply neither hook.
  enum class VideoDrain { Both, Latest, Iso };
  void drainVideoStreamsThreePhase(const std::function<void()>& afterCapture = {},
                                  const std::function<void()>& beforePublish = {},
                                  VideoDrain branch = VideoDrain::Both, int isoWorker = -1);
  // Dedicated ingest thread: runs the three phases on its OWN ~120Hz cadence
  // so neither the render tick nor the audio worker ever carries pixel work
  // (run-15: phase 2 inside the render tick collapsed the audio worker to
  // 8 ticks/s via coreMutex contention).
  std::thread videoIngestThread_;
  // ISO arrival admission must not wait behind latest-picture preparation or
  // thumbnail copies: its bounded helper ring can otherwise wrap unread.
  static constexpr size_t kIsoReaderCount = 8;
  std::array<std::thread, kIsoReaderCount> isoIngestThreads_;
  std::atomic<bool> videoIngestRun_{false};
  void videoIngestLoop();
  void isoIngestLoop(int worker);
  void ensureVideoIngestThreadLocked();
  // `i420` is the decoded plane set, already owned by a shared buffer built in
  // the UNLOCKED snapshot phase — publishing must never copy pixels under mutex_
  // (the render thread waits on it while holding coreMutex).
  const bool profileVideoHandoff_ = false;
  void publishVideoFrameLocked(const std::string& uuid, VideoStreamRef& ref,
                               const ZoomEngineRgbaFrame& frame,
                               std::shared_ptr<const std::vector<std::uint8_t>> i420,
                               std::chrono::steady_clock::time_point observedAt,
                               std::shared_ptr<CpuSourceGpuView> preparedGpu,
                               rpc::Json thumbnailEvent,
                               ZoomHandoffCpuScope* timing = nullptr, bool isoOnly = false);
  void closeVideoStreamsLocked();
};

}  // namespace corevideo::modules
