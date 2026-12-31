#include "GraphicsMotionFixture.h"
#include "GraphicsRegistryBusyRetry.h"
#include "graphics/GraphicsInstances.h"
#include "graphics/GraphicsTemplate.h"
#include "core/CaptureDeviceSource.h"
#include "gtest/gtest.h"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <sstream>
#include <thread>

using corevideo::graphics::GraphicsInstances;
using corevideo::rpc::Json;
using corevideo::modules::CompositorRenderPlan;
using corevideo::modules::ProgramFrame;

namespace {
Json request(const std::string& type, Json::Object fields = {}) {
  fields["schemaVersion"] = 1;
  static int sequence = 0;
  fields["requestId"] = "test-request-" + std::to_string(++sequence);
  fields["clientId"] = "test-client";
  fields["coreEpoch"] = "test-core";
  fields["instanceId"] = "featured";
  if (!fields.count("expectedRevision")) fields["expectedRevision"] = 1;
  return Json::Object{{"type", type}, {"graphics", std::move(fields)}};
}

Json armRequest(const GraphicsInstances& state) {
 const auto* automation=state.snapshot().get("automation");
 return request("graphics-automation-control",{{"action","arm"},{"mode",automation->getString("mode")},{"expectedAutomationRevision",automation->getNumber("revision")},{"expectedActivationRevision",automation->getNumber("activationRevision")}});
}

TEST(GraphicsInstances, AuthoringPreviewUsesInstalledDefinitionWithoutCreatingOrCuingAnInstance) {
  GraphicsInstances state{"test-core"};
  const auto before = state.snapshot().stringify();
  const auto draft = Json::Object{{"templateId", "corporate-lower-third"}, {"templateVersion", 1},
      {"fields", Json::Object{{"name", "Private Unicode — 日本語"}, {"title", ""}}}};
  const auto content = state.authoringPreview(draft);
  ASSERT_TRUE(content.has_value()); ASSERT_NE(content->graphicsTemplate, nullptr);
  EXPECT_TRUE(content->hasGraphicsContentHash);
  EXPECT_EQ(before, state.snapshot().stringify());
  EXPECT_FALSE(state.hasCue());
  auto invalid = draft; invalid["templateVersion"] = 2; EXPECT_FALSE(state.authoringPreview(invalid));
  invalid = draft; invalid["style"] = Json::Object{{"width", .8}}; EXPECT_FALSE(state.authoringPreview(invalid));
}

TEST(GraphicsInstances, PrivateQueueFitReturnsMatchingResultsAndLeavesPlayoutUntouched) {
  GraphicsInstances state{"fit-test"};
  const std::string token(32, 'b');
  const auto items = Json::Array{Json::Object{{"text","Ada"},{"title","Host"}},
      Json::Object{{"text",std::string(120,'W')},{"title","Host"}}};
  auto draft = Json::Object{{"templateId","corporate-lower-third"},{"templateVersion",1},
    {"fields",Json::Object{{"name","Current"},{"title",""}}},{"fitCheck",Json::Object{{"token",token},{"items",items}}}};
  ASSERT_TRUE(state.authoringPreview(draft));
  Json layout;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline) {
    state.observe(ProgramFrame{});
    const auto* authoring = state.snapshot().get("authoring");
    if (authoring && authoring->get("layout")) { layout = *authoring->get("layout"); break; }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  const auto* result = layout.get("fitCheck");
  ASSERT_TRUE(result);
  EXPECT_EQ(token,result->getString("token"));
  ASSERT_EQ(2u,result->get("items")->asArray().size());
#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_D3D11
  EXPECT_EQ("fits", result->get("items")->asArray()[0].getString("text"));
  EXPECT_EQ("clips",result->get("items")->asArray()[1].getString("text"));
#endif
  EXPECT_TRUE(state.snapshot().get("instances")->asArray().empty());
  EXPECT_FALSE(state.hasCue());
  draft["fitCheck"] = Json::Object{{"token",token},{"items",Json::Array(202,items[0])}};
  EXPECT_FALSE(state.authoringPreview(draft));
}

TEST(GraphicsInstances, TypedExactEntryScientificNumbersReachTheNativeCommandWithoutWireLoss) {
  GraphicsInstances state{"test-core"};
  const auto command = Json::parse(R"({"type":"graphics-instance-create","graphics":{"schemaVersion":1e0,
    "requestId":"scientific-entry","clientId":"operator","coreEpoch":"test-core","instanceId":"small-offset",
    "templateId":"compact-solid","templateVersion":1E+0,"scope":"global","fields":{"name":"Guest"},"style":{"safeOffsetX":1E-5}}})");
  ASSERT_TRUE(command.has_value()); ASSERT_TRUE(state.apply(*command));
  const auto& instance = state.snapshot().get("instances")->asArray().front();
  EXPECT_NEAR(1e-5, instance.get("style")->getNumber("safeOffsetX"), 1e-12);
  for (const auto* bad : {"1e", "1e+", "1E-", "1e999"}) EXPECT_FALSE(Json::parse(bad));
}
bool create(GraphicsInstances& state) {
  return state.apply(request("graphics-instance-create", {
      {"templateId", "compact-solid"}, {"templateVersion", 1}, {"scope", "global"},
      {"fields", Json::Object{{"name", "Guest"}, {"title", "Engineer"}}}}));
}
void ready(GraphicsInstances& state, uint64_t revision, std::optional<corevideo::graphics::GraphicsCrawlPlayback> crawl = {}) {
  ProgramFrame frame;
  auto resource = std::make_shared<corevideo::graphics::GraphicsPreparedResource>();
  resource->native = std::make_shared<int>(1);
  resource->crawl = crawl;
  frame.graphicsFacts.push_back({"featured", revision, "ready", "", resource});
  state.observe(frame);
}
const Json& row(const GraphicsInstances& state) {
  return state.snapshot().get("instances")->asArray().front();
}

TEST(GraphicsInstances, SocialReviewInstancesNeverRideTakeOrAcceptOrdinaryShow) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  auto social = [](const std::string& action, Json::Object fields = {}, bool trusted = true) {
    const auto base = request(action, std::move(fields));
    auto body = base.get("graphics")->asObject();
    body["instanceId"] = "social-review-test";
    if (trusted) body["clientId"] = "graphics-social-review";
    return Json{Json::Object{{"type", action}, {"graphics", std::move(body)}}};
  };
  const Json::Object createFields{{"templateId", "compact-solid"}, {"templateVersion", 1},
      {"scope", "global"}, {"fields", Json::Object{{"name", "Approved item"}}}};
  EXPECT_FALSE(state.apply(social("graphics-instance-create", createFields, false)));
  ASSERT_TRUE(state.apply(social("graphics-instance-create", createFields)));
  EXPECT_FALSE(state.apply(social("graphics-instance-cue", {{"rideTake", true}})));
  ASSERT_TRUE(state.apply(social("graphics-instance-cue", {{"rideTake", false}})));
  ProgramFrame frame;
  auto resource = std::make_shared<corevideo::graphics::GraphicsPreparedResource>();
  resource->native = std::make_shared<int>(1);
  frame.graphicsFacts.push_back({"social-review-test", 1, "ready", "", resource});
  state.observe(frame);
  ASSERT_EQ(1, row(state).getNumber("cueRevision"));
  CompositorRenderPlan preview;
  preview.width = 1920;
  preview.height = 1080;
  state.append(preview, true);
  EXPECT_TRUE(preview.layers.empty());
  EXPECT_FALSE(state.apply(social("graphics-instance-trigger", {{"action", "show"}}, false)));
  EXPECT_FALSE(state.apply(social("graphics-instance-trigger", {{"action", "show"}, {"target", "cue"}}, false)));
  EXPECT_FALSE(state.unavailableLayoutCue("layout-owner", {{"social-review-test", 1}}).empty());
  state.promoteCuedForTake();
  EXPECT_EQ(0, row(state).getNumber("programRevision"));
  ASSERT_TRUE(state.apply(social("graphics-instance-trigger", {{"action", "show"}, {"target", "cue"}})));
  EXPECT_EQ(1, row(state).getNumber("programRevision"));
  now = 14999;
  state.observe(ProgramFrame{});
  EXPECT_EQ(1, row(state).getNumber("programRevision"));
  now = 15000;
  state.observe(ProgramFrame{});
  EXPECT_TRUE(state.snapshot().get("instances")->asArray().empty());
}

TEST(GraphicsInstances, BundledSocialCardResolvesItsReviewedFields) {
  for (const auto& provider : {std::string("YouTube"), std::string("Twitch")}) {
  const auto id = provider == "Twitch" ? "twitch-chat-card" : "youtube-chat-card";
  std::ifstream file(std::string(COREVIDEO_REPO_ROOT) + "/contracts/graphics-social/" + id + ".json");
  ASSERT_TRUE(file.good()) << provider;
  std::ostringstream manifest;
  manifest << file.rdbuf();
  std::string error;
  const auto definition = corevideo::graphics::GraphicsTemplate::load(manifest.str(), error);
  ASSERT_TRUE(definition) << error;
  corevideo::graphics::GraphicsDrawing drawing;
  ASSERT_TRUE(definition->resolve(Json::Object{{"author", "Reviewed author"}, {"message", "Reviewed message"}},
      Json::Object{}, drawing, error)) << error;
  ASSERT_EQ(4u, drawing.primitives.size());
  EXPECT_EQ(provider + " live chat", drawing.primitives[1].text);
  EXPECT_EQ("Reviewed author", drawing.primitives[2].text);
  EXPECT_EQ("Reviewed message", drawing.primitives[3].text);
  }
}

TEST(GraphicsInstances, ManagedFamilySuppressesLegacyAndClearNeverRevealsTheOldKey) {
  GraphicsInstances state{"test-core"};ASSERT_TRUE(create(state));ready(state,1);
  CompositorRenderPlan plan;plan.width=1920;plan.height=1080;
  corevideo::modules::CompositorRenderPlanLayer legacy;legacy.layerId="overlay:old:lower-third";legacy.kind="overlay";legacy.hasOverlayContent=true;
  auto caption=legacy;caption.layerId="overlay:caption";caption.overlay.isCaption=true;plan.layers={legacy,caption};
  state.append(plan,false);EXPECT_EQ(plan.layers.size(),2u);
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger",{{"action","show"}})));
  plan.layers={legacy,caption};state.append(plan,false);ASSERT_EQ(plan.layers.size(),2u);
  EXPECT_TRUE(std::none_of(plan.layers.begin(),plan.layers.end(),[](const auto& l){return l.layerId=="overlay:old:lower-third";}));
  EXPECT_EQ(state.snapshot().get("familyAuthorities")->getString("lower-third"),"instances");
  ASSERT_TRUE(state.apply(request("graphics-program-clear",{{"channel","all"}})));
  plan.layers={legacy,caption};state.append(plan,false);ASSERT_EQ(plan.layers.size(),1u);EXPECT_EQ(plan.layers[0].layerId,"overlay:caption");
  ASSERT_TRUE(state.apply(request("graphics-authority-set",{{"family","lower-third"},{"authority","legacy"}})));
  plan.layers={legacy,caption};state.append(plan,false);EXPECT_EQ(plan.layers.size(),2u);
  EXPECT_EQ(row(state).getNumber("programRevision"),0);
}
TEST(GraphicsInstances, CompatibilityImageUsesOnlyVerifiedPackageBytesAndPrivatePreviewMatches) {
  GraphicsInstances state{"test-core"};
  const auto image=Json::Object{{"templateId","corner-logo"},{"templateVersion",1},{"assetId","logo"}};
  ASSERT_TRUE(state.apply(request("graphics-instance-create",{{"templateId","compact-solid"},{"templateVersion",1},{"scope","global"},{"fields",Json::Object{{"name","Ada"}}},{"image",image}})));
  ready(state,1);ASSERT_TRUE(state.apply(request("graphics-instance-trigger",{{"action","show"}})));
  CompositorRenderPlan plan;plan.width=1920;plan.height=1080;state.append(plan,false);ASSERT_EQ(plan.layers.size(),1u);
  ASSERT_TRUE(plan.layers[0].overlay.graphicsImage);EXPECT_FALSE(plan.layers[0].overlay.graphicsImage->encoded->empty());
  const auto preview=state.authoringPreview(Json::Object{{"templateId","compact-solid"},{"templateVersion",1},{"fields",Json::Object{{"name","Ada"}}},{"image",image}});
  ASSERT_TRUE(preview);EXPECT_EQ(preview->graphicsImage,plan.layers[0].overlay.graphicsImage);
  auto missing=image;missing["assetId"]="absent";
  EXPECT_FALSE(state.apply(request("graphics-instance-update",{{"target","program"},{"image",missing}})));
  EXPECT_EQ(row(state).getNumber("programRevision"),1);
  EXPECT_EQ(row(state).get("programImage")->getString("assetId"),"logo");
}
TEST(GraphicsInstances, DeclarativeLogoIsVerifiedPrivateAndRetainsAcceptedProgramUntilExplicitUpdate) {
  GraphicsInstances state{"test-core"};
  const auto image=Json::Object{{"templateId","corner-logo"},{"templateVersion",1},{"assetId","logo"}};
  ASSERT_TRUE(state.apply(request("graphics-instance-create",{{"templateId","logo-accent"},{"templateVersion",1},{"scope","global"},{"image",image}})));
  ready(state,1);ASSERT_TRUE(state.apply(request("graphics-instance-trigger",{{"action","show"}})));
  CompositorRenderPlan plan;plan.width=1920;plan.height=1080;state.append(plan,false);ASSERT_EQ(plan.layers.size(),1u);
  ASSERT_TRUE(plan.layers[0].overlay.graphicsTemplate);ASSERT_TRUE(plan.layers[0].overlay.graphicsTemplate->logo);
  const auto preview=state.authoringPreview(Json::Object{{"templateId","logo-accent"},{"templateVersion",1},{"image",image}});
  ASSERT_TRUE(preview);ASSERT_TRUE(preview->graphicsTemplate);
  EXPECT_EQ(preview->graphicsTemplate->logo,plan.layers[0].overlay.graphicsTemplate->logo);
  auto missing=image;missing["assetId"]="absent";
  EXPECT_FALSE(state.apply(request("graphics-instance-update",{{"target","program"},{"image",missing}})));
  EXPECT_EQ(row(state).getNumber("programRevision"),1);
  ASSERT_TRUE(state.apply(request("graphics-instance-update",{{"target","cue"},{"image",Json{}}})));
  EXPECT_EQ(row(state).getNumber("programRevision"),1);
  EXPECT_TRUE(row(state).get("programImage")->isObject());
  EXPECT_TRUE(row(state).get("image")->isNull());
}
corevideo::modules::ZoomEngineParticipant guest(uint64_t generation = 1) {
  corevideo::modules::ZoomEngineParticipant participant;
  participant.id = 44; participant.displayName = "Guest"; participant.hasVideo = true;
  participant.sourceGeneration = generation;
  return participant;
}
std::vector<corevideo::modules::VideoFrame> sourceFrames(uint64_t generation = 1, uint64_t pixelEpoch = 1) {
  corevideo::modules::VideoFrame frame;
  frame.participantId = "44"; frame.sourceGeneration = generation; frame.sourceEpoch = pixelEpoch;
  frame.width = frame.pixelWidth = 1; frame.height = frame.pixelHeight = 1; frame.pixelStride = 4;
  frame.pixels = std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>{20, 40, 60, 255});
  return {frame};
}
Json binding(const GraphicsInstances& state) {
  return *state.snapshot().get("sources")->asArray().front().get("identity");
}
bool createBound(GraphicsInstances& state) {
  return state.apply(request("graphics-instance-create", {
      {"templateId", "compact-solid"}, {"templateVersion", 1}, {"scope", "global"},
      {"binding", binding(state)}, {"fields", Json::Object{{"name", "Guest"}, {"title", ""}}}}));
}
CompositorRenderPlan sourcePlan() {
  CompositorRenderPlan plan;
  corevideo::modules::CompositorRenderPlanLayer source;
  source.sourceId = "zoom:44"; source.participantId = "44"; source.kind = "participant-video";
  plan.layers.push_back(source);
  return plan;
}
}

