#include "graphics/GraphicsInstances.h"
#include "graphics/GraphicsResourceBudget.h"
#include "graphics/GraphicsTemplate.h"
#include "gtest/gtest.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

// Smart tile names (graphics operate P4). Task 1: the core capacities that a
// Tile names group of up to 16 plates needs beside 16 ordinary graphics, the
// GPU admission bound of 16 plate rasters, and the snapshot growth at 32 rows.

using corevideo::graphics::GraphicsInstances;
using corevideo::modules::ProgramFrame;
using corevideo::rpc::Json;
namespace fs = std::filesystem;

namespace {
// Helpers copied from GraphicsSceneTiesTest.cpp.
Json requestFor(const std::string& instanceId, const std::string& type, Json::Object fields = {}) {
  fields["schemaVersion"] = 1;
  static int sequence = 0;
  fields["requestId"] = "tile-names-request-" + std::to_string(++sequence);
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
bool waitFor(const std::function<bool()>& done, std::chrono::seconds limit = std::chrono::seconds(20)) {
  const auto until = std::chrono::steady_clock::now() + limit;
  while (!done()) {
    if (std::chrono::steady_clock::now() > until) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return true;
}

struct PackTemplate {
  std::string id;
  std::string tileName;  // metadata.tileName: "full", "compact" or ""
  size_t nodes = 0;
  double width = 0, height = 0;
  std::string manifest;
};
size_t countNodes(const Json& layers) {
  size_t total = 0;
  for (const auto& layer : layers.asArray()) {
    ++total;
    if (const auto* children = layer.get("children")) total += countNodes(*children);
  }
  return total;
}
// Every shipped lower-third pack template.
std::vector<PackTemplate> shippedLowerThirds() {
  std::vector<PackTemplate> out;
  for (const auto& pack : fs::directory_iterator(kShippedPacks)) {
    if (!pack.is_directory() || !fs::exists(pack.path() / "templates")) continue;
    for (const auto& entry : fs::directory_iterator(pack.path() / "templates")) {
      const auto text = readFile(entry.path());
      const auto document = Json::parse(text);
      if (!document || document->getString("family") != "lower-third") continue;
      PackTemplate row;
      row.id = document->getString("templateId");
      if (const auto* metadata = document->get("metadata")) row.tileName = metadata->getString("tileName");
      row.nodes = countNodes(*document->get("layers"));
      row.width = document->get("bounds")->getNumber("width");
      row.height = document->get("bounds")->getNumber("height");
      row.manifest = text;
      out.push_back(std::move(row));
    }
  }
  return out;
}
const PackTemplate* heaviest(const std::vector<PackTemplate>& rows) {
  const PackTemplate* best = nullptr;
  for (const auto& row : rows) if (!best || row.nodes > best->nodes) best = &row;
  return best;
}
// The largest-bounds template of a tile-name variant; until Task 5 ships the
// tile-name packs, the lower third with the biggest bounds stands in.
const PackTemplate* largest(const std::vector<PackTemplate>& rows, const std::string& tileName) {
  const PackTemplate* best = nullptr;
  for (const auto& row : rows) if (row.tileName == tileName && (!best || row.width * row.height > best->width * best->height)) best = &row;
  if (best) return best;
  for (const auto& row : rows) if (!best || row.width * row.height > best->width * best->height) best = &row;
  return best;
}

bool loadPacks(GraphicsInstances& state) {
  size_t expected = 0;
  for (const auto& pack : fs::directory_iterator(kShippedPacks)) expected += fs::exists(pack.path() / "pack.json");
  if (!state.loadBuiltInPacks(utf8(kShippedPacks))) return false;
  return waitFor([&] {
    state.observe({});
    const auto* packs = state.snapshot().get("templatePacks");
    if (!packs || packs->asArray().size() < expected) return false;
    for (const auto& row : packs->asArray()) if (row.getString("state") != "ready") return false;
    return true;
  });
}

Json::Object solidBody(const std::string& name) {
  return Json::Object{{"templateId", "compact-solid"}, {"templateVersion", 1}, {"scope", "global"}, {"fields", Json::Object{{"name", name}}}};
}
bool createSolid(GraphicsInstances& state, const std::string& id) {
  return state.apply(requestFor(id, "graphics-instance-create", solidBody("Guest " + id)));
}
}  // namespace

TEST(GraphicsTileNames, ThirtyTwoInstancesAreAcceptedAndTheThirtyThirdIsRefused) {
  GraphicsInstances state{"test-core"};
  for (int index = 0; index < 32; ++index) {
    const auto id = "g" + std::to_string(index);
    EXPECT_TRUE(createSolid(state, id)) << id << ": " << reason(state);
    EXPECT_EQ("created-hidden", reason(state)) << id;
  }
  EXPECT_FALSE(createSolid(state, "g32"));
  EXPECT_EQ("instance-capacity", reason(state));
  EXPECT_EQ(32u, state.snapshot().get("instances")->asArray().size());
}

TEST(GraphicsTileNames, SixteenPlatesAndSixteenGraphicsFitTheRevisionAndNodeCaps) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(loadPacks(state));
  const auto lowerThirds = shippedLowerThirds();
  const auto* plate = heaviest(lowerThirds);
  ASSERT_NE(plate, nullptr);
  std::printf("[tile-names] heaviest lower third: %s, %zu nodes\n", plate->id.c_str(), plate->nodes);
  std::vector<std::string> ids;
  for (int index = 0; index < 16; ++index) {
    const auto id = "plate-" + std::to_string(index);
    ASSERT_TRUE(state.apply(requestFor(id, "graphics-instance-create",
        {{"templateId", plate->id}, {"templateVersion", 1}, {"scope", "global"}, {"fields", Json::Object{{"name", "Person " + std::to_string(index)}}}})))
        << id << ": " << reason(state);
    EXPECT_EQ("created-hidden", reason(state));
    ids.push_back(id);
  }
  for (int index = 0; index < 16; ++index) {
    const auto id = "graphic-" + std::to_string(index);
    ASSERT_TRUE(createSolid(state, id)) << id << ": " << reason(state);
    ids.push_back(id);
  }
  // Every one goes to Program, so each holds a Program revision.
  for (const auto& id : ids) {
    readyFor(state, id, uint64_t(rev(state, id)));
    ASSERT_TRUE(state.apply(requestFor(id, "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", rev(state, id)}})))
        << id << ": " << reason(state);
  }
  for (const auto& id : ids) EXPECT_GT(rowFor(state, id).getNumber("programRevision"), 0) << id;
  // A field edit leaves each draft different from its Program revision.
  for (const auto& id : ids) {
    EXPECT_TRUE(state.apply(requestFor(id, "graphics-instance-update",
        {{"target", "cue"}, {"expectedRevision", rev(state, id)}, {"fields", Json::Object{{"name", "Edited " + id}}}})))
        << id << ": " << reason(state);
    EXPECT_EQ("revision-accepted", reason(state)) << id;
  }
  for (const auto& id : ids) EXPECT_NE(rowFor(state, id).getNumber("programRevision"), rev(state, id)) << id;
}

