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
#include "graphics/GraphicsMotionStyle.h"
#include "graphics/GraphicsTemplateRegistry.h"
#include "graphics/GraphicsTemplate.h"
#include "graphics/GraphicsTemplateDraft.h"
#include "modules/Sha256.h"
#include "rpc/Json.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <vector>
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
const fs::path kStyleFixtures = fs::path(std::string(COREVIDEO_REPO_ROOT)) / "native" / "tests" / "fixtures" / "graphics-motion-style";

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

// Strips every layer's own `animations` and explicit `role` (the shipped packs name roles since Task 12), so the
// template carries no layer motion and infers its roles, as these fixtures were written for.
Json stripLayerMotion(const Json& layers) {
  Json::Array out;
  for (const auto& layer : layers.asArray()) {
    auto copy = layer.asObject();
    copy.erase("animations");
    copy.erase("role");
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
    // Canonical: on macOS the temp directory sits under /var -> /private/var, and a package whose
    // path has a symlinked ancestor is refused (GraphicsAssets noLinks: graphics-package-link), so
    // a pack with assets (oh2's flags) would never load from the raw temp path (ruling T9-mac).
    std::error_code ec;
    auto temp = fs::canonical(fs::temp_directory_path(), ec);
    if (ec) temp = fs::temp_directory_path();
    root = temp / ("cvp-motion-style-packs-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(++sequence));
    fs::create_directories(root);
  }
  ~MotionPacks() { std::error_code ec; fs::remove_all(root, ec); }
  void add(const std::string& id, const char* motion) {
    const auto dir = root / id;
    fs::copy(kShippedPacks / "news-signal", dir, fs::copy_options::recursive);
    const auto shipped = dir / "templates";
    // Version 1 whatever the shipped version, so the fixture never follows a pack's version bumps.
    const auto read = [&](const fs::path& file) {
      auto document = Json::parse(readFile(file))->asObject();
      document["templateVersion"] = 1;
      return document;
    };
    // The legacy template is news-signal's v1 lower third as it shipped before Task 12: layer motion and no roles.
    auto legacy = read(kStyleFixtures / "legacy-news-lower-third.json");
    auto lower = read(shipped / "lower-third.json");
    auto full = read(shipped / "tile-name.json"), compact = read(shipped / "tile-name-compact.json"), clock = read(shipped / "clock-bug.json");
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
    clock["templateId"] = id + "-clock";
    clock["layers"] = stripLayerMotion(clock.at("layers"));
    writeFile(shipped / "lower-third.json", Json(lower).stringify());
    writeFile(shipped / "legacy.json", Json(legacy).stringify());
    writeFile(shipped / "tile-name.json", Json(full).stringify());
    writeFile(shipped / "tile-name-compact.json", Json(compact).stringify());
    writeFile(shipped / "clock-bug.json", Json(clock).stringify());
    auto manifest = Json::parse(readFile(dir / "pack.json"))->asObject();
    manifest["id"] = id;
    manifest["version"] = "1.1.0";  // fixed, so the expected style identities never follow the shipped pack's version
    manifest["templates"] = Json::Array{"templates/lower-third.json", "templates/legacy.json",
                                        "templates/tile-name.json", "templates/tile-name-compact.json",
                                        "templates/clock-bug.json"};
    if (motion) manifest["motion"] = *Json::parse(motion);
    else manifest.erase("motion");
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
  // A styled-definition miss resolves on the resolver worker (review T9-I2); settle() waits
  // until no row is waiting for one, running the command owner's absorb pass (observe).
  bool settle() {
    return waitFor([&] {
      state.observe({});
      for (const auto& row : state.snapshot().get("instances")->asArray())
        if (const auto* pending = row.get("motionStylePending"); pending && pending->asBool()) return false;
      return true;
    }, std::chrono::seconds(10));
  }
  bool create(const std::string& id, Json::Object body) {
    const bool accepted = state.apply(request(id, "graphics-instance-create", std::move(body)));
    return settle() && accepted;
  }
  bool update(const std::string& id, Json::Object body) {
    body["target"] = "cue";
    body["expectedRevision"] = revisionOf(state, id);
    const bool accepted = state.apply(request(id, "graphics-instance-update", std::move(body)));
    return settle() && accepted;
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
  void readyAt(const std::string& id, uint64_t revision) {
    ProgramFrame frame;
    auto resource = std::make_shared<corevideo::graphics::GraphicsPreparedResource>();
    resource->native = std::make_shared<int>(1);
    frame.graphicsFacts.push_back({id, revision, "ready", "", resource});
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
  ASSERT_TRUE(f.update("a", {{"motionStyle", "motion-b"}})) << reason(f.state);
  EXPECT_NE("unchanged", reason(f.state));
  EXPECT_GT(revisionOf(f.state, "a"), before);
  EXPECT_EQ("motion-b", rowFor(f.state, "a")->getString("motionStyle"));
  // Sending the same style again changes nothing.
  ASSERT_TRUE(f.update("a", {{"motionStyle", "motion-b"}}));
  EXPECT_EQ("unchanged", reason(f.state));
  // null clears it: back to the unstyled identity.
  ASSERT_TRUE(f.update("a", {{"motionStyle", Json{}}}));
  EXPECT_TRUE(rowFor(f.state, "a")->get("motionStyle")->isNull());
}

// The snapshot publishes the exit the Program revision plays: for layered motion the
// end of its staggered layer exits (motion-a mirrored: primary 0..250, accent 100..300,
// plate 200..500 = 500 ms), for a whole-graphic transition its duration, 0 when none.
TEST(GraphicsInstancesMotionStyle, SnapshotPublishesTheProgramExitDuration) {
  // One fresh state per case: a second lower third would wait for (or replace) the first one's slot.
  const auto shownExitMs = [](const std::function<void(Json::Object&)>& shape, bool& ok) {
    Fixture f;
    ok = f.load();
    if (!ok) return -1.0;
    auto body = f.lowerThird();
    shape(body);
    ok = f.create("lt", body);
    if (!ok) { EXPECT_TRUE(false) << reason(f.state); return -1.0; }
    EXPECT_EQ(0, rowFor(f.state, "lt")->getNumber("programExitMs")) << "no Program revision yet";
    f.ready("lt");
    ok = f.state.apply(request("lt", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", revisionOf(f.state, "lt")}}));
    if (!ok) { EXPECT_TRUE(false) << reason(f.state); return -1.0; }
    return rowFor(f.state, "lt")->getNumber("programExitMs");
  };
  bool ok = false;
  EXPECT_EQ(kStyleAOutMs, shownExitMs([](Json::Object& body) { body["motionStyle"] = "motion-a"; }, ok));
  ASSERT_TRUE(ok);
  EXPECT_EQ(200, shownExitMs([](Json::Object& body) {
    body["animations"] = Json::Object{{"layers", "whole"}, {"out", Json::Object{{"type", "fade"}, {"durationMs", 200}}}};
  }, ok));
  ASSERT_TRUE(ok);
  EXPECT_EQ(0, shownExitMs([](Json::Object& body) {
    body["animations"] = Json::Object{{"layers", "whole"}, {"out", Json::Object{{"type", "none"}}}};
  }, ok));
  ASSERT_TRUE(ok);
  // animations.speed plays the exit that many times as fast: the published exit is wall-clock.
  EXPECT_EQ(100, shownExitMs([](Json::Object& body) {
    body["animations"] = Json::Object{{"layers", "whole"}, {"speed", 2}, {"out", Json::Object{{"type", "fade"}, {"durationMs", 200}}}};
  }, ok));
  ASSERT_TRUE(ok);
  EXPECT_EQ(kStyleAOutMs / 2, shownExitMs([](Json::Object& body) {
    body["motionStyle"] = "motion-a";
    body["animations"] = Json::Object{{"speed", 2}};
  }, ok));
  ASSERT_TRUE(ok);
}

// The snapshot publishes the Program frame the exit started on: the first frame drawn
// in its exit motion (a draw-submitted fact with `exiting`) after the Hide; frames before
// it, and later exiting frames, do not move it.
TEST(GraphicsInstancesMotionStyle, SnapshotPublishesTheFrameTheExitStarted) {
  Fixture f;
  ASSERT_TRUE(f.load());
  auto body = f.lowerThird();
  body["motionStyle"] = "motion-a";
  ASSERT_TRUE(f.create("lt", body)) << reason(f.state);
  f.ready("lt");
  ASSERT_TRUE(f.state.apply(request("lt", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", revisionOf(f.state, "lt")}})));
  f.composed("lt");
  // Past the 450 ms entrance and held there: on air, and the exit below stays under way (500 ms).
  f.now = 10000;
  f.state.observe(ProgramFrame{});
  // The compositor names the Program revision it drew; the Hide below must not change it.
  const auto shownRevision = uint64_t(rowFor(f.state, "lt")->getNumber("programRevision"));
  ASSERT_GT(shownRevision, 0u);
  const auto drawn = [&](int64_t number, bool exiting) {
    ProgramFrame frame;
    frame.frameNumber = number;
    corevideo::modules::GraphicsFrameFact fact;
    fact.instanceId = "lt";
    fact.revision = shownRevision;
    fact.state = "draw-submitted";
    fact.exiting = exiting;
    frame.graphicsFacts.push_back(fact);
    f.state.observe(frame);
  };
  drawn(5, false);
  EXPECT_EQ(0, rowFor(f.state, "lt")->getNumber("programExitStartFrame")) << "on air, no exit yet";
  ASSERT_TRUE(f.state.apply(request("lt", "graphics-instance-trigger", {{"action", "hide"}, {"expectedRevision", revisionOf(f.state, "lt")}})))
      << reason(f.state);
  drawn(6, false);  // a frame drawn before the exit reached the render
  EXPECT_EQ(0, rowFor(f.state, "lt")->getNumber("programExitStartFrame"));
  drawn(9, true);
  EXPECT_EQ(9, rowFor(f.state, "lt")->getNumber("programExitStartFrame"));
  drawn(10, true);
  EXPECT_EQ(9, rowFor(f.state, "lt")->getNumber("programExitStartFrame")) << "the first exiting frame, not the latest";
  // Review of #1703: a second Hide on the already-exiting instance is a no-op for the motion
  // and must not re-anchor the exit later than it started.
  f.state.apply(request("lt", "graphics-instance-trigger", {{"action", "hide"}, {"expectedRevision", revisionOf(f.state, "lt")}}));
  drawn(12, true);
  EXPECT_EQ(9, rowFor(f.state, "lt")->getNumber("programExitStartFrame")) << "a Hide during the exit keeps its real start";
}

// #1705: a Hide's latency trace. The command loop's request stamp, the apply time, the
// first exiting frame's render time and its Program-buffer delivery, on one clock.
TEST(GraphicsInstancesMotionStyle, SnapshotPublishesTheHideLatencyTrace) {
  Fixture f;
  ASSERT_TRUE(f.load());
  auto body = f.lowerThird();
  body["motionStyle"] = "motion-a";
  ASSERT_TRUE(f.create("lt", body)) << reason(f.state);
  f.ready("lt");
  ASSERT_TRUE(f.state.apply(request("lt", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", revisionOf(f.state, "lt")}})));
  f.composed("lt");
  f.now = 10000;
  f.state.observe(ProgramFrame{});
  const auto shownRevision = uint64_t(rowFor(f.state, "lt")->getNumber("programRevision"));
  EXPECT_TRUE(rowFor(f.state, "lt")->get("programExitTiming")->isNull()) << "no exit yet";
  GraphicsInstances::RequestStamp stamp;
  stamp.receivedMs = 9990; stamp.receivedUtcMs = 1.7e12; stamp.dequeuedMs = 9992; stamp.coreAcquiredMs = 9995;
  f.state.setRequestStamp(stamp);
  ASSERT_TRUE(f.state.apply(request("lt", "graphics-instance-trigger", {{"action", "hide"}, {"expectedRevision", revisionOf(f.state, "lt")}})))
      << reason(f.state);
  f.state.setRequestStamp({});
  const auto timing = [&] { return *rowFor(f.state, "lt")->get("programExitTiming"); };
  EXPECT_EQ(9990, timing().getNumber("requestReceivedMs"));
  EXPECT_EQ(1.7e12, timing().getNumber("requestReceivedUtcMs"));
  EXPECT_EQ(9992, timing().getNumber("requestDequeuedMs"));
  EXPECT_EQ(9995, timing().getNumber("coreAcquiredMs"));
  EXPECT_EQ(10000, timing().getNumber("appliedMs"));
  EXPECT_EQ(0, timing().getNumber("firstDrawRenderedMs"));
  f.now = 10012;
  ProgramFrame frame;
  frame.frameNumber = 31;
  corevideo::modules::GraphicsFrameFact fact;
  fact.instanceId = "lt"; fact.revision = shownRevision; fact.state = "draw-submitted"; fact.exiting = true;
  frame.graphicsFacts.push_back(fact);
  f.state.noteTick(31, 10001, 10003);  // the tick that rendered frame 31
  f.state.observe(frame);
  EXPECT_EQ(31, timing().getNumber("firstDrawFrame"));
  EXPECT_EQ(10001, timing().getNumber("firstDrawTickStartMs"));
  EXPECT_EQ(10003, timing().getNumber("firstDrawPlanBuiltMs"));
  EXPECT_EQ(10012, timing().getNumber("firstDrawRenderedMs"));
  f.state.noteDelivered(30, 10040);  // an earlier frame: not this exit's
  EXPECT_EQ(0, timing().getNumber("firstDrawDeliveredMs"));
  f.state.noteDelivered(31, 10062);
  EXPECT_EQ(10062, timing().getNumber("firstDrawDeliveredMs"));
  f.state.noteDelivered(31, 10090);  // a repeat of the frame does not move it
  EXPECT_EQ(10062, timing().getNumber("firstDrawDeliveredMs"));
  // The reply to the request that started the exit (matched by its receive stamp).
  GraphicsInstances::ReplyStamp reply;
  reply.assembleStartMs = 10001; reply.projectedMs = 10020; reply.serializedMs = 10028; reply.enqueuedMs = 10029; reply.writtenMs = 10030;
  f.state.noteReply(1234, reply);  // another request's reply
  EXPECT_EQ(0, timing().getNumber("replyWrittenMs"));
  f.state.noteReply(9990, reply);
  EXPECT_EQ(10001, timing().getNumber("replyAssembleStartMs"));
  EXPECT_EQ(10020, timing().getNumber("replyProjectedMs"));
  EXPECT_EQ(10028, timing().getNumber("replySerializedMs"));
  EXPECT_EQ(10029, timing().getNumber("replyEnqueuedMs"));
  EXPECT_EQ(10030, timing().getNumber("replyWrittenMs"));
}

// #1716: a Show's latency trace. The Show request's stamp and apply time, the first Program
// frame its entrance is drawn on (render time and tick), that frame's delivery and the
// reply, on the same clock as the Hide's. A later Update's new revision keeps the Show's.
TEST(GraphicsInstancesMotionStyle, SnapshotPublishesTheShowLatencyTrace) {
  Fixture f;
  ASSERT_TRUE(f.load());
  auto body = f.lowerThird();
  body["motionStyle"] = "motion-a";
  ASSERT_TRUE(f.create("lt", body)) << reason(f.state);
  f.ready("lt");
  EXPECT_TRUE(rowFor(f.state, "lt")->get("programEntryTiming")->isNull()) << "not shown yet";
  GraphicsInstances::RequestStamp stamp;
  stamp.receivedMs = 4990; stamp.receivedUtcMs = 1.7e12; stamp.dequeuedMs = 4991; stamp.coreAcquiredMs = 4993;
  f.state.setRequestStamp(stamp);
  f.now = 5000;
  ASSERT_TRUE(f.state.apply(request("lt", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", revisionOf(f.state, "lt")}})))
      << reason(f.state);
  f.state.setRequestStamp({});
  const auto timing = [&] { return *rowFor(f.state, "lt")->get("programEntryTiming"); };
  EXPECT_EQ(4990, timing().getNumber("requestReceivedMs"));
  EXPECT_EQ(1.7e12, timing().getNumber("requestReceivedUtcMs"));
  EXPECT_EQ(4991, timing().getNumber("requestDequeuedMs"));
  EXPECT_EQ(4993, timing().getNumber("coreAcquiredMs"));
  EXPECT_EQ(5000, timing().getNumber("appliedMs"));
  EXPECT_EQ(0, timing().getNumber("firstDrawFrame"));
  const auto shownRevision = uint64_t(rowFor(f.state, "lt")->getNumber("programRevision"));
  f.now = 5021;
  ProgramFrame frame;
  frame.frameNumber = 12;
  corevideo::modules::GraphicsFrameFact fact;
  fact.instanceId = "lt"; fact.revision = shownRevision; fact.state = "draw-submitted";
  frame.graphicsFacts.push_back(fact);
  f.state.noteTick(12, 5004, 5006);  // the tick that rendered frame 12
  f.state.observe(frame);
  EXPECT_EQ(12, timing().getNumber("firstDrawFrame"));
  EXPECT_EQ(5004, timing().getNumber("firstDrawTickStartMs"));
  EXPECT_EQ(5006, timing().getNumber("firstDrawPlanBuiltMs"));
  EXPECT_EQ(5021, timing().getNumber("firstDrawRenderedMs"));
  const auto awaiting = f.state.framesAwaitingDelivery();
  EXPECT_NE(awaiting.end(), std::find(awaiting.begin(), awaiting.end(), int64_t(12))) << "the entrance frame waits for its delivery";
  f.state.noteDelivered(11, 5030);  // an earlier frame: not this entrance's
  EXPECT_EQ(0, timing().getNumber("firstDrawDeliveredMs"));
  f.state.noteDelivered(12, 5055);
  EXPECT_EQ(5055, timing().getNumber("firstDrawDeliveredMs"));
  f.state.noteDelivered(12, 5070);  // a repeat of the frame does not move it
  EXPECT_EQ(5055, timing().getNumber("firstDrawDeliveredMs"));
  const auto delivered = f.state.framesAwaitingDelivery();
  EXPECT_EQ(delivered.end(), std::find(delivered.begin(), delivered.end(), int64_t(12))) << "delivered: no longer looked up";
  GraphicsInstances::ReplyStamp reply;
  reply.assembleStartMs = 5001; reply.projectedMs = 5004; reply.serializedMs = 5014; reply.enqueuedMs = 5014; reply.writtenMs = 5018;
  f.state.noteReply(4990, reply);
  EXPECT_EQ(5018, timing().getNumber("replyWrittenMs"));
  // A later frame of the same Show (or a new revision's first draw) never re-anchors it.
  ProgramFrame later;
  later.frameNumber = 40;
  later.graphicsFacts.push_back(fact);
  f.state.observe(later);
  EXPECT_EQ(12, timing().getNumber("firstDrawFrame"));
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
  ASSERT_TRUE(f.update("lt", {{"animations", Json::Object{{"layers", "whole"}}}})) << reason(f.state);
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
  // A miss is a retryable refusal while the worker resolves it (review T9-I2), then the key.
  EXPECT_EQ("refused:graphics-motion-style-preparing", thumbnail("motion-a"));
  ASSERT_TRUE(waitFor([&] { return f.state.motionStyleResolutions() >= 1; }));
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
  // First admission is a cache miss: the private compiler styles it (off the lock), the
  // overlay keeps the sent in/out, and the pair is queued so the next admission is exact.
  const auto first = f.state.authoringPreview(draft);
  ASSERT_TRUE(first && first->graphicsTemplate);
  EXPECT_EQ("fade", first->graphicsMotion->graphicIn.type);
  std::shared_ptr<const corevideo::graphics::GraphicsTemplateInput> compiledFirst;
  ASSERT_TRUE(waitFor([&] {
    std::string why;
    compiledFirst = corevideo::graphics::resolveGraphicsTemplateInput(first->graphicsTemplate, why);
    return compiledFirst != nullptr;
  }, std::chrono::seconds(5)));
  EXPECT_EQ(kStyleAInMs, compiledFirst->definition->motionSummary().inMs);
  ASSERT_TRUE(waitFor([&] { return f.state.motionStyleResolutions() >= 1; }));
  f.state.observe({});
  draft["play"] = Json::Object{{"mode", "in"}, {"token", 3}};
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
  ASSERT_TRUE(f.update("plate", {{"motionStyle", "motion-b"}})) << reason(f.state);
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
  ASSERT_TRUE(f.update("one", {{"fields", Json::Object{{"name", "Grace"}}}})) << reason(f.state);
  ASSERT_TRUE(f.state.apply(request("", "graphics-template-thumbnail", {{"subjectId", "row-ada"}, {"templateId", "motion-a-lower-third"},
      {"templateVersion", 1}, {"motionStyle", "motion-a"}}))) << reason(f.state);
  EXPECT_EQ(1u, f.state.motionStyleResolutions());
  // Another pack is another resolution.
  ASSERT_TRUE(f.update("one", {{"motionStyle", "motion-b"}})) << reason(f.state);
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
  ASSERT_TRUE(waitFor([&] { state.observe({}); return !rowFor(state, "lt")->get("motionStylePending")->asBool(); }));
  ASSERT_TRUE(state.apply(request("lt", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", revisionOf(state, "lt")}})));
  CompositorRenderPlan plan; plan.width = 1920; plan.height = 1080;
  state.append(plan, false);
  const CompositorRenderPlanLayer* item = nullptr;
  for (const auto& candidate : plan.graphicsPreparations) if (candidate.layerId == "graphics:lt") item = &candidate;
  ASSERT_TRUE(item && item->overlay.graphicsTemplate);
  EXPECT_EQ(kStyleAInMs, item->overlay.graphicsTemplate->definition->motionSummary().inMs);
  EXPECT_EQ("op-pack@1.1.0", item->overlay.graphicsTemplate->definition->document().get("metadata")->getString("motionStyle"));
}

namespace {
Json stripLayerMotionAndStagger(const Json& layers) {
  Json::Array out;
  for (const auto& layer : layers.asArray()) {
    auto copy = layer.asObject();
    copy.erase("animations");
    copy.erase("stagger");
    if (const auto found = copy.find("children"); found != copy.end()) found->second = stripLayerMotionAndStagger(found->second);
    out.emplace_back(std::move(copy));
  }
  return out;
}
}  // namespace

// Review T9-I2: a styled-definition cache miss on the largest shipped template (oh2
// qa-question, layer motion stripped so every role is styled) resolves off the control path.
// The functional checks always run; the timing loops and their printed figures run only with
// COREVIDEO_MEASURE_MOTION_STYLE set (ruling T9-mac: a timing measurement never gates CI).
TEST(GraphicsInstancesMotionStyle, MissCostOnTheLargestShippedTemplate) {
  const bool measure = std::getenv("COREVIDEO_MEASURE_MOTION_STYLE") != nullptr;
  MotionPacks packs;
  const auto dir = packs.root / "oh2";
  fs::copy(kShippedPacks / "oh2", dir, fs::copy_options::recursive);
  const auto file = dir / "templates" / "qa-question.json";
  auto document = Json::parse(readFile(file))->asObject();
  document["layers"] = stripLayerMotionAndStagger(document.at("layers"));
  writeFile(file, Json(document).stringify());
  corevideo::graphics::GraphicsTemplateRegistry registry;
  ASSERT_TRUE(registry.loadBuiltInPacks(utf8(packs.root)));
  // Wait for the pack's verdict, then say why if it was refused (a refusal never reads as a timeout).
  std::shared_ptr<const corevideo::graphics::GraphicsTemplateRegistry::Publication> published;
  const auto packRow = [&]() -> const Json* {
    published = registry.poll();
    if (!published || !published->packs.isArray()) return nullptr;
    for (const auto& row : published->packs.asArray()) if (row.getString("id") == "oh2") return &row;
    return nullptr;
  };
  ASSERT_TRUE(waitFor([&] { return packRow() != nullptr; })) << "the registry never listed the oh2 pack";
  const auto* oh2 = packRow();
  ASSERT_TRUE(oh2 != nullptr);
  ASSERT_EQ("ready", oh2->getString("state")) << "oh2 with its question's layer motion stripped: " << Json(*oh2).stringify();
  std::shared_ptr<const corevideo::graphics::GraphicsTemplate> base;
  ASSERT_TRUE(waitFor([&] {
    const auto lease = registry.poll();
    for (const auto& [key, definition] : lease->definitions) if (key.first == "oh2-qa-question") base = definition;
    return base != nullptr;
  })) << "oh2 is ready but oh2-qa-question was never published: " << Json(*oh2).stringify();
  corevideo::graphics::GraphicsMotionStyle style;
  std::string error;
  ASSERT_TRUE(corevideo::graphics::readGraphicsMotionStyle(*Json::parse(R"({"in":{"order":["plate","accent","primary","secondary","label","media","decoration","crawl"],"gapMs":100,"roles":{
    "plate":{"type":"grow","direction":"down","durationMs":400,"easing":"expo-out"},
    "accent":{"type":"wipe","direction":"left","durationMs":300,"easing":"quint-out"},
    "primary":{"type":"rise","distance":12,"durationMs":340,"easing":"expo-out","stagger":{"by":"word","ms":40}},
    "secondary":{"type":"slide","direction":"left","durationMs":300},
    "label":{"type":"fade","durationMs":200},"media":{"type":"pop","durationMs":300}}},
    "out":{"mirror":true,"speed":1.5}})"), "cost", "1.0.0", style, error)) << error;
  const auto time = [measure](const std::function<void()>& work) {
    std::vector<double> runs;
    for (int i = 0; i < (measure ? 25 : 1); ++i) {
      const auto start = std::chrono::steady_clock::now();
      work();
      runs.push_back(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count());
    }
    std::sort(runs.begin(), runs.end());
    return std::make_pair(runs[runs.size() / 2], runs.back());
  };
  corevideo::graphics::GraphicsStyledDocument styled;
  const auto resolver = time([&] { std::string e; corevideo::graphics::applyGraphicsMotionStyle(*base, style, styled, e); });
  ASSERT_TRUE(styled.applied);
  const auto manifest = styled.document.stringify();
  const auto load = time([&] { std::string e; corevideo::graphics::GraphicsTemplate::load(manifest, e, base->assets()); });
  std::shared_ptr<const corevideo::graphics::GraphicsTemplate> result;
  const auto full = time([&] { result = corevideo::graphics::styleTemplate(base, style); });
  ASSERT_NE(result, base);
  if (measure) std::printf("[motion-style-cost] %s %zu B: resolver median %.1f us worst %.1f us; load median %.1f us worst %.1f us; "
              "styleTemplate median %.1f us worst %.1f us\n", base->id().c_str(), manifest.size(),
              resolver.first, resolver.second, load.first, load.second, full.first, full.second);
  // The control-path cost now (review T9-I2): one create naming the style, on a miss (queued
  // to the worker) and on a hit, against the same create with no style, plus the absorb pass.
  auto manifestJson = Json::parse(readFile(dir / "pack.json"))->asObject();
  manifestJson["motion"] = *Json::parse(R"({"in":{"order":["plate","accent","primary","secondary","label","media"],"gapMs":100,"roles":{
    "plate":{"type":"grow","direction":"down","durationMs":400,"easing":"expo-out"},
    "accent":{"type":"wipe","direction":"left","durationMs":300,"easing":"quint-out"},
    "primary":{"type":"rise","distance":12,"durationMs":340,"easing":"expo-out"},
    "secondary":{"type":"slide","direction":"left","durationMs":300},
    "label":{"type":"fade","durationMs":200},"media":{"type":"pop","durationMs":300}}},"out":{"mirror":true,"speed":1.5}})");
  writeFile(dir / "pack.json", Json(manifestJson).stringify());
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(state.loadBuiltInPacks(utf8(packs.root)));
  ASSERT_TRUE(waitFor([&] { state.observe({}); return catalogRow(state, "oh2-qa-question") != nullptr; }));
  const auto createUs = [&](const std::string& id, bool styledRow) {
    Json::Object body{{"templateId", "oh2-qa-question"}, {"templateVersion", base->version()}, {"scope", "global"}};
    if (styledRow) body["motionStyle"] = "oh2";
    const auto command = request(id, "graphics-instance-create", std::move(body));
    const auto start = std::chrono::steady_clock::now();
    const bool accepted = state.apply(command);
    const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
    EXPECT_TRUE(accepted) << reason(state);
    return us;
  };
  const double plainUs = createUs("plain", false);
  const double missUs = createUs("miss", true);
  EXPECT_TRUE(rowFor(state, "miss")->get("motionStylePending")->asBool());
  double absorbWorstUs = 0;
  ASSERT_TRUE(waitFor([&] {
    const auto start = std::chrono::steady_clock::now();
    state.observe({});
    absorbWorstUs = std::max(absorbWorstUs, std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count());
    return !rowFor(state, "miss")->get("motionStylePending")->asBool();
  }));
  const double hitUs = createUs("hit", true);
  EXPECT_FALSE(rowFor(state, "hit")->get("motionStylePending")->asBool());
  if (measure) std::printf("[motion-style-cost] control path (apply create, oh2-qa-question): no style %.1f us; miss %.1f us (queued); "
              "hit %.1f us; worst observe() while absorbing %.1f us\n", plainUs, missUs, hitUs, absorbWorstUs);
}

TEST(GraphicsInstancesMotionStyle, EditedInOutOnAStyledRowIsKept) {
  // Review T9-I1: an in/out edit on a styled row is a change (not "unchanged"), and a later
  // switch to "whole" plays the edited transition.
  Fixture f;
  ASSERT_TRUE(f.load());
  auto body = f.lowerThird();
  body["motionStyle"] = "motion-a";
  body["animations"] = Json::Object{{"in", Json::Object{{"type", "fade"}, {"durationMs", 200}}}};
  ASSERT_TRUE(f.create("lt", body)) << reason(f.state);
  const auto before = revisionOf(f.state, "lt");
  ASSERT_TRUE(f.update("lt", {{"animations", Json::Object{{"in", Json::Object{{"type", "slide"}, {"direction", "left"}, {"durationMs", 300}}}}}}))
      << reason(f.state);
  EXPECT_NE("unchanged", reason(f.state));
  EXPECT_GT(revisionOf(f.state, "lt"), before);
  EXPECT_EQ("none", rowFor(f.state, "lt")->get("animations")->get("in")->getString("type"));
  ASSERT_TRUE(f.update("lt", {{"animations", Json::Object{{"layers", "whole"}}}})) << reason(f.state);
  const auto* in = rowFor(f.state, "lt")->get("animations")->get("in");
  EXPECT_EQ("slide", in->getString("type"));
  EXPECT_EQ(300, in->getNumber("durationMs"));
  // And back to "own": styled again, the slide kept beside it.
  ASSERT_TRUE(f.update("lt", {{"animations", Json::Object{{"layers", "own"}}}})) << reason(f.state);
  EXPECT_EQ("none", rowFor(f.state, "lt")->get("animations")->get("in")->getString("type"));
  ASSERT_TRUE(f.state.apply(request("lt", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", revisionOf(f.state, "lt")}})));
  CompositorRenderPlan plan;
  const auto* item = f.candidate(plan, "graphics:lt");
  ASSERT_TRUE(item && item->overlay.graphicsTemplate);
  EXPECT_EQ("motion-a@1.1.0", item->overlay.graphicsTemplate->definition->document().get("metadata")->getString("motionStyle"));
}

TEST(GraphicsInstancesMotionStyle, AMissNeverResolvesOnTheControlPath) {
  // Review T9-I2: with the resolver worker held, a create naming a style is admitted at once
  // and waits; nothing is resolved on the caller, nothing is offered for preparation and a
  // stray ready fact is ignored. Released, the row is styled and prepares as usual.
  Fixture f;
  ASSERT_TRUE(f.load());
  f.state.pauseMotionStyleResolverForTest(true);
  auto body = f.lowerThird();
  body["motionStyle"] = "motion-a";
  ASSERT_TRUE(f.state.apply(request("lt", "graphics-instance-create", body))) << reason(f.state);
  EXPECT_EQ("created-hidden", reason(f.state));
  EXPECT_EQ(0u, f.state.motionStyleResolutions());
  EXPECT_TRUE(rowFor(f.state, "lt")->get("motionStylePending")->asBool());
  ASSERT_TRUE(f.state.apply(request("lt", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", revisionOf(f.state, "lt")}})))
      << reason(f.state);
  CompositorRenderPlan plan;
  EXPECT_EQ(nullptr, f.candidate(plan, "graphics:lt"));
  f.ready("lt");
  EXPECT_EQ(0, rowFor(f.state, "lt")->getNumber("programRevision"));
  // A thumbnail of the same pair is a retryable refusal, not a key for the wrong picture.
  EXPECT_FALSE(f.state.apply(request("", "graphics-template-thumbnail", {{"subjectId", "row-lt"}, {"templateId", "motion-a-lower-third"},
      {"templateVersion", 1}, {"motionStyle", "motion-a"}})));
  EXPECT_EQ("graphics-motion-style-preparing", reason(f.state));
  f.state.pauseMotionStyleResolverForTest(false);
  ASSERT_TRUE(f.settle());
  EXPECT_EQ(1u, f.state.motionStyleResolutions());
  EXPECT_FALSE(rowFor(f.state, "lt")->get("motionStylePending")->asBool());
  const auto* item = f.candidate(plan, "graphics:lt");
  ASSERT_TRUE(item && item->overlay.graphicsTemplate);
  EXPECT_EQ(kStyleAInMs, item->overlay.graphicsTemplate->definition->motionSummary().inMs);
  // The waiting Show presents once the styled revision is prepared.
  f.ready("lt");
  EXPECT_EQ(revisionOf(f.state, "lt"), rowFor(f.state, "lt")->getNumber("programRevision"));
  EXPECT_EQ("none", rowFor(f.state, "lt")->get("programAnimations")->get("in")->getString("type"));
}

// ---- Re-review (fix round 2): every waiting revision is finished, not only the draft ----

TEST(GraphicsInstancesMotionStyle, PendingCueSplitByAnUpdateStillPrepares) {
  // Path A: create (miss) -> Cue (pending cue = draft N, waiting) -> update (draft N+1) before
  // the worker finishes. The waiting cue N must still be styled, offered and promoted.
  Fixture f;
  ASSERT_TRUE(f.load());
  f.state.pauseMotionStyleResolverForTest(true);
  auto body = f.lowerThird();
  body["motionStyle"] = "motion-a";
  ASSERT_TRUE(f.state.apply(request("lt", "graphics-instance-create", body))) << reason(f.state);
  const auto cued = uint64_t(revisionOf(f.state, "lt"));
  ASSERT_TRUE(f.state.apply(request("lt", "graphics-instance-cue", {{"expectedRevision", double(cued)}}))) << reason(f.state);
  ASSERT_TRUE(f.state.apply(request("lt", "graphics-instance-update", {{"target", "cue"}, {"expectedRevision", double(cued)},
      {"fields", Json::Object{{"name", "Grace"}}}}))) << reason(f.state);
  ASSERT_GT(uint64_t(revisionOf(f.state, "lt")), cued);
  EXPECT_TRUE(rowFor(f.state, "lt")->get("motionStylePending")->asBool());
  f.state.pauseMotionStyleResolverForTest(false);
  ASSERT_TRUE(f.settle()) << rowFor(f.state, "lt")->stringify();
  CompositorRenderPlan plan;
  const auto* item = f.candidate(plan, "pending-cue:lt");
  ASSERT_TRUE(item && item->overlay.graphicsTemplate) << "the split pending cue is never offered for preparation";
  EXPECT_EQ(cued, item->graphicsRevision);
  EXPECT_EQ("motion-a@1.1.0", item->overlay.graphicsTemplate->definition->document().get("metadata")->getString("motionStyle"));
  f.readyAt("lt", cued);
  EXPECT_EQ(double(cued), rowFor(f.state, "lt")->getNumber("cueRevision"));
  EXPECT_EQ("motion-a", rowFor(f.state, "lt")->getString("cueMotionStyle"));
}

TEST(GraphicsInstancesMotionStyle, PendingCueSplitByAClockTickStillPrepares) {
  // Path B: a clock tick revises the draft and the waiting pending cue into separate copies.
  Fixture f;
  ASSERT_TRUE(f.load());
  f.state.pauseMotionStyleResolverForTest(true);
  Json::Object body{{"templateId", "motion-a-clock"}, {"templateVersion", 1}, {"scope", "global"}, {"motionStyle", "motion-a"}};
  ASSERT_TRUE(f.state.apply(request("clk", "graphics-instance-create", body))) << reason(f.state);
  // The first clock sample makes the draft showable.
  ASSERT_TRUE(waitFor([&] { f.state.observe({}); return rowFor(f.state, "clk")->getString("preparation") != "waiting-clock"; },
                      std::chrono::seconds(5)));
  const auto cued = revisionOf(f.state, "clk");
  ASSERT_TRUE(f.state.apply(request("clk", "graphics-instance-cue", {{"expectedRevision", cued}}))) << reason(f.state);
  // The next tick (hh:mm:ss) splits the pending cue from the draft.
  const auto time = rowFor(f.state, "clk")->get("fields")->getString("time");
  ASSERT_TRUE(waitFor([&] { f.state.observe({}); return rowFor(f.state, "clk")->get("fields")->getString("time") != time; },
                      std::chrono::seconds(5)));
  EXPECT_TRUE(rowFor(f.state, "clk")->get("motionStylePending")->asBool());
  f.state.pauseMotionStyleResolverForTest(false);
  ASSERT_TRUE(f.settle()) << rowFor(f.state, "clk")->stringify();
  CompositorRenderPlan plan;
  const auto* item = f.candidate(plan, "pending-cue:clk");
  ASSERT_TRUE(item && item->overlay.graphicsTemplate) << "the split pending cue is never offered for preparation";
  EXPECT_EQ("motion-a@1.1.0", item->overlay.graphicsTemplate->definition->document().get("metadata")->getString("motionStyle"));
  f.readyAt("clk", item->graphicsRevision);
  EXPECT_EQ(double(item->graphicsRevision), rowFor(f.state, "clk")->getNumber("cueRevision"));
}

TEST(GraphicsInstancesMotionStyle, ALongStyleWaitIsReportedNeverSilent) {
  Fixture f;
  ASSERT_TRUE(f.load());
  f.state.pauseMotionStyleResolverForTest(true);
  auto body = f.lowerThird();
  body["motionStyle"] = "motion-a";
  ASSERT_TRUE(f.state.apply(request("lt", "graphics-instance-create", body))) << reason(f.state);
  f.state.observe({});
  EXPECT_EQ("", rowFor(f.state, "lt")->getString("motionStyleWarning"));
  f.now += 2001;  // past the 2 s bound (GraphicsInstances::kMotionStyleWaitWarnMs)
  f.state.observe({});
  EXPECT_EQ("motion-style-slow", rowFor(f.state, "lt")->getString("motionStyleWarning"));
  f.state.pauseMotionStyleResolverForTest(false);
  ASSERT_TRUE(f.settle());
  EXPECT_EQ("", rowFor(f.state, "lt")->getString("motionStyleWarning"));
}
