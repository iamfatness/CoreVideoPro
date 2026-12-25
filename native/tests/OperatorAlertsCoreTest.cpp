// #1562 (owner ruling 2026-12-24 20:36): "We need a memory warning or something that tells
// us there is a problem." The core's operatorAlerts node carries low/critical commit memory
// and the Program sources drawn without a picture; the shell shows both. These drive each
// condition with its test-only seam and check that it is raised and that recovery clears it.

#include "core/MediaCore.h"
#include "core/ProgramSourceAdmissionLog.h"
#include "core/SystemMemoryPolicy.h"
#include "modules/Interfaces.h"

#include <gtest/gtest.h>

#include <chrono>
#include <string>
#include <thread>

namespace {
constexpr std::uint64_t kMb = 1024ull * 1024;

struct SeamReset {
  ~SeamReset() {
    corevideo::core::setSystemMemoryCommitAvailableForTest(0);
    corevideo::core::setProgramSourcePreparationFailureForTest("zoom:7", false);
  }
};

const corevideo::rpc::Json& alertsOf(const corevideo::rpc::Json& state) {
  const auto* alerts = state.get("operatorAlerts");
  EXPECT_NE(alerts, nullptr);
  static const corevideo::rpc::Json empty = corevideo::rpc::Json::Object{};
  return alerts ? *alerts : empty;
}

// The observation owner samples memory at most once a second; wait for the level.
corevideo::rpc::Json awaitMemoryLevel(corevideo::core::MediaCore& core, const std::string& level) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  for (;;) {
    auto state = core.sessionState();
    const auto* alerts = state.get("operatorAlerts");
    if ((alerts && alerts->getString("memoryLevel") == level) || std::chrono::steady_clock::now() >= deadline) return state;
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
}

size_t notDrawingCount(const corevideo::rpc::Json& state) {
  const auto* list = alertsOf(state).get("programSourcesNotDrawing");
  return list && list->isArray() ? list->asArray().size() : 0;
}
}  // namespace

TEST(OperatorAlerts, ForcedLowAndCriticalCommitRaiseTheMemoryAlertAndRecoveryClearsIt) {
  SeamReset reset;
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  corevideo::core::setSystemMemoryCommitAvailableForTest(1536 * kMb);
  auto state = awaitMemoryLevel(core, "low");
  EXPECT_EQ(alertsOf(state).getString("memoryLevel"), "low");
  EXPECT_EQ(alertsOf(state).getNumber("commitAvailableMb"), 1536);

  corevideo::core::setSystemMemoryCommitAvailableForTest(900 * kMb);
  state = awaitMemoryLevel(core, "critical");
  EXPECT_EQ(alertsOf(state).getString("memoryLevel"), "critical");
  EXPECT_EQ(alertsOf(state).getNumber("commitAvailableMb"), 900);

  corevideo::core::setSystemMemoryCommitAvailableForTest(16384 * kMb);
  state = awaitMemoryLevel(core, "ok");
  EXPECT_EQ(alertsOf(state).getString("memoryLevel"), "ok");
}

TEST(OperatorAlerts, ForcedPreparationFailureRaisesProgramNotDrawingAfterThirtyFramesAndRecoveryClearsIt) {
  SeamReset reset;
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  (void)core.applyCommand(corevideo::rpc::Json::Object{{"type", "load-scene-graph"}, {"sceneId", "tiles"}});
  corevideo::core::setProgramSourcePreparationFailureForTest("zoom:7", true);
  for (int tick = 0; tick < corevideo::core::ProgramSourceAdmissionLog::kReportAfterTicks - 1; ++tick) core.renderDisplayTick();
  EXPECT_EQ(notDrawingCount(core.sessionState()), 0u) << "a brief miss is not an alert";
  core.renderDisplayTick();
  const auto raised = core.sessionState();
  ASSERT_EQ(notDrawingCount(raised), 1u);
  const auto& source = alertsOf(raised).get("programSourcesNotDrawing")->asArray().front();
  EXPECT_EQ(source.getString("sourceId"), "zoom:7");
  EXPECT_EQ(source.getString("reason"), "preparation-failed");

  corevideo::core::setProgramSourcePreparationFailureForTest("zoom:7", false);
  core.renderDisplayTick();
  EXPECT_EQ(notDrawingCount(core.sessionState()), 0u);
}

TEST(OperatorAlerts, NotDrawingListsOnlyReportedEpisodes) {
  corevideo::core::ProgramSourceAdmissionLog log;
  corevideo::modules::ProgramSourceAdmission unavailable;
  unavailable.sourceId = "media:clip"; unavailable.state = "unavailable"; unavailable.reason = "preparation-residency-capacity";
  for (int tick = 0; tick < corevideo::core::ProgramSourceAdmissionLog::kReportAfterTicks; ++tick) (void)log.observe({unavailable});
  ASSERT_EQ(log.notDrawing().size(), 1u);
  EXPECT_EQ(log.notDrawing().front().reason, "preparation-residency-capacity");
  auto ready = unavailable; ready.state = "ready"; ready.reason = "gpu-completed-admitted";
  (void)log.observe({ready});
  EXPECT_TRUE(log.notDrawing().empty());
}
