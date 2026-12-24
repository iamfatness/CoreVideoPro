// The Zoom feed's engine-side send path (#1538 phase 2): the feed SHM layout,
// the 20 ms absolute mic pacer and the send size (engine/feed/, SDK-free).

#include "feed-ipc.h"
#include "feed_pacer.h"
#include "feed_scale.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <deque>
#include <vector>

namespace {

// Manual clock: SleepUntilNs jumps to the target, plus a lateness the test
// injects for the next sleep only.
class ManualClock final : public feed::Clock {
 public:
    int64_t now = 1'000'000'000;
    int64_t lateNext = 0;
    std::vector<int64_t> wakes;
    int64_t NowNs() override { return now; }
    void SleepUntilNs(int64_t target) override {
        if (now < target) now = target;
        now += lateNext;
        lateNext = 0;
        wakes.push_back(now);
    }
};

class QueueSource final : public feed::AudioSource {
 public:
    std::deque<FeedAudioBlock> blocks;
    bool Pop(FeedAudioBlock& out) override {
        if (blocks.empty()) return false;
        out = blocks.front();
        blocks.pop_front();
        return true;
    }
    [[nodiscard]] uint32_t Backlog() const override { return static_cast<uint32_t>(blocks.size()); }
    void push(int64_t pts, int16_t value) {
        FeedAudioBlock block;
        block.pts100ns = pts;
        for (auto& sample : block.pcm) sample = value;
        blocks.push_back(block);
    }
};

class RecordingSink final : public feed::AudioSink {
 public:
    bool open = true;
    bool fail = false;
    ManualClock* clock = nullptr;
    struct Send { int64_t atNs; int frames; int16_t first; bool allZero; };
    std::vector<Send> sends;
    bool CanSend() override { return open; }
    bool Send(const int16_t* stereo, int frames) override {
        bool zero = true;
        for (int i = 0; i < frames * 2; ++i) zero = zero && stereo[i] == 0;
        sends.push_back({clock ? clock->now : 0, frames, stereo[0], zero});
        return !fail;
    }
};

struct Rig {
    ManualClock clock;
    QueueSource source;
    RecordingSink sink;
    std::vector<std::pair<int64_t, bool>> sent;
    feed::Pacer pacer{source, sink, clock, [this](int64_t pts, bool silence) { sent.emplace_back(pts, silence); }};
    Rig() { sink.clock = &clock; }
};

}  // namespace

TEST(ZoomFeedPacer, PacerSendsEvery20msOnAbsoluteGrid) {
    Rig rig;
    // The core writes one block per 20 ms tick; two are queued ahead (priming).
    int written = 0;
    const auto produce = [&] {
        ++written;
        rig.source.push(1000 + written * feed::kBlock100ns, static_cast<int16_t>(written));
    };
    produce();
    produce();
    const int64_t start = rig.clock.now;
    for (int i = 0; i < 50; ++i) {
        if (i == 10) rig.clock.lateNext = 15'000'000;  // tick 11 wakes 15 ms late
        rig.pacer.RunTicksForTest(1);
        produce();
    }
    ASSERT_EQ(rig.clock.wakes.size(), 50u);
    for (size_t i = 0; i < rig.clock.wakes.size(); ++i) {
        const int64_t due = start + static_cast<int64_t>(i + 1) * feed::kBlockNs;
        if (i == 10) EXPECT_EQ(rig.clock.wakes[i], due + 15'000'000);
        else EXPECT_EQ(rig.clock.wakes[i], due) << "tick " << i + 1 << " drifted off the absolute grid";
    }
    ASSERT_EQ(rig.sink.sends.size(), 50u);
    for (const auto& send : rig.sink.sends) EXPECT_EQ(send.frames, 960);
    const auto stats = rig.pacer.Stats();
    EXPECT_EQ(stats.ticks, 50u);
    EXPECT_EQ(stats.sends, 50u);
    EXPECT_EQ(stats.underruns, 0u);
    EXPECT_NEAR(stats.max_late_ms, 15.0, 0.01);
    // Blocks go out in order, one per tick.
    EXPECT_EQ(rig.sink.sends[0].first, 1);
    EXPECT_EQ(rig.sink.sends[49].first, 50);
}

