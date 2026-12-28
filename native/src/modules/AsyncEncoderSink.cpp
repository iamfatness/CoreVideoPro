#include "core/BoundedAsyncLog.h"
#include "modules/AsyncEncoderSink.h"
#include "modules/EncoderCapacityProbe.h"

#include "modules/EncoderSessionReadPolicy.h"

#include <algorithm>
#include <cstdio>
#include <exception>
#include <stdexcept>
#include <utility>

namespace corevideo::modules {
namespace {
// #1649: the bytes a queued Program frame keeps alive (its shared pixel payloads).
size_t isoFrameBytes(const IsoSourceVideoFrame& source) {
  return (source.frame.i420 ? source.frame.i420->size() : 0) + (source.frame.pixels ? source.frame.pixels->size() : 0);
}

size_t programFrameBytes(const ProgramFrame& frame) {
  return frame.programNv12Bytes().size() +
      (frame.programSizeNv12Shared ? frame.programSizeNv12Shared->size() : 0) +
      frame.programFullBgra.bgra.size() + programOutputThumbnail(frame).bgra.size();
}

int64_t evidenceNowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
}
constexpr const char* operationNames[] = {
    "configure", "start", "program-video", "iso-video", "program-audio", "iso-audio", "stop"};
}  // namespace

AsyncEncoderSink::AsyncEncoderSink(std::unique_ptr<IEncoderSink> inner)
    : AsyncEncoderSink(std::move(inner), Options{}) {}

AsyncEncoderSink::AsyncEncoderSink(std::unique_ptr<IEncoderSink> inner, Options options)
    : options_(options), state_(std::make_shared<State>()) {
  state_->inner = std::move(inner);
  state_->maxVideoQueue = std::max<size_t>(1, options_.maxVideoQueue);
  state_->maxStartupVideoQueue = std::max(state_->maxVideoQueue, options_.maxStartupVideoQueue);
  state_->maxStartupVideoBytes = options_.maxStartupVideoBytes;
  state_->maxIsoVideoQueue = std::max<size_t>(1, options_.maxIsoVideoQueue);
  state_->maxIsoVideoQueuePerSource = std::max<size_t>(1, options_.maxIsoVideoQueuePerSource);
  state_->maxStartupIsoVideoQueuePerSource = std::max(state_->maxIsoVideoQueuePerSource, options_.maxStartupVideoQueue);
  state_->maxAudioQueue = std::max<size_t>(1, options_.maxAudioQueue);
  state_->maxIsoAudioQueue = std::max<size_t>(1, options_.maxIsoAudioQueue);
  if (state_->inner) {
    state_->inner->enableIndependentIsoWriters();
    state_->independentRecordingQueues = state_->inner->supportsIndependentRecordingQueues();
    state_->preparationTimeoutMs = (std::max)(int64_t{1}, options_.preparationTimeout.count());
    state_->finalizeCeilingMs = (std::max)(int64_t{1}, static_cast<int64_t>(options_.finalizeCeiling.count()));
    state_->snapshot = state_->inner->session();
  }
  writer_ = std::thread(&AsyncEncoderSink::writerLoop, state_);
  watchdog_ = std::thread(&AsyncEncoderSink::watchdogLoop, state_);
}

AsyncEncoderSink::~AsyncEncoderSink() {
  {
    std::lock_guard<std::mutex> lock(state_->queueMutex);
    state_->stop = true;
    state_->watchdogStop = true;
  }
  state_->queueCv.notify_all();
  state_->watchdogCv.notify_all();
  if (watchdog_.joinable()) watchdog_.join();

  // Bounded teardown: wait for the writer to finish (finalize the container) up
  // to finalizeGrace. If it is still stuck in a blocking Finalize, DETACH it so
  // process shutdown never hangs — the writer holds its own shared_ptr to State,
  // so the wrapped sink stays alive until the write actually completes.
  bool done = false;
  {
    std::unique_lock<std::mutex> lock(state_->queueMutex);
    done = state_->appliedCv.wait_for(lock, options_.finalizeGrace,
                                      [&] { return state_->writerDone; });
  }
  if (done) {
    if (writer_.joinable()) {
      writer_.join();
    }
  } else {
    ::corevideo::core::nativeLogf("[asyncEncoder] writer still finalizing after %lldms grace; detaching for shutdown\n",
                 static_cast<long long>(options_.finalizeGrace.count()));
    if (writer_.joinable()) {
      writer_.detach();
    }
  }
}

// Review of #1657: past the preparation timeout with the writer open still not
// applied, the take fails LOUDLY: its held media is released and counted,
// admission stops, and the lifecycle names the cause. The decision and the
// writer's "open applied" both happen under queueMutex, so exactly one wins.
bool AsyncEncoderSink::failHungOpenLocked(State& state) {
  if (!state.videoStartupPhase || state.openTimedOut(state.generation) ||
      state.startApplied.load(std::memory_order_acquire)) return false;
  // #1636/#1652: a Start queued behind the previous take's close is not preparing
  // yet; the close holds its clock (up to the close ceiling), like the lifecycle.
  if (state.closeHoldsPreparation(evidenceNowMs())) return false;
  if (evidenceNowMs() - state.preparationRequestedAtMs.load(std::memory_order_acquire) < state.preparationTimeoutMs)
    return false;
  state.openTimedOutGenerations.push_back(state.generation);
  const auto generation = state.generation;
  uint64_t releasedVideo = 0, releasedAudio = 0;
  for (auto it = state.queue.begin(); it != state.queue.end();) {
    const bool heldMedia = it->generation == generation &&
        (it->kind == Kind::Video || it->kind == Kind::IsoVideo || it->kind == Kind::Audio || it->kind == Kind::IsoAudio);
    if (!heldMedia) { ++it; continue; }
    (it->kind == Kind::Audio || it->kind == Kind::IsoAudio ? releasedAudio : releasedVideo) += 1;
    it = state.queue.erase(it);
  }
  state.startupDroppedVideo.fetch_add(releasedVideo);
  state.startupDroppedAudio.fetch_add(releasedAudio);
  state.active.store(false, std::memory_order_release);
  state.videoStartupHold = false;
  char message[176];
  std::snprintf(message, sizeof(message),
      "Recording writer did not open within %.0f s; the take was stopped and its %llu held frames released.",
      state.preparationTimeoutMs / 1000.0, static_cast<unsigned long long>(releasedVideo));
  if (state.evidence.firstFailure.empty()) {
    state.evidence.firstFailure = message;
    state.evidence.firstFailureGeneration = generation;
    state.evidence.firstFailureMs = evidenceNowMs();
  }
  ::corevideo::core::nativeLogf("[recording] %s\n", message);
  std::lock_guard<std::mutex> snapshotLock(state.snapshotMutex);
  if (state.snapshot.lifecycle) {
    const auto decision = ::corevideo::core::OutputLifecyclePolicy::failed();
    state.snapshot.lifecycle->state = decision.state;
    state.snapshot.lifecycle->health = decision.health;
    state.snapshot.lifecycle->error = std::string(message);
  }
  state.snapshot.active = false;
  return true;
}

