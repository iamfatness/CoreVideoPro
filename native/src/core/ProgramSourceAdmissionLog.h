#pragma once

#include "modules/Interfaces.h"

#include <algorithm>
#include <atomic>
#include <iterator>
#include <cstddef>
#include <mutex>
#include <set>
#include <map>
#include <string>
#include <unordered_set>
#include <vector>

namespace corevideo::core {

// A SOURCE PROGRAM CANNOT DRAW IS NEVER SILENT (owner report 2026-12-24 16:20).
//
// Program admits only exactly prepared GPU views (ProgramSourceAdmissionPolicy).
// When a source's preparation fails or is refused, Program draws the layer
// without a picture: an empty Tiles box, no background. The isolated Preview
// owner keeps its own images, so Preview can look right at the same moment.
// That night Program showed empty tiles and no background for three Takes and
// neither log said a word; the refusal lived only in a snapshot field.
//
// Render-thread observer of each produced Program frame's admissions. A source
// that stays "unavailable" for kReportAfterTicks consecutive frames gets ONE
// line naming it and the reason; a reason change, its recovery and its leaving
// Program get one line each. "held" is a drawn picture (a slow source), not a
// refusal. Bounded: at most kMaxTracked sources, no per-frame output.
class ProgramSourceAdmissionLog {
 public:
  static constexpr int kReportAfterTicks = 30;  // 500 ms at 60 fps
  static constexpr std::size_t kMaxTracked = 64;

  std::vector<std::string> observe(const std::vector<modules::ProgramSourceAdmission>& admissions) {
    std::vector<std::string> lines;
    std::unordered_set<std::string> seen;
    for (const auto& admission : admissions) {
      if (admission.sourceId.empty() || !seen.insert(admission.sourceId).second) continue;
      auto it = tracked_.find(admission.sourceId);
      const bool refused = admission.state == "unavailable";
      if (!refused) {
        if (it != tracked_.end()) {
          if (it->second.reported) {
            lines.push_back("[program-source] '" + admission.sourceId + "' back on Program after " +
                std::to_string(it->second.ticks) + " frames without a picture\n");
          }
          tracked_.erase(it);
        }
        continue;
      }
      if (it == tracked_.end()) {
        if (tracked_.size() >= kMaxTracked) continue;
        it = tracked_.emplace(admission.sourceId, Episode{}).first;
      }
      auto& episode = it->second;
      ++episode.ticks;
      if (episode.reported && episode.reason != admission.reason) {
        lines.push_back("[program-source] '" + admission.sourceId + "' still not drawn on Program: reason=" +
            admission.reason + " (was " + episode.reason + ")\n");
      }
      episode.reason = admission.reason;
      if (!episode.reported && episode.ticks >= kReportAfterTicks) {
        episode.reported = true;
        lines.push_back("[program-source] '" + admission.sourceId + "' not drawn on Program for " +
            std::to_string(episode.ticks) + " frames: reason=" + admission.reason +
            " (Program shows the layer without a picture; Preview may still show it)\n");
      }
    }
    for (auto it = tracked_.begin(); it != tracked_.end();) {
      if (seen.count(it->first)) { ++it; continue; }
      if (it->second.reported) {
        lines.push_back("[program-source] '" + it->first + "' left Program after " +
            std::to_string(it->second.ticks) + " frames without a picture\n");
      }
      it = tracked_.erase(it);
    }
    return lines;
  }

  [[nodiscard]] std::size_t tracked() const { return tracked_.size(); }

  // The operator warning (#1562): every source reported above (unavailable for at
  // least kReportAfterTicks frames) and still on Program without a picture.
  struct NotDrawing { std::string sourceId, reason; int frames = 0; };
  [[nodiscard]] std::vector<NotDrawing> notDrawing() const {
    std::vector<NotDrawing> result;
    for (const auto& [id, episode] : tracked_)
      if (episode.reported) result.push_back({id, episode.reason, episode.ticks});
    return result;
  }

 private:
  struct Episode {
    int ticks = 0;
    bool reported = false;
    std::string reason;
  };
  std::map<std::string, Episode> tracked_;
};

// Test-only (#1562): Program's preparation of the named sources is forced to fail at
// the core boundary, so a test can drive the "Program sources not drawing" warning end
// to end without a GPU. Armed only by an in-process call from native/tests/; no env var,
// command, config key or wire field reaches it. One relaxed load per Program frame.
namespace detail {
inline std::atomic<bool>& programPreparationFailureArmed() noexcept { static std::atomic<bool> armed{false}; return armed; }
inline std::mutex& programPreparationFailureMutex() noexcept { static std::mutex mutex; return mutex; }
inline std::set<std::string>& programPreparationFailureIds() { static std::set<std::string> ids; return ids; }
}  // namespace detail

inline void setProgramSourcePreparationFailureForTest(const std::string& sourceId, bool fail) {
  std::lock_guard<std::mutex> lock(detail::programPreparationFailureMutex());
  auto& ids = detail::programPreparationFailureIds();
  if (fail) ids.insert(sourceId); else ids.erase(sourceId);
  detail::programPreparationFailureArmed().store(!ids.empty(), std::memory_order_relaxed);
}

// Rewrites (or adds) the admission of each forced source as a failed preparation.
inline void applyForcedProgramPreparationFailures(std::vector<modules::ProgramSourceAdmission>& admissions) {
  if (!detail::programPreparationFailureArmed().load(std::memory_order_relaxed)) return;
  std::lock_guard<std::mutex> lock(detail::programPreparationFailureMutex());
  for (const auto& id : detail::programPreparationFailureIds()) {
    auto it = std::find_if(admissions.begin(), admissions.end(), [&](const auto& a) { return a.sourceId == id; });
    if (it == admissions.end()) { admissions.emplace_back(); it = std::prev(admissions.end()); it->sourceId = id; }
    it->state = "unavailable"; it->reason = "preparation-failed"; it->actualFrameId = -1;
  }
}

}  // namespace corevideo::core
