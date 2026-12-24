#include "engine-feed.h"

#include "engine-writer.h"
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

    void onMicInitialize(ZOOMSDK::IZoomSDKAudioRawDataSender *sender) override
    {
        sender_.store(sender);
        if (runner) runner->SetMicState(feed::WindowState::Ready);
        EngineIpc::write(R"({"cmd":"debug","stage":"feed_mic_initialized"})");
    }
    void onMicStartSend() override
    {
        sending_.store(true);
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
// Stereo, high fidelity and echo cancellation are valid only after original
// input (setting_service_interface.h). Every code is logged; the live check
// confirms what a virtual mic honours.
void apply_original_sound()
{
    ZOOMSDK::ISettingService *settings = nullptr;
    const auto created = ZOOMSDK::CreateSettingService(&settings);
    if (created != ZOOMSDK::SDKERR_SUCCESS || !settings) {
        log_code("feed_audio_setting", "CreateSettingService", static_cast<int>(created));
        return;
    }
    if (auto *audio = settings->GetAudioSettings()) {
        log_code("feed_audio_setting", "EnableMicOriginalInput", static_cast<int>(audio->EnableMicOriginalInput(true)));
#if defined(WIN32)
        log_code("feed_audio_setting", "EnableStereoAudio", static_cast<int>(audio->EnableStereoAudio(true)));
        log_code("feed_audio_setting", "EnableHighFidelityMusicMode",
                 static_cast<int>(audio->EnableHighFidelityMusicMode(true)));
#endif
        log_code("feed_audio_setting", "DisableEchoCancellation", static_cast<int>(audio->DisableEchoCancellation(true)));
        log_code("feed_audio_setting", "EnableAutoAdjustMic", static_cast<int>(audio->EnableAutoAdjustMic(false)));
        log_code("feed_audio_setting", "EnableAutoJoinAudio", static_cast<int>(audio->EnableAutoJoinAudio(true)));
    } else {
        log_code("feed_audio_setting", "GetAudioSettings", -1);
    }
    ZOOMSDK::DestroySettingService(settings);
}

}  // namespace

struct EngineFeed::Impl {
    std::string token;
    FeedMic mic;
    FeedCamera camera;
    feed::SteadyClock clock;
    std::unique_ptr<feed::Runner> runner;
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
    if (s.installed) return;
    if (!s.runner) {
        feed::RunnerOptions options;
        options.ipcToken = s.token;
        s.runner = std::make_unique<feed::Runner>(options, s.mic, s.camera, s.clock,
                                                  [](const std::string &line) { EngineIpc::write(line); });
        s.mic.runner = s.runner.get();
        s.camera.runner = s.runner.get();
    }
    apply_original_sound();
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
    auto *parts = svc->GetMeetingParticipantsController();
    auto *me = parts ? parts->GetMySelfUser() : nullptr;
    const unsigned int my_id = me ? me->GetUserID() : 0;
    auto *audio = svc->GetMeetingAudioController();
    log_code("feed_joined", "UnMuteAudio", audio && my_id ? static_cast<int>(audio->UnMuteAudio(my_id)) : -1);
    auto *video = svc->GetMeetingVideoController();
    log_code("feed_joined", "UnmuteVideo", video ? static_cast<int>(video->UnmuteVideo()) : -1);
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