TEST(GraphicsInstances, CueDoesNotAffectProgramAndShowWaitsForCompletePreparation) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(create(state));
  ASSERT_TRUE(state.apply(request("graphics-instance-cue")));
  CompositorRenderPlan plan;
  state.append(plan, false);
  EXPECT_TRUE(plan.layers.empty());
  ASSERT_EQ(1u, plan.graphicsPreparations.size());
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action", "show"}})));
  plan = {}; state.append(plan, false);
  EXPECT_TRUE(plan.layers.empty());
  ready(state, 1);
  plan = {}; state.append(plan, false);
  ASSERT_EQ(1u, plan.layers.size());
  EXPECT_EQ("Guest", plan.layers[0].overlay.title);
  EXPECT_EQ("Engineer", plan.layers[0].overlay.org);
}

TEST(GraphicsInstances, RehearsalCarriesLiveRowOntoPreviewShotWithoutCueingIt) {
  double now = 100;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(create(state));
  ready(state, 1);
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action","show"}})));
  ProgramFrame drawn; drawn.frameNumber = 10;
  drawn.graphicsFacts.push_back({"featured",1,"draw-submitted",""});
  state.observe(drawn);
  now += 1000;
  auto saved = state.snapshot().stringify();
  CompositorRenderPlan rehearsal; rehearsal.sceneId = "panel";
  state.append(rehearsal, true, {}, GraphicsInstances::ScopePass::Rehearsal);
  ASSERT_EQ(1u, rehearsal.layers.size());
  EXPECT_EQ(std::string("featured"), rehearsal.layers.front().graphicsInstanceId);
  CompositorRenderPlan ordinary; ordinary.sceneId = "panel";
  state.append(ordinary, true);
  EXPECT_TRUE(ordinary.layers.empty());
  EXPECT_EQ(saved, state.snapshot().stringify());
}

TEST(GraphicsInstances, DraftAndAtomicProgramUpdateKeepIndependentRevisions) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(create(state));
  ready(state, 1);
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action", "show"}})));
  ASSERT_TRUE(state.apply(request("graphics-instance-update", {
      {"target", "cue"}, {"fields", Json::Object{{"name", "New guest"}, {"title", ""}}}})));
  ready(state, 2);
  CompositorRenderPlan plan;
  state.append(plan, false);
  ASSERT_EQ(1u, plan.layers.size());
  EXPECT_EQ("Guest", plan.layers[0].overlay.title);
  ASSERT_TRUE(state.apply(request("graphics-instance-update", {
      {"expectedRevision", 2}, {"target", "program"}, {"fields", Json::Object{{"name", "Final guest"}}}})));
  plan = {}; state.append(plan, false);
  EXPECT_EQ("Guest", plan.layers[0].overlay.title);
  ready(state, 3);
  plan = {}; state.append(plan, false);
  EXPECT_EQ("Final guest", plan.layers[0].overlay.title);
  EXPECT_EQ("", plan.layers[0].overlay.org);
}

TEST(GraphicsInstances, HideAndClearCancelPendingShowsAndStaleReadinessCannotReveal) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(create(state));
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action", "show"}})));
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action", "hide"}})));
  ready(state, 1);
  CompositorRenderPlan plan;
  state.append(plan, false);
  EXPECT_TRUE(plan.layers.empty());
  ASSERT_TRUE(state.apply(request("graphics-instance-update", {
      {"target", "cue"}, {"fields", Json::Object{{"name", "Other"}}}})));
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", 2}})));
  ready(state, 1);
  plan = {}; state.append(plan, false);
  EXPECT_TRUE(plan.layers.empty());
  ASSERT_TRUE(state.apply(request("graphics-program-clear", {{"channel", "all"}})));
  ready(state, 2);
  plan = {}; state.append(plan, false);
  EXPECT_TRUE(plan.layers.empty());
}

TEST(GraphicsInstances, SameFieldsAreNoOpAndInvalidPatchIsAtomic) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(create(state));
  ASSERT_TRUE(state.apply(request("graphics-instance-update", {
      {"target", "cue"}, {"fields", Json::Object{{"name", "Guest"}}}})));
  EXPECT_EQ(1., row(state).getNumber("revision"));
  EXPECT_FALSE(state.apply(request("graphics-instance-update", {
      {"target", "cue"}, {"fields", Json::Object{{"name", "Must not leak"}, {"title", 17}}}})));
  EXPECT_EQ("Guest", row(state).get("fields")->getString("name"));
  EXPECT_EQ(1., row(state).getNumber("revision"));
  EXPECT_FALSE(state.apply(request("graphics-instance-update", {
      {"target", "cue"}, {"expectedRevision", 8}})));
}

TEST(GraphicsInstances, SceneAndSourceScopesPreventPreviousGuestLabelOnNewScene) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  const auto frames = sourceFrames();
  state.observeSources({guest()}, 7, frames);
  ASSERT_TRUE(state.apply(request("graphics-instance-create", {
      {"templateId", "broadcast"}, {"templateVersion", 1}, {"scope", "scene"}, {"sceneId", "interview"},
      {"binding", binding(state)}, {"fields", Json::Object{{"name", "A"}}}})));
  ready(state, 1);
  state.observeProgramScene("interview", true);
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action", "show"}})));
  CompositorRenderPlan plan;
  plan.sceneId = "interview";
  state.append(plan, false, frames);
  EXPECT_TRUE(plan.layers.empty());
  corevideo::modules::CompositorRenderPlanLayer source;
  source.sourceId = "zoom:44"; source.participantId = "44"; source.kind = "participant-video";
  plan.layers.push_back(source);
  state.append(plan, false, frames);
  ASSERT_EQ(2u, plan.layers.size());
  // Program presence is decided by cuts (P3): a cut away holds the scene cue.
  state.observeProgramScene("elsewhere", true);
  now += 1000; state.observe({});
  plan.layers.resize(1);
  state.append(plan, false, frames);
  EXPECT_EQ(1u, plan.layers.size());
  EXPECT_EQ("suspended", row(state).getString("visibility"));
}

TEST(GraphicsInstances, PreparationFailureKeepsPreviousValidProgramRevision) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(create(state)); ready(state, 1);
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action", "show"}})));
  ASSERT_TRUE(state.apply(request("graphics-instance-update", {
      {"target", "program"}, {"fields", Json::Object{{"name", "Replacement"}}}})));
  ProgramFrame frame;
  frame.graphicsFacts.push_back({"featured", 2, "failed", "font-unavailable"});
  state.observe(frame);
  CompositorRenderPlan plan;
  state.append(plan, false);
  ASSERT_EQ(1u, plan.layers.size());
  EXPECT_EQ("Guest", plan.layers[0].overlay.title);
  EXPECT_EQ("failed", row(state).getString("preparation"));
}

TEST(GraphicsInstances, RetriedRequestsDoNotRepeatAndReusedIdsAreRefused) {
  GraphicsInstances state{"test-core"};
  const auto createRequest = request("graphics-instance-create", {
      {"templateId", "compact-solid"}, {"templateVersion", 1}, {"scope", "global"}});
  ASSERT_TRUE(state.apply(createRequest));
  ASSERT_TRUE(state.apply(createRequest));
  EXPECT_EQ(1u, state.snapshot().get("instances")->asArray().size());
  auto changed = createRequest.get("graphics")->asObject();
  changed["scope"] = "scene";
  EXPECT_FALSE(state.apply(Json::Object{{"type", "graphics-instance-create"}, {"graphics", changed}}));
  EXPECT_EQ("request-id-reused", state.snapshot().get("lastResult")->getString("reason"));
  changed["coreEpoch"] = "expired-core";
  EXPECT_FALSE(state.apply(Json::Object{{"type", "graphics-instance-create"}, {"graphics", changed}}));
  EXPECT_EQ("core-epoch-conflict", state.snapshot().get("lastResult")->getString("reason"));
}

TEST(GraphicsInstances, RemovedIdentityCannotAdoptItsPreviousGenerationPreparation) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(create(state));
  ASSERT_TRUE(state.apply(request("graphics-instance-remove")));
  ASSERT_TRUE(create(state));
  EXPECT_EQ(2., row(state).getNumber("revision"));
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", 2}})));
  ready(state, 1);
  CompositorRenderPlan plan;
  state.append(plan, false);
  EXPECT_TRUE(plan.layers.empty());
  ready(state, 2);
  plan = {}; state.append(plan, false);
  ASSERT_EQ(1u, plan.layers.size());
}

TEST(GraphicsInstances, StylePatchPreservesExistingValuesAndRejectsWrongTypes) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(create(state));
  ASSERT_TRUE(state.apply(request("graphics-instance-update", {
      {"target", "cue"}, {"style", Json::Object{{"nameSize", 65}}}})));
  ASSERT_TRUE(state.apply(request("graphics-instance-update", {
      {"expectedRevision", 2}, {"target", "cue"}, {"style", Json::Object{{"titleSize", 36}}}})));
  ready(state, 3);
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", 3}})));
  CompositorRenderPlan plan;
  state.append(plan, false);
  ASSERT_EQ(1u, plan.layers.size());
  EXPECT_EQ(65., plan.layers[0].overlay.appearance.nameSize);
  EXPECT_EQ(36., plan.layers[0].overlay.appearance.titleSize);
  EXPECT_FALSE(state.apply(request("graphics-instance-update", {
      {"expectedRevision", 3}, {"target", "cue"}, {"style", Json::Object{{"nameSize", "huge"}}}})));
  EXPECT_EQ(3., row(state).getNumber("revision"));
}

TEST(GraphicsInstances, EditingCueCannotRetargetAnEarlierPendingProgramShow) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(create(state));
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action", "show"}})));
  ASSERT_TRUE(state.apply(request("graphics-instance-update", {
      {"target", "cue"}, {"fields", Json::Object{{"name", "Private draft"}}}})));
  ready(state, 1);
  ready(state, 2);
  CompositorRenderPlan plan;
  state.append(plan, false);
  EXPECT_TRUE(plan.layers.empty());
  EXPECT_EQ("hidden", row(state).getString("visibility"));
}

TEST(GraphicsInstances, UnsupportedTargetOnProgramTriggerCannotBeIgnored) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(create(state)); ready(state, 1);
  EXPECT_FALSE(state.apply(request("graphics-instance-trigger", {{"action", "show"}, {"target", "preview"}})));
  CompositorRenderPlan plan;
  state.append(plan, false);
  EXPECT_TRUE(plan.layers.empty());
  EXPECT_EQ("invalid-trigger-target", state.snapshot().get("lastResult")->getString("reason"));
}

TEST(GraphicsInstances, MissingRequiredPrimaryTextCannotReplaceAValidProgramRevision) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(create(state)); ready(state, 1);
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action", "show"}})));
  EXPECT_FALSE(state.apply(request("graphics-instance-update", {
      {"target", "program"}, {"fields", Json::Object{{"name", ""}}}})));
  EXPECT_EQ(1., row(state).getNumber("revision"));
  ASSERT_TRUE(state.apply(request("graphics-instance-update", {
      {"target", "cue"}, {"fields", Json::Object{{"name", ""}}}})));
  EXPECT_EQ("failed", row(state).getString("preparation"));
  CompositorRenderPlan plan;
  state.append(plan, false);
  EXPECT_TRUE(plan.graphicsPreparations.empty());
  ASSERT_EQ(1u, plan.layers.size());
  EXPECT_EQ("Guest", plan.layers[0].overlay.title);
}

TEST(GraphicsInstances, NativeAnimationUsesMonotonicTimeAndReversesWithoutAnOpacityJump) {
  double now = 100;
  GraphicsInstances state{"test-core", [&] { return now; }};
  const Json transitions = Json::Object{
      {"in", Json::Object{{"type", "slide"}, {"direction", "left"}, {"durationMs", 1000}, {"easing", "linear"}}},
      {"out", Json::Object{{"type", "fade"}, {"durationMs", 1000}}}};
  ASSERT_TRUE(state.apply(request("graphics-instance-create", {
      {"templateId", "compact-solid"}, {"templateVersion", 1}, {"scope", "global"},
      {"fields", Json::Object{{"name", "Guest"}}}, {"animations", transitions}})));
  ready(state, 1);
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action", "show"}})));
  ProgramFrame eligible; eligible.graphicsFacts.push_back({"featured",1,"composition-eligible",""}); state.observe(eligible);
  now = 600;
  CompositorRenderPlan plan; state.append(plan, false);
  ASSERT_EQ(1u, plan.layers.size());
  EXPECT_EQ(.5f, plan.layers[0].opacity);
  const auto midwayX = plan.layers[0].rect.x;
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action", "hide"}})));
  plan = {}; state.append(plan, false);
  EXPECT_EQ(.5f, plan.layers[0].opacity); EXPECT_EQ(midwayX, plan.layers[0].rect.x);
  EXPECT_EQ("exiting", row(state).getString("visibility"));
  now = 850;
  plan = {}; state.append(plan, false);
  const auto exitX = plan.layers[0].rect.x;
  EXPECT_EQ(.375f, plan.layers[0].opacity);
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action", "show"}})));
  plan = {}; state.append(plan, false);
  EXPECT_EQ(.375f, plan.layers[0].opacity); EXPECT_EQ(exitX, plan.layers[0].rect.x);
  now = 1850; state.observe({});
  plan = {}; state.append(plan, false);
  EXPECT_EQ(1.f, plan.layers[0].opacity);
  EXPECT_EQ(1., row(state).getNumber("revision")); // reversing is not a content edit
}

TEST(GraphicsInstances, RepeatedShowAndContentUpdateDoNotRestartNativeEntrance) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(create(state));
  ASSERT_TRUE(state.apply(request("graphics-instance-update", {{"target", "cue"},
      {"animations", Json::Object{{"in", Json::Object{{"type", "fade"}, {"durationMs", 1000}}}}}})));
  ready(state, 2);
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"expectedRevision", 2}, {"action", "show"}})));
  ProgramFrame eligible; eligible.graphicsFacts.push_back({"featured",2,"composition-eligible",""}); state.observe(eligible);
  now = 400;
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"expectedRevision", 2}, {"action", "show"}})));
  ASSERT_TRUE(state.apply(request("graphics-instance-update", {{"expectedRevision", 2}, {"target", "program"},
      {"fields", Json::Object{{"title", "Updated"}}}})));
  ready(state, 3);
  now = 500;
  CompositorRenderPlan plan; state.append(plan, false);
  EXPECT_EQ(.5f, plan.layers[0].opacity);
  EXPECT_EQ("Updated", plan.layers[0].overlay.org);
  now = 1000; state.observe({});
  plan = {}; state.append(plan, false);
  EXPECT_EQ(1.f, plan.layers[0].opacity);
}

