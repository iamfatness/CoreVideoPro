#pragma once

// PROBED encoder capacity, replacing the hard-coded literal that used to be
// handed to planIsoEncoders (`8 / 1 / hardware:true / software:true`).
//
// WHY THIS EXISTS
// ---------------
// Beta means 5-20 operators running real shows on machines we cannot see. The
// literal told every one of those machines it had eight hardware encode
// sessions. A laptop with an older integrated GPU and two — or zero, for the
// requested resolution — was told the same thing, and the overflow spilled
// silently onto the software MFT: CPU pegged, frames dropped, no explanation.
//
// WHAT THIS PROBE HONESTLY KNOWS, AND WHAT IT DOES NOT
// ----------------------------------------------------
// `production-realtime-architecture.md:136` is explicit: **hardware-session
// creation is not proof of sustainable capacity.** This probe establishes
// creation, and nothing more. It:
//
//   * identifies the DXGI adapter (description, vendor/device, LUID) so a
//     support bundle from a machine nobody watched names the actual GPU;
//   * enumerates the hardware video-encoder MFTs for the codec;
//   * for the ACTUAL width/height/fps of this recording, tries to configure a
//     hardware encoder and take it to NOTIFY_BEGIN_STREAMING — which is where
//     NVENC's driver-side session limit is enforced — repeatedly, counting how
//     many independent sessions can be *created* concurrently;
//   * asks whether an OS software H.264 MFT exists at all.
//
// The concurrent count is therefore a CEILING, flagged as such
// (`ceilingIsCreationProofOnly`), never a sustained-throughput guarantee. A
// machine that can create six sessions may still fall over encoding six 1080p60
// streams. Everything downstream must treat the number as an upper bound.
//
// It is also a ceiling AT A MOMENT IN TIME. The count is whatever the driver
// would still hand out while the probe ran, so anything else already holding
// encoder sessions (an egress ffmpeg, another application, a previous show)
// lowers it. Probing is suppressed while a recording is live for exactly that
// reason, but nothing outside this process can be suppressed. Measured on the
// dev rig: an idle RTX 4090 reports 8 (the probe's own cap) at 1080p30, and the
// same GPU reported 5 while the test suite held its own encoders open.
//
// The resolution/fps term is real and cheap: the sessions are configured at the
// recording's own frame size and rate, so a GPU whose encoder cannot take
// 4K60 reports a ceiling of zero for 4K60 while still reporting a healthy
// ceiling for 1080p30. That is the one extra term worth having here; the full
// PR-25 admission manager (GPU transfer, memory, storage throughput) is not.
//
// THREADING LAW
// -------------
// Probing costs COM activation, driver calls and GPU session churn — hundreds
// of milliseconds in the bad cases. It runs on a DETACHED BACKGROUND THREAD and
// NEVER under `coreMutex`, on the render thread, or on the audio worker
// (mirrors `startPluginHostScan` / `StillMediaFrameCache`). The recording-arm
// path only ever calls `lookup()`, which takes this cache's own leaf mutex for
// a map read and returns immediately — a miss is reported as "pending", not
// waited on.
//
// FAILURE IS NEVER FATAL
// ----------------------
// A probe that cannot run (no DXGI, no MF, disabled by env, still warming)
// yields `probed == false`. The caller then uses the SAME assumed capacity the
// product shipped with, so a tester whose GPU we cannot interrogate still runs
// their show — and the admission decision refuses to refuse anything on the
// strength of an assumption (see IsoEncoderAdmission.h).

#include "modules/IsoEncoderPlacement.h"

#include <cctype>
#include <chrono>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <mutex>
#include <string>
#include <string_view>

namespace corevideo::modules {

// Discover the complete supported recording workload: eight ISOs plus Program.
// This bounds probing, not measured capacity or sustainable throughput.
inline constexpr int kDefaultEncoderProbeSessionCap = 9;

// The exact workload a capacity answer is valid for. Capacity is not a property
// of the machine alone — a GPU that sustains eight 1080p30 sessions may manage
// one at 4K60 — so the cache is keyed by the whole tuple.
struct EncoderProbeKey {
  std::string codec = "h264";  // canonical name ("h264" / "hevc" / "av1"), see canonicalProbeCodec
  int width = 1920;
  int height = 1080;
  int fps = 30;

