// Lip-sync of the Zoom feed (#1538 phase 2): each Program picture goes to Zoom
// in the same pacer tick as the audio block whose 20 ms span holds its
// timestamp (engine/feed/feed_av_aligner.h, feed_runner.h).

#include "feed-ipc.h"
#include "feed_av_aligner.h"
#include "feed_pacer.h"
#include "feed_runner.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr int64_t kMs = 10'000;  // 100 ns units per millisecond

feed::VideoFrame frameAt(int64_t pts, int64_t arrived = 0) {
    feed::VideoFrame frame;
    frame.pts100ns = pts;
    frame.arrived100ns = arrived;
    frame.width = 2;
    frame.height = 2;
    frame.i420 = std::make_shared<std::vector<uint8_t>>(6, static_cast<uint8_t>(pts / kMs));
    return frame;
}

}  // namespace

TEST(ZoomFeedAvAlign, VideoReleasesWithMatchingAudioBlock) {
    feed::AvAligner aligner;
    const int64_t base = 1'000'000'000;
    aligner.PushVideo(frameAt(base));
    aligner.PushVideo(frameAt(base + 33 * kMs + 3333));
    aligner.PushVideo(frameAt(base + 66 * kMs + 6667));
    std::vector<std::pair<int64_t, int64_t>> released;  // (video pts, audio block pts)
    for (int block = 0; block < 5; ++block) {
        const int64_t audio = base + block * 20 * kMs;
        for (const auto& frame : aligner.ReleaseForAudio(audio, audio)) released.emplace_back(frame.pts100ns, audio);
    }
    ASSERT_EQ(released.size(), 3u);
    EXPECT_EQ(released[0].second, base);
    EXPECT_EQ(released[1].second, base + 20 * kMs);
    EXPECT_EQ(released[2].second, base + 60 * kMs);
    for (const auto& [video, audio] : released) {
        EXPECT_GE(video, audio) << "a picture never goes out ahead of its sound";
        EXPECT_LT(video - audio, 20 * kMs) << "and at most one block after it";
    }
    EXPECT_EQ(aligner.Stats().released_with_audio, 3u);
}

TEST(ZoomFeedAvAlign, VideoFallsBackToWallClockWithoutAudio) {
    feed::AvAligner aligner;
    aligner.PushVideo(frameAt(5 * kMs, 100 * kMs));
    EXPECT_TRUE(aligner.ReleaseByClock(150 * kMs).empty()) << "held 60 ms";
    const auto out = aligner.ReleaseByClock(160 * kMs);
    ASSERT_EQ(out.size(), 1u);
    EXPECT_EQ(aligner.Stats().released_by_clock, 1u);
    // While audio moves, the clock never releases a picture.
    aligner.ReleaseForAudio(0, 200 * kMs);
    aligner.PushVideo(frameAt(500 * kMs, 200 * kMs));
    EXPECT_TRUE(aligner.ReleaseByClock(300 * kMs).empty());
    EXPECT_EQ(aligner.ReleaseByClock(400 * kMs).size(), 1u) << "audio silent for 200 ms";
}

TEST(ZoomFeedAvAlign, VideoQueueCapDropsOldest) {
    feed::AvAligner aligner;
    for (int i = 0; i < 10; ++i) aligner.PushVideo(frameAt((100 + i) * kMs));
    EXPECT_EQ(aligner.Queued(), feed::AvAligner::kMaxQueued);
    EXPECT_EQ(aligner.Stats().dropped, 2u);
    const auto out = aligner.ReleaseForAudio(200 * kMs, 1);
    ASSERT_FALSE(out.empty());
    EXPECT_EQ(out.front().pts100ns, 102 * kMs);
}

