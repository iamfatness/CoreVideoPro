#pragma once

// When the feed engine applies its original sound settings (#1538 phase 2,
// live defect 2026-12-24). SDK-free so the tests can prove the timing;
// docs/reference/zoom-feed.md "Original sound".
//
// The owner's live test (build fd336bf) logged SDKERR_INTERNAL_ERROR (15) for
// every IAudioSettingContext call made after auth and before the join, while
// EnableHDVideo on the same SDK instance succeeded a few ms earlier. The SDK
// documents no moment for these calls, so the feed applies them at every
// moment it can reach and logs every code:
//   PreJoin    after auth, before Join (the only moment EnableAutoJoinAudio
//              still matters);
//   InMeeting  MEETING_STATUS_INMEETING;
//   MicSending the virtual mic's onMicStartSend (audio connected and unmuted),
//              run on the engine's main thread, repeated on each later start
//              until one pass succeeds in full.
// Original input goes first in every pass. Stereo, high fidelity and echo
// cancellation are valid only after it (setting_service_interface.h), so in a
// pass where it fails they are skipped and reported as kSkippedNeedsOriginal.

#include <array>
#include <cstddef>

namespace feed {

enum class AudioSettingMoment { PreJoin, InMeeting, MicSending };

enum class AudioSetting {
    MicOriginalInput,         // EnableMicOriginalInput(true)
    StereoAudio,              // EnableStereoAudio(true), needs original input
    HighFidelityMusicMode,    // EnableHighFidelityMusicMode(true), needs original input
    DisableEchoCancellation,  // DisableEchoCancellation(true), needs original input
    AutoAdjustMicOff,         // EnableAutoAdjustMic(false)
    AutoJoinAudio,            // EnableAutoJoinAudio(true), PreJoin only
};

inline constexpr std::array<AudioSetting, 6> kAudioSettingOrder = {
    AudioSetting::MicOriginalInput,        AudioSetting::StereoAudio,
    AudioSetting::HighFidelityMusicMode,   AudioSetting::DisableEchoCancellation,
    AudioSetting::AutoAdjustMicOff,        AudioSetting::AutoJoinAudio,
};

// Reported for a dependent setting skipped because original input failed in
// the same pass. Never an SDK code (those are >= 0).
inline constexpr int kSkippedNeedsOriginal = -2;

inline const char *AudioSettingName(AudioSetting s)
{
    switch (s) {
    case AudioSetting::MicOriginalInput: return "EnableMicOriginalInput";
    case AudioSetting::StereoAudio: return "EnableStereoAudio";
    case AudioSetting::HighFidelityMusicMode: return "EnableHighFidelityMusicMode";
    case AudioSetting::DisableEchoCancellation: return "DisableEchoCancellation";
    case AudioSetting::AutoAdjustMicOff: return "EnableAutoAdjustMic";
    case AudioSetting::AutoJoinAudio: return "EnableAutoJoinAudio";
    }
    return "unknown";
}

inline const char *AudioSettingMomentName(AudioSettingMoment m)
{
    switch (m) {
    case AudioSettingMoment::PreJoin: return "pre_join";
    case AudioSettingMoment::InMeeting: return "in_meeting";
    case AudioSettingMoment::MicSending: return "mic_sending";
    }
    return "unknown";
}

inline bool NeedsOriginalInput(AudioSetting s)
{
    return s == AudioSetting::StereoAudio || s == AudioSetting::HighFidelityMusicMode ||
           s == AudioSetting::DisableEchoCancellation;
}

inline bool AppliesAt(AudioSetting s, AudioSettingMoment m)
{
    // Auto-join audio is a join-time preference; once in the meeting it is moot.
    return s != AudioSetting::AutoJoinAudio || m == AudioSettingMoment::PreJoin;
}

class AudioSettingsPlan {
public:
    // A new join: every moment is due again.
    void BeginJoin()
    {
        micSendingDone_ = false;
        passes_ = 0;
        lastPassOk_ = false;
    }

    // PreJoin and InMeeting run whenever they happen (once per join each).
    // MicSending runs on every mic start until one of its passes succeeds.
    [[nodiscard]] bool ShouldRun(AudioSettingMoment m) const
    {
        return m != AudioSettingMoment::MicSending || !micSendingDone_;
    }

    // One pass in order. apply(setting) makes the SDK call and returns its
    // code (0 = success); report(setting, code) logs it, including skips.
    // Returns true when every applied setting returned 0 and none was skipped.
    template <class Apply, class Report>
    bool RunPass(AudioSettingMoment moment, Apply &&apply, Report &&report)
    {
        bool ok = true;
        bool original_ok = false;
        for (const AudioSetting s : kAudioSettingOrder) {
            if (!AppliesAt(s, moment)) continue;
            int code;
            if (NeedsOriginalInput(s) && !original_ok)
                code = kSkippedNeedsOriginal;
            else
                code = apply(s);
            if (s == AudioSetting::MicOriginalInput) original_ok = code == 0;
            if (code != 0) ok = false;
            report(s, code);
        }
        ++passes_;
        lastPassOk_ = ok;
        if (moment == AudioSettingMoment::MicSending && ok) micSendingDone_ = true;
        return ok;
    }

    [[nodiscard]] int passes() const { return passes_; }
    [[nodiscard]] bool lastPassOk() const { return lastPassOk_; }

private:
    bool micSendingDone_ = false;
    bool lastPassOk_ = false;
    int passes_ = 0;
};

}  // namespace feed
