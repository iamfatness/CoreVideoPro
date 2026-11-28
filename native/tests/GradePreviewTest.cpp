#include "core/GradePreviewController.h"
#include "core/SourceGradeState.h"
#include "modules/MonitorInputCache.h"
#include <gtest/gtest.h>
#include <set>
using namespace corevideo;
namespace {
struct PreviewCompositor : modules::ICompositor {
  modules::MonitorRenderRequest request;
  int submissions = 0, renders = 0;
  std::shared_ptr<modules::MonitorRenderResult> result;
  std::string rendererName() const override { return "test"; }
  modules::ProgramFrame render(const modules::CompositorRenderPlan&, const std::vector<modules::VideoFrame>&) override { ++renders; return {}; }
  void submitGradePreviews(modules::MonitorRenderRequest value) override { request = std::move(value); ++submissions; }
  std::shared_ptr<const modules::MonitorRenderResult> latestGradePreviews() const override { return result; }
};
rpc::Json demand(const std::string& id, int revision = 0, bool enabled = true) {
  return rpc::Json::Object{{"instanceId", id}, {"sourceId", "p1"}, {"revision", revision}, {"enabled", enabled}};
}
}
TEST(GradePreviewControl, CapacityLeaseAndCloseRetireDemandWithoutRenderingProgram) {
  core::GradePreviewController control; PreviewCompositor compositor;
  auto now = core::GradePreviewController::Clock::now();
  for (auto id : {"a", "b", "c", "d"}) ASSERT_TRUE(control.configure(demand(id), {}, true, now));
  EXPECT_EQ(control.size(), 3u);
  auto events = control.drain(); ASSERT_EQ(events.size(), 1u);
  EXPECT_EQ(events[0].getString("reason"), "grade-preview-capacity");
  modules::VideoFrame source; source.participantId = "p1";
  source.pixels = std::make_shared<std::vector<uint8_t>>(16, 127);
  modules::VideoFrame other; other.participantId = "unrelated";
  control.tick({source, other}, compositor, 1, now);
  ASSERT_EQ(compositor.request.frames.size(), 1u);
  EXPECT_TRUE(compositor.request.frames[0].pixels == source.pixels);
  ASSERT_TRUE(control.configure(demand("a", 0, false), {}, true, now));
  EXPECT_EQ(control.size(), 2u);
  control.tick({}, compositor, 2, now + core::GradePreviewController::Lease);
  EXPECT_EQ(control.size(), 0u); EXPECT_TRUE(compositor.request.gradePreviews.empty());
  EXPECT_EQ(compositor.submissions, 2); EXPECT_EQ(compositor.renders, 0);
  control.tick({}, compositor, 3, now + std::chrono::seconds(4));
  EXPECT_EQ(compositor.submissions, 2);
}

TEST(GradePreviewControl, FullEventQueueRefusesBeforeReplacementAndCurrentSurfaceRetriesAfterDrain) {
  core::GradePreviewController control; PreviewCompositor compositor;
  const auto now = core::GradePreviewController::Clock::now();
  ASSERT_TRUE(control.configure(demand("a", 3), {}, true, now));
  compositor.result = std::make_shared<modules::MonitorRenderResult>();
  modules::GradePreviewSurface surface; surface.demand = {"a", "p1", 3, {}};
  surface.sourceEpoch = 7; surface.status = "ready";
  compositor.result->gradePreviews.push_back(surface);
  for (int i = 0; i < 20; ++i) {
    compositor.result->gradePreviews[0].sourceFrameId = i;
    control.tick({}, compositor, i, now + std::chrono::milliseconds(100 * i));
  }
  EXPECT_EQ(control.eventsRefused(), 4u);
  EXPECT_LE(control.pendingEventBytes(), core::GradePreviewController::EventByteBudget);
  auto events = control.drain(); ASSERT_EQ(events.size(), 16u);
  for (size_t i = 0; i < events.size(); ++i) EXPECT_EQ(events[i].getNumber("sourceFrameId"), double(i));
  std::weak_ptr<const rpc::Json::Object> lifetime = std::get<rpc::Json::ObjectValue>(events[0].value());
  core::SourceGradeState grades;
  auto captured = grades.captureAnnotations(std::move(events));
  EXPECT_FALSE(lifetime.expired()); EXPECT_EQ(control.pendingEventBytes(), 0u);
  auto assembled = std::move(captured).assemble();
  EXPECT_TRUE(lifetime.expired()); // original root retires during off-owner assembly, not during drain
  assembled.clear();
  EXPECT_TRUE(lifetime.expired());
  compositor.result->gradePreviews[0].sourceFrameId = 99;
  control.tick({}, compositor, 99, now + std::chrono::milliseconds(2100));
  events = control.drain(); ASSERT_EQ(events.size(), 1u);
  EXPECT_EQ(events[0].getNumber("sourceFrameId"), 99);
}

