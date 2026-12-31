#include "graphics/GraphicsInstances.h"
#include "graphics/GraphicsSlots.h"
#include "graphics/GraphicsTemplate.h"
#include "gtest/gtest.h"
#include "GraphicsRegistryBusyRetry.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using corevideo::graphics::GraphicsInstances;
using corevideo::modules::ProgramFrame;
using corevideo::rpc::Json;

namespace {
Json requestFor(const std::string& instanceId, const std::string& type, Json::Object fields = {}) {
  fields["schemaVersion"] = 1;
  static int sequence = 0;
  fields["requestId"] = "slots-request-" + std::to_string(++sequence);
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
const Json& lastResult(const GraphicsInstances& state) { return *state.snapshot().get("lastResult"); }
std::string reason(const GraphicsInstances& state) { return lastResult(state).getString("reason"); }

// Creates a compact-solid global instance with an instant entrance and a 200 ms
// fade exit, and prepares it. An empty slot leaves the field out (absent = free).
bool createSlotted(GraphicsInstances& state, const std::string& id, const std::string& slot,
                   bool stack = false, const std::string& group = "", bool prepare = true) {
  Json::Object body{{"templateId", "compact-solid"}, {"templateVersion", 1}, {"scope", "global"},
      {"fields", Json::Object{{"name", id}}},
      {"animations", Json::Object{
          {"in", Json::Object{{"type", "none"}, {"direction", "left"}, {"easing", "linear"}, {"durationMs", 0}}},
          {"out", Json::Object{{"type", "fade"}, {"direction", "left"}, {"easing", "linear"}, {"durationMs", 200}}}}}};
  if (!slot.empty()) body["slot"] = slot;
  if (stack) body["stack"] = true;
  if (!group.empty()) body["slotGroup"] = group;
  if (!state.apply(requestFor(id, "graphics-instance-create", std::move(body)))) return false;
  if (prepare) readyFor(state, id, uint64_t(rev(state, id)));
  return true;
}
bool showFor(GraphicsInstances& state, const std::string& id) {
  return state.apply(requestFor(id, "graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", rev(state, id)}}));
}
// The compositor reports the first draw of every Program revision, so an
// instant entrance publishes "on-air" rather than "entering".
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
}  // namespace

TEST(GraphicsSlots, AbsentSlotIsFreeSoTwoLowerThirdsStillStack) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "a", "")); ASSERT_TRUE(createSlotted(state, "b", ""));
  ASSERT_TRUE(showFor(state, "a")); ASSERT_TRUE(showFor(state, "b"));
  EXPECT_EQ(nullptr, lastResult(state).get("replacedInstanceIds"));
  drawProgram(state);
  EXPECT_EQ("on-air", rowFor(state, "a").getString("visibility"));
  EXPECT_EQ("on-air", rowFor(state, "b").getString("visibility"));
  EXPECT_EQ("free", rowFor(state, "a").getString("slot"));
  EXPECT_EQ("", rowFor(state, "a").getString("occupiedSlot"));
  EXPECT_EQ(Ids{}, occupancy(state, "lower-third"));
}

TEST(GraphicsSlots, SecondLowerThirdReplacesTheFirstUsingItsOwnExit) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "a", "lower-third")); ASSERT_TRUE(createSlotted(state, "b", "lower-third"));
  ASSERT_TRUE(showFor(state, "a")); drawProgram(state);
  EXPECT_EQ(Ids{"a"}, occupancy(state, "lower-third"));
  ASSERT_TRUE(showFor(state, "b"));
  EXPECT_EQ(Ids{"a"}, ids(lastResult(state).get("replacedInstanceIds")));
  EXPECT_EQ(nullptr, lastResult(state).get("suspendedInstanceIds"));
  drawProgram(state);
  EXPECT_EQ("exiting", rowFor(state, "a").getString("visibility"));
  EXPECT_EQ("on-air", rowFor(state, "b").getString("visibility"));
  EXPECT_EQ(Ids{"b"}, occupancy(state, "lower-third"));
  EXPECT_EQ("lower-third", rowFor(state, "b").getString("occupiedSlot"));
  // The operation record carries the replacement too.
  const auto& operations = state.snapshot().get("operations")->asArray();
  ASSERT_FALSE(operations.empty());
  EXPECT_EQ(Ids{"a"}, ids(operations.back().get("replacedInstanceIds")));
  now = 250;
  state.observe(ProgramFrame{});
  EXPECT_EQ("hidden", rowFor(state, "a").getString("visibility"));
  EXPECT_EQ("b", rowFor(state, "a").getString("replacedBy"));
  EXPECT_EQ("", rowFor(state, "a").getString("occupiedSlot"));
  EXPECT_EQ(Ids{"b"}, occupancy(state, "lower-third"));
}

TEST(GraphicsSlots, BugAndClockCoexist) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "bug", "corner-tr")); ASSERT_TRUE(createSlotted(state, "clock", "clock"));
  ASSERT_TRUE(showFor(state, "bug")); ASSERT_TRUE(showFor(state, "clock"));
  EXPECT_EQ(nullptr, lastResult(state).get("replacedInstanceIds"));
  drawProgram(state);
  EXPECT_EQ("on-air", rowFor(state, "bug").getString("visibility"));
  EXPECT_EQ("on-air", rowFor(state, "clock").getString("visibility"));
  EXPECT_EQ(Ids{"bug"}, occupancy(state, "corner-tr"));
  EXPECT_EQ(Ids{"clock"}, occupancy(state, "clock"));
}

TEST(GraphicsSlots, StackInsteadNeitherReplacesNorIsReplaced) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "a", "lower-third"));
  ASSERT_TRUE(createSlotted(state, "s", "lower-third", true));
  ASSERT_TRUE(createSlotted(state, "b", "lower-third"));
  ASSERT_TRUE(showFor(state, "a")); ASSERT_TRUE(showFor(state, "s"));
  EXPECT_EQ(nullptr, lastResult(state).get("replacedInstanceIds"));
  ASSERT_TRUE(showFor(state, "b"));
  EXPECT_EQ(Ids{"a"}, ids(lastResult(state).get("replacedInstanceIds")));
  drawProgram(state);
  EXPECT_EQ("on-air", rowFor(state, "s").getString("visibility"));
  EXPECT_EQ("exiting", rowFor(state, "a").getString("visibility"));
  EXPECT_EQ(Ids{"b"}, occupancy(state, "lower-third"));
  EXPECT_EQ("lower-third", rowFor(state, "s").getString("slot"));
  EXPECT_TRUE(rowFor(state, "s").get("stack")->asBool());
  EXPECT_EQ("", rowFor(state, "s").getString("occupiedSlot"));
}

TEST(GraphicsSlots, SlotChangeOnAnOnAirInstanceWaitsForItsNextShow) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "a", "lower-third"));
  ASSERT_TRUE(showFor(state, "a")); drawProgram(state);
  const auto revision = rev(state, "a");
  const auto program = rowFor(state, "a").getNumber("programRevision");
  ASSERT_TRUE(state.apply(requestFor("a", "graphics-instance-update", {{"target", "cue"}, {"slot", "free"}, {"expectedRevision", revision}})));
  EXPECT_EQ("graphics-slot-metadata-updated", reason(state));
  EXPECT_EQ(Ids{"a"}, occupancy(state, "lower-third"));
  EXPECT_EQ(revision, rev(state, "a"));
  EXPECT_EQ(program, rowFor(state, "a").getNumber("programRevision"));
  EXPECT_EQ("free", rowFor(state, "a").getString("slot"));
  EXPECT_EQ("on-air", rowFor(state, "a").getString("visibility"));
}

TEST(GraphicsSlots, SlotMetadataMixedWithFieldsIsRefused) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "a", "lower-third"));
  EXPECT_FALSE(state.apply(requestFor("a", "graphics-instance-update", {{"target", "cue"}, {"slot", "free"},
      {"fields", Json::Object{{"name", "Other"}}}, {"expectedRevision", rev(state, "a")}})));
  EXPECT_EQ("graphics-slot-metadata-must-be-separate", reason(state));
  EXPECT_FALSE(state.apply(requestFor("a", "graphics-instance-update", {{"target", "cue"}, {"stack", true},
      {"label", "Guest"}, {"expectedRevision", rev(state, "a")}})));
  EXPECT_EQ("graphics-slot-metadata-must-be-separate", reason(state));
  EXPECT_FALSE(state.apply(requestFor("a", "graphics-instance-update", {{"target", "program"}, {"slot", "free"},
      {"expectedRevision", rev(state, "a")}})));
  EXPECT_EQ("graphics-slot-metadata-must-be-separate", reason(state));
  EXPECT_EQ("lower-third", rowFor(state, "a").getString("slot"));
}

TEST(GraphicsSlots, SlotGroupOutsideTileNamesIsRefused) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  EXPECT_FALSE(createSlotted(state, "a", "lower-third", false, "guests"));
  EXPECT_EQ("invalid-slot-group", reason(state));
  EXPECT_FALSE(createSlotted(state, "b", "", false, "guests"));
  EXPECT_EQ("invalid-slot-group", reason(state));
  EXPECT_FALSE(createSlotted(state, "c", "tile-names", false, std::string(65, 'g')));
  EXPECT_EQ("invalid-slot-group", reason(state));
  ASSERT_TRUE(createSlotted(state, "d", "tile-names", false, "guests"));
  EXPECT_EQ("guests", rowFor(state, "d").getString("slotGroup"));
}

TEST(GraphicsSlots, UnknownSlotIsRefused) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  EXPECT_FALSE(createSlotted(state, "a", "lower-fourth"));
  EXPECT_EQ("invalid-slot", reason(state));
  EXPECT_FALSE(state.apply(requestFor("b", "graphics-instance-create", {{"templateId", "compact-solid"},
      {"templateVersion", 1}, {"scope", "global"}, {"fields", Json::Object{{"name", "b"}}}, {"stack", "yes"}})));
  EXPECT_EQ("invalid-slot", reason(state));
}

TEST(GraphicsSlots, ReshowingTheOccupantReplacesNothing) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "a", "lower-third"));
  ASSERT_TRUE(showFor(state, "a"));
  ASSERT_TRUE(showFor(state, "a"));
  EXPECT_EQ(nullptr, lastResult(state).get("replacedInstanceIds"));
  EXPECT_EQ(Ids{"a"}, occupancy(state, "lower-third"));
}

TEST(GraphicsSlots, TileNamesGroupReplacesOnlyAnotherGroup) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "g1", "tile-names", false, "one"));
  ASSERT_TRUE(createSlotted(state, "g2", "tile-names", false, "one"));
  ASSERT_TRUE(createSlotted(state, "h1", "tile-names", false, "two"));
  ASSERT_TRUE(showFor(state, "g1")); ASSERT_TRUE(showFor(state, "g2"));
  EXPECT_EQ(nullptr, lastResult(state).get("replacedInstanceIds"));
  EXPECT_EQ((Ids{"g1", "g2"}), occupancy(state, "tile-names"));
  ASSERT_TRUE(showFor(state, "h1"));
  EXPECT_EQ((Ids{"g1", "g2"}), ids(lastResult(state).get("replacedInstanceIds")));
  EXPECT_EQ(Ids{"h1"}, occupancy(state, "tile-names"));
}

TEST(GraphicsSlots, SnapshotCarriesEveryNonFreeSlotAndOverlapSettings) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  const auto* slots = state.snapshot().get("slots");
  ASSERT_NE(nullptr, slots);
  EXPECT_EQ("overlap", slots->getString("replaceTiming"));
  EXPECT_TRUE(slots->get("lowerThirdSuspendsTileNames")->asBool());
  EXPECT_FALSE(slots->get("configured")->asBool());
  EXPECT_EQ(0., slots->getNumber("revision"));
  const auto& table = slots->get("occupancy")->asObject();
  EXPECT_EQ(10u, table.size());
  for (const auto* name : {"lower-third", "tile-names", "corner-tl", "corner-tr", "corner-bl", "corner-br",
                           "scoreboard", "ticker", "clock", "full-screen"})
    EXPECT_EQ(Ids{}, occupancy(state, name)) << name;
  EXPECT_FALSE(table.count("free"));
}

