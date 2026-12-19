// Eased per-route framing (CVP Remote `framingGlideMs`, docs/reference/source-fit-modes.md "Framing glide").
//
// FramingGlide.*      — the pure curve + glide state (compositor/FramingGlide.h).
// FramingGlideScene.* — the production path: load-scene-graph -> render tick ->
//                       the plan the compositor is handed (D3D11 and Metal both
//                       draw from that plan, so this is the shared seam).
#include "compositor/FramingGlide.h"
#include "core/MediaCore.h"
#include "modules/Interfaces.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

namespace {

using corevideo::compositor::clampFramingGlideMs;
using corevideo::compositor::FramingGlide;
using corevideo::compositor::framingGlideEase;
using corevideo::compositor::programSidesDrawn;
using corevideo::compositor::retargetFramingGlide;
using corevideo::compositor::RouteFraming;

// Independent reference for cubic-bezier(.65,0,.35,1): dense bisection on the
// parametric x(t), no Newton. Agrees with the production solver to 1e-6.
double referenceEase(double x) {
  const auto bx = [](double t) { const double u = 1 - t; return 3 * u * u * t * .65 + 3 * u * t * t * .35 + t * t * t; };
  const auto by = [](double t) { const double u = 1 - t; return 3 * u * t * t + t * t * t; };
  double lo = 0, hi = 1;
  for (int i = 0; i < 200; ++i) {
    const double mid = 0.5 * (lo + hi);
    if (bx(mid) < x) lo = mid; else hi = mid;
  }
  return by(0.5 * (lo + hi));
}

}  // namespace

TEST(FramingGlide, EaseCurveEndpointsMidpointAndReferenceValues) {
  EXPECT_EQ(framingGlideEase(0.0), 0.0);
  EXPECT_EQ(framingGlideEase(1.0), 1.0);
  EXPECT_EQ(framingGlideEase(-0.5), 0.0);
  EXPECT_EQ(framingGlideEase(1.5), 1.0);
  EXPECT_EQ(framingGlideEase(std::nan("")), 0.0);
  EXPECT_NEAR(framingGlideEase(0.5), 0.5, 1e-9);
  for (double x = 0.01; x < 1.0; x += 0.01) {
    EXPECT_NEAR(framingGlideEase(x), referenceEase(x), 1e-6) << "x=" << x;
    // ease-in-out symmetric about (.5,.5)
    EXPECT_NEAR(framingGlideEase(x) + framingGlideEase(1.0 - x), 1.0, 1e-6) << "x=" << x;
  }
  // Slow in, slow out: a quarter of the time covers well under a quarter of the move.
  EXPECT_LT(framingGlideEase(0.25), 0.1);
  EXPECT_GT(framingGlideEase(0.75), 0.9);
  double previous = 0.0;
  for (double x = 0.0; x <= 1.0; x += 0.001) {
    const double y = framingGlideEase(x);
    EXPECT_GE(y, previous - 1e-12) << "monotonic at x=" << x;
    previous = y;
  }
}

TEST(FramingGlide, GlideMsIsClampedToTheContractRange) {
  EXPECT_EQ(clampFramingGlideMs(0.0), 0.0);
  EXPECT_EQ(clampFramingGlideMs(-5.0), 0.0);
  EXPECT_EQ(clampFramingGlideMs(std::nan("")), 0.0);
  EXPECT_EQ(clampFramingGlideMs(400.0), 400.0);
  EXPECT_EQ(clampFramingGlideMs(3000.0), 3000.0);
  EXPECT_EQ(clampFramingGlideMs(90000.0), 3000.0);
}

