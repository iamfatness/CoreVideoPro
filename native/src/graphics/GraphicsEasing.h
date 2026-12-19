#pragma once

#include <cmath>
#include <string_view>

namespace corevideo::graphics {
// The one easing curve every motion path samples (layer motion, whole-graphic
// timeline). t is progress in [0, 1]. back-out overshoots 1 before settling:
// callers that map the result to opacity must clamp it. overshoot scales the
// peak (0 = none; 0.5 peaks near 1.10 at t 0.58; 1 peaks near 1.30).
inline double motionEase(std::string_view easing, double t, double overshoot = 0.5) {
  if (easing == "ease-in") return t * t;
  if (easing == "ease-out") return t * (2 - t);
  if (easing == "ease-in-out") return t * t * (3 - 2 * t);
  if (easing == "expo-out") return t >= 1 ? 1. : 1 - std::pow(2., -10 * t);
  if (easing == "quint-out") { const double u = 1 - t; return 1 - u * u * u * u * u; }
  if (easing == "back-out") {
    if (t <= 0) return 0.;  // exact endpoints: the polynomial rounds off 0 by an ulp
    if (t >= 1) return 1.;
    const double c1 = 3.40316 * overshoot, c3 = c1 + 1, s = t - 1;
    return 1 + c3 * s * s * s + c1 * s * s;
  }
  return t;
}

// CSS cubic-bezier(x1, y1, x2, y2) timing function. x is elapsed fraction in
// [0, 1]; the result is progress. Solves x(u) = x for the curve parameter u
// (Newton, bisection fallback), then returns y(u). Exact 0 and 1 at the ends.
inline double cubicBezier(double x, double x1, double y1, double x2, double y2) {
  if (!(x > 0.0)) return 0.0;  // also NaN
  if (x >= 1.0) return 1.0;
  const auto axis = [](double u, double p1, double p2) {
    const double v = 1.0 - u;
    return 3.0 * v * v * u * p1 + 3.0 * v * u * u * p2 + u * u * u;
  };
  const auto slope = [](double u, double p1, double p2) {
    const double v = 1.0 - u;
    return 3.0 * v * v * p1 + 6.0 * v * u * (p2 - p1) + 3.0 * u * u * (1.0 - p2);
  };
  constexpr double kEpsilon = 1e-9;
  double u = x;
  for (int i = 0; i < 8; ++i) {
    const double error = axis(u, x1, x2) - x;
    if (std::abs(error) < kEpsilon) return axis(u, y1, y2);
    const double d = slope(u, x1, x2);
    if (std::abs(d) < 1e-6) break;
    u = std::fmin(1.0, std::fmax(0.0, u - error / d));
  }
  double lo = 0.0;
  double hi = 1.0;
  u = x;
  for (int i = 0; i < 64; ++i) {
    const double value = axis(u, x1, x2);
    if (std::abs(value - x) < kEpsilon) break;
    if (value < x) lo = u; else hi = u;
    u = 0.5 * (lo + hi);
  }
  return axis(u, y1, y2);
}
}  // namespace corevideo::graphics