  bool operator<(const EncoderProbeKey& other) const {
    if (codec != other.codec) return codec < other.codec;
    if (width != other.width) return width < other.width;
    if (height != other.height) return height < other.height;
    return fps < other.fps;
  }

  std::string describe() const;
};

// One canonical spelling per codec for the cache key. "h264" / "hevc" / "av1";
// anything unknown is "h264", the workload every build has always probed.
inline std::string canonicalProbeCodec(std::string_view codec) {
  std::string lowered(codec);
  for (auto& ch : lowered) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  if (lowered == "h265" || lowered == "hevc" || lowered == "hvc1") return "hevc";
  if (lowered == "av1" || lowered == "av01") return "av1";
  return "h264";
}

enum class EncoderProbeStatus {
  // Never asked for, or the background probe has not finished yet. Callers fall
  // back to the assumed capacity.
  Pending,
  // The probe ran and its numbers are usable.
  Ready,
  // The probe ran and could not determine capacity (no DXGI adapter, MF
  // enumeration failed). Callers fall back to the assumed capacity.
  Failed,
  // Turned off deliberately (COREVIDEO_ENCODER_PROBE=0), or this build/platform
  // has no probe. Callers fall back to the assumed capacity.
  Disabled,
};

const char* encoderProbeStatusId(EncoderProbeStatus status);

struct ProbedEncoderCapacity {
  EncoderProbeStatus status = EncoderProbeStatus::Pending;

  // True only when `status == Ready`. Gates every decision that is allowed to
  // REFUSE a workload: we never refuse a show on an assumption.
  bool probed = false;

  // --- adapter identity (also what a support bundle needs to name the GPU) ---
  std::string adapterDescription;  // e.g. "NVIDIA GeForce RTX 4090"
  std::uint64_t adapterLuid = 0;
  unsigned vendorId = 0;
  unsigned deviceId = 0;

  // --- capability for THIS key ---
  bool hardwareAvailable = false;
  bool softwareAvailable = false;
  std::string hardwareEncoderName;  // the MFT's friendly name, when we got one

  // How many independent hardware encoder sessions could be CREATED and taken
  // to begin-streaming concurrently at this key's size/rate. A ceiling.
  int hardwareSessionCeiling = 0;
  // Always true today. Kept explicit so the day someone adds a real sustained
  // throughput measurement, every consumer of the number can tell the
  // difference instead of inheriting a silent promotion.
  bool ceilingIsCreationProofOnly = true;
  // The cap the probe stopped counting at. If the ceiling equals this, the true
  // ceiling may be higher — we simply stopped asking.
  int probeSessionCap = 0;

  // Logical processors seen (cheap, no probing). Bounds how far an Auto spill
  // onto the software MFT may reasonably go; see softwareSessionBudget().
  unsigned logicalProcessors = 0;

  EncoderProbeKey key;
  std::int64_t probeDurationMs = 0;
  // Human-readable account of what happened, verbatim into logs/manifest. This
  // is the field that makes a failure on a machine nobody watched diagnosable.
  std::string detail;

  // A one-line summary for logs, the manifest and operator messages.
  std::string describe() const;
};

// The capacity the product assumed before probing existed. Kept as a NAMED
// fallback rather than a literal at the call site so "we are guessing" is
// visible in the code and in the manifest.
IsoEncoderCapacity assumedIsoEncoderCapacity(int reservedForProgram);

// Translate a probe result into the placement budget. `reservedForProgram` is
// the sessions Program itself owns (1 today). The software budget is derived
// from the CPU and the pixel rate — a CPU that can plausibly carry two 1080p30
// software encodes cannot carry six, and pretending otherwise is exactly the
// silent degradation this work removes.
IsoEncoderCapacity toIsoEncoderCapacity(const ProbedEncoderCapacity& probe, int reservedForProgram);

// Concurrent software ISO encodes this machine is admitted to attempt at the
// probed key. Returns -1 ("unbounded / unknown") when the probe did not run,
// so an assumption never causes a refusal. Pure; unit-tested.
int softwareSessionBudget(unsigned logicalProcessors, int width, int height, int fps);

// Process-wide cache. One entry per (codec,w,h,fps); invalidated wholesale when
// the DXGI adapter LUID changes underneath us (eGPU swap, driver reinstall,
// switchable-graphics flip).
class EncoderCapacityCache {
 public:
  static EncoderCapacityCache& instance();

