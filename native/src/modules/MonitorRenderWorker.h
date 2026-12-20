#pragma once

#include "modules/Interfaces.h"
#include "modules/MonitorInputCache.h"
#include "modules/MonitorCaptureCadence.h"
#include "modules/LogHeartbeatPolicy.h"
#include "core/BoundedAsyncLog.h"
#include "core/ComApartmentLifetime.h"
#include "core/ScopedVideoScheduling.h"
#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>

namespace corevideo::modules {

// A single monitor owner and one replaceable pending job. The producer never
// waits for GPU work, allocation, export, or backend destruction. Large payloads
// and old leases are released outside the mailbox lock.
class MonitorRenderWorker {
 public:
  enum class DeadlineRole { None, Monitor, ProgramCopy };
  using Render = std::function<MonitorRenderResult(const MonitorRenderRequest&)>;
  struct MaintenanceResult {
    bool pending = false;
    std::optional<ProgramDisplayObservation> programDisplay;
  };
  using Maintenance = std::function<MaintenanceResult()>;
  static constexpr auto RetryInterval = std::chrono::milliseconds(2);
  static constexpr int MaxRetries = 120;  // ~240 ms of polling per job, then the next submission decides
  explicit MonitorRenderWorker(Render render, std::function<void()> initialize = {}, Maintenance maintenance = {}, bool prepareInputs = true,
                               DeadlineRole deadlineRole = DeadlineRole::None)
      : thread_([this, render = std::move(render), initialize = std::move(initialize), maintenance = std::move(maintenance), prepareInputs, deadlineRole]() mutable {
          run(render, initialize, maintenance, prepareInputs, deadlineRole);
        }) {}
  ~MonitorRenderWorker() {
    cancellation_->stopped.store(true, std::memory_order_relaxed);
    { std::lock_guard<std::mutex> lock(mutex_); stopping_ = true; }
    changed_.notify_one();
    initialized_.notify_all();
    if (thread_.joinable()) thread_.join(); // compositor shutdown, never a render tick
  }
  // Startup only, before the production cadence is anchored. submit() never
  // waits. The monitor device must exist before pools prepare its imports.
  bool waitForInitialization(std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(mutex_);
    return initialized_.wait_for(lock, timeout, [this] { return initializationComplete_ || stopping_; }) &&
        initializationComplete_ && readiness_ == "ready";
  }
  void submit(MonitorRenderRequest request) {
    request.submittedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    if (!request.multiviewActive) cancellation_->epoch.fetch_add(1, std::memory_order_relaxed);
    request.cancellation = cancellation_;
    request.cancellationEpoch = cancellation_->epoch.load(std::memory_order_relaxed);
    auto next = std::make_shared<const MonitorRenderRequest>(std::move(request));
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (stopping_) return;
      if (pending_) ++superseded_;
      pending_.swap(next);
      ++submitted_;
    }
    changed_.notify_one();
  }
  // Runs the maintenance callback once on the owner thread soon, even with no job
  // pending (an owner-side change the backend must apply while monitors are idle).
  // Never waits for it.
  void requestMaintenance() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (stopping_) return;
      maintenanceRequested_ = true;
    }
    changed_.notify_one();
  }
  void refuse() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++failed_;
    readiness_ = "degraded";
    failureReason_ = "monitor-frame-admission";
  }
  std::shared_ptr<const MonitorRenderResult> latest() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return result_;
  }
  MonitorRenderDiagnostics diagnostics() const {
    std::lock_guard<std::mutex> lock(mutex_);
    MonitorRenderDiagnostics result{true, submitted_, completed_, superseded_, failed_, pending_ ? 1 : 0,
        result_ ? result_->sequence : 0, result_ ? result_->workMs : 0};
    result.requestedMode = result.effectiveMode = "isolated";
    result.selectionSource = "constructor";
    result.readiness = readiness_;
    result.failureReason = failureReason_;
    if (result_) {
      result.readyInputs = result_->readyInputs; result.heldInputs = result_->heldInputs;
      result.unavailableInputs = result_->unavailableInputs;
      result.retainedInputs = result_->retainedInputs; result.retainedInputBytes = result_->retainedInputBytes;
      result.retentionRefusals = result_->retentionRefusals;
    }
    return result;
  }
 private:
  bool maintain(Maintenance& maintenance) {
    if (!maintenance) return false;
    try {
      auto observation = maintenance(); // GPU owner only, never under the mailbox mutex.
      auto previous = latest();
      if (observation.programDisplay && previous) {
        const auto& old = previous->programDisplayReader;
        const auto& current = *observation.programDisplay;
        if (old.readerEpoch != current.readerEpoch || old.completedCopies != current.completedCopies ||
            old.gpuReadinessDeadlineMisses != current.gpuReadinessDeadlineMisses ||
            old.traceCaptureFailures != current.traceCaptureFailures ||
            old.state != current.state || old.incidentTrace != current.incidentTrace) {
          auto updated = std::make_shared<MonitorRenderResult>(*previous);
          updated->programDisplayReader = std::move(*observation.programDisplay);
          std::shared_ptr<const MonitorRenderResult> immutable = std::move(updated);
          { std::lock_guard<std::mutex> lock(mutex_); result_.swap(immutable); }
          // Previous metadata/leases are released outside the mailbox lock.
        }
      }
      return observation.pending;
    } catch (...) {
      std::lock_guard<std::mutex> lock(mutex_);
      ++failed_; readiness_ = "degraded"; failureReason_ = "monitor-retirement";
      return false;
    }
  }
  void run(Render& render, std::function<void()>& initialize, Maintenance& maintenance, bool prepareInputs, DeadlineRole deadlineRole) {
    core::ComApartmentLifetime apartment;
    struct ReleaseBackend {
      Render& render; Maintenance& maintenance;
      ~ReleaseBackend() { maintenance = {}; render = {}; }
    } release{render, maintenance};
    if (initialize) {
      try {
        initialize();
        std::lock_guard<std::mutex> lock(mutex_);
        if (failed_ == 0) readiness_ = "ready";
      }
      catch (...) {
        std::lock_guard<std::mutex> lock(mutex_);
        ++failed_;
        readiness_ = "degraded";
        failureReason_ = "monitor-initialization";
      }
      initialize = {};
    } else {
      std::lock_guard<std::mutex> lock(mutex_);
      if (failed_ == 0) readiness_ = "ready";
    }
    // Device/shader setup is outside the production cadence. Register only the
    // deadline-bearing owner threads before announcing readiness; grade previews
    // keep ordinary scheduling. Teardown reverts on this same owner thread.
    std::optional<core::ScopedVideoScheduling> scheduling;
    if (deadlineRole != DeadlineRole::None)
      scheduling.emplace(deadlineRole == DeadlineRole::ProgramCopy ? "program-monitor-copy" : "monitor-presentation");
    { std::lock_guard<std::mutex> lock(mutex_); initializationComplete_ = true; }
    initialized_.notify_all();
    // #1064: the status line goes out on a failure or readiness change, else
    // once per LogHeartbeatPolicy::kKeepalive. Every 2 s it was 94 % of the
    // bounded core log and evicted a show's evidence within hours.
    auto lastLog = std::chrono::steady_clock::now();
    bool everLogged = false;
    uint64_t loggedFailed = 0;
    std::string loggedReadiness;
    MonitorInputCache inputs;
    MonitorCaptureCadence captureCadence;
    bool retirementPending = false;
    // A result that asked to be retried (retrySoon: an authored preview waiting
    // on an asynchronous compile, raster or export) re-runs the same request
    // every RetryInterval until it settles or a newer job replaces it, at most
    // MaxRetries times. Without this, each asynchronous hop cost one producer
    // submission (a render tick). Workers that never set retrySoon are unchanged.
    std::shared_ptr<const MonitorRenderRequest> retry;
    int retries = 0;
    for (;;) {
      std::shared_ptr<const MonitorRenderRequest> job;
      {
        std::unique_lock<std::mutex> lock(mutex_);
        if (retirementPending || retry)
          changed_.wait_for(lock, retirementPending ? std::chrono::milliseconds(1) : RetryInterval,
                            [this] { return stopping_ || pending_ || maintenanceRequested_; });
        else changed_.wait(lock, [this] { return stopping_ || pending_ || maintenanceRequested_; });
        if (stopping_) return;
        job.swap(pending_);
        maintenanceRequested_ = false;  // a job is always followed by maintenance below
      }
      if (job) { retry.reset(); retries = 0; }
      else if (retry) job = std::move(retry);
      if (!job) { retirementPending = maintain(maintenance); continue; }
      const auto start = std::chrono::steady_clock::now();
      try {
        auto prepared = *job;
        prepared.workerStartedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(start.time_since_epoch()).count();
        MonitorRenderResult observation;
        if (prepareInputs) {
          captureCadence.prepare(prepared);
          inputs.prepare(prepared, observation);
        }
        prepared.inputsPreparedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        auto result = std::make_shared<MonitorRenderResult>(render(prepared));
        result->readyInputs = observation.readyInputs; result->heldInputs = observation.heldInputs;
        result->unavailableInputs = observation.unavailableInputs;
        result->retainedInputs = observation.retainedInputs; result->retainedInputBytes = observation.retainedInputBytes;
        result->retentionRefusals = observation.retentionRefusals;
        result->inputs = std::move(observation.inputs);
        result->sequence = job->sequence;
        result->workMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        if (result->retrySoon && retries < MaxRetries) { retry = job; ++retries; }
        else { retry.reset(); retries = 0; }
        std::shared_ptr<const MonitorRenderResult> immutable;
        {
          std::lock_guard<std::mutex> lock(mutex_);
          result->completedAtNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
              std::chrono::steady_clock::now().time_since_epoch()).count();
          immutable = std::move(result);
          result_.swap(immutable);
          ++completed_;
          readiness_ = "ready";
          failureReason_.clear();
        }
      } catch (...) {
        std::lock_guard<std::mutex> lock(mutex_);
        ++failed_;
        readiness_ = "degraded";
        failureReason_ = "monitor-render";
      }
      retirementPending = maintain(maintenance);
      const auto now = std::chrono::steady_clock::now();
      {
        uint64_t submitted, superseded, completed, failed;
        double workMs;
        std::string readiness;
        {
          std::lock_guard<std::mutex> lock(mutex_);
          submitted = submitted_; superseded = superseded_; completed = completed_;
          failed = failed_;
          workMs = result_ ? result_->workMs : 0;
          readiness = readiness_;
        }
        const bool changed = failed != loggedFailed || readiness != loggedReadiness;
        if (LogHeartbeatPolicy::due(everLogged, now - lastLog, changed)) {
          core::nativeLogf("[monitor-worker] submitted=%llu completed=%llu superseded=%llu failed=%llu last_work_ms=%.3f readiness=%s capacity=1 presentationVerified=0\n",
              static_cast<unsigned long long>(submitted), static_cast<unsigned long long>(completed),
              static_cast<unsigned long long>(superseded), static_cast<unsigned long long>(failed), workMs,
              readiness.c_str());
          lastLog = now; everLogged = true; loggedFailed = failed; loggedReadiness = readiness;
        }
      }
    }
  }
  mutable std::mutex mutex_;
  std::condition_variable changed_;
  std::condition_variable initialized_;
  bool initializationComplete_ = false;
  std::shared_ptr<const MonitorRenderRequest> pending_;
  std::shared_ptr<const MonitorRenderResult> result_;
  bool stopping_ = false;
  bool maintenanceRequested_ = false;
  uint64_t submitted_ = 0, superseded_ = 0, completed_ = 0, failed_ = 0;
  std::string readiness_ = "starting", failureReason_;
  std::shared_ptr<MonitorCancellationState> cancellation_ = std::make_shared<MonitorCancellationState>();
  std::thread thread_;
};

} // namespace corevideo::modules