void AsyncEncoderSink::watchdogLoop(std::shared_ptr<State> state) {
  std::unique_lock<std::mutex> lock(state->queueMutex);
  while (!state->watchdogStop) {
    auto wait = std::chrono::milliseconds(250);
    const auto now = evidenceNowMs();
    if (state->videoStartupPhase && !state->openTimedOut(state->generation) &&
        !state->startApplied.load(std::memory_order_acquire)) {
      // Final review of #1657: while a previous take's close holds this take's
      // clock, its own deadline is meaningless (it may already be past): wait for
      // the close ceiling or the next tick, never spin at 1 ms.
      const auto remaining = state->closeHoldsPreparation(now)
          ? state->closeStartedMs.load(std::memory_order_acquire) + state->finalizeCeilingMs - now
          : state->preparationRequestedAtMs.load(std::memory_order_acquire) + state->preparationTimeoutMs - now;
      wait = std::chrono::milliseconds((std::max<int64_t>)(1, (std::min<int64_t>)(remaining, 250)));
    }
    state->watchdogCv.wait_for(lock, wait, [&] { return state->watchdogStop; });
    state->watchdogWakeups.fetch_add(1, std::memory_order_relaxed);
    if (state->watchdogStop) break;
    failHungOpenLocked(*state);
  }
}

