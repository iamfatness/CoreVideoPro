#include "core/BoundedAsyncLog.h"
#include "modules/AsyncOutputSender.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <utility>

namespace corevideo::modules {

AsyncOutputSender::AsyncOutputSender(std::unique_ptr<IOutputSender> inner)
    : AsyncOutputSender(std::move(inner), Options{}) {}

AsyncOutputSender::AsyncOutputSender(std::unique_ptr<IOutputSender> inner, Options options)
    : options_(options), state_(std::make_shared<State>()) {
  state_->inner = std::move(inner);
  state_->maxPendingSyncs = (std::max<std::size_t>)(1, options_.maxPendingSyncs);
  state_->label = options_.label;
  if (state_->inner) {
    state_->snapshot = state_->inner->session();
  }
  writer_ = std::thread(&AsyncOutputSender::writerLoop, state_);
}

AsyncOutputSender::~AsyncOutputSender() {
  // Break a sender blocked in pipe/network I/O before asking its worker to exit.
  interrupt("rtmp");
  interrupt("srt");
  interrupt("hls");
  interrupt("ndi");
  interrupt("ndi-graphics");
  {
    std::lock_guard<std::mutex> lock(state_->queueMutex);
    state_->stop = true;
    state_->queue.clear();
  }
  state_->queueCv.notify_all();

  bool done = false;
  {
    std::unique_lock<std::mutex> lock(state_->queueMutex);
    done = state_->appliedCv.wait_for(lock, options_.shutdownGrace, [&] { return state_->writerDone; });
  }
  if (done) {
    if (writer_.joinable()) {
      writer_.join();
    }
  } else {
    ::corevideo::core::nativeLogf("[asyncOutput] writer still blocked after %lldms grace; detaching\n",
                 static_cast<long long>(options_.shutdownGrace.count()));
    if (writer_.joinable()) {
      writer_.detach();
    }
  }
}

namespace {
// #1707: how long the worker must be stuck in another call before a Stop
// interrupts the deselected destination's transport to release it.
constexpr auto kWedgedWorkerMs = std::chrono::milliseconds(1000);
int64_t steadyNow100ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
}
// #1683: samples (interleaved) erased from the FRONT of a block move its start time.
// #1718: a worker call past this is named in the log.
constexpr auto kSlowWorkerCall = std::chrono::milliseconds(1000);
int64_t advance100ns(size_t erasedInterleaved, int channels, int sampleRate) {
  const auto frames = static_cast<int64_t>(erasedInterleaved / static_cast<size_t>((std::max)(1, channels)));
  return frames * 10'000'000LL / (std::max)(1, sampleRate);
}
}  // namespace

void AsyncOutputSender::State::rollRateWindowLocked(std::chrono::steady_clock::time_point now) {
  if (rateWindowStart.time_since_epoch().count() == 0) { rateWindowStart = now; return; }
  if (now - rateWindowStart < std::chrono::seconds(1)) return;
  // A window with nothing submitted for over two seconds is idle, not a measure.
  const bool stale = now - rateWindowStart >= std::chrono::seconds(2);
  syncsSubmittedLastSecond = stale ? 0 : syncsSubmittedInWindow;
  syncsAppliedLastSecond = stale ? 0 : syncsAppliedInWindow;
  rateMeasured = !stale;
  syncsSubmittedInWindow = syncsAppliedInWindow = 0;
  lastWindowStart = rateWindowStart;
  rateWindowStart = now;
}

void AsyncOutputSender::State::noteAudioDroppedLocked(size_t erasedInterleaved, int channels, int sampleRate) {
  const auto dropped = advance100ns(erasedInterleaved, channels, sampleRate);
  const auto total = droppedAudio100ns.fetch_add(dropped) + dropped;
  const auto now = std::chrono::steady_clock::now();
  if (now - lastAudioDropLog >= std::chrono::seconds(1)) {
    lastAudioDropLog = now;
    ::corevideo::core::nativeLogf("[asyncOutput] Program audio backlog over 5 s: dropped %lld ms (total %lld ms)\n",
        static_cast<long long>(dropped / 10000), static_cast<long long>(total / 10000));
  }
}

