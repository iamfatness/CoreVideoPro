#include "graphics/GraphicsMotionStyle.h"
#include "graphics/GraphicsTemplate.h"
#include "graphics/GraphicsTemplateDraft.h"
#include "modules/Sha256.h"
#include "gtest/gtest.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <thread>

using namespace corevideo::graphics;
using corevideo::rpc::Json;

namespace {
std::shared_ptr<const GraphicsTemplate> load(const std::string& text, std::string& error) {
  return GraphicsTemplate::load(text, error);
}

std::string readFile(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}

std::map<std::string, GraphicsLayerRoleAssignment> rolesOf(const GraphicsTemplate& definition) {
  std::map<std::string, GraphicsLayerRoleAssignment> result;
  for (auto& assignment : resolveLayerRoles(definition.document(), definition.defaultLayout()))
    result.emplace(assignment.nodeId, assignment);
  return result;
}

// A 1000 x 400 template with the given layers and the standard field set.
std::string document(const std::string& layers) {
  return R"({"schemaVersion":1,"templateId":"role-test","templateVersion":1,"name":"Roles","family":"lower-third",)"
         R"("canvas":{"width":1920,"height":1080},"bounds":{"width":1000,"height":400},"brandTokens":[],)"
         R"("fields":[)"
         R"({"id":"name","type":"string","default":"Name"},{"id":"question","type":"string","default":"Q"},)"
         R"({"id":"asker","type":"string","default":"A"},{"id":"title","type":"string","default":"T"},)"
         R"({"id":"location","type":"string","default":"L"},{"id":"topic","type":"string","default":"P"},)"
         R"({"id":"label","type":"string","default":"B"},{"id":"flag","type":"image","default":""},)"
         R"({"id":"items","type":"string","default":"[\"a\"]","maxLength":4096}],)"
         R"("animations":{"in":{"type":"none"},"out":{"type":"none"}},"layers":[)" + layers + R"(]})";
}

std::string textLayer(const std::string& id, const std::string& field, int y) {
  return R"({"id":")" + id + R"(","type":"text","x":20,"y":)" + std::to_string(y) +
         R"(,"width":400,"height":30,"text":{"field":")" + field +
         R"("},"font":"Arial","fontSize":20,"color":"#FFFFFF"})";
}

const char* kPlate = R"({"id":"plate","type":"rect","x":0,"y":0,"width":1000,"height":400,"fill":"#102030"})";
const char* kStrip = R"({"id":"strip","type":"rect","x":0,"y":0,"width":4,"height":400,"fill":"#FFFFFF"})";

std::string everyRule(const std::string& stripExtra = "") {
  std::string strip = kStrip;
  if (!stripExtra.empty()) strip.insert(strip.size() - 1, stripExtra);
  return document(std::string(kPlate) + "," + strip + "," +
      textLayer("name-text", "name", 10) + "," + textLayer("question-text", "question", 50) + "," +
      textLayer("asker-text", "asker", 90) + "," + textLayer("title-text", "title", 130) + "," +
      textLayer("location-text", "location", 170) + "," + textLayer("topic-text", "topic", 210) + "," +
      textLayer("label-text", "label", 250) + "," +
      R"({"id":"literal-text","type":"text","x":20,"y":290,"width":400,"height":30,"text":"Fixed","font":"Arial","fontSize":20,"color":"#FFFFFF"},)"
      R"({"id":"flag-image","type":"image","x":900,"y":10,"width":80,"height":60,"asset":{"field":"flag"},"collapseWhenEmpty":true},)"
      R"({"id":"crawl-band","type":"crawl","x":0,"y":340,"width":1000,"height":50,"speed":120,"mode":"loop","font":"Arial","fontSize":20,"color":"#FFFFFF","items":{"field":"items"}},)"
      R"({"id":"wash","type":"rect","x":0,"y":0,"width":1000,"height":400,"fill":"#FFFFFF","role":"decoration"})");
}

std::string hex(const std::array<uint8_t, 32>& bytes) {
  static constexpr char digits[] = "0123456789abcdef";
  std::string text;
  for (auto byte : bytes) { text += digits[byte >> 4]; text += digits[byte & 15]; }
  return text;
}
}  // namespace

TEST(GraphicsMotionStyle, InferenceFollowsTheSpecOrder) {
  std::string error;
  const auto definition = load(everyRule(), error);
  ASSERT_TRUE(definition) << error;
  const auto roles = rolesOf(*definition);
  const std::map<std::string, std::pair<std::string, bool>> expected{
      {"name-text", {"primary", true}}, {"question-text", {"primary", true}}, {"asker-text", {"primary", true}},
      {"title-text", {"secondary", true}}, {"location-text", {"secondary", true}}, {"topic-text", {"secondary", true}},
      {"label-text", {"label", true}}, {"flag-image", {"media", true}}, {"crawl-band", {"crawl", true}},
      {"plate", {"plate", true}}, {"strip", {"accent", true}},
      {"wash", {"decoration", false}},   // explicit: kept, not inferred (it would otherwise be a plate)
      {"literal-text", {"", false}}};    // unbound text has no inferred role
  for (const auto& [id, want] : expected) {
    ASSERT_TRUE(roles.count(id)) << id;
    EXPECT_EQ(want.first, roles.at(id).role) << id;
    EXPECT_EQ(want.second, roles.at(id).inferred) << id;
  }
  EXPECT_EQ(expected.size(), roles.size());
  // The loaded template carries the same answer on its default layout, and a resolved drawing copies it.
  GraphicsDrawing drawing;
  ASSERT_TRUE(definition->resolve(definition->defaultFields(), Json::Object{}, drawing, error)) << error;
  bool sawName = false;
  for (const auto& node : drawing.nodes) {
    if (node.id != "name-text") continue;
    sawName = true;
    EXPECT_EQ("primary", node.role);
    EXPECT_TRUE(node.roleInferred);
  }
  EXPECT_TRUE(sawName);
}

TEST(GraphicsMotionStyle, GroupTakesItsLargestContainingShapesRole) {
  const std::string layers =
      R"({"id":"card","type":"group","x":100,"y":100,"width":400,"height":100,"children":[)"
      R"({"id":"card-bg","type":"rect","x":0,"y":0,"width":400,"height":100,"fill":"#102030"},)"
      R"({"id":"card-edge","type":"rect","x":0,"y":0,"width":6,"height":100,"fill":"#FFFFFF"},)"
      R"({"id":"card-text","type":"text","x":20,"y":20,"width":300,"height":40,"text":{"field":"name"},"font":"Arial","fontSize":20,"color":"#FFFFFF"}]},)"
      R"({"id":"bar","type":"group","x":100,"y":250,"width":400,"height":60,"children":[)"
      R"({"id":"bar-strip","type":"rect","x":0,"y":0,"width":6,"height":60,"fill":"#FFFFFF"},)"
      R"({"id":"bar-text","type":"text","x":20,"y":10,"width":300,"height":40,"text":{"field":"title"},"font":"Arial","fontSize":20,"color":"#FFFFFF"}]})";
  std::string error;
  const auto definition = load(document(layers), error);
  ASSERT_TRUE(definition) << error;
  const auto roles = rolesOf(*definition);
  EXPECT_EQ("plate", roles.at("card").role);
  EXPECT_TRUE(roles.at("card").inferred);
  EXPECT_EQ("plate", roles.at("card-bg").role);
  EXPECT_EQ("accent", roles.at("card-edge").role);
  EXPECT_EQ("", roles.at("bar").role);
  EXPECT_FALSE(roles.at("bar").inferred);
  EXPECT_EQ("accent", roles.at("bar-strip").role);
  EXPECT_EQ("secondary", roles.at("bar-text").role);
}

TEST(GraphicsMotionStyle, UnknownRoleIsRefusedByName) {
  std::string error;
  EXPECT_FALSE(load(everyRule(R"(,"role":"hero")"), error));
  EXPECT_EQ("template-layer-role", error);
  error.clear();
  EXPECT_FALSE(load(everyRule(R"(,"role":5)"), error));
  EXPECT_EQ("template-layer-role", error);
  error.clear();
  EXPECT_TRUE(load(everyRule(R"(,"role":"accent")"), error)) << error;
  for (const auto role : kGraphicsLayerRoles) EXPECT_TRUE(isGraphicsLayerRole(role)) << role;
  EXPECT_FALSE(isGraphicsLayerRole("hero"));
  EXPECT_FALSE(isGraphicsLayerRole(""));
}