TEST(GraphicsInstances, HideRetiresAtNativeTransitionEndWhileClearCutsImmediately) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(create(state));
  ASSERT_TRUE(state.apply(request("graphics-instance-update", {{"target", "cue"},
      {"animations", Json::Object{{"out", Json::Object{{"type", "fade"}, {"durationMs", 1000}}}}}})));
  ready(state, 2);
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"expectedRevision", 2}, {"action", "show"}})));
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"expectedRevision", 2}, {"action", "hide"}})));
  now = 999; state.observe({});
  EXPECT_EQ("exiting", row(state).getString("visibility"));
  EXPECT_EQ(2., row(state).getNumber("programRevision"));
  now = 1000; state.observe({});
  EXPECT_EQ("hidden", row(state).getString("visibility"));
  EXPECT_EQ(0., row(state).getNumber("programRevision"));
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"expectedRevision", 2}, {"action", "show"}})));
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"expectedRevision", 2}, {"action", "clear"}})));
  CompositorRenderPlan plan; state.append(plan, false);
  EXPECT_TRUE(plan.layers.empty());
  now = 2000; ready(state, 2);
  plan = {}; state.append(plan, false);
  EXPECT_TRUE(plan.layers.empty());
}

TEST(GraphicsInstances, InvalidTransitionCannotMutateTheAcceptedRevision) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(create(state));
  for (const auto& transition : std::vector<Json>{
      Json::Object{{"type", "script"}}, Json::Object{{"type", "fade"}, {"durationMs", 3001}},
      Json::Object{{"type", "fade"}, {"easing", "bounce"}}, Json::Object{{"type", "slide"}, {"direction", "diagonal"}},
      Json::Object{{"type", "fade"}, {"durationMs", -1}}, Json::Object{{"type", "fade"}, {"customCurve", true}}}) {
    EXPECT_FALSE(state.apply(request("graphics-instance-update", {{"target", "cue"},
        {"animations", Json::Object{{"in", transition}}}, {"fields", Json::Object{{"name", "Must not leak"}}}})));
    EXPECT_EQ(1., row(state).getNumber("revision"));
    EXPECT_EQ("Guest", row(state).get("fields")->getString("name"));
  }
}

TEST(GraphicsInstances, ResolutionUpgradePreservesSubjectIdentityWithoutSerializingPixelEpochs) {
  GraphicsInstances state{"test-core"};
  auto frames = sourceFrames();
  state.observeSources({guest()}, 7, frames);
  const auto before = binding(state).stringify();
  ASSERT_TRUE(createBound(state)); ready(state, 1);
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action", "show"}})));
  frames = sourceFrames(1, UINT64_MAX);
  state.observeSources({guest()}, 7, frames);
  EXPECT_EQ(before, binding(state).stringify());
  EXPECT_EQ(1., row(state).getNumber("revision"));
  auto plan = sourcePlan(); state.append(plan, false, frames);
  EXPECT_EQ(2u, plan.layers.size());
}

TEST(GraphicsInstances, RecycledSdkIdRetiresOldLabelBeforeNewVideoAndRequiresExplicitRebinding) {
  GraphicsInstances state{"test-core"};
  auto frames = sourceFrames(); state.observeSources({guest()}, 7, frames);
  const auto oldBinding = binding(state);
  ASSERT_TRUE(createBound(state)); ready(state, 1);
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action", "show"}})));
  frames = sourceFrames(2); state.observeSources({guest(2)}, 7, frames);
  EXPECT_EQ("hidden", row(state).getString("visibility"));
  EXPECT_EQ("source-identity-changed", row(state).getString("bindingState"));
  ready(state, 1);
  auto plan = sourcePlan(); state.append(plan, false, frames);
  EXPECT_EQ(1u, plan.layers.size());
  EXPECT_FALSE(state.apply(request("graphics-instance-trigger", {{"action", "show"}})));
  EXPECT_FALSE(state.apply(request("graphics-instance-update", {{"target", "cue"}, {"binding", oldBinding}})));
  ASSERT_TRUE(state.apply(request("graphics-instance-update", {{"target", "cue"}, {"binding", binding(state)},
      {"fields", Json::Object{{"name", "Replacement"}}}})));
  ready(state, 2);
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", 2}})));
  plan = sourcePlan(); state.append(plan, false, frames);
  ASSERT_EQ(2u, plan.layers.size());
  EXPECT_EQ("Replacement", plan.layers.back().overlay.title);
  EXPECT_EQ("", plan.layers.back().overlay.org);
}

TEST(GraphicsInstances, MetadataRefreshCannotChangeSourceOwnedOverridesOrTriggerNewRevision) {
  GraphicsInstances state{"test-core"};
  const auto frames = sourceFrames(); state.observeSources({guest()}, 7, frames);
  ASSERT_TRUE(createBound(state)); ready(state, 1);
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action", "show"}})));
  auto participant = guest(); participant.displayName = "guest";
  state.observeSources({participant}, 7, frames);
  EXPECT_EQ("Guest", row(state).get("fields")->getString("name"));
  EXPECT_EQ("", row(state).get("fields")->getString("title"));
  EXPECT_EQ(1., row(state).getNumber("revision"));
  EXPECT_EQ("bound", row(state).getString("bindingState"));
}

TEST(GraphicsInstances, MetadataOrAmbiguousFramesCannotStandInForTheComposedSubject) {
  GraphicsInstances state{"test-core"};
  auto frames = sourceFrames(); state.observeSources({guest()}, 7, frames);
  ASSERT_TRUE(createBound(state)); ready(state, 1);
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action", "show"}})));
  auto metadata = frames; metadata[0].pixels.reset();
  auto plan = sourcePlan(); state.append(plan, false, metadata);
  EXPECT_EQ(1u, plan.layers.size());
  frames.push_back(sourceFrames(2)[0]);
  plan = sourcePlan(); state.append(plan, false, frames);
  EXPECT_EQ(1u, plan.layers.size());
  plan = sourcePlan(); plan.layers.front().participantId = "99";
  state.append(plan, false, sourceFrames());
  EXPECT_EQ(1u, plan.layers.size()); // the route label alone is not its displayed participant
}

TEST(GraphicsInstances, SessionReplacementCancelsPendingRevealAndDoesNotReuseTheOldIdentity) {
  GraphicsInstances state{"test-core"};
  const auto frames = sourceFrames(); state.observeSources({guest()}, 7, frames);
  const auto oldBinding = binding(state).stringify();
  ASSERT_TRUE(createBound(state));
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action", "show"}})));
  state.observeSources({guest()}, 8, frames);
  EXPECT_NE(oldBinding, binding(state).stringify());
  ready(state, 1);
  auto plan = sourcePlan(); state.append(plan, false, frames);
  EXPECT_EQ(1u, plan.layers.size());
  EXPECT_FALSE(row(state).get("showPending")->asBool());
}

TEST(GraphicsInstances, NakedOrUnknownSourceBindingIsRejectedWithoutMutation) {
  GraphicsInstances state{"test-core"};
  const auto frames = sourceFrames(); state.observeSources({guest()}, 7, frames);
  EXPECT_FALSE(state.apply(request("graphics-instance-create", {{"scope", "global"}, {"templateId", "compact-solid"},
      {"templateVersion", 1}, {"sourceId", "zoom:44"}})));
  auto unknown = binding(state).asObject(); unknown["processEpoch"] = "retired-helper";
  EXPECT_FALSE(state.apply(request("graphics-instance-create", {{"scope", "global"}, {"templateId", "compact-solid"},
      {"templateVersion", 1}, {"binding", unknown}})));
  EXPECT_TRUE(state.snapshot().get("instances")->asArray().empty());
  ASSERT_TRUE(createBound(state));
  unknown = binding(state).asObject(); unknown["unknownProperty"] = true;
  EXPECT_FALSE(state.apply(request("graphics-instance-update", {{"target", "cue"}, {"binding", unknown}})));
  EXPECT_EQ(1., row(state).getNumber("revision"));
  ASSERT_TRUE(state.apply(request("graphics-instance-update", {{"target", "cue"}, {"binding", Json{}}})));
  EXPECT_EQ("unbound", row(state).getString("bindingState"));
}

TEST(GraphicsSourceCatalog, StableRosterHasNoNewPublicationAndLegacyOrUnconfiguredSourcesStayUnqualified) {
  corevideo::graphics::GraphicsSourceCatalog catalog{"test-core"};
  const auto frames = sourceFrames();
  EXPECT_TRUE(catalog.observeSources({guest()}, 7, frames));
  EXPECT_FALSE(catalog.observeSources({guest()}, 7, frames));
  EXPECT_TRUE(catalog.observeSources({guest(0)}, 7, frames));
  EXPECT_TRUE(catalog.rows().asArray().empty());
  EXPECT_FALSE(catalog.observeSources({guest(0)}, 7, frames));
  EXPECT_EQ("unqualified-source-identity", catalog.status());
  EXPECT_TRUE(catalog.observeSources({guest()}, 7, {}));
  EXPECT_TRUE(catalog.rows().asArray().empty());
}

TEST(GraphicsInstances, ReadyWithoutAResourceCannotRevealAndAcceptedProgramKeepsItsResourceAcrossDraftEdits) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(create(state));
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action", "show"}})));
  ProgramFrame missing; missing.graphicsFacts.push_back({"featured", 1, "ready", ""});
  state.observe(missing);
  EXPECT_EQ("failed", row(state).getString("preparation"));
  CompositorRenderPlan plan; state.append(plan, false);
  EXPECT_TRUE(plan.layers.empty());
  ready(state, 1);
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action", "show"}})));
  plan = {}; state.append(plan, false);
  const auto resource = plan.layers.front().graphicsPreparedResource;
  ASSERT_NE(resource, nullptr);
  ASSERT_TRUE(state.apply(request("graphics-instance-update", {{"target", "cue"}, {"fields", Json::Object{{"name", "Private edit"}}}})));
  plan = {}; state.append(plan, false);
  EXPECT_EQ(resource, plan.layers.front().graphicsPreparedResource);
  EXPECT_EQ("Guest", plan.layers.front().overlay.title);
  EXPECT_TRUE(row(state).get("preparedResource")->isNull());
  EXPECT_TRUE(row(state).get("programResource")->isObject());
}

TEST(GraphicsInstances, AResourceForDifferentContentCannotSatisfyReadinessOrReplaceAcceptedProgram) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(create(state)); ready(state, 1);
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action", "show"}})));
  CompositorRenderPlan original; state.append(original, false);
  const auto accepted = original.layers.front().graphicsPreparedResource;
  ASSERT_TRUE(state.apply(request("graphics-instance-update", {{"target", "program"},
      {"fields", Json::Object{{"name", "New content"}}}})));
  auto mismatched = std::make_shared<corevideo::graphics::GraphicsPreparedResource>();
  mismatched->backend = corevideo::graphics::GraphicsPreparedResource::Backend::D3D11;
  mismatched->deviceIdentity = 1; mismatched->width = 192; mismatched->height = 64;
  mismatched->native = std::make_shared<int>(1); mismatched->hasContentHash = true;
  ProgramFrame frame;
  frame.graphicsFacts.push_back({"featured", 2, "ready", "", mismatched}); state.observe(frame);
  EXPECT_EQ("failed", row(state).getString("preparation"));
  EXPECT_EQ(1., row(state).getNumber("programRevision"));
  // Even a late readiness fact naming Program's revision cannot replace its
  // resource if it carries unrelated content.
  frame.graphicsFacts.clear(); frame.graphicsFacts.push_back({"featured", 1, "ready", "", mismatched});
  state.observe(frame);
  CompositorRenderPlan current; state.append(current, false);
  ASSERT_EQ(1u, current.layers.size());
  EXPECT_TRUE(accepted == current.layers.front().graphicsPreparedResource);
}

TEST(GraphicsInstances, PrivateEditsDoNotReplaceAcceptedCueAndShowFromCueNamesItsExactRevision) {
  GraphicsInstances state{"test-core"}; ASSERT_TRUE(create(state)); ready(state, 1);
  ASSERT_TRUE(state.apply(request("graphics-instance-cue")));
  ASSERT_TRUE(state.apply(request("graphics-instance-update", {{"target", "cue"},
      {"fields", Json::Object{{"name", "Private edit"}, {"title", ""}}}})));
  ready(state, 2);
  CompositorRenderPlan preview; state.append(preview, true);
  ASSERT_EQ(1u, preview.layers.size()); EXPECT_EQ("Guest", preview.layers.front().overlay.title);
  EXPECT_EQ(1., row(state).getNumber("cueRevision")); EXPECT_EQ(2., row(state).getNumber("revision"));
  EXPECT_EQ("Private edit", row(state).get("fields")->getString("name"));
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"target", "cue"}, {"action", "show"}})));
  EXPECT_EQ(1., row(state).getNumber("programRevision"));
  EXPECT_EQ("Guest", row(state).get("programFields")->getString("name"));
  EXPECT_FALSE(state.apply(request("graphics-instance-trigger", {{"target", "cue"}, {"action", "show"}, {"expectedRevision", 2}})));
  ASSERT_TRUE(state.apply(request("graphics-instance-cue", {{"expectedRevision", 2}})));
  EXPECT_EQ(2., row(state).getNumber("cueRevision"));
  EXPECT_EQ(1., row(state).getNumber("programRevision"));
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"target", "cue"}, {"action", "show"}, {"expectedRevision", 2}})));
  EXPECT_EQ("", row(state).get("programFields")->getString("title"));
}

TEST(GraphicsInstances, PendingCueRetainsItsExplicitRevisionAcrossNewPrivateEdits) {
  GraphicsInstances state{"test-core"}; ASSERT_TRUE(create(state));
  ASSERT_TRUE(state.apply(request("graphics-instance-cue")));
  ASSERT_TRUE(state.apply(request("graphics-instance-update", {{"target", "cue"},
      {"fields", Json::Object{{"name", "Later private edit"}}}})));
  CompositorRenderPlan program; state.append(program, false);
  ASSERT_EQ(2u, program.graphicsPreparations.size());
  EXPECT_NE(program.graphicsPreparations[0].layerId, program.graphicsPreparations[1].layerId);
  ready(state, 2);
  EXPECT_EQ(0., row(state).getNumber("cueRevision"));
  EXPECT_TRUE(row(state).get("cuePending")->asBool());
  EXPECT_FALSE(state.apply(request("graphics-instance-trigger", {{"target", "cue"}, {"action", "show"}})));
  ready(state, 1);
  EXPECT_EQ(1., row(state).getNumber("cueRevision"));
  EXPECT_EQ(2., row(state).getNumber("revision"));
  EXPECT_FALSE(row(state).get("cuePending")->asBool());
  EXPECT_EQ("Guest", row(state).get("cueFields")->getString("name"));
}

TEST(GraphicsInstances, FailedCueReplacementKeepsAcceptedCueAndLateReadinessCannotRecueIt) {
  GraphicsInstances state{"test-core"}; ASSERT_TRUE(create(state)); ready(state, 1);
  ASSERT_TRUE(state.apply(request("graphics-instance-cue")));
  ASSERT_TRUE(state.apply(request("graphics-instance-update", {{"target", "cue"},
      {"fields", Json::Object{{"name", "Replacement"}}}})));
  ASSERT_TRUE(state.apply(request("graphics-instance-cue", {{"expectedRevision", 2}})));
  ProgramFrame failed; failed.graphicsFacts.push_back({"featured", 2, "failed", "font-unavailable"});
  state.observe(failed);
  EXPECT_EQ(1., row(state).getNumber("cueRevision"));
  EXPECT_EQ(2., row(state).getNumber("cueRequestedRevision"));
  EXPECT_EQ("failed", row(state).getString("cuePreparation"));
  EXPECT_FALSE(row(state).get("cuePending")->asBool());
  ready(state, 2);
  EXPECT_EQ(1., row(state).getNumber("cueRevision")); // completion is not another Cue action
  CompositorRenderPlan preview; state.append(preview, true);
  ASSERT_EQ(1u, preview.layers.size()); EXPECT_EQ("Guest", preview.layers.front().overlay.title);
  ASSERT_TRUE(state.apply(request("graphics-instance-cue", {{"expectedRevision", 2}})));
  EXPECT_EQ(2., row(state).getNumber("cueRevision"));
}

