#include "modules/MultiviewEncodeHub.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <thread>

#include "core/BoundedAsyncLog.h"
#include "modules/EncoderCapacityProbe.h"
#include "modules/MediaFoundationGpuVideoEncoder.h"

namespace corevideo::modules {
namespace {

using Clock = std::chrono::steady_clock;

int64_t steadyMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

constexpr int64_t kKeyframeSpacingMs = 250;

}  // namespace

struct MultiviewEncodeHub::Impl {
  // A consumer. Both callbacks run only between enter() and leave(); retire()
  // waits for every callback in flight and makes later ones no-ops, so a
  // detached consumer is never called again (review finding 3).
  struct Subscriber {
    uint64_t id = 0;
    std::string name;
    MultiviewEncodeProfile profile;
    std::function<void(const MultiviewEncodedUnit&)> onUnit;
    std::function<void(const std::string&, const std::string&)> onFailure;
    std::mutex mutex;
    std::condition_variable idle;
    bool active = true;
    int inFlight = 0;
    // A newcomer refused before any session existed (no free lane).
    std::string orphanReason, orphanSentence;
    bool orphanDelivered = false;

    bool enter() {
      std::lock_guard<std::mutex> lock(mutex);
      if (!active) return false;
      ++inFlight;
      return true;
    }
    void leave() {
      std::lock_guard<std::mutex> lock(mutex);
      if (--inFlight == 0) idle.notify_all();
    }
    void retire() {
      std::unique_lock<std::mutex> lock(mutex);
      active = false;
      idle.wait(lock, [&] { return inFlight == 0; });
    }
    void deliverUnit(const MultiviewEncodedUnit& unit) {
      if (!enter()) return;
      if (onUnit) onUnit(unit);
      leave();
    }
    void deliverFailure(const std::string& reason, const std::string& sentence) {
      if (!enter()) return;
      if (onFailure) onFailure(reason, sentence);
      leave();
    }
  };

  // Guards one encoder's output callback. close() waits for a callback in
  // flight and makes later ones no-ops, so an encoder stopped on its lane thread
  // (still draining on its own threads) never reaches a session that is gone.
  struct SinkGate {
    std::mutex mutex;
    std::condition_variable idle;
    bool open = true;
    int inFlight = 0;
    bool enter() {
      std::lock_guard<std::mutex> lock(mutex);
      if (!open) return false;
      ++inFlight;
      return true;
    }
    void leave() {
      std::lock_guard<std::mutex> lock(mutex);
      if (--inFlight == 0) idle.notify_all();
    }
    void close() {
      std::unique_lock<std::mutex> lock(mutex);
      open = false;
      idle.wait(lock, [&] { return inFlight == 0; });
    }
  };

  // One lane's encoder starts and stops, in order, on the lane's own thread:
  // never on the shared worker, so a slow start or stop on one lane (a driver
  // taking seconds, a refused session waiting for a retired one's release)
  // never delays another lane's keyframes, bitrate changes, health checks,
  // starts or stops (#1508 review). FIFO per lane: a stop queued after a start
  // runs after it, so a lane never has two encoders.
  struct LaneOps {
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<std::function<void()>> queue;
    bool exiting = false;
    std::thread thread;

    void post(std::function<void()> op) {
      {
        std::lock_guard<std::mutex> lock(mutex);
        queue.push_back(std::move(op));
      }
      cv.notify_all();
    }
    void run() {
      for (;;) {
        std::function<void()> op;
        {
          std::unique_lock<std::mutex> lock(mutex);
          cv.wait(lock, [&] { return exiting || !queue.empty(); });
          if (queue.empty()) return;  // exiting with nothing left
          op = std::move(queue.front());
          queue.pop_front();
        }
        op();
      }
    }
    void finish() {
      {
        std::lock_guard<std::mutex> lock(mutex);
        exiting = true;
      }
      cv.notify_all();
      if (thread.joinable()) thread.join();  // drains every queued op first
    }
  };

