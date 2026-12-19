#pragma once
// Eased per-route framing (CVP Remote, `framingGlideMs` on load-scene-graph).
//
// A route's framing is its SourceScale / SourceOffsetX / SourceOffsetY. When a
// scene graph moves those for the SAME scene + route + occupant and carries
// `framingGlideMs > 0`, the person glides inside their box from what is on air
// now to the new values, driven by the render clock (MediaCore's frame
// interval, the clock Take transitions run on), and only while Program draws
// that route. Absent or 0 = applied on the next frame, exactly as before.
//
// The curve. A single move from rest is ease-in-out cubic-bezier(.65,0,.35,1).
// A retarget while moving keeps the motion's position AND velocity: the new
// glide is the critically damped spring Smart move uses (w = 6.6384 / T,
// smart_move::curve), started from (x0, v0):
//   x(t) = to + r(t) - (t / T) r(T),   r(t) = (c1 + c2 t) e^(-w t),
//   c1 = x0 - to,  c2 = v0 + w c1
// The spring pulls toward the new target from the first frame, so rapid
// joystick updates track smoothly instead of easing in from rest after every
// update (the bezier's zero start slope made the picture stall). The tiny
// linear term (e^-6.6 of the gap) makes it land EXACTLY on the target at T.
//
// Pure (no allocation). MediaCore holds one FramingGlide per route and resolves
// it when it builds the render plan, so D3D11, Metal and the CPU preview all
// draw the same values. Reference: docs/reference/source-fit-modes.md
// "Framing glide".

#include "compositor/SmartMove.h"
#include "graphics/GraphicsEasing.h"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace corevideo::compositor {

inline constexpr double kFramingGlideMaxMs = 3000.0;

// The framing that a glide moves. Defaults are the scene-graph defaults.
struct RouteFraming {
  float scale = 1.f;
  float offsetX = 0.f;
  float offsetY = 0.f;
};

// Exact compare on purpose: "did the operator move it" is a bit question, and
// an untouched route must never start a glide or perturb its values.
inline bool operator==(const RouteFraming& a, const RouteFraming& b) {
  return a.scale == b.scale && a.offsetX == b.offsetX && a.offsetY == b.offsetY;
}
inline bool operator!=(const RouteFraming& a, const RouteFraming& b) { return !(a == b); }

// The wire value, clamped to 0..3000 ms. NaN and negatives are 0 (immediate).
inline double clampFramingGlideMs(double ms) {
  if (!(ms > 0.0)) return 0.0;
  return (std::min)(ms, kFramingGlideMaxMs);
}

// cubic-bezier(.65,0,.35,1), the single-move curve (shared solver).
inline double framingGlideEase(double x) { return graphics::cubicBezier(x, 0.65, 0.0, 0.35, 1.0); }

// One route's glide. Inactive (the default) means "draw the route's own
// framing", so a route that never glides is untouched by construction.
// The spring rate for a glide of T ms (the Smart move curve's constant).
inline constexpr double kFramingSpringRateTimesT = 6.6384;

struct FramingGlide {
  RouteFraming from;
  RouteFraming to;
  RouteFraming velocity{0.f, 0.f, 0.f};  // per ms, at the glide's start; nonzero = spring
  double durationMs = 0.0;
  double elapsedMs = 0.0;

  [[nodiscard]] bool spring() const {
    return velocity.scale != 0.f || velocity.offsetX != 0.f || velocity.offsetY != 0.f;
  }

  [[nodiscard]] bool active() const { return durationMs > 0.0 && elapsedMs < durationMs; }

  // The glide's value at `atMs` (clamped to 0..T). At T: `to`, exactly.
  [[nodiscard]] RouteFraming sample(double atMs) const {
    const double t = std::clamp(atMs, 0.0, durationMs);
    if (t >= durationMs) return to;
    if (!spring()) {
      const double e = framingGlideEase(t / durationMs);
      return RouteFraming{smart_move::detail::lerp(from.scale, to.scale, e),
                          smart_move::detail::lerp(from.offsetX, to.offsetX, e),
                          smart_move::detail::lerp(from.offsetY, to.offsetY, e)};
    }
    const double w = kFramingSpringRateTimesT / durationMs;
    const auto axis = [&](float a, float b, float v) {
      const double c1 = static_cast<double>(a) - b;
      const double c2 = v + w * c1;
      const auto r = [&](double at) { return (c1 + c2 * at) * std::exp(-w * at); };
      return static_cast<float>(b + r(t) - (t / durationMs) * r(durationMs));
    };
    return RouteFraming{axis(from.scale, to.scale, velocity.scale), axis(from.offsetX, to.offsetX, velocity.offsetX),
                        axis(from.offsetY, to.offsetY, velocity.offsetY)};
  }

