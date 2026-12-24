#include "feed_runner.h"

#include <chrono>
#include <cstdio>
#include <vector>

namespace feed {

const char* WindowStateName(WindowState state) {
    switch (state) {
    case WindowState::Ready: return "ready";
    case WindowState::Sending: return "sending";
    default: return "off";
    }
}

// The core's audio ring, read by the pacer thread only.
class Runner::ShmAudioSource final : public AudioSource {
 public:
    explicit ShmAudioSource(std::string name) : name_(std::move(name)) {}
    ~ShmAudioSource() override { shm_region_destroy(region_); }

    bool Pop(FeedAudioBlock& out) override {
        if (!EnsureOpen()) return false;
        uint64_t lost = 0;
        const bool ok = feed_audio_read(region_.ptr, next_, out, lost);
        lost_.fetch_add(lost, std::memory_order_relaxed);
        return ok;
    }
    [[nodiscard]] uint32_t Backlog() const override {
        return EnsureOpen() ? feed_audio_backlog(region_.ptr, next_) : 0;
    }
    [[nodiscard]] uint64_t Lost() const { return lost_.load(std::memory_order_relaxed); }

 private:
    // The pacer thread only (Pop and Backlog); retried until the core has
    // created the ring.
    bool EnsureOpen() const {
        if (region_.ptr) return true;
        if (++openAttempts_ % 50 != 1) return false;  // retry about once a second
        if (!shm_region_open_read(region_, name_, feed_audio_region_size())) return false;
        if (!feed_audio_ring_ready(region_.ptr)) {
            shm_region_destroy(region_);
            return false;
        }
        // Start at the live edge: never replay what was written before we came.
        next_ = static_cast<const FeedAudioRingHeader*>(region_.ptr)->write_counter;
        return true;
    }

    std::string name_;
    mutable ShmRegion region_;
    mutable uint32_t next_ = 0;
    mutable uint64_t openAttempts_ = 0;
    std::atomic<uint64_t> lost_{0};
};

Runner::Runner(RunnerOptions options, AudioSink& audio, VideoSink& video, Clock& clock, EmitFn emit)
    : options_(std::move(options)), audioSink_(audio), videoSink_(video), clock_(clock), emit_(std::move(emit)) {
    audioSource_ = std::make_unique<ShmAudioSource>(feed_audio_region_name(options_.ipcToken));
    pacer_ = std::make_unique<Pacer>(*audioSource_, audioSink_, clock_,
                                     [this](int64_t pts, bool silence) { OnAudioSent(pts, silence); });
}

Runner::~Runner() { Stop(); }

void Runner::Start() {
    if (running_.exchange(true, std::memory_order_acq_rel)) return;
    pacer_->Start();
    videoThread_ = std::thread([this] { VideoLoop(); });
}

void Runner::Stop() {
    if (!running_.exchange(false, std::memory_order_acq_rel)) return;
    pacer_->Stop();
    cv_.notify_all();
    if (videoThread_.joinable()) videoThread_.join();
}

void Runner::SetMicState(WindowState state) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        mic_ = state;
    }
    MaybeEmitState(true);
}

void Runner::SetVideoState(WindowState state) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        video_ = state;
    }
    MaybeEmitState(true);
}

void Runner::SetSuggestion(uint32_t width, uint32_t height, uint32_t fps) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        suggestWidth_ = width;
        suggestHeight_ = height;
        suggestFps_ = fps;
        sendSize_ = ChooseSendSize(width, height, fps);
    }
    MaybeEmitState(true);
}

SendSize Runner::CurrentSendSize() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return sendSize_;
}

void Runner::OnAudioSent(int64_t pts100ns, bool /*silence*/) {
    if (pts100ns == 0) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto released = aligner_.ReleaseForAudio(pts100ns, clock_.NowNs() / 100);
        if (released.empty()) return;
        for (auto& frame : released) ready_.push_back(std::move(frame));
    }
    cv_.notify_all();
}

void Runner::SendReleased(std::vector<VideoFrame> frames) {
    for (const auto& frame : frames) {
        if (!frame.i420 || !videoSink_.CanSend()) continue;
        const bool ok = videoSink_.Send(frame.i420->data(), frame.width, frame.height);
        std::lock_guard<std::mutex> lock(mutex_);
        if (ok) ++videoSent_;
        else ++videoErrors_;
    }
}

