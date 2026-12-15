// Pack motion style (#1420), Task 9: the core accepts `motionStyle` (a pack id)
// on graphics instance create/update, the authoring preview and row
// thumbnails. Under layers "own" the revision draws the pack-styled definition,
// the template-level in/out become none and the style is part of the content
// hash; under layers "whole", with no style, or when the style has nothing to
// move, the revision and its hash are exactly today's.

#include "GraphicsRegistryBusyRetry.h"
#include "gtest/gtest.h"

#include "graphics/GraphicsInstances.h"
#include "graphics/GraphicsMotion.h"
#include "graphics/GraphicsTemplate.h"
#include "graphics/GraphicsTemplateDraft.h"
#include "modules/Sha256.h"
#include "rpc/Json.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <thread>

namespace {
using corevideo::graphics::GraphicsInstances;
using corevideo::modules::CompositorRenderPlan;
using corevideo::modules::CompositorRenderPlanLayer;
using corevideo::modules::ProgramFrame;
using corevideo::rpc::Json;
namespace fs = std::filesystem;

const fs::path kShippedPacks = fs::path(std::string(COREVIDEO_REPO_ROOT)) / "native" / "resources" / "graphics-packs";

std::string utf8(const fs::path& path) {
  const auto value = path.u8string();
  return std::string(reinterpret_cast<const char*>(value.data()), value.size());
}
std::string readFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream out;
  out << in.rdbuf();
  return out.str();
}
void writeFile(const fs::path& path, const std::string& text) {
  fs::create_directories(path.parent_path());
  std::ofstream(path, std::ios::binary) << text;
}
bool waitFor(const std::function<bool()>& done, std::chrono::seconds limit = std::chrono::seconds(20)) {
  const auto until = std::chrono::steady_clock::now() + limit;
  while (!done()) {
    if (std::chrono::steady_clock::now() > until) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return true;
}

// Strips every layer's own `animations` (and loops), so the template carries no layer motion.
Json stripLayerMotion(const Json& layers) {
  Json::Array out;
  for (const auto& layer : layers.asArray()) {
    auto copy = layer.asObject();
    copy.erase("animations");
    if (const auto found = copy.find("children"); found != copy.end()) found->second = stripLayerMotion(found->second);
    out.emplace_back(std::move(copy));
  }
  return out;
}

// plate 0..300, accent 100..300, primary 200..450: in = 450 ms. The mirror (speed 1)
// reverses it: primary 0..250, accent 100..300, plate 200..500: out = 500 ms.
const char* kStyleA = R"({"in":{"order":["plate","accent","primary"],"gapMs":100,"roles":{
  "plate":{"type":"fade","durationMs":300,"easing":"linear"},
  "accent":{"type":"fade","durationMs":200,"easing":"linear"},
  "primary":{"type":"fade","durationMs":250,"easing":"linear"}}},"out":{"mirror":true,"speed":1}})";
// Same order, a longer primary: in = 600 ms.
const char* kStyleB = R"({"in":{"order":["plate","accent","primary"],"gapMs":100,"roles":{
  "plate":{"type":"fade","durationMs":300,"easing":"linear"},
  "accent":{"type":"fade","durationMs":200,"easing":"linear"},
  "primary":{"type":"fade","durationMs":400,"easing":"linear"}}},"out":{"mirror":true,"speed":1}})";
constexpr double kStyleAInMs = 450, kStyleAOutMs = 500;

