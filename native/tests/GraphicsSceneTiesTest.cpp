#include "graphics/GraphicsInstances.h"
#include "gtest/gtest.h"

#include <algorithm>
#include <functional>
#include <string>
#include <vector>

// Scene-tied graphics (graphics operate P3). Task 1: the tie fields on
// instance create and update, the snapshot and the automation scope check.
// Task 2: the Program scene funnel.

using corevideo::graphics::GraphicsInstances;
using corevideo::modules::ProgramFrame;
using corevideo::rpc::Json;

namespace {
Json requestFor(const std::string& instanceId, const std::string& type, Json::Object fields = {}) {
  fields["schemaVersion"] = 1;
  static int sequence = 0;
  fields["requestId"] = "ties-request-" + std::to_string(++sequence);
  fields["clientId"] = "test-client";
  fields["coreEpoch"] = "test-core";
  fields["instanceId"] = instanceId;
  if (!fields.count("expectedRevision")) fields["expectedRevision"] = 1;
  return Json::Object{{"type", type}, {"graphics", std::move(fields)}};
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
std::string reason(const GraphicsInstances& state) { return state.snapshot().get("lastResult")->getString("reason"); }
void drawProgram(GraphicsInstances& state) {
  ProgramFrame frame; frame.frameNumber = 1;
  for (const auto& item : state.snapshot().get("instances")->asArray())
    if (const auto program = item.getNumber("programRevision"); program > 0)
      frame.graphicsFacts.push_back({item.getString("instanceId"), uint64_t(program), "draw-submitted", ""});
  state.observe(frame);
}
std::vector<std::string> ids(const Json* array) {
  std::vector<std::string> out;
  if (array && array->isArray()) for (const auto& item : array->asArray()) out.push_back(item.asString());
  return out;
}
std::vector<std::string> occupancy(const GraphicsInstances& state, const std::string& slot) {
  const auto* slots = state.snapshot().get("slots");
  if (!slots) return {"<no slots>"};
  const auto* table = slots->get("occupancy");
  if (!table || !table->get(slot)) return {"<no " + slot + ">"};
  return ids(table->get(slot));
}
using Ids = std::vector<std::string>;

Json::Array strings(const std::vector<std::string>& values) {
  Json::Array out; for (const auto& value : values) out.emplace_back(value); return out;
}
// The slots test's compact-solid body: fields {name: id}, a `none` entrance
// and a 200 ms fade exit. An empty slot leaves the field out (absent = free).
Json::Object baseBody(const std::string& id, const std::string& slot) {
  Json::Object body{{"templateId", "compact-solid"}, {"templateVersion", 1},
      {"fields", Json::Object{{"name", id}}},
      {"animations", Json::Object{
          {"in", Json::Object{{"type", "none"}, {"direction", "left"}, {"easing", "linear"}, {"durationMs", 0}}},
          {"out", Json::Object{{"type", "fade"}, {"direction", "left"}, {"easing", "linear"}, {"durationMs", 200}}}}}};
  if (!slot.empty()) body["slot"] = slot;
  return body;
}
bool createWith(GraphicsInstances& state, const std::string& id, Json::Object body) {
  if (!state.apply(requestFor(id, "graphics-instance-create", std::move(body)))) return false;
  readyFor(state, id, uint64_t(rev(state, id)));
  return true;
}
bool createTied(GraphicsInstances& state, const std::string& id, const std::string& slot,
                std::vector<std::string> scenes, bool follow = true) {
  auto body = baseBody(id, slot);
  body["scope"] = "scene"; body["sceneIds"] = strings(scenes);
  if (follow) body["followScene"] = true;
  return createWith(state, id, std::move(body));
}
bool createGlobal(GraphicsInstances& state, const std::string& id, const std::string& slot,
                  std::vector<std::string> except = {}) {
  auto body = baseBody(id, slot);
  body["scope"] = "global";
  if (!except.empty()) body["exceptSceneIds"] = strings(except);
  return createWith(state, id, std::move(body));
}
bool showFor(GraphicsInstances& state, const std::string& id) {
  return state.apply(requestFor(id, "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", rev(state, id)}}));
}
bool tieUpdate(GraphicsInstances& state, const std::string& id, Json::Object tie) {
  tie["target"] = "cue"; tie["expectedRevision"] = rev(state, id);
  return state.apply(requestFor(id, "graphics-instance-update", std::move(tie)));
}
}  // namespace

TEST(GraphicsSceneTies, SingleSceneIdStillLoadsAsAOneElementSet) {
  GraphicsInstances state{"test-core"};
  auto body = baseBody("a", "");
  body["scope"] = "scene"; body["sceneId"] = "interview";
  ASSERT_TRUE(createWith(state, "a", std::move(body))) << reason(state);
  const auto& row = rowFor(state, "a");
  EXPECT_EQ(Ids{"interview"}, ids(row.get("sceneIds")));
  EXPECT_EQ("interview", row.getString("sceneId"));
  ASSERT_NE(nullptr, row.get("followScene"));
  EXPECT_FALSE(row.get("followScene")->asBool());
  EXPECT_EQ(Ids{}, ids(row.get("exceptSceneIds")));
  EXPECT_EQ("", row.getString("tieHold", "<missing>"));
  EXPECT_EQ("", row.getString("tieRefusal", "<missing>"));
}

TEST(GraphicsSceneTies, SceneIdsSetIsPublishedSortedAndSceneIdIsBlankForTwo) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(createTied(state, "a", "", {"panel", "interview"})) << reason(state);
  const auto& row = rowFor(state, "a");
  EXPECT_EQ((Ids{"interview", "panel"}), ids(row.get("sceneIds")));
  EXPECT_EQ("", row.getString("sceneId", "<missing>"));
  EXPECT_TRUE(row.get("followScene")->asBool());
  EXPECT_EQ("scene", row.getString("scope"));
}

TEST(GraphicsSceneTies, InvalidTieShapesAreRefused) {
  GraphicsInstances state{"test-core"};
  std::vector<std::pair<std::string, Json::Object>> cases;
  {
    auto body = baseBody("x", ""); body["scope"] = "scene"; body["sceneId"] = "interview";
    body["sceneIds"] = strings({"panel"});
    cases.emplace_back("sceneId with sceneIds", std::move(body));
  }
  {
    auto body = baseBody("x", ""); body["scope"] = "scene"; body["sceneIds"] = strings({"interview"});
    body["exceptSceneIds"] = strings({"slides"});
    cases.emplace_back("except on a scene-scoped instance", std::move(body));
  }
  {
    // (followScene on a global instance is valid since solo names S12: it follows every scene but the excepted ones.)
    auto body = baseBody("x", ""); body["scope"] = "global"; body["sceneIds"] = strings({"interview"});
    cases.emplace_back("sceneIds on a global instance", std::move(body));
  }
  {
    std::vector<std::string> many;
    for (int i = 0; i < 17; ++i) many.push_back("scene-" + std::to_string(i));
    auto body = baseBody("x", ""); body["scope"] = "scene"; body["sceneIds"] = strings(many);
    cases.emplace_back("17 ids", std::move(body));
  }
  {
    auto body = baseBody("x", ""); body["scope"] = "scene"; body["sceneIds"] = strings({"interview", "interview"});
    cases.emplace_back("duplicate id", std::move(body));
  }
  {
    auto body = baseBody("x", ""); body["scope"] = "scene"; body["sceneIds"] = strings({""});
    cases.emplace_back("empty-string id", std::move(body));
  }
  {
    auto body = baseBody("x", ""); body["scope"] = "scene"; body["sceneIds"] = "interview";
    cases.emplace_back("non-array sceneIds", std::move(body));
  }
  for (auto& [name, body] : cases) {
    EXPECT_FALSE(state.apply(requestFor("x", "graphics-instance-create", std::move(body)))) << name;
    EXPECT_EQ("invalid-scope", reason(state)) << name;
  }
  // 16 unique ids is the limit, and is accepted.
  std::vector<std::string> sixteen;
  for (int i = 0; i < 16; ++i) sixteen.push_back("scene-" + std::to_string(i));
  ASSERT_TRUE(createTied(state, "y", "", sixteen)) << reason(state);
  EXPECT_EQ(16u, ids(rowFor(state, "y").get("sceneIds")).size());
}

TEST(GraphicsSceneTies, GlobalRowCarriesExceptScenes) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(createGlobal(state, "g", "", {"slides"})) << reason(state);
  const auto& row = rowFor(state, "g");
  EXPECT_EQ(Ids{"slides"}, ids(row.get("exceptSceneIds")));
  EXPECT_EQ(Ids{}, ids(row.get("sceneIds")));
  EXPECT_EQ("", row.getString("sceneId", "<missing>"));
  EXPECT_EQ("global", row.getString("scope"));
}

TEST(GraphicsSceneTies, TieMetadataUpdateIsSeparateAndNeverTouchesProgram) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createGlobal(state, "a", "lower-third"));
  ASSERT_TRUE(showFor(state, "a")); drawProgram(state);
  ASSERT_EQ("on-air", rowFor(state, "a").getString("visibility"));
  const auto revision = rev(state, "a");
  const auto programRevision = rowFor(state, "a").getNumber("programRevision");

  ASSERT_TRUE(tieUpdate(state, "a", {{"scope", "scene"}, {"sceneIds", strings({"interview"})}, {"followScene", true}}))
      << reason(state);
  EXPECT_EQ("graphics-scene-tie-updated", reason(state));
  drawProgram(state);
  const auto& row = rowFor(state, "a");
  EXPECT_EQ(revision, row.getNumber("revision"));
  EXPECT_EQ(programRevision, row.getNumber("programRevision"));
  EXPECT_EQ("on-air", row.getString("visibility"));
  EXPECT_EQ("scene", row.getString("scope"));
  EXPECT_EQ(Ids{"interview"}, ids(row.get("sceneIds")));
  EXPECT_TRUE(row.get("followScene")->asBool());
  EXPECT_EQ(Ids{"a"}, occupancy(state, "lower-third"));
  EXPECT_EQ(Ids{}, ids(row.get("suspendedBy")));

  EXPECT_FALSE(tieUpdate(state, "a", {{"scope", "scene"}, {"sceneIds", strings({"interview"})}, {"followScene", true},
      {"fields", Json::Object{{"name", "other"}}}}));
  EXPECT_EQ("graphics-scene-tie-must-be-separate", reason(state));
  // Mixing with rack or slot metadata is refused too (checked before them).
  EXPECT_FALSE(tieUpdate(state, "a", {{"scope", "scene"}, {"sceneIds", strings({"interview"})}, {"label", "Other"}}));
  EXPECT_EQ("graphics-scene-tie-must-be-separate", reason(state));
  EXPECT_FALSE(tieUpdate(state, "a", {{"scope", "global"}, {"slot", "free"}}));
  EXPECT_EQ("graphics-scene-tie-must-be-separate", reason(state));
  // Only target "cue".
  EXPECT_FALSE(state.apply(requestFor("a", "graphics-instance-update",
      {{"target", "program"}, {"scope", "global"}, {"expectedRevision", rev(state, "a")}})));
  EXPECT_EQ("graphics-scene-tie-must-be-separate", reason(state));
  // An invalid shape on update is invalid-scope and changes nothing.
  EXPECT_FALSE(tieUpdate(state, "a", {{"scope", "global"}, {"sceneIds", strings({"panel"})}}));
  EXPECT_EQ("invalid-scope", reason(state));
  EXPECT_EQ(Ids{"interview"}, ids(rowFor(state, "a").get("sceneIds")));
  EXPECT_EQ(revision, rev(state, "a"));
}

TEST(GraphicsSceneTies, TieUpdateReplacesEveryTieField) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(createGlobal(state, "g", "", {"slides"}));
  ASSERT_TRUE(tieUpdate(state, "g", {{"scope", "global"}})) << reason(state);
  EXPECT_EQ(Ids{}, ids(rowFor(state, "g").get("exceptSceneIds")));
  ASSERT_TRUE(createTied(state, "t", "", {"interview", "panel"}));
  ASSERT_TRUE(tieUpdate(state, "t", {{"scope", "scene"}, {"sceneId", "intro"}})) << reason(state);
  const auto& row = rowFor(state, "t");
  EXPECT_EQ(Ids{"intro"}, ids(row.get("sceneIds")));
  EXPECT_EQ("intro", row.getString("sceneId"));
  EXPECT_FALSE(row.get("followScene")->asBool());
}

TEST(GraphicsSceneTies, AutomationRuleSceneMustBeInTheInstanceSceneIds) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(createTied(state, "t", "", {"interview", "panel"}));
  auto configure = [&](const std::string& sceneId, double expected) {
    const Json config = Json::Object{{"rules", Json::Array{Json::Object{{"id", "rule"}, {"instanceId", "t"}, {"sceneId", sceneId}}}}};
    return state.apply(requestFor("t", "graphics-automation-configure", {{"configuration", config}, {"expectedAutomationRevision", expected}}));
  };
  EXPECT_TRUE(configure("panel", 1)) << reason(state);
  EXPECT_FALSE(configure("intro", 2));
  EXPECT_EQ("graphics-automation-scope-or-family-conflict", reason(state));
}

