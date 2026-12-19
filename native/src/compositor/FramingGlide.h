#pragma once
// Eased per-route framing (CVP Remote, `framingGlideMs` on load-scene-graph).
//
// A route's framing is its SourceScale / SourceOffsetX / SourceOffsetY. When a
// scene graph moves those for the SAME scene + route and carries
// `framingGlideMs > 0`, the person glides inside their box from what is on air
// now to the new values, on ease-in-out cubic-bezier(.65,0,.35,1), driven by
// the render clock (MediaCore::renderSyntheticTick's frame interval, the same
// clock Take transitions run on). Absent or 0 = applied on the next frame,
// exactly as before this existed.
//
// Pure and portable (std only): MediaCore owns one FramingGlide per route and
// resolves the on-air framing when it builds the render plan, so D3D11, Metal
// and the CPU preview all draw the same eased values. Nothing here allocates.
//
// Reference: docs/reference/source-fit-modes.md "Framing glide".

#include <algorithm>
#include <cmath>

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

// cubic-bezier(.65,0,.35,1) — CSS timing-function semantics: x is elapsed
// fraction (0..1), the result is progress (0..1). Solves x(t) = x for the
// curve parameter t (Newton, bisection fallback), then returns y(t).
inline double framingGlideEase(double x) {
  if (!(x > 0.0)) return 0.0;
  if (x >= 1.0) return 1.0;
  constexpr double x1 = 0.65;
  constexpr double x2 = 0.35;
  const auto curveX = [](double t) {
    const double u = 1.0 - t;
    return 3.0 * u * u * t * x1 + 3.0 * u * t * t * x2 + t * t * t;
  };
  const auto slopeX = [](double t) {
    const double u = 1.0 - t;
    return 3.0 * u * u * x1 + 6.0 * u * t * (x2 - x1) + 3.0 * t * t * (1.0 - x2);
  };
  // y1 = 0, y2 = 1.
  const auto curveY = [](double t) { return 3.0 * (1.0 - t) * t * t + t * t * t; };
  constexpr double kEpsilon = 1e-9;
  double t = x;
  for (int i = 0; i < 8; ++i) {
    const double error = curveX(t) - x;
    if (std::abs(error) < kEpsilon) return curveY(t);
    const double slope = slopeX(t);
    if (std::abs(slope) < 1e-6) break;
    t = std::clamp(t - error / slope, 0.0, 1.0);
  }
  double lo = 0.0;
  double hi = 1.0;
  t = x;
  for (int i = 0; i < 64; ++i) {
    const double value = curveX(t);
    if (std::abs(value - x) < kEpsilon) break;
    if (value < x) lo = t; else hi = t;
    t = 0.5 * (lo + hi);
  }
  return curveY(t);
}

// One route's glide. Inactive (the default) means "draw the route's own
// framing", so a route that never glides is untouched by construction.
struct FramingGlide {
  RouteFraming from;
  RouteFraming to;
  double durationMs = 0.0;
  double elapsedMs = 0.0;

  [[nodiscard]] bool active() const { return durationMs > 0.0 && elapsedMs < durationMs; }

  // What is on air: the eased value while active, else `settled` (the route's
  // own framing) returned as-is — bit-identical to the pre-glide behaviour.
  [[nodiscard]] RouteFraming current(const RouteFraming& settled) const {
    if (!active()) return settled;
    const float p = static_cast<float>(framingGlideEase(elapsedMs / durationMs));
    return RouteFraming{from.scale + (to.scale - from.scale) * p,
                        from.offsetX + (to.offsetX - from.offsetX) * p,
                        from.offsetY + (to.offsetY - from.offsetY) * p};
  }

  // One render tick. Lands exactly on durationMs, which ends the glide.
  void advance(double frameIntervalMs) {
    if (!active()) return;
    elapsedMs = (std::min)(durationMs, elapsedMs + (std::max)(0.0, frameIntervalMs));
  }
};

// The glide a route carries after a scene-graph reload of the same scene+route.
//   previous / previousTarget: the route's glide and framing before the reload.
//   target / glideMs:          the route's framing and framingGlideMs now.
// Rules: an unchanged target keeps whatever glide is running (an unrelated
// re-sync never restarts or cancels it); a moved target starts from what is on
// air NOW (mid-glide retarget never jumps); glide 0 = immediate.
inline FramingGlide retargetFramingGlide(const FramingGlide& previous, const RouteFraming& previousTarget,
                                         const RouteFraming& target, double glideMs) {
  if (target == previousTarget) return previous;
  const RouteFraming onAir = previous.current(previousTarget);
  if (!(glideMs > 0.0) || onAir == target) return {};
  FramingGlide next;
  next.from = onAir;
  next.to = target;
  next.durationMs = clampFramingGlideMs(glideMs);
  return next;
}

}  // namespace corevideo::compositor