void AsyncOutputSender::interruptWedgedStopsLocked(State& state, const std::vector<std::string>& selected) {
  if (!state.inner || !state.workerBusy || state.workerRunningStop) return;
  if (std::chrono::steady_clock::now() - state.workerStarted < kWedgedWorkerMs) return;
  for (const char* destination : {"rtmp", "srt", "hls", "ndi", "ndi-graphics"}) {
    if (std::find(selected.begin(), selected.end(), destination) != selected.end()) continue;
    // The running call is itself a sync without this destination: its Stop. That
    // is bounded by its own deadlines and must not be cut short.
    const bool runningItsStop =
        state.workerKind == Kind::Sync &&
        std::find(state.workerDestinations.begin(), state.workerDestinations.end(), destination) ==
            state.workerDestinations.end();
    if (!runningItsStop) state.inner->interrupt(destination);
  }
}

uint64_t AsyncOutputSender::enqueue(Item&& item) {
  uint64_t seq = 0;
  {
    std::lock_guard<std::mutex> lock(state_->queueMutex);
    if (item.kind == Kind::Sync) {
      state_->rollRateWindowLocked(std::chrono::steady_clock::now());
      ++state_->syncsSubmittedInWindow;
    }
    seq = state_->nextSeq++;
    item.seq = seq;
    if (item.kind == Kind::Recover || item.kind == Kind::Fail) {
      // Review of #1688: the sender is about to be recreated (or failed): it settles
      // again before "behind" is judged, from the moment the request is queued.
      state_->liveSince = {};
    }
    if (item.kind == Kind::Recover) {
      // Fence both cached and in-flight observations before the writer wakes.
      // A new run cannot inherit a terminal failure from the previous run.
      std::lock_guard<std::mutex> snapshotLock(state_->snapshotMutex);
      state_->recoveryBarriers[item.destination] = seq;
      for (auto& sender : state_->snapshot.senders) {
        if (sender.destination != item.destination) continue;
        sender.status = sender.destinationHealth = "starting";
        sender.lastResultCode = "recovery-pending";
        sender.lastError.clear();
        sender.warning.clear();
        sender.supervisor.reset();
        sender.framesSent = sender.audioFramesSent = 0;
        sender.framesPacerRejected = 0;
        sender.programHeldFrames = 0;
        sender.bytesSent = sender.audioBytesSent = 0;
      }
      refreshSessionSummary(state_->snapshot);
    }
    if (item.kind == Kind::Sync) {
      // #1683: keep up to maxPendingSyncs pending syncs (the new one included);
      // supersede only the OLDEST beyond that. 1 = only the newest, as before.
      std::size_t pendingSyncs = 0;
      for (const auto& queued : state_->queue)
        if (queued.kind == Kind::Sync) ++pendingSyncs;
      std::size_t toSupersede = pendingSyncs + 1 > state_->maxPendingSyncs
          ? pendingSyncs + 1 - state_->maxPendingSyncs : 0;
      if (toSupersede > 0 && state_->maxPendingSyncs > 1) {
        const auto now = std::chrono::steady_clock::now();
        if (now - state_->lastSupersedeLog >= std::chrono::seconds(1)) {
          state_->lastSupersedeLog = now;
          ::corevideo::core::nativeLogf("[asyncOutput] %s: %zu pending Program frames; superseding %zu (total %llu)\n",
              state_->label.empty() ? "output" : state_->label.c_str(), pendingSyncs, toSupersede,
              static_cast<unsigned long long>(state_->dropped.load() + toSupersede));
        }
      }
      for (auto it = state_->queue.begin(); toSupersede > 0 && it != state_->queue.end();) {
        if (it->kind == Kind::Sync) {
          // The superseded sync's PCM joins the NEXT pending sync (or the new one).
          auto next = std::find_if(std::next(it), state_->queue.end(),
                                   [](const Item& queued) { return queued.kind == Kind::Sync; });
          Item& heir = next != state_->queue.end() ? *next : item;
          // Video is state: only the newest frame matters. Audio is a timeline:
          // dropping the PCM attached to a stale video frame makes FFmpeg's
          // audio clock fall behind its video clock until the two-input muxer
          // stops consuming the video pipe. Preserve compatible audio blocks
          // in chronological order while replacing the stale video frame.
          if (it->audioChannels == heir.audioChannels &&
              it->audioSampleRate == heir.audioSampleRate &&
              !it->audioPcm.empty()) {
            it->audioPcm.insert(it->audioPcm.end(), heir.audioPcm.begin(), heir.audioPcm.end());
            heir.audioPcm = std::move(it->audioPcm);

            // A blocked network endpoint must not grow memory without bound.
            // Five seconds is ample to bridge normal encoder/ingest startup;
            // beyond that, keep the newest samples and let recovery restart.
            const size_t maxSamples = static_cast<size_t>((std::max)(1, heir.audioSampleRate)) *
                                      static_cast<size_t>((std::max)(1, heir.audioChannels)) * 5;
            if (heir.audioPcm.size() > maxSamples) {
              const auto erased = heir.audioPcm.size() - maxSamples;
              heir.audioPcm.erase(heir.audioPcm.begin(), heir.audioPcm.begin() + static_cast<std::ptrdiff_t>(erased));
              state_->noteAudioDroppedLocked(erased, heir.audioChannels, heir.audioSampleRate);
            }
          }
          it = state_->queue.erase(it);
          --toSupersede;
          state_->dropped.fetch_add(1);
        } else {
          ++it;
        }
      }
    }
    // Audio is a TIMELINE, so a queued audio block is never dropped the way a
    // stale video frame is — it is merged into the newest pending audio item of
    // the same layout, keeping chronological order. Same 5s ceiling as above so
    // a blocked endpoint cannot grow memory without bound.
    bool merged = false;
    if (item.kind == Kind::Audio) {
      for (auto it = state_->queue.rbegin(); it != state_->queue.rend(); ++it) {
        if (it->kind != Kind::Audio) {
          continue;
        }
        if (it->audioChannels == item.audioChannels && it->audioSampleRate == item.audioSampleRate) {
          it->audioPcm.insert(it->audioPcm.end(), item.audioPcm.begin(), item.audioPcm.end());
          const size_t maxSamples = static_cast<size_t>((std::max)(1, item.audioSampleRate)) *
                                    static_cast<size_t>((std::max)(1, item.audioChannels)) * 5;
          if (it->audioPcm.size() > maxSamples) {
            const auto erased = it->audioPcm.size() - maxSamples;
            it->audioPcm.erase(it->audioPcm.begin(), it->audioPcm.begin() + static_cast<std::ptrdiff_t>(erased));
            state_->noteAudioDroppedLocked(erased, it->audioChannels, it->audioSampleRate);
            if (it->audioTimeline100ns > 0)
              it->audioTimeline100ns += advance100ns(erased, it->audioChannels, it->audioSampleRate);
          }
          merged = true;
        }
        break;  // only the newest audio item is a merge candidate
      }
    }
    if (!merged) {
      state_->queue.push_back(std::move(item));
    }
    if (!merged && state_->queue.back().kind == Kind::EncodedAudio) {
      // A blocked destination may retain five seconds of complete AAC access
      // units. Evict whole packets, never bytes inside an ADTS frame. Other
      // destinations have their own queues and continue at encoder cadence.
      size_t pendingPackets = 0;
      for (const auto& queued : state_->queue) {
        if (queued.kind == Kind::EncodedAudio) ++pendingPackets;
      }
      for (auto it = state_->queue.begin(); pendingPackets > 235 && it != state_->queue.end();) {
        if (it->kind == Kind::EncodedAudio) {
          it = state_->queue.erase(it);
          --pendingPackets;
          state_->droppedEncodedAudio.fetch_add(1);
        } else {
          ++it;
        }
      }
    }
  }
  state_->queueCv.notify_one();
  return seq;
}

