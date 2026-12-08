#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace corevideo::core {

// WHO DOES A FOLLOW-SPEAKER ROUTE SHOW THIS TICK? (#478 controller ruling N2;
// #1387 owner rule 2026-12-07)
//
// Owner rule: "Hold the last active speaker who isn't the host in the
// active-speaker spot and don't drop them from the view." A follow-speaker
// (`active-speaker` mode) route shows the DIRECTED speaker —
// ZoomActiveSpeakerDirector's choice among the shell's sources — and, when that
// guest cannot be shown, the most recent previously directed guest who can.
//
// THE PICTURE. Binding an id with no frame paints the compositor's bus-health
// slate (warming/failed, #535 slice 4a) ON PROGRAM, so the binding stays
// frame-validated: an id is bound only while the gather carries a content frame
// for it. What changed in #1387 is who keeps that frame: MediaCore names every
// remembered guest of this meeting to the source bus (`keepAlive`), and the bus
// keeps their LAST picture after the engine lets their subscription go (camera
// off, an off-air edit, the video budget, a network stall). The Program pass
// then applies that source's own dropout policy to it (hold the last frame, the
// default, or black after kOnAirStallNs; Preview and multiview always hold).
// A guest who never produced a picture in this meeting has nothing on the bus,
// so is never bound: still no slate on Program.
//
// WHO IS STILL SHOWABLE. An id is skipped when the caller says it is not
// eligible (the Zoom host, the CoreVideo account, an operator-excluded person,
// or a guest who already has their own box in this scene: one person per
// plan). The DIRECTED id is trusted for presence: the director already holds an
// absent incumbent for its 60 s grace and lets them go after it. A PREVIOUSLY
// directed id is held only while they are still in the meeting, so a guest who
// left is never brought back after the director let them go.
//
// THE MEETING. Zoom reuses per-meeting user ids, so the history is scoped to
// one meeting: the caller passes the engine's speaker epoch, which moves on
// join, leave, Engine off and every new engine process, and a moved epoch
// forgets everyone (and `keepAlive` names nobody for any other epoch).
//
// Pure: no locks, no I/O; the caller owns it (MediaCore, under coreMutex).
class FollowSpeakerHold {
 public:
  static constexpr std::size_t kMaxRemembered = 8;

  // Record this tick's directed speaker ("" when none) under `epoch`.
  void observe(std::uint64_t epoch, const std::string& directedSpeakerId) {
    if (epoch != epoch_) {
      epoch_ = epoch;
      recent_.clear();
    }
    directed_ = directedSpeakerId;
    if (directedSpeakerId.empty()) {
      return;
    }
    recent_.erase(std::remove(recent_.begin(), recent_.end(), directedSpeakerId), recent_.end());
    recent_.insert(recent_.begin(), directedSpeakerId);
    if (recent_.size() > kMaxRemembered) {
      recent_.resize(kMaxRemembered);
    }
  }

  // The most recent remembered guest the route may show: eligible, still in the
  // meeting unless directed now, and with a content frame in this tick's gather.
  // "" for nobody (the caller renders the layer empty, never a slate).
  template <typename HasFrame, typename Eligible, typename Present>
  [[nodiscard]] std::string pick(HasFrame&& hasFrame, Eligible&& eligible, Present&& present) const {
    for (const auto& id : recent_) {
      if (!eligible(id)) continue;
      if (id != directed_ && !present(id)) continue;
      if (hasFrame(id)) return id;
    }
    return {};
  }

  // Frame-only form (every remembered id eligible and present).
  template <typename HasFrame>
  [[nodiscard]] std::string pick(HasFrame&& hasFrame) const {
    return pick(hasFrame, [](const std::string&) { return true; }, [](const std::string&) { return true; });
  }

  // The guests whose last picture the source bus must keep: this meeting's
  // remembered guests, and nobody for any other epoch.
  [[nodiscard]] std::vector<std::string> keepAlive(std::uint64_t epoch) const {
    return epoch == epoch_ ? recent_ : std::vector<std::string>{};
  }

  void clear() {
    recent_.clear();
    directed_.clear();
  }

  [[nodiscard]] const std::vector<std::string>& remembered() const { return recent_; }

 private:
  std::uint64_t epoch_ = 0;
  std::string directed_;
  std::vector<std::string> recent_;
};

}  // namespace corevideo::core