TEST(GradePreviewControl, ExhaustedOneShotUnavailableIsRejectedAndCanBeRetried) {
  core::GradePreviewController control;
  for (int i = 0; i < 16; ++i) ASSERT_TRUE(control.configure(demand("unavailable", i), {}, false));
  EXPECT_FALSE(control.configure(demand("unavailable", 16), {}, false));
  EXPECT_EQ(control.eventsRefused(), 1u);
  auto events = control.drain(); ASSERT_EQ(events.size(), 16u);
  for (size_t i = 0; i < events.size(); ++i) EXPECT_EQ(events[i].getNumber("revision"), double(i));
  EXPECT_TRUE(control.configure(demand("unavailable", 16), {}, false));
  events = control.drain(); ASSERT_EQ(events.size(), 1u); EXPECT_EQ(events[0].getNumber("revision"), 16);
  core::SourceGradeState grades;
  bool rejected = false;
  try { (void)grades.captureAnnotations(std::vector<rpc::Json>(17)); }
  catch (const std::out_of_range&) { rejected = true; }
  EXPECT_TRUE(rejected);
}
TEST(GradePreviewControl, RejectsInvalidAndAmbiguousRevisionAndReportsUnsupported) {
  core::GradePreviewController control;
  EXPECT_FALSE(control.configure(demand(""), {}, true));
  EXPECT_FALSE(control.configure(demand("a", -1), {}, true));
  EXPECT_TRUE(control.configure(demand("a", 2), {}, true));
  modules::CompositorColorGrade warm; warm.lut = "warm-film";
  EXPECT_FALSE(control.configure(demand("a", 2), warm, true));
  EXPECT_TRUE(control.configure(demand("a", 1), warm, true));
  EXPECT_TRUE(control.configure(demand("stub"), warm, false));
  auto events = control.drain(); ASSERT_EQ(events.size(), 1u);
  EXPECT_EQ(events[0].getString("status"), "unavailable");
  EXPECT_EQ(events[0].getString("reason"), "native-grade-preview-not-built");
}
TEST(GradePreviewControl, RoiValidationAndRevisionProtectMeasurements) {
  core::GradePreviewController control;
  auto d=demand("roi",1);
  auto fields=d.asObject(); fields["scopeRoi"]=rpc::Json::Object{{"enabled",true},{"x",.25},{"y",.25},{"width",.5},{"height",.5},{"revision",1}};
  ASSERT_TRUE(control.configure(fields,{},true));
  auto circle=fields; circle["scopeRoi"]=rpc::Json::Object{{"enabled",true},{"x",.25},{"y",.25},{"width",.5},{"height",.5},{"revision",1},{"shape","circle"}};
  EXPECT_FALSE(control.configure(circle,{},true)); // Same revision cannot silently change geometry/mask.
  circle["revision"]=2;EXPECT_TRUE(control.configure(circle,{},true));
  auto invalid=circle; invalid["revision"]=3;
  invalid["scopeRoi"]=rpc::Json::Object{{"shape","triangle"}};EXPECT_FALSE(control.configure(invalid,{},true));
  compositor::ScopeRoi mask;mask.enabled=true;mask.shape="circle";
  EXPECT_EQ(mask.sampleCount(),28960);mask.enabled=false;EXPECT_EQ(mask.sampleCount(),36864);
  fields["revision"]=3;ASSERT_TRUE(control.configure(fields,{},true));
  auto changed=fields; changed["scopeRoi"]=rpc::Json::Object{{"enabled",true},{"width",.25},{"height",.5},{"revision",2}};
  EXPECT_FALSE(control.configure(changed,{},true));
  changed["revision"]=4;EXPECT_TRUE(control.configure(changed,{},true));
  changed["scopeRoi"]=rpc::Json::Object{{"enabled",true},{"x",.9},{"width",.2}};
  EXPECT_FALSE(control.configure(changed,{},true));
  compositor::ScopeRoi r; r.enabled=true;r.x=r.y=.999;r.width=r.height=.001;
  const auto p=r.pixels(64,64);EXPECT_EQ(p.x,63);EXPECT_EQ(p.y,63);EXPECT_EQ(p.width,1);EXPECT_EQ(p.height,1);
}
TEST(GradePreviewControl, MatchesRevisionAndSourceIdentityAndDetectsHeldFrameRatherThanJobCadence) {
  core::GradePreviewController control; PreviewCompositor compositor;
  auto now = core::GradePreviewController::Clock::now();
  ASSERT_TRUE(control.configure(demand("a", 1), {}, true, now));
  compositor.result = std::make_shared<modules::MonitorRenderResult>();
  modules::GradePreviewSurface surface; surface.demand = {"a", "p1", 0, {}};
  surface.status = "ready"; surface.sourceFrameId = 5; surface.sourceEpoch = 2;
  compositor.result->gradePreviews.push_back(surface);
  control.tick({}, compositor, 1, now);
  EXPECT_EQ(control.drain()[0].getString("status"), "preparing");
  compositor.result->gradePreviews[0].demand.revision = 1;
  control.tick({}, compositor, 2, now + std::chrono::milliseconds(100));
  EXPECT_EQ(control.drain()[0].getString("status"), "ready");
  control.tick({}, compositor, 99, now + std::chrono::milliseconds(1200));
  EXPECT_EQ(control.drain()[0].getString("status"), "stale");
  compositor.result->gradePreviews[0].sourceEpoch = 3;
  control.tick({}, compositor, 100, now + std::chrono::milliseconds(1300));
  EXPECT_EQ(control.drain()[0].getString("status"), "ready");
  compositor.result->gradePreviews[0].demand.sourceId = "wrong";
  control.tick({}, compositor, 101, now + std::chrono::milliseconds(1400));
  EXPECT_EQ(control.drain()[0].getString("status"), "preparing");
}

TEST(GradePreviewControl, AuthoredStillCanvasDoesNotBecomeAStalledLiveSource) {
  core::GradePreviewController control; PreviewCompositor compositor;
  const auto now = core::GradePreviewController::Clock::now();
  const rpc::Json request = rpc::Json::Object{{"instanceId", "canvas"}, {"sourceId", "preview:lower-third"}, {"revision", 1},
      {"lowerThirdPreview", rpc::Json::Object{{"appearance", rpc::Json{}}, {"name", "Example"}}}};
  ASSERT_TRUE(control.configure(request, {}, true, now));
  compositor.result = std::make_shared<modules::MonitorRenderResult>();
  modules::GradePreviewSurface surface; surface.demand = {"canvas", "preview:lower-third", 1, {}};
  surface.sourceEpoch = 1; surface.sourceFrameId = 1; surface.status = "ready";
  compositor.result->gradePreviews.push_back(surface);
  control.tick({}, compositor, 1, now); EXPECT_EQ("ready", control.drain()[0].getString("status"));
  control.tick({}, compositor, 2, now + std::chrono::milliseconds(1500));
  EXPECT_EQ("ready", control.drain()[0].getString("status"));
  EXPECT_EQ(0, compositor.renders);
}
TEST(GradePreviewControl, InputCacheHoldsTrueIdentityAndReleasesOnClose) {
  modules::MonitorInputCache cache; modules::MonitorRenderRequest request;
  request.gradePreviews.push_back({"a", "p1", 1, {}});
  modules::VideoFrame source; source.participantId = "p1"; source.sourceEpoch = 8;
  source.frameId = 77; source.width = source.height = source.pixelWidth = source.pixelHeight = 2; source.pixelStride = 8;
  source.pixels = std::make_shared<std::vector<uint8_t>>(16, 127);
  request.frames.push_back(source); modules::MonitorRenderResult result;
  cache.prepare(request, result); EXPECT_EQ(result.retainedInputs, 1u);
  request.frames.clear(); result = {}; cache.prepare(request, result);
  EXPECT_EQ(result.heldInputs, 1u); ASSERT_EQ(request.frames.size(), 1u);
  EXPECT_EQ(request.frames[0].sourceEpoch, 8u); EXPECT_EQ(request.frames[0].frameId, 77);
  request = {}; result = {}; cache.prepare(request, result);
  EXPECT_EQ(result.retainedInputs, 0u);
}

