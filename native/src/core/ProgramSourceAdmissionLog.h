#pragma once

#include "modules/Interfaces.h"

#include <cstddef>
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

 private:
  struct Episode {
    int ticks = 0;
    bool reported = false;
    std::string reason;
  };
  std::map<std::string, Episode> tracked_;
};

}  // namespace corevideo::core