OutputSenderSession AsyncOutputSender::sync(
    const std::vector<std::string>& destinations,
    const ProgramFrame* frame,
    double elapsedMs,
    const std::vector<OutputDestinationSettings>& destinationSettings,
    const std::vector<float>* programAudioPcm,
    int audioChannels,
    int audioSampleRate) {
  // Stop must be able to release a BLOCKED worker. The inner sender's interrupt
  // contract is non-blocking and may only cancel I/O; normal state cleanup
  // remains serialized on the writer below. Every network destination, HLS
  // included (#708): an HLS FFmpeg whose origin stalls blocks exactly like
  // RTMP/SRT and must be released the same way.
  //
  // #1707: ONLY a blocked worker. This used to interrupt every deselected
  // destination on every call, so the operator's Stop killed FFmpeg (and set the
  // sender's interrupted flag) before the Stop itself ran: no drain, no SRT hold,
  // `holdMs=0`, the receiver's last frames lost. Now a deselected destination is
  // interrupted only while the worker has been stuck in ANOTHER call for
  // kWedgedWorkerMs; the Stop running on the worker is bounded by its own
  // deadlines and is never interrupted by the syncs that follow it.
  // The core may send a Stop once and then stop calling sync(): session() (the
  // supervisor polls it every 250 ms) repeats this check for a queued Stop, so a
  // worker that wedges after the Stop was queued is still released.
  {
    std::lock_guard<std::mutex> lock(state_->queueMutex);
    interruptWedgedStopsLocked(*state_, destinations);
  }

  Item item;
  item.kind = Kind::Sync;
  item.destinations = destinations;
  item.elapsedMs = elapsedMs;
  item.destinationSettings = destinationSettings;
  item.audioChannels = audioChannels;
  item.audioSampleRate = audioSampleRate;
  if (frame) {
    item.frame = std::make_unique<ProgramFrame>(*frame);
  }
  if (programAudioPcm) {
    item.audioPcm = *programAudioPcm;
  }
  enqueue(std::move(item));
  return session();
}

