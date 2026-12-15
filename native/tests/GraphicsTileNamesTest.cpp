#include "graphics/GraphicsInstances.h"
#include "graphics/GraphicsMotionStyle.h"
#include "graphics/GraphicsPack.h"
#include "graphics/GraphicsResourceBudget.h"
#include "graphics/GraphicsTemplate.h"
#include "modules/GraphicsRehearsalPlan.h"
#include "gtest/gtest.h"
#include "GraphicsRegistryBusyRetry.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <utility>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <set>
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
  int version = 1;
  std::string manifest;
  std::string pack;  // the pack folder, whose motion style plays the template (#1420 Task 12)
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
      row.version = int(document->getNumber("templateVersion", 1));
      row.manifest = text;
      row.pack = pack.path().filename().string();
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
        {{"templateId", plate->id}, {"templateVersion", plate->version}, {"scope", "global"}, {"fields", Json::Object{{"name", "Person " + std::to_string(index)}}}})))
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

// A shipped template as the rail plays it: styled by its pack's motion style (#1420 Task 12, ruling 11), so the plate budget
// is judged on the motion units the wall really prepares.
std::shared_ptr<const corevideo::graphics::GraphicsTemplate> styledPackTemplate(const PackTemplate& row, std::string& error) {
  const auto base = corevideo::graphics::GraphicsTemplate::load(row.manifest, error);
  if (!base) return base;
  corevideo::graphics::GraphicsPackManifest manifest;
  if (!corevideo::graphics::readGraphicsPackManifest(utf8(kShippedPacks / row.pack), manifest, error)) return {};
  if (!manifest.motion) return base;
  return corevideo::graphics::styleTemplate(base, *manifest.motion);
}

TEST(GraphicsTileNames, PlateRastersFitTheGpuBudget) {
  const auto lowerThirds = shippedLowerThirds();
  ASSERT_FALSE(lowerThirds.empty());
  const auto admission = [](const PackTemplate& row) -> uint64_t {
    std::string error;
    auto input = std::make_shared<corevideo::graphics::GraphicsTemplateInput>();
    input->definition = styledPackTemplate(row, error);
    EXPECT_NE(input->definition, nullptr) << row.id << ": " << error;
    // The canvas is 1920x1080, so at a 1920x1080 output a plate rasters at its bounds.
    return corevideo::graphics::overlayAdmissionBytes(input.get(), int(row.width), int(row.height));
  };
  for (const auto& row : lowerThirds) {
    std::string error;
    const auto definition = styledPackTemplate(row, error);
    std::printf("[tile-names-admission] %s %gx%g units=%d stagger=%d layered=%d admits %llu B\n", row.id.c_str(), row.width, row.height,
                definition ? int(definition->motionSummary().units) : -1, definition ? int(definition->motionSummary().staggerUnits) : -1,
                definition ? int(definition->motionSummary().layered) : -1, (unsigned long long)admission(row));
  }
  // The heaviest plate of each kind by what the budget admits (not by bounds: motion layers count).
  const PackTemplate* full = nullptr;
  const PackTemplate* compact = nullptr;
  for (const auto& row : lowerThirds) {
    if (row.tileName.empty()) continue;
    const PackTemplate*& best = row.tileName == "full" ? full : compact;
    if (!best || admission(row) > admission(*best)) best = &row;
  }
  ASSERT_NE(full, nullptr) << "no full tile-name template is shipped";
  ASSERT_NE(compact, nullptr) << "no compact tile-name template is shipped";
  const uint64_t fullBytes = admission(*full), compactBytes = admission(*compact);
  // Task 5 ships the tile-name packs, so the 64 MiB ceiling is unconditional: the tile-name templates
  // exist (all eight packs), and the heaviest full plus the heaviest compact one, 16 of each, must fit.
  ASSERT_EQ("full", full->tileName) << "no full tile-name template is shipped";
  ASSERT_EQ("compact", compact->tileName) << "no compact tile-name template is shipped";
  size_t tileNameTemplates = 0;
  std::string error;
  for (const auto& row : lowerThirds) {
    if (row.tileName.empty()) continue;
    ++tileNameTemplates;
    // Each plate is light: a whole-graphic motion or at most 5 units (no stagger), so 16 + 16 fit.
    const auto definition = styledPackTemplate(row, error);
    ASSERT_NE(definition, nullptr) << row.id << ": " << error;
    EXPECT_LE(definition->motionSummary().units + definition->motionSummary().staggerUnits, 5u) << row.id;
  }
  size_t packs = 0;
  for (const auto& pack : fs::directory_iterator(kShippedPacks)) packs += fs::exists(pack.path() / "pack.json") ? 1 : 0;
  EXPECT_EQ(2 * packs, tileNameTemplates) << "a full and a compact plate in every shipped pack";
  const uint64_t total = 16 * fullBytes + 16 * compactBytes;
  std::printf("[tile-names] tile-name packs: full %s %gx%g admits %llu B; compact %s %gx%g admits %llu B; 16+16 = %llu B (%.2f MiB, limit %llu B)\n",
              full->id.c_str(), full->width, full->height, (unsigned long long)fullBytes,
              compact->id.c_str(), compact->width, compact->height, (unsigned long long)compactBytes,
              (unsigned long long)total, double(total) / (1024.0 * 1024.0), 64ull * 1024 * 1024);
  EXPECT_LE(total, 64ull * 1024 * 1024);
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
  EXPECT_EQ(0u, refused);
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
  if (!graphicsTest::applyRetryingBusy(state, [] { return requestFor("installer", "graphics-template-install", {{"manifest", std::string(kCompactManifest)}}); })) return false;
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

// Tile names look editor (2026-11-30): the row's Size (placement scale) is a style override, so the
// compact plate takes it too, on create and on a placement update. Before, only the full plate scaled.
TEST(GraphicsTileNames, CompactPlateTakesThePlacementScaleOfTheFullPlate) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(plateReady(state));
  auto body = plateBody(state, tileOf());
  body["placement"] = Json::Object{{"anchor", "lower-left"}, {"x", 16}, {"y", -16}, {"scale", 1.25}};
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-create", body))) << reason(state);
  // A cue keeps revision 1 pending; a placement update (Size S) moves the draft on, so both are offered.
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-cue", {{"expectedRevision", rev(state, "plate-a")}}))) << reason(state);
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-update", {{"target", "cue"}, {"expectedRevision", rev(state, "plate-a")},
      {"placement", Json::Object{{"anchor", "upper-right"}, {"x", -16}, {"y", 16}, {"scale", 0.85}}}}))) << reason(state);
  EXPECT_EQ("revision-accepted", reason(state));
  const auto list = preparations(state);
  const auto* created = candidate(list, "compact:pending-cue:plate-a");
  const auto* updated = candidate(list, "compact:graphics:plate-a");
  ASSERT_TRUE(created && updated);
  EXPECT_NEAR(56. * 1.25 / 1080., created->rect.height, 1e-6);
  EXPECT_NEAR(400. * 1.25 / 1920., created->rect.width, 1e-6);
  EXPECT_NEAR(56. * 0.85 / 1080., updated->rect.height, 1e-6);
  EXPECT_NEAR(400. * 0.85 / 1920., updated->rect.width, 1e-6);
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

// ---- Task 3: per-frame placement in the person's tile ----

namespace {
using corevideo::graphics::GraphicsPlacement;
using corevideo::graphics::TilePlacement;
using corevideo::graphics::TilePlateSize;
using corevideo::graphics::TileVariant;
using corevideo::modules::CompositorLayerRect;

constexpr double kAspect = 16.0 / 9.0;
const TilePlateSize kFullPlate{560, 84};
const TilePlateSize kCompactPlate{400, 44};

// A rect in 1920x1080 px, as a canvas fraction.
CompositorLayerRect px(double x, double y, double w, double h) {
  return {float(x / 1920.), float(y / 1080.), float(w / 1920.), float(h / 1080.)};
}
GraphicsPlacement anchorAt(const std::string& anchor, double x, double y) {
  GraphicsPlacement p; p.anchor = anchor; p.x = x; p.y = y; p.scale = 1; return p;
}
TilePlacement placeIn(const CompositorLayerRect& tile, const GraphicsPlacement& anchor = anchorAt("lower-left", 16, -16), double deco = 0) {
  return corevideo::graphics::placeTileName(tile, kAspect, kFullPlate, kCompactPlate, anchor, deco);
}
CompositorRenderPlanLayer video(const std::string& layerId, const std::string& participant, CompositorLayerRect rect,
                                const std::string& kind = "participant-video", float opacity = 1.f) {
  CompositorRenderPlanLayer layer;
  layer.layerId = layerId; layer.kind = kind; layer.participantId = participant; layer.sourceId = "zoom:" + participant;
  layer.rect = rect; layer.opacity = opacity;
  return layer;
}
CompositorRenderPlan planOf(std::vector<CompositorRenderPlanLayer> layers) {
  CompositorRenderPlan plan; plan.width = 1920; plan.height = 1080; plan.layers = std::move(layers);
  return plan;
}
std::vector<const CompositorRenderPlanLayer*> platesIn(const CompositorRenderPlan& plan) {
  std::vector<const CompositorRenderPlanLayer*> out;
  for (const auto& layer : plan.layers) if (layer.layerId.rfind("graphics:", 0) == 0) out.push_back(&layer);
  return out;
}
bool inside(const CompositorLayerRect& inner, const CompositorLayerRect& outer) {
  constexpr float e = 1e-5f;
  return inner.x >= outer.x - e && inner.y >= outer.y - e && inner.x + inner.width <= outer.x + outer.width + e &&
         inner.y + inner.height <= outer.y + outer.height + e;
}

// A full tile-name template: 560 x 84, name and title, lower-left 16/-16.
const char* kFullManifest = R"({"schemaVersion":1,"templateId":"test-tile-full","templateVersion":1,"name":"Test tile full",
  "family":"lower-third","canvas":{"width":1920,"height":1080},"bounds":{"width":560,"height":84},
  "metadata":{"tileName":"full"},"brandTokens":["brand.primary","brand.onPrimary","brand.fontBody"],
  "fields":[{"id":"name","type":"string","default":"Guest","required":true,"bindable":true,"maxLength":128},
    {"id":"title","type":"string","default":"","bindable":true,"maxLength":128}],
  "layers":[{"id":"plate","type":"rect","x":0,"y":0,"width":560,"height":84,"fill":{"token":"brand.primary"}},
    {"id":"name-label","type":"text","text":{"field":"name"},"x":12,"y":6,"width":536,"height":40,"font":{"token":"brand.fontBody"},
     "fontWeight":600,"fontSize":28,"lineHeight":1.2,"color":{"token":"brand.onPrimary"},"align":"left","maxLines":1,"overflow":"ellipsis"},
    {"id":"title-label","type":"text","text":{"field":"title"},"x":12,"y":46,"width":536,"height":32,"font":{"token":"brand.fontBody"},
     "fontWeight":600,"fontSize":20,"lineHeight":1.2,"color":{"token":"brand.onPrimary"},"align":"left","maxLines":1,"overflow":"ellipsis","collapseWhenEmpty":true}],
  "animations":{"in":{"type":"fade","durationMs":200,"easing":"ease-out"},"out":{"type":"fade","durationMs":200,"easing":"ease-in"}},
  "defaultPlacement":{"anchor":"lower-left","x":16,"y":-16,"scale":1}})";
bool installFull(GraphicsInstances& state) {
  if (!graphicsTest::applyRetryingBusy(state, [] { return requestFor("installer", "graphics-template-install", {{"manifest", std::string(kFullManifest)}}); })) return false;
  return waitFor([&] { state.observe({}); return catalogRow(state, "test-tile-full") != nullptr; }, std::chrono::seconds(5));
}
Json::Object fullPlateBody(const Json& binding, const std::string& name = "Ada") {
  return Json::Object{{"templateId", "test-tile-full"}, {"templateVersion", 1}, {"scope", "global"},
      {"slot", "tile-names"}, {"slotGroup", "tile-row"}, {"binding", binding},
      {"fields", Json::Object{{"name", name}, {"title", "Host"}}}, {"tile", tileOf()}};
}
// Prepares every candidate the Program pass offers for `instanceId`.
void prepareAll(GraphicsInstances& state, const std::string& instanceId, const std::vector<corevideo::modules::VideoFrame>& frames) {
  CompositorRenderPlan plan; plan.width = 1920; plan.height = 1080;
  state.append(plan, false, frames);
  for (const auto& item : plan.graphicsPreparations) if (item.graphicsInstanceId == instanceId) factFor(state, item);
}
// plate-a: Ada's plate, shown on Program with both resources prepared.
bool plateOnProgram(GraphicsInstances& state) {
  if (!plateReady(state) || !installFull(state)) return false;
  if (!state.apply(requestFor("plate-a", "graphics-instance-create", fullPlateBody(sourceBinding(state))))) return false;
  if (!state.apply(requestFor("plate-a", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", rev(state, "plate-a")}}))) return false;
  prepareAll(state, "plate-a", tileFrames());
  return rowFor(state, "plate-a").getNumber("programRevision") == rev(state, "plate-a");
}
CompositorRenderPlan programWith(const GraphicsInstances& state, std::vector<CompositorRenderPlanLayer> layers, bool preview = false) {
  auto plan = planOf(std::move(layers));
  state.append(plan, preview, tileFrames());
  return plan;
}
std::string templateOf(const CompositorRenderPlanLayer& layer) {
  return layer.overlay.graphicsTemplate && layer.overlay.graphicsTemplate->definition ? layer.overlay.graphicsTemplate->definition->id() : "";
}
}  // namespace

TEST(GraphicsTileNames, FourUpGivesFullPlatesBottomLeftInsideEachTile) {
  const auto tile = px(960, 540, 960, 540);
  const auto placed = placeIn(tile);
  EXPECT_EQ(TileVariant::Full, placed.variant);
  EXPECT_EQ("shown", placed.state);
  EXPECT_NEAR(tile.x + 16. / 1920., placed.rect.x, 1e-6);
  EXPECT_NEAR(tile.y + tile.height - 16. / 1080., placed.rect.y + placed.rect.height, 1e-6);
  EXPECT_NEAR(560. / 1920., placed.rect.width, 1e-6);
  EXPECT_NEAR(84. / 1080., placed.rect.height, 1e-6);
}

TEST(GraphicsTileNames, SixteenUpUsesCompactBecauseTheFullPlateDoesNotFit) {
  const auto placed = placeIn(px(480, 270, 480, 270));
  EXPECT_EQ(TileVariant::Compact, placed.variant);  // ruling 1: 270 px tall, but 560 + 32 > 480
  EXPECT_EQ("shown", placed.state);
  EXPECT_NEAR(400. / 1920., placed.rect.width, 1e-6);
  EXPECT_NEAR(44. / 1080., placed.rect.height, 1e-6);
}

TEST(GraphicsTileNames, NineUpKeepsFullPlates) {
  EXPECT_EQ(TileVariant::Full, placeIn(px(640, 360, 640, 360)).variant);
}

TEST(GraphicsTileNames, ShortTileBelow180UsesCompact) {
  EXPECT_EQ(TileVariant::Compact, placeIn(px(0, 0, 900, 170)).variant);
  // Exactly 180 and exactly 90 are on the larger side of each threshold.
  EXPECT_EQ(TileVariant::Full, placeIn(px(0, 0, 900, 180)).variant);
  EXPECT_EQ(TileVariant::Compact, placeIn(px(0, 0, 900, 90)).variant);
}

TEST(GraphicsTileNames, TileBelow90GetsNoPlate) {
  const auto placed = placeIn(px(0, 0, 300, 89));
  EXPECT_EQ(TileVariant::None, placed.variant);
  EXPECT_EQ("too-small", placed.state);
  // Tall enough, but too narrow for the compact plate at its designed size: round 2 (owner defect 2026-12-02) shrinks it to fit.
  EXPECT_EQ(TileVariant::CompactScaled, placeIn(px(0, 0, 420, 300)).variant);
}

TEST(GraphicsTileNames, PackAnchorLowerCenterCentresThePlate) {
  const auto tile = px(960, 0, 960, 540);
  const auto placed = placeIn(tile, anchorAt("lower-center", 0, -16));
  ASSERT_EQ(TileVariant::Full, placed.variant);
  EXPECT_NEAR(tile.x + tile.width / 2, placed.rect.x + placed.rect.width / 2, 1e-6);
  EXPECT_NEAR(tile.y + tile.height - 16. / 1080., placed.rect.y + placed.rect.height, 1e-6);
  // A larger placement offset widens the inset on its own axis only.
  const auto offset = placeIn(tile, anchorAt("upper-right", -40, 24));
  ASSERT_EQ(TileVariant::Full, offset.variant);
  EXPECT_NEAR(tile.x + tile.width - 40. / 1920., offset.rect.x + offset.rect.width, 1e-6);
  EXPECT_NEAR(tile.y + 24. / 1080., offset.rect.y, 1e-6);
}

TEST(GraphicsTileNames, DecorationRadiusWidensTheInset) {
  CompositorRenderPlanLayer tile = video("tile:44", "44", px(0, 0, 960, 540));
  tile.tilesDecoration.enabled = true; tile.tilesDecoration.borderWidth = 6; tile.tilesDecoration.radius = 40;
  const double expected = std::max(16.0, 6 + 40 * (1 - 1 / std::sqrt(2.0)));
  const double deco = corevideo::graphics::tileNameDecorationInsetPx(tile, 1080);
  EXPECT_NEAR(6 + 40 * (1 - 1 / std::sqrt(2.0)), deco, 1e-9);
  const auto placed = placeIn(tile.rect, anchorAt("lower-left", 16, -16), deco);
  ASSERT_EQ(TileVariant::Full, placed.variant);
  EXPECT_NEAR(tile.rect.x + expected / 1920., placed.rect.x, 1e-6);
  EXPECT_NEAR(tile.rect.y + tile.rect.height - expected / 1080., placed.rect.y + placed.rect.height, 1e-6);
  // Decoration is canvas px: at 720 lines the same stroke is 1.5x wider at the reference.
  EXPECT_NEAR(1.5 * deco, corevideo::graphics::tileNameDecorationInsetPx(tile, 720), 1e-9);
}

TEST(GraphicsTileNames, OneUpIsNotMultiUp) {
  const auto plan = planOf({video("route:host", "1", {0, 0, 1, 1}), video("route:pip", "2", px(1600, 980, 300, 80))});
  EXPECT_FALSE(corevideo::graphics::isMultiUp(plan));
  // A glow pass, a fill and an overlay are never tiles.
  auto glow = video("tiles-glow:2", "2", px(0, 0, 960, 540), "tiles-glow"); glow.tilesDecoration.glowPass = true;
  auto fill = video("bg", "", px(960, 0, 960, 540), "tiles-background"); fill.hasFillColor = true;
  EXPECT_FALSE(corevideo::graphics::isMultiUp(planOf({video("tile:1", "1", px(0, 540, 960, 540)), glow, fill})));
}

TEST(GraphicsTileNames, SpeakerPlusSlidesIsMultiUp) {
  auto slides = video("route:slides", "", px(960, 0, 960, 1080), "media-video"); slides.mediaAssetId = "deck";
  const auto speakerRect = px(0, 0, 960, 1080);
  EXPECT_TRUE(corevideo::graphics::isMultiUp(planOf({video("route:speaker", "44", speakerRect), slides})));
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(plateOnProgram(state));
  const auto plan = programWith(state, {video("route:speaker", "44", speakerRect), slides});
  const auto plates = platesIn(plan);
  ASSERT_EQ(1u, plates.size());
  EXPECT_EQ("route:speaker", plates[0]->graphicsTileLayerId);
  EXPECT_TRUE(inside(plates[0]->rect, speakerRect));
  EXPECT_EQ("test-tile-full", templateOf(*plates[0]));
}

TEST(GraphicsTileNames, PlateNeverRidesAScreenShare) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(plateOnProgram(state));
  const auto cameraRect = px(1280, 0, 640, 360);
  auto plan = programWith(state, {video("route:share", "44", px(0, 0, 1280, 720), "screen-share"),
      video("route:camera", "44", cameraRect), video("route:other", "45", px(1280, 360, 640, 360))});
  auto plates = platesIn(plan);
  ASSERT_EQ(1u, plates.size());
  EXPECT_EQ("route:camera", plates[0]->graphicsTileLayerId);
  EXPECT_TRUE(inside(plates[0]->rect, cameraRect));
  // The share alone (the layout is still multi-up): no plate at all.
  plan = programWith(state, {video("route:share", "44", px(0, 0, 1280, 720), "screen-share"),
      video("route:other", "45", px(1280, 0, 640, 360)), video("route:third", "46", px(1280, 360, 640, 360))});
  EXPECT_TRUE(platesIn(plan).empty());
}

TEST(GraphicsTileNames, SamePersonInTwoTilesGetsOnePlateOnTheLarger) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(plateOnProgram(state));
  const auto larger = px(0, 0, 960, 540);
  const auto plan = programWith(state, {video("tile:44", "44", px(960, 540, 480, 270)), video("route:44", "44", larger),
      video("route:45", "45", px(960, 0, 960, 540))});
  const auto plates = platesIn(plan);
  ASSERT_EQ(1u, plates.size());
  EXPECT_EQ("graphics:plate-a", plates[0]->layerId);
  EXPECT_EQ("route:44", plates[0]->graphicsTileLayerId);
  EXPECT_TRUE(inside(plates[0]->rect, larger));
  EXPECT_NEAR(1.0, plates[0]->opacity, 1e-6);  // steady duplicates: drawn at full opacity
}

