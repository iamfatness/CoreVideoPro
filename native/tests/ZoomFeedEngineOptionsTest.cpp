// The Zoom feed engine's SDK init options and audio settings timing (#1538
// phase 2, live defects 2026-12-24): engine/feed/feed_sdk_options.h and
// engine/feed/feed_audio_settings.h, SDK-free.

#include "feed_audio_settings.h"
#include "feed_sdk_options.h"

#include <gtest/gtest.h>

#include <cstring>
#include <cwchar>
#include <string>
#include <utility>
#include <vector>

namespace {

// Same member layout as ZOOMSDK::InitParam.obConfigOpts.sdkPathPostfix, for the
// Windows (wide) and macOS/Linux (narrow) zchar_t.
struct WideConfig { const wchar_t *sdkPathPostfix = nullptr; };
struct WideInit { WideConfig obConfigOpts; };
struct NarrowConfig { const char *sdkPathPostfix = nullptr; };
struct NarrowInit { NarrowConfig obConfigOpts; };

TEST(ZoomFeedSdkOptions, FeedEngineGetsItsOwnSdkPathPostfix)
{
    WideInit wide;
    feed::ApplyRoleInitOptions(wide, feed::EngineRole::Feed);
    ASSERT_NE(wide.obConfigOpts.sdkPathPostfix, nullptr);
    EXPECT_EQ(std::wcscmp(wide.obConfigOpts.sdkPathPostfix, L"cvpfeed"), 0);

    NarrowInit narrow;
    feed::ApplyRoleInitOptions(narrow, feed::EngineRole::Feed);
    ASSERT_NE(narrow.obConfigOpts.sdkPathPostfix, nullptr);
    EXPECT_STREQ(narrow.obConfigOpts.sdkPathPostfix, "cvpfeed");
}

TEST(ZoomFeedSdkOptions, MainEngineKeepsTheSdkDefaultPath)
{
    WideInit wide;
    feed::ApplyRoleInitOptions(wide, feed::EngineRole::Main);
    EXPECT_EQ(wide.obConfigOpts.sdkPathPostfix, nullptr);

    NarrowInit narrow;
    feed::ApplyRoleInitOptions(narrow, feed::EngineRole::Main);
    EXPECT_EQ(narrow.obConfigOpts.sdkPathPostfix, nullptr);

    EXPECT_EQ(feed::SdkPathPostfix(feed::EngineRole::Main), nullptr);
    EXPECT_EQ(feed::SdkPathPostfixW(feed::EngineRole::Main), nullptr);
}

TEST(ZoomFeedSdkOptions, MainRoleNeverOverwritesWhatTheCallerSet)
{
    WideInit wide;
    wide.obConfigOpts.sdkPathPostfix = L"caller";
    feed::ApplyRoleInitOptions(wide, feed::EngineRole::Main);
    EXPECT_EQ(std::wcscmp(wide.obConfigOpts.sdkPathPostfix, L"caller"), 0);
}

TEST(ZoomFeedSdkOptions, TheTwoRolesNeverShareAPath)
{
    // Either engine may InitSDK first: the paths differ in both orders because
    // they differ at all (default vs postfixed).
    const wchar_t *mainPath = feed::SdkPathPostfixW(feed::EngineRole::Main);
    const wchar_t *feedPath = feed::SdkPathPostfixW(feed::EngineRole::Feed);
    EXPECT_NE(mainPath, feedPath);
    ASSERT_NE(feedPath, nullptr);
    EXPECT_GT(std::wcslen(feedPath), 0u);
}

using Calls = std::vector<std::pair<feed::AudioSetting, int>>;

struct Recorder {
    Calls applied;
    Calls reported;
    std::vector<std::pair<feed::AudioSetting, int>> codes;  // per-setting return code, default 0

    int CodeFor(feed::AudioSetting s) const
    {
        for (const auto &[setting, code] : codes)
            if (setting == s) return code;
        return 0;
    }

