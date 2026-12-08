#pragma once
#include "graphics/GraphicsTileNames.h"
#include "modules/Interfaces.h"
#include <algorithm>

namespace corevideo::modules {

// Work on a private copy. Keep the original row's stacking depth, or place a
// new design above the prepared graphics. An animated-out draft hides its row.
inline void replaceRehearsalGraphic(CompositorRenderPlan& preview, CompositorRenderPlanLayer key,
                                    const std::vector<std::string>& replace, bool hidden) {
  int highest = -1;
  std::optional<int> replacedOrder;
  std::erase_if(preview.layers, [&](const auto& layer) {
    highest = std::max(highest, layer.order);
    if (layer.graphicsInstanceId.empty() ||
        std::find(replace.begin(), replace.end(), layer.graphicsInstanceId) == replace.end()) return false;
    if (!replacedOrder || *replacedOrder < layer.order) {
      replacedOrder = layer.order;
      key.layerId = layer.layerId;
      key.rehearsalNameRole = layer.rehearsalNameRole;
      key.graphicsBoundParticipantId = layer.graphicsBoundParticipantId;
      key.graphicsBoundSourceGeneration = layer.graphicsBoundSourceGeneration;
    }
    return true;
  });
  if (!hidden) {
    key.order = replacedOrder.value_or(highest + 1);
    preview.layers.push_back(std::move(key));
  }
  // Resolve names against the lower thirds actually present in the finished
  // shot, after the operator's draft has moved, replaced or hidden its row.
  for (auto& plate : preview.layers) {
    const bool solo = plate.rehearsalNameRole == RehearsalNameRole::SoloName;
    if (!solo && plate.rehearsalNameRole != RehearsalNameRole::TileName) continue;
    for (const auto& lower : preview.layers) {
      if (lower.rehearsalNameRole != RehearsalNameRole::LowerThird || lower.opacity <= 0.f) continue;
      const bool samePerson = !plate.graphicsBoundParticipantId.empty() &&
          plate.graphicsBoundParticipantId == lower.graphicsBoundParticipantId &&
          plate.graphicsBoundSourceGeneration == lower.graphicsBoundSourceGeneration;
      if (samePerson || (solo && graphics::lowerThirdCoversSoloName(plate.rect, lower.rect))) {
        plate.opacity = 0.f;
        break;
      }
    }
  }
  std::erase_if(preview.layers, [](const auto& layer) {
    return (layer.rehearsalNameRole == RehearsalNameRole::TileName ||
            layer.rehearsalNameRole == RehearsalNameRole::SoloName) && layer.opacity <= 0.f;
  });
}

}  // namespace corevideo::modules