TEST(GraphicsSlots, HiddenOrClearedOccupantReleasesItsSlot) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "a", "lower-third")); ASSERT_TRUE(createSlotted(state, "b", "lower-third"));
  ASSERT_TRUE(showFor(state, "a"));
  ASSERT_TRUE(state.apply(requestFor("a", "graphics-instance-trigger", {{"action", "clear"}, {"expectedRevision", rev(state, "a")}})));
  EXPECT_EQ(Ids{}, occupancy(state, "lower-third"));
  ASSERT_TRUE(showFor(state, "b"));
  EXPECT_EQ(nullptr, lastResult(state).get("replacedInstanceIds"));
  ASSERT_TRUE(state.apply(requestFor("all", "graphics-program-clear", {{"channel", "all"}})));
  EXPECT_EQ(Ids{}, occupancy(state, "lower-third"));
  EXPECT_EQ("", rowFor(state, "b").getString("occupiedSlot"));
}

TEST(GraphicsSlots, CuedLowerThirdClaimsItsSlotOnlyWhenTaken) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "a", "lower-third")); ASSERT_TRUE(createSlotted(state, "b", "lower-third"));
  ASSERT_TRUE(showFor(state, "a"));
  ASSERT_TRUE(state.apply(requestFor("b", "graphics-instance-cue", {{"expectedRevision", rev(state, "b")}})));
  EXPECT_EQ(Ids{"a"}, occupancy(state, "lower-third"));
  state.promoteCuedForTake();
  EXPECT_EQ(Ids{"b"}, occupancy(state, "lower-third"));
  EXPECT_EQ("b", rowFor(state, "a").getString("replacedBy"));
}

// --- Task 1 review fixes: automation, stale pending Shows, reporting ---
namespace {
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
// Two guests (zoom:44 and zoom:45) on the source catalog; one Automatic,
// armed rule per lower third, each filtered to its own guest.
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
// One Program frame in which the named guests were drawn (rules qualify subjects on native draw).
void guestsDrawn(GraphicsInstances& state, std::initializer_list<const char*> participants) {
  ProgramFrame frame; frame.frameNumber = 1; frame.gpuComposed = true;
  for (const auto* id : participants) frame.graphicsFacts.push_back({std::string("source:") + id, 1, "source-draw-submitted", ""});
  state.observe(frame);
}
// An automation Show edits the draft (new revision) and waits for it: prepare it.
void prepareCurrent(GraphicsInstances& state, const std::string& id) { readyFor(state, id, uint64_t(rev(state, id))); }
bool held(const GraphicsInstances& state, const std::string& id) {
  for (const auto& item : state.snapshot().get("automation")->get("heldInstances")->asArray())
    if (item.asString() == id) return true;
  return false;
}
}  // namespace

TEST(GraphicsSlots, AutomationReplaceDoesNotDisableTheEvictedRule) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "a", "lower-third")); ASSERT_TRUE(createSlotted(state, "b", "lower-third"));
  armTwoGuestRules(state);
  guestsDrawn(state, {"44"});
  ASSERT_TRUE(rowFor(state, "a").get("showPending")->asBool());
  prepareCurrent(state, "a");
  EXPECT_EQ(Ids{"a"}, occupancy(state, "lower-third"));
  const auto activation = state.snapshot().get("automation")->getNumber("activationRevision");
  guestsDrawn(state, {"44", "45"});
  prepareCurrent(state, "b");
  EXPECT_EQ(Ids{"b"}, occupancy(state, "lower-third"));
  EXPECT_EQ("b", rowFor(state, "a").getString("replacedBy"));
  EXPECT_EQ("automation", rowFor(state, "a").getString("replacedVia"));
  // The replaced rule is not held and arming was not disturbed.
  EXPECT_FALSE(held(state, "a"));
  EXPECT_EQ(activation, state.snapshot().get("automation")->getNumber("activationRevision"));
}

TEST(GraphicsSlots, AutomationNeverEvictsAnOperatorGraphic) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "a", "lower-third")); ASSERT_TRUE(createSlotted(state, "b", "lower-third"));
  ASSERT_TRUE(createSlotted(state, "op", "lower-third"));
  armTwoGuestRules(state);
  ASSERT_TRUE(showFor(state, "op"));
  guestsDrawn(state, {"44"});
  prepareCurrent(state, "a");
  EXPECT_EQ(Ids{"op"}, occupancy(state, "lower-third"));
  EXPECT_EQ(0., rowFor(state, "a").getNumber("programRevision"));
  EXPECT_FALSE(rowFor(state, "a").get("showPending")->asBool());
  EXPECT_EQ("graphics-slot-held-by-operator-graphic", rowFor(state, "a").getString("slotRefusal"));
  EXPECT_EQ("", rowFor(state, "op").getString("replacedBy"));
  drawProgram(state);
  EXPECT_EQ("on-air", rowFor(state, "op").getString("visibility"));
  // An operator Show of `a` is an explicit choice: it replaces `op`.
  ASSERT_TRUE(showFor(state, "a"));
  EXPECT_EQ(Ids{"op"}, ids(lastResult(state).get("replacedInstanceIds")));
  EXPECT_EQ("", rowFor(state, "a").getString("slotRefusal"));
}

TEST(GraphicsSlots, EvictionsAreReportedInInstanceState) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "a", "lower-third")); ASSERT_TRUE(createSlotted(state, "b", "lower-third"));
  ASSERT_TRUE(createSlotted(state, "c", "lower-third", false, "", false));
  ASSERT_TRUE(showFor(state, "a")); ASSERT_TRUE(showFor(state, "b"));
  EXPECT_EQ("b", rowFor(state, "a").getString("replacedBy"));
  EXPECT_EQ("operator", rowFor(state, "a").getString("replacedVia"));
  // A pending Show requested after b went up is the newest intent: it replaces b when ready.
  ASSERT_TRUE(showFor(state, "c"));
  EXPECT_TRUE(rowFor(state, "c").get("showPending")->asBool());
  prepareCurrent(state, "c");
  EXPECT_EQ(Ids{"c"}, occupancy(state, "lower-third"));
  EXPECT_EQ("c", rowFor(state, "b").getString("replacedBy"));
  EXPECT_EQ("pending-show", rowFor(state, "b").getString("replacedVia"));
  // Presenting again clears the report.
  now = 300; state.observe(ProgramFrame{});
  ASSERT_TRUE(showFor(state, "a"));
  EXPECT_EQ("", rowFor(state, "a").getString("replacedBy"));
  EXPECT_EQ("", rowFor(state, "a").getString("replacedVia"));
}

TEST(GraphicsSlots, AStalePendingShowNeverEvictsANewerGraphic) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "a", "lower-third", false, "", false));
  ASSERT_TRUE(createSlotted(state, "b", "lower-third"));
  ASSERT_TRUE(showFor(state, "a"));
  EXPECT_TRUE(rowFor(state, "a").get("showPending")->asBool());
  ASSERT_TRUE(showFor(state, "b"));
  prepareCurrent(state, "a");
  EXPECT_EQ(Ids{"b"}, occupancy(state, "lower-third"));
  EXPECT_EQ(0., rowFor(state, "a").getNumber("programRevision"));
  EXPECT_FALSE(rowFor(state, "a").get("showPending")->asBool());
  EXPECT_EQ("graphics-show-superseded-by-newer-graphic", rowFor(state, "a").getString("slotRefusal"));
  EXPECT_EQ("", rowFor(state, "b").getString("replacedBy"));
  drawProgram(state);
  EXPECT_EQ("on-air", rowFor(state, "b").getString("visibility"));
}

TEST(GraphicsSlots, ShowDuringAnExitDoesNotReplaceTheExitingGraphicAgain) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "a", "lower-third")); ASSERT_TRUE(createSlotted(state, "b", "lower-third"));
  ASSERT_TRUE(showFor(state, "a")); drawProgram(state);
  ASSERT_TRUE(state.apply(requestFor("a", "graphics-instance-trigger", {{"action", "hide"}, {"expectedRevision", rev(state, "a")}})));
  EXPECT_EQ("exiting", rowFor(state, "a").getString("visibility"));
  EXPECT_EQ(Ids{}, occupancy(state, "lower-third"));
  ASSERT_TRUE(showFor(state, "b"));
  EXPECT_EQ(nullptr, lastResult(state).get("replacedInstanceIds"));
  EXPECT_EQ("", rowFor(state, "a").getString("replacedBy"));
  EXPECT_EQ(Ids{"b"}, occupancy(state, "lower-third"));
}

TEST(GraphicsSlots, LeavingTileNamesDropsTheGroup) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "g", "tile-names", false, "guests"));
  ASSERT_TRUE(state.apply(requestFor("g", "graphics-instance-update", {{"target", "cue"}, {"slot", "lower-third"}, {"expectedRevision", rev(state, "g")}})));
  EXPECT_EQ("lower-third", rowFor(state, "g").getString("slot"));
  EXPECT_EQ("", rowFor(state, "g").getString("slotGroup"));
  EXPECT_FALSE(state.apply(requestFor("g", "graphics-instance-update", {{"target", "cue"}, {"slotGroup", "guests"}, {"expectedRevision", rev(state, "g")}})));
  EXPECT_EQ("invalid-slot-group", reason(state));
}

// ---- Suspended state (P2 Task 2, spec 6.2) ----
namespace {
bool hideFor(GraphicsInstances& state, const std::string& id) {
  return state.apply(requestFor(id, "graphics-instance-trigger", {{"action", "hide"}, {"expectedRevision", rev(state, id)}}));
}
std::string visibility(const GraphicsInstances& state, const std::string& id) {
  return rowFor(state, id).getString("visibility");
}
Ids suspendedBy(const GraphicsInstances& state, const std::string& id) {
  return ids(rowFor(state, id).get("suspendedBy"));
}
bool hasLayerFor(const GraphicsInstances& state, const std::string& id) {
  corevideo::modules::CompositorRenderPlan plan;
  state.append(plan, false);
  for (const auto& layer : plan.layers) if (layer.graphicsInstanceId == id) return true;
  return false;
}
}  // namespace

TEST(GraphicsSlots, FullScreenSuspendsLowerThirdAndRestoresItWhenItHides) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "lt", "lower-third")); ASSERT_TRUE(createSlotted(state, "fs", "full-screen"));
  ASSERT_TRUE(showFor(state, "lt")); drawProgram(state);
  const double r = rowFor(state, "lt").getNumber("programRevision");
  ASSERT_GT(r, 0.);
  ASSERT_TRUE(showFor(state, "fs"));
  EXPECT_EQ(Ids{"lt"}, ids(lastResult(state).get("suspendedInstanceIds")));
  EXPECT_EQ(nullptr, lastResult(state).get("replacedInstanceIds"));
  drawProgram(state);
  EXPECT_EQ("exiting", visibility(state, "lt"));
  now = 250; state.observe(ProgramFrame{});
  EXPECT_EQ("suspended", visibility(state, "lt"));
  EXPECT_EQ(r, rowFor(state, "lt").getNumber("programRevision"));
  EXPECT_EQ(Ids{"fs"}, suspendedBy(state, "lt"));
  EXPECT_EQ(Ids{"lt"}, occupancy(state, "lower-third"));  // held, not removed
  EXPECT_FALSE(hasLayerFor(state, "lt"));
  now = 1000;
  ASSERT_TRUE(hideFor(state, "fs"));
  EXPECT_EQ("on-air", visibility(state, "lt"));
  EXPECT_EQ(Ids{}, suspendedBy(state, "lt"));
  EXPECT_EQ(r, rowFor(state, "lt").getNumber("programRevision"));
  EXPECT_TRUE(hasLayerFor(state, "lt"));
}

