#pragma once

#include <cstdint>
#include <iterator>
#include <map>
#include <string>
#include <string_view>

#include "core/SourceHealth.h"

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
  // from ShareLiveness: its frames are still advancing), "" when none.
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

// C03 review round 1: a share is LIVE only while frames are ARRIVING. The
// engine re-serves a share's last decoded frame every tick until the shell
// unsubscribes, so "a decoded slot exists" is not evidence the share is still
// running (a peek is not an observation). A key is live while its frame id
// advanced within kLiveWindowNs, the on-air stall threshold Zoom sources use
// (a static slide that Zoom stops refreshing for longer reads as ended, and
// Program holds it). With more than one live key, the FRESHEST wins (latest
// advance; then the higher frame id) — never the alphabetically first.
//
// Fed once per render tick: beginTick(), see() per share frame present this
// tick, endTick() (forgets keys not seen). No allocation for a known key.
class ShareLiveness {
 public:
  static constexpr std::int64_t kLiveWindowNs = kOnAirStallNs;

  void beginTick() {
    for (auto& [key, entry] : entries_) entry.seen = false;
  }
  void see(std::string_view key, std::int64_t frameId, std::int64_t nowNs) {
    auto it = entries_.find(key);
    if (it == entries_.end()) {
      entries_.emplace(std::string(key), Entry{frameId, nowNs, true});
      return;
    }
    if (it->second.frameId != frameId) {
      it->second.frameId = frameId;
      it->second.lastAdvanceNs = nowNs;
    }
    it->second.seen = true;
  }
  void endTick() {
    for (auto it = entries_.begin(); it != entries_.end();) {
      it = it->second.seen ? std::next(it) : entries_.erase(it);
    }
  }
  [[nodiscard]] std::string freshestLiveKey(std::int64_t nowNs) const {
    const std::string* best = nullptr;
    const Entry* bestEntry = nullptr;
    for (const auto& [key, entry] : entries_) {
      if (nowNs - entry.lastAdvanceNs >= kLiveWindowNs) continue;
      if (!bestEntry || entry.lastAdvanceNs > bestEntry->lastAdvanceNs ||
          (entry.lastAdvanceNs == bestEntry->lastAdvanceNs && entry.frameId > bestEntry->frameId)) {
        best = &key;
        bestEntry = &entry;
      }
    }
    return best ? *best : std::string{};
  }

 private:
  struct Entry {
    std::int64_t frameId = 0;
    std::int64_t lastAdvanceNs = 0;
    bool seen = false;
  };
  std::map<std::string, Entry, std::less<>> entries_;
};

}  // namespace corevideo::core
