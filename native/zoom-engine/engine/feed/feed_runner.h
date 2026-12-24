#pragma once

// The Zoom feed's send loop (#1538 phase 2), SDK-free so the real engine and
// the synthetic engine run the same code. It opens the core's feed regions
// (feed-ipc.h) by the engine's IPC token, runs the mic pacer on its own thread
// and a video thread that reads Program pictures, keeps the send rate, scales
// to the send size and hands each picture to Zoom in step with its audio.
// Once a second (and on a change of send state) it emits a `feed_state` line.

#include "feed-ipc.h"
#include "feed_av_aligner.h"
#include "feed_pacer.h"
#include "feed_scale.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace feed {

class VideoSink {
 public:
    virtual ~VideoSink() = default;
    virtual bool CanSend() = 0;  // inside onStartSend..onStopSend
    virtual bool Send(const uint8_t* i420, uint32_t width, uint32_t height) = 0;
};

// Mic/camera window states reported in feed_state.
enum class WindowState { Off, Ready, Sending };
const char* WindowStateName(WindowState state);

struct RunnerOptions {
    std::string ipcToken;
    int videoPollMs = 5;
    int stateIntervalMs = 1000;
};

class Runner {
 public:
    using EmitFn = std::function<void(const std::string& line)>;
    Runner(RunnerOptions options, AudioSink& audio, VideoSink& video, Clock& clock, EmitFn emit);
    ~Runner();
    Runner(const Runner&) = delete;
    Runner& operator=(const Runner&) = delete;

    void Start();
    void Stop();

    // From the SDK callbacks.
    void SetMicState(WindowState state);
    void SetVideoState(WindowState state);
    void SetSuggestion(uint32_t width, uint32_t height, uint32_t fps);

    [[nodiscard]] SendSize CurrentSendSize() const;
    [[nodiscard]] std::string StateLine() const;

 private:
    class ShmAudioSource;
    void VideoLoop();
    void OnAudioSent(int64_t pts100ns, bool silence);
    void SendReleased(std::vector<VideoFrame> frames);
    void MaybeEmitState(bool force);

    RunnerOptions options_;
    AudioSink& audioSink_;
    VideoSink& videoSink_;
    Clock& clock_;
    EmitFn emit_;
    std::unique_ptr<ShmAudioSource> audioSource_;
    std::unique_ptr<Pacer> pacer_;

    mutable std::mutex mutex_;  // aligner, send size, ready queue, counters
    std::condition_variable cv_;
    AvAligner aligner_;
    std::deque<VideoFrame> ready_;
    uint32_t suggestWidth_ = 0, suggestHeight_ = 0, suggestFps_ = 0;
    SendSize sendSize_;
    WindowState mic_ = WindowState::Off;
    WindowState video_ = WindowState::Off;
    uint64_t videoRead_ = 0, videoSent_ = 0, videoSkipped_ = 0, videoErrors_ = 0;
    int64_t lastKeptPts100ns_ = 0;
    int64_t lastEmitNs_ = 0;

    std::atomic<bool> running_{false};
    std::thread videoThread_;
};

}  // namespace feed