TEST(FramingGlide, InterpolatesFromStartThroughEasedMidToExactEnd) {
  const RouteFraming before{1.f, 0.f, 0.f};
  const RouteFraming after{2.f, 0.5f, -0.25f};
  auto glide = retargetFramingGlide({}, before, after, 400.0);
  ASSERT_TRUE(glide.active());
  // t = 0: exactly what was on air.
  EXPECT_EQ(glide.current(after), before);
  glide.advance(100.0);  // 25 %
  const float p25 = static_cast<float>(framingGlideEase(0.25));
  EXPECT_NEAR(glide.current(after).scale, 1.f + p25, 1e-6f);
  EXPECT_NEAR(glide.current(after).offsetX, 0.5f * p25, 1e-6f);
  EXPECT_NEAR(glide.current(after).offsetY, -0.25f * p25, 1e-6f);
  glide.advance(100.0);  // 50 %: the symmetric curve is exactly half way
  EXPECT_NEAR(glide.current(after).scale, 1.5f, 1e-6f);
  EXPECT_NEAR(glide.current(after).offsetX, 0.25f, 1e-6f);
  EXPECT_NEAR(glide.current(after).offsetY, -0.125f, 1e-6f);
  glide.advance(250.0);  // past the end: clamps, ends, and is EXACTLY the target
  EXPECT_FALSE(glide.active());
  EXPECT_EQ(glide.current(after), after);
  EXPECT_EQ(glide.elapsedMs, 400.0);
}

TEST(FramingGlide, RetargetMidFlightStartsFromTheCurrentValueWithoutAJump) {
  const RouteFraming a{1.f, 0.f, 0.f};
  const RouteFraming b{3.f, 1.f, 0.f};
  const RouteFraming c{1.5f, -1.f, 0.5f};
  auto glide = retargetFramingGlide({}, a, b, 600.0);
  glide.advance(200.0);
  const RouteFraming midFlight = glide.current(b);
  ASSERT_NE(midFlight, a);
  ASSERT_NE(midFlight, b);
  auto retargeted = retargetFramingGlide(glide, b, c, 300.0);
  ASSERT_TRUE(retargeted.active());
  EXPECT_EQ(retargeted.from, midFlight);  // no jump: the new glide starts on air
  EXPECT_EQ(retargeted.to, c);
  EXPECT_EQ(retargeted.durationMs, 300.0);
  EXPECT_EQ(retargeted.elapsedMs, 0.0);
  EXPECT_EQ(retargeted.current(c), midFlight);
  retargeted.advance(300.0);
  EXPECT_EQ(retargeted.current(c), c);
}

TEST(FramingGlide, ZeroOrAbsentGlideAndUnchangedTargetsAreImmediateOrUntouched) {
  const RouteFraming a{1.f, 0.f, 0.f};
  const RouteFraming b{2.f, 0.25f, 0.f};
  // Glide 0: immediate — no glide, the route's own framing draws.
  const auto immediate = retargetFramingGlide({}, a, b, 0.0);
  EXPECT_FALSE(immediate.active());
  EXPECT_EQ(immediate.current(b), b);
  // Glide 0 mid-flight (rapid preview nudges) cancels the running glide.
  auto running = retargetFramingGlide({}, a, b, 500.0);
  running.advance(100.0);
  EXPECT_FALSE(retargetFramingGlide(running, b, a, 0.0).active());
  // Unchanged target: the running glide carries on untouched (an unrelated
  // re-sync must neither restart nor cancel it).
  const auto carried = retargetFramingGlide(running, b, b, 900.0);
  EXPECT_EQ(carried.from, running.from);
  EXPECT_EQ(carried.to, running.to);
  EXPECT_EQ(carried.durationMs, running.durationMs);
  EXPECT_EQ(carried.elapsedMs, running.elapsedMs);
  // Unchanged target, nothing running: stays inactive, whatever glideMs says.
  EXPECT_FALSE(retargetFramingGlide({}, a, a, 900.0).active());
}

