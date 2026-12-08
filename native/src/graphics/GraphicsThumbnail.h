#pragma once
#include "compositor/LowerThirdAppearance.h"
#include "graphics/GraphicsTemplate.h"
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>
namespace corevideo::graphics {
// Package worker only. Named unsupported states on non-native typography builds.
// `palette` (token -> #RRGGBBAA; null = reference appearance) recolours a
// declarative look the way Program would (graphics styles slice 11).
rpc::Json renderGraphicsThumbnail(const std::string& id,std::shared_ptr<const GraphicsTemplate> definition = {},const rpc::Json& palette = {});

// The thumbnail box: the look's own aspect, scaled to fit maxWidth x maxHeight
// (scale = min(maxW/w, maxH/h), rounded, at least 1 px). Library thumbnails use
// 320 x 180, row thumbnails 160 x 90. Compiled on every backend.
std::pair<int, int> graphicsThumbnailSize(double width, double height, int maxWidth, int maxHeight);

struct GraphicsThumbnailPng {
  std::vector<uint8_t> png;
  int width = 0, height = 0;
  std::string warning, backend;
  bool supported = false;
};
// Row thumbnails (Graphics Operate P2), package worker only. `input` is the
// row's resolved Program template input (fields, brand, palette, image); null
// draws the compatibility look from `appearance` plus name/title.
GraphicsThumbnailPng renderGraphicsInstanceThumbnail(std::shared_ptr<const GraphicsTemplateInput> input,
    const compositor::LowerThirdAppearance& appearance, const std::string& name, const std::string& title, int maxWidth, int maxHeight);
}
