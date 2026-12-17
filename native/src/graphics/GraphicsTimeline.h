#pragma once

#include "graphics/GraphicsEasing.h"
#include "rpc/Json.h"
#include <algorithm>
#include <cmath>
#include <string>

namespace corevideo::graphics {
// Reference-space motion, applied to the resolved layer rectangle rather than
// its raster dimensions. Animation never changes a content preparation key.
struct GraphicsTransition {
  std::string type = "none", direction = "left", easing = "linear";
  double durationMs = 0;
  bool operator==(const GraphicsTransition&) const = default;
  static bool read(const rpc::Json& value, GraphicsTransition& output) {
    if (!value.isObject()) return false;
    GraphicsTransition next;
    for (const auto& [key, item] : value.asObject()) {
      if (key == "durationMs") {
        if (!item.isNumber() || !std::isfinite(item.asNumber()) || item.asNumber() < 0 || item.asNumber() > 3000) return false;
        next.durationMs = item.asNumber();
      } else {
        if (!item.isString()) return false;
        if (key == "type") next.type = item.asString();
        else if (key == "direction") next.direction = item.asString();
        else if (key == "easing") next.easing = item.asString();
        else return false;
      }
    }
    if (next.type != "none" && next.type != "fade" && next.type != "slide") return false;
    if (next.direction != "left" && next.direction != "right" && next.direction != "up" && next.direction != "down") return false;
    if (next.easing != "linear" && next.easing != "ease-in" && next.easing != "ease-out" && next.easing != "ease-in-out" &&
        next.easing != "expo-out" && next.easing != "quint-out" && next.easing != "back-out") return false;
    // back-out overshoots 1, which a fade would show as opacity past 1: only a slide may use it.
    if (next.easing == "back-out" && next.type != "slide") return false;
    output = std::move(next);
    return true;
  }
  rpc::Json json() const {
    return rpc::Json::Object{{"type", type}, {"direction", direction}, {"durationMs", durationMs}, {"easing", easing}};
  }
  // The same transition played `speed` times as fast (Builder motion speed,
  // graphics styles slice 11). speed is already validated to [0.25, 4].
  GraphicsTransition scaled(double speed) const {
    auto out = *this;
    if (speed > 0 && speed != 1) out.durationMs = durationMs / speed;
    return out;
  }
};
// Motion speed bounds for `animations.speed` (1 = as authored).
inline constexpr double kGraphicsMotionSpeedMin = 0.25, kGraphicsMotionSpeedMax = 4;

class GraphicsTimeline {
 public:
  struct Sample { double alpha = 0, x = 0, y = 0; };
  Sample sample(double nowMs) const {
    const double t = durationMs_ == 0 ? 1 : std::clamp((nowMs - startedMs_) / durationMs_, 0., 1.);
    const double p = motionEase(easing_, t);
    // back-out overshoots, so alpha is clamped to [0, 1] (x and y may overshoot).
    return {std::clamp(from_.alpha + (to_.alpha - from_.alpha) * p, 0., 1.),
            from_.x + (to_.x - from_.x) * p, from_.y + (to_.y - from_.y) * p};
  }
  bool settled(double nowMs) const { return durationMs_ == 0 || nowMs - startedMs_ >= durationMs_; }
  std::string phase(double nowMs) const { return settled(nowMs) ? (shown_ ? "on-air" : "hidden") : (shown_ ? "entering" : "exiting"); }
  bool targetingVisible() const { return shown_; }
  // When the running transition ends (wall-clock ms).
  double endsAtMs() const { return startedMs_ + durationMs_; }
  void show(const GraphicsTransition& transition, double nowMs) {
    if (shown_) return; // duplicate/repeated Show does not restart an entrance
    const auto current = phase(nowMs) == "hidden" ? hidden(transition) : sample(nowMs);
    begin(current, {1, 0, 0}, transition, nowMs); shown_ = true;
  }
  void hide(const GraphicsTransition& transition, double nowMs) {
    if (!shown_) return;
    begin(sample(nowMs), hidden(transition), transition, nowMs); shown_ = false;
  }
  void clear() { from_ = to_ = {}; durationMs_ = 0; shown_ = false; }
 private:
  static Sample hidden(const GraphicsTransition& transition) {
    Sample value;
    if (transition.type == "slide") {
      value.x = transition.direction == "left" ? -1 : transition.direction == "right" ? 1 : 0;
      value.y = transition.direction == "up" ? -1 : transition.direction == "down" ? 1 : 0;
    }
    return value;
  }
  void begin(Sample from, Sample to, const GraphicsTransition& transition, double nowMs) {
    from_ = from; to_ = to; startedMs_ = nowMs;
    durationMs_ = transition.type == "none" ? 0 : transition.durationMs;
    easing_ = transition.easing;
  }
  Sample from_, to_;
  double startedMs_ = 0, durationMs_ = 0;
  std::string easing_ = "linear";
  bool shown_ = false;
};
} // namespace corevideo::graphics
