#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace corevideo::core {

// Panelist tally (#1426, fix round 1; spec ruling 2026-12-13). From the Take press until Program
// actually shows the incoming scene, including a whole cold-media hold and the Program buffer's
// delivery delay, the pending Program scene's sources are reported as Preview. Program attribution
// follows the DELIVERED frame, Preview the plan built this tick, so without this the incoming people
// were in neither list for 70-200 ms and the panelist's page flashed green.
//
// Armed at the Take's scene load with the sources Preview last rendered for that scene (every Take
// takes what Preview showed). A source leaves as soon as the delivered Program shows it. The rest
// leave once the delivered Program shows the target scene with no transition or hold running, and
// all of them leave when the loaded Program scene is no longer the target (cancelled, superseded).
// No timer: a real cut-away is never hidden. Render thread and command thread, both under coreMutex.
class PendingTakeTally {
 public:
  void arm(std::string targetSceneId, std::vector<std::string> sources) {
    targetSceneId_ = std::move(targetSceneId);
    sources_ = std::move(sources);
    if (sources_.empty()) targetSceneId_.clear();
  }
  void clear() {
    targetSceneId_.clear();
    sources_.clear();
  }
  // Returns true when the pending list changed.
  bool observe(const std::string& loadedSceneId, const std::string& deliveredSceneId,
               const std::vector<std::string>& deliveredSources, bool transitionRunning) {
    if (sources_.empty()) return false;
    if (loadedSceneId != targetSceneId_ || (deliveredSceneId == targetSceneId_ && !transitionRunning)) {
      clear();
      return true;
    }
    const auto before = sources_.size();
    sources_.erase(std::remove_if(sources_.begin(), sources_.end(),
                                  [&](const std::string& id) {
                                    return std::find(deliveredSources.begin(), deliveredSources.end(), id) !=
                                           deliveredSources.end();
                                  }),
                   sources_.end());
    if (sources_.empty()) targetSceneId_.clear();
    return sources_.size() != before;
  }
  const std::vector<std::string>& sources() const { return sources_; }
  bool empty() const { return sources_.empty(); }

 private:
  std::string targetSceneId_;
  std::vector<std::string> sources_;
};

// The tally's Preview bus: the rendered Preview sources plus the pending Take's sources, with its own
// revision (moves by one whenever the list or the scene id changes, never backwards). The fact and
// the snapshot's `tallyPreview` carry this one bus, so the shell's per-bus revision gate never mixes
// two counters.
class TallyPreviewBus {
 public:
  bool update(const std::string& sceneId, const std::vector<std::string>& preview,
              const std::vector<std::string>& pending) {
    std::vector<std::string> next = preview;
    for (const auto& id : pending)
      if (std::find(next.begin(), next.end(), id) == next.end()) next.push_back(id);
    if (next == sources_ && sceneId == sceneId_) return false;
    sources_ = std::move(next);
    sceneId_ = sceneId;
    ++revision_;
    return true;
  }
  uint64_t revision() const { return revision_; }
  const std::string& sceneId() const { return sceneId_; }
  const std::vector<std::string>& sources() const { return sources_; }

 private:
  std::string sceneId_;
  std::vector<std::string> sources_;
  uint64_t revision_ = 0;
};

}  // namespace corevideo::core