TEST(GraphicsSlots, FullScreenSuspendsTileNamesGroup) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "t1", "tile-names", false, "tn"));
  ASSERT_TRUE(createSlotted(state, "t2", "tile-names", false, "tn"));
  ASSERT_TRUE(createSlotted(state, "fs", "full-screen"));
  ASSERT_TRUE(showFor(state, "t1")); ASSERT_TRUE(showFor(state, "t2")); drawProgram(state);
  ASSERT_TRUE(showFor(state, "fs"));
  EXPECT_EQ((Ids{"t1", "t2"}), ids(lastResult(state).get("suspendedInstanceIds")));
  drawProgram(state);
  now = 250; state.observe(ProgramFrame{});
  EXPECT_EQ("suspended", visibility(state, "t1"));
  EXPECT_EQ("suspended", visibility(state, "t2"));
  now = 1000;
  ASSERT_TRUE(hideFor(state, "fs"));
  EXPECT_EQ("on-air", visibility(state, "t1"));
  EXPECT_EQ("on-air", visibility(state, "t2"));
}

TEST(GraphicsSlots, ALowerThirdShownUnderAFullScreenStaysSuspended) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "fs", "full-screen")); ASSERT_TRUE(createSlotted(state, "lt", "lower-third"));
  ASSERT_TRUE(showFor(state, "fs")); drawProgram(state);
  ASSERT_TRUE(showFor(state, "lt"));
  EXPECT_EQ(Ids{"lt"}, ids(lastResult(state).get("suspendedInstanceIds")));
  EXPECT_EQ("suspended", visibility(state, "lt"));
  EXPECT_EQ(Ids{"fs"}, suspendedBy(state, "lt"));
  EXPECT_EQ(rev(state, "lt"), rowFor(state, "lt").getNumber("programRevision"));
  EXPECT_FALSE(hasLayerFor(state, "lt"));
  EXPECT_TRUE(hasLayerFor(state, "fs"));
  // It enters for the first time when the Full screen hides.
  now = 1000;
  ASSERT_TRUE(hideFor(state, "fs"));
  EXPECT_TRUE(hasLayerFor(state, "lt"));
  EXPECT_EQ(Ids{}, suspendedBy(state, "lt"));
}

TEST(GraphicsSlots, ReplacingAFullScreenTransfersSuspensions) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "lt", "lower-third"));
  ASSERT_TRUE(createSlotted(state, "fs1", "full-screen")); ASSERT_TRUE(createSlotted(state, "fs2", "full-screen"));
  ASSERT_TRUE(showFor(state, "lt")); drawProgram(state);
  ASSERT_TRUE(showFor(state, "fs1")); drawProgram(state);
  now = 250; state.observe(ProgramFrame{});
  ASSERT_EQ("suspended", visibility(state, "lt"));
  ASSERT_TRUE(showFor(state, "fs2"));
  EXPECT_EQ(Ids{"fs1"}, ids(lastResult(state).get("replacedInstanceIds")));
  EXPECT_EQ(Ids{"fs2"}, suspendedBy(state, "lt"));
  EXPECT_EQ("suspended", visibility(state, "lt"));
  EXPECT_FALSE(hasLayerFor(state, "lt"));  // no flicker
  now = 600; state.observe(ProgramFrame{});
  EXPECT_EQ("suspended", visibility(state, "lt"));
}

TEST(GraphicsSlots, LowerThirdSuspendsTileNamesByDefaultAndRestoresThem) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "t1", "tile-names", false, "tn")); ASSERT_TRUE(createSlotted(state, "lt", "lower-third"));
  ASSERT_TRUE(showFor(state, "t1")); drawProgram(state);
  ASSERT_TRUE(showFor(state, "lt"));
  EXPECT_EQ(Ids{"t1"}, ids(lastResult(state).get("suspendedInstanceIds")));
  EXPECT_EQ(nullptr, lastResult(state).get("replacedInstanceIds"));
  drawProgram(state);
  now = 250; state.observe(ProgramFrame{});
  EXPECT_EQ("suspended", visibility(state, "t1"));
  EXPECT_EQ(Ids{"lt"}, suspendedBy(state, "t1"));
  now = 1000;
  ASSERT_TRUE(hideFor(state, "lt"));
  EXPECT_EQ("on-air", visibility(state, "t1"));
  EXPECT_EQ(Ids{}, suspendedBy(state, "t1"));
}

TEST(GraphicsSlots, LowerThirdUnderBothSuspendersRestoresOnlyWhenBothEnd) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "t1", "tile-names", false, "tn"));
  ASSERT_TRUE(createSlotted(state, "lt", "lower-third")); ASSERT_TRUE(createSlotted(state, "fs", "full-screen"));
  ASSERT_TRUE(showFor(state, "t1")); drawProgram(state);
  ASSERT_TRUE(showFor(state, "lt")); drawProgram(state);
  ASSERT_TRUE(showFor(state, "fs")); drawProgram(state);
  now = 250; state.observe(ProgramFrame{});
  ASSERT_EQ((Ids{"fs", "lt"}), suspendedBy(state, "t1"));
  ASSERT_EQ(Ids{"fs"}, suspendedBy(state, "lt"));
  now = 500;
  ASSERT_TRUE(hideFor(state, "lt"));  // suspended: the clear path
  EXPECT_EQ("suspended", visibility(state, "t1"));
  EXPECT_EQ(Ids{"fs"}, suspendedBy(state, "t1"));
  now = 1000;
  ASSERT_TRUE(hideFor(state, "fs"));
  EXPECT_EQ("on-air", visibility(state, "t1"));
  EXPECT_EQ("hidden", visibility(state, "lt"));
}

TEST(GraphicsSlots, ShowingTileNamesHidesTheLowerThird) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "lt", "lower-third")); ASSERT_TRUE(createSlotted(state, "t1", "tile-names", false, "tn"));
  ASSERT_TRUE(showFor(state, "lt")); drawProgram(state);
  ASSERT_TRUE(showFor(state, "t1"));
  EXPECT_EQ(Ids{"lt"}, ids(lastResult(state).get("replacedInstanceIds")));
  EXPECT_EQ(nullptr, lastResult(state).get("suspendedInstanceIds"));
  drawProgram(state);
  EXPECT_EQ("exiting", visibility(state, "lt"));
  EXPECT_EQ("on-air", visibility(state, "t1"));
  EXPECT_EQ(Ids{}, occupancy(state, "lower-third"));
}

TEST(GraphicsSlots, HidingASuspendedInstanceClearsItWithoutRestore) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "lt", "lower-third")); ASSERT_TRUE(createSlotted(state, "fs", "full-screen"));
  ASSERT_TRUE(showFor(state, "lt")); drawProgram(state);
  ASSERT_TRUE(showFor(state, "fs")); drawProgram(state);
  now = 250; state.observe(ProgramFrame{});
  ASSERT_EQ("suspended", visibility(state, "lt"));
  ASSERT_TRUE(hideFor(state, "lt"));
  EXPECT_EQ("hidden", reason(state));
  EXPECT_EQ(0., rowFor(state, "lt").getNumber("programRevision"));
  EXPECT_EQ("hidden", visibility(state, "lt"));
  EXPECT_EQ(Ids{}, suspendedBy(state, "lt"));
  EXPECT_EQ(Ids{}, occupancy(state, "lower-third"));
  now = 1000;
  ASSERT_TRUE(hideFor(state, "fs"));
  EXPECT_EQ("hidden", visibility(state, "lt"));
  EXPECT_EQ(0., rowFor(state, "lt").getNumber("programRevision"));
  EXPECT_FALSE(hasLayerFor(state, "lt"));
  // Removing is allowed once it has left Program.
  EXPECT_TRUE(state.apply(requestFor("lt", "graphics-instance-remove", {{"expectedRevision", rev(state, "lt")}})));
}

TEST(GraphicsSlots, HideDuringSuspensionExitFinishesTheExit) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "lt", "lower-third")); ASSERT_TRUE(createSlotted(state, "fs", "full-screen"));
  ASSERT_TRUE(showFor(state, "lt")); drawProgram(state);
  ASSERT_TRUE(showFor(state, "fs")); drawProgram(state);
  now = 100;  // halfway through lt's 200 ms suspension exit
  state.observe(ProgramFrame{});
  ASSERT_EQ("exiting", visibility(state, "lt"));
  ASSERT_TRUE(hideFor(state, "lt"));
  EXPECT_EQ("hide-accepted", reason(state));
  // The exit is not cut: lt is still drawn, still exiting, no longer suspended.
  EXPECT_EQ("exiting", visibility(state, "lt"));
  EXPECT_GT(rowFor(state, "lt").getNumber("programRevision"), 0.);
  EXPECT_EQ(Ids{}, suspendedBy(state, "lt"));
  EXPECT_EQ(Ids{}, occupancy(state, "lower-third"));
  EXPECT_TRUE(hasLayerFor(state, "lt"));
  now = 250; state.observe(ProgramFrame{});
  EXPECT_EQ("hidden", visibility(state, "lt"));
  EXPECT_EQ(0., rowFor(state, "lt").getNumber("programRevision"));
  EXPECT_FALSE(hasLayerFor(state, "lt"));
  // Not restored when the Full screen hides.
  now = 1000;
  ASSERT_TRUE(hideFor(state, "fs"));
  EXPECT_EQ("hidden", visibility(state, "lt"));
  EXPECT_FALSE(hasLayerFor(state, "lt"));
}

TEST(GraphicsSlots, ASuspendedInstanceCannotBeRemoved) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "lt", "lower-third")); ASSERT_TRUE(createSlotted(state, "fs", "full-screen"));
  ASSERT_TRUE(showFor(state, "lt")); drawProgram(state);
  ASSERT_TRUE(showFor(state, "fs"));
  now = 250; state.observe(ProgramFrame{});
  ASSERT_EQ("suspended", visibility(state, "lt"));
  EXPECT_FALSE(state.apply(requestFor("lt", "graphics-instance-remove", {{"expectedRevision", rev(state, "lt")}})));
  EXPECT_EQ("instance-visible", reason(state));
}

TEST(GraphicsSlots, ProgramClearLeavesNoSuspensions) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "t1", "tile-names", false, "tn"));
  ASSERT_TRUE(createSlotted(state, "lt", "lower-third")); ASSERT_TRUE(createSlotted(state, "fs", "full-screen"));
  ASSERT_TRUE(showFor(state, "t1")); ASSERT_TRUE(showFor(state, "lt")); ASSERT_TRUE(showFor(state, "fs"));
  drawProgram(state);
  now = 250; state.observe(ProgramFrame{});
  ASSERT_EQ("suspended", visibility(state, "lt"));
  ASSERT_TRUE(state.apply(requestFor("all", "graphics-program-clear", {{"channel", "all"}})));
  for (const auto* id : {"t1", "lt", "fs"}) {
    EXPECT_EQ(Ids{}, suspendedBy(state, id)) << id;
    EXPECT_EQ("hidden", visibility(state, id)) << id;
    EXPECT_EQ(0., rowFor(state, id).getNumber("programRevision")) << id;
  }
  for (const auto& [name, list] : state.snapshot().get("slots")->get("occupancy")->asObject())
    EXPECT_EQ(Ids{}, ids(&list)) << name;
  now = 1000; state.observe(ProgramFrame{});
  EXPECT_FALSE(hasLayerFor(state, "lt")); EXPECT_FALSE(hasLayerFor(state, "t1"));
}

