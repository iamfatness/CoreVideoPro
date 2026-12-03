#include "graphics/GraphicsInstances.h"
#include "graphics/GraphicsTemplate.h"
#include "modules/Sha256.h"

#include <cstdio>

#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>
#include <vector>

// Tile plates (graphics operate P4 Task 4): tile presence, the presence fades,
// graphics-group-trigger and the whileUndrawn guard's notion of "drawn".
// Standard library only: shared with the Mac core.
//
// - observeTiles (once per Program render tick) records whether each plate's
//   tile is shown in Program's plan. A change of presence is stamped; append()
//   fades the plate in or out over kTileNameFadeMs from that stamp (ruling 2:
//   joins, leaves and one-up <-> multi-up cuts fade; only Show and Hide play
//   the pack's entrance and exit). The Program revision is never touched.
// - drawn = a Program revision, not suspended off screen, and the tile present
//   or still fading out. whileUndrawn renames are refused while drawn.

namespace corevideo::graphics {
using rpc::Json;

namespace {
const GraphicsPlacement& fallbackPlacement() {
  static const GraphicsPlacement placement = [] {
    GraphicsPlacement p; p.anchor = "lower-left"; p.x = kTileNameMinInsetPx; p.y = -kTileNameMinInsetPx; p.scale = 1; return p;
  }();
  return placement;
}
}  // namespace

double GraphicsInstances::tileFadeAlpha(bool present, double changedMs, double now) {
  const double t = std::clamp((now - changedMs) / kTileNameFadeMs, 0.0, 1.0);
  return present ? t : 1.0 - t;
}

GraphicsInstances::PlatePlacement GraphicsInstances::placePlate(const Revision& revision, const modules::CompositorRenderPlanLayer& tile,
                                                                int width, int height) {
  PlatePlacement out;
  out.anchor = revision.placement ? &*revision.placement : &fallbackPlacement();
  if (!revision.compact) return out;
  const double aspect = height > 0 ? double(width) / double(height) : 16.0 / 9.0;
  const auto fullRect = revisionRect(revision, width, height);
  const auto compactRect = revisionRect(*revision.compact, width, height);
  const auto sizeOf = [&](const modules::CompositorLayerRect& r) {
    return TilePlateSize{double(r.width) * kTileNameReferenceLines * aspect, double(r.height) * kTileNameReferenceLines};
  };
  // Round 2: the name text floor is judged at the plate's own Size (placement scale), like its width.
  const double placementScale = revision.compact->placement ? revision.compact->placement->scale : 1.0;
  out.placement = placeTileName(tile.rect, aspect, sizeOf(fullRect), sizeOf(compactRect), *out.anchor,
                                tileNameDecorationInsetPx(tile, height), revision.compact->nameTextPx * placementScale);
  out.size = out.placement.variant == TileVariant::Compact ? compactRect : fullRect;
  if (out.placement.variant == TileVariant::CompactScaled) {
    out.size = compactRect;
    out.size.width = float(double(compactRect.width) * out.placement.scale);
    out.size.height = float(double(compactRect.height) * out.placement.scale);
  }
  return out;
}

const GraphicsInstances::ScaledCompact& GraphicsInstances::scaledCompact(const Instance& instance, const Revision& compact, double scale,
                                                                         bool preview) {
  // One slot per pass (round 3, review M3): Preview's copies never evict Program's, and the reverse.
  auto& slot = instance.scaledCompacts[preview ? 1 : 0];
  if (slot.revision && slot.scale == scale && slot.base == compact.contentHash) return slot;
  // Built only when the base copy or the scale changes (a new wall geometry, an edit): the copy with its placement scaled and
  // its own content identity, so the compositor prepares one raster at the scaled size and the cache keeps it.
  auto copy = std::make_shared<Revision>(compact);
  GraphicsPlacement placement = compact.placement ? *compact.placement : fallbackPlacement();
  placement.scale *= scale;
  copy->placement = placement;
  if (compact.templateInput) {
    auto input = std::make_shared<GraphicsTemplateInput>(*compact.templateInput);
    input->placement = placement;
    input->resolvedDraft.reset();
    copy->templateInput = std::move(input);
  }
  char suffix[48];
  const int length = std::snprintf(suffix, sizeof(suffix), "scaled:%.6f", scale);
  std::array<uint8_t, 32 + 48> identity{};
  std::copy(compact.contentHash.begin(), compact.contentHash.end(), identity.begin());
  std::copy(suffix, suffix + std::max(length, 0), identity.begin() + 32);
  copy->contentHash = modules::hashing::sha256(identity.data(), 32 + size_t(std::max(length, 0)));
  if (slot.revision) {
    // Remembered (bounded) so a late ready fact for it is recognised and ignored (review M5).
    instance.retiredScaled[instance.retiredNext] = slot.revision->contentHash;
    instance.retiredNext = (instance.retiredNext + 1) % instance.retiredScaled.size();
    instance.retiredCount = std::min(instance.retiredCount + 1, instance.retiredScaled.size());
  }
  slot = ScaledCompact{compact.contentHash, scale, std::move(copy), nullptr};
  return slot;
}

GraphicsInstances::PlatePlacement GraphicsInstances::placeSoloPlate(const Revision& revision, int width, int height) {
  PlatePlacement out;
  out.anchor = revision.placement ? &*revision.placement : &fallbackPlacement();
  if (!revision.compact) return out;
  const double aspect = height > 0 ? double(width) / double(height) : 16.0 / 9.0;
  const auto fullRect = revisionRect(revision, width, height);
  const auto compactRect = revisionRect(*revision.compact, width, height);
  const auto sizeOf = [&](const modules::CompositorLayerRect& r) {
    return TilePlateSize{double(r.width) * kTileNameReferenceLines * aspect, double(r.height) * kTileNameReferenceLines};
  };
  out.placement = placeSoloName(aspect, sizeOf(fullRect), sizeOf(compactRect), *out.anchor);
  out.size = out.placement.variant == TileVariant::Compact ? compactRect : fullRect;
  return out;
}

std::string_view GraphicsInstances::stepsAsideFor(const Revision& plate, bool solo, const modules::CompositorLayerRect& plateRect,
                                                  int width, int height, double now) const {
  if (slotSettings_.lowerThirdSuspendsTileNames) return {};
  const double plateArea = double(plateRect.width) * double(plateRect.height);
  for (const auto& [id, other] : instances_) {
    if (other.tile || !other.program || effectiveSlot(other) != GraphicsSlot::LowerThird) continue;
    if (!other.suspendedBy.empty() || motionPhase(other, now) == "hidden") continue;
    const auto& binding = other.program->binding;
    if (binding && plate.binding && binding->sourceId == plate.binding->sourceId && binding->generation == plate.binding->generation) return id;
    if (!solo || !(plateArea > 0.0)) continue;
    const auto rect = revisionRect(*other.program, width, height);
    const double w = std::min(double(rect.x) + rect.width, double(plateRect.x) + plateRect.width) - std::max(double(rect.x), double(plateRect.x));
    const double h = std::min(double(rect.y) + rect.height, double(plateRect.y) + plateRect.height) - std::max(double(rect.y), double(plateRect.y));
    if (w > 0.0 && h > 0.0 && w * h > 0.01 * plateArea) return id;
  }
  return {};
}

bool GraphicsInstances::tileDrawn(const Instance& instance, double now) const {
  if (!instance.tile || !instance.program) return false;
  // A suspended plate is not drawn once its suspension exit has finished.
  if (!instance.suspendedBy.empty() && motionPhase(instance, now) == "hidden") return false;
  const auto& tile = instance.tileState;
  if (!tile.observed) return true;  // presence unknown: treated as drawn (the guard stays safe)
  if (tile.present) return !tile.stalled;  // a stalled camera hides the plate
  // Fading out (and visibly: a plate whose tile faded to nothing has nothing left to fade).
  return now - tile.changedMs < kTileNameFadeMs && tile.lastOpacity > 0.001;
}

bool GraphicsInstances::tileArmed(const Instance& instance) {
  return instance.tile && instance.tileState.observed && !instance.tileState.present;
}

void GraphicsInstances::observeTiles(const modules::CompositorRenderPlan& plan, const std::vector<modules::VideoFrame>* frames) {
  const double now = monotonicMs_();
  int multiUp = -1;  // decided once, on the first plate that needs it
  double largest = -1;  // the largest main-picture share, likewise
  bool changed = false;
  for (auto& [_, instance] : instances_) {
    auto& tile = instance.tileState;
    if (!instance.tile) {
      if (tile.observed) tile = Instance::TileState{};
      continue;
    }
    // The revision Program draws, else the draft an armed or hidden plate will show.
    const Revision* revision = instance.program && instance.program->compact ? instance.program.get()
        : instance.draft->compact ? instance.draft.get() : nullptr;
    std::string_view state = "not-bound";
    TileVariant variant = TileVariant::None;
    double scale = 1.0;
    modules::CompositorLayerRect rect{};
    PersonTile person;
    bool solo = false;
    std::string_view aside;
    if (revision && revision->binding && sources_->contains(*revision->binding)) {
      if (multiUp < 0) multiUp = isMultiUp(plan) ? 1 : 0;
      if (largest < 0) largest = tileNameLargestPictureShare(plan);
      const auto frameId = GraphicsSourceCatalog::frameId(revision->sourceId);
      const auto each = [&](const auto& visit) { for (const auto& layer : plan.layers) visit(layer); };
      // The same decision as append(): the main picture's person is a solo shot (S1, S13), everyone else rides their own tile.
      person = resolvePersonLayer([&](const modules::CompositorRenderPlanLayer& layer) {
        return tileNameSoloCandidate(layer, frameId, largest, multiUp == 1);
      }, each, each);
      solo = person.layer != nullptr;
      if (!solo) person = resolvePersonTile(plan, frameId);
      if (!person.layer) state = "not-in-scene";
      else {
        const auto placed = solo ? placeSoloPlate(*revision, plan.width, plan.height) : placePlate(*revision, *person.layer, plan.width, plan.height);
        if (placed.placement.variant == TileVariant::None) { state = "too-small"; solo = false; }
        else {
          state = "shown";
          variant = placed.placement.variant;
          scale = placed.placement.scale;
          rect = {placed.placement.rect.x, placed.placement.rect.y, placed.size.width, placed.size.height};
          // No double names (S7, S10): a Lower third for this person, or one over a solo plate's spot.
          aside = stepsAsideFor(*revision, solo, rect, plan.width, plan.height, now);
          if (!aside.empty()) { state = "lower-third"; variant = TileVariant::None; scale = 1.0; solo = false; }
        }
      }
    }
    const bool present = state == "shown";
    // The same frame rule as append(): a frame of another generation, or none
    // with content at the bound one, hides the plate while its tile stays.
    bool stalled = false;
    if (present && frames) {
      const auto raw = GraphicsSourceCatalog::frameId(revision->sourceId);
      const auto generation = uint64_t(revision->binding->generation);
      bool current = false;
      for (const auto& video : *frames) {
        if (video.participantId != raw || !video.hasContent()) continue;
        if (video.sourceGeneration != generation) { current = false; break; }
        current = true;
      }
      stalled = !current;
    }
    tile.stalled = stalled;
    // A Program scene change since the last observation: the plate goes and
    // comes with its picture, never a fade (review round 1 ruling).
    const bool cut = tile.observed && tile.observedCut != cutSequence_;
    const bool wasPresent = tile.observed && tile.present;  // before this observation (S14 moves only while present throughout)
    if (!tile.observed) {
      // The first observation is not a change: a plate seen present before its
      // Show draws at full presence and plays only its entrance.
      tile.observed = true;
      tile.present = present;
    } else if (present != tile.present) {
      // Stamped so the alpha continues from where it was (a quick flicker
      // reverses the fade instead of jumping); across a cut, at once.
      const double alpha = tileFadeAlpha(tile.present, tile.changedMs, now);
      tile.present = present;
      tile.changedMs = cut ? -1e18 : present ? now - alpha * kTileNameFadeMs : now - (1.0 - alpha) * kTileNameFadeMs;
    } else if (!present && (cut || (!tile.lastSolo && tileNameRectOccupied(plan, tile.lastTileRect)))) {
      // A cut, or another tile moving into the vacated rect, ends a fade-out at once.
      tile.changedMs = -1e18;
    }
    // S14: a solo <-> tile change while present (no cut) is stamped, from where it was, for append()'s fade.
    if (present && wasPresent && !cut && solo != tile.lastSolo && tile.lastVariant != TileVariant::None) {
      tile.moveMs = now;
      tile.moveFromRect = tile.lastRect; tile.moveFromVariant = tile.lastVariant; tile.moveFromSolo = tile.lastSolo;
      tile.moveFromScale = tile.lastScale;
      tile.moveFromTileRect = tile.lastTileRect; tile.moveFromHasClip = tile.lastHasClip; tile.moveFromClip = tile.lastClip;
    }
    if (present) {
      tile.lastRect = rect;
      tile.lastVariant = variant;
      tile.lastScale = scale;
      // Hidden by a stall: nothing on screen, so a leave has nothing to fade.
      tile.lastOpacity = stalled ? 0.0 : std::clamp(person.opacity, 0.0, 1.0);
      tile.lastTileRect = person.layer->rect;
      tile.lastHasClip = person.layer->hasClipRect;
      tile.lastClip = person.layer->clipRect;
      tile.lastSolo = solo;
    }
    tile.observedCut = cutSequence_;
    const bool drawn = tileDrawn(instance, now);
    if (tile.state != state || tile.variant != variant || tile.scale != scale || tile.drawn != drawn || tile.asideFor != aside) {
      tile.scale = scale;
      if (tile.state != state) tile.state.assign(state.data(), state.size());  // short words: no allocation
      if (tile.asideFor != aside) tile.asideFor.assign(aside.data(), aside.size());  // changes only when a Lower third comes or goes
      tile.variant = variant;
      tile.drawn = drawn;
      changed = true;
    }
  }
  if (changed) publish();
}

bool GraphicsInstances::applyGroupTrigger(const std::string& requestId, const Json& body) {
  // {slotGroup, action} only: an instance id or revision makes no sense here.
  const auto* group = body.get("slotGroup");
  const auto* action = body.get("action");
  if (!group || !action || body.get("instanceId") || body.get("expectedRevision"))
    return finish(requestId, false, "invalid-group-trigger");
  const auto& intent = action->asString();
  if (intent != "show" && intent != "hide" && intent != "hold" && intent != "follow") return finish(requestId, false, "invalid-group-trigger");
  // "hold" (W6 Task 6.2 fix round 2): the shell re-asserts an operator Hide's group hold on a respawned core. It touches
  // no member and needs none (plates are re-created after it); excludeIds make no sense with it.
  const auto emptyResult = [&] { lastGroupResult_ = Json::Object{{"shown", Json::Array{}}, {"hidden", Json::Array{}}, {"refused", Json::Object{}}}; };
  if (intent == "hold") {
    if (body.get("excludeIds")) return finish(requestId, false, "invalid-group-trigger");
    // Fix round 3 (M8): the same in-scenes rule as the Hide. A respawned core with no scene loaded yet, or a group whose
    // ties are not known yet, takes it.
    if (!groupFollows(group->asString(), programSceneId_)) return finish(requestId, false, "graphics-hold-outside-scenes");
    if (!holdGroup(group->asString())) return finish(requestId, false, "graphics-group-holds-full");
    emptyResult();
    return finish(requestId, true, "graphics-group-held");
  }
  if (intent == "follow") {
    if (body.get("excludeIds")) return finish(requestId, false, "invalid-group-trigger");
    return applyGroupFollow(requestId, group->asString());
  }
  // excludeIds: members a Show must not present (a hidden person's plate, even one still exiting: its exit finishes).
  std::set<std::string> excluded;
  if (const auto* ids = body.get("excludeIds"); ids && ids->isArray()) for (const auto& id : ids->asArray()) excluded.insert(id.asString());
  std::vector<Instance*> members;
  for (auto& [_, instance] : instances_) if (instance.slotGroup == group->asString()) members.push_back(&instance);
  // The group's manual hold (fix rounds 2-3): an operator Hide inside the group's scenes sets it, before any member is touched
  // (a full table refuses the whole Hide), and also with no member at all (M10: plates created later stay down until Show);
  // the group Show ends it, for every member, refused ones included (an excluded member is a hidden person and keeps its own).
  bool held = false;
  if (!automationApplying_ && intent == "hide") {
    const bool inScenes = members.empty() ? groupFollows(group->asString(), programSceneId_)
        : std::any_of(members.begin(), members.end(), [&](const Instance* m) { return m->ties.followScene && m->ties.follows(programSceneId_); });
    if (inScenes) {
      if (!holdGroup(group->asString())) return finish(requestId, false, "graphics-group-holds-full");
      held = true;
    }
  }
  if (!automationApplying_ && intent == "show") groupHolds_.erase(group->asString());
  if (members.empty()) {
    if (!held) return finish(requestId, false, "graphics-group-empty");
    emptyResult();
    return finish(requestId, true, "graphics-group-held");
  }
  std::stable_sort(members.begin(), members.end(), [](const Instance* a, const Instance* b) { return a->rackOrder < b->rackOrder; });
  Json::Array shown, hidden;
  Json::Object refused;
  for (auto* member : members) {
    auto& instance = *member;
    if (intent == "show" && excluded.count(instance.id)) continue;
    if (instance.id.starts_with("social-review-")) { refused[instance.id] = "social-graphics-require-operator-review"; continue; }
    if (!automationApplying_) {
      if (automation_.owns(instance.id)) instance.showPending = instance.updatePending = false;
      automation_.manual(instance.id);
    }
    if (intent == "show") {
      if (!automationApplying_) instance.tieHiddenUntilEntry = false;  // a refused member's hold must not outlive the Show (review M1)
      // The graphics-instance-trigger {action:"show"} draft path, per member.
      if (instance.draft->binding && !sources_->contains(*instance.draft->binding)) { refused[instance.id] = "source-identity-changed"; continue; }
      if (!instance.draft->fieldsReady) { refused[instance.id] = "required-field-empty"; continue; }
      if (instance.preparation == "failed") { refused[instance.id] = "graphics-preparation-failed"; continue; }
      if (instance.readyRevision == instance.draft->number) {
        if (!show(instance)) { refused[instance.id] = instance.slotRefusal; continue; }
      } else {
        stampShowRequest(instance);
        instance.showPending = true;
      }
      shown.emplace_back(instance.id);
    } else {
      // The trigger-hide branch, including P3's hold for a tied row in its scenes.
      if (!automationApplying_ && instance.ties.followScene && instance.ties.follows(programSceneId_))
        instance.tieHiddenUntilEntry = true;
      hideForScene(instance);
      hidden.emplace_back(instance.id);
    }
  }
  if (intent == "hide") advanceAnimations();
  lastGroupResult_ = Json::Object{{"shown", std::move(shown)}, {"hidden", std::move(hidden)}, {"refused", std::move(refused)}};
  return finish(requestId, true, "graphics-group-triggered");
}

// Owner defect 2026-12-02 (coordinator ruling 2): the operator changed "Name people on screen" for the scene on Program, and the shell
// sent the plates their new ties. Ties enter only at a cut (observeProgramScene), so this applies them to Program now, member by member,
// with the cut's own rules (planCut): a member whose ties follow the Program scene and is not up enters as a scene entry (showByScene, so
// automation never evicts it), unless it is held down by the operator's Hide (tieHiddenUntilEntry or the group hold), which it keeps; a
// member whose ties no longer follow the Program scene and is up plays its own exit, and its hold ends (leaving a row's scenes ends it, as a
// cut away does). A member already up and still following is left alone: no replayed entrance. Slot arbitration and step-aside are the
// Show's own (show(): claimSlot, stepsAsideFor at draw). No scene is loaded yet: refused, nothing changes. Other scenes keep "enter at cut".
bool GraphicsInstances::applyGroupFollow(const std::string& requestId, const std::string& group) {
  if (programSceneId_.empty() || programSceneId_ == "unloaded") return finish(requestId, false, "graphics-group-no-program-scene");
  std::vector<Instance*> members;
  for (auto& [_, instance] : instances_) if (instance.slotGroup == group) members.push_back(&instance);
  std::stable_sort(members.begin(), members.end(), [](const Instance* a, const Instance* b) { return a->rackOrder < b->rackOrder; });
  const auto now = monotonicMs_();
  const auto follows = [&](const Instance& instance) { return instance.ties.followScene && instance.ties.follows(programSceneId_); };
  // The group hold ends when the group's scenes no longer include Program (judged on a member's new ties, as applyCut judges a cut).
  if (const auto ties = memberTies(group); ties && !ties->follows(programSceneId_)) groupHolds_.erase(group);
  Json::Array shown, hidden, held;
  Json::Object refused;
  struct EntryScope {
    bool& flag;
    explicit EntryScope(bool& value) : flag(value) { flag = true; }
    ~EntryScope() { flag = false; }
  } scope(sceneEntryApplying_);
  for (auto* member : members) {
    auto& instance = *member;
    const bool leaving = instance.program && instance.suspendedBy.empty() && !instance.showPending &&
        instance.slotWaitFor.empty() && motionPhase(instance, now) == "exiting";
    const bool present = (instance.program || instance.showPending || !instance.slotWaitFor.empty()) && !leaving;
    if (!follows(instance)) {
      instance.tieHiddenUntilEntry = false;
      if (present) {
        hideForScene(instance);
        hidden.emplace_back(instance.id);
      }
      continue;
    }
    if (present) continue;
    if (heldDown(instance)) {
      held.emplace_back(instance.id);
      continue;
    }
    std::string refusal;
    if (instance.draft->binding && !sources_->contains(*instance.draft->binding)) refusal = "source-identity-changed";
    else if (!instance.draft->fieldsReady) refusal = "required-field-empty";
    else if (instance.preparation == "failed") refusal = "graphics-preparation-failed";
    if (!refusal.empty()) {
      instance.tieRefusal = refusal;
      refused[instance.id] = std::move(refusal);
      continue;
    }
    if (instance.readyRevision == instance.draft->number) {
      if (!show(instance)) {
        instance.tieRefusal = instance.slotRefusal;
        refused[instance.id] = instance.slotRefusal;
        continue;
      }
    } else {
      // Not prepared yet: enters when its draft is ready (observe -> show), as a cut's entry does.
      stampShowRequest(instance);
      instance.showPending = true;
      instance.tieRefusal.clear();
    }
    shown.emplace_back(instance.id);
  }
  advanceAnimations();
  lastGroupResult_ = Json::Object{{"shown", std::move(shown)}, {"hidden", std::move(hidden)}, {"refused", std::move(refused)},
                                  {"heldDown", std::move(held)}};
  return finish(requestId, true, "graphics-group-followed");
}

}  // namespace corevideo::graphics
