#pragma once

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <memory>
#include <atomic>
#include <limits>
#include <string>
#include <exception>
#include <thread>
#include <utility>
#include "core/BoundedAsyncLog.h"

namespace corevideo::modules {

// One ordered file writer. Producers never wait for encode or disk. At capacity,
// the recording policy replaces only this file's oldest queued video; audio is
// refused and counted. Closed queues cannot evict their accepted Stop tail.
// #1656: audio is bounded by its own sample (and packet) budget only. The byte
// budget and the take's startup byte pool are for pictures: a queue the video
// keeps full to its byte limit (by replacing its oldest picture) must never
// refuse the few kilobytes of a 10 ms audio packet, which would leave a gap.
// Legacy users may retain reject-new overflow. Close all tracks before joining.
// This worker is
// itself owned by AsyncEncoderSink's bounded-teardown control block.
//
// #1030: an owner that serves other files (the recording file-control lane)
// must never wait on one writer without a bound. Use joinFor(); a worker that
// does not exit in time is abandon()ed: its queued work is discarded, its
// thread is detached, and if the in-flight write ever returns the finalize
// callback still runs (a late finalize), then the thread exits. An abandoned
// worker, and everything its in-flight work and finalize reference, must stay
// alive until exited() — never destroy it before then.
class RecordingTrackWorker {
 public:
  enum class Kind { Video, Audio };
  struct Evidence {
    uint64_t acceptedVideo = 0, acceptedAudio = 0;
    uint64_t droppedVideo = 0, droppedAudio = 0;
    uint64_t completedVideo = 0, completedAudio = 0;
    uint64_t videoWorkUs = 0, audioWorkUs = 0, maximumWorkUs = 0;
    size_t queuedVideo = 0, queuedAudio = 0;
    size_t videoCapacity = 0, queueHighWater = 0, queuedBytes = 0, highWaterBytes = 0;
    uint64_t audioSampleCapacity = 0;  // #1656: the steady audio limit (samples)
    int64_t steadyHoldMs = 0;          // #1656: see setSteadyHold
    uint64_t queuedAudioSamples = 0, startupDroppedVideo = 0, startupDroppedAudio = 0;
    int64_t oldestQueuedAgeMs = 0;
    const char* lastOverflowReason = "none";
    // #1030: items discarded when the owner abandoned a worker that did not
    // exit within its join bound.
    uint64_t abandonedItems = 0;
    bool abandoned = false;
    // #1658 review: drop log lines this file emitted (per-drop lines under the
    // rate limit, and the one exit/abandon total line).
    uint64_t dropLinesLogged = 0, dropTotalLinesLogged = 0;
    std::string error;
  };
  RecordingTrackWorker(std::function<void()> initialize, std::function<void()> finalize,
                       size_t videoCapacity = 32, size_t audioCapacity = 96, size_t startupVideoCapacity = 0,
                       bool replaceOldestVideo = false, uint64_t audioSampleCapacity = 0,
                       size_t byteCapacity = (std::numeric_limits<size_t>::max)(), uint64_t startupAudioSampleCapacity = 0,
                       size_t startupByteCapacity = 0)
      : initialize_(std::move(initialize)), finalize_(std::move(finalize)),
        videoCapacity_(std::max(size_t{1}, videoCapacity)),
        audioCapacity_(std::max(size_t{1}, audioCapacity)),
        startupVideoCapacity_(std::max(videoCapacity_, startupVideoCapacity)),
        replaceOldestVideo_(replaceOldestVideo), audioSampleCapacity_(audioSampleCapacity), byteCapacity_(byteCapacity),
        startupAudioSampleCapacity_(std::max(audioSampleCapacity, startupAudioSampleCapacity)),
        startupByteCapacity_(std::max(byteCapacity, startupByteCapacity)),
        startupFinished_(startupVideoCapacity == 0), startupCapacityReleased_(startupVideoCapacity == 0),
        thread_([this] { run(); }) {}
  ~RecordingTrackWorker() { close(); join(); }
  RecordingTrackWorker(const RecordingTrackWorker&) = delete;
  RecordingTrackWorker& operator=(const RecordingTrackWorker&) = delete;