TEST(GraphicsMotionStyle, InferenceMatchesTheSharedRolesFixture) {
  const auto path = std::filesystem::path(COREVIDEO_REPO_ROOT) / "native" / "tests" / "fixtures" / "graphics-editor" / "layer-roles.json";
  const auto fixture = Json::parse(readFile(path));
  ASSERT_TRUE(fixture.has_value());
  const auto* tpl = fixture->get("template");
  const auto* expected = fixture->get("roles");
  const auto* inferred = fixture->get("inferred");
  ASSERT_TRUE(tpl && expected && inferred && inferred->isArray());
  std::string error;
  const auto definition = load(tpl->stringify(), error);
  ASSERT_TRUE(definition) << error;
  const auto roles = rolesOf(*definition);
  std::set<std::string> inferredIds;
  for (const auto& id : inferred->asArray()) inferredIds.insert(id.asString());
  EXPECT_EQ(expected->asObject().size(), roles.size());
  for (const auto& [id, role] : expected->asObject()) {
    ASSERT_TRUE(roles.count(id)) << id;
    EXPECT_EQ(role.asString(), roles.at(id).role) << id;
    EXPECT_EQ(inferredIds.count(id) != 0, roles.at(id).inferred) << id;
  }
}

TEST(GraphicsMotionStyle, DraftLayoutReportsRoles) {
  std::string error;
  const auto text = everyRule();
  const auto parent = load(text, error);
  ASSERT_TRUE(parent) << error;
  const auto bytes = corevideo::modules::hashing::sha256(reinterpret_cast<const uint8_t*>(text.data()), text.size());
  GraphicsTemplateDraft draft;
  std::string key;
  ASSERT_TRUE(draft.submit(text, hex(bytes), parent, key, parent->defaultFields(), Json::Object{}));
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while ((!draft.poll() || draft.poll()->key != key) && std::chrono::steady_clock::now() < until)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  const auto publication = draft.poll();
  ASSERT_TRUE(publication);
  ASSERT_TRUE(publication->definition) << publication->error;
  const auto* nodes = publication->layout.get("nodes");
  ASSERT_TRUE(nodes && nodes->isArray());
  bool sawName = false, sawWash = false;
  for (const auto& node : nodes->asArray()) {
    if (node.getString("id") == "name-text") {
      sawName = true;
      EXPECT_EQ("primary", node.getString("role"));
      EXPECT_TRUE(node.get("roleInferred")->asBool());
    }
    if (node.getString("id") == "wash") {
      sawWash = true;
      EXPECT_EQ("decoration", node.getString("role"));
      EXPECT_FALSE(node.get("roleInferred")->asBool());
    }
  }
  EXPECT_TRUE(sawName);
  EXPECT_TRUE(sawWash);
}

// ---- Pack `motion` block (#1420, Task 2) ----

namespace {
// The spec 6.2 example, literally, except `primary` is a fade without its radius:
// the literal example (focus on primary, no tile-name family) is refused by
// pack-motion-tile-name-focus (spec 6.6), see TileNameFamilyNeverFocuses.
const char* kSpecExample = R"({
  "in": {
    "order": ["plate", "accent", "primary", "secondary", "label", "media"],
    "gapMs": 90,
    "roles": {
      "plate":     {"type": "push",  "from": 1.06, "durationMs": 380, "easing": "expo-out"},
      "accent":    {"type": "wipe", "direction": "left", "durationMs": 300, "easing": "quint-out"},
      "primary":   {"type": "fade", "durationMs": 340, "easing": "expo-out", "stagger": {"by": "word", "ms": 40}},
      "secondary": {"type": "rise",  "distance": 10, "durationMs": 300, "easing": "back-out", "overshoot": 0.6},
      "label":     {"type": "fade", "durationMs": 200},
      "media":     {"type": "pop", "durationMs": 300}
    }
  },
  "out": {"mirror": true, "speed": 1.6}
})";

bool readStyle(const std::string& text, GraphicsMotionStyle& style, std::string& error) {
  const auto json = Json::parse(text);
  EXPECT_TRUE(json.has_value()) << text;
  return json && readGraphicsMotionStyle(*json, "test-pack", "7", style, error);
}
}  // namespace

TEST(GraphicsMotionStyle, ReadsTheSpecExampleBlock) {
  GraphicsMotionStyle style;
  std::string error;
  ASSERT_TRUE(readStyle(kSpecExample, style, error)) << error;
  EXPECT_EQ("test-pack", style.packId);
  EXPECT_EQ("7", style.packVersion);
  ASSERT_TRUE(style.base.in.has_value());
  EXPECT_EQ(6u, style.base.in->order.size());
  EXPECT_EQ(90, style.base.in->gapMs);
  EXPECT_EQ(6u, style.base.in->roles.size());
  EXPECT_TRUE(style.base.mirrorOut);
  EXPECT_EQ(1.6, style.base.outSpeed);
  EXPECT_FALSE(style.base.out.has_value());
  const auto& primary = style.base.in->roles.at("primary");
  EXPECT_EQ("fade", primary.motion.type);
  EXPECT_EQ("word", primary.staggerBy);
  EXPECT_EQ(40, primary.staggerMs);
  EXPECT_EQ("", style.base.in->roles.at("plate").staggerBy);
}

TEST(GraphicsMotionStyle, RefusesBadBlocksWithNamedReasons) {
  struct Row { const char* name; const char* block; };
  const Row rows[] = {
      {"pack-motion-shape", R"({"in":{"order":["plate"],"bogus":1}})"},
      {"pack-motion-shape", R"({"in":{"gapMs":10}})"},
      {"pack-motion-shape", R"([])"},
      {"pack-motion-role-unknown", R"({"in":{"order":["plate"],"roles":{"hero":{"type":"fade","durationMs":200}}}})"},
      {"pack-motion-order", R"({"in":{"order":["hero"]}})"},
      {"pack-motion-order", R"({"in":{"order":["plate","plate"]}})"},
      {"pack-motion-move", R"({"in":{"order":["plate"],"roles":{"plate":{"type":"spin","durationMs":200}}}})"},
      {"pack-motion-move", R"({"in":{"order":["plate"],"roles":{"plate":{"type":"fade","durationMs":200,"stagger":{"by":"char","ms":40}}}}})"},
      {"pack-motion-out-speed", R"({"in":{"order":["plate"]},"out":{"speed":9}})"},
      {"pack-motion-out-speed", R"({"in":{"order":["plate"]},"out":{"speed":0.1}})"},
      {"pack-motion-too-long",
       R"({"in":{"order":["plate","accent","primary","secondary","label","media"],"gapMs":600,)"
       R"("roles":{"plate":{"type":"fade","durationMs":300}}}})"},
      {"pack-motion-too-long",
       R"({"in":{"order":["primary"],"roles":{"primary":{"type":"fade","durationMs":2000,)"
       R"("stagger":{"by":"word","ms":100}}}}})"},
      {"pack-motion-too-long", R"({"in":{"order":["plate"],"roles":{"plate":{"type":"fade","durationMs":1000}}},"out":{"speed":0.25}})"},
      {"pack-motion-tile-name-stagger",
       R"({"in":{"order":["primary"],"roles":{"primary":{"type":"fade","durationMs":200}}},)"
       R"("families":{"tile-name":{"in":{"roles":{"primary":{"type":"fade","durationMs":200,"stagger":{"by":"line","ms":40}}}}}}})"},
      // A merged phase must keep an order, and a base `in` is required.
      {"pack-motion-shape", R"({})"},
      {"pack-motion-shape", R"({"out":{"speed":2}})"},
      {"pack-motion-shape",
       R"({"in":{"order":["plate"],"roles":{"plate":{"type":"fade","durationMs":200}}},)"
       R"("families":{"crawl":{"out":{"roles":{"plate":{"type":"cut"}}}}}})"},
      {"pack-motion-shape",
       R"({"in":{"order":["plate"]},"out":{"mirror":true},)"
       R"("families":{"crawl":{"out":{"roles":{"plate":{"type":"cut"}}}}}})"},
  };
  for (const auto& row : rows) {
    GraphicsMotionStyle style;
    std::string error;
    EXPECT_FALSE(readStyle(row.block, style, error)) << row.block;
    EXPECT_NE(std::string::npos, error.find(row.name)) << row.block << " -> " << error;
    EXPECT_TRUE(!style.base.in && style.packId.empty()) << "a refusal leaves no half style";
  }
}