TEST(GraphicsInstances, SubjectReplacementInvalidatesAcceptedCueWithoutAReplay) {
  GraphicsInstances state{"test-core"}; auto frames = sourceFrames();
  state.observeSources({guest()}, 7, frames);
  ASSERT_TRUE(createBound(state)); ready(state, 1);
  ASSERT_TRUE(state.apply(request("graphics-instance-cue")));
  EXPECT_EQ(1., row(state).getNumber("cueRevision"));
  state.observeSources({guest(2)}, 7, sourceFrames(2));
  EXPECT_EQ(0., row(state).getNumber("cueRevision"));
  EXPECT_EQ("source-identity-changed", row(state).getString("cueWarning"));
  ready(state, 1);
  EXPECT_EQ(0., row(state).getNumber("cueRevision"));
  EXPECT_FALSE(state.apply(request("graphics-instance-trigger", {{"target", "cue"}, {"action", "show"}})));
}

TEST(GraphicsInstances, RetiringAnOldSubjectCannotCancelAnExplicitPendingCueForAnotherValidSubject) {
  GraphicsInstances state{"test-core"};
  auto other = guest(); other.id = 55;
  auto otherFrame = sourceFrames().front(); otherFrame.participantId = "55";
  auto frames = sourceFrames(); frames.push_back(otherFrame);
  state.observeSources({guest(), other}, 7, frames);
  ASSERT_TRUE(createBound(state)); ready(state, 1);
  ASSERT_TRUE(state.apply(request("graphics-instance-cue")));
  const auto nextBinding = *state.snapshot().get("sources")->asArray()[1].get("identity");
  ASSERT_TRUE(state.apply(request("graphics-instance-update", {{"target", "cue"}, {"binding", nextBinding},
      {"fields", Json::Object{{"name", "Other guest"}}}})));
  ASSERT_TRUE(state.apply(request("graphics-instance-cue", {{"expectedRevision", 2}})));
  frames = sourceFrames(2); frames.push_back(otherFrame);
  state.observeSources({guest(2), other}, 7, frames);
  EXPECT_EQ(0., row(state).getNumber("cueRevision"));
  EXPECT_TRUE(row(state).get("cuePending")->asBool());
  EXPECT_EQ("preparing", row(state).getString("cuePreparation"));
  ready(state, 2);
  EXPECT_EQ(2., row(state).getNumber("cueRevision"));
  EXPECT_EQ("zoom:55", row(state).get("cueBinding")->getString("sourceId"));
}

TEST(GraphicsInstances, DeclarativeDefinitionIsPinnedAndCannotAcceptUnconsumedStyleProperties) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(state.apply(request("graphics-instance-create", {{"templateId", "corporate-lower-third"}, {"templateVersion", 1},
      {"scope", "global"}, {"fields", Json::Object{{"name", "Guest"}, {"title", ""}}}})));
  ASSERT_EQ(9u, state.snapshot().get("templates")->asArray().size());
  EXPECT_EQ(64u, state.snapshot().get("templates")->asArray()[3].getString("manifestHash").size());
  EXPECT_EQ("slide", row(state).get("animations")->get("in")->getString("type"));
  EXPECT_EQ(400., row(state).get("animations")->get("in")->getNumber("durationMs"));
  EXPECT_FALSE(state.apply(request("graphics-instance-update", {{"target", "cue"}, {"style", Json::Object{{"width", .7}}}})));
  EXPECT_EQ(1., row(state).getNumber("revision"));
  ASSERT_TRUE(state.apply(request("graphics-instance-cue")));
  CompositorRenderPlan plan; plan.width = 320; plan.height = 180; state.append(plan, false);
  ASSERT_EQ(1u, plan.graphicsPreparations.size());
  EXPECT_TRUE(plan.graphicsPreparations.front().overlay.graphicsTemplate != nullptr);
  EXPECT_TRUE(std::abs(plan.graphicsPreparations.front().rect.width - 1050. / 1920) < .0001);
  EXPECT_TRUE(std::abs(plan.graphicsPreparations.front().rect.height - 176. / 1080) < .0001);
}

TEST(GraphicsInstances, OperationResultPinsAcceptedRevisionAndScopePassesKeepCaptionsDownstream) {
  GraphicsInstances state{"test-core"}; ASSERT_TRUE(create(state));
  EXPECT_EQ(1,state.snapshot().get("lastResult")->getNumber("currentRevision"));
  EXPECT_EQ("featured",state.snapshot().get("lastResult")->getString("instanceId"));
  ready(state,1); ASSERT_TRUE(state.apply(request("graphics-instance-trigger",{{"action","show"}})));
  CompositorRenderPlan plan; corevideo::modules::CompositorRenderPlanLayer video,caption;
  video.order=100000; video.layerId="take-in:video";
  caption.hasOverlayContent=true; caption.overlay.isCaption=true; caption.layerId="caption";
  plan.layers={caption,video};
  state.append(plan,false,{},GraphicsInstances::ScopePass::Scene);
  EXPECT_EQ(2u,plan.layers.size()); EXPECT_TRUE(plan.graphicsPreparations.empty());
  state.append(plan,false,{},GraphicsInstances::ScopePass::Global);
  std::stable_sort(plan.layers.begin(),plan.layers.end(),[](const auto& a,const auto& b){return a.order<b.order;});
  ASSERT_EQ(3u,plan.layers.size()); EXPECT_EQ("take-in:video",plan.layers[0].layerId);
  EXPECT_EQ("graphics:featured",plan.layers[1].layerId); EXPECT_EQ("caption",plan.layers[2].layerId);
  EXPECT_EQ(100000,plan.layers[0].order); EXPECT_EQ(100001,plan.layers[1].order); EXPECT_EQ(100002,plan.layers[2].order);
}

// #1719: a prepared, unbound Show starts its entrance at once, like a Hide's exit: the next plan carries it
// drawable, so its first frame is the next composition and never a composition-eligible round trip later.
TEST(GraphicsInstances, APreparedUnboundShowStartsItsEntranceAtOnce) {
  double now=0; GraphicsInstances state{"test-core",[&]{return now;}};
  ASSERT_TRUE(state.apply(request("graphics-instance-create",{{"templateId","centered-title"},{"templateVersion",1},{"scope","scene"},{"sceneId","interview"}})));
  ready(state,1); ASSERT_TRUE(state.apply(request("graphics-instance-trigger",{{"action","show"}})));
  EXPECT_EQ("entering",row(state).getString("visibility")); EXPECT_EQ(1,row(state).getNumber("entrances"));
  now+=125; CompositorRenderPlan plan; plan.sceneId="interview"; state.append(plan,false); ASSERT_EQ(1u,plan.layers.size());
  EXPECT_FALSE(plan.layers[0].graphicsAwaitingEntrance);
  EXPECT_TRUE(plan.layers[0].opacity>0 && plan.layers[0].opacity<1);
}
// A bound subject is drawn only after its picture, so its entrance still waits for the compositor.
TEST(GraphicsInstances, EntranceWaitsForEligibleCompositionAndReportsLatestDrawSeparately) {
  double now=0; GraphicsInstances state{"test-core",[&]{return now;}};
  const auto frames=sourceFrames(); state.observeSources({guest()},7,frames);
  ASSERT_TRUE(state.apply(request("graphics-instance-create",{{"templateId","compact-solid"},{"templateVersion",1},{"scope","global"},
      {"binding",binding(state)},{"fields",Json::Object{{"name","Guest"},{"title",""}}},
      {"animations",Json::Object{{"in",Json::Object{{"type","fade"},{"durationMs",250}}}}}})));
  ready(state,1); ASSERT_TRUE(state.apply(request("graphics-instance-trigger",{{"action","show"}})));
  now=60000; state.observe({}); EXPECT_EQ("awaiting-composition",row(state).getString("visibility"));
  EXPECT_EQ(0,row(state).getNumber("entrances"));
  const auto graphic=[](const CompositorRenderPlan& plan) {
    return std::find_if(plan.layers.begin(),plan.layers.end(),[](const auto& layer){return layer.graphicsInstanceId=="featured";});
  };
  auto plan=sourcePlan(); state.append(plan,false,frames); ASSERT_NE(plan.layers.end(),graphic(plan));
  EXPECT_TRUE(graphic(plan)->graphicsAwaitingEntrance);
  ProgramFrame eligible; eligible.frameNumber=10; eligible.graphicsFacts.push_back({"featured",1,"composition-eligible",""}); state.observe(eligible);
  EXPECT_EQ("entering",row(state).getString("visibility")); EXPECT_FALSE(row(state).get("currentlyComposed")->asBool());
  now+=125; plan=sourcePlan(); state.append(plan,false,frames); ASSERT_NE(plan.layers.end(),graphic(plan));
  EXPECT_FALSE(graphic(plan)->graphicsAwaitingEntrance);
  EXPECT_TRUE(graphic(plan)->opacity>0 && graphic(plan)->opacity<1);
  ProgramFrame drawn; drawn.frameNumber=11; drawn.graphicsFacts.push_back({"featured",1,"draw-submitted",""}); state.observe(drawn);
  EXPECT_TRUE(row(state).get("currentlyComposed")->asBool()); EXPECT_EQ(11,row(state).getNumber("firstDrawSubmittedFrame"));
  drawn.frameNumber=12; drawn.graphicsFacts.clear(); state.observe(drawn); EXPECT_FALSE(row(state).get("currentlyComposed")->asBool());
  EXPECT_EQ(11,row(state).getNumber("firstDrawSubmittedFrame"));
}
// W6 fix round 2: "entrances" counts every entrance that starts on Program and nothing else, so the acceptance probe can prove an
// Update replays no entrance from any later snapshot: a Show counts one, a Program Update counts none, Hide then Show counts one more.
TEST(GraphicsInstances, EntranceCounterCountsEntrancesNotProgramUpdates) {
  double now=0; GraphicsInstances state{"test-core",[&]{return now;}};
  ASSERT_TRUE(state.apply(request("graphics-instance-create",{{"templateId","centered-title"},{"templateVersion",1},{"scope","global"}})));
  ready(state,1); EXPECT_EQ(0,row(state).getNumber("entrances"));
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger",{{"action","show"}})));
  EXPECT_EQ(1,row(state).getNumber("entrances"));  // prepared and unbound: it enters at once (#1719)
  ProgramFrame frame; frame.frameNumber=10; frame.graphicsFacts.push_back({"featured",1,"composition-eligible",""});
  frame.graphicsFacts.push_back({"featured",1,"draw-submitted",""}); state.observe(frame);
  EXPECT_EQ(1,row(state).getNumber("entrances"));
  now+=1000; state.observe({}); EXPECT_EQ("on-air",row(state).getString("visibility"));
  ASSERT_TRUE(state.apply(request("graphics-instance-update",{{"expectedRevision",1},{"target","program"},{"fields",Json::Object{{"heading","Typo fixed"}}}})));
  ready(state,2);
  ProgramFrame drawn; drawn.frameNumber=11; drawn.graphicsFacts.push_back({"featured",2,"draw-submitted",""}); state.observe(drawn);
  now+=1000; state.observe({});
  EXPECT_EQ(2,row(state).getNumber("programRevision"));
  EXPECT_EQ(1,row(state).getNumber("entrances")) << "a Program Update must not start an entrance";
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger",{{"action","hide"},{"expectedRevision",2}})));
  now+=2000; state.observe({});
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger",{{"action","show"},{"expectedRevision",2}})));
  ProgramFrame again; again.frameNumber=20; again.graphicsFacts.push_back({"featured",2,"composition-eligible",""});
  again.graphicsFacts.push_back({"featured",2,"draw-submitted",""}); state.observe(again);
  EXPECT_EQ(2,row(state).getNumber("entrances")) << "Hide then Show replays the entrance once";
}
TEST(GraphicsInstances, PlacementIsAnExplicitAtomicTransformWithBoundsAndLegacyReset) {
  GraphicsInstances state{"test-core"}; ASSERT_TRUE(create(state)); ready(state,1);
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger",{{"action","show"}})));
  const Json placement=Json::Object{{"anchor","center"},{"x",120},{"y",-60},{"scale",.5}};
  ASSERT_TRUE(state.apply(request("graphics-instance-update",{{"target","program"},{"placement",placement}}))); ready(state,2);
  CompositorRenderPlan plan; state.append(plan,false); ASSERT_EQ(1u,plan.layers.size());
  EXPECT_NEAR((1-plan.layers[0].rect.width)*.5+120./1920,plan.layers[0].rect.x,.00001);
  auto bad=placement.asObject(); bad["scale"]=0;
  EXPECT_FALSE(state.apply(request("graphics-instance-update",{{"expectedRevision",2},{"target","program"},{"placement",bad}})));
  EXPECT_EQ(2,row(state).getNumber("revision"));
  ASSERT_TRUE(state.apply(request("graphics-instance-update",{{"expectedRevision",2},{"target","cue"},{"placement",Json{}}})));
  EXPECT_TRUE(row(state).get("placement")->isNull());
}

