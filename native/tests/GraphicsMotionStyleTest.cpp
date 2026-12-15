#include "graphics/GraphicsMotionStyle.h"
#include "graphics/GraphicsTemplate.h"
#include "graphics/GraphicsTemplateDraft.h"
#include "modules/Sha256.h"
#include "gtest/gtest.h"
#include <chrono>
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
// The spec 6.2 example with the moves that do not exist yet swapped for ones
// that do (push -> rise, focus -> fade, back-out -> expo-out) and their
// parameters (from, radius, overshoot) dropped; Tasks 4-6 widen it.
const char* kSpecExample = R"({
  "in": {
    "order": ["plate", "accent", "primary", "secondary", "label", "media"],
    "gapMs": 90,
    "roles": {
      "plate":     {"type": "rise", "distance": 12, "durationMs": 380, "easing": "expo-out"},
      "accent":    {"type": "wipe", "direction": "left", "durationMs": 300, "easing": "quint-out"},
      "primary":   {"type": "fade", "durationMs": 340, "easing": "expo-out", "stagger": {"by": "word", "ms": 40}},
      "secondary": {"type": "rise", "distance": 10, "durationMs": 300, "easing": "expo-out"},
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