TEST(FramingGlide, ARetargetKeepsTheMotionsVelocitySoTheJointIsSmooth) {
  const RouteFraming a{1.f, 0.f, 0.f};
  const RouteFraming b{3.f, 1.f, 0.f};
  const RouteFraming c{3.5f, 1.5f, 0.f};
  auto glide = retargetFramingGlide({}, a, b, 600.0);
  glide.advance(200.0);
  const auto before = glide.velocityNow();
  ASSERT_GT(before.scale, 0.f);
  auto retargeted = retargetFramingGlide(glide, b, c, 400.0);
  EXPECT_EQ(retargeted.from, glide.current(b));
  EXPECT_NEAR(retargeted.velocity.scale, before.scale, 1e-6f);
  EXPECT_NEAR(retargeted.velocity.offsetX, before.offsetX, 1e-6f);
  // The new glide leaves at the old glide's speed (continuous, no restart from
  // rest): its own velocity at t = 0, including the landing correction.
  EXPECT_NEAR(retargeted.velocityNow().scale, before.scale, 0.02f * before.scale);
  EXPECT_NEAR(retargeted.velocityNow().offsetX, before.offsetX, 0.02f * before.offsetX);
  // Still lands exactly, at rest.
  EXPECT_EQ(retargeted.sample(400.0), c);
  retargeted.advance(400.0);
  EXPECT_FALSE(retargeted.active());
  EXPECT_EQ(retargeted.current(c), c);
  // A single move from rest has no velocity term: it is the plain bezier.
  const auto fromRest = retargetFramingGlide({}, a, b, 600.0);
  EXPECT_EQ(fromRest.velocity, (RouteFraming{0.f, 0.f, 0.f}));
}

// A joystick held over: a new target every 3 ticks (51 ms) on a 400 ms glide.
// Restarting the bezier from rest at each retarget made the picture crawl to a
// near-stop after every update; keeping the velocity keeps it moving.
TEST(FramingGlide, RapidSuccessiveRetargetsNeverStall) {
  constexpr double kTick = 17.0;
  RouteFraming target{1.f, 0.f, 0.f};
  FramingGlide glide;
  float previous = 1.f;
  float minStep = 1e9f, maxStep = 0.f;
  for (int tick = 0; tick < 80; ++tick) {
    if (tick % 3 == 0 && tick < 45) {
      const RouteFraming next{target.scale + 0.1f, 0.f, 0.f};
      glide = retargetFramingGlide(glide, target, next, 400.0);
      target = next;
    }
    const float drawn = glide.current(target).scale;
    if (tick >= 12 && tick < 45) {
      const float step = drawn - previous;
      minStep = (std::min)(minStep, step);
      maxStep = (std::max)(maxStep, step);
    }
    previous = drawn;
    glide.advance(kTick);
  }
  EXPECT_GT(minStep, 0.f) << "min step " << minStep;           // always moving while the stick is held
  EXPECT_GT(minStep, 0.5f * maxStep) << "min " << minStep << " max " << maxStep;  // evenly: no stall
  EXPECT_EQ(glide.current(target), target);  // lands exactly once the stick is released
}

TEST(FramingGlide, TheClockRunsOnlyForTheSidesProgramDraws) {
  // No Take, or a cut: the loaded scene only.
  EXPECT_TRUE(programSidesDrawn(false, "cut", false, 0.0).incoming);
  EXPECT_FALSE(programSidesDrawn(false, "cut", false, 0.0).outgoing);
  EXPECT_TRUE(programSidesDrawn(true, "cut", false, 0.0).incoming);
  EXPECT_FALSE(programSidesDrawn(true, "cut", false, 0.0).outgoing);
  // A cold-media hold shows the outgoing scene only (any mode).
  for (const char* mode : {"cut", "fade", "smart-move"}) {
    EXPECT_FALSE(programSidesDrawn(true, mode, true, 0.0).incoming) << mode;
    EXPECT_TRUE(programSidesDrawn(true, mode, true, 0.0).outgoing) << mode;
  }
  // Smart move Clear: the outgoing look only; then both while moving.
  EXPECT_FALSE(programSidesDrawn(true, "smart-move", false, 120.0).incoming);
  EXPECT_TRUE(programSidesDrawn(true, "smart-move", false, 120.0).outgoing);
  EXPECT_TRUE(programSidesDrawn(true, "smart-move", false, 0.0).incoming);
  EXPECT_TRUE(programSidesDrawn(true, "smart-move", false, 0.0).outgoing);
  // Fade / dip / wipe draw both sides.
  for (const char* mode : {"fade", "dip", "wipe"}) {
    EXPECT_TRUE(programSidesDrawn(true, mode, false, 0.0).incoming) << mode;
    EXPECT_TRUE(programSidesDrawn(true, mode, false, 0.0).outgoing) << mode;
  }
}