TEST(GraphicsSlots, SuspenderSourceRetiredRestoresTheSuspended) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  corevideo::modules::ZoomEngineParticipant guest;
  guest.id = 44; guest.displayName = "Guest"; guest.hasVideo = true; guest.sourceGeneration = 1;
  corevideo::modules::VideoFrame frame;
  frame.participantId = "44"; frame.sourceGeneration = 1; frame.sourceEpoch = 1;
  frame.width = frame.pixelWidth = 1; frame.height = frame.pixelHeight = 1; frame.pixelStride = 4;
  frame.pixels = std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>{20, 40, 60, 255});
  state.observeSources({guest}, 7, {frame});
  const Json binding = *state.snapshot().get("sources")->asArray().front().get("identity");
  ASSERT_TRUE(createSlotted(state, "lt", "lower-third"));
  ASSERT_TRUE(state.apply(requestFor("fs", "graphics-instance-create", {
      {"templateId", "compact-solid"}, {"templateVersion", 1}, {"scope", "global"}, {"slot", "full-screen"},
      {"binding", binding}, {"fields", Json::Object{{"name", "Guest"}, {"title", ""}}}})));
  readyFor(state, "fs", uint64_t(rev(state, "fs")));
  ASSERT_TRUE(showFor(state, "lt")); drawProgram(state);
  ASSERT_TRUE(showFor(state, "fs")); drawProgram(state);
  now = 250; state.observe(ProgramFrame{});
  ASSERT_EQ("suspended", visibility(state, "lt"));
  state.observeSources({}, 2);
  EXPECT_EQ(0., rowFor(state, "fs").getNumber("programRevision"));
  EXPECT_EQ("on-air", visibility(state, "lt"));
  EXPECT_EQ(Ids{}, suspendedBy(state, "lt"));
}

TEST(GraphicsSlots, ShowingTileNamesUnderAFullScreenEvictsTheSuspendedLowerThird) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "lt", "lower-third")); ASSERT_TRUE(createSlotted(state, "fs", "full-screen"));
  ASSERT_TRUE(createSlotted(state, "t1", "tile-names", false, "tn"));
  ASSERT_TRUE(showFor(state, "lt")); drawProgram(state);
  ASSERT_TRUE(showFor(state, "fs")); drawProgram(state);
  now = 250; state.observe(ProgramFrame{});
  ASSERT_TRUE(showFor(state, "t1"));
  EXPECT_EQ(Ids{"lt"}, ids(lastResult(state).get("replacedInstanceIds")));
  EXPECT_EQ(Ids{"t1"}, ids(lastResult(state).get("suspendedInstanceIds")));
  EXPECT_EQ(0., rowFor(state, "lt").getNumber("programRevision"));
  EXPECT_EQ("suspended", visibility(state, "t1"));
  now = 1000;
  ASSERT_TRUE(hideFor(state, "fs"));
  // Never drawn before: "entering" until the compositor reports its first draw.
  EXPECT_EQ("entering", visibility(state, "t1"));
  EXPECT_TRUE(hasLayerFor(state, "t1"));
  drawProgram(state);
  EXPECT_EQ("on-air", visibility(state, "t1"));
  EXPECT_EQ("hidden", visibility(state, "lt"));
}

TEST(GraphicsSlots, LayoutTakePlayingOutAFullScreenDoesNotFlashTheSuspended) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "lt", "lower-third")); ASSERT_TRUE(createSlotted(state, "fs", "full-screen"));
  ASSERT_TRUE(createSlotted(state, "bug", "corner-tr"));
  ASSERT_TRUE(showFor(state, "lt")); drawProgram(state);
  ASSERT_TRUE(showFor(state, "fs")); drawProgram(state);
  now = 250; state.observe(ProgramFrame{});
  ASSERT_TRUE(state.apply(requestFor("bug", "graphics-instance-cue", {{"cueOwner", "op-1"}, {"expectedRevision", rev(state, "bug")}})));
  ASSERT_TRUE(state.commitLayoutTake("op-1", {{"bug", uint64_t(rev(state, "bug"))}}, true));
  EXPECT_FALSE(hasLayerFor(state, "lt"));
  EXPECT_EQ("hidden", visibility(state, "lt"));
  EXPECT_EQ(Ids{}, suspendedBy(state, "lt"));
}

// #1719: its raster is prepared and nothing gates the draw, so it enters at once like any prepared Show.
TEST(GraphicsSlots, ANeverDrawnSuspendedGraphicEntersAtOnceWhenRestored) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "fs", "full-screen"));
  ASSERT_TRUE(state.apply(requestFor("lt", "graphics-instance-create", {
      {"templateId", "compact-solid"}, {"templateVersion", 1}, {"scope", "global"}, {"slot", "lower-third"},
      {"fields", Json::Object{{"name", "lt"}}},
      {"animations", Json::Object{
          {"in", Json::Object{{"type", "fade"}, {"direction", "left"}, {"easing", "linear"}, {"durationMs", 200}}},
          {"out", Json::Object{{"type", "fade"}, {"direction", "left"}, {"easing", "linear"}, {"durationMs", 200}}}}}})));
  readyFor(state, "lt", uint64_t(rev(state, "lt")));
  ASSERT_TRUE(showFor(state, "fs")); drawProgram(state);
  ASSERT_TRUE(showFor(state, "lt"));
  EXPECT_EQ("suspended", visibility(state, "lt"));
  now = 1000;
  ASSERT_TRUE(hideFor(state, "fs"));
  EXPECT_EQ("entering", visibility(state, "lt"));
  corevideo::modules::CompositorRenderPlan plan;
  state.append(plan, false);
  const auto drawn = std::find_if(plan.layers.begin(), plan.layers.end(), [](const auto& layer) { return layer.graphicsInstanceId == "lt"; });
  ASSERT_NE(plan.layers.end(), drawn);
  EXPECT_FALSE(drawn->graphicsAwaitingEntrance);
}

// ---- Per-show slot settings and wait timing (P2 Task 3) ----
namespace {
bool configureSlots(GraphicsInstances& state, Json::Object settings) {
  return state.apply(requestFor("slots", "graphics-slots-configure", std::move(settings)));
}
const Json& slotSettings(const GraphicsInstances& state) { return *state.snapshot().get("slots"); }
// A lower third whose exit is "none": it leaves Program the moment it hides.
bool createWithoutExit(GraphicsInstances& state, const std::string& id, const std::string& slot) {
  if (!state.apply(requestFor(id, "graphics-instance-create", {
          {"templateId", "compact-solid"}, {"templateVersion", 1}, {"scope", "global"}, {"slot", slot},
          {"fields", Json::Object{{"name", id}}},
          {"animations", Json::Object{
              {"in", Json::Object{{"type", "none"}, {"direction", "left"}, {"easing", "linear"}, {"durationMs", 0}}},
              {"out", Json::Object{{"type", "none"}, {"direction", "left"}, {"easing", "linear"}, {"durationMs", 0}}}}}})))
    return false;
  readyFor(state, id, uint64_t(rev(state, id)));
  return true;
}
}  // namespace

TEST(GraphicsSlots, ConfigureRequiresBothKeysAndPublishesSettings) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  EXPECT_EQ("overlap", slotSettings(state).getString("replaceTiming"));
  EXPECT_TRUE(slotSettings(state).get("lowerThirdSuspendsTileNames")->asBool());
  EXPECT_FALSE(slotSettings(state).get("configured")->asBool());
  EXPECT_EQ(0., slotSettings(state).getNumber("revision", -1));
  ASSERT_TRUE(configureSlots(state, {{"replaceTiming", "wait"}, {"lowerThirdSuspendsTileNames", true}}));
  EXPECT_EQ("graphics-slots-configured", reason(state));
  EXPECT_EQ("wait", slotSettings(state).getString("replaceTiming"));
  EXPECT_TRUE(slotSettings(state).get("configured")->asBool());
  EXPECT_EQ(1., slotSettings(state).getNumber("revision"));
  EXPECT_FALSE(configureSlots(state, {{"replaceTiming", "overlap"}}));
  EXPECT_EQ("invalid-slot-settings", reason(state));
  EXPECT_FALSE(configureSlots(state, {{"lowerThirdSuspendsTileNames", false}}));
  EXPECT_EQ("invalid-slot-settings", reason(state));
  EXPECT_FALSE(configureSlots(state, {{"replaceTiming", "later"}, {"lowerThirdSuspendsTileNames", true}}));
  EXPECT_EQ("invalid-slot-settings", reason(state));
  EXPECT_FALSE(configureSlots(state, {{"replaceTiming", "overlap"}, {"lowerThirdSuspendsTileNames", "no"}}));
  EXPECT_EQ("invalid-slot-settings", reason(state));
  EXPECT_FALSE(configureSlots(state, {{"replaceTiming", "overlap"}, {"lowerThirdSuspendsTileNames", true}, {"extra", 1}}));
  EXPECT_EQ("unsupported-request-field", reason(state));
  // Refusals change nothing.
  EXPECT_EQ("wait", slotSettings(state).getString("replaceTiming"));
  EXPECT_TRUE(slotSettings(state).get("lowerThirdSuspendsTileNames")->asBool());
  EXPECT_EQ(1., slotSettings(state).getNumber("revision"));
}

TEST(GraphicsSlots, ConfigureChangesNothingOnProgram) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "a", "lower-third"));
  ASSERT_TRUE(showFor(state, "a")); drawProgram(state);
  const auto program = rowFor(state, "a").getNumber("programRevision");
  ASSERT_TRUE(configureSlots(state, {{"replaceTiming", "wait"}, {"lowerThirdSuspendsTileNames", false}}));
  EXPECT_EQ("on-air", rowFor(state, "a").getString("visibility"));
  EXPECT_EQ(program, rowFor(state, "a").getNumber("programRevision"));
  EXPECT_EQ(Ids{"a"}, occupancy(state, "lower-third"));
}

TEST(GraphicsSlots, WaitTimingStartsTheEntranceOnlyAfterTheOccupantsExitEnds) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(configureSlots(state, {{"replaceTiming", "wait"}, {"lowerThirdSuspendsTileNames", true}}));
  ASSERT_TRUE(createSlotted(state, "a", "lower-third")); ASSERT_TRUE(createSlotted(state, "b", "lower-third"));
  ASSERT_TRUE(showFor(state, "a")); drawProgram(state);
  ASSERT_TRUE(showFor(state, "b"));
  EXPECT_EQ(Ids{"a"}, ids(lastResult(state).get("replacedInstanceIds")));
  EXPECT_EQ("waiting-for-slot", rowFor(state, "b").getString("visibility"));
  EXPECT_EQ(0., rowFor(state, "b").getNumber("programRevision"));
  EXPECT_EQ("a", rowFor(state, "b").getString("slotWaitFor"));
  EXPECT_EQ("exiting", rowFor(state, "a").getString("visibility"));
  EXPECT_FALSE(hasLayerFor(state, "b"));
  now = 100; state.observe(ProgramFrame{});
  EXPECT_EQ("waiting-for-slot", rowFor(state, "b").getString("visibility"));
  EXPECT_FALSE(hasLayerFor(state, "b"));
  now = 250; state.observe(ProgramFrame{});
  EXPECT_EQ(rev(state, "b"), rowFor(state, "b").getNumber("programRevision"));
  EXPECT_EQ("", rowFor(state, "b").getString("slotWaitFor"));
  EXPECT_EQ("hidden", rowFor(state, "a").getString("visibility"));
  drawProgram(state);  // the first draw turns "entering" into "on-air"
  EXPECT_EQ("on-air", rowFor(state, "b").getString("visibility"));
  EXPECT_TRUE(hasLayerFor(state, "b"));
  EXPECT_EQ(Ids{"b"}, occupancy(state, "lower-third"));
}

