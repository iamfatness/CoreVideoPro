#pragma once
#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "core/SourceBus.h"

namespace corevideo::core {

// C03: one bus source per Zoom screen share, keyed by its decoded-frame key
// "share:<pid>" (modules/ZoomShareFrameKey.h), kind "zoom-share".
//
// Why a separate kind: gatherSourceVideo rebuilds the Zoom frame list from the
// engine's subscription roster, and that roster lists only participant-video
// subscriptions (ZoomEngineState). A share frame filed under kind "zoom" would
// be dropped before any render plan saw it. Kind "zoom-share" gets its own
// bucket and is appended after the Zoom frames in both gather paths.
//
// Lifecycle (#554: lifecycle is where a migration regresses): the source keeps
// its LAST frame and re-emits it every poll. syncZoomShareSources removes a
// share absent from this tick's decoded frames UNLESS it is the key the
// screen-share hold (core/ScreenShareHold.h) still needs, which is how Program
// keeps the last picture after a share ends.
class ZoomShareSource final : public ISource {
 public:
  explicit ZoomShareSource(std::string frameKey) {
    descriptor_.sourceId = std::move(frameKey);
    descriptor_.kind = "zoom-share";
    descriptor_.pixelFormat = "i420";
  }
  const SourceDescriptor& descriptor() const override { return descriptor_; }

  void setLatest(modules::VideoFrame frame) {
    latest_ = std::move(frame);
    hasFrame_ = true;
    descriptor_.hasVideo = true;
    descriptor_.width = latest_.i420Width > 0 ? latest_.i420Width
        : (latest_.pixelWidth > 0 ? latest_.pixelWidth : latest_.width);
    descriptor_.height = latest_.i420Height > 0 ? latest_.i420Height
        : (latest_.pixelHeight > 0 ? latest_.pixelHeight : latest_.height);
    counters_.framesIngested += 1;  // diagnostic; the bus publishes its own deduped count
    counters_.lastFrameId = latest_.frameId;
  }

  SourceTick poll(int64_t) override {
    SourceTick tick;
    if (hasFrame_) {
      tick.video.push_back(latest_);  // shared_ptr payload: cheap copy
      tick.health = SourceHealth::Producing;
    } else {
      tick.health = SourceHealth::Warming;
    }
    return tick;
  }
  SourceIngestCounters counters() const override { return counters_; }

 private:
  SourceDescriptor descriptor_;
  modules::VideoFrame latest_;
  bool hasFrame_ = false;
  SourceIngestCounters counters_;
};

// `shareFrames`: this tick's decoded share frames (participantId "share:<pid>").
// `keepKey`: the share key the hold still needs ("" = none); never removed.
// Removal is by KIND, so a Zoom camera, capture or media source is never touched.
inline void syncZoomShareSources(SourceBus& bus, const std::vector<modules::VideoFrame>& shareFrames,
                                 std::string_view keepKey) {
  std::unordered_set<std::string> present;
  for (const auto& frame : shareFrames) {
    if (frame.participantId.empty()) continue;
    present.insert(frame.participantId);
    if (!bus.contains(frame.participantId)) {
      bus.add(std::make_shared<ZoomShareSource>(frame.participantId));
    }
    ISource* existing = bus.sourceFor(frame.participantId);
    if (existing && existing->descriptor().kind == "zoom-share") {
      static_cast<ZoomShareSource*>(existing)->setLatest(frame);
    }
  }
  for (const auto& id : bus.sourceIds()) {
    const ISource* source = bus.sourceFor(id);
    if (source && source->descriptor().kind == "zoom-share" && !present.contains(id) && id != keepKey) {
      bus.remove(id);
    }
  }
}

}  // namespace corevideo::core
