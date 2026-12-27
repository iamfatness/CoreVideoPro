#pragma once

#include "core/LockHoldGuardrail.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <string>

namespace corevideo::core {

// #1056 / #1049: attribution for an over-budget `render.display-tick` hold.
//
// The 2026-10-25 soak lost a Program frame to a 15,127 us display-tick hold
// and nothing said where the time went: the stage averages only exist with
// verbose logging and average away a single slow tick. This records, for
// EVERY production display tick, how long each phase of the tick took and how
// long the three sanctioned frame-group engine calls (R1/R2/R5) waited for
// ZoomEngineRuntime::mutex_. It is cheap (one steady_clock read per phase, a
// fixed array, no allocation) and is only formatted when the guardrail decides
// to log an over-budget hold.
//
// Ownership: the render loop owns one instance on its stack and installs it
// on the render thread with a Scope for the duration of the tick. MediaCore
// marks phases through current(), so command-lane/test callers of
// renderSyntheticTick (no Scope installed) record nothing and never race the
// render thread's instance.
class RenderTickPhases final : public LockHoldDetail {
 public:
  enum class Phase : std::uint8_t {
    Setup,         // production timing + beginMonitorTick, before the tick body
    R1Poll,        // pollCompositorVideoFrames (engine mutex, frame group)
    R2Decoded,     // latestDecodedVideoFrames (engine mutex, frame group)
    BusTap,        // per-frame collection + syncZoomParticipantSources
    CapturePoll,   // slate, capture delivery and demand, browser poll
    Gather,        // gatherSourceVideo + guest A/V trim
    StillsFloor,   // still media, cold media, floor observation
    R5CpuArrival,  // appendCpuVideoFrames (engine mutex, frame group)
    IsoTransfer,   // move the prefetched CPU arrival batch into this tick
    IsoSelection,  // selected/live source lookup preparation
    IsoLockWait,   // wait for the ISO ingress leaf mutex
    IsoLatest,     // replace/release retained CPU views, including last-owner retirement
    IsoQueue,      // pending-arrival bounded eviction and enqueue
    IsoIngress,    // ISO admission/retirement after the leaf mutex is acquired
    Plan,          // overlay, wall ages, plans, continuity, monitor submit
    // #1669: inside compositor render, the capped wait for the reserved Program
    // sources (a capture arrival or a CPU preparation). Not CPU work.
    ProgramReadyWait,
    Program,       // compositor render (compose) + delivery attribution, without the ready wait
    Monitors,      // multiview + preview passes (or isolated monitor results)
    Emit,          // shared-texture events, shed policy and the tick tail
    kCount
  };
  static constexpr std::size_t kPhaseCount = static_cast<std::size_t>(Phase::kCount);

  // Task 9 (mac monitor-lock study, 2026-12-02): a SEPARATE detail set that
  // splits the `monitors` phase without touching it (a new Phase would split
  // `monitors` itself). The first six are MediaCore's own timers; the rest are
  // compositor costs, each tagged with the pass that paid them. All values are
  // nanoseconds except UploadCount (a count). Only the macOS inline monitor
  // path records any, so a Windows line carries no `monitor_detail_us` at all.
  enum class MonitorDetail : std::uint8_t {
    MvPlan,        // buildMultiviewRenderPlan
    MvRender,      // compositor->renderMultiview
    MvTiles,       // tallySpeakerId + buildMultiviewTiles
    PvPlan,        // buildPreviewCompositorRenderPlan + publish + wall applyLatest
    PvRender,      // compositor->renderPreview
    Sheet,         // the source-sheet plan + render + cells
    Upload,        // CPU texture uploads (replaceRegion)
    UploadCount,   // number of source uploads (count, not ns)
    InflightWait,  // dispatch_semaphore_wait on the in-flight slots
    GpuWait,       // waitUntilCompleted
    Encode,        // the rest of the compositor pass body
    kCount
  };
  static constexpr std::size_t kMonitorDetailCount = static_cast<std::size_t>(MonitorDetail::kCount);
  // The pass a compositor detail was paid in (None for MediaCore's own timers).
  enum class MonitorPass : std::uint8_t { None, Program, Multiview, Preview, Sheet, kCount };
  static constexpr std::size_t kMonitorPassCount = static_cast<std::size_t>(MonitorPass::kCount);