TEST(GraphicsSlots, WaitWithAnOccupantExitOfNoneShowsAtOnce) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(configureSlots(state, {{"replaceTiming", "wait"}, {"lowerThirdSuspendsTileNames", true}}));
  ASSERT_TRUE(createWithoutExit(state, "a", "lower-third")); ASSERT_TRUE(createSlotted(state, "b", "lower-third"));
  ASSERT_TRUE(showFor(state, "a")); drawProgram(state);
  ASSERT_TRUE(showFor(state, "b"));
  EXPECT_EQ(Ids{"a"}, ids(lastResult(state).get("replacedInstanceIds")));
  EXPECT_EQ("", rowFor(state, "b").getString("slotWaitFor"));
  EXPECT_EQ(rev(state, "b"), rowFor(state, "b").getNumber("programRevision"));
  drawProgram(state);
  EXPECT_EQ("on-air", rowFor(state, "b").getString("visibility"));
}

TEST(GraphicsSlots, WaitWithASuspendedOccupantShowsAtOnce) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(configureSlots(state, {{"replaceTiming", "wait"}, {"lowerThirdSuspendsTileNames", true}}));
  ASSERT_TRUE(createSlotted(state, "a", "lower-third")); ASSERT_TRUE(createSlotted(state, "b", "lower-third"));
  ASSERT_TRUE(createSlotted(state, "fs", "full-screen"));
  ASSERT_TRUE(showFor(state, "a")); drawProgram(state);
  ASSERT_TRUE(showFor(state, "fs")); drawProgram(state);
  now = 250; state.observe(ProgramFrame{});
  ASSERT_EQ("suspended", visibility(state, "a"));
  ASSERT_TRUE(showFor(state, "b"));
  EXPECT_EQ("", rowFor(state, "b").getString("slotWaitFor"));
  EXPECT_EQ(rev(state, "b"), rowFor(state, "b").getNumber("programRevision"));
  EXPECT_EQ("suspended", visibility(state, "b"));  // under the Full screen
}

TEST(GraphicsSlots, WaitAlsoWaitsForAGraphicHiddenJustBefore) {
  // An exiting graphic no longer holds its slot, but wait timing still waits
  // for its exit to finish.
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(configureSlots(state, {{"replaceTiming", "wait"}, {"lowerThirdSuspendsTileNames", true}}));
  ASSERT_TRUE(createSlotted(state, "a", "lower-third")); ASSERT_TRUE(createSlotted(state, "b", "lower-third"));
  ASSERT_TRUE(showFor(state, "a")); drawProgram(state);
  ASSERT_TRUE(hideFor(state, "a"));
  now = 50;
  ASSERT_TRUE(showFor(state, "b"));
  EXPECT_EQ(nullptr, lastResult(state).get("replacedInstanceIds"));
  EXPECT_EQ("waiting-for-slot", visibility(state, "b"));
  EXPECT_EQ("a", rowFor(state, "b").getString("slotWaitFor"));
  now = 150; state.observe(ProgramFrame{});
  EXPECT_EQ("waiting-for-slot", visibility(state, "b"));
  now = 250; state.observe(ProgramFrame{});
  EXPECT_EQ(rev(state, "b"), rowFor(state, "b").getNumber("programRevision"));
}

TEST(GraphicsSlots, WaitPicksTheOccupantWhoseExitEndsLast) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(configureSlots(state, {{"replaceTiming", "wait"}, {"lowerThirdSuspendsTileNames", true}}));
  ASSERT_TRUE(createSlotted(state, "a", "lower-third")); ASSERT_TRUE(createSlotted(state, "b", "lower-third"));
  ASSERT_TRUE(createSlotted(state, "t1", "tile-names", false, "tn"));
  // a exits first (hidden at 0, ends at 200); b is shown at 50 and replaced by
  // t1 at 100, so b's exit ends last (300) and t1 waits for b.
  ASSERT_TRUE(showFor(state, "a")); drawProgram(state);
  ASSERT_TRUE(hideFor(state, "a"));
  ASSERT_TRUE(configureSlots(state, {{"replaceTiming", "overlap"}, {"lowerThirdSuspendsTileNames", true}}));
  now = 50;
  ASSERT_TRUE(showFor(state, "b")); drawProgram(state);
  ASSERT_TRUE(configureSlots(state, {{"replaceTiming", "wait"}, {"lowerThirdSuspendsTileNames", true}}));
  now = 100;
  ASSERT_TRUE(showFor(state, "t1"));
  EXPECT_EQ(Ids{"b"}, ids(lastResult(state).get("replacedInstanceIds")));
  EXPECT_EQ("b", rowFor(state, "t1").getString("slotWaitFor"));
  now = 250; state.observe(ProgramFrame{});
  EXPECT_EQ("hidden", visibility(state, "a"));
  EXPECT_EQ("waiting-for-slot", visibility(state, "t1"));
  now = 310; state.observe(ProgramFrame{});
  EXPECT_EQ(rev(state, "t1"), rowFor(state, "t1").getNumber("programRevision"));
}

TEST(GraphicsSlots, ANewerShowReplacesAWaitingGraphic) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(configureSlots(state, {{"replaceTiming", "wait"}, {"lowerThirdSuspendsTileNames", true}}));
  ASSERT_TRUE(createSlotted(state, "a", "lower-third")); ASSERT_TRUE(createSlotted(state, "b", "lower-third"));
  ASSERT_TRUE(createSlotted(state, "c", "lower-third"));
  ASSERT_TRUE(showFor(state, "a")); drawProgram(state);
  ASSERT_TRUE(showFor(state, "b"));
  ASSERT_EQ("waiting-for-slot", visibility(state, "b"));
  now = 50;
  ASSERT_TRUE(showFor(state, "c"));
  EXPECT_EQ(Ids{"b"}, ids(lastResult(state).get("replacedInstanceIds")));
  EXPECT_EQ("hidden", visibility(state, "b"));
  EXPECT_EQ("", rowFor(state, "b").getString("slotWaitFor"));
  EXPECT_EQ("a", rowFor(state, "c").getString("slotWaitFor"));
  EXPECT_EQ(Ids{"c"}, occupancy(state, "lower-third"));
  now = 250; state.observe(ProgramFrame{});
  EXPECT_EQ(0., rowFor(state, "b").getNumber("programRevision"));
  EXPECT_EQ(rev(state, "c"), rowFor(state, "c").getNumber("programRevision"));
  EXPECT_FALSE(hasLayerFor(state, "b"));
}

TEST(GraphicsSlots, HideWhileWaitingCancelsTheWait) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(configureSlots(state, {{"replaceTiming", "wait"}, {"lowerThirdSuspendsTileNames", true}}));
  ASSERT_TRUE(createSlotted(state, "a", "lower-third")); ASSERT_TRUE(createSlotted(state, "b", "lower-third"));
  ASSERT_TRUE(showFor(state, "a")); drawProgram(state);
  ASSERT_TRUE(showFor(state, "b"));
  ASSERT_EQ("waiting-for-slot", visibility(state, "b"));
  EXPECT_FALSE(state.apply(requestFor("b", "graphics-instance-remove", {{"expectedRevision", rev(state, "b")}})));
  EXPECT_EQ("instance-visible", reason(state));
  ASSERT_TRUE(hideFor(state, "b"));
  EXPECT_EQ("hidden", reason(state));
  EXPECT_EQ("hidden", visibility(state, "b"));
  EXPECT_EQ("", rowFor(state, "b").getString("slotWaitFor"));
  EXPECT_EQ(Ids{}, occupancy(state, "lower-third"));
  now = 250; state.observe(ProgramFrame{});
  EXPECT_EQ("hidden", visibility(state, "b"));
  EXPECT_EQ(0., rowFor(state, "b").getNumber("programRevision"));
  EXPECT_FALSE(hasLayerFor(state, "b"));
  EXPECT_TRUE(state.apply(requestFor("b", "graphics-instance-remove", {{"expectedRevision", rev(state, "b")}})));
}

TEST(GraphicsSlots, ClearWhileWaitingCancelsTheWait) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(configureSlots(state, {{"replaceTiming", "wait"}, {"lowerThirdSuspendsTileNames", true}}));
  ASSERT_TRUE(createSlotted(state, "a", "lower-third")); ASSERT_TRUE(createSlotted(state, "b", "lower-third"));
  ASSERT_TRUE(showFor(state, "a")); drawProgram(state);
  ASSERT_TRUE(showFor(state, "b"));
  ASSERT_TRUE(state.apply(requestFor("b", "graphics-instance-trigger", {{"action", "clear"}, {"expectedRevision", rev(state, "b")}})));
  EXPECT_EQ("hidden", reason(state));
  EXPECT_EQ("", rowFor(state, "b").getString("slotWaitFor"));
  now = 250; state.observe(ProgramFrame{});
  EXPECT_EQ("hidden", visibility(state, "b"));
  EXPECT_EQ(0., rowFor(state, "b").getNumber("programRevision"));
}

TEST(GraphicsSlots, LowerThirdOverTileNamesCanBeSwitchedOffPerShow) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(configureSlots(state, {{"replaceTiming", "overlap"}, {"lowerThirdSuspendsTileNames", false}}));
  ASSERT_TRUE(createSlotted(state, "t1", "tile-names", false, "tn")); ASSERT_TRUE(createSlotted(state, "lt", "lower-third"));
  ASSERT_TRUE(showFor(state, "t1")); drawProgram(state);
  ASSERT_TRUE(showFor(state, "lt"));
  EXPECT_EQ(nullptr, lastResult(state).get("suspendedInstanceIds"));
  EXPECT_EQ(nullptr, lastResult(state).get("replacedInstanceIds"));
  drawProgram(state);
  now = 250; state.observe(ProgramFrame{});
  EXPECT_EQ("on-air", visibility(state, "t1"));
  EXPECT_EQ("on-air", visibility(state, "lt"));
  // Both directions: Tile names shown over the Lower third leave it on air too.
  ASSERT_TRUE(hideFor(state, "t1"));
  now = 500; state.observe(ProgramFrame{});
  ASSERT_TRUE(showFor(state, "t1"));
  EXPECT_EQ(nullptr, lastResult(state).get("replacedInstanceIds"));
  drawProgram(state);
  EXPECT_EQ("on-air", visibility(state, "t1"));
  EXPECT_EQ("on-air", visibility(state, "lt"));
}

TEST(GraphicsSlots, WaitTimingRestoresSuspendedOnlyAfterTheFullScreenExitEnds) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(configureSlots(state, {{"replaceTiming", "wait"}, {"lowerThirdSuspendsTileNames", true}}));
  ASSERT_TRUE(createSlotted(state, "lt", "lower-third")); ASSERT_TRUE(createSlotted(state, "fs", "full-screen"));
  ASSERT_TRUE(showFor(state, "lt")); drawProgram(state);
  ASSERT_TRUE(showFor(state, "fs")); drawProgram(state);
  now = 250; state.observe(ProgramFrame{});
  ASSERT_EQ("suspended", visibility(state, "lt"));
  const double fsHide = 1000;
  now = fsHide;
  ASSERT_TRUE(hideFor(state, "fs"));
  EXPECT_EQ("suspended", visibility(state, "lt"));
  now = fsHide + 100; state.observe(ProgramFrame{});
  EXPECT_EQ("suspended", visibility(state, "lt"));
  EXPECT_FALSE(hasLayerFor(state, "lt"));
  now = fsHide + 250; state.observe(ProgramFrame{});
  EXPECT_EQ("on-air", visibility(state, "lt"));
  EXPECT_EQ(Ids{}, suspendedBy(state, "lt"));
}

