#pragma once

#include "core/BoundedAsyncLog.h"
#include "core/MediaTransportPolicy.h"
#include "modules/Interfaces.h"
#include "modules/MediaPlaybackTimeline.h"
#include "modules/MediaVideoPresentation.h"
#include "modules/CpuVideoArrival.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include <stdexcept>
#include <cstdio>
#include <utility>
#include <vector>

namespace corevideo::core {
// Evolved from modules::OwnedMediaFrameSource (#535 slice 3b). The decoder
// owner no longer derives what exists from the render plan's media layers
// every tick: MediaCore computes a DESIRED SET at command time and hands it to
// apply(), which owns one entry per source id, its worker thread and its
// transport state (Cued / Live / Paused / Ended).
//
// Each admitted asset owns a decoder thread; one slow source cannot block
// other sources or the render caller. Only apply() creates workers and only
// manage() joins them.
//
// The #449 cue hand-off is GONE, and deliberately: a cue and its live clip are
// the SAME entry now (one source id, one decoder), so the transition that used
// to re-key a retiring decoder onto an arriving request is an in-place Resume.
// Playback-identity collisions are impossible by construction for the same
// reason — one id, one entry — so their warnings are gone too.
class MediaTransports final {
  static int64_t steadyNowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
  }

 public:
  // AUDIO WINDOWS PREPARED AHEAD (audio-tail investigation, 2026-12-03). After
  // a stall the production pacer runs the missed 20 ms ticks back to back on
  // their scheduled times (rpc/JsonRpcServer.cpp, bounded catch-up), and a
  // host pause stops this worker too, so those ticks can all run before it
  // gets a turn. A tick that finds its window missing plays silence and the
  // window, arriving later, is discarded as expired: with 2 queued, every
  // stall over 40 ms cost 20+ ms of clip audio, anywhere in a clip.
  // 8 windows ride out a 160 ms stall. The bound is the decoder's 200 ms
  // audio HISTORY (MediaAudioWindows): a Pause drops the prepared windows and
  // Resume seeks back over them, so they must stay inside what the history
  // can replay. No latency: a window is stamped with the tick it is FOR.
  static constexpr std::size_t kAudioQueueWindows = 8;
  // THE PREPARED WINDOWS MUST STAY INSIDE THE DECODER'S REPLAY HISTORY. A
  // Pause drops the queue; Resume seeks the decoder back to where the heard
  // audio stopped, and that seek must land inside MediaAudioWindows' history.
  //  - READ-AHEAD. At the press the next slot is H (the slot after the last
  //    window emitted). With N windows queued the worker's polls targeted at
  //    most H + (N - 1) x 20 ms, and the decoder's cursor sits one window past
  //    its last target: at most H + N x 20 ms (160 ms at N = 8).
  //  - BACK-STEP. How far before H the resume can seek. Zero BY CONSTRUCTION:
  //    the worker moves the clock by exactly the grid span between H and the
  //    first slot not yet taken (PAUSE / RESUME in the worker), so the first
  //    resumed window begins at H's media position. (Before 2026-12-03 the
  //    shift used the worker's own pause/resume instants and the first slot
  //    could map up to one window before H — and up to 19 ms after it, which
  //    was the main-branch TSan failure.)
  //  - MARGIN. One more window, so neither term can be off by one unnoticed.
  // N x 20 + 0 + 20 = 180 <= 200 = kMediaAudioHistoryMs. Raising N past 9 (or
  // shrinking the history) fails here instead of opening a hole at every
  // pause; a back-step that stops being zero must be added here too.
  static constexpr int64_t kResumeBackStepMs = 0;
  static_assert(static_cast<int64_t>(kAudioQueueWindows) * modules::kMediaAudioWindowMs + kResumeBackStepMs +
                        modules::kMediaAudioWindowMs <=
                    modules::kMediaAudioHistoryMs,
                "the prepared-ahead audio queue (plus the resume back-step and one window of margin) must fit "
                "inside MediaAudioWindows' replay history");

  using DecoderFactory = std::function<std::unique_ptr<modules::IMediaDecoder>()>;

  struct Entry {
    // Guarded by `mutex`, all of it. The worker builds the decoder layer from
    // `desired` + `state`; apply()/operatorAction() are the only writers of
    // `desired`, `state`, `restartRequested` and `resumeRequested`.
    MediaTransportDesired desired;
    MediaTransportState state = MediaTransportState::Cued;
    bool restartRequested = false;  // worker: a NEW decoder instance at 0, behind the held frame
    bool resumeRequested = false;   // worker: cued -> live: dropQueued + audio on + clock resume
    // The worker has seen the decoder's mediaAudioReady() true (right after primeMediaAudio) and keeps it
    // true until a new decoder instance (restartRequested). Read via firstAudioReady() by the render tick.
    bool audioReady = false;
    std::mutex mutex;
    std::condition_variable changed;
    bool wake = false;
    // Set by the worker when it freezes the decoder clock for a pause that
    // follows playback; cleared once it has resumed that clock and re-timed
    // the prepared frames by the same paused duration (frozenAtMs -> resume).
    bool clockFrozen = false;
    int64_t frozenAtMs = 0;
    // Set by an operator Pause of an AUDIBLE clip: the audio grid slot after
    // the last window emitted, i.e. where the heard audio stopped. The worker
    // resumes the clock from it (see PAUSE / RESUME in the worker); -1 = none.
    int64_t pauseHeardThroughMs = -1;
    modules::MediaVideoPresentation video;
    std::deque<modules::AudioFrame> audio;
    int64_t audioNextTime = 0;
    bool audioEverProduced = false;
    uint64_t audioMissingWindows = 0;
    std::vector<std::string> warnings;
    // Published by the worker for snapshot(); -1 when the decoder cannot say
    // — which is what they START as, because a transport that has not yet run
    // a worker iteration has measured nothing and must not report 0.
    int64_t durationMs = -1, positionMs = -1;
    // #1577: the clip's audio status from the decoder (Unknown when it cannot say).
    modules::MediaAudioStatus audioStatus = modules::MediaAudioStatus::Unknown;
    // #1590: how the decoder is decoding the picture (Unknown when it cannot say).
    modules::MediaVideoDecode videoDecode = modules::MediaVideoDecode::Unknown;
    std::string videoDecodeReason;
    // #701 frame-delivery trace, published in mediaSources[]. Written under
    // `mutex` at the two seams a stall can hide behind: the worker's push of a
    // decoded frame, and the render tick's selection of the frame due now.
    // Together with Program's own delivery counters they say whether a frozen
    // clip was a decoder that stopped producing or a presentation that stopped
    // advancing. Ages are steady-clock nanoseconds; -1 means "never".
    int64_t decodedVideoFrames = 0;
    int64_t lastDecodedAtNs = -1;
    int64_t presentedVideoFrames = 0;   // distinct frames that went on air
    int64_t lastPresentedFrameId = 0;
    int64_t lastPresentedAtNs = -1;     // when the on-air frame last CHANGED
    int64_t decoderRestarts = 0;        // factory_() calls after the first
    std::atomic<bool> stop{false}, finished{false}, wantsVideo{false}, wantsAudio{false};
    std::thread thread;
  };

  // Bus membership changes: `added == false` means the entry was retired.
  struct Change { std::string sourceId; bool added = false; std::shared_ptr<Entry> entry; };
  struct Status {
    std::string sourceId, assetId;
    MediaTransportState state = MediaTransportState::Cued;
    bool loop = false, onProgram = false, onPreview = false;
    int64_t positionMs = 0, durationMs = 0;
    // #701 trace (see Entry). Ages are milliseconds at snapshot time; -1 = never.
    int64_t decodedVideoFrames = 0, lastDecodedAgeMs = -1;
    int64_t presentedVideoFrames = 0, lastPresentedAgeMs = -1;
    int64_t videoQueued = 0, decoderRestarts = 0;
    modules::MediaAudioStatus audioStatus = modules::MediaAudioStatus::Unknown;  // #1577
    modules::MediaVideoDecode videoDecode = modules::MediaVideoDecode::Unknown;  // #1590
    std::string videoDecodeReason;
  };