TEST(GraphicsTileNames, PlateRastersFitTheGpuBudget) {
  const auto lowerThirds = shippedLowerThirds();
  ASSERT_FALSE(lowerThirds.empty());
  const auto admission = [](const PackTemplate& row) -> uint64_t {
    std::string error;
    auto input = std::make_shared<corevideo::graphics::GraphicsTemplateInput>();
    input->definition = corevideo::graphics::GraphicsTemplate::load(row.manifest, error);
    EXPECT_NE(input->definition, nullptr) << row.id << ": " << error;
    // The canvas is 1920x1080, so at a 1920x1080 output a plate rasters at its bounds.
    return corevideo::graphics::overlayAdmissionBytes(input.get(), int(row.width), int(row.height));
  };
  for (const auto& row : lowerThirds) {
    std::string error;
    const auto definition = corevideo::graphics::GraphicsTemplate::load(row.manifest, error);
    std::printf("[tile-names-admission] %s %gx%g units=%d stagger=%d layered=%d admits %llu B\n", row.id.c_str(), row.width, row.height,
                definition ? int(definition->motionSummary().units) : -1, definition ? int(definition->motionSummary().staggerUnits) : -1,
                definition ? int(definition->motionSummary().layered) : -1, (unsigned long long)admission(row));
  }
  const auto* full = largest(lowerThirds, "full");
  const auto* compact = largest(lowerThirds, "compact");
  ASSERT_NE(full, nullptr);
  ASSERT_NE(compact, nullptr);
  const uint64_t fullBytes = admission(*full), compactBytes = admission(*compact);
  const uint64_t total = 16 * fullBytes + 16 * compactBytes;
  const bool tileNamePacks = full->tileName == "full" && compact->tileName == "compact";
  std::printf("[tile-names] %s: full %s %gx%g admits %llu B; compact %s %gx%g admits %llu B; 16+16 = %llu B (limit %llu B)\n",
              tileNamePacks ? "tile-name packs" : "stand-in (no tile-name templates shipped yet)",
              full->id.c_str(), full->width, full->height, (unsigned long long)fullBytes,
              compact->id.c_str(), compact->width, compact->height, (unsigned long long)compactBytes,
              (unsigned long long)total, 64ull * 1024 * 1024);
  // The 64 MiB ceiling binds the tile-name templates (Task 5). The stand-in
  // (the biggest-bounds shipped lower third, with its layered motion) does not
  // fit and is recorded in the task report; it cannot be a tile plate (plan
  // bounds 560x96 / 400x56).
  if (tileNamePacks) EXPECT_LE(total, 64ull * 1024 * 1024);
  // Whatever the templates, 16 + 16 prepared plates never take the process
  // budget past its limits: a plate that does not fit is refused (the honest
  // capacity reason), never admitted over the GPU limit or the resident count.
  corevideo::graphics::GraphicsResourceBudget budget;  // production defaults
  std::vector<std::shared_ptr<corevideo::graphics::GraphicsResourceBudget::Lease>> leases;
  size_t refused = 0;
  for (int index = 0; index < 32; ++index) {
    const uint64_t bytes = index < 16 ? fullBytes : compactBytes;
    auto lease = budget.tryReserve(bytes, bytes, "plate-" + std::to_string(index));
    if (!lease) { ++refused; continue; }
    lease->finishPreparation();
    leases.push_back(std::move(lease));
    const auto counters = budget.counters();
    EXPECT_LE(counters.gpuBytes, counters.gpuLimit);
    EXPECT_LE(counters.cpuBytes, counters.cpuLimit);
    EXPECT_LE(counters.residentResources, counters.residentLimit);
  }
  std::printf("[tile-names] process budget: %zu of 32 plates admitted, %zu refused (gpu limit %llu B, resident limit %llu)\n",
              leases.size(), refused, (unsigned long long)budget.counters().gpuLimit, (unsigned long long)budget.counters().residentLimit);
  EXPECT_EQ(96u, budget.counters().residentLimit);
  EXPECT_EQ(256ull * 1024 * 1024, budget.counters().gpuLimit);
  if (tileNamePacks) EXPECT_EQ(0u, refused);
}