TEST(GraphicsSlots, WaitTimingHoldsALowerThirdShownWhileTheFullScreenExits) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(configureSlots(state, {{"replaceTiming", "wait"}, {"lowerThirdSuspendsTileNames", true}}));
  ASSERT_TRUE(createSlotted(state, "lt", "lower-third")); ASSERT_TRUE(createSlotted(state, "fs", "full-screen"));
  ASSERT_TRUE(showFor(state, "fs")); drawProgram(state);
  ASSERT_TRUE(hideFor(state, "fs"));
  now = 50;
  ASSERT_TRUE(showFor(state, "lt"));
  EXPECT_EQ("fs", rowFor(state, "lt").getString("slotWaitFor"));
  EXPECT_FALSE(hasLayerFor(state, "lt"));
  now = 250; state.observe(ProgramFrame{});
  EXPECT_EQ(rev(state, "lt"), rowFor(state, "lt").getNumber("programRevision"));
  EXPECT_EQ(Ids{}, suspendedBy(state, "lt"));
  EXPECT_TRUE(hasLayerFor(state, "lt"));
}

TEST(GraphicsSlots, ASlotChangeWhileWaitingPresentsIntoTheClaimedSlot) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(configureSlots(state, {{"replaceTiming", "wait"}, {"lowerThirdSuspendsTileNames", true}}));
  ASSERT_TRUE(createSlotted(state, "a", "lower-third")); ASSERT_TRUE(createSlotted(state, "b", "lower-third"));
  ASSERT_TRUE(createSlotted(state, "bug", "corner-tr"));
  ASSERT_TRUE(showFor(state, "a")); ASSERT_TRUE(showFor(state, "bug")); drawProgram(state);
  ASSERT_TRUE(showFor(state, "b"));
  ASSERT_EQ("waiting-for-slot", visibility(state, "b"));
  // Moved to the bug's slot while it waits: applies from b's next Show.
  ASSERT_TRUE(state.apply(requestFor("b", "graphics-instance-update", {{"target", "cue"}, {"slot", "corner-tr"}, {"expectedRevision", rev(state, "b")}})));
  EXPECT_EQ("corner-tr", rowFor(state, "b").getString("slot"));
  EXPECT_EQ(Ids{"b"}, occupancy(state, "lower-third"));
  now = 250; state.observe(ProgramFrame{});
  EXPECT_EQ(rev(state, "b"), rowFor(state, "b").getNumber("programRevision"));
  EXPECT_EQ("lower-third", rowFor(state, "b").getString("occupiedSlot"));
  EXPECT_EQ(Ids{"b"}, occupancy(state, "lower-third"));
  EXPECT_EQ(Ids{"bug"}, occupancy(state, "corner-tr"));
  drawProgram(state);
  EXPECT_EQ("on-air", visibility(state, "bug"));
  // Its next Show claims the new slot and replaces the bug.
  ASSERT_TRUE(hideFor(state, "b"));
  now = 500; state.observe(ProgramFrame{});
  ASSERT_EQ("hidden", visibility(state, "b"));
  ASSERT_TRUE(showFor(state, "b"));
  EXPECT_EQ(Ids{"bug"}, ids(lastResult(state).get("replacedInstanceIds")));
  EXPECT_EQ("bug", rowFor(state, "b").getString("slotWaitFor"));
  now = 750; state.observe(ProgramFrame{});
  EXPECT_EQ(Ids{"b"}, occupancy(state, "corner-tr"));
  EXPECT_EQ(Ids{}, occupancy(state, "lower-third"));
  EXPECT_EQ(0., rowFor(state, "bug").getNumber("programRevision"));
}

// --- Task 4: Take arbitration, guarded layout conflicts, automation, rehearsal ---
namespace {
bool cueFor(GraphicsInstances& state, const std::string& id, Json::Object extra = {}) {
  extra["expectedRevision"] = rev(state, id);
  return state.apply(requestFor(id, "graphics-instance-cue", std::move(extra)));
}
bool cued(const GraphicsInstances& state, const std::string& id) {
  const auto* value = rowFor(state, id).get("cued");
  return value && value->asBool();
}
using LayoutCues = std::vector<GraphicsInstances::LayoutCue>;
GraphicsInstances::LayoutCue layoutCue(const GraphicsInstances& state, const std::string& id) {
  return {id, uint64_t(rev(state, id))};
}
}  // namespace

TEST(GraphicsSlots, TakePromotesTheMostRecentlyCuedOfTwoLowerThirdsAndKeepsTheOtherOnPreview) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "a", "lower-third")); ASSERT_TRUE(createSlotted(state, "b", "lower-third"));
  ASSERT_TRUE(cueFor(state, "a")); ASSERT_TRUE(cueFor(state, "b"));
  state.promoteCuedForTake();
  drawProgram(state);
  EXPECT_EQ("on-air", rowFor(state, "b").getString("visibility"));
  EXPECT_TRUE(cued(state, "a"));
  EXPECT_EQ(0., rowFor(state, "a").getNumber("programRevision"));
  EXPECT_EQ(Ids{"b"}, occupancy(state, "lower-third"));
}

TEST(GraphicsSlots, TakePromotesTheMostRecentlyCuedEvenWhenItsIdSortsFirst) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "a", "lower-third")); ASSERT_TRUE(createSlotted(state, "b", "lower-third"));
  ASSERT_TRUE(cueFor(state, "b")); ASSERT_TRUE(cueFor(state, "a"));
  state.promoteCuedForTake();
  drawProgram(state);
  EXPECT_EQ("on-air", rowFor(state, "a").getString("visibility"));
  EXPECT_TRUE(cued(state, "b"));
  EXPECT_EQ(0., rowFor(state, "b").getNumber("programRevision"));
  // Its Preview cue is untouched: the next Take shows it.
  state.promoteCuedForTake();
  EXPECT_EQ("b", rowFor(state, "a").getString("replacedBy"));
  EXPECT_FALSE(cued(state, "b"));
  EXPECT_EQ(Ids{"b"}, occupancy(state, "lower-third"));
}

TEST(GraphicsSlots, ReCueingMakesAnOlderGraphicTheMostRecentlyCued) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  // a is created (older revision) first; re-cueing it after b makes it the newest cue.
  ASSERT_TRUE(createSlotted(state, "a", "lower-third")); ASSERT_TRUE(createSlotted(state, "b", "lower-third"));
  ASSERT_TRUE(cueFor(state, "a")); ASSERT_TRUE(cueFor(state, "b")); ASSERT_TRUE(cueFor(state, "a"));
  state.promoteCuedForTake();
  EXPECT_EQ(Ids{"a"}, occupancy(state, "lower-third"));
  EXPECT_TRUE(cued(state, "b"));
}

TEST(GraphicsSlots, TakeShowsTheWholeTileNamesGroupOfTheMostRecentCue) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "t1", "tile-names", false, "one"));
  ASSERT_TRUE(createSlotted(state, "t2", "tile-names", false, "one"));
  ASSERT_TRUE(createSlotted(state, "x", "tile-names", false, "two"));
  ASSERT_TRUE(cueFor(state, "x")); ASSERT_TRUE(cueFor(state, "t2")); ASSERT_TRUE(cueFor(state, "t1"));
  state.promoteCuedForTake();
  EXPECT_EQ((Ids{"t1", "t2"}), occupancy(state, "tile-names"));
  EXPECT_TRUE(cued(state, "x"));
  EXPECT_EQ(0., rowFor(state, "x").getNumber("programRevision"));
}

TEST(GraphicsSlots, TakeLeavesFreeAndDifferentSlotCuesAlone) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "f1", "")); ASSERT_TRUE(createSlotted(state, "f2", ""));
  ASSERT_TRUE(createSlotted(state, "lt", "lower-third")); ASSERT_TRUE(createSlotted(state, "bug", "corner-tr"));
  for (const auto* id : {"f1", "f2", "lt", "bug"}) ASSERT_TRUE(cueFor(state, id));
  state.promoteCuedForTake();
  for (const auto* id : {"f1", "f2", "lt", "bug"}) {
    EXPECT_FALSE(cued(state, id)) << id;
    EXPECT_GT(rowFor(state, id).getNumber("programRevision"), 0.) << id;
  }
}

TEST(GraphicsSlots, TakeReplacesAProgramOccupantWithTheCuedLowerThird) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "a", "lower-third")); ASSERT_TRUE(createSlotted(state, "b", "lower-third"));
  ASSERT_TRUE(showFor(state, "a")); drawProgram(state);
  ASSERT_TRUE(cueFor(state, "b"));
  state.promoteCuedForTake();
  EXPECT_EQ("b", rowFor(state, "a").getString("replacedBy"));
  EXPECT_EQ(Ids{"b"}, occupancy(state, "lower-third"));
}

TEST(GraphicsSlots, LayoutSlotConflictNamesTheSecondCue) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "a", "lower-third")); ASSERT_TRUE(createSlotted(state, "b", "lower-third"));
  ASSERT_TRUE(createSlotted(state, "c", "corner-tr"));
  for (const auto* id : {"a", "b", "c"}) ASSERT_TRUE(cueFor(state, id, {{"cueOwner", "op-1"}}));
  EXPECT_EQ("b", state.layoutSlotConflict(LayoutCues{layoutCue(state, "a"), layoutCue(state, "b")}));
  EXPECT_EQ("", state.layoutSlotConflict(LayoutCues{layoutCue(state, "a"), layoutCue(state, "c")}));
  EXPECT_EQ("b", state.layoutSlotConflict(LayoutCues{layoutCue(state, "a"), layoutCue(state, "c"), layoutCue(state, "b")}));
}

TEST(GraphicsSlots, LayoutSlotConflictIgnoresFreeStackedAndOneTileNamesGroup) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  // The core holds at most 8 instances.
  ASSERT_TRUE(createSlotted(state, "a", "lower-third"));
  ASSERT_TRUE(createSlotted(state, "f1", "")); ASSERT_TRUE(createSlotted(state, "f2", ""));
  ASSERT_TRUE(createSlotted(state, "s", "lower-third", true));
  ASSERT_TRUE(createSlotted(state, "t1", "tile-names", false, "one"));
  ASSERT_TRUE(createSlotted(state, "t2", "tile-names", false, "one"));
  ASSERT_TRUE(createSlotted(state, "t3", "tile-names", false, "two"));
  EXPECT_EQ("", state.layoutSlotConflict(LayoutCues{layoutCue(state, "f1"), layoutCue(state, "f2")}));
  EXPECT_EQ("", state.layoutSlotConflict(LayoutCues{layoutCue(state, "a"), layoutCue(state, "s")}));
  EXPECT_EQ("", state.layoutSlotConflict(LayoutCues{layoutCue(state, "t1"), layoutCue(state, "t2")}));
  EXPECT_EQ("t3", state.layoutSlotConflict(LayoutCues{layoutCue(state, "t1"), layoutCue(state, "t2"), layoutCue(state, "t3")}));
}

TEST(GraphicsSlots, LayoutTakeWithASlotConflictIsRefusedWhole) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "a", "lower-third")); ASSERT_TRUE(createSlotted(state, "b", "lower-third"));
  for (const auto* id : {"a", "b"}) ASSERT_TRUE(cueFor(state, id, {{"cueOwner", "op-1"}}));
  EXPECT_FALSE(state.commitLayoutTake("op-1", LayoutCues{layoutCue(state, "a"), layoutCue(state, "b")}, false));
  EXPECT_EQ(0., rowFor(state, "a").getNumber("programRevision"));
  EXPECT_EQ(0., rowFor(state, "b").getNumber("programRevision"));
  EXPECT_TRUE(cued(state, "a")); EXPECT_TRUE(cued(state, "b"));
}

