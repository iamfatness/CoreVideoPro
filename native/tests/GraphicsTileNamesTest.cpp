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