namespace {

class FramingPlanRecorder final : public corevideo::modules::ICompositor {
 public:
  explicit FramingPlanRecorder(std::unique_ptr<corevideo::modules::ICompositor> inner) : inner_(std::move(inner)) {}
  std::string rendererName() const override { return inner_->rendererName(); }
  corevideo::modules::ProgramFrame render(const corevideo::modules::CompositorRenderPlan& plan,
                                          const std::vector<corevideo::modules::VideoFrame>& frames) override {
    RouteFraming seen{-99.f, -99.f, -99.f};
    RouteFraming seenOut{-99.f, -99.f, -99.f};
    std::vector<RouteFraming> all;
    for (const auto& layer : plan.layers) {
      if (layer.participantId.find("spk-") == std::string::npos) continue;
      const RouteFraming value{layer.sourceScale, layer.sourceOffsetX, layer.sourceOffsetY};
      all.push_back(value);
      if (layer.layerId.rfind("take-out:", 0) == 0) seenOut = value;
      else if (seen.scale == -99.f) seen = value;
    }
    rendered.push_back(seen);
    renderedOut.push_back(seenOut);
    renderedAll.push_back(std::move(all));
    return inner_->render(plan, frames);
  }
  corevideo::modules::ProgramFrameSharedTexture renderPreview(
      const corevideo::modules::CompositorRenderPlan& plan,
      const std::vector<corevideo::modules::VideoFrame>& frames) override {
    return inner_->renderPreview(plan, frames);
  }
  std::vector<RouteFraming> rendered;     // the loaded scene's speaker layer
  std::vector<RouteFraming> renderedOut;  // a Take's outgoing speaker layer
  std::vector<std::vector<RouteFraming>> renderedAll;

 private:
  std::unique_ptr<corevideo::modules::ICompositor> inner_;
};

struct GlideRig {
  using Json = corevideo::rpc::Json;
  GlideRig() {
    auto modules = corevideo::modules::createStubModules();
    auto owned = std::make_unique<FramingPlanRecorder>(std::move(modules.compositor));
    recorder = owned.get();
    modules.compositor = std::move(owned);
    core = std::make_unique<corevideo::core::MediaCore>(std::move(modules));
  }
  // glideMs < 0 = the field is absent from the wire (an older shell).
  void load(const std::string& sceneId, RouteFraming framing, double glideMs,
            const std::string& participantId = "spk-1", int copies = 1, const std::string& routeId = "guest") {
    auto route = Json::Object{{"routeId", routeId}, {"mode", "fixed"}, {"participantId", participantId},
        {"sourceScale", static_cast<double>(framing.scale)},
        {"sourceOffsetX", static_cast<double>(framing.offsetX)},
        {"sourceOffsetY", static_cast<double>(framing.offsetY)},
        {"rect", Json::Object{{"x", 0.0}, {"y", 0.0}, {"width", 1.0}, {"height", 1.0}}}};
    if (glideMs >= 0.0) route["framingGlideMs"] = glideMs;
    Json::Array routes;
    for (int i = 0; i < copies; ++i) routes.push_back(route);
    (void)core->applyCommand(Json::Object{{"type", "load-scene-graph"}, {"sceneId", sceneId},
        {"routes", std::move(routes)}});
  }
  void begin(const char* mode, double durationMs) {
    (void)core->applyCommand(Json::Object{{"type", "begin-take-transition"}, {"operationId", "op-glide"},
        {"revision", 1.0}, {"mode", mode}, {"durationMs", durationMs}});
  }
  RouteFraming tick() {
    core->renderDisplayTick();
    return recorder->rendered.empty() ? RouteFraming{-1.f, -1.f, -1.f} : recorder->rendered.back();
  }
  std::unique_ptr<corevideo::core::MediaCore> core;
  FramingPlanRecorder* recorder = nullptr;
};

// The default output is 60 fps: the render clock advances round(1000/60) ms a tick.
constexpr double kTickMs = 17.0;

}  // namespace