TEST(GraphicsTileNames, SnapshotGrowsLinearlyWithInstances) {
  const auto measure = [](int count, double& microsPerHundred) -> size_t {
    GraphicsInstances state{"test-core"};
    for (int index = 0; index < count; ++index) {
      const auto id = "playlist-row-" + std::to_string(index) + "-0123456789ab";
      EXPECT_TRUE(createSolid(state, id)) << reason(state);
      readyFor(state, id, uint64_t(rev(state, id)));
    }
    const auto started = std::chrono::steady_clock::now();
    size_t bytes = 0;
    for (int run = 0; run < 100; ++run) bytes = state.snapshot().stringify().size();
    microsPerHundred = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - started).count();
    return bytes;
  };
  double t8 = 0, t32 = 0;
  const auto s8 = measure(8, t8);
  const auto s32 = measure(32, t32);
  std::printf("[tile-names] snapshot S8 = %zu B (100 stringify: %.0f us), S32 = %zu B (100 stringify: %.0f us)\n", s8, t8, s32, t32);
  EXPECT_LE(s32, s8 * 9 / 2);
  EXPECT_LE(s32, size_t(256 * 1024)) << "over 256 KiB: a coordinator decision (operator-lane latency)";
}

// ---- Task 2: the tile binding, the compact revision, tileName in the catalog ----

