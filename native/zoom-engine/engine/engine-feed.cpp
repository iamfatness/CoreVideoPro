#include "engine-feed.h"

#include "engine-settings.h"
#include "engine-writer.h"
#include "feed/feed_audio_settings.h"
#include "feed/feed_runner.h"

#include <setting_service_interface.h>
#if __has_include(<meeting_service_components/meeting_audio_interface.h>)
#include <meeting_service_components/meeting_audio_interface.h>
#include <meeting_service_components/meeting_participants_ctrl_interface.h>
#include <meeting_service_components/meeting_video_interface.h>
#else
#include <meeting_audio_interface.h>
#include <meeting_participants_ctrl_interface.h>
#include <meeting_video_interface.h>
#endif
#if __has_include(<rawdata/zoom_rawdata_api.h>)
#include <rawdata/zoom_rawdata_api.h>
#include <rawdata/rawdata_audio_helper_interface.h>
#include <rawdata/rawdata_video_source_helper_interface.h>
#else
#include <zoom_rawdata_api.h>
#include <rawdata_audio_helper_interface.h>
#include <rawdata_video_source_helper_interface.h>
#endif

#include <atomic>
#include <memory>
#include <mutex>
#include <string>

namespace {

void log_code(const char *stage, const char *name, int code)
{
    EngineIpc::write(std::string(R"({"cmd":"debug","stage":")") + stage + R"(","name":")" + name +
                     R"(","code":)" + std::to_string(code) + "}");
}

// The virtual mic. The SDK hands us its sender at onMicInitialize; the pacer
// sends 48 kHz stereo 16-bit through it only inside onMicStartSend..Stop.
class FeedMic final : public ZOOMSDK::IZoomSDKVirtualAudioMicEvent, public feed::AudioSink {
public:
    feed::Runner *runner = nullptr;
    // Set at each mic start; the main thread's tick runs the MicSending pass.
    std::atomic<bool> settings_pass_wanted{false};

    void onMicInitialize(ZOOMSDK::IZoomSDKAudioRawDataSender *sender) override
    {
        sender_.store(sender);
        if (runner) runner->SetMicState(feed::WindowState::Ready);
        EngineIpc::write(R"({"cmd":"debug","stage":"feed_mic_initialized"})");
    }
    void onMicStartSend() override
    {
        sending_.store(true);
        settings_pass_wanted.store(true);
        if (runner) runner->SetMicState(feed::WindowState::Sending);
    }
    void onMicStopSend() override
    {
        sending_.store(false);
        if (runner) runner->SetMicState(feed::WindowState::Ready);
    }
    void onMicUninitialized() override
    {
        sending_.store(false);
        sender_.store(nullptr);
        if (runner) runner->SetMicState(feed::WindowState::Off);
    }

    bool CanSend() override { return sending_.load() && sender_.load() != nullptr; }
    bool Send(const int16_t *stereo, int frames) override
    {
        auto *sender = sender_.load();
        if (!sender) return false;
        const unsigned int bytes = static_cast<unsigned int>(frames) * 2u * sizeof(int16_t);
        const auto err = sender->send(reinterpret_cast<char *>(const_cast<int16_t *>(stereo)), bytes,
                                      static_cast<int>(kFeedAudioSampleRate), ZOOMSDK::ZoomSDKAudioChannel_Stereo);
        if (err != ZOOMSDK::SDKERR_SUCCESS && ++errors_logged_ <= 5) log_code("feed_mic_send", "send", static_cast<int>(err));
        return err == ZOOMSDK::SDKERR_SUCCESS;
    }

private:
    std::atomic<ZOOMSDK::IZoomSDKAudioRawDataSender *> sender_{nullptr};
    std::atomic<bool> sending_{false};
    int errors_logged_ = 0;
};

// The external camera: Program pictures, I420 BT.709 limited range.
class FeedCamera final : public ZOOMSDK::IZoomSDKVideoSource, public feed::VideoSink {
public:
    feed::Runner *runner = nullptr;

    void onInitialize(ZOOMSDK::IZoomSDKVideoSender *sender,
                      ZOOMSDK::IList<ZOOMSDK::VideoSourceCapability> *support_cap_list,
                      ZOOMSDK::VideoSourceCapability &suggest_cap) override
    {
        sender_.store(sender);
        log_caps("feed_video_initialize", support_cap_list, suggest_cap);
        if (runner) {
            runner->SetSuggestion(suggest_cap.width, suggest_cap.height, suggest_cap.frame);
            runner->SetVideoState(feed::WindowState::Ready);
        }
    }
    void onPropertyChange(ZOOMSDK::IList<ZOOMSDK::VideoSourceCapability> *support_cap_list,
                          ZOOMSDK::VideoSourceCapability suggest_cap) override
    {
        log_caps("feed_video_property_change", support_cap_list, suggest_cap);
        if (runner) runner->SetSuggestion(suggest_cap.width, suggest_cap.height, suggest_cap.frame);
    }
    void onStartSend() override
    {
        sending_.store(true);
        if (runner) runner->SetVideoState(feed::WindowState::Sending);
    }
    void onStopSend() override
    {
        sending_.store(false);
        if (runner) runner->SetVideoState(feed::WindowState::Ready);
    }
    void onUninitialized() override
    {
        sending_.store(false);
        sender_.store(nullptr);
        if (runner) runner->SetVideoState(feed::WindowState::Off);
    }