TEST(FramingGlideScene, AGlideOnTheSameSceneEasesOnTheRenderClockAndLandsExactly) {
  GlideRig rig;
  rig.load("interview", {1.f, 0.f, 0.f}, -1.0);
  ASSERT_EQ(rig.tick(), (RouteFraming{1.f, 0.f, 0.f}));
  const RouteFraming target{2.f, 0.5f, -0.5f};
  rig.load("interview", target, 10 * kTickMs);  // 170 ms = 10 ticks
  // Tick 1 draws t = 0 (what was on air), then the clock advances.
  EXPECT_EQ(rig.tick(), (RouteFraming{1.f, 0.f, 0.f}));
  for (int n = 1; n < 10; ++n) {
    const float p = static_cast<float>(framingGlideEase(n / 10.0));
    const auto seen = rig.tick();
    EXPECT_NEAR(seen.scale, 1.f + p, 1e-5f) << "tick " << n;
    EXPECT_NEAR(seen.offsetX, 0.5f * p, 1e-5f) << "tick " << n;
    EXPECT_NEAR(seen.offsetY, -0.5f * p, 1e-5f) << "tick " << n;
    if (n == 5) EXPECT_NEAR(seen.scale, 1.5f, 1e-5f);  // eased midpoint
  }
  EXPECT_EQ(rig.tick(), target);  // lands bit-exact, and stays
  EXPECT_EQ(rig.tick(), target);
}

TEST(FramingGlideScene, ARetargetMidGlideContinuesFromTheOnAirValue) {
  GlideRig rig;
  rig.load("interview", {1.f, 0.f, 0.f}, -1.0);
  (void)rig.tick();
  rig.load("interview", {3.f, 1.f, 0.f}, 20 * kTickMs);
  for (int i = 0; i < 7; ++i) (void)rig.tick();
  // The on-air value the next tick would draw had nothing changed.
  const float p = static_cast<float>(framingGlideEase(7 / 20.0));
  const RouteFraming onAir{1.f + 2.f * p, p, 0.f};
  rig.load("interview", {1.25f, -1.f, 0.f}, 4 * kTickMs);
  const auto first = rig.tick();
  EXPECT_NEAR(first.scale, onAir.scale, 1e-5f);  // no jump
  EXPECT_NEAR(first.offsetX, onAir.offsetX, 1e-5f);
  for (int i = 0; i < 3; ++i) (void)rig.tick();
  EXPECT_EQ(rig.tick(), (RouteFraming{1.25f, -1.f, 0.f}));
}

TEST(FramingGlideScene, AbsentOrZeroGlideIsAppliedOnTheVeryNextFrameAsBefore) {
  for (const double glideMs : {-1.0, 0.0}) {
    GlideRig rig;
    rig.load("interview", {1.f, 0.f, 0.f}, glideMs);
    EXPECT_EQ(rig.tick(), (RouteFraming{1.f, 0.f, 0.f}));
    rig.load("interview", {2.f, 0.25f, -0.75f}, glideMs);
    EXPECT_EQ(rig.tick(), (RouteFraming{2.f, 0.25f, -0.75f})) << "glideMs " << glideMs;
    rig.load("interview", {0.5f, -1.f, 1.f}, glideMs);
    EXPECT_EQ(rig.tick(), (RouteFraming{0.5f, -1.f, 1.f})) << "glideMs " << glideMs;
  }
}

TEST(FramingGlideScene, ATakeToAnotherSceneNeverGlides) {
  GlideRig rig;
  rig.load("wide", {1.f, 0.f, 0.f}, -1.0);
  (void)rig.tick();
  rig.load("close", {2.f, 0.5f, 0.f}, 1000.0);
  EXPECT_EQ(rig.tick(), (RouteFraming{2.f, 0.5f, 0.f}));
}