  // One encode session on one lane.
  struct Session : std::enable_shared_from_this<Session> {
    enum class State { Waiting, Running, Failed };
    int lane = 0;
    std::shared_ptr<MultiviewEncodeTap> tap;
    MultiviewEncodeProfile profile;  // the identity it was created with
    std::atomic<int> targetKbps{0};  // as requested by its sole owner; == profile.bitrateKbps when joinable
    int appliedKbps = 0;             // worker
    State state = State::Waiting;    // hub mutex
    bool retiring = false;           // hub mutex: replaced on its lane; the worker stops it
    bool stopRequested = false;      // hub mutex: stopSession ran; a queued start must not open an encoder
    bool tapStarted = false;         // worker
    Clock::time_point reopenNotBefore{};  // worker: an export replacement parks the session briefly
    Clock::time_point waitStarted{}, nextWaitLog{};
    std::string reason, error, waitingFor;  // hub mutex
    std::vector<std::shared_ptr<Subscriber>> subs;  // hub mutex
    // The encoder thread's view of `subs`, swapped under deliverMutex.
    std::mutex deliverMutex;
    std::vector<std::shared_ptr<Subscriber>> deliverTo;
    std::mutex encoderMutex;
    std::unique_ptr<GpuVideoEncoder> encoder;   // encoderMutex
    std::shared_ptr<SinkGate> sinkGate;         // encoderMutex: the running encoder's callback guard
    std::atomic<bool> startQueued{false};       // a start is queued or running on the lane's thread
    uint64_t activeGeneration = 0;  // the tap publication the encoder opened
    std::atomic<uint64_t> encoderGeneration{0};  // hub-wide unique (Impl::nextEncoderGeneration)
    // Written by attach() (a joiner may extend it), read by the worker.
    std::atomic<int> pictureWaitMs{3000};
    std::atomic<int> fps{30};
    int sourceWidth = 0, sourceHeight = 0;  // hub mutex (written on the lane thread)
    std::atomic<uint64_t> framesEncoded{0}, bytesEncoded{0};
    std::atomic<int64_t> lastUnitMs{0};
    std::atomic<uint64_t> keyframeRequests{0}, keyframesForced{0}, bitrateChanges{0}, bitrateRefused{0}, restarts{0};
    std::atomic<bool> keyframePending{false};
    int64_t lastForcedMs = 0;  // worker
    std::mutex latencyMutex;
    std::vector<double> latencySamplesMs;
    // Published once a second (hub mutex).
    double encodeMsAvg = 0, encodeMsP95 = 0, encodeMsMax = 0, fpsOut = 0;
    uint64_t lastFrames = 0;
    Clock::time_point lastStats{};
    int probeCeiling = -1;                   // hub mutex, with probeStatus
    std::string probeStatus;

    void refreshDeliverList() {
      std::lock_guard<std::mutex> lock(deliverMutex);
      deliverTo = subs;
    }
    bool joinable(const MultiviewEncodeProfile& p) const {
      return state != State::Failed && sameMultiviewEncode(profile, p) && targetKbps.load() == profile.bitrateKbps;
    }
  };

  struct Lane {
    std::shared_ptr<MultiviewEncodeTap> tap;
    std::shared_ptr<Session> session;
    std::unique_ptr<LaneOps> ops;
  };

  Impl(std::vector<std::shared_ptr<MultiviewEncodeTap>> taps, EncoderFactory factoryIn) : factory(std::move(factoryIn)) {
    if (!factory) factory = [] { return createMediaFoundationGpuVideoEncoder(); };
    for (auto& tap : taps) {
      Lane lane{std::move(tap), nullptr, std::make_unique<LaneOps>()};
      LaneOps* ops = lane.ops.get();
      ops->thread = std::thread([ops] { ops->run(); });
      lanes.push_back(std::move(lane));
    }
    worker = std::thread([this] { run(); });
  }

  ~Impl() {
    {
      std::lock_guard<std::mutex> lock(mutex);
      exiting = true;
    }
    cv.notify_all();
    if (worker.joinable()) worker.join();  // its shutdown queues every lane's last stop
    for (auto& lane : lanes) lane.ops->finish();
  }

  EncoderFactory factory;
  mutable std::mutex mutex;  // lanes, sessions' membership and state, orphans
  std::condition_variable cv;
  bool exiting = false;
  std::vector<Lane> lanes;
  std::map<uint64_t, std::shared_ptr<Subscriber>> orphans;  // refused newcomers, until detached
  std::vector<std::shared_ptr<Session>> retiring;            // emptied sessions whose lane was reused
  uint64_t nextId = 1;
  // Encoder generations key consumers' SPS/PPS caches, so they are unique
  // across every session of this hub, never reused.
  std::atomic<uint64_t> nextEncoderGeneration{0};
  std::thread worker;

  void poke() { cv.notify_all(); }

  Session* sessionOf(uint64_t id, std::shared_ptr<Subscriber>* sub = nullptr) const {
    for (const auto& lane : lanes) {
      if (!lane.session) continue;
      for (const auto& s : lane.session->subs) {
        if (s->id == id) {
          if (sub) *sub = s;
          return lane.session.get();
        }
      }
    }
    return nullptr;
  }

  // ---- worker ------------------------------------------------------------------