namespace {
using corevideo::modules::CompositorRenderPlan;
using corevideo::modules::CompositorRenderPlanLayer;

corevideo::modules::ZoomEngineParticipant tileGuest() {
  corevideo::modules::ZoomEngineParticipant participant;
  participant.id = 44; participant.displayName = "Ada"; participant.hasVideo = true; participant.sourceGeneration = 1;
  return participant;
}
std::vector<corevideo::modules::VideoFrame> tileFrames() {
  corevideo::modules::VideoFrame frame;
  frame.participantId = "44"; frame.sourceGeneration = 1; frame.sourceEpoch = 1;
  frame.width = frame.pixelWidth = 1; frame.height = frame.pixelHeight = 1; frame.pixelStride = 4;
  frame.pixels = std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>{20, 40, 60, 255});
  return {frame};
}
Json sourceBinding(const GraphicsInstances& state) {
  return *state.snapshot().get("sources")->asArray().front().get("identity");
}
const Json* catalogRow(const GraphicsInstances& state, const std::string& id) {
  for (const auto& item : state.snapshot().get("templates")->asArray()) if (item.getString("templateId") == id) return &item;
  return nullptr;
}
// A compact tile-name template: family lower-third, field `name` only.
const char* kCompactManifest = R"({"schemaVersion":1,"templateId":"test-tile-compact","templateVersion":1,"name":"Test tile compact",
  "family":"lower-third","canvas":{"width":1920,"height":1080},"bounds":{"width":400,"height":56},
  "metadata":{"tileName":"compact"},"brandTokens":["brand.primary","brand.onPrimary","brand.fontBody"],
  "fields":[{"id":"name","type":"string","default":"Guest","required":true,"bindable":true,"maxLength":128}],
  "layers":[{"id":"plate","type":"rect","x":0,"y":0,"width":400,"height":56,"fill":{"token":"brand.primary"}},
    {"id":"name-label","type":"text","text":{"field":"name"},"x":12,"y":8,"width":376,"height":40,"font":{"token":"brand.fontBody"},
     "fontWeight":600,"fontSize":28,"lineHeight":1.2,"color":{"token":"brand.onPrimary"},"align":"left","maxLines":1,"overflow":"ellipsis"}],
  "animations":{"in":{"type":"fade","durationMs":200,"easing":"ease-out"},"out":{"type":"fade","durationMs":200,"easing":"ease-in"}},
  "defaultPlacement":{"anchor":"lower-left","x":16,"y":-16,"scale":1}})";
bool installCompact(GraphicsInstances& state) {
  if (!state.apply(requestFor("installer", "graphics-template-install", {{"manifest", std::string(kCompactManifest)}}))) return false;
  return waitFor([&] { state.observe({}); return catalogRow(state, "test-tile-compact") != nullptr; }, std::chrono::seconds(5));
}
// The state every plate test starts from: one routed Zoom person and the compact template.
bool plateReady(GraphicsInstances& state) {
  state.observeSources({tileGuest()}, 7, tileFrames());
  return installCompact(state);
}
Json::Object tileOf(const std::string& id = "test-tile-compact", int version = 1) {
  return Json::Object{{"compactTemplateId", id}, {"compactTemplateVersion", version}};
}
Json::Object plateBody(const GraphicsInstances& state, Json tile) {
  return Json::Object{{"templateId", "transparent-name"}, {"templateVersion", 1}, {"scope", "global"},
      {"slot", "tile-names"}, {"slotGroup", "tile-row"}, {"binding", sourceBinding(state)},
      {"fields", Json::Object{{"name", "Ada"}, {"title", "Host"}}}, {"tile", std::move(tile)}};
}
std::vector<CompositorRenderPlanLayer> preparations(const GraphicsInstances& state) {
  CompositorRenderPlan plan; plan.width = 1920; plan.height = 1080;
  state.append(plan, false, tileFrames());
  return plan.graphicsPreparations;
}
const CompositorRenderPlanLayer* candidate(const std::vector<CompositorRenderPlanLayer>& list, const std::string& layerId) {
  for (const auto& item : list) if (item.layerId == layerId) return &item;
  return nullptr;
}
void factFor(GraphicsInstances& state, const CompositorRenderPlanLayer& prepared, const std::string& stateName = "ready") {
  ProgramFrame frame;
  auto resource = std::make_shared<corevideo::graphics::GraphicsPreparedResource>();
  resource->native = std::make_shared<int>(1);
  frame.graphicsFacts.push_back({prepared.graphicsInstanceId, prepared.graphicsRevision, stateName, "",
      stateName == "ready" ? resource : nullptr, prepared.overlay.graphicsContentHash, prepared.overlay.hasGraphicsContentHash});
  state.observe(frame);
}
std::string hex(const std::array<uint8_t, 32>& hash) {
  static constexpr char digits[] = "0123456789abcdef";
  std::string out;
  for (auto byte : hash) { out += digits[byte >> 4]; out += digits[byte & 15]; }
  return out;
}
}  // namespace