TEST(GradePreviewControl, PlayingDemandUsesTheTickClockAndThirtyHertzCadence) {
  using namespace std::chrono_literals;
  using J = rpc::Json;
  core::GradePreviewController control;
  PreviewCompositor compositor;
  const auto t0 = core::GradePreviewController::Clock::time_point{} + 1s;
  const auto canvas = [](int revision, const J& play) {
    return J::Object{{"instanceId","designer"},{"sourceId","preview:lower-third"},{"revision",revision},
        {"lowerThirdPreview",J::Object{{"appearance",J{}},{"graphics",J::Object{{"play",play}}}}}};
  };
  const J play = J::Object{{"mode","in"},{"token",1}};
  const auto prepare = [](const J&) { return modules::CompositorOverlayContent{}; };
  ASSERT_TRUE(control.configure(canvas(1, play), {}, true, t0, prepare));
  for (int i = 1; i <= 30; ++i) {
    control.tick({}, compositor, i, t0 + 34ms * i);
    EXPECT_EQ(1u, control.drain().size());
  }
  EXPECT_EQ(30, compositor.submissions);
  EXPECT_EQ(0u, control.eventsRefused());
  ASSERT_EQ(1u, compositor.request.gradePreviews.size());
  EXPECT_EQ("in", compositor.request.gradePreviews[0].playMode);
  EXPECT_EQ(1020., compositor.request.gradePreviews[0].playElapsedMs);
  ASSERT_TRUE(control.configure(canvas(2, play), {}, true, t0 + 1100ms, prepare));
  control.tick({}, compositor, 31, t0 + 1200ms);
  EXPECT_EQ(100., compositor.request.gradePreviews[0].playElapsedMs);
  // A still canvas (no play) returns to the idle cadence once its revision has
  // settled. Revision 3 arrives after revision 2's in-flight bound, so it is
  // admitted at once; its ready frame settles it on the first tick.
  ASSERT_TRUE(control.configure(canvas(3, J{}), {}, true, t0 + 1700ms, prepare));
  compositor.result = std::make_shared<modules::MonitorRenderResult>();
  modules::GradePreviewSurface still; still.demand = {"designer", "preview:lower-third", 3, {}};
  still.status = "ready"; still.texture.sharedHandleHex = "0x10"; still.texture.width = 1920; still.texture.height = 1080;
  compositor.result->gradePreviews.push_back(still);
  for (int i = 1; i <= 9; ++i) {
    control.tick({}, compositor, 31 + i, t0 + 1700ms + 34ms * i);
    control.drain();
  }
  EXPECT_EQ(34, compositor.submissions);
}

TEST(GradePreviewControl, InvalidPrivateEnvelopeCannotStartDraftPreparation) {
  using J = rpc::Json;
  core::GradePreviewController control;
  int preparations = 0;
  const auto prepare = [&](const J&) {
    ++preparations; return modules::CompositorOverlayContent{};
  };
  const auto now = core::GradePreviewController::Clock::now();
  J::Object preview{{"graphics", J::Object{{"templateId", "centered-title"}}}};
  J::Object request{{"instanceId", "designer"}, {"sourceId", "preview:lower-third"},
      {"revision", 1}, {"lowerThirdPreview", preview}};
  EXPECT_FALSE(control.configure(request, {}, true, now, prepare));
  EXPECT_EQ(preparations, 0);
  EXPECT_EQ(control.size(), 0u);
  preview["appearance"] = 42; request["lowerThirdPreview"] = preview;
  EXPECT_FALSE(control.configure(request, {}, true, now, prepare));
  EXPECT_EQ(preparations, 0);
  preview["appearance"] = J{}; request["lowerThirdPreview"] = preview;
  request["revision"] = -1;
  EXPECT_FALSE(control.configure(request, {}, true, now, prepare));
  EXPECT_EQ(preparations, 0);
  request["revision"] = 1;
  request["sourceId"] = "wrong-source";
  EXPECT_FALSE(control.configure(request, {}, true, now, prepare));
  EXPECT_EQ(preparations, 0);
  request["sourceId"] = "preview:lower-third";
  request["histogramMode"] = 42;
  EXPECT_FALSE(control.configure(request, {}, true, now, prepare));
  EXPECT_EQ(preparations, 0);
  request.erase("histogramMode");
  EXPECT_TRUE(control.configure(request, {}, true, now, prepare));
  EXPECT_EQ(preparations, 1);
  EXPECT_EQ(control.size(), 1u);
  EXPECT_TRUE(control.configure(request, {}, true, now, prepare)); // unchanged lease
  EXPECT_EQ(preparations, 1);
  preview["graphics"] = J::Object{{"templateId", "changed-without-revision"}};
  request["lowerThirdPreview"] = preview;
  EXPECT_FALSE(control.configure(request, {}, true, now, prepare));
  EXPECT_EQ(preparations, 1);
  request["instanceId"] = "other-designer";
  EXPECT_FALSE(control.configure(request, {}, true, now, prepare));
  EXPECT_EQ(preparations, 1);
  request["instanceId"] = "designer";
  request["revision"] = 2;
  request["enabled"] = false;
  EXPECT_TRUE(control.configure(request, {}, true, now, prepare));
  EXPECT_EQ(preparations, 1);
  EXPECT_EQ(control.size(), 0u);
}

TEST(GradePreviewControl, DraftPreparationRefusalPreservesTheAcceptedPreview) {
  using J = rpc::Json;
  core::GradePreviewController control;
  PreviewCompositor compositor;
  const auto now = core::GradePreviewController::Clock::now();
  J::Object request{{"instanceId", "designer"}, {"sourceId", "preview:lower-third"}, {"revision", 1},
      {"lowerThirdPreview", J::Object{{"appearance", J{}}, {"graphics", J::Object{{"templateId", "centered-title"}}}}}};
  int preparations = 0;
  const auto prepare = [&](const J&) -> std::optional<modules::CompositorOverlayContent> {
    if (++preparations > 1) return {};
    modules::CompositorOverlayContent overlay; overlay.text = "Accepted title"; return overlay;
  };
  ASSERT_TRUE(control.configure(request, {}, true, now, prepare));
  // Revision 1 is in flight: revision 2 waits unprepared, then is refused when
  // admitted past the in-flight bound. Its own revision reports unavailable.
  request["revision"] = 2;
  EXPECT_TRUE(control.configure(request, {}, true, now, prepare));
  EXPECT_EQ(preparations, 1);
  EXPECT_EQ(0u, control.promote(now + core::GradePreviewController::InFlightBound,
      [&](const J& draft, bool&) { return prepare(draft); }));
  EXPECT_EQ(preparations, 2);
  EXPECT_FALSE(control.waiting());
  auto refused = control.drain(); ASSERT_EQ(refused.size(), 1u);
  EXPECT_EQ(refused[0].getNumber("revision"), 2); EXPECT_EQ(refused[0].getString("status"), "unavailable");
  EXPECT_EQ(refused[0].getString("reason"), "graphics-draft-refused");
  control.tick({}, compositor, 1, now);
  ASSERT_EQ(compositor.request.gradePreviews.size(), 1u);
  const auto& accepted = compositor.request.gradePreviews.front();
  EXPECT_EQ(accepted.revision, 1);
  ASSERT_TRUE(accepted.lowerThirdPreview.has_value());
  EXPECT_EQ(accepted.lowerThirdPreview->text, "Accepted title");
}