  void run() {
    for (;;) {
      std::vector<std::shared_ptr<Session>> sessions;
      std::vector<std::shared_ptr<Session>> retired;
      std::vector<std::shared_ptr<Subscriber>> refused;
      bool urgent = false;
      {
        std::unique_lock<std::mutex> lock(mutex);
        if (exiting) break;
        for (auto& session : retiring) retired.push_back(std::move(session));
        retiring.clear();
        for (auto& lane : lanes) {
          if (!lane.session) continue;
          if (lane.session->subs.empty()) {
            retired.push_back(std::move(lane.session));  // the lane is free again
            continue;
          }
          sessions.push_back(lane.session);
          urgent = urgent || lane.session->keyframePending.load() || lane.session->state == Session::State::Waiting;
        }
        for (auto& [id, sub] : orphans) {
          if (!sub->orphanDelivered) {
            sub->orphanDelivered = true;
            refused.push_back(sub);
          }
        }
      }
      for (auto& session : retired) stopSession(*session, "no consumers");
      retired.clear();
      for (auto& sub : refused) {
        ::corevideo::core::nativeLogf("[multiview-encode] FAILED consumer=%s reason=%s: %s\n", sub->name.c_str(),
                                      sub->orphanReason.c_str(), sub->orphanSentence.c_str());
        sub->deliverFailure(sub->orphanReason, sub->orphanSentence);
      }
      for (auto& session : sessions) step(*session);
      std::unique_lock<std::mutex> lock(mutex);
      if (exiting) break;
      cv.wait_for(lock, std::chrono::milliseconds(urgent ? 10 : 100));
    }
    // Shutdown: every session stops; consumers should have detached already.
    std::vector<std::shared_ptr<Session>> all;
    {
      std::lock_guard<std::mutex> lock(mutex);
      for (auto& lane : lanes)
        if (lane.session) all.push_back(std::move(lane.session));
      for (auto& session : retiring) all.push_back(std::move(session));
      retiring.clear();
    }
    for (auto& session : all) stopSession(*session, "hub shutdown");
  }

  void step(Session& s) {
    Session::State state;
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (s.retiring) return;  // its lane was handed to a new session; stopped next loop
      state = s.state;
    }
    if (state == Session::State::Failed) return;
    if (state == Session::State::Waiting) {
      stepWaiting(s);
      return;
    }
    stepRunning(s);
  }

  void setState(Session& s, Session::State state, const std::string& waitingFor = {}) {
    std::lock_guard<std::mutex> lock(mutex);
    s.state = state;
    s.waitingFor = waitingFor;
  }