TEST(GraphicsClock, CountdownUsesMonotonicAnchorsAndRestoreStaysPaused) {
  corevideo::graphics::GraphicsClock clock; corevideo::graphics::GraphicsClockConfig config;
  config.mode="countdown"; config.durationSeconds=60; config.restoreRemainingSeconds=12.5;
  clock.control("configure",1000,&config);
  EXPECT_EQ("00:00:13",clock.sample(999999,0).getString("text")); EXPECT_EQ("paused",clock.sample(999999,0).getString("state"));
  clock.control("resume",1000); EXPECT_EQ("00:00:12",clock.sample(1500,999999999).getString("text"));
  clock.control("pause",2500); EXPECT_EQ("00:00:11",clock.sample(999999,-999999999).getString("text"));
  clock.control("resume",3000); EXPECT_EQ("finished",clock.sample(14000,0).getString("state"));
  EXPECT_EQ("hold-zero",clock.sample(14000,0).getString("finishAction"));
  clock.control("start",15000); EXPECT_EQ("finished",clock.sample(15000,0).getString("state"));
  clock.control("reset",16000); EXPECT_EQ("00:01:00",clock.sample(16000,0).getString("text")); EXPECT_EQ("paused",clock.sample(16000,0).getString("state"));
}
TEST(GraphicsClock, WallClockTimezoneAndFormatAreExplicitAndConfigurationIsStrict) {
  corevideo::graphics::GraphicsClock clock; corevideo::graphics::GraphicsClockConfig config;
  config.zone="utc"; clock.control("configure",0,&config); EXPECT_EQ("00:00:00",clock.sample(123,0).getString("text"));
  config.zone="fixed"; config.offsetMinutes=330; config.format="hm"; clock.control("configure",0,&config);
  EXPECT_EQ("05:30",clock.sample(99999,0).getString("text"));
  auto bad=config.json().asObject(); bad["offsetMinutes"]=841;
  EXPECT_FALSE(corevideo::graphics::GraphicsClockConfig::read(bad,config));
  bad=config.json().asObject(); bad.erase("mode"); bad["restoreRemainingSeconds"]=2;
  EXPECT_FALSE(corevideo::graphics::GraphicsClockConfig::read(bad,config));
}
TEST(GraphicsInstances, ClockControlIsQualifiedAndDoesNotRevealOrDriftLogicalRevision) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(state.apply(request("graphics-instance-create",{{"templateId","clock-panel"},{"templateVersion",1},{"scope","global"}})));
  corevideo::graphics::GraphicsClockConfig config; config.mode="countdown"; config.durationSeconds=3;
  const auto control=[&](const Json::Object& fields) {
    const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    do {
      if(state.apply(request("graphics-clock-control",fields))) return true;
      if(state.snapshot().get("lastResult")->getString("reason")!="clock-controller-busy") return false;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while(std::chrono::steady_clock::now()<until);
    return false;
  };
  ASSERT_TRUE(control({{"action","configure"},{"configuration",config.json()},{"expectedClockRevision",1}}));
  const auto wait=[&](const std::string& expected) {
    const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    do { state.observe({}); const auto* clock=row(state).get("clock"); if(clock && clock->getString("state")==expected) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while(std::chrono::steady_clock::now()<until); return false;
  };
  ASSERT_TRUE(wait("paused")); EXPECT_EQ("00:00:03",row(state).get("fields")->getString("time"));
  EXPECT_EQ(2,row(state).getNumber("clockConfigurationRevision"));
  // #969: a stale revision must be rejected for ITS reason; control() rides out the
  // controller's deliberate try_lock backpressure so "busy" cannot masquerade as it.
  EXPECT_FALSE(control({{"action","configure"},{"configuration",config.json()},{"expectedClockRevision",1}}));
  EXPECT_EQ("clock-configuration-conflict",state.snapshot().get("lastResult")->getString("reason"));
  ASSERT_TRUE(control({{"action","start"}})); ASSERT_TRUE(wait("running"));
  EXPECT_EQ(1,row(state).getNumber("revision")); EXPECT_EQ(0,row(state).getNumber("programRevision"));
  ASSERT_TRUE(control({{"action","configure"},{"configuration",config.json()},{"expectedClockRevision",2}}));
  EXPECT_EQ("unchanged",state.snapshot().get("lastResult")->getString("reason"));
  EXPECT_EQ(2,row(state).getNumber("clockConfigurationRevision")); ASSERT_TRUE(wait("running"));
  ASSERT_TRUE(control({{"action","pause"}})); ASSERT_TRUE(wait("paused"));
  EXPECT_FALSE(state.apply(request("graphics-instance-update",{{"target","cue"},{"fields",Json::Object{{"time","FAKE"}}}})));
  EXPECT_EQ("clock-time-controlled",state.snapshot().get("lastResult")->getString("reason"));
}

TEST(GraphicsClockController, FirstPublicationSurvivesConstructionAndWorkerRetirement) {
  for(int iteration=0;iteration<64;++iteration) {
    std::shared_ptr<const Json> publication;
    {
      corevideo::graphics::GraphicsClockController controller;
      const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(1);
      do {
        publication=controller.sample();
        if(publication) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      } while(std::chrono::steady_clock::now()<until);
      ASSERT_NE(nullptr,publication);
    }
    EXPECT_EQ("wall",publication->getString("state"));
    EXPECT_FALSE(publication->getString("text").empty());
  }
}

TEST(GraphicsInstances, EmptyAndOtherScopePassesPreserveAuthoredOrderExactly) {
  GraphicsInstances state{"test-core"}; CompositorRenderPlan plan;
  corevideo::modules::CompositorRenderPlanLayer first,second;
  first.layerId="first"; first.order=91; second.layerId="second"; second.order=-5;
  plan.layers={first,second}; state.append(plan,false);
  EXPECT_EQ(91,plan.layers[0].order); EXPECT_EQ(-5,plan.layers[1].order);
  ASSERT_TRUE(create(state)); ready(state,1); ASSERT_TRUE(state.apply(request("graphics-instance-trigger",{{"action","show"}})));
  state.append(plan,false,{},GraphicsInstances::ScopePass::Scene);
  ASSERT_EQ(2u,plan.layers.size()); EXPECT_EQ(91,plan.layers[0].order); EXPECT_EQ(-5,plan.layers[1].order);
}

TEST(GraphicsInstances, AuthoringGeometryUsesNativeFlowAndPublishesNoAcceptedInstance) {
  GraphicsInstances state{"test-core"};
  auto input=Json::Object{{"templateId","corporate-lower-third"},{"templateVersion",1},{"fields",Json::Object{{"name","Ada"},{"title",""}}}};
  ASSERT_TRUE(state.authoringPreview(input));
  const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
  while((!state.snapshot().get("authoring") || state.snapshot().get("authoring")->isNull()) && std::chrono::steady_clock::now()<until) {state.observe({});std::this_thread::sleep_for(std::chrono::milliseconds(1));}
  const auto* authoring=state.snapshot().get("authoring");ASSERT_TRUE(authoring);EXPECT_EQ("validated",authoring->getString("state"));
  const auto* layout=authoring->get("layout");ASSERT_TRUE(layout);EXPECT_EQ(1050,layout->getNumber("width"));
  const auto& nodes=layout->get("nodes")->asArray();ASSERT_EQ(4u,nodes.size());
  const auto name=std::find_if(nodes.begin(),nodes.end(),[](const auto& n){return n.getString("id")=="name-text";});
  const auto title=std::find_if(nodes.begin(),nodes.end(),[](const auto& n){return n.getString("id")=="title-text";});
  ASSERT_NE(nodes.end(),name);ASSERT_NE(nodes.end(),title);EXPECT_EQ("text-stack",name->getString("parent"));EXPECT_EQ(24,name->getNumber("x"));EXPECT_EQ(20,name->getNumber("y"));
  EXPECT_EQ(90,title->getNumber("y"));EXPECT_FALSE(title->get("visible")->asBool());
  EXPECT_TRUE(state.snapshot().get("instances")->asArray().empty());EXPECT_FALSE(state.hasCue());
}

TEST(GraphicsInstances, NewTemplateVersionAdoptsOnlyOnExplicitPreparedUpdateAndReusesVerifiedBuiltinAssets) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(state.apply(request("graphics-instance-create",{{"templateId","logo-accent"},{"templateVersion",1},{"scope","global"},{"animations",Json::Object{{"in",Json::Object{{"type","none"}}}}}})));
  ready(state,1);ASSERT_TRUE(state.apply(request("graphics-instance-trigger",{{"action","show"}})));
  auto publication=std::find_if(corevideo::graphics::GraphicsTemplate::curated().begin(),corevideo::graphics::GraphicsTemplate::curated().end(),[](const auto& d){return d->id()=="logo-accent";});
  ASSERT_NE(corevideo::graphics::GraphicsTemplate::curated().end(),publication);
  auto document=(*publication)->document().asObject();document["templateVersion"]=2;
  ASSERT_TRUE(graphicsTest::applyRetryingBusy(state,[&]{return request("graphics-template-install",{{"manifest",Json(document).stringify()}});}));
  const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);bool installed=false;
  do {state.observe({});for(const auto& item:state.snapshot().get("templates")->asArray()) if(item.getString("templateId")=="logo-accent" && item.getNumber("templateVersion")==2) installed=true;
    if(!installed) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  } while(!installed && std::chrono::steady_clock::now()<until);
  ASSERT_TRUE(installed);EXPECT_EQ(1,row(state).getNumber("programTemplateVersion"));EXPECT_EQ(1,row(state).getNumber("templateVersion"));
  ASSERT_TRUE(state.apply(request("graphics-instance-update",{{"target","program"},{"templateVersion",2}})));
  EXPECT_EQ(1,row(state).getNumber("programTemplateVersion"));EXPECT_EQ(2,row(state).getNumber("templateVersion"));
  ready(state,2);EXPECT_EQ(2,row(state).getNumber("programTemplateVersion"));
}

TEST(GraphicsInstances, PrivatePreviewAndProgramShareTheDefaultsOfEveryExistingLook) {
  for(const auto* preset:{"compact-solid","minimal-accent","broadcast"}) {
    GraphicsInstances state{"test-core"};const Json fields=Json::Object{{"name","Ada"},{"title",""}};
    ASSERT_TRUE(state.apply(request("graphics-instance-create",{{"templateId",preset},{"templateVersion",1},{"scope","global"},{"fields",fields}})));
    ready(state,1);ASSERT_TRUE(state.apply(request("graphics-instance-trigger",{{"action","show"}})));
    CompositorRenderPlan plan;state.append(plan,false);ASSERT_EQ(1u,plan.layers.size());
    const auto preview=state.authoringPreview(Json::Object{{"templateId",preset},{"templateVersion",1},{"fields",fields}});ASSERT_TRUE(preview);
    EXPECT_EQ(plan.layers[0].overlay.graphicsContentHash,preview->graphicsContentHash);ASSERT_TRUE(preview->graphicsAuthoringRect);
    EXPECT_EQ(plan.layers[0].rect.width,preview->graphicsAuthoringRect->width);EXPECT_EQ(plan.layers[0].rect.height,preview->graphicsAuthoringRect->height);
  }
}

TEST(GraphicsInstances, AutomaticRequestsRequireNativeSubjectDrawAndClearCancelsPendingReveal) {
  double now=0;GraphicsInstances state{"test-core",[&]{return now;}};ASSERT_TRUE(create(state));
  state.observeSources({guest()},7,sourceFrames());
  Json config=Json::Object{{"rules",Json::Array{Json::Object{{"id","intro"},{"instanceId","featured"},{"dwellMs",0}}}}};
  ASSERT_TRUE(state.apply(request("graphics-automation-configure",{{"configuration",config},{"expectedAutomationRevision",1}})));
  ASSERT_TRUE(state.apply(request("graphics-automation-control",{{"action","set-mode"},{"mode","automatic"}})));
  ASSERT_TRUE(state.apply(armRequest(state)));
  CompositorRenderPlan plan=sourcePlan();state.append(plan,false,sourceFrames());EXPECT_TRUE(plan.observeGraphicsSubjects);
  ProgramFrame frame;frame.frameNumber=1;frame.gpuComposed=true;state.observe(frame);EXPECT_FALSE(row(state).get("showPending")->asBool());
  frame.graphicsFacts.push_back({"source:44",1,"source-draw-submitted",""});state.observe(frame);
  EXPECT_TRUE(row(state).get("showPending")->asBool());EXPECT_EQ(row(state).get("fields")->getString("name"),"Guest");
  EXPECT_EQ(row(state).get("binding")->getNumber("generation"),1);
  ASSERT_TRUE(state.apply(request("graphics-program-clear",{{"channel","all"}})));ready(state,uint64_t(row(state).getNumber("revision")));
  now=1000;state.observe(frame);EXPECT_EQ(row(state).getNumber("programRevision"),0);EXPECT_FALSE(row(state).get("showPending")->asBool());
}
TEST(GraphicsInstances, AutomaticConfigurationCannotBindRecycledSourceOverride) {
  GraphicsInstances state{"test-core"};ASSERT_TRUE(create(state));state.observeSources({guest()},7,sourceFrames());auto old=binding(state);
  state.observeSources({guest(2)},7,sourceFrames(2));
  Json config=Json::Object{{"rules",Json::Array{Json::Object{{"id","intro"},{"instanceId","featured"}}}},
    {"sourceTexts",Json::Object{{"zoom:44",Json::Object{{"binding",old},{"name","Old name"}}}}}};
  EXPECT_FALSE(state.apply(request("graphics-automation-configure",{{"configuration",config},{"expectedAutomationRevision",1}})));
  EXPECT_EQ(state.snapshot().get("lastResult")->getString("reason"),"graphics-automation-source-text-generation-mismatch");
}
TEST(GraphicsInstances, ResultHistorySurvivesInterveningClientsAndExpiresAfterFiveMinutes) {
 double now=0;GraphicsInstances state{"test-core",[&]{return now;}};auto original=request("graphics-template-list");ASSERT_TRUE(state.apply(original));
 const auto id=original.get("graphics")->getString("requestId");
 for(int i=0;i<100;++i) ASSERT_TRUE(state.apply(request("graphics-template-list")));
 EXPECT_EQ(state.snapshot().get("operations")->asArray().size(),101u);ASSERT_TRUE(state.apply(original));EXPECT_EQ(state.snapshot().get("lastResult")->getString("requestId"),id);
 now=300001;ASSERT_TRUE(state.apply(request("graphics-template-list")));EXPECT_EQ(state.snapshot().get("operations")->asArray().size(),1u);
}

TEST(GraphicsInstances, RackMetadataChangesNativeOrderWithoutRasterRevisionAndInvalidMixIsAtomic) {
 GraphicsInstances state{"test-core"};ASSERT_TRUE(create(state));
 auto second=request("graphics-instance-create",{{"templateId","compact-solid"},{"templateVersion",1},{"scope","global"},{"fields",Json::Object{{"name","Second"}}}}).asObject();
 auto secondBody=second.at("graphics").asObject();secondBody["instanceId"]="second";second["graphics"]=secondBody;ASSERT_TRUE(state.apply(second));
 ASSERT_TRUE(state.apply(request("graphics-instance-update",{{"target","cue"},{"label","Featured guest"},{"rackOrder",1}})));
 const auto& rows=state.snapshot().get("instances")->asArray();ASSERT_EQ(rows.size(),2u);EXPECT_EQ(rows[0].getString("instanceId"),"second");EXPECT_EQ(rows[1].getString("label"),"Featured guest");EXPECT_EQ(rows[1].getNumber("revision"),1);
 EXPECT_FALSE(state.apply(request("graphics-instance-update",{{"target","cue"},{"label","Invalid change"},{"fields",Json::Object{{"name","Mix"}}}})));
 EXPECT_EQ(state.snapshot().get("instances")->asArray()[1].getString("label"),"Featured guest");
}

TEST(GraphicsInstances, DelayedArmCannotActivateAChangedRuleConfigurationOrMode) {
 GraphicsInstances state{"test-core"};ASSERT_TRUE(create(state));state.observeSources({guest()},7,sourceFrames());
 Json config=Json::Object{{"rules",Json::Array{Json::Object{{"id","intro"},{"instanceId","featured"}}}}};
 ASSERT_TRUE(state.apply(request("graphics-automation-configure",{{"configuration",config},{"expectedAutomationRevision",1}})));
 ASSERT_TRUE(state.apply(request("graphics-automation-control",{{"action","set-mode"},{"mode","automatic"}})));
 EXPECT_FALSE(state.apply(request("graphics-automation-control",{{"action","arm"},{"expectedAutomationRevision",1},{"expectedActivationRevision",state.snapshot().get("automation")->getNumber("activationRevision")},{"mode","automatic"}})));
 EXPECT_FALSE(state.apply(request("graphics-automation-control",{{"action","arm"},{"expectedAutomationRevision",2},{"expectedActivationRevision",state.snapshot().get("automation")->getNumber("activationRevision")},{"mode","rehearsal"}})));
 EXPECT_FALSE(state.snapshot().get("automation")->get("armed")->asBool());
 ASSERT_TRUE(state.apply(armRequest(state)));
 EXPECT_TRUE(state.snapshot().get("automation")->get("armed")->asBool());
}

