#pragma once

// OGraf lane 2 Task 6: OGraf targets as a compositor stage (spec §8.3). Bottom to
// top: the scene, Tile names and Designer graphics (overlays 2500, lower thirds
// 3000), then the OGraf targets in their z-order (kOgrafLayerDepthBase + order),
// then the trial watermark (an output stage after the composite) and Fade to
// black (programBlackout, 1000000). Pure; no compositor state.

#include "modules/Interfaces.h"

#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace corevideo::ograf {

inline constexpr int kOgrafLayerDepthBase = 5000;  // above lower thirds (3000) and overlays (2500)
inline constexpr const char* kOgrafLayerKind = "ograf";

// One full-canvas layer per live target of `kind` ("program" | "preview"): kind
// "ograf", sourceId/participantId "ograf:<target>" (the adapter's frame key),
// order = the target's index (1..4), fitMode "fill", no border.
inline void appendOgrafLayers(std::vector<modules::CompositorRenderPlanLayer>& layers, std::string_view kind,
                              const std::vector<std::string>& liveTargets, int width, int height) {
  (void)width;
  (void)height;
  const std::string prefix = std::string(kind) + "-";
  for (const auto& target : liveTargets) {
    if (target.rfind(prefix, 0) != 0) continue;
    modules::CompositorRenderPlanLayer layer;
    layer.layerId = "ograf:" + target;
    layer.kind = kOgrafLayerKind;
    layer.sourceId = layer.participantId = "ograf:" + target;
    layer.order = std::atoi(target.c_str() + prefix.size());
    layer.rect = {0.f, 0.f, 1.f, 1.f};  // normalized: the whole canvas (targets render at its size)
    layer.fitMode = "fill";
    layer.borderStyle = "none";
    layers.push_back(std::move(layer));
  }
}

[[nodiscard]] inline bool isOgrafLayer(const modules::CompositorRenderPlanLayer& layer) {
  return layer.kind == kOgrafLayerKind;
}

}  // namespace corevideo::ograf