void AsyncOutputSender::submitAudio(const std::vector<float>& pcm, int channels, int sampleRate) {
  submitAudioAt(pcm, channels, sampleRate, 0);
}

void AsyncOutputSender::submitAudioAt(const std::vector<float>& pcm, int channels, int sampleRate,
                                      int64_t timelineTimestamp100ns) {
  if (pcm.empty() || channels <= 0 || sampleRate <= 0) {
    return;
  }
  // Queued like everything else so it stays ORDERED against sync() — the inner
  // sender writes video and audio into two FFmpeg inputs whose clocks must not
  // cross. Never dropped (see the merge in enqueue): audio is a timeline.
  Item item;
  item.kind = Kind::Audio;
  item.audioPcm = pcm;
  item.audioChannels = channels;
  item.audioSampleRate = sampleRate;
  // #1683: unknown time = arrival time, on the same steady 100 ns clock.
  item.audioTimeline100ns = timelineTimestamp100ns > 0 ? timelineTimestamp100ns : steadyNow100ns();
  item.enqueuedAt = std::chrono::steady_clock::now();
  enqueue(std::move(item));
}

void AsyncOutputSender::submitEncodedAudio(const ProgramAacPacket& packet) {
  Item item;
  item.kind = Kind::EncodedAudio;
  item.encodedAudio = packet;
  enqueue(std::move(item));
}

OutputSenderSession AsyncOutputSender::fail(const std::string& destination, const std::string& message, double elapsedMs) {
  interrupt(destination);
  Item item;
  item.kind = Kind::Fail;
  item.destination = destination;
  item.message = message;
  item.elapsedMs = elapsedMs;
  enqueue(std::move(item));
  return session();
}

OutputSenderSession AsyncOutputSender::recover(const std::string& destination, double elapsedMs, const std::string& reason) {
  interrupt(destination);
  Item item;
  item.kind = Kind::Recover;
  item.destination = destination;
  item.message = reason;
  item.elapsedMs = elapsedMs;
  enqueue(std::move(item));
  return session();
}