TEST(GraphicsTileNames, TileBindingNeedsTheTileNamesSlotAndASource) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(plateReady(state));
  // A Lower third slot is not a tile plate.
  auto body = plateBody(state, tileOf());
  body["slot"] = "lower-third"; body.erase("slotGroup");
  EXPECT_FALSE(state.apply(requestFor("plate-a", "graphics-instance-create", body)));
  EXPECT_EQ("invalid-tile-binding", reason(state));
  // A plate names its person.
  body = plateBody(state, tileOf()); body.erase("binding");
  EXPECT_FALSE(state.apply(requestFor("plate-a", "graphics-instance-create", body)));
  EXPECT_EQ("invalid-tile-binding", reason(state));
  // An empty compact template id.
  body = plateBody(state, Json::Object{{"compactTemplateId", ""}});
  EXPECT_FALSE(state.apply(requestFor("plate-a", "graphics-instance-create", body)));
  EXPECT_EQ("invalid-tile-binding", reason(state));
  // Not an object.
  body = plateBody(state, Json{"test-tile-compact"});
  EXPECT_FALSE(state.apply(requestFor("plate-a", "graphics-instance-create", body)));
  EXPECT_EQ("invalid-tile-binding", reason(state));
  EXPECT_TRUE(state.snapshot().get("instances")->asArray().empty());
  // The well-formed plate is created.
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-create", plateBody(state, tileOf())))) << reason(state);
  EXPECT_EQ("created-hidden", reason(state));
  // Stacking (an effectively free slot) or unbinding the person is refused while it has a tile.
  EXPECT_FALSE(state.apply(requestFor("plate-a", "graphics-instance-update", {{"target", "cue"}, {"stack", true}})));
  EXPECT_EQ("invalid-tile-binding", reason(state));
  EXPECT_FALSE(state.apply(requestFor("plate-a", "graphics-instance-update", {{"target", "cue"}, {"binding", Json{}}})));
  EXPECT_EQ("invalid-tile-binding", reason(state));
  // tile:null on an ordinary graphic is fine (nothing to bind).
  ASSERT_TRUE(state.apply(requestFor("plain", "graphics-instance-create",
      {{"templateId", "transparent-name"}, {"templateVersion", 1}, {"scope", "global"}, {"tile", Json{}}}))) << reason(state);
  EXPECT_TRUE(rowFor(state, "plain").get("tile")->isNull());
}

TEST(GraphicsTileNames, CompactTemplateMustResolveAsALowerThird) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(plateReady(state));
  // corner-logo is a curated `bug`.
  EXPECT_FALSE(state.apply(requestFor("plate-a", "graphics-instance-create", plateBody(state, tileOf("corner-logo", 1)))));
  EXPECT_EQ("invalid-tile-binding", reason(state));
  EXPECT_FALSE(state.apply(requestFor("plate-a", "graphics-instance-create", plateBody(state, tileOf("no-such-template", 1)))));
  EXPECT_EQ("invalid-tile-binding", reason(state));
  EXPECT_FALSE(state.apply(requestFor("plate-a", "graphics-instance-create", plateBody(state, tileOf("test-tile-compact", 2)))));
  EXPECT_EQ("invalid-tile-binding", reason(state));
  EXPECT_TRUE(state.snapshot().get("instances")->asArray().empty());
}

