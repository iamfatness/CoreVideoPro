#pragma once

// The `browserSources` node (docs/reference/browser-sources.md "Health"): one
// serializer for the session snapshot (CoreStateCapture) and the
// browser-add / remove / reload reply (MediaCore::browserSourcesState), so the
// two can never disagree on a key. OGraf lane 1 Task 6 (#1571).

#include "modules/BrowserSourceHostAdapter.h"
#include "rpc/Json.h"

#include <utility>
#include <vector>

namespace corevideo::core {

inline rpc::Json browserSourceJson(const modules::BrowserSourceTelemetry& item) {
  return rpc::Json::Object{
      {"id", item.id},
      {"url", item.url},
      {"width", item.width},
      {"height", item.height},
      {"fps", item.fps},
      {"measuredFps", item.measuredFps},
      {"running", item.running},
      {"gaveUp", item.gaveUp},
      {"restartCount", item.restartCount},
      {"consecutiveFailures", item.consecutiveFailures},
      {"health", item.health},
      {"lastError", item.lastError},
      {"framesReceived", static_cast<double>(item.framesReceived)},
      // Per Program tick: painted = a fresh frame, held = no change on a page that
      // stopped changing (counted, passes the release gate), late = no answer once
      // steady or a frame an animating page missed (#1609), dropped = a fresh
      // frame the core could not place (never a hold). missed = the part of late
      // that was a NoChange on an animating page (diagnostic).
      {"framesPainted", static_cast<double>(item.framesPainted)},
      {"framesHeld", static_cast<double>(item.framesHeld)},
      {"framesLate", static_cast<double>(item.framesLate)},
      {"framesDropped", static_cast<double>(item.framesDropped)},
      {"framesMissed", static_cast<double>(item.framesMissed)},
      {"steady", item.steady},
      {"generation", static_cast<double>(item.generation)},
      {"adapterLuid", item.adapterLuid},
      {"isoReady", item.isoReady},
      {"isoError", item.isoError},
      {"engine", item.engine},
  };
}

inline rpc::Json browserSourcesJson(const std::vector<modules::BrowserSourceTelemetry>& items) {
  rpc::Json::Array sources;
  sources.reserve(items.size());
  for (const auto& item : items) {
    if (item.kind == "ograf-target") continue;  // OGraf targets are in the ograf node
    sources.emplace_back(browserSourceJson(item));
  }
  return rpc::Json(std::move(sources));
}

}  // namespace corevideo::core
