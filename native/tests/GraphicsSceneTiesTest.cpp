#include "graphics/GraphicsInstances.h"
#include "gtest/gtest.h"

#include <string>
#include <vector>

// Scene-tied graphics (graphics operate P3). Task 1: the tie fields on
// instance create and update, the snapshot and the automation scope check.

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
    auto body = baseBody("x", ""); body["scope"] = "global"; body["followScene"] = true;
    cases.emplace_back("followScene on a global instance", std::move(body));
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
  EXPECT_FALSE(tieUpdate(state, "a", {{"scope", "global"}, {"followScene", true}}));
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