  void stepWaiting(Session& s) {
    const auto now = Clock::now();
    if (!s.tapStarted) {
      s.tapStarted = true;
      s.tap->beginSession();  // per-session drop counters, export-failure flag cleared
      s.tap->fps.store(s.profile.fps, std::memory_order_relaxed);
      s.tap->enabled.store(true, std::memory_order_release);
      s.fps.store(s.profile.fps);
      s.waitStarted = now;
      s.nextWaitLog = now + std::chrono::seconds(10);
      std::lock_guard<std::mutex> lock(mutex);
      s.waitingFor = "multiview-picture";
    }
    // After an export replacement the session waits one short beat before it
    // reopens: a consumer that changed its request meanwhile has detached by
    // then, so its stale profile is never started again (review of #1473, E).
    if (now < s.reopenNotBefore) return;
    const auto publication = s.tap->publication();
    if (publication.sharedHandleHex.empty() || publication.width <= 0) {
      if (s.tap->exportFailed.load(std::memory_order_acquire)) {
        fail(s, "multiview-export-failed",
             "The compositor could not create the multiview encoder export (5 attempts with back-off). Nothing was sent.");
        return;
      }
      const int waitMs = s.pictureWaitMs.load(std::memory_order_acquire);
      if (waitMs >= 0 && now - s.waitStarted >= std::chrono::milliseconds(waitMs)) {
        failWithoutPicture(s, waitMs);
        return;
      }
      if (waitMs < 0 && now >= s.nextWaitLog) {
        const auto exporter = s.tap->exporterStatus();
        ::corevideo::core::nativeLogf(
            "[multiview-encode] lane %d still waiting for the first multiview picture after %lld s (exporter=%s%s%s passes=%llu)\n",
            s.lane, static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(now - s.waitStarted).count()),
            exporterState(s).c_str(), exporter.reason.empty() ? "" : ": ", exporter.reason.c_str(),
            static_cast<unsigned long long>(s.tap->passes.load()));
        s.nextWaitLog = now + std::chrono::seconds(10);
      }
      return;
    }
    // The start runs on the lane's own thread, after any stop queued before
    // it there: never two encoders on one export, never on the shared worker.
    if (s.startQueued.exchange(true)) return;
    auto self = s.shared_from_this();
    lanes[static_cast<size_t>(s.lane)].ops->post([this, self, publication] {
      // A start queued behind a slow stop can be stale by the time it runs
      // (the session lost its consumers, its lane was reused, or it failed):
      // never open a hardware encoder for it (#1508 review round 4).
      if (startStillWanted(*self)) {
        startEncoder(*self, publication);
      } else {
        ::corevideo::core::nativeLogf(
            "[multiview-encode] lane %d: a queued encoder start was dropped (the session stopped or failed first)\n",
            self->lane);
      }
      self->startQueued.store(false);
      poke();
    });
  }

  bool startStillWanted(Session& s) {
    std::lock_guard<std::mutex> lock(mutex);
    return !s.stopRequested && !s.retiring && s.state == Session::State::Waiting;
  }

  // Review of #1494 round 2: name why there is no picture. Nothing exports the taps (none claims
  // them, or the monitor renderer could not start): no-multiview-exporter with that reason. The
  // multiview is not drawn at all: say so plainly. Drawn but no export: the export is late.
  void failWithoutPicture(Session& s, int waitMs) {
    const auto exporter = s.tap->exporterStatus();
    if (exporter.state == MultiviewEncodeTap::Exporter::None) {
      fail(s, "no-multiview-exporter",
           "Nothing draws the multiview for the encoder: " +
               (exporter.reason.empty() ? std::string("no compositor exports it") : exporter.reason) +
               ". Nothing was sent.");
    } else if (s.tap->passes.load() == 0) {
      fail(s, "no-multiview-picture",
           "The multiview is not being drawn (no Show Inputs or multiview layout). Nothing was sent.");
    } else {
      fail(s, "no-multiview-picture",
           "The multiview is drawn, but its encoder export was not ready within " + std::to_string(waitMs) +
               " ms. Nothing was sent.");
    }
  }

  // unknown (a tap on no compositor set) | none (nothing exports it) | not-drawing | drawing.
  static std::string exporterState(const Session& s) {
    const auto exporter = s.tap->exporterStatus();
    if (exporter.state != MultiviewEncodeTap::Exporter::Ready) return MultiviewEncodeTap::exporterName(exporter.state);
    return s.tap->passes.load() == 0 ? "not-drawing" : "drawing";
  }

  // Runs on the session's lane thread. Fields status() reads are written under
  // the hub mutex (TSan, native-stub-tsan).
  void startEncoder(Session& s, const MultiviewEncodeTap::Publication& publication) {
    {
      std::lock_guard<std::mutex> lock(mutex);
      s.activeGeneration = publication.generation;
      s.sourceWidth = publication.width;
      s.sourceHeight = publication.height;
    }
    const bool recording = EncoderCapacityCache::instance().recordingActive();
    auto created = factory();
    if (!created) {
      fail(s, "no-hardware-encoder", "This build has no GPU video encoder; the multiview output needs one.");
      return;
    }
    GpuVideoEncoderConfig config;
    config.width = s.profile.width;
    config.height = s.profile.height;
    config.fps = s.profile.fps;
    config.bitrateKbps = s.targetKbps.load();
    config.keyframeIntervalSeconds = s.profile.gopSeconds;
    config.rateControl = "cbr";
    config.h264Profile = "high";
    config.codec = "h264";
    config.lowLatency = true;
    config.sourceWidth = publication.width;
    config.sourceHeight = publication.height;
    Session* self = &s;
    auto gate = std::make_shared<SinkGate>();
    {
      std::lock_guard<std::mutex> lock(s.encoderMutex);
      s.sinkGate = gate;
    }
    if (!created->start(config, [this, self, gate](const GpuEncodedChunk& chunk) {
          if (!gate->enter()) return;
          onChunk(*self, chunk);
          gate->leave();
        })) {
      const auto detail = created->lastFailure();
      created.reset();
      // The probe ceiling is read only AFTER the start: a lookup miss kicks a
      // background probe that would contend for the session being taken.
      const auto probe = EncoderCapacityCache::instance().lookup(
          EncoderProbeKey{"h264", s.profile.width, s.profile.height, s.profile.fps});
      {
        std::lock_guard<std::mutex> lock(mutex);
        s.probeCeiling = probe.probed ? probe.hardwareSessionCeiling : -1;
        s.probeStatus = encoderProbeStatusId(probe.status);
      }
      const unsigned liveNow = EncoderCapacityCache::instance().liveEncoderCount();
      fail(s, "no-free-encoder-session",
           "The hardware H.264 encoder refused the multiview encode (" +
               (detail.empty() ? std::string("no detail") : detail) +
               "). GPU output encoders already running in this core: " + std::to_string(liveNow) +
               (recording ? ", plus a live recording (Program + ISO encoders)" : "") +
               (probe.probed ? ", probed session ceiling " + std::to_string(probe.hardwareSessionCeiling)
                             : ", session ceiling not probed") +
               ". Free a session (stop an ISO or a stream) and try again.");
      return;
    }
    {
      std::lock_guard<std::mutex> lock(s.encoderMutex);
      s.encoder = std::move(created);
    }
    s.appliedKbps = config.bitrateKbps;
    s.encoderGeneration.store(nextEncoderGeneration.fetch_add(1) + 1);
    GpuVideoEncoderFrame frame;
    frame.sharedHandleHex = publication.sharedHandleHex;
    frame.width = publication.width;
    frame.height = publication.height;
    frame.publishedFrameNumber = publication.publishedFrameNumber;
    bool submitted = false;
    {
      std::lock_guard<std::mutex> lock(s.encoderMutex);
      submitted = s.encoder && s.encoder->submit(frame);
    }
    if (!submitted) {
      fail(s, "encoder-unhealthy", "The hardware encoder stopped before its first picture.");
      return;
    }
    const auto probe = EncoderCapacityCache::instance().lookup(
        EncoderProbeKey{"h264", s.profile.width, s.profile.height, s.profile.fps});
    {
      std::lock_guard<std::mutex> lock(mutex);
      s.probeCeiling = probe.probed ? probe.hardwareSessionCeiling : -1;
      s.probeStatus = encoderProbeStatusId(probe.status);
    }
    s.lastStats = Clock::now();
    s.lastFrames = s.framesEncoded.load();
    bool keep = false;
    {
      // fail() or stopSession() may have run while this start was in flight:
      // never overwrite Failed with Running, never keep an encoder the session
      // no longer wants (#1508 review round 4).
      std::lock_guard<std::mutex> lock(mutex);
      keep = !s.stopRequested && !s.retiring && s.state == Session::State::Waiting;
      if (keep) {
        s.state = Session::State::Running;
        s.waitingFor.clear();
      }
    }
    if (!keep) {
      ::corevideo::core::nativeLogf(
          "[multiview-encode] lane %d: the encoder started after its session stopped or failed; stopping it\n", s.lane);
      stopEncoder(s);
      return;
    }
    ::corevideo::core::nativeLogf(
        "[multiview-encode] lane %d encoder started source=%dx%d -> %dx%d@%d %dkbps gop=%.1fs gpuEncodersLive=%u "
        "recording=%d probeCeiling=%d\n",
        s.lane, publication.width, publication.height, s.profile.width, s.profile.height, s.profile.fps,
        config.bitrateKbps, s.profile.gopSeconds, EncoderCapacityCache::instance().liveEncoderCount(),
        recording ? 1 : 0, s.probeCeiling);
  }

  void stepRunning(Session& s) {
    bool unhealthy = false;
    {
      std::lock_guard<std::mutex> lock(s.encoderMutex);
      unhealthy = s.encoder && !s.encoder->healthy();
    }
    if (unhealthy) {
      fail(s, "encoder-unhealthy",
           "The hardware encoder stopped (device loss, encode failure, or a shared texture of the wrong size).");
      return;
    }
    if (s.tap->exportFailed.load(std::memory_order_acquire)) {
      fail(s, "multiview-export-failed", "The compositor could not recreate the multiview encoder export.");
      return;
    }
    const auto publication = s.tap->publication();
    if (publication.generation != s.activeGeneration) {
      // The compositor replaced THIS lane's export (the canvas size changed):
      // reopen on the new texture. Only this session's consumers see the IDR gap.
      ::corevideo::core::nativeLogf("[multiview-encode] lane %d export replaced (generation %llu -> %llu); reopening\n",
                                    s.lane, static_cast<unsigned long long>(s.activeGeneration),
                                    static_cast<unsigned long long>(publication.generation));
      s.restarts.fetch_add(1);
      stopEncoder(s);
      s.tapStarted = true;  // keep the tap session; reopen on the new export
      s.waitStarted = Clock::now();
      s.nextWaitLog = s.waitStarted + std::chrono::seconds(10);
      s.reopenNotBefore = s.waitStarted + std::chrono::milliseconds(50);
      setState(s, Session::State::Waiting, "multiview-picture");
      return;
    }
    // Live rate change requested by a sole owner.
    const int target = s.targetKbps.load();
    if (target != s.appliedKbps) {
      bool ok = false;
      {
        std::lock_guard<std::mutex> lock(s.encoderMutex);
        ok = s.encoder && s.encoder->setTargetBitrateKbps(target);
      }
      if (ok) {
        s.bitrateChanges.fetch_add(1);
      } else if (s.bitrateRefused.fetch_add(1) == 0) {
        ::corevideo::core::nativeLogf("[multiview-encode] lane %d: the encoder refused a live bitrate change to %d kbps\n",
                                      s.lane, target);
      }
      s.appliedKbps = target;  // settled either way; a refused change is not retried every tick
    }
    // Deferred, coalesced IDR requests: never dropped, at most one per 250 ms.
    if (s.keyframePending.load()) {
      const int64_t now = steadyMs();
      if (now - s.lastForcedMs >= kKeyframeSpacingMs && s.keyframePending.exchange(false)) {
        s.lastForcedMs = now;
        bool forced = false;
        {
          std::lock_guard<std::mutex> lock(s.encoderMutex);
          forced = s.encoder && s.encoder->requestKeyframe();
        }
        if (forced) s.keyframesForced.fetch_add(1);
      }
    }
    publishStats(s);
  }

  void publishStats(Session& s) {
    const auto now = Clock::now();
    const double seconds = std::chrono::duration<double>(now - s.lastStats).count();
    if (seconds < 1.0) return;
    std::vector<double> samples;
    {
      std::lock_guard<std::mutex> lock(s.latencyMutex);
      samples.swap(s.latencySamplesMs);
    }
    double avg = 0, p95 = 0, max = 0;
    if (!samples.empty()) {
      std::sort(samples.begin(), samples.end());
      for (double v : samples) avg += v;
      avg /= static_cast<double>(samples.size());
      p95 = samples[std::min(samples.size() - 1, static_cast<size_t>(samples.size() * 0.95))];
      max = samples.back();
    }
    const uint64_t frames = s.framesEncoded.load();
    std::lock_guard<std::mutex> lock(mutex);
    s.encodeMsAvg = avg;
    s.encodeMsP95 = p95;
    s.encodeMsMax = max;
    s.fpsOut = static_cast<double>(frames - s.lastFrames) / seconds;
    s.lastFrames = frames;
    s.lastStats = now;
  }

  // Session encoder thread.
  void onChunk(Session& s, const GpuEncodedChunk& chunk) {
    const auto nowNs = MultiviewEncodeTap::steadyNowNs();
    s.framesEncoded.fetch_add(1, std::memory_order_relaxed);
    s.bytesEncoded.fetch_add(chunk.size, std::memory_order_relaxed);
    s.lastUnitMs.store(nowNs / 1'000'000, std::memory_order_relaxed);
    MultiviewEncodedUnit unit;
    unit.chunk = &chunk;
    unit.fps = s.fps.load(std::memory_order_relaxed);
    unit.encoderGeneration = s.encoderGeneration.load(std::memory_order_relaxed);
    if (chunk.timingValid) {
      unit.sequence = static_cast<int64_t>(std::llround(static_cast<double>(chunk.pts100ns) * unit.fps / 10'000'000.0));
      int64_t submittedNs = 0;
      if (s.tap->submitTime(unit.sequence, submittedNs) && nowNs >= submittedNs) {
        unit.contentSteadyNs = submittedNs;
        unit.contentTimeMeasured = true;
        std::lock_guard<std::mutex> lock(s.latencyMutex);
        if (s.latencySamplesMs.size() < 4096)
          s.latencySamplesMs.push_back(static_cast<double>(nowNs - submittedNs) / 1e6);
      }
    }
    if (!unit.contentTimeMeasured) unit.contentSteadyNs = nowNs;
    std::vector<std::shared_ptr<Subscriber>> subs;
    {
      std::lock_guard<std::mutex> lock(s.deliverMutex);
      subs = s.deliverTo;
    }
    for (const auto& sub : subs) sub->deliverUnit(unit);
  }

  // Worker. Only this session's consumers hear about it (finding 2).
  void fail(Session& s, const std::string& reason, const std::string& sentence) {
    ::corevideo::core::nativeLogf("[multiview-encode] FAILED lane=%d reason=%s: %s\n", s.lane, reason.c_str(),
                                  sentence.c_str());
    stopEncoder(s);
    s.tap->enabled.store(false, std::memory_order_release);
    std::vector<std::shared_ptr<Subscriber>> subs;
    {
      std::lock_guard<std::mutex> lock(mutex);
      s.state = Session::State::Failed;
      s.reason = reason;
      s.error = sentence;
      s.waitingFor.clear();
      s.fpsOut = 0;
      subs = s.subs;
    }
    for (const auto& sub : subs) sub->deliverFailure(reason, sentence);
  }

  // Any thread. The session stops hearing from its encoder now (the sink gate
  // closes); the encoder itself is stopped on the lane's own thread, after any
  // start queued before it there, so this never waits for a driver.
  void stopEncoder(Session& s) {
    std::shared_ptr<SinkGate> gate;
    {
      std::lock_guard<std::mutex> lock(s.encoderMutex);
      gate = std::move(s.sinkGate);
    }
    if (gate) gate->close();
    auto self = s.shared_from_this();
    lanes[static_cast<size_t>(s.lane)].ops->post([self] {
      std::unique_ptr<GpuVideoEncoder> stopping;
      std::shared_ptr<SinkGate> lateGate;  // a start that was still queued when stop was asked
      {
        std::lock_guard<std::mutex> lock(self->encoderMutex);
        stopping = std::move(self->encoder);
        lateGate = std::move(self->sinkGate);
      }
      if (lateGate) lateGate->close();
      if (stopping) {
        stopping->stop();
        stopping.reset();
        ::corevideo::core::nativeLogf("[multiview-encode] lane %d encoder stopped frames=%llu\n", self->lane,
                                      static_cast<unsigned long long>(self->framesEncoded.load()));
      }
    });
    std::lock_guard<std::mutex> lock(s.latencyMutex);
    s.latencySamplesMs.clear();
  }

  void stopSession(Session& s, const char* why) {
    {
      std::lock_guard<std::mutex> lock(mutex);
      s.stopRequested = true;
    }
    stopEncoder(s);
    s.tap->enabled.store(false, std::memory_order_release);
    ::corevideo::core::nativeLogf("[multiview-encode] lane %d released (%s)\n", s.lane, why);
  }

  // ---- status --------------------------------------------------------------------

  MultiviewEncodeHubStatus statusOf(const Session& s) const {  // hub mutex held
    MultiviewEncodeHubStatus st;
    switch (s.state) {
      case Session::State::Waiting: st.state = "starting"; break;
      case Session::State::Running: st.state = "running"; break;
      case Session::State::Failed: st.state = "failed"; break;
    }
    st.waitingFor = s.waitingFor;
    st.reason = s.reason;
    st.error = s.error;
    st.active = s.profile;
    st.active.bitrateKbps = s.targetKbps.load();
    st.lane = s.lane;
    st.sourceWidth = s.sourceWidth;
    st.sourceHeight = s.sourceHeight;
    st.consumers = static_cast<int>(s.subs.size());
    for (const auto& sub : s.subs) st.consumerNames.push_back(sub->name);
    st.encodeMsAvg = s.encodeMsAvg;
    st.encodeMsP95 = s.encodeMsP95;
    st.encodeMsMax = s.encodeMsMax;
    st.fpsOut = s.fpsOut;
    st.framesEncoded = s.framesEncoded.load();
    st.bytesEncoded = s.bytesEncoded.load();
    st.keyframeRequests = s.keyframeRequests.load();
    st.keyframesForced = s.keyframesForced.load();
    st.bitrateChanges = s.bitrateChanges.load();
    st.bitrateChangesRefused = s.bitrateRefused.load();
    st.restarts = s.restarts.load();
    st.lastUnitSteadyMs = s.lastUnitMs.load();
    st.passes = s.tap->passes.load();
    st.exporter = exporterState(s);
    st.exporterReason = s.tap->exporterStatus().reason;
    st.submitted = s.tap->submitted.load();
    st.submitRefused = s.tap->submitRefused.load();
    st.unreadReplaced = s.tap->unreadReplaced.load();
    st.probeSessionCeiling = s.probeCeiling;
    st.probeStatus = s.probeStatus;
    return st;
  }

  void fillShared(MultiviewEncodeHubStatus& st) const {  // hub mutex held
    st.lanes = static_cast<int>(lanes.size());
    st.lanesInUse = 0;
    for (const auto& lane : lanes)
      if (lane.session) ++st.lanesInUse;
    st.liveGpuEncoders = EncoderCapacityCache::instance().liveEncoderCount();
    st.recordingActive = EncoderCapacityCache::instance().recordingActive();
  }
};