    bool CanSend() override { return sending_.load() && sender_.load() != nullptr; }
    bool Send(const uint8_t *i420, uint32_t width, uint32_t height) override
    {
        auto *sender = sender_.load();
        if (!sender) return false;
        const int length = static_cast<int>(feed_i420_size(width, height));
        const auto err = sender->sendVideoFrame(reinterpret_cast<char *>(const_cast<uint8_t *>(i420)),
                                                static_cast<int>(width), static_cast<int>(height), length, 0);
        if (err != ZOOMSDK::SDKERR_SUCCESS && ++errors_logged_ <= 5)
            log_code("feed_video_send", "sendVideoFrame", static_cast<int>(err));
        return err == ZOOMSDK::SDKERR_SUCCESS;
    }

private:
    static void log_caps(const char *stage, ZOOMSDK::IList<ZOOMSDK::VideoSourceCapability> *caps,
                         const ZOOMSDK::VideoSourceCapability &suggest)
    {
        std::string line = std::string(R"({"cmd":"debug","stage":")") + stage + R"(","suggest":")" +
                           std::to_string(suggest.width) + "x" + std::to_string(suggest.height) + "@" +
                           std::to_string(suggest.frame) + R"(","caps":[)";
        const int count = caps ? caps->GetCount() : 0;
        for (int i = 0; i < count; ++i) {
            const auto cap = caps->GetItem(i);
            if (i) line += ",";
            line += "\"" + std::to_string(cap.width) + "x" + std::to_string(cap.height) + "@" +
                    std::to_string(cap.frame) + "\"";
        }
        EngineIpc::write(line + "]}");
    }

    std::atomic<ZOOMSDK::IZoomSDKVideoSender *> sender_{nullptr};
    std::atomic<bool> sending_{false};
    int errors_logged_ = 0;
};

// Zoom's own audio processing off for the feed mic, where the SDK allows it.
// When: feed/feed_audio_settings.h (pre-join, in meeting, at mic start). Every
// code is logged as feed_audio_setting with its moment, then what the SDK reads
// back as feed_audio_readback; the live check confirms what a virtual mic
// honours.
int apply_audio_setting(ZOOMSDK::IAudioSettingContext *audio, feed::AudioSetting s)
{
    switch (s) {
    case feed::AudioSetting::MicOriginalInput: return static_cast<int>(audio->EnableMicOriginalInput(true));
#if defined(WIN32)
    case feed::AudioSetting::StereoAudio: return static_cast<int>(audio->EnableStereoAudio(true));
    case feed::AudioSetting::HighFidelityMusicMode: return static_cast<int>(audio->EnableHighFidelityMusicMode(true));
#else
    case feed::AudioSetting::StereoAudio:
    case feed::AudioSetting::HighFidelityMusicMode: return static_cast<int>(ZOOMSDK::SDKERR_NO_IMPL);
#endif
    case feed::AudioSetting::DisableEchoCancellation: return static_cast<int>(audio->DisableEchoCancellation(true));
    case feed::AudioSetting::AutoAdjustMicOff: return static_cast<int>(audio->EnableAutoAdjustMic(false));
    case feed::AudioSetting::AutoJoinAudio: return static_cast<int>(audio->EnableAutoJoinAudio(true));
    }
    return -1;
}

void apply_original_sound(feed::AudioSettingsPlan &plan, feed::AudioSettingMoment moment)
{
    const char *when = feed::AudioSettingMomentName(moment);
    auto *settings = engine_settings::get();
    auto *audio = settings ? settings->GetAudioSettings() : nullptr;
    if (!audio) {
        EngineIpc::write(std::string(R"({"cmd":"debug","stage":"feed_audio_setting","moment":")") + when +
                         R"(","name":")" + (settings ? "GetAudioSettings" : "CreateSettingService") +
                         R"(","code":-1})");
        return;
    }
    const bool ok = plan.RunPass(
        moment, [audio](feed::AudioSetting s) { return apply_audio_setting(audio, s); },
        [when](feed::AudioSetting s, int code) {
            EngineIpc::write(std::string(R"({"cmd":"debug","stage":"feed_audio_setting","moment":")") + when +
                             R"(","name":")" + feed::AudioSettingName(s) + R"(","code":)" +
                             std::to_string(code) +
                             (code == feed::kSkippedNeedsOriginal ? R"(,"skipped":"needs_original_input")" : "") +
                             "}");
        });
    std::string readback = std::string(R"({"cmd":"debug","stage":"feed_audio_readback","moment":")") + when +
                           R"(","pass_ok":)" + (ok ? "true" : "false") + R"(,"original_input":)" +
                           (audio->IsMicOriginalInputEnable() ? "true" : "false");
