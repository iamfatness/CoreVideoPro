// The Zoom feed's outbound media in the core (#1538 phase 2): the writer of
// the two feed regions (modules/ZoomFeedOutbound), read back exactly as the
// feed engine reads them (zoom-engine/shared/feed-ipc.h).

#include "modules/ZoomFeedOutbound.h"

#include "feed-ipc.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

using corevideo::modules::ZoomFeedOutbound;

std::string uniqueToken(const char* name) {
  return std::string(name) + "-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
}

struct Reader {
  ShmRegion audio, video;
  explicit Reader(const std::string& token) {
    EXPECT_TRUE(shm_region_open_read(audio, feed_audio_region_name(token), feed_audio_region_size()));
    EXPECT_TRUE(shm_region_open_read(video, feed_video_region_name(token), feed_video_region_size()));
  }
  ~Reader() {
    shm_region_destroy(audio);
    shm_region_destroy(video);
  }
};

bool waitFor(const std::function<bool()>& done, int timeoutMs = 2000) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
  while (std::chrono::steady_clock::now() < deadline) {
    if (done()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return done();
}

}  // namespace

TEST(ZoomFeedOutbound, AudioRingCarriesTickPtsAndStereoPcm) {
  const auto token = uniqueToken("feed-out-audio");
  ZoomFeedOutbound outbound(token);
  ASSERT_TRUE(outbound.ok());
  Reader reader(token);
  std::vector<float> tick(960 * 2);
  for (size_t i = 0; i < 960; ++i) {
    tick[i * 2] = 0.5f;
    tick[i * 2 + 1] = -0.25f;
  }
  outbound.pushAudio(tick.data(), 960, 123'450'000);
  outbound.pushAudio(tick.data(), 960, 123'650'000);
  uint32_t next = 0;
  uint64_t lost = 0;
  FeedAudioBlock block;
  ASSERT_TRUE(feed_audio_read(reader.audio.ptr, next, block, lost));
  EXPECT_EQ(block.pts100ns, 123'450'000);
  EXPECT_EQ(block.pcm[0], 16384);  // 0.5 * 32767, rounded
  EXPECT_EQ(block.pcm[1], -8192);
  ASSERT_TRUE(feed_audio_read(reader.audio.ptr, next, block, lost));
  EXPECT_EQ(block.pts100ns, 123'650'000);
  EXPECT_EQ(outbound.counters().audioBlocks, 2u);
}

TEST(ZoomFeedOutbound, PartialTickIsCarriedToNextSlot) {
  const auto token = uniqueToken("feed-out-partial");
  ZoomFeedOutbound outbound(token);
  Reader reader(token);
  std::vector<float> pcm(720 * 2, 0.1f);
  outbound.pushAudio(pcm.data(), 600, 1'000'000);  // 600 frames: no block yet
  uint32_t next = 0;
  uint64_t lost = 0;
  FeedAudioBlock block;
  EXPECT_FALSE(feed_audio_read(reader.audio.ptr, next, block, lost));
  outbound.pushAudio(pcm.data(), 600, 1'125'000);  // 1200 frames: one block, 240 carried
  ASSERT_TRUE(feed_audio_read(reader.audio.ptr, next, block, lost));
  EXPECT_EQ(block.pts100ns, 1'000'000) << "a block is stamped with its own first frame";
  outbound.pushAudio(pcm.data(), 720, 1'250'000);  // 240 + 720 = 960: the second block
  ASSERT_TRUE(feed_audio_read(reader.audio.ptr, next, block, lost));
  EXPECT_EQ(block.pts100ns, 1'125'000 + 360LL * 10'000'000 / 48000) << "got " << block.pts100ns;
}

TEST(ZoomFeedOutbound, Nv12ToI420MatchesReference) {
  // 4x2: Y 0..7, UV pairs (100,200) (101,201).
  const std::vector<uint8_t> nv12 = {0, 1, 2, 3, 4, 5, 6, 7, 100, 200, 101, 201};
  std::vector<uint8_t> i420(12);
  corevideo::modules::convertNv12ToI420(nv12.data(), 4, 2, i420.data());
  const std::vector<uint8_t> expected = {0, 1, 2, 3, 4, 5, 6, 7, 100, 101, 200, 201};
  EXPECT_EQ(i420, expected);
}

TEST(ZoomFeedOutbound, VideoDecimates60To30ByPts) {
  const auto token = uniqueToken("feed-out-video");
  ZoomFeedOutbound outbound(token);
  Reader reader(token);
  auto picture = std::make_shared<const std::vector<uint8_t>>(1920 * 1080 * 3 / 2, uint8_t{90});
  int64_t pts = 10'000'000;
  for (int frame = 0; frame < 60; ++frame) {
    outbound.offerVideo(picture, 1920, 1080, pts);
    // Let the writer take each offer (latest-wins would otherwise coalesce).
    ASSERT_TRUE(waitFor([&] {
      const auto c = outbound.counters();
      return c.videoWritten + c.videoSkipped == static_cast<uint64_t>(frame + 1);
    }));
    pts += 166'667;  // 60 fps
  }
  const auto counters = outbound.counters();
  EXPECT_EQ(counters.videoWritten, 30u);
  EXPECT_EQ(counters.videoSkipped, 30u);
  FeedVideoPicture read;
  ASSERT_TRUE(feed_video_read(reader.video.ptr, 0, read));
  EXPECT_EQ(read.width, 1920u);
  EXPECT_EQ(read.height, 1080u);
  EXPECT_EQ(read.i420[0], 90);
}

TEST(ZoomFeedOutbound, OfferVideoNeverBlocksWhileWriterIsBusy) {
  const auto token = uniqueToken("feed-out-busy");
  ZoomFeedOutbound outbound(token);
  outbound.holdWriterForTest(true);  // the writer is stuck (a slow conversion)
  auto picture = std::make_shared<const std::vector<uint8_t>>(1920 * 1080 * 3 / 2, uint8_t{16});
  for (int i = 0; i < 20; ++i) {
    const auto started = std::chrono::steady_clock::now();
    outbound.offerVideo(picture, 1920, 1080, 1'000'000 + i * 333'333);
    EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::milliseconds(1)) << "offer " << i;
  }
  std::vector<float> pcm(960 * 2, 0.0f);
  const auto started = std::chrono::steady_clock::now();
  outbound.pushAudio(pcm.data(), 960, 1);
  EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::milliseconds(1));
  outbound.holdWriterForTest(false);
  EXPECT_TRUE(waitFor([&] { return outbound.counters().videoWritten == 1u; }))
      << "only the newest offer is written";
}
