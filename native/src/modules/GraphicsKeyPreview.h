#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>

// Studio key preview (graphics 1.3.0, W4 Task 4.4): a small live picture of
// everything the NDI graphics key carries, for the top of the Studio graphics
// rail. Pure policy only (no D3D), shared by MediaCore (the lease) and the
// D3D11 compositor (the cadence), so both are testable without a GPU.
// docs/reference/ndi-graphics-key.md, "Studio key preview".
namespace corevideo::modules {

inline constexpr int kGraphicsKeyPreviewWidth = 480;
inline constexpr int kGraphicsKeyPreviewHeight = 270;

// The shell renews this lease while the rail shows the preview. A lease left
// running (rail collapsed, Studio tab left, shell crashed) is continuous GPU
// work on the render thread, so it can never outlive its last renewal by more
// than three seconds, whatever the shell asked for.
class GraphicsKeyPreviewLease {
 public:
  using Clock = std::chrono::steady_clock;
  static constexpr int64_t kMaxLeaseMs = 3000;

  // leaseMs <= 0 releases at once; anything above kMaxLeaseMs is capped.
  void renew(int64_t leaseMs, Clock::time_point now = Clock::now()) {
    if (leaseMs <= 0) {
      expires_ = Clock::time_point{};
      return;
    }
    expires_ = now + std::chrono::milliseconds((std::min)(leaseMs, kMaxLeaseMs));
  }
  [[nodiscard]] bool active(Clock::time_point now = Clock::now()) const { return now < expires_; }

 private:
  Clock::time_point expires_{};
};

// Render-thread cadence for the preview pass, one call per Program frame while
// leased. The preview draws at most every second Program frame (30 Hz at 60).
// With nothing on Program it exports ONE transparent frame, then skips every
// pass until a graphic is on Program again.
class GraphicsKeyPreviewCadence {
 public:
  enum class Action { Skip, Draw, Clear };

  Action next(bool graphicsOnProgram) {
    const bool due = (frame_++ % 2) == 0;
    if (!due) return Action::Skip;
    if (graphicsOnProgram) return Action::Draw;
    return transparentExported_ ? Action::Skip : Action::Clear;
  }
  // A frame actually reached the exporter. Until one does (a deferred exporter
  // still being created), a Clear is repeated on the next due frame.
  void exported(bool transparent) { transparentExported_ = transparent; }
  // Lease ended: the next lease starts from a fresh, due frame.
  void reset() {
    frame_ = 0;
    transparentExported_ = false;
  }

 private:
  uint64_t frame_ = 0;
  bool transparentExported_ = false;
};

}  // namespace corevideo::modules