MultiviewEncodeHub::MultiviewEncodeHub(std::shared_ptr<MultiviewEncodeTap> tap, EncoderFactory factory)
    : MultiviewEncodeHub(std::vector<std::shared_ptr<MultiviewEncodeTap>>{
                             tap ? std::move(tap) : std::make_shared<MultiviewEncodeTap>()},
                         std::move(factory)) {}

MultiviewEncodeHub::MultiviewEncodeHub(std::vector<std::shared_ptr<MultiviewEncodeTap>> taps, EncoderFactory factory) {
  for (auto& tap : taps)
    if (tap) taps_.push_back(std::move(tap));
  if (taps_.empty()) taps_.push_back(std::make_shared<MultiviewEncodeTap>());
  impl_ = std::make_unique<Impl>(taps_, std::move(factory));
}

MultiviewEncodeHub::~MultiviewEncodeHub() = default;

uint64_t MultiviewEncodeHub::attach(Consumer consumer) {
  auto sub = std::make_shared<Impl::Subscriber>();
  sub->name = std::move(consumer.name);
  sub->profile = consumer.profile;
  sub->onUnit = std::move(consumer.onUnit);
  sub->onFailure = std::move(consumer.onFailure);
  int lane = -1;
  bool joined = false;
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    sub->id = impl_->nextId++;
    // 1. An identical, healthy session: share it.
    for (auto& l : impl_->lanes) {
      if (l.session && l.session->joinable(sub->profile)) {
        auto& s = *l.session;
        s.subs.push_back(sub);
        s.refreshDeliverList();
        // A joiner needs an IDR to start decoding; a waiting session takes the
        // longest picture wait any of its consumers asked for.
        s.keyframePending.store(true);
        const int current = s.pictureWaitMs.load(std::memory_order_acquire);
        if (current >= 0)
          s.pictureWaitMs.store(sub->profile.pictureWaitMs < 0 ? -1 : std::max(current, sub->profile.pictureWaitMs),
                                std::memory_order_release);
        lane = s.lane;
        joined = true;
        break;
      }
    }
    // 2. Otherwise a free lane of its own. A lane whose session lost its last
    // consumer is free: that session retires (the worker stops its encoder
    // before the new session opens the lane's export).
    if (lane < 0) {
      for (size_t i = 0; i < impl_->lanes.size(); ++i) {
        auto& l = impl_->lanes[i];
        if (l.session && !l.session->subs.empty()) continue;
        if (l.session) {
          l.session->retiring = true;
          impl_->retiring.push_back(std::move(l.session));
        }
        l.session = std::make_shared<Impl::Session>();
        auto& s = *l.session;
        s.lane = static_cast<int>(i);
        s.tap = l.tap;
        s.profile = sub->profile;
        s.targetKbps.store(sub->profile.bitrateKbps);
        s.pictureWaitMs.store(sub->profile.pictureWaitMs, std::memory_order_release);
        s.subs.push_back(sub);
        s.refreshDeliverList();
        lane = s.lane;
        break;
      }
    }
    // 3. No lane: only the newcomer fails; nothing running is touched.
    if (lane < 0) {
      sub->orphanReason = "no-free-encoder-session";
      std::string inUse;
      for (const auto& l : impl_->lanes) {
        if (!l.session) continue;
        const auto& p = l.session->profile;
        inUse += (inUse.empty() ? "" : "; ") + std::to_string(p.width) + "x" + std::to_string(p.height) + "@" +
                 std::to_string(p.fps) + " " + std::to_string(l.session->targetKbps.load()) + " kbps";
      }
      sub->orphanSentence = "Every multiview encode lane (" + std::to_string(impl_->lanes.size()) +
                            ") is already running a different profile (" + inUse +
                            "). Use the same fps, size and bitrate to share one, or stop an output.";
      impl_->orphans[sub->id] = sub;
    }
  }
  ::corevideo::core::nativeLogf("[multiview-encode] consumer %s %s (%dx%d@%d %dkbps)\n", sub->name.c_str(),
                                lane < 0 ? "refused: no free lane" : (joined ? "joined lane" : "opened lane"),
                                sub->profile.width, sub->profile.height, sub->profile.fps, sub->profile.bitrateKbps);
  impl_->poke();
  return sub->id;
}