TEST(GraphicsTileNames, DuringAFadeThePlateRidesTheMostOpaqueLayer) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(plateOnProgram(state));
  const auto incoming = px(960, 0, 960, 540);
  const auto plan = programWith(state, {video("outgoing:44", "44", px(0, 0, 960, 540), "participant-video", .3f),
      video("incoming:44", "44", incoming, "participant-video", .7f)});
  const auto plates = platesIn(plan);
  ASSERT_EQ(1u, plates.size());
  EXPECT_EQ("incoming:44", plates[0]->graphicsTileLayerId);
  EXPECT_TRUE(inside(plates[0]->rect, incoming));
  // Drawn at the winner's opacity less the fading runner-up's: 0.7 - 0.3.
  EXPECT_NEAR(0.4, plates[0]->opacity, 1e-5);
  // personTile agrees, whichever order the layers come in.
  const auto reversed = planOf({video("incoming:44", "44", incoming, "participant-video", .7f),
      video("outgoing:44", "44", px(0, 0, 960, 540), "participant-video", .3f)});
  ASSERT_NE(nullptr, corevideo::graphics::personTile(reversed, "44"));
  EXPECT_EQ("incoming:44", corevideo::graphics::personTile(reversed, "44")->layerId);
}

TEST(GraphicsTileNames, ProgramDrawsTheCompactPlateInASixteenUpTileAndNothingInATinyOrOneUpScene) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(plateOnProgram(state));
  const auto small = px(480, 270, 480, 270);
  auto plan = programWith(state, {video("tile:44", "44", small), video("tile:45", "45", px(0, 0, 480, 270))});
  auto plates = platesIn(plan);
  ASSERT_EQ(1u, plates.size());
  EXPECT_EQ("test-tile-compact", templateOf(*plates[0]));
  EXPECT_NE(nullptr, plates[0]->graphicsPreparedResource);
  EXPECT_NEAR(56. / 1080., plates[0]->rect.height, 1e-6);
  EXPECT_TRUE(inside(plates[0]->rect, small));
  EXPECT_EQ("plate-a", plates[0]->graphicsInstanceId);
  // Below 90 px: nothing.
  plan = programWith(state, {video("tile:44", "44", px(0, 0, 300, 89)), video("tile:45", "45", px(960, 0, 960, 540)),
      video("tile:46", "46", px(0, 540, 960, 540))});
  EXPECT_TRUE(platesIn(plan).empty());
  // A one-up (a host plus a small picture-in-picture) is a solo shot since solo names (2026-11-30): one full plate in the
  // frame's lower third, never inside the host's picture. Ada as a 120 x 160 picture-in-picture over a full-frame share: her
  // tile is too narrow for even the compact plate shrunk to its 16 px name floor (round 2: 300 px wide now shrinks to fit), so nothing.
  plan = programWith(state, {video("route:44", "44", px(0, 0, 1280, 720)), video("route:45", "45", px(1600, 980, 300, 80))});
  ASSERT_EQ(1u, platesIn(plan).size());
  EXPECT_EQ("test-tile-full", templateOf(*platesIn(plan)[0]));
  EXPECT_TRUE(platesIn(plan)[0]->graphicsTileLayerId.empty());
  plan = programWith(state, {video("route:share", "46", {0, 0, 1, 1}, "screen-share"), video("route:44", "44", px(1600, 900, 120, 160))});
  EXPECT_TRUE(platesIn(plan).empty());
  // A full-canvas layer of the person is a background, not a tile; behind two picture-in-picture guests it is the main picture,
  // so the host gets the solo plate in the frame's lower third (S13; P4 drew nothing).
  plan = programWith(state, {video("route:44", "44", {0, 0, 1, 1}), video("tile:45", "45", px(0, 0, 960, 540)),
      video("tile:46", "46", px(960, 0, 960, 540))});
  ASSERT_EQ(1u, platesIn(plan).size());
  EXPECT_TRUE(platesIn(plan)[0]->graphicsTileLayerId.empty());
  EXPECT_NEAR(96. / 1920., platesIn(plan)[0]->rect.x, 1e-5);
}

TEST(GraphicsTileNames, PlateCarriesTheTileClipAndItsAnchorForTheWall) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(plateOnProgram(state));
  auto tile = video("tile:44", "44", px(0, 0, 960, 540));
  tile.hasClipRect = true; tile.clipRect = px(0, 0, 900, 500);
  const auto plan = programWith(state, {tile, video("tile:45", "45", px(960, 0, 960, 540))});
  const auto plates = platesIn(plan);
  ASSERT_EQ(1u, plates.size());
  EXPECT_TRUE(plates[0]->hasClipRect);
  EXPECT_NEAR(tile.clipRect.width, plates[0]->clipRect.width, 1e-6);
  EXPECT_EQ("lower-left", plates[0]->overlay.keyPosition);
}

TEST(GraphicsTileNames, PreviewPassPlacesCuedPlatesOnThePreviewScene) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(plateReady(state));
  ASSERT_TRUE(installFull(state));
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-create", fullPlateBody(sourceBinding(state))))) << reason(state);
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-cue", {{"expectedRevision", rev(state, "plate-a")}}))) << reason(state);
  prepareAll(state, "plate-a", tileFrames());
  ASSERT_EQ(rev(state, "plate-a"), rowFor(state, "plate-a").getNumber("cueRevision"));
  const auto tile = px(960, 540, 960, 540);
  const std::vector<CompositorRenderPlanLayer> fourUp{video("tile:45", "45", px(0, 0, 960, 540)), video("tile:44", "44", tile)};
  auto preview = programWith(state, fourUp, true);
  auto plates = platesIn(preview);
  ASSERT_EQ(1u, plates.size());
  EXPECT_EQ("tile:44", plates[0]->graphicsTileLayerId);
  EXPECT_TRUE(inside(plates[0]->rect, tile));
  EXPECT_EQ("test-tile-full", templateOf(*plates[0]));
  EXPECT_NEAR(tile.x + 16. / 1920., plates[0]->rect.x, 1e-6);
  EXPECT_NE(nullptr, plates[0]->graphicsPreparedResource);
  // Program does not carry a cued plate.
  EXPECT_TRUE(platesIn(programWith(state, fourUp)).empty());
  // The same rules on Preview: a 16-up tile gets the cued compact.
  preview = programWith(state, {video("tile:45", "45", px(0, 0, 480, 270)), video("tile:44", "44", px(480, 0, 480, 270))}, true);
  plates = platesIn(preview);
  ASSERT_EQ(1u, plates.size());
  EXPECT_EQ("test-tile-compact", templateOf(*plates[0]));
  EXPECT_NE(nullptr, plates[0]->graphicsPreparedResource);
  // A one-up Preview is a solo shot since solo names (2026-11-30): the cued plate at the frame's lower third.
  const auto soloPreview = programWith(state, {video("route:44", "44", px(0, 0, 1280, 720))}, true);
  plates = platesIn(soloPreview);
  ASSERT_EQ(1u, plates.size());
  EXPECT_TRUE(plates[0]->graphicsTileLayerId.empty());
  EXPECT_NEAR(96. / 1920., plates[0]->rect.x, 1e-5);
  // A 640 x 360 picture-in-picture over a full-frame share on Preview: the cued plate inside it (S13).
  const auto pipPreview = programWith(state, {video("route:share", "46", {0, 0, 1, 1}, "screen-share"), video("route:44", "44", px(1280, 720, 640, 360))}, true);
  plates = platesIn(pipPreview);
  ASSERT_EQ(1u, plates.size());
  EXPECT_TRUE(inside(plates[0]->rect, px(1280, 720, 640, 360)));
}

// Realtime evidence: the Program pass with 32 plates on a 16-up, against the
// same pass with 32 ordinary bound lower thirds (no placement).
TEST(GraphicsTileNames, ThirtyTwoPlatesOnASixteenUpPlaceWithinTheFrameBudget) {
  const auto measure = [](bool plates) {
    GraphicsInstances state{"test-core"};
    std::vector<corevideo::modules::ZoomEngineParticipant> roster;
    std::vector<corevideo::modules::VideoFrame> frames;
    for (int i = 0; i < 16; ++i) {
      auto guest = tileGuest(); guest.id = 100 + i; guest.displayName = "Guest " + std::to_string(i);
      roster.push_back(guest);
      auto frame = tileFrames().front(); frame.participantId = std::to_string(100 + i);
      frames.push_back(frame);
    }
    state.observeSources(roster, 7, frames);
    EXPECT_TRUE(installCompact(state));
    EXPECT_TRUE(installFull(state));
    std::vector<Json> bindings;
    for (const auto& source : state.snapshot().get("sources")->asArray()) bindings.push_back(*source.get("identity"));
    EXPECT_EQ(16u, bindings.size());
    for (int i = 0; i < 32; ++i) {
      const auto id = "plate-" + std::to_string(i);
      auto body = fullPlateBody(bindings[size_t(i % 16)], "Guest " + std::to_string(i));
      if (!plates) { body.erase("tile"); body["slot"] = "lower-third"; body["stack"] = true; body.erase("slotGroup"); }
      EXPECT_TRUE(state.apply(requestFor(id, "graphics-instance-create", body))) << reason(state);
      EXPECT_TRUE(state.apply(requestFor(id, "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", rev(state, id)}}))) << reason(state);
      prepareAll(state, id, frames);
    }
    size_t onProgram = 0;
    for (const auto& row : state.snapshot().get("instances")->asArray()) {
      onProgram += row.getNumber("programRevision") > 0;
      if (row.getNumber("programRevision") == 0) std::printf("[tile-names-placement] not on Program: %s\n", row.stringify().substr(0, 400).c_str());
    }
    EXPECT_EQ(32u, onProgram);
    CompositorRenderPlan base; base.width = 1920; base.height = 1080;
    for (int i = 0; i < 16; ++i) {
      auto tile = video("tile:" + std::to_string(100 + i), std::to_string(100 + i), px((i % 4) * 480, (i / 4) * 270, 480, 270));
      tile.tilesDecoration.enabled = true; tile.tilesDecoration.borderWidth = 2; tile.tilesDecoration.radius = 12;
      auto glow = tile; glow.layerId = "tiles-glow:" + std::to_string(100 + i); glow.kind = "tiles-glow"; glow.tilesDecoration.glowPass = true;
      base.layers.push_back(glow); base.layers.push_back(tile);
    }
    size_t drawn = 0;
    { auto plan = base; state.append(plan, false, frames); drawn = platesIn(plan).size(); }
    constexpr int kFrames = 2000;
    double total = 0;
    for (int frame = 0; frame < kFrames; ++frame) {
      auto plan = base;  // the copy is outside the timed region
      const auto start = std::chrono::steady_clock::now();
      state.append(plan, false, frames);
      total += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
    }
    return std::pair<double, size_t>{total / kFrames, drawn};
  };
  const auto [withPlates, platesDrawn] = measure(true);
  const auto [withoutPlates, graphicsDrawn] = measure(false);
  std::printf("[tile-names-placement] append() 32 plates on a 16-up: %.1f us/frame; 32 bound lower thirds: %.1f us/frame; placement %.1f us\n",
      withPlates, withoutPlates, withPlates - withoutPlates);
  EXPECT_EQ(32u, platesDrawn);
  EXPECT_EQ(32u, graphicsDrawn);
  EXPECT_LT(withPlates, 2000.0) << "a Program tick is 16.7 ms at 60 fps; plates must stay a small share";
}

// ---- Task 3 fix round 1: Take transitions (review Important 1) ----
// The combined plan MediaCore::applyTakeTransition builds: outgoing layers
// first (take-out:, low orders), incoming above (take-in:, orders + 100000).

namespace {
CompositorRenderPlanLayer ordered(CompositorRenderPlanLayer layer, int order) { layer.order = order; return layer; }
}  // namespace

TEST(GraphicsTileNames, TakeFadeBetweenDifferentTileSizesHandsOverAtZeroOpacity) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(plateOnProgram(state));
  const auto outgoing = px(0, 0, 960, 540);       // a 4-up tile
  const auto incoming = px(1280, 720, 640, 360);  // a 9-up tile, smaller
  const auto planAt = [&](float p) {
    return programWith(state, {
        ordered(video("take-out:route:44", "44", outgoing, "participant-video", 1.f - p), 1),
        ordered(video("take-out:route:45", "45", px(960, 0, 960, 540), "participant-video", 1.f - p), 2),
        ordered(video("take-in:route:45", "45", px(0, 0, 640, 360), "participant-video", p), 100001),
        ordered(video("take-in:route:44", "44", incoming, "participant-video", p), 100002)});
  };
  for (const float p : {0.1f, 0.3f, 0.45f, 0.55f, 0.7f, 0.9f}) {
    const auto plan = planAt(p);
    const auto plates = platesIn(plan);
    ASSERT_EQ(1u, plates.size()) << p;
    const bool early = p < 0.5f;
    EXPECT_EQ(early ? "take-out:route:44" : "take-in:route:44", plates[0]->graphicsTileLayerId) << p;
    EXPECT_TRUE(inside(plates[0]->rect, early ? outgoing : incoming)) << p;
    // Fades out on the old copy and in on the new one: |1 - 2p|, so the
    // change of copy happens at zero opacity (no snap).
    EXPECT_NEAR(std::abs(1.0 - 2.0 * p), plates[0]->opacity, 1e-5) << p;
  }
  EXPECT_TRUE(platesIn(planAt(0.5f)).empty());
}

TEST(GraphicsTileNames, TakeDipFadesThePlateWithThePictureAndNeverOverTheDipColour) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(plateOnProgram(state));
  const auto outgoing = px(0, 0, 960, 540), incoming = px(960, 540, 960, 540);
  const auto planAt = [&](float p) {
    auto dip = video("take-dip:op", "", {0, 0, 1, 1}, "tiles-background", std::min(1.f, p * 2.f));
    dip.hasFillColor = true; dip.fillColor = "#000000"; dip.participantId.clear(); dip.sourceId.clear();
    const float in = p <= 0.5f ? 0.f : (p - 0.5f) * 2.f;
    std::vector<CompositorRenderPlanLayer> layers{
        ordered(video("take-out:route:44", "44", outgoing), 1),
        ordered(video("take-out:route:45", "45", px(960, 0, 960, 540)), 2),
        ordered(dip, 100000)};
    if (in > 0.f) {
      layers.push_back(ordered(video("take-in:route:45", "45", px(0, 540, 960, 540), "participant-video", in), 200001));
      layers.push_back(ordered(video("take-in:route:44", "44", incoming, "participant-video", in), 200002));
    }
    return programWith(state, std::move(layers));
  };
  // First half: the outgoing picture is covered by the dip; the plate fades with it.
  const auto first = planAt(0.25f);
  auto plates = platesIn(first);
  ASSERT_EQ(1u, plates.size());
  EXPECT_EQ("take-out:route:44", plates[0]->graphicsTileLayerId);
  EXPECT_NEAR(0.5, plates[0]->opacity, 1e-5);
  // The dip colour is opaque: no plate floats over it.
  EXPECT_TRUE(platesIn(planAt(0.5f)).empty());
  // Second half: the plate comes in with the incoming picture.
  const auto second = planAt(0.75f);
  plates = platesIn(second);
  ASSERT_EQ(1u, plates.size());
  EXPECT_EQ("take-in:route:44", plates[0]->graphicsTileLayerId);
  EXPECT_TRUE(inside(plates[0]->rect, incoming));
  EXPECT_NEAR(0.5, plates[0]->opacity, 1e-5);
  // A fill below the tile (a Tiles wall background) never hides it.
  auto background = video("tiles-bg", "", {0, 0, 1, 1}, "tiles-background"); background.hasFillColor = true;
  const auto steady = programWith(state, {ordered(background, 0), ordered(video("tile:44", "44", outgoing), 1),
      ordered(video("tile:45", "45", incoming), 2)});
  plates = platesIn(steady);
  ASSERT_EQ(1u, plates.size());
  EXPECT_NEAR(1.0, plates[0]->opacity, 1e-6);
}

TEST(GraphicsTileNames, TakeWipeTieRidesTheIncomingTileInsideItsReveal) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(plateOnProgram(state));
  const auto outgoing = px(0, 0, 960, 540), incoming = px(960, 540, 960, 540);  // equal areas, both opaque
  auto in = ordered(video("take-in:route:44", "44", incoming), 100002);
  in.hasClipRect = true; in.clipRect = {0.f, 0.f, .3f, 1.f};  // left-to-right reveal at 30 %
  const auto plan = programWith(state, {ordered(video("take-out:route:44", "44", outgoing), 1),
      ordered(video("take-out:route:45", "45", px(960, 0, 960, 540)), 2),
      ordered(video("take-in:route:45", "45", px(0, 540, 960, 540)), 100001), in});
  const auto plates = platesIn(plan);
  ASSERT_EQ(1u, plates.size());
  // The topmost copy on a full tie: the incoming one, wiped in with its tile
  // (it carries the reveal clip), never left over the incoming scene.
  EXPECT_EQ("take-in:route:44", plates[0]->graphicsTileLayerId);
  EXPECT_TRUE(inside(plates[0]->rect, incoming));
  EXPECT_TRUE(plates[0]->hasClipRect);
  EXPECT_NEAR(.3f, plates[0]->clipRect.width, 1e-6);
  EXPECT_NEAR(1.0, plates[0]->opacity, 1e-6);
}

// ---- Task 4: tile presence and fades, graphics-group-trigger, whileUndrawn ----

namespace {
corevideo::modules::ZoomEngineParticipant guestNumber(int id, int64_t generation = 1) {
  auto participant = tileGuest();
  participant.id = id; participant.displayName = "Guest " + std::to_string(id); participant.sourceGeneration = generation;
  return participant;
}
std::vector<corevideo::modules::VideoFrame> framesFor(const std::vector<int>& ids, uint64_t generation = 1) {
  std::vector<corevideo::modules::VideoFrame> frames;
  for (const int id : ids) {
    auto frame = tileFrames().front();
    frame.participantId = std::to_string(id); frame.sourceGeneration = generation;
    frames.push_back(frame);
  }
  return frames;
}
// Routes these people, installs both tile-name templates.
bool peopleReady(GraphicsInstances& state, const std::vector<int>& ids) {
  std::vector<corevideo::modules::ZoomEngineParticipant> roster;
  for (const int id : ids) roster.push_back(guestNumber(id));
  state.observeSources(roster, 7, framesFor(ids));
  return installCompact(state) && installFull(state);
}
Json bindingOf(const GraphicsInstances& state, const std::string& sourceId) {
  for (const auto& source : state.snapshot().get("sources")->asArray())
    if (source.get("identity")->getString("sourceId") == sourceId) return *source.get("identity");
  return Json{};
}
bool createPlate(GraphicsInstances& state, const std::string& id, int person, const std::string& group = "tile-row") {
  auto body = fullPlateBody(bindingOf(state, "zoom:" + std::to_string(person)), "Guest " + std::to_string(person));
  body["slotGroup"] = group;
  return state.apply(requestFor(id, "graphics-instance-create", body));
}
Json groupRequest(const std::string& slotGroup, const std::string& action) {
  static int sequence = 0;
  return Json::Object{{"type", "graphics-group-trigger"}, {"graphics", Json::Object{
      {"schemaVersion", 1}, {"requestId", "group-request-" + std::to_string(++sequence)}, {"clientId", "test-client"},
      {"coreEpoch", "test-core"}, {"slotGroup", slotGroup}, {"action", action}}}};
}
std::vector<std::string> idsOf(const Json* list) {
  std::vector<std::string> out;
  if (list && list->isArray()) for (const auto& item : list->asArray()) out.push_back(item.asString());
  return out;
}
const Json& lastResult(const GraphicsInstances& state) { return *state.snapshot().get("lastResult"); }
CompositorRenderPlan appended(const GraphicsInstances& state, const CompositorRenderPlan& source,
                              const std::vector<corevideo::modules::VideoFrame>& frames = tileFrames()) {
  auto plan = source;
  state.append(plan, false, frames);
  return plan;
}
// Ada (44) beside 45: a multi-up. Without Ada: 45 beside 46. A one-up where Ada is not the main picture (solo names,
// 2026-11-30: a host who fills the frame is a solo shot and gets a plate): Ada's 120 x 160 picture-in-picture over a full-frame
// share, too narrow for the compact plate even shrunk to its 16 px name floor (round 2) ("too-small").
const auto kAdaTile = px(960, 0, 960, 540);
CompositorRenderPlan withAda() { return planOf({video("tile:45", "45", px(0, 0, 960, 540)), video("tile:44", "44", kAdaTile)}); }
// Ada's old spot stays empty (another tile moving in would end her fade).
CompositorRenderPlan withoutAda() { return planOf({video("tile:45", "45", px(0, 0, 960, 540)), video("tile:46", "46", px(0, 540, 960, 540))}); }
CompositorRenderPlan oneUp() { return planOf({video("route:share", "45", {0, 0, 1, 1}, "screen-share"), video("route:44", "44", px(1600, 900, 120, 160))}); }
const Json& tileOfRow(const GraphicsInstances& state, const std::string& id) { return *rowFor(state, id).get("tile"); }
// The compositor's first composition of a plate: its entrance starts.
void composed(GraphicsInstances& state, const std::string& id) {
  ProgramFrame frame;
  frame.frameNumber = 1;
  frame.graphicsFacts.push_back({id, uint64_t(rowFor(state, id).getNumber("programRevision")), "composition-eligible", "", nullptr});
  state.observe(frame);
}
Json::Object renameBody(const GraphicsInstances& state, const std::string& id, const std::string& name) {
  return Json::Object{{"target", "program"}, {"expectedRevision", rev(state, id)}, {"whileUndrawn", true},
                      {"fields", Json::Object{{"name", name}}}};
}
}  // namespace