TEST(GraphicsInstances, ClearRevokesAnUnsentArmIntentEvenWhenConfigurationAndModeStayTheSame) {
 GraphicsInstances state{"test-core"};ASSERT_TRUE(create(state));state.observeSources({guest()},7,sourceFrames());
 Json config=Json::Object{{"rules",Json::Array{Json::Object{{"id","intro"},{"instanceId","featured"}}}}};
 ASSERT_TRUE(state.apply(request("graphics-automation-configure",{{"configuration",config},{"expectedAutomationRevision",1}})));
 ASSERT_TRUE(state.apply(request("graphics-automation-control",{{"action","set-mode"},{"mode","automatic"}})));
 const auto delayed=armRequest(state);ASSERT_TRUE(state.apply(request("graphics-program-clear",{{"channel","all"}})));
 EXPECT_FALSE(state.apply(delayed));EXPECT_FALSE(state.snapshot().get("automation")->get("armed")->asBool());
 ASSERT_TRUE(state.apply(armRequest(state)));EXPECT_TRUE(state.snapshot().get("automation")->get("armed")->asBool());
}

TEST(GraphicsInstances, CompatibilityAutomaticEnableIsAtomicAndClearRevokesItsEarlierIntent) {
 GraphicsInstances state{"test-core"};ASSERT_TRUE(create(state));state.observeSources({guest()},7,sourceFrames());
 Json config=Json::Object{{"rules",Json::Array{Json::Object{{"id","intro"},{"instanceId","featured"}}}}};
 ASSERT_TRUE(state.apply(request("graphics-automation-configure",{{"configuration",config},{"expectedAutomationRevision",1}})));
 const auto enable=[&] {return request("graphics-automation-control",{{"action","enable-automatic"},{"mode","automatic"},{"expectedAutomationRevision",state.snapshot().get("automation")->getNumber("revision")},{"expectedActivationRevision",state.snapshot().get("automation")->getNumber("activationRevision")}});};
 const auto delayed=enable();ASSERT_TRUE(state.apply(request("graphics-program-clear",{{"channel","all"}})));
 EXPECT_FALSE(state.apply(delayed));EXPECT_EQ(state.snapshot().get("automation")->getString("mode"),"manual");
 ASSERT_TRUE(state.apply(enable()));EXPECT_EQ(state.snapshot().get("automation")->getString("mode"),"automatic");EXPECT_TRUE(state.snapshot().get("automation")->get("armed")->asBool());
}

TEST(GraphicsLocalSources, BusVideoLifetimeSurvivesFormatChangesButNotClearOrReplacement) {
  using corevideo::core::CaptureDeviceSource;
  auto frame = sourceFrames().front(); frame.participantId = "capture:camera"; frame.sourceGeneration = 0;
  CaptureDeviceSource source(frame.participantId, 1, 1); source.setLatest(frame);
  const auto first = source.poll(0).video.front().sourceGeneration; ASSERT_GT(first, 0u);
  frame.sourceEpoch = 999; source.setLatest(frame);
  EXPECT_EQ(first, source.poll(0).video.front().sourceGeneration);
  source.clearVideo(); source.setLatest(frame);
  EXPECT_GT(source.poll(0).video.front().sourceGeneration, first);
  CaptureDeviceSource replacement(frame.participantId, 1, 1); replacement.setLatest(frame);
  EXPECT_GT(replacement.poll(0).video.front().sourceGeneration, source.poll(0).video.front().sourceGeneration);
}

TEST(GraphicsLocalSources, CameraAndScreenBindingsRequireExactDrawAndRetireWithoutZoom) {
  for (const auto& id : {"capture:camera", "capture:screen:2"}) {
    GraphicsInstances state{"test-core"};
    corevideo::core::CaptureDeviceSource source(id, 1, 1);
    auto input = sourceFrames().front(); input.participantId = id; input.sourceGeneration = 0; source.setLatest(input);
    auto frames = source.poll(0).video;
    state.observeSources({}, 0, frames);
    ASSERT_EQ(1u, state.snapshot().get("sources")->asArray().size());
    const auto original = binding(state).stringify();
    ASSERT_TRUE(createBound(state)); ready(state, 1);
    ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action", "show"}})));
    auto plan = sourcePlan(); plan.layers[0].sourceId = id; plan.layers[0].participantId = id;
    plan.layers[0].kind = std::string(id).find("screen:") != std::string::npos ? "screen-share" : "participant-video";
    state.append(plan, false, frames); ASSERT_EQ(2u, plan.layers.size());
    EXPECT_EQ(id, plan.layers.back().graphicsBoundParticipantId);
    auto absent = sourcePlan(); state.append(absent, false, frames); EXPECT_EQ(1u, absent.layers.size());
    input.sourceEpoch = 222; source.setLatest(input); frames = source.poll(0).video;
    state.observeSources({guest()}, 99, frames); // unrelated meeting start must not invalidate local binding
    EXPECT_EQ(original, binding(state).stringify()); EXPECT_GT(row(state).getNumber("programRevision"), 0);
    state.observeSources({}, 0, frames); EXPECT_EQ(original, binding(state).stringify());
    state.observeSources({}, 0, {});
    EXPECT_EQ(0, row(state).getNumber("programRevision"));
    source.clearVideo(); source.setLatest(input); frames = source.poll(0).video; state.observeSources({}, 0, frames);
    EXPECT_NE(original, binding(state).stringify());
    EXPECT_EQ(0, row(state).getNumber("programRevision")); // no implicit rebind/reveal
  }
}

TEST(GraphicsSourceCatalog, ConflictingLocalRepresentationsNeverChooseAnArbitraryGeneration) {
  corevideo::graphics::GraphicsSourceCatalog catalog{"test-core"};
  auto one=sourceFrames().front();one.participantId="capture:camera";
  auto two=one;two.sourceGeneration=2;
  EXPECT_TRUE(catalog.observeSources({},0,{one,two,one})); EXPECT_TRUE(catalog.rows().asArray().empty());
  EXPECT_TRUE(catalog.observeSources({},0,{two})); ASSERT_EQ(1u,catalog.rows().asArray().size());
}

TEST(GraphicsLocalSources, AutomaticIntroductionUsesLocalDrawFactsAndHonorsScreenSuppression) {
  for (bool suppress : {false,true}) {
    double now=0;GraphicsInstances state{"test-core",[&]{return now;}};ASSERT_TRUE(create(state));
    auto frames=sourceFrames();frames[0].participantId="capture:screen:2";
    state.observeSources({},0,frames);
    Json config=Json::Object{{"rules",Json::Array{Json::Object{{"id","intro"},{"instanceId","featured"},{"dwellMs",0},{"suppressScreenShare",suppress}}}}};
    ASSERT_TRUE(state.apply(request("graphics-automation-configure",{{"configuration",config},{"expectedAutomationRevision",1}})));
    ASSERT_TRUE(state.apply(request("graphics-automation-control",{{"action","set-mode"},{"mode","automatic"}})));
    ASSERT_TRUE(state.apply(armRequest(state)));
    ProgramFrame frame;frame.frameNumber=1;frame.gpuComposed=true;frame.graphicsFacts.push_back({"source:capture:screen:2",1,"share-draw-submitted",""});state.observe(frame);
    EXPECT_EQ(!suppress,row(state).get("showPending")->asBool());
    if(!suppress) EXPECT_EQ("capture:screen:2",row(state).get("binding")->getString("sourceId"));
  }
}

TEST(GraphicsLocalSources, AutomaticReconnectUsesNativeLabelAndNeverStaleIncarnationText) {
  double now=0;GraphicsInstances state{"test-core",[&]{return now;}};ASSERT_TRUE(create(state));
  auto frames=sourceFrames();frames[0].participantId="capture:camera";
  std::string label="Presenter camera";
  const auto sourceLabel=[&](const std::string&) -> std::string_view {return label;};
  state.observeSources({},0,frames,sourceLabel);const auto old=binding(state);
  Json config=Json::Object{{"rules",Json::Array{Json::Object{{"id","intro"},{"instanceId","featured"},{"dwellMs",0}}}},
    {"sourceTexts",Json::Object{{"capture:camera",Json::Object{{"binding",old},{"name","Old person"},{"secondary","Old title"}}}}}};
  ASSERT_TRUE(state.apply(request("graphics-automation-configure",{{"configuration",config},{"expectedAutomationRevision",1}})));
  ASSERT_TRUE(state.apply(request("graphics-automation-control",{{"action","set-mode"},{"mode","automatic"}})));
  ASSERT_TRUE(state.apply(armRequest(state)));
  state.observeSources({},0,{},sourceLabel);
  frames[0].sourceGeneration=2;state.observeSources({},0,frames,sourceLabel);
  ProgramFrame frame;frame.frameNumber=1;frame.gpuComposed=true;frame.graphicsFacts.push_back({"source:capture:camera",2,"source-draw-submitted",""});state.observe(frame);
  EXPECT_TRUE(row(state).get("showPending")->asBool());
  EXPECT_EQ("Presenter camera",row(state).get("fields")->getString("name"));
  EXPECT_EQ("",row(state).get("fields")->getString("title"));
  EXPECT_EQ(2,row(state).get("binding")->getNumber("generation"));
  EXPECT_TRUE(state.snapshot().get("automation")->get("armed")->asBool());
  label="Renamed camera";state.observeSources({},0,frames,sourceLabel);
  EXPECT_EQ("Renamed camera",state.snapshot().get("sources")->asArray().front().getString("displayName"));
}

TEST(GraphicsSourceCatalog, LocalMetadataChangePublishesWithoutChangingSourceIdentity) {
  corevideo::graphics::GraphicsSourceCatalog catalog{"test-core"};
  auto frames=sourceFrames();frames[0].participantId="capture:camera";
  std::string label="Camera A";const auto name=[&](const std::string&) -> std::string_view {return label;};
  EXPECT_TRUE(catalog.observeSources({},0,frames,name));
  const auto identity=catalog.rows().asArray().front().get("identity")->stringify();
  EXPECT_FALSE(catalog.observeSources({},0,frames,name));
  label="Camera B";EXPECT_TRUE(catalog.observeSources({},0,frames,name));
  EXPECT_EQ(identity,catalog.rows().asArray().front().get("identity")->stringify());
  EXPECT_EQ("Camera B",catalog.rows().asArray().front().getString("displayName"));
  EXPECT_FALSE(catalog.observeSources({},0,frames,name));
}

// --- Graphics playout (#1076): cued graphics ride the Take ---
Json requestFor(const std::string& instanceId, const std::string& type, Json::Object fields = {}) {
  fields["schemaVersion"] = 1;
  static int sequence = 0;
  fields["requestId"] = "playout-request-" + std::to_string(++sequence);
  fields["clientId"] = "test-client";
  fields["coreEpoch"] = "test-core";
  fields["instanceId"] = instanceId;
  if (!fields.count("expectedRevision")) fields["expectedRevision"] = 1;
  return Json::Object{{"type", type}, {"graphics", std::move(fields)}};
}
bool createFor(GraphicsInstances& state, const std::string& instanceId, const std::string& name) {
  return state.apply(requestFor(instanceId, "graphics-instance-create", {
      {"templateId", "compact-solid"}, {"templateVersion", 1}, {"scope", "global"},
      {"fields", Json::Object{{"name", name}, {"title", "Engineer"}}}}));
}
void readyFor(GraphicsInstances& state, const std::string& instanceId, uint64_t revision) {
  ProgramFrame frame;
  auto resource = std::make_shared<corevideo::graphics::GraphicsPreparedResource>();
  resource->native = std::make_shared<int>(1);
  frame.graphicsFacts.push_back({instanceId, revision, "ready", "", resource});
  state.observe(frame);
}
const Json& rowFor(const GraphicsInstances& state, const std::string& instanceId) {
  for (const auto& item : state.snapshot().get("instances")->asArray())
    if (item.getString("instanceId") == instanceId) return item;
  static const Json none;
  return none;
}
double rev(const GraphicsInstances& state, const std::string& instanceId) {
  return rowFor(state, instanceId).getNumber("revision");
}
size_t previewLayers(const GraphicsInstances& state) {
  CompositorRenderPlan preview; preview.width = 1920; preview.height = 1080;
  state.append(preview, true);
  return preview.layers.size();
}

TEST(GraphicsInstances, TakePromotesEveryReadyRideTakeCueToProgramAndEmptiesPreview) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(createFor(state, "featured", "Ada")); ASSERT_TRUE(createFor(state, "second", "Grace")); ASSERT_TRUE(createFor(state, "third", "Linus"));
  const double featuredRev = rev(state, "featured"), secondRev = rev(state, "second"), thirdRev = rev(state, "third");
  EXPECT_NE(featuredRev, secondRev);  // the revision clock is global
  readyFor(state, "featured", uint64_t(featuredRev)); readyFor(state, "second", uint64_t(secondRev));
  ASSERT_TRUE(state.apply(requestFor("featured", "graphics-instance-cue", {{"expectedRevision", featuredRev}})));
  ASSERT_TRUE(state.apply(requestFor("second", "graphics-instance-cue", {{"expectedRevision", secondRev}, {"rideTake", true}})));
  ASSERT_TRUE(state.apply(requestFor("third", "graphics-instance-cue", {{"expectedRevision", thirdRev}})));  // never prepared: stays cued
  EXPECT_TRUE(rowFor(state, "featured").get("rideTake")->asBool());
  EXPECT_EQ(2u, previewLayers(state));
  EXPECT_EQ(0., rowFor(state, "featured").getNumber("programRevision"));
  state.promoteCuedForTake();
  EXPECT_EQ(featuredRev, rowFor(state, "featured").getNumber("programRevision"));
  EXPECT_EQ(secondRev, rowFor(state, "second").getNumber("programRevision"));
  EXPECT_EQ(0., rowFor(state, "third").getNumber("programRevision"));
  EXPECT_EQ(0., rowFor(state, "featured").getNumber("cueRevision"));
  EXPECT_EQ(0., rowFor(state, "second").getNumber("cueRevision"));
  EXPECT_FALSE(rowFor(state, "featured").get("cued")->asBool());
  EXPECT_FALSE(rowFor(state, "second").get("cued")->asBool());
  EXPECT_EQ("unprepared", rowFor(state, "featured").getString("cuePreparation"));
  EXPECT_TRUE(rowFor(state, "third").get("cued")->asBool());
  EXPECT_TRUE(rowFor(state, "third").get("cuePending")->asBool());
  EXPECT_EQ(0u, previewLayers(state));
  CompositorRenderPlan program; program.width = 1920; program.height = 1080; state.append(program, false);
  EXPECT_EQ(2u, program.layers.size());
  EXPECT_EQ("Ada", rowFor(state, "featured").get("programFields")->getString("name"));
  EXPECT_EQ("Grace", rowFor(state, "second").get("programFields")->getString("name"));
}

TEST(GraphicsInstances, CueShowClearsCueSoItDoesNotRideTheNextTake) {
  GraphicsInstances state{"test-core"}; ASSERT_TRUE(create(state)); ready(state, 1);
  ASSERT_TRUE(state.apply(request("graphics-instance-cue")));
  EXPECT_TRUE(state.hasCue()); EXPECT_EQ(1u, previewLayers(state));
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"target", "cue"}, {"action", "show"}})));
  EXPECT_EQ(1., row(state).getNumber("programRevision"));
  EXPECT_EQ(0., row(state).getNumber("cueRevision"));
  EXPECT_FALSE(row(state).get("cued")->asBool());
  EXPECT_FALSE(state.hasCue()); EXPECT_EQ(0u, previewLayers(state));
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action", "clear"}})));
  EXPECT_EQ(0., row(state).getNumber("programRevision"));
  state.promoteCuedForTake();
  EXPECT_EQ(0., row(state).getNumber("programRevision"));
  EXPECT_FALSE(state.apply(request("graphics-instance-trigger", {{"target", "cue"}, {"action", "show"}})));
  EXPECT_EQ("cue-not-ready", state.snapshot().get("lastResult")->getString("reason"));
}