// A temp built-in packs directory. Each pack is a copy of news-signal cut down to
// four templates: `<id>-lower-third` (explicit roles, no layer motion),
// `<id>-legacy` (the shipped lower third with its layer motion and no roles: a
// v1-pinned design the style must leave alone), and the tile name pair (no layer motion).
struct MotionPacks {
  fs::path root;
  MotionPacks() {
    static std::atomic<int> sequence{0};
    root = fs::temp_directory_path() / ("cvp-motion-style-packs-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(++sequence));
    fs::create_directories(root);
  }
  ~MotionPacks() { std::error_code ec; fs::remove_all(root, ec); }
  void add(const std::string& id, const char* motion) {
    const auto dir = root / id;
    fs::copy(kShippedPacks / "news-signal", dir, fs::copy_options::recursive);
    const auto shipped = dir / "templates";
    const auto read = [&](const std::string& file) { return Json::parse(readFile(shipped / file))->asObject(); };
    auto lower = read("lower-third.json"), legacy = read("lower-third.json");
    auto full = read("tile-name.json"), compact = read("tile-name-compact.json");
    for (const auto& entry : fs::directory_iterator(shipped)) fs::remove(entry.path());
    lower["templateId"] = id + "-lower-third";
    Json::Array roled;
    for (const auto& layer : stripLayerMotion(lower.at("layers")).asArray()) {
      auto copy = layer.asObject();
      const auto layerId = layer.getString("id");
      copy["role"] = layerId == "strip" ? "accent" : layerId == "name-bar" ? "plate" : layerId == "highlight" ? "decoration" : "primary";
      roled.emplace_back(std::move(copy));
    }
    lower["layers"] = std::move(roled);
    legacy["templateId"] = id + "-legacy";
    full["templateId"] = id + "-tile-name";
    full["layers"] = stripLayerMotion(full.at("layers"));
    compact["templateId"] = id + "-tile-name-compact";
    compact["layers"] = stripLayerMotion(compact.at("layers"));
    writeFile(shipped / "lower-third.json", Json(lower).stringify());
    writeFile(shipped / "legacy.json", Json(legacy).stringify());
    writeFile(shipped / "tile-name.json", Json(full).stringify());
    writeFile(shipped / "tile-name-compact.json", Json(compact).stringify());
    auto manifest = Json::parse(readFile(dir / "pack.json"))->asObject();
    manifest["id"] = id;
    manifest["templates"] = Json::Array{"templates/lower-third.json", "templates/legacy.json",
                                        "templates/tile-name.json", "templates/tile-name-compact.json"};
    if (motion) manifest["motion"] = *Json::parse(motion);
    writeFile(dir / "pack.json", Json(manifest).stringify());
  }
};

Json request(const std::string& id, const std::string& type, Json::Object fields = {}) {
  static int sequence = 0;
  fields["schemaVersion"] = 1;
  fields["requestId"] = "motion-style-" + std::to_string(++sequence);
  fields["clientId"] = "test-client";
  fields["coreEpoch"] = "test-core";
  if (!id.empty()) fields["instanceId"] = id;
  return Json::Object{{"type", type}, {"graphics", std::move(fields)}};
}
std::string reason(const GraphicsInstances& state) { return state.snapshot().get("lastResult")->getString("reason"); }
const Json* rowFor(const GraphicsInstances& state, const std::string& id) {
  for (const auto& item : state.snapshot().get("instances")->asArray()) if (item.getString("instanceId") == id) return &item;
  return nullptr;
}
const Json* catalogRow(const GraphicsInstances& state, const std::string& id) {
  for (const auto& item : state.snapshot().get("templates")->asArray()) if (item.getString("templateId") == id) return &item;
  return nullptr;
}
double revisionOf(const GraphicsInstances& state, const std::string& id) {
  const auto* row = rowFor(state, id);
  return row ? row->getNumber("revision") : -1;
}

// Loads packs "motion-a" (style A), "motion-b" (style B) and "plain" (no motion block).
struct Fixture {
  double now = 0;
  MotionPacks packs;
  GraphicsInstances state{"test-core", [this] { return now; }};
  bool load() {
    packs.add("motion-a", kStyleA);
    packs.add("motion-b", kStyleB);
    packs.add("plain", nullptr);
    if (!state.loadBuiltInPacks(utf8(packs.root))) return false;
    return waitFor([&] {
      state.observe({});
      for (const auto* id : {"motion-a-lower-third", "motion-b-lower-third", "plain-lower-third", "motion-a-tile-name-compact"})
        if (!catalogRow(state, id)) return false;
      return true;
    });
  }
  Json::Object lowerThird(const std::string& templateId = "motion-a-lower-third") {
    return Json::Object{{"templateId", templateId}, {"templateVersion", 1}, {"scope", "global"},
                        {"fields", Json::Object{{"name", "Ada"}}}};
  }
  bool create(const std::string& id, Json::Object body) {
    return state.apply(request(id, "graphics-instance-create", std::move(body)));
  }
  // The preparation candidate for the instance's draft: its content hash and resolved input.
  const CompositorRenderPlanLayer* candidate(CompositorRenderPlan& plan, const std::string& layerId) {
    plan = {};
    plan.width = 1920; plan.height = 1080;
    state.append(plan, false);
    for (const auto& item : plan.graphicsPreparations) if (item.layerId == layerId) return &item;
    return nullptr;
  }
  std::string hashOf(const std::string& id) {
    if (!state.apply(request(id, "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", revisionOf(state, id)}})))
      return "show-refused:" + reason(state);
    CompositorRenderPlan plan;
    const auto* item = candidate(plan, "graphics:" + id);
    if (!item) return "no-candidate";
    std::string hex; static constexpr char digits[] = "0123456789abcdef";
    for (auto byte : item->overlay.graphicsContentHash) { hex += digits[byte >> 4]; hex += digits[byte & 15]; }
    return hex;
  }
  void ready(const std::string& id) {
    ProgramFrame frame;
    auto resource = std::make_shared<corevideo::graphics::GraphicsPreparedResource>();
    resource->native = std::make_shared<int>(1);
    frame.graphicsFacts.push_back({id, uint64_t(revisionOf(state, id)), "ready", "", resource});
    state.observe(frame);
  }
  void composed(const std::string& id) {
    ProgramFrame frame;
    frame.graphicsFacts.push_back({id, uint64_t(revisionOf(state, id)), "composition-eligible", ""});
    state.observe(frame);
  }
};
}  // namespace

