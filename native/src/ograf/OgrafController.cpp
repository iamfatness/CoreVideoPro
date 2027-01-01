#include "ograf/OgrafController.h"

#include "ograf/OgrafSchema.h"

#include <algorithm>
#include <cstdio>
#include <random>

namespace corevideo::ograf {
namespace {

using rpc::Json;

const std::vector<std::string>& allTargets() {
  static const std::vector<std::string> targets = {"program-1", "program-2", "program-3", "program-4",
                                                   "preview-1", "preview-2", "preview-3", "preview-4"};
  return targets;
}

bool isPreviewTarget(const std::string& target) { return target.rfind("preview-", 0) == 0; }

std::string pairedProgramTarget(const std::string& previewTarget) {
  return "program-" + previewTarget.substr(std::string("preview-").size());
}

std::string assignInstanceId() {
  static std::mt19937_64 generator{std::random_device{}()};
  static const char* digits = "0123456789abcdef";
  std::string id = "og-";
  const uint64_t value = generator();
  for (int i = 0; i < 8; ++i) id += digits[(value >> (4 * i)) & 15];
  return id;
}

// The module URL of a graphic's main in its cached revision (percent-encoded per segment).
std::string moduleUrlFor(const Package& package) {
  std::string url = "/r/" + package.revision + "/";
  static const char* digits = "0123456789ABCDEF";
  for (const unsigned char c : package.manifest.getString("main")) {
    const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
                       c == '_' || c == '.' || c == '~' || c == '/';
    if (plain) {
      url += static_cast<char>(c);
    } else {
      url += '%';
      url += digits[c >> 4];
      url += digits[c & 15];
    }
  }
  return url;
}

std::string errorText(const SchemaError& error) {
  return error.path.empty() ? error.message : error.path + " " + error.message;
}

CommandResult refused(int code, std::string message) {
  CommandResult result;
  result.ok = false;
  result.statusCode = code;
  result.statusMessage = std::move(message);
  return result;
}

CommandResult accepted(const std::string& instanceId, uint64_t seq) {
  CommandResult result;
  result.ok = true;
  result.statusCode = 202;
  result.instanceId = instanceId;
  result.actionSeq = seq;
  return result;
}

// Shallow merge of an update's partial data into the last data (kept for recovery).
Json mergeData(const Json& base, const Json& update) {
  if (!base.isObject() || !update.isObject()) return update;
  Json::Object merged = base.asObject();
  for (const auto& [key, value] : update.asObject()) merged[key] = value;
  return Json(merged);
}

}  // namespace

const char* instanceStateName(InstanceState state) {
  switch (state) {
    case InstanceState::Loading: return "loading";
    case InstanceState::Ready: return "ready";
    case InstanceState::Playing: return "playing";
    case InstanceState::Stopped: return "stopped";
    case InstanceState::Recovering: return "recovering";
    case InstanceState::Error: return "error";
  }
  return "error";
}

bool OgrafController::isTargetId(const std::string& targetId) {
  const auto& targets = allTargets();
  return std::find(targets.begin(), targets.end(), targetId) != targets.end();
}

OgrafController::OgrafController(std::shared_ptr<OgrafCatalog> catalog, IOgrafTargetHost& host, Clock clock,
                                 MemoryProbe memory)
    : catalog_(std::move(catalog)), host_(host), clock_(std::move(clock)), memory_(std::move(memory)) {
  for (const auto& id : allTargets()) targets_[id].id = id;
}

CommandResult OgrafController::addSource(const std::string& path) {
  std::string error;
  const std::string id = catalog_->addSource(std::filesystem::path(std::u8string(path.begin(), path.end())), error);
  if (id.empty()) return refused(400, error);
  std::lock_guard lock(mutex_);
  if (!warmed_) {
    warmed_ = true;
    std::string ignored;
    ensureTargetLocked("program-1", ignored);
    ensureTargetLocked("preview-1", ignored);
  }
  CommandResult result;
  result.ok = true;
  result.statusCode = 200;
  result.statusMessage = id;
  return result;
}

CommandResult OgrafController::removeSource(const std::string& sourceId) {
  if (!catalog_->removeSource(sourceId)) return refused(404, "unknown source " + sourceId);
  CommandResult result;
  result.ok = true;
  result.statusCode = 200;
  return result;
}

bool OgrafController::ensureTargetLocked(const std::string& targetId, std::string& error) {
  Target& target = targets_[targetId];
  if (target.started) return true;
  if (!host_.start(targetId, width_, height_, error)) return false;
  target.started = true;
  target.ready = false;
  target.gaveUp.clear();
  target.startedAtMs = clock_();
  target.telemetry.health = "starting";
  return true;
}

void OgrafController::sendLocked(const std::string& targetId, const std::string& json) {
  Target& target = targets_[targetId];
  if (!target.ready) {
    target.queue.push_back(json);
    return;
  }
  if (!host_.send(targetId, json)) target.queue.push_back(json);
}

uint64_t OgrafController::sendActionLocked(Instance& instance, const std::string& method, Json params,
                                           int64_t timeoutMs, bool recovery) {
  const uint64_t seq = nextSeq_++;
  Json::Object message{{"op", Json("action")}, {"seq", Json(static_cast<double>(seq))},
                       {"instanceId", Json(instance.instanceId)}, {"method", Json(method)},
                       {"params", std::move(params)}};
  const Target& target = targets_[instance.target];
  const int64_t base = target.ready ? clock_() : target.startedAtMs + kOgrafReadyWaitMs;
  pending_[seq] = Pending{seq, instance.instanceId, method, base + timeoutMs + kOgrafBackstopMarginMs, recovery};
  sendLocked(instance.target, Json(message).stringify());
  return seq;
}

void OgrafController::sendLoadLocked(Instance& instance, bool recovery) {
  const uint64_t seq = nextSeq_++;
  instance.loadSeq = seq;
  Json::Object resolution{{"width", Json(width_)}, {"height", Json(height_)}};
  Json::Object characteristics{{"resolution", Json(resolution)}, {"frameRate", Json(fps_)}};
  Json::Object message{{"op", Json("load")},
                       {"seq", Json(static_cast<double>(seq))},
                       {"instanceId", Json(instance.instanceId)},
                       {"moduleUrl", Json(instance.moduleUrl)},
                       {"data", instance.data.isNull() ? Json(Json::Object{}) : instance.data},
                       {"renderCharacteristics", Json(characteristics)},
                       {"hidden", Json(true)}};
  const Target& target = targets_[instance.target];
  const int64_t base = target.ready ? clock_() : target.startedAtMs + kOgrafReadyWaitMs;
  pending_[seq] = Pending{seq, instance.instanceId, "load", base + kOgrafLoadTimeoutMs + kOgrafBackstopMarginMs, recovery};
  sendLocked(instance.target, Json(message).stringify());
}

void OgrafController::sendShowLocked(Instance& instance, bool show) {
  instance.shown = show;
  Json::Object message{{"op", Json(show ? "show" : "hide")}, {"instanceId", Json(instance.instanceId)}};
  sendLocked(instance.target, Json(message).stringify());
}

void OgrafController::sendDisposeLocked(Instance& instance) {
  const uint64_t seq = nextSeq_++;
  instance.disposing = true;
  instance.disposeSeq = seq;
  Json::Object message{{"op", Json("dispose")}, {"seq", Json(static_cast<double>(seq))},
                       {"instanceId", Json(instance.instanceId)},
                       {"timeoutMs", Json(static_cast<double>(kOgrafDisposeTimeoutMs))}};
  pending_[seq] = Pending{seq, instance.instanceId, "dispose", clock_() + kOgrafDisposeTimeoutMs + kOgrafBackstopMarginMs, false};
  sendLocked(instance.target, Json(message).stringify());
}

OgrafController::Instance* OgrafController::findLocked(const std::string& instanceId) {
  const auto it = instances_.find(instanceId);
  return it == instances_.end() ? nullptr : &it->second;
}

int OgrafController::countOnTargetLocked(const std::string& targetId) const {
  int count = 0;
  for (const auto& [id, instance] : instances_) count += instance.target == targetId ? 1 : 0;
  return count;
}

void OgrafController::recordLocked(Instance& instance, const ActionOutcome& outcome, Events& events) {
  instance.lastAction = outcome;
  instance.recentActions.push_back(outcome);
  while (instance.recentActions.size() > static_cast<size_t>(kOgrafRecentActions)) instance.recentActions.pop_front();
  events.emplace_back(instance.instanceId, outcome);
}

void OgrafController::failInstanceLocked(Instance& instance, const std::string& reason) {
  instance.state = InstanceState::Error;
  instance.error = reason;
  for (auto it = pending_.begin(); it != pending_.end();) {
    if (it->second.instanceId == instance.instanceId) it = pending_.erase(it);
    else ++it;
  }
}

void OgrafController::removeInstanceLocked(const std::string& instanceId) {
  for (auto it = pending_.begin(); it != pending_.end();) {
    if (it->second.instanceId == instanceId) it = pending_.erase(it);
    else ++it;
  }
  instances_.erase(instanceId);
}

void OgrafController::fire(const Events& events) {
  if (!onActionResult) return;
  for (const auto& [id, outcome] : events) onActionResult(id, outcome);
}

CommandResult OgrafController::load(const std::string& target, const std::string& graphicId, const Json& data,
                                    const std::string& revision, const std::string& instanceId) {
  Events events;
  CommandResult result;
  {
    std::lock_guard lock(mutex_);
    result = loadLocked(target, graphicId, data, revision, instanceId, false, events);
  }
  fire(events);
  return result;
}

CommandResult OgrafController::loadLocked(const std::string& target, const std::string& graphicId, const Json& data,
                                          const std::string& revision, const std::string& requestedId,
                                          bool isPairedProgram, Events& events) {
  (void)events;
  if (!isTargetId(target)) return refused(404, "unknown target " + target);
  const std::string instanceId = requestedId.empty() ? assignInstanceId() : requestedId;
  if (instances_.contains(instanceId)) return refused(409, "instance " + instanceId + " already exists");
  std::string refusal;
  const auto package = catalog_->resolveForLoad(graphicId, revision, TargetSpec{width_, height_, fps_}, refusal);
  if (!package) {
    const bool unknown = refusal.rfind("unknown graphic", 0) == 0 || refusal.rfind("revision ", 0) == 0;
    const bool unavailable = refusal == "source unreachable" || refusal.rfind("preparing media", 0) == 0 ||
                             refusal.rfind("media failed", 0) == 0 || refusal == "media copy missing" || refusal.find("changed while loading") != std::string::npos ||
                             refusal.rfind("revision cache", 0) == 0;
    return refused(unknown ? 404 : unavailable ? 503 : 400, refusal);
  }
  const Json payload = data.isNull() ? Json(Json::Object{}) : data;
  if (const auto* schema = package->manifest.get("schema")) {
    if (auto error = validateData(payload, *schema, false)) return refused(400, errorText(*error));
  }
  const bool preview = isPreviewTarget(target);
  const std::string programTarget = preview ? pairedProgramTarget(target) : target;
  if (countOnTargetLocked(target) >= kOgrafMaxInstancesPerTarget)
    return refused(503, "target " + target + " is full (" + std::to_string(kOgrafMaxInstancesPerTarget) + ")");
  if (preview && countOnTargetLocked(programTarget) >= kOgrafMaxInstancesPerTarget)
    return refused(503, "target " + programTarget + " is full (" + std::to_string(kOgrafMaxInstancesPerTarget) + ")");
  const bool needsHost = !targets_[target].started || (preview && !targets_[programTarget].started);
  if (needsHost && memory_) {
    uint64_t freeMb = 0;
    const auto level = memory_(freeMb);
    if (level == core::SystemMemoryLevel::Low || level == core::SystemMemoryLevel::Critical)
      return refused(503, "memory low: " + std::to_string(freeMb) + " MB free");
  }
  for (const auto& t : preview ? std::vector<std::string>{target, programTarget} : std::vector<std::string>{target}) {
    if (!targets_[t].gaveUp.empty()) return refused(503, t + ": " + targets_[t].gaveUp);
    std::string error;
    if (!ensureTargetLocked(t, error)) return refused(503, "target " + t + " unavailable: " + error);
  }

  Instance instance;
  instance.instanceId = instanceId;
  instance.graphicId = graphicId;
  instance.revision = package->revision;
  instance.target = target;
  instance.package = *package;
  instance.moduleUrl = moduleUrlFor(*package);
  instance.data = payload;
  instance.isPreview = preview;
  instance.state = InstanceState::Loading;
  auto& stored = instances_[instanceId] = std::move(instance);
  sendLoadLocked(stored, false);
  CommandResult result = accepted(instanceId, stored.loadSeq);

  if (preview && !isPairedProgram) {
    // Spec §8.3 parity: the same graphic, data and revision, hidden on Program.
    const std::string pairedId = instanceId + ".pgm";
    Events ignored;
    const CommandResult paired =
        loadLocked(programTarget, graphicId, payload, package->revision, pairedId, true, ignored);
    if (!paired.ok) {
      removeInstanceLocked(instanceId);
      return refused(503, "Program could not load " + graphicId + ": " + paired.statusMessage);
    }
    instances_[instanceId].pairedInstanceId = pairedId;
    instances_[pairedId].pairedInstanceId = instanceId;
    result.pairedInstanceId = pairedId;
  }
  return result;
}

CommandResult OgrafController::play(const std::string& instanceId, std::optional<int> gotoStep,
                                    std::optional<int> delta, bool skipAnimation) {
  std::lock_guard lock(mutex_);
  Instance* instance = findLocked(instanceId);
  if (!instance || instance->disposing) return refused(404, "unknown instance " + instanceId);
  if (instance->state == InstanceState::Error) return refused(503, instance->error);
  Json::Object params{{"skipAnimation", Json(skipAnimation)}};
  if (gotoStep) params["goto"] = Json(*gotoStep);
  if (delta) params["delta"] = Json(*delta);
  // A Program instance is loaded hidden: it shows with its first playAction.
  if (!instance->shown && !instance->isPreview) sendShowLocked(*instance, true);
  instance->played = true;
  const uint64_t seq = sendActionLocked(*instance, "playAction", Json(params), kOgrafActionTimeoutMs);
  return accepted(instanceId, seq);
}

CommandResult OgrafController::stop(const std::string& instanceId, bool skipAnimation) {
  std::lock_guard lock(mutex_);
  Instance* instance = findLocked(instanceId);
  if (!instance || instance->disposing) return refused(404, "unknown instance " + instanceId);
  if (instance->state == InstanceState::Error) return refused(503, instance->error);
  const uint64_t seq = sendActionLocked(*instance, "stopAction",
                                        Json(Json::Object{{"skipAnimation", Json(skipAnimation)}}), kOgrafActionTimeoutMs);
  return accepted(instanceId, seq);
}

CommandResult OgrafController::update(const std::string& instanceId, const Json& data, bool skipAnimation) {
  std::lock_guard lock(mutex_);
  Instance* instance = findLocked(instanceId);
  if (!instance || instance->disposing) return refused(404, "unknown instance " + instanceId);
  if (instance->state == InstanceState::Error) return refused(503, instance->error);
  if (const auto* schema = instance->package.manifest.get("schema")) {
    if (auto error = validateData(data, *schema, true)) return refused(400, errorText(*error));
  }
  instance->data = mergeData(instance->data, data);
  const uint64_t seq = sendActionLocked(
      *instance, "updateAction", Json(Json::Object{{"data", data}, {"skipAnimation", Json(skipAnimation)}}),
      kOgrafActionTimeoutMs);
  return accepted(instanceId, seq);
}

CommandResult OgrafController::custom(const std::string& instanceId, const std::string& actionId, const Json& payload,
                                      bool skipAnimation) {
  std::lock_guard lock(mutex_);
  Instance* instance = findLocked(instanceId);
  if (!instance || instance->disposing) return refused(404, "unknown instance " + instanceId);
  if (instance->state == InstanceState::Error) return refused(503, instance->error);
  const Json* action = nullptr;
  if (const auto* actions = instance->package.manifest.get("customActions"); actions && actions->isArray()) {
    for (const auto& candidate : actions->asArray())
      if (candidate.getString("id") == actionId) action = &candidate;
  }
  if (!action) return refused(404, "unknown custom action " + actionId);
  if (const auto* schema = action->get("schema"); schema && schema->isObject()) {
    if (auto error = validateData(payload.isNull() ? Json(Json::Object{}) : payload, *schema, false))
      return refused(400, errorText(*error));
  }
  const uint64_t seq = sendActionLocked(
      *instance, "customAction",
      Json(Json::Object{{"id", Json(actionId)}, {"payload", payload}, {"skipAnimation", Json(skipAnimation)}}),
      kOgrafActionTimeoutMs);
  return accepted(instanceId, seq);
}

CommandResult OgrafController::dispose(const std::string& instanceId) {
  std::lock_guard lock(mutex_);
  Instance* instance = findLocked(instanceId);
  if (!instance) return refused(404, "unknown instance " + instanceId);
  if (!instance->disposing) sendDisposeLocked(*instance);
  // A Preview's hidden Program pair goes with it unless it was played (it is then on air).
  if (Instance* pair = findLocked(instance->pairedInstanceId); pair && instance->isPreview && !pair->played &&
                                                               !pair->disposing)
    sendDisposeLocked(*pair);
  return accepted(instanceId, instance->disposeSeq);
}

CommandResult OgrafController::clear(const std::string& target) {
  if (!target.empty() && !isTargetId(target)) return refused(404, "unknown target " + target);
  std::lock_guard lock(mutex_);
  for (auto& [id, instance] : instances_) {
    if ((target.empty() || instance.target == target) && !instance.disposing) sendDisposeLocked(instance);
  }
  CommandResult result;
  result.ok = true;
  result.statusCode = 202;
  return result;
}

void OgrafController::resolvePairLocked(Instance& preview, Events& events) {
  if (!preview.heldLoadOutcome) return;
  Instance* program = findLocked(preview.pairedInstanceId);
  ActionOutcome outcome = *preview.heldLoadOutcome;
  if (program && !program->loadResolved && program->state != InstanceState::Error) return;  // still waiting
  preview.heldLoadOutcome.reset();
  if (!program || program->state == InstanceState::Error) {
    outcome.statusCode = 503;
    outcome.statusMessage = "Program could not load " + preview.graphicId + ": " +
                            (program ? program->error : std::string("Program instance gone"));
    recordLocked(preview, outcome, events);
    sendDisposeLocked(preview);
    failInstanceLocked(preview, outcome.statusMessage);
    preview.disposing = true;
    return;
  }
  preview.loadResolved = true;
  preview.state = InstanceState::Ready;
  sendShowLocked(preview, true);
  recordLocked(preview, outcome, events);
}

void OgrafController::handleResultLocked(const Json& message, Events& events) {
  const auto seq = static_cast<uint64_t>(message.getNumber("seq", 0));
  const auto it = pending_.find(seq);
  if (it == pending_.end()) return;  // late (after a backstop or a respawn): already answered
  const Pending pending = it->second;
  pending_.erase(it);
  Instance* instance = findLocked(pending.instanceId);
  if (!instance) return;
  ActionOutcome outcome;
  outcome.seq = seq;
  outcome.method = pending.method;
  outcome.statusCode = static_cast<int>(message.getNumber("statusCode", 500));
  outcome.statusMessage = message.getString("statusMessage");
  if (const auto* step = message.get("currentStep"); step && step->isNumber())
    outcome.currentStep = static_cast<int>(step->asNumber());
  const bool ok = outcome.statusCode >= 200 && outcome.statusCode < 300;

  if (pending.method == "dispose") {
    recordLocked(*instance, outcome, events);
    removeInstanceLocked(pending.instanceId);
    return;
  }
  if (pending.recovery) {
    if (!ok) {
      recordLocked(*instance, outcome, events);
      failInstanceLocked(*instance, "recovery failed: " + outcome.statusMessage);
      return;
    }
    if (pending.method == "load") {
      instance->loadResolved = true;
      if (instance->recoverPlay) {
        Json::Object params{{"goto", Json(instance->currentStep.value_or(0))}, {"skipAnimation", Json(true)}};
        sendActionLocked(*instance, "playAction", Json(params), kOgrafActionTimeoutMs, true);
        return;
      }
      instance->state = instance->played ? InstanceState::Stopped : InstanceState::Ready;
    } else {
      instance->state = InstanceState::Playing;
      if (outcome.currentStep) instance->currentStep = outcome.currentStep;
    }
    if (instance->recoverShow) sendShowLocked(*instance, true);
    instance->error.clear();
    return;
  }

  if (pending.method == "load") {
    if (!ok) {
      instance->error = outcome.statusMessage;
      instance->state = InstanceState::Error;
      if (instance->isPreview) {
        recordLocked(*instance, outcome, events);
        if (Instance* pair = findLocked(instance->pairedInstanceId); pair && !pair->disposing) sendDisposeLocked(*pair);
        removeInstanceLocked(pending.instanceId);
        return;
      }
      recordLocked(*instance, outcome, events);
      const std::string pairedPreview = instance->pairedInstanceId;
      removeInstanceLocked(pending.instanceId);  // the harness already unmounted it
      if (Instance* preview = findLocked(pairedPreview); preview && preview->heldLoadOutcome) {
        // resolvePairLocked sees the pair gone; give it the reason.
        ActionOutcome held = *preview->heldLoadOutcome;
        preview->heldLoadOutcome.reset();
        held.statusCode = 503;
        held.statusMessage = "Program could not load " + preview->graphicId + ": " + outcome.statusMessage;
        recordLocked(*preview, held, events);
        sendDisposeLocked(*preview);
        failInstanceLocked(*preview, held.statusMessage);
        preview->disposing = true;
      } else if (Instance* waiting = findLocked(pairedPreview); waiting && !waiting->loadResolved) {
        waiting->error = "Program could not load " + waiting->graphicId + ": " + outcome.statusMessage;
      }
      return;
    }
    if (instance->isPreview && !instance->pairedInstanceId.empty()) {
      instance->heldLoadOutcome = outcome;
      resolvePairLocked(*instance, events);
      return;
    }
    instance->loadResolved = true;
    instance->state = InstanceState::Ready;
    recordLocked(*instance, outcome, events);
    if (Instance* preview = findLocked(instance->pairedInstanceId); preview && preview->isPreview)
      resolvePairLocked(*preview, events);
    return;
  }

  recordLocked(*instance, outcome, events);
  if (!ok) return;  // the instance keeps its state; the outcome carries the reason
  if (outcome.currentStep) instance->currentStep = outcome.currentStep;
  if (pending.method == "playAction") {
    if (instance->state != InstanceState::Playing && !instance->isPreview) instance->onAirSinceMs = clock_();
    instance->state = InstanceState::Playing;
  } else if (pending.method == "stopAction") {
    instance->state = InstanceState::Stopped;
    instance->onAirSinceMs = 0;
  }
}

void OgrafController::onChannelMessage(const std::string& targetId, const std::string& json) {
  const auto message = Json::parse(json);
  if (!message || !message->isObject()) return;
  const std::string op = message->getString("op");
  Events events;
  {
    std::lock_guard lock(mutex_);
    const auto targetIt = targets_.find(targetId);
    if (targetIt == targets_.end()) return;
    Target& target = targetIt->second;
    if (op == "ready") {
      if (!target.started) return;  // a host the controller never started
      target.ready = true;
      target.telemetry.health = "live";
      const int64_t now = clock_();
      for (auto& [seq, pending] : pending_) {
        const Instance* instance = findLocked(pending.instanceId);
        if (!instance || instance->target != targetId) continue;
        const int64_t timeout = pending.method == "load"      ? kOgrafLoadTimeoutMs
                                : pending.method == "dispose" ? kOgrafDisposeTimeoutMs
                                                              : kOgrafActionTimeoutMs;
        pending.deadlineMs = now + timeout + kOgrafBackstopMarginMs;
      }
      std::vector<std::string> queued;
      queued.swap(target.queue);
      for (const auto& frame : queued) sendLocked(targetId, frame);
    } else if (op == "result") {
      handleResultLocked(*message, events);
    } else if (op == "log") {
      std::fprintf(stderr, "[ograf] %s: %s\n", targetId.c_str(), message->getString("text").c_str());
    }
  }
  fire(events);
}

void OgrafController::onHostGeneration(const std::string& targetId, uint64_t generation) {
  Events events;
  {
    std::lock_guard lock(mutex_);
    const auto targetIt = targets_.find(targetId);
    if (targetIt == targets_.end()) return;
    Target& target = targetIt->second;
    const uint64_t previous = target.generation;
    target.generation = generation;
    if (previous == 0 && generation <= 1) return;  // the first start
    if (generation == previous) return;
    target.ready = false;
    target.queue.clear();
    target.startedAtMs = clock_();
    target.telemetry.health = "starting";
    // Actions in flight on the lost renderer: 500. Loads are re-sent below.
    for (auto it = pending_.begin(); it != pending_.end();) {
      Instance* instance = findLocked(it->second.instanceId);
      if (!instance || instance->target != targetId) {
        ++it;
        continue;
      }
      if (it->second.method != "load" && it->second.method != "dispose" && !it->second.recovery) {
        ActionOutcome outcome;
        outcome.seq = it->first;
        outcome.method = it->second.method;
        outcome.statusCode = 500;
        outcome.statusMessage = "renderer lost mid-action";
        recordLocked(*instance, outcome, events);
      }
      it = pending_.erase(it);
    }
    std::vector<std::string> gone;
    for (auto& [id, instance] : instances_) {
      if (instance.target != targetId) continue;
      if (instance.disposing) {
        gone.push_back(id);
        continue;
      }
      if (instance.state == InstanceState::Error) continue;
      if (instance.loadResolved || instance.state == InstanceState::Recovering) {
        if (instance.state != InstanceState::Recovering) {
          instance.recoverPlay = instance.state == InstanceState::Playing;
          instance.recoverShow = instance.shown;
        }
        instance.state = InstanceState::Recovering;
        instance.recoveries += 1;
        instance.shown = false;
        instance.loadResolved = false;
        sendLoadLocked(instance, true);
      } else {
        // Still loading when the renderer went: the same load again (not a recovery).
        const bool show = instance.shown;
        instance.shown = false;
        sendLoadLocked(instance, false);
        if (show) sendShowLocked(instance, true);
      }
    }
    for (const auto& id : gone) removeInstanceLocked(id);
  }
  fire(events);
}

void OgrafController::onHostGaveUp(const std::string& targetId, const std::string& reason) {
  std::lock_guard lock(mutex_);
  const auto targetIt = targets_.find(targetId);
  if (targetIt == targets_.end()) return;
  targetIt->second.gaveUp = reason;
  targetIt->second.ready = false;
  targetIt->second.queue.clear();
  targetIt->second.telemetry.health = "failed";
  targetIt->second.telemetry.lastError = reason;
  for (auto& [id, instance] : instances_) {
    if (instance.target == targetId) failInstanceLocked(instance, reason);
  }
}

void OgrafController::setTargetTelemetry(const std::string& targetId, const TargetTelemetry& telemetry) {
  std::lock_guard lock(mutex_);
  const auto targetIt = targets_.find(targetId);
  if (targetIt != targets_.end()) targetIt->second.telemetry = telemetry;
}

void OgrafController::onCanvasSize(int width, int height, double fps) {
  std::lock_guard lock(mutex_);
  if (width == width_ && height == height_ && fps == fps_) return;
  width_ = width;
  height_ = height;
  fps_ = fps;
  for (const auto& id : allTargets()) {
    Target& target = targets_[id];
    if (!target.started) continue;
    std::string error;
    if (!host_.start(id, width_, height_, error)) {
      target.telemetry.lastError = error;
      continue;
    }
    target.ready = false;
    target.startedAtMs = clock_();
  }
}

void OgrafController::tick(int64_t nowMs) {
  catalog_->rescan(nowMs);
  Events events;
  {
    std::lock_guard lock(mutex_);
    // A target that never reported ready: its loading instances fail.
    for (auto& [id, target] : targets_) {
      if (!target.started || target.ready || !target.gaveUp.empty()) continue;
      if (nowMs - target.startedAtMs <= kOgrafReadyWaitMs) continue;
      bool anyLoading = false;
      for (auto& [instanceId, instance] : instances_) {
        if (instance.target != id || instance.state == InstanceState::Error) continue;
        anyLoading = true;
        ActionOutcome outcome;
        outcome.seq = instance.loadSeq;
        outcome.method = "load";
        outcome.statusCode = 503;
        outcome.statusMessage = "renderer did not start";
        recordLocked(instance, outcome, events);
        failInstanceLocked(instance, outcome.statusMessage);
      }
      if (anyLoading) target.queue.clear();
      target.telemetry.lastError = "renderer did not start";
    }
    // Backstops: a result that never came.
    std::vector<Pending> expired;
    for (const auto& [seq, pending] : pending_) {
      if (nowMs > pending.deadlineMs) expired.push_back(pending);
    }
    for (const auto& pending : expired) {
      pending_.erase(pending.seq);
      Instance* instance = findLocked(pending.instanceId);
      if (!instance) continue;
      const int64_t timeout = pending.method == "load"      ? kOgrafLoadTimeoutMs
                              : pending.method == "dispose" ? kOgrafDisposeTimeoutMs
                                                            : kOgrafActionTimeoutMs;
      ActionOutcome outcome;
      outcome.seq = pending.seq;
      outcome.method = pending.method;
      outcome.statusCode = 504;
      outcome.statusMessage = pending.method + " did not resolve within " + std::to_string(timeout) + " ms";
      recordLocked(*instance, outcome, events);
      if (pending.method == "dispose") {
        removeInstanceLocked(pending.instanceId);
      } else if (pending.method == "load") {
        if (!instance->disposing) sendDisposeLocked(*instance);
        removeInstanceLocked(pending.instanceId);
      } else if (pending.recovery) {
        failInstanceLocked(*instance, "recovery failed: " + outcome.statusMessage);
      }
    }
  }
  fire(events);
}

std::vector<std::string> OgrafController::liveTargets(const std::string& kind) const {
  std::lock_guard lock(mutex_);
  std::vector<std::string> out;
  for (const auto& id : allTargets()) {
    if (id.rfind(kind + "-", 0) != 0) continue;
    if (const auto it = targets_.find(id); it != targets_.end() && it->second.started) out.push_back(id);
  }
  return out;
}

Json OgrafController::snapshotNode() const {
  const auto sources = catalog_->sources();
  std::lock_guard lock(mutex_);
  Json::Array sourceRows;
  for (const auto& source : sources) {
    Json::Array packages;
    for (const auto& package : source.packages) {
      Json::Array errors;
      for (const auto& error : package.errors) errors.emplace_back(error);
      const auto field = [&](const char* key) { const Json* v = package.manifest.get(key); return v ? *v : Json(); };
      packages.push_back(Json(Json::Object{{"graphicId", Json(package.graphicId)},
                                           {"name", Json(package.name)},
                                           {"version", Json(package.version)},
                                           {"revision", Json(package.revision)},
                                           {"thumbnails", field("thumbnails")},
                                           {"errors", Json(errors)},
                                           {"stepCount", Json(package.stepCount)},
                                           {"customActions", field("customActions")},
                                           {"actionDurations", field("actionDurations")},
                                           {"schema", field("schema")}}));
    }
    const auto u8 = source.path.u8string();
    sourceRows.push_back(Json(Json::Object{{"sourceId", Json(source.sourceId)},
                                           {"path", Json(std::string(u8.begin(), u8.end()))},
                                           {"state", Json(source.state)},
                                           {"error", Json(source.error)},
                                           {"packages", Json(packages)}}));
  }
  Json::Array targetRows;
  int programZ = 0, previewZ = 0;
  for (const auto& id : allTargets()) {
    const Target& target = targets_.at(id);
    const bool preview = isPreviewTarget(id);
    const int z = preview ? previewZ++ : programZ++;
    const std::string health = !target.gaveUp.empty() ? "failed"
                               : !target.started       ? "idle"
                               : target.ready          ? "live"
                                                       : "starting";
    targetRows.push_back(Json(Json::Object{{"targetId", Json(id)},
                                           {"kind", Json(preview ? "preview" : "program")},
                                           {"z", Json(z)},
                                           {"health", Json(health)},
                                           {"lastError", Json(!target.gaveUp.empty() ? target.gaveUp : target.telemetry.lastError)},
                                           {"generation", Json(static_cast<double>(target.generation))},
                                           {"framesPainted", Json(static_cast<double>(target.telemetry.framesPainted))},
                                           {"framesHeld", Json(static_cast<double>(target.telemetry.framesHeld))},
                                           {"framesLate", Json(static_cast<double>(target.telemetry.framesLate))},
                                           {"framesDropped", Json(static_cast<double>(target.telemetry.framesDropped))},
                                           {"restartCount", Json(target.telemetry.restartCount)}}));
  }
  const auto outcomeJson = [](const ActionOutcome& outcome) {
    Json::Object row{{"seq", Json(static_cast<double>(outcome.seq))},
                     {"method", Json(outcome.method)},
                     {"statusCode", Json(outcome.statusCode)},
                     {"statusMessage", Json(outcome.statusMessage)}};
    if (outcome.currentStep) row["currentStep"] = Json(*outcome.currentStep);
    return Json(row);
  };
  Json::Array instanceRows;
  for (const auto& [id, instance] : instances_) {
    Json::Array recent;
    for (const auto& outcome : instance.recentActions) recent.push_back(outcomeJson(outcome));
    instanceRows.push_back(Json(Json::Object{
        {"instanceId", Json(id)},
        {"pairedInstanceId", Json(instance.pairedInstanceId)},
        {"graphicId", Json(instance.graphicId)},
        {"revision", Json(instance.revision)},
        {"target", Json(instance.target)},
        {"state", Json(instanceStateName(instance.state))},
        {"currentStep", instance.currentStep ? Json(*instance.currentStep) : Json()},
        {"data", instance.data},
        {"lastAction", instance.lastAction ? outcomeJson(*instance.lastAction) : Json()},
        {"recentActions", Json(recent)},
        {"recoveries", Json(instance.recoveries)},
        {"onAirSinceMs", Json(static_cast<double>(instance.onAirSinceMs))},
        {"error", Json(instance.error)}}));
  }
  return Json(Json::Object{{"sources", Json(sourceRows)}, {"targets", Json(targetRows)}, {"instances", Json(instanceRows)}});
}

}  // namespace corevideo::ograf