OutputSenderSession AsyncOutputSender::restartForSupervisor(const std::string& destination, double elapsedMs,
                                                            const std::string& reason) {
  interrupt(destination);
  Item item;
  item.kind = Kind::Recover;
  item.destination = destination;
  item.message = reason;
  item.elapsedMs = elapsedMs;
  item.supervisedRestart = true;
  enqueue(std::move(item));
  return session();
}

OutputSenderSession AsyncOutputSender::session() const {
  OutputSenderSession result;
  {
    std::lock_guard<std::mutex> lock(state_->snapshotMutex);
    result = state_->snapshot;
  }
  // enqueue(Recover) takes queueMutex before snapshotMutex. Keep these reads
  // separate so diagnostics remain available while the worker is stalled.
  OutputSender::AsyncWorkerState worker;
  {
    std::lock_guard<std::mutex> lock(state_->queueMutex);
    // #1707: a queued Stop behind a worker stuck in another call is released here.
    for (auto it = state_->queue.rbegin(); it != state_->queue.rend(); ++it) {
      if (it->kind != Kind::Sync) continue;
      interruptWedgedStopsLocked(*state_, it->destinations);
      break;
    }
    const auto now = std::chrono::steady_clock::now();
    state_->rollRateWindowLocked(now);
    worker.queuedItems = static_cast<std::int64_t>(state_->queue.size());
    // #1683: how far behind this worker is.
    for (const auto& queued : state_->queue) {
      if (queued.kind != Kind::Audio) continue;
      worker.pendingAudioMs = (std::max)(worker.pendingAudioMs, static_cast<std::int64_t>(
          std::chrono::duration_cast<std::chrono::milliseconds>(now - queued.enqueuedAt).count()));
    }
    worker.syncsSubmittedLastSecond = state_->syncsSubmittedLastSecond;
    worker.syncsSentLastSecond = state_->syncsAppliedLastSecond;
    // Review of #1688: only once the sender has been live for a settle period, and the
    // rate only from a window that began after it went live.
    const bool settled = state_->liveSince.time_since_epoch().count() != 0 &&
        now - state_->liveSince >= std::chrono::milliseconds(kBehindSettleMs);
    worker.behind = settled &&
        (worker.pendingAudioMs > kBehindAudioMs ||
         (state_->rateMeasured && state_->lastWindowStart >= state_->liveSince &&
          state_->syncsSubmittedLastSecond >= kBehindMinSyncs &&
          state_->syncsAppliedLastSecond * 10 < state_->syncsSubmittedLastSecond * 9));
    if (state_->workerBusy) {
      switch (state_->workerKind) {
        case Kind::Sync: worker.operation = "sync"; break;
        case Kind::Audio: worker.operation = "audio"; break;
        case Kind::EncodedAudio: worker.operation = "encoded-audio"; break;
        case Kind::Fail: worker.operation = "fail"; break;
        case Kind::Recover: worker.operation = "recover"; break;
      }
      worker.operationAgeMs = std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - state_->workerStarted).count();
      if (state_->inner) worker.stage = state_->inner->diagnosticStage();
      // #1718: name a call that has run past 1 s while it is still running, with
      // the stage it is in now (at its end the stage has moved on).
      if (worker.operationAgeMs >= kSlowWorkerCall.count() && state_->slowCallLoggedSeq != state_->workerSeq) {
        state_->slowCallLoggedSeq = state_->workerSeq;
        ::corevideo::core::nativeLogf(
            "[asyncOutput] SLOW worker call: destination=%s operation=%s stage=%s running=%lldms queued=%lld\n",
            state_->label.c_str(), worker.operation.c_str(), worker.stage.empty() ? "-" : worker.stage.c_str(),
            static_cast<long long>(worker.operationAgeMs), static_cast<long long>(worker.queuedItems));
      }
    }
  }
  worker.droppedSyncs = static_cast<std::int64_t>(state_->dropped.load());
  worker.droppedAudioMs = state_->droppedAudio100ns.load() / 10000;
  bool overlaid = false;
  for (auto& sender : result.senders) {
    sender.asyncWorker = worker;
    sender.droppedAudioPackets = state_->droppedEncodedAudio.load();
    // #1683: never "live" while this worker cannot keep up (labels and values only).
    if (worker.behind && sender.status == "live") {
      char text[96];
      std::snprintf(text, sizeof(text), "Behind: %lld of %lld fps, audio %lld ms",
                    static_cast<long long>(worker.syncsSentLastSecond),
                    static_cast<long long>(worker.syncsSubmittedLastSecond),
                    static_cast<long long>(worker.pendingAudioMs));
      sender.status = "warning";
      // Review of #1688: "starting" (live, no receiver yet) stays visible.
      if (sender.destinationHealth != "starting") sender.destinationHealth = "warning";
      sender.lastResultCode = "output-behind";
      sender.warning = text;
      overlaid = true;
    }
  }
  if (overlaid) refreshSessionSummary(result);
  return result;
}

