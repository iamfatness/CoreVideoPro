#include "graphics/GraphicsInstances.h"
#include "graphics/GraphicsSlots.h"
#include "gtest/gtest.h"

#include <string>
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
