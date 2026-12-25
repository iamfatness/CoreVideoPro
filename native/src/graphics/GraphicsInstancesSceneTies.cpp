#include "graphics/GraphicsInstances.h"
#include "core/BoundedAsyncLog.h"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>

// Scene-tied graphics (graphics operate P3, spec section 3): the one Program
// scene funnel. Every Program scene change reaches the core as a scene load
// (Take, Auto, OHG cut, Magic Scene, multiview solo, scene.*, layout Takes);
// MediaCore reports the settled on-air id here and a changed id is a cut.
// Standard library only: shared with the Mac core.

namespace corevideo::graphics {
using rpc::Json;

namespace {
Json idList(const std::vector<std::string>& values) {
  Json::Array out;
  for (const auto& value : values) out.emplace_back(value);
  return out;
}
}  // namespace

void GraphicsInstances::observeProgramScene(const std::string& onAirSceneId, bool settled) {
  // A cold-media hold keeps the outgoing scene on air: nothing changes yet.
  if (!settled) return;
  // A scene load without a scene id is not a scene: never a cut, never a reset.
  if (onAirSceneId.empty() || onAirSceneId == "unloaded") return;
  // A repeated sync of the on-air scene is not a cut. A Take that kept the
  // scene ends here, so its riders and suppression never reach a later cut.
  if (onAirSceneId == programSceneId_) {
    cutRiders_.clear();
    cutSuppress_ = false;
    return;
  }
  const auto from = programSceneId_;
  programSceneId_ = onAirSceneId;
  // Startup or core respawn: the first scene is not a cut, so nothing auto-shows
  // (and nothing presented before it rides a later cut).
  if (from == "unloaded") {
    cutRiders_.clear();
    cutSuppress_ = false;
    publish();
    return;
  }
  ++cutSequence_;
  applyCut(from, onAirSceneId);
  publish();
}

void GraphicsInstances::observePreviewScene(const std::string& previewSceneId) {
  previewSceneId_ = previewSceneId;
  // graphics-cut-ties armed for one Preview scene never reaches another
  // scene's cut (a layout cued, then Preview moved elsewhere).
  if (!nextCutSceneId_.empty() && previewSceneId != nextCutSceneId_) {
    nextCutSceneId_.clear();
    nextCutSuppress_ = false;
  }
  publish();
}

void GraphicsInstances::projectPreview() {
  tiePreview_.clear();
  tieStays_.clear();
  if (previewSceneId_.empty() || previewSceneId_ == "unloaded" || previewSceneId_ == programSceneId_ ||
      programSceneId_ == "unloaded") {
    tracePreviewTies(false, {});
    return;
  }
  // The same decision the cut makes (Review Focus 4): Preview shows exactly
  // what the Take will bring, by construction.
  const auto plan = planCut(programSceneId_, previewSceneId_, projectedRiders(),
                            nextCutSceneId_ == previewSceneId_ && nextCutSuppress_);
  tiePreview_.insert(plan.enter.begin(), plan.enter.end());
  tieStays_.insert(plan.stay.begin(), plan.stay.end());
  tracePreviewTies(true, plan);
}

void GraphicsInstances::tracePreviewTies(bool active, const CutPlan& plan) {
  // One pair of scenes is one baseline: a cut or a new Preview changes what Preview projects by design.
  const auto pair = active ? programSceneId_ + ">" + previewSceneId_ : std::string{};
  std::map<std::string, std::string> outcomes;
  for (const auto& id : plan.enter) outcomes[id] = "entered";
  for (const auto& [id, refusal] : plan.refused) outcomes[id] = refusal;
  if (pair != previewTiePair_) {
    previewTiePair_ = pair;
    previewTieOutcomes_ = std::move(outcomes);
    return;
  }
  if (outcomes == previewTieOutcomes_) return;
  const auto now = monotonicMs_();
  const auto report = [&](const std::string& id, const std::string& before, const std::string& after) {
    ++previewTieChanges_;
    if (previewTieLogWindowStartMs_ < 0 || now - previewTieLogWindowStartMs_ >= kPreviewTieLogWindowMs) {
      previewTieLogWindowStartMs_ = now;
      previewTieLogLines_ = 0;
    }
    if (previewTieLogLines_ >= kPreviewTieLogBurst) { ++previewTieLogDropped_; return; }
    ++previewTieLogLines_;
    // "absent": not a candidate for this projected cut at all (on Program, not tied to Preview, or removed).
    const bool entered = after == "entered";
    core::nativeLogf("[graphics-preview-tie] row=%s %s reason=%s was=%s frame=%lld program=%s preview=%s changes=%llu dropped=%llu\n",
        id.c_str(), entered ? "entered" : "refused", entered ? "-" : after.c_str(), before.c_str(),
        static_cast<long long>(lastFrameNumber_), programSceneId_.c_str(), previewSceneId_.c_str(),
        static_cast<unsigned long long>(previewTieChanges_), static_cast<unsigned long long>(previewTieLogDropped_));
    previewTieLogDropped_ = 0;
  };
  for (const auto& [id, after] : outcomes) {
    const auto found = previewTieOutcomes_.find(id);
    const std::string before = found == previewTieOutcomes_.end() ? "absent" : found->second;
    if (before != after) report(id, before, after);
  }
  for (const auto& [id, before] : previewTieOutcomes_)
    if (!outcomes.count(id)) report(id, before, "absent");
  previewTieOutcomes_ = std::move(outcomes);
}


// One decision function. Per instance (riders, the graphics the Take presents,
// skip every rule here; they meet the entering ties only in the slot
// arbitration):
// - follow tie, `to` not tied: present -> exit;
// - follow tie, `to` tied: present -> stays (no replay; reported in `stay` unless
//   the cut suppresses, i.e. a PlayOutOthers layout plays it out, or a rider in
//   an interacting slot displaces it); held down by a manual
//   Hide while Program stays inside its set -> stays hidden; else an entry
//   candidate (a row still playing its exit counts as absent, so a quick cut
//   back re-enters it);
// - legacy scope ("scene", no follow) on Program: held outside its scenes,
//   released inside them; it never auto-shows;
// - global on Program: held in its except scenes, released elsewhere.
// With `suppress` (a PlayOutOthers layout) every candidate is refused. A
// candidate that interacts with a rider yields to the Take (ruling 3: no
// show-then-evict, no exit for a graphic that never entered). Candidates enter
// in rail order (tieOrder, then rack order); one that interacts with an earlier accepted entry is refused. A held graphic whose return would interact with an entry
// is cleared instead of restored (never restored then evicted).
GraphicsInstances::CutPlan GraphicsInstances::planCut(const std::string& from, const std::string& to,
                                                      const std::set<std::string>& riders, bool suppress) const {
  CutPlan plan;
  std::vector<const Instance*> candidates, returning, stayers;
  const auto entryRefusal = [&](const Instance& instance) -> std::string {
    const auto& draft = *instance.draft;
    if (draft.binding && !sources_->contains(*draft.binding)) return "source-identity-changed";
    if (!draft.fieldsReady) return "required-field-empty";
    if (instance.preparation == "failed") return "graphics-preparation-failed";
    return {};
  };
  const auto now = monotonicMs_();
  // A row playing its own exit (a cut away, a Hide, a replace) is leaving air:
  // it is absent for every rule. A cut back into its scenes re-enters it (the
  // entrance replaces the exit, same Program revision, no flash), and it is
  // never exited or held a second time. A suspension exit is not leaving: a
  // suspended row stays on Program.
  const auto leaving = [&](const Instance& instance) {
    return instance.program && instance.suspendedBy.empty() && !instance.showPending &&
        instance.slotWaitFor.empty() && motionPhase(instance, now) == "exiting";
  };
  for (const auto* item : orderedInstances()) {
    const auto& instance = *item;
    const auto& ties = instance.ties;
    if (riders.count(instance.id)) {
      // A legacy scene-scoped rider keeps its meaning (final review C1): the
      // Take may have presented it before the scene changed (begin-take-
      // transition runs before load-scene-graph), so its "@scene" hold is
      // decided here against the target, not against the scene Program left.
      // The rider exemption covers follow-scene and except rules only.
      if (ties.scoped() && !ties.followScene && (instance.program || !instance.slotWaitFor.empty()) && !leaving(instance)) {
        const bool held = sceneHeld(instance);
        if (!ties.ties(to) && !held) plan.hold.push_back(instance.id);
        else if (ties.ties(to) && held) plan.release.push_back(instance.id);
      }
      continue;
    }
    if (ties.followScene) {
      const bool present = (instance.program || instance.showPending || !instance.slotWaitFor.empty()) && !leaving(instance);
      if (!ties.follows(to)) {
        if (present) plan.exit.push_back(instance.id);
        continue;
      }
      // On air and untouched by a suspension: it stays through the cut.
      if (present && instance.program && instance.suspendedBy.empty()) stayers.push_back(item);
      // W6 Task 6.2 fix rounds 1-2: the manual hold is also the slot group's state (groupHolds_), so a plate the shell created
      // or re-created after the Hide (a re-pinned design, a title change, a person back) stays down with the group.
      if (!present && heldDown(instance) && ties.follows(from)) {
        plan.heldDown.push_back(instance.id);
        continue;
      }
      if (present) continue;
      if (suppress) {
        plan.refused[instance.id] = "graphics-tie-suppressed-by-layout";
        continue;
      }
      if (auto refusal = entryRefusal(instance); !refusal.empty()) {
        plan.refused[instance.id] = std::move(refusal);
        continue;
      }
      candidates.push_back(item);
      continue;
    }
    if (!instance.program || leaving(instance)) continue;
    const bool belongs = ties.scoped() ? ties.ties(to) : !ties.excepts(to);
    const bool held = sceneHeld(instance);
    if (!belongs && !held) plan.hold.push_back(instance.id);
    else if (belongs && held) returning.push_back(item);
  }
  std::vector<const Instance*> riding;
  for (const auto& id : riders)
    if (const auto found = instances_.find(id); found != instances_.end()) riding.push_back(&found->second);
  // Entering ties in rail order (the shell's tieOrder, final review I1); the
  // instance rack order (creation order unless moved) only breaks ties.
  std::stable_sort(candidates.begin(), candidates.end(),
                   [](const Instance* a, const Instance* b) { return a->ties.tieOrder < b->ties.tieOrder; });
  std::vector<const Instance*> accepted;
  const auto interactsWithEntry = [&](const Instance& instance) {
    return std::any_of(accepted.begin(), accepted.end(), [&](const Instance* entry) { return slotsInteract(*entry, instance); });
  };
  for (const auto* candidate : candidates) {
    if (std::any_of(riding.begin(), riding.end(), [&](const Instance* rider) { return slotsInteract(*rider, *candidate); })) {
      plan.refused[candidate->id] = "graphics-tie-yielded-to-take";
      continue;
    }
    if (interactsWithEntry(*candidate)) {
      plan.refused[candidate->id] = "graphics-tie-slot-taken";
      continue;
    }
    accepted.push_back(candidate);
    plan.enter.push_back(candidate->id);
  }
  for (const auto* held : returning) (interactsWithEntry(*held) ? plan.clear : plan.release).push_back(held->id);
  // Stayers: not played out by a PlayOutOthers layout, not displaced by a rider,
  // and not replaced (or suspended) by an entering tie in an interacting slot
  // (final review I2), so `tieStays` before the cut means on air after it.
  for (const auto* stayer : stayers) {
    if (suppress) continue;  // a PlayOutOthers layout plays everything it does not carry out
    if (std::any_of(riding.begin(), riding.end(), [&](const Instance* rider) { return slotsInteract(*rider, *stayer); })) continue;
    if (interactsWithEntry(*stayer)) continue;
    plan.stay.push_back(stayer->id);
  }
  return plan;
}

std::optional<GraphicsSceneTies> GraphicsInstances::memberTies(const std::string& group) const {
  for (const auto& [_, instance] : instances_)
    if (instance.slotGroup == group && instance.ties.followScene) return instance.ties;
  return std::nullopt;
}

bool GraphicsInstances::holdGroup(const std::string& group) {
  if (group.empty()) return false;
  auto found = groupHolds_.find(group);
  if (found == groupHolds_.end()) {
    // Full: refused loudly by the caller (fix round 3), never an eviction. Unreachable for groups with members (static_assert).
    if (groupHolds_.size() >= kMaxGroupHolds) return false;
    found = groupHolds_.emplace(group, GroupHold{}).first;
  }
  if (auto ties = memberTies(group)) found->second.ties = std::move(ties);
  return true;
}

bool GraphicsInstances::groupFollows(const std::string& group, const std::string& sceneId) const {
  if (sceneId.empty() || sceneId == "unloaded") return true;
  std::optional<GraphicsSceneTies> ties = memberTies(group);
  if (!ties) if (const auto held = groupHolds_.find(group); held != groupHolds_.end()) ties = held->second.ties;
  return !ties || ties->follows(sceneId);
}

void GraphicsInstances::applyCut(const std::string& from, const std::string& to) {
  lastReplaced_.clear(); lastSuspended_.clear();
  // The Take's riders and suppression, plus a graphics-cut-ties request for
  // this scene, are spent by this cut whatever it decides.
  const auto plan = planCut(from, to, cutRiders_, cutSuppress_ || (to == nextCutSceneId_ && nextCutSuppress_));
  cutRiders_.clear();
  cutSuppress_ = false;
  nextCutSceneId_.clear();
  nextCutSuppress_ = false;
  // Leaving a row's scene set ends its manual hold: the next entry shows it.
  for (auto& [_, instance] : instances_)
    if (instance.ties.followScene && !instance.ties.follows(to)) instance.tieHiddenUntilEntry = false;
  // A group's hold ends the same way: a cut to a scene its rows do not follow. Judged on a member's ties, else on the ties
  // the hold kept from the last member it saw, so a group with no plates at this instant (the re-pin window) is judged too.
  for (auto it = groupHolds_.begin(); it != groupHolds_.end();) {
    if (auto ties = memberTies(it->first)) it->second.ties = std::move(ties);
    // Fix round 4 (M11): a cut that enters the scenes from outside them ends the hold too ("the next entry shows it"), for a
    // hold set while its scenes were unknown (a respawned core's "hold" before any scene, a Hide with no plates).
    const auto& ties = it->second.ties;
    it = ties && (!ties->follows(to) || !ties->follows(from)) ? groupHolds_.erase(it) : std::next(it);
  }
  for (const auto& id : plan.exit) hideForScene(instances_.at(id));
  for (const auto& id : plan.hold) suspend(instances_.at(id), std::string(kSceneHold));
  for (const auto& id : plan.clear) {
    auto& instance = instances_.at(id);
    instance.suspendedBy.erase(std::string(kSceneHold));
    clearProgram(instance);
  }
  for (const auto& id : plan.release) releaseSceneHold(instances_.at(id));
  std::set<std::string> yielded;
  for (const auto& [id, refusal] : plan.refused) {
    instances_.at(id).tieRefusal = refusal;
    yielded.insert(id);
  }
  std::vector<std::string> entered;
  // Entries are operator intent (stampShowRequest: showByScene, never
  // showByAutomation), so automation can never evict an entered tie.
  struct EntryScope {
    bool& flag;
    explicit EntryScope(bool& value) : flag(value) { flag = true; }
    ~EntryScope() { flag = false; }
  };
  {
    EntryScope scope(sceneEntryApplying_);
    for (const auto& id : plan.enter) {
      auto& instance = instances_.at(id);
      instance.tieHiddenUntilEntry = false;
      if (instance.readyRevision == instance.draft->number) {
        if (show(instance)) {
          entered.push_back(id);
        } else {
          instance.tieRefusal = instance.slotRefusal;
          yielded.insert(id);
        }
      } else {
        // Not prepared yet: enters when its draft is ready (observe -> show).
        stampShowRequest(instance);
        instance.showPending = true;
        instance.tieRefusal.clear();
        entered.push_back(id);
      }
    }
  }
  advanceAnimations();
  std::vector<std::string> yieldedInRackOrder;
  for (const auto* instance : orderedInstances())
    if (yielded.count(instance->id)) yieldedInRackOrder.push_back(instance->id);
  lastCut_ = Json::Object{{"sequence", double(cutSequence_)}, {"fromSceneId", from}, {"toSceneId", to},
      {"entered", idList(entered)}, {"exited", idList(plan.exit)}, {"held", idList(plan.hold)},
      {"restored", idList(plan.release)}, {"cleared", idList(plan.clear)}, {"yielded", idList(yieldedInRackOrder)},
      {"heldDown", idList(plan.heldDown)}};
  lastReplaced_.clear(); lastSuspended_.clear();  // a cut is not a command result
}

void GraphicsInstances::hideForScene(Instance& instance) {
  instance.crawlBoundaryMs.reset();
  instance.showPending = instance.updatePending = false;
  if (instance.program && !instance.suspendedBy.empty() && motionPhase(instance, monotonicMs_()) == "hidden") {
    // A suspended graphic is already off screen: clear it without a second
    // exit; it is not restored when its suspender hides.
    clearProgram(instance);
  } else {
    // Visible, or still playing its suspension exit: startHide ends the
    // suspension (never restored) and the running exit finishes on Program.
    startHide(instance);
  }
}

void GraphicsInstances::releaseSceneHold(Instance& instance) {
  instance.suspendedBy.erase(std::string(kSceneHold));
  // Smart move (#1421): a row the cut returns to Program belongs to the
  // incoming look, so its entrance waits for the move to settle too, unless
  // it is still drawn (its suspension exit playing): it returns from there.
  if (entrancesHeld_ && instance.program && motionPhase(instance, monotonicMs_()) == "hidden") {
    instance.entranceHeld = true;
    instance.awaitingEntrance = false;
  }
  if (instance.suspendedBy.empty() && instance.program) restore(instance);
}
}  // namespace corevideo::graphics