// --- Task 2: the Program scene funnel (observeProgramScene -> planCut/applyCut) ---
namespace {
void cut(GraphicsInstances& state, const std::string& sceneId) { state.observeProgramScene(sceneId, true); }
const Json* sceneTies(const GraphicsInstances& state) { return state.snapshot().get("sceneTies"); }
const Json* lastCut(const GraphicsInstances& state) {
  const auto* ties = sceneTies(state);
  return ties ? ties->get("lastCut") : nullptr;
}
Ids cutList(const GraphicsInstances& state, const std::string& key) {
  const auto* value = lastCut(state);
  if (!value || !value->isObject()) return {"<no lastCut>"};
  if (!value->get(key)) return {"<no " + key + ">"};
  return ids(value->get(key));
}
std::string visibility(const GraphicsInstances& state, const std::string& id) {
  return rowFor(state, id).getString("visibility");
}
bool trigger(GraphicsInstances& state, const std::string& id, const std::string& action) {
  return state.apply(requestFor(id, "graphics-instance-trigger", {{"action", action}, {"expectedRevision", rev(state, id)}}));
}
// A 200 ms fade entrance is "entering" until it settles.
Json::Object withFadeIn(Json::Object body) {
  body["animations"] = Json::Object{
      {"in", Json::Object{{"type", "fade"}, {"direction", "left"}, {"easing", "linear"}, {"durationMs", 200}}},
      {"out", Json::Object{{"type", "fade"}, {"direction", "left"}, {"easing", "linear"}, {"durationMs", 200}}}};
  return body;
}
bool createLegacyScene(GraphicsInstances& state, const std::string& id, const std::string& slot,
                       const std::string& sceneId, bool fadeIn = false) {
  auto body = baseBody(id, slot);
  if (fadeIn) body = withFadeIn(std::move(body));
  body["scope"] = "scene"; body["sceneId"] = sceneId;
  return createWith(state, id, std::move(body));
}
bool hasLayer(const corevideo::modules::CompositorRenderPlan& plan, const std::string& id) {
  for (const auto& layer : plan.layers) if (layer.layerId == "graphics:" + id) return true;
  return false;
}
// Copied from GraphicsSlotsTest.cpp: two guests and one armed Automatic rule
// per lower third (`a` on zoom:44, `b` on zoom:45).
corevideo::modules::ZoomEngineParticipant participant(uint32_t id, const std::string& name) {
  corevideo::modules::ZoomEngineParticipant value;
  value.id = id; value.displayName = name; value.hasVideo = true; value.sourceGeneration = 1;
  return value;
}
corevideo::modules::VideoFrame videoFrame(const std::string& participantId) {
  corevideo::modules::VideoFrame frame;
  frame.participantId = participantId; frame.sourceGeneration = 1; frame.sourceEpoch = 1;
  frame.width = frame.pixelWidth = 1; frame.height = frame.pixelHeight = 1; frame.pixelStride = 4;
  frame.pixels = std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>{20, 40, 60, 255});
  return frame;
}
void armTwoGuestRules(GraphicsInstances& state) {
  state.observeSources({participant(44, "Ada"), participant(45, "Grace")}, 7, {videoFrame("44"), videoFrame("45")});
  const Json config = Json::Object{{"rules", Json::Array{
      Json::Object{{"id", "intro-a"}, {"instanceId", "a"}, {"sourceId", "zoom:44"}, {"dwellMs", 0}, {"durationMs", 0}},
      Json::Object{{"id", "intro-b"}, {"instanceId", "b"}, {"sourceId", "zoom:45"}, {"dwellMs", 0}, {"durationMs", 0}}}}};
  ASSERT_TRUE(state.apply(requestFor("a", "graphics-automation-configure", {{"configuration", config}, {"expectedAutomationRevision", 1}})));
  ASSERT_TRUE(state.apply(requestFor("a", "graphics-automation-control", {{"action", "set-mode"}, {"mode", "automatic"}})));
  const auto* automation = state.snapshot().get("automation");
  ASSERT_TRUE(state.apply(requestFor("a", "graphics-automation-control", {{"action", "arm"}, {"mode", "automatic"},
      {"expectedAutomationRevision", automation->getNumber("revision")}, {"expectedActivationRevision", automation->getNumber("activationRevision")}})));
}
void guestsDrawn(GraphicsInstances& state, std::initializer_list<const char*> participants) {
  ProgramFrame frame; frame.frameNumber = 1; frame.gpuComposed = true;
  for (const auto* id : participants) frame.graphicsFacts.push_back({std::string("source:") + id, 1, "source-draw-submitted", ""});
  state.observe(frame);
}
void prepareCurrent(GraphicsInstances& state, const std::string& id) { readyFor(state, id, uint64_t(rev(state, id))); }
}  // namespace

TEST(GraphicsSceneTies, FirstSceneLoadIsNotACut) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createTied(state, "t", "", {"intro"}));
  cut(state, "intro");
  EXPECT_EQ("hidden", visibility(state, "t"));
  ASSERT_NE(nullptr, sceneTies(state));
  EXPECT_EQ("intro", sceneTies(state)->getString("programSceneId"));
  ASSERT_NE(nullptr, lastCut(state));
  EXPECT_TRUE(lastCut(state)->isNull());
}

TEST(GraphicsSceneTies, CutIntoATiedSceneShowsTheTiedRow) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createTied(state, "t", "corner-tr", {"interview"}));
  cut(state, "intro");
  cut(state, "interview");
  drawProgram(state);
  EXPECT_EQ("on-air", visibility(state, "t"));
  EXPECT_EQ(Ids{"t"}, cutList(state, "entered"));
  ASSERT_TRUE(lastCut(state) && lastCut(state)->isObject());
  EXPECT_EQ("intro", lastCut(state)->getString("fromSceneId"));
  EXPECT_EQ("interview", lastCut(state)->getString("toSceneId"));
  EXPECT_EQ(1., lastCut(state)->getNumber("sequence"));
  EXPECT_EQ("interview", sceneTies(state)->getString("programSceneId"));
}

TEST(GraphicsSceneTies, CutAwayHidesTheTiedRowWithItsOwnExit) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createTied(state, "t", "corner-tr", {"interview"}));
  cut(state, "intro"); cut(state, "interview"); drawProgram(state);
  ASSERT_EQ("on-air", visibility(state, "t"));
  cut(state, "intro");
  EXPECT_EQ("exiting", visibility(state, "t"));
  EXPECT_EQ(Ids{"t"}, cutList(state, "exited"));
  EXPECT_EQ(Ids{}, cutList(state, "entered"));
  now = 250; state.observe({});
  EXPECT_EQ("hidden", visibility(state, "t"));
  EXPECT_EQ(0., rowFor(state, "t").getNumber("programRevision"));
}

TEST(GraphicsSceneTies, CutBetweenScenesTheRowTiesKeepsItOnAirWithoutReplay) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createTied(state, "t", "corner-tr", {"interview", "panel"}));
  cut(state, "intro"); cut(state, "interview"); drawProgram(state);
  ASSERT_EQ("on-air", visibility(state, "t"));
  const auto firstDraw = rowFor(state, "t").getNumber("firstDrawSubmittedFrame");
  ASSERT_GT(firstDraw, 0.);
  cut(state, "panel");
  EXPECT_EQ("on-air", visibility(state, "t"));
  EXPECT_EQ(firstDraw, rowFor(state, "t").getNumber("firstDrawSubmittedFrame"));
  EXPECT_EQ(Ids{}, cutList(state, "entered"));
  EXPECT_EQ(Ids{}, cutList(state, "exited"));
}

TEST(GraphicsSceneTies, ManualHideHoldsUntilTheNextEntryIntoTheSet) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createTied(state, "t", "corner-tr", {"interview", "panel"}));
  cut(state, "intro"); cut(state, "interview"); drawProgram(state);
  ASSERT_TRUE(trigger(state, "t", "hide")) << reason(state);
  EXPECT_EQ("hidden-until-entry", rowFor(state, "t").getString("tieHold"));
  now = 250; state.observe({});
  ASSERT_EQ("hidden", visibility(state, "t"));
  cut(state, "panel");
  EXPECT_EQ("hidden", visibility(state, "t"));
  EXPECT_EQ(Ids{}, cutList(state, "entered"));
  EXPECT_EQ("hidden-until-entry", rowFor(state, "t").getString("tieHold"));
  cut(state, "closing");
  EXPECT_EQ("", rowFor(state, "t").getString("tieHold"));
  EXPECT_EQ(Ids{}, cutList(state, "exited"));  // not on air, so no exit
  cut(state, "interview");
  EXPECT_EQ(Ids{"t"}, cutList(state, "entered"));
  drawProgram(state);
  EXPECT_EQ("on-air", visibility(state, "t"));
}

TEST(GraphicsSceneTies, ProgramClearHoldsTiedRowsInTheirScene) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createTied(state, "t", "corner-tr", {"interview", "panel"}));
  ASSERT_TRUE(createTied(state, "other", "corner-tl", {"closing"}));
  cut(state, "intro"); cut(state, "interview"); drawProgram(state);
  ASSERT_EQ("on-air", visibility(state, "t"));
  ASSERT_TRUE(state.apply(requestFor("t", "graphics-program-clear", {{"channel", "all"}}))) << reason(state);
  EXPECT_EQ("hidden", visibility(state, "t"));
  EXPECT_EQ("hidden-until-entry", rowFor(state, "t").getString("tieHold"));
  // A row whose scenes are not on Program is not held.
  EXPECT_EQ("", rowFor(state, "other").getString("tieHold"));
  cut(state, "panel");
  EXPECT_EQ("hidden", visibility(state, "t"));
  EXPECT_EQ(Ids{}, cutList(state, "entered"));
  cut(state, "intro");
  EXPECT_EQ("", rowFor(state, "t").getString("tieHold"));
  cut(state, "interview");
  EXPECT_EQ(Ids{"t"}, cutList(state, "entered"));
}

TEST(GraphicsSceneTies, GlobalRowHidesInItsExceptSceneAndReturnsOnExit) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createGlobal(state, "bug", "corner-tr", {"slides"}));
  cut(state, "intro");
  ASSERT_TRUE(showFor(state, "bug")); drawProgram(state);
  ASSERT_EQ("on-air", visibility(state, "bug"));
  const auto r = rowFor(state, "bug").getNumber("programRevision");
  ASSERT_GT(r, 0.);
  cut(state, "slides");
  EXPECT_EQ(Ids{"@scene"}, ids(rowFor(state, "bug").get("suspendedBy")));
  EXPECT_EQ(Ids{"bug"}, cutList(state, "held"));
  now = 250; state.observe({});
  EXPECT_EQ("suspended", visibility(state, "bug"));
  EXPECT_EQ(r, rowFor(state, "bug").getNumber("programRevision"));
  cut(state, "interview");
  drawProgram(state);
  EXPECT_EQ("on-air", visibility(state, "bug"));
  EXPECT_EQ(r, rowFor(state, "bug").getNumber("programRevision"));
  EXPECT_EQ(Ids{"bug"}, cutList(state, "restored"));
  EXPECT_EQ(Ids{}, ids(rowFor(state, "bug").get("suspendedBy")));
}

TEST(GraphicsSceneTies, ManualHideInAnExceptSceneDoesNotReturn) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createGlobal(state, "bug", "corner-tr", {"slides"}));
  cut(state, "intro");
  ASSERT_TRUE(showFor(state, "bug")); drawProgram(state);
  cut(state, "slides");
  now = 250; state.observe({});
  ASSERT_EQ("suspended", visibility(state, "bug"));
  ASSERT_TRUE(trigger(state, "bug", "hide")) << reason(state);
  EXPECT_EQ("hidden", visibility(state, "bug"));
  EXPECT_EQ(0., rowFor(state, "bug").getNumber("programRevision"));
  cut(state, "interview");
  EXPECT_EQ("hidden", visibility(state, "bug"));
  EXPECT_EQ(Ids{}, cutList(state, "restored"));
  EXPECT_EQ(0., rowFor(state, "bug").getNumber("programRevision"));
}

TEST(GraphicsSceneTies, OperatorShowInAnExceptSceneShows) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createGlobal(state, "bug", "corner-tr", {"slides"}));
  ASSERT_TRUE(createGlobal(state, "logo", "corner-tl", {"slides"}));
  cut(state, "intro"); cut(state, "slides");
  // Never on air: the except rule fires on entry only, so an operator Show shows.
  ASSERT_TRUE(showFor(state, "bug")) << reason(state);
  drawProgram(state);
  EXPECT_EQ("on-air", visibility(state, "bug"));
  EXPECT_EQ(Ids{}, ids(rowFor(state, "bug").get("suspendedBy")));
  // Held by a cut into slides: an operator Show drops the hold and shows it.
  cut(state, "intro");
  ASSERT_TRUE(showFor(state, "logo")); drawProgram(state);
  cut(state, "slides");
  now = 250; state.observe({});
  ASSERT_EQ("suspended", visibility(state, "logo"));
  ASSERT_TRUE(showFor(state, "logo")) << reason(state);
  drawProgram(state);
  EXPECT_EQ("on-air", visibility(state, "logo"));
  EXPECT_EQ(Ids{}, ids(rowFor(state, "logo").get("suspendedBy")));
}