TEST(GraphicsSlots, RehearsalCueNeverDisplacesProgram) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "a", "lower-third")); ASSERT_TRUE(createSlotted(state, "b", "lower-third"));
  ASSERT_TRUE(showFor(state, "a")); drawProgram(state);
  ASSERT_TRUE(cueFor(state, "b", {{"rideTake", false}}));
  state.promoteCuedForTake();
  drawProgram(state);
  EXPECT_EQ("on-air", rowFor(state, "a").getString("visibility"));
  EXPECT_TRUE(cued(state, "b"));
  EXPECT_EQ(0., rowFor(state, "b").getNumber("programRevision"));
  EXPECT_EQ(Ids{"a"}, occupancy(state, "lower-third"));
}

TEST(GraphicsSlots, RehearsalCueDoesNotStopAnOrdinaryCueWinningTheTake) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "a", "lower-third")); ASSERT_TRUE(createSlotted(state, "b", "lower-third"));
  // b is the most recent cue but a rehearsal; a rides the Take.
  ASSERT_TRUE(cueFor(state, "a")); ASSERT_TRUE(cueFor(state, "b", {{"rideTake", false}}));
  state.promoteCuedForTake();
  EXPECT_EQ(Ids{"a"}, occupancy(state, "lower-third"));
  EXPECT_TRUE(cued(state, "b"));
}

TEST(GraphicsSlots, NativeRulesShowIsSlottedLikeAnyOther) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "a", "lower-third")); ASSERT_TRUE(createSlotted(state, "b", "lower-third"));
  ASSERT_TRUE(showFor(state, "a")); drawProgram(state);
  // The shape applyAutomation sends for a rule's Show.
  Json::Object body{{"schemaVersion", 1}, {"coreEpoch", "test-core"}, {"clientId", "native-graphics-rules"},
      {"instanceId", "b"}, {"requestId", "rule-1"}, {"expectedRevision", rev(state, "b")}, {"action", "show"}};
  ASSERT_TRUE(state.apply(Json::Object{{"type", "graphics-instance-trigger"}, {"graphics", std::move(body)}}));
  EXPECT_EQ(Ids{"a"}, ids(lastResult(state).get("replacedInstanceIds")));
  EXPECT_EQ(Ids{"b"}, occupancy(state, "lower-third"));
}

TEST(GraphicsSlots, LayoutTakeShowsEveryCueOfOneTileNamesGroup) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "t1", "tile-names", false, "tn"));
  ASSERT_TRUE(createSlotted(state, "t2", "tile-names", false, "tn"));
  for (const auto* id : {"t1", "t2"}) ASSERT_TRUE(cueFor(state, id, {{"cueOwner", "layout-1"}}));
  ASSERT_TRUE(state.commitLayoutTake("layout-1", LayoutCues{layoutCue(state, "t1"), layoutCue(state, "t2")}, false));
  drawProgram(state);
  EXPECT_EQ("on-air", rowFor(state, "t1").getString("visibility"));
  EXPECT_EQ("on-air", rowFor(state, "t2").getString("visibility"));
  EXPECT_EQ((Ids{"t1", "t2"}), occupancy(state, "tile-names"));
}

// --- Task 4 review fix: interacting slots arbitrate like one slot ---
TEST(GraphicsSlots, TakeWithNewerTileNamesThanLowerThirdShowsOnlyTileNames) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "lt", "lower-third"));
  ASSERT_TRUE(createSlotted(state, "t1", "tile-names", false, "tn"));
  ASSERT_TRUE(createSlotted(state, "t2", "tile-names", false, "tn"));
  ASSERT_TRUE(cueFor(state, "t2")); ASSERT_TRUE(cueFor(state, "lt")); ASSERT_TRUE(cueFor(state, "t1"));
  state.promoteCuedForTake();
  drawProgram(state);
  EXPECT_EQ("on-air", visibility(state, "t1"));
  EXPECT_EQ("on-air", visibility(state, "t2"));
  EXPECT_TRUE(cued(state, "lt"));
  EXPECT_EQ(0., rowFor(state, "lt").getNumber("programRevision"));
  EXPECT_EQ(Ids{}, occupancy(state, "lower-third"));
}

TEST(GraphicsSlots, TakeWithNewerLowerThirdThanTileNamesShowsOnlyTheLowerThird) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "lt", "lower-third"));
  ASSERT_TRUE(createSlotted(state, "t1", "tile-names", false, "tn"));
  ASSERT_TRUE(cueFor(state, "t1")); ASSERT_TRUE(cueFor(state, "lt"));
  state.promoteCuedForTake();
  drawProgram(state);
  EXPECT_EQ("on-air", visibility(state, "lt"));
  EXPECT_TRUE(cued(state, "t1"));
  EXPECT_EQ(0., rowFor(state, "t1").getNumber("programRevision"));
  EXPECT_EQ(Ids{}, suspendedBy(state, "t1"));
  EXPECT_EQ(Ids{}, occupancy(state, "tile-names"));
}

TEST(GraphicsSlots, TakeNeverDrawsAnExitForAGraphicThatNeverEntered) {
  for (const auto* timing : {"overlap", "wait"}) {
    double now = 0;
    GraphicsInstances state{"test-core", [&] { return now; }};
    ASSERT_TRUE(configureSlots(state, {{"replaceTiming", timing}, {"lowerThirdSuspendsTileNames", true}}));
    ASSERT_TRUE(createSlotted(state, "lt", "lower-third"));
    ASSERT_TRUE(createSlotted(state, "t1", "tile-names", false, "tn"));
    ASSERT_TRUE(cueFor(state, "lt")); ASSERT_TRUE(cueFor(state, "t1"));
    state.promoteCuedForTake();
    // The Lower third was never presented: no exit, no layer, no eviction
    // report, and the Tile names entrance is not held behind it.
    EXPECT_EQ("hidden", visibility(state, "lt")) << timing;
    EXPECT_FALSE(hasLayerFor(state, "lt")) << timing;
    EXPECT_EQ("", rowFor(state, "lt").getString("replacedBy")) << timing;
    EXPECT_EQ("", rowFor(state, "t1").getString("slotWaitFor")) << timing;
    EXPECT_TRUE(hasLayerFor(state, "t1")) << timing;
    drawProgram(state);
    EXPECT_EQ("on-air", visibility(state, "t1")) << timing;
    EXPECT_EQ("hidden", visibility(state, "lt")) << timing;
  }
}

TEST(GraphicsSlots, TakeWithTheTileNamesSettingOffShowsLowerThirdAndTileNames) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(configureSlots(state, {{"replaceTiming", "overlap"}, {"lowerThirdSuspendsTileNames", false}}));
  ASSERT_TRUE(createSlotted(state, "lt", "lower-third"));
  ASSERT_TRUE(createSlotted(state, "t1", "tile-names", false, "tn"));
  ASSERT_TRUE(cueFor(state, "lt")); ASSERT_TRUE(cueFor(state, "t1"));
  state.promoteCuedForTake();
  drawProgram(state);
  EXPECT_EQ("on-air", visibility(state, "lt"));
  EXPECT_EQ("on-air", visibility(state, "t1"));
  EXPECT_FALSE(cued(state, "lt")); EXPECT_FALSE(cued(state, "t1"));
  LayoutCues pair{layoutCue(state, "lt"), layoutCue(state, "t1")};
  EXPECT_EQ("", state.layoutSlotConflict(pair));
}

TEST(GraphicsSlots, TakeWithFullScreenAndLowerThirdMostRecentWins) {
  {
    double now = 0;
    GraphicsInstances state{"test-core", [&] { return now; }};
    ASSERT_TRUE(createSlotted(state, "lt", "lower-third")); ASSERT_TRUE(createSlotted(state, "fs", "full-screen"));
    ASSERT_TRUE(cueFor(state, "lt")); ASSERT_TRUE(cueFor(state, "fs"));
    state.promoteCuedForTake();
    drawProgram(state);
    EXPECT_EQ("on-air", visibility(state, "fs"));
    EXPECT_TRUE(cued(state, "lt"));
    EXPECT_EQ(0., rowFor(state, "lt").getNumber("programRevision"));
  }
  {
    double now = 0;
    GraphicsInstances state{"test-core", [&] { return now; }};
    ASSERT_TRUE(createSlotted(state, "lt", "lower-third")); ASSERT_TRUE(createSlotted(state, "fs", "full-screen"));
    ASSERT_TRUE(cueFor(state, "fs")); ASSERT_TRUE(cueFor(state, "lt"));
    state.promoteCuedForTake();
    drawProgram(state);
    EXPECT_EQ("on-air", visibility(state, "lt"));
    EXPECT_TRUE(cued(state, "fs"));
    EXPECT_EQ(0., rowFor(state, "fs").getNumber("programRevision"));
  }
}

TEST(GraphicsSlots, TakeWithFullScreenNewestLeavesBothSuspendableCuesOnPreview) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(configureSlots(state, {{"replaceTiming", "overlap"}, {"lowerThirdSuspendsTileNames", false}}));
  ASSERT_TRUE(createSlotted(state, "lt", "lower-third")); ASSERT_TRUE(createSlotted(state, "fs", "full-screen"));
  ASSERT_TRUE(createSlotted(state, "t1", "tile-names", false, "tn")); ASSERT_TRUE(createSlotted(state, "bug", "corner-tr"));
  ASSERT_TRUE(cueFor(state, "t1")); ASSERT_TRUE(cueFor(state, "lt")); ASSERT_TRUE(cueFor(state, "bug")); ASSERT_TRUE(cueFor(state, "fs"));
  state.promoteCuedForTake();
  EXPECT_EQ(Ids{"fs"}, occupancy(state, "full-screen"));
  EXPECT_EQ(Ids{"bug"}, occupancy(state, "corner-tr"));
  EXPECT_TRUE(cued(state, "lt")); EXPECT_TRUE(cued(state, "t1"));
}

TEST(GraphicsSlots, GuardedLayoutWithLowerThirdAndTileNamesIsRefusedWhole) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  ASSERT_TRUE(createSlotted(state, "lt", "lower-third"));
  ASSERT_TRUE(createSlotted(state, "t1", "tile-names", false, "tn"));
  ASSERT_TRUE(createSlotted(state, "fs", "full-screen"));
  for (const auto* id : {"lt", "t1", "fs"}) ASSERT_TRUE(cueFor(state, id, {{"cueOwner", "layout-1"}}));
  EXPECT_EQ("t1", state.layoutSlotConflict(LayoutCues{layoutCue(state, "lt"), layoutCue(state, "t1")}));
  EXPECT_EQ("lt", state.layoutSlotConflict(LayoutCues{layoutCue(state, "t1"), layoutCue(state, "lt")}));
  EXPECT_EQ("fs", state.layoutSlotConflict(LayoutCues{layoutCue(state, "lt"), layoutCue(state, "fs")}));
  EXPECT_EQ("fs", state.layoutSlotConflict(LayoutCues{layoutCue(state, "t1"), layoutCue(state, "fs")}));
  EXPECT_FALSE(state.commitLayoutTake("layout-1", LayoutCues{layoutCue(state, "lt"), layoutCue(state, "t1")}, false));
  EXPECT_EQ(0., rowFor(state, "lt").getNumber("programRevision"));
  EXPECT_EQ(0., rowFor(state, "t1").getNumber("programRevision"));
  EXPECT_TRUE(cued(state, "lt")); EXPECT_TRUE(cued(state, "t1"));
}

