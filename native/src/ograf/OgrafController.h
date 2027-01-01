#pragma once

// OGraf lane 2 Task 5: the core's OGraf controller (spec §8.3-§8.4). It owns the
// package catalog, the 4 Program + 4 Preview targets' instances, paired
// Preview/Program loads and crash recovery. Commands never block: each returns
// at once with an actionSeq, and the graphic's outcome arrives later through
// onActionResult and the snapshot's recentActions.
//
// The controller does not spawn processes itself. It drives an IOgrafTargetHost
// (production: BrowserSourceHostAdapter's OGraf targets, each with its own
// control pipe; tests: a fake) and hears back through onChannelMessage,
// onHostGeneration and onHostGaveUp, all on the adapter's supervisor thread.
//
// Status codes decided here before a graphic is called:
//   400 invalid data or params (with the JSON path), 404 unknown graphic,
//   instance, target or custom action, 409 duplicate instance id, 503 target
//   unavailable / memory / instance cap, 500 renderer lost mid-action,
//   504 timeout. Codes from the graphic pass through; a thrown error is 550.

#include "core/SystemMemoryPolicy.h"
#include "ograf/OgrafCatalog.h"
#include "rpc/Json.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace corevideo::ograf {

inline constexpr int kOgrafProgramTargets = 4, kOgrafPreviewTargets = 4, kOgrafMaxInstancesPerTarget = 16;
inline constexpr int64_t kOgrafReadyWaitMs = 15000, kOgrafDisposeTimeoutMs = 3000;
inline constexpr int kOgrafRecentActions = 8;
// The harness answers its own timeouts (10 s load, 30 s action, harness.mjs);
// the core's backstop adds this margin for a result that never arrives at all.
inline constexpr int64_t kOgrafLoadTimeoutMs = 10000, kOgrafActionTimeoutMs = 30000, kOgrafBackstopMarginMs = 5000;

enum class InstanceState { Loading, Ready, Playing, Stopped, Recovering, Error };
const char* instanceStateName(InstanceState state);

struct ActionOutcome {
  uint64_t seq = 0;
  std::string method;  // "load" | "playAction" | "stopAction" | "updateAction" | "customAction" | "dispose"
  int statusCode = 0;
  std::string statusMessage;
  std::optional<int> currentStep;
};

struct CommandResult {
  bool ok = false;
  int statusCode = 0;  // 202 accepted (the outcome follows), else the refusal
  std::string statusMessage;
  std::string instanceId;
  std::string pairedInstanceId;
  uint64_t actionSeq = 0;
};

// What the controller needs from the process side (one host per target).
class IOgrafTargetHost {
 public:
  virtual ~IOgrafTargetHost() = default;
  // Starts the target's host at this size (a running one is restarted at it).
  virtual bool start(const std::string& targetId, int width, int height, std::string& error) = 0;
  virtual void stop(const std::string& targetId) = 0;
  // One frame to the target's current host; false when it has no channel.
  virtual bool send(const std::string& targetId, const std::string& json) = 0;
};

class OgrafController {
 public:
  using Clock = std::function<int64_t()>;
  using MemoryProbe = std::function<core::SystemMemoryLevel(uint64_t& freeMb)>;

  OgrafController(std::shared_ptr<OgrafCatalog> catalog, IOgrafTargetHost& host, Clock clock, MemoryProbe memory);

  // Sources (the first one warms program-1 and preview-1, so the first Cue is not a host start).
  CommandResult addSource(const std::string& path);
  CommandResult removeSource(const std::string& sourceId);

  CommandResult load(const std::string& target, const std::string& graphicId, const rpc::Json& data,
                     const std::string& revision, const std::string& instanceId /* "" = assign */);
  CommandResult play(const std::string& instanceId, std::optional<int> gotoStep, std::optional<int> delta,
                     bool skipAnimation);
  CommandResult stop(const std::string& instanceId, bool skipAnimation);
  CommandResult update(const std::string& instanceId, const rpc::Json& data, bool skipAnimation);
  CommandResult custom(const std::string& instanceId, const std::string& actionId, const rpc::Json& payload,
                       bool skipAnimation);
  CommandResult dispose(const std::string& instanceId);
  CommandResult clear(const std::string& target /* "" = all */);

  // Restarts every started target at the new size; their instances recover.
  void onCanvasSize(int width, int height, double fps);
  // Supervisor thread: timeouts and the catalog rescan.
  void tick(int64_t nowMs);