TEST(GraphicsSceneTies, LegacySceneScopeKeepsItsProgramAndReturnsWithAnEntrance) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createLegacyScene(state, "cue", "corner-tr", "interview", true));
  cut(state, "intro"); cut(state, "interview");
  EXPECT_EQ(Ids{}, cutList(state, "entered"));  // legacy scope never auto-shows
  ASSERT_TRUE(showFor(state, "cue")) << reason(state);
  ProgramFrame eligible; eligible.frameNumber = 1;
  eligible.graphicsFacts.push_back({"cue", uint64_t(rowFor(state, "cue").getNumber("programRevision")), "composition-eligible", ""});
  state.observe(eligible);
  now = 250; state.observe({}); drawProgram(state);
  ASSERT_EQ("on-air", visibility(state, "cue"));
  const auto r = rowFor(state, "cue").getNumber("programRevision");
  cut(state, "intro");
  EXPECT_EQ(Ids{"cue"}, cutList(state, "held"));
  EXPECT_EQ(Ids{"@scene"}, ids(rowFor(state, "cue").get("suspendedBy")));
  now = 500; state.observe({});
  EXPECT_EQ("suspended", visibility(state, "cue"));
  EXPECT_EQ(r, rowFor(state, "cue").getNumber("programRevision"));
  cut(state, "interview");
  EXPECT_EQ(Ids{"cue"}, cutList(state, "restored"));
  EXPECT_EQ("entering", visibility(state, "cue"));
  now = 750; state.observe({});
  EXPECT_EQ("on-air", visibility(state, "cue"));
  EXPECT_EQ(r, rowFor(state, "cue").getNumber("programRevision"));
}

TEST(GraphicsSceneTies, LegacySceneScopeShownElsewhereStaysHeldUntilItsScene) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createLegacyScene(state, "cue", "corner-tr", "interview"));
  cut(state, "intro");
  ASSERT_TRUE(showFor(state, "cue")) << reason(state);
  EXPECT_EQ(Ids{"@scene"}, ids(rowFor(state, "cue").get("suspendedBy")));
  EXPECT_EQ("suspended", visibility(state, "cue"));
  EXPECT_GT(rowFor(state, "cue").getNumber("programRevision"), 0.);
  cut(state, "panel");
  EXPECT_EQ("suspended", visibility(state, "cue"));
  cut(state, "interview");
  EXPECT_EQ(Ids{"cue"}, cutList(state, "restored"));
  drawProgram(state);
  EXPECT_EQ("on-air", visibility(state, "cue"));
}

TEST(GraphicsSceneTies, LegacySceneScopeNeverAutoShowsOnEntry) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createLegacyScene(state, "cue", "corner-tr", "interview"));
  cut(state, "intro"); cut(state, "interview");
  EXPECT_EQ("hidden", visibility(state, "cue"));
  EXPECT_EQ(0., rowFor(state, "cue").getNumber("programRevision"));
  EXPECT_EQ(Ids{}, cutList(state, "entered"));
}

TEST(GraphicsSceneTies, TiedLowerThirdEnteringReplacesTheOnAirLowerThird) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createGlobal(state, "a", "lower-third"));
  ASSERT_TRUE(createTied(state, "t", "lower-third", {"interview"}));
  cut(state, "intro");
  ASSERT_TRUE(showFor(state, "a")); drawProgram(state);
  cut(state, "interview");
  EXPECT_EQ("t", rowFor(state, "a").getString("replacedBy"));
  EXPECT_EQ("scene-tie", rowFor(state, "a").getString("replacedVia"));
  EXPECT_EQ(Ids{"t"}, occupancy(state, "lower-third"));
  EXPECT_EQ(Ids{"t"}, cutList(state, "entered"));
}

TEST(GraphicsSceneTies, TwoTiedLowerThirdsEnteringTheFirstInRackOrderWins) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createTied(state, "t1", "lower-third", {"interview"}));
  ASSERT_TRUE(createTied(state, "t2", "lower-third", {"interview"}));
  ASSERT_EQ(0., rowFor(state, "t1").getNumber("rackOrder"));
  ASSERT_EQ(1., rowFor(state, "t2").getNumber("rackOrder"));
  cut(state, "intro"); cut(state, "interview"); drawProgram(state);
  EXPECT_EQ("on-air", visibility(state, "t1"));
  EXPECT_EQ("hidden", visibility(state, "t2"));
  EXPECT_EQ("graphics-tie-slot-taken", rowFor(state, "t2").getString("tieRefusal"));
  EXPECT_EQ(Ids{"t1"}, cutList(state, "entered"));
  EXPECT_EQ(Ids{"t2"}, cutList(state, "yielded"));
  EXPECT_EQ(Ids{"t1"}, occupancy(state, "lower-third"));
  // Rack order decides, not the instance id: t2 first wins the next entry and
  // its refusal clears.
  cut(state, "intro");
  now = 250; state.observe({});
  ASSERT_TRUE(state.apply(requestFor("t2", "graphics-instance-update",
      {{"target", "cue"}, {"rackOrder", 0}, {"expectedRevision", rev(state, "t2")}}))) << reason(state);
  cut(state, "interview");
  EXPECT_EQ(Ids{"t2"}, cutList(state, "entered"));
  EXPECT_EQ(Ids{"t1"}, cutList(state, "yielded"));
  EXPECT_EQ("", rowFor(state, "t2").getString("tieRefusal"));
}

TEST(GraphicsSceneTies, TiedLowerThirdEnteringUnderAFullScreenPresentsSuspended) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createGlobal(state, "fs", "full-screen"));
  ASSERT_TRUE(createTied(state, "t", "lower-third", {"interview"}));
  cut(state, "intro");
  ASSERT_TRUE(showFor(state, "fs")); drawProgram(state);
  cut(state, "interview");
  EXPECT_EQ(Ids{"t"}, cutList(state, "entered"));
  EXPECT_EQ(Ids{"fs"}, ids(rowFor(state, "t").get("suspendedBy")));
  EXPECT_EQ("suspended", visibility(state, "t"));
  EXPECT_GT(rowFor(state, "t").getNumber("programRevision"), 0.);
}

TEST(GraphicsSceneTies, SuspendedTiedGraphicIsClearedNotExitedOnCutAway) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createGlobal(state, "fs", "full-screen"));
  ASSERT_TRUE(createTied(state, "t", "lower-third", {"interview"}));
  cut(state, "intro");
  ASSERT_TRUE(showFor(state, "fs")); drawProgram(state);
  cut(state, "interview");
  ASSERT_EQ("suspended", visibility(state, "t"));
  cut(state, "intro");
  EXPECT_EQ(Ids{"t"}, cutList(state, "exited"));
  EXPECT_EQ("hidden", visibility(state, "t"));
  EXPECT_EQ(0., rowFor(state, "t").getNumber("programRevision"));
  EXPECT_EQ(Ids{}, ids(rowFor(state, "t").get("suspendedBy")));
  EXPECT_EQ("on-air", visibility(state, "fs"));
}

TEST(GraphicsSceneTies, EnteringTieBeatsAReturningGlobalInTheSameSlot) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createGlobal(state, "bug", "corner-tr", {"slides"}));
  ASSERT_TRUE(createTied(state, "t", "corner-tr", {"interview"}));
  cut(state, "intro");
  ASSERT_TRUE(showFor(state, "bug")); drawProgram(state);
  cut(state, "slides");
  now = 250; state.observe({});
  ASSERT_EQ("suspended", visibility(state, "bug"));
  cut(state, "interview");
  EXPECT_EQ(0., rowFor(state, "bug").getNumber("programRevision"));
  EXPECT_EQ(Ids{"bug"}, cutList(state, "cleared"));
  EXPECT_EQ(Ids{}, cutList(state, "restored"));
  EXPECT_EQ("", rowFor(state, "bug").getString("replacedBy"));  // cleared, never restored then evicted
  drawProgram(state);
  EXPECT_EQ("on-air", visibility(state, "t"));
  EXPECT_EQ(Ids{"t"}, occupancy(state, "corner-tr"));
}

TEST(GraphicsSceneTies, TiedDraftNotYetReadyEntersWhenPrepared) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  auto body = baseBody("t", "corner-tr");
  body["scope"] = "scene"; body["sceneIds"] = strings({"interview"}); body["followScene"] = true;
  ASSERT_TRUE(state.apply(requestFor("t", "graphics-instance-create", std::move(body)))) << reason(state);
  cut(state, "intro"); cut(state, "interview");
  EXPECT_TRUE(rowFor(state, "t").get("showPending")->asBool());
  EXPECT_EQ(Ids{"t"}, cutList(state, "entered"));
  readyFor(state, "t", uint64_t(rev(state, "t")));
  drawProgram(state);
  EXPECT_EQ("on-air", visibility(state, "t"));
}

TEST(GraphicsSceneTies, TiedRowWithAnEmptyRequiredFieldReportsTheShowRefusal) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  auto body = baseBody("t", "corner-tr");
  body["fields"] = Json::Object{{"name", ""}};
  body["scope"] = "scene"; body["sceneIds"] = strings({"interview"}); body["followScene"] = true;
  ASSERT_TRUE(state.apply(requestFor("t", "graphics-instance-create", std::move(body)))) << reason(state);
  cut(state, "intro"); cut(state, "interview");
  EXPECT_EQ("hidden", visibility(state, "t"));
  EXPECT_FALSE(rowFor(state, "t").get("showPending")->asBool());
  EXPECT_EQ("required-field-empty", rowFor(state, "t").getString("tieRefusal"));
  EXPECT_EQ(Ids{}, cutList(state, "entered"));
  EXPECT_EQ(Ids{"t"}, cutList(state, "yielded"));
}

TEST(GraphicsSceneTies, TiedGraphicsComposeDownstreamOfTheSceneTransition) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createTied(state, "t", "corner-tr", {"interview"}));
  cut(state, "intro"); cut(state, "interview"); drawProgram(state);
  ASSERT_EQ("on-air", visibility(state, "t"));
  corevideo::modules::CompositorRenderPlan plan; plan.sceneId = "interview";
  state.append(plan, false, {}, GraphicsInstances::ScopePass::Scene);
  EXPECT_FALSE(hasLayer(plan, "t"));
  state.append(plan, false, {}, GraphicsInstances::ScopePass::Global);
  EXPECT_TRUE(hasLayer(plan, "t"));
  // The plan's scene id no longer filters Program: the outgoing scene of a
  // transition composes the same downstream graphics.
  corevideo::modules::CompositorRenderPlan other; other.sceneId = "elsewhere";
  state.append(other, false, {}, GraphicsInstances::ScopePass::Global);
  EXPECT_TRUE(hasLayer(other, "t"));
}

TEST(GraphicsSceneTies, EditingTiesOnAnOnAirRowLeavesProgramCompositionUntilTheNextCut) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createGlobal(state, "a", "corner-tr"));
  cut(state, "intro");
  ASSERT_TRUE(showFor(state, "a")); drawProgram(state);
  ASSERT_TRUE(tieUpdate(state, "a", {{"scope", "scene"}, {"sceneIds", strings({"interview"})}, {"followScene", true}}))
      << reason(state);
  corevideo::modules::CompositorRenderPlan plan; plan.sceneId = "intro";
  state.append(plan, false, {}, GraphicsInstances::ScopePass::Global);
  EXPECT_TRUE(hasLayer(plan, "a"));
  EXPECT_EQ("on-air", visibility(state, "a"));
  cut(state, "panel");
  EXPECT_EQ(Ids{"a"}, cutList(state, "exited"));
  now = 250; state.observe({});
  corevideo::modules::CompositorRenderPlan after; after.sceneId = "panel";
  state.append(after, false, {}, GraphicsInstances::ScopePass::Global);
  EXPECT_FALSE(hasLayer(after, "a"));
}

TEST(GraphicsSceneTies, PreviewDrawsOnlyCuesTiedToThePreviewScene) {
  // A legacy scene-scoped cue draws on Preview only on its scenes (the Take into
  // another scene presents it held). A follow-scene row's cue rides the Take into
  // any scene (the rider exemption), so Preview draws it there too (final review C1).
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createLegacyScene(state, "t", "corner-tr", "interview"));
  ASSERT_TRUE(state.apply(requestFor("t", "graphics-instance-cue", {{"expectedRevision", rev(state, "t")}}))) << reason(state);
  corevideo::modules::CompositorRenderPlan plan; plan.sceneId = "intro";
  state.append(plan, true);
  EXPECT_FALSE(hasLayer(plan, "t"));
  plan.sceneId = "interview";
  state.append(plan, true);
  EXPECT_TRUE(hasLayer(plan, "t"));
  ASSERT_TRUE(createTied(state, "f", "corner-tl", {"interview"}));
  ASSERT_TRUE(state.apply(requestFor("f", "graphics-instance-cue", {{"expectedRevision", rev(state, "f")}}))) << reason(state);
  corevideo::modules::CompositorRenderPlan other; other.sceneId = "intro";
  state.append(other, true);
  EXPECT_TRUE(hasLayer(other, "f"));
}

TEST(GraphicsSceneTies, UnsettledAndRepeatedObservationsAreNotCuts) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createTied(state, "t", "corner-tr", {"interview"}));
  cut(state, "intro");
  state.observeProgramScene("interview", false);
  ASSERT_NE(nullptr, sceneTies(state));
  EXPECT_EQ("intro", sceneTies(state)->getString("programSceneId"));
  EXPECT_EQ("hidden", visibility(state, "t"));
  cut(state, "intro");
  ASSERT_NE(nullptr, lastCut(state));
  EXPECT_TRUE(lastCut(state)->isNull());
  cut(state, "interview");
  EXPECT_EQ(1., lastCut(state)->getNumber("sequence"));
  cut(state, "interview");
  EXPECT_EQ(1., lastCut(state)->getNumber("sequence"));
}