  static const char* name(MonitorDetail detail) {
    static constexpr std::array<const char*, kMonitorDetailCount> kNames{
        "mv-plan", "mv-render", "mv-tiles", "pv-plan", "pv-render", "sheet",
        "upload", "upload-count", "inflight-wait", "gpu-wait", "encode"};
    return kNames[static_cast<std::size_t>(detail)];
  }
  static const char* prefix(MonitorPass pass) {
    static constexpr std::array<const char*, kMonitorPassCount> kPrefixes{"", "program.", "mv.", "pv.", "sheet."};
    return kPrefixes[static_cast<std::size_t>(pass)];
  }

  static const char* name(Phase phase) {
    static constexpr std::array<const char*, kPhaseCount> kNames{
        "setup", "r1-poll", "r2-decoded", "bus-tap", "capture-poll", "gather", "stills-floor",
        "r5-cpu-arrival", "iso-transfer", "iso-selection", "iso-lock-wait", "iso-latest", "iso-queue", "iso-ingress",
        "plan", "program-ready-wait", "program", "monitors", "emit"};
    return kNames[static_cast<std::size_t>(phase)];
  }

  // Starts a tick: clears the phases and stamps the first mark at `now`.
  void begin(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) {
    phaseNs_.fill(0);
    engineWaitNs_.fill(0);
    for (auto& pass : monitorDetail_) pass.fill(0);
    visited_ = 0;
    last_ = now;
    started_ = true;
  }
  // Charges the time since the previous mark to `phase`.
  void mark(Phase phase, std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) {
    if (!started_) return;
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now - last_).count();
    if (ns > 0) phaseNs_[static_cast<std::size_t>(phase)] += ns;
    visited_ |= 1u << static_cast<unsigned>(phase);
    last_ = now;
  }
  // The part of `phase` spent waiting for ZoomEngineRuntime::mutex_.
  void addEngineWait(Phase phase, std::int64_t ns) {
    if (ns > 0) engineWaitNs_[static_cast<std::size_t>(phase)] += ns;
  }
  // Work the render thread did BEFORE the hold (not part of it): the engine
  // pre-read and the coreMutex wait. Reported beside the hold, never in it.
  // `preReadEngineWaitNs` is the part of the pre-read spent blocked on
  // ZoomEngineRuntime::mutex_ (since #1049 the frame group runs there, so its
  // contention shows up here, not in frame_group_engine_wait_us).
  void setOutsideHold(std::int64_t preReadNs, std::int64_t preReadEngineWaitNs, std::int64_t lockWaitNs) {
    preReadNs_ = preReadNs;
    preReadEngineWaitNs_ = preReadEngineWaitNs;
    lockWaitNs_ = lockWaitNs;
  }
  void setSlot(std::int64_t slot) { slot_ = slot; }
  // Adds to one monitor detail (ns, or a count for UploadCount). No allocation.
  void addMonitorDetail(MonitorDetail detail, std::int64_t value, MonitorPass pass = MonitorPass::None) {
    if (value > 0) monitorDetail_[static_cast<std::size_t>(pass)][static_cast<std::size_t>(detail)] += value;
  }
  [[nodiscard]] std::int64_t monitorDetail(MonitorDetail detail, MonitorPass pass = MonitorPass::None) const {
    return monitorDetail_[static_cast<std::size_t>(pass)][static_cast<std::size_t>(detail)];
  }

  [[nodiscard]] std::int64_t phaseNs(Phase phase) const { return phaseNs_[static_cast<std::size_t>(phase)]; }
  [[nodiscard]] std::int64_t engineWaitNs(Phase phase) const {
    return engineWaitNs_[static_cast<std::size_t>(phase)];
  }
  // True once mark(phase) ran this tick (even for a sub-tick-resolution phase).
  [[nodiscard]] bool visited(Phase phase) const { return (visited_ >> static_cast<unsigned>(phase)) & 1u; }
  [[nodiscard]] std::int64_t attributedNs() const {
    std::int64_t total = 0;
    for (const auto ns : phaseNs_) total += ns;
    return total;
  }
  [[nodiscard]] std::int64_t frameGroupEngineWaitNs() const {
    return engineWaitNs(Phase::R1Poll) + engineWaitNs(Phase::R2Decoded) + engineWaitNs(Phase::R5CpuArrival);
  }

