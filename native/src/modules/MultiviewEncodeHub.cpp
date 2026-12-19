#include "modules/MultiviewEncodeHub.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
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

bool sameStructure(const MultiviewEncodeProfile& a, const MultiviewEncodeProfile& b) {
  return a.width == b.width && a.height == b.height && a.fps == b.fps && a.gopSeconds == b.gopSeconds;
}

}  // namespace

MultiviewEncodeProfile MultiviewEncodeHub::mergeProfiles(const std::vector<MultiviewEncodeProfile>& profiles) {
  MultiviewEncodeProfile merged;
  if (profiles.empty()) return merged;
  merged = profiles.front();
  for (const auto& p : profiles) {
    if (static_cast<int64_t>(p.width) * p.height > static_cast<int64_t>(merged.width) * merged.height) {
      merged.width = p.width;
      merged.height = p.height;
    }
    merged.fps = std::max(merged.fps, p.fps);
    merged.gopSeconds = std::min(merged.gopSeconds, p.gopSeconds);
    merged.bitrateKbps = std::min(merged.bitrateKbps, p.bitrateKbps);
    if (merged.pictureWaitMs >= 0)
      merged.pictureWaitMs = p.pictureWaitMs < 0 ? -1 : std::max(merged.pictureWaitMs, p.pictureWaitMs);
  }
  return merged;
}

struct MultiviewEncodeHub::Impl {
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