TEST(GraphicsTileNames, PlateFadesInWhenItsPersonAppearsAndOutWhenTheyLeave) {
  double clock = -5000;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(plateReady(state));
  ASSERT_TRUE(installFull(state));
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-create", fullPlateBody(sourceBinding(state))))) << reason(state);
  state.observeTiles(withoutAda());
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", rev(state, "plate-a")}})));
  prepareAll(state, "plate-a", tileFrames());
  const double programRevision = rowFor(state, "plate-a").getNumber("programRevision");
  ASSERT_GT(programRevision, 0);
  clock = -10;
  state.observeTiles(withoutAda());
  EXPECT_TRUE(platesIn(appended(state, withoutAda())).empty());
  // The group is on air; Ada appears at 0.
  clock = 0;
  state.observeTiles(withAda());
  EXPECT_EQ("shown", tileOfRow(state, "plate-a").getString("state"));
  clock = 100;
  auto plan = appended(state, withAda());
  auto plates = platesIn(plan);
  ASSERT_EQ(1u, plates.size());
  EXPECT_NEAR(0.5, plates[0]->opacity, 1e-5);
  EXPECT_EQ("tile:44", plates[0]->graphicsTileLayerId);
  const auto placed = plates[0]->rect;
  clock = 200;
  plan = appended(state, withAda());
  plates = platesIn(plan);
  ASSERT_EQ(1u, plates.size());
  EXPECT_NEAR(1.0, plates[0]->opacity, 1e-6);
  EXPECT_EQ(programRevision, rowFor(state, "plate-a").getNumber("programRevision"));
  // Ada leaves at 1000: the plate fades out where it was.
  clock = 1000;
  state.observeTiles(withoutAda());
  EXPECT_EQ("not-in-scene", tileOfRow(state, "plate-a").getString("state"));
  EXPECT_TRUE(tileOfRow(state, "plate-a").get("drawn")->asBool());
  clock = 1100;
  plan = appended(state, withoutAda());
  plates = platesIn(plan);
  ASSERT_EQ(1u, plates.size());
  EXPECT_NEAR(0.5, plates[0]->opacity, 1e-5);
  EXPECT_NEAR(placed.x, plates[0]->rect.x, 1e-6);
  EXPECT_NEAR(placed.y, plates[0]->rect.y, 1e-6);
  EXPECT_EQ("test-tile-full", templateOf(*plates[0]));
  EXPECT_TRUE(plates[0]->graphicsTileLayerId.empty());
  EXPECT_EQ(0u, plates[0]->graphicsBoundSourceGeneration);  // drawn unbound: its person's picture has gone
  clock = 1200;
  EXPECT_TRUE(platesIn(appended(state, withoutAda())).empty());
  state.observeTiles(withoutAda());
  EXPECT_FALSE(tileOfRow(state, "plate-a").get("drawn")->asBool());
  // Presence never changes Program content.
  state.observe({});
  EXPECT_EQ(programRevision, rowFor(state, "plate-a").getNumber("programRevision"));
  EXPECT_EQ("on-air", rowFor(state, "plate-a").getString("visibility"));
}

TEST(GraphicsTileNames, ShowWhileTheTileIsPresentPlaysOnlyTheEntrance) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(plateReady(state));
  ASSERT_TRUE(installFull(state));
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-create", fullPlateBody(sourceBinding(state))))) << reason(state);
  state.observeTiles(withAda());
  clock = 5000;
  state.observeTiles(withAda());
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", rev(state, "plate-a")}})));
  prepareAll(state, "plate-a", tileFrames());
  ASSERT_GT(rowFor(state, "plate-a").getNumber("programRevision"), 0);
  // The first drawn frame: no presence fade, only the template's entrance.
  const auto plan = appended(state, withAda());
  const auto plates = platesIn(plan);
  ASSERT_EQ(1u, plates.size());
  EXPECT_NEAR(1.0, plates[0]->opacity, 1e-6);
  EXPECT_TRUE(plates[0]->graphicsAwaitingEntrance);
  EXPECT_NEAR(1.0, GraphicsInstances::tileFadeAlpha(true, -1e18, clock), 1e-12);
  EXPECT_NEAR(0.0, GraphicsInstances::tileFadeAlpha(false, -1e18, clock), 1e-12);
  EXPECT_NEAR(0.25, GraphicsInstances::tileFadeAlpha(true, 1000, 1050), 1e-12);
  EXPECT_NEAR(0.75, GraphicsInstances::tileFadeAlpha(false, 1000, 1050), 1e-12);
}

TEST(GraphicsTileNames, OneUpKeepsTheGroupArmedAndTheNextMultiUpCutShowsIt) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(peopleReady(state, {44, 45}));
  ASSERT_TRUE(createPlate(state, "plate-a", 44)) << reason(state);
  state.observeTiles(oneUp());
  ASSERT_TRUE(state.apply(groupRequest("tile-row", "show"))) << reason(state);
  prepareAll(state, "plate-a", framesFor({44, 45}));
  clock = 1000;
  state.observe({});
  state.observeTiles(oneUp());
  EXPECT_EQ("too-small", tileOfRow(state, "plate-a").getString("state"));
  EXPECT_EQ("", tileOfRow(state, "plate-a").getString("variant"));
  EXPECT_FALSE(tileOfRow(state, "plate-a").get("drawn")->asBool());
  EXPECT_EQ("on-air", rowFor(state, "plate-a").getString("visibility"));
  EXPECT_TRUE(platesIn(appended(state, oneUp(), framesFor({44, 45}))).empty());
  // The next multi-up cut: shown, and it fades in (the entrance already ran).
  clock = 2000;
  state.observeTiles(withAda());
  EXPECT_EQ("shown", tileOfRow(state, "plate-a").getString("state"));
  EXPECT_EQ("full", tileOfRow(state, "plate-a").getString("variant"));
  EXPECT_TRUE(tileOfRow(state, "plate-a").get("drawn")->asBool());
  clock = 2100;
  const auto plan = appended(state, withAda(), framesFor({44, 45}));
  const auto plates = platesIn(plan);
  ASSERT_EQ(1u, plates.size());
  EXPECT_NEAR(0.5, plates[0]->opacity, 1e-5);
}

TEST(GraphicsTileNames, RejoinWithANewGenerationNeverDrawsTheOldPlate) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(plateReady(state));
  ASSERT_TRUE(installFull(state));
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-create", fullPlateBody(sourceBinding(state))))) << reason(state);
  state.observeTiles(withAda());
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", rev(state, "plate-a")}})));
  prepareAll(state, "plate-a", tileFrames());
  clock = 1000;
  state.observeTiles(withAda());
  ASSERT_EQ("shown", tileOfRow(state, "plate-a").getString("state"));
  // Ada rejoins: the same participant id with a new source generation.
  const auto rejoined = framesFor({44}, 2);
  state.observeSources({guestNumber(44, 2)}, 7, rejoined);
  state.observeTiles(withAda());
  EXPECT_EQ("not-bound", tileOfRow(state, "plate-a").getString("state"));
  EXPECT_FALSE(tileOfRow(state, "plate-a").get("drawn")->asBool());
  for (const double at : {1000.0, 1100.0, 1300.0}) {
    clock = at;
    EXPECT_TRUE(platesIn(appended(state, withAda(), rejoined)).empty()) << at;
  }
}

TEST(GraphicsTileNames, GroupTriggerShowsAndHidesEveryMemberAtomically) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(peopleReady(state, {44, 45, 46}));
  const std::vector<std::string> ids{"p44", "p45", "p46"};
  for (size_t i = 0; i < ids.size(); ++i) ASSERT_TRUE(createPlate(state, ids[i], 44 + int(i))) << reason(state);
  ASSERT_TRUE(state.apply(requestFor("other", "graphics-instance-create", solidBody("Other")))) << reason(state);
  const auto frames = framesFor({44, 45, 46});
  const auto threeUp = planOf({video("tile:44", "44", px(0, 0, 960, 540)), video("tile:45", "45", px(960, 0, 960, 540)),
      video("tile:46", "46", px(0, 540, 960, 540))});
  state.observeTiles(threeUp);
  // Not prepared yet: accepted as pending Shows, then presented on readiness.
  ASSERT_TRUE(state.apply(groupRequest("tile-row", "show"))) << reason(state);
  EXPECT_EQ("graphics-group-triggered", reason(state));
  EXPECT_EQ(ids, idsOf(lastResult(state).get("shown")));
  for (const auto& id : ids) prepareAll(state, id, frames);
  for (const auto& id : ids) EXPECT_GT(rowFor(state, id).getNumber("programRevision"), 0) << id;
  for (const auto& id : ids) composed(state, id);
  EXPECT_EQ(0, rowFor(state, "other").getNumber("programRevision"));
  // Hide: every member plays its exit in the same apply.
  ASSERT_TRUE(state.apply(groupRequest("tile-row", "hide"))) << reason(state);
  EXPECT_EQ(ids, idsOf(lastResult(state).get("hidden")));
  for (const auto& id : ids) EXPECT_EQ("exiting", rowFor(state, id).getString("visibility")) << id;
  // The operation record carries the lists too.
  const auto& operations = state.snapshot().get("operations")->asArray();
  EXPECT_EQ(ids, idsOf(operations.back().get("hidden")));
  clock = 1000;
  state.observe({});
  for (const auto& id : ids) EXPECT_EQ(0, rowFor(state, id).getNumber("programRevision")) << id;
  // Prepared drafts: one apply puts all three on Program, and the next append draws three plates.
  ASSERT_TRUE(state.apply(groupRequest("tile-row", "show"))) << reason(state);
  EXPECT_EQ(ids, idsOf(lastResult(state).get("shown")));
  ASSERT_NE(nullptr, lastResult(state).get("refused"));
  EXPECT_TRUE(lastResult(state).get("refused")->asObject().empty());
  for (const auto& id : ids) EXPECT_GT(rowFor(state, id).getNumber("programRevision"), 0) << id;
  EXPECT_EQ(3u, platesIn(appended(state, threeUp, frames)).size());
}

TEST(GraphicsTileNames, GroupTriggerShapes) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(peopleReady(state, {44}));
  ASSERT_TRUE(createPlate(state, "plate-a", 44)) << reason(state);
  EXPECT_FALSE(state.apply(groupRequest("nobody", "show")));
  EXPECT_EQ("graphics-group-empty", reason(state));
  EXPECT_FALSE(state.apply(groupRequest("tile-row", "cue")));
  EXPECT_EQ("invalid-group-trigger", reason(state));
  auto body = groupRequest("tile-row", "show").get("graphics")->asObject();
  body.erase("slotGroup");
  EXPECT_FALSE(state.apply(Json::Object{{"type", "graphics-group-trigger"}, {"graphics", body}}));
  EXPECT_EQ("invalid-group-trigger", reason(state));
  body = groupRequest("tile-row", "show").get("graphics")->asObject(); body["instanceId"] = "plate-a";
  EXPECT_FALSE(state.apply(Json::Object{{"type", "graphics-group-trigger"}, {"graphics", body}}));
  EXPECT_EQ("invalid-group-trigger", reason(state));
  body = groupRequest("tile-row", "show").get("graphics")->asObject(); body["slotGroup"] = "";
  EXPECT_FALSE(state.apply(Json::Object{{"type", "graphics-group-trigger"}, {"graphics", body}}));
  EXPECT_EQ("invalid-group-trigger", reason(state));
  body = groupRequest("tile-row", "show").get("graphics")->asObject(); body["unknown"] = true;
  EXPECT_FALSE(state.apply(Json::Object{{"type", "graphics-group-trigger"}, {"graphics", body}}));
  EXPECT_EQ("unsupported-request-field", reason(state));
  EXPECT_EQ(0, rowFor(state, "plate-a").getNumber("programRevision"));
  EXPECT_FALSE(rowFor(state, "plate-a").get("showPending")->asBool());
}

TEST(GraphicsTileNames, GroupShowReplacesAnotherGroupAndIsSuspendedByALowerThird) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(peopleReady(state, {44, 45}));
  ASSERT_TRUE(state.apply(requestFor("slots", "graphics-slots-configure", {{"replaceTiming", "overlap"}, {"lowerThirdSuspendsTileNames", true}})));
  ASSERT_TRUE(createPlate(state, "a44", 44, "row-a")) << reason(state);
  ASSERT_TRUE(createPlate(state, "b45", 45, "row-b")) << reason(state);
  const auto frames = framesFor({44, 45});
  const auto twoUp = planOf({video("tile:44", "44", px(0, 0, 960, 540)), video("tile:45", "45", px(960, 0, 960, 540))});
  state.observeTiles(twoUp);
  ASSERT_TRUE(state.apply(groupRequest("row-a", "show"))) << reason(state);
  prepareAll(state, "a44", frames);
  composed(state, "a44");
  ASSERT_EQ("tile-names", rowFor(state, "a44").getString("occupiedSlot"));
  // Another group replaces it.
  ASSERT_TRUE(state.apply(groupRequest("row-b", "show"))) << reason(state);
  prepareAll(state, "b45", frames);
  EXPECT_EQ("tile-names", rowFor(state, "b45").getString("occupiedSlot"));
  EXPECT_EQ("b45", rowFor(state, "a44").getString("replacedBy"));
  EXPECT_EQ("exiting", rowFor(state, "a44").getString("visibility"));
  // Prepared, so the next group Show replaces at once and says so on the result.
  clock = 1000;
  state.observe({});
  ASSERT_TRUE(state.apply(groupRequest("row-a", "show"))) << reason(state);
  EXPECT_EQ(std::vector<std::string>{"a44"}, idsOf(lastResult(state).get("shown")));
  EXPECT_EQ(std::vector<std::string>{"b45"}, idsOf(lastResult(state).get("replacedInstanceIds")));
  // A Lower third suspends the group (lowerThirdSuspendsTileNames).
  auto lower = solidBody("Lower");
  lower["slot"] = "lower-third";
  ASSERT_TRUE(state.apply(requestFor("lt", "graphics-instance-create", lower))) << reason(state);
  readyFor(state, "lt", uint64_t(rev(state, "lt")));
  ASSERT_TRUE(state.apply(requestFor("lt", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", rev(state, "lt")}}))) << reason(state);
  EXPECT_EQ(std::vector<std::string>{"lt"}, idsOf(rowFor(state, "a44").get("suspendedBy")));
  clock = 2000;
  state.observe({});
  state.observeTiles(twoUp);
  EXPECT_FALSE(tileOfRow(state, "a44").get("drawn")->asBool());
}

TEST(GraphicsTileNames, WhileUndrawnUpdateIsRefusedOnceThePlateIsDrawn) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(peopleReady(state, {44, 45}));
  ASSERT_TRUE(createPlate(state, "plate-a", 44)) << reason(state);
  const auto frames = framesFor({44, 45});
  state.observeTiles(oneUp());
  ASSERT_TRUE(state.apply(groupRequest("tile-row", "show"))) << reason(state);
  prepareAll(state, "plate-a", frames);
  clock = 1000;
  state.observeTiles(oneUp());
  const double before = rowFor(state, "plate-a").getNumber("programRevision");
  ASSERT_GT(before, 0);
  ASSERT_FALSE(tileOfRow(state, "plate-a").get("drawn")->asBool());
  // Armed: a rename reaches Program directly.
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-update", renameBody(state, "plate-a", "Ada Lovelace")))) << reason(state);
  prepareAll(state, "plate-a", frames);
  const double renamed = rowFor(state, "plate-a").getNumber("programRevision");
  EXPECT_GT(renamed, before);
  EXPECT_EQ("Ada Lovelace", rowFor(state, "plate-a").get("programFields")->getString("name"));
  // Drawn: refused, Program untouched.
  clock = 2000;
  state.observeTiles(withAda());
  ASSERT_TRUE(tileOfRow(state, "plate-a").get("drawn")->asBool());
  EXPECT_FALSE(state.apply(requestFor("plate-a", "graphics-instance-update", renameBody(state, "plate-a", "Grace"))));
  EXPECT_EQ("graphics-plate-drawn", reason(state));
  EXPECT_EQ(renamed, rowFor(state, "plate-a").getNumber("programRevision"));
  // Fading out still counts as drawn; once the fade has ended it is undrawn again.
  clock = 3000;
  state.observeTiles(oneUp());
  clock = 3100;
  EXPECT_FALSE(state.apply(requestFor("plate-a", "graphics-instance-update", renameBody(state, "plate-a", "Grace"))));
  EXPECT_EQ("graphics-plate-drawn", reason(state));
  clock = 3200;
  EXPECT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-update", renameBody(state, "plate-a", "Grace")))) << reason(state);
  // A non-plate refuses whileUndrawn.
  ASSERT_TRUE(state.apply(requestFor("plain", "graphics-instance-create", solidBody("Plain")))) << reason(state);
  EXPECT_FALSE(state.apply(requestFor("plain", "graphics-instance-update", renameBody(state, "plain", "B"))));
  EXPECT_EQ("invalid-tile-binding", reason(state));
}

TEST(GraphicsTileNames, WhileUndrawnRenameThatBecomesDrawnBeforeItIsReadyIsNotAdopted) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(peopleReady(state, {44, 45}));
  ASSERT_TRUE(createPlate(state, "plate-a", 44)) << reason(state);
  const auto frames = framesFor({44, 45});
  state.observeTiles(oneUp());
  ASSERT_TRUE(state.apply(groupRequest("tile-row", "show"))) << reason(state);
  prepareAll(state, "plate-a", frames);
  clock = 1000;
  state.observeTiles(oneUp());
  const double before = rowFor(state, "plate-a").getNumber("programRevision");
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-update", renameBody(state, "plate-a", "Ada Lovelace")))) << reason(state);
  // A multi-up cut draws the plate before the rename is prepared: Program keeps the old name.
  state.observeTiles(withAda());
  prepareAll(state, "plate-a", frames);
  EXPECT_EQ(before, rowFor(state, "plate-a").getNumber("programRevision"));
  EXPECT_EQ("Guest 44", rowFor(state, "plate-a").get("programFields")->getString("name"));
  EXPECT_NE(before, rev(state, "plate-a"));  // the draft carries it, for Update
}

TEST(GraphicsTileNames, WhileUndrawnWithNoProgramKeepsAPendingShowAndAirsTheNewName) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(peopleReady(state, {44, 45}));
  ASSERT_TRUE(createPlate(state, "plate-a", 44)) << reason(state);
  const auto frames = framesFor({44, 45});
  state.observeTiles(withAda());
  ASSERT_TRUE(state.apply(groupRequest("tile-row", "show"))) << reason(state);
  ASSERT_TRUE(rowFor(state, "plate-a").get("showPending")->asBool());
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-update", renameBody(state, "plate-a", "Ada Lovelace")))) << reason(state);
  EXPECT_TRUE(rowFor(state, "plate-a").get("showPending")->asBool());
  prepareAll(state, "plate-a", frames);
  EXPECT_EQ(rev(state, "plate-a"), rowFor(state, "plate-a").getNumber("programRevision"));
  EXPECT_EQ("Ada Lovelace", rowFor(state, "plate-a").get("programFields")->getString("name"));
}

TEST(GraphicsTileNames, WhileUndrawnDuringASlotWaitAirsTheNewName) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(peopleReady(state, {44, 45}));
  ASSERT_TRUE(state.apply(requestFor("slots", "graphics-slots-configure", {{"replaceTiming", "wait"}, {"lowerThirdSuspendsTileNames", true}})));
  ASSERT_TRUE(createPlate(state, "a44", 44, "row-a")) << reason(state);
  ASSERT_TRUE(createPlate(state, "b45", 45, "row-b")) << reason(state);
  const auto frames = framesFor({44, 45});
  const auto twoUp = planOf({video("tile:44", "44", px(0, 0, 960, 540)), video("tile:45", "45", px(960, 0, 960, 540))});
  state.observeTiles(twoUp);
  ASSERT_TRUE(state.apply(groupRequest("row-a", "show"))) << reason(state);
  prepareAll(state, "a44", frames);
  composed(state, "a44");
  clock = 1000;
  state.observe({});
  ASSERT_TRUE(state.apply(groupRequest("row-b", "show"))) << reason(state);
  prepareAll(state, "b45", frames);
  ASSERT_EQ("a44", rowFor(state, "b45").getString("slotWaitFor"));
  ASSERT_EQ(0, rowFor(state, "b45").getNumber("programRevision"));
  // Renamed while it waits: the wait airs the new name, never the old one.
  ASSERT_TRUE(state.apply(requestFor("b45", "graphics-instance-update", renameBody(state, "b45", "Grace Hopper")))) << reason(state);
  prepareAll(state, "b45", frames);
  clock = 2000;
  state.observe({});
  EXPECT_EQ(rev(state, "b45"), rowFor(state, "b45").getNumber("programRevision"));
  EXPECT_EQ("Grace Hopper", rowFor(state, "b45").get("programFields")->getString("name"));
}

TEST(GraphicsTileNames, TileStateIsPublishedOnChangeOnly) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(plateReady(state));
  ASSERT_TRUE(installFull(state));
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-create", fullPlateBody(sourceBinding(state))))) << reason(state);
  state.observeTiles(withAda());
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", rev(state, "plate-a")}})));
  prepareAll(state, "plate-a", tileFrames());
  clock = 1000;
  state.observe({});
  state.observeTiles(withAda());
  ASSERT_EQ("shown", tileOfRow(state, "plate-a").getString("state"));
  const auto published = state.snapshot().stringify();
  for (int call = 0; call < 10; ++call) {
    clock += 16;
    state.observeTiles(withAda());
  }
  EXPECT_EQ(published, state.snapshot().stringify());
  state.observeTiles(withoutAda());
  EXPECT_NE(published, state.snapshot().stringify());
}

// ---- Task 4 fix round 1: names leave with the picture on a scene change ----
// Owner ruling (review round 1): on any Program scene change a plate leaves
// with its picture (a cut removes it on the cut frame; a mix or dip carries it
// at its tile's opacity and it never comes back at the end). The 200 ms fade
// is only for joins and leaves within one scene: drawn while the tile is
// absent, from its last drawn opacity, at its last rect inside its old tile's
// clip, and ended at once if another tile moves into that rect.