uint64_t AsyncEncoderSink::enqueue(Item&& item) {
  uint64_t seq = 0;
  {
    std::lock_guard<std::mutex> lock(state_->queueMutex);

    // Re-check the recording gate while holding the same mutex used by the
    // Stop barrier. A producer may have observed active=true immediately before
    // Stop acquired the mutex; without this check that stale submission could
    // land after Finalize and leak into the next recording generation.
    const bool media = item.kind == Kind::Video || item.kind == Kind::IsoVideo ||
                       item.kind == Kind::Audio || item.kind == Kind::IsoAudio;
    if (media && !state_->active.load(std::memory_order_acquire)) {
      return 0;
    }

    // Review of #1657: a writer open that never returns would pin the whole startup
    // hold. Checked here on every submission AND on a timer (watchdogLoop).
    if (media && failHungOpenLocked(*state_)) return 0;

    // Suppress held-frame re-submissions before they consume queue capacity.
    // This is deliberately producer-side: downstream RecordingPtsClock dedup is
    // too late to prevent starvation and misleading drop telemetry.
    if (item.kind == Kind::Video) {
      // #1674: a Program-buffer held repeat carries the frame number it repeats
      // and is meant to be written again (a counted repeated picture). It is
      // never a duplicate re-submission.
      if (!item.frame.programBufferHeld && state_->hasLastProgramFrameNumber &&
          state_->lastProgramFrameNumber == item.frame.frameNumber) {
        return 0;
      }
    } else if (item.kind == Kind::IsoVideo && item.isoSources.size() == 1) {
      const auto& source = item.isoSources.front();
      const auto last = state_->lastIsoFrameIdBySource.find(source.sourceId);
      if (last != state_->lastIsoFrameIdBySource.end() && last->second == source.frame.frameId) {
        ++state_->isoVideoBySource[source.sourceId].duplicateRejected;
        return 0;
      }
    } else if (item.kind == Kind::Start) {
      // Zoom/shared-memory frame sequences may restart between meeting or
      // recording generations, so no dedup identity crosses a Start barrier.
      state_->hasLastProgramFrameNumber = false;
      state_->audioSourceSamplePosition = 0;
      state_->lastIsoFrameIdBySource.clear();
      state_->isoVideoBySource.clear();
      state_->consecutiveProgramItems = 0;
      state_->generationDroppedVideoBase = state_->droppedVideo.load();
      state_->takeDroppedVideoBase.store(state_->droppedVideo.load());
      state_->takeDroppedAudioBase.store(state_->droppedAudio.load());
      state_->takeStartupDroppedVideoBase.store(state_->startupDroppedVideo.load());
      state_->takeStartupDroppedAudioBase.store(state_->startupDroppedAudio.load());
      state_->generationDroppedAudioBase = state_->droppedAudio.load();
      // The wrapped writer's open is SYNCHRONOUS and applies as a FIFO item on
      // the writer thread (95-250ms on Windows). Everything the producer submits
      // meanwhile is head-of-show, not steady-state loss.
      state_->videoStartupPhase = true;
      state_->videoStartupHold = true;
      state_->startupBacklogSignalled = false;  // review of #1657: a new take starts clean
      state_->watchdogCv.notify_all();
      // A new take's evidence starts empty: no open applied, nothing written.
      state_->startApplied.store(false, std::memory_order_release);
      state_->everProgressed.store(false, std::memory_order_release);
      state_->allRecordingWritersCommitted.store(false, std::memory_order_release);
      state_->preparationRequestedAtMs.store(evidenceNowMs(), std::memory_order_release);
      state_->lastProgressAtMs.store(0, std::memory_order_release);
      state_->degradedWarning.store(false, std::memory_order_release);
    }

    if (item.kind == Kind::Configure) {
      state_->configuredSessionId = item.request.sessionId;
      item.generation = state_->generation + 1;
    } else if (item.kind == Kind::Start) {
      item.generation = ++state_->generation;
      state_->stopRequested = false;
      state_->active.store(true);
      std::lock_guard<std::mutex> snapshotLock(state_->snapshotMutex);
      state_->snapshot = OutputSession{};
      state_->snapshot.destinations = item.destinations;
      if (std::find(item.destinations.begin(), item.destinations.end(), "recording") != item.destinations.end()) {
        // A Start command that has been ACCEPTED. Nothing has been opened and
        // nothing has been written, so this is `requested` and never more —
        // the state advances only on observed writer evidence (Rule 7).
        const auto requested = ::corevideo::core::OutputLifecyclePolicy::requested();
        state_->snapshot.lifecycle = contracts::OutputLifecycle{
            state_->configuredSessionId + ":" + state_->epoch + ":" + std::to_string(item.generation),
            true, requested.state, requested.health, false, std::nullopt};
      }
    } else {
      item.generation = state_->generation;
    }

    seq = state_->nextSeq++;
    item.seq = seq;
    if (item.kind == Kind::Audio && item.audioSampleRate == 48000 && item.audioChannels == 2) {
      item.audioSamplePosition = state_->audioSourceSamplePosition;
      state_->audioSourceSamplePosition += item.audioFrameCount;
    }

    // Drop-to-latest / bounded backlog: when the pending count for this item's
    // media kind is at capacity, drop the OLDEST pending item of that kind so we
    // keep flowing the freshest frames rather than blocking or growing unbounded.
    if (item.kind == Kind::Video || item.kind == Kind::IsoVideo || item.kind == Kind::Audio ||
        item.kind == Kind::IsoAudio) {
      const Kind kind = item.kind;
      const auto sourceId = [](const Item& queued) -> std::string {
        if (queued.kind == Kind::IsoVideo && queued.isoSources.size() == 1) return queued.isoSources.front().sourceId;
        if (queued.kind == Kind::IsoAudio && queued.isoAudioSources.size() == 1) return queued.isoAudioSources.front().sourceId;
        return {};
      };
      const auto source = sourceId(item);
      const bool iso = state_->independentRecordingQueues && (kind == Kind::IsoVideo || kind == Kind::IsoAudio);
      const auto sameQueue = [&](const Item& queued) {
        return queued.kind == kind && (!iso || sourceId(queued) == source);
      };
      if (iso) {
        std::vector<std::string> identities;
        for (const auto& queued : state_->queue) if (queued.kind == kind) {
          const auto id = sourceId(queued);
          if (std::find(identities.begin(), identities.end(), id) == identities.end()) identities.push_back(id);
        }
        if (std::find(identities.begin(), identities.end(), source) == identities.end() && identities.size() >= 8) {
          if (kind == Kind::IsoAudio) (state_->startApplied.load(std::memory_order_acquire) ? state_->droppedAudio : state_->startupDroppedAudio).fetch_add(1);
          else if (state_->videoStartupPhase) state_->startupDroppedVideo.fetch_add(1);
          else state_->droppedVideo.fetch_add(1);
          return 0;  // bounded admission; never remove another file's picture
        }
      }
      size_t pending = 0;
      size_t pendingTakeVideo = 0, pendingVideoBytes = 0;
      const bool heldKind = kind == Kind::Video || kind == Kind::IsoVideo;
      for (const auto& queued : state_->queue) {
        if (sameQueue(queued)) {
          ++pending;
          if (kind == Kind::Video && queued.generation == item.generation) ++pendingTakeVideo;
        }
        // Bytes over EVERY generation and over Program AND ISO video (#1656): the
        // bound is on memory, not on a take or a track.
        if (heldKind && state_->videoStartupHold) {
          if (queued.kind == Kind::Video) pendingVideoBytes += programFrameBytes(queued.frame);
          else if (queued.kind == Kind::IsoVideo && queued.isoSources.size() == 1)
            pendingVideoBytes += isoFrameBytes(queued.isoSources.front());
        }
      }
      // #1649: hold the take's head instead of shedding it (see Options).
      if (kind == Kind::Video && state_->videoStartupHold && !state_->videoStartupPhase &&
          pendingTakeVideo <= state_->maxVideoQueue)
        state_->videoStartupHold = false;
      const bool startupHold = heldKind && state_->videoStartupHold;
      const size_t cap = kind == Kind::Video      ? (startupHold ? state_->maxStartupVideoQueue : state_->maxVideoQueue)
                         : kind == Kind::IsoVideo ? (iso ? (startupHold ? state_->maxStartupIsoVideoQueuePerSource
                                                                        : state_->maxIsoVideoQueuePerSource)
                                                         : state_->maxIsoVideoQueue)
                         : kind == Kind::Audio    ? state_->maxAudioQueue
                                                  : state_->maxIsoAudioQueue;
      const size_t itemBytes = kind == Kind::Video ? programFrameBytes(item.frame)
          : (kind == Kind::IsoVideo && item.isoSources.size() == 1) ? isoFrameBytes(item.isoSources.front()) : 0;
      const bool overStartupBytes = startupHold && pendingVideoBytes + itemBytes > state_->maxStartupVideoBytes;
      if (pending >= cap || overStartupBytes) {
        // The budget belongs to the sink, not each queued take. Preserve all
        // media accepted before an older take's Stop barrier: a new generation
        // may replace its own pending media, but must drop its incoming item
        // when older generations occupy the entire budget.
        //
        // Independent file budgets select only this source's victim. Legacy
        // adapters keep global admission, but attribution still follows the
        // picture removed, rather than charging the arriving source.
        auto victim = state_->queue.end();
        for (auto it = state_->queue.begin(); it != state_->queue.end(); ++it) {
          if (it->generation == item.generation && sameQueue(*it)) {
            victim = it;
            break;
          }
        }
        // Legacy adapters share an ISO budget. Prefer replacing the arriving
        // source's own oldest picture before falling back to the global victim.
        if (!state_->independentRecordingQueues && kind == Kind::IsoVideo && !source.empty()) {
          const auto own = std::find_if(state_->queue.begin(), state_->queue.end(), [&](const Item& queued) {
            return queued.generation == item.generation && queued.kind == kind && sourceId(queued) == source;
          });
          if (own != state_->queue.end()) victim = own;
        }
        const bool replaced = victim != state_->queue.end();
        if (kind == Kind::IsoVideo) {
          // No victim means the INCOMING item is the one refused, so it is the
          // one that lost the picture.
          const auto& lost = replaced ? *victim : item;
          if (lost.isoSources.size() == 1) {
            ++state_->isoVideoBySource[lost.isoSources.front().sourceId].dropped;
          }
        }
        if (kind == Kind::Audio || kind == Kind::IsoAudio) {
          // #1042: audio queued behind a Start whose apply is slow (synchronous open,
          // capacity-probe wait) is head-of-show shedding, not a blocked writer.
          if (!state_->startApplied.load(std::memory_order_acquire)) state_->startupDroppedAudio.fetch_add(1);
          else state_->droppedAudio.fetch_add(1);
        } else if (state_->videoStartupPhase) {
          // Head-of-show shedding behind the writer's synchronous open. Visible
          // and attributable, but NOT folded into the steady-state counter the
          // fail-closed judges watch.
          state_->startupDroppedVideo.fetch_add(1);
        } else {
          state_->droppedVideo.fetch_add(1);
        }
        if (replaced) {
          state_->queue.erase(victim);
        } else {
          return 0;
        }
      }
    }

    // Only accepted frames become dedup identities. A held frame rejected
    // while an older take owns the budget must be retryable after it drains.
    if (item.kind == Kind::Video && !item.frame.programBufferHeld) {  // #1674: a repeat is no identity
      state_->hasLastProgramFrameNumber = true;
      state_->lastProgramFrameNumber = item.frame.frameNumber;
    } else if (item.kind == Kind::IsoVideo && item.isoSources.size() == 1) {
      const auto& source = item.isoSources.front();
      state_->lastIsoFrameIdBySource[source.sourceId] = source.frame.frameId;
      ++state_->isoVideoBySource[source.sourceId].submitted;
    }
    item.enqueuedMs = evidenceNowMs();
    ++state_->evidence.enqueued[static_cast<size_t>(item.kind)];
    state_->queue.push_back(std::move(item));
  }
  state_->queueCv.notify_one();
  return seq;
}

bool AsyncEncoderSink::waitApplied(uint64_t seq, std::chrono::milliseconds timeout) {
  (void)seq;
  std::unique_lock<std::mutex> lock(state_->queueMutex);
  return state_->appliedCv.wait_for(lock, timeout,
                                    [&] {
                                      return (!state_->applying && state_->queue.empty()) ||
                                             state_->writerDone;
                                    });
}