  // NON-BLOCKING. Safe at the recording-arm call site (which runs under
  // coreMutex): a leaf-mutex map read, no COM, no driver calls, no waiting.
  // A miss returns status Pending and ALSO kicks the background probe, so the
  // next arm is warm.
  ProbedEncoderCapacity lookup(const EncoderProbeKey& key);

  // #1042: BOUNDED WAIT for a probe that is ALREADY IN FLIGHT for `key`, for the
  // recording-arm call site only. `configureRecording` kicks the probe for the
  // real workload; an operator who hits Record about two seconds later used to
  // find it still running, so placement decided on the unprobed fallback and the
  // late result was then discarded as overlapping the live take. Call this
  // BEFORE setRecordingActive. It NEVER starts a probe (a cold cache with no
  // configure returns NotStarted at once). The result says how long it blocked
  // and why it stopped, so the caller words the snapshot from the outcome.
  enum class ArmWaitOutcome {
    NotStarted,  // no probe in flight for this workload: nothing was waited for
    Cached,      // the answer was already cached/pinned, or the probe finished while waiting
    TimedOut,    // the bound elapsed with the probe still running
    Discarded,   // the probe finished but its result was thrown away (live encoding overlapped)
    Preempted,   // #1656: Record cancelled the in-flight probe; it re-runs when idle
  };
  struct ArmWait {
    std::int64_t waitedMs = 0;
    ArmWaitOutcome outcome = ArmWaitOutcome::NotStarted;
    // preemptProbe only: the take's recording hold (#1636 token), taken under the
    // same lock that preempts, so the probe can never see the take as not live.
    // The caller releases it with releaseRecordingToken at Stop.
    std::uint64_t recordingToken = 0;
  };
  ArmWait awaitProbe(const EncoderProbeKey& key);
  // #1656 (owner ruling 2026-12-27): a Record request PREEMPTS a probe in flight
  // for its workload instead of waiting for it (the wait held the writer open by
  // up to 5 s, and every frame meanwhile had to be held or lost). Never blocks:
  // returns Cached for a cached answer, Preempted when it cancelled a probe,
  // NotStarted otherwise. It marks the recording active, which stops the probe
  // at its next session and discards its result; the preempted workload is
  // probed again once probing has been allowed (recording stopped, no live
  // encoders) for the idle re-probe delay, so back-to-back takes do not each
  // restart and preempt it. Placement meanwhile uses the assumed capacity,
  // loudly (#935).
  ArmWait preemptProbe(const EncoderProbeKey& key);
  // #1656: how long probing must stay allowed before a preempted probe re-runs.
  static constexpr std::chrono::milliseconds kIdleReprobeDelay{5000};
  void setIdleReprobeDelayForTesting(std::chrono::milliseconds delay);
  // True while any thread is blocked inside awaitProbe (published so an operator
  // sees "waiting for encoder capacity probe" instead of a silent pause).
  // PROCESS-GLOBAL: it is not tied to one sink, which is correct while there is
  // exactly one encoder sink per core. Revisit if a second sink can arm.
  bool armWaitInProgress() const { return armWaiters_.load(std::memory_order_acquire) > 0; }
  void setArmWaitForTesting(std::chrono::milliseconds wait);

  // Start (or refresh) the background probe for `key`. Returns immediately.
  // Call it as early as the workload is known — sink construction for the
  // default profile, configureRecording for the real one — so the first arm of
  // a session finds a warm cache.
  void prewarm(const EncoderProbeKey& key);