TEST(GraphicsMotionStyle, FamilyOverridesMergePerRole) {
  GraphicsMotionStyle style;
  std::string error;
  ASSERT_TRUE(readStyle(R"({
    "in": {"order": ["plate", "primary"], "gapMs": 80, "roles": {
      "plate": {"type": "fade", "durationMs": 200},
      "primary": {"type": "rise", "durationMs": 300}}},
    "families": {"tile-name": {"in": {"roles": {"primary": {"type": "fade", "durationMs": 150}}}}}
  })", style, error)) << error;
  const auto tile = motionStyleBodyFor(style, "tile-name");
  ASSERT_TRUE(tile.in.has_value());
  EXPECT_EQ("fade", tile.in->roles.at("primary").motion.type);
  EXPECT_EQ(150, tile.in->roles.at("primary").motion.durationMs);
  EXPECT_EQ("fade", tile.in->roles.at("plate").motion.type);
  EXPECT_EQ(200, tile.in->roles.at("plate").motion.durationMs) << "base plate remains";
  // The family gave no order or gap, so the base's stand.
  EXPECT_EQ((std::vector<std::string>{"plate", "primary"}), tile.in->order);
  EXPECT_EQ(80, tile.in->gapMs);
  // The base itself is untouched, and an unknown family is the base.
  EXPECT_EQ("rise", style.base.in->roles.at("primary").motion.type);
  EXPECT_EQ("rise", motionStyleBodyFor(style, "lower-third").in->roles.at("primary").motion.type);
  // A family that does give order and gap replaces them.
  GraphicsMotionStyle other;
  ASSERT_TRUE(readStyle(R"({
    "in": {"order": ["plate", "primary"], "gapMs": 80, "roles": {"plate": {"type": "fade", "durationMs": 200}}},
    "out": {"mirror": true, "speed": 2},
    "families": {"crawl": {"in": {"order": ["crawl"], "gapMs": 0}, "out": {"speed": 3}}}
  })", other, error)) << error;
  const auto crawl = motionStyleBodyFor(other, "crawl");
  EXPECT_EQ((std::vector<std::string>{"crawl"}), crawl.in->order);
  EXPECT_EQ(0, crawl.in->gapMs);
  EXPECT_EQ(3, crawl.outSpeed);
  EXPECT_TRUE(crawl.mirrorOut);
  EXPECT_EQ(2, motionStyleBodyFor(other, "lower-third").outSpeed);
}

TEST(GraphicsMotionStyle, OutCanCarryItsOwnRoles) {
  GraphicsMotionStyle style;
  std::string error;
  ASSERT_TRUE(readStyle(R"({"in":{"order":["plate"],"roles":{"plate":{"type":"fade","durationMs":200}}},
    "out":{"order":["plate"],"gapMs":0,"roles":{"plate":{"type":"cut"}}}})", style, error)) << error;
  EXPECT_FALSE(style.base.mirrorOut);
  ASSERT_TRUE(style.base.out.has_value());
  EXPECT_EQ("cut", style.base.out->roles.at("plate").motion.type);
}

TEST(GraphicsMotionStyle, MotionFamilyComesFromMetadataThenTileNameThenFamily) {
  const auto doc = [](const char* text) { return *Json::parse(text); };
  EXPECT_EQ("crawl", motionFamilyOf(doc(R"({"family":"lower-third","metadata":{"motionFamily":"crawl","tileName":"full"}})")));
  EXPECT_EQ("tile-name", motionFamilyOf(doc(R"({"family":"lower-third","metadata":{"tileName":"compact"}})")));
  EXPECT_EQ("lower-third", motionFamilyOf(doc(R"({"family":"lower-third","metadata":{}})")));
  EXPECT_EQ("qa", motionFamilyOf(doc(R"({"family":"qa"})")));
}

TEST(GraphicsMotionStyle, TileNameFamilyNeverFocuses) {
  // Spec 6.6: Tile names run on a 16-up wall and take scale and opacity only.
  const std::string literal = R"({
  "in": {
    "order": ["plate", "accent", "primary", "secondary", "label", "media"],
    "gapMs": 90,
    "roles": {
      "plate":     {"type": "push",  "from": 1.06, "durationMs": 380, "easing": "expo-out"},
      "accent":    {"type": "wipe",  "direction": "left", "durationMs": 300, "easing": "quint-out"},
      "primary":   {"type": "focus", "radius": 12, "durationMs": 340, "easing": "expo-out", "stagger": {"by": "word", "ms": 40}},
      "secondary": {"type": "rise",  "distance": 10, "durationMs": 300, "easing": "back-out", "overshoot": 0.6},
      "label":     {"type": "fade",  "durationMs": 200},
      "media":     {"type": "pop",   "durationMs": 300}
    }
  },
  "out": {"mirror": true, "speed": 1.6})";
  GraphicsMotionStyle style;
  std::string error;
  // The base focuses and the merged tile-name body would inherit it.
  EXPECT_FALSE(readStyle(literal + "}", style, error));
  EXPECT_NE(std::string::npos, error.find("pack-motion-tile-name-focus")) << error;
  EXPECT_TRUE(!style.base.in && style.packId.empty());
  // A tile-name family that replaces the move reads, and only the tile-name body loses focus.
  ASSERT_TRUE(readStyle(literal + R"(, "families": {"tile-name": {"in": {"roles": {"primary": {"type": "fade", "durationMs": 200}}}}}})",
                        style, error)) << error;
  EXPECT_EQ("focus", style.base.in->roles.at("primary").motion.type);
  EXPECT_EQ(12., style.base.in->roles.at("primary").motion.radius);
  EXPECT_EQ("focus", motionStyleBodyFor(style, "lower-third").in->roles.at("primary").motion.type);
  EXPECT_EQ("fade", motionStyleBodyFor(style, "tile-name").in->roles.at("primary").motion.type);
  // Focus written inside the tile-name family is refused, in and out.
  for (const char* family : {
           R"({"in":{"order":["primary"],"roles":{"primary":{"type":"fade","durationMs":200}}},)"
           R"("families":{"tile-name":{"in":{"roles":{"primary":{"type":"focus","durationMs":200}}}}}})",
           R"({"in":{"order":["primary"],"roles":{"primary":{"type":"fade","durationMs":200}}},)"
           R"("families":{"tile-name":{"out":{"order":["primary"],"roles":{"primary":{"type":"focus","radius":4,"durationMs":200}}}}}})",
           // The base's own out focuses and the tile-name family keeps it.
           R"({"in":{"order":["primary"],"roles":{"primary":{"type":"fade","durationMs":200}}},)"
           R"("out":{"order":["primary"],"roles":{"primary":{"type":"focus","durationMs":200}}}})"}) {
    GraphicsMotionStyle bad;
    EXPECT_FALSE(readStyle(family, bad, error)) << family;
    EXPECT_NE(std::string::npos, error.find("pack-motion-tile-name-focus")) << family << " -> " << error;
  }
  // Other families may focus.
  GraphicsMotionStyle qa;
  EXPECT_TRUE(readStyle(R"({"in":{"order":["primary"],"roles":{"primary":{"type":"fade","durationMs":200}}},)"
                        R"("families":{"qa":{"in":{"roles":{"primary":{"type":"focus","radius":8,"durationMs":200}}}}}})", qa, error)) << error;
  // A bad radius inside a role is the move's refusal, by its template reason.
  GraphicsMotionStyle wide;
  EXPECT_FALSE(readStyle(R"({"in":{"order":["primary"],"roles":{"primary":{"type":"focus","radius":30,"durationMs":200}}}})", wide, error));
  EXPECT_NE(std::string::npos, error.find("pack-motion-move")) << error;
  EXPECT_NE(std::string::npos, error.find("template-motion-focus-radius")) << error;
}

TEST(GraphicsMotionStyle, TileNameBodyAlwaysDropsStaggerButTheFamilyMayNotWriteOne) {
  GraphicsMotionStyle style;
  std::string error;
  // The base staggers and the pack declares no tile-name family: the pack reads, and the
  // tile-name body carries no stagger while the base and other families keep it.
  ASSERT_TRUE(readStyle(kSpecExample, style, error)) << error;
  EXPECT_EQ("word", style.base.in->roles.at("primary").staggerBy);
  EXPECT_EQ("word", motionStyleBodyFor(style, "lower-third").in->roles.at("primary").staggerBy);
  const auto tile = motionStyleBodyFor(style, "tile-name");
  EXPECT_EQ("", tile.in->roles.at("primary").staggerBy);
  EXPECT_EQ(0, tile.in->roles.at("primary").staggerMs);
  EXPECT_EQ("fade", tile.in->roles.at("primary").motion.type) << "only the stagger goes";
  // Declared tile-name family without its own stagger: same result.
  GraphicsMotionStyle declared;
  ASSERT_TRUE(readStyle(R"({"in":{"order":["primary"],"roles":{"primary":{"type":"fade","durationMs":200,"stagger":{"by":"line","ms":40}}}},
    "families":{"tile-name":{"out":{"speed":2}}}})", declared, error)) << error;
  EXPECT_EQ("", motionStyleBodyFor(declared, "tile-name").in->roles.at("primary").staggerBy);
  // An explicit stagger inside the tile-name family stays refused (also in its out phase).
  GraphicsMotionStyle bad;
  EXPECT_FALSE(readStyle(R"({"in":{"order":["primary"],"roles":{"primary":{"type":"fade","durationMs":200}}},
    "families":{"tile-name":{"out":{"order":["primary"],"roles":{"primary":{"type":"fade","durationMs":200,"stagger":{"by":"word","ms":30}}}}}}})", bad, error));
  EXPECT_NE(std::string::npos, error.find("pack-motion-tile-name-stagger")) << error;
}