TEST(GraphicsInstances, UncueRemovesExactlyOneInstanceFromPreview) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(createFor(state, "featured", "Ada")); ASSERT_TRUE(createFor(state, "second", "Grace"));
  const double featuredRev = rev(state, "featured"), secondRev = rev(state, "second");
  readyFor(state, "featured", uint64_t(featuredRev)); readyFor(state, "second", uint64_t(secondRev));
  ASSERT_TRUE(state.apply(requestFor("featured", "graphics-instance-cue", {{"expectedRevision", featuredRev}})));
  ASSERT_TRUE(state.apply(requestFor("second", "graphics-instance-cue", {{"expectedRevision", secondRev}})));
  ASSERT_TRUE(state.apply(requestFor("featured", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", featuredRev}})));
  EXPECT_EQ(featuredRev, rowFor(state, "featured").getNumber("programRevision"));
  EXPECT_EQ(2u, previewLayers(state));
  EXPECT_FALSE(state.apply(requestFor("featured", "graphics-instance-trigger", {{"action", "uncue"}, {"target", "cue"}, {"expectedRevision", featuredRev}})));
  ASSERT_TRUE(state.apply(requestFor("featured", "graphics-instance-trigger", {{"action", "uncue"}, {"expectedRevision", featuredRev}})));
  EXPECT_EQ("uncued", state.snapshot().get("lastResult")->getString("reason"));
  EXPECT_EQ(0., rowFor(state, "featured").getNumber("cueRevision"));
  EXPECT_FALSE(rowFor(state, "featured").get("cued")->asBool());
  EXPECT_EQ("unprepared", rowFor(state, "featured").getString("cuePreparation"));
  EXPECT_EQ(featuredRev, rowFor(state, "featured").getNumber("programRevision"));
  EXPECT_EQ(secondRev, rowFor(state, "second").getNumber("cueRevision"));
  EXPECT_TRUE(rowFor(state, "second").get("cued")->asBool());
  EXPECT_EQ(1u, previewLayers(state)); EXPECT_TRUE(state.hasCue());
  ASSERT_TRUE(state.apply(requestFor("featured", "graphics-instance-trigger", {{"action", "uncue"}, {"expectedRevision", featuredRev}})));
  EXPECT_EQ("not-cued", state.snapshot().get("lastResult")->getString("reason"));
  state.promoteCuedForTake();
  EXPECT_EQ(secondRev, rowFor(state, "second").getNumber("programRevision"));
  EXPECT_EQ(featuredRev, rowFor(state, "featured").getNumber("programRevision"));
}

TEST(GraphicsInstances, LayoutCueRequiresItsOwnerAndNeverRidesAnOrdinaryTake) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(createFor(state, "featured", "Ada"));
  const auto revision = rev(state, "featured");
  readyFor(state, "featured", uint64_t(revision));
  ASSERT_TRUE(state.apply(requestFor("featured", "graphics-instance-cue",
      {{"expectedRevision", revision}, {"cueOwner", "layout-one"}, {"rideTake", true}})));
  state.promoteCuedForTake();
  EXPECT_EQ(0., rowFor(state, "featured").getNumber("programRevision"));
  EXPECT_EQ("layout-one", rowFor(state, "featured").getString("cueOwner"));
  EXPECT_FALSE(state.apply(requestFor("featured", "graphics-instance-trigger",
      {{"expectedRevision", revision}, {"action", "show"}, {"target", "cue"}})));
  EXPECT_FALSE(state.apply(requestFor("featured", "graphics-instance-trigger",
      {{"expectedRevision", revision}, {"action", "uncue"}, {"cueOwner", "layout-two"}})));
  EXPECT_EQ(revision, rowFor(state, "featured").getNumber("cueRevision"));
  ASSERT_TRUE(state.apply(requestFor("featured", "graphics-instance-trigger",
      {{"expectedRevision", revision}, {"action", "uncue"}, {"cueOwner", "layout-one"}})));
  EXPECT_EQ(0., rowFor(state, "featured").getNumber("cueRevision"));
}

TEST(GraphicsInstances, GuardedLayoutPromotesTheWholeGroupAndPlaysOutOthersOnlyAtCommit) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  for (const auto* id : {"first", "second", "unrelated", "on-air"}) {
    ASSERT_TRUE(createFor(state, id, id));
    readyFor(state, id, uint64_t(rev(state, id)));
  }
  const auto first = rev(state, "first"), second = rev(state, "second");
  const auto unrelated = rev(state, "unrelated"), onAir = rev(state, "on-air");
  for (const auto* id : {"first", "second"}) {
    ASSERT_TRUE(state.apply(requestFor(id, "graphics-instance-cue",
        {{"expectedRevision", rev(state, id)}, {"cueOwner", "layout-one"}})));
  }
  ASSERT_TRUE(state.apply(requestFor("unrelated", "graphics-instance-cue", {{"expectedRevision", unrelated}})));
  ASSERT_TRUE(state.apply(requestFor("on-air", "graphics-instance-trigger",
      {{"action", "show"}, {"expectedRevision", onAir}})));
  const std::vector<GraphicsInstances::LayoutCue> invalid{{"first", uint64_t(first)}, {"second", uint64_t(second + 1)}};
  EXPECT_FALSE(state.commitLayoutTake("layout-one", invalid, true));
  EXPECT_EQ(0., rowFor(state, "first").getNumber("programRevision"));
  EXPECT_EQ(onAir, rowFor(state, "on-air").getNumber("programRevision"));

  const std::vector<GraphicsInstances::LayoutCue> readyGroup{{"first", uint64_t(first)}, {"second", uint64_t(second)}};
  ASSERT_TRUE(state.commitLayoutTake("layout-one", readyGroup, true));
  EXPECT_EQ(first, rowFor(state, "first").getNumber("programRevision"));
  EXPECT_EQ(second, rowFor(state, "second").getNumber("programRevision"));
  EXPECT_EQ(unrelated, rowFor(state, "unrelated").getNumber("cueRevision"));
  EXPECT_EQ(0., rowFor(state, "unrelated").getNumber("programRevision"));
  EXPECT_EQ(0., rowFor(state, "first").getNumber("cueRevision"));
  EXPECT_EQ(0., rowFor(state, "second").getNumber("cueRevision"));
  EXPECT_FALSE(state.commitLayoutTake("layout-one", readyGroup, true));
}

TEST(GraphicsInstances, RehearsalCueDoesNotRideTheTake) {
  double now = 0; GraphicsInstances state{"test-core", [&] { return now; }}; ASSERT_TRUE(create(state));
  state.observeSources({guest()}, 7, sourceFrames());
  Json config = Json::Object{{"rules", Json::Array{Json::Object{{"id", "intro"}, {"instanceId", "featured"}, {"dwellMs", 0}}}}};
  ASSERT_TRUE(state.apply(request("graphics-automation-configure", {{"configuration", config}, {"expectedAutomationRevision", 1}})));
  ASSERT_TRUE(state.apply(request("graphics-automation-control", {{"action", "set-mode"}, {"mode", "rehearsal"}})));
  ASSERT_TRUE(state.apply(armRequest(state)));
  CompositorRenderPlan plan = sourcePlan(); state.append(plan, false, sourceFrames());
  ProgramFrame frame; frame.frameNumber = 1; frame.gpuComposed = true;
  frame.graphicsFacts.push_back({"source:44", 1, "source-draw-submitted", ""}); state.observe(frame);
  EXPECT_TRUE(row(state).get("cued")->asBool());
  EXPECT_FALSE(row(state).get("rideTake")->asBool());
  EXPECT_EQ(2., row(state).getNumber("revision"));
  ready(state, 2);
  EXPECT_EQ(2., row(state).getNumber("cueRevision"));
  state.promoteCuedForTake();
  EXPECT_EQ(0., row(state).getNumber("programRevision"));
  EXPECT_EQ(2., row(state).getNumber("cueRevision"));
  EXPECT_TRUE(row(state).get("cued")->asBool());
  // An operator re-cue of the same revision opts it back in.
  ASSERT_TRUE(state.apply(request("graphics-instance-cue", {{"expectedRevision", 2}})));
  EXPECT_TRUE(row(state).get("rideTake")->asBool());
  state.promoteCuedForTake();
  EXPECT_EQ(2., row(state).getNumber("programRevision"));
  EXPECT_EQ(0., row(state).getNumber("cueRevision"));
}

namespace {
bool catalogLists(const GraphicsInstances& state, const std::string& id, int version) {
  for(const auto& item:state.snapshot().get("templates")->asArray()) if(item.getString("templateId")==id && item.getNumber("templateVersion")==version) return true;
  return false;
}
bool installAndWait(GraphicsInstances& state, Json::Object document) {
  const auto id=document["templateId"].asString();const int version=int(document["templateVersion"].asNumber());
  const auto manifest=Json(std::move(document)).stringify();
  if(!graphicsTest::applyRetryingBusy(state,[&]{return request("graphics-template-install",{{"manifest",manifest}});})) return false;
  const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
  while(!catalogLists(state,id,version) && std::chrono::steady_clock::now()<until) {state.observe({});std::this_thread::sleep_for(std::chrono::milliseconds(1));}
  return catalogLists(state,id,version);
}
Json::Object curatedDocument(const std::string& id, int version) {
  const auto& curated=corevideo::graphics::GraphicsTemplate::curated();
  const auto found=std::find_if(curated.begin(),curated.end(),[&](const auto& d){return d->id()==id;});
  auto document=(*found)->document().asObject();document["templateVersion"]=version;return document;
}
std::string lastReason(const GraphicsInstances& state) { return state.snapshot().get("lastResult")->getString("reason"); }
}  // namespace

TEST(GraphicsInstances, RemoveRefusesAVersionAnInstanceUses) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(installAndWait(state,curatedDocument("centered-title",2)));
  ASSERT_TRUE(state.apply(request("graphics-instance-create",{{"templateId","centered-title"},{"templateVersion",2},{"scope","global"}})));
  // A hidden instance still holds the version: removal would orphan its draft.
  EXPECT_FALSE(state.apply(request("graphics-template-remove",{{"templateId","centered-title"},{"templateVersion",2}})));
  EXPECT_EQ("template-in-use",lastReason(state));
  EXPECT_TRUE(catalogLists(state,"centered-title",2));
  // Built-ins refuse before anything else, used or not.
  EXPECT_FALSE(state.apply(request("graphics-template-remove",{{"templateId","centered-title"},{"templateVersion",1}})));
  EXPECT_EQ("template-built-in",lastReason(state));
  EXPECT_FALSE(state.apply(request("graphics-template-remove",{{"templateId","broadcast"},{"templateVersion",1}})));
  EXPECT_EQ("template-built-in",lastReason(state));
  EXPECT_FALSE(graphicsTest::applyRetryingBusy(state,[]{return request("graphics-template-remove",{{"templateId","centered-title"},{"templateVersion",9}});}));
  EXPECT_EQ("template-not-found",lastReason(state));
  ASSERT_TRUE(state.apply(request("graphics-instance-remove")));
  EXPECT_TRUE(graphicsTest::applyRetryingBusy(state,[]{return request("graphics-template-remove",{{"templateId","centered-title"},{"templateVersion",2}});}));
  EXPECT_EQ("template-removed",lastReason(state));
  EXPECT_FALSE(catalogLists(state,"centered-title",2));
  EXPECT_TRUE(catalogLists(state,"centered-title",1));
  EXPECT_FALSE(state.apply(request("graphics-instance-create",{{"templateId","centered-title"},{"templateVersion",2},{"scope","global"}})));
  EXPECT_EQ("template-version-not-installed",lastReason(state));
}

TEST(GraphicsInstances, RemoveRefusesAVersionAnInstanceImageReferences) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(installAndWait(state,curatedDocument("logo-accent",2)));
  ASSERT_TRUE(state.apply(request("graphics-instance-create",{{"templateId","corner-logo"},{"templateVersion",1},{"scope","global"},
      {"image",Json::Object{{"templateId","logo-accent"},{"templateVersion",2},{"assetId","logo"}}}})));
  EXPECT_FALSE(state.apply(request("graphics-template-remove",{{"templateId","logo-accent"},{"templateVersion",2}})));
  EXPECT_EQ("template-in-use",lastReason(state));
  EXPECT_TRUE(catalogLists(state,"logo-accent",2));
}

TEST(GraphicsInstances, LayeredMotionUsesCompositionClockAndReversesWithoutAJump) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  const auto fixture = Json::parse(corevideo::graphics::test::motionFixture("bar-first.json"));
  ASSERT_TRUE(fixture);
  ASSERT_TRUE(installAndWait(state, fixture->asObject()));
  ASSERT_TRUE(state.apply(request("graphics-instance-create", {
      {"templateId","motion-bar-first"}, {"templateVersion",1}, {"scope","global"},
      {"fields",Json::Object{{"name","Ada"},{"title","Engineer"}}}})));
  ready(state, 1);
  const auto trigger = [&](const char* action) {
    return state.apply(request("graphics-instance-trigger", {{"action",action}}));
  };
  now = 1000;
  ASSERT_TRUE(trigger("show"));  // prepared and unbound: its clock starts at the Show (#1719)
  EXPECT_EQ("entering", row(state).getString("visibility"));
  now = 1100;
  ASSERT_TRUE(trigger("hide"));
  CompositorRenderPlan plan;
  state.append(plan, false);
  ASSERT_EQ(1u, plan.layers.size());
  ASSERT_TRUE(plan.layers[0].overlay.graphicsMotion);
  EXPECT_EQ(100., plan.layers[0].overlay.graphicsMotion->elapsedMs);
  EXPECT_EQ("exiting", row(state).getString("visibility"));
  now = 1150;
  ASSERT_TRUE(trigger("show"));
  plan = {};
  state.append(plan, false);
  ASSERT_EQ(1u, plan.layers.size());
  ASSERT_TRUE(plan.layers[0].overlay.graphicsMotion);
  EXPECT_EQ(50., plan.layers[0].overlay.graphicsMotion->elapsedMs);
  now = 1600;
  ProgramFrame drawn;
  drawn.frameNumber = 1;
  drawn.graphicsFacts.push_back({"featured",1,"draw-submitted",""});
  state.observe(drawn);
  EXPECT_EQ("on-air", row(state).getString("visibility")) << row(state).getString("visibility");
  EXPECT_EQ("own", row(state).get("animations")->getString("layers"));
  ASSERT_TRUE(trigger("hide"));
  now = 1700;
  ASSERT_TRUE(trigger("show"));
  plan = {};
  state.append(plan, false);
  ASSERT_EQ(1u, plan.layers.size());
  ASSERT_TRUE(plan.layers[0].overlay.graphicsMotion);
  EXPECT_EQ(corevideo::graphics::GraphicsMotionPhase::Out, plan.layers[0].overlay.graphicsMotion->phase);
  EXPECT_EQ(100., plan.layers[0].overlay.graphicsMotion->elapsedMs);
  now = 1800;
  state.observe({});
  EXPECT_EQ("on-air", row(state).getString("visibility"));
  ASSERT_TRUE(trigger("hide"));
  now = 2299;
  state.observe({});
  EXPECT_EQ("exiting", row(state).getString("visibility"));
  now = 2300;
  state.observe({});
  EXPECT_EQ("hidden", row(state).getString("visibility"));
  EXPECT_EQ(0., row(state).getNumber("programRevision"));
}