TEST(FramingGlideScene, AResyncThatDoesNotMoveTheFramingNeitherStartsNorCancelsAGlide) {
  GlideRig rig;
  rig.load("interview", {1.f, 0.f, 0.f}, 500.0);
  EXPECT_EQ(rig.tick(), (RouteFraming{1.f, 0.f, 0.f}));  // unchanged: nothing to glide
  EXPECT_EQ(rig.tick(), (RouteFraming{1.f, 0.f, 0.f}));
  rig.load("interview", {2.f, 0.f, 0.f}, 10 * kTickMs);
  for (int i = 0; i < 4; ++i) (void)rig.tick();
  // The same graph again (any unrelated re-sync): the glide keeps its clock.
  rig.load("interview", {2.f, 0.f, 0.f}, 10 * kTickMs);
  const auto seen = rig.tick();
  EXPECT_NEAR(seen.scale, 1.f + static_cast<float>(framingGlideEase(0.4)), 1e-5f);
}

TEST(FramingGlideScene, ATakeToTheSameSceneIdNeverGlides) {
  GlideRig rig;
  rig.load("interview", {1.f, 0.f, 0.f}, -1.0);
  (void)rig.tick();
  rig.begin("cut", 0.0);
  rig.load("interview", {2.f, 0.5f, 0.f}, 1000.0);
  EXPECT_EQ(rig.tick(), (RouteFraming{2.f, 0.5f, 0.f}));
  GlideRig fade;
  fade.load("interview", {1.f, 0.f, 0.f}, -1.0);
  (void)fade.tick();
  fade.begin("fade", 10 * kTickMs);
  fade.load("interview", {2.f, 0.5f, 0.f}, 1000.0);
  EXPECT_EQ(fade.tick(), (RouteFraming{2.f, 0.5f, 0.f}));  // crossfades, never also glides
}

TEST(FramingGlideScene, AGlidingOutgoingRouteKeepsMovingThroughAFadeTake) {
  GlideRig rig;
  rig.load("wide", {1.f, 0.f, 0.f}, -1.0);
  (void)rig.tick();
  rig.load("wide", {2.f, 0.f, 0.f}, 20 * kTickMs);
  for (int i = 0; i < 5; ++i) (void)rig.tick();  // 5 ticks into a 20-tick glide
  rig.begin("fade", 10 * kTickMs);
  rig.load("close", {1.f, 0.f, 0.f}, -1.0);
  float previous = 0.f;
  int seenTicks = 0;
  for (int n = 5; n < 12; ++n) {
    (void)rig.tick();
    const auto out = rig.recorder->renderedOut.back();
    if (out.scale == -99.f) break;  // the Take settled
    ++seenTicks;
    EXPECT_NEAR(out.scale, 1.f + static_cast<float>(framingGlideEase(n / 20.0)), 1e-5f) << "tick " << n;
    EXPECT_GT(out.scale, previous) << "tick " << n;  // never frozen mid-zoom
    previous = out.scale;
  }
  EXPECT_GE(seenTicks, 5);
}

TEST(FramingGlideScene, ANewOccupantInTheBoxAppliesImmediately) {
  GlideRig rig;
  rig.load("interview", {2.f, 0.5f, 0.f}, -1.0, "spk-1");
  (void)rig.tick();
  rig.load("interview", {1.f, 0.f, 0.f}, 500.0, "spk-2");
  EXPECT_EQ(rig.tick(), (RouteFraming{1.f, 0.f, 0.f}));  // never from the previous person's framing
}

TEST(FramingGlideScene, DuplicateOrMissingRouteIdsApplyImmediately) {
  GlideRig dup;
  dup.load("interview", {1.f, 0.f, 0.f}, -1.0, "spk-1", 2);
  (void)dup.tick();
  dup.load("interview", {2.f, 0.f, 0.f}, 500.0, "spk-1", 2);
  (void)dup.tick();
  ASSERT_GE(dup.recorder->renderedAll.back().size(), 1u);
  for (const auto& value : dup.recorder->renderedAll.back()) EXPECT_EQ(value, (RouteFraming{2.f, 0.f, 0.f}));

  GlideRig missing;
  missing.load("interview", {1.f, 0.f, 0.f}, -1.0, "spk-1", 1, "");
  (void)missing.tick();
  missing.load("interview", {2.f, 0.f, 0.f}, 500.0, "spk-1", 1, "");
  EXPECT_EQ(missing.tick(), (RouteFraming{2.f, 0.f, 0.f}));
}