void AsyncOutputSender::refreshSessionSummary(OutputSenderSession& session) {
  session.activeSenderCount = 0;
  session.warnings.clear();
  bool failed = false;
  for (const auto& sender : session.senders) {
    if (sender.status == "live" || sender.status == "starting" || sender.status == "warning")
      ++session.activeSenderCount;
    failed = failed || sender.status == "failed";
    if (!sender.warning.empty()) session.warnings.push_back(sender.warning);
  }
  session.status = failed ? "failed" : !session.warnings.empty() ? "warning" :
      session.activeSenderCount > 0 ? "live" : "idle";
}

void AsyncOutputSender::interrupt(const std::string& destination) {
  if (state_->inner) {
    state_->inner->interrupt(destination);
  }
}

// #1718: no queue, no worker: the inner sender answers from its own atomics, so a
// worker stuck in a call cannot hide a transport that is still delivering.
std::int64_t AsyncOutputSender::liveTransportProgressUnits(const std::string& destination) const {
  return state_->inner ? state_->inner->liveTransportProgressUnits(destination) : -1;
}

uint64_t AsyncOutputSender::droppedSyncs() const { return state_->dropped.load(); }
uint64_t AsyncOutputSender::droppedEncodedAudioPackets() const {
  return state_->droppedEncodedAudio.load();
}

bool AsyncOutputSender::drainForTest(std::chrono::milliseconds timeout) {
  // Everything queued has been applied. Not "appliedSeq >= the last issued seq":
  // a merged audio request is issued a seq but never applied on its own.
  std::unique_lock<std::mutex> lock(state_->queueMutex);
  return state_->appliedCv.wait_for(lock, timeout,
      [&] { return (state_->queue.empty() && !state_->workerBusy) || state_->writerDone; });
}