TEST(GraphicsMotionStyle, FamilyMirrorDropsTheBasesOwnOutRolesAndViceVersa) {
  GraphicsMotionStyle style;
  std::string error;
  ASSERT_TRUE(readStyle(R"({"in":{"order":["plate"],"roles":{"plate":{"type":"fade","durationMs":200}}},
    "out":{"order":["plate"],"roles":{"plate":{"type":"cut"}}},
    "families":{"crawl":{"out":{"mirror":true,"speed":2}}}})", style, error)) << error;
  const auto crawl = motionStyleBodyFor(style, "crawl");
  EXPECT_TRUE(crawl.mirrorOut);
  EXPECT_FALSE(crawl.out.has_value()) << "mirror and own roles are exclusive";
  EXPECT_FALSE(motionStyleBodyFor(style, "lower-third").mirrorOut);
  EXPECT_TRUE(motionStyleBodyFor(style, "lower-third").out.has_value());
  // And a family with its own out over a mirroring base stops mirroring.
  GraphicsMotionStyle mirrored;
  ASSERT_TRUE(readStyle(R"({"in":{"order":["plate"],"roles":{"plate":{"type":"fade","durationMs":200}}},
    "families":{"crawl":{"out":{"order":["plate"],"roles":{"plate":{"type":"cut"}}}}}})", mirrored, error)) << error;
  const auto own = motionStyleBodyFor(mirrored, "crawl");
  EXPECT_FALSE(own.mirrorOut);
  ASSERT_TRUE(own.out.has_value());
  EXPECT_FALSE(own.out->order.empty());
}

// ---- Pack motion style resolution (#1420, Task 3) ----

namespace {
namespace fs = std::filesystem;
const fs::path kStyleFixtures = fs::path(COREVIDEO_REPO_ROOT) / "native" / "tests" / "fixtures" / "graphics-motion-style";
const fs::path kShippedPacks = fs::path(COREVIDEO_REPO_ROOT) / "native" / "resources" / "graphics-packs";

// A 1000 x 400 template; `top` adds top-level keys (metadata) and `animations`
// replaces the template-level transition.
std::string styledDocument(const std::string& layers, const std::string& top = "",
                           const std::string& animations = R"({"in":{"type":"fade","durationMs":200},"out":{"type":"fade","durationMs":200}})") {
  return R"({"schemaVersion":1,"templateId":"style-test","templateVersion":3,"name":"Style","family":"lower-third",)"
         R"("canvas":{"width":1920,"height":1080},"bounds":{"width":1000,"height":400},"brandTokens":[],)"
         R"("fields":[{"id":"name","type":"string","default":"Ada Otieno"},{"id":"question","type":"string","default":"Why now"},)"
         R"({"id":"title","type":"string","default":"Host"},{"id":"label","type":"string","default":"LIVE"},{"id":"items","type":"string","default":"[\"one\",\"two\"]","maxLength":4096}],)" +
         top + R"("animations":)" + animations + R"(,"layers":[)" + layers + R"(]})";
}

std::string rect(const std::string& id, int x, int y, int w, int h, const std::string& extra = "") {
  return R"({"id":")" + id + R"(","type":"rect","x":)" + std::to_string(x) + R"(,"y":)" + std::to_string(y) +
         R"(,"width":)" + std::to_string(w) + R"(,"height":)" + std::to_string(h) + R"(,"fill":"#102030")" + extra + "}";
}

std::string text(const std::string& id, const std::string& field, int x, int y, const std::string& extra = "") {
  return R"({"id":")" + id + R"(","type":"text","x":)" + std::to_string(x) + R"(,"y":)" + std::to_string(y) +
         R"(,"width":400,"height":30,"text":{"field":")" + field + R"("},"font":"Arial","fontSize":20,"color":"#FFFFFF")" + extra + "}";
}

GraphicsMotionStyle styleFrom(const std::string& block) {
  GraphicsMotionStyle style;
  std::string error;
  EXPECT_TRUE(readStyle(block, style, error)) << error;
  return style;
}

// plate@0/380 expo-out, accent, primary@+90/340 ease-out, secondary, label; mirror at 1.6.
const char* kOrderStyle = R"({"in":{"order":["plate","accent","primary","secondary","label"],"gapMs":90,"roles":{
  "plate":{"type":"fade","durationMs":380,"easing":"expo-out"},
  "accent":{"type":"wipe","direction":"left","durationMs":300,"easing":"quint-out"},
  "primary":{"type":"fade","durationMs":340,"easing":"ease-out"},
  "secondary":{"type":"rise","distance":10,"durationMs":300,"easing":"ease-in"},
  "label":{"type":"fade","durationMs":200,"easing":"linear"}}},
  "out":{"mirror":true,"speed":1.6}})";

// Every role moves; text staggers by word (Proposed ruling 3: built through the reader).
const char* kStressStyle = R"({"in":{"order":["plate","accent","primary","secondary","label","media","decoration","crawl"],"gapMs":100,"roles":{
  "plate":{"type":"grow","direction":"down","durationMs":400,"easing":"expo-out"},
  "accent":{"type":"wipe","direction":"left","durationMs":300,"easing":"quint-out"},
  "primary":{"type":"rise","distance":12,"durationMs":340,"easing":"expo-out","stagger":{"by":"word","ms":40}},
  "secondary":{"type":"slide","direction":"left","durationMs":300,"stagger":{"by":"word","ms":30}},
  "label":{"type":"fade","durationMs":200,"stagger":{"by":"word","ms":20}},
  "media":{"type":"pop","durationMs":300},
  "decoration":{"type":"fade","durationMs":300},
  "crawl":{"type":"fade","durationMs":300}}},
  "out":{"mirror":true,"speed":1.5}})";

struct Styled {
  std::shared_ptr<const GraphicsTemplate> base;
  GraphicsStyledDocument result;
};

Styled styleOf(const std::string& templateText, const GraphicsMotionStyle& style) {
  Styled styled;
  std::string error;
  styled.base = GraphicsTemplate::load(templateText, error);
  EXPECT_TRUE(styled.base) << error;
  if (!styled.base) return styled;
  EXPECT_TRUE(applyGraphicsMotionStyle(*styled.base, style, styled.result, error)) << error;
  return styled;
}

const Json* findNode(const Json& nodes, const std::string& id) {
  if (!nodes.isArray()) return nullptr;
  for (const auto& node : nodes.asArray()) {
    if (node.getString("id") == id) return &node;
    if (const auto* children = node.get("children"))
      if (const auto* found = findNode(*children, id)) return found;
  }
  return nullptr;
}

const Json* animationOf(const Json& document, const std::string& id, const char* phase) {
  const auto* node = findNode(*document.get("layers"), id);
  EXPECT_TRUE(node) << id;
  if (!node) return nullptr;
  const auto* animations = node->get("animations");
  return animations ? animations->get(phase) : nullptr;
}

double startOf(const Json& document, const std::string& id, const char* phase = "in") {
  const auto* motion = animationOf(document, id, phase);
  EXPECT_TRUE(motion) << id << " has no " << phase;
  return motion ? motion->getNumber("startMs", -1) : -1;
}

void collectMotion(const Json& nodes, Json::Object& animations, Json::Object& staggers) {
  for (const auto& node : nodes.asArray()) {
    if (const auto* value = node.get("animations")) animations[node.getString("id")] = *value;
    if (const auto* value = node.get("stagger")) staggers[node.getString("id")] = *value;
    if (const auto* children = node.get("children")) collectMotion(*children, animations, staggers);
  }
}

// Golden fixtures are written and compared in this form: two-space indent, numbers rounded to 1e-6
// (1.6 not 1.6000000000000001), arrays of scalars on one line.
std::string prettyJson(const Json& value, int depth = 0) {
  const std::string pad(size_t(depth) * 2, ' '), inner(size_t(depth + 1) * 2, ' ');
  if (value.isNumber()) {
    const double rounded = std::round(value.asNumber() * 1e6) / 1e6;
    char text[64];
    if (rounded == std::floor(rounded) && std::fabs(rounded) < 1e15) std::snprintf(text, sizeof text, "%lld", static_cast<long long>(rounded));
    else std::snprintf(text, sizeof text, "%.10g", rounded);
    return text;
  }
  if (value.isObject()) {
    if (value.asObject().empty()) return "{}";
    std::string out = "{\n";
    bool first = true;
    for (const auto& [key, item] : value.asObject()) {
      out += (first ? "" : ",\n") + inner + Json(key).stringify() + ": " + prettyJson(item, depth + 1);
      first = false;
    }
    return out + "\n" + pad + "}";
  }
  if (value.isArray()) {
    if (value.asArray().empty()) return "[]";
    bool scalars = true;
    for (const auto& item : value.asArray()) scalars = scalars && !item.isObject() && !item.isArray();
    std::string out = scalars ? "[" : "[\n";
    bool first = true;
    for (const auto& item : value.asArray()) {
      out += (first ? "" : (scalars ? ", " : ",\n")) + (scalars ? "" : inner) + prettyJson(item, depth + 1);
      first = false;
    }
    return out + (scalars ? "]" : "\n" + pad + "]");
  }
  return value.stringify();
}
}  // namespace