  // From the adapter (supervisor thread).
  void onChannelMessage(const std::string& targetId, const std::string& json);
  // A host process for the target started (generation 1 = first start; later = a respawn).
  void onHostGeneration(const std::string& targetId, uint64_t generation);
  void onHostGaveUp(const std::string& targetId, const std::string& reason);
  // Per-target renderer telemetry the snapshot shows (set by the adapter).
  struct TargetTelemetry {
    std::string health;  // "idle" | "starting" | "live" | "failed"
    std::string lastError;
    uint64_t generation = 0;
    int64_t framesPainted = 0, framesHeld = 0, framesLate = 0, framesDropped = 0;
    int restartCount = 0;
  };
  void setTargetTelemetry(const std::string& targetId, const TargetTelemetry& telemetry);

  // The targets whose host is started, by kind ("program" | "preview"), in index order.
  std::vector<std::string> liveTargets(const std::string& kind) const;

  rpc::Json snapshotNode() const;
  std::function<void(const std::string& instanceId, const ActionOutcome&)> onActionResult;

  static bool isTargetId(const std::string& targetId);

 private:
  struct Pending {
    uint64_t seq = 0;
    std::string instanceId;
    std::string method;
    int64_t deadlineMs = 0;
    bool recovery = false;
  };
  struct Instance {
    std::string instanceId, pairedInstanceId, graphicId, revision, target, moduleUrl;
    Package package;
    InstanceState state = InstanceState::Loading;
    std::optional<int> currentStep;
    rpc::Json data;
    std::optional<ActionOutcome> lastAction;
    std::deque<ActionOutcome> recentActions;
    int recoveries = 0;
    int64_t onAirSinceMs = 0;
    std::string error;
    bool shown = false;        // harness visibility
    bool played = false;       // a playAction reached it
    bool loadResolved = false; // load() answered 200
    bool isPreview = false;
    uint64_t loadSeq = 0;
    std::optional<ActionOutcome> heldLoadOutcome;  // a preview's load, until its Program pair resolves
    bool disposing = false;
    int64_t disposeDeadlineMs = 0;
    uint64_t disposeSeq = 0;
    // Recovery: what the instance returns to.
    bool recoverPlay = false;
    bool recoverShow = false;
  };
  struct Target {
    std::string id;
    bool started = false;
    bool ready = false;
    uint64_t generation = 0;
    int64_t startedAtMs = 0;
    std::vector<std::string> queue;  // frames waiting for ready
    std::string gaveUp;              // non-empty: the host gave up
    TargetTelemetry telemetry;
  };
  using Events = std::vector<std::pair<std::string, ActionOutcome>>;

  CommandResult loadLocked(const std::string& target, const std::string& graphicId, const rpc::Json& data,
                           const std::string& revision, const std::string& instanceId, bool isPairedProgram,
                           Events& events);
  bool ensureTargetLocked(const std::string& targetId, std::string& error);
  void sendLocked(const std::string& targetId, const std::string& json);
  uint64_t sendActionLocked(Instance& instance, const std::string& method, rpc::Json params, int64_t timeoutMs,
                            bool recovery = false);
  void sendLoadLocked(Instance& instance, bool recovery);
  void sendShowLocked(Instance& instance, bool show);
  void sendDisposeLocked(Instance& instance);
  void recordLocked(Instance& instance, const ActionOutcome& outcome, Events& events);
  void resolvePairLocked(Instance& preview, Events& events);
  void failInstanceLocked(Instance& instance, const std::string& reason);
  void handleResultLocked(const rpc::Json& message, Events& events);
  void removeInstanceLocked(const std::string& instanceId);
  void fire(const Events& events);
  Instance* findLocked(const std::string& instanceId);
  int countOnTargetLocked(const std::string& targetId) const;

  std::shared_ptr<OgrafCatalog> catalog_;
  IOgrafTargetHost& host_;
  Clock clock_;
  MemoryProbe memory_;
  mutable std::mutex mutex_;
  std::map<std::string, Target> targets_;
  std::map<std::string, Instance> instances_;
  std::map<uint64_t, Pending> pending_;
  uint64_t nextSeq_ = 1;
  int width_ = 1920, height_ = 1080;
  double fps_ = 60.0;
  bool warmed_ = false;
};

}  // namespace corevideo::ograf