    void deliver(const MultiviewEncodedUnit& unit) {
      {
        std::lock_guard<std::mutex> lock(mutex);
        if (!active) return;
        ++inFlight;
      }
      if (onUnit) onUnit(unit);
      {
        std::lock_guard<std::mutex> lock(mutex);
        if (--inFlight == 0) idle.notify_all();
      }
    }
    void retire() {
      std::unique_lock<std::mutex> lock(mutex);
      active = false;
      idle.wait(lock, [&] { return inFlight == 0; });
    }
  };

  Impl(std::shared_ptr<MultiviewEncodeTap> tapIn, EncoderFactory factoryIn)
      : tap(std::move(tapIn)), factory(std::move(factoryIn)) {
    if (!factory) factory = [] { return createMediaFoundationGpuVideoEncoder(); };
    worker = std::thread([this] { run(); });
  }

  ~Impl() {
    {
      std::lock_guard<std::mutex> lock(controlMutex);
      exiting = true;
    }
    controlCv.notify_all();
    if (worker.joinable()) worker.join();
  }

  std::shared_ptr<MultiviewEncodeTap> tap;
  EncoderFactory factory;

  // Consumers (any thread under subscribersMutex; the encoder thread copies the
  // list and delivers outside the lock).
  mutable std::mutex subscribersMutex;
  std::vector<std::shared_ptr<Subscriber>> subscribers;
  uint64_t nextId = 1;

  std::mutex controlMutex;
  std::condition_variable controlCv;
  uint64_t revision = 0;  // consumers or their bitrates changed
  bool exiting = false;

  mutable std::mutex statusMutex;
  MultiviewEncodeHubStatus published;

  std::thread worker;

  // Worker-owned pipeline.
  std::unique_ptr<GpuVideoEncoder> encoder;  // pointer published to the keyframe path below
  std::mutex encoderMutex;                   // guards `encoder` for requestKeyframe/setBitrate callers
  MultiviewEncodeProfile active;
  uint64_t activeGeneration = 0;
  bool running = false;
  bool failed = false;
  uint64_t failedAtRevision = 0;
  int appliedBitrateKbps = 0;

  std::atomic<int> activeFps{30};
  std::atomic<uint64_t> framesEncoded{0};
  std::atomic<uint64_t> bytesEncoded{0};
  std::atomic<int64_t> lastUnitSteadyMs{0};
  std::atomic<uint64_t> keyframeRequests{0};
  std::atomic<uint64_t> keyframesForced{0};
  std::atomic<int64_t> lastKeyframeRequestMs{0};
  std::atomic<uint64_t> bitrateChanges{0};
  std::atomic<uint64_t> bitrateChangesRefused{0};
  std::atomic<uint64_t> restarts{0};
  std::mutex latencyMutex;
  std::vector<double> latencySamplesMs;

  void bump() {
    {
      std::lock_guard<std::mutex> lock(controlMutex);
      ++revision;
    }
    controlCv.notify_all();
  }

  std::vector<std::shared_ptr<Subscriber>> snapshotSubscribers() const {
    std::lock_guard<std::mutex> lock(subscribersMutex);
    return subscribers;
  }

  void setStatus(const std::function<void(MultiviewEncodeHubStatus&)>& edit) {
    std::lock_guard<std::mutex> lock(statusMutex);
    edit(published);
  }

  void failLoud(const std::string& reason, const std::string& sentence, uint64_t atRevision) {
    ::corevideo::core::nativeLogf("[multiview-encode] FAILED reason=%s: %s\n", reason.c_str(), sentence.c_str());
    stopPipeline();
    failed = true;
    failedAtRevision = atRevision;
    setStatus([&](MultiviewEncodeHubStatus& s) {
      s.state = "failed";
      s.waitingFor.clear();
      s.reason = reason;
      s.error = sentence;
      s.fpsOut = 0;
    });
    for (const auto& sub : snapshotSubscribers())
      if (sub->onFailure) sub->onFailure(reason, sentence);
  }

  void run() {
    uint64_t seenRevision = ~0ull;
    auto lastStats = Clock::now();
    uint64_t lastFrames = 0;
    for (;;) {
      uint64_t rev = 0;
      {
        std::unique_lock<std::mutex> lock(controlMutex);
        controlCv.wait_for(lock, std::chrono::milliseconds(100), [&] { return exiting || revision != seenRevision; });
        if (exiting) break;
        rev = revision;
      }
      const bool changed = rev != seenRevision;
      seenRevision = rev;
      const auto subs = snapshotSubscribers();
      if (subs.empty()) {
        if (running || failed) {
          stopPipeline();
          ::corevideo::core::nativeLogf("[multiview-encode] no consumers; encoder released\n");
        }
        failed = false;
        setStatus([&](MultiviewEncodeHubStatus& s) { s = MultiviewEncodeHubStatus{}; });
        continue;
      }
      std::vector<MultiviewEncodeProfile> profiles;
      std::vector<std::string> names;
      {
        std::lock_guard<std::mutex> lock(subscribersMutex);
        for (const auto& sub : subscribers) {
          profiles.push_back(sub->profile);
          names.push_back(sub->name);
        }
      }
      const auto desired = mergeProfiles(profiles);
      setStatus([&](MultiviewEncodeHubStatus& s) {
        s.consumers = static_cast<int>(subs.size());
        s.consumerNames = names;
      });
      if (failed) {
        // Parked until the consumer set changes (a new attach/detach retries).
        if (changed && rev != failedAtRevision) {
          failed = false;
        } else {
          continue;
        }
      }
      if (running && !sameStructure(active, desired)) {
        ::corevideo::core::nativeLogf("[multiview-encode] profile %dx%d@%d gop=%.1fs -> %dx%d@%d gop=%.1fs; restarting\n",
                                      active.width, active.height, active.fps, active.gopSeconds, desired.width,
                                      desired.height, desired.fps, desired.gopSeconds);
        restarts.fetch_add(1);
        stopPipeline();
      }
      if (!running) {
        startPipeline(desired, rev);
        lastStats = Clock::now();
        lastFrames = framesEncoded.load();
        continue;
      }
      if (desired.bitrateKbps != appliedBitrateKbps) applyBitrate(desired.bitrateKbps);
      supervise(rev);
      const auto now = Clock::now();
      const double seconds = std::chrono::duration<double>(now - lastStats).count();
      if (seconds >= 1.0) {
        publishStats(seconds, framesEncoded.load() - lastFrames);
        lastStats = now;
        lastFrames = framesEncoded.load();
      }
    }
    stopPipeline();
  }

  bool revisionMoved(uint64_t rev) {
    std::lock_guard<std::mutex> lock(controlMutex);
    return exiting || revision != rev;
  }

  void startPipeline(const MultiviewEncodeProfile& profile, uint64_t rev) {
    active = profile;
    setStatus([&](MultiviewEncodeHubStatus& s) {
      s.state = "starting";
      s.reason.clear();
      s.error.clear();
      s.active = profile;
    });
    tap->beginSession();  // per-session drop counters, export-failure flag cleared
    tap->fps.store(profile.fps, std::memory_order_relaxed);
    tap->enabled.store(true, std::memory_order_release);
    activeFps.store(profile.fps);
    // Per-encode-session counters.
    framesEncoded.store(0);
    bytesEncoded.store(0);
    lastUnitSteadyMs.store(0);
    MultiviewEncodeTap::Publication publication;
    const bool forever = profile.pictureWaitMs < 0;
    const auto started = Clock::now();
    const auto deadline = started + std::chrono::milliseconds(forever ? 0 : profile.pictureWaitMs);
    auto nextLog = started + std::chrono::seconds(10);
    setStatus([](MultiviewEncodeHubStatus& s) { s.waitingFor = "multiview-picture"; });
    for (;;) {
      publication = tap->publication();
      if (!publication.sharedHandleHex.empty() && publication.width > 0) break;
      if (tap->exportFailed.load(std::memory_order_acquire)) {
        tap->enabled.store(false);
        failLoud("multiview-export-failed",
                 "The compositor could not create the multiview encoder export (5 attempts with back-off). "
                 "Nothing was sent.",
                 rev);
        return;
      }
      if (revisionMoved(rev)) {
        // Consumers changed while waiting; the loop re-plans at once.
        tap->enabled.store(false);
        setStatus([](MultiviewEncodeHubStatus& s) { s.waitingFor.clear(); });
        return;
      }
      const auto now = Clock::now();
      if (!forever && now >= deadline) {
        tap->enabled.store(false);
        failLoud("no-multiview-picture",
                 "The multiview is not being rendered (no Show Inputs or multiview layout), or its encoder export "
                 "could not be created within " + std::to_string(profile.pictureWaitMs) + " ms. Nothing was sent.",
                 rev);
        return;
      }
      if (forever && now >= nextLog) {
        ::corevideo::core::nativeLogf(
            "[multiview-encode] still waiting for the first multiview picture after %lld s (no Show Inputs yet?)\n",
            static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(now - started).count()));
        nextLog = now + std::chrono::seconds(10);
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    setStatus([](MultiviewEncodeHubStatus& s) { s.waitingFor.clear(); });
    activeGeneration = publication.generation;
    const unsigned liveBefore = EncoderCapacityCache::instance().liveEncoderCount();
    const bool recording = EncoderCapacityCache::instance().recordingActive();
    setStatus([&](MultiviewEncodeHubStatus& s) {
      s.sourceWidth = publication.width;
      s.sourceHeight = publication.height;
      s.liveGpuEncoders = liveBefore;
      s.recordingActive = recording;
    });
    auto created = factory();
    if (!created) {
      tap->enabled.store(false);
      failLoud("no-hardware-encoder", "This build has no GPU video encoder; the multiview output needs one.", rev);
      return;
    }
    GpuVideoEncoderConfig config;
    config.width = profile.width;
    config.height = profile.height;
    config.fps = profile.fps;
    config.bitrateKbps = profile.bitrateKbps;
    config.keyframeIntervalSeconds = profile.gopSeconds;
    config.rateControl = "cbr";
    config.h264Profile = "high";
    config.codec = "h264";
    config.lowLatency = true;
    config.sourceWidth = publication.width;
    config.sourceHeight = publication.height;
    const auto readProbe = [&] {
      return EncoderCapacityCache::instance().lookup(EncoderProbeKey{"h264", profile.width, profile.height, profile.fps});
    };
    if (!created->start(config, [this](const GpuEncodedChunk& chunk) { onChunk(chunk); })) {
      const auto detail = created->lastFailure();
      created.reset();
      tap->enabled.store(false);
      // The probe ceiling is read only AFTER the start: a lookup miss kicks a
      // background probe that would contend for the session being taken.
      const auto probe = readProbe();
      setStatus([&](MultiviewEncodeHubStatus& s) {
        s.probeSessionCeiling = probe.probed ? probe.hardwareSessionCeiling : -1;
        s.probeStatus = encoderProbeStatusId(probe.status);
      });
      const unsigned liveNow = EncoderCapacityCache::instance().liveEncoderCount();
      failLoud("no-free-encoder-session",
               "The hardware H.264 encoder refused the multiview encode (" +
                   (detail.empty() ? std::string("no detail") : detail) +
                   "). GPU output encoders already running in this core: " + std::to_string(liveNow) +
                   (recording ? ", plus a live recording (Program + ISO encoders)" : "") +
                   (probe.probed ? ", probed session ceiling " + std::to_string(probe.hardwareSessionCeiling)
                                 : ", session ceiling not probed") +
                   ". Free a session (stop an ISO or a stream) and try again.",
               rev);
      return;
    }
    {
      std::lock_guard<std::mutex> lock(encoderMutex);
      encoder = std::move(created);
    }
    appliedBitrateKbps = profile.bitrateKbps;
    GpuVideoEncoderFrame frame;
    frame.sharedHandleHex = publication.sharedHandleHex;
    frame.width = publication.width;
    frame.height = publication.height;
    frame.publishedFrameNumber = publication.publishedFrameNumber;
    if (!encoder->submit(frame)) {
      failLoud("encoder-unhealthy", "The hardware encoder stopped before its first picture.", rev);
      return;
    }
    running = true;
    const auto probe = readProbe();
    setStatus([&](MultiviewEncodeHubStatus& s) {
      s.state = "running";
      s.probeSessionCeiling = probe.probed ? probe.hardwareSessionCeiling : -1;
      s.probeStatus = encoderProbeStatusId(probe.status);
      s.liveGpuEncoders = EncoderCapacityCache::instance().liveEncoderCount();
    });
    ::corevideo::core::nativeLogf(
        "[multiview-encode] encoder started source=%dx%d -> %dx%d@%d %dkbps gop=%.1fs gpuEncodersLive=%u "
        "recording=%d probeCeiling=%d\n",
        publication.width, publication.height, profile.width, profile.height, profile.fps, profile.bitrateKbps,
        profile.gopSeconds, EncoderCapacityCache::instance().liveEncoderCount(), recording ? 1 : 0,
        probe.probed ? probe.hardwareSessionCeiling : -1);
  }

  void applyBitrate(int kbps) {
    bool ok = false;
    {
      std::lock_guard<std::mutex> lock(encoderMutex);
      ok = encoder && encoder->setTargetBitrateKbps(kbps);
    }
    if (ok) {
      bitrateChanges.fetch_add(1);
      setStatus([&](MultiviewEncodeHubStatus& s) { s.active.bitrateKbps = kbps; });
    } else if (bitrateChangesRefused.fetch_add(1) == 0) {
      ::corevideo::core::nativeLogf("[multiview-encode] the encoder refused a live bitrate change to %d kbps; "
                                    "keeping %d kbps\n", kbps, appliedBitrateKbps);
    }
    // Either way this target is settled; a refused change is not retried every tick.
    appliedBitrateKbps = kbps;
  }

  // Encoder thread.
  void onChunk(const GpuEncodedChunk& chunk) {
    const auto nowNs = MultiviewEncodeTap::steadyNowNs();
    framesEncoded.fetch_add(1, std::memory_order_relaxed);
    bytesEncoded.fetch_add(chunk.size, std::memory_order_relaxed);
    lastUnitSteadyMs.store(nowNs / 1'000'000, std::memory_order_relaxed);
    MultiviewEncodedUnit unit;
    unit.chunk = &chunk;
    unit.fps = activeFps.load(std::memory_order_relaxed);
    if (chunk.timingValid) {
      unit.sequence = static_cast<int64_t>(std::llround(static_cast<double>(chunk.pts100ns) * unit.fps / 10'000'000.0));
      int64_t submittedNs = 0;
      if (tap->submitTime(unit.sequence, submittedNs) && nowNs >= submittedNs) {
        unit.contentSteadyNs = submittedNs;
        unit.contentTimeMeasured = true;
        std::lock_guard<std::mutex> lock(latencyMutex);
        if (latencySamplesMs.size() < 4096) latencySamplesMs.push_back(static_cast<double>(nowNs - submittedNs) / 1e6);
      }
    }
    if (!unit.contentTimeMeasured) unit.contentSteadyNs = nowNs;
    std::vector<std::shared_ptr<Subscriber>> subs;
    {
      std::lock_guard<std::mutex> lock(subscribersMutex);
      subs = subscribers;
    }
    for (const auto& sub : subs) sub->deliver(unit);
  }

  void supervise(uint64_t rev) {
    bool unhealthy = false;
    {
      std::lock_guard<std::mutex> lock(encoderMutex);
      unhealthy = encoder && !encoder->healthy();
    }
    if (unhealthy) {
      failLoud("encoder-unhealthy", "The hardware encoder stopped (device loss, encode failure, or a shared "
                                    "texture of the wrong size).", rev);
      return;
    }
    if (tap->exportFailed.load(std::memory_order_acquire)) {
      failLoud("multiview-export-failed", "The compositor could not recreate the multiview encoder export.", rev);
      return;
    }
    const auto publication = tap->publication();
    if (publication.generation != activeGeneration) {
      ::corevideo::core::nativeLogf("[multiview-encode] multiview export replaced (generation %llu -> %llu); restarting\n",
                                    static_cast<unsigned long long>(activeGeneration),
                                    static_cast<unsigned long long>(publication.generation));
      restarts.fetch_add(1);
      const auto profile = active;
      stopPipeline();
      startPipeline(profile, rev);
    }
  }

  void publishStats(double seconds, uint64_t framesDelta) {
    std::vector<double> samples;
    {
      std::lock_guard<std::mutex> lock(latencyMutex);
      samples.swap(latencySamplesMs);
    }
    double avg = 0, p95 = 0, max = 0;
    if (!samples.empty()) {
      std::sort(samples.begin(), samples.end());
      for (double v : samples) avg += v;
      avg /= static_cast<double>(samples.size());
      p95 = samples[std::min(samples.size() - 1, static_cast<size_t>(samples.size() * 0.95))];
      max = samples.back();
    }
    setStatus([&](MultiviewEncodeHubStatus& s) {
      s.encodeMsAvg = avg;
      s.encodeMsP95 = p95;
      s.encodeMsMax = max;
      s.fpsOut = seconds > 0 ? static_cast<double>(framesDelta) / seconds : 0;
      s.framesEncoded = framesEncoded.load();
      s.bytesEncoded = bytesEncoded.load();
      s.lastUnitSteadyMs = lastUnitSteadyMs.load();
      s.passes = tap->passes.load();
      s.submitted = tap->submitted.load();
      s.submitRefused = tap->submitRefused.load();
      s.unreadReplaced = tap->unreadReplaced.load();
      s.keyframeRequests = keyframeRequests.load();
      s.keyframesForced = keyframesForced.load();
      s.bitrateChanges = bitrateChanges.load();
      s.bitrateChangesRefused = bitrateChangesRefused.load();
      s.restarts = restarts.load();
      s.liveGpuEncoders = EncoderCapacityCache::instance().liveEncoderCount();
      s.recordingActive = EncoderCapacityCache::instance().recordingActive();
    });
  }

  void stopPipeline() {
    tap->enabled.store(false, std::memory_order_release);
    std::unique_ptr<GpuVideoEncoder> stopping;
    {
      std::lock_guard<std::mutex> lock(encoderMutex);
      stopping = std::move(encoder);
    }
    if (stopping) {
      stopping->stop();
      stopping.reset();
      ::corevideo::core::nativeLogf("[multiview-encode] encoder stopped frames=%llu\n",
                                    static_cast<unsigned long long>(framesEncoded.load()));
    }
    running = false;
    appliedBitrateKbps = 0;
    {
      std::lock_guard<std::mutex> lock(latencyMutex);
      latencySamplesMs.clear();
    }
  }
};