TEST(GraphicsMotionStyle, ResolvesOrderAndGapsAndSkipsAbsentRoles) {
  // No accent in the template: primary closes up to one gap after plate.
  const auto styled = styleOf(styledDocument(rect("plate", 0, 0, 1000, 400) + "," + text("name-text", "name", 20, 20) + "," +
                                             text("title-text", "title", 20, 60)),
                              styleFrom(kOrderStyle));
  ASSERT_TRUE(styled.result.applied);
  const auto& doc = styled.result.document;
  EXPECT_EQ(0, startOf(doc, "plate"));
  EXPECT_EQ(90, startOf(doc, "name-text"));
  EXPECT_EQ(180, startOf(doc, "title-text"));
  EXPECT_EQ("expo-out", animationOf(doc, "plate", "in")->getString("easing"));
  EXPECT_EQ(380, animationOf(doc, "plate", "in")->getNumber("durationMs"));
}

TEST(GraphicsMotionStyle, SameRoleLayersStartTogether) {
  const auto styled = styleOf(styledDocument(rect("plate", 0, 0, 1000, 400) + "," + text("name-text", "name", 20, 20) + "," +
                                             text("question-text", "question", 20, 60) + "," + text("title-text", "title", 20, 100)),
                              styleFrom(kOrderStyle));
  ASSERT_TRUE(styled.result.applied);
  EXPECT_EQ(90, startOf(styled.result.document, "name-text"));
  EXPECT_EQ(90, startOf(styled.result.document, "question-text"));
  EXPECT_EQ(180, startOf(styled.result.document, "title-text"));
}

TEST(GraphicsMotionStyle, ExplicitPhaseWinsAndTheOtherPhaseIsFilled) {
  // An explicit role keeps this out of the legacy skip.
  const std::string ownIn = R"({"type":"slide","direction":"left","startMs":500,"durationMs":250,"easing":"linear"})";
  const auto styled = styleOf(styledDocument(rect("plate", 0, 0, 1000, 400, R"(,"role":"plate")") + "," +
                                             text("name-text", "name", 20, 20, R"(,"animations":{"in":)" + ownIn + "}")),
                              styleFrom(kOrderStyle));
  ASSERT_TRUE(styled.result.applied);
  const auto& doc = styled.result.document;
  const auto* in = animationOf(doc, "name-text", "in");
  ASSERT_TRUE(in);
  EXPECT_EQ(Json::parse(ownIn)->stringify(), in->stringify()) << "the layer's own in is byte-identical";
  const auto* out = animationOf(doc, "name-text", "out");
  ASSERT_TRUE(out) << "the missing phase is filled";
  EXPECT_EQ("fade", out->getString("type"));
  EXPECT_EQ("ease-in", out->getString("easing"));
}

TEST(GraphicsMotionStyle, MirroredOutReversesOrderReversesEasesAndAppliesSpeed) {
  const auto styled = styleOf(styledDocument(rect("plate", 0, 0, 1000, 400) + "," + text("name-text", "name", 20, 20)),
                              styleFrom(kOrderStyle));
  ASSERT_TRUE(styled.result.applied);
  const auto& doc = styled.result.document;
  const auto* primary = animationOf(doc, "name-text", "out");
  const auto* plate = animationOf(doc, "plate", "out");
  ASSERT_TRUE(primary && plate);
  EXPECT_EQ(0, primary->getNumber("startMs"));
  EXPECT_EQ(212.5, primary->getNumber("durationMs"));
  EXPECT_EQ("ease-in", primary->getString("easing"));
  EXPECT_EQ(56.25, plate->getNumber("startMs"));
  EXPECT_EQ(237.5, plate->getNumber("durationMs"));
  EXPECT_EQ("expo-out", plate->getString("easing"));
}

TEST(GraphicsMotionStyle, OwnOutRolesReplaceTheMirror) {
  const auto styled = styleOf(styledDocument(rect("plate", 0, 0, 1000, 400) + "," + text("name-text", "name", 20, 20)),
                              styleFrom(R"({"in":{"order":["plate","primary"],"gapMs":90,"roles":{
                                  "plate":{"type":"fade","durationMs":380},"primary":{"type":"fade","durationMs":340}}},
                                "out":{"order":["primary","plate"],"gapMs":50,"roles":{
                                  "primary":{"type":"fade","durationMs":100,"easing":"linear"},
                                  "plate":{"type":"wipe","direction":"right","durationMs":200,"easing":"ease-in"}}}})"));
  ASSERT_TRUE(styled.result.applied);
  const auto& doc = styled.result.document;
  const auto* primary = animationOf(doc, "name-text", "out");
  const auto* plate = animationOf(doc, "plate", "out");
  ASSERT_TRUE(primary && plate);
  EXPECT_EQ(0, primary->getNumber("startMs"));
  EXPECT_EQ(100, primary->getNumber("durationMs"));
  EXPECT_EQ("linear", primary->getString("easing"));
  EXPECT_EQ(50, plate->getNumber("startMs"));
  EXPECT_EQ("wipe", plate->getString("type"));
  EXPECT_EQ("right", plate->getString("direction"));
  EXPECT_EQ("ease-in", plate->getString("easing"));
}

TEST(GraphicsMotionStyle, DecorationRidesItsParent) {
  const std::string card = R"({"id":"card","type":"group","x":0,"y":0,"width":1000,"height":400,"children":[)" +
      rect("card-bg", 0, 0, 1000, 400) + "," + rect("card-wash", 0, 0, 1000, 400, R"(,"role":"decoration")") + "," +
      text("name-text", "name", 20, 20) + "]}";
  const auto styled = styleOf(styledDocument(card + "," + rect("scanlines", 0, 0, 1000, 10, R"(,"role":"decoration")")),
                              styleFrom(kStressStyle));
  ASSERT_TRUE(styled.result.applied);
  const auto& doc = styled.result.document;
  EXPECT_FALSE(findNode(*doc.get("layers"), "card-wash")->get("animations")) << "decoration rides the card";
  // Top level, its parent is the graphic: the decoration move never applies, only the graphic fade (ruling T3-cv1).
  ASSERT_TRUE(animationOf(doc, "scanlines", "in"));
  EXPECT_EQ("fade", animationOf(doc, "scanlines", "in")->getString("type"));
  EXPECT_EQ(400, animationOf(doc, "scanlines", "in")->getNumber("durationMs")) << "the stress style's first move (plate grow)";
  EXPECT_TRUE(findNode(*doc.get("layers"), "card")->get("animations"));
}

TEST(GraphicsMotionStyle, RoleMotionGoesOnTheHighestRoleNode) {
  const std::string card = R"({"id":"card","type":"group","x":0,"y":0,"width":1000,"height":400,"children":[)" +
      rect("card-bg", 0, 0, 1000, 400) + "," + text("name-text", "name", 20, 20) + "," + R"({"id":"plain-text","type":"text","x":20,"y":80,"width":400,"height":30,"text":"Fixed","font":"Arial","fontSize":20,"color":"#FFFFFF"})" + "]}";
  const auto styled = styleOf(styledDocument(card), styleFrom(kOrderStyle));
  ASSERT_TRUE(styled.result.applied);
  const auto& layers = *styled.result.document.get("layers");
  EXPECT_TRUE(findNode(layers, "card")->get("animations")) << "the group carries the plate role";
  EXPECT_FALSE(findNode(layers, "card-bg")->get("animations")) << "same role rides";
  EXPECT_FALSE(findNode(layers, "plain-text")->get("animations")) << "no role rides";
  EXPECT_TRUE(findNode(layers, "name-text")->get("animations")) << "another role nests on top";
  EXPECT_EQ(90, startOf(styled.result.document, "name-text"));
}

TEST(GraphicsMotionStyle, SameRoleSiblingsShareTheirGroupsUnit) {
  const std::string names = R"({"id":"names","type":"group","x":0,"y":0,"width":1000,"height":200,"children":[)" +
      text("name-text", "name", 20, 20) + "," + text("question-text", "question", 20, 60) + "]}";
  const auto styled = styleOf(styledDocument(names + "," + text("title-text", "title", 20, 300)), styleFrom(kOrderStyle));
  ASSERT_TRUE(styled.result.applied);
  const auto& layers = *styled.result.document.get("layers");
  EXPECT_TRUE(findNode(layers, "names")->get("animations"));
  EXPECT_FALSE(findNode(layers, "name-text")->get("animations"));
  EXPECT_FALSE(findNode(layers, "question-text")->get("animations"));
  EXPECT_EQ(0, startOf(styled.result.document, "names")) << "primary is the first present role";
  EXPECT_EQ(90, startOf(styled.result.document, "title-text"));
  std::string error;
  const auto loaded = GraphicsTemplate::load(styled.result.document.stringify(), error);
  ASSERT_TRUE(loaded) << error;
  EXPECT_EQ(2u, loaded->motionSummary().units);
}