void AsyncEncoderSink::configureRecording(const RecordingSessionRequest& request) {
  // NON-BLOCKING: configure/start are re-emitted every sync while recording, so a
  // blocking wait here would couple the command thread to the writer's queue drain
  // on every tick. Ordering is preserved by the single FIFO queue, so we just
  // enqueue and return; the writer applies it ahead of the frames behind it.
  Item item;
  item.kind = Kind::Configure;
  item.request = request;
  enqueue(std::move(item));
}

OutputSession AsyncEncoderSink::start(const std::vector<std::string>& destinations,
                                      const std::vector<std::string>& isoParticipantIds) {
  Item item;
  item.kind = Kind::Start;
  item.destinations = destinations;
  item.isoParticipantIds = isoParticipantIds;
  enqueue(std::move(item));  // NON-BLOCKING, ordered via FIFO
  return session();
}

void AsyncEncoderSink::submit(const ProgramFrame& frame) {
  // Before the first start() the wrapped submit is a no-op, so an idle app never
  // pays the per-frame copy.
  if (!state_->active.load()) {
    return;
  }
  Item item;
  item.kind = Kind::Video;
  item.frame = frame;
  enqueue(std::move(item));
}

void AsyncEncoderSink::submitIsoVideo(const std::vector<IsoSourceVideoFrame>& sources) {
  if (!state_->active.load() || sources.empty()) {
    return;
  }
  // Split the eight-source batch so the writer can return to priority-1 Program
  // A/V between individual ISO encodes. Payloads remain zero-copy shared_ptrs;
  // enqueue coalesces each source to its latest pending frame.
  for (const auto& source : sources) {
    Item item;
    item.kind = Kind::IsoVideo;
    item.isoSources.push_back(source);
    enqueue(std::move(item));
  }
}

void AsyncEncoderSink::submitIsoAudio(const std::vector<IsoSourceAudio>& sources) {
  if (!state_->active.load() || sources.empty()) {
    return;
  }
  if (!state_->independentRecordingQueues) {
    Item item;
    item.kind = Kind::IsoAudio;
    item.isoAudioSources = sources;
    enqueue(std::move(item));
    return;
  }
  // The PCM vectors are small (~one 20ms tick per source) and copied by value —
  // safe to hand across to the writer thread. Drops-to-latest on the audio
  // budget with its OWN accounting (never evicts program audio).
  for (const auto& source : sources) {
    Item item;
    item.kind = Kind::IsoAudio;
    item.isoAudioSources.push_back(source);
    enqueue(std::move(item));
  }
}

void AsyncEncoderSink::submitAudio(const float* interleaved, int frameCount, int channels, int sampleRate) {
  submitAudioAt(interleaved, frameCount, channels, sampleRate,
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count() / 100);
}

void AsyncEncoderSink::submitAudioAt(const float* interleaved, int frameCount, int channels, int sampleRate,
                                    int64_t timelineTimestamp100ns) {
  if (!state_->active.load() || interleaved == nullptr || frameCount <= 0 || channels <= 0) {
    return;
  }
  Item item;
  item.kind = Kind::Audio;
  item.audioPcm.assign(interleaved, interleaved + static_cast<size_t>(frameCount) * static_cast<size_t>(channels));
  item.audioFrameCount = frameCount;
  item.audioChannels = channels;
  item.audioSampleRate = sampleRate;
  item.audioTimelineTimestamp100ns = timelineTimestamp100ns;
  enqueue(std::move(item));
}

void AsyncEncoderSink::setAudioContentLatencySamples(int latencySamples) {
  // Thread-safe by interface contract (the inner sink stores an atomic) — no
  // queue item, so the value is in place before the next Audio item applies.
  state_->inner->setAudioContentLatencySamples(latencySamples);
}

void AsyncEncoderSink::setIsoWatermark(std::shared_ptr<const compositor::WatermarkImage> image) {
  state_->inner->setIsoWatermark(std::move(image));
}

void AsyncEncoderSink::stopRecording() {
  // NON-BLOCKING: the caller (MediaCore::stopRecordingSession) holds coreMutex, so
  // blocking here would stall the render thread for the whole finalize. Instead we
  // just enqueue the stop; the writer thread finalizes the container (moov write)
  // asynchronously within a frame or two, so the operator's stop returns instantly
  // even under disk load and the file becomes playable moments later. The bounded
  // finalize GRACE is enforced at teardown (destructor), where no lock is held.
  Item item;
  item.kind = Kind::StopRecording;
  {
    std::lock_guard<std::mutex> lock(state_->queueMutex);
    // Desired-state sync may repeat Stop while Finalize is blocked. One
    // barrier per generation keeps that repetition bounded and preserves the
    // observed finalizing/completed state. Do not use the media gate here:
    // writer failure closes it before the required cleanup Stop is submitted.
    if (state_->stopRequested) return;
    state_->stopRequested = true;
    // Close the producer gate under queueMutex, then append a FIFO control
    // barrier. Every media item accepted before this point is written before
    // Finalize; every racing or later submission is rejected by enqueue().
    // The old implementation erased the pending tail here, which produced the
    // measured ~400ms Program/ISO A/V duration mismatch at every stop.
    state_->active.store(false, std::memory_order_release);
    item.seq = state_->nextSeq++;
    item.generation = state_->generation;
    item.enqueuedMs = evidenceNowMs();
    ++state_->evidence.enqueued[static_cast<size_t>(item.kind)];
    state_->evidence.stopGeneration = item.generation;
    state_->evidence.stopRequestedMs = item.enqueuedMs;
    state_->evidence.finalizeStartedMs = 0;
    state_->evidence.finalizeFinishedMs = 0;
    state_->evidence.finalizeResult = "pending";
    state_->queue.push_back(std::move(item));
    std::lock_guard<std::mutex> snapshotLock(state_->snapshotMutex);
    state_->snapshot.active = false;
    if (state_->snapshot.lifecycle) {
      state_->snapshot.lifecycle->desiredActive = false;
      // Stop has BEGUN. It does not claim, imply or approximate completion:
      // the barrier has not drained and Finalize has not run. The terminal
      // state arrives from the writer thread when it actually does.
      if (state_->snapshot.lifecycle->state != "failed")
        state_->snapshot.lifecycle->state = ::corevideo::core::OutputLifecyclePolicy::stopping().state;
    }
  }
  state_->queueCv.notify_one();
}

void AsyncEncoderSink::setProducingStaleMsForTest(int64_t staleMs) {
  state_->producingStaleMs.store(staleMs, std::memory_order_release);
}