MultiviewEncodeHub::MultiviewEncodeHub(std::shared_ptr<MultiviewEncodeTap> tap, EncoderFactory factory)
    : tap_(tap ? std::move(tap) : std::make_shared<MultiviewEncodeTap>()),
      impl_(std::make_unique<Impl>(tap_, std::move(factory))) {}

MultiviewEncodeHub::~MultiviewEncodeHub() = default;

uint64_t MultiviewEncodeHub::attach(Consumer consumer) {
  auto sub = std::make_shared<Impl::Subscriber>();
  sub->name = std::move(consumer.name);
  sub->profile = consumer.profile;
  sub->onUnit = std::move(consumer.onUnit);
  sub->onFailure = std::move(consumer.onFailure);
  uint64_t id = 0;
  {
    std::lock_guard<std::mutex> lock(impl_->subscribersMutex);
    id = sub->id = impl_->nextId++;
    impl_->subscribers.push_back(sub);
  }
  ::corevideo::core::nativeLogf("[multiview-encode] consumer %s attached (%dx%d@%d %dkbps)\n", sub->name.c_str(),
                                sub->profile.width, sub->profile.height, sub->profile.fps, sub->profile.bitrateKbps);
  impl_->bump();
  return id;
}

void MultiviewEncodeHub::detach(uint64_t id) {
  std::shared_ptr<Impl::Subscriber> removed;
  {
    std::lock_guard<std::mutex> lock(impl_->subscribersMutex);
    auto& subs = impl_->subscribers;
    const auto it = std::find_if(subs.begin(), subs.end(), [&](const auto& s) { return s->id == id; });
    if (it == subs.end()) return;
    removed = *it;
    subs.erase(it);
  }
  removed->retire();
  ::corevideo::core::nativeLogf("[multiview-encode] consumer %s detached\n", removed->name.c_str());
  impl_->bump();
}

void MultiviewEncodeHub::setBitrate(uint64_t id, int kbps) {
  bool changed = false;
  {
    std::lock_guard<std::mutex> lock(impl_->subscribersMutex);
    for (auto& sub : impl_->subscribers) {
      if (sub->id == id && sub->profile.bitrateKbps != kbps) {
        sub->profile.bitrateKbps = kbps;
        changed = true;
      }
    }
  }
  if (changed) impl_->bump();
}

void MultiviewEncodeHub::requestKeyframe() {
  impl_->keyframeRequests.fetch_add(1, std::memory_order_relaxed);
  const int64_t now = steadyMs();
  int64_t last = impl_->lastKeyframeRequestMs.load();
  if (now - last < 250 || !impl_->lastKeyframeRequestMs.compare_exchange_strong(last, now)) return;
  std::lock_guard<std::mutex> lock(impl_->encoderMutex);
  if (impl_->encoder && impl_->encoder->requestKeyframe()) impl_->keyframesForced.fetch_add(1, std::memory_order_relaxed);
}

MultiviewEncodeHubStatus MultiviewEncodeHub::status() const {
  std::lock_guard<std::mutex> lock(impl_->statusMutex);
  return impl_->published;
}

}  // namespace corevideo::modules