TEST(GraphicsMotionStyle, WordStaggerOnAWrappingTextBecomesLineStagger) {
  const auto styled = styleOf(
      styledDocument(std::string(R"({"id":"name-text","type":"text","x":20,"y":20,"width":400,"height":60,"text":{"field":"name"},"font":"Arial","fontSize":20,"color":"#FFFFFF","maxLines":2,"overflow":"wrap-then-ellipsis"})") + "," +
                     text("title-text", "title", 20, 200)),
      styleFrom(kStressStyle));
  ASSERT_TRUE(styled.result.applied);
  const auto& layers = *styled.result.document.get("layers");
  const auto* wrapped = findNode(layers, "name-text")->get("stagger");
  ASSERT_TRUE(wrapped);
  EXPECT_EQ("line", wrapped->getString("by"));
  EXPECT_EQ(40, wrapped->getNumber("ms"));
  const auto* plain = findNode(layers, "title-text")->get("stagger");
  ASSERT_TRUE(plain);
  EXPECT_EQ("word", plain->getString("by"));
  EXPECT_EQ(30, plain->getNumber("ms"));
  std::string error;
  EXPECT_TRUE(GraphicsTemplate::load(styled.result.document.stringify(), error)) << error;
}

TEST(GraphicsMotionStyle, StaggerOnlyGoesOnATextThatOwnsItsUnit) {
  // Proposed ruling 3: primary sits on a group (two primaries share it), so the role stagger is skipped and noted.
  const std::string names = R"({"id":"names","type":"group","x":0,"y":0,"width":1000,"height":200,"children":[)" +
      text("name-text", "name", 20, 20) + "," + text("question-text", "question", 20, 60) + "]}";
  const auto styled = styleOf(styledDocument(names), styleFrom(kStressStyle));
  ASSERT_TRUE(styled.result.applied);
  const auto& layers = *styled.result.document.get("layers");
  EXPECT_FALSE(findNode(layers, "names")->get("stagger"));
  EXPECT_FALSE(findNode(layers, "name-text")->get("stagger"));
  EXPECT_FALSE(styled.result.notes.empty());
  std::string error;
  EXPECT_TRUE(GraphicsTemplate::load(styled.result.document.stringify(), error)) << error << " (template-stagger-needs-motion must not fire)";
}

TEST(GraphicsMotionStyle, FoldsLowestPriorityRolesToStayWithinSixteenUnits) {
  // 18 role nodes: 1 plate, 7 accents, 8 primaries, 1 secondary, 1 label (all top level, so no sharing).
  std::string layers = rect("plate", 0, 0, 1000, 400, R"(,"role":"plate")");
  for (int i = 0; i < 7; ++i) layers += "," + rect("accent-" + std::to_string(i), 900, i * 20, 10, 10, R"(,"role":"accent")");
  for (int i = 0; i < 8; ++i) layers += "," + text("primary-" + std::to_string(i), "name", 20, i * 30, R"(,"role":"primary")");
  layers += "," + text("title-text", "title", 500, 20) + "," + text("label-text", "label", 500, 60);
  const auto styled = styleOf(styledDocument(layers), styleFrom(kOrderStyle));
  ASSERT_TRUE(styled.result.applied);
  EXPECT_EQ((std::vector<std::string>{"label", "secondary"}), styled.result.foldedRoles);
  const auto& doc = styled.result.document;
  EXPECT_FALSE(findNode(*doc.get("layers"), "label-text")->get("animations"));
  EXPECT_FALSE(findNode(*doc.get("layers"), "title-text")->get("animations"));
  std::string error;
  const auto loaded = GraphicsTemplate::load(doc.stringify(), error);
  ASSERT_TRUE(loaded) << error;
  EXPECT_LE(loaded->motionSummary().units, kGraphicsMotionStyleUnitCap);
}

TEST(GraphicsMotionStyle, TileNameFamilyFoldsToFiveUnits) {
  const std::string layers = rect("plate", 0, 0, 1000, 400) + "," + rect("edge", 0, 0, 4, 400) + "," + rect("edge-2", 996, 0, 4, 400) + "," +
      text("name-text", "name", 20, 20) + "," + text("title-text", "title", 20, 60) + "," + text("label-text", "label", 20, 100);
  const auto styled = styleOf(styledDocument(layers, R"("metadata":{"tileName":"full"},)"), styleFrom(kOrderStyle));
  ASSERT_TRUE(styled.result.applied);
  EXPECT_EQ((std::vector<std::string>{"label"}), styled.result.foldedRoles);
  std::string error;
  const auto loaded = GraphicsTemplate::load(styled.result.document.stringify(), error);
  ASSERT_TRUE(loaded) << error;
  EXPECT_LE(loaded->motionSummary().units, kGraphicsMotionStyleTileNameUnitCap);
  EXPECT_EQ(0u, loaded->motionSummary().staggerUnits) << "tile plates never stagger";
}

TEST(GraphicsMotionStyle, TemplateLevelTransitionBecomesNoneWhenApplied) {
  const auto styled = styleOf(styledDocument(rect("plate", 0, 0, 1000, 400) + "," + text("name-text", "name", 20, 20)),
                              styleFrom(kOrderStyle));
  ASSERT_TRUE(styled.result.applied);
  EXPECT_EQ(Json::parse(R"({"in":{"type":"none"},"out":{"type":"none"}})")->stringify(),
            styled.result.document.get("animations")->stringify());
  // Nothing to move (an unbound text has no role): the document, transition included, is the base's.
  const auto plain = styleOf(styledDocument(R"({"id":"t","type":"text","x":0,"y":0,"width":100,"height":30,"text":"Hi","font":"Arial","fontSize":20,"color":"#FFFFFF"})"),
                             styleFrom(kOrderStyle));
  EXPECT_FALSE(plain.result.applied);
  EXPECT_EQ(plain.base->document().stringify(), plain.result.document.stringify());
}

// ---- Ruling T3-cv1: top-level riders fade with the graphic instead of cutting ----

namespace {
// plate, accent, primary, secondary, label all present: the mirrored out (speed 1.6) ends with the plate at
// 360 / 1.6 + 380 / 1.6 = 462.5 ms. The first role with a move is plate (380 ms).
std::string fullLowerThird(const std::string& extra) {
  return styledDocument(rect("plate", 0, 0, 1000, 400) + "," + rect("strip", 0, 0, 4, 10) + "," + text("name-text", "name", 20, 20) + "," +
                        text("title-text", "title", 20, 60) + "," + text("label-text", "label", 20, 100) + "," + extra);
}

void expectGraphicFade(const Json& document, const std::string& id) {
  const auto* in = animationOf(document, id, "in");
  const auto* out = animationOf(document, id, "out");
  ASSERT_TRUE(in && out) << id;
  EXPECT_EQ("fade", in->getString("type")) << id;
  EXPECT_EQ(0, in->getNumber("startMs")) << id;
  EXPECT_EQ(380, in->getNumber("durationMs")) << id;
  EXPECT_EQ("ease-out", in->getString("easing")) << id;
  EXPECT_EQ("fade", out->getString("type")) << id;
  EXPECT_EQ(82.5, out->getNumber("startMs")) << id;
  EXPECT_EQ(380, out->getNumber("durationMs")) << id;
  EXPECT_EQ("ease-in", out->getString("easing")) << id;
}
}  // namespace

TEST(GraphicsMotionStyle, TopLevelDecorationFadesWithTheGraphic) {
  const auto styled = styleOf(fullLowerThird(rect("wash", 0, 0, 1000, 400, R"(,"role":"decoration","opacity":0.1)")), styleFrom(kOrderStyle));
  ASSERT_TRUE(styled.result.applied);
  const auto& doc = styled.result.document;
  expectGraphicFade(doc, "wash");
  // Its out ends exactly when the last out unit (the plate) ends.
  const auto* plate = animationOf(doc, "plate", "out");
  ASSERT_TRUE(plate);
  EXPECT_EQ(462.5, plate->getNumber("startMs") + plate->getNumber("durationMs"));
  std::string error;
  const auto loaded = GraphicsTemplate::load(doc.stringify(), error);
  ASSERT_TRUE(loaded) << error;
  EXPECT_EQ(462.5, loaded->motionSummary().outMs);
  EXPECT_FALSE(loaded->motionSummary().inFollows) << "no root layer is left to follow the `none` transition";
}

TEST(GraphicsMotionStyle, TopLevelRolelessLayersFadeWithTheGraphic) {
  const std::string literal = R"({"id":"literal","type":"text","x":500,"y":300,"width":200,"height":30,"text":"Fixed","font":"Arial","fontSize":20,"color":"#FFFFFF"})";
  const std::string box = R"({"id":"box","type":"group","x":500,"y":340,"width":200,"height":40,"children":[)"
      R"({"id":"box-text","type":"text","x":0,"y":0,"width":200,"height":30,"text":"Also fixed","font":"Arial","fontSize":20,"color":"#FFFFFF"}]})";
  const auto styled = styleOf(fullLowerThird(literal + "," + box), styleFrom(kOrderStyle));
  ASSERT_TRUE(styled.result.applied);
  const auto& doc = styled.result.document;
  expectGraphicFade(doc, "literal");
  expectGraphicFade(doc, "box");
  EXPECT_FALSE(findNode(*doc.get("layers"), "box-text")->get("animations")) << "a nested rider rides its group's fade";
  std::string error;
  EXPECT_TRUE(GraphicsTemplate::load(doc.stringify(), error)) << error;
}

TEST(GraphicsMotionStyle, SynthesizedFadesFoldBeforeAnyRole) {
  // 16 role units plus two top-level decorations: the two fades fold (the units stay at 16), no role folds.
  std::string layers = rect("plate", 0, 0, 1000, 400, R"(,"role":"plate")");
  for (int i = 0; i < 7; ++i) layers += "," + rect("accent-" + std::to_string(i), 900, i * 20, 10, 10, R"(,"role":"accent")");
  for (int i = 0; i < 8; ++i) layers += "," + text("primary-" + std::to_string(i), "name", 20, i * 30, R"(,"role":"primary")");
  layers += "," + rect("wash-a", 0, 0, 1000, 400, R"(,"role":"decoration")") + "," + rect("wash-b", 0, 0, 1000, 400, R"(,"role":"decoration")");
  const auto styled = styleOf(styledDocument(layers), styleFrom(kOrderStyle));
  ASSERT_TRUE(styled.result.applied);
  EXPECT_TRUE(styled.result.foldedRoles.empty());
  EXPECT_FALSE(findNode(*styled.result.document.get("layers"), "wash-a")->get("animations"));
  EXPECT_FALSE(findNode(*styled.result.document.get("layers"), "wash-b")->get("animations"));
  bool noted = false;
  for (const auto& note : styled.result.notes) noted = noted || note.find("graphic fade folded on wash-a,wash-b") != std::string::npos;
  EXPECT_TRUE(noted);
  std::string error;
  const auto loaded = GraphicsTemplate::load(styled.result.document.stringify(), error);
  ASSERT_TRUE(loaded) << error;
  EXPECT_EQ(kGraphicsMotionStyleUnitCap, loaded->motionSummary().units);
}

TEST(GraphicsMotionStyle, LegacyAuthoredTemplatesAreLeftUntouched) {
  std::string error;
  const auto base = GraphicsTemplate::load(readFile(kStyleFixtures / "legacy-studio-hour-lower-third.json"), error);
  ASSERT_TRUE(base) << error;
  GraphicsStyledDocument styled;
  ASSERT_TRUE(applyGraphicsMotionStyle(*base, styleFrom(kStressStyle), styled, error)) << error;
  EXPECT_FALSE(styled.applied);
  EXPECT_EQ(base->document().stringify(), styled.document.stringify());
  EXPECT_EQ(base.get(), styleTemplate(base, styleFrom(kStressStyle)).get());
}

TEST(GraphicsMotionStyle, RoleInOrderWithoutAMoveRidesAndARoleOutsideOrderIsIgnored) {
  // accent is in order with no move: no motion and no slot. label has a move but is not in order: ignored.
  const auto styled = styleOf(styledDocument(rect("plate", 0, 0, 1000, 400) + "," + rect("strip", 0, 0, 4, 10) + "," +
                                             text("name-text", "name", 20, 20) + "," + text("label-text", "label", 20, 60)),
                              styleFrom(R"({"in":{"order":["plate","accent","primary"],"gapMs":90,"roles":{
                                  "plate":{"type":"fade","durationMs":300},"primary":{"type":"fade","durationMs":300},
                                  "label":{"type":"fade","durationMs":300}}}})"));
  ASSERT_TRUE(styled.result.applied);
  const auto& layers = *styled.result.document.get("layers");
  // No role motion: at the top level they only fade with the graphic (ruling T3-cv1), never the label move.
  for (const char* id : {"strip", "label-text"}) {
    const auto* in = animationOf(styled.result.document, id, "in");
    ASSERT_TRUE(in) << id;
    EXPECT_EQ("fade", in->getString("type")) << id;
    EXPECT_EQ(0, in->getNumber("startMs")) << id;
    EXPECT_EQ(300, in->getNumber("durationMs")) << id;
  }
  EXPECT_EQ(90, startOf(styled.result.document, "name-text")) << "the moveless accent takes no slot";
}