  // Drop everything (device loss, adapter change, tests).
  void invalidate();

  // Suppress probing while a recording is live: the probe transiently occupies
  // hardware encoder sessions, which must never compete with a running show.
  void setRecordingActive(bool active);
  // #1636: a recording take's hold on "a show is live", as a token. Release
  // clears only that take's hold, so a sink destroyed late (its take never
  // stopped) cannot re-enable probing while a NEW take is recording. Release
  // of a token that is not held (already released, or 0) does nothing.
  [[nodiscard]] uint64_t acquireRecordingToken();
  void releaseRecordingToken(uint64_t token);
  // GPU output encoders also occupy sessions. A probe must not reinterpret
  // the remaining slots as the machine's total capacity while streaming.
  void beginLiveEncoding();
  void endLiveEncoding();
  // GPU output encoders (MediaFoundationGpuVideoEncoder instances) started in
  // this process and not yet stopped, and whether a recording is live. Leaf
  // mutex read; for status reporting only (remote multiview spike).
  unsigned liveEncoderCount();
  bool recordingActive();
  bool probingAllowed();
  bool probeInFlightForTesting();

  // Test seam: replace the platform probe. Mirrors StillMediaFrameCache's
  // injectable decoder so the cache and the decision logic are testable with no
  // GPU present.
  using ProbeFn = std::function<ProbedEncoderCapacity(const EncoderProbeKey&)>;
  void setProbeFunctionForTesting(ProbeFn fn);

  // Test seam: pin the answer SYNCHRONOUSLY for every workload, so a test that
  // arms a recording is not racing a background thread (or depending on the
  // GPU in the machine running CI). Structural, like
  // MediaCore::setStillImageDecoderForTest: no env var, command or wire field
  // reaches it. Pass nullptr to clear.
  void setForcedCapacityForTesting(const ProbedEncoderCapacity* capacity);

 private:
  EncoderCapacityCache() = default;

  void startProbeLocked(const EncoderProbeKey& key);

  std::mutex mutex_;
  std::condition_variable probeSettled_;
  std::atomic<int> armWaiters_{0};
  std::chrono::milliseconds armWait_{5000};
  std::map<EncoderProbeKey, ProbedEncoderCapacity> cache_;
  std::map<EncoderProbeKey, bool> inFlight_;
  // #1656: workloads whose probe a Record preempted; re-probed once probing has
  // been allowed for idleReprobeDelay_ (one timer thread at a time).
  std::set<EncoderProbeKey> preempted_;
  void restartPreemptedLocked();
  void becameIdleLocked();
  void ensureIdleTimerLocked();
  std::chrono::milliseconds idleReprobeDelay_{kIdleReprobeDelay};
  std::chrono::steady_clock::time_point idleSince_{};
  std::condition_variable idleTimerCv_;
  bool idleTimerRunning_ = false;
  std::uint64_t observedAdapterLuid_ = 0;
  bool haveObservedAdapter_ = false;
  bool recordingActive_ = false;      // setRecordingActive (legacy callers)
  std::set<uint64_t> recordingTokens_;  // acquireRecordingToken holds
  uint64_t nextRecordingToken_ = 1;
  bool recordingLiveLocked() const { return recordingActive_ || !recordingTokens_.empty(); }
  unsigned liveEncoders_ = 0;
  uint64_t activityEpoch_ = 0, cacheEpoch_ = 0;
  bool forcedCapacityActive_ = false;
  ProbedEncoderCapacity forcedCapacity_;
  ProbeFn probeFn_;
};

// The platform probe itself. Windows + COREVIDEO_WITH_MF_ENCODER does the real
// DXGI/MFT work; every other configuration returns status Disabled. Exposed so
// a diagnostic command could call it directly — but NEVER from a hot path.
ProbedEncoderCapacity probeEncoderCapacity(const EncoderProbeKey& key);

}  // namespace corevideo::modules