TEST(GraphicsSceneTies, AutomationCannotEvictAnEnteredTie) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createGlobal(state, "a", "lower-third")); ASSERT_TRUE(createGlobal(state, "b", "lower-third"));
  ASSERT_TRUE(createTied(state, "t", "lower-third", {"interview"}));
  cut(state, "intro"); cut(state, "interview"); drawProgram(state);
  ASSERT_EQ("on-air", visibility(state, "t"));
  armTwoGuestRules(state);
  guestsDrawn(state, {"44"});
  prepareCurrent(state, "a");
  EXPECT_EQ(0., rowFor(state, "a").getNumber("programRevision"));
  EXPECT_EQ("graphics-slot-held-by-operator-graphic", rowFor(state, "a").getString("slotRefusal"));
  EXPECT_EQ(Ids{"t"}, occupancy(state, "lower-third"));
}

TEST(GraphicsSceneTies, AutomationShowInAnExceptScenePresentsHeld) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createGlobal(state, "a", "lower-third", {"slides"})); ASSERT_TRUE(createGlobal(state, "b", "lower-third"));
  cut(state, "intro"); cut(state, "slides");
  armTwoGuestRules(state);
  guestsDrawn(state, {"44"});
  prepareCurrent(state, "a");
  EXPECT_GT(rowFor(state, "a").getNumber("programRevision"), 0.);
  EXPECT_EQ(Ids{"@scene"}, ids(rowFor(state, "a").get("suspendedBy")));
  EXPECT_EQ("suspended", visibility(state, "a"));
  // Leaving the except scene returns it.
  cut(state, "interview");
  EXPECT_EQ(Ids{"a"}, cutList(state, "restored"));
  EXPECT_EQ(Ids{}, ids(rowFor(state, "a").get("suspendedBy")));
}

// Fix round 1: a row playing its exit is absent for entry (coordinator ruling).
TEST(GraphicsSceneTies, CutBackWhileTheExitPlaysReentersTheTiedRow) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createTied(state, "t", "corner-tr", {"interview"}));
  cut(state, "intro"); cut(state, "interview"); drawProgram(state);
  ASSERT_EQ("on-air", visibility(state, "t"));
  const auto r = rowFor(state, "t").getNumber("programRevision");
  cut(state, "intro");
  ASSERT_EQ("exiting", visibility(state, "t"));
  now = 100;
  cut(state, "interview");
  EXPECT_EQ(Ids{"t"}, cutList(state, "entered"));
  EXPECT_EQ(Ids{"t"}, occupancy(state, "corner-tr"));
  EXPECT_EQ(r, rowFor(state, "t").getNumber("programRevision"));  // same revision: no flash, no new instance
  now = 500; state.observe({});
  EXPECT_EQ("on-air", visibility(state, "t"));
  EXPECT_EQ(r, rowFor(state, "t").getNumber("programRevision"));
  corevideo::modules::CompositorRenderPlan plan; plan.sceneId = "interview";
  state.append(plan, false, {}, GraphicsInstances::ScopePass::Global);
  EXPECT_EQ(1, std::count_if(plan.layers.begin(), plan.layers.end(),
      [](const auto& layer) { return layer.layerId == "graphics:t"; }));
  // Leaving again exits it once more.
  cut(state, "intro");
  EXPECT_EQ(Ids{"t"}, cutList(state, "exited"));
}

TEST(GraphicsSceneTies, CutBackAfterTheExitFinishedReentersTheTiedRow) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createTied(state, "t", "corner-tr", {"interview"}));
  cut(state, "intro"); cut(state, "interview"); drawProgram(state);
  cut(state, "intro");
  now = 250; state.observe({});
  ASSERT_EQ("hidden", visibility(state, "t"));
  ASSERT_EQ(0., rowFor(state, "t").getNumber("programRevision"));
  cut(state, "interview");
  EXPECT_EQ(Ids{"t"}, cutList(state, "entered"));
  drawProgram(state);
  EXPECT_EQ("on-air", visibility(state, "t"));
}

TEST(GraphicsSceneTies, RowHiddenInsideItsSetStaysDownWhileItsExitPlays) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createTied(state, "t", "corner-tr", {"interview", "panel"}));
  cut(state, "intro"); cut(state, "interview"); drawProgram(state);
  ASSERT_TRUE(trigger(state, "t", "hide")) << reason(state);
  ASSERT_EQ("exiting", visibility(state, "t"));
  now = 100;
  cut(state, "panel");  // ruling 2: hidden until the next entry into the set
  EXPECT_EQ(Ids{}, cutList(state, "entered"));
  EXPECT_EQ(Ids{}, cutList(state, "exited"));
  now = 500; state.observe({});
  EXPECT_EQ("hidden", visibility(state, "t"));
  EXPECT_EQ("hidden-until-entry", rowFor(state, "t").getString("tieHold"));
}

TEST(GraphicsSceneTies, GlobalRowExitingFromAHideIsNotHeldByAnExceptCut) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createGlobal(state, "bug", "corner-tr", {"slides"}));
  cut(state, "intro");
  ASSERT_TRUE(showFor(state, "bug")); drawProgram(state);
  ASSERT_TRUE(trigger(state, "bug", "hide"));
  cut(state, "slides");
  EXPECT_EQ(Ids{}, cutList(state, "held"));
  now = 500; state.observe({});
  EXPECT_EQ(0., rowFor(state, "bug").getNumber("programRevision"));
}

// --- Task 3: Take precedence (riders), layout Takes, graphics-cut-ties ---
namespace {
bool cueFor(GraphicsInstances& state, const std::string& id, Json::Object extra = {}) {
  extra["expectedRevision"] = rev(state, id);
  return state.apply(requestFor(id, "graphics-instance-cue", std::move(extra)));
}
bool cutTies(GraphicsInstances& state, Json::Object body) {
  return state.apply(requestFor("", "graphics-cut-ties", std::move(body)));
}
const Json* nextCut(const GraphicsInstances& state) {
  const auto* ties = sceneTies(state);
  return ties ? ties->get("nextCut") : nullptr;
}
}  // namespace

TEST(GraphicsSceneTies, TakeRiderWinsOverATiedGraphicInAnInteractingSlot) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createTied(state, "t", "lower-third", {"interview"}));
  ASSERT_TRUE(createGlobal(state, "c", "lower-third"));
  cut(state, "intro");
  ASSERT_TRUE(cueFor(state, "c")) << reason(state);
  state.promoteCuedForTake();
  cut(state, "interview");
  drawProgram(state);
  EXPECT_EQ("on-air", visibility(state, "c"));
  EXPECT_EQ("hidden", visibility(state, "t"));
  EXPECT_EQ("graphics-tie-yielded-to-take", rowFor(state, "t").getString("tieRefusal"));
  EXPECT_EQ("", rowFor(state, "t").getString("replacedBy"));  // no exit was drawn
  EXPECT_EQ("", rowFor(state, "c").getString("replacedBy"));
  EXPECT_EQ(Ids{}, cutList(state, "entered"));
  EXPECT_EQ(Ids{"t"}, cutList(state, "yielded"));
  EXPECT_EQ(Ids{"c"}, occupancy(state, "lower-third"));
}

TEST(GraphicsSceneTies, TakeRiderIsExemptFromTheCutAwayExit) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createTied(state, "c", "corner-tr", {"intro"}));
  cut(state, "intro");  // first scene: not a cut
  ASSERT_TRUE(cueFor(state, "c")) << reason(state);
  state.promoteCuedForTake();
  cut(state, "interview");
  drawProgram(state);
  EXPECT_EQ("on-air", visibility(state, "c"));
  EXPECT_EQ(Ids{}, cutList(state, "exited"));
  // Riders never leak: the next cut applies the tie again.
  cut(state, "panel");
  EXPECT_EQ(Ids{"c"}, cutList(state, "exited"));
}

TEST(GraphicsSceneTies, TakeRiderIsExemptFromItsExceptHold) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createGlobal(state, "c", "corner-tr", {"interview"}));
  cut(state, "intro");
  ASSERT_TRUE(cueFor(state, "c")) << reason(state);
  state.promoteCuedForTake();
  cut(state, "interview");
  drawProgram(state);
  EXPECT_EQ("on-air", visibility(state, "c"));
  EXPECT_EQ(Ids{}, ids(rowFor(state, "c").get("suspendedBy")));
  EXPECT_EQ(Ids{}, cutList(state, "held"));
}

TEST(GraphicsSceneTies, TakeLeavesNonInteractingTiesEntering) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createGlobal(state, "c", "lower-third"));
  ASSERT_TRUE(createTied(state, "t", "corner-tr", {"interview"}));
  cut(state, "intro");
  ASSERT_TRUE(cueFor(state, "c")) << reason(state);
  state.promoteCuedForTake();
  cut(state, "interview");
  drawProgram(state);
  EXPECT_EQ("on-air", visibility(state, "c"));
  EXPECT_EQ("on-air", visibility(state, "t"));
  EXPECT_EQ(Ids{"t"}, cutList(state, "entered"));
  EXPECT_EQ(Ids{}, cutList(state, "yielded"));
}

TEST(GraphicsSceneTies, LayoutTakeWithPlayOutOthersSuppressesTieEntries) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createGlobal(state, "c", "lower-third"));
  ASSERT_TRUE(createTied(state, "t", "corner-tr", {"interview"}));
  cut(state, "intro");
  ASSERT_TRUE(cueFor(state, "c", {{"cueOwner", "op-1"}})) << reason(state);
  const std::vector<GraphicsInstances::LayoutCue> cues{{"c", uint64_t(rev(state, "c"))}};
  ASSERT_TRUE(state.commitLayoutTake("op-1", cues, true));
  cut(state, "interview");
  drawProgram(state);
  EXPECT_EQ("on-air", visibility(state, "c"));
  EXPECT_EQ("hidden", visibility(state, "t"));
  EXPECT_EQ("graphics-tie-suppressed-by-layout", rowFor(state, "t").getString("tieRefusal"));
  EXPECT_EQ(Ids{}, cutList(state, "entered"));
  EXPECT_EQ(Ids{"t"}, cutList(state, "yielded"));
}

TEST(GraphicsSceneTies, LayoutTakeWithoutPlayOutOthersLetsTiesEnterAndLayoutCuesWin) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createGlobal(state, "c", "lower-third"));
  ASSERT_TRUE(createTied(state, "t1", "lower-third", {"interview"}));
  ASSERT_TRUE(createTied(state, "t2", "corner-tr", {"interview"}));
  cut(state, "intro");
  ASSERT_TRUE(cueFor(state, "c", {{"cueOwner", "op-1"}})) << reason(state);
  const std::vector<GraphicsInstances::LayoutCue> cues{{"c", uint64_t(rev(state, "c"))}};
  ASSERT_TRUE(state.commitLayoutTake("op-1", cues, false));
  cut(state, "interview");
  drawProgram(state);
  EXPECT_EQ("on-air", visibility(state, "c"));
  EXPECT_EQ("hidden", visibility(state, "t1"));
  EXPECT_EQ("graphics-tie-yielded-to-take", rowFor(state, "t1").getString("tieRefusal"));
  EXPECT_EQ("on-air", visibility(state, "t2"));
  EXPECT_EQ(Ids{"t2"}, cutList(state, "entered"));
  EXPECT_EQ(Ids{"t1"}, cutList(state, "yielded"));
  EXPECT_EQ(Ids{"c"}, occupancy(state, "lower-third"));
}

TEST(GraphicsSceneTies, CutTiesSuppressOnlyTheNextCutIntoThatScene) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createTied(state, "t", "corner-tr", {"interview"}));
  cut(state, "intro");
  ASSERT_NE(nullptr, nextCut(state));
  EXPECT_EQ("", nextCut(state)->getString("sceneId", "<missing>"));
  ASSERT_TRUE(cutTies(state, {{"sceneId", "interview"}, {"suppressEntries", true}})) << reason(state);
  EXPECT_EQ("graphics-cut-ties-set", reason(state));
  EXPECT_EQ("interview", nextCut(state)->getString("sceneId"));
  EXPECT_TRUE(nextCut(state)->get("suppressEntries")->asBool());
  EXPECT_EQ("hidden", visibility(state, "t"));  // Program is unchanged
  cut(state, "interview");
  EXPECT_EQ(Ids{}, cutList(state, "entered"));
  EXPECT_EQ("graphics-tie-suppressed-by-layout", rowFor(state, "t").getString("tieRefusal"));
  EXPECT_EQ("", nextCut(state)->getString("sceneId", "<missing>"));
  EXPECT_FALSE(nextCut(state)->get("suppressEntries")->asBool());
  cut(state, "intro");
  cut(state, "interview");
  EXPECT_EQ(Ids{"t"}, cutList(state, "entered"));
  // Any cut clears it: a cut elsewhere first spends the suppression.
  cut(state, "intro");
  now = 500; state.observe({});
  ASSERT_TRUE(cutTies(state, {{"sceneId", "interview"}, {"suppressEntries", true}})) << reason(state);
  cut(state, "panel");
  cut(state, "interview");
  EXPECT_EQ(Ids{"t"}, cutList(state, "entered"));
}