TEST(GraphicsMotionStyle, CrawlRidesItsBandAndItsScrollIsUnchanged) {
  const std::string top = R"("metadata":{"motionFamily":"crawl"},)";
  const std::string band = R"({"id":"band","type":"group","x":0,"y":300,"width":1000,"height":60,"role":"plate","children":[)" +
      rect("band-bg", 0, 0, 1000, 60) + "," +
      R"({"id":"ticker","type":"crawl","x":0,"y":10,"width":1000,"height":40,"speed":120,"mode":"loop","font":"Arial","fontSize":20,"color":"#FFFFFF","items":{"field":"items"}}]})";
  const auto base = styledDocument(band, top);
  const auto styled = styleOf(base, styleFrom(kStressStyle));
  ASSERT_TRUE(styled.result.applied);
  const auto& layers = *styled.result.document.get("layers");
  EXPECT_TRUE(findNode(layers, "band")->get("animations"));
  EXPECT_FALSE(findNode(layers, "ticker")->get("animations")) << "the base crawl move does not reach the crawl";
  std::string error;
  const auto loaded = GraphicsTemplate::load(styled.result.document.stringify(), error);
  ASSERT_TRUE(loaded) << error;
  GraphicsDrawing before, after;
  ASSERT_TRUE(styled.base->resolve(styled.base->defaultFields(), Json::Object{}, before, error)) << error;
  ASSERT_TRUE(loaded->resolve(loaded->defaultFields(), Json::Object{}, after, error)) << error;
  ASSERT_TRUE(before.crawl && after.crawl);
  EXPECT_EQ(before.crawl->speed, after.crawl->speed);
  EXPECT_EQ(before.crawl->passWidth, after.crawl->passWidth);
  EXPECT_EQ(before.crawl->window.x, after.crawl->window.x);
  EXPECT_EQ(before.crawl->window.width, after.crawl->window.width);
  EXPECT_EQ(before.crawl->loop, after.crawl->loop);
  // Only a crawl family that names a crawl move moves the crawl itself.
  const auto named = styleOf(base, styleFrom(std::string(R"({"in":{"order":["plate","crawl"],"gapMs":50,"roles":{"plate":{"type":"fade","durationMs":200}}},)"
                                                         R"("families":{"crawl":{"in":{"roles":{"crawl":{"type":"fade","durationMs":200}}}}}})")));
  ASSERT_TRUE(named.result.applied);
  EXPECT_TRUE(findNode(*named.result.document.get("layers"), "ticker")->get("animations"));
}

TEST(GraphicsMotionStyle, ATemplateThatLoadsTodayStillLoadsUnderAnyStyle) {
  std::vector<std::pair<std::string, std::string>> templates;  // name, text
  for (const auto& definition : GraphicsTemplate::curated()) templates.emplace_back(definition->id(), definition->document().stringify());
  for (const auto& pack : fs::directory_iterator(kShippedPacks)) {
    if (!pack.is_directory() || !fs::exists(pack.path() / "templates")) continue;
    for (const auto& file : fs::directory_iterator(pack.path() / "templates"))
      templates.emplace_back(pack.path().filename().string() + "/" + file.path().filename().string(), readFile(file.path()));
  }
  ASSERT_GE(templates.size(), 100u);
  // Each shipped template also without its layer motion (as Task 12 regenerates them), so the resolver really runs on real geometry.
  const auto strip = [](const Json& value, const auto& self) -> Json {
    if (value.isArray()) {
      Json::Array items;
      for (const auto& item : value.asArray()) items.push_back(self(item, self));
      return items;
    }
    if (!value.isObject()) return value;
    Json::Object object = value.asObject();
    if (object.count("type") && object.count("id")) { object.erase("animations"); object.erase("stagger"); }
    if (auto children = object.find("children"); children != object.end()) children->second = self(children->second, self);
    return object;
  };
  const GraphicsMotionStyle styles[] = {styleFrom(kSpecExample), styleFrom(kStressStyle)};
  size_t styledCount = 0;
  for (const auto& [name, textValue] : templates) {
    std::string error;
    const auto base = GraphicsTemplate::load(textValue, error);
    ASSERT_TRUE(base) << name << ": " << error;
    Json::Object stripped = base->document().asObject();
    stripped["layers"] = strip(stripped["layers"], strip);
    const auto bare = GraphicsTemplate::load(Json(stripped).stringify(), error);
    ASSERT_TRUE(bare) << name << " (stripped): " << error;
    for (const auto& style : styles) {
      for (const auto& definition : {base, bare}) {
        const auto result = styleTemplate(definition, style);
        ASSERT_TRUE(result) << name;
        EXPECT_LE(result->motionSummary().inMs, 3000) << name;
        EXPECT_LE(result->motionSummary().outMs, 3000) << name;
        GraphicsStyledDocument styled;
        ASSERT_TRUE(applyGraphicsMotionStyle(*definition, style, styled, error)) << name << ": " << error;
        if (!styled.applied) continue;
        ++styledCount;
        // The styled document itself loads: styleTemplate never had to fall back.
        const auto loaded = GraphicsTemplate::load(styled.document.stringify(), error);
        EXPECT_TRUE(loaded) << name << ": " << error;
        EXPECT_NE(definition.get(), result.get()) << name;
        const size_t cap = motionFamilyOf(definition->document()) == "tile-name" ? kGraphicsMotionStyleTileNameUnitCap : kGraphicsMotionStyleUnitCap;
        if (loaded && loaded->motionSummary().units > cap) {
          // Only units the template authored itself may exceed the cap.
          EXPECT_EQ(definition->motionSummary().units, loaded->motionSummary().units) << name;
        }
      }
    }
  }
  EXPECT_GT(styledCount, templates.size()) << "the stripped templates are styled";
}