// Grading Phase 2, Task 5 (shared, reaches Windows): the grade-preview texture objects carry the
// macOS IOSurface id ONLY when one is set, so a Windows event keeps exactly its old key set
// (the ProgramFramePreview.cpp program-shared-texture rule).
TEST(GradePreviewControl, TextureObjectsCarryAnIOSurfaceIdOnlyWhenOneIsSet) {
  core::GradePreviewController control; PreviewCompositor compositor;
  const auto now = core::GradePreviewController::Clock::now();
  ASSERT_TRUE(control.configure(demand("a", 1), {}, true, now));
  compositor.result = std::make_shared<modules::MonitorRenderResult>();
  modules::GradePreviewSurface surface; surface.demand = {"a", "p1", 1, {}};
  surface.status = "ready"; surface.sourceEpoch = 3;
  surface.texture.sharedHandleHex = "0x10"; surface.texture.width = 64; surface.texture.height = 36;
  surface.scopes.texture.sharedHandleHex = "0x20"; surface.scopes.texture.width = 1536; surface.scopes.texture.height = 512;
  compositor.result->gradePreviews.push_back(surface);
  control.tick({}, compositor, 1, now);
  auto events = control.drain(); ASSERT_EQ(events.size(), 1u);
  const std::set<std::string> windowsKeys{"sharedHandleHex", "width", "height", "format", "frameNumber"};
  auto keys = [](const rpc::Json& object) { std::set<std::string> out; for (const auto& [k, v] : object.asObject()) out.insert(k); return out; };
  EXPECT_EQ(keys(*events[0].get("texture")), windowsKeys) << "a Windows preview texture is unchanged";
  EXPECT_EQ(keys(*events[0].get("scopes")->get("texture")), windowsKeys) << "a Windows scope texture is unchanged";

  compositor.result->gradePreviews[0].texture = {}; compositor.result->gradePreviews[0].texture.iosurfaceId = 4242;
  compositor.result->gradePreviews[0].texture.width = 64; compositor.result->gradePreviews[0].texture.height = 36;
  compositor.result->gradePreviews[0].scopes.texture = {}; compositor.result->gradePreviews[0].scopes.texture.iosurfaceId = 4343;
  compositor.result->gradePreviews[0].scopes.texture.width = 1536; compositor.result->gradePreviews[0].scopes.texture.height = 512;
  compositor.result->gradePreviews[0].sourceFrameId = 2;
  control.tick({}, compositor, 2, now + std::chrono::milliseconds(150));
  events = control.drain(); ASSERT_EQ(events.size(), 1u);
  EXPECT_EQ(events[0].get("texture")->getNumber("iosurfaceId"), 4242.0);
  EXPECT_EQ(events[0].get("scopes")->get("texture")->getNumber("iosurfaceId"), 4343.0);
  EXPECT_EQ(events[0].get("scopes")->getNumber("sampleWidth"), 256.0) << "a Mac scope surface is a measurement";
}

// perf/designer-live-preview step 2: the authored canvas keeps one revision in
// the render pipeline and a single latest-value waiting slot.
namespace {
using J = rpc::Json;
J authored(int revision, double x = 0) {
  return J::Object{{"instanceId","designer"},{"sourceId","preview:lower-third"},{"revision",revision},
      {"lowerThirdPreview",J::Object{{"appearance",J{}},{"graphics",J::Object{{"templateId","centered-title"},{"x",x}}}}}};
}
std::shared_ptr<modules::MonitorRenderResult> readyResult(int revision) {
  auto result = std::make_shared<modules::MonitorRenderResult>();
  modules::GradePreviewSurface surface; surface.demand = {"designer", "preview:lower-third", revision, {}};
  surface.status = "ready"; surface.texture.sharedHandleHex = "0x10"; surface.texture.width = 1920; surface.texture.height = 1080;
  result->gradePreviews.push_back(surface); result->workMs = 2.5;
  return result;
}
}

TEST(GradePreviewControl, NewestDraftWaitsWhileOneIsInFlightAndNoStaleRevisionIsAdmitted) {
  using namespace std::chrono_literals;
  core::GradePreviewController control; PreviewCompositor compositor;
  const auto t0 = core::GradePreviewController::Clock::time_point{} + 1s;
  std::vector<double> prepared;
  const auto prepare = [&](const J& draft) -> std::optional<modules::CompositorOverlayContent> {
    prepared.push_back(draft.getNumber("x")); return modules::CompositorOverlayContent{};
  };
  const core::GradePreviewController::PrepareDraft admit = [&](const J& draft, bool&) { return prepare(draft); };
  ASSERT_TRUE(control.configure(authored(1, 1), {}, true, t0, prepare));
  for (int revision = 2; revision <= 4; ++revision)
    ASSERT_TRUE(control.configure(authored(revision, revision), {}, true, t0 + 5ms * revision, prepare));
  EXPECT_EQ(prepared, std::vector<double>{1});           // waiting drafts are not prepared
  EXPECT_TRUE(control.configure(authored(3, 3), {}, true, t0 + 25ms, prepare)); // older than waiting: ignored
  EXPECT_FALSE(control.configure(authored(4, 99), {}, true, t0 + 25ms, prepare)); // same revision, new content
  EXPECT_TRUE(control.renew(authored(4, 4), t0 + 25ms));  // the waiting revision's lease renews
  EXPECT_EQ(0u, control.promote(t0 + 30ms, admit));       // revision 1 has not settled
  EXPECT_EQ(2u, control.stats().coalesced);
  compositor.result = readyResult(1);
  control.tick({}, compositor, 1, t0 + 40ms);             // revision 1 settles
  EXPECT_EQ(1u, control.promote(t0 + 41ms, admit));
  EXPECT_EQ(prepared, (std::vector<double>{1, 4}));      // 2 and 3 were never prepared
  control.tick({}, compositor, 2, t0 + 42ms);
  ASSERT_EQ(compositor.request.gradePreviews.size(), 1u);
  EXPECT_EQ(compositor.request.gradePreviews[0].revision, 4);
  EXPECT_FALSE(control.waiting());
  const auto stats = control.stats();
  EXPECT_EQ(stats.admitted, 2u); EXPECT_EQ(stats.ready, 1u); EXPECT_EQ(stats.supersededBeforeReady, 0u);
  EXPECT_NEAR(stats.admitToReadyP50Ms, 40.0, 0.001);
}