TEST(GraphicsSceneTies, CutTiesShapesAreValidated) {
  GraphicsInstances state{"test-core"};
  const std::vector<std::pair<std::string, Json::Object>> cases{
      {"missing suppressEntries", {{"sceneId", "interview"}}},
      {"missing sceneId", {{"suppressEntries", true}}},
      {"suppressEntries not bool", {{"sceneId", "interview"}, {"suppressEntries", "yes"}}},
      {"sceneId not string", {{"sceneId", 5}, {"suppressEntries", true}}},
      {"sceneId too long", {{"sceneId", std::string(257, 'a')}, {"suppressEntries", true}}},
      {"blank scene suppressing", {{"sceneId", ""}, {"suppressEntries", true}}}};
  for (const auto& [name, body] : cases) {
    EXPECT_FALSE(cutTies(state, body)) << name;
    EXPECT_EQ("invalid-cut-ties", reason(state)) << name;
  }
  EXPECT_FALSE(cutTies(state, {{"sceneId", "interview"}, {"suppressEntries", true}, {"extra", 1}}));
  EXPECT_EQ("unsupported-request-field", reason(state));
  ASSERT_TRUE(cutTies(state, {{"sceneId", "interview"}, {"suppressEntries", false}})) << reason(state);
  EXPECT_EQ("interview", nextCut(state)->getString("sceneId"));
  ASSERT_TRUE(cutTies(state, {{"sceneId", ""}, {"suppressEntries", false}})) << reason(state);
  EXPECT_EQ("graphics-cut-ties-set", reason(state));
  EXPECT_EQ("", nextCut(state)->getString("sceneId", "<missing>"));
}

TEST(GraphicsSceneTies, RidersAreDroppedWhenTheTakeDoesNotChangeTheScene) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createTied(state, "c", "corner-tr", {"intro"}));
  cut(state, "intro");
  ASSERT_TRUE(cueFor(state, "c")) << reason(state);
  state.promoteCuedForTake();
  state.observeProgramScene("intro", true);  // the Take kept the scene
  drawProgram(state);
  cut(state, "interview");
  EXPECT_EQ(Ids{"c"}, cutList(state, "exited"));
}

TEST(GraphicsSceneTies, UnsettledObservationKeepsRidersForTheDeferredCut) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createTied(state, "c", "corner-tr", {"intro"}));
  cut(state, "intro");
  ASSERT_TRUE(cueFor(state, "c")) << reason(state);
  state.promoteCuedForTake();
  state.observeProgramScene("intro", false);  // cold-media hold
  state.observeProgramScene("interview", true);
  drawProgram(state);
  EXPECT_EQ("on-air", visibility(state, "c"));
  EXPECT_EQ(Ids{}, cutList(state, "exited"));
}

// Scene ties (P3 Task 4): Preview shows the tied graphics the cut will bring,
// built from the same planCut as the cut itself.
namespace {
void preview(GraphicsInstances& state, const std::string& sceneId) { state.observePreviewScene(sceneId); }
bool tiePreview(const GraphicsInstances& state, const std::string& id) {
  const auto* value = rowFor(state, id).get("tiePreview");
  return value && value->isBool() && value->asBool();
}
Ids previewed(const GraphicsInstances& state) {
  Ids out;
  for (const auto& item : state.snapshot().get("instances")->asArray())
    if (const auto* value = item.get("tiePreview"); value && value->isBool() && value->asBool())
      out.push_back(item.getString("instanceId"));
  std::sort(out.begin(), out.end());
  return out;
}
Ids sorted(Ids values) { std::sort(values.begin(), values.end()); return values; }

// One Preview-vs-cut case: `arrange` leaves Program on its scene and Preview
// on "interview"; `expected` is the set of rows Preview projects.
struct PreviewCase {
  std::string name;
  std::function<void(GraphicsInstances&, double&)> arrange;
  Ids expected;
};
std::vector<PreviewCase> previewCases() {
  return {
      {"entering tied row", [](GraphicsInstances& state, double&) {
         ASSERT_TRUE(createTied(state, "t", "corner-tr", {"interview"}));
         cut(state, "intro");
         preview(state, "interview");
       }, Ids{"t"}},
      {"on air and tied to both scenes", [](GraphicsInstances& state, double&) {
         ASSERT_TRUE(createTied(state, "t", "corner-tr", {"intro", "interview"}));
         cut(state, "panel"); cut(state, "intro"); drawProgram(state);
         ASSERT_EQ("on-air", visibility(state, "t"));
         preview(state, "interview");
       }, Ids{}},
      {"yields to a ready rideTake cue", [](GraphicsInstances& state, double&) {
         ASSERT_TRUE(createTied(state, "t", "lower-third", {"interview"}));
         ASSERT_TRUE(createGlobal(state, "c", "lower-third"));
         cut(state, "intro");
         ASSERT_TRUE(cueFor(state, "c")) << reason(state);
         preview(state, "interview");
       }, Ids{}},
      {"non-interacting cue leaves it entering", [](GraphicsInstances& state, double&) {
         ASSERT_TRUE(createTied(state, "t", "corner-tr", {"interview"}));
         ASSERT_TRUE(createGlobal(state, "c", "lower-third"));
         cut(state, "intro");
         ASSERT_TRUE(cueFor(state, "c")) << reason(state);
         preview(state, "interview");
       }, Ids{"t"}},
      {"graphics-cut-ties suppresses", [](GraphicsInstances& state, double&) {
         ASSERT_TRUE(createTied(state, "t", "corner-tr", {"interview"}));
         cut(state, "intro");
         preview(state, "interview");
         ASSERT_TRUE(cutTies(state, {{"sceneId", "interview"}, {"suppressEntries", true}})) << reason(state);
       }, Ids{}},
      {"tieHold within the set", [](GraphicsInstances& state, double& now) {
         ASSERT_TRUE(createTied(state, "t", "corner-tr", {"intro", "interview"}));
         cut(state, "panel"); cut(state, "intro"); drawProgram(state);
         ASSERT_TRUE(trigger(state, "t", "hide")) << reason(state);
         now = 250; state.observe({});
         ASSERT_EQ("hidden-until-entry", rowFor(state, "t").getString("tieHold"));
         preview(state, "interview");
       }, Ids{}},
      {"rack order: the first tied Lower third wins", [](GraphicsInstances& state, double&) {
         ASSERT_TRUE(createTied(state, "t1", "lower-third", {"interview"}));
         ASSERT_TRUE(createTied(state, "t2", "lower-third", {"interview"}));
         cut(state, "intro");
         preview(state, "interview");
       }, Ids{"t1"}},
  };
}
}  // namespace

TEST(GraphicsSceneTies, PreviewShowsEnteringTiedRowsAsCues) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createTied(state, "t", "corner-tr", {"interview"}));
  cut(state, "intro");
  EXPECT_FALSE(tiePreview(state, "t"));
  preview(state, "interview");
  EXPECT_TRUE(tiePreview(state, "t"));
  EXPECT_EQ("interview", sceneTies(state)->getString("previewSceneId"));
  corevideo::modules::CompositorRenderPlan plan; plan.sceneId = "interview";
  state.append(plan, true);
  EXPECT_TRUE(hasLayer(plan, "t"));
  // Program is untouched: the projection is Preview only.
  corevideo::modules::CompositorRenderPlan program; program.sceneId = "intro";
  state.append(program, false, {}, GraphicsInstances::ScopePass::Global);
  EXPECT_FALSE(hasLayer(program, "t"));
  EXPECT_EQ("hidden", visibility(state, "t"));
  // Preview on the Program scene, or on a scene the row does not tie: nothing.
  preview(state, "intro");
  EXPECT_FALSE(tiePreview(state, "t"));
  corevideo::modules::CompositorRenderPlan same; same.sceneId = "intro";
  state.append(same, true);
  EXPECT_FALSE(hasLayer(same, "t"));
  preview(state, "panel");
  EXPECT_FALSE(tiePreview(state, "t"));
}

TEST(GraphicsSceneTies, PreviewNeedsAPreparedDraftAndARealCueWins) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  auto body = baseBody("t", "corner-tr");
  body["scope"] = "scene"; body["sceneIds"] = strings({"interview"}); body["followScene"] = true;
  ASSERT_TRUE(state.apply(requestFor("t", "graphics-instance-create", std::move(body)))) << reason(state);
  cut(state, "intro");
  preview(state, "interview");
  EXPECT_TRUE(tiePreview(state, "t"));  // the cut would enter it (pending)
  corevideo::modules::CompositorRenderPlan plan; plan.sceneId = "interview";
  state.append(plan, true);
  EXPECT_FALSE(hasLayer(plan, "t"));  // nothing prepared to draw yet
  prepareCurrent(state, "t");
  corevideo::modules::CompositorRenderPlan ready; ready.sceneId = "interview";
  state.append(ready, true);
  EXPECT_TRUE(hasLayer(ready, "t"));
  // A real cue of the row wins over the projected draft: one layer, the cue.
  ASSERT_TRUE(cueFor(state, "t")) << reason(state);
  corevideo::modules::CompositorRenderPlan cued; cued.sceneId = "interview";
  state.append(cued, true);
  EXPECT_EQ(1, std::count_if(cued.layers.begin(), cued.layers.end(), [](const auto& layer) { return layer.layerId == "graphics:t"; }));
}

TEST(GraphicsSceneTies, PreviewOmitsStayingYieldedSuppressedAndHeldRows) {
  for (const auto& item : previewCases()) {
    if (item.expected == Ids{"t"} || item.name.rfind("rack", 0) == 0) continue;
    double now = 0;
    GraphicsInstances state{"test-core", [&] { return now; }};
    item.arrange(state, now);
    EXPECT_FALSE(tiePreview(state, "t")) << item.name;
    corevideo::modules::CompositorRenderPlan plan; plan.sceneId = "interview";
    state.append(plan, true);
    EXPECT_FALSE(hasLayer(plan, "t")) << item.name;
  }
}

TEST(GraphicsSceneTies, PreviewProjectionEqualsTheCut) {
  for (const auto& item : previewCases()) {
    double now = 0;
    GraphicsInstances state{"test-core", [&] { return now; }};
    item.arrange(state, now);
    const auto before = previewed(state);
    EXPECT_EQ(sorted(item.expected), before) << item.name;
    state.promoteCuedForTake();
    cut(state, "interview");
    EXPECT_EQ(before, sorted(cutList(state, "entered"))) << item.name;
  }
}

TEST(GraphicsSceneTies, TiedDraftIsPreparedWhileItsSceneIsOnPreview) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  auto body = baseBody("t", "corner-tr");
  body["scope"] = "scene"; body["sceneIds"] = strings({"interview"}); body["followScene"] = true;
  ASSERT_TRUE(state.apply(requestFor("t", "graphics-instance-create", std::move(body)))) << reason(state);
  cut(state, "intro");
  preview(state, "interview");
  corevideo::modules::CompositorRenderPlan plan; plan.sceneId = "intro";
  state.append(plan, false);
  EXPECT_TRUE(std::any_of(plan.graphicsPreparations.begin(), plan.graphicsPreparations.end(),
      [](const auto& layer) { return layer.layerId == "graphics:t"; }));
  EXPECT_FALSE(rowFor(state, "t").get("cued")->asBool());
}

TEST(GraphicsSceneTies, CutTiesClearWhenPreviewMovesToAnotherScene) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createTied(state, "t", "corner-tr", {"interview", "panel"}));
  cut(state, "intro");
  preview(state, "interview");
  ASSERT_TRUE(cutTies(state, {{"sceneId", "interview"}, {"suppressEntries", true}})) << reason(state);
  EXPECT_FALSE(tiePreview(state, "t"));
  preview(state, "interview");  // a repeat of the same Preview keeps it
  EXPECT_EQ("interview", nextCut(state)->getString("sceneId"));
  preview(state, "panel");  // Preview moved: the armed suppression is dropped
  EXPECT_EQ("", nextCut(state)->getString("sceneId", "<missing>"));
  EXPECT_FALSE(nextCut(state)->get("suppressEntries")->asBool());
  EXPECT_TRUE(tiePreview(state, "t"));
  preview(state, "interview");
  EXPECT_TRUE(tiePreview(state, "t"));
  cut(state, "interview");
  EXPECT_EQ(Ids{"t"}, cutList(state, "entered"));
}

