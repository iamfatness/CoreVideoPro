#pragma once

#include <cstdint>
#include <string>
#include <string_view>


namespace corevideo::core {

// C03: what a `screen-share` route binds, and the owner's hold rule.
//
// Owner ruling (DECISIONS.md, C03): when the share stops while it is on
// Program, HOLD THE LAST PICTURE until the operator changes the scene; never
// auto-Take. Decisions this policy makes that the spec did not (flagged for the
// owner): the hold survives leaving the meeting and Engine off (nothing here is
// cleared by time or by the engine) but never a NEW meeting (review round 1,
// #478); a fade away keeps it for the outgoing scene until the transition
// completes; and the held picture binds on the scene it was held for ONLY, so
// a Preview cue of another share scene shows empty, never the held slides.
//
// Pure: no frames, no clock, no I/O. MediaCore owns one under coreMutex,
// observes once per render tick before any plan is built, and every plan build
// (including the frameless ones: sessionState, armTakeRecord, the audio worker)
// asks bind(sceneId).
class ScreenShareHold {
 public:
  // liveShareKey: the share frame key that is LIVE this tick ("share:<pid>",
  // from liveShareKeyFor: the engine reports that share active), "" when none.
  // transitionOutgoingSceneId: the scene a Take transition is still fading out
  // (fade/dip/wipe, or a cut waiting on cold media), "" when none.
  // joinEpoch: moves on every meeting JOIN only (not on leave or Engine off).
  void observe(std::string_view programSceneId, bool programHasShareRoute, std::string_view liveShareKey,
               std::string_view transitionOutgoingSceneId = {}, std::uint64_t joinEpoch = 0) {
    live_.assign(liveShareKey);
    if (!held_.empty()) {
      // Rule 0 (review round 1, #478): a NEW meeting never inherits the last
      // meeting's picture; Zoom reuses per-meeting user ids.
      const bool newMeeting = joinEpoch != heldJoinEpoch_;
      // Rule 1: the Program scene changed, and the held scene is not the one a
      // transition is still fading out (a fade keeps it until it completes).
      const bool sceneGone = heldSceneId_ != programSceneId && heldSceneId_ != transitionOutgoingSceneId;
      // Rule 2: the held Program scene no longer shows a share.
      const bool layerGone = heldSceneId_ == programSceneId && !programHasShareRoute;
      if (newMeeting || sceneGone || layerGone) {
        held_.clear();
        heldSceneId_.clear();
        heldFrameAvailable_ = false;
      }
    }
    // Rule 3: a live share on a Program scene that shows a share becomes the
    // picture to hold, for that scene and this meeting.
    if (!live_.empty() && programHasShareRoute) {
      held_ = live_;
      heldSceneId_.assign(programSceneId);
      heldJoinEpoch_ = joinEpoch;
      heldFrameAvailable_ = true;
    }
    // Rule 4: with no live share the held key stands. Not cleared by time, by
    // leaving the meeting, or by Engine off.
  }

  // Whether the held key's picture still exists this tick (the bus kept it, or
  // the gather has it). A hold with no picture binds nothing: the layer renders
  // blank (#480), never a slate.
  void setHeldFrameAvailable(bool available) { heldFrameAvailable_ = available; }

  // What a screen-share route in `sceneId` binds: the live key; else the held
  // key when `sceneId` is the scene it was held for and its picture exists;
  // else "".
  [[nodiscard]] std::string bind(std::string_view sceneId) const {
    if (!live_.empty()) return live_;
    if (!held_.empty() && heldFrameAvailable_ && sceneId == heldSceneId_) return held_;
    return {};
  }

  // The bus must keep this source alive ("" = nothing held).
  [[nodiscard]] const std::string& heldKey() const { return held_; }
  // The held key is in use because nothing is live.
  [[nodiscard]] bool holding() const { return live_.empty() && !held_.empty(); }
  [[nodiscard]] bool heldFrameAvailable() const { return !held_.empty() && heldFrameAvailable_; }
  [[nodiscard]] const std::string& liveKey() const { return live_; }
  [[nodiscard]] const std::string& heldSceneId() const { return heldSceneId_; }

 private:
  std::string live_;
  std::string held_;
  std::string heldSceneId_;
  std::uint64_t heldJoinEpoch_ = 0;
  bool heldFrameAvailable_ = false;
};

// C03 review round 2: which share is LIVE comes from the ENGINE'S SHARE STATE,
// never from picture motion. Screen shares are usually static (a slide can sit
// for minutes) and Zoom sends few or no new frames for static content, so a
// frame-age rule would end an active share. Both engines (main-macos.mm
// onSharingStatusChanged, Windows EngineShare::onSharingStatus ->
// set_active_share_user) track ONE active share user, overwritten when a new
// share begins and cleared when it ends, and publish it as the roster's
// is_sharing_screen (re-sent on every share status change). So:
//   live = "share:<the engine-reported sharer>" when a share frame for that key
//   is retained (its last frame, however old); otherwise nothing is live.
// A retained frame for anyone else (a stopped share whose slot the shell has
// not unsubscribed yet) is never live. The engine's single sharer is by
// construction the current / most recently started share.
// A frame retained under the reported sharer's key is always of their CURRENT
// share (review round 4): ZoomEngineRuntime drops frames of an earlier share by
// the engine's share generation, whichever of frame and roster arrived first
// (see ZoomEngineRuntime::applyEvent).
// `hasRetainedFrame(key)` answers whether a content frame for `key` exists.
template <class HasRetainedFrame>
[[nodiscard]] std::string liveShareKeyFor(std::string_view reportedSharerId, HasRetainedFrame&& hasRetainedFrame) {
  if (reportedSharerId.empty()) return {};
  std::string key = "share:";
  key.append(reportedSharerId);
  return hasRetainedFrame(key) ? key : std::string{};
}

}  // namespace corevideo::core