#if defined(WIN32)
    readback += std::string(R"(,"stereo":)") + (audio->IsStereoAudioEnable() ? "true" : "false") +
                // The SDK's getter is named "...Disabled" but documented as
                // "is enabled"; logged raw under its own name, not interpreted.
                R"(,"IsHighFidelityMusicModeDisabled":)" + (audio->IsHighFidelityMusicModeDisabled() ? "true" : "false");
#endif
    readback += std::string(R"(,"echo_cancellation_disabled":)") +
                (audio->IsEchoCancellationDisabled() ? "true" : "false") + R"(,"auto_adjust_mic":)" +
                (audio->IsAutoAdjustMicEnabled() ? "true" : "false") + R"(,"auto_join_audio":)" +
                (audio->IsAutoJoinAudioEnabled() ? "true" : "false") + "}";
    EngineIpc::write(readback);
}

}  // namespace

struct EngineFeed::Impl {
    std::string token;
    FeedMic mic;
    FeedCamera camera;
    feed::SteadyClock clock;
    std::unique_ptr<feed::Runner> runner;
    feed::AudioSettingsPlan audio_settings;
    bool installed = false;
};

EngineFeed &EngineFeed::instance()
{
    static EngineFeed feed;
    return feed;
}

EngineFeed::Impl *EngineFeed::impl()
{
    static Impl state;
    return &state;
}

void EngineFeed::configure(const std::string &ipc_token)
{
    impl()->token = ipc_token;
}

bool EngineFeed::installed() const
{
    return const_cast<EngineFeed *>(this)->impl()->installed;
}

void EngineFeed::install()
{
    auto &s = *impl();
    // Every join starts a new settings plan and its PreJoin pass, even when the
    // sources are already in place from an earlier join in this process.
    s.audio_settings.BeginJoin();
    s.mic.settings_pass_wanted.store(false);
    apply_original_sound(s.audio_settings, feed::AudioSettingMoment::PreJoin);
    if (s.installed) return;
    if (!s.runner) {
        feed::RunnerOptions options;
        options.ipcToken = s.token;
        s.runner = std::make_unique<feed::Runner>(options, s.mic, s.camera, s.clock,
                                                  [](const std::string &line) { EngineIpc::write(line); });
        s.mic.runner = s.runner.get();
        s.camera.runner = s.runner.get();
    }
    auto *audio = ZOOMSDK::GetAudioRawdataHelper();
    log_code("feed_install", "setExternalAudioSource",
             audio ? static_cast<int>(audio->setExternalAudioSource(&s.mic)) : -1);
    auto *video = ZOOMSDK::GetRawdataVideoSourceHelper();
    log_code("feed_install", "setExternalVideoSource",
             // Meeting SDK 7.1.5: the frame format is declared once, here. The
             // Program tap is BT.709 limited range (docs/reference/output-colour.md).
             video ? static_cast<int>(video->setExternalVideoSource(&s.camera, ZOOMSDK::FrameDataFormat_I420_LIMITED))
                   : -1);
    s.runner->Start();
    s.installed = true;
}

void EngineFeed::on_joined(ZOOMSDK::IMeetingService *svc)
{
    if (!svc) return;
    auto &s = *impl();
    if (s.installed && s.audio_settings.ShouldRun(feed::AudioSettingMoment::InMeeting))
        apply_original_sound(s.audio_settings, feed::AudioSettingMoment::InMeeting);
    auto *parts = svc->GetMeetingParticipantsController();
    auto *me = parts ? parts->GetMySelfUser() : nullptr;
    const unsigned int my_id = me ? me->GetUserID() : 0;
    auto *audio = svc->GetMeetingAudioController();
    log_code("feed_joined", "UnMuteAudio", audio && my_id ? static_cast<int>(audio->UnMuteAudio(my_id)) : -1);
    auto *video = svc->GetMeetingVideoController();
    log_code("feed_joined", "UnmuteVideo", video ? static_cast<int>(video->UnmuteVideo()) : -1);
}

void EngineFeed::main_thread_tick()
{
    auto &s = *impl();
    if (!s.installed || !s.mic.settings_pass_wanted.exchange(false)) return;
    if (s.audio_settings.ShouldRun(feed::AudioSettingMoment::MicSending))
        apply_original_sound(s.audio_settings, feed::AudioSettingMoment::MicSending);
}

void EngineFeed::shutdown()
{
    auto &s = *impl();
    if (!s.installed) return;
    if (s.runner) s.runner->Stop();
    if (auto *audio = ZOOMSDK::GetAudioRawdataHelper()) audio->setExternalAudioSource(nullptr);
    if (auto *video = ZOOMSDK::GetRawdataVideoSourceHelper())
        video->setExternalVideoSource(nullptr, ZOOMSDK::FrameDataFormat_I420_LIMITED);
    s.installed = false;
}