// The whole point of PR22's second defect: `producing` is not a latch. It is
// re-decided against the clock every time anyone reads the session, from
// evidence that only real writer progress can refresh. A writer wedged inside
// the wrapped sink applies no further items and therefore publishes no further
// snapshots, so without this a stalled recording reports healthy forever.
void AsyncEncoderSink::refreshActiveLifecycle(const State& state, contracts::OutputLifecycle& lifecycle) {
  if (!lifecycle.desiredActive) return;
  // Stopping/finalizing/terminal states are owned by the Stop barrier.
  if (lifecycle.state == "stopping" || lifecycle.state == "finalizing" ||
      ::corevideo::core::OutputLifecyclePolicy::isTerminal(lifecycle.state))
    return;
  if (!state.allRecordingWritersCommitted.load(std::memory_order_acquire) &&
      !state.closeHoldsPreparation(evidenceNowMs()) &&
      evidenceNowMs() - state.preparationRequestedAtMs.load(std::memory_order_acquire) >= state.preparationTimeoutMs) {
    lifecycle.state = "failed";
    lifecycle.health = "failed";
    lifecycle.error = "Recording preparation timed out waiting for Program or selected ISO media.";
    return;
  }
  ::corevideo::core::ActiveOutputObservation observation;
  observation.startApplied = state.startApplied.load(std::memory_order_acquire);
  observation.everProgressed = state.everProgressed.load(std::memory_order_acquire) &&
      state.allRecordingWritersCommitted.load(std::memory_order_acquire);
  observation.lastProgressMs = state.lastProgressAtMs.load(std::memory_order_acquire);
  observation.nowMs = evidenceNowMs();
  observation.staleMs = state.producingStaleMs.load(std::memory_order_acquire);
  observation.degraded = state.degradedWarning.load(std::memory_order_acquire);
  const auto decision = ::corevideo::core::OutputLifecyclePolicy::evaluateActive(observation);
  lifecycle.state = decision.state;
  lifecycle.health = decision.health;
}

OutputSession AsyncEncoderSink::session() const {
  std::lock_guard<std::mutex> lock(state_->snapshotMutex);
  auto snapshot = state_->snapshot;
  if (snapshot.lifecycle) {
    refreshActiveLifecycle(*state_, *snapshot.lifecycle);
    snapshot.active = snapshot.lifecycle->state == "producing";
  }
  // #1649: this take's own losses (the counters are lifetime totals; a second
  // take's proof used to carry every earlier take's startup drops too).
  const auto sinceTake = [](const std::atomic<uint64_t>& total, const std::atomic<uint64_t>& base) {
    const auto now = total.load(std::memory_order_relaxed), from = base.load(std::memory_order_relaxed);
    return static_cast<int64_t>(now > from ? now - from : 0);
  };
  snapshot.encoderQueueDroppedVideoFrames += sinceTake(state_->droppedVideo, state_->takeDroppedVideoBase);
  snapshot.encoderQueueDroppedAudioPackets += sinceTake(state_->droppedAudio, state_->takeDroppedAudioBase);
  snapshot.recordingStartupDroppedVideoFrames = sinceTake(state_->startupDroppedVideo, state_->takeStartupDroppedVideoBase);
  snapshot.recordingStartupDroppedAudioPackets +=
      sinceTake(state_->startupDroppedAudio, state_->takeStartupDroppedAudioBase);
  return snapshot;
}

uint64_t AsyncEncoderSink::droppedVideoFrames() const { return state_->droppedVideo.load(); }
uint64_t AsyncEncoderSink::droppedAudioPackets() const { return state_->droppedAudio.load(); }
uint64_t AsyncEncoderSink::startupDroppedAudioPackets() const { return state_->startupDroppedAudio.load(); }
uint64_t AsyncEncoderSink::startupDroppedVideoFrames() const {
  return state_->startupDroppedVideo.load();
}

AsyncEncoderSink::Evidence AsyncEncoderSink::evidence() const {
  std::lock_guard<std::mutex> lock(state_->queueMutex);
  auto result = state_->evidence;
  const auto now = evidenceNowMs();
  // #1636: a running close is judged by its progress, not by the clock alone.
  // No progress for finalizeGrace, or past finalizeCeiling: "timeout". Still
  // progressing past finalizeGrace: "finalizing" (a slow, healthy close).
  if ((state_->evidence.finalizeResult == "running" || state_->evidence.finalizeResult == "finalizing") &&
      state_->evidence.finalizeStartedMs > 0) {
    const auto progress = static_cast<int64_t>(state_->inner ? state_->inner->closeProgress() : 0);
    if (progress != state_->closeProgressSeen) {
      state_->closeProgressSeen = progress;
      state_->closeProgressChangedMs = now;
    }
    const auto since = (std::max)(state_->closeProgressChangedMs, state_->evidence.finalizeStartedMs);
    if (now - since >= options_.finalizeGrace.count() ||
        now - state_->evidence.finalizeStartedMs >= options_.finalizeCeiling.count()) {
      state_->evidence.finalizeResult = "timeout";
      ++state_->evidence.finalizeTimeouts;
    } else if (now - state_->evidence.finalizeStartedMs >= options_.finalizeGrace.count()) {
      state_->evidence.finalizeResult = "finalizing";
    }
    result.finalizeResult = state_->evidence.finalizeResult;
    result.finalizeTimeouts = state_->evidence.finalizeTimeouts;
  }
  result.startWaitingForClose = state_->closeRunning.load(std::memory_order_acquire) &&
      state_->generation > state_->evidence.stopGeneration;
  result.generation = state_->generation;
  result.queueDepth = state_->queue.size();
  result.droppedVideo = state_->droppedVideo.load(std::memory_order_relaxed);
  result.droppedAudio = state_->droppedAudio.load(std::memory_order_relaxed);
  result.startupDroppedVideo = state_->startupDroppedVideo.load(std::memory_order_relaxed);
  result.isoVideoBySource = state_->isoVideoBySource;
  for (const auto& item : state_->queue) {
    ++result.queuedByKind[static_cast<size_t>(item.kind)];
    result.oldestQueuedAgeMs = std::max(result.oldestQueuedAgeMs, now - item.enqueuedMs);
  }
  if (state_->applying) result.operationAgeMs = now - result.operationStartedMs;
  {
    std::lock_guard<std::mutex> snapshotLock(state_->snapshotMutex);
    if (state_->snapshot.lifecycle) {
      auto lifecycle = *state_->snapshot.lifecycle;
      refreshActiveLifecycle(*state_, lifecycle);
      result.lifecycleState = lifecycle.state;
    }
  }
  return result;
}

bool AsyncEncoderSink::drainForTest(std::chrono::milliseconds timeout) {
  uint64_t target = 0;
  {
    std::lock_guard<std::mutex> lock(state_->queueMutex);
    target = state_->nextSeq - 1;  // highest seq enqueued so far
  }
  return waitApplied(target, timeout);
}