namespace {
// Ada on Program, present and settled, in scene "a".
struct PlateRig {
  double clock = 0;
  GraphicsInstances state{"test-core", [this] { return clock; }};
  std::vector<corevideo::modules::VideoFrame> frames = framesFor({44, 45, 46});
  bool start(const CompositorRenderPlan& plan) {
    std::vector<corevideo::modules::ZoomEngineParticipant> roster{guestNumber(44), guestNumber(45), guestNumber(46)};
    state.observeSources(roster, 7, frames);
    if (!installCompact(state) || !installFull(state)) return false;
    state.observeProgramScene("a", true);
    if (!createPlate(state, "plate-a", 44)) return false;
    state.observeTiles(plan);
    if (!state.apply(requestFor("plate-a", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", rev(state, "plate-a")}}))) return false;
    prepareAll(state, "plate-a", frames);
    composed(state, "plate-a");
    clock += 1000;
    state.observe({});
    state.observeTiles(plan);
    return rowFor(state, "plate-a").getNumber("programRevision") > 0 && tileOfRow(state, "plate-a").getString("state") == "shown";
  }
  // One Program tick in MediaCore's order; returns the drawn plate layer (empty layerId when none).
  CompositorRenderPlanLayer tick(const CompositorRenderPlan& source, const std::vector<corevideo::modules::VideoFrame>* with = nullptr) {
    clock += 16;
    auto plan = source;
    state.append(plan, false, with ? *with : frames);
    CompositorRenderPlanLayer drawn;
    for (const auto& layer : plan.layers) if (layer.layerId == "graphics:plate-a") drawn = layer;
    state.observeTiles(plan, with ? with : &frames);
    state.observe({});
    return drawn;
  }
};
bool drawnPlate(const CompositorRenderPlanLayer& layer) { return !layer.layerId.empty(); }
// Ada in the 2-up of scene "a"; scene "b" is a one-up of 45 with no Ada.
CompositorRenderPlan sceneA() { return planOf({ordered(video("route:45", "45", px(0, 0, 960, 540)), 1), ordered(video("route:44", "44", kAdaTile), 2)}); }
CompositorRenderPlan sceneB() { return planOf({ordered(video("route:45", "45", {0, 0, 1, 1}), 1)}); }
CompositorRenderPlan mixAt(float p) {
  return planOf({ordered(video("take-out:route:45", "45", px(0, 0, 960, 540), "participant-video", 1.f - p), 1),
      ordered(video("take-out:route:44", "44", kAdaTile, "participant-video", 1.f - p), 2),
      ordered(video("take-in:route:45", "45", {0, 0, 1, 1}, "participant-video", p), 100001)});
}
CompositorRenderPlan dipAt(float p) {
  auto dip = video("take-dip:op", "", {0, 0, 1, 1}, "tiles-background", std::min(1.f, p * 2.f));
  dip.hasFillColor = true; dip.fillColor = "#000000"; dip.participantId.clear(); dip.sourceId.clear();
  std::vector<CompositorRenderPlanLayer> layers{ordered(video("take-out:route:45", "45", px(0, 0, 960, 540)), 1),
      ordered(video("take-out:route:44", "44", kAdaTile), 2), ordered(dip, 100000)};
  if (p > 0.5f) layers.push_back(ordered(video("take-in:route:45", "45", {0, 0, 1, 1}, "participant-video", (p - 0.5f) * 2.f), 200001));
  return planOf(std::move(layers));
}
}  // namespace

TEST(GraphicsTileNames, MixTakeIntoASceneWithoutThePersonNeverFlashesThePlate) {
  PlateRig rig;
  ASSERT_TRUE(rig.start(sceneA()));
  rig.state.observeProgramScene("b", true);  // the Take's scene load: a cut
  double last = 1.0;
  for (const float p : {0.1f, 0.3f, 0.5f, 0.7f, 0.9f, 0.97f}) {
    const auto plate = rig.tick(mixAt(p));
    ASSERT_TRUE(drawnPlate(plate)) << p;  // the plate rides its tile through the mix
    EXPECT_NEAR(1.0 - p, plate.opacity, 1e-4) << p;
    last = plate.opacity;
  }
  // The mix is over: Ada is not in scene b. The plate never comes back.
  for (int frame = 0; frame < 20; ++frame) {
    const auto plate = rig.tick(sceneB());
    if (drawnPlate(plate)) EXPECT_LE(plate.opacity, last + 1e-6) << "frame " << frame << " after the mix";
  }
  EXPECT_FALSE(tileOfRow(rig.state, "plate-a").get("drawn")->asBool());
}

TEST(GraphicsTileNames, DipTakeIntoASceneWithoutThePersonNeverDrawsOverTheDipColour) {
  PlateRig rig;
  ASSERT_TRUE(rig.start(sceneA()));
  rig.state.observeProgramScene("b", true);
  EXPECT_TRUE(drawnPlate(rig.tick(dipAt(0.25f))));
  for (const float p : {0.5f, 0.6f, 0.8f, 0.95f}) EXPECT_FALSE(drawnPlate(rig.tick(dipAt(p)))) << p;
  for (int frame = 0; frame < 20; ++frame) EXPECT_FALSE(drawnPlate(rig.tick(sceneB()))) << "frame " << frame << " after the dip";
}

TEST(GraphicsTileNames, HardCutRemovesThePlateOnTheCutFrameAndBringsItWithThePicture) {
  PlateRig rig;
  ASSERT_TRUE(rig.start(sceneA()));
  // A cut to a multi-up without Ada: her spot is empty, yet nothing lingers there.
  const auto withoutHer = planOf({video("route:45", "45", px(0, 0, 960, 540)), video("route:46", "46", px(0, 540, 960, 540))});
  rig.state.observeProgramScene("b", true);
  for (int frame = 0; frame < 15; ++frame) EXPECT_FALSE(drawnPlate(rig.tick(withoutHer))) << "frame " << frame << " after the cut";
  EXPECT_FALSE(tileOfRow(rig.state, "plate-a").get("drawn")->asBool());
  // A cut back: the plate arrives with her picture, at full opacity on the cut frame.
  rig.state.observeProgramScene("a", true);
  const auto plate = rig.tick(sceneA());
  ASSERT_TRUE(drawnPlate(plate));
  EXPECT_NEAR(1.0, plate.opacity, 1e-6);
}

TEST(GraphicsTileNames, StalledCameraNeverDrawsThePlateUnbound) {
  PlateRig rig;
  ASSERT_TRUE(rig.start(withAda()));
  // Ada's tile stays in the plan, but her camera delivers nothing.
  const auto stalled = framesFor({45, 46});
  for (int frame = 0; frame < 30; ++frame) EXPECT_FALSE(drawnPlate(rig.tick(withAda(), &stalled))) << frame;
  // Honest tally: a hidden plate is published undrawn (and so takes renames).
  EXPECT_FALSE(tileOfRow(rig.state, "plate-a").get("drawn")->asBool());
  // Her frames come back: the plate follows the tile again, bound.
  const auto plate = rig.tick(withAda());
  ASSERT_TRUE(drawnPlate(plate));
  EXPECT_EQ(1u, plate.graphicsBoundSourceGeneration);
}

TEST(GraphicsTileNames, LeaveWithinASceneFadesFromItsLastOpacityInsideItsOldTile) {
  PlateRig rig;
  auto dimmed = withAda();
  for (auto& layer : dimmed.layers) if (layer.participantId == "44") {
    layer.opacity = 0.6f;  // a wall member at 60 %
    layer.hasClipRect = true; layer.clipRect = px(960, 0, 900, 500);
  }
  ASSERT_TRUE(rig.start(dimmed));
  auto plate = rig.tick(dimmed);
  ASSERT_TRUE(drawnPlate(plate));
  EXPECT_NEAR(0.6, plate.opacity, 1e-5);
  const auto placed = plate.rect;
  // Ada leaves the wall (no scene change); her spot stays empty.
  const auto left = planOf({video("tile:45", "45", px(0, 0, 960, 540)), video("tile:46", "46", px(0, 540, 960, 540))});
  plate = rig.tick(left);  // the leave frame: from where it was, at its last opacity
  ASSERT_TRUE(drawnPlate(plate));
  EXPECT_NEAR(0.6, plate.opacity, 0.06);
  const double leftAt = rig.clock;
  rig.clock = leftAt + 100 - 16;
  plate = rig.tick(left);
  ASSERT_TRUE(drawnPlate(plate));
  EXPECT_NEAR(0.3, plate.opacity, 1e-3);
  EXPECT_NEAR(placed.x, plate.rect.x, 1e-6);
  EXPECT_EQ(0u, plate.graphicsBoundSourceGeneration);
  ASSERT_TRUE(plate.hasClipRect);  // her old tile's clip (inside her old tile)
  const auto clip = px(960, 0, 900, 500);
  EXPECT_NEAR(clip.x, plate.clipRect.x, 1e-6);
  EXPECT_NEAR(clip.width, plate.clipRect.width, 1e-6);
  EXPECT_NEAR(clip.height, plate.clipRect.height, 1e-6);
  rig.clock = leftAt + 200 - 16;
  EXPECT_FALSE(drawnPlate(rig.tick(left)));
}

TEST(GraphicsTileNames, AnotherTileMovingIntoTheVacatedRectEndsTheFade) {
  PlateRig rig;
  ASSERT_TRUE(rig.start(withAda()));
  const auto left = planOf({video("tile:45", "45", px(0, 0, 960, 540)), video("tile:46", "46", px(0, 540, 960, 540))});
  EXPECT_TRUE(drawnPlate(rig.tick(left)));  // the leave frame
  EXPECT_TRUE(drawnPlate(rig.tick(left)));  // fading
  // The wall reflows: 46 slides over Ada's old rect. The fade ends at once.
  const auto reflowed = planOf({video("tile:45", "45", px(0, 0, 960, 540)), video("tile:46", "46", px(700, 0, 960, 540))});
  for (int frame = 0; frame < 15; ++frame) EXPECT_FALSE(drawnPlate(rig.tick(reflowed))) << frame;
  EXPECT_FALSE(tileOfRow(rig.state, "plate-a").get("drawn")->asBool());
}

TEST(GraphicsTileNames, LeavingAfterACameraStallNeverFlashesThePlate) {
  PlateRig rig;
  ASSERT_TRUE(rig.start(withAda()));
  const auto stalled = framesFor({45, 46});
  for (int frame = 0; frame < 5; ++frame) EXPECT_FALSE(drawnPlate(rig.tick(withAda(), &stalled))) << frame;
  // Her tile then leaves the wall (no scene change), still without frames: nothing to fade.
  const auto left = planOf({video("tile:45", "45", px(0, 0, 960, 540)), video("tile:46", "46", px(0, 540, 960, 540))});
  for (int frame = 0; frame < 15; ++frame) EXPECT_FALSE(drawnPlate(rig.tick(left, &stalled))) << "frame " << frame << " after the leave";
  EXPECT_FALSE(tileOfRow(rig.state, "plate-a").get("drawn")->asBool());
}

TEST(GraphicsTileNames, GroupShowLeavesExcludedMembersAloneEvenWhileTheyExit) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(peopleReady(state, {41, 42}));
  ASSERT_TRUE(createPlate(state, "a41", 41, "tile-row")) << reason(state);
  ASSERT_TRUE(createPlate(state, "b42", 42, "tile-row")) << reason(state);
  const auto frames = framesFor({41, 42});
  const auto twoUp = planOf({video("tile:41", "41", px(0, 0, 960, 540)), video("tile:42", "42", px(960, 0, 960, 540))});
  state.observeTiles(twoUp);
  ASSERT_TRUE(state.apply(groupRequest("tile-row", "show"))) << reason(state);
  for (const auto& id : {"a41", "b42"}) prepareAll(state, id, frames);
  for (const auto& id : {"a41", "b42"}) composed(state, id);
  // b42 starts its exit on its own hide; a group Show during the exit excludes it.
  ASSERT_TRUE(state.apply(requestFor("b42", "graphics-instance-trigger", {{"expectedRevision", rowFor(state, "b42").getNumber("revision")}, {"action", "hide"}}))) << reason(state);
  ASSERT_EQ("exiting", rowFor(state, "b42").getString("visibility"));
  auto body = groupRequest("tile-row", "show").get("graphics")->asObject();
  body["excludeIds"] = Json::Array{"b42"};
  ASSERT_TRUE(state.apply(Json::Object{{"type", "graphics-group-trigger"}, {"graphics", body}})) << reason(state);
  EXPECT_EQ((std::vector<std::string>{"a41"}), idsOf(lastResult(state).get("shown")));
  EXPECT_EQ("exiting", rowFor(state, "b42").getString("visibility"));
  // Bad lists are refused whole.
  for (const Json& bad : {Json(Json::Array{"b42", "b42"}), Json(Json::Array{"bad id"}), Json(Json::Array{1}), Json("b42")}) {
    body = groupRequest("tile-row", "show").get("graphics")->asObject(); body["excludeIds"] = bad;
    EXPECT_FALSE(state.apply(Json::Object{{"type", "graphics-group-trigger"}, {"graphics", body}}));
    EXPECT_EQ("invalid-group-trigger", reason(state));
  }
  Json::Array thirtyThree;
  for (int i = 0; i < 33; ++i) thirtyThree.push_back("x" + std::to_string(i));
  body = groupRequest("tile-row", "show").get("graphics")->asObject(); body["excludeIds"] = thirtyThree;
  EXPECT_FALSE(state.apply(Json::Object{{"type", "graphics-group-trigger"}, {"graphics", body}}));
  EXPECT_EQ("invalid-group-trigger", reason(state));
}

// ---- P4 final review I2: a direct cut into a tied scene ----

// A tied Tile names row keeps its plates pre-created and hidden whatever Program
// and Preview show (the shell's ruling). The core enters tied graphics only at a
// cut and only if they exist, so a cut that never passed Preview (Magic Scene,
// OHG, multiview solo, scene.*, a quick Take) must find the plates and enter them.
TEST(GraphicsTileNames, DirectCutIntoATiedSceneEntersPlatesThatWerePreCreatedHidden) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(peopleReady(state, {44, 45}));
  for (const auto& [id, person] : std::vector<std::pair<std::string, int>>{{"a44", 44}, {"b45", 45}}) {
    auto body = fullPlateBody(bindingOf(state, "zoom:" + std::to_string(person)), "Guest " + std::to_string(person));
    body["scope"] = "scene"; body["sceneIds"] = Json::Array{"interview"}; body["followScene"] = true;
    ASSERT_TRUE(state.apply(requestFor(id, "graphics-instance-create", body))) << reason(state);
  }
  state.observeProgramScene("opening", true);  // the first scene load is not a cut
  EXPECT_EQ("hidden", rowFor(state, "a44").getString("visibility"));
  EXPECT_EQ("hidden", rowFor(state, "b45").getString("visibility"));
  // Straight to Program: no Preview observation of "interview" ever happened.
  state.observeProgramScene("interview", true);
  const auto* cut = state.snapshot().get("sceneTies")->get("lastCut");
  ASSERT_TRUE(cut && cut->isObject());
  EXPECT_EQ((std::vector<std::string>{"a44", "b45"}), idsOf(cut->get("entered")));
  const auto frames = framesFor({44, 45});
  for (const auto& id : {"a44", "b45"}) prepareAll(state, id, frames);
  for (const auto& id : {"a44", "b45"}) composed(state, id);
  state.observeTiles(withAda());
  for (const auto& id : {"a44", "b45"}) {
    EXPECT_NE("hidden", rowFor(state, id).getString("visibility")) << id;
    EXPECT_EQ(rowFor(state, id).getNumber("revision"), rowFor(state, id).getNumber("programRevision")) << id;
    EXPECT_TRUE(tileOfRow(state, id).get("drawn")->asBool()) << id;
  }
  clock = 1000;
  EXPECT_EQ(2u, platesIn(appended(state, withAda(), frames)).size());
}

// ---- W6 Task 6.2 fix round 1: an operator Hide holds the whole group ----

// "Hidden until the next cut": the operator hid an "All except" Tile names group
// (every scene is in its set), then the shell created a plate in that group (a
// person shown again, or a plate re-created on its other look). The new plate
// never saw the Hide, so the next cut entered it, and the shell then treated the
// group as up and showed every other plate as a joiner: names back on Program
// with no Show. The hold belongs to the group: a member created after the Hide
// stays down through cuts between its scenes, and a Show still brings it up.
TEST(GraphicsTileNames, AGroupHideHoldsAPlateCreatedAfterItThroughLaterCuts) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(peopleReady(state, {44, 45, 46}));
  const auto follow = [&](const std::string& id, int person) {
    auto body = fullPlateBody(bindingOf(state, "zoom:" + std::to_string(person)), "Guest " + std::to_string(person));
    body["followScene"] = true; body["exceptSceneIds"] = Json::Array{};
    return state.apply(requestFor(id, "graphics-instance-create", body));
  };
  ASSERT_TRUE(follow("a44", 44)) << reason(state);
  ASSERT_TRUE(follow("b45", 45)) << reason(state);
  state.observeProgramScene("opening", true);
  state.observeProgramScene("interview", true);
  const auto frames = framesFor({44, 45, 46});
  for (const auto& id : {"a44", "b45"}) prepareAll(state, id, frames);
  for (const auto& id : {"a44", "b45"}) composed(state, id);
  ASSERT_NE("hidden", rowFor(state, "a44").getString("visibility"));
  // The operator's Hide of the group, inside its scenes: both held down.
  ASSERT_TRUE(state.apply(groupRequest("tile-row", "hide"))) << reason(state);
  clock = 2000; state.observeTiles(withAda());
  for (const auto& id : {"a44", "b45"}) ASSERT_EQ("hidden-until-entry", rowFor(state, id).getString("tieHold")) << id;
  // A plate created in the group after the Hide (the shell's sync), prepared.
  ASSERT_TRUE(follow("c46", 46)) << reason(state);
  prepareAll(state, "c46", frames);
  // Cuts between its scenes: nothing enters, the new plate included.
  for (const auto* scene : {"panel", "custom-wall"}) {
    state.observeProgramScene(scene, true);
    const auto* cut = state.snapshot().get("sceneTies")->get("lastCut");
    ASSERT_TRUE(cut && cut->isObject());
    EXPECT_EQ(std::vector<std::string>{}, idsOf(cut->get("entered"))) << scene;
    EXPECT_EQ((std::vector<std::string>{"a44", "b45", "c46"}), idsOf(cut->get("heldDown"))) << scene;
    for (const auto& id : {"a44", "b45", "c46"}) {
      EXPECT_NE("entering", rowFor(state, id).getString("visibility")) << scene << " " << id;
      EXPECT_NE("on-air", rowFor(state, id).getString("visibility")) << scene << " " << id;
      EXPECT_EQ("hidden-until-entry", rowFor(state, id).getString("tieHold")) << scene << " " << id;
    }
  }
  // The operator's Show brings the whole group up and ends the hold.
  ASSERT_TRUE(state.apply(groupRequest("tile-row", "show"))) << reason(state);
  for (const auto& id : {"a44", "b45", "c46"}) EXPECT_EQ("", rowFor(state, id).getString("tieHold")) << id;
}

// ---- W6 Task 6.2 fix round 2: the group hold is group state, never derived from surviving members ----

namespace {
// A follow-scene ("All except") plate of the tile-row group; `except` lists scenes the row does not follow.
bool followPlate(GraphicsInstances& state, const std::string& id, int person, const Json::Array& except = {}) {
  auto body = fullPlateBody(bindingOf(state, "zoom:" + std::to_string(person)), "Guest " + std::to_string(person));
  body["followScene"] = true; body["exceptSceneIds"] = except;
  return state.apply(requestFor(id, "graphics-instance-create", body));
}
bool removePlate(GraphicsInstances& state, const std::string& id) {
  return state.apply(requestFor(id, "graphics-instance-remove", {{"expectedRevision", rowFor(state, id).getNumber("revision")}}));
}
const Json& lastCutOf(const GraphicsInstances& state) { return *state.snapshot().get("sceneTies")->get("lastCut"); }
std::vector<std::string> groupHoldsOf(const GraphicsInstances& state) { return idsOf(state.snapshot().get("sceneTies")->get("groupHolds")); }
// Two follow plates entered on "interview", then the operator's group Hide; the exit is finished (the plates can be removed).
// Returns "" when set up, else what failed.
std::string hiddenTwoUp(GraphicsInstances& state, double& clock, const std::vector<corevideo::modules::VideoFrame>& frames, const Json::Array& except = {}) {
  if (!followPlate(state, "a44", 44, except) || !followPlate(state, "b45", 45, except)) return "create: " + reason(state);
  state.observeProgramScene("opening", true);
  state.observeProgramScene("interview", true);
  for (const auto& id : {"a44", "b45"}) prepareAll(state, id, frames);
  for (const auto& id : {"a44", "b45"}) composed(state, id);
  if (rowFor(state, "a44").getString("visibility") == "hidden") return "the plates did not enter at the cut";
  if (!state.apply(groupRequest("tile-row", "hide"))) return "group hide: " + reason(state);
  clock += 5000; appended(state, withAda(), frames);
  if (groupHoldsOf(state) != std::vector<std::string>{"tile-row"}) return "the group Hide set no group hold";
  return "";
}
}  // namespace

