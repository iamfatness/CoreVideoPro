#pragma once

#include "modules/Interfaces.h"
#include "rpc/Json.h"
#include <cstddef>
#include <string>
#include <vector>

namespace corevideo::core {

// Where the core drew each video layer of the last plan it built for a bus
// (snapshot previewPlacement / programPlacement, CVP Remote framing from the
// Preview tile). These are the composited boxes, Tiles members and layout-placed
// routes included, so a remote page never re-derives the layout. publish() runs
// on the render path every tick: it rewrites the boxes in place and allocates
// only when a plan has more video layers (or longer ids) than any plan before
// it. The JSON is built by the snapshot reader, never here.
class RenderedPlacement {
 public:
  struct Box {
    std::string layerId, sourceId;
    int order = 0;
    float x = 0.f, y = 0.f, width = 0.f, height = 0.f;
    float cropLeftPercent = 0.f, cropRightPercent = 0.f;
  };

  void publish(const modules::CompositorRenderPlan& plan) {
    sceneId_.assign(plan.sceneId);
    count_ = 0;
    for (const auto& layer : plan.layers) {
      if (!isVideo(layer)) continue;
      if (count_ == boxes_.size()) boxes_.emplace_back();
      auto& box = boxes_[count_++];
      box.layerId.assign(layer.layerId);
      box.sourceId.assign(layer.sourceId);
      box.order = layer.order;
      box.x = layer.rect.x;
      box.y = layer.rect.y;
      box.width = layer.rect.width;
      box.height = layer.rect.height;
      box.cropLeftPercent = layer.sourceCropLeftPercent;
      box.cropRightPercent = layer.sourceCropRightPercent;
    }
  }

  void invalidate() {
    sceneId_.clear();
    count_ = 0;
  }

  const std::string& sceneId() const { return sceneId_; }
  size_t size() const { return count_; }
  const Box& at(size_t index) const { return boxes_[index]; }

  // {sceneId, boxes: [{layerId, sourceId, order, x, y, w, h, cropLeftPercent, cropRightPercent}]}:
  // canvas-relative 0..1, in plan order (the reader sorts by order for hit tests).
  rpc::Json json() const {
    rpc::Json::Array boxes;
    boxes.reserve(count_);
    for (size_t index = 0; index < count_; ++index) {
      const auto& box = boxes_[index];
      boxes.push_back(rpc::Json::Object{
          {"layerId", box.layerId},
          {"sourceId", box.sourceId},
          {"order", box.order},
          {"x", static_cast<double>(box.x)},
          {"y", static_cast<double>(box.y)},
          {"w", static_cast<double>(box.width)},
          {"h", static_cast<double>(box.height)},
          {"cropLeftPercent", static_cast<double>(box.cropLeftPercent)},
          {"cropRightPercent", static_cast<double>(box.cropRightPercent)},
      });
    }
    return rpc::Json::Object{{"sceneId", sceneId_}, {"boxes", rpc::Json{boxes}}};
  }

 private:
  // The same video predicate as RenderedProgramSources: a picture someone can frame.
  static bool isVideo(const modules::CompositorRenderPlanLayer& layer) {
    return !layer.sourceId.empty() && !layer.hasOverlayContent && layer.opacity > 0.f &&
        (layer.kind == "participant-video" || layer.kind == "screen-share" || layer.kind == "media-video");
  }

  std::string sceneId_;
  std::vector<Box> boxes_;
  size_t count_ = 0;
};

}  // namespace corevideo::core