void MultiviewEncodeHub::detach(uint64_t id) {
  std::shared_ptr<Impl::Subscriber> removed;
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (auto it = impl_->orphans.find(id); it != impl_->orphans.end()) {
      removed = it->second;
      impl_->orphans.erase(it);
    } else if (auto* s = impl_->sessionOf(id, &removed)) {
      s->subs.erase(std::remove(s->subs.begin(), s->subs.end(), removed), s->subs.end());
      s->refreshDeliverList();
    }
  }
  if (!removed) return;
  removed->retire();  // waits for any onUnit/onFailure in flight; none after this
  ::corevideo::core::nativeLogf("[multiview-encode] consumer %s detached\n", removed->name.c_str());
  impl_->poke();
}

bool MultiviewEncodeHub::setBitrate(uint64_t id, int kbps) {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  auto* s = impl_->sessionOf(id);
  if (!s) return false;
  if (s->subs.size() != 1) {
    s->bitrateRefused.fetch_add(1);
    return false;  // never change a rate another consumer depends on
  }
  if (s->targetKbps.exchange(kbps) != kbps) impl_->poke();
  return true;
}

void MultiviewEncodeHub::requestKeyframe(uint64_t id) {
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto* s = impl_->sessionOf(id);
    if (!s) return;
    s->keyframeRequests.fetch_add(1, std::memory_order_relaxed);
    s->keyframePending.store(true);
  }
  impl_->poke();
}