// Review C1: Save to Tile names while hidden (or a title change for everyone) makes the shell remove and re-create EVERY
// plate. No member that saw the Hide survives, and the hold must still keep the next cuts from putting names on Program.
TEST(GraphicsTileNames, AGroupHideSurvivesEveryPlateBeingReplacedBeforeTheNextCut) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(peopleReady(state, {44, 45}));
  const auto frames = framesFor({44, 45});
  ASSERT_EQ(std::string(), hiddenTwoUp(state, clock, frames));
  for (const auto& id : {"a44", "b45"}) ASSERT_TRUE(removePlate(state, id)) << id << " " << reason(state);
  ASSERT_TRUE(followPlate(state, "a44-v2", 44)) << reason(state);
  ASSERT_TRUE(followPlate(state, "b45-v2", 45)) << reason(state);
  for (const auto& id : {"a44-v2", "b45-v2"}) prepareAll(state, id, frames);
  for (const auto* scene : {"panel", "custom-wall"}) {
    state.observeProgramScene(scene, true);
    EXPECT_EQ(std::vector<std::string>{}, idsOf(lastCutOf(state).get("entered"))) << scene;
    EXPECT_EQ((std::vector<std::string>{"a44-v2", "b45-v2"}), idsOf(lastCutOf(state).get("heldDown"))) << scene;
    for (const auto& id : {"a44-v2", "b45-v2"}) EXPECT_EQ("hidden-until-entry", rowFor(state, id).getString("tieHold")) << scene << " " << id;
  }
  EXPECT_EQ(std::vector<std::string>{"tile-row"}, groupHoldsOf(state));
}

// The group Show ends the hold: a plate created after it enters at the next cut, and nothing is held down.
TEST(GraphicsTileNames, AGroupShowEndsTheGroupHoldSoTheNextCutEnters) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(peopleReady(state, {44, 45, 46}));
  const auto frames = framesFor({44, 45, 46});
  ASSERT_EQ(std::string(), hiddenTwoUp(state, clock, frames));
  ASSERT_TRUE(state.apply(groupRequest("tile-row", "show"))) << reason(state);
  EXPECT_EQ(std::vector<std::string>{}, groupHoldsOf(state));
  ASSERT_TRUE(followPlate(state, "c46", 46)) << reason(state);
  prepareAll(state, "c46", frames);
  state.observeProgramScene("panel", true);
  EXPECT_EQ(std::vector<std::string>{"c46"}, idsOf(lastCutOf(state).get("entered")));
  EXPECT_EQ(std::vector<std::string>{}, idsOf(lastCutOf(state).get("heldDown")));
  for (const auto& id : {"a44", "b45", "c46"}) EXPECT_EQ("", rowFor(state, id).getString("tieHold")) << id;
}

// Program leaving the row's scenes ends the hold (review M6): re-entering the set enters every plate, the ones created
// after the Hide included.
TEST(GraphicsTileNames, LeavingTheRowsScenesEndsTheGroupHoldAndReEntryEntersEveryPlate) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(peopleReady(state, {44, 45}));
  const auto frames = framesFor({44, 45});
  ASSERT_EQ(std::string(), hiddenTwoUp(state, clock, frames, Json::Array{"closing"}));
  for (const auto& id : {"a44", "b45"}) ASSERT_TRUE(removePlate(state, id)) << id << " " << reason(state);
  ASSERT_TRUE(followPlate(state, "a44-v2", 44, Json::Array{"closing"})) << reason(state);
  ASSERT_TRUE(followPlate(state, "b45-v2", 45, Json::Array{"closing"})) << reason(state);
  for (const auto& id : {"a44-v2", "b45-v2"}) prepareAll(state, id, frames);
  state.observeProgramScene("closing", true);  // out of the set
  EXPECT_EQ(std::vector<std::string>{}, groupHoldsOf(state));
  state.observeProgramScene("panel", true);  // back in
  EXPECT_EQ((std::vector<std::string>{"a44-v2", "b45-v2"}), idsOf(lastCutOf(state).get("entered")));
  EXPECT_EQ(std::vector<std::string>{}, idsOf(lastCutOf(state).get("heldDown")));
}

// A respawned core starts without the hold; the shell re-asserts it with action "hold", which needs no member (the
// plates are re-created after it) and refuses excludeIds. Plates created after it stay down at the next cut.
TEST(GraphicsTileNames, AGroupHoldReassertedOnAFreshCoreHoldsPlatesCreatedAfterIt) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(peopleReady(state, {44}));
  auto held = groupRequest("tile-row", "hold");
  auto withExclude = held.get("graphics")->asObject(); withExclude["excludeIds"] = Json::Array{"a44"};
  EXPECT_FALSE(state.apply(Json::Object{{"type", "graphics-group-trigger"}, {"graphics", withExclude}}));
  EXPECT_EQ("invalid-group-trigger", reason(state));
  ASSERT_TRUE(state.apply(groupRequest("tile-row", "hold"))) << reason(state);
  EXPECT_EQ(std::vector<std::string>{"tile-row"}, groupHoldsOf(state));
  ASSERT_TRUE(followPlate(state, "a44", 44)) << reason(state);
  prepareAll(state, "a44", framesFor({44}));
  state.observeProgramScene("opening", true);
  state.observeProgramScene("interview", true);
  EXPECT_EQ(std::vector<std::string>{}, idsOf(lastCutOf(state).get("entered")));
  EXPECT_EQ(std::vector<std::string>{"a44"}, idsOf(lastCutOf(state).get("heldDown")));
}

// ---- W6 Task 6.2 fix round 3 ----

// Review M8: a raw "hold" obeys the Hide's in-scenes rule. Outside the row's scenes it is refused; inside it holds.
TEST(GraphicsTileNames, AGroupHoldOutsideTheRowsScenesIsRefused) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(peopleReady(state, {44}));
  ASSERT_TRUE(followPlate(state, "a44", 44, Json::Array{"closing"})) << reason(state);
  state.observeProgramScene("closing", true);
  EXPECT_FALSE(state.apply(groupRequest("tile-row", "hold")));
  EXPECT_EQ("graphics-hold-outside-scenes", reason(state));
  EXPECT_EQ(std::vector<std::string>{}, groupHoldsOf(state));
  state.observeProgramScene("interview", true);
  ASSERT_TRUE(state.apply(groupRequest("tile-row", "hold"))) << reason(state);
  EXPECT_EQ(std::vector<std::string>{"tile-row"}, groupHoldsOf(state));
}

// Review M9: a full hold table refuses loudly and never evicts a hold.
TEST(GraphicsTileNames, AFullGroupHoldTableRefusesInsteadOfEvicting) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  for (int i = 0; i < 64; ++i) ASSERT_TRUE(state.apply(groupRequest("row-" + std::to_string(100 + i), "hold"))) << i << " " << reason(state);
  EXPECT_FALSE(state.apply(groupRequest("row-extra", "hold")));
  EXPECT_EQ("graphics-group-holds-full", reason(state));
  const auto holds = groupHoldsOf(state);
  EXPECT_EQ(64u, holds.size());
  EXPECT_EQ("row-100", holds.front());  // nothing was evicted
  EXPECT_TRUE(state.apply(groupRequest("row-100", "hold"))) << reason(state);  // an existing hold is still accepted
}

// Review M9: a cut out of the row's scenes clears the hold even while the group has no plates (the re-pin window), so the
// plates created after it enter at the next cut into the set.
TEST(GraphicsTileNames, ACutOutOfTheScenesClearsTheHoldWhileTheGroupHasNoPlates) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(peopleReady(state, {44, 45}));
  const auto frames = framesFor({44, 45});
  ASSERT_EQ(std::string(), hiddenTwoUp(state, clock, frames, Json::Array{"closing"}));
  for (const auto& id : {"a44", "b45"}) ASSERT_TRUE(removePlate(state, id)) << id << " " << reason(state);
  state.observeProgramScene("closing", true);  // no plate exists at this cut
  EXPECT_EQ(std::vector<std::string>{}, groupHoldsOf(state));
  ASSERT_TRUE(followPlate(state, "a44-v2", 44, Json::Array{"closing"})) << reason(state);
  prepareAll(state, "a44-v2", frames);
  state.observeProgramScene("panel", true);
  EXPECT_EQ(std::vector<std::string>{"a44-v2"}, idsOf(lastCutOf(state).get("entered")));
}

// Review M10: the operator's Hide of a group with no plates still holds it, so plates created later stay down until Show.
TEST(GraphicsTileNames, AGroupHideWithNoPlatesStillHoldsLaterPlates) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(peopleReady(state, {44}));
  state.observeProgramScene("opening", true);
  state.observeProgramScene("interview", true);
  ASSERT_TRUE(state.apply(groupRequest("tile-row", "hide"))) << reason(state);
  EXPECT_EQ("graphics-group-held", reason(state));
  EXPECT_EQ(std::vector<std::string>{"tile-row"}, groupHoldsOf(state));
  ASSERT_TRUE(followPlate(state, "a44", 44)) << reason(state);
  prepareAll(state, "a44", framesFor({44}));
  state.observeProgramScene("panel", true);
  EXPECT_EQ(std::vector<std::string>{}, idsOf(lastCutOf(state).get("entered")));
  EXPECT_EQ(std::vector<std::string>{"a44"}, idsOf(lastCutOf(state).get("heldDown")));
  ASSERT_TRUE(state.apply(groupRequest("tile-row", "show"))) << reason(state);
  EXPECT_EQ(std::vector<std::string>{}, groupHoldsOf(state));
}

// Fix round 4 (review M11): a hold set while the row's scenes were unknown (a respawned core's "hold" before any scene) is
// ended by the first cut that enters the row's scenes from outside them: the plates enter and the hold is gone.
TEST(GraphicsTileNames, AHoldSetBeforeAnySceneEndsWhenACutEntersTheRowsScenes) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(peopleReady(state, {44}));
  ASSERT_TRUE(state.apply(groupRequest("tile-row", "hold"))) << reason(state);  // no scene loaded yet
  ASSERT_TRUE(followPlate(state, "a44", 44, Json::Array{"closing"})) << reason(state);
  prepareAll(state, "a44", framesFor({44}));
  state.observeProgramScene("closing", true);  // the first scene: outside the row's scenes, not a cut
  EXPECT_EQ(std::vector<std::string>{"tile-row"}, groupHoldsOf(state));
  state.observeProgramScene("interview", true);  // a cut into the scenes from outside them
  EXPECT_EQ(std::vector<std::string>{"a44"}, idsOf(lastCutOf(state).get("entered")));
  EXPECT_EQ(std::vector<std::string>{}, groupHoldsOf(state));
  EXPECT_EQ("", rowFor(state, "a44").getString("tieHold"));
}

// Clear all holds a follow group the same way as the group Hide.
TEST(GraphicsTileNames, ClearAllHoldsAFollowGroupThroughPlateReplacement) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(peopleReady(state, {44}));
  const auto frames = framesFor({44});
  ASSERT_TRUE(followPlate(state, "a44", 44)) << reason(state);
  state.observeProgramScene("opening", true);
  state.observeProgramScene("interview", true);
  prepareAll(state, "a44", frames); composed(state, "a44");
  ASSERT_TRUE(state.apply(Json::Object{{"type", "graphics-program-clear"}, {"graphics", Json::Object{{"schemaVersion", 1}, {"requestId", "clear-all-1"},
      {"clientId", "test-client"}, {"coreEpoch", "test-core"}, {"channel", "all"}}}})) << reason(state);
  EXPECT_EQ(std::vector<std::string>{"tile-row"}, groupHoldsOf(state));
  ASSERT_TRUE(removePlate(state, "a44")) << reason(state);
  ASSERT_TRUE(followPlate(state, "a44-v2", 44)) << reason(state);
  prepareAll(state, "a44-v2", frames);
  state.observeProgramScene("panel", true);
  EXPECT_EQ(std::vector<std::string>{}, idsOf(lastCutOf(state).get("entered")));
}

// ---- Solo names (owner ruling 2026-11-30): Tile names covers solo shots ----

namespace {
// The frame's lower-third spot for a plate of `size` px at the 1080-line reference: the action-safe margin (96 x 54 px).
CompositorLayerRect soloSpot(const TilePlateSize& size, const std::string& anchor = "lower-left") {
  const double w = size.widthPx / 1920., h = size.heightPx / 1080.;
  const double x = anchor.find("left") != std::string::npos ? 96. / 1920. : anchor.find("right") != std::string::npos ? 1. - 96. / 1920. - w : (1. - w) / 2.;
  const double y = anchor.find("upper") != std::string::npos ? 54. / 1080. : 1. - 54. / 1080. - h;
  return {float(x), float(y), float(w), float(h)};
}
void expectRect(const CompositorLayerRect& expected, const CompositorLayerRect& actual) {
  EXPECT_NEAR(expected.x, actual.x, 1e-5);
  EXPECT_NEAR(expected.y, actual.y, 1e-5);
  EXPECT_NEAR(expected.width, actual.width, 1e-5);
  EXPECT_NEAR(expected.height, actual.height, 1e-5);
}
// The tile-name plates only (a Lower third on air is a graphics layer too).
std::vector<const CompositorRenderPlanLayer*> namePlatesIn(const CompositorRenderPlan& plan) {
  std::vector<const CompositorRenderPlanLayer*> out;
  for (const auto* layer : platesIn(plan)) if (layer->layerId != "graphics:guest" && layer->layerId != "graphics:lt") out.push_back(layer);
  return out;
}
CompositorRenderPlan soloOf(int person) { return planOf({video("route:" + std::to_string(person), std::to_string(person), {0, 0, 1, 1})}); }
}  // namespace

TEST(GraphicsTileNames, SoloPlacementIsTheFrameLowerThirdInsideTheSafeArea) {
  using corevideo::graphics::placeSoloName;
  auto placed = placeSoloName(kAspect, kFullPlate, kCompactPlate, anchorAt("lower-left", 16, -16));
  ASSERT_EQ(TileVariant::Full, placed.variant);
  EXPECT_EQ("shown", placed.state);
  expectRect(soloSpot(kFullPlate), placed.rect);
  // The row's anchor picks the corner; the safe margin wins over a smaller offset.
  placed = placeSoloName(kAspect, kFullPlate, kCompactPlate, anchorAt("lower-center", 0, -16));
  expectRect(soloSpot(kFullPlate, "lower-center"), placed.rect);
  placed = placeSoloName(kAspect, kFullPlate, kCompactPlate, anchorAt("upper-right", -16, 16));
  expectRect(soloSpot(kFullPlate, "upper-right"), placed.rect);
  // A larger offset widens the inset on its own axis only.
  placed = placeSoloName(kAspect, kFullPlate, kCompactPlate, anchorAt("lower-left", 140, -16));
  EXPECT_NEAR(140. / 1920., placed.rect.x, 1e-6);
  EXPECT_NEAR(1. - 54. / 1080., placed.rect.y + placed.rect.height, 1e-6);
  // Wider than the safe width: compact; wider still: none.
  EXPECT_EQ(TileVariant::Compact, placeSoloName(kAspect, {1800, 84}, kCompactPlate, anchorAt("lower-left", 16, -16)).variant);
  EXPECT_EQ(TileVariant::None, placeSoloName(kAspect, {1800, 84}, {1800, 44}, anchorAt("lower-left", 16, -16)).variant);
}

TEST(GraphicsTileNames, SoloShotIsThePersonWhoseCameraIsTheMainPicture) {
  using corevideo::graphics::resolveSoloPerson;
  // Full frame.
  EXPECT_NE(nullptr, resolveSoloPerson(soloOf(44), "44").layer);
  EXPECT_EQ(nullptr, resolveSoloPerson(soloOf(44), "45").layer);
  // A one-up: the host is the main picture; the small picture-in-picture is not.
  const auto oneUpPlan = planOf({video("route:44", "44", px(0, 0, 1280, 720)), video("route:45", "45", px(1600, 980, 300, 80))});
  EXPECT_NE(nullptr, resolveSoloPerson(oneUpPlan, "44").layer);
  EXPECT_EQ(nullptr, resolveSoloPerson(oneUpPlan, "45").layer);
  // A scene background never competes; a full-frame share or clip does.
  auto background = video("background", "", {0, 0, 1, 1}, "media-background"); background.mediaAssetId = "wall";
  EXPECT_NE(nullptr, resolveSoloPerson(planOf({background, video("route:44", "44", px(320, 180, 1280, 720))}), "44").layer);
  const auto overShare = planOf({video("route:share", "46", {0, 0, 1, 1}, "screen-share"), video("route:44", "44", px(1280, 720, 640, 360))});
  EXPECT_EQ(nullptr, resolveSoloPerson(overShare, "44").layer);
  auto clip = video("route:clip", "", {0, 0, 1, 1}, "media-video"); clip.mediaAssetId = "promo";
  EXPECT_EQ(nullptr, resolveSoloPerson(planOf({clip, video("route:44", "44", px(1280, 720, 640, 360))}), "44").layer);
  // A share is never a person, even full frame.
  EXPECT_EQ(nullptr, resolveSoloPerson(planOf({video("route:share", "44", {0, 0, 1, 1}, "screen-share")}), "44").layer);
  // Under 90 px is never a solo shot.
  EXPECT_EQ(nullptr, resolveSoloPerson(planOf({video("route:44", "44", px(0, 0, 150, 84))}), "44").layer);
}

// The probe-style acceptance check: a solo synthetic scene on Program shows exactly one plate, the full one, at the frame's
// lower-third spot (not inset in a tile), riding no wall tile. Multi-up keeps its tile placement.
TEST(GraphicsTileNames, SoloSceneShowsOneFullPlateAtTheFrameLowerThird) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(plateOnProgram(state));
  const auto plan1 = programWith(state, {video("route:44", "44", {0, 0, 1, 1})});
  auto plates = platesIn(plan1);
  ASSERT_EQ(1u, plates.size());
  EXPECT_EQ("graphics:plate-a", plates[0]->layerId);
  EXPECT_EQ("test-tile-full", templateOf(*plates[0]));
  expectRect(soloSpot(kFullPlate), plates[0]->rect);
  EXPECT_TRUE(plates[0]->graphicsTileLayerId.empty());
  EXPECT_FALSE(plates[0]->hasClipRect);
  EXPECT_NEAR(1.0, plates[0]->opacity, 1e-6);
  // A one-up host: the same frame spot, never inside the 1280x720 picture's corner.
  // (A picture-in-picture of 90 px or more would make it a multi-up: ruling 4.)
  const auto plan2 = programWith(state, {video("route:44", "44", px(0, 0, 1280, 720)), video("route:45", "45", px(1600, 980, 300, 80))});
  plates = platesIn(plan2);
  ASSERT_EQ(1u, plates.size());
  expectRect(soloSpot(kFullPlate), plates[0]->rect);
  // A picture-in-picture over a full-frame share is named inside its picture (S13), never in the frame's lower third; a share
  // alone gets nothing.
  const auto pipPlan = programWith(state, {video("route:share", "46", {0, 0, 1, 1}, "screen-share"), video("route:44", "44", px(1280, 720, 640, 360))});
  plates = platesIn(pipPlan);
  ASSERT_EQ(1u, plates.size());
  EXPECT_TRUE(inside(plates[0]->rect, px(1280, 720, 640, 360)));
  EXPECT_EQ("route:44", plates[0]->graphicsTileLayerId);
  EXPECT_TRUE(platesIn(programWith(state, {video("route:share", "44", {0, 0, 1, 1}, "screen-share")})).empty());
  // Multi-up is unchanged: inside the tile.
  const auto plan3 = programWith(state, {video("tile:45", "45", px(0, 0, 960, 540)), video("tile:44", "44", kAdaTile)});
  plates = platesIn(plan3);
  ASSERT_EQ(1u, plates.size());
  EXPECT_TRUE(inside(plates[0]->rect, kAdaTile));
  EXPECT_EQ("tile:44", plates[0]->graphicsTileLayerId);
}

TEST(GraphicsTileNames, SoloPlateTakesTheRowSizeAndAnchor) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(plateReady(state));
  ASSERT_TRUE(installFull(state));
  auto body = fullPlateBody(sourceBinding(state));
  body["placement"] = Json::Object{{"anchor", "lower-right"}, {"x", -16}, {"y", -16}, {"scale", 1.15}};
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-create", body))) << reason(state);
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", rev(state, "plate-a")}})));
  prepareAll(state, "plate-a", tileFrames());
  const auto plan4 = programWith(state, {video("route:44", "44", {0, 0, 1, 1})});
  const auto plates = platesIn(plan4);
  ASSERT_EQ(1u, plates.size());
  expectRect(soloSpot({560 * 1.15, 84 * 1.15}, "lower-right"), plates[0]->rect);
  EXPECT_EQ("lower-right", plates[0]->overlay.keyPosition) << plates[0]->overlay.keyPosition;
}

TEST(GraphicsTileNames, SoloTileStateIsShownFullAndArmedWhenNobodyIsTheMainPicture) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(peopleReady(state, {44, 45}));
  ASSERT_TRUE(createPlate(state, "a44", 44)) << reason(state);
  ASSERT_TRUE(createPlate(state, "b45", 45)) << reason(state);
  const auto frames = framesFor({44, 45});
  state.observeTiles(soloOf(44));
  ASSERT_TRUE(state.apply(groupRequest("tile-row", "show"))) << reason(state);
  for (const auto& id : {"a44", "b45"}) prepareAll(state, id, frames);
  for (const auto& id : {"a44", "b45"}) composed(state, id);
  clock = 1000;
  state.observe({});
  state.observeTiles(soloOf(44));
  EXPECT_EQ("shown", tileOfRow(state, "a44").getString("state"));
  EXPECT_EQ("full", tileOfRow(state, "a44").getString("variant"));
  EXPECT_TRUE(tileOfRow(state, "a44").get("drawn")->asBool());
  EXPECT_EQ("not-in-scene", tileOfRow(state, "b45").getString("state"));
  EXPECT_FALSE(tileOfRow(state, "b45").get("drawn")->asBool());
  // Ada as a picture-in-picture too narrow for a plate over a share: armed.
  clock = 2000;
  state.observeTiles(oneUp());
  clock = 2300;
  state.observeTiles(oneUp());
  EXPECT_EQ("too-small", tileOfRow(state, "a44").getString("state"));
  EXPECT_FALSE(tileOfRow(state, "a44").get("drawn")->asBool());
  EXPECT_EQ("on-air", rowFor(state, "a44").getString("visibility")) << rowFor(state, "a44").getString("visibility");
}