TEST(GradePreviewControl, InFlightRevisionIsPolledEveryTickAndASettledCanvasIdles) {
  using namespace std::chrono_literals;
  core::GradePreviewController control; PreviewCompositor compositor;
  const auto t0 = core::GradePreviewController::Clock::time_point{} + 1s;
  const auto prepare = [](const J&) { return std::optional<modules::CompositorOverlayContent>{modules::CompositorOverlayContent{}}; };
  ASSERT_TRUE(control.configure(authored(1), {}, true, t0, prepare));
  for (int i = 1; i <= 5; ++i) control.tick({}, compositor, i, t0 + 16ms * i);
  EXPECT_EQ(compositor.submissions, 5);                  // every render tick while in flight
  auto events = control.drain(); ASSERT_EQ(events.size(), 5u);
  EXPECT_EQ(events.back().getString("status"), "preparing");
  ASSERT_NE(events.back().get("timing"), nullptr);
  compositor.result = readyResult(1);
  control.tick({}, compositor, 6, t0 + 96ms);
  events = control.drain(); ASSERT_EQ(events.size(), 1u);
  EXPECT_EQ(events[0].getString("status"), "ready");
  EXPECT_NEAR(events[0].get("timing")->getNumber("admittedToReadyMs"), 96.0, 0.001);
  EXPECT_EQ(events[0].get("timing")->getNumber("workerMs"), 2.5);
  for (int i = 1; i <= 5; ++i) control.tick({}, compositor, 6 + i, t0 + 96ms + 16ms * i);
  EXPECT_EQ(compositor.submissions, 6);                  // settled: back to the 100 ms cadence
  control.tick({}, compositor, 12, t0 + 196ms);
  EXPECT_EQ(compositor.submissions, 7);
  // A revision that never settles is polled fast only for the in-flight bound.
  ASSERT_TRUE(control.configure(authored(2), {}, true, t0 + 200ms, prepare));
  compositor.result.reset();
  const int before = compositor.submissions;
  for (int i = 1; i <= 10; ++i)
    control.tick({}, compositor, 20 + i, t0 + 200ms + core::GradePreviewController::InFlightBound + 16ms * i);
  EXPECT_LE(compositor.submissions - before, 2);
}

TEST(GradePreviewControl, ObserveSettlesBetweenTicksSoTheWaitingDraftIsAdmitted) {
  using namespace std::chrono_literals;
  core::GradePreviewController control; PreviewCompositor compositor;
  const auto t0 = core::GradePreviewController::Clock::time_point{} + 1s;
  const auto prepare = [](const J&) { return std::optional<modules::CompositorOverlayContent>{modules::CompositorOverlayContent{}}; };
  const core::GradePreviewController::PrepareDraft admit = [&](const J& draft, bool&) { return prepare(draft); };
  ASSERT_TRUE(control.configure(authored(1), {}, true, t0, prepare));
  ASSERT_TRUE(control.configure(authored(2), {}, true, t0 + 2ms, prepare));
  EXPECT_EQ(0u, control.observe(compositor, t0 + 4ms));    // no worker result yet
  compositor.result = readyResult(2);                       // a different revision does not settle 1
  EXPECT_EQ(0u, control.observe(compositor, t0 + 5ms));
  compositor.result = readyResult(1);
  EXPECT_EQ(1u, control.observe(compositor, t0 + 6ms));
  auto events = control.drain(); ASSERT_EQ(events.size(), 1u);
  EXPECT_EQ(events[0].getNumber("revision"), 1); EXPECT_EQ(events[0].getString("status"), "ready");
  EXPECT_EQ(0u, control.observe(compositor, t0 + 7ms));    // settled once
  EXPECT_EQ(1u, control.promote(t0 + 7ms, admit));
  EXPECT_EQ(compositor.submissions, 0);                     // observe never submits work
}

TEST(GradePreviewControl, BusyCompilerKeepsTheNewestDraftWaiting) {
  using namespace std::chrono_literals;
  core::GradePreviewController control; PreviewCompositor compositor;
  const auto t0 = core::GradePreviewController::Clock::time_point{} + 1s;
  const auto prepare = [](const J&) { return std::optional<modules::CompositorOverlayContent>{modules::CompositorOverlayContent{}}; };
  ASSERT_TRUE(control.configure(authored(1), {}, true, t0, prepare));
  ASSERT_TRUE(control.configure(authored(2), {}, true, t0 + 1ms, prepare));
  compositor.result = readyResult(1);
  control.tick({}, compositor, 1, t0 + 2ms);
  control.drain();
  int attempts = 0;
  const core::GradePreviewController::PrepareDraft busy = [&](const J&, bool& isBusy) -> std::optional<modules::CompositorOverlayContent> {
    ++attempts; isBusy = true; return std::nullopt;
  };
  EXPECT_EQ(0u, control.promote(t0 + 3ms, busy));
  EXPECT_TRUE(control.waiting());
  EXPECT_TRUE(control.drain().empty());                  // busy is not a refusal
  const core::GradePreviewController::PrepareDraft ready = [&](const J& draft, bool&) { ++attempts; return prepare(draft); };
  EXPECT_EQ(1u, control.promote(t0 + 11ms, ready));
  EXPECT_EQ(attempts, 2);
  control.tick({}, compositor, 2, t0 + 12ms);
  ASSERT_EQ(compositor.request.gradePreviews.size(), 1u);
  EXPECT_EQ(compositor.request.gradePreviews[0].revision, 2);
}

