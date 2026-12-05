#pragma once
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
    }
    return true;
  });
  if (!hidden) {
    key.order = replacedOrder.value_or(highest + 1);
    preview.layers.push_back(std::move(key));
  }
}

}  // namespace corevideo::modules
