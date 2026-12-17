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
}  // namespace corevideo::graphics