TEST(GraphicsTileNames, SpeakerChangeInASoloSceneHandsOverWithThePresenceFade) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(peopleReady(state, {44, 45}));
  ASSERT_TRUE(createPlate(state, "a44", 44)) << reason(state);
  ASSERT_TRUE(createPlate(state, "b45", 45)) << reason(state);
  const auto frames = framesFor({44, 45});
  state.observeTiles(soloOf(44));
  ASSERT_TRUE(state.apply(groupRequest("tile-row", "show"))) << reason(state);
  for (const auto& id : {"a44", "b45"}) prepareAll(state, id, frames);
  for (const auto& id : {"a44", "b45"}) composed(state, id);
  clock = 1000;
  state.observe({});
  state.observeTiles(soloOf(44));
  const auto plan5 = appended(state, soloOf(44), frames);
  auto plates = platesIn(plan5);
  ASSERT_EQ(1u, plates.size()) << plates.size();
  EXPECT_EQ("graphics:a44", plates[0]->layerId) << plates[0]->layerId;
  const auto spot = plates[0]->rect;
  // The active speaker becomes 45 in the same scene (no cut): a 200 ms cross-fade in the same spot.
  clock = 2000;
  state.observeTiles(soloOf(45));
  clock = 2100;
  const auto plan6 = appended(state, soloOf(45), frames);
  plates = platesIn(plan6);
  ASSERT_EQ(2u, plates.size());
  for (const auto* plate : plates) {
    EXPECT_NEAR(0.5, plate->opacity, 1e-5) << plate->layerId;
    EXPECT_NEAR(spot.x, plate->rect.x, 1e-6) << plate->layerId;
    EXPECT_NEAR(spot.y, plate->rect.y, 1e-6) << plate->layerId;
  }
  clock = 2200;
  state.observeTiles(soloOf(45));
  const auto plan7 = appended(state, soloOf(45), frames);
  plates = platesIn(plan7);
  ASSERT_EQ(1u, plates.size());
  EXPECT_EQ("graphics:b45", plates[0]->layerId);
  EXPECT_NEAR(1.0, plates[0]->opacity, 1e-6);
  // A cut takes the name with the picture: no fade.
  state.observeProgramScene("a", true);
  state.observeProgramScene("b", true);
  clock = 2216;
  const auto plan8 = appended(state, soloOf(44), frames);
  plates = platesIn(plan8);
  ASSERT_EQ(1u, plates.size());
  EXPECT_EQ("graphics:a44", plates[0]->layerId);
  EXPECT_NEAR(1.0, plates[0]->opacity, 1e-6);
}

TEST(GraphicsTileNames, ALowerThirdForThePersonStopsTheirPlateWhileItDoesNotHideTileNames) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(peopleReady(state, {44, 45}));
  ASSERT_TRUE(state.apply(requestFor("slots", "graphics-slots-configure", {{"replaceTiming", "overlap"}, {"lowerThirdSuspendsTileNames", false}})));
  ASSERT_TRUE(createPlate(state, "a44", 44)) << reason(state);
  ASSERT_TRUE(createPlate(state, "b45", 45)) << reason(state);
  const auto frames = framesFor({44, 45});
  const auto twoUp = planOf({video("tile:44", "44", px(0, 0, 960, 540)), video("tile:45", "45", px(960, 0, 960, 540))});
  state.observeTiles(twoUp);
  ASSERT_TRUE(state.apply(groupRequest("tile-row", "show"))) << reason(state);
  for (const auto& id : {"a44", "b45"}) prepareAll(state, id, frames);
  for (const auto& id : {"a44", "b45"}) composed(state, id);
  clock = 1000;
  state.observe({});
  state.observeTiles(twoUp);
  ASSERT_EQ(2u, namePlatesIn(appended(state, twoUp, frames)).size());
  // A Guest lower third bound to 44 goes on air.
  auto guest = fullPlateBody(bindingOf(state, "zoom:44"), "Guest 44");
  guest.erase("tile"); guest.erase("slotGroup"); guest["slot"] = "lower-third";
  guest["exceptSceneIds"] = Json::Array{"slides"};
  ASSERT_TRUE(state.apply(requestFor("guest", "graphics-instance-create", guest))) << reason(state);
  ASSERT_TRUE(state.apply(requestFor("guest", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", rev(state, "guest")}}))) << reason(state);
  prepareAll(state, "guest", frames);
  composed(state, "guest");
  ASSERT_EQ(rev(state, "guest"), rowFor(state, "guest").getNumber("programRevision"));
  EXPECT_TRUE(idsOf(rowFor(state, "a44").get("suspendedBy")).empty());  // the slot rule is off
  clock = 2000;
  state.observe({});
  state.observeTiles(twoUp);
  EXPECT_EQ("lower-third", tileOfRow(state, "a44").getString("state"));
  EXPECT_EQ("shown", tileOfRow(state, "b45").getString("state"));
  clock = 2300;
  state.observeTiles(twoUp);
  EXPECT_FALSE(tileOfRow(state, "a44").get("drawn")->asBool());
  const auto plan9 = appended(state, twoUp, frames);
  auto plates = namePlatesIn(plan9);
  ASSERT_EQ(1u, plates.size());
  EXPECT_EQ("graphics:b45", plates[0]->layerId);
  const auto rehearse = [&](std::string scene, bool hideGuest) {
    auto plan = twoUp;
    plan.sceneId = std::move(scene);
    state.append(plan, true, frames, GraphicsInstances::ScopePass::Rehearsal);
    corevideo::modules::replaceRehearsalGraphic(plan, {}, hideGuest ? std::vector<std::string>{"guest"} : std::vector<std::string>{}, true);
    std::set<std::string> drawn;
    for (const auto& layer : plan.layers)
      if (!layer.graphicsInstanceId.empty()) drawn.insert(layer.graphicsInstanceId);
    return drawn;
  };
  EXPECT_EQ((std::set<std::string>{"b45", "guest"}), rehearse("panel", false));
  EXPECT_EQ((std::set<std::string>{"a44", "b45"}), rehearse("slides", false));
  EXPECT_EQ((std::set<std::string>{"a44", "b45"}), rehearse("panel", true));
  // The same in a solo shot of 44: no plate for 44 while the Guest lower third names them (b45 only fades out, leaving).
  const auto soloPlan = appended(state, soloOf(44), frames);
  for (const auto* plate : namePlatesIn(soloPlan)) EXPECT_NE("graphics:a44", plate->layerId);
  // The lower third goes: the plate comes back.
  ASSERT_TRUE(state.apply(requestFor("guest", "graphics-instance-trigger", {{"action", "hide"}, {"expectedRevision", rev(state, "guest")}}))) << reason(state);
  clock = 5000;
  state.observe({});
  state.observeTiles(twoUp);
  EXPECT_EQ("shown", tileOfRow(state, "a44").getString("state"));
  clock = 5300;
  state.observeTiles(twoUp);
  EXPECT_EQ(2u, namePlatesIn(appended(state, twoUp, frames)).size());
}

TEST(GraphicsTileNames, ALowerThirdSuspendsSoloPlatesWhileItHidesTileNames) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(peopleReady(state, {44, 45}));
  ASSERT_TRUE(createPlate(state, "a44", 44)) << reason(state);
  const auto frames = framesFor({44, 45});
  state.observeTiles(soloOf(44));
  ASSERT_TRUE(state.apply(groupRequest("tile-row", "show"))) << reason(state);
  prepareAll(state, "a44", frames);
  composed(state, "a44");
  auto lower = solidBody("Lower");
  lower["slot"] = "lower-third";
  ASSERT_TRUE(state.apply(requestFor("lt", "graphics-instance-create", lower))) << reason(state);
  readyFor(state, "lt", uint64_t(rev(state, "lt")));
  ASSERT_TRUE(state.apply(requestFor("lt", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", rev(state, "lt")}}))) << reason(state);
  EXPECT_EQ(std::vector<std::string>{"lt"}, idsOf(rowFor(state, "a44").get("suspendedBy")));
  clock = 2000;
  state.observe({});
  state.observeTiles(soloOf(44));
  EXPECT_FALSE(tileOfRow(state, "a44").get("drawn")->asBool());
  EXPECT_TRUE(namePlatesIn(appended(state, soloOf(44), frames)).empty());
}

// ---- Solo names fix round 1 (review I1, I2, I5) ----

namespace {
// Ada (44) full frame behind picture-in-picture guests: one 480 x 270 guest (45), or two (45, 46).
const auto kPip45 = px(1400, 760, 480, 270);
const auto kPip46 = px(1400, 460, 480, 270);
CompositorRenderPlan hostWithOneGuest() { return planOf({video("route:44", "44", {0, 0, 1, 1}), video("route:45", "45", kPip45)}); }
CompositorRenderPlan hostWithTwoGuests() { return planOf({video("route:44", "44", {0, 0, 1, 1}), video("route:45", "45", kPip45), video("route:46", "46", kPip46)}); }
// Three plates, group shown, settled: a44, b45, c46.
bool threePlates(GraphicsInstances& state, double& clock, const CompositorRenderPlan& plan) {
  if (!peopleReady(state, {44, 45, 46})) return false;
  for (const auto& [id, person] : std::vector<std::pair<std::string, int>>{{"a44", 44}, {"b45", 45}, {"c46", 46}})
    if (!createPlate(state, id, person)) return false;
  state.observeTiles(plan);
  if (!state.apply(groupRequest("tile-row", "show"))) return false;
  for (const auto& id : {"a44", "b45", "c46"}) prepareAll(state, id, framesFor({44, 45, 46}));
  for (const auto& id : {"a44", "b45", "c46"}) composed(state, id);
  clock += 1000;
  state.observe({});
  state.observeTiles(plan);
  return true;
}
const CompositorRenderPlanLayer* plateNamed(const std::vector<const CompositorRenderPlanLayer*>& plates, const std::string& id) {
  for (const auto* plate : plates) if (plate->layerId == "graphics:" + id) return plate;
  return nullptr;
}
}  // namespace

TEST(GraphicsTileNames, FullFrameHostAndOnePictureInPictureGuestAreBothNamed) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(threePlates(state, clock, hostWithOneGuest()));
  const auto plan = appended(state, hostWithOneGuest(), framesFor({44, 45, 46}));
  const auto plates = namePlatesIn(plan);
  ASSERT_EQ(2u, plates.size());
  const auto* host = plateNamed(plates, "a44");
  const auto* guest = plateNamed(plates, "b45");
  ASSERT_NE(nullptr, host); ASSERT_NE(nullptr, guest);
  expectRect(soloSpot(kFullPlate), host->rect);          // the host: the full plate in the frame's lower third
  EXPECT_TRUE(host->graphicsTileLayerId.empty());
  EXPECT_TRUE(inside(guest->rect, kPip45));              // the guest: inside their picture (compact: 480 px wide)
  EXPECT_EQ("route:45", guest->graphicsTileLayerId);
  EXPECT_EQ("test-tile-compact", templateOf(*guest));
  EXPECT_EQ("shown", tileOfRow(state, "a44").getString("state"));
  EXPECT_EQ("shown", tileOfRow(state, "b45").getString("state"));
  EXPECT_EQ("compact", tileOfRow(state, "b45").getString("variant"));
}

TEST(GraphicsTileNames, FullFrameHostAndTwoPictureInPictureGuestsAreAllNamed) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(threePlates(state, clock, hostWithTwoGuests()));
  const auto plan = appended(state, hostWithTwoGuests(), framesFor({44, 45, 46}));
  const auto plates = namePlatesIn(plan);
  ASSERT_EQ(3u, plates.size());
  expectRect(soloSpot(kFullPlate), plateNamed(plates, "a44")->rect);
  EXPECT_TRUE(inside(plateNamed(plates, "b45")->rect, kPip45));
  EXPECT_TRUE(inside(plateNamed(plates, "c46")->rect, kPip46));
  // A guest picture-in-picture under 90 px: no plate for them; the host keeps theirs.
  const auto tiny = planOf({video("route:44", "44", {0, 0, 1, 1}), video("route:45", "45", px(1600, 980, 300, 80))});
  state.observeTiles(tiny);
  EXPECT_EQ("too-small", tileOfRow(state, "b45").getString("state"));
  EXPECT_EQ("shown", tileOfRow(state, "a44").getString("state"));
}

TEST(GraphicsTileNames, OneToTwoPeopleInsideASceneMovesThePlateWithAFadeNotASnap) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(peopleReady(state, {44, 45}));
  ASSERT_TRUE(createPlate(state, "a44", 44)) << reason(state);
  const auto frames = framesFor({44, 45});
  const auto solo = soloOf(44);
  const auto twoUp = planOf({video("route:44", "44", px(0, 0, 960, 540)), video("route:45", "45", px(960, 0, 960, 540))});
  state.observeTiles(solo);
  ASSERT_TRUE(state.apply(groupRequest("tile-row", "show"))) << reason(state);
  prepareAll(state, "a44", frames);
  composed(state, "a44");
  clock = 1000;
  state.observe({});
  state.observeTiles(solo);
  auto plan = appended(state, solo, frames);
  ASSERT_EQ(1u, namePlatesIn(plan).size());
  const auto spot = namePlatesIn(plan)[0]->rect;
  // A guest joins (no cut): the change frame still shows the plate at its old spot, at full opacity.
  clock = 2000;
  plan = appended(state, twoUp, frames);
  ASSERT_EQ(1u, namePlatesIn(plan).size());
  EXPECT_NEAR(spot.x, namePlatesIn(plan)[0]->rect.x, 1e-6);
  EXPECT_NEAR(spot.y, namePlatesIn(plan)[0]->rect.y, 1e-6);
  EXPECT_NEAR(1.0, namePlatesIn(plan)[0]->opacity, 1e-5);
  state.observeTiles(twoUp);
  // Half way through the first half: fading out where it was.
  clock = 2050;
  plan = appended(state, twoUp, frames);
  ASSERT_EQ(1u, namePlatesIn(plan).size());
  EXPECT_NEAR(spot.y, namePlatesIn(plan)[0]->rect.y, 1e-6);
  EXPECT_NEAR(0.5, namePlatesIn(plan)[0]->opacity, 1e-5);
  // Half way through the second half: fading in inside the tile.
  clock = 2150;
  plan = appended(state, twoUp, frames);
  ASSERT_EQ(1u, namePlatesIn(plan).size());
  EXPECT_TRUE(inside(namePlatesIn(plan)[0]->rect, px(0, 0, 960, 540)));
  EXPECT_NEAR(0.5, namePlatesIn(plan)[0]->opacity, 1e-5);
  EXPECT_EQ("route:44", namePlatesIn(plan)[0]->graphicsTileLayerId);
  clock = 2250;
  plan = appended(state, twoUp, frames);
  EXPECT_NEAR(1.0, namePlatesIn(plan)[0]->opacity, 1e-6);
  // And back to one person: the same fade the other way.
  clock = 3000;
  state.observeTiles(solo);
  clock = 3050;
  plan = appended(state, solo, frames);
  EXPECT_TRUE(inside(namePlatesIn(plan)[0]->rect, px(0, 0, 960, 540)));
  EXPECT_NEAR(0.5, namePlatesIn(plan)[0]->opacity, 1e-5);
  clock = 3150;
  plan = appended(state, solo, frames);
  EXPECT_NEAR(spot.y, namePlatesIn(plan)[0]->rect.y, 1e-6);
  EXPECT_NEAR(0.5, namePlatesIn(plan)[0]->opacity, 1e-5);
}

TEST(GraphicsTileNames, AnUnboundLowerThirdOverTheSoloSpotMakesTheSoloPlateStepAsideOnly) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(peopleReady(state, {44, 45}));
  ASSERT_TRUE(state.apply(requestFor("slots", "graphics-slots-configure", {{"replaceTiming", "overlap"}, {"lowerThirdSuspendsTileNames", false}})));
  ASSERT_TRUE(createPlate(state, "a44", 44)) << reason(state);
  ASSERT_TRUE(createPlate(state, "b45", 45)) << reason(state);
  const auto frames = framesFor({44, 45});
  const auto solo = soloOf(44);
  const auto twoUp = planOf({video("route:44", "44", px(0, 0, 960, 540)), video("route:45", "45", px(960, 540, 960, 540))});
  state.observeTiles(solo);
  ASSERT_TRUE(state.apply(groupRequest("tile-row", "show"))) << reason(state);
  for (const auto& id : {"a44", "b45"}) prepareAll(state, id, frames);
  for (const auto& id : {"a44", "b45"}) composed(state, id);
  clock = 1000;
  state.observe({});
  state.observeTiles(solo);
  // A typed topic strap in the Lower third slot, bound to nobody, at the lower-left like the solo plate.
  auto strap = fullPlateBody(Json{}, "Topic");
  strap.erase("tile"); strap.erase("slotGroup"); strap.erase("binding"); strap["slot"] = "lower-third";
  strap["placement"] = Json::Object{{"anchor", "lower-left"}, {"x", 96}, {"y", -54}, {"scale", 1}};
  ASSERT_TRUE(state.apply(requestFor("lt", "graphics-instance-create", strap))) << reason(state);
  ASSERT_TRUE(state.apply(requestFor("lt", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", rev(state, "lt")}}))) << reason(state);
  prepareAll(state, "lt", frames);
  composed(state, "lt");
  ASSERT_EQ(rev(state, "lt"), rowFor(state, "lt").getNumber("programRevision"));
  clock = 2000;
  state.observe({});
  state.observeTiles(solo);
  EXPECT_EQ("lower-third", tileOfRow(state, "a44").getString("state"));
  EXPECT_EQ("lt", tileOfRow(state, "a44").getString("asideFor"));
  clock = 2300;
  state.observeTiles(solo);
  const auto stepped = appended(state, solo, frames);
  EXPECT_EQ(nullptr, plateNamed(namePlatesIn(stepped), "a44"));
  auto rehearsal = solo;
  rehearsal.sceneId = "panel";
  state.append(rehearsal, true, frames, GraphicsInstances::ScopePass::Rehearsal);
  auto moved = rehearsal;
  corevideo::modules::replaceRehearsalGraphic(rehearsal, {}, {}, true);
  EXPECT_EQ(nullptr, plateNamed(namePlatesIn(rehearsal), "a44"));
  CompositorRenderPlanLayer draft;
  draft.rect = {.05f, .05f, .4f, .1f};
  corevideo::modules::replaceRehearsalGraphic(moved, draft, {"lt"}, false);
  const auto* visibleName = plateNamed(namePlatesIn(moved), "a44");
  ASSERT_NE(nullptr, visibleName);
  // A new custom question may deliberately overlap both a camera and a name.
  // Only a row in the Lower third slot participates in the name rule.
  CompositorRenderPlanLayer question;
  question.layerId = "custom-question";
  question.rect = visibleName->rect;
  const auto cameraRect = moved.layers.front().rect;
  corevideo::modules::replaceRehearsalGraphic(moved, question, {}, false);
  EXPECT_NE(nullptr, plateNamed(namePlatesIn(moved), "a44"));
  EXPECT_EQ(moved.layers.back().layerId, question.layerId);
  expectRect(moved.layers.back().rect, question.rect);
  expectRect(moved.layers.front().rect, cameraRect);
  // In a multi-up the plates sit inside their tiles: the strap leaves them alone.
  clock = 2500;
  state.observeProgramScene("a", true); state.observeProgramScene("b", true);  // a cut to the 2-up
  state.observeTiles(twoUp);
  EXPECT_EQ("shown", tileOfRow(state, "a44").getString("state"));
  EXPECT_EQ("", tileOfRow(state, "a44").getString("asideFor"));
  EXPECT_EQ(2u, namePlatesIn(appended(state, twoUp, frames)).size());
  // Back on the solo shot, the strap goes: the plate returns with the 200 ms fade.
  state.observeProgramScene("a", true);
  clock = 3000;
  state.observeTiles(solo);
  ASSERT_TRUE(state.apply(requestFor("lt", "graphics-instance-trigger", {{"action", "hide"}, {"expectedRevision", rev(state, "lt")}}))) << reason(state);
  clock = 4000;
  state.observe({});
  state.observeTiles(solo);
  EXPECT_EQ("shown", tileOfRow(state, "a44").getString("state"));
  clock = 4100;
  const auto back = appended(state, solo, frames);
  ASSERT_NE(nullptr, plateNamed(namePlatesIn(back), "a44"));
  EXPECT_NEAR(0.5, plateNamed(namePlatesIn(back), "a44")->opacity, 1e-5);
}

// ---- Solo names fix round 1 (review I3): Tile names follows every scene but the excepted ones ----

TEST(GraphicsTileNames, AGlobalFollowSceneRowEntersEveryCutButItsExceptScenes) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(peopleReady(state, {44, 45}));
  auto body = fullPlateBody(bindingOf(state, "zoom:44"), "Guest 44");
  body["scope"] = "global"; body["followScene"] = true; body["exceptSceneIds"] = Json::Array{"slides"};
  ASSERT_TRUE(state.apply(requestFor("a44", "graphics-instance-create", body))) << reason(state);
  EXPECT_TRUE(rowFor(state, "a44").get("followScene")->asBool());
  state.observeProgramScene("opening", true);  // the first scene load is not a cut: nothing enters
  EXPECT_EQ("hidden", rowFor(state, "a44").getString("visibility"));
  state.observeProgramScene("interview", true);
  EXPECT_EQ((std::vector<std::string>{"a44"}), idsOf(state.snapshot().get("sceneTies")->get("lastCut")->get("entered")));
  prepareAll(state, "a44", framesFor({44, 45}));
  composed(state, "a44");
  EXPECT_NE("hidden", rowFor(state, "a44").getString("visibility"));
  // A cut into another scene keeps it (no replay); a cut into the excepted scene takes it out.
  state.observeProgramScene("panel", true);
  EXPECT_TRUE(idsOf(state.snapshot().get("sceneTies")->get("lastCut")->get("entered")).empty());
  EXPECT_NE("hidden", rowFor(state, "a44").getString("visibility"));
  state.observeProgramScene("slides", true);
  EXPECT_EQ((std::vector<std::string>{"a44"}), idsOf(state.snapshot().get("sceneTies")->get("lastCut")->get("exited")));
  // A brand-new scene id is covered with no tie edit.
  clock = 1000; state.observe({});
  state.observeProgramScene("scene-made-today", true);
  EXPECT_EQ((std::vector<std::string>{"a44"}), idsOf(state.snapshot().get("sceneTies")->get("lastCut")->get("entered")));
}

// ---- P4 final review I3: each template document is sent once ----

// A declarative catalog row is the template document plus only the core's own
// keys. The shells rebuild the exact document by dropping exactly these keys
// (NativeGraphicsTemplateCatalogConverter.CoreKeys, GraphicsState.coreCatalogKeys):
// a new core key must be added there too, or save/export would carry it.
TEST(GraphicsTemplateRegistry, CatalogRowIsTheDocumentPlusOnlyTheCoresKeys) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(loadPacks(state));
  const std::set<std::string> documentKeys{"schemaVersion", "templateId", "templateVersion", "name", "family", "canvas", "bounds",
      "fields", "layers", "animations", "brandTokens", "assets", "metadata", "defaultPlacement"};
  const std::set<std::string> coreKeys{"runtime", "thumbnail", "packageRoot", "pack", "builtIn", "tileName", "manifestHash", "plateAdmissionBytes"};
  size_t declarative = 0;
  for (const auto& row : state.snapshot().get("templates")->asArray()) {
    if (row.getString("runtime") != "declarative") continue;
    ++declarative;
    EXPECT_EQ(nullptr, row.get("definition")) << row.getString("templateId") << ": the document is sent once";
    for (const auto& [key, _] : row.asObject())
      EXPECT_TRUE(documentKeys.count(key) || coreKeys.count(key)) << row.getString("templateId") << ": unexpected catalog key " << key;
    for (const char* key : {"schemaVersion", "templateId", "templateVersion", "name", "family"}) EXPECT_NE(nullptr, row.get(key)) << key;
  }
  EXPECT_GE(declarative, 70u);
}

// W3 Task 3.2: a tile-name template's catalog row and summary row carry what the
// preparation cache admits its plate raster with, so the shell's 16 + 16 budget
// check uses a measured value; any other row carries no such key.
TEST(GraphicsTileNames, CatalogRowsCarryPlateAdmissionBytes) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(loadPacks(state));
  const auto expectedFor = [](const Json& row) -> uint64_t {
    Json::Object document;
    for (const auto& [key, value] : row.asObject())
      if (key != "runtime" && key != "thumbnail" && key != "packageRoot" && key != "pack" && key != "builtIn" && key != "tileName" &&
          key != "manifestHash" && key != "plateAdmissionBytes") document[key] = value;
    std::string error;
    auto input = std::make_shared<corevideo::graphics::GraphicsTemplateInput>();
    input->definition = corevideo::graphics::GraphicsTemplate::load(Json(std::move(document)).stringify(), error);
    EXPECT_NE(input->definition, nullptr) << row.getString("templateId") << ": " << error;
    const auto* bounds = row.get("bounds");
    return corevideo::graphics::overlayAdmissionBytes(input.get(), int(bounds->getNumber("width")), int(bounds->getNumber("height")));
  };
  std::map<std::string, uint64_t> named;
  size_t tileRows = 0, otherRows = 0;
  for (const auto& row : state.snapshot().get("templates")->asArray()) {
    const auto id = row.getString("templateId");
    const auto variant = row.getString("tileName");
    if (variant == "full" || variant == "compact") {
      ++tileRows;
      const auto* bytes = row.get("plateAdmissionBytes");
      ASSERT_NE(nullptr, bytes) << id;
      EXPECT_GT(bytes->asNumber(), 0) << id;
      EXPECT_EQ(expectedFor(row), uint64_t(bytes->asNumber())) << id;
      named[id] = uint64_t(bytes->asNumber());
    } else {
      ++otherRows;
      EXPECT_EQ(nullptr, row.get("plateAdmissionBytes")) << id << ": only tile-name rows carry plate admission bytes";
    }
  }
  size_t packs = 0;
  for (const auto& pack : fs::directory_iterator(kShippedPacks)) packs += fs::exists(pack.path() / "pack.json") ? 1 : 0;
  EXPECT_EQ(2 * packs, tileRows) << "two plates per shipped pack";
  EXPECT_GT(otherRows, 0u);
  state.setTemplateCatalogByFetch(true);
  size_t summaryTile = 0;
  for (const auto& row : state.snapshot().get("templates")->asArray()) {
    const auto id = row.getString("templateId");
    if (const auto found = named.find(id); found != named.end()) {
      ++summaryTile;
      ASSERT_NE(nullptr, row.get("plateAdmissionBytes")) << id;
      EXPECT_EQ(found->second, uint64_t(row.get("plateAdmissionBytes")->asNumber())) << id;
    } else {
      EXPECT_EQ(nullptr, row.get("plateAdmissionBytes")) << id;
    }
  }
  EXPECT_EQ(tileRows, summaryTile);
}