// perf/designer-layer-cache: an admitted authored revision goes to the worker
// at once (no live media to attach), with strictly increasing sequences shared
// with the render ticks; a live-source grade preview still waits for its tick.
TEST(GradePreviewControl, AuthoredRevisionsAreSubmittedAtOnceWithIncreasingSequences) {
  using namespace std::chrono_literals;
  core::GradePreviewController control; PreviewCompositor compositor;
  const auto t0 = core::GradePreviewController::Clock::time_point{} + 1s;
  const auto prepare = [](const J&) { return std::optional<modules::CompositorOverlayContent>{modules::CompositorOverlayContent{}}; };
  EXPECT_FALSE(control.submitAuthored(compositor, t0));          // nothing active
  ASSERT_TRUE(control.configure(authored(1), {}, true, t0, prepare));
  ASSERT_TRUE(control.submitAuthored(compositor, t0));
  EXPECT_EQ(compositor.submissions, 1);
  ASSERT_EQ(compositor.request.gradePreviews.size(), 1u);
  const auto direct = compositor.request.sequence;
  control.tick({}, compositor, direct, t0 + 1ms);                // a tick with an older program frame number
  EXPECT_GT(compositor.request.sequence, direct);
  control.tick({}, compositor, direct + 50, t0 + 2ms);
  EXPECT_EQ(compositor.request.sequence, direct + 50);           // a newer frame number is kept
  ASSERT_TRUE(control.configure(demand("source-grade", 1), {}, true, t0 + 3ms));
  const int before = compositor.submissions;
  EXPECT_FALSE(control.submitAuthored(compositor, t0 + 3ms));    // a live source needs the tick's frames
  EXPECT_EQ(compositor.submissions, before);
}


// ── perf/designer-delta-edits: deltas against a held base ───────────────────

#include <filesystem>
#include <functional>
#include <fstream>
#include <random>
#include "graphics/GraphicsAuthoringDelta.h"
#include "graphics/GraphicsTemplate.h"
#include "modules/Sha256.h"

namespace {
std::string packTemplate(const std::string& name) {
  std::ifstream file(std::string(COREVIDEO_REPO_ROOT) + "/native/resources/graphics-packs/corporate-clarity/templates/" + name + ".json",
                     std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(file), {});
}
std::string sha256Hex(const std::string& text) {
  const auto digest = modules::hashing::sha256(reinterpret_cast<const uint8_t*>(text.data()), text.size());
  static constexpr char digits[] = "0123456789abcdef";
  std::string out;
  for (auto byte : digest) { out += digits[byte >> 4]; out += digits[byte & 15]; }
  return out;
}
// An independent "full document" builder: the layer's property set by
// rebuilding the object tree (not the delta applier), the way a shell edit
// produces the whole next document.
J setInTree(const J& node, const std::string& id, const std::string& key, const J* value) {
  if (node.isArray()) { J::Array out; for (const auto& child : node.asArray()) out.push_back(setInTree(child, id, key, value)); return out; }
  if (!node.isObject()) return node;
  J::Object out = node.asObject();
  if (out.count("id") && out["id"].isString() && out["id"].asString() == id) {
    if (value) out[key] = *value; else out.erase(key);
    return out;
  }
  for (auto& [name, child] : out) if (name == "layers" || name == "children") child = setInTree(child, id, key, value);
  return out;
}
std::vector<std::pair<std::string, std::string>> layerIdsAndTypes(const J& layers) {
  std::vector<std::pair<std::string, std::string>> out;
  for (const auto& layer : layers.asArray()) {
    out.emplace_back(layer.getString("id"), layer.getString("type"));
    if (const auto* children = layer.get("children")) for (auto& child : layerIdsAndTypes(*children)) out.push_back(child);
  }
  return out;
}
std::string drawingSignature(const graphics::GraphicsTemplate& definition) {
  graphics::GraphicsDrawing drawing;
  std::string error;
  static const J brand = J::Object{{"brand.primary", "#172433E6"}, {"brand.secondary", "#E1E9F2FF"}, {"brand.accent", "#44C1A1FF"},
      {"brand.onPrimary", "#FFFFFFFF"}, {"brand.onPrimaryMuted", "#E1E9F2FF"}, {"brand.onSecondary", "#111111FF"},
      {"brand.onAccent", "#111111FF"}, {"brand.surface", "#0C1118B3"}, {"brand.background", "#172433E6"},
      {"brand.foreground", "#FFFFFFFF"}, {"brand.fontBody", "Montserrat"}, {"brand.fontHeading", "Montserrat"}};
  if (!definition.resolve(definition.defaultFields(), brand, drawing, error)) return "error:" + error;
  std::string out = std::to_string(drawing.width) + "x" + std::to_string(drawing.height);
  for (const auto& p : drawing.primitives)
    out += "|" + p.id + ":" + p.type + ":" + p.text + ":" + std::to_string(p.box.x) + "," + std::to_string(p.box.y) + "," +
        std::to_string(p.box.width) + "," + std::to_string(p.box.height) + ":" + std::to_string(p.opacity) + ":" + std::to_string(p.color);
  return out;
}
}  // namespace

TEST(GraphicsAuthoringDelta, AppliesLayerAndRootEditsAndRefusesStructuralOnes) {
  const auto base = *J::parse(R"({"templateId":"t","layers":[{"id":"a","type":"rect","x":1},{"id":"g","type":"group","children":[{"id":"b","type":"text","x":2,"shadow":{"blur":3}}]}],"animations":{"in":{"type":"fade"}}})");
  J out; std::string error;
  ASSERT_TRUE(graphics::applyAuthoringDelta(base, *J::parse(R"([{"layer":"b","set":{"x":7},"unset":["shadow"]},{"root":true,"set":{"name":"n"},"unset":["animations"]}])"), out, error)) << error;
  EXPECT_EQ(out.stringify(), J::parse(R"({"templateId":"t","name":"n","layers":[{"id":"a","type":"rect","x":1},{"id":"g","type":"group","children":[{"id":"b","type":"text","x":7}]}]})")->stringify());
  for (const char* bad : {R"([{"layer":"missing","set":{"x":1}}])", R"([{"layer":"a","set":{"id":"z"}}])",
                          R"([{"layer":"a","set":{"children":[]}}])", R"([{"root":true,"set":{"layers":[]}}])",
                          R"([{"layer":"a","root":true}])", R"([{"layer":"a","extra":1}])", R"({"layer":"a"})", R"([{"root":false}])"})
    EXPECT_FALSE(graphics::applyAuthoringDelta(base, *J::parse(bad), out, error)) << bad;
  J::Array many(graphics::kAuthoringDeltaMaxOps + 1, *J::parse(R"({"layer":"a","set":{"x":2}})"));
  EXPECT_FALSE(graphics::applyAuthoringDelta(base, J(many), out, error));
}