// Scene ties (P3 fix round 2): the core decides which tied rows stay on air through the cut. planCut emits the stay set; publish() projects
// it like tiePreview and each row reports `tieStays`. Not staying: rows a PlayOutOthers layout plays out, and rows that clash with a rider.
namespace {
bool tieStays(const GraphicsInstances& state, const std::string& id) {
  const auto* value = rowFor(state, id).get("tieStays");
  return value && value->isBool() && value->asBool();
}
Ids staying(const GraphicsInstances& state) {
  Ids out;
  for (const auto& item : state.snapshot().get("instances")->asArray())
    if (const auto* value = item.get("tieStays"); value && value->isBool() && value->asBool()) out.push_back(item.getString("instanceId"));
  std::sort(out.begin(), out.end());
  return out;
}
struct StayCase {
  std::string name;
  std::function<void(GraphicsInstances&, double&)> arrange;
  Ids expected;
};
std::vector<StayCase> stayCases() {
  return {
      {"plain stay", [](GraphicsInstances& state, double&) {
         ASSERT_TRUE(createTied(state, "t", "corner-tr", {"intro", "interview"}));
         cut(state, "panel"); cut(state, "intro"); drawProgram(state);
         preview(state, "interview");
       }, Ids{"t"}},
      {"PlayOutOthers suppresses: not staying", [](GraphicsInstances& state, double&) {
         ASSERT_TRUE(createTied(state, "t", "corner-tr", {"intro", "interview"}));
         cut(state, "panel"); cut(state, "intro"); drawProgram(state);
         preview(state, "interview");
         ASSERT_TRUE(cutTies(state, {{"sceneId", "interview"}, {"suppressEntries", true}})) << reason(state);
       }, Ids{}},
      {"a rider in the slot: not staying", [](GraphicsInstances& state, double&) {
         ASSERT_TRUE(createTied(state, "t", "lower-third", {"intro", "interview"}));
         ASSERT_TRUE(createGlobal(state, "c", "lower-third"));
         cut(state, "panel"); cut(state, "intro"); drawProgram(state);
         ASSERT_TRUE(cueFor(state, "c")) << reason(state);
         preview(state, "interview");
       }, Ids{}},
      {"a rider in another slot: still staying", [](GraphicsInstances& state, double&) {
         ASSERT_TRUE(createTied(state, "t", "corner-tr", {"intro", "interview"}));
         ASSERT_TRUE(createGlobal(state, "c", "lower-third"));
         cut(state, "panel"); cut(state, "intro"); drawProgram(state);
         ASSERT_TRUE(cueFor(state, "c")) << reason(state);
         preview(state, "interview");
       }, Ids{"t"}},
      {"tied to the Program scene only: leaves, not staying", [](GraphicsInstances& state, double&) {
         ASSERT_TRUE(createTied(state, "t", "corner-tr", {"intro"}));
         cut(state, "panel"); cut(state, "intro"); drawProgram(state);
         preview(state, "interview");
       }, Ids{}},
      {"held down by a manual Hide: not present, not staying", [](GraphicsInstances& state, double& now) {
         ASSERT_TRUE(createTied(state, "t", "corner-tr", {"intro", "interview"}));
         cut(state, "panel"); cut(state, "intro"); drawProgram(state);
         ASSERT_TRUE(trigger(state, "t", "hide")) << reason(state);
         now = 250; state.observe({});
         preview(state, "interview");
       }, Ids{}},
      {"an entering tie in an interacting slot replaces it: not staying", [](GraphicsInstances& state, double&) {
         ASSERT_TRUE(createTied(state, "t", "lower-third", {"intro", "interview"}));
         ASSERT_TRUE(createTied(state, "b", "lower-third", {"interview"}));
         cut(state, "panel"); cut(state, "intro"); drawProgram(state);
         preview(state, "interview");
       }, Ids{}},
      {"an entering tie in another slot: still staying", [](GraphicsInstances& state, double&) {
         ASSERT_TRUE(createTied(state, "t", "corner-tr", {"intro", "interview"}));
         ASSERT_TRUE(createTied(state, "b", "lower-third", {"interview"}));
         cut(state, "panel"); cut(state, "intro"); drawProgram(state);
         preview(state, "interview");
       }, Ids{"t"}},
      {"Preview on the Program scene: nothing stays", [](GraphicsInstances& state, double&) {
         ASSERT_TRUE(createTied(state, "t", "corner-tr", {"intro", "interview"}));
         cut(state, "panel"); cut(state, "intro"); drawProgram(state);
         preview(state, "intro");
       }, Ids{}},
  };
}
}  // namespace

TEST(GraphicsSceneTies, CoreReportsWhichTiedRowsStayThroughTheCut) {
  for (const auto& item : stayCases()) {
    double now = 0;
    GraphicsInstances state{"test-core", [&] { return now; }};
    item.arrange(state, now);
    EXPECT_EQ(sorted(item.expected), staying(state)) << item.name;
    EXPECT_FALSE(tiePreview(state, "t")) << item.name;  // a staying row never also enters
  }
}

TEST(GraphicsSceneTies, RowsReportedStayingAreStillOnAirAfterTheCut) {
  std::vector<StayCase> cases = stayCases();
  for (auto& item : previewCases()) cases.push_back({"preview case: " + item.name, item.arrange, {}});
  for (const auto& item : cases) {
    double now = 0;
    GraphicsInstances state{"test-core", [&] { return now; }};
    item.arrange(state, now);
    const auto before = staying(state);
    if (item.name.rfind("preview case", 0) != 0) EXPECT_EQ(sorted(item.expected), before) << item.name;
    state.promoteCuedForTake();
    cut(state, "interview");
    for (const auto& id : before) {
      EXPECT_EQ("on-air", visibility(state, id)) << item.name << ": " << id;
      EXPECT_GT(rowFor(state, id).getNumber("programRevision"), 0) << item.name << ": " << id;
    }
    for (const auto& id : cutList(state, "exited")) EXPECT_EQ(0, std::count(before.begin(), before.end(), id)) << item.name << ": " << id << " exited";
  }
}

TEST(GraphicsSceneTies, StayingIsClearedWhenPreviewMovesOrTheCutHappens) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createTied(state, "t", "corner-tr", {"intro", "interview"}));
  cut(state, "panel"); cut(state, "intro"); drawProgram(state);
  preview(state, "interview");
  ASSERT_TRUE(tieStays(state, "t"));
  preview(state, "panel");
  EXPECT_FALSE(tieStays(state, "t"));
  preview(state, "interview");
  EXPECT_TRUE(tieStays(state, "t"));
  cut(state, "interview");
  EXPECT_FALSE(tieStays(state, "t"));  // Preview is now the Program scene
}

// P3 final review fixes. C1: a legacy scene-scoped cue (the Design workspace's
// scope:"scene", no followScene) that rides a Take keeps its meaning (visible
// only in its scenes) whether the Take presented it before or after the scene
// changed, and Preview draws a rider exactly when the Take will show it.
namespace {
bool previewDraws(GraphicsInstances& state, const std::string& sceneId, const std::string& id) {
  corevideo::modules::CompositorRenderPlan plan; plan.sceneId = sceneId;
  state.append(plan, true);
  return hasLayer(plan, id);
}
bool programDraws(GraphicsInstances& state, const std::string& sceneId, const std::string& id) {
  corevideo::modules::CompositorRenderPlan plan; plan.sceneId = sceneId;
  state.append(plan, false, {}, GraphicsInstances::ScopePass::Global);
  return hasLayer(plan, id) && visibility(state, id) == "on-air";
}
// One rider case: `arrange` leaves Program on its scene, Preview on `to` and
// `id` cued to ride the Take; `shown` is whether the Take into `to` shows it.
struct RiderCase {
  std::string name, to, id;
  std::function<void(GraphicsInstances&)> arrange;
  bool shown;
};
std::vector<RiderCase> riderCases() {
  return {
      {"legacy cue taken into its own scene", "interview", "cue", [](GraphicsInstances& state) {
         ASSERT_TRUE(createLegacyScene(state, "cue", "corner-tr", "interview"));
         cut(state, "panel"); cut(state, "intro");
         preview(state, "interview");
         ASSERT_TRUE(cueFor(state, "cue")) << reason(state);
       }, true},
      {"legacy cue taken out of its scene", "intro", "cue", [](GraphicsInstances& state) {
         ASSERT_TRUE(createLegacyScene(state, "cue", "corner-tr", "interview"));
         cut(state, "panel"); cut(state, "interview");
         preview(state, "intro");
         ASSERT_TRUE(cueFor(state, "cue")) << reason(state);
       }, false},
      {"legacy cue taken between two other scenes", "panel", "cue", [](GraphicsInstances& state) {
         ASSERT_TRUE(createLegacyScene(state, "cue", "corner-tr", "interview"));
         cut(state, "slides"); cut(state, "intro");
         preview(state, "panel");
         ASSERT_TRUE(cueFor(state, "cue")) << reason(state);
       }, false},
      {"follow row cued while Preview is on a scene it does not tie", "panel", "t", [](GraphicsInstances& state) {
         ASSERT_TRUE(createTied(state, "t", "corner-tr", {"interview"}));
         cut(state, "slides"); cut(state, "intro");
         preview(state, "panel");
         ASSERT_TRUE(cueFor(state, "t")) << reason(state);
       }, true},
  };
}
}  // namespace

TEST(GraphicsSceneTies, LegacySceneCueRidingATakeIntoItsSceneIsOnProgram) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createLegacyScene(state, "cue", "corner-tr", "interview"));
  cut(state, "panel"); cut(state, "intro");
  preview(state, "interview");
  ASSERT_TRUE(cueFor(state, "cue")) << reason(state);
  ASSERT_TRUE(previewDraws(state, "interview", "cue"));
  // begin-take-transition runs before load-scene-graph: presented while Program is still on intro.
  state.promoteCuedForTake();
  cut(state, "interview");
  drawProgram(state);
  EXPECT_EQ(Ids{}, ids(rowFor(state, "cue").get("suspendedBy")));
  EXPECT_TRUE(programDraws(state, "interview", "cue"));
  EXPECT_EQ(Ids{"cue"}, cutList(state, "restored"));
}

TEST(GraphicsSceneTies, LegacySceneCueRidingATakeOutOfItsSceneIsHeld) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createLegacyScene(state, "cue", "corner-tr", "interview"));
  cut(state, "panel"); cut(state, "interview");
  preview(state, "intro");
  ASSERT_TRUE(cueFor(state, "cue")) << reason(state);
  EXPECT_FALSE(previewDraws(state, "intro", "cue"));
  state.promoteCuedForTake();
  cut(state, "intro");
  EXPECT_EQ(Ids{"@scene"}, ids(rowFor(state, "cue").get("suspendedBy")));
  EXPECT_EQ(Ids{"cue"}, cutList(state, "held"));
  now = 500; state.observe({});
  EXPECT_EQ("suspended", visibility(state, "cue"));
  EXPECT_FALSE(programDraws(state, "intro", "cue"));
  // It keeps today's meaning: back in its scene it returns.
  cut(state, "interview");
  EXPECT_EQ(Ids{"cue"}, cutList(state, "restored"));
}

TEST(GraphicsSceneTies, LegacySceneCuePresentedAfterTheSceneChangeKeepsItsMeaning) {
  // The Take's presentation after load-scene-graph (the order does not matter).
  for (const bool into : {true, false}) {
    double now = 0;
    GraphicsInstances state{"test-core", [&] { return now; }};
    ASSERT_TRUE(createLegacyScene(state, "cue", "corner-tr", "interview"));
    cut(state, "panel"); cut(state, into ? "intro" : "interview");
    ASSERT_TRUE(cueFor(state, "cue")) << reason(state);
    cut(state, into ? "interview" : "intro");
    state.promoteCuedForTake();
    drawProgram(state);
    now = 500; state.observe({}); drawProgram(state);
    EXPECT_EQ(into ? Ids{} : Ids{"@scene"}, ids(rowFor(state, "cue").get("suspendedBy"))) << into;
    EXPECT_EQ(into, programDraws(state, into ? "interview" : "intro", "cue")) << into;
  }
}

TEST(GraphicsSceneTies, PreviewOfATakeRiderEqualsProgramAfterTheCut) {
  for (const auto& item : riderCases()) {
    double now = 0;
    GraphicsInstances state{"test-core", [&] { return now; }};
    item.arrange(state);
    const bool previewed = previewDraws(state, item.to, item.id);
    EXPECT_EQ(item.shown, previewed) << item.name;
    state.promoteCuedForTake();
    cut(state, item.to);
    drawProgram(state);
    now = 500; state.observe({}); drawProgram(state);
    EXPECT_EQ(previewed, programDraws(state, item.to, item.id)) << item.name;
  }
}

// I1: among entering ties the shell's rail order wins (tieOrder, sent with the
// tie fields), not the order the instances happened to be created in.
TEST(GraphicsSceneTies, EnteringTiesFollowTheRailOrderNotCreationOrder) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  auto second = baseBody("b", "lower-third");
  second["scope"] = "scene"; second["sceneIds"] = strings({"interview"}); second["followScene"] = true; second["tieOrder"] = 1;
  ASSERT_TRUE(createWith(state, "b", std::move(second))) << reason(state);  // created first, second on the rail
  auto first = baseBody("a", "lower-third");
  first["scope"] = "scene"; first["sceneIds"] = strings({"interview"}); first["followScene"] = true; first["tieOrder"] = 0;
  ASSERT_TRUE(createWith(state, "a", std::move(first))) << reason(state);
  EXPECT_EQ(1., rowFor(state, "b").getNumber("tieOrder", -1));
  EXPECT_EQ(0., rowFor(state, "a").getNumber("tieOrder", -1));
  cut(state, "intro");
  preview(state, "interview");
  EXPECT_EQ(Ids{"a"}, previewed(state));
  cut(state, "interview");
  EXPECT_EQ(Ids{"a"}, cutList(state, "entered"));
  EXPECT_EQ(Ids{"b"}, cutList(state, "yielded"));
  EXPECT_EQ("graphics-tie-slot-taken", rowFor(state, "b").getString("tieRefusal"));
  // A rail move travels as tie metadata (full replacement) and decides the next entry.
  cut(state, "intro");
  now = 250; state.observe({});
  ASSERT_TRUE(tieUpdate(state, "b", {{"scope", "scene"}, {"sceneIds", strings({"interview"})}, {"followScene", true}, {"tieOrder", 0}})) << reason(state);
  ASSERT_TRUE(tieUpdate(state, "a", {{"scope", "scene"}, {"sceneIds", strings({"interview"})}, {"followScene", true}, {"tieOrder", 1}})) << reason(state);
  cut(state, "interview");
  EXPECT_EQ(Ids{"b"}, cutList(state, "entered"));
  EXPECT_EQ(Ids{"a"}, cutList(state, "yielded"));
}