// Measurement (no budget asserted): what every graphics reply and status poll
// serializes for the shipped catalog, and how long the stringify takes.
TEST(GraphicsTemplateRegistry, CatalogSnapshotBench) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(loadPacks(state));
  constexpr int runs = 50;
  size_t rows = 0, templateBytes = 0, snapshotBytes = 0;
  double snapshotUs = 0, templatesUs = 0, wholeUs = 0;
  for (int i = 0; i < runs; ++i) {
    const auto t0 = std::chrono::steady_clock::now();
    const auto snapshot = state.snapshot();
    const auto t1 = std::chrono::steady_clock::now();
    const auto* templates = snapshot.get("templates");
    templateBytes = templates->stringify().size();
    const auto t2 = std::chrono::steady_clock::now();
    snapshotBytes = snapshot.stringify().size();
    const auto t3 = std::chrono::steady_clock::now();
    rows = templates->asArray().size();
    snapshotUs += std::chrono::duration<double, std::micro>(t1 - t0).count();
    templatesUs += std::chrono::duration<double, std::micro>(t2 - t1).count();
    wholeUs += std::chrono::duration<double, std::micro>(t3 - t2).count();
  }
  std::printf("[catalog-snapshot-bench] rows=%zu templatesBytes=%zu templatesStringifyUs=%.1f snapshotBytes=%zu snapshotStringifyUs=%.1f snapshotCopyUs=%.1f (mean of %d)\n",
      rows, templateBytes, templatesUs / runs, snapshotBytes, wholeUs / runs, snapshotUs / runs, runs);
  EXPECT_GT(templateBytes, 0u);
}

// ---- Finish task F.0: the template catalog leaves every reply (revision + fetch) ----

namespace {
std::set<std::string> keysOf(const Json& row) {
  std::set<std::string> keys;
  for (const auto& [key, _] : row.asObject()) keys.insert(key);
  return keys;
}
Json plainRequest(const std::string& type, Json::Object fields) {
  static int sequence = 0;
  fields["schemaVersion"] = 1; fields["requestId"] = "catalog-fetch-request-" + std::to_string(++sequence);
  fields["clientId"] = "test-client"; fields["coreEpoch"] = "test-core";
  return Json::Object{{"type", type}, {"graphics", std::move(fields)}};
}
const Json* summaryRow(const GraphicsInstances& state, const std::string& id) {
  for (const auto& item : state.snapshot().get("templates")->asArray()) if (item.getString("templateId") == id) return &item;
  return nullptr;
}
}  // namespace

// A client that opted in (the WinUI handshake) gets a small summary per row and
// the catalog revision; a client that did not (the Mac shell, QA tools) still
// gets the full rows exactly as before, plus the revision it may ignore.
TEST(GraphicsTemplateCatalogFetch, OptedInSnapshotCarriesOnlyASummaryAndTheRevision) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(loadPacks(state));
  ASSERT_TRUE(installCompact(state));
  const auto full = state.snapshot();
  ASSERT_GE(full.get("templates")->asArray().size(), 70u);
  ASSERT_NE(nullptr, full.get("templatesRevision"));
  const double revision = full.getNumber("templatesRevision");
  EXPECT_GT(revision, 0);
  EXPECT_EQ(nullptr, full.get("templatesByFetch")) << "the full catalog is the default";
  EXPECT_NE(nullptr, catalogRow(state, "test-tile-compact")->get("layers")) << "not opted in: full rows";

  state.setTemplateCatalogByFetch(true);
  const auto slim = state.snapshot();
  ASSERT_NE(nullptr, slim.get("templatesByFetch"));
  EXPECT_TRUE(slim.get("templatesByFetch")->asBool());
  EXPECT_EQ(revision, slim.getNumber("templatesRevision")) << "opting in changes no template";
  ASSERT_EQ(full.get("templates")->asArray().size(), slim.get("templates")->asArray().size());
  const std::set<std::string> allowed{"templateId", "templateVersion", "revision", "builtIn", "tileName", "plateAdmissionBytes"};
  for (const auto& row : slim.get("templates")->asArray()) {
    for (const auto& key : keysOf(row)) EXPECT_TRUE(allowed.count(key)) << row.getString("templateId") << ": " << key;
    EXPECT_GT(row.getNumber("revision"), 0) << row.getString("templateId");
    EXPECT_LE(row.getNumber("revision"), revision) << row.getString("templateId");
  }
  const auto* compact = summaryRow(state, "test-tile-compact");
  ASSERT_NE(nullptr, compact);
  EXPECT_EQ("compact", compact->getString("tileName"));
  EXPECT_EQ(nullptr, compact->get("builtIn"));
  // Task 8.2: a summary row never says builtIn: true; the shell reads it from templatePacks, which lists every pack row's id.
  std::set<std::string> listed;
  for (const auto& pack : slim.get("templatePacks")->asArray())
    for (const auto& id : pack.get("templates")->asArray()) listed.insert(id.asString());
  for (const auto& row : slim.get("templates")->asArray())
    EXPECT_FALSE(row.get("builtIn") && row.get("builtIn")->asBool()) << row.getString("templateId") << ": builtIn true in the summary";
  size_t packRows = 0;
  for (const auto& row : full.get("templates")->asArray()) {
    if (!row.get("builtIn")) continue;
    ++packRows;
    EXPECT_TRUE(listed.count(row.getString("templateId"))) << row.getString("templateId") << ": a pack row templatePacks does not list";
  }
  EXPECT_GE(packRows, 60u) << "the shipped packs are loaded";
}

// Task 8.2: the one summary row templatePacks would misname as built in, another version of a pack template's id (an
// operator import of the version after the shipped news-signal-bug, one the pack does not ship), says builtIn: false; the pack's
// own row says nothing.
TEST(GraphicsTemplateCatalogFetch, AnImportedVersionOfAPackTemplateIdSaysItIsNotBuiltIn) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(loadPacks(state));
  std::ifstream file(kShippedPacks / "news-signal" / "templates" / "bug.json", std::ios::binary);
  auto document = Json::parse(std::string(std::istreambuf_iterator<char>(file), {}))->asObject();
  const int shipped = int(document["templateVersion"].asNumber());
  document["templateVersion"] = shipped + 1;
  const auto manifest = Json(std::move(document)).stringify();
  ASSERT_TRUE(graphicsTest::applyRetryingBusy(state, [&] { return requestFor("installer", "graphics-template-install", {{"manifest", manifest}}); }));
  const auto rowAt = [&](int version) -> const Json* {
    for (const auto& item : state.snapshot().get("templates")->asArray())
      if (item.getString("templateId") == "news-signal-bug" && int(item.getNumber("templateVersion")) == version) return &item;
    return nullptr;
  };
  ASSERT_TRUE(waitFor([&] { state.observe({}); return rowAt(shipped + 1) != nullptr; }, std::chrono::seconds(5)));
  state.setTemplateCatalogByFetch(true);
  const auto* pack = rowAt(shipped);
  const auto* imported = rowAt(shipped + 1);
  ASSERT_NE(nullptr, pack);
  ASSERT_NE(nullptr, imported);
  EXPECT_EQ(nullptr, pack->get("builtIn")) << "the pack's row is named by templatePacks";
  ASSERT_NE(nullptr, imported->get("builtIn"));
  EXPECT_FALSE(imported->get("builtIn")->asBool());
}

// templatesRevision moves when a row is added, changed or removed, and only
// then: a row-thumbnail publish (same registry worker) leaves it alone. Each
// summary row names the revision at which it last changed.
TEST(GraphicsTemplateCatalogFetch, RevisionMovesOnInstallAndRemoveButNotOnUnrelatedPublishes) {
  GraphicsInstances state{"test-core"};
  state.setTemplateCatalogByFetch(true);
  const double start = state.snapshot().getNumber("templatesRevision");
  const auto* broadcastBefore = summaryRow(state, "broadcast");
  ASSERT_NE(nullptr, broadcastBefore);
  const double broadcastRevision = broadcastBefore->getNumber("revision");
  ASSERT_TRUE(installCompact(state));
  const double installed = state.snapshot().getNumber("templatesRevision");
  EXPECT_GT(installed, start);
  EXPECT_EQ(installed, summaryRow(state, "test-tile-compact")->getNumber("revision"));
  EXPECT_EQ(broadcastRevision, summaryRow(state, "broadcast")->getNumber("revision")) << "untouched rows keep their revision";

  // A row thumbnail request publishes through the same worker; no catalog row changes.
  ASSERT_TRUE(state.apply(plainRequest("graphics-template-thumbnail",
      {{"subjectId", "row-a"}, {"templateId", "compact-solid"}, {"templateVersion", 1}, {"fields", Json::Object{{"name", "Ada"}}}}))) << reason(state);
  ASSERT_TRUE(waitFor([&] { state.observe({}); return state.snapshot().getNumber("thumbnailsRevision") > 0; }, std::chrono::seconds(5)));
  EXPECT_EQ(installed, state.snapshot().getNumber("templatesRevision"));

  ASSERT_TRUE(graphicsTest::applyRetryingBusy(state, [] { return plainRequest("graphics-template-remove", {{"templateId", "test-tile-compact"}, {"templateVersion", 1}}); })) << reason(state);
  ASSERT_TRUE(waitFor([&] { state.observe({}); return summaryRow(state, "test-tile-compact") == nullptr; }, std::chrono::seconds(5)));
  EXPECT_GT(state.snapshot().getNumber("templatesRevision"), installed);
}

// The fetch hands back the exact full rows (the document plus the core's keys,
// as the non-opted snapshot sends them), each with its revision; unknown keys
// are named as missing. It reads the published catalog lease only.
TEST(GraphicsTemplateCatalogFetch, FetchReturnsTheFullRowsAndNamesMissingKeys) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(installCompact(state));
  const Json fullRow = *catalogRow(state, "test-tile-compact");
  state.setTemplateCatalogByFetch(true);
  const auto fetched = state.fetchTemplateCatalog({{"test-tile-compact", 1}, {"broadcast", 1}, {"no-such-template", 3}});
  EXPECT_EQ(state.snapshot().getNumber("templatesRevision"), double(fetched.revision));
  ASSERT_EQ(2u, fetched.rows.size());
  EXPECT_EQ("test-tile-compact", fetched.rows[0].templateId);
  EXPECT_EQ(fullRow.stringify(), fetched.rows[0].row.stringify()) << "the fetched row is the full catalog row";
  EXPECT_EQ(summaryRow(state, "test-tile-compact")->getNumber("revision"), double(fetched.rows[0].revision));
  EXPECT_EQ("compatibility", fetched.rows[1].row.getString("runtime"));
  ASSERT_EQ(1u, fetched.missing.size());
  EXPECT_EQ("no-such-template", fetched.missing[0].first);
  EXPECT_EQ(3, fetched.missing[0].second);
}

// Measurement: what an opted-in reply carries for the shipped catalog, and what
// one bounded fetch of a full page (8 rows) costs to copy and serialize.
TEST(GraphicsTemplateCatalogFetch, SummarySnapshotBench) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(loadPacks(state));
  state.setTemplateCatalogByFetch(true, 2);  // the WinUI shell reads an omitted templateVersion as 2
  constexpr int runs = 50;
  size_t rows = 0, templateBytes = 0, snapshotBytes = 0, fetchBytes = 0;
  double templatesUs = 0, wholeUs = 0, fetchCopyUs = 0, fetchStringifyUs = 0;
  std::vector<std::pair<std::string, int>> sixteen;
  std::set<std::string> packIds;  // built-in pack rows (templatePacks lists them; the summary no longer says builtIn)
  for (const auto& pack : state.snapshot().get("templatePacks")->asArray())
    for (const auto& id : pack.get("templates")->asArray()) packIds.insert(id.asString());
  for (const auto& row : state.snapshot().get("templates")->asArray())
    if (sixteen.size() < corevideo::graphics::GraphicsTemplateRegistry::kMaxCatalogFetch && packIds.count(row.getString("templateId"))) sixteen.emplace_back(row.getString("templateId"), int(row.getNumber("templateVersion", 2)));  // omitted: 2
  for (int i = 0; i < runs; ++i) {
    const auto snapshot = state.snapshot();
    const auto t1 = std::chrono::steady_clock::now();
    const auto* templates = snapshot.get("templates");
    // The summary plus the two top-level keys it brings.
    templateBytes = templates->stringify().size() + std::string("\"templatesRevision\":000,\"templatesByFetch\":true,").size();
    const auto t2 = std::chrono::steady_clock::now();
    snapshotBytes = snapshot.stringify().size();
    const auto t3 = std::chrono::steady_clock::now();
    const auto fetched = state.fetchTemplateCatalog(sixteen);
    const auto t4 = std::chrono::steady_clock::now();
    Json::Array out;
    for (const auto& entry : fetched.rows) out.emplace_back(Json::Object{{"templateId", entry.templateId}, {"templateVersion", entry.templateVersion},
        {"revision", double(entry.revision)}, {"row", entry.row}});
    fetchBytes = Json(Json::Object{{"type", "graphics-template-catalog-fetch"}, {"templates", Json(std::move(out))}}).stringify().size();
    const auto t5 = std::chrono::steady_clock::now();
    rows = templates->asArray().size();
    templatesUs += std::chrono::duration<double, std::micro>(t2 - t1).count();
    wholeUs += std::chrono::duration<double, std::micro>(t3 - t2).count();
    fetchCopyUs += std::chrono::duration<double, std::micro>(t4 - t3).count();
    fetchStringifyUs += std::chrono::duration<double, std::micro>(t5 - t4).count();
  }
  std::printf("[catalog-summary-bench] rows=%zu summaryBytes=%zu summaryStringifyUs=%.1f snapshotBytes=%zu snapshotStringifyUs=%.1f fetchPageBytes=%zu fetchPageCopyUs=%.1f fetchPageStringifyUs=%.1f (mean of %d)\n",
      rows, templateBytes, templatesUs / runs, snapshotBytes, wholeUs / runs, fetchBytes, fetchCopyUs / runs, fetchStringifyUs / runs, runs);
  EXPECT_LT(templateBytes, 8u * 1024u) << "catalog contribution to every reply";
}

// ---- Round 2 (owner defect 2026-12-02): plates shrink to fit narrow tiles ----
// Coordinator ruling: when neither full nor compact fits a tile's width at its designed size, the compact plate is scaled uniformly so
// its width plus 2 x inset fits, while the scaled name text stays at least 16 px tall (the compact design's name font size x scale;
// plate height x scale >= 24 px when no name layer is known) and the tile is at least 90 px tall. Never stretched or upscaled.
namespace {
// The owner's CoreVideo Tiles 2: 8 people, 9:16 tiles, gutter 1.23 %, margin 4.32 % on a 1920x1080 canvas. The same grid as
// DynamicGalleryLayoutService.BuildRects (the shell's Tiles layout): the best of every column count by tile area.
std::vector<CompositorLayerRect> ownerWall() {
  const double canvas = 16.0 / 9.0, tileAspect = 9.0 / 16.0, gutterY = 0.0123, marginY = 0.0432;
  const double gutterX = gutterY / canvas, marginX = marginY / canvas;
  const int count = 8;
  int bestColumns = 1, bestRows = count; double bestW = 0, bestH = 0;
  for (int columns = 1; columns <= count; ++columns) {
    const int rows = (count + columns - 1) / columns;
    const double aw = 1 - 2 * marginX - (columns - 1) * gutterX, ah = 1 - 2 * marginY - (rows - 1) * gutterY;
    const double w = std::min(aw / columns, (ah / rows) * tileAspect / canvas), h = w * canvas / tileAspect;
    if (w * h > bestW * bestH + 1e-7) { bestColumns = columns; bestRows = rows; bestW = w; bestH = h; }
  }
  std::vector<CompositorLayerRect> rects;
  const double gridH = bestRows * bestH + (bestRows - 1) * gutterY, top = (1 - gridH) / 2;
  for (int row = 0; row < bestRows; ++row) {
    const int inRow = std::min(bestColumns, count - row * bestColumns);
    const double rowW = inRow * bestW + (inRow - 1) * gutterX, left = (1 - rowW) / 2;
    for (int column = 0; column < inRow; ++column)
      rects.push_back({float(left + column * (bestW + gutterX)), float(top + row * (bestH + gutterY)), float(bestW), float(bestH)});
  }
  return rects;
}
// The shipped minimal-line plates (the owner's pack: the fallback): full 560 x 84, compact 400 x 52 with a 32 px name.
const TilePlateSize kPackFull{560, 84};
const TilePlateSize kPackCompact{400, 52};
constexpr double kPackCompactNamePx = 32;
TilePlacement placePack(const CompositorLayerRect& tile, double namePx = kPackCompactNamePx) {
  return corevideo::graphics::placeTileName(tile, kAspect, kPackFull, kPackCompact, anchorAt("lower-left", 16, -16), 0, namePx);
}
}  // namespace