void AsyncOutputSender::writerLoop(std::shared_ptr<State> state) {
  const auto operationName = [](Kind kind) {
    switch (kind) {
      case Kind::Sync: return "sync";
      case Kind::Audio: return "audio";
      case Kind::EncodedAudio: return "encoded-audio";
      case Kind::Fail: return "fail";
      case Kind::Recover: return "recover";
    }
    return "unknown";
  };
  for (;;) {
    Item item;
    {
      std::unique_lock<std::mutex> lock(state->queueMutex);
      state->queueCv.wait(lock, [&] { return !state->queue.empty() || state->stop; });
      if (state->queue.empty()) {
        state->writerDone = true;
        state->appliedCv.notify_all();
        return;
      }
      item = std::move(state->queue.front());
      state->queue.pop_front();
      state->workerSeq = item.seq;
      state->workerBusy = true;
      state->workerKind = item.kind;
      state->workerStarted = std::chrono::steady_clock::now();
      state->workerRunningStop = false;
      if (item.kind == Kind::Sync) {
        state->workerDestinations = item.destinations;
        for (const auto& previous : state->lastSyncDestinations)
          if (std::find(item.destinations.begin(), item.destinations.end(), previous) == item.destinations.end())
            state->workerRunningStop = true;
        state->lastSyncDestinations = item.destinations;
      }
    }

    OutputSenderSession fresh;
    bool updatesSnapshot = true;
    bool syncLive = false;
    if (state->inner) {
      if (item.kind == Kind::Sync) {
        fresh = state->inner->sync(
            item.destinations,
            item.frame.get(),
            item.elapsedMs,
            item.destinationSettings,
            item.audioPcm.empty() ? nullptr : &item.audioPcm,
            item.audioChannels,
            item.audioSampleRate);
        // Before `fresh` moves into the snapshot below (review of #1688).
        syncLive = std::any_of(fresh.senders.begin(), fresh.senders.end(),
            [](const OutputSender& sender) { return sender.status == "live"; });
      } else if (item.kind == Kind::Fail) {
        fresh = state->inner->fail(item.destination, item.message, item.elapsedMs);
      } else if (item.kind == Kind::Audio) {
        state->inner->submitAudioAt(item.audioPcm, item.audioChannels, item.audioSampleRate,
                                    item.audioTimeline100ns);
        updatesSnapshot = false;  // audio carries no session state to publish
      } else if (item.kind == Kind::EncodedAudio) {
        state->inner->submitEncodedAudio(item.encodedAudio);
        updatesSnapshot = false;
      } else if (item.supervisedRestart) {
        fresh = state->inner->restartForSupervisor(item.destination, item.elapsedMs, item.message);
      } else {
        fresh = state->inner->recover(item.destination, item.elapsedMs, item.message);
      }
    }
    if (updatesSnapshot) {
      std::lock_guard<std::mutex> lock(state->snapshotMutex);
      bool filtered = false;
      for (auto it = state->recoveryBarriers.begin(); it != state->recoveryBarriers.end();) {
        if (item.seq >= it->second) { it = state->recoveryBarriers.erase(it); continue; }
        const auto previous = std::find_if(state->snapshot.senders.begin(), state->snapshot.senders.end(),
            [&](const auto& sender) { return sender.destination == it->first; });
        fresh.senders.erase(std::remove_if(fresh.senders.begin(), fresh.senders.end(),
            [&](const auto& sender) { return sender.destination == it->first; }), fresh.senders.end());
        if (previous != state->snapshot.senders.end()) fresh.senders.push_back(*previous);
        filtered = true;
        ++it;
      }
      if (filtered) refreshSessionSummary(fresh);
      state->snapshot = std::move(fresh);
    }
    {
      std::lock_guard<std::mutex> lock(state->queueMutex);
      state->appliedSeq = item.seq;
      state->workerBusy = false;
      const auto appliedAt = std::chrono::steady_clock::now();
      // #1718: every call over 1 s is named with its duration when it ends.
      const auto tookMs =
          std::chrono::duration_cast<std::chrono::milliseconds>(appliedAt - state->workerStarted).count();
      if (tookMs >= kSlowWorkerCall.count()) {
        ::corevideo::core::nativeLogf(
            "[asyncOutput] SLOW worker call ended: destination=%s operation=%s took=%lldms stage-after=%s queued=%zu\n",
            state->label.c_str(), operationName(item.kind), static_cast<long long>(tookMs),
            state->inner ? state->inner->diagnosticStage() : "-", state->queue.size());
      }
      if (item.kind == Kind::Sync) {
        state->rollRateWindowLocked(appliedAt);
        ++state->syncsAppliedInWindow;
        // Review of #1688: the settle period starts at the first live answer and
        // restarts whenever the sender is not live (creation, a failure).
        if (!syncLive) state->liveSince = {};
        else if (state->liveSince.time_since_epoch().count() == 0) state->liveSince = appliedAt;
      } else if (item.kind == Kind::Recover || item.kind == Kind::Fail) {
        state->liveSince = {};  // recreated or failed: settle again before judging
      }
    }
    state->appliedCv.notify_all();
  }
}

}  // namespace corevideo::modules