TEST(GraphicsSceneTies, TieOrderIsValidatedAndTravelsWithTheTieFields) {
  GraphicsInstances state{"test-core"};
  for (const auto& bad : std::vector<Json>{Json(-1), Json(1.5), Json("1"), Json(65536)}) {
    auto body = baseBody("x", ""); body["scope"] = "scene"; body["sceneIds"] = strings({"interview"}); body["followScene"] = true;
    body["tieOrder"] = bad;
    EXPECT_FALSE(state.apply(requestFor("x", "graphics-instance-create", std::move(body)))) << bad.stringify();
    EXPECT_EQ("invalid-scope", reason(state)) << bad.stringify();
  }
  ASSERT_TRUE(createTied(state, "t", "", {"interview"}));
  EXPECT_EQ(0., rowFor(state, "t").getNumber("tieOrder", -1));  // absent = 0
  // tieOrder is tie metadata: alone it is an incomplete tie update.
  EXPECT_FALSE(tieUpdate(state, "t", {{"tieOrder", 3}}));
  EXPECT_EQ("invalid-scope", reason(state));
  // ...and never mixes with other updates.
  EXPECT_FALSE(state.apply(requestFor("t", "graphics-instance-update",
      {{"target", "cue"}, {"tieOrder", 3}, {"fields", Json::Object{{"name", "x"}}}, {"expectedRevision", rev(state, "t")}})));
  EXPECT_EQ("graphics-scene-tie-must-be-separate", reason(state));
  // A tie update that omits it resets it (full replacement).
  ASSERT_TRUE(tieUpdate(state, "t", {{"scope", "scene"}, {"sceneIds", strings({"interview"})}, {"followScene", true}, {"tieOrder", 3}}));
  EXPECT_EQ(3., rowFor(state, "t").getNumber("tieOrder", -1));
  ASSERT_TRUE(tieUpdate(state, "t", {{"scope", "scene"}, {"sceneIds", strings({"interview"})}, {"followScene", true}}));
  EXPECT_EQ(0., rowFor(state, "t").getNumber("tieOrder", -1));
}

// I2: a row an entering tie will replace does not "stay".
TEST(GraphicsSceneTies, ARowAnEnteringTieReplacesIsNotReportedStaying) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createTied(state, "t", "lower-third", {"intro", "interview"}));
  ASSERT_TRUE(createTied(state, "b", "lower-third", {"interview"}));
  cut(state, "panel"); cut(state, "intro"); drawProgram(state);
  ASSERT_EQ("on-air", visibility(state, "t"));
  preview(state, "interview");
  EXPECT_TRUE(tiePreview(state, "b"));
  EXPECT_FALSE(tieStays(state, "t"));
  cut(state, "interview");
  EXPECT_EQ(Ids{"b"}, cutList(state, "entered"));
  EXPECT_EQ("b", rowFor(state, "t").getString("replacedBy"));
}

// P3 residual: a content refresh (the shell's C2 refresh of an armed row) that
// reaches the core after a cut entered the row but before it was prepared must
// not drop the entry: the row re-prepares and still enters, with the edit.
TEST(GraphicsSceneTies, ARefreshOfAnEnteringUnpreparedRowKeepsTheEntry) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  auto body = baseBody("t", "corner-tr");
  body["scope"] = "scene"; body["sceneIds"] = strings({"interview"}); body["followScene"] = true;
  ASSERT_TRUE(state.apply(requestFor("t", "graphics-instance-create", std::move(body)))) << reason(state);
  cut(state, "intro"); cut(state, "interview");
  ASSERT_TRUE(rowFor(state, "t").get("showPending")->asBool());
  ASSERT_EQ(Ids{"t"}, cutList(state, "entered"));
  // The refresh: a cue-target content update of the undrawn instance.
  ASSERT_TRUE(state.apply(requestFor("t", "graphics-instance-update",
      {{"target", "cue"}, {"fields", Json::Object{{"name", "Ada Lovelace"}}}, {"expectedRevision", rev(state, "t")}}))) << reason(state);
  EXPECT_EQ("revision-accepted", reason(state));
  EXPECT_TRUE(rowFor(state, "t").get("showPending")->asBool()) << "the entry survives the refresh";
  const auto refreshed = rev(state, "t");
  readyFor(state, "t", uint64_t(refreshed));
  drawProgram(state);
  EXPECT_EQ("on-air", visibility(state, "t"));
  EXPECT_EQ(refreshed, rowFor(state, "t").getNumber("programRevision"));  // the edit is what entered
  EXPECT_EQ("", rowFor(state, "t").getString("tieRefusal"));
}

TEST(GraphicsSceneTies, AnOperatorPendingShowIsStillDroppedByAnEdit) {
  // Unchanged: an operator Show names the revision it was pressed for.
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  auto body = baseBody("g", "corner-tr");
  body["scope"] = "global";
  ASSERT_TRUE(state.apply(requestFor("g", "graphics-instance-create", std::move(body)))) << reason(state);
  cut(state, "intro");
  ASSERT_TRUE(showFor(state, "g")) << reason(state);
  ASSERT_TRUE(rowFor(state, "g").get("showPending")->asBool());
  ASSERT_TRUE(state.apply(requestFor("g", "graphics-instance-update",
      {{"target", "cue"}, {"fields", Json::Object{{"name", "Other"}}}, {"expectedRevision", rev(state, "g")}}))) << reason(state);
  EXPECT_FALSE(rowFor(state, "g").get("showPending")->asBool());
}

// ---- Owner defect 2026-12-02: a Tile names tie change for the scene on Program takes effect at once ----
// The shell sends graphics-group-trigger {action:"follow"} after the new ties reached the plates: every member is judged against the scene
// on Program now, by the cut's own rules (enter when it follows and is not up, unless held down; exit when it no longer follows). Other
// scenes keep "enter at cut".
namespace {
bool createPlateTie(GraphicsInstances& state, const std::string& id, std::vector<std::string> except) {
  auto body = baseBody(id, "tile-names");
  body["slotGroup"] = "names"; body["scope"] = "global"; body["followScene"] = true;
  if (!except.empty()) body["exceptSceneIds"] = strings(except);
  return createWith(state, id, std::move(body));
}
Json groupFor(const std::string& action) {
  static int sequence = 0;
  return Json::Object{{"type", "graphics-group-trigger"}, {"graphics", Json::Object{
      {"schemaVersion", 1}, {"requestId", "follow-request-" + std::to_string(++sequence)}, {"clientId", "test-client"},
      {"coreEpoch", "test-core"}, {"slotGroup", "names"}, {"action", action}}}};
}
const Json& lastOf(const GraphicsInstances& state) { return *state.snapshot().get("lastResult"); }
bool exceptAll(GraphicsInstances& state, const std::string& id, std::vector<std::string> except) {
  Json::Object tie{{"scope", "global"}, {"followScene", true}};
  tie["exceptSceneIds"] = strings(except);
  return tieUpdate(state, id, std::move(tie));
}
}  // namespace

TEST(GraphicsSceneTies, FollowEntersPlatesWhenNamesTurnOnForTheProgramScene) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createPlateTie(state, "p1", {"wall"}));
  ASSERT_TRUE(createPlateTie(state, "p2", {"wall"}));
  cut(state, "intro"); cut(state, "wall");  // the owner's cut into the excepted wall: no names
  ASSERT_EQ("hidden", visibility(state, "p1"));
  // Names on for the wall: the ties alone still change nothing (the cut rule) ...
  ASSERT_TRUE(exceptAll(state, "p1", {})) << reason(state);
  ASSERT_TRUE(exceptAll(state, "p2", {})) << reason(state);
  EXPECT_EQ("hidden", visibility(state, "p1"));
  // ... and the follow applies them to the scene on Program now, with no cut.
  ASSERT_TRUE(state.apply(groupFor("follow"))) << reason(state);
  EXPECT_EQ("graphics-group-followed", reason(state));
  EXPECT_EQ((Ids{"p1", "p2"}), ids(lastOf(state).get("shown")));
  drawProgram(state);
  EXPECT_EQ("on-air", visibility(state, "p1"));
  EXPECT_EQ("on-air", visibility(state, "p2"));
  EXPECT_EQ("wall", sceneTies(state)->getString("programSceneId"));
  EXPECT_EQ(1., lastCut(state)->getNumber("sequence")) << "no cut was made";
}

TEST(GraphicsSceneTies, FollowExitsPlatesWhenNamesTurnOffForTheProgramScene) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createPlateTie(state, "p1", {}));
  cut(state, "intro"); cut(state, "wall"); drawProgram(state);
  ASSERT_EQ("on-air", visibility(state, "p1"));
  ASSERT_TRUE(exceptAll(state, "p1", {"wall"})) << reason(state);
  EXPECT_EQ("on-air", visibility(state, "p1"));
  ASSERT_TRUE(state.apply(groupFor("follow"))) << reason(state);
  EXPECT_EQ(Ids{"p1"}, ids(lastOf(state).get("hidden")));
  EXPECT_EQ("exiting", visibility(state, "p1"));
  now = 250; state.observe({});
  EXPECT_EQ("hidden", visibility(state, "p1"));
  EXPECT_EQ("", rowFor(state, "p1").getString("tieHold"));
  // Back on: they enter again at once.
  ASSERT_TRUE(exceptAll(state, "p1", {})) << reason(state);
  ASSERT_TRUE(state.apply(groupFor("follow"))) << reason(state);
  drawProgram(state);
  EXPECT_EQ("on-air", visibility(state, "p1"));
}

TEST(GraphicsSceneTies, FollowKeepsTheOperatorsHideHold) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createPlateTie(state, "p1", {}));
  cut(state, "intro"); cut(state, "wall"); drawProgram(state);
  ASSERT_TRUE(state.apply(groupFor("hide"))) << reason(state);  // the operator's Hide inside the row's scenes: held down
  now = 250; state.observe({});
  ASSERT_EQ("hidden", visibility(state, "p1"));
  ASSERT_TRUE(state.apply(groupFor("follow"))) << reason(state);
  EXPECT_EQ(Ids{"p1"}, ids(lastOf(state).get("heldDown")));
  EXPECT_EQ(Ids{}, ids(lastOf(state).get("shown")));
  EXPECT_EQ("hidden", visibility(state, "p1"));
  EXPECT_EQ("hidden-until-entry", rowFor(state, "p1").getString("tieHold"));
}

TEST(GraphicsSceneTies, FollowLeavesAnOnAirPlateAloneAndNeedsAProgramScene) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createPlateTie(state, "p1", {}));
  EXPECT_FALSE(state.apply(groupFor("follow")));
  EXPECT_EQ("graphics-group-no-program-scene", reason(state));
  cut(state, "intro"); cut(state, "wall"); drawProgram(state);
  const auto program = rowFor(state, "p1").getNumber("programRevision");
  const auto firstDraw = rowFor(state, "p1").getNumber("firstDrawSubmittedFrame");
  ASSERT_TRUE(state.apply(groupFor("follow"))) << reason(state);
  EXPECT_EQ(Ids{}, ids(lastOf(state).get("shown")));
  EXPECT_EQ(Ids{}, ids(lastOf(state).get("hidden")));
  EXPECT_EQ(program, rowFor(state, "p1").getNumber("programRevision"));
  EXPECT_EQ(firstDraw, rowFor(state, "p1").getNumber("firstDrawSubmittedFrame")) << "no replayed entrance";
  // excludeIds make no sense with a follow.
  auto body = groupFor("follow").get("graphics")->asObject(); body["excludeIds"] = Json::Array{"p1"};
  EXPECT_FALSE(state.apply(Json::Object{{"type", "graphics-group-trigger"}, {"graphics", body}}));
  EXPECT_EQ("invalid-group-trigger", reason(state));
}

// --- Smart move (#1421): the entrance gate and the Clear phase's exit time ---
namespace {
// A corner row tied Only in `scenes`, with a 200 ms fade entrance and a
// `exitMs` fade exit.
bool createTiedMotion(GraphicsInstances& state, const std::string& id, std::vector<std::string> scenes,
                      double exitMs = 200, const std::string& slot = "corner-tr") {
  auto body = baseBody(id, slot);
  body["animations"] = Json::Object{
      {"in", Json::Object{{"type", "fade"}, {"direction", "left"}, {"easing", "linear"}, {"durationMs", 200}}},
      {"out", Json::Object{{"type", "fade"}, {"direction", "left"}, {"easing", "linear"}, {"durationMs", exitMs}}}};
  body["scope"] = "scene"; body["sceneIds"] = strings(scenes); body["followScene"] = true;
  return createWith(state, id, std::move(body));
}
bool programHas(const GraphicsInstances& state, const std::string& id) {
  corevideo::modules::CompositorRenderPlan plan; plan.sceneId = "any";
  state.append(plan, false, {}, GraphicsInstances::ScopePass::Global);
  return hasLayer(plan, id);
}
}  // namespace

TEST(GraphicsSceneTies, HeldEntrancesAreNotDrawnUntilReleased) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createTiedMotion(state, "t", {"interview"}));
  cut(state, "intro");
  state.holdEntrances();
  EXPECT_TRUE(state.entrancesHeld());
  cut(state, "interview");
  EXPECT_EQ(Ids{"t"}, cutList(state, "entered"));
  EXPECT_GT(rowFor(state, "t").getNumber("programRevision"), 0.) << "the held entrance is on Program";
  EXPECT_TRUE(rowFor(state, "t").get("entranceHeld")->asBool());
  EXPECT_FALSE(programHas(state, "t")) << "a held entrance was drawn";
  const auto entrancesBefore = rowFor(state, "t").getNumber("entrances");
  now = 400; state.observe({});
  EXPECT_FALSE(programHas(state, "t")) << "a held entrance was drawn after a tick";
  EXPECT_GT(rowFor(state, "t").getNumber("programRevision"), 0.) << "the tick retired a held entrance";
  EXPECT_EQ(entrancesBefore, rowFor(state, "t").getNumber("entrances")) << "the entrance started while held";
  state.releaseEntrances();
  EXPECT_FALSE(state.entrancesHeld());
  EXPECT_FALSE(rowFor(state, "t").get("entranceHeld")->asBool());
  EXPECT_TRUE(programHas(state, "t"));
  EXPECT_EQ("entering", visibility(state, "t"));
  EXPECT_EQ(entrancesBefore + 1, rowFor(state, "t").getNumber("entrances"));
  state.releaseEntrances();  // idempotent
  EXPECT_EQ(entrancesBefore + 1, rowFor(state, "t").getNumber("entrances"));
  now = 700; drawProgram(state);
  EXPECT_EQ("on-air", visibility(state, "t"));
}