namespace {

class CountingClock final : public feed::Clock {
 public:
    feed::SteadyClock steady;
    int64_t NowNs() override { return steady.NowNs(); }
    void SleepUntilNs(int64_t target) override { steady.SleepUntilNs(target); }
};

class AudioRecorder final : public feed::AudioSink {
 public:
    std::mutex mutex;
    std::vector<std::pair<int64_t, int16_t>> sends;  // (wall ns, first sample)
    feed::Clock* clock = nullptr;
    bool CanSend() override { return true; }
    bool Send(const int16_t* stereo, int) override {
        std::lock_guard<std::mutex> lock(mutex);
        sends.emplace_back(clock->NowNs(), stereo[0]);
        return true;
    }
};

class VideoRecorder final : public feed::VideoSink {
 public:
    std::mutex mutex;
    std::vector<std::pair<int64_t, uint8_t>> sends;  // (wall ns, marker)
    feed::Clock* clock = nullptr;
    bool CanSend() override { return true; }
    bool Send(const uint8_t* i420, uint32_t, uint32_t) override {
        std::lock_guard<std::mutex> lock(mutex);
        sends.emplace_back(clock->NowNs(), i420[0]);
        return true;
    }
};

}  // namespace

// End to end through the real SHM layout and threads: a "flash" picture and a
// "beep" block stamped with the same Program tick reach Zoom within one block
// of each other, the picture never first.
TEST(ZoomFeedAvAlign, FlashAndBeepStampedTogetherLeaveTogether) {
    const std::string token = "feed-av-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    ShmRegion audioRegion, videoRegion;
    ASSERT_TRUE(shm_region_create(audioRegion, feed_audio_region_name(token), feed_audio_region_size()));
    ASSERT_TRUE(shm_region_create(videoRegion, feed_video_region_name(token), feed_video_region_size()));
    feed_audio_ring_init(audioRegion.ptr);
    feed_video_init(videoRegion.ptr);

    CountingClock clock;
    AudioRecorder audio;
    VideoRecorder video;
    audio.clock = &clock;
    video.clock = &clock;
    feed::RunnerOptions options;
    options.ipcToken = token;
    feed::Runner runner(options, audio, video, clock, {});
    runner.SetMicState(feed::WindowState::Sending);
    runner.SetVideoState(feed::WindowState::Sending);
    runner.SetSuggestion(0, 0, 0);
    runner.Start();

    // The core's two writers on the Program tick clock: audio every 20 ms,
    // pictures at 30 fps; tick 25 carries the beep (sample value 1000) and
    // picture 15, stamped inside it, is the flash (luma 255).
    const int64_t t0 = clock.NowNs() / 100;
    std::vector<int16_t> pcm(kFeedAudioFramesPerSlot * 2);
    std::vector<uint8_t> picture(feed_i420_size(64, 36), 16);
    const int64_t flashPts = t0 + 25 * 20 * kMs + 5 * kMs;
    int nextPicture = 0;
    for (int tick = 0; tick < 60; ++tick) {
        const int64_t audioPts = t0 + tick * 20 * kMs;
        std::fill(pcm.begin(), pcm.end(), static_cast<int16_t>(tick == 25 ? 1000 : 1));
        feed_audio_write(audioRegion.ptr, pcm.data(), audioPts);
        while (t0 + nextPicture * 333'333 < audioPts + 20 * kMs) {
            const int64_t pts = t0 + nextPicture * 333'333;
            const bool flash = nextPicture == 15;  // natural pts 499.99 ms: re-stamped inside tick 25
            std::fill(picture.begin(), picture.begin() + 64 * 36, static_cast<uint8_t>(flash ? 255 : 16));
            feed_video_write(videoRegion.ptr, picture.data(), 64, 36, flash ? flashPts : pts);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));  // the reader polls every 5 ms
            ++nextPicture;
        }
        clock.SleepUntilNs((t0 + (tick + 1) * 20 * kMs) * 100);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    runner.Stop();

    int64_t beepAt = 0, flashAt = 0;
    for (const auto& [at, sample] : audio.sends)
        if (sample == 1000) beepAt = at;
    for (const auto& [at, luma] : video.sends)
        if (luma == 255) flashAt = at;
    ASSERT_NE(beepAt, 0) << "the beep was never sent";
    ASSERT_NE(flashAt, 0) << "the flash was never sent; video sends " << video.sends.size() << "; " << runner.StateLine();
    const double offsetMs = static_cast<double>(flashAt - beepAt) / 1e6;
    EXPECT_GE(offsetMs, -1.0) << "the picture left before its sound";
    EXPECT_LE(offsetMs, 25.0) << "the picture left more than a block after its sound";
    shm_region_destroy(audioRegion);
    shm_region_destroy(videoRegion);
}
