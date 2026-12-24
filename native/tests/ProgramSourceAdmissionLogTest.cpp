#include "core/ProgramSourceAdmissionLog.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

using corevideo::core::ProgramSourceAdmissionLog;
using corevideo::modules::ProgramSourceAdmission;

namespace {

ProgramSourceAdmission admission(const std::string& id, const std::string& state, const std::string& reason) {
  ProgramSourceAdmission value;
  value.sourceId = id;
  value.state = state;
  value.reason = reason;
  return value;
}

std::vector<std::string> run(ProgramSourceAdmissionLog& log, const std::vector<ProgramSourceAdmission>& tick, int ticks) {
  std::vector<std::string> lines;
  for (int i = 0; i < ticks; ++i) {
    auto out = log.observe(tick);
    lines.insert(lines.end(), out.begin(), out.end());
  }
  return lines;
}

bool contains(const std::string& line, const std::string& part) { return line.find(part) != std::string::npos; }

}  // namespace

// Owner report 2026-12-24 16:20: a Tiles take drew empty tiles and no background on
// Program while Preview showed them, and nothing in either log said so. A source
// Program keeps refusing must produce one loud line naming it and the reason.
TEST(ProgramSourceAdmissionLog, NamesASourceProgramCannotDrawOnceItPersists) {
  ProgramSourceAdmissionLog log;
  const std::vector<ProgramSourceAdmission> refused{
      admission("background:media-5f953bd23617", "unavailable", "preparation-failed"),
      admission("16778240", "ready", "gpu-completed-admitted")};
  auto lines = run(log, refused, ProgramSourceAdmissionLog::kReportAfterTicks - 1);
  EXPECT_TRUE(lines.empty()) << "a short preparation gap is ordinary";
  lines = run(log, refused, 1);
  ASSERT_EQ(lines.size(), 1u);
  EXPECT_TRUE(contains(lines[0], "[program-source]"));
  EXPECT_TRUE(contains(lines[0], "background:media-5f953bd23617"));
  EXPECT_TRUE(contains(lines[0], "reason=preparation-failed"));
  EXPECT_FALSE(contains(lines[0], "16778240"));
  // Once per episode, never per frame.
  EXPECT_TRUE(run(log, refused, 600).empty());
}

TEST(ProgramSourceAdmissionLog, ReportsRecoveryAndAReasonChange) {
  ProgramSourceAdmissionLog log;
  run(log, {admission("16782336", "unavailable", "preparation-residency-capacity")},
      ProgramSourceAdmissionLog::kReportAfterTicks);
  auto changed = run(log, {admission("16782336", "unavailable", "preparation-failed")}, 1);
  ASSERT_EQ(changed.size(), 1u);
  EXPECT_TRUE(contains(changed[0], "reason=preparation-failed"));
  auto back = run(log, {admission("16782336", "ready", "gpu-completed-admitted")}, 1);
  ASSERT_EQ(back.size(), 1u);
  EXPECT_TRUE(contains(back[0], "16782336"));
  EXPECT_TRUE(contains(back[0], "back on Program"));
  EXPECT_TRUE(run(log, {admission("16782336", "ready", "gpu-completed-admitted")}, 10).empty());
}

TEST(ProgramSourceAdmissionLog, HeldFramesAreDrawnAndASourceLeavingProgramClosesItsEpisode) {
  ProgramSourceAdmissionLog log;
  // A held frame is a drawn picture (a slow source), not a refusal.
  EXPECT_TRUE(run(log, {admission("16783360", "held", "previous-selection-completed")}, 300).empty());
  run(log, {admission("16783360", "unavailable", "preparation-failed")}, ProgramSourceAdmissionLog::kReportAfterTicks);
  auto left = run(log, {}, 1);
  ASSERT_EQ(left.size(), 1u);
  EXPECT_TRUE(contains(left[0], "left Program"));
  // A later episode is reported again.
  auto again = run(log, {admission("16783360", "unavailable", "preparation-failed")},
                   ProgramSourceAdmissionLog::kReportAfterTicks);
  EXPECT_EQ(again.size(), 1u);
}

TEST(ProgramSourceAdmissionLog, StaysBoundedWithManySources) {
  ProgramSourceAdmissionLog log;
  std::vector<ProgramSourceAdmission> many;
  for (int i = 0; i < 200; ++i) many.push_back(admission("s" + std::to_string(i), "unavailable", "preparation-failed"));
  const auto lines = run(log, many, ProgramSourceAdmissionLog::kReportAfterTicks);
  EXPECT_LE(lines.size(), ProgramSourceAdmissionLog::kMaxTracked);
  EXPECT_LE(log.tracked(), ProgramSourceAdmissionLog::kMaxTracked);
}