TEST(GraphicsSceneTies, AManualShowWhileHeldIsShownAtOnce) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createGlobal(state, "m", "corner-tl"));
  cut(state, "intro");
  state.holdEntrances();
  ASSERT_TRUE(showFor(state, "m")) << reason(state);
  EXPECT_FALSE(rowFor(state, "m").get("entranceHeld")->asBool());
  EXPECT_TRUE(programHas(state, "m")) << "a manual Show was held by the Smart move gate";
}

TEST(GraphicsSceneTies, AHeldTakeRiderIsDrawnOnlyAfterRelease) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createGlobal(state, "c", "lower-third"));
  cut(state, "intro");
  ASSERT_TRUE(cueFor(state, "c")) << reason(state);
  state.holdEntrances();
  state.promoteCuedForTake();
  cut(state, "interview");
  EXPECT_GT(rowFor(state, "c").getNumber("programRevision"), 0.);
  EXPECT_FALSE(programHas(state, "c"));
  state.releaseEntrances();
  EXPECT_TRUE(programHas(state, "c"));
}

TEST(GraphicsSceneTies, AHeldEntranceCutAwayIsClearedWithoutAnExit) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createTiedMotion(state, "t", {"interview"}));
  ASSERT_TRUE(createTiedMotion(state, "both", {"intro", "interview"}));
  cut(state, "intro"); cut(state, "interview"); cut(state, "intro");
  now = 1000; state.observe({});
  state.holdEntrances();
  cut(state, "interview");  // t enters, held
  ASSERT_TRUE(rowFor(state, "t").get("entranceHeld")->asBool());
  now = 1050;
  cut(state, "intro");  // superseded before Settle: t exits, never seen
  EXPECT_EQ(Ids{"t"}, cutList(state, "exited"));
  EXPECT_EQ(0., rowFor(state, "t").getNumber("programRevision")) << "a held entrance cut away stayed on Program";
  EXPECT_EQ("hidden", visibility(state, "t"));
  EXPECT_FALSE(programHas(state, "t")) << "a never-seen entrance drew an exit";
  EXPECT_EQ(0., state.exitRemainingMs()) << "a never-seen entrance holds Clear";
  state.releaseEntrances();
  EXPECT_FALSE(programHas(state, "t"));
}

TEST(GraphicsSceneTies, AHeldEntranceThatStaysThroughTheNextCutStaysHeld) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createTiedMotion(state, "t", {"interview", "panel"}));
  cut(state, "intro");
  state.holdEntrances();
  cut(state, "interview");
  cut(state, "panel");
  EXPECT_EQ(Ids{}, cutList(state, "exited"));
  EXPECT_TRUE(rowFor(state, "t").get("entranceHeld")->asBool());
  EXPECT_FALSE(programHas(state, "t"));
  state.releaseEntrances();
  EXPECT_TRUE(programHas(state, "t"));
}

TEST(GraphicsSceneTies, AHeldEntranceHiddenOrReplacedLeavesWithoutAnExit) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createTiedMotion(state, "t", {"interview"}, 200, "lower-third"));
  ASSERT_TRUE(createGlobal(state, "m", "lower-third"));
  cut(state, "intro");
  state.holdEntrances();
  cut(state, "interview");
  ASSERT_TRUE(rowFor(state, "t").get("entranceHeld")->asBool());
  ASSERT_TRUE(showFor(state, "m")) << reason(state);  // a manual Show replaces it in its slot
  EXPECT_EQ(0., rowFor(state, "t").getNumber("programRevision"));
  EXPECT_FALSE(programHas(state, "t"));
  EXPECT_TRUE(programHas(state, "m"));
  EXPECT_EQ(0., state.exitRemainingMs());
}

TEST(GraphicsSceneTies, ExitRemainingMsIsTheLongestExit) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createTiedMotion(state, "short", {"interview"}, 300, "corner-tr"));
  ASSERT_TRUE(createTiedMotion(state, "long", {"interview"}, 600, "corner-tl"));
  cut(state, "intro"); cut(state, "interview");
  ProgramFrame eligible; eligible.frameNumber = 1;
  for (const char* id : {"short", "long"})
    eligible.graphicsFacts.push_back({id, uint64_t(rowFor(state, id).getNumber("programRevision")), "composition-eligible", ""});
  state.observe(eligible);
  now = 500; drawProgram(state);
  ASSERT_EQ("on-air", visibility(state, "long"));
  EXPECT_EQ(0., state.exitRemainingMs());
  cut(state, "intro");
  EXPECT_NEAR(600., state.exitRemainingMs(), 1e-6);
  now = 650;
  EXPECT_NEAR(450., state.exitRemainingMs(), 1e-6);
  now = 1200; state.observe({});
  EXPECT_EQ(0., state.exitRemainingMs());
}

TEST(GraphicsSceneTies, AGlobalRowReturningAtAHeldCutWaitsForTheRelease) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createGlobal(state, "g", "corner-tr", {"interview"}));
  cut(state, "intro");
  ASSERT_TRUE(showFor(state, "g")) << reason(state);
  drawProgram(state);
  cut(state, "interview");
  EXPECT_EQ(Ids{"g"}, cutList(state, "held"));
  now = 500; state.observe({});
  state.holdEntrances();
  cut(state, "panel");
  EXPECT_EQ(Ids{"g"}, cutList(state, "restored"));
  EXPECT_TRUE(rowFor(state, "g").get("entranceHeld")->asBool());
  EXPECT_FALSE(programHas(state, "g")) << "a returning row entered during the move";
  state.releaseEntrances();
  EXPECT_TRUE(programHas(state, "g"));
}


// ---- Preview Q&A blink (owner show 2026-12-25) ----
// Program held a solo shot with Tile names on (the plates follow it and Manual one-up), Preview held the Hands Raised
// wall with a Q&A row tied to it, and the host's camera kept stalling and recovering (his tile held, dropped and
// back). The tied Q&A vanished from the Preview monitor for a frame or two every 2 s. These pin the graphics side:
// the host's source churning in the catalog, his plate re-prepared and re-shown, and the operator's Tile names
// toggles never change what Preview projects for the Q&A, and a Take at any of those instants enters it.
namespace {
Json bindingOf(const GraphicsInstances& state, const std::string& sourceId) {
  for (const auto& row : state.snapshot().get("sources")->asArray())
    if (row.get("identity")->getString("sourceId") == sourceId) return *row.get("identity");
  return Json{};
}
double previewTieChanges(const GraphicsInstances& state) { return sceneTies(state)->getNumber("previewTieChanges", -1); }
// The show's graphics: two bound Tile names plates (host 33, guest 44) tied to studio and solo, and a Q&A Lower third
// tied to hands. Program on studio with the plates on air, Preview on hands.
void arrangeShow(GraphicsInstances& state, double& now) {
  state.observeSources({participant(33, "Host"), participant(44, "Guest")}, 7, {videoFrame("33"), videoFrame("44")});
  for (const auto* who : {"33", "44"}) {
    auto body = baseBody(std::string("plate-") + who, "tile-names");
    body["slotGroup"] = "names"; body["scope"] = "scene"; body["sceneIds"] = strings({"studio", "solo"});
    body["followScene"] = true; body["binding"] = bindingOf(state, std::string("zoom:") + who);
    ASSERT_TRUE(createWith(state, std::string("plate-") + who, std::move(body))) << reason(state);
  }
  ASSERT_TRUE(createTied(state, "qa", "lower-third", {"hands"})) << reason(state);
  cut(state, "intro"); cut(state, "studio"); drawProgram(state);
  now += 300; state.observe({});
  ASSERT_EQ("on-air", visibility(state, "plate-33"));
  preview(state, "hands");
  ASSERT_TRUE(tiePreview(state, "qa"));
}
// One render tick of the stalling host: his frames reach the catalog only while `hostFresh` (a held-then-dropped
// feed leaves it, a recovery brings the same incarnation back); a returning plate is re-prepared the way the
// Program pass does, and re-shown while the group is up (the shell's SyncPlate).
void hostTick(GraphicsInstances& state, double& now, bool hostFresh, bool groupUp = true) {
  now += 1000.0 / 60.0;
  std::vector<corevideo::modules::VideoFrame> frames{videoFrame("44")};
  if (hostFresh) frames.push_back(videoFrame("33"));
  state.observeSources({participant(33, "Host"), participant(44, "Guest")}, 7, frames);
  if (hostFresh && rowFor(state, "plate-33").getNumber("readyRevision", 0) != rev(state, "plate-33")) prepareCurrent(state, "plate-33");
  if (hostFresh && groupUp && visibility(state, "plate-33") == "hidden" && !rowFor(state, "plate-33").get("showPending")->asBool())
    ASSERT_TRUE(showFor(state, "plate-33")) << reason(state);
  drawProgram(state);
}
}  // namespace

TEST(GraphicsSceneTies, PreviewKeepsATiedRowWhileAProgramPlatesSourceFlaps) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  arrangeShow(state, now);
  ASSERT_EQ(0., previewTieChanges(state));
  // 40 s at 60 fps; the host is fresh for 1 s and gone for 1 s (one frame every 2 s), and the operator toggles
  // Tile names off and on every 6 s.
  int plateFlips = 0;
  std::string plateWas = visibility(state, "plate-33");
  for (int tick = 0; tick < 2400; ++tick) {
    const bool hostFresh = (tick / 60) % 2 == 0;
    const bool groupUp = tick % 360 < 100 || tick % 360 >= 130;
    hostTick(state, now, hostFresh, groupUp);
    if (const auto plateIs = visibility(state, "plate-33"); plateIs != plateWas) { ++plateFlips; plateWas = plateIs; }
    if (tick % 360 == 100) ASSERT_TRUE(state.apply(groupFor("hide"))) << reason(state);
    if (tick % 360 == 130) ASSERT_TRUE(state.apply(groupFor("show"))) << reason(state);
    ASSERT_TRUE(tiePreview(state, "qa")) << "tick " << tick << ": " << rowFor(state, "qa").getString("tieRefusal");
    corevideo::modules::CompositorRenderPlan plan; plan.sceneId = "hands";
    state.append(plan, true);
    ASSERT_TRUE(hasLayer(plan, "qa")) << "tick " << tick << ": the Preview pass dropped the tied Q&A";
  }
  EXPECT_EQ(0., previewTieChanges(state));
  std::printf("[preview-blink] host plate visibility changes: %d\n", plateFlips);
  EXPECT_GE(plateFlips, 30) << "the host's plate must really leave and return with his source";
}

TEST(GraphicsSceneTies, ATakeAtAnyInstantOfTheFlapEntersTheTiedRow) {
  // Every phase of one 2 s host cycle, including the frames his source leaves and returns.
  for (int phase = 0; phase < 120; phase += 7) {
    double now = 0;
    GraphicsInstances state{"test-core", [&] { return now; }};
    arrangeShow(state, now);
    for (int tick = 0; tick <= 240 + phase; ++tick) hostTick(state, now, (tick / 60) % 2 == 0);
    ASSERT_TRUE(tiePreview(state, "qa")) << "phase " << phase;
    state.promoteCuedForTake();
    cut(state, "hands");
    EXPECT_EQ(Ids{"qa"}, cutList(state, "entered")) << "phase " << phase;
    EXPECT_EQ(Ids{}, cutList(state, "yielded")) << "phase " << phase;
    drawProgram(state);
    EXPECT_TRUE(programHas(state, "qa")) << "phase " << phase;
  }
}

TEST(GraphicsSceneTies, APreviewProjectionChangeIsCountedAndANewPairIsABaseline) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  arrangeShow(state, now);
  // A guest Lower third on the host, cued to ride the Take: it beats the tied Q&A while the host's source is in the
  // catalog, and its cue is retired the moment the source leaves. Each flip is one counted change.
  auto guest = baseBody("guest", "lower-third");
  guest["scope"] = "global"; guest["binding"] = bindingOf(state, "zoom:33");
  ASSERT_TRUE(createWith(state, "guest", std::move(guest))) << reason(state);
  ASSERT_TRUE(cueFor(state, "guest")) << reason(state);
  readyFor(state, "guest", uint64_t(rev(state, "guest")));
  EXPECT_FALSE(tiePreview(state, "qa"));
  const double before = previewTieChanges(state);
  hostTick(state, now, false);  // the host's source leaves: the cue is retired, the Q&A enters Preview
  EXPECT_TRUE(tiePreview(state, "qa"));
  EXPECT_EQ(before + 1, previewTieChanges(state));
  // A new Preview scene is a new baseline, never a counted change.
  preview(state, "studio-two");
  preview(state, "hands");
  EXPECT_EQ(before + 1, previewTieChanges(state));
}