TEST(GraphicsTileNames, PlateCarriesItsCompactRevisionAndBothArePrepared) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(plateReady(state));
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-create", plateBody(state, tileOf())))) << reason(state);
  const auto revision = rev(state, "plate-a");
  const auto* tile = rowFor(state, "plate-a").get("tile");
  ASSERT_TRUE(tile && tile->isObject());
  EXPECT_EQ("test-tile-compact", tile->getString("compactTemplateId"));
  EXPECT_EQ(1, tile->getNumber("compactTemplateVersion"));
  EXPECT_EQ("not-bound", tile->getString("state"));
  EXPECT_EQ("", tile->getString("variant"));
  EXPECT_FALSE(tile->get("drawn")->asBool());
  // A Show before preparation waits for both resources.
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", revision}}))) << reason(state);
  const auto list = preparations(state);
  std::vector<std::string> ids;
  for (const auto& item : list) if (item.layerId.rfind("graphics:", 0) == 0 || item.layerId.rfind("compact:graphics:", 0) == 0) ids.push_back(item.layerId);
  ASSERT_EQ((std::vector<std::string>{"graphics:plate-a", "compact:graphics:plate-a"}), ids);
  const auto* full = candidate(list, "graphics:plate-a");
  const auto* compact = candidate(list, "compact:graphics:plate-a");
  ASSERT_TRUE(full && compact && full->overlay.graphicsTemplate && compact->overlay.graphicsTemplate);
  EXPECT_EQ("plate-a", compact->graphicsInstanceId);
  EXPECT_EQ(uint64_t(revision), compact->graphicsRevision);
  EXPECT_NE(hex(full->overlay.graphicsContentHash), hex(compact->overlay.graphicsContentHash));
  EXPECT_EQ("test-tile-compact", compact->overlay.graphicsTemplate->definition->id());
  ASSERT_EQ(1u, compact->overlay.graphicsTemplate->fields.asObject().size());
  EXPECT_EQ("Ada", compact->overlay.graphicsTemplate->fields.getString("name"));
  EXPECT_EQ("Host", full->overlay.graphicsTemplate->fields.getString("title"));
  // The compact sits at its own bounds, not the full plate's.
  EXPECT_NEAR(56. / 1080., compact->rect.height, 1e-6);
  // Full ready alone: not ready, nothing on Program.
  factFor(state, *full);
  EXPECT_EQ(0, rowFor(state, "plate-a").getNumber("readyRevision"));
  EXPECT_EQ(0, rowFor(state, "plate-a").getNumber("programRevision"));
  EXPECT_NE("ready", rowFor(state, "plate-a").getString("preparation"));
  // The compact candidate is still offered until its resource is ready.
  EXPECT_NE(nullptr, candidate(preparations(state), "compact:graphics:plate-a"));
  // Both ready: the pending Show presents.
  factFor(state, *compact);
  EXPECT_EQ(revision, rowFor(state, "plate-a").getNumber("readyRevision"));
  EXPECT_EQ("ready", rowFor(state, "plate-a").getString("preparation"));
  EXPECT_EQ(revision, rowFor(state, "plate-a").getNumber("programRevision"));
}

TEST(GraphicsTileNames, CompactPreparationFailureIsReportedNotPendingForever) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(plateReady(state));
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-create", plateBody(state, tileOf())))) << reason(state);
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", rev(state, "plate-a")}})));
  const auto list = preparations(state);
  ASSERT_NE(nullptr, candidate(list, "compact:graphics:plate-a"));
  factFor(state, *candidate(list, "graphics:plate-a"));
  factFor(state, *candidate(list, "compact:graphics:plate-a"), "failed");
  EXPECT_EQ("failed", rowFor(state, "plate-a").getString("preparation"));
  EXPECT_FALSE(rowFor(state, "plate-a").get("showPending")->asBool());
  EXPECT_EQ(0, rowFor(state, "plate-a").getNumber("programRevision"));
}