TEST(GraphicsTileNames, TheOwnersWallGetsEightScaledPlates) {
  const auto wall = ownerWall();
  ASSERT_EQ(8u, wall.size());
  for (const auto& tile : wall) {
    const double tileW = double(tile.width) * 1920.0;
    EXPECT_NEAR(273.77, tileW, 0.05);  // 4 x 2 (the owner estimated 199 px for one row of 8; the grid picks two rows of 4)
    const auto placed = placePack(tile);
    ASSERT_EQ(TileVariant::CompactScaled, placed.variant) << "tile " << tileW << " px";
    EXPECT_EQ("shown", placed.state);
    EXPECT_LT(placed.scale, 1.0);
    EXPECT_GE(placed.scale * kPackCompactNamePx, corevideo::graphics::kTileNameScaledMinTextPx);
    // Uniform: width and height together, the width plus both insets inside the tile, anchored lower-left as today.
    EXPECT_NEAR(placed.rect.width * 1920.0 / (400.0 * placed.scale), 1.0, 1e-4);
    EXPECT_NEAR(placed.rect.height * 1080.0 / (52.0 * placed.scale), 1.0, 1e-4);
    EXPECT_LE(placed.rect.width * 1920.0 + 32.0, tileW + 1e-3);
    EXPECT_NEAR(tile.x + 16. / 1920., placed.rect.x, 1e-6);
    EXPECT_NEAR(tile.y + tile.height - 16. / 1080., placed.rect.y + placed.rect.height, 1e-6);
    EXPECT_TRUE(inside(placed.rect, tile));
  }
  // The scale is quantized down to 1/256 (one raster per wall geometry, never one per float wobble): 241.77 / 400 -> 154 / 256.
  EXPECT_NEAR(154.0 / 256.0, placePack(wall[0]).scale, 1e-12);
  EXPECT_STREQ("compact-scaled", corevideo::graphics::tileVariantName(TileVariant::CompactScaled));
}

TEST(GraphicsTileNames, BelowTheTextFloorOrTheHeightFloorItStaysTooSmall) {
  // 120 px wide: (120 - 32) / 400 = 0.22, a 32 px name becomes 7 px: under the 16 px floor.
  const auto narrow = placePack(px(0, 0, 120, 400));
  EXPECT_EQ(TileVariant::None, narrow.variant);
  EXPECT_EQ("too-small", narrow.state);
  // 200 px wide: 0.42 x 32 = 13.4 px, still under the floor (a design with a 40 px name would pass).
  EXPECT_EQ(TileVariant::None, placePack(px(0, 0, 200, 400)).variant);
  EXPECT_EQ(TileVariant::CompactScaled, placePack(px(0, 0, 200, 400), 40).variant);
  // Wide enough to scale, but under 90 px tall: none, as before.
  EXPECT_EQ(TileVariant::None, placePack(px(0, 0, 300, 89)).variant);
  // No identifiable name layer (0): the plate height x scale must reach 24 px. 300 px: 0.67 x 52 = 34.8 px passes; 150 px:
  // 0.295 x 52 = 15.3 px does not.
  EXPECT_EQ(TileVariant::CompactScaled, placePack(px(0, 0, 300, 400), 0).variant);
  EXPECT_EQ(TileVariant::None, placePack(px(0, 0, 150, 400), 0).variant);
}

TEST(GraphicsTileNames, FullAndCompactKeepPriorityAndAreNeverUpscaled) {
  const auto full = placePack(px(0, 0, 960, 540));
  EXPECT_EQ(TileVariant::Full, full.variant);
  EXPECT_NEAR(1.0, full.scale, 1e-12);
  EXPECT_NEAR(560. / 1920., full.rect.width, 1e-6);
  const auto compact = placePack(px(0, 0, 480, 270));
  EXPECT_EQ(TileVariant::Compact, compact.variant);
  EXPECT_NEAR(1.0, compact.scale, 1e-12);
  EXPECT_NEAR(400. / 1920., compact.rect.width, 1e-6);
  // Exactly fitting at the designed size is compact, not scaled (the boundary is on the larger side).
  EXPECT_EQ(TileVariant::Compact, placePack(px(0, 0, 432, 170)).variant);
}

TEST(GraphicsTileNames, AScaledPlateDrawsItsOwnRasterPreparedOnceAndReused) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(plateOnProgram(state));
  // Ada's camera in one tile of the owner's wall (the other seven are people without plates here).
  const auto wall = ownerWall();
  std::vector<CompositorRenderPlanLayer> layers;
  for (size_t i = 0; i < wall.size(); ++i) layers.push_back(video("tile:" + std::to_string(44 + i), std::to_string(44 + i), wall[i]));
  state.observeTiles(planOf(layers), nullptr);
  EXPECT_EQ("shown", tileOfRow(state, "plate-a").getString("state"));
  EXPECT_EQ("compact-scaled", tileOfRow(state, "plate-a").getString("variant"));
  EXPECT_GT(tileOfRow(state, "plate-a").getNumber("scale"), 0.0);
  auto plan = programWith(state, layers);
  auto plates = platesIn(plan);
  ASSERT_EQ(1u, plates.size());
  const auto* plate = plates[0];
  EXPECT_EQ("test-tile-compact", templateOf(*plate));
  EXPECT_TRUE(inside(plate->rect, wall[0]));
  // Drawn at the scaled size (the compact is 400 x 56 at the reference), with its own content identity, so its raster is its own.
  EXPECT_LT(plate->rect.width * 1920.0, 400.0);
  EXPECT_NEAR(plate->rect.width * 1920.0 / 400.0, plate->rect.height * 1080.0 / 56.0, 1e-3);
  const auto scaledHash = plate->overlay.graphicsContentHash;
  // By value: `plan` is reassigned below, and `plate` points into it.
  const auto scaledRect = plate->rect;
  ASSERT_TRUE(plate->overlay.hasGraphicsContentHash);
  EXPECT_EQ(nullptr, plate->graphicsPreparedResource) << "nothing prepared yet at this size";
  // The compositor prepares it once and reports it ready (the draw path's fact): the instance keeps that resource.
  ProgramFrame frame;
  auto resource = std::make_shared<corevideo::graphics::GraphicsPreparedResource>();
  resource->native = std::make_shared<int>(1); resource->contentHash = scaledHash; resource->hasContentHash = true;
  frame.graphicsFacts.push_back({"plate-a", uint64_t(rev(state, "plate-a")), "ready", "", resource});
  const auto before = state.snapshot().stringify();
  state.observe(frame);
  // Adopting the scaled raster is internal: no preparation failure, no snapshot change.
  EXPECT_EQ("ready", rowFor(state, "plate-a").getString("preparation"));
  EXPECT_EQ(before, state.snapshot().stringify());
  // Every later frame draws that same resource and the same content identity: one preparation, reused.
  for (int i = 0; i < 5; ++i) {
    plan = programWith(state, layers);
    plates = platesIn(plan);
    ASSERT_EQ(1u, plates.size());
    EXPECT_EQ(resource, plates[0]->graphicsPreparedResource) << "frame " << i;
    EXPECT_EQ(scaledHash, plates[0]->overlay.graphicsContentHash);
    EXPECT_EQ(scaledRect.width, plates[0]->rect.width);
  }
  // A wide tile goes back to the designed copies and their resources.
  plan = programWith(state, {video("tile:44", "44", px(0, 0, 960, 540)), video("tile:45", "45", px(960, 0, 960, 540))});
  plates = platesIn(plan);
  ASSERT_EQ(1u, plates.size());
  EXPECT_EQ("test-tile-full", templateOf(*plates[0]));
  EXPECT_NE(scaledHash, plates[0]->overlay.graphicsContentHash);
}

// ---- Round 3 (review of the owner fix): scaled plates through moves, fades and a busy Preview ----
namespace {
// Ada (44) in tile `at` of the owner's wall, the other seven tiles held by people without plates; `withAda` false leaves her spot
// empty (a leave inside the scene, nobody moves into it).
std::vector<CompositorRenderPlanLayer> ownerWallLayers(size_t at = 0, bool withAda = true) {
  const auto wall = ownerWall();
  std::vector<CompositorRenderPlanLayer> layers;
  int other = 45;
  for (size_t i = 0; i < wall.size(); ++i) {
    if (i == at) { if (withAda) layers.push_back(video("tile:44", "44", wall[i])); continue; }
    layers.push_back(video("tile:" + std::to_string(other), std::to_string(other), wall[i]));
    ++other;
  }
  return layers;
}
// Draws Ada's plate on the owner's wall once and hands it the compositor's scaled raster (the draw path's fact). Returns that
// resource and the scaled content identity.
std::pair<std::shared_ptr<corevideo::graphics::GraphicsPreparedResource>, std::array<uint8_t, 32>> adoptScaled(GraphicsInstances& state) {
  auto plan = programWith(state, ownerWallLayers());
  auto plates = platesIn(plan);
  if (plates.size() != 1) return {};
  ProgramFrame frame;
  auto resource = std::make_shared<corevideo::graphics::GraphicsPreparedResource>();
  resource->native = std::make_shared<int>(1);
  resource->contentHash = plates[0]->overlay.graphicsContentHash; resource->hasContentHash = true;
  frame.graphicsFacts.push_back({"plate-a", uint64_t(rev(state, "plate-a")), "ready", "", resource});
  state.observe(frame);
  return {resource, plates[0]->overlay.graphicsContentHash};
}
// The compact plate (test-tile-compact, 400 x 56) at the owner's wall scale.
constexpr double kOwnerScale = 154.0 / 256.0;
double plateWidthPx(const CompositorRenderPlanLayer& layer) { return double(layer.rect.width) * 1920.0; }
}  // namespace

// I1: on the frame a scaled plate starts its tile -> solo move (its person becomes the main picture), the fade-out at the old place
// is drawn at the scale it is leaving, from Program's own scaled raster: never at full size, never a fresh copy that evicts it.
TEST(GraphicsTileNames, AScaledPlateMovingToASoloShotFadesOutAtItsScaledSize) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(plateOnProgram(state));
  state.observeTiles(planOf(ownerWallLayers()), nullptr);
  ASSERT_EQ("compact-scaled", tileOfRow(state, "plate-a").getString("variant"));
  const auto [resource, scaledHash] = adoptScaled(state);
  ASSERT_NE(nullptr, resource);
  clock = 1000;
  state.observeTiles(planOf(ownerWallLayers()), nullptr);  // present and settled on the wall
  // Ada fills the frame: a solo shot. The change frame (append before observeTiles has stamped the move) and the first half of the
  // 200 ms S14 fade all draw the old copy at the old place.
  const std::vector<CompositorRenderPlanLayer> solo{video("route:44", "44", {0, 0, 1, 1})};
  for (int step = 0; step <= 4; ++step) {
    clock = 1000 + step * 20.0;  // 0..80 ms: the fade-out half
    const auto plan = programWith(state, solo);
    if (step == 0) state.observeTiles(planOf(solo), nullptr);  // stamps the move after the change frame
    const auto plates = platesIn(plan);
    ASSERT_EQ(1u, plates.size()) << "step " << step;
    EXPECT_EQ("test-tile-compact", templateOf(*plates[0])) << "step " << step;
    EXPECT_EQ(scaledHash, plates[0]->overlay.graphicsContentHash) << "step " << step << ": not the scaled copy";
    EXPECT_NEAR(400.0 * kOwnerScale, plateWidthPx(*plates[0]), 0.5) << "step " << step << ": drawn at a stale scale";
    EXPECT_EQ(resource, plates[0]->graphicsPreparedResource) << "step " << step << ": Program's scaled raster was evicted";
  }
  // After the fade-out half, the solo plate (full) fades in at the frame's lower third.
  clock = 1150;
  const auto afterPlan = programWith(state, solo);
  const auto after = platesIn(afterPlan);
  ASSERT_EQ(1u, after.size());
  EXPECT_EQ("test-tile-full", templateOf(*after[0]));
}

// M3: Preview's scaled copies never evict Program's. Two different Preview wall sizes later, Program still draws the raster it
// adopted, with the same identity and no gap.
TEST(GraphicsTileNames, PreviewWallSizesNeverEvictProgramsScaledRaster) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(plateReady(state));
  ASSERT_TRUE(installFull(state));
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-create", fullPlateBody(sourceBinding(state))))) << reason(state);
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-cue", {{"expectedRevision", rev(state, "plate-a")}}))) << reason(state);
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", rev(state, "plate-a")}}))) << reason(state);
  prepareAll(state, "plate-a", tileFrames());
  ASSERT_GT(rowFor(state, "plate-a").getNumber("programRevision"), 0.0);
  ASSERT_GT(rowFor(state, "plate-a").getNumber("cueRevision"), 0.0);
  const auto [resource, scaledHash] = adoptScaled(state);
  ASSERT_NE(nullptr, resource);
  // Preview: Ada on two other narrow walls in turn (300 and 280 px tiles), each its own scaled copy.
  for (const double width : {300.0, 280.0}) {
    const std::vector<CompositorRenderPlanLayer> narrow{video("tile:45", "45", px(0, 0, width, 400)), video("tile:44", "44", px(width, 0, width, 400))};
    const auto previewPlan = programWith(state, narrow, true);
    const auto preview = platesIn(previewPlan);
    ASSERT_EQ(1u, preview.size()) << width;
    EXPECT_NE(scaledHash, preview[0]->overlay.graphicsContentHash) << width;
  }
  const auto programPlan = programWith(state, ownerWallLayers());
  const auto program = platesIn(programPlan);
  ASSERT_EQ(1u, program.size());
  EXPECT_EQ(scaledHash, program[0]->overlay.graphicsContentHash);
  EXPECT_EQ(resource, program[0]->graphicsPreparedResource) << "Preview evicted Program's scaled raster";
}

// M4: a scaled plate's presence fades (a person leaves the wall, then comes back, inside one scene) draw the scaled copy at the
// scaled size on every frame.
TEST(GraphicsTileNames, AScaledPlateFadesInAndOutAtItsScaledSize) {
  double clock = 0;
  GraphicsInstances state{"test-core", [&clock] { return clock; }};
  ASSERT_TRUE(plateOnProgram(state));
  state.observeTiles(planOf(ownerWallLayers()), nullptr);
  const auto [resource, scaledHash] = adoptScaled(state);
  ASSERT_NE(nullptr, resource);
  clock = 1000;
  state.observeTiles(planOf(ownerWallLayers()), nullptr);
  // Ada leaves the wall: her plate fades out where it was, over 200 ms.
  const auto without = ownerWallLayers(0, false);
  state.observeTiles(planOf(without), nullptr);
  int fadingFrames = 0;
  for (int step = 1; step < 8; ++step) {  // 25..175 ms into the 200 ms fade
    clock = 1000 + step * 25.0;
    const auto platesPlan = programWith(state, without);
    const auto plates = platesIn(platesPlan);
    if (plates.empty()) continue;
    ++fadingFrames;
    EXPECT_EQ(scaledHash, plates[0]->overlay.graphicsContentHash) << "fade-out step " << step;
    EXPECT_NEAR(400.0 * kOwnerScale, plateWidthPx(*plates[0]), 0.5) << "fade-out step " << step;
    EXPECT_EQ(resource, plates[0]->graphicsPreparedResource) << "fade-out step " << step;
    EXPECT_LT(plates[0]->opacity, 1.0f) << "fade-out step " << step;
  }
  EXPECT_GE(fadingFrames, 6) << "the fade-out was not drawn";
  clock = 1500;
  state.observeTiles(planOf(without), nullptr);
  EXPECT_TRUE(platesIn(programWith(state, without)).empty());
  // She comes back: the plate fades in on her tile, scaled, over 200 ms.
  state.observeTiles(planOf(ownerWallLayers()), nullptr);
  for (int step = 1; step < 8; ++step) {  // 25..175 ms into the fade-in (at 0 ms it is fully transparent and not drawn)
    clock = 1500 + step * 25.0;
    const auto platesPlan = programWith(state, ownerWallLayers());
    const auto plates = platesIn(platesPlan);
    ASSERT_EQ(1u, plates.size()) << "fade-in step " << step;
    EXPECT_EQ(scaledHash, plates[0]->overlay.graphicsContentHash) << "fade-in step " << step;
    EXPECT_NEAR(400.0 * kOwnerScale, plateWidthPx(*plates[0]), 0.5) << "fade-in step " << step;
    EXPECT_EQ(resource, plates[0]->graphicsPreparedResource) << "fade-in step " << step;
  }
}

// M5: a ready fact for a scaled copy this plate no longer caches (a raster that finished after its geometry changed) is ignored,
// never read as the draft's preparation failing.
TEST(GraphicsTileNames, ALateReadyForARetiredScaledCopyIsNotADraftFailure) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(plateOnProgram(state));
  const auto firstPlan = programWith(state, ownerWallLayers());
  const auto first = platesIn(firstPlan);
  ASSERT_EQ(1u, first.size());
  const auto retired = first[0]->overlay.graphicsContentHash;
  // Program moves to two other narrow geometries: the first copy leaves the cache.
  for (const double width : {300.0, 280.0}) {
    const std::vector<CompositorRenderPlanLayer> narrow{video("tile:45", "45", px(0, 0, width, 400)), video("tile:44", "44", px(width, 0, width, 400))};
    ASSERT_EQ(1u, platesIn(programWith(state, narrow)).size());
  }
  ProgramFrame frame;
  auto resource = std::make_shared<corevideo::graphics::GraphicsPreparedResource>();
  // A real (D3D11) resource, so the draft path's "ready without a matching resource" check would see it, as in production.
  resource->backend = corevideo::graphics::GraphicsPreparedResource::Backend::D3D11; resource->deviceIdentity = 1;
  resource->width = 240; resource->height = 31;
  resource->native = std::make_shared<int>(1); resource->contentHash = retired; resource->hasContentHash = true;
  frame.graphicsFacts.push_back({"plate-a", uint64_t(rev(state, "plate-a")), "ready", "", resource});
  state.observe(frame);
  EXPECT_EQ("ready", rowFor(state, "plate-a").getString("preparation"));
  EXPECT_EQ("", rowFor(state, "plate-a").getString("warning"));
}


// ---- Round 4 (re-review N1, N2) ----
// N1: Program and Preview on the same wall geometry hold the same scaled identity in their two slots; the compositor's ready fact
// is adopted by both, so both passes draw the scaled plate from the prepared raster (never a null resource on Preview).
TEST(GraphicsTileNames, ProgramAndPreviewOnTheSameWallBothDrawThePreparedScaledRaster) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(plateReady(state));
  ASSERT_TRUE(installFull(state));
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-create", fullPlateBody(sourceBinding(state))))) << reason(state);
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-cue", {{"expectedRevision", rev(state, "plate-a")}}))) << reason(state);
  ASSERT_TRUE(state.apply(requestFor("plate-a", "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", rev(state, "plate-a")}}))) << reason(state);
  prepareAll(state, "plate-a", tileFrames());
  // Both passes on the owner's wall: each slot builds its copy, with the same identity.
  const auto programPlan = programWith(state, ownerWallLayers());
  const auto program = platesIn(programPlan);
  const auto previewPlan = programWith(state, ownerWallLayers(), true);
  const auto preview = platesIn(previewPlan);
  ASSERT_EQ(1u, program.size());
  ASSERT_EQ(1u, preview.size());
  ASSERT_EQ(program[0]->overlay.graphicsContentHash, preview[0]->overlay.graphicsContentHash);
  ProgramFrame frame;
  auto resource = std::make_shared<corevideo::graphics::GraphicsPreparedResource>();
  resource->native = std::make_shared<int>(1);
  resource->contentHash = program[0]->overlay.graphicsContentHash; resource->hasContentHash = true;
  frame.graphicsFacts.push_back({"plate-a", uint64_t(rev(state, "plate-a")), "ready", "", resource});
  state.observe(frame);
  const auto programAfterPlan = programWith(state, ownerWallLayers());
  const auto programAfter = platesIn(programAfterPlan);
  const auto previewAfterPlan = programWith(state, ownerWallLayers(), true);
  const auto previewAfter = platesIn(previewAfterPlan);
  ASSERT_EQ(1u, programAfter.size());
  ASSERT_EQ(1u, previewAfter.size());
  EXPECT_EQ(resource, programAfter[0]->graphicsPreparedResource) << "Program's slot did not adopt the prepared raster";
  EXPECT_EQ(resource, previewAfter[0]->graphicsPreparedResource) << "Preview's slot never adopted the prepared raster";
}

// N2: a fact that names a retired scaled copy only by its requested identity (no resource: preparing or failed) is ignored too.
TEST(GraphicsTileNames, ARequestedOnlyFactForARetiredScaledCopyIsIgnored) {
  GraphicsInstances state{"test-core"};
  ASSERT_TRUE(plateOnProgram(state));
  const auto firstPlan = programWith(state, ownerWallLayers());
  const auto first = platesIn(firstPlan);
  ASSERT_EQ(1u, first.size());
  const auto retired = first[0]->overlay.graphicsContentHash;
  for (const double width : {300.0, 280.0}) {
    const std::vector<CompositorRenderPlanLayer> narrow{video("tile:45", "45", px(0, 0, width, 400)), video("tile:44", "44", px(width, 0, width, 400))};
    ASSERT_EQ(1u, platesIn(programWith(state, narrow)).size());
  }
  for (const char* stateName : {"failed", "preparing"}) {
    ProgramFrame frame;
    frame.graphicsFacts.push_back({"plate-a", uint64_t(rev(state, "plate-a")), stateName, "raster failed", nullptr, retired, true});
    state.observe(frame);
    EXPECT_EQ("ready", rowFor(state, "plate-a").getString("preparation")) << stateName;
    EXPECT_EQ("", rowFor(state, "plate-a").getString("warning")) << stateName;
  }
}