    bool Run(feed::AudioSettingsPlan &plan, feed::AudioSettingMoment moment)
    {
        return plan.RunPass(
            moment,
            [this](feed::AudioSetting s) {
                const int code = CodeFor(s);
                applied.emplace_back(s, code);
                return code;
            },
            [this](feed::AudioSetting s, int code) { reported.emplace_back(s, code); });
    }
};

TEST(ZoomFeedAudioSettings, PreJoinAppliesEverySettingOriginalInputFirst)
{
    feed::AudioSettingsPlan plan;
    plan.BeginJoin();
    Recorder r;
    EXPECT_TRUE(r.Run(plan, feed::AudioSettingMoment::PreJoin));
    ASSERT_EQ(r.applied.size(), 6u);
    EXPECT_EQ(r.applied.front().first, feed::AudioSetting::MicOriginalInput);
    EXPECT_EQ(r.applied.back().first, feed::AudioSetting::AutoJoinAudio);
    EXPECT_EQ(r.reported, r.applied);
}

TEST(ZoomFeedAudioSettings, LiveFailureAtPreJoinIsLoggedAndRetriedInTheMeeting)
{
    // The owner's live run: every call returned 15 (SDKERR_INTERNAL_ERROR)
    // after auth and before the join.
    feed::AudioSettingsPlan plan;
    plan.BeginJoin();
    Recorder r;
    r.codes = {{feed::AudioSetting::MicOriginalInput, 15},
               {feed::AudioSetting::AutoAdjustMicOff, 15},
               {feed::AudioSetting::AutoJoinAudio, 15}};
    EXPECT_FALSE(r.Run(plan, feed::AudioSettingMoment::PreJoin));
    // Dependents are not called without original input, but each is reported.
    EXPECT_EQ(r.applied.size(), 3u);
    ASSERT_EQ(r.reported.size(), 6u);
    for (const auto &[setting, code] : r.reported) {
        if (feed::NeedsOriginalInput(setting))
            EXPECT_EQ(code, feed::kSkippedNeedsOriginal) << feed::AudioSettingName(setting);
        else
            EXPECT_EQ(code, 15) << feed::AudioSettingName(setting);
    }

    // In the meeting the SDK accepts them: the InMeeting pass runs and applies
    // all but auto-join (a join-time preference).
    EXPECT_TRUE(plan.ShouldRun(feed::AudioSettingMoment::InMeeting));
    Recorder in;
    EXPECT_TRUE(in.Run(plan, feed::AudioSettingMoment::InMeeting));
    ASSERT_EQ(in.applied.size(), 5u);
    EXPECT_EQ(in.applied.front().first, feed::AudioSetting::MicOriginalInput);
    for (const auto &[setting, code] : in.applied) EXPECT_NE(setting, feed::AudioSetting::AutoJoinAudio);
}

TEST(ZoomFeedAudioSettings, MicSendingRepeatsUntilOnePassSucceeds)
{
    feed::AudioSettingsPlan plan;
    plan.BeginJoin();
    Recorder fail;
    fail.codes = {{feed::AudioSetting::MicOriginalInput, 15}};
    ASSERT_TRUE(plan.ShouldRun(feed::AudioSettingMoment::MicSending));
    EXPECT_FALSE(fail.Run(plan, feed::AudioSettingMoment::MicSending));
    // Still due at the next mic start.
    ASSERT_TRUE(plan.ShouldRun(feed::AudioSettingMoment::MicSending));
    Recorder ok;
    EXPECT_TRUE(ok.Run(plan, feed::AudioSettingMoment::MicSending));
    EXPECT_EQ(ok.applied.size(), 5u);
    // Done for this join: later mic starts (unmutes) make no SDK calls.
    EXPECT_FALSE(plan.ShouldRun(feed::AudioSettingMoment::MicSending));
    // In-meeting and pre-join are never suppressed.
    EXPECT_TRUE(plan.ShouldRun(feed::AudioSettingMoment::InMeeting));
    EXPECT_TRUE(plan.ShouldRun(feed::AudioSettingMoment::PreJoin));
    // A new join makes the mic-start pass due again.
    plan.BeginJoin();
    EXPECT_TRUE(plan.ShouldRun(feed::AudioSettingMoment::MicSending));
}

TEST(ZoomFeedAudioSettings, ADependentFailureFailsThePassButKeepsTheOthers)
{
    feed::AudioSettingsPlan plan;
    plan.BeginJoin();
    Recorder r;
    r.codes = {{feed::AudioSetting::HighFidelityMusicMode, 15}};
    EXPECT_FALSE(r.Run(plan, feed::AudioSettingMoment::MicSending));
    // Original input succeeded, so every dependent was really called.
    EXPECT_EQ(r.applied.size(), 5u);
    EXPECT_TRUE(plan.ShouldRun(feed::AudioSettingMoment::MicSending));
}

TEST(ZoomFeedAudioSettings, NamesMatchTheSdkCallsAndMoments)
{
    EXPECT_STREQ(feed::AudioSettingName(feed::AudioSetting::MicOriginalInput), "EnableMicOriginalInput");
    EXPECT_STREQ(feed::AudioSettingName(feed::AudioSetting::DisableEchoCancellation), "DisableEchoCancellation");
    EXPECT_STREQ(feed::AudioSettingName(feed::AudioSetting::AutoAdjustMicOff), "EnableAutoAdjustMic");
    EXPECT_STREQ(feed::AudioSettingMomentName(feed::AudioSettingMoment::PreJoin), "pre_join");
    EXPECT_STREQ(feed::AudioSettingMomentName(feed::AudioSettingMoment::InMeeting), "in_meeting");
    EXPECT_STREQ(feed::AudioSettingMomentName(feed::AudioSettingMoment::MicSending), "mic_sending");
}

}  // namespace
