#include "core/SourceVideoIngress.h"

#include <algorithm>
#include <iterator>
#include <utility>

#include "core/CaptureBusRoster.h"
#include "core/MediaBusRoster.h"
#include "core/MediaTransports.h"

namespace corevideo::core {

CaptureVideoToSourceBus::CaptureVideoToSourceBus(SourceBus& bus) : bus_(bus) {}
void CaptureVideoToSourceBus::publish(modules::VideoFrame frame) {
  publishHeldCaptureFrame(bus_, std::move(frame));
}
void CaptureVideoToSourceBus::end(const std::string& participantId) {
  endHeldCaptureFrame(bus_, participantId);
}

// The native adapters publish onto SourceBus before this function runs. Keep
// the legacy draw order and the Zoom subscription roster's authority in one
// place: capture and media survive the roster rebuild, while an absent Zoom
// frame can still be represented by its metadata-only roster entry.
std::vector<modules::VideoFrame> gatherSourceVideo(
    SourceBus& bus, MediaTransports* mediaTransports,
    const std::vector<modules::VideoFrame>& engineFrames,
    const std::vector<modules::VideoFrame>& browserFrames,
    bool engineLive, int64_t mediaPresentationTime100ns, int64_t nowNs,
    const std::unordered_set<std::string>& keepZoomIds) {
  syncCaptureSources(bus, browserFrames);
  if (mediaTransports) {
    for (const auto& change : mediaTransports->collectExpiredReleases(nowNs)) {
      if (!change.added) bus.remove(change.sourceId);
    }
  }

  // C03: "zoom-share" frames get their own bucket. The Zoom bucket is rebuilt
  // from the engine's participant-video roster below, which never lists a
  // share, so a share filed there would be dropped before any plan saw it.
  std::vector<modules::VideoFrame> captureFrames, slateFrames, zoomFrames, shareFrames, mediaFrames;
  if (!bus.empty()) {
    auto result = bus.ingest(mediaPresentationTime100ns, nowNs,
        [engineLive](const SourceDescriptor& descriptor) {
          if (descriptor.kind == "still") return false;
          if (engineLive && descriptor.kind == "zoom-slate") return false;
          return true;
        });
    for (size_t index = 0; index < result.video.size(); ++index) {
      const auto& kind = index < result.videoKinds.size() ? result.videoKinds[index] : std::string{};
      auto& bucket = kind == "zoom-slate" ? slateFrames
          // Bars & tone (#1429, kind "builtin") rides the capture bucket: it is
          // not a Zoom participant, so the roster merge below must keep it.
          : (kind == "capture" || kind == "builtin") ? captureFrames
          : kind == "media" ? mediaFrames
          : kind == "zoom-share" ? shareFrames : zoomFrames;
      bucket.push_back(std::move(result.video[index]));
    }
  }

  // #1387: a held follow-speaker guest the engine roster no longer lists keeps
  // the picture the bus retained for them (at most kMaxRemembered ids).
  std::vector<modules::VideoFrame> keptZoomFrames;
  if (engineLive && !engineFrames.empty() && !keepZoomIds.empty()) {
    for (const auto& frame : zoomFrames) {
      if (!frame.hasContent() || keepZoomIds.find(frame.participantId) == keepZoomIds.end()) continue;
      const bool listed = std::any_of(engineFrames.begin(), engineFrames.end(),
          [&](const modules::VideoFrame& entry) { return entry.participantId == frame.participantId; });
      if (!listed) keptZoomFrames.push_back(frame);
    }
  }

  std::vector<modules::VideoFrame> frames;
  frames.insert(frames.end(), slateFrames.begin(), slateFrames.end());
  frames.insert(frames.end(), captureFrames.begin(), captureFrames.end());
  frames.insert(frames.end(), std::make_move_iterator(zoomFrames.begin()),
                std::make_move_iterator(zoomFrames.end()));
  frames.insert(frames.end(), shareFrames.begin(), shareFrames.end());
  frames.insert(frames.end(), mediaFrames.begin(), mediaFrames.end());
  if (engineLive && !engineFrames.empty()) {
    std::vector<modules::VideoFrame> merged;
    merged.reserve(engineFrames.size() + shareFrames.size() + captureFrames.size() + mediaFrames.size());
    for (auto engineFrame : engineFrames) {
      const auto withContent = std::find_if(frames.begin(), frames.end(),
          [&](const modules::VideoFrame& candidate) {
            return candidate.participantId == engineFrame.participantId &&
                   candidate.hasContent();
          });
      merged.push_back(withContent != frames.end() ? *withContent : std::move(engineFrame));
    }
    for (auto& kept : keptZoomFrames) merged.push_back(std::move(kept));
    for (auto& share : shareFrames) merged.push_back(std::move(share));
    for (auto& capture : captureFrames) merged.push_back(std::move(capture));
    for (auto& media : mediaFrames) merged.push_back(std::move(media));
    return merged;
  }
  return frames;
}

void appendStillSourceVideo(SourceBus& bus,
    const std::vector<modules::VideoFrame>& stillFrames,
    int64_t mediaPresentationTime100ns, int64_t nowNs,
    std::vector<modules::VideoFrame>& frames) {
  syncMediaSources(bus, stillFrames, "still");
  auto stills = bus.ingest(mediaPresentationTime100ns, nowNs,
      [](const SourceDescriptor& descriptor) { return descriptor.kind == "still"; });
  frames.insert(frames.end(), std::make_move_iterator(stills.video.begin()),
                std::make_move_iterator(stills.video.end()));
}

// SourceBus owns counters and health; this is their one wire projection. The
// policy callback is shell/core presentation state and defaults to hold.
rpc::Json sourceHealthState(const SourceBus* bus, int64_t nowNs,
    const std::function<SourcePresentationPolicy(const std::string&)>& policyFor) {
  return sourceHealthState(bus ? bus->snapshot(nowNs) : std::vector<SourceBus::SourceStatus>{}, policyFor);
}
rpc::Json sourceHealthState(const std::vector<SourceBus::SourceStatus>& statuses,
    const std::function<SourcePresentationPolicy(const std::string&)>& policyFor) {
  rpc::Json::Array sources;
  {
    for (const auto& source : statuses) {
      const auto policy = policyFor(source.descriptor.sourceId);
      rpc::Json::Object row{
          {"sourceId", source.descriptor.sourceId},
          {"kind", source.descriptor.kind},
          {"width", source.descriptor.width},
          {"height", source.descriptor.height},
          {"framesIngested", static_cast<double>(source.counters.framesIngested)},
          {"droppedFrames", static_cast<double>(source.counters.droppedFrames)},
          {"hasVideo", source.descriptor.hasVideo},
          {"hasAudio", source.descriptor.hasAudio},
          {"audioPacketsIngested", static_cast<double>(source.counters.audioPacketsIngested)},
          {"audioSamplesIngested", static_cast<double>(source.counters.audioSamplesIngested)},
          {"health", sourceHealthName(source.health)},
          // #1074 review: the bus's own age of the last NEW frame (ms), or
          // null before the first frame. `health` turns "stalled" at 200 ms
          // (diagnostic); on air a Zoom source stalls at kOnAirStallNs.
          {"sinceLastNewFrameMs", source.sinceLastNewFrameNs < 0
               ? rpc::Json{nullptr}
               : rpc::Json{static_cast<double>(source.sinceLastNewFrameNs / 1'000'000)}},
          {"dropoutPolicy", policy.dropoutPolicy},
          {"displayName", policy.displayName},
      };
      if (source.descriptor.kind == "capture") {
        const auto& capture = source.capture;
        row.emplace("liveness", capture ? captureLivenessName(capture->decision.phase) : "unreported");
        row.emplace("onAir", sourceHealthName(capture ? capture->decision.health : SourceHealth::Producing));
        row.emplace("lastSampleAgeMs", capture
            ? rpc::Json(static_cast<double>(capture->lastSampleAgeNs) / 1'000'000.0) : rpc::Json(nullptr));
        row.emplace("lossReason", capture ? captureLossReasonName(capture->reason) : "");
        row.emplace("failInMs", capture && capture->decision.failInNs > 0
            ? rpc::Json(static_cast<double>(capture->decision.failInNs) / 1'000'000.0) : rpc::Json(nullptr));
        row.emplace("dropoutPolicyApplies", capture && capture->decision.policyApplies);
      }
      sources.emplace_back(std::move(row));
    }
  }
  return rpc::Json{sources};
}

} // namespace corevideo::core