TEST(GraphicsMotionStyle, StyledDefinitionHashDiffersAndBaseIsUnchanged) {
  std::string error;
  const auto base = GraphicsTemplate::load(styledDocument(rect("plate", 0, 0, 1000, 400) + "," + text("name-text", "name", 20, 20)), error);
  ASSERT_TRUE(base) << error;
  const auto before = base->document().stringify();
  const auto hash = base->hash();
  const auto styled = styleTemplate(base, styleFrom(kOrderStyle));
  ASSERT_TRUE(styled);
  EXPECT_NE(base.get(), styled.get());
  EXPECT_NE(hash, styled->hash());
  EXPECT_EQ(hash, base->hash());
  EXPECT_EQ(before, base->document().stringify());
  EXPECT_EQ("test-pack@7", styled->document().get("metadata")->getString("motionStyle"));
  EXPECT_EQ(base->id(), styled->id());
  EXPECT_EQ(base->version(), styled->version());
  EXPECT_TRUE(styled->motionSummary().layered);
}

TEST(GraphicsMotionStyle, GoldenResolvedMotionMatchesFixtures) {
  const bool update = std::getenv("UPDATE_GRAPHICS_FIXTURES") != nullptr;
  size_t checked = 0;
  for (const auto& entry : fs::directory_iterator(kStyleFixtures)) {
    if (entry.path().extension() != ".json") continue;
    const auto fixture = Json::parse(readFile(entry.path()));
    ASSERT_TRUE(fixture) << entry.path();
    const auto* tpl = fixture->get("template");
    const auto* style = fixture->get("style");
    if (!tpl || !style) continue;  // a plain template fixture (the legacy copy)
    GraphicsMotionStyle parsed;
    std::string error;
    ASSERT_TRUE(readGraphicsMotionStyle(*style, "golden", "1", parsed, error)) << entry.path() << ": " << error;
    const auto styled = styleOf(tpl->stringify(), parsed);
    Json::Object animations, staggers;
    collectMotion(*styled.result.document.get("layers"), animations, staggers);
    Json::Array folded;
    for (const auto& role : styled.result.foldedRoles) folded.push_back(role);
    Json::Object expected{{"applied", styled.result.applied}, {"animations", animations}, {"stagger", staggers},
                          {"foldedRoles", folded}, {"templateAnimations", *styled.result.document.get("animations")}};
    const auto* want = fixture->get("expected");
    if (update) {
      Json::Object rewritten = fixture->asObject();
      rewritten["expected"] = expected;
      std::ofstream(entry.path(), std::ios::binary) << prettyJson(Json(rewritten)) << "\n";
    } else {
      ASSERT_TRUE(want) << entry.path() << " has no expected block (run with UPDATE_GRAPHICS_FIXTURES=1)";
      EXPECT_EQ(prettyJson(*want), prettyJson(Json(expected))) << entry.path();
    }
    std::string loadError;
    EXPECT_TRUE(GraphicsTemplate::load(styled.result.document.stringify(), loadError)) << entry.path() << ": " << loadError;
    ++checked;
  }
  EXPECT_GE(checked, 3u);
}

// ---- Task 1 carried review items (T1-m1..m4) ----

TEST(GraphicsMotionStyle, GroupRoleSkipsDecorationShapes) {
  // The wash is the group's largest shape but is decoration: the card takes its plate's role instead.
  const std::string layers = R"({"id":"card","type":"group","x":0,"y":0,"width":1000,"height":400,"children":[)"
      R"({"id":"wash","type":"rect","x":0,"y":0,"width":1000,"height":400,"fill":"#FFFFFF","role":"decoration"},)"
      R"({"id":"card-bg","type":"rect","x":10,"y":10,"width":600,"height":100,"fill":"#102030"},)"
      R"({"id":"card-text","type":"text","x":20,"y":20,"width":300,"height":40,"text":{"field":"name"},"font":"Arial","fontSize":20,"color":"#FFFFFF"}]})";
  std::string error;
  const auto definition = load(document(layers), error);
  ASSERT_TRUE(definition) << error;
  const auto roles = rolesOf(*definition);
  EXPECT_EQ("plate", roles.at("card-bg").role);
  EXPECT_EQ("plate", roles.at("card").role);
}

TEST(GraphicsMotionStyle, ExplicitRoleBeatsAFieldBinding) {
  std::string error;
  const auto definition = load(document(textLayer("name-text", "name", 10) + "," +
      R"({"id":"tag","type":"text","x":20,"y":60,"width":400,"height":30,"text":{"field":"name"},"font":"Arial","fontSize":20,"color":"#FFFFFF","role":"label"})"), error);
  ASSERT_TRUE(definition) << error;
  const auto roles = rolesOf(*definition);
  EXPECT_EQ("primary", roles.at("name-text").role);
  EXPECT_EQ("label", roles.at("tag").role);
  EXPECT_FALSE(roles.at("tag").inferred);
}

TEST(GraphicsMotionStyle, FlowChildrenArePlacedBeforePlateContainment) {
  // The text is the second child of a horizontal flow, so it lands at x = 300..500. Only plates covering the
  // placed box contain it (0.5 px tolerance); none of them covers the whole bounds.
  const std::string layers = R"({"id":"row","type":"group","x":0,"y":100,"width":800,"height":40,"flow":"horizontal","children":[)"
      R"({"id":"spacer","type":"rect","x":0,"y":0,"width":300,"height":40,"fill":"#000000"},)"
      R"({"id":"row-text","type":"text","x":0,"y":0,"width":200,"height":40,"text":{"field":"name"},"font":"Arial","fontSize":20,"color":"#FFFFFF"}]},)"
      R"({"id":"placed-plate","type":"rect","x":290,"y":95,"width":230,"height":50,"fill":"#102030"},)"
      R"({"id":"edge-plate","type":"rect","x":300.5,"y":100,"width":199.5,"height":40,"fill":"#102030"},)"
      R"({"id":"short-plate","type":"rect","x":300.6,"y":100,"width":199.4,"height":40,"fill":"#102030"},)"
      R"({"id":"unplaced-plate","type":"rect","x":0,"y":95,"width":210,"height":50,"fill":"#102030"})";
  std::string error;
  const auto definition = load(document(layers), error);
  ASSERT_TRUE(definition) << error;
  std::map<std::string, std::string> stored;
  for (const auto& node : definition->defaultLayout()) stored[node.id] = node.role;
  EXPECT_EQ("plate", stored.at("placed-plate"));
  EXPECT_EQ("plate", stored.at("edge-plate")) << "0.5 px short is within tolerance";
  EXPECT_EQ("accent", stored.at("short-plate")) << "0.6 px short is not";
  EXPECT_EQ("accent", stored.at("unplaced-plate")) << "the text's unplaced box would sit here";
}

TEST(GraphicsMotionStyle, DefaultLayoutStoresTheRoles) {
  std::string error;
  const auto definition = load(everyRule(), error);
  ASSERT_TRUE(definition) << error;
  std::map<std::string, std::pair<std::string, bool>> stored;
  for (const auto& node : definition->defaultLayout()) stored[node.id] = {node.role, node.roleInferred};
  EXPECT_EQ((std::pair<std::string, bool>{"primary", true}), stored.at("name-text"));
  EXPECT_EQ((std::pair<std::string, bool>{"plate", true}), stored.at("plate"));
  EXPECT_EQ((std::pair<std::string, bool>{"decoration", false}), stored.at("wash"));
  EXPECT_EQ((std::pair<std::string, bool>{"", false}), stored.at("literal-text"));
  EXPECT_EQ((std::pair<std::string, bool>{"crawl", true}), stored.at("crawl-band"));
}