TEST(ZoomFeedPacer, UnderrunSendsSilenceAndCounts) {
    Rig rig;
    rig.source.push(10'000'000, 7);
    rig.source.push(10'200'000, 7);
    rig.pacer.RunTicksForTest(2);  // primed, both played
    rig.pacer.RunTicksForTest(5);  // the queue is dry
    ASSERT_EQ(rig.sink.sends.size(), 7u) << "an underrun must never skip a send";
    for (int i = 2; i < 7; ++i) EXPECT_TRUE(rig.sink.sends[i].allZero) << "tick " << i;
    auto stats = rig.pacer.Stats();
    EXPECT_EQ(stats.underruns, 1u);
    EXPECT_EQ(stats.underrun_ticks, 5u);
    // Silence carries the audio clock forward one block per tick.
    EXPECT_EQ(rig.sent[2].first, 10'400'000);
    EXPECT_TRUE(rig.sent[2].second);
    EXPECT_EQ(rig.sent[6].first, 11'200'000);
    // Audio comes back: the pacer primes again, then plays.
    rig.source.push(20'000'000, 9);
    rig.source.push(20'200'000, 9);
    rig.pacer.RunTicksForTest(2);
    EXPECT_FALSE(rig.sink.sends[7].allZero);
    stats = rig.pacer.Stats();
    EXPECT_EQ(stats.underruns, 1u);
}

TEST(ZoomFeedPacer, PrimesBeforePlayingWithoutCountingUnderruns) {
    Rig rig;
    rig.pacer.RunTicksForTest(3);
    rig.source.push(5'000'000, 3);
    rig.pacer.RunTicksForTest(1);  // one block is not enough to start
    rig.source.push(5'200'000, 3);
    rig.pacer.RunTicksForTest(1);
    ASSERT_EQ(rig.sink.sends.size(), 5u);
    for (int i = 0; i < 4; ++i) EXPECT_TRUE(rig.sink.sends[i].allZero);
    EXPECT_FALSE(rig.sink.sends[4].allZero);
    const auto stats = rig.pacer.Stats();
    EXPECT_EQ(stats.underruns, 0u);
    EXPECT_EQ(stats.priming_ticks, 4u);
}

TEST(ZoomFeedPacer, GatedTicksAreCountedNotSent) {
    Rig rig;
    for (int i = 0; i < 6; ++i) rig.source.push(1 + i * feed::kBlock100ns, 1);
    rig.sink.open = false;
    rig.pacer.RunTicksForTest(3);
    EXPECT_TRUE(rig.sink.sends.empty());
    EXPECT_EQ(rig.pacer.Stats().gated_ticks, 3u);
    EXPECT_EQ(rig.source.blocks.size(), 3u) << "blocks inside a shut window are dropped, not held";
    rig.sink.open = true;
    rig.pacer.RunTicksForTest(1);
    EXPECT_EQ(rig.sink.sends.size(), 1u);
}

TEST(ZoomFeedPacer, BacklogAbove120msDropsOldest) {
    Rig rig;
    for (int i = 0; i < 2; ++i) rig.source.push(1 + i * feed::kBlock100ns, 1);
    rig.pacer.RunTicksForTest(1);
    // A worker stall delivers 10 blocks at once.
    for (int i = 0; i < 10; ++i) rig.source.push(100 + i * feed::kBlock100ns, static_cast<int16_t>(100 + i));
    rig.pacer.RunTicksForTest(1);
    const auto stats = rig.pacer.Stats();
    EXPECT_EQ(stats.dropped, 9u);  // 11 queued -> trimmed to 2, then one played
    EXPECT_EQ(rig.sink.sends.back().first, 108) << "plays from the newest 40 ms";
    EXPECT_EQ(rig.source.blocks.size(), 1u);
}

TEST(ZoomFeedPacer, SendErrorIsCountedAndPacingContinues) {
    Rig rig;
    for (int i = 0; i < 5; ++i) rig.source.push(1 + i * feed::kBlock100ns, 1);
    rig.sink.fail = true;
    rig.pacer.RunTicksForTest(3);
    EXPECT_EQ(rig.pacer.Stats().send_errors, 3u);
    EXPECT_TRUE(rig.sent.empty());
    rig.sink.fail = false;
    rig.pacer.RunTicksForTest(1);
    EXPECT_EQ(rig.pacer.Stats().sends, 1u);
    EXPECT_EQ(rig.pacer.Stats().ticks, 4u);
}

