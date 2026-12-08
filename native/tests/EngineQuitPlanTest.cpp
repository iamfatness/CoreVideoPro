// The macOS engine's quit ORDER (zoom-engine/engine/engine-quit-plan.h).
// Status integers are FIXTURE constants copied from the SDK header, never from
// the implementation (plan-authoring rule 2):
//   ZoomSDKMeetingStatus  ZoomSDK.framework/Headers/ZoomSDKErrors.h:454-482
//   Idle 0, Connecting 1, WaitingForHost 2, InMeeting 3, Disconnecting 4,
//   Reconnecting 5, Failed 6, Ended 7, AudioReady 8, OtherMeetingInProgress 9,
//   InWaitingRoom 10, Webinar_Promote 12, Webinar_Depromote 13,
//   Join_Breakout_Room 14, Leave_Breakout_Room 15
#include <gtest/gtest.h>

#include <algorithm>

#include "engine-quit-plan.h"

using engine_quit::QuitStep;

namespace {
long indexOf(const std::vector<QuitStep>& steps, QuitStep step) {
    auto it = std::find(steps.begin(), steps.end(), step);
    return it == steps.end() ? -1 : static_cast<long>(it - steps.begin());
}
}  // namespace

TEST(EngineQuitPlan, InAMeetingLeavesAndWaitsBeforeTheSdkIsTornDown) {
    const auto steps = engine_quit::quitSequence(true);
    const long stopMedia = indexOf(steps, QuitStep::StopRawMedia);
    const long leave = indexOf(steps, QuitStep::LeaveMeeting);
    const long await = indexOf(steps, QuitStep::AwaitMeetingEnded);
    const long closeIpc = indexOf(steps, QuitStep::CloseIpc);
    const long unInit = indexOf(steps, QuitStep::UnInitSdk);
    const long exitStep = indexOf(steps, QuitStep::Exit);
    ASSERT_GE(stopMedia, 0);
    ASSERT_GE(leave, 0);
    ASSERT_GE(await, 0);
    EXPECT_LT(stopMedia, leave);
    EXPECT_LT(leave, await);
    // IPC stays open across the wait: the status delegate writes "left".
    EXPECT_LT(await, closeIpc);
    EXPECT_LT(closeIpc, unInit);
    EXPECT_LT(unInit, exitStep);
    EXPECT_EQ(exitStep, static_cast<long>(steps.size()) - 1);
}

TEST(EngineQuitPlan, WithNoMeetingTheQuitIsExactlyTheOldPath) {
    const std::vector<QuitStep> expected{QuitStep::StopComms, QuitStep::StopHeartbeat,
                                         QuitStep::CloseIpc, QuitStep::UnInitSdk,
                                         QuitStep::Exit};
    EXPECT_EQ(engine_quit::quitSequence(false), expected);
}

TEST(EngineQuitPlan, OnlyIdleFailedAndEndedHoldNoSeat) {
    for (int s : {0, 6, 7}) {
        EXPECT_TRUE(engine_quit::meetingEnded(s)) << s;
        EXPECT_FALSE(engine_quit::needsLeave(true, s)) << s;
    }
    for (int s : {1, 2, 3, 4, 5, 8, 9, 10, 12, 13, 14, 15}) {
        EXPECT_FALSE(engine_quit::meetingEnded(s)) << s;
        EXPECT_TRUE(engine_quit::needsLeave(true, s)) << s;
    }
}

TEST(EngineQuitPlan, NoMeetingServiceMeansNothingToLeave) {
    EXPECT_FALSE(engine_quit::needsLeave(false, 3));  // InMeeting, but no service
}

TEST(EngineQuitPlan, TheWaitIsBoundedAndASignalLeavesRoomBeforeTheCoresKill) {
    using engine_quit::QuitTrigger;
    EXPECT_EQ(engine_quit::leaveWaitMs(QuitTrigger::QuitCommand), 3000);
    EXPECT_EQ(engine_quit::leaveWaitMs(QuitTrigger::PeerClosed), 3000);
    // The core SIGKILLs ~1000 ms after SIGTERM (ZoomEngineProcess.cpp POSIX
    // stop()); the signal wait must end well before that.
    EXPECT_GT(engine_quit::leaveWaitMs(QuitTrigger::Signal), 0);
    EXPECT_LE(engine_quit::leaveWaitMs(QuitTrigger::Signal), 700);
}