TEST(GraphicsAuthoringDelta, RandomDeltaSequencesCompileExactlyLikeTheFullDocument) {
  std::mt19937 random(20261128);
  double parseMs = 0, loadTextMs = 0, loadDocumentMs = 0, resolveMs = 0; int compiles = 0;
  std::map<std::string, int> refusals;
  for (const std::string name : {"lower-third", "glass-lower-third", "speaker-company", "title"}) {
    const auto manifest = packTemplate(name);
    std::string error;
    auto base = graphics::GraphicsTemplate::parseDocument(manifest, error);
    ASSERT_TRUE(base) << name << ": " << error;
    const auto layers = layerIdsAndTypes(*base->get("layers"));
    std::set<std::string> literalText;
    std::function<void(const J&)> literals = [&](const J& list) {
      for (const auto& layer : list.asArray()) {
        if (const auto* text = layer.get("text"); text && text->isString()) literalText.insert(layer.getString("id"));
        if (const auto* children = layer.get("children")) literals(*children);
      }
    };
    literals(*base->get("layers"));
    J current = *base;   // the document the delta path holds
    J expected = *base;  // the document the full path would send
    for (int step = 0; step < 60; ++step) {
      J::Array ops;
      const int edits = 1 + int(random() % 3);
      for (int e = 0; e < edits; ++e) {
        const auto& [id, type] = layers[random() % layers.size()];
        static const char* numeric[] = {"x", "y", "width", "height", "opacity"};
        std::string key = numeric[random() % 5];
        // Moves and resizes near the authored geometry, as a drag makes them (far values mostly refuse).
        const auto original = [&](const std::string& property) {
          std::function<double(const J&)> find = [&](const J& list) -> double {
            for (const auto& layer : list.asArray()) {
              if (layer.getString("id") == id) return layer.getNumber(property, property == "opacity" ? 1 : 0);
              if (const auto* children = layer.get("children")) if (const double v = find(*children); v != -1e9) return v;
            }
            return -1e9;
          };
          return find(*base->get("layers"));
        };
        const double was = original(key);
        J value = key == "opacity" ? J(double(random() % 101) / 100.0)
            : key == "x" || key == "y" ? J(std::max(0.0, was + double(int(random() % 33) - 16) * 0.5))
            : J(std::max(1.0, std::round(was * (0.8 + double(random() % 41) / 100.0) * 4) / 4));
        // Retype literal text only: replacing a variable binding is refused (required-template-field-unused).
        if (type == "text" && random() % 3 == 0 && literalText.count(id)) { key = "text"; value = J("Edit " + std::to_string(random() % 1000)); }
        const bool unset = key == "opacity" && random() % 4 == 0;
        ops.push_back(J::Object{{"layer", id}, {unset ? "unset" : "set", unset ? J(J::Array{key}) : J(J::Object{{key, value}})}});
        expected = setInTree(expected, id, key, unset ? nullptr : &value);
      }
      J next;
      ASSERT_TRUE(graphics::applyAuthoringDelta(current, J(ops), next, error)) << error;
      current = next;
      // The equivalent full document travels as text and is parsed by the template parser.
      const auto fullText = expected.stringify();
      auto t0 = std::chrono::steady_clock::now();
      ASSERT_TRUE(graphics::GraphicsTemplate::parseDocument(fullText, error));
      auto t1 = std::chrono::steady_clock::now();
      const auto full = graphics::GraphicsTemplate::load(fullText, error);
      auto t2 = std::chrono::steady_clock::now();
      const auto fullError = error;
      const auto canonical = current.stringify();
      const auto delta = graphics::GraphicsTemplate::loadDocument(current, canonical, error);
      auto t3 = std::chrono::steady_clock::now();
      ASSERT_EQ(bool(full), bool(delta)) << name << " step " << step << ": " << fullError << " / " << error;
      parseMs += std::chrono::duration<double, std::milli>(t1 - t0).count();
      loadTextMs += std::chrono::duration<double, std::milli>(t2 - t1).count();
      loadDocumentMs += std::chrono::duration<double, std::milli>(t3 - t2).count();
      if (!full) { EXPECT_EQ(fullError, error); ++refusals[fullError]; continue; }  // both refuse, for the same reason
      EXPECT_EQ(full->hash(), delta->hash()) << name << " step " << step;
      EXPECT_EQ(full->document().stringify(), delta->document().stringify());
      auto t4 = std::chrono::steady_clock::now();
      const auto signature = drawingSignature(*delta);
      resolveMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t4).count();
      EXPECT_EQ(drawingSignature(*full), signature) << name << " step " << step;
      ++compiles;
    }
  }
  for (const auto& [reason, count] : refusals) std::printf("[delta-compile] refused %d x %s\n", count, reason.c_str());
  EXPECT_GT(compiles, 100) << "most random revisions were refused; the comparison would be vacuous";
  std::printf("[delta-compile] per compile over %d: text parse %.3f ms, text load (parse+validate) %.3f ms, "
              "document load (validate) %.3f ms, layout %.3f ms\n", compiles, parseMs / compiles, loadTextMs / compiles,
              loadDocumentMs / compiles, resolveMs / compiles);
}

TEST(GraphicsAuthoringDelta, ADocumentPastTheTextLimitsIsRefusedLikeText) {
  std::string error;
  auto base = graphics::GraphicsTemplate::parseDocument(packTemplate("lower-third"), error);
  ASSERT_TRUE(base) << error;
  J out;
  ASSERT_TRUE(graphics::applyAuthoringDelta(*base, *J::parse(R"([{"layer":"name-text","set":{"text":")" + std::string(5000, 'x') + R"("}}])"), out, error));
  EXPECT_FALSE(graphics::GraphicsTemplate::loadDocument(out, out.stringify(), error));
  EXPECT_EQ("template-json-string-limit", error);
  J deep = J(1.0);
  for (int i = 0; i < 40; ++i) deep = J(J::Array{deep});
  ASSERT_TRUE(graphics::applyAuthoringDelta(*base, J(J::Array{J::Object{{"root", true}, {"set", J::Object{{"metadata", deep}}}}}), out, error));
  EXPECT_FALSE(graphics::GraphicsTemplate::loadDocument(out, out.stringify(), error));
  EXPECT_EQ("template-json-structure-limit", error);
}