  // "slot=N phases_us=[setup=12 r1-poll=3/wait=0 ...] other_us=N frame_group_engine_wait_us=N
  //  outside_hold_us=[pre-read=N pre-read-engine-wait=N lock-wait=N]". Phases
  //  under 1 us are omitted.
  [[nodiscard]] std::string describe(long long heldUs) const override {
    std::string text = "slot=" + std::to_string(slot_) + " phases_us=[";
    bool first = true;
    for (std::size_t i = 0; i < kPhaseCount; ++i) {
      const auto us = phaseNs_[i] / 1000;
      const auto waitUs = engineWaitNs_[i] / 1000;
      if (us <= 0 && waitUs <= 0) continue;
      if (!first) text += ' ';
      first = false;
      text += name(static_cast<Phase>(i));
      text += '=';
      text += std::to_string(us);
      const auto phase = static_cast<Phase>(i);
      if (phase == Phase::R1Poll || phase == Phase::R2Decoded || phase == Phase::R5CpuArrival) {
        text += "/wait=";
        text += std::to_string(waitUs);
      }
    }
    const long long otherUs = heldUs - attributedNs() / 1000;
    text += "] other_us=" + std::to_string(otherUs > 0 ? otherUs : 0) +
            " frame_group_engine_wait_us=" + std::to_string(frameGroupEngineWaitNs() / 1000) +
            " outside_hold_us=[pre-read=" + std::to_string(preReadNs_ / 1000) +
            " pre-read-engine-wait=" + std::to_string(preReadEngineWaitNs_ / 1000) +
            " lock-wait=" + std::to_string(lockWaitNs_ / 1000) + "]";
    // " monitor_detail_us=[mv-plan=N ... mv.upload=N mv.upload-count=N ...]",
    // only when some detail is nonzero (times under 1 us are omitted, like
    // the phases), so a tick that recorded none formats exactly as before.
    std::string detail;
    for (std::size_t p = 0; p < kMonitorPassCount; ++p) {
      for (std::size_t d = 0; d < kMonitorDetailCount; ++d) {
        const auto kind = static_cast<MonitorDetail>(d);
        const auto raw = monitorDetail_[p][d];
        const auto shown = kind == MonitorDetail::UploadCount ? raw : raw / 1000;
        if (shown <= 0) continue;
        detail += detail.empty() ? "" : " ";
        detail += prefix(static_cast<MonitorPass>(p));
        detail += name(kind);
        detail += '=';
        detail += std::to_string(shown);
      }
    }
    if (!detail.empty()) text += " monitor_detail_us=[" + detail + "]";
    return text;
  }

  // #1056 review: a tick can miss its slot while its HOLD is in budget (the
  // pre-read blocked on the engine mutex, or the coreMutex wait was long).
  // Why the render loop must attribute this tick beyond the hold guardrail,
  // or nullptr when the hold guardrail already covers it / nothing was late.
  [[nodiscard]] static const char* frameAttributionReason(std::int64_t tickNs, std::int64_t holdNs,
      std::int64_t holdBudgetNs, std::int64_t framePeriodNs, bool deadlineMissed) {
    if (holdNs > holdBudgetNs) return nullptr;  // the hold guardrail attributes it
    if (deadlineMissed) return "deadline-miss";
    if (tickNs > framePeriodNs) return "over-frame-period";
    return nullptr;
  }

  // The instance installed on this thread, or nullptr.
  static RenderTickPhases*& current() {
    thread_local RenderTickPhases* installed = nullptr;
    return installed;
  }
  static void markCurrent(Phase phase) {
    if (auto* phases = current()) phases->mark(phase);
  }
  static void addMonitorDetailCurrent(MonitorDetail detail, std::int64_t value,
                                      MonitorPass pass = MonitorPass::None) {
    if (auto* phases = current()) phases->addMonitorDetail(detail, value, pass);
  }
  // True on a thread with an installed tick, so a caller can skip its clock
  // reads entirely everywhere else (command lane, tests, other threads).
  [[nodiscard]] static bool recordingMonitorDetail() { return current() != nullptr; }

  class Scope {
   public:
    explicit Scope(RenderTickPhases& phases) : previous_(current()) { current() = &phases; }
    ~Scope() { current() = previous_; }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

   private:
    RenderTickPhases* previous_;
  };

 private:
  std::array<std::int64_t, kPhaseCount> phaseNs_{};
  std::array<std::int64_t, kPhaseCount> engineWaitNs_{};
  std::array<std::array<std::int64_t, kMonitorDetailCount>, kMonitorPassCount> monitorDetail_{};
  std::chrono::steady_clock::time_point last_{};
  std::int64_t preReadNs_ = 0;
  std::int64_t preReadEngineWaitNs_ = 0;
  std::int64_t lockWaitNs_ = 0;
  std::int64_t slot_ = -1;
  std::uint32_t visited_ = 0;
  bool started_ = false;
};

}  // namespace corevideo::core