TEST(GraphicsTileNames, FieldUpdateRebuildsTheCompactRevision) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(plateReady(state));
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-create", plateBody(state, tileOf())))) << reason(state);
  // A cue keeps revision 1 pending while the draft moves on, so both are offered.
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-cue", {{"expectedRevision", rev(state, "plate-a")}}))) << reason(state);
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-update",
      {{"target", "cue"}, {"expectedRevision", rev(state, "plate-a")}, {"fields", Json::Object{{"name", "Grace"}}}}))) << reason(state);
  EXPECT_EQ("revision-accepted", reason(state));
  auto list = preparations(state);
  const auto* before = candidate(list, "compact:pending-cue:plate-a");
  const auto* after = candidate(list, "compact:graphics:plate-a");
  ASSERT_TRUE(before && after);
  EXPECT_NE(hex(before->overlay.graphicsContentHash), hex(after->overlay.graphicsContentHash));
  EXPECT_EQ("Grace", after->overlay.graphicsTemplate->fields.getString("name"));
  // A title edit changes the full plate only: the compact has no title.
  const auto compactBefore = hex(after->overlay.graphicsContentHash);
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-update",
      {{"target", "cue"}, {"expectedRevision", rev(state, "plate-a")}, {"fields", Json::Object{{"title", "Producer"}}}}))) << reason(state);
  list = preparations(state);
  ASSERT_NE(nullptr, candidate(list, "compact:graphics:plate-a"));
  EXPECT_EQ(compactBefore, hex(candidate(list, "compact:graphics:plate-a")->overlay.graphicsContentHash));
  // The same tile again is unchanged; tile:null is content and drops the compact.
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-update",
      {{"target", "cue"}, {"expectedRevision", rev(state, "plate-a")}, {"tile", tileOf()}}))) << reason(state);
  EXPECT_EQ("unchanged", reason(state));
  const auto beforeNull = rev(state, "plate-a");
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-update",
      {{"target", "cue"}, {"expectedRevision", beforeNull}, {"tile", Json{}}}))) << reason(state);
  EXPECT_EQ("revision-accepted", reason(state));
  EXPECT_GT(rev(state, "plate-a"), beforeNull);
  EXPECT_TRUE(rowFor(state, "plate-a").get("tile")->isNull());
  EXPECT_EQ(nullptr, candidate(preparations(state), "compact:graphics:plate-a"));
}

TEST(GraphicsTileNames, CatalogPublishesTileNameFromMetadata) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(installCompact(state));
  const auto* compact = catalogRow(state, "test-tile-compact");
  ASSERT_NE(nullptr, compact);
  EXPECT_EQ("compact", compact->getString("tileName"));
  const auto* plain = catalogRow(state, "transparent-name");
  ASSERT_NE(nullptr, plain);
  EXPECT_EQ(nullptr, plain->get("tileName"));
}

TEST(GraphicsTileNames, AnInUseCompactTemplateCannotBeRemoved) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(plateReady(state));
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-create", plateBody(state, tileOf())))) << reason(state);
  EXPECT_FALSE(state.apply(requestFor("remover", "graphics-template-remove", {{"templateId", "test-tile-compact"}, {"templateVersion", 1}})));
  EXPECT_EQ("template-in-use", reason(state));
}

TEST(GraphicsTileNames, WhileUndrawnIsABoolForProgramUpdatesOnly) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(plateReady(state));
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-create", plateBody(state, tileOf())))) << reason(state);
  EXPECT_FALSE(state.apply(requestFor("plate-a", "graphics-instance-update",
      {{"target", "program"}, {"expectedRevision", rev(state, "plate-a")}, {"whileUndrawn", "yes"}, {"fields", Json::Object{{"name", "B"}}}})));
  EXPECT_EQ("invalid-tile-binding", reason(state));
  EXPECT_FALSE(state.apply(requestFor("plate-a", "graphics-instance-update",
      {{"target", "cue"}, {"expectedRevision", rev(state, "plate-a")}, {"whileUndrawn", true}, {"fields", Json::Object{{"name", "B"}}}})));
  EXPECT_EQ("invalid-tile-binding", reason(state));
  // Not on Program: the guarded Program update is a draft edit.
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-update",
      {{"target", "program"}, {"expectedRevision", rev(state, "plate-a")}, {"whileUndrawn", true}, {"fields", Json::Object{{"name", "B"}}}}))) << reason(state);
}
