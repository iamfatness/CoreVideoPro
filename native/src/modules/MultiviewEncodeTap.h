#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

// REMOTE MULTIVIEW SPIKE (set-multiview-output, docs/reference/remote-multiview-spike.md).
//
// The hand-off between the compositor's multiview pass (render or monitor
// owner thread) and MultiviewSrtOutput (its own threads). Platform-free: it
// carries the exporter's shared handle as hex, never a D3D type.
//
// Threading law, the same as every other export in the compositor: the render
// side only does relaxed/acquire-release atomics and, when the exporter is
// created or replaced, one store under a leaf mutex that the output side holds
// for a string copy. Nothing here waits for the encoder. The render side never
// learns whether the encoder kept up; the decoupled exporter drops instead
// (D3DDecoupledExport), and those drops are counted here.

namespace corevideo::modules {

// Encoder export lanes the compositor keeps (MultiviewEncodeHub): one per
// distinct encode profile in use (SRT and WHIP with different settings).
inline constexpr size_t kMultiviewEncoderLanes = 2;

// Decides, per multiview pass, whether this pass is one the encoder takes.
// The multiview renders on the Program tick (60 Hz, or 30/20 Hz while monitor
// passes are shed); the encoder wants `fps`. Time-based rather than every-Nth
// so a shed monitor cadence still gives the encoder every picture it can.
class MultiviewEncodeCadence {
 public:
  using Clock = std::chrono::steady_clock;

  [[nodiscard]] bool due(Clock::time_point now, int fps) {
    if (fps <= 0) return false;
    const auto period = std::chrono::nanoseconds(1'000'000'000LL / fps);
    // First pass, or the multiview stopped rendering for a while (no sources,
    // a long stall): resynchronise instead of bursting to catch up.
    if (next_ == Clock::time_point{} || now - next_ > period * 4) {
      next_ = now + period;
      return true;
    }
    // A quarter-period of early tolerance absorbs render-tick jitter: at 60 Hz
    // ticks and 30 fps this takes every second tick, never two in a row.
    if (now + period / 4 >= next_) {
      next_ += period;
      return true;
    }
    return false;
  }

  void reset() { next_ = {}; }

 private:
  Clock::time_point next_{};
};

// Review of #1473: an encoder export that cannot be created must not be
// recreated on every multiview pass (each attempt replaced the publication and
// the output restarted NVENC + FFmpeg four times a second). Attempts back off
// exponentially from 250 ms; after kMaxFailures in one session the export is
// given up and the output fails loudly with multiview-export-failed.
class MultiviewEncoderExportBackoff {
 public:
  using Clock = std::chrono::steady_clock;
  static constexpr int kMaxFailures = 5;

  [[nodiscard]] bool mayAttempt(Clock::time_point now) const {
    return !gaveUp() && (failures_ == 0 || now >= nextAttempt_);
  }
  // Returns true when this failure exhausted the budget. `attempt` names the
  // creation that failed: the same failed exporter seen again on a later pass
  // (its retirement was refused and is being retried) is not a new failure,
  // so a refused retirement cannot burn the budget in five passes.
  bool noteFailure(Clock::time_point now, uint64_t attempt = 0) {
    if (attempt != 0 && attempt == lastFailedAttempt_) return gaveUp();
    lastFailedAttempt_ = attempt;
    ++failures_;
    const auto delay = std::chrono::milliseconds(250LL << std::min(failures_ - 1, 4));
    nextAttempt_ = now + delay;
    return gaveUp();
  }
  void noteSuccess() { failures_ = 0; }
  void reset() { failures_ = 0; nextAttempt_ = {}; lastFailedAttempt_ = 0; }
  [[nodiscard]] bool gaveUp() const { return failures_ >= kMaxFailures; }
  [[nodiscard]] int failures() const { return failures_; }

 private:
  int failures_ = 0;
  uint64_t lastFailedAttempt_ = 0;
  Clock::time_point nextAttempt_{};
};

struct MultiviewEncodeTap {
  // --- requested by the output (any thread) ---------------------------------
  std::atomic<bool> enabled{false};
  std::atomic<int> fps{30};
  // Bumped by the output at each pipeline start. The compositor re-bases its
  // exporter's cumulative counters on a new session, so the status reports
  // this session's drops, never the export's lifetime (review of #1473).
  std::atomic<uint64_t> session{0};

  // The output starts a session: counters to zero, a new session id.
  void beginSession() {
    passes.store(0);
    submitted.store(0);
    submitRefused.store(0);
    unreadReplaced.store(0);
    exportFailed.store(false);
    session.fetch_add(1, std::memory_order_acq_rel);
  }

  // Set by the compositor when it gave up creating the encoder export.
  std::atomic<bool> exportFailed{false};

  // --- published by the compositor when its encoder exporter is created ------
  struct Publication {
    std::string sharedHandleHex;
    int width = 0;
    int height = 0;
    std::shared_ptr<std::atomic<int64_t>> publishedFrameNumber;
    uint64_t generation = 0;
  };

