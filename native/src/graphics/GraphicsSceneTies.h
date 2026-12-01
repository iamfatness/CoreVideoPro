#pragma once

// Scene-tied graphics (graphics operate P3, spec section 3). An instance is
// either scene-scoped ("only in": `sceneIds`, optionally `followScene` so cuts
// enter and exit it) or global (optionally "all except": `exceptSceneIds`).
// Standard library plus the core's portable JSON only: shared with the Mac core.

#include "rpc/Json.h"

#include <cstddef>
#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace corevideo::graphics {

// Reserved suspendedBy token for a scene hold. validId allows only [a-z0-9-],
// so it can never be an instance id.
inline constexpr std::string_view kSceneHold = "@scene";
inline constexpr std::size_t kMaxTiedScenes = 16;
// The shell's rail position of a tied row (final review I1). Entering ties are
// ordered by it; instance rack order only breaks ties between equal values.
inline constexpr int kMaxTieOrder = 65535;

struct GraphicsSceneTies {
  std::set<std::string> sceneIds, exceptSceneIds;
  bool followScene = false;
  int tieOrder = 0;
  bool scoped() const { return !sceneIds.empty(); }
  bool ties(const std::string& sceneId) const { return sceneIds.count(sceneId) != 0; }
  bool excepts(const std::string& sceneId) const { return exceptSceneIds.count(sceneId) != 0; }
  // The scenes a follow-scene row (followScene) enters on a cut: its sceneIds when scoped; every scene but
  // its exceptSceneIds when global (solo names ruling S12, 2026-11-30: Tile names "Name people on screen"
  // defaults on for every scene, new ones included, and the operator turns it off per scene).
  bool follows(const std::string& sceneId) const { return scoped() ? ties(sceneId) : !excepts(sceneId); }
};

namespace scene_ties_detail {
inline bool validSceneId(const std::string& id) {
  return !id.empty() && id.size() <= 256 && id.find('\0') == std::string::npos;
}
// Absent = empty. Otherwise an array of at most kMaxTiedScenes unique valid ids.
inline bool readList(const rpc::Json& body, const char* key, std::set<std::string>& out) {
  out.clear();
  const auto* value = body.get(key);
  if (!value) return true;
  if (!value->isArray() || value->asArray().size() > kMaxTiedScenes) return false;
  for (const auto& item : value->asArray()) {
    if (!item.isString() || !validSceneId(item.asString()) || !out.insert(item.asString()).second) return false;
  }
  return true;
}
}  // namespace scene_ties_detail

// Reads `scope`, `sceneId`, `sceneIds`, `exceptSceneIds`, `followScene` and `tieOrder` from
// an instance create or a tie-metadata update. Fully replaces `scope` and
// `out` only on success. Returns "" or "invalid-scope".
//  - scene: a non-empty sceneId or a non-empty sceneIds, never both; a sceneId
//    is stored as a one-element set; no exceptSceneIds.
//  - global: no sceneId/sceneIds; exceptSceneIds allowed; followScene allowed (follows every scene but the
//    excepted ones: GraphicsSceneTies::follows).
inline std::string readGraphicsSceneTies(const rpc::Json& body, std::string& scope, GraphicsSceneTies& out) {
  static const std::string refused = "invalid-scope";
  const auto* scopeValue = body.get("scope");
  if (!scopeValue || !scopeValue->isString()) return refused;
  const auto& requested = scopeValue->asString();
  if (requested != "scene" && requested != "global") return refused;
  std::string sceneId;
  if (const auto* value = body.get("sceneId")) {
    if (!value->isString()) return refused;
    sceneId = value->asString();
    if (!sceneId.empty() && !scene_ties_detail::validSceneId(sceneId)) return refused;
  }
  GraphicsSceneTies ties;
  if (!scene_ties_detail::readList(body, "sceneIds", ties.sceneIds) ||
      !scene_ties_detail::readList(body, "exceptSceneIds", ties.exceptSceneIds))
    return refused;
  if (const auto* value = body.get("followScene")) {
    if (!value->isBool()) return refused;
    ties.followScene = value->asBool();
  }
  // Absent = 0; otherwise an integer 0..kMaxTieOrder.
  if (const auto* value = body.get("tieOrder")) {
    if (!value->isNumber()) return refused;
    const double order = value->asNumber();
    if (!(order >= 0 && order <= kMaxTieOrder) || double(int(order)) != order) return refused;
    ties.tieOrder = int(order);
  }
  if (requested == "scene") {
    if (!sceneId.empty() && !ties.sceneIds.empty()) return refused;
    if (!sceneId.empty()) ties.sceneIds.insert(sceneId);
    if (ties.sceneIds.empty() || !ties.exceptSceneIds.empty()) return refused;
  } else {
    if (!sceneId.empty() || !ties.sceneIds.empty()) return refused;
  }
  scope = requested;
  out = std::move(ties);
  return {};
}

}  // namespace corevideo::graphics