TEST(GraphicsInstances, WholeModeAndPlainTemplatesKeepTheGraphicsTimeline) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  const auto fixture = Json::parse(corevideo::graphics::test::motionFixture("bar-first.json"));
  ASSERT_TRUE(fixture);
  ASSERT_TRUE(installAndWait(state, fixture->asObject()));
  ASSERT_TRUE(state.apply(request("graphics-instance-create", {
      {"templateId","motion-bar-first"}, {"templateVersion",1}, {"scope","global"},
      {"fields",Json::Object{{"name","Ada"},{"title","Engineer"}}},
      {"animations",Json::Object{{"layers","whole"},
          {"in",Json::Object{{"type","fade"},{"durationMs",1000}}}}}})));
  ready(state, 1);
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action","show"}})));
  ProgramFrame eligible;
  eligible.graphicsFacts.push_back({"featured",1,"composition-eligible",""});
  state.observe(eligible);
  now = 500;
  CompositorRenderPlan plan;
  state.append(plan, false);
  ASSERT_EQ(1u, plan.layers.size());
  EXPECT_EQ(.5f, plan.layers[0].opacity);
  EXPECT_FALSE(plan.layers[0].overlay.graphicsMotion);
  EXPECT_EQ("whole", row(state).get("animations")->getString("layers"));
  EXPECT_FALSE(state.apply(request("graphics-instance-update", {{"target","cue"},
      {"animations",Json::Object{{"layers","sideways"}}}})));
  EXPECT_EQ("invalid-animations", lastReason(state));
}

TEST(GraphicsInstances, AuthoringPreviewAcceptsPlayAndCarriesTheGraphicMotion) {
  GraphicsInstances state{"test-core"};
  const auto fixture = Json::parse(corevideo::graphics::test::motionFixture("bar-first.json"));
  ASSERT_TRUE(fixture);
  ASSERT_TRUE(installAndWait(state, fixture->asObject()));
  Json::Object draft{{"templateId","motion-bar-first"},{"templateVersion",1},
      {"play",Json::Object{{"mode","cycle"},{"token",4}}}};
  const auto overlay = state.authoringPreview(draft);
  ASSERT_TRUE(overlay && overlay->graphicsMotion);
  EXPECT_EQ(250., overlay->graphicsMotion->graphicIn.durationMs);
  EXPECT_EQ(200., overlay->graphicsMotion->graphicOut.durationMs);
  draft["play"] = Json::Object{{"mode","spin"},{"token",1}};
  EXPECT_FALSE(state.authoringPreview(draft));
  draft["play"] = Json::Object{{"mode","in"}};
  EXPECT_FALSE(state.authoringPreview(draft));
  EXPECT_TRUE(state.snapshot().get("instances")->asArray().empty());
}

TEST(GraphicsInstances, VersionUpdateRebasesFieldsAndKeepsCompatibleValues) {
  GraphicsInstances state{"test-core"};
  const auto fixture = Json::parse(corevideo::graphics::test::motionFixture("bar-first.json"));
  ASSERT_TRUE(fixture);
  ASSERT_TRUE(installAndWait(state, fixture->asObject()));
  auto next = fixture->asObject();
  next["templateVersion"] = 2;
  for (const auto* key : {"layers", "fields"}) {
    auto items = next.at(key).asArray();
    std::erase_if(items, [](const Json& node) {
      const auto id = node.getString("id");
      return id == "title" || id == "title-label";
    });
    next[key] = std::move(items);
  }
  ASSERT_TRUE(installAndWait(state, std::move(next)));
  ASSERT_TRUE(state.apply(request("graphics-instance-create", {
      {"templateId","motion-bar-first"}, {"templateVersion",1}, {"scope","global"},
      {"fields",Json::Object{{"name","Ada"},{"title","Engineer"}}}})));
  ASSERT_TRUE(state.apply(request("graphics-instance-update", {
      {"templateVersion",2}, {"target","cue"}, {"fields",Json::Object{}}}))) << lastReason(state);
  EXPECT_EQ(2., row(state).getNumber("templateVersion"));
  EXPECT_EQ("Ada", row(state).get("fields")->getString("name"));
  EXPECT_FALSE(row(state).get("fields")->get("title"));
}

namespace {
bool createCrawl(GraphicsInstances& state, const char* mode = "loop") {
  auto document = curatedDocument("centered-title", 2);
  document["fields"] = Json::Array{Json::Object{{"id","crawl-items"},{"type","string"},{"default","[\"First\"]"},{"maxLength",4096}}};
  document["animations"] = Json::Object{{"in",Json::Object{{"type","none"}}},{"out",Json::Object{{"type","none"}}}};
  document["layers"] = Json::Array{Json::Object{{"id","crawl"},{"type","crawl"},{"x",0},{"y",0},{"width",100},{"height",40},
      {"font","Segoe UI"},{"fontSize",24},{"color","#FFFFFF"},{"mode",mode},{"items",Json::Object{{"field","crawl-items"}}}}};
  return installAndWait(state, std::move(document)) &&
      state.apply(request("graphics-instance-create",{{"templateId","centered-title"},{"templateVersion",2},{"scope","global"}}));
}

bool updateCrawl(GraphicsInstances& state, int expectedRevision, const char* items) {
  return state.apply(request("graphics-instance-update",{{"target","program"},{"expectedRevision",expectedRevision},
      {"fields",Json::Object{{"crawl-items",items}}}}));
}

double crawlDistance(const GraphicsInstances& state, bool preview = false) {
  CompositorRenderPlan plan;
  plan.width = 1920; plan.height = 1080;
  state.append(plan, preview);
  if (plan.layers.size() != 1) return -1;
  return plan.layers.front().overlay.graphicsCrawlDistance.value_or(-1);
}
}

TEST(GraphicsInstances, CrawlCueTakePauseAndPublishKeepOneProgramInstance) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createCrawl(state));
  ASSERT_TRUE(state.apply(request("graphics-instance-cue")));
  ready(state, 1, corevideo::graphics::GraphicsCrawlPlayback{120, 120, true});
  now = 250;
  EXPECT_EQ(30., crawlDistance(state, true));
  EXPECT_EQ(0., row(state).getNumber("programRevision"));
  state.promoteCuedForTake();
  EXPECT_EQ(1., row(state).getNumber("programRevision"));
  EXPECT_EQ(0., crawlDistance(state));
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger",{{"action","pause"}})));
  EXPECT_EQ("paused", row(state).getString("crawlPlayback"));
  ASSERT_TRUE(state.apply(request("graphics-instance-update",{{"target","program"},{"fields",Json::Object{{"crawl-items","[\"Next\"]"}}}})));
  ready(state, 2, corevideo::graphics::GraphicsCrawlPlayback{120, 240, true});
  EXPECT_EQ(1., row(state).getNumber("programRevision"));
  EXPECT_EQ(2., row(state).getNumber("crawlPendingRevision"));
  now = 1500;
  state.advanceCrawls();
  EXPECT_EQ(1., row(state).getNumber("programRevision"));
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger",{{"action","resume"},{"expectedRevision",2}})));
  now = 2499;
  state.advanceCrawls();
  EXPECT_EQ(1., row(state).getNumber("programRevision"));
  now = 2501;
  state.advanceCrawls();
  EXPECT_EQ(2., row(state).getNumber("programRevision"));
  EXPECT_EQ(0., row(state).getNumber("crawlPendingRevision"));
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger",{{"action","hide"},{"expectedRevision",2}})));
}

TEST(GraphicsInstances, CrawlRejectsLateAndFailedUpdatesWithoutReplacingAcceptedResource) {
  using corevideo::graphics::GraphicsCrawlPlayback;
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createCrawl(state));
  ready(state, 1, GraphicsCrawlPlayback{120, 120, true});
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger",{{"action","show"}})));
  ASSERT_TRUE(updateCrawl(state, 1, "[\"Stale\"]"));
  ready(state, 2, GraphicsCrawlPlayback{120, 120, true});
  ASSERT_TRUE(updateCrawl(state, 2, "[\"Broken\"]"));
  ready(state, 2, GraphicsCrawlPlayback{120, 120, true});
  ProgramFrame failure;
  failure.graphicsFacts.push_back({"featured", 3, "failed", "Test resource admission"});
  state.observe(failure);
  now = 1100;
  state.advanceCrawls();
  EXPECT_EQ(1., row(state).getNumber("programRevision"));
  EXPECT_EQ("failed", row(state).getString("preparation"));
  EXPECT_EQ(0., row(state).getNumber("crawlPendingRevision"));
  ASSERT_TRUE(updateCrawl(state, 3, "[\"Ready\"]"));
  ready(state, 4, GraphicsCrawlPlayback{120, 120, true});
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger",{{"action","hide"},{"expectedRevision",4}})));
  now = 3000;
  state.advanceCrawls();
  EXPECT_EQ(0., row(state).getNumber("programRevision"));
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger",{{"action","show"},{"expectedRevision",4}})));
  ready(state, 2, GraphicsCrawlPlayback{120, 120, true});
  EXPECT_EQ(4., row(state).getNumber("programRevision"));
  EXPECT_EQ(0., crawlDistance(state));
}

TEST(GraphicsInstances, SinglePassKeepsItsRevisionThroughRestart) {
  using corevideo::graphics::GraphicsCrawlPlayback;
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createCrawl(state, "single"));
  ready(state, 1, GraphicsCrawlPlayback{120, 120, false});
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger",{{"action","show"}})));
  ASSERT_TRUE(updateCrawl(state, 1, "[\"Next show\"]"));
  ready(state, 2, GraphicsCrawlPlayback{120, 120, false});
  now = 1000;
  state.advanceCrawls();
  EXPECT_EQ("complete", row(state).getString("crawlPlayback"));
  EXPECT_EQ(1., row(state).getNumber("programRevision"));
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger",{{"action","restart"},{"expectedRevision",2}})));
  EXPECT_EQ(0., crawlDistance(state));
  EXPECT_EQ(1., row(state).getNumber("programRevision"));
  ASSERT_TRUE(state.apply(request("graphics-instance-trigger",{{"action","show"},{"expectedRevision",2}})));
  EXPECT_EQ(2., row(state).getNumber("programRevision"));
}

// Graphics styles slice 1: the resolved show palette rides a revision, replaces the
// appearance-derived brand values, and reaches Program only on an explicit update.
TEST(GraphicsInstances, ShowPaletteResolvesBrandTokensAndReachesProgramOnlyOnExplicitUpdate) {
  GraphicsInstances state{"test-core"};
  const auto navy = Json::Object{{"brand.primary", "#0B1F3AE6"}, {"brand.accent", "#E63946FF"}, {"brand.onPrimary", "#FFFFFFFF"}};
  ASSERT_TRUE(state.apply(request("graphics-instance-create", {{"templateId", "corporate-lower-third"}, {"templateVersion", 1},
      {"scope", "global"}, {"fields", Json::Object{{"name", "Guest"}, {"title", "Engineer"}}}, {"palette", navy}})));
  EXPECT_EQ("#0B1F3AE6", row(state).get("palette")->getString("brand.primary"));
  ready(state, 1); ASSERT_TRUE(state.apply(request("graphics-instance-trigger", {{"action", "show"}})));
  CompositorRenderPlan plan; state.append(plan, false); ASSERT_EQ(1u, plan.layers.size());
  ASSERT_TRUE(plan.layers[0].overlay.graphicsTemplate);
  const auto brand = plan.layers[0].overlay.graphicsTemplate->brand;
  EXPECT_EQ("#0B1F3AE6", brand.getString("brand.primary"));
  EXPECT_EQ("#E63946FF", brand.getString("brand.accent"));
  // Tokens the palette does not set keep the appearance derivation (the pack default).
  EXPECT_EQ(row(state).get("style")->getString("nameColor"), brand.getString("brand.onSecondary"));
  EXPECT_EQ(row(state).get("style")->getString("fontFamily"), brand.getString("brand.fontBody"));
  // The legacy aliases follow the palette's primary plate and its text.
  EXPECT_EQ("#0B1F3A", brand.getString("brand.background"));
  EXPECT_EQ("#FFFFFFFF", brand.getString("brand.foreground"));
  EXPECT_EQ("#E63946FF", row(state).get("programPalette")->getString("brand.accent"));

  // A palette edit on the cue copy leaves Program on the palette it showed with.
  auto gold = navy; gold["brand.accent"] = "#D4A017FF";
  ASSERT_TRUE(state.apply(request("graphics-instance-update", {{"target", "cue"}, {"palette", gold}})));
  ready(state, 2);
  plan = {}; state.append(plan, false); ASSERT_EQ(1u, plan.layers.size());
  EXPECT_EQ("#E63946FF", plan.layers[0].overlay.graphicsTemplate->brand.getString("brand.accent"));
  EXPECT_EQ("#E63946FF", row(state).get("programPalette")->getString("brand.accent"));
  EXPECT_EQ("#D4A017FF", row(state).get("palette")->getString("brand.accent"));
  // The same palette again is a no-op, not a new revision.
  ASSERT_TRUE(state.apply(request("graphics-instance-update", {{"expectedRevision", 2}, {"target", "cue"}, {"palette", gold}})));
  EXPECT_EQ(2., row(state).getNumber("revision"));
  // Update on air: the explicit Program update adopts the prepared revision.
  ASSERT_TRUE(state.apply(request("graphics-instance-update", {{"expectedRevision", 2}, {"target", "program"}, {"palette", gold}})));
  ready(state, 2);
  plan = {}; state.append(plan, false); ASSERT_EQ(1u, plan.layers.size());
  EXPECT_EQ("#D4A017FF", plan.layers[0].overlay.graphicsTemplate->brand.getString("brand.accent"));
  EXPECT_EQ("#D4A017FF", row(state).get("programPalette")->getString("brand.accent"));

  // Unknown tokens, opaque 6-digit values and non-strings are refused atomically.
  for (const auto& bad : {Json(Json::Object{{"brand.logo", "#FFFFFFFF"}}), Json(Json::Object{{"brand.accent", "#FFFFFF"}}),
           Json(Json::Object{{"brand.accent", 1}}), Json(std::string("navy"))}) {
    EXPECT_FALSE(state.apply(request("graphics-instance-update", {{"expectedRevision", 2}, {"target", "cue"}, {"palette", bad}})));
    EXPECT_EQ("invalid-graphics-palette", state.snapshot().get("lastResult")->getString("reason"));
  }
  // Null clears the palette back to the appearance derivation.
  ASSERT_TRUE(state.apply(request("graphics-instance-update", {{"expectedRevision", 2}, {"target", "cue"}, {"palette", Json{}}})));
  EXPECT_TRUE(row(state).get("palette")->isNull());
}

TEST(GraphicsInstances, CompatibilityLooksKeepTheirAppearanceAndPreviewHonoursThePalette) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(state.apply(request("graphics-instance-create", {{"templateId", "compact-solid"}, {"templateVersion", 1},
      {"scope", "global"}, {"fields", Json::Object{{"name", "Guest"}}}, {"palette", Json::Object{{"brand.accent", "#E63946FF"}}}})));
  EXPECT_TRUE(row(state).get("palette")->isNull());
  const auto preview = state.authoringPreview(Json::Object{{"templateId", "corporate-lower-third"}, {"templateVersion", 1},
      {"fields", Json::Object{{"name", "Guest"}}}, {"palette", Json::Object{{"brand.primary", "#13315CFF"}}}});
  ASSERT_TRUE(preview); ASSERT_TRUE(preview->graphicsTemplate);
  EXPECT_EQ("#13315CFF", preview->graphicsTemplate->brand.getString("brand.primary"));
  EXPECT_FALSE(state.authoringPreview(Json::Object{{"templateId", "corporate-lower-third"}, {"templateVersion", 1},
      {"palette", Json::Object{{"brand.primary", "navy"}}}}));
}