  bool post(Kind kind, std::function<void()> work, size_t bytes = 0, uint64_t audioSamples = 0) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (closed_) return false;
    auto& pending = kind == Kind::Video ? evidence_.queuedVideo : evidence_.queuedAudio;
    if (firstPostAt_.time_since_epoch().count() == 0) firstPostAt_ = std::chrono::steady_clock::now();
    // Opening eight 1080p codecs can exceed one second. Retain a bounded
    // startup burst until the first real frame is written and its backlog
    // drains, then return to the smaller steady-state budget.
    // #1656: and only once the queue has STAYED within the steady budget for
    // steadyHold_. Every encoder of an 8-ISO take stalls 0.3-0.7 s about a second
    // in, after its first output; a queue that shrank to its steady size just
    // before that overflowed in every file at once. (The old small audio limit
    // hid this by delaying the switch; with audio headroom it surfaced.)
    if (!steady_) {
      const bool within = startupCapacityReleased_ && evidence_.queuedVideo <= videoCapacity_ &&
          (!audioSampleCapacity_ || evidence_.queuedAudioSamples <= audioSampleCapacity_);
      const auto now = std::chrono::steady_clock::now();
      if (!within) withinSteadySince_ = {};
      else if (withinSteadySince_.time_since_epoch().count() == 0) withinSteadySince_ = now;
      if (within && now - withinSteadySince_ >= steadyHold_) steady_ = true;
    }
    const auto videoLimit = steady_ ? videoCapacity_ : startupVideoCapacity_;
    // #1656: the startup burst has its own (larger) byte budget, like its frame budget.
    const size_t byteLimit = steady_ ? byteCapacity_ : startupByteCapacity_;
    const auto audioLimit = steady_ ? audioSampleCapacity_ : startupAudioSampleCapacity_;
    // #1656: while starting, every file of the take draws on ONE shared byte pool
    // (fixed equal shares starved the 60 fps Program behind 30 fps ISOs).
    const bool video = kind == Kind::Video;
    const bool pooled = video && !steady_ && startupPool_;
    const auto poolFull = [&] { return pooled && startupPool_->load(std::memory_order_acquire) + bytes > startupPoolLimit_; };
    const auto bytesFull = [&] { return video && (bytes > byteLimit || evidence_.queuedBytes > byteLimit - bytes); };
    const auto full = [&] {
      return pending >= (video ? videoLimit : audioCapacity_) || poolFull() || bytesFull() ||
          (!video && audioLimit &&
           (audioSamples > audioLimit || evidence_.queuedAudioSamples > audioLimit - audioSamples));
    };
    if (full()) {
      evidence_.lastOverflowReason = bytesFull() ? "byte-capacity" : poolFull() ? "startup-pool"
          : video ? "video-capacity" : "audio-capacity";
      // Only this file's oldest queued video may leave. Audio stays ordered;
      // refused packets become clock-aligned silence at the writer.
      if (kind == Kind::Video && replaceOldestVideo_ && bytes <= byteCapacity_) {
        const auto victim = std::find_if(queue_.begin(), queue_.end(), [](const Item& item) { return item.kind == Kind::Video; });
        if (victim != queue_.end() && pending - 1 < videoLimit &&
            evidence_.queuedBytes - victim->bytes <= byteLimit - bytes) {
          evidence_.queuedBytes -= victim->bytes;
          if (victim->pooled) startupPool_->fetch_sub(victim->bytes, std::memory_order_acq_rel);
          --pending;
          queue_.erase(victim);
          noteDrop(kind);
        }
      }
      if (full()) { noteDrop(kind); return false; }
    }
    ++pending;
    ++(kind == Kind::Video ? evidence_.acceptedVideo : evidence_.acceptedAudio);
    evidence_.queuedBytes += bytes;
    evidence_.queuedAudioSamples += audioSamples;
    evidence_.queueHighWater = std::max(evidence_.queueHighWater, evidence_.queuedVideo);
    evidence_.highWaterBytes = std::max(evidence_.highWaterBytes, evidence_.queuedBytes);
    if (pooled) startupPool_->fetch_add(bytes, std::memory_order_acq_rel);
    queue_.push_back({kind, std::move(work), bytes, audioSamples, std::chrono::steady_clock::now(), pooled});
    cv_.notify_one();
    return true;
  }
  void close() { std::lock_guard<std::mutex> lock(mutex_); closed_ = true; cv_.notify_one(); }
  // #1656: how long the queue must stay within its steady budget before the
  // steady (smaller) limits apply (set before posting; 0 = at once).
  void setSteadyHold(std::chrono::milliseconds hold) { std::lock_guard<std::mutex> lock(mutex_); steadyHold_ = hold; }
  // #1656: names this file in its drop log (set before posting).
  void setLabel(std::string label) { std::lock_guard<std::mutex> lock(mutex_); label_ = std::move(label); }
  // The first real frame of this file reached its writer (worker thread). Startup
  // ends only when that has happened AND no upstream backlog is pending (#1649).
  // Both inputs and the decision are under mutex_, so neither order of the two
  // calls can lose the transition (review of #1657: two atomics with
  // release/acquire allowed a store-load reorder where neither side finished).
  // Ends both halves below (classification and capacity), like before #1636.
  void finishStartup() {
    std::lock_guard<std::mutex> lock(mutex_);
    firstWritten_ = true;
    if (!upstreamBacklog_) startupFinished_ = startupCapacityReleased_ = true;
  }
  // #1636: the two halves of finishStartup(), for a writer whose encoder may
  // block AFTER its first pictures. Classification ends the window in which a
  // drop counts as a startup drop (excluded from loss by the release gate);
  // capacity release returns the queue to its steady size. Keeping the larger
  // queue longer must never turn real loss into "startup" loss.
  void finishStartupClassification() { std::lock_guard<std::mutex> lock(mutex_); startupFinished_ = true; }
  // #1656: an ISO takes media from the Record request, so AsyncEncoderSink may
  // still be draining frames it held through the open: the capacity half waits for
  // that backlog too (setUpstreamBacklog(false)), like finishStartup does.
  void releaseStartupCapacity() {
    std::lock_guard<std::mutex> lock(mutex_);
    capacityReleaseRequested_ = true;
    if (!upstreamBacklog_) startupCapacityReleased_ = true;
  }
  // #1649: AsyncEncoderSink is still draining frames it held through the writer
  // open (dispatch thread). Keeps the startup budget until it is false again.
  // #1656: share one startup byte pool with the take's other files (set before posting).
  void useStartupPool(std::shared_ptr<std::atomic<uint64_t>> pool, uint64_t limit) {
    std::lock_guard<std::mutex> lock(mutex_);
    startupPool_ = std::move(pool);
    startupPoolLimit_ = limit;
  }
  void setUpstreamBacklog(bool pending) {
    std::lock_guard<std::mutex> lock(mutex_);
    upstreamBacklog_ = pending;
    if (!pending && firstWritten_) startupFinished_ = startupCapacityReleased_ = true;
    if (!pending && capacityReleaseRequested_) startupCapacityReleased_ = true;
  }
  bool startupFinished() const { std::lock_guard<std::mutex> lock(mutex_); return startupFinished_; }
  void join() { if (thread_.joinable()) thread_.join(); }
  // Bounded join (#1030). True once the thread has exited and been joined.
  // False when it is still inside a write or finalize after `bound`; the owner
  // then calls abandon() rather than blocking every other file behind it.
  bool joinFor(std::chrono::milliseconds bound) {
    {
      std::unique_lock<std::mutex> lock(mutex_);
      if (!exitCv_.wait_for(lock, bound, [&] { return exited_; })) return false;
    }
    join();
    return true;
  }
  // Give up on a worker that did not exit within its bound (see the class
  // comment for the lifetime contract). Queued work may reference the owner,
  // so it is discarded, never run late.
  void abandon() {
    std::lock_guard<std::mutex> lock(mutex_);
    abandoned_ = true;
    closed_ = true;
    evidence_.abandoned = true;
    evidence_.abandonedItems += queue_.size();
    // #1658 review: a wedged write or finalize (or a hung initialize) never
    // reaches the worker's exit, so the exact drop total is logged here.
    logDropTotalLocked();
    for (const auto& item : queue_) if (item.pooled) startupPool_->fetch_sub(item.bytes, std::memory_order_acq_rel);
    queue_.clear();
    evidence_.queuedVideo = evidence_.queuedAudio = 0;
    evidence_.queuedBytes = 0;
    evidence_.queuedAudioSamples = 0;
    cv_.notify_one();
    if (thread_.joinable()) thread_.detach();
  }
  [[nodiscard]] bool abandoned() const { std::lock_guard<std::mutex> lock(mutex_); return abandoned_; }
  [[nodiscard]] bool exited() const { std::lock_guard<std::mutex> lock(mutex_); return exited_; }
  Evidence evidence() const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto result = evidence_;
    result.videoCapacity = videoCapacity_;
    result.audioSampleCapacity = audioSampleCapacity_;
    result.steadyHoldMs = steadyHold_.count();
    if (!queue_.empty()) result.oldestQueuedAgeMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - queue_.front().enqueuedAt).count();
    return result;
  }

 private:
  void run() {
    invoke(initialize_);
    for (;;) {
      Item item;
      {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait(lock, [&] { return closed_ || !queue_.empty(); });
        if (queue_.empty()) break;
        item = std::move(queue_.front()); queue_.pop_front();
        if (item.pooled) startupPool_->fetch_sub(item.bytes, std::memory_order_acq_rel);
        --(item.kind == Kind::Video ? evidence_.queuedVideo : evidence_.queuedAudio);
        evidence_.queuedBytes -= item.bytes;
        evidence_.queuedAudioSamples -= item.audioSamples;
      }
      const auto begin = std::chrono::steady_clock::now();
      invoke(item.work);
      const auto us = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
          std::chrono::steady_clock::now() - begin).count());
      std::lock_guard<std::mutex> lock(mutex_);
      ++(item.kind == Kind::Video ? evidence_.completedVideo : evidence_.completedAudio);
      (item.kind == Kind::Video ? evidence_.videoWorkUs : evidence_.audioWorkUs) += us;
      evidence_.maximumWorkUs = std::max(evidence_.maximumWorkUs, us);
    }
    invoke(finalize_);
    logDropTotal();
    // Last touch of this object by the worker thread. Notify under the lock so
    // an owner that observes exited_ never races the notification.
    std::lock_guard<std::mutex> lock(mutex_);
    exited_ = true;
    exitCv_.notify_all();
  }
  void invoke(const std::function<void()>& work) {
    try { work(); }
    catch (const std::exception& ex) { setError(ex.what()); }
    catch (...) { setError("Unknown ISO writer failure"); }
  }
  void setError(const std::string& message) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (evidence_.error.empty()) evidence_.error = message;
  }
  // #1658 review: one line with the file's exact drop totals when any drop
  // went unlogged under the rate limit.
  void logDropTotal() {
    std::lock_guard<std::mutex> lock(mutex_);
    logDropTotalLocked();
  }
  // Caller holds mutex_. Once per file: whichever of abandon() and the
  // worker's exit comes first prints it.
  void logDropTotalLocked() {
    if (dropEvents_ <= kDropLogFirst || dropTotalLogged_) return;
    dropTotalLogged_ = true;
    ++evidence_.dropTotalLinesLogged;
    ::corevideo::core::nativeLogf("[recording-queue-drop] file=%s total drops=%llu video=%llu audio=%llu "
        "startup_video=%llu startup_audio=%llu (logged the first %llu and every %llu-th)\n",
        label_.empty() ? "-" : label_.c_str(), static_cast<unsigned long long>(dropEvents_),
        static_cast<unsigned long long>(evidence_.droppedVideo), static_cast<unsigned long long>(evidence_.droppedAudio),
        static_cast<unsigned long long>(evidence_.startupDroppedVideo),
        static_cast<unsigned long long>(evidence_.startupDroppedAudio),
        static_cast<unsigned long long>(kDropLogFirst), static_cast<unsigned long long>(kDropLogEvery));
  }
  void noteDrop(Kind kind) {
    ++(kind == Kind::Video ? evidence_.droppedVideo : evidence_.droppedAudio);
    if (!startupFinished_) ++(kind == Kind::Video ? evidence_.startupDroppedVideo : evidence_.startupDroppedAudio);
    // #1656: drops are logged with the queue's state. #1658 review: the first
    // kDropLogFirst per file, then every kDropLogEvery-th, so a long overflow
    // cannot flood the log; the counts above stay exact, and the worker logs
    // the file's total when it exits (logDropTotal).
    ++dropEvents_;
    if (dropEvents_ > kDropLogFirst && dropEvents_ % kDropLogEvery != 0) return;
    ++evidence_.dropLinesLogged;
    const auto now = std::chrono::steady_clock::now();
    const long long sinceFirstPostMs = firstPostAt_.time_since_epoch().count() == 0 ? -1LL
        : static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(now - firstPostAt_).count());
    ::corevideo::core::nativeLogf("[recording-queue-drop] file=%s drop=%llu kind=%s reason=%s queued_video=%zu queued_audio=%zu "
        "queued_audio_samples=%llu queued_bytes=%zu accepted_video=%llu completed_video=%llu steady=%d "
        "startup_classified=%d capacity_released=%d first_written=%d upstream_backlog=%d since_first_post_ms=%lld\n",
        label_.empty() ? "-" : label_.c_str(), static_cast<unsigned long long>(dropEvents_),
        kind == Kind::Video ? "video" : "audio", evidence_.lastOverflowReason,
        evidence_.queuedVideo, evidence_.queuedAudio, static_cast<unsigned long long>(evidence_.queuedAudioSamples),
        evidence_.queuedBytes, static_cast<unsigned long long>(evidence_.acceptedVideo),
        static_cast<unsigned long long>(evidence_.completedVideo), steady_ ? 1 : 0, startupFinished_ ? 1 : 0,
        startupCapacityReleased_ ? 1 : 0, firstWritten_ ? 1 : 0, upstreamBacklog_ ? 1 : 0, sinceFirstPostMs);
  }
  struct Item {
    Kind kind; std::function<void()> work;
    size_t bytes; uint64_t audioSamples;
    std::chrono::steady_clock::time_point enqueuedAt;
    bool pooled = false;  // #1656: its bytes are held in the take's startup pool
  };
  std::shared_ptr<std::atomic<uint64_t>> startupPool_;
  uint64_t startupPoolLimit_ = 0;
  std::function<void()> initialize_, finalize_;
  size_t videoCapacity_, audioCapacity_, startupVideoCapacity_;
  bool replaceOldestVideo_;
  uint64_t audioSampleCapacity_;
  size_t byteCapacity_;
  size_t startupByteCapacity_;
  uint64_t startupAudioSampleCapacity_;
  mutable std::mutex mutex_;
  std::condition_variable cv_;
  std::condition_variable exitCv_;
  std::deque<Item> queue_;
  Evidence evidence_;
  bool closed_ = false;
  bool abandoned_ = false, exited_ = false;
  bool startupFinished_ = false, startupCapacityReleased_ = false, steady_ = false;
  bool firstWritten_ = false, upstreamBacklog_ = false;  // #1649, guarded by mutex_
  bool capacityReleaseRequested_ = false;                 // #1656, guarded by mutex_
  std::string label_;                                     // #1656: drop log name
  static constexpr uint64_t kDropLogFirst = 5, kDropLogEvery = 100;  // #1658 review: drop log rate limit
  uint64_t dropEvents_ = 0;                               // every drop, logged or not (mutex_)
  bool dropTotalLogged_ = false;                          // total line printed (mutex_)
  std::chrono::milliseconds steadyHold_{0};               // #1656: see setSteadyHold
  std::chrono::steady_clock::time_point withinSteadySince_{};
  std::chrono::steady_clock::time_point firstPostAt_{};   // #1656: drop log timing
  std::thread thread_;
};
} // namespace corevideo::modules
