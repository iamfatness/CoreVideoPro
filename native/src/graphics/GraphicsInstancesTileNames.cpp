#include "graphics/GraphicsInstances.h"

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
  out.placement = placeTileName(tile.rect, aspect, sizeOf(fullRect), sizeOf(compactRect), *out.anchor,
                                tileNameDecorationInsetPx(tile, height));
  out.size = out.placement.variant == TileVariant::Compact ? compactRect : fullRect;
  return out;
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

bool GraphicsInstances::namedByLowerThird(const Revision& plate, double now) const {
  if (slotSettings_.lowerThirdSuspendsTileNames || !plate.binding) return false;
  for (const auto& [_, other] : instances_) {
    if (other.tile || !other.program || !other.program->binding || effectiveSlot(other) != GraphicsSlot::LowerThird) continue;
    if (other.program->binding->sourceId != plate.binding->sourceId || other.program->binding->generation != plate.binding->generation) continue;
    if (!other.suspendedBy.empty() || motionPhase(other, now) == "hidden") continue;
    return true;
  }
  return false;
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
    modules::CompositorLayerRect rect{};
    PersonTile person;
    bool solo = false;
    if (revision && revision->binding && sources_->contains(*revision->binding)) {
      if (multiUp < 0) multiUp = isMultiUp(plan) ? 1 : 0;
      const auto frameId = GraphicsSourceCatalog::frameId(revision->sourceId);
      if (multiUp) {
        if (!(person = resolvePersonTile(plan, frameId)).layer) state = "not-in-scene";
        else {
          const auto placed = placePlate(*revision, *person.layer, plan.width, plan.height);
          if (placed.placement.variant == TileVariant::None) state = "too-small";
          else {
            state = "shown";
            variant = placed.placement.variant;
            rect = {placed.placement.rect.x, placed.placement.rect.y, placed.size.width, placed.size.height};
          }
        }
      } else if ((person = resolveSoloPerson(plan, frameId)).layer) {
        // Solo names (2026-11-30): the main picture's person gets the plate at the frame's lower-third spot.
        const auto placed = placeSoloPlate(*revision, plan.width, plan.height);
        if (placed.placement.variant == TileVariant::None) state = "too-small";
        else {
          state = "shown";
          solo = true;
          variant = placed.placement.variant;
          rect = {placed.placement.rect.x, placed.placement.rect.y, placed.size.width, placed.size.height};
        }
      } else {
        // On screen but not the main picture (a picture-in-picture over a share): "one-up"; absent: "not-in-scene".
        state = resolvePersonTile(plan, frameId).layer ? "one-up" : "not-in-scene";
      }
      // No double names (ruling S7): a Lower third bound to this person is on Program while it does not hide Tile names.
      if (state == "shown" && namedByLowerThird(*revision, now)) { state = "lower-third"; variant = TileVariant::None; solo = false; }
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
    if (present) {
      tile.lastRect = rect;
      tile.lastVariant = variant;
      // Hidden by a stall: nothing on screen, so a leave has nothing to fade.
      tile.lastOpacity = stalled ? 0.0 : std::clamp(person.opacity, 0.0, 1.0);
      tile.lastTileRect = person.layer->rect;
      tile.lastHasClip = person.layer->hasClipRect;
      tile.lastClip = person.layer->clipRect;
      tile.lastSolo = solo;
    }
    tile.observedCut = cutSequence_;
    const bool drawn = tileDrawn(instance, now);
    if (tile.state != state || tile.variant != variant || tile.drawn != drawn) {
      if (tile.state != state) tile.state.assign(state.data(), state.size());  // short words: no allocation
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
  if (intent != "show" && intent != "hide") return finish(requestId, false, "invalid-group-trigger");
  // excludeIds: members a Show must not present (a hidden person's plate, even one still exiting: its exit finishes).
  std::set<std::string> excluded;
  if (const auto* ids = body.get("excludeIds"); ids && ids->isArray()) for (const auto& id : ids->asArray()) excluded.insert(id.asString());
  std::vector<Instance*> members;
  for (auto& [_, instance] : instances_) if (instance.slotGroup == group->asString()) members.push_back(&instance);
  if (members.empty()) return finish(requestId, false, "graphics-group-empty");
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
      if (!automationApplying_ && instance.ties.followScene && instance.ties.ties(programSceneId_))
        instance.tieHiddenUntilEntry = true;
      hideForScene(instance);
      hidden.emplace_back(instance.id);
    }
  }
  if (intent == "hide") advanceAnimations();
  lastGroupResult_ = Json::Object{{"shown", std::move(shown)}, {"hidden", std::move(hidden)}, {"refused", std::move(refused)}};
  return finish(requestId, true, "graphics-group-triggered");
}

}  // namespace corevideo::graphics