TEST(GradePreviewControl, DeltasResolveAgainstTheHeldBaseAndFallBackOnAMismatch) {
  using namespace std::chrono_literals;
  core::GradePreviewController control;
  const auto t0 = core::GradePreviewController::Clock::time_point{} + 1s;
  const auto manifest = packTemplate("lower-third");
  const auto baseHash = sha256Hex(manifest);
  std::vector<J> prepared;
  const auto prepare = [&](const J& draft) -> std::optional<modules::CompositorOverlayContent> {
    prepared.push_back(draft); return modules::CompositorOverlayContent{};
  };
  const auto command = [](int revision, J scratch) {
    return J::Object{{"instanceId","designer"},{"sourceId","preview:lower-third"},{"revision",revision},
        {"lowerThirdPreview",J::Object{{"appearance",J{}},{"graphics",J::Object{{"templateId","corporate-clarity-lower-third"},{"scratch",scratch}}}}}};
  };
  bool mismatch = false;
  // A delta before any full document: the core holds no base.
  EXPECT_FALSE(control.configure(command(1, J::Object{{"base", baseHash}, {"hash", std::string(64, 'a')}, {"ops", J::Array{}}}),
      {}, true, t0, prepare, &mismatch));
  EXPECT_TRUE(mismatch);
  ASSERT_TRUE(control.configure(command(1, J::Object{{"manifest", manifest}, {"hash", baseHash}}), {}, true, t0, prepare, &mismatch));
  EXPECT_FALSE(mismatch);
  EXPECT_EQ(baseHash, control.heldBase("designer"));
  // The next revision as a delta: the prepared draft carries the core-only document form.
  const auto ops = *J::parse(R"([{"layer":"plate","set":{"x":60}}])");
  const auto nextHash = std::string(64, 'b');
  ASSERT_TRUE(control.configure(command(2, J::Object{{"base", baseHash}, {"hash", nextHash}, {"ops", ops}}), {}, true, t0 + 600ms, prepare, &mismatch));
  ASSERT_EQ(2u, prepared.size());
  const auto* scratch = prepared.back().get("scratch");
  ASSERT_TRUE(scratch && scratch->get("document"));
  std::string error;
  const auto expected = setInTree(*graphics::GraphicsTemplate::parseDocument(manifest, error), "plate", "x", [] { static J v(60.0); return &v; }());
  EXPECT_EQ(expected.stringify(), scratch->get("document")->stringify());
  EXPECT_EQ(expected.stringify(), scratch->getString("canonical"));
  EXPECT_EQ(sha256Hex(expected.stringify()), scratch->getString("canonicalHash"));
  EXPECT_EQ(nextHash, scratch->getString("hash"));
  EXPECT_EQ(nextHash, control.heldBase("designer"));
  // A stale base (the shell's view lagged) and a forged core-only form are refused.
  EXPECT_FALSE(control.configure(command(3, J::Object{{"base", baseHash}, {"hash", std::string(64, 'c')}, {"ops", ops}}), {}, true, t0 + 1200ms, prepare, &mismatch));
  EXPECT_TRUE(mismatch);
  EXPECT_FALSE(control.configure(command(3, J::Object{{"document", J::Object{}}, {"canonical", "{}"}, {"canonicalHash", baseHash}, {"hash", baseHash}}),
      {}, true, t0 + 1200ms, prepare, &mismatch));
  EXPECT_FALSE(mismatch);
  // A garbage edit list is refused without touching the held base.
  EXPECT_FALSE(control.configure(command(3, J::Object{{"base", nextHash}, {"hash", std::string(64, 'd')}, {"ops", *J::parse(R"([{"layer":"nope","set":{"x":1}}])")}}),
      {}, true, t0 + 1200ms, prepare, &mismatch));
  EXPECT_FALSE(mismatch);
  EXPECT_EQ(nextHash, control.heldBase("designer"));
  // Closing the preview drops the held document.
  J::Object close{{"instanceId","designer"},{"sourceId","preview:lower-third"},{"revision",4},{"enabled",false}};
  ASSERT_TRUE(control.configure(close, {}, true, t0 + 1300ms, prepare));
  EXPECT_EQ("", control.heldBase("designer"));
  EXPECT_EQ(0u, control.stats().heldDocuments);
}

TEST(GradePreviewControl, ACoalescedDeltaIsCompleteWhenItIsAdmitted) {
  using namespace std::chrono_literals;
  core::GradePreviewController control; PreviewCompositor compositor;
  const auto t0 = core::GradePreviewController::Clock::time_point{} + 1s;
  const auto manifest = packTemplate("glass-lower-third");
  const auto h0 = sha256Hex(manifest), h1 = std::string(64, '1'), h2 = std::string(64, '2');
  std::vector<J> prepared;
  const auto prepare = [&](const J& draft) -> std::optional<modules::CompositorOverlayContent> { prepared.push_back(draft); return modules::CompositorOverlayContent{}; };
  const core::GradePreviewController::PrepareDraft admit = [&](const J& draft, bool&) { return prepare(draft); };
  const auto command = [](int revision, J scratch) {
    return J::Object{{"instanceId","designer"},{"sourceId","preview:lower-third"},{"revision",revision},
        {"lowerThirdPreview",J::Object{{"appearance",J{}},{"graphics",J::Object{{"templateId","corporate-clarity-glass-lower-third"},{"scratch",scratch}}}}}};
  };
  ASSERT_TRUE(control.configure(command(1, J::Object{{"manifest", manifest}, {"hash", h0}}), {}, true, t0, prepare));
  // Revision 1 is in flight; revisions 2 and 3 arrive as chained deltas and coalesce.
  ASSERT_TRUE(control.configure(command(2, J::Object{{"base", h0}, {"hash", h1}, {"ops", *J::parse(R"([{"layer":"glass","set":{"x":4}}])")}}), {}, true, t0 + 5ms, prepare));
  ASSERT_TRUE(control.configure(command(3, J::Object{{"base", h1}, {"hash", h2}, {"ops", *J::parse(R"([{"layer":"strip","set":{"x":30}}])")}}), {}, true, t0 + 10ms, prepare));
  EXPECT_EQ(1u, prepared.size());
  compositor.result = readyResult(1);
  control.tick({}, compositor, 1, t0 + 20ms);
  ASSERT_EQ(1u, control.promote(t0 + 21ms, admit));
  ASSERT_EQ(2u, prepared.size());
  std::string error;
  auto expected = *graphics::GraphicsTemplate::parseDocument(manifest, error);
  const J four(4.0), thirty(30.0);
  expected = setInTree(expected, "glass", "x", &four);
  expected = setInTree(expected, "strip", "x", &thirty);
  EXPECT_EQ(expected.stringify(), prepared.back().get("scratch")->get("document")->stringify());
}