void AsyncEncoderSink::writerLoop(std::shared_ptr<State> state) {
  uint64_t failedGeneration = 0;
  std::string generationFailure;
  int64_t startVideoCount = 0;
  bool madeProgress = false;
  // #1638 review: what a Stop may call "written". madeProgress is Program VIDEO
  // only (it ends the video startup window); a take whose only media is Program
  // audio or an ISO track still wrote media and must not read "no media".
  int64_t startAudioCount = 0;
  bool mediaWritten = false;
  const auto isoMediaWritten = [](const OutputSession& observed) {
    return std::any_of(observed.isoStreams.begin(), observed.isoStreams.end(), [](const IsoStreamStatus& iso) {
      return iso.videoFrameCount > 0 || iso.audioSampleCount > 0 || iso.muxVideoFrameCount.value_or(0) > 0;
    });
  };
  for (;;) {
    Item item;
    // Set under the queue lock below: does this item end a burst?
    bool queueDrained = false;
    {
      std::unique_lock<std::mutex> lock(state->queueMutex);
      state->queueCv.wait_for(lock, std::chrono::milliseconds(100), [&] { return !state->queue.empty() || state->stop; });
      if (state->queue.empty() && !state->stop) {
        // File workers can finish after dispatch returns. Observe that progress
        // even if no more producer items arrive; do not latch "preparing".
        if (!state->active.load()) continue;
        const auto generation = state->generation;
        lock.unlock();
        OutputSession fresh;
        EncoderProgress progress;
        try {
          progress = state->inner->progress();
          fresh = state->inner->session();
        } catch (const std::exception& ex) { fresh.recordingError = ex.what(); }
        catch (...) { fresh.recordingError = "Recording observation failed"; }
        lock.lock();
        if (generation != state->generation || !state->active.load()) continue;
        state->allRecordingWritersCommitted.store(progress.allRecordingWritersCommitted, std::memory_order_release);
        auto& e = state->evidence;
        const auto now = evidenceNowMs();
        if (progress.videoFramesWritten > e.programVideoWritten || progress.audioPacketsWritten > e.programAudioPacketsWritten) {
          state->everProgressed.store(true);
          state->lastProgressAtMs.store(now);
          e.lastWriterProgressMs = now;
        }
        madeProgress = madeProgress || progress.videoFramesWritten > startVideoCount;
        mediaWritten = mediaWritten || madeProgress || progress.audioPacketsWritten > startAudioCount ||
            isoMediaWritten(fresh);
        if (madeProgress || !fresh.recordingError.empty()) state->videoStartupPhase = false;
        e.programVideoWritten = progress.videoFramesWritten;
        e.programAudioPacketsWritten = progress.audioPacketsWritten;
        e.writtenGeneration = generation;
        if (fresh.recordingError.empty()) fresh.recordingError = progress.error;
        if (!progress.allRecordingWritersCommitted &&
            now - state->preparationRequestedAtMs.load(std::memory_order_acquire) >= state->preparationTimeoutMs)
          fresh.recordingError = "Recording preparation timed out waiting for Program or selected ISO media.";
        if (!fresh.recordingError.empty()) {
          failedGeneration = generation;
          generationFailure = fresh.recordingError;
          state->videoStartupPhase = false;
          if (e.firstFailure.empty()) {
            e.firstFailure = fresh.recordingError.substr(0, 512);
            e.firstFailureGeneration = generation;
            e.firstFailureMs = now;
          }
        }
        state->degradedWarning.store(!fresh.recordingWarning.empty() || fresh.encoderQueueDroppedVideoFrames > 0 || fresh.encoderQueueDroppedAudioPackets > 0);
        std::lock_guard<std::mutex> snapshotLock(state->snapshotMutex);
        fresh.lifecycle = state->snapshot.lifecycle;
        if (fresh.lifecycle) {
          if (!fresh.recordingError.empty()) {
            fresh.lifecycle->state = "failed"; fresh.lifecycle->health = "failed";
            fresh.lifecycle->error = fresh.recordingError;
            state->active.store(false);
          } else refreshActiveLifecycle(*state, *fresh.lifecycle);
          fresh.active = fresh.lifecycle->state == "producing";
        }
        state->snapshot = std::move(fresh);
        continue;
      }
      if (state->queue.empty()) {
        // stop requested and nothing left to write — finalize done.
        state->writerDone = true;
        state->evidence.operation = "stopped";
        state->appliedCv.notify_all();
        return;
      }
      auto selected = state->queue.begin();
      const auto isControl = [](Kind kind) {
        return kind == Kind::Configure || kind == Kind::Start || kind == Kind::StopRecording;
      };
      // Never reorder across a control barrier. Within the media run before the
      // next barrier, give Program weighted priority but never absolute
      // priority. Absolute priority starved ISO forever under a continuous
      // Program A/V feed. Four Program writes per ISO write keeps Program
      // favored while guaranteeing every coalesced ISO source makes progress.
      if (!isControl(selected->kind)) {
        const auto barrier = std::find_if(state->queue.begin(), state->queue.end(),
                                          [&](const Item& queued) { return isControl(queued.kind); });
        auto program = std::find_if(state->queue.begin(), barrier, [](const Item& queued) {
          return queued.kind == Kind::Audio || queued.kind == Kind::Video;
        });
        if (!state->independentRecordingQueues) {
          const auto audio = std::find_if(state->queue.begin(), barrier, [](const Item& queued) { return queued.kind == Kind::Audio; });
          if (audio != barrier) program = audio;
        }
        const auto iso = std::find_if(state->queue.begin(), barrier, [](const Item& queued) {
          return queued.kind == Kind::IsoVideo || queued.kind == Kind::IsoAudio;
        });
        constexpr size_t kMaxProgramBurst = 4;
        const bool haveProgram = program != barrier;
        if (iso != barrier && (!haveProgram || state->consecutiveProgramItems >= kMaxProgramBurst)) {
          selected = iso;
          state->consecutiveProgramItems = 0;
        } else if (program != barrier) {
          selected = program;
          ++state->consecutiveProgramItems;
        } else {
          // Only ISO work remains in this media run.
          selected = iso != barrier ? iso : selected;
          state->consecutiveProgramItems = 0;
        }
      } else {
        state->consecutiveProgramItems = 0;
      }
      item = std::move(*selected);
      state->queue.erase(selected);
      // #529: sampled HERE because it is the one point the queue lock is already
      // held. A drained queue means this item ends a burst, which is the only
      // moment a settled snapshot is observable (drainForTest waits for it).
      queueDrained = state->queue.empty();
      state->applying = true;
      auto& evidence = state->evidence;
      evidence.operation = operationNames[static_cast<size_t>(item.kind)];
      evidence.operationGeneration = item.generation;
      evidence.operationSequence = item.seq;
      evidence.operationStartedMs = evidenceNowMs();
      if (item.kind == Kind::StopRecording && evidence.stopGeneration == item.generation) {
        evidence.finalizeStartedMs = evidence.operationStartedMs;
        evidence.finalizeResult = "running";
        state->closeProgressSeen = static_cast<int64_t>(state->inner ? state->inner->closeProgress() : 0);
        state->closeProgressChangedMs = evidence.operationStartedMs;
      }
      if (item.kind == Kind::StopRecording) {
        state->closeStartedMs.store(evidenceNowMs(), std::memory_order_release);
        state->closeRunning.store(true, std::memory_order_release);
      }
    }

    // Finalization remains pending until the actual writer returns. Only this
    // generation may publish; queued old media/Stop must not revive a new take.
    if (item.kind == Kind::StopRecording) {
      std::lock_guard<std::mutex> queueLock(state->queueMutex);
      std::lock_guard<std::mutex> lock(state->snapshotMutex);
      if (state->snapshot.lifecycle && item.generation == state->generation &&
          state->snapshot.lifecycle->state != "failed")
        state->snapshot.lifecycle->state = ::corevideo::core::OutputLifecyclePolicy::finalizing().state;
    }
    OutputSession fresh;
    std::string failure;
    bool invoked = false;
    bool observed = false;
    bool readSession = false;
    EncoderProgress progress;
    bool observedProgress = false;
    try {
      if (!state->inner) throw std::runtime_error("Recording writer is unavailable");
      if (item.generation != failedGeneration || item.kind == Kind::StopRecording) {
      invoked = true;
      switch (item.kind) {
        case Kind::Configure:
          state->inner->configureRecording(item.request);
          break;
        case Kind::Start:
          // #1042: the preparation clock measures the take's own preparation. It
          // starts when the writer begins APPLYING Start, not when Start was
          // enqueued behind a backlog.
          // Never reset a clock that has ALREADY expired: a reader may have seen
          // the take as failed (> timeout behind a backlog); it must stay failed.
          {
            const auto appliedAt = evidenceNowMs();
            if (appliedAt - state->preparationRequestedAtMs.load(std::memory_order_acquire) <
                state->preparationTimeoutMs)
              state->preparationRequestedAtMs.store(appliedAt, std::memory_order_release);
          }
          state->inner->start(item.destinations, item.isoParticipantIds);
          break;
        case Kind::Video:
          state->inner->submit(item.frame);
          break;
        case Kind::IsoVideo:
          state->inner->submitIsoVideo(item.isoSources);
          break;
        case Kind::IsoAudio:
          state->inner->submitIsoAudio(item.isoAudioSources);
          break;
        case Kind::Audio:
          state->inner->submitRecordingAudioAt(item.audioPcm.data(), item.audioFrameCount, item.audioChannels,
                                    item.audioSampleRate, item.audioTimelineTimestamp100ns, item.audioSamplePosition);
          break;
        case Kind::StopRecording: {
          const auto closeBegan = evidenceNowMs();
          struct CloseFlag {  // cleared on every exit, a throwing Stop included
            State& state;
            ~CloseFlag() { state.closeRunning.store(false, std::memory_order_release); }
          } closeFlag{*state};
          state->inner->stopRecording();
          // #1636: a newer take accepted while this close ran waited for it on
          // this lane. That wait is not its preparation: restart its clock.
          std::lock_guard<std::mutex> queueLock(state->queueMutex);
          state->closeRunning.store(false, std::memory_order_release);
          if (state->generation > item.generation) {
            const auto now = evidenceNowMs();
            state->preparationRequestedAtMs.store(now, std::memory_order_release);
            state->evidence.startWaitedForCloseMs = now - closeBegan;
            ::corevideo::core::nativeLogf("[asyncEncoder] Start waited %lld ms for the previous take's close\n",
                                          static_cast<long long>(now - closeBegan));
          }
          break;
        }
      }
      }
      // #529: NOT after every item. For the Media Foundation sink this call
      // rebuilds all eight per-ISO status records and copies the whole
      // OutputSession by value; at eight ISOs and 60fps that ran ~540x/s on the
      // one thread feeding nine files. Read on a drained burst (~9x fewer at
      // eight ISOs, and the saving grows with the ISO count), on anything
      // structural, and on a 100ms backstop so a sustained backlog cannot leave
      // the snapshot stale. Never by making the wrapped sink lie: its session()
      // stays exact for whoever asks it directly.
      // Per item: only "did the writer move, and did it fail". Cheap by contract.
      progress = state->inner->progress();
      observedProgress = true;
      const bool structuralItem = item.kind == Kind::Configure || item.kind == Kind::Start ||
          item.kind == Kind::StopRecording;
      readSession = state->sessionReadGate.shouldRead(structuralItem, queueDrained,
                                                     !progress.error.empty(), evidenceNowMs());
      if (readSession) {
        fresh = state->inner->session();
        state->sessionReadGate.markRead(evidenceNowMs());
        observed = true;
      }
      if (item.kind == Kind::Start) {
        startVideoCount = progress.videoFramesWritten;
        madeProgress = false;
        startAudioCount = progress.audioPacketsWritten;
        mediaWritten = false;
        // Review of #1657: the open completed. Decide against the watchdog under
        // queueMutex: exactly one of "open applied" and "open timed out" wins.
        // Final review: per GENERATION. An open that returns for a take the
        // watchdog already failed, or for a take a newer Start has replaced, is
        // late: it never marks the current take applied (which would also disarm
        // that take's watchdog); a writer the watchdog failed is closed.
        bool late = false, timedOut = false;
        {
          std::lock_guard<std::mutex> decision(state->queueMutex);
          auto& failed = state->openTimedOutGenerations;
          const auto found = std::find(failed.begin(), failed.end(), item.generation);
          timedOut = found != failed.end();
          if (timedOut) failed.erase(found);
          late = timedOut || item.generation != state->generation;
          // The writer has now actually applied the (synchronous) open. This is
          // what moves the take out of `requested` — an accepted command did not.
          if (!late) state->startApplied.store(true, std::memory_order_release);
        }
        if (late) {
          // That take was replaced (its own Stop follows on this lane) or the
          // watchdog failed it: then close the writer that opened too late (no
          // Stop of its own may follow). The newer take's Start follows.
          if (timedOut) state->inner->stopRecording();
        } else {
          // #1649: the frames held through this open drain next; keep the inner
          // sink on its startup budget until that backlog is back within the cap.
          state->inner->setStartupBacklogPending(true);
          state->startupBacklogSignalled = true;
        }
        state->everProgressed.store(false, std::memory_order_release);
        state->lastProgressAtMs.store(0, std::memory_order_release);
      }
      // encodedFrameCount includes attempted submissions in the MF adapter;
      // only successfully written recording frames establish output truth.
      madeProgress = madeProgress || progress.videoFramesWritten > startVideoCount;
      if (item.kind != Kind::Start)
        mediaWritten = mediaWritten || madeProgress || progress.audioPacketsWritten > startAudioCount ||
            (observed && isoMediaWritten(fresh));
      // Configure may retain the previous take's terminal error until Start
      // resets the wrapped session. It cannot poison the next generation.
      if (item.kind != Kind::Configure)
        failure = item.generation == failedGeneration ? generationFailure : progress.error;
    } catch (const std::exception& ex) {
      failure = ex.what();
    } catch (...) {
      failure = "Unknown recording writer failure";
    }
    if (!failure.empty()) {
      failedGeneration = item.generation;
      generationFailure = failure;
    }
    {
      // Same lock order as producer-side Start/Stop publication.
      std::lock_guard<std::mutex> queueLock(state->queueMutex);
      auto& evidence = state->evidence;
      const auto now = evidenceNowMs();
      if (observedProgress && !progress.allRecordingWritersCommitted && item.generation == state->generation &&
          item.kind != Kind::Configure && item.kind != Kind::StopRecording &&
          now - state->preparationRequestedAtMs.load(std::memory_order_acquire) >= state->preparationTimeoutMs) {
        failure = "Recording preparation timed out waiting for Program or selected ISO media.";
        failedGeneration = item.generation;
        generationFailure = failure;
      }
      if (item.generation == state->generation && item.kind != Kind::Configure &&
          state->videoStartupPhase && (madeProgress || !failure.empty())) {
        // The head of the show is over the moment the writer commits its first
        // real video frame (which is also when the lifecycle turns "producing"), or
        // gives up. Deliberately NOT "when Start was applied": the synchronous
        // open runs inside Start, but the first WriteSample calls into a freshly
        // opened Media Foundation sink are slow too, and frames shed there are
        // part of the same clipped head. A failed writer ends the window as well,
        // so a wedged take cannot park real steady-state loss in this bucket
        // forever (its lifecycle already reads "failed" to the judges).
        state->videoStartupPhase = false;
      }
      if (item.kind == Kind::IsoVideo && invoked) {
        for (const auto& source : item.isoSources) {
          ++state->isoVideoBySource[source.sourceId].written;
        }
      }
      if (invoked) ++evidence.completedCalls[static_cast<size_t>(item.kind)];
      if (observedProgress && item.kind != Kind::Configure) {
        if (item.generation == state->generation)
          state->allRecordingWritersCommitted.store(progress.allRecordingWritersCommitted, std::memory_order_release);
        const bool sameGeneration = evidence.writtenGeneration == item.generation;
        if (!sameGeneration) evidence.lastWriterProgressMs = 0;
        if (item.kind != Kind::Start &&
            (progress.videoFramesWritten > (sameGeneration ? evidence.programVideoWritten : 0) ||
             progress.audioPacketsWritten > (sameGeneration ? evidence.programAudioPacketsWritten : 0))) {
          evidence.lastWriterProgressMs = now;
          // The ONLY thing that can keep a destination in `producing`.
          if (item.generation == state->generation) {
            state->everProgressed.store(true, std::memory_order_release);
            state->lastProgressAtMs.store(now, std::memory_order_release);
          }
        }
        evidence.writtenGeneration = item.generation;
        evidence.programVideoWritten = progress.videoFramesWritten;
        evidence.programAudioPacketsWritten = progress.audioPacketsWritten;
      }
      if (!failure.empty() && evidence.firstFailure.empty()) {
        evidence.firstFailure = failure.substr(0, 512);
        evidence.firstFailureGeneration = item.generation;
        evidence.firstFailureMs = now;
      }
      if (item.kind == Kind::StopRecording && evidence.stopGeneration == item.generation) {
        evidence.finalizeFinishedMs = now;
        // Returned is deliberately not an artifact-validity claim.
        evidence.finalizeResult = failure.empty() ? "returned" : "failed";
      }
      std::lock_guard<std::mutex> lock(state->snapshotMutex);
      // #529: a SKIPPED read must never publish. `fresh` is default-constructed
      // when the gate deferred, and assigning it would wipe the snapshot to
      // zeroes — worse than the staleness the gate is trading for. A throw still
      // publishes (readSession is false there too, but failure is set), which is
      // the pre-existing failure path, unchanged.
      if ((readSession || !failure.empty()) && item.generation == state->generation &&
          state->snapshot.lifecycle && (item.kind != Kind::Configure || !failure.empty())) {
        auto lifecycle = *state->snapshot.lifecycle;
        const bool mediaLost = fresh.encoderQueueDroppedVideoFrames > 0 ||
            fresh.encoderQueueDroppedAudioPackets > 0 ||
            state->droppedVideo.load() > state->generationDroppedVideoBase ||
            state->droppedAudio.load() > state->generationDroppedAudioBase;
        if (mediaLost) {
          // #1030: name the mechanism, not a guess. A full queue means a file
          // writer fell behind or was blocked (a departed ISO participant once
          // wedged its writer); it is not evidence of encoder load.
          const std::string loss = "Recording lost video frames or audio packets: a file writer's queue was full "
                                   "(that writer was blocked or slower than real time).";
          if (fresh.recordingWarning.find(loss) == std::string::npos)
            fresh.recordingWarning = loss + (fresh.recordingWarning.empty() ? "" : " " + fresh.recordingWarning);
        }
        state->degradedWarning.store(mediaLost || !fresh.recordingWarning.empty(), std::memory_order_release);
        if (!failure.empty()) {
          const auto decision = ::corevideo::core::OutputLifecyclePolicy::failed();
          lifecycle.state = decision.state;
          lifecycle.health = decision.health;
          lifecycle.error = failure;
          state->active.store(false);
        } else if (lifecycle.state != "failed") {
          if (item.kind == Kind::StopRecording) {
            // The stop barrier has DRAINED and Finalize has returned. Only now
            // may any state claim completion — and only if media was actually
            // written. Everything before this point is stopping/finalizing.
            const auto decision = ::corevideo::core::OutputLifecyclePolicy::finalized(mediaWritten);
            lifecycle.finalized = mediaWritten;
            lifecycle.state = decision.state;
            lifecycle.health = mediaWritten && state->degradedWarning.load() ? "degraded" : decision.health;
            if (!mediaWritten) {
              lifecycle.error = "Recording stopped before any media was written";
              if (evidence.firstFailure.empty()) {
                evidence.firstFailure = lifecycle.error->substr(0, 512);
                evidence.firstFailureGeneration = item.generation;
                evidence.firstFailureMs = now;
              }
            }
          } else if (lifecycle.desiredActive) {
            // requested -> preparing -> producing, decided from observed
            // evidence and the clock, never from the request itself.
            refreshActiveLifecycle(*state, lifecycle);
          }
        }
        fresh.lifecycle = std::move(lifecycle);
        fresh.active = fresh.lifecycle->state == "producing";
        state->snapshot = std::move(fresh);
      } else if ((readSession || !failure.empty()) && item.generation == state->generation &&
                 !state->snapshot.lifecycle) {
        // Non-recording encoder use retains its legacy observed sink state.
        state->snapshot = std::move(fresh);
      }
    }

    bool holdDrained = false;
    {
      std::lock_guard<std::mutex> lock(state->queueMutex);
      // Diagnostic last-applied sequence. Media scheduling may reorder work
      // within a control-barrier run, so drainForTest uses queue+applying state.
      state->appliedSeq = item.seq;
      state->applying = false;
      state->evidence.operation = "idle";
      state->evidence.operationStartedMs = 0;
      if (state->startupBacklogSignalled && !state->videoStartupHold) {
        state->startupBacklogSignalled = false;
        holdDrained = true;
      }
    }
    // #1649: the held backlog is drained; the inner sink may leave its startup budget.
    if (holdDrained && state->inner) state->inner->setStartupBacklogPending(false);
    state->appliedCv.notify_all();
  }
}

}  // namespace corevideo::modules