  // TEST SEAM. The millisecond clock every decoder worker reads its `nowMs`
  // from (the Ended windows, the decoder clock, audio demand). Production
  // leaves it unset: steady_clock. A test sets it BEFORE the first apply() so
  // it can cross a multi-second window losslessly instead of sleeping through
  // it on the wall clock. Thread creation orders this write before any read.
  void setWorkerClockForTesting(std::function<int64_t()> nowMs) { workerClockForTesting_ = std::move(nowMs); }

  // #1670. The Program canvas, handed to every decoder in its request: a clip
  // on the software (FFmpeg) path decodes at its own size capped at it
  // (modules/MediaSoftwareDecodeSize.h). MediaCore sets it at construction and
  // on every set-output-profile; a running clip picks it up at its next open.
  void setDecodeCanvas(int width, int height) {
    decodeCanvasWidth_.store(width > 0 ? width : 0, std::memory_order_relaxed);
    decodeCanvasHeight_.store(height > 0 ? height : 0, std::memory_order_relaxed);
  }

  explicit MediaTransports(DecoderFactory factory, std::shared_ptr<modules::CpuSourcePreparation> preparation = {})
      : factory_(std::move(factory)), preparation_(std::move(preparation)), manager_([this] { manage(); }) {}
  ~MediaTransports() {
    { std::lock_guard<std::mutex> lock(mutex_); stopped_ = true; }
    changed_.notify_all();
    manager_.join();
  }