TEST(ZoomFeedPacer, FeedAudioRingRoundTrip) {
    std::vector<uint8_t> region(feed_audio_region_size());
    feed_audio_ring_init(region.data());
    ASSERT_TRUE(feed_audio_ring_ready(region.data()));
    std::vector<int16_t> pcm(kFeedAudioFramesPerSlot * 2);
    uint32_t next = 0;
    uint64_t lost = 0;
    FeedAudioBlock block;
    EXPECT_FALSE(feed_audio_read(region.data(), next, block, lost));
    for (int i = 0; i < 3; ++i) {
        pcm[0] = static_cast<int16_t>(i);
        pcm[1919] = static_cast<int16_t>(-i);
        feed_audio_write(region.data(), pcm.data(), 1000 + i);
    }
    EXPECT_EQ(feed_audio_backlog(region.data(), next), 3u);
    for (int i = 0; i < 3; ++i) {
        ASSERT_TRUE(feed_audio_read(region.data(), next, block, lost));
        EXPECT_EQ(block.pts100ns, 1000 + i);
        EXPECT_EQ(block.pcm[0], i);
        EXPECT_EQ(block.pcm[1919], -i);
    }
    EXPECT_EQ(lost, 0u);
    // A reader lapped by the writer skips what was overwritten and counts it.
    for (int i = 0; i < 70; ++i) feed_audio_write(region.data(), pcm.data(), 5000 + i);
    ASSERT_TRUE(feed_audio_read(region.data(), next, block, lost));
    EXPECT_EQ(lost, 6u);
    EXPECT_EQ(block.pts100ns, 5006);
}

TEST(ZoomFeedPacer, TornSlotIsSkippedNotRead) {
    std::vector<uint8_t> region(feed_audio_region_size());
    feed_audio_ring_init(region.data());
    std::vector<int16_t> pcm(kFeedAudioFramesPerSlot * 2, 1);
    feed_audio_write(region.data(), pcm.data(), 1);
    feed_audio_write(region.data(), pcm.data(), 2);
    // Slot 0 caught mid-write (odd sequence).
    auto* slot0 = reinterpret_cast<FeedAudioSlot*>(region.data() + sizeof(FeedAudioRingHeader));
    slot0->seq = 1;
    uint32_t next = 0;
    uint64_t lost = 0;
    FeedAudioBlock block;
    ASSERT_TRUE(feed_audio_read(region.data(), next, block, lost));
    EXPECT_EQ(block.pts100ns, 2);
    EXPECT_EQ(lost, 1u);
}

TEST(ZoomFeedPacer, FeedVideoSlotRoundTrip) {
    std::vector<uint8_t> region(feed_video_region_size());
    feed_video_init(region.data());
    std::vector<uint8_t> i420(feed_i420_size(4, 2));
    for (size_t i = 0; i < i420.size(); ++i) i420[i] = static_cast<uint8_t>(i + 16);
    FeedVideoPicture picture;
    EXPECT_FALSE(feed_video_read(region.data(), 0, picture));
    ASSERT_TRUE(feed_video_write(region.data(), i420.data(), 4, 2, 777));
    ASSERT_TRUE(feed_video_read(region.data(), 0, picture));
    EXPECT_EQ(picture.width, 4u);
    EXPECT_EQ(picture.height, 2u);
    EXPECT_EQ(picture.pts100ns, 777);
    EXPECT_EQ(picture.i420, i420);
    EXPECT_FALSE(feed_video_read(region.data(), picture.frameCounter, picture)) << "same picture twice";
    EXPECT_FALSE(feed_video_write(region.data(), i420.data(), 3, 2, 1)) << "odd sizes are refused";
}

TEST(ZoomFeedPacer, SendSizeFollowsSuggestion) {
    const auto check = [](uint32_t w, uint32_t h, uint32_t f, uint32_t ew, uint32_t eh, uint32_t ef) {
        const auto size = feed::ChooseSendSize(w, h, f);
        EXPECT_EQ(size.width, ew) << w << "x" << h << "@" << f;
        EXPECT_EQ(size.height, eh) << w << "x" << h << "@" << f;
        EXPECT_EQ(size.fps, ef) << w << "x" << h << "@" << f;
    };
    check(1280, 720, 30, 1280, 720, 30);
    check(1920, 1080, 60, 1920, 1080, 30);
    check(0, 0, 0, 1920, 1080, 30);
    check(640, 480, 15, 640, 360, 15);
    check(3840, 2160, 30, 1920, 1080, 30);
}

TEST(ZoomFeedPacer, ScaleI420HalvesAFlatPicture) {
    std::vector<uint8_t> src(feed_i420_size(8, 4));
    std::fill(src.begin(), src.begin() + 32, 200);
    std::fill(src.begin() + 32, src.begin() + 40, 90);
    std::fill(src.begin() + 40, src.end(), 160);
    std::vector<uint8_t> dst;
    feed::ScaleI420(src.data(), 8, 4, dst, 4, 2);
    ASSERT_EQ(dst.size(), feed_i420_size(4, 2));
    for (size_t i = 0; i < 8; ++i) EXPECT_EQ(dst[i], 200);
    EXPECT_EQ(dst[8], 90);
    EXPECT_EQ(dst[9], 90);
    EXPECT_EQ(dst[10], 160);
    EXPECT_EQ(dst[11], 160);
}