TEST(GraphicsSlots, ThumbnailCommandKeyFollowsFieldsAndNeedsNoInstance) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  static int sequence = 0;
  const auto thumbnail = [&](const std::string& name) {
    Json::Object body{{"schemaVersion", 1}, {"requestId", "thumb-request-" + std::to_string(++sequence)},
        {"clientId", "test-client"}, {"coreEpoch", "test-core"}, {"subjectId", name == "Ada" ? "row-ada" : "row-bo"},
        {"templateId", "compact-solid"}, {"templateVersion", 1}, {"fields", Json::Object{{"name", name}}}};
    EXPECT_TRUE(state.apply(Json::Object{{"type", "graphics-template-thumbnail"}, {"graphics", std::move(body)}})) << reason(state);
    return lastResult(state).getString("thumbnailKey");
  };
  const auto isHex64 = [](const std::string& key) {
    return key.size() == 64 && key.find_first_not_of("0123456789abcdef") == std::string::npos;
  };
  const auto ada = thumbnail("Ada");
  const auto bo = thumbnail("Bo");
  EXPECT_TRUE(isHex64(ada)) << ada;
  EXPECT_TRUE(isHex64(bo)) << bo;
  EXPECT_NE(ada, bo);
  EXPECT_TRUE(state.snapshot().get("instances")->asArray().empty());
  EXPECT_EQ(ada, thumbnail("Ada"));
  ASSERT_NE(nullptr, state.snapshot().get("thumbnails"));
  EXPECT_TRUE(state.snapshot().get("thumbnails")->isArray());
  // Task 12: the graphics snapshot names a thumbnailsRevision; rows carry no pixels.
  ASSERT_NE(nullptr, state.snapshot().get("thumbnailsRevision"));
  EXPECT_TRUE(state.snapshot().get("thumbnailsRevision")->isNumber());
  for (const auto& row : state.snapshot().get("thumbnails")->asArray()) EXPECT_EQ(nullptr, row.get("pngBase64"));
  // A bad subject is refused by name.
  Json::Object bad{{"schemaVersion", 1}, {"requestId", "thumb-bad"}, {"clientId", "test-client"}, {"coreEpoch", "test-core"},
      {"subjectId", "Row With Spaces"}, {"templateId", "compact-solid"}, {"templateVersion", 1}};
  EXPECT_FALSE(state.apply(Json::Object{{"type", "graphics-template-thumbnail"}, {"graphics", std::move(bad)}}));
  EXPECT_EQ("invalid-thumbnail-subject", reason(state));
}

TEST(GraphicsSlots, ThumbnailRetainPrunesRowsTheShellNoLongerShows) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  static int sequence = 0;
  const auto send = [&](Json::Object body) {
    body["schemaVersion"] = 1; body["requestId"] = "thumb-retain-" + std::to_string(++sequence);
    body["clientId"] = "test-client"; body["coreEpoch"] = "test-core";
    return state.apply(Json::Object{{"type", "graphics-template-thumbnail"}, {"graphics", std::move(body)}});
  };
  ASSERT_TRUE(send({{"subjectId", "row-a"}, {"templateId", "compact-solid"}, {"templateVersion", 1}, {"fields", Json::Object{{"name", "Ada"}}}})) << reason(state);
  ASSERT_TRUE(send({{"subjectId", "row-b"}, {"templateId", "compact-solid"}, {"templateVersion", 1}, {"fields", Json::Object{{"name", "Bo"}}}})) << reason(state);
  EXPECT_TRUE(send({{"retainSubjects", Json::Array{"row-b"}}})) << reason(state);
  EXPECT_EQ("thumbnail-subjects-retained", reason(state));
  // Prune-only: never mixed with a render request, ids validated, at most 32 (rows and people, W5).
  EXPECT_FALSE(send({{"retainSubjects", Json::Array{"row-b"}}, {"subjectId", "row-b"}, {"templateId", "compact-solid"}, {"templateVersion", 1}}));
  EXPECT_EQ("invalid-thumbnail-retain", reason(state));
  EXPECT_FALSE(send({{"retainSubjects", Json::Array{"Bad Id"}}}));
  EXPECT_EQ("invalid-thumbnail-retain", reason(state));
  Json::Array many; for (int i = 0; i < 33; ++i) many.emplace_back("row-" + std::to_string(i));
  EXPECT_FALSE(send({{"retainSubjects", std::move(many)}}));
  EXPECT_EQ("invalid-thumbnail-retain", reason(state));
  // The published list loses row-a once the package worker republishes.
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  bool pruned = false;
  while (!pruned && std::chrono::steady_clock::now() < deadline) {
    state.observe({});
    const auto snapshot = state.snapshot();
    const auto& rows = snapshot.get("thumbnails")->asArray();
    pruned = std::none_of(rows.begin(), rows.end(), [](const Json& row) { return row.getString("subjectId") == "row-a"; }) &&
        std::any_of(rows.begin(), rows.end(), [](const Json& row) { return row.getString("subjectId") == "row-b"; });
    if (!pruned) std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  EXPECT_TRUE(pruned) << state.snapshot().get("thumbnails")->stringify();
}

namespace {
std::string thumbnailKeyFor(GraphicsInstances& state, const std::string& subject, Json::Object row) {
  static int sequence = 0;
  row["schemaVersion"] = 1; row["requestId"] = "thumb-key-" + std::to_string(++sequence);
  row["clientId"] = "test-client"; row["coreEpoch"] = "test-core"; row["subjectId"] = subject;
  if (!state.apply(Json::Object{{"type", "graphics-template-thumbnail"}, {"graphics", std::move(row)}})) return "refused:" + reason(state);
  return lastResult(state).getString("thumbnailKey");
}
// The content hash Program draws an instance with, as lowercase hex.
std::string programHashFor(GraphicsInstances& state, const std::string& id) {
  readyFor(state, id, uint64_t(rev(state, id)));
  if (!showFor(state, id)) return "show-refused:" + reason(state);
  corevideo::modules::CompositorRenderPlan plan;
  state.append(plan, false);
  for (const auto& layer : plan.layers) if (layer.graphicsInstanceId == id) {
    std::string hex; static constexpr char digits[] = "0123456789abcdef";
    for (auto byte : layer.overlay.graphicsContentHash) { hex += digits[byte >> 4]; hex += digits[byte & 15]; }
    return hex;
  }
  return "no-layer";
}
}  // namespace

TEST(GraphicsSlots, ThumbnailKeyIsTheContentHashProgramDrawsForTheSameRow) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  const Json::Object row{{"templateId", "minimal-accent"}, {"templateVersion", 1},
      {"fields", Json::Object{{"name", "Ada Lovelace"}, {"title", "Analyst"}}},
      {"style", Json::Object{{"accentColor", "#FF8800"}}}};
  const auto key = thumbnailKeyFor(state, "row-ada", row);
  auto create = row; create["scope"] = "global";
  ASSERT_TRUE(state.apply(requestFor("ada", "graphics-instance-create", std::move(create)))) << reason(state);
  EXPECT_EQ(key, programHashFor(state, "ada"));
}

TEST(GraphicsSlots, ThumbnailOfAnInstalledTemplateMatchesProgramAndRenders) {
  double now = 0;
  GraphicsInstances state{"test-core", [&] { return now; }};
  // An operator-installed (not built-in) version: centered-title v2.
  const auto& curated = corevideo::graphics::GraphicsTemplate::curated();
  const auto found = std::find_if(curated.begin(), curated.end(), [](const auto& d) { return d->id() == "centered-title"; });
  ASSERT_NE(curated.end(), found);
  auto document = (*found)->document().asObject(); document["templateVersion"] = 2;
  const auto manifest = Json(std::move(document)).stringify();
  ASSERT_TRUE(graphicsTest::applyRetryingBusy(state, [&] { return requestFor("", "graphics-template-install", {{"manifest", manifest}}); })) << reason(state);
  const auto listed = [&] {
    for (const auto& item : state.snapshot().get("templates")->asArray())
      if (item.getString("templateId") == "centered-title" && item.getNumber("templateVersion") == 2) return true;
    return false;
  };
  auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!listed() && std::chrono::steady_clock::now() < until) { state.observe({}); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
  ASSERT_TRUE(listed());
  const Json::Object row{{"templateId", "centered-title"}, {"templateVersion", 2},
      {"fields", Json::Object{{"heading", "Opening night"}}}, {"palette", Json::Object{{"brand.primary", "#0B1F3AFF"}}}};
  const auto key = thumbnailKeyFor(state, "row-opening", row);
  EXPECT_EQ(64u, key.size()) << key;
  // The worker renders it (or names the backend unsupported on stub builds).
  std::string state_;
  until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  while (std::chrono::steady_clock::now() < until) {
    state.observe({});
    for (const auto& item : state.snapshot().get("thumbnails")->asArray())
      if (item.getString("subjectId") == "row-opening" && item.getString("key") == key) state_ = item.getString("state");
    if (!state_.empty() && state_ != "pending") break;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_TRUE(state_ == "ready" || state_ == "unsupported") << state_;
  auto create = row; create["scope"] = "global";
  ASSERT_TRUE(state.apply(requestFor("opening", "graphics-instance-create", std::move(create)))) << reason(state);
  EXPECT_EQ(key, programHashFor(state, "opening"));
}

// Final review I2: the core's slot interaction rule is the one shared table
// (contracts/graphics-slot-interactions.fixtures.json) the shell also checks.
TEST(GraphicsSlots, InteractionRuleMatchesTheSharedTable) {
  using corevideo::graphics::GraphicsSlot;
  using corevideo::graphics::graphicsSlotsInteract;
  using corevideo::graphics::kGraphicsSlotNames;
  using corevideo::graphics::parseGraphicsSlot;
  std::ifstream input(std::filesystem::path(COREVIDEO_REPO_ROOT) / "contracts" / "graphics-slot-interactions.fixtures.json");
  ASSERT_TRUE(bool(input));
  std::ostringstream buffer; buffer << input.rdbuf();
  const auto table = Json::parse(buffer.str());
  ASSERT_TRUE(table && table->isObject());
  const auto expected = [&](GraphicsSlot a, GraphicsSlot b, bool sameGroup, bool suspends) {
    if (a == GraphicsSlot::Free || b == GraphicsSlot::Free) return false;
    if (a == b) return !(a == GraphicsSlot::TileNames && sameGroup);
    for (const auto& pair : table->get("interactingPairs")->asArray()) {
      const auto& slots = pair.get("slots")->asArray();
      const auto x = parseGraphicsSlot(slots[0].asString()), y = parseGraphicsSlot(slots[1].asString());
      if (!((a == x && b == y) || (a == y && b == x))) continue;
      return pair.getString("when") == "always" || (pair.getString("when") == "lowerThirdSuspendsTileNames" && suspends);
    }
    return false;
  };
  int checked = 0;
  for (std::size_t i = 0; i < kGraphicsSlotNames.size(); ++i)
    for (std::size_t j = 0; j < kGraphicsSlotNames.size(); ++j)
      for (const bool sameGroup : {false, true})
        for (const bool suspends : {false, true}) {
          const auto a = GraphicsSlot(i), b = GraphicsSlot(j);
          EXPECT_EQ(expected(a, b, sameGroup, suspends), graphicsSlotsInteract(a, b, sameGroup, suspends))
              << kGraphicsSlotNames[i] << " / " << kGraphicsSlotNames[j] << " sameGroup=" << sameGroup << " suspends=" << suspends;
          ++checked;
        }
  EXPECT_EQ(11 * 11 * 4, checked);
  // The two pairs the shell used to miss.
  EXPECT_TRUE(graphicsSlotsInteract(GraphicsSlot::FullScreen, GraphicsSlot::LowerThird, false, false));
  EXPECT_TRUE(graphicsSlotsInteract(GraphicsSlot::LowerThird, GraphicsSlot::TileNames, false, true));
  EXPECT_FALSE(graphicsSlotsInteract(GraphicsSlot::LowerThird, GraphicsSlot::TileNames, false, false));
}