  // What is on air: the glide's value while active, else `settled` (the
  // route's own framing) returned as-is — bit-identical to no glide at all.
  [[nodiscard]] RouteFraming current(const RouteFraming& settled) const {
    return active() ? sample(elapsedMs) : settled;
  }

  // The motion's velocity now (per ms). Zero when inactive.
  [[nodiscard]] RouteFraming velocityNow() const {
    if (!active()) return RouteFraming{0.f, 0.f, 0.f};
    const double t = elapsedMs;
    if (!spring()) {
      const double s = t / durationMs;
      constexpr double kStep = 1e-4;
      const double lo = (std::max)(0.0, s - kStep);
      const double hi = (std::min)(1.0, s + kStep);
      const double easeSlope = (framingGlideEase(hi) - framingGlideEase(lo)) / (hi - lo) / durationMs;
      const auto axis = [&](float a, float b) { return static_cast<float>((static_cast<double>(b) - a) * easeSlope); };
      return RouteFraming{axis(from.scale, to.scale), axis(from.offsetX, to.offsetX), axis(from.offsetY, to.offsetY)};
    }
    const double w = kFramingSpringRateTimesT / durationMs;
    const auto axis = [&](float a, float b, float v) {
      const double c1 = static_cast<double>(a) - b;
      const double c2 = v + w * c1;
      const double end = (c1 + c2 * durationMs) * std::exp(-w * durationMs);
      return static_cast<float>((c2 - w * (c1 + c2 * t)) * std::exp(-w * t) - end / durationMs);
    };
    return RouteFraming{axis(from.scale, to.scale, velocity.scale), axis(from.offsetX, to.offsetX, velocity.offsetX),
                        axis(from.offsetY, to.offsetY, velocity.offsetY)};
  }

  // One render tick in which Program drew this route. Lands exactly on
  // durationMs, which ends the glide.
  void advance(double frameIntervalMs) {
    if (!active()) return;
    elapsedMs = (std::min)(durationMs, elapsedMs + (std::max)(0.0, frameIntervalMs));
  }
};

// The glide a route carries after a scene-graph reload of the same scene+route.
//   previous / previousTarget: the route's glide and framing before the reload.
//   target / glideMs:          the route's framing now and this load's glide.
// Rules: an unchanged target keeps whatever glide is running (an unrelated
// re-sync never restarts or cancels it); a moved target starts from what is on
// air NOW with its current velocity (no jump, no stall): the bezier from rest,
// the spring while moving; glide 0 = immediate.
inline FramingGlide retargetFramingGlide(const FramingGlide& previous, const RouteFraming& previousTarget,
                                         const RouteFraming& target, double glideMs) {
  if (target == previousTarget) return previous;
  const double durationMs = clampFramingGlideMs(glideMs);
  if (!(durationMs > 0.0)) return {};
  FramingGlide next;
  next.from = previous.current(previousTarget);
  next.velocity = previous.velocityNow();
  if (next.from == target && next.velocity == RouteFraming{0.f, 0.f, 0.f}) return {};
  next.to = target;
  next.durationMs = durationMs;
  return next;
}

// Which side(s) of a Take Program drew this tick, from the Take state (the
// render plan's own rules, MediaCore::applyTakeTransition). A glide's clock
// runs only while its route is drawn.
struct ProgramSidesDrawn {
  bool incoming = true;  // the loaded scene (sceneRoutes_)
  bool outgoing = false; // the Take's outgoing copy (outgoingRoutes)
};
inline ProgramSidesDrawn programSidesDrawn(bool takeActive, std::string_view mode, bool waitingForColdMedia,
                                           double smartMoveClearRemainingMs) {
  if (waitingForColdMedia) return {false, true};  // the hold shows the outgoing scene only
  if (!takeActive || mode == "cut") return {true, false};
  if (mode == "smart-move" && smartMoveClearRemainingMs > 0.0) return {false, true};  // Clear
  return {true, true};
}

}  // namespace corevideo::compositor