void MultiviewEncodeHub::requestKeyframe() {
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    for (auto& lane : impl_->lanes) {
      if (!lane.session) continue;
      lane.session->keyframeRequests.fetch_add(1, std::memory_order_relaxed);
      lane.session->keyframePending.store(true);
    }
  }
  impl_->poke();
}

MultiviewEncodeHubStatus MultiviewEncodeHub::consumerStatus(uint64_t id) const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  MultiviewEncodeHubStatus st;
  if (auto it = impl_->orphans.find(id); it != impl_->orphans.end()) {
    st.state = "failed";
    st.reason = it->second->orphanReason;
    st.error = it->second->orphanSentence;
  } else if (const auto* s = impl_->sessionOf(id)) {
    st = impl_->statusOf(*s);
  }
  impl_->fillShared(st);
  return st;
}

MultiviewEncodeHubStatus MultiviewEncodeHub::status() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  MultiviewEncodeHubStatus st;
  bool anyRunning = false, anyStarting = false, anyFailed = false;
  for (const auto& lane : impl_->lanes) {
    if (!lane.session) continue;
    const auto one = impl_->statusOf(*lane.session);
    st.consumers += one.consumers;
    for (const auto& n : one.consumerNames) st.consumerNames.push_back(n);
    anyRunning = anyRunning || one.state == "running";
    anyStarting = anyStarting || one.state == "starting";
    anyFailed = anyFailed || one.state == "failed";
    if (st.lane < 0 || one.state == "running") {
      const int consumers = st.consumers;
      const auto names = st.consumerNames;
      st = one;  // the first running session describes the summary's encode
      st.consumers = consumers;
      st.consumerNames = names;
    }
  }
  st.state = anyRunning ? "running" : anyStarting ? "starting" : anyFailed ? "failed" : "off";
  impl_->fillShared(st);
  return st;
}

}  // namespace corevideo::modules