  // Command-time desired set (Program + Preview). Applies decideMediaTransport
  // per source id, starts/stops workers (never opens a decoder inline) and
  // returns the bus membership changes for the caller to add to / remove from
  // the source bus.
  std::vector<Change> apply(const std::vector<MediaTransportDesired>& desired, int64_t nowNs) {
    // The caller's command instant (steady_clock nanoseconds). It is what the
    // release grace below is measured against, and it is deliberately the
    // CALLER's clock rather than one read in here, so the grace is measured on
    // the same timeline as collectExpiredReleases()'s render-tick sweep.
    std::vector<Change> changes;
    std::vector<std::pair<std::string, std::shared_ptr<Entry>>> starting;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      std::map<std::string, MediaTransportDesired> current;
      for (const auto& row : desired) {
        if (row.sourceId.empty() || row.path.empty()) continue;
        current.emplace(row.sourceId, row);  // one id, one entry: the first row wins
      }
      warnings_.clear();
      // Every id either side of the transition, in one ordered pass.
      std::set<std::string> ids;
      for (const auto& [id, row] : previousDesired_) ids.insert(id);
      for (const auto& [id, row] : current) ids.insert(id);
      for (const auto& id : ids) {
        const auto previousIt = previousDesired_.find(id);
        const auto currentIt = current.find(id);
        const std::optional<MediaTransportDesired> previous =
            previousIt == previousDesired_.end() ? std::nullopt : std::optional<MediaTransportDesired>(previousIt->second);
        const std::optional<MediaTransportDesired> curr =
            currentIt == current.end() ? std::nullopt : std::optional<MediaTransportDesired>(currentIt->second);
        const auto found = entries_.find(id);
        MediaTransportState state = MediaTransportState::Cued;
        if (found != entries_.end()) {
          std::lock_guard<std::mutex> entryLock(found->second->mutex);
          state = found->second->state;
        }
        // Still (or again) desired: it is not going anywhere, so cancel any
        // release grace it was sitting in and give it its audio back if it was
        // rolling. Everything else about it was left untouched while it waited.
        if (curr && releasePendingNs_.erase(id) > 0 && found != entries_.end()) {
          found->second->wantsAudio.store(state == MediaTransportState::Live);
        }
        const auto decision = decideMediaTransport(previous, curr, state);
        switch (decision.action) {
          case MediaTransportAction::None:
            if (!curr) break;
            if (found != entries_.end()) {
              std::lock_guard<std::mutex> entryLock(found->second->mutex);
              found->second->desired = *curr;  // bus flags may have changed
              break;
            }
            // Still desired, unchanged, and yet NOT RUNNING: the cap refused it
            // or its worker failed to start. The transition table cannot see
            // that (it only compares desired rows), so a plain `None` would
            // strand the source forever AND lose its refusal warning on the
            // next apply, since warnings_ is rebuilt every pass. Treat it as a
            // fresh open: it re-pushes the refusal while the cap still bites,
            // and opens the moment a decoder frees. This is what the ported
            // manage() loop did implicitly by re-deriving the desired set every
            // 2 ms.
            {
              const auto reopen = decideMediaTransport(std::nullopt, curr, MediaTransportState::Cued);
              openLocked(id, *curr, reopen.next, starting, changes);
            }
            break;
          case MediaTransportAction::OpenLive:
          case MediaTransportAction::OpenCued:
            if (curr) openLocked(id, *curr, decision.next, starting, changes);
            break;
          case MediaTransportAction::Resume:
            if (found != entries_.end() && curr) {
              {
                std::lock_guard<std::mutex> entryLock(found->second->mutex);
                found->second->desired = *curr;
                found->second->state = MediaTransportState::Live;
                found->second->resumeRequested = true;
                found->second->wake = true;
              }
              found->second->wantsAudio.store(true);
              found->second->changed.notify_all();
            }
            break;
          case MediaTransportAction::RestartCued:
            if (found != entries_.end() && curr) {
              {
                std::lock_guard<std::mutex> entryLock(found->second->mutex);
                found->second->desired = *curr;
                found->second->state = MediaTransportState::Cued;
                found->second->restartRequested = true;
                found->second->audioReady = false;
                // #1413: the held frame is the earlier decoder's. Marked HERE, under
                // the same lock as restartRequested, so firstPictureReady() can never
                // read it as ready between this apply and the worker's restart.
                found->second->video.markStale();
                found->second->audio.clear();
                found->second->wake = true;
              }
              found->second->wantsAudio.store(false);
              found->second->changed.notify_all();
            }
            break;
          case MediaTransportAction::Reopen:
            // The path (or the loop mode) changed: the held picture belongs to
            // a different file, so nothing survives. Retire, then open fresh
            // under the same id — two Change rows, remove before add.
            if (found != entries_.end()) {
              auto retiring = found->second;
              entries_.erase(found);
              retireLocked(retiring);
              changes.push_back({id, false, retiring});
            }
            if (curr) openLocked(id, *curr, decision.next, starting, changes);
            break;
          case MediaTransportAction::Pause:
          case MediaTransportAction::Play:
            if (found != entries_.end()) {
              {
                std::lock_guard<std::mutex> entryLock(found->second->mutex);
                if (curr) found->second->desired = *curr;
                found->second->state = decision.next;
                found->second->wake = true;
              }
              found->second->wantsAudio.store(decision.next == MediaTransportState::Live);
              found->second->changed.notify_all();
            }
            break;
          case MediaTransportAction::Release:
            // RELEASE HAS A SHORT GRACE, and it is load-bearing for the
            // headline promise. `applyPreviewScene` is reached from the
            // shell's Take batch (load-scene-graph + set-preview-scene in ONE
            // sync) but ALSO from `syncZoomMediaSpine`, a separate REPEATING
            // channel — CLAUDE.md documents that exact interleave for the take
            // record. One spine tick carrying the post-swap Preview while
            // Program still holds the outgoing scene leaves a CUED clip absent
            // from both desired sets for that single tick; retiring on the
            // spot destroys the warm decoder the Take is about to claim and
            // cold-starts the clip into the warming slate. Slice 3b removed
            // the cue hand-off that used to be the second chance, so this IS
            // the second chance. A source really gone is still released — just
            // one beat later, by a subsequent apply() or by the render tick's
            // collectExpiredReleases() sweep.
            //
            // It goes SILENT immediately. A clip genuinely cut off Program
            // must not keep feeding the mix for the length of the grace; the
            // re-claim turns its audio back on (above, and via Resume/Play).
            if (found != entries_.end()) {
              // PRESENCE, never a zero sentinel: `nowNs` is the caller's clock
              // and a caller that passes 0 is legitimate (every unit test does).
              auto since = releasePendingNs_.find(id);
              if (since == releasePendingNs_.end()) {
                since = releasePendingNs_.emplace(id, nowNs).first;
                found->second->wantsAudio.store(false);
                std::lock_guard<std::mutex> entryLock(found->second->mutex);
                // LATENT, and named so it is not rediscovered as a defect: a
                // re-claim INSIDE the grace resumes against an audio queue
                // this clear emptied, so the first window or two after the
                // re-claim come from the decoder rather than from what was
                // already prepared. Unreachable today — the interleave this
                // grace exists for moves a CUED clip, which has no audio, and
                // Program and Preview routes are separate stored vectors — and
                // it only becomes real if a clip can leave and re-enter Program
                // inside 750 ms.
                found->second->audio.clear();
                found->second->wake = true;
              }
              if (nowNs - since->second < kReleaseGraceMs * 1000000) {
                // Carry the row forward so `previousDesired_` still holds it:
                // the re-claim is then an ordinary transition against the row
                // it actually had, not a cold `!previous` open onto an entry
                // that already exists.
                current.emplace(id, previousIt->second);
                found->second->changed.notify_all();
                break;
              }
              releasePendingNs_.erase(since);
              auto retiring = found->second;
              entries_.erase(found);
              retireLocked(retiring);
              changes.push_back({id, false, retiring});
            }
            audioNextTime_.erase(id);
            break;
        }
      }
      previousDesired_ = std::move(current);
    }
    // Threads start outside the lock, exactly as manage() used to do it.
    for (auto& [id, entry] : starting) {
      try {
        entry->thread = std::thread([this, entry] { run(entry); });
      } catch (const std::exception& error) {
        std::lock_guard<std::mutex> lock(mutex_);
        entries_.erase(id);
        warnings_.push_back(std::string("Media worker could not start: ") + error.what());
        for (auto it = changes.begin(); it != changes.end();) {
          if (it->added && it->sourceId == id) it = changes.erase(it); else ++it;
        }
      }
    }
    changed_.notify_all();
    return changes;
  }

  // Render-tick sweep (cheap: a usually-empty map under the owner lock).
  // apply() only runs at COMMAND time, so without this a source that left both
  // buses and is never mentioned again would hold its decoder — and its bus
  // entry — until some unrelated command happened to arrive. Returns the bus
  // removals for the caller, exactly like apply().
  std::vector<Change> collectExpiredReleases(int64_t nowNs) {
    std::vector<Change> changes;
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = releasePendingNs_.begin(); it != releasePendingNs_.end();) {
      if (nowNs - it->second < kReleaseGraceMs * 1000000) { ++it; continue; }
      const auto id = it->first;
      it = releasePendingNs_.erase(it);
      const auto found = entries_.find(id);
      if (found == entries_.end()) continue;
      auto retiring = found->second;
      entries_.erase(found);
      retireLocked(retiring);
      audioNextTime_.erase(id);
      // The row was carried forward through the grace so a re-claim would be
      // an ordinary transition; now that it really is gone, forget it, or the
      // next apply() would re-open a grace for an entry that no longer exists.
      previousDesired_.erase(id);
      changes.push_back({id, false, retiring});
    }
    if (!changes.empty()) changed_.notify_all();
    return changes;
  }

  // Operator pause/play on `media:<assetId>`; false + reason when refused.
  bool operatorAction(const std::string& assetId, MediaOperatorAction action, std::string& reason) {
    std::lock_guard<std::mutex> lock(mutex_);
    // ONE ASSET CAN BE TWO SOURCES: a clip routed as `media:<id>` and the same
    // file behind a scene as `background:<id>`. The operator transport names
    // the ROUTE, so resolve it explicitly — `background:` sorts first in the
    // map, and taking the first match refused every pause as "it is a loop"
    // while the pausable copy was never consulted. Order: the exact
    // `media:<assetId>` source, else the first non-loop source for the asset,
    // else the first match at all (so the refusal still carries a real reason).
    std::shared_ptr<Entry> target;
    bool targetIsLoop = true;
    for (const auto& [id, entry] : entries_) {
      MediaTransportDesired desired;
      { std::lock_guard<std::mutex> entryLock(entry->mutex); desired = entry->desired; }
      if (desired.assetId != assetId) continue;
      if (desired.sourceId == "media:" + assetId) { target = entry; break; }
      if (!target || (targetIsLoop && !desired.loop)) { target = entry; targetIsLoop = desired.loop; }
    }
    if (target) {
      const auto& entry = target;
      MediaTransportDesired desired;
      MediaTransportState state;
      { std::lock_guard<std::mutex> entryLock(entry->mutex); desired = entry->desired; state = entry->state; }
      const auto decision = decideMediaOperator(desired, state, action, reason);
      if (!decision) return false;
      {
        std::lock_guard<std::mutex> entryLock(entry->mutex);
        entry->state = decision->next;
        // Ended -> Play is OpenLive on an entry that already exists: a new
        // decoder instance from 0, which is exactly what restartRequested is.
        if (decision->action == MediaTransportAction::OpenLive) {
          entry->restartRequested = true; entry->audioReady = false; entry->video.markStale();  // #1413
        }
        // popAudio() updates audioNextTime under this same lock, so it is the
        // slot after the last window emitted: where the heard audio stopped.
        // Only while the clock is RUNNING: a Pause that follows a Play the
        // worker has not yet acted on finds the clock still frozen, nothing
        // heard since the first Pause, and must keep that first stop point —
        // recording the later slot would skip the gap between the presses.
        if (decision->action == MediaTransportAction::Pause && !entry->clockFrozen)
          entry->pauseHeardThroughMs = entry->wantsAudio.load() && entry->audioEverProduced ? entry->audioNextTime : -1;
        if (decision->next != MediaTransportState::Live) entry->audio.clear();
        entry->wake = true;
      }
      entry->wantsAudio.store(decision->next == MediaTransportState::Live);
      entry->changed.notify_all();
      return true;
    }
    reason = "No media transport is running for asset " + assetId + ".";
    return false;
  }

  // Render tick (under coreMutex, cheap): the frame due at ts for one entry,
  // or the held frame. PAUSE HOLDS THE ON-AIR FRAME (T1.2) — a paused (or
  // cued, or ended) entry never advances the presentation, and neither does a
  // resumed one until its worker has re-timed the frames prepared before the
  // pause (clockFrozen).
  static std::optional<modules::VideoFrame> selectVideo(Entry& entry, int64_t timestamp100ns) {
    std::lock_guard<std::mutex> lock(entry.mutex);
    const bool hold = entry.state != MediaTransportState::Live || entry.clockFrozen;
    const auto& selected = hold ? entry.video.hold() : entry.video.select(timestamp100ns);
    entry.wake = true;
    entry.changed.notify_all();
    if (!selected.hasContent()) return std::nullopt;  // a GPU-only media frame is content (N4)
    if (selected.frameId != entry.lastPresentedFrameId) {
      entry.lastPresentedFrameId = selected.frameId;
      entry.presentedVideoFrames += 1;
      entry.lastPresentedAtNs = steadyNowNs();
    }
    auto frame = selected;
    frame.timestampMs = timestamp100ns / 10000;
    // THE OWNER NAMES THE SOURCE, NOT THE DECODER. The decoder stamps
    // participantId from the layer it was handed, which is normally the same
    // string — but the owner is the authority on which bus source this is, and
    // the compositor looks a media layer up by exactly that id.
    frame.participantId = entry.desired.sourceId;
    return frame;
  }

  // Audio worker (under coreMutex, cheap): one 20 ms window per LIVE entry
  // that is due.
  std::vector<modules::AudioFrame> popAudio(int64_t nowMs) {
    std::vector<modules::AudioFrame> result;
    std::lock_guard<std::mutex> lock(mutex_);
    lastDemandMs_ = nowMs;  // the grid a new source joins at admission (#1404)
    for (auto it = audioNextTime_.begin(); it != audioNextTime_.end();) {
      if (!entries_.count(it->first)) it = audioNextTime_.erase(it); else ++it;
    }
    // Every entry keeps a demand clock, wanted or not. Dropping a paused
    // entry's clock and re-anchoring it on resume left `entry.audioNextTime`
    // stale, so the worker stamped its first resumed window at an old target
    // and this loop then discarded it as expired.
    for (const auto& [id, entryPtr] : entries_) {
      auto [clock, inserted] = audioNextTime_.try_emplace(id, nowMs);
      const auto skippedBefore = clock->second.skipped();
      const auto due = clock->second.takeDue(nowMs);
      if (!due) continue;
      const auto target = *due;
      auto& entry = *entryPtr;
      std::lock_guard<std::mutex> entryLock(entry.mutex);
      if (clock->second.skipped() != skippedBefore &&
          (skippedBefore == 0 || clock->second.skipped() / 100 != skippedBefore / 100))
        ::corevideo::core::nativeLogf("[media-playback] audio_windows_expired=%llu source=%s demand_ms=%lld target_ms=%lld\n",
            static_cast<unsigned long long>(clock->second.skipped()), entry.desired.assetId.c_str(),
            static_cast<long long>(nowMs), static_cast<long long>(target));
      entry.wake = true;
      entry.changed.notify_all();
      // No PCM, not even silence, while this clip is not rolling (or while
      // nothing wants its audio) — but the clock still advances, above.
      if (!entryPtr->wantsAudio.load() || entry.state != MediaTransportState::Live || entry.clockFrozen) {
        entry.audioNextTime = clock->second.nextTimeMs();
        continue;
      }
      while (!entry.audio.empty() && entry.audio.front().timestampMs < target) entry.audio.pop_front();
      if (!entry.audio.empty() && entry.audio.front().timestampMs == target) {
        result.push_back(std::move(entry.audio.front())); entry.audio.pop_front();
      } else {
        if (!entry.audioEverProduced) { entry.audioNextTime = clock->second.nextTimeMs(); continue; }
        if (entry.audioMissingWindows++ % 100 == 0)
          ::corevideo::core::nativeLogf("[media-playback] audio_missing_windows=%llu source=%s target_ms=%lld queued=%zu front_ms=%lld\n",
              static_cast<unsigned long long>(entry.audioMissingWindows), entry.desired.assetId.c_str(),
              static_cast<long long>(target), entry.audio.size(),
              static_cast<long long>(entry.audio.empty() ? -1 : entry.audio.front().timestampMs));
        modules::AudioFrame silence;
        silence.participantId = entry.desired.sourceId;
        silence.sampleRate = 48000; silence.channels = 2; silence.sampleCount = 960; silence.pcm.resize(1920, 0.f);
        result.push_back(std::move(silence));
      }
      entry.audioNextTime = clock->second.nextTimeMs();
      result.back().timestampMs = nowMs;
    }
    changed_.notify_all();
    return result;
  }

  // True when the source's worker has seen its first audio ready, or when the id is unknown (nothing to wait
  // for). Safe from any thread; cheap (two short locks, like snapshot()).
  bool firstAudioReady(const std::string& sourceId) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = entries_.find(sourceId);
    if (found == entries_.end()) return true;
    std::lock_guard<std::mutex> entryLock(found->second->mutex);
    return found->second->audioReady;
  }

  // Lossless cold cut Task 7: true when the source's video presentation has a SELECTED picture with
  // content (the one a bus shows: on air, or the cued poster a render tick took), so a Take to it needs no
  // hold for its picture. A picture only prepared in the queue does not count: the Cued->Live resume drops
  // the queue (dropQueued keeps only the selected picture). False for an unknown id. Same lock order as
  // firstAudioReady (mutex_, then entry).
  bool firstPictureReady(const std::string& sourceId) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = entries_.find(sourceId);
    if (found == entries_.end()) return false;
    std::lock_guard<std::mutex> entryLock(found->second->mutex);
    // #1413: a frame held over from an earlier decoder instance (RestartCued) is not ready: the Resume
    // keeps the selected picture, so a stale one would go on air as the clip's "first" frame.
    return found->second->video.hasFreshPicture();
  }

  // True when a transport entry exists for the source (any state). A Take uses it so a bed with no
  // transport yet is armed: firstAudioReady treats an unknown id as ready (nothing to wait for).
  bool hasSource(const std::string& sourceId) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.find(sourceId) != entries_.end();
  }

  std::vector<std::string> warnings() const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto result = warnings_;
    for (const auto& [id, entry] : entries_) {
      std::lock_guard<std::mutex> entryLock(entry->mutex);
      result.insert(result.end(), entry->warnings.begin(), entry->warnings.end());
    }
    return result;
  }

  std::vector<Status> snapshot() const {
    std::vector<Status> result;
    std::lock_guard<std::mutex> lock(mutex_);
    result.reserve(entries_.size());
    for (const auto& [id, entry] : entries_) {
      // A SOURCE INSIDE ITS RELEASE GRACE IS ON NEITHER BUS, AND MUST SAY SO.
      // `Entry::desired` deliberately keeps its pre-release flags — the
      // re-claim transition is computed against exactly that row — but those
      // flags are ALSO what `mediaSources[]` publishes, so without this a clip
      // that left Program kept reporting `onProgram: true` for the whole
      // grace. The shell reads more than `state`:
      // MediaBinPlaybackProjection gates its whole selection rewrite on
      // `OnProgram: true`, so one to three 250 ms polls landing inside the
      // grace re-set `SelectedMediaAssetPlaying` after the Take had cleared
      // it — and STICKILY, because once the row finally goes the projection
      // stops rewriting at all. The operator's toggle then read "Pause
      // Program" for an off-air clip and the gesture was refused by the core.
      // Same family as the T1.3 rollback defect in CLAUDE.md.
      //
      // The row is ZEROED rather than omitted: the transport genuinely still
      // exists (a warm, re-claimable decoder), and a node that vanishes and
      // reappears on a re-claim is the multiviewer mistake again. Both bus
      // flags false alongside `state: "live"` is self-consistent — not on air,
      // still rolling — and the shell already treats a non-Program row as
      // "leave the selection alone".
      //
      // This is a READ-SIDE projection only. It cannot reach
      // `decideMediaTransport`, which reads `Entry::desired`.
      const bool inGrace = releasePendingNs_.count(id) > 0;
      std::lock_guard<std::mutex> entryLock(entry->mutex);
      Status row{id, entry->desired.assetId, entry->state, entry->desired.loop,
                 inGrace ? false : entry->desired.onProgram,
                 inGrace ? false : entry->desired.onPreview,
                 entry->positionMs, entry->durationMs};
      const int64_t nowNs = steadyNowNs();
      row.decodedVideoFrames = entry->decodedVideoFrames;
      row.lastDecodedAgeMs = entry->lastDecodedAtNs < 0 ? -1 : (nowNs - entry->lastDecodedAtNs) / 1000000;
      row.presentedVideoFrames = entry->presentedVideoFrames;
      row.lastPresentedAgeMs = entry->lastPresentedAtNs < 0 ? -1 : (nowNs - entry->lastPresentedAtNs) / 1000000;
      row.videoQueued = static_cast<int64_t>(entry->video.queued());
      row.decoderRestarts = entry->decoderRestarts;
      row.audioStatus = entry->audioStatus;
      row.videoDecode = entry->videoDecode;
      row.videoDecodeReason = entry->videoDecodeReason;
      result.push_back(std::move(row));
    }
    return result;
  }

  // The one clip this entry's decoder is handed. Play state == (state == Live),
  // NEVER a render plan. Caller holds `e.mutex`.
  modules::MediaDecodeRequest decoderRequestOf(const Entry& e) const {
    modules::MediaDecodeRequest request;
    request.canvasWidth = decodeCanvasWidth_.load(std::memory_order_relaxed);
    request.canvasHeight = decodeCanvasHeight_.load(std::memory_order_relaxed);
    request.kind = e.desired.sourceId.rfind("background:", 0) == 0 ? "media-background" : "media-video";
    request.sourceId = e.desired.sourceId;
    request.assetId = e.desired.assetId;
    request.assetPath = e.desired.path;
    request.assetKind = e.desired.kind;
    request.loop = e.desired.loop;
    // ENDED IS STILL "PLAYING" TO THE DECODER, deliberately. Ended means the
    // MEDIA ran out, not that an operator stopped it: the decoder must stay in
    // its playing mode (holding its last picture at EOS) rather than fall into
    // the paused/poster branch, and the worker must keep polling it so that a
    // decoder which was merely stalled — an FFmpeg resume, a NAS hiccup — can
    // hand back a new frame and bring the transport back to Live on its own.
    // The picture is held and the audio silenced by `state`, in selectVideo()
    // and popAudio(), not here.
    //
    // THE PRICE, stated: an Ended clip's worker no longer idles in the holding
    // branch — it runs its 20 ms loop and polls the decoder for as long as the
    // transport exists. For a decoder at EOS that poll re-serves the held
    // frame (a shared_ptr copy, deduped away by MediaVideoPresentation::push),
    // so it is cheap; it is bought deliberately, because a worker that stops
    // reading can never see the new frame that proves the stall is over, and
    // in-place recovery is the whole point.
    request.playing =
        e.state == MediaTransportState::Live || e.state == MediaTransportState::Ended;
    return request;
  }

 private:
  static constexpr std::size_t kMaxDecoders = 16;
  // ENDED IS TAKEN FROM THE DECODER (IMediaVideoPrefetch::mediaEnded). This
  // window is only a BACKSTOP for a decoder that cannot say, and it is
  // deliberately far longer than anything a healthy clip can hit. It used to
  // be 500 ms, which is shorter than a cold Media Foundation open (95-250 ms)
  // plus an FFmpeg process spawn, shorter than one rung of the FFmpeg
  // resume ladder (250 ms / 500 ms / 1 s / 2 s over 5 attempts, ~3.75 s in
  // total), and shorter than an ordinary hiccup on a loaded box — and the
  // presentation queue is only 3 deep (~50 ms at 60 fps), so `queued() == 0`
  // is the ordinary state of a HEALTHY clip and the guard reduced to "no new
  // frame for 500 ms". On air that froze and silenced a Program clip whose
  // only recovery gesture restarts it from 0.
  static constexpr int64_t kEndedBackstopNoNewFrameMs = 6000;
  // #1214. A decoder reports EOS when its READER runs out, which is while the
  // owner still holds up to three prepared frames not yet due and up to
  // kAudioQueueWindows audio windows (plus whatever the decoder buffered
  // ahead). Ended holds the picture and silences the clip, so it waits for
  // those to play out. This cap bounds the AUDIO half for a decoder that says
  // "ended" yet never stops handing back audio (measured from the video's
  // EOS), AND for an audio reader that stops producing without reporting its
  // end (measured from its last window: audio a decoder says has not ended
  // may legitimately outlast the picture by seconds, #1323). It counts
  // PLAYING time only: a pause shifts its origin by the paused duration
  // (pause is a clock state).
  static constexpr int64_t kEndedAudioDrainCapMs = 500;
  // How long a source absent from BOTH desired sets is kept before its decoder
  // is retired. See the Release case in apply() for why this is not zero.
  static constexpr int64_t kReleaseGraceMs = 750;

  // Caller holds mutex_.
  void openLocked(const std::string& id, const MediaTransportDesired& desired, MediaTransportState next,
                  std::vector<std::pair<std::string, std::shared_ptr<Entry>>>& starting,
                  std::vector<Change>& changes) {
    if (entries_.size() + retired_.size() >= kMaxDecoders) {
      warnings_.push_back("Media decoder capacity reached (16 active/retiring assets); not starting " + id + ".");
      // #473. A refusal here looks EXACTLY like a broken decoder from the
      // outside: no frames, a slate, and (before this) not one line in
      // media-core.log. Rate-limited per source so a busy show cannot flood
      // the log with the same refusal every command.
      if (capWarningsLogged_.insert(id).second) {
        ::corevideo::core::nativeLogf(
            "[media-decoder] capacity reached (16 active/retiring); refusing %s\n", id.c_str());
      }
      return;
    }
    auto entry = std::make_shared<Entry>();
    entry->desired = desired;
    entry->state = next;
    auto known = audioNextTime_.find(id);
    // A NEW SOURCE JOINS THE RUNNING AUDIO GRID AT ADMISSION (#1404). The audio worker ticks on one
    // fixed 20 ms deadline grid and every demand clock is anchored on a tick of it. A source the pacer
    // had never seen used to get its clock only from the first popAudio() tick after the cut, up to
    // 20 ms later, while the decoder worker starts at once: rolling first, it found no grid, started
    // the clip clock at the cut instant, off the grid, and 0-19 ms of the clip's first audio were never
    // heard, plus a window decoded for target 0 that the first tick discarded. Its clock is now created
    // here on the next tick of the grid, so the first roll (#1322, in run()) always has a slot to start
    // on. With no pacer running yet (lastDemandMs_ 0) the old path stands: the first tick creates it.
    if (known == audioNextTime_.end() && lastDemandMs_ > 0)
      known = audioNextTime_.emplace(id, modules::MediaAudioDemandClock(lastDemandMs_ + 20)).first;
    if (known != audioNextTime_.end()) entry->audioNextTime = known->second.nextTimeMs();
    entry->wantsVideo.store(true);
    entry->wantsAudio.store(next == MediaTransportState::Live);
    entries_.emplace(id, entry);
    starting.emplace_back(id, entry);
    changes.push_back({id, true, entry});
  }

  // Caller holds mutex_. The entry is already out of entries_.
  void retireLocked(const std::shared_ptr<Entry>& entry) {
    entry->stop.store(true);
    { std::lock_guard<std::mutex> entryLock(entry->mutex); entry->wake = true; }
    entry->changed.notify_all();
    retired_.push_back(entry);
  }

  void run(const std::shared_ptr<Entry>& entry) {
    try {
      // Factory, reader opens and decoder destruction all occur on this COM
      // owner. MF uses async callbacks, so polls never wait for ReadSample.
      auto decoder = factory_();
      if (!decoder) throw std::runtime_error("Media decoder unavailable.");
      std::string sourceId;
      { std::lock_guard<std::mutex> lock(entry->mutex); sourceId = entry->desired.sourceId; }
      modules::CpuVideoArrival arrival(std::move(sourceId), preparation_);
      auto* prefetchDecoder = dynamic_cast<modules::IMediaVideoPrefetch*>(decoder.get());
      const std::weak_ptr<Entry> weakEntry = entry;
      const auto attachWake = [&] {
        if (!prefetchDecoder) return;
        prefetchDecoder->setMediaWakeCallback([weakEntry] {
          if (const auto owner = weakEntry.lock()) {
            { std::lock_guard<std::mutex> lock(owner->mutex); owner->wake = true; }
            owner->changed.notify_all();
          }
        });
      };
      attachWake();
      bool haveSyncedPlaying = false, syncedPlaying = false, playedOnce = false;
      // A clip CANNOT reach Ended before it has ever produced a picture: until
      // then "no new frame" is an open that has not finished, never the end of
      // the media. `playedOnce` only says the transport was rolling, which is
      // true the instant it opens.
      bool everProducedFrame = false;
      int64_t lastFrameId = 0, lastNewFrameMs = 0;
      // When the decoder was first seen at EOS in this run of it (0 = not at EOS).
      int64_t decoderEndedSinceMs = 0;
      // When the decoder last handed back an audio window (0 = never). After
      // the video's EOS, audio a decoder says has NOT ended keeps the clip
      // Live for as long as windows keep coming (#1323).
      int64_t lastAudioWindowMs = 0;
      // Sticky for this run of the decoder at EOS: its audio was seen still
      // running after the video ended. Stays set when the audio then reports
      // its end, so the windows still queued (up to kAudioQueueWindows) play
      // out before the cap, measured from the last window, can fire.
      bool audioOutlastedVideo = false;
      while (!entry->stop.load()) {
        const int64_t nowMs = workerClockForTesting_ ? workerClockForTesting_()
            : std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        if (lastNewFrameMs == 0) lastNewFrameMs = nowMs;
        modules::MediaDecodeRequest request;
        bool restart = false, resume = false;
        {
          std::lock_guard<std::mutex> lock(entry->mutex);
          restart = std::exchange(entry->restartRequested, false);
          resume = std::exchange(entry->resumeRequested, false);
          request = decoderRequestOf(*entry);
        }
        if (restart) {
          // RestartCued: a NEW decoder instance at 0. video.current_ (the held
          // frame) survives; the queue was scheduled on the old clock and can
          // never come due on the new one.
          decoder = factory_();
          { std::lock_guard<std::mutex> lock(entry->mutex); entry->decoderRestarts += 1; }
          if (!decoder) throw std::runtime_error("Media decoder unavailable.");
          prefetchDecoder = dynamic_cast<modules::IMediaVideoPrefetch*>(decoder.get());
          attachWake();
          haveSyncedPlaying = false; playedOnce = false; everProducedFrame = false;
          lastFrameId = 0; lastNewFrameMs = nowMs; decoderEndedSinceMs = 0; lastAudioWindowMs = 0;
          audioOutlastedVideo = false;
          std::lock_guard<std::mutex> lock(entry->mutex);
          entry->video.dropQueued(); entry->clockFrozen = false; entry->audio.clear();
          entry->pauseHeardThroughMs = -1;
          entry->audioReady = false;
        }
        if (resume) {
          // Cued -> Live (#449 hand-off, now in-place): the poster frames were
          // scheduled on the paused epoch and can never come due on the
          // rolling one. The held poster stays on air while the decoder
          // refills.
          lastNewFrameMs = nowMs;
          std::lock_guard<std::mutex> lock(entry->mutex);
          entry->video.dropQueued(); entry->audio.clear();
        }
        bool playing = request.playing;
        // A RESUME RE-CHECKS THE STATE UNDER THE LOCK. The request was read
        // above; an operator Pause that lands between that read and this point
        // (Play then Pause before this worker resumed) leaves the clip paused
        // with its clock still frozen. Resuming here would unfreeze it for a
        // clip nobody is playing, and any audio poll below would carry
        // playing=true into the decoder's own clock. The stop point recorded
        // by the FIRST Pause stays the anchor; the next Play resumes from it.
        if (playing && haveSyncedPlaying && !syncedPlaying) {
          std::lock_guard<std::mutex> lock(entry->mutex);
          if (entry->clockFrozen && entry->state != MediaTransportState::Live &&
              entry->state != MediaTransportState::Ended) {
            playing = false;
            request.playing = false;
          }
        }
        // PAUSE / RESUME (T1.2). Every transition is carried to the decoder's
        // clock, and the prepared frames are re-timed by exactly the paused
        // duration the decoder's epoch moves by. One decoder throughout.
        //
        // THE PAUSED DURATION IS MEASURED ON THE AUDIO GRID when the clip was
        // audible (main-red 2026-12-03, native-stub-tsan). Audio leaves in
        // 20 ms windows on the pacer's fixed grid; it was last heard through
        // `pauseHeardThroughMs` (the slot after the last one emitted, taken at
        // the press) and resumes at the first slot not yet taken. Moving the
        // epoch by exactly that span maps the first resumed slot to the media
        // position where the heard audio stopped: no skip, no repeat. Shifting
        // by the worker's own pause/resume instants instead mapped it anywhere
        // from 20 ms before to 19 ms after that point, set by the phase of the
        // press and of the pause length on the grid (a 613 ms pause skipped
        // 7 ms; under TSan a worker that saw the Pause 1 ms late skipped 1 ms).
        // The picture moves by the same span, so A/V stay locked; what was on
        // air at the press is at most one window away from where it resumes.
        // The anchor is read and clockFrozen cleared under ONE lock, so
        // popAudio() cannot take that first slot (silently, as frozen) in
        // between and leave the anchor a window behind the grid.
        if (!haveSyncedPlaying || playing != syncedPlaying) {
          int64_t clockAtMs = nowMs;
          {
            std::lock_guard<std::mutex> lock(entry->mutex);
            if (playing && entry->clockFrozen) {
              int64_t pausedForMs = nowMs - entry->frozenAtMs;
              if (entry->pauseHeardThroughMs >= 0 && entry->audioNextTime >= entry->pauseHeardThroughMs)
                pausedForMs = entry->audioNextTime - entry->pauseHeardThroughMs;
              entry->pauseHeardThroughMs = -1;
              clockAtMs = entry->frozenAtMs + pausedForMs;
              entry->video.shift(pausedForMs * 10000);
              // The post-EOS drain cap counts playing time only: a clip paused
              // between its video EOS and its audio end otherwise ended on the
              // first iteration after a >= 500 ms pause and cut its audio tail.
              if (decoderEndedSinceMs != 0) decoderEndedSinceMs += pausedForMs;
              if (lastAudioWindowMs != 0) lastAudioWindowMs += pausedForMs;
              entry->clockFrozen = false;
            } else if (playing && !playedOnce && entry->audioNextTime > 0 &&
                       entry->audioNextTime >= nowMs - 20 && entry->audioNextTime <= nowMs + 40) {
              // Up to 40 ms ahead, not 20 (#1404): the next slot is at most 20 ms after the pacer's
              // latest tick, and `nowMs` was read at the top of this iteration, so it can trail that
              // tick (a tick that lands between the read and this check moves the slot on by 20).
              // At +20 such a straddle threw a fresh grid away and rolled the clip off it.
              // THE FIRST ROLL STARTS ON THE AUDIO GRID (#1322). Audio leaves in
              // 20 ms windows on the pacer's fixed grid and a clip's first
              // window is cut at (slot - epoch). An epoch at `nowMs` put the
              // clip's first 0-20 ms before the first slot it could fill, so
              // they were never heard. Starting the clock on the next slot not
              // yet taken makes that slot media sample 0; the picture moves by
              // the same (at most 20 ms) span, so A/V stay locked.
              clockAtMs = entry->audioNextTime;
            }
          }
          if (prefetchDecoder) prefetchDecoder->syncMediaClock(request, clockAtMs);
          std::lock_guard<std::mutex> lock(entry->mutex);
          if (!playing && playedOnce && !entry->clockFrozen) {
            entry->clockFrozen = true; entry->frozenAtMs = nowMs;
          }
          // THE ENDED WINDOW IS RE-ARMED ON EVERY PLAY/PAUSE TRANSITION. It
          // measures "the decoder has stopped producing", and a clip that was
          // deliberately not being read produced nothing for a reason that is
          // not the end of its media.
          lastNewFrameMs = nowMs;
          haveSyncedPlaying = true; syncedPlaying = playing;
        }
        if (playing) playedOnce = true;
        {
          std::lock_guard<std::mutex> lock(entry->mutex);
          entry->positionMs = prefetchDecoder ? prefetchDecoder->playbackPositionMs() : -1;
          entry->durationMs = prefetchDecoder ? prefetchDecoder->mediaDurationMs() : -1;
          entry->audioStatus = prefetchDecoder ? prefetchDecoder->mediaAudioStatus() : modules::MediaAudioStatus::Unknown;
          entry->videoDecode = prefetchDecoder ? prefetchDecoder->mediaVideoDecode() : modules::MediaVideoDecode::Unknown;
          entry->videoDecodeReason = prefetchDecoder ? prefetchDecoder->mediaVideoDecodeReason() : std::string{};
          if (preparation_) entry->video.refreshPrepared([&](modules::VideoFrame& frame) {
            arrival.refreshStopped(frame);
          });
        }
        // A paused clip that has rolled holds its on-air frame: prefetch
        // nothing (no video, no audio) until it resumes. A clip that has
        // never played (a cue poster) still decodes and holds one frame.
        bool holding;
        { std::lock_guard<std::mutex> lock(entry->mutex); holding = !playing && playedOnce && entry->video.hasFrame(); }
        if (holding) {
          // Held, so nothing is being read: keep the ended window anchored at
          // now. Without this a pause longer than kEndedAfterNoNewFrameMs made
          // the FIRST resumed iteration — before any frame could arrive — look
          // like the end of the clip, which froze and silenced it ON AIR and
          // made the next operator Play restart from 0.
          lastNewFrameMs = nowMs;
          std::unique_lock<std::mutex> lock(entry->mutex);
          entry->changed.wait_for(lock, std::chrono::milliseconds(20), [&] { return entry->stop.load() || entry->wake; });
          entry->wake = false;
          continue;
        }
        std::vector<modules::ScheduledMediaVideo> video;
        bool videoRoom;
        { std::lock_guard<std::mutex> lock(entry->mutex); videoRoom = entry->video.hasRoom(); }
        if (entry->wantsVideo.load() && videoRoom) {
          if (prefetchDecoder) {
            video = prefetchDecoder->prefetchMediaVideo(request, nowMs);
          } else {
            for (auto& frame : decoder->pollMediaFrames(request, nowMs)) video.push_back({std::move(frame), nowMs * 10000});
          }
        }
        // #1322. A cued clip primes its audio reader (opened at 0, first
        // windows buffered, nothing emitted) so the Take is heard from its
        // first sample. A paused clip that has rolled never gets here.
        // Readiness for firstAudioReady(). Only a cued, primable clip has anything to wait for: a decoder that
        // cannot report it (no prefetch interface), and a clip that is rolling or has rolled, are audio-ready
        // (picture-only rule, as before). mediaAudioReady() is confined to this thread (same as
        // primeMediaAudio); the result is published for other threads.
        // A scene background is silent on every decoder (pollMediaAudioFrames
        // emits nothing for media-background), so it never primes and has no
        // first audio to wait for: a cold cut to a new background waits for its
        // picture only instead of being held to the cap.
        bool audioReadyNow = true;
        if (prefetchDecoder && !playing && !playedOnce && request.kind == "media-video") {
          prefetchDecoder->primeMediaAudio(request);
          audioReadyNow = prefetchDecoder->mediaAudioReady();
        }
        if (audioReadyNow) {
          std::lock_guard<std::mutex> lock(entry->mutex);
          // A restart requested since this iteration read the request belongs to a decoder that does not
          // exist yet: this reading was of the old one, so do not publish it.
          if (!entry->restartRequested) entry->audioReady = true;
        }
        bool sawNewFrame = false;
        for (auto& sample : video) arrival.prepare(sample.frame);
        for (const auto& sample : video) {
          if (sample.frame.frameId == lastFrameId) continue;
          lastFrameId = sample.frame.frameId; lastNewFrameMs = nowMs;
          sawNewFrame = true; everProducedFrame = true;
        }
        bool audioRoom; int64_t audioTarget;
        { std::lock_guard<std::mutex> lock(entry->mutex);
          audioRoom = entry->audio.size() < kAudioQueueWindows; audioTarget = entry->audioNextTime + static_cast<int64_t>(entry->audio.size()) * 20;
        }
        // AN AUDIO BED ENDED BY THE BACKSTOP IS STILL POLLED (review round
        // 2026-11-22). A bed's only progress is its audio, so a stall past
        // kEndedBackstopNoNewFrameMs (a NAS hiccup, a loaded box, a consumer
        // that stopped pulling) ends it while its decoder has NOT reached EOS.
        // Ended stops wanting audio, and a bed never has a new frame to take
        // the recovery branch below, so before this it stayed Ended and silent
        // until an operator Play restarted it from 0. Polling such a bed's
        // audio lets delivered audio recover it exactly as a new picture
        // recovers a video clip. A decoder that reports EOS is not polled, and
        // a decoder with video (every MF/Windows decoder: mediaHasVideo()
        // defaults to true) never takes this path.
        const bool isAudioBed = prefetchDecoder && !prefetchDecoder->mediaHasVideo();
        bool stalledBed = false;
        if (isAudioBed && playing && !prefetchDecoder->mediaEnded()) {
          std::lock_guard<std::mutex> lock(entry->mutex);
          stalledBed = entry->state == MediaTransportState::Ended;
        }
        const bool audioPolled = playing && (entry->wantsAudio.load() || stalledBed) && audioRoom;
        auto audio = audioPolled ? decoder->pollMediaAudioFrames(request, audioTarget) : std::vector<modules::AudioFrame>{};
        // Asked for audio and got none. On its own that is NOT "the tail is
        // out": an asynchronous reader that is behind says Pending and the
        // poll comes back empty too. The Ended rule below also requires the
        // decoder to say its audio has ended (decoderAudioEnded).
        const bool decoderAudioDry = audioPolled && audio.empty();
        // AN AUDIO BED HAS ONE PICTURE FOR ITS WHOLE LIFE (N3). For a decoder
        // that knows the asset has no video, delivered audio is the progress
        // the no-new-frame backstop measures; otherwise a bed longer than the
        // backstop would be ended, and silenced, while it was still playing.
        if (!audio.empty() && isAudioBed) lastNewFrameMs = nowMs;
        auto warnings = decoder->warnings();
        // Read AFTER the poll that could have moved it: the decoder reaches
        // EOS inside prefetchMediaVideo/pollMediaFrames.
        const bool decoderEnded = prefetchDecoder && prefetchDecoder->mediaEnded();
        // THE AUDIO TAIL IS OUT ONLY WHEN THE DECODER SAYS SO (audio-tail
        // investigation, 2026-12-03). The video reader's EOS comes first —
        // up to three frames ahead of the screen — and the rule below used to
        // take one empty audio poll with nothing queued as the end of the
        // audio. A reader momentarily behind at the tail (Pending on a loaded
        // machine) then ENDED the clip and silenced everything it had not yet
        // decoded, where the same stall mid-clip is a brief underrun. Read
        // after the poll, like decoderEnded. Decoders that cannot say return
        // true and keep the old rule; kEndedAudioDrainCapMs still bounds a
        // decoder whose audio never ends.
        const bool decoderAudioEnded = prefetchDecoder && prefetchDecoder->mediaAudioEnded();
        if (!decoderEnded) { decoderEndedSinceMs = 0; audioOutlastedVideo = false; }
        else if (decoderEndedSinceMs == 0) decoderEndedSinceMs = nowMs;
        if (!audio.empty()) lastAudioWindowMs = nowMs;
        // AUDIO THAT OUTLASTS THE PICTURE (#1323). A music tail or a VO over a
        // held end card runs past the last video frame. While the decoder says
        // its audio has NOT ended and windows keep arriving, the drain cap
        // measures from the last window delivered, not from the video's EOS,
        // and that audio is the progress the no-new-frame backstop measures
        // (as for an audio bed). A reader that stops producing without ever
        // reporting its end is still bounded: kEndedAudioDrainCapMs after its
        // last window. A decoder that cannot say (mediaAudioEnded() true)
        // keeps the cap from the video's EOS, as before.
        if (decoderEnded && !decoderAudioEnded) audioOutlastedVideo = true;
        if (audioOutlastedVideo && !audio.empty()) lastNewFrameMs = nowMs;
        const int64_t drainFromMs = audioOutlastedVideo ? (std::max)(decoderEndedSinceMs, lastAudioWindowMs)
                                                        : decoderEndedSinceMs;
        {
          std::lock_guard<std::mutex> lock(entry->mutex);
          if (!entry->stop.load()) {
            if (!video.empty()) {
              entry->decodedVideoFrames += static_cast<int64_t>(video.size());
              entry->lastDecodedAtNs = steadyNowNs();
            }
            // A restart requested since this iteration read the request: these
            // frames are the OLD decoder's (#1413), never queued behind the
            // stale mark (the new decoder's first frame must replace it).
            if (!entry->restartRequested)
              for (auto& frame : video) entry->video.push(std::move(frame));
            // ONLY A CLIP STILL ROLLING TAKES THE WINDOW. The poll ran outside
            // the lock; a Pause (or the Release grace, or a RestartCued) that
            // cleared the queue meanwhile must not find a window decoded for
            // the old timeline in it afterwards: popAudio() never drains a
            // paused entry, and on resume that stale window offsets
            // audioTarget by one slot — the first resumed slot plays silence
            // and the media it was for is skipped. A stalled bed (Ended) still
            // takes its recovery window.
            const bool stillRolling = !entry->clockFrozen &&
                ((entry->state == MediaTransportState::Live && entry->wantsAudio.load()) ||
                 (entry->state == MediaTransportState::Ended && stalledBed));
            if (stillRolling && !audio.empty() && entry->audio.size() < kAudioQueueWindows &&
                audioTarget >= entry->audioNextTime) {
              entry->audioEverProduced = true;
              audio.front().timestampMs = audioTarget; entry->audio.push_back(std::move(audio.front()));
            }
            entry->warnings = std::move(warnings);
            // ENDED IS RECOVERABLE, and that is checked FIRST. A decoder that
            // was merely stalled (an FFmpeg resume off the ladder, a NAS
            // hiccup, a loaded box) hands back a new picture when it comes
            // round; the transport goes straight back to Live, keeping its
            // position, with no operator gesture and no restart from 0. Before
            // this, Ended was terminal: `decideMediaTransport` returns None
            // for an unchanged desired row, so a re-sent scene graph recovered
            // nothing and the only exit was an operator Play, which is
            // OpenLive — a frozen, silent clip on air whose recovery gesture
            // restarts it from the top.
            if (entry->state == MediaTransportState::Ended && (sawNewFrame || (stalledBed && !audio.empty()))) {
              entry->state = MediaTransportState::Live;
              entry->wantsAudio.store(true);
            } else if (playing && !request.loop && everProducedFrame &&
                       entry->state == MediaTransportState::Live &&
                       entry->video.queued() == 0 &&
                       ((decoderEnded &&
                         // #1214: EOS is the READER's end. Every prepared
                         // frame must have gone on air (queued() == 0 above)
                         // and the audio tail must have been delivered first.
                         (!entry->wantsAudio.load() ||
                          (decoderAudioDry && decoderAudioEnded && entry->audio.empty()) ||
                          nowMs - drainFromMs >= kEndedAudioDrainCapMs)) ||
                        nowMs - lastNewFrameMs >= kEndedBackstopNoNewFrameMs)) {
              // ENDED is bookkeeping, not a teardown: the decoder already holds
              // its last picture at EOS and the worker keeps holding it. The
              // state flip is what snapshot() reports and what makes an
              // operator Play restart from 0 (decideMediaOperator: Ended +
              // Play -> OpenLive) instead of doing nothing. Audio stops here;
              // the picture is held by selectVideo, which never advances a
              // non-Live entry.
              entry->state = MediaTransportState::Ended;
              entry->wantsAudio.store(false);
              // THE QUEUE GOES WITH THE STATE, as it does for an operator
              // Pause, RestartCued and Release. popAudio() never drains a non-Live entry, so a window
              // left here keeps its slot for good, and the poll that brings a
              // stalled bed back (above) needs a free one. The backstop can
              // fire with the queue full: the audio worker stopped pulling,
              // or everything stalled and this thread ran first. That bed
              // stayed silent until an operator Play.
              entry->audio.clear();
            }
          }
        }
        if (prefetchDecoder) {
          // Sample completion and consumption both wake this worker. A fixed
          // Sleep(1) can become a 15.6ms quantum on Windows and starve 60fps.
          std::unique_lock<std::mutex> lock(entry->mutex);
          entry->changed.wait_for(lock, std::chrono::milliseconds(20), [&] { return entry->stop.load() || entry->wake; });
          entry->wake = false;
        } else {
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
      }
    } catch (const std::exception& error) {
      std::lock_guard<std::mutex> lock(entry->mutex); entry->warnings = {std::string("Media decoder failed: ") + error.what()};
    } catch (...) {
      std::lock_guard<std::mutex> lock(entry->mutex); entry->warnings = {"Media decoder failed with an unknown error."};
    }
    entry->finished.store(true);
  }

  // The reaper. apply() owns the desired-set diff now; this thread only joins
  // workers that have finished, and stops everything at destruction.
  void manage() {
    std::vector<std::shared_ptr<Entry>> joinable;
    for (;;) {
      bool done = false;
      {
        std::unique_lock<std::mutex> lock(mutex_);
        changed_.wait_for(lock, std::chrono::milliseconds(2));
        if (stopped_) {
          for (auto& [id, entry] : entries_) {
            entry->stop.store(true);
            { std::lock_guard<std::mutex> entryLock(entry->mutex); entry->wake = true; }
            entry->changed.notify_all();
            joinable.push_back(entry);
          }
          entries_.clear();
          joinable.insert(joinable.end(), retired_.begin(), retired_.end());
          retired_.clear();
          done = true;
        } else {
          for (auto it = retired_.begin(); it != retired_.end();) {
            if ((*it)->finished.load()) { joinable.push_back(*it); it = retired_.erase(it); } else ++it;
          }
        }
      }
      // Joining happens outside mutex_: a worker's last act can still take its
      // own entry lock, and nothing here may hold the owner lock while it does.
      for (auto& entry : joinable) { if (entry->thread.joinable()) entry->thread.join(); }
      joinable.clear();
      if (done) break;
    }
  }

  std::function<int64_t()> workerClockForTesting_;
  // #1670: the Program canvas each decoder request carries (0 = not set yet).
  // Declared before manager_ (which starts a thread in the constructor).
  std::atomic<int> decodeCanvasWidth_{0}, decodeCanvasHeight_{0};
  DecoderFactory factory_;
  std::shared_ptr<modules::CpuSourcePreparation> preparation_;
  mutable std::mutex mutex_;
  std::condition_variable changed_;
  bool stopped_ = false;
  std::map<std::string, MediaTransportDesired> previousDesired_;
  std::map<std::string, modules::MediaAudioDemandClock> audioNextTime_;
  // The audio worker's latest demand tick (popAudio's nowMs, on its fixed 20 ms grid); 0 = none yet.
  int64_t lastDemandMs_ = 0;
  std::map<std::string, std::shared_ptr<Entry>> entries_;
  // sourceId -> the command instant it went absent from both desired sets.
  std::map<std::string, int64_t> releasePendingNs_;
  std::vector<std::shared_ptr<Entry>> retired_;
  std::vector<std::string> warnings_;
  std::set<std::string> capWarningsLogged_;
  std::thread manager_;
};
}  // namespace corevideo::core
