#pragma once

#include <string>
#include <string_view>

namespace corevideo::core {

// C03: what a `screen-share` route binds, and the owner's hold rule.
//
// Owner ruling (DECISIONS.md, C03): when the share stops while it is on
// Program, HOLD THE LAST PICTURE until the operator changes the scene; never
// auto-Take. Decisions this policy makes that the spec did not (flagged for the
// owner): the hold survives leaving the meeting and Engine off (nothing here is
// cleared by time or by the engine), and the held picture binds on the Program
// scene it was held for ONLY, so a Preview cue of another share scene shows
// empty, never the held slides.
//
// Pure: no frames, no clock, no I/O. MediaCore owns one under coreMutex,
// observes once per render tick before any plan is built, and every plan build
// (including the frameless ones: sessionState, armTakeRecord, the audio worker)
// asks bind(sceneId).
class ScreenShareHold {
 public:
  // liveShareKey: the share frame key decoded THIS tick ("share:<pid>"), "" when none.
  void observe(std::string_view programSceneId, bool programHasShareRoute, std::string_view liveShareKey) {
    live_.assign(liveShareKey);
    // Rule 1: a changed Program scene releases the hold.
    // Rule 2: a Program scene with no share route holds nothing.
    if (!held_.empty() && (programSceneId != heldSceneId_ || !programHasShareRoute)) {
      held_.clear();
      heldSceneId_.clear();
    }
    // Rule 3: a live share on a Program scene that shows a share becomes the
    // picture to hold, for that scene.
    if (!live_.empty() && programHasShareRoute) {
      held_ = live_;
      heldSceneId_.assign(programSceneId);
    }
    // Rule 4: with no live share the held key stands. Not cleared by time, by
    // leaving the meeting, or by Engine off.
  }

  // What a screen-share route in `sceneId` binds: the live key; else the held
  // key when `sceneId` is the Program scene it was held for; else "".
  [[nodiscard]] std::string bind(std::string_view sceneId) const {
    if (!live_.empty()) return live_;
    if (!held_.empty() && sceneId == heldSceneId_) return held_;
    return {};
  }

  // The bus must keep this source alive ("" = nothing held).
  [[nodiscard]] const std::string& heldKey() const { return held_; }
  // The held key is in use because nothing is live.
  [[nodiscard]] bool holding() const { return live_.empty() && !held_.empty(); }
  [[nodiscard]] const std::string& liveKey() const { return live_; }
  [[nodiscard]] const std::string& heldSceneId() const { return heldSceneId_; }

 private:
  std::string live_;
  std::string held_;
  std::string heldSceneId_;
};

}  // namespace corevideo::core