void Runner::VideoLoop() {
    ShmRegion region;
    const auto name = feed_video_region_name(options_.ipcToken);
    uint64_t lastCounter = 0;
    uint64_t openAttempts = 0;
    FeedVideoPicture picture;
    while (running_.load(std::memory_order_acquire)) {
        if (!region.ptr && (openAttempts++ % 200) == 0) {
            if (!shm_region_open_read(region, name, feed_video_region_size())) shm_region_destroy(region);
        }
        if (region.ptr && feed_video_read(region.ptr, lastCounter, picture)) {
            lastCounter = picture.frameCounter;
            SendSize size;
            bool keep = false;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                ++videoRead_;
                size = sendSize_;
                const int64_t interval = 10'000'000 / static_cast<int64_t>(size.fps ? size.fps : 30);
                // Keep a picture when it is at least one send interval (minus
                // 2 ms of jitter) after the last one kept.
                keep = lastKeptPts100ns_ == 0 || picture.pts100ns >= lastKeptPts100ns_ + interval - 20'000;
                if (keep) lastKeptPts100ns_ = picture.pts100ns;
                else ++videoSkipped_;
            }
            if (keep) {
                // Never upscale: a picture smaller than the send size goes as it is.
                if (picture.width <= size.width && picture.height <= size.height) {
                    size.width = picture.width;
                    size.height = picture.height;
                }
                auto scaled = std::make_shared<std::vector<uint8_t>>();
                ScaleI420(picture.i420.data(), picture.width, picture.height, *scaled, size.width, size.height);
                VideoFrame frame;
                frame.pts100ns = picture.pts100ns;
                frame.arrived100ns = clock_.NowNs() / 100;
                frame.width = size.width;
                frame.height = size.height;
                frame.i420 = std::move(scaled);
                std::lock_guard<std::mutex> lock(mutex_);
                aligner_.PushVideo(std::move(frame));
            }
        }
        std::vector<VideoFrame> toSend;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            for (auto& frame : aligner_.ReleaseByClock(clock_.NowNs() / 100)) ready_.push_back(std::move(frame));
            if (ready_.empty()) {
                cv_.wait_for(lock, std::chrono::milliseconds(options_.videoPollMs),
                             [&] { return !ready_.empty() || !running_.load(std::memory_order_acquire); });
            }
            while (!ready_.empty()) {
                toSend.push_back(std::move(ready_.front()));
                ready_.pop_front();
            }
        }
        SendReleased(std::move(toSend));
        MaybeEmitState(false);
    }
    shm_region_destroy(region);
}

std::string Runner::StateLine() const {
    const auto pacer = pacer_->Stats();
    std::lock_guard<std::mutex> lock(mutex_);
    const auto& aligner = aligner_.Stats();
    char buffer[1024];
    std::snprintf(buffer, sizeof(buffer),
                  "{\"cmd\":\"feed_state\",\"mic\":\"%s\",\"video\":\"%s\","
                  "\"send_width\":%u,\"send_height\":%u,\"send_fps\":%u,"
                  "\"suggest_width\":%u,\"suggest_height\":%u,\"suggest_fps\":%u,"
                  "\"audio_ticks\":%llu,\"audio_sends\":%llu,\"audio_underruns\":%llu,\"audio_underrun_ticks\":%llu,"
                  "\"audio_gated\":%llu,\"audio_dropped\":%llu,\"audio_lost\":%llu,\"audio_send_errors\":%llu,"
                  "\"audio_max_late_ms\":%.2f,"
                  "\"video_read\":%llu,\"video_sent\":%llu,\"video_skipped\":%llu,\"video_dropped\":%llu,"
                  "\"video_send_errors\":%llu,\"av_offset_ms\":%.1f}",
                  WindowStateName(mic_), WindowStateName(video_), sendSize_.width, sendSize_.height, sendSize_.fps,
                  suggestWidth_, suggestHeight_, suggestFps_, static_cast<unsigned long long>(pacer.ticks),
                  static_cast<unsigned long long>(pacer.sends), static_cast<unsigned long long>(pacer.underruns),
                  static_cast<unsigned long long>(pacer.underrun_ticks), static_cast<unsigned long long>(pacer.gated_ticks),
                  static_cast<unsigned long long>(pacer.dropped), static_cast<unsigned long long>(audioSource_->Lost()),
                  static_cast<unsigned long long>(pacer.send_errors), pacer.max_late_ms,
                  static_cast<unsigned long long>(videoRead_), static_cast<unsigned long long>(videoSent_),
                  static_cast<unsigned long long>(videoSkipped_), static_cast<unsigned long long>(aligner.dropped),
                  static_cast<unsigned long long>(videoErrors_),
                  static_cast<double>(aligner.last_offset100ns) / 10000.0);
    return buffer;
}

void Runner::MaybeEmitState(bool force) {
    if (!emit_) return;
    const int64_t now = clock_.NowNs();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!force && lastEmitNs_ != 0 && now - lastEmitNs_ < static_cast<int64_t>(options_.stateIntervalMs) * 1'000'000)
            return;
        lastEmitNs_ = now;
    }
    emit_(StateLine());
}

}  // namespace feed