TEST(GraphicsInstancesMotionStyle, CreateWithMotionStyleResolvesRoleMotion) {
  Fixture f;
  ASSERT_TRUE(f.load());
  auto body = f.lowerThird();
  body["motionStyle"] = "motion-a";
  ASSERT_TRUE(f.create("lt", body)) << reason(f.state);
  ASSERT_TRUE(f.state.apply(request("lt", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", revisionOf(f.state, "lt")}})));
  CompositorRenderPlan plan;
  const auto* item = f.candidate(plan, "graphics:lt");
  ASSERT_TRUE(item && item->overlay.graphicsTemplate && item->overlay.graphicsTemplate->definition);
  const auto& definition = *item->overlay.graphicsTemplate->definition;
  EXPECT_EQ("motion-a-lower-third", definition.id());
  EXPECT_EQ(1, definition.version());
  ASSERT_TRUE(definition.motionSummary().layered);
  EXPECT_EQ(kStyleAInMs, definition.motionSummary().inMs);
  EXPECT_EQ(kStyleAOutMs, definition.motionSummary().outMs);
  // Without a style the same template plays none of the style's role motion.
  ASSERT_TRUE(f.create("plain", f.lowerThird())) << reason(f.state);
  ASSERT_TRUE(f.state.apply(request("plain", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", revisionOf(f.state, "plain")}})));
  const auto* unstyled = f.candidate(plan, "graphics:plain");
  ASSERT_TRUE(unstyled && unstyled->overlay.graphicsTemplate) << [&] { std::string ids; for (const auto& item : plan.graphicsPreparations) ids += item.layerId + " "; return ids + reason(f.state); }();
  const auto& base = *unstyled->overlay.graphicsTemplate->definition;
  EXPECT_EQ("", base.document().get("metadata") ? base.document().get("metadata")->getString("motionStyle") : "");
  EXPECT_NE(kStyleAInMs, base.motionSummary().inMs);
  EXPECT_EQ("motion-a@1.1.0", definition.document().get("metadata")->getString("motionStyle"));
}

TEST(GraphicsInstancesMotionStyle, UnderWholeTheRevisionHashIsTodays) {
  Fixture f;
  ASSERT_TRUE(f.load());
  const Json whole = Json::Object{{"layers", "whole"}, {"in", Json::Object{{"type", "fade"}, {"durationMs", 200}}}};
  auto plain = f.lowerThird(); plain["animations"] = whole;
  auto styled = plain; styled["motionStyle"] = "motion-a";
  ASSERT_TRUE(f.create("today", plain)) << reason(f.state);
  ASSERT_TRUE(f.create("whole", styled)) << reason(f.state);
  const auto today = f.hashOf("today");
  ASSERT_EQ(64u, today.size()) << today;
  EXPECT_EQ(today, f.hashOf("whole"));
  // The style is still reported, and Program keeps the sent fade.
  EXPECT_EQ("motion-a", rowFor(f.state, "whole")->getString("motionStyle"));
  EXPECT_EQ("fade", rowFor(f.state, "whole")->get("animations")->get("in")->getString("type"));
  // Not vacuous: the same row under "own" changes the hash.
  auto own = f.lowerThird(); own["motionStyle"] = "motion-a";
  ASSERT_TRUE(f.create("own", own)) << reason(f.state);
  EXPECT_NE(today, f.hashOf("own"));
}

TEST(GraphicsInstancesMotionStyle, StyleIsPartOfTheContentHash) {
  Fixture f;
  ASSERT_TRUE(f.load());
  auto a = f.lowerThird(); a["motionStyle"] = "motion-a";
  auto b = f.lowerThird(); b["motionStyle"] = "motion-b";
  ASSERT_TRUE(f.create("a", a)) << reason(f.state);
  ASSERT_TRUE(f.create("b", b)) << reason(f.state);
  ASSERT_TRUE(f.create("none", f.lowerThird())) << reason(f.state);
  const auto hashA = f.hashOf("a"), hashB = f.hashOf("b"), hashNone = f.hashOf("none");
  ASSERT_EQ(64u, hashA.size()) << hashA;
  EXPECT_NE(hashA, hashB);
  EXPECT_NE(hashA, hashNone);
  EXPECT_NE(hashB, hashNone);
  // The template's own identity is unchanged.
  for (const auto* id : {"a", "b"}) {
    EXPECT_EQ("motion-a-lower-third", rowFor(f.state, id)->getString("templateId"));
    EXPECT_EQ(1, rowFor(f.state, id)->getNumber("templateVersion"));
  }
  // An update that changes only the style is a content change: a new revision and hash.
  const auto before = revisionOf(f.state, "a");
  ASSERT_TRUE(f.state.apply(request("a", "graphics-instance-update", {{"target", "cue"}, {"expectedRevision", before}, {"motionStyle", "motion-b"}})))
      << reason(f.state);
  EXPECT_NE("unchanged", reason(f.state));
  EXPECT_GT(revisionOf(f.state, "a"), before);
  EXPECT_EQ("motion-b", rowFor(f.state, "a")->getString("motionStyle"));
  // Sending the same style again changes nothing.
  ASSERT_TRUE(f.state.apply(request("a", "graphics-instance-update", {{"target", "cue"}, {"expectedRevision", revisionOf(f.state, "a")}, {"motionStyle", "motion-b"}})));
  EXPECT_EQ("unchanged", reason(f.state));
  // null clears it: back to the unstyled identity.
  ASSERT_TRUE(f.state.apply(request("a", "graphics-instance-update", {{"target", "cue"}, {"expectedRevision", revisionOf(f.state, "a")}, {"motionStyle", Json{}}})));
  EXPECT_TRUE(rowFor(f.state, "a")->get("motionStyle")->isNull());
}

TEST(GraphicsInstancesMotionStyle, TemplateLevelTransitionIsNoneUnderOwn) {
  Fixture f;
  ASSERT_TRUE(f.load());
  auto body = f.lowerThird();
  body["motionStyle"] = "motion-a";
  body["animations"] = Json::Object{{"in", Json::Object{{"type", "fade"}, {"durationMs", 200}}}};
  ASSERT_TRUE(f.create("lt", body)) << reason(f.state);
  f.ready("lt");
  ASSERT_TRUE(f.state.apply(request("lt", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", revisionOf(f.state, "lt")}})));
  const auto* row = rowFor(f.state, "lt");
  ASSERT_TRUE(row && row->get("programAnimations") && row->get("programAnimations")->isObject()) << f.state.snapshot().stringify();
  EXPECT_EQ("none", row->get("programAnimations")->get("in")->getString("type"));
  EXPECT_EQ("none", row->get("programAnimations")->get("out")->getString("type"));
  // Switching the row to "whole" brings back the fade it sent: the style never ate it.
  ASSERT_TRUE(f.state.apply(request("lt", "graphics-instance-update", {{"target", "cue"}, {"expectedRevision", revisionOf(f.state, "lt")},
      {"animations", Json::Object{{"layers", "whole"}}}}))) << reason(f.state);
  EXPECT_EQ("fade", rowFor(f.state, "lt")->get("animations")->get("in")->getString("type"));
  EXPECT_EQ(200, rowFor(f.state, "lt")->get("animations")->get("in")->getNumber("durationMs"));
}

TEST(GraphicsInstancesMotionStyle, LeavesAirWhenTheLastUnitFinishes) {
  for (const double speed : {1.0, 2.0}) {
    Fixture f;
    ASSERT_TRUE(f.load());
    auto body = f.lowerThird();
    body["motionStyle"] = "motion-a";
    if (speed != 1) body["animations"] = Json::Object{{"speed", speed}};
    ASSERT_TRUE(f.create("lt", body)) << reason(f.state);
    f.ready("lt");
    ASSERT_TRUE(f.state.apply(request("lt", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", revisionOf(f.state, "lt")}})));
    f.composed("lt");
    f.now = 5000;
    f.state.observe({});
    ASSERT_EQ(revisionOf(f.state, "lt"), rowFor(f.state, "lt")->getNumber("programRevision")) << speed;
    ASSERT_TRUE(f.state.apply(request("lt", "graphics-instance-trigger", {{"action", "hide"}, {"expectedRevision", revisionOf(f.state, "lt")}})))
        << reason(f.state);
    EXPECT_NEAR(kStyleAOutMs / speed, f.state.exitRemainingMs(), 1e-6) << speed;
    f.now = 5000 + kStyleAOutMs / speed - 1;
    f.state.observe({});
    EXPECT_EQ("exiting", rowFor(f.state, "lt")->getString("visibility")) << speed;
    f.now = 5000 + kStyleAOutMs / speed + 1;
    f.state.observe({});
    EXPECT_EQ("hidden", rowFor(f.state, "lt")->getString("visibility")) << speed;
  }
}

TEST(GraphicsInstancesMotionStyle, UnknownPackIsRefusedByName) {
  Fixture f;
  ASSERT_TRUE(f.load());
  auto body = f.lowerThird();
  body["motionStyle"] = "no-such-pack";
  EXPECT_FALSE(f.create("lt", body));
  EXPECT_EQ("graphics-motion-style-unknown", reason(f.state));
  body["motionStyle"] = 7;
  EXPECT_FALSE(f.create("lt", body));
  EXPECT_EQ("invalid-motion-style", reason(f.state));
  EXPECT_TRUE(f.state.snapshot().get("instances")->asArray().empty());
  // Ruling 1: an installed pack with no motion block is "no style", never an error.
  body["motionStyle"] = "plain";
  ASSERT_TRUE(f.create("lt", body)) << reason(f.state);
  ASSERT_TRUE(f.create("today", f.lowerThird())) << reason(f.state);
  EXPECT_EQ(f.hashOf("today"), f.hashOf("lt"));
  EXPECT_EQ("plain", rowFor(f.state, "lt")->getString("motionStyle"));
  // An update naming an unknown pack is refused and leaves the row alone.
  const auto revision = revisionOf(f.state, "lt");
  EXPECT_FALSE(f.state.apply(request("lt", "graphics-instance-update", {{"target", "cue"}, {"expectedRevision", revision}, {"motionStyle", "nope"}})));
  EXPECT_EQ("graphics-motion-style-unknown", reason(f.state));
  EXPECT_EQ(revision, revisionOf(f.state, "lt"));
}

TEST(GraphicsInstancesMotionStyle, LegacyPinnedRowKeepsItsWholeGraphicMotion) {
  // Ruling 2: a template with layer animations and no roles is left untouched by
  // the resolver; the row keeps the in/out it sent and its unstyled hash.
  Fixture f;
  ASSERT_TRUE(f.load());
  auto body = f.lowerThird("motion-a-legacy");
  body["animations"] = Json::Object{{"in", Json::Object{{"type", "fade"}, {"durationMs", 200}}}};
  auto styled = body; styled["motionStyle"] = "motion-a";
  ASSERT_TRUE(f.create("today", body)) << reason(f.state);
  ASSERT_TRUE(f.create("legacy", styled)) << reason(f.state);
  EXPECT_EQ(f.hashOf("today"), f.hashOf("legacy"));
  EXPECT_EQ("fade", rowFor(f.state, "legacy")->get("animations")->get("in")->getString("type"));
  EXPECT_EQ(200, rowFor(f.state, "legacy")->get("animations")->get("in")->getNumber("durationMs"));
}

TEST(GraphicsInstancesMotionStyle, ThumbnailKeyEqualsProgramContentHash) {
  Fixture f;
  ASSERT_TRUE(f.load());
  const auto thumbnail = [&](const char* style) {
    Json::Object body{{"subjectId", "row-ada"}, {"templateId", "motion-a-lower-third"}, {"templateVersion", 1},
                      {"fields", Json::Object{{"name", "Ada"}}}};
    if (style) body["motionStyle"] = style;
    if (!f.state.apply(request("", "graphics-template-thumbnail", std::move(body)))) return "refused:" + reason(f.state);
    return f.state.snapshot().get("lastResult")->getString("thumbnailKey");
  };
  const auto styledKey = thumbnail("motion-a");
  const auto plainKey = thumbnail(nullptr);
  ASSERT_EQ(64u, styledKey.size()) << styledKey;
  EXPECT_NE(styledKey, plainKey);
  auto body = f.lowerThird(); body["motionStyle"] = "motion-a";
  ASSERT_TRUE(f.create("lt", body)) << reason(f.state);
  EXPECT_EQ(styledKey, f.hashOf("lt"));
  ASSERT_TRUE(f.create("plain", f.lowerThird())) << reason(f.state);
  EXPECT_EQ(plainKey, f.hashOf("plain"));
  EXPECT_EQ("refused:graphics-motion-style-unknown", thumbnail("no-such-pack"));
}

TEST(GraphicsInstancesMotionStyle, AuthoringPreviewPlaysTheStyle) {
  Fixture f;
  ASSERT_TRUE(f.load());
  Json::Object draft{{"templateId", "motion-a-lower-third"}, {"templateVersion", 1}, {"motionStyle", "motion-a"},
                     {"fields", Json::Object{{"name", "Ada"}}}, {"play", Json::Object{{"mode", "in"}, {"token", 1}}}};
  const auto overlay = f.state.authoringPreview(draft);
  ASSERT_TRUE(overlay && overlay->graphicsMotion && overlay->graphicsTemplate);
  EXPECT_EQ("none", overlay->graphicsMotion->graphicIn.type);
  EXPECT_EQ("none", overlay->graphicsMotion->graphicOut.type);
  std::shared_ptr<const corevideo::graphics::GraphicsTemplateInput> resolved;
  ASSERT_TRUE(waitFor([&] {
    std::string why;
    resolved = corevideo::graphics::resolveGraphicsTemplateInput(overlay->graphicsTemplate, why);
    return resolved != nullptr;
  }, std::chrono::seconds(5)));
  ASSERT_TRUE(resolved->definition);
  EXPECT_TRUE(resolved->definition->motionSummary().layered);
  EXPECT_EQ(kStyleAInMs, resolved->definition->motionSummary().inMs);
  EXPECT_EQ(kStyleAInMs, corevideo::graphics::motionTotal(resolved->definition->motionSummary(), overlay->graphicsMotion->graphicIn, true));
  // An unknown pack refuses the draft.
  draft["motionStyle"] = "no-such-pack";
  EXPECT_FALSE(f.state.authoringPreview(draft));
  // A scratch (unsaved Designer) revision of the same template is styled by the private compiler.
  draft["motionStyle"] = "motion-a";
  draft["play"] = Json::Object{{"mode", "in"}, {"token", 2}};
  auto document = Json::parse(readFile(f.packs.root / "motion-a" / "templates" / "lower-third.json"))->asObject();
  document["name"] = "Scratch";
  const auto manifest = Json(document).stringify();
  const auto digest = corevideo::modules::hashing::sha256(reinterpret_cast<const uint8_t*>(manifest.data()), manifest.size());
  std::string hex; static constexpr char digits[] = "0123456789abcdef";
  for (auto byte : digest) { hex += digits[byte >> 4]; hex += digits[byte & 15]; }
  draft["scratch"] = Json::Object{{"manifest", manifest}, {"hash", hex}};
  const auto scratch = f.state.authoringPreview(draft);
  ASSERT_TRUE(scratch && scratch->graphicsTemplate);
  std::shared_ptr<const corevideo::graphics::GraphicsTemplateInput> compiled;
  ASSERT_TRUE(waitFor([&] {
    std::string why;
    compiled = corevideo::graphics::resolveGraphicsTemplateInput(scratch->graphicsTemplate, why);
    return compiled != nullptr;
  }, std::chrono::seconds(5)));
  EXPECT_EQ("Scratch", compiled->definition->document().getString("name"));
  EXPECT_TRUE(compiled->definition->motionSummary().layered);
  EXPECT_EQ(kStyleAInMs, compiled->definition->motionSummary().inMs);
  // The same scratch without a style compiles unstyled (a distinct private key).
  draft.erase("motionStyle");
  const auto unstyled = f.state.authoringPreview(draft);
  ASSERT_TRUE(unstyled && unstyled->graphicsTemplate);
  EXPECT_NE(scratch->graphicsTemplate->draftKey, unstyled->graphicsTemplate->draftKey);
}

TEST(GraphicsInstancesMotionStyle, SnapshotReportsTheStyle) {
  Fixture f;
  ASSERT_TRUE(f.load());
  auto body = f.lowerThird(); body["motionStyle"] = "motion-a";
  ASSERT_TRUE(f.create("lt", body)) << reason(f.state);
  ASSERT_TRUE(f.create("none", f.lowerThird())) << reason(f.state);
  const auto* row = rowFor(f.state, "lt");
  ASSERT_TRUE(row && row->get("motionStyle") && row->get("cueMotionStyle") && row->get("programMotionStyle"));
  EXPECT_EQ("motion-a", row->getString("motionStyle"));
  EXPECT_TRUE(row->get("cueMotionStyle")->isNull());
  EXPECT_TRUE(row->get("programMotionStyle")->isNull());
  const auto* none = rowFor(f.state, "none");
  ASSERT_TRUE(none && none->get("motionStyle"));
  EXPECT_TRUE(none->get("motionStyle")->isNull());
  ASSERT_TRUE(f.state.apply(request("lt", "graphics-instance-cue", {{"expectedRevision", revisionOf(f.state, "lt")}}))) << reason(f.state);
  f.ready("lt");
  ASSERT_EQ(revisionOf(f.state, "lt"), rowFor(f.state, "lt")->getNumber("cueRevision"));
  EXPECT_EQ("motion-a", rowFor(f.state, "lt")->getString("cueMotionStyle"));
  ASSERT_TRUE(f.state.apply(request("lt", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", revisionOf(f.state, "lt")}})));
  f.ready("lt");
  ASSERT_EQ(revisionOf(f.state, "lt"), rowFor(f.state, "lt")->getNumber("programRevision"));
  EXPECT_EQ("motion-a", rowFor(f.state, "lt")->getString("programMotionStyle"));
}

TEST(GraphicsInstancesMotionStyle, CompactPlateUsesTheSamePack) {
  Fixture f;
  ASSERT_TRUE(f.load());
  corevideo::modules::ZoomEngineParticipant guest;
  guest.id = 44; guest.displayName = "Ada"; guest.hasVideo = true; guest.sourceGeneration = 1;
  corevideo::modules::VideoFrame frame;
  frame.participantId = "44"; frame.sourceGeneration = 1; frame.sourceEpoch = 1;
  frame.width = frame.pixelWidth = 1; frame.height = frame.pixelHeight = 1; frame.pixelStride = 4;
  frame.pixels = std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>{20, 40, 60, 255});
  f.state.observeSources({guest}, 7, {frame});
  const auto binding = *f.state.snapshot().get("sources")->asArray().front().get("identity");
  Json::Object body{{"templateId", "motion-a-tile-name"}, {"templateVersion", 1}, {"scope", "global"},
      {"slot", "tile-names"}, {"slotGroup", "tile-row"}, {"binding", binding}, {"motionStyle", "motion-a"},
      {"fields", Json::Object{{"name", "Ada"}, {"title", "Host"}}},
      {"tile", Json::Object{{"compactTemplateId", "motion-a-tile-name-compact"}, {"compactTemplateVersion", 1}}}};
  ASSERT_TRUE(f.create("plate", body)) << reason(f.state);
  ASSERT_TRUE(f.state.apply(request("plate", "graphics-instance-cue", {{"expectedRevision", revisionOf(f.state, "plate")}}))) << reason(f.state);
  CompositorRenderPlan plan;
  const auto* compact = f.candidate(plan, "compact:pending-cue:plate");
  ASSERT_TRUE(compact && compact->overlay.graphicsTemplate && compact->overlay.graphicsTemplate->definition);
  const auto& definition = *compact->overlay.graphicsTemplate->definition;
  EXPECT_EQ("motion-a-tile-name-compact", definition.id());
  const auto* metadata = definition.document().get("metadata");
  ASSERT_TRUE(metadata);
  EXPECT_EQ("motion-a@1.1.0", metadata->getString("motionStyle"));
  EXPECT_TRUE(definition.motionSummary().layered);
  // The full plate is styled with the same pack.
  const auto* full = f.candidate(plan, "pending-cue:plate");
  ASSERT_TRUE(full && full->overlay.graphicsTemplate);
  EXPECT_EQ("motion-a@1.1.0", full->overlay.graphicsTemplate->definition->document().get("metadata")->getString("motionStyle"));
  // Changing the style re-styles both copies.
  ASSERT_TRUE(f.state.apply(request("plate", "graphics-instance-update", {{"target", "cue"}, {"expectedRevision", revisionOf(f.state, "plate")},
      {"motionStyle", "motion-b"}}))) << reason(f.state);
  ASSERT_TRUE(f.state.apply(request("plate", "graphics-instance-cue", {{"expectedRevision", revisionOf(f.state, "plate")}}))) << reason(f.state);
  const auto* restyled = f.candidate(plan, "compact:pending-cue:plate");
  ASSERT_TRUE(restyled && restyled->overlay.graphicsTemplate);
  EXPECT_EQ("motion-b@1.1.0", restyled->overlay.graphicsTemplate->definition->document().get("metadata")->getString("motionStyle"));
}

TEST(GraphicsInstancesMotionStyle, StyledDefinitionIsResolvedOncePerTemplateAndPack) {
  // Carry T3-cv2: create, thumbnail, edits and a second row reuse one resolution.
  Fixture f;
  ASSERT_TRUE(f.load());
  auto body = f.lowerThird(); body["motionStyle"] = "motion-a";
  ASSERT_TRUE(f.create("one", body)) << reason(f.state);
  EXPECT_EQ(1u, f.state.motionStyleResolutions());
  ASSERT_TRUE(f.create("two", body)) << reason(f.state);
  ASSERT_TRUE(f.state.apply(request("one", "graphics-instance-update", {{"target", "cue"}, {"expectedRevision", revisionOf(f.state, "one")},
      {"fields", Json::Object{{"name", "Grace"}}}}))) << reason(f.state);
  ASSERT_TRUE(f.state.apply(request("", "graphics-template-thumbnail", {{"subjectId", "row-ada"}, {"templateId", "motion-a-lower-third"},
      {"templateVersion", 1}, {"motionStyle", "motion-a"}}))) << reason(f.state);
  EXPECT_EQ(1u, f.state.motionStyleResolutions());
  // Another pack is another resolution.
  ASSERT_TRUE(f.state.apply(request("one", "graphics-instance-update", {{"target", "cue"}, {"expectedRevision", revisionOf(f.state, "one")},
      {"motionStyle", "motion-b"}}))) << reason(f.state);
  EXPECT_EQ(2u, f.state.motionStyleResolutions());
}

TEST(GraphicsInstancesMotionStyle, OperatorInstalledPackCarriesItsStyle) {
  double now = 0;
  MotionPacks packs;
  packs.add("op-pack", kStyleA);
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(graphicsTest::applyRetryingBusy(state, [&] {
    return request("", "graphics-template-install", {{"packRoot", utf8(packs.root / "op-pack")}});
  })) << reason(state);
  ASSERT_TRUE(waitFor([&] { state.observe({}); return catalogRow(state, "op-pack-lower-third") != nullptr; }));
  Json::Object body{{"templateId", "op-pack-lower-third"}, {"templateVersion", 1}, {"scope", "global"},
                    {"fields", Json::Object{{"name", "Ada"}}}, {"motionStyle", "op-pack"}};
  ASSERT_TRUE(state.apply(request("lt", "graphics-instance-create", body))) << reason(state);
  ASSERT_TRUE(state.apply(request("lt", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", revisionOf(state, "lt")}})));
  CompositorRenderPlan plan; plan.width = 1920; plan.height = 1080;
  state.append(plan, false);
  const CompositorRenderPlanLayer* item = nullptr;
  for (const auto& candidate : plan.graphicsPreparations) if (candidate.layerId == "graphics:lt") item = &candidate;
  ASSERT_TRUE(item && item->overlay.graphicsTemplate);
  EXPECT_EQ(kStyleAInMs, item->overlay.graphicsTemplate->definition->motionSummary().inMs);
  EXPECT_EQ("op-pack@1.1.0", item->overlay.graphicsTemplate->definition->document().get("metadata")->getString("motionStyle"));
}