  // Render side. Called only when the exporter's handle or size changes.
  void publish(std::string handleHex, int width, int height,
               std::shared_ptr<std::atomic<int64_t>> publishedFrameNumber) {
    std::lock_guard<std::mutex> lock(mutex_);
    publication_.sharedHandleHex = std::move(handleHex);
    publication_.width = width;
    publication_.height = height;
    publication_.publishedFrameNumber = std::move(publishedFrameNumber);
    ++publication_.generation;
  }

  void clearPublication() {
    std::lock_guard<std::mutex> lock(mutex_);
    publication_.sharedHandleHex.clear();
    publication_.width = publication_.height = 0;
    publication_.publishedFrameNumber.reset();
    ++publication_.generation;
  }

  [[nodiscard]] Publication publication() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return publication_;
  }

  // --- counters (render side writes, output side reads) ----------------------
  // Multiview passes rendered while enabled.
  std::atomic<uint64_t> passes{0};
  // Passes the cadence chose and the exporter accepted.
  std::atomic<uint64_t> submitted{0};
  // Passes the cadence chose but the exporter refused (no free slot / its
  // producer side busy): the encoder side is behind. Never waited for.
  std::atomic<uint64_t> submitRefused{0};
  // The exporter's own consumer-side count: a published picture replaced
  // before the encoder read it. Mirrors D3DDecoupledExport::HandoffDiagnostics.
  std::atomic<uint64_t> unreadReplaced{0};
  // Encoder exports a compositor currently holds for this tap: a shared texture
  // exists and has not been handed to retirement. A tap that was disabled,
  // cleared or replaced, or whose compositor is gone, reads 0. Kept only by
  // LiveExport guards, never by hand.
  std::atomic<int> liveExporters{0};

  // RAII hold on liveExporters, owned next to the export it counts.
  class LiveExport {
   public:
    LiveExport() = default;
    explicit LiveExport(std::shared_ptr<MultiviewEncodeTap> tap) : tap_(std::move(tap)) {
      if (tap_) tap_->liveExporters.fetch_add(1, std::memory_order_relaxed);
    }
    LiveExport(LiveExport&& other) noexcept : tap_(std::move(other.tap_)) {}
    LiveExport& operator=(LiveExport&& other) noexcept {
      if (this != &other) { reset(); tap_ = std::move(other.tap_); }
      return *this;
    }
    LiveExport(const LiveExport&) = delete;
    LiveExport& operator=(const LiveExport&) = delete;
    ~LiveExport() { reset(); }
    void reset() {
      if (tap_) tap_->liveExporters.fetch_sub(1, std::memory_order_relaxed);
      tap_.reset();
    }
    explicit operator bool() const { return tap_ != nullptr; }

   private:
    std::shared_ptr<MultiviewEncodeTap> tap_;
  };

  // --- who exports this tap (MultiviewEncodeTapSet) -------------------------
  // Unknown: the tap was never given to a compositor's tap set (a stub or a
  // test); None: it sits on a set nothing exports (with the reason); Ready: a
  // compositor that draws the multiview exports it.
  enum class Exporter : int { Unknown = 0, None = 1, Ready = 2 };
  struct ExporterStatus {
    Exporter state = Exporter::Unknown;
    std::string reason;
  };
  static const char* exporterName(Exporter state) {
    switch (state) {
      case Exporter::None: return "none";
      case Exporter::Ready: return "ready";
      default: return "unknown";
    }
  }
  void setExporter(Exporter state, std::string reason) {
    std::lock_guard<std::mutex> lock(mutex_);
    exporter_.state = state;
    exporter_.reason = std::move(reason);
  }
  [[nodiscard]] ExporterStatus exporterStatus() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return exporter_;
  }

  // --- per-sequence submit time, for submit -> bitstream latency -------------
  static constexpr int kRing = 256;
  void noteSubmit(int64_t sequence, int64_t steadyNs) {
    auto& slot = ring_[static_cast<size_t>(sequence) % kRing];
    slot.ns.store(steadyNs, std::memory_order_relaxed);
    slot.sequence.store(sequence, std::memory_order_release);
  }
  [[nodiscard]] bool submitTime(int64_t sequence, int64_t& steadyNs) const {
    if (sequence < 0) return false;
    const auto& slot = ring_[static_cast<size_t>(sequence) % kRing];
    if (slot.sequence.load(std::memory_order_acquire) != sequence) return false;
    steadyNs = slot.ns.load(std::memory_order_relaxed);
    return true;
  }

  static int64_t steadyNowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
  }

 private:
  struct Slot {
    std::atomic<int64_t> sequence{-1};
    std::atomic<int64_t> ns{0};
  };
  mutable std::mutex mutex_;
  Publication publication_;
  ExporterStatus exporter_;
  std::array<Slot, kRing> ring_{};
};

}  // namespace corevideo::modules
