// #1683: NDI Program collapsed from 60 to ~3 fps for the rest of the show after one
// render stall. The Program sender clocked BOTH streams from ONE serial worker
// (AsyncOutputSender): a clocked libNDI audio send blocks for the audio it sends,
// so the worker was busy for real time on audio alone, and a stall (a slow 4K
// frame) left a backlog it could only drain at real time while new audio kept
// arriving. Every video sync but a few a second was superseded.
//
// These tests drive the real NdiOutputSender + AsyncOutputSender through emulated
// libNDI entrypoints that model libNDI's clocking: a clocked video send waits for
// its frame slot; a clocked audio send blocks for the duration it carries, paced
// from where the previous one ended (it never sends audio faster than real time).

#include "modules/AsyncOutputSender.h"
#include "modules/NdiSendApi.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace {
using namespace corevideo::modules;
using Clock = std::chrono::steady_clock;

struct FakeNdi {
  std::mutex mutex;
  bool clockVideo = false, clockAudio = false;
  int creates = 0;
  Clock::time_point videoDue{}, audioDue{};
  std::atomic<bool> stallNextVideo{false};  // the injected stall: one slow video send
  std::chrono::milliseconds stall{65};
  struct VideoSend { Clock::time_point at; int64_t timecode; };
  struct AudioSend { Clock::time_point at; int64_t timecode; int samples; int rate; };
  std::vector<VideoSend> video;
  std::vector<AudioSend> audio;
};
FakeNdi* g_fake = nullptr;

bool fakeInitialize() { return true; }
void fakeDestroy() {}
NDIlib_send_instance_t fakeCreate(const NDIlib_send_create_t* create) {
  std::lock_guard<std::mutex> lock(g_fake->mutex);
  g_fake->clockVideo = create->clock_video;
  g_fake->clockAudio = create->clock_audio;
  ++g_fake->creates;
  return reinterpret_cast<NDIlib_send_instance_t>(static_cast<uintptr_t>(1));
}
void fakeSendDestroy(NDIlib_send_instance_t) {}
void fakeVideo(NDIlib_send_instance_t, const NDIlib_video_frame_v2_t* frame) {
  if (g_fake->stallNextVideo.exchange(false)) std::this_thread::sleep_for(g_fake->stall);
  bool clock = false;
  Clock::time_point due{};
  {
    std::lock_guard<std::mutex> lock(g_fake->mutex);
    clock = g_fake->clockVideo;
    if (clock) {
      const auto period = std::chrono::duration_cast<Clock::duration>(
          std::chrono::duration<double>(static_cast<double>(frame->frame_rate_D) / frame->frame_rate_N));
      due = (std::max)(Clock::now(), g_fake->videoDue + period);
      g_fake->videoDue = due;
    }
  }
  if (clock) std::this_thread::sleep_until(due);
  std::lock_guard<std::mutex> lock(g_fake->mutex);
  g_fake->video.push_back({Clock::now(), frame->timecode});
}
void fakeAudio(NDIlib_send_instance_t, const NDIlib_audio_frame_v2_t* frame) {
  bool clock = false;
  Clock::time_point due{};
  {
    std::lock_guard<std::mutex> lock(g_fake->mutex);
    clock = g_fake->clockAudio;
    if (clock) {
      const auto duration = std::chrono::duration_cast<Clock::duration>(
          std::chrono::duration<double>(static_cast<double>(frame->no_samples) / frame->sample_rate));
      due = (std::max)(Clock::now(), g_fake->audioDue) + duration;
      g_fake->audioDue = due;
    }
  }
  if (clock) std::this_thread::sleep_until(due);
  std::lock_guard<std::mutex> lock(g_fake->mutex);
  g_fake->audio.push_back({Clock::now(), frame->timecode, frame->no_samples, frame->sample_rate});
}
int fakeConnections(NDIlib_send_instance_t, uint32_t) { return 1; }

NdiSendApi fakeApi() {
  NdiSendApi api;
  api.initialize = fakeInitialize;
  api.destroy = fakeDestroy;
  api.send_create = fakeCreate;
  api.send_destroy = fakeSendDestroy;
  api.send_video = fakeVideo;
  api.send_audio = fakeAudio;
  api.get_no_connections = fakeConnections;
  return api;
}

// Skipped only where NDI output is not compiled in (stub/macOS builds), loudly. Where
// it is built (this Windows dev box), the tests always run: a null sender then fails.
bool ndiOutputBuiltOrSkip(const char* test) {
#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_NDI_OUTPUT
  (void)test;
  return true;
#else
  std::fprintf(stderr, "[  SKIPPED ] NdiOutputSender.%s: NDI output is not built (COREVIDEO_WITH_NDI_OUTPUT off)\n", test);
  return false;
#endif
}

int64_t steady100ns(Clock::time_point at) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(at.time_since_epoch()).count() / 100;
}

struct ShowResult {
  int videoLastSecond = 0;
  int videoFirst100msAfterStall = 0;
  OutputSenderSession sessionAtEnd;
  bool sawBehind = false;
  double maxAudioTimecodeGapMs = 0;  // |tc[i+1] - (tc[i] + duration_i)|
};

// 3 s of a 60 fps show with 10 ms Program audio blocks; at 1 s one video send
// stalls (the slow frame). Producers run on their own threads like the render
// tick and the audio worker.
ShowResult runShow(NdiSendClocking clocking) {
  FakeNdi fake;
  g_fake = &fake;
  ShowResult result;
  auto inner = createNdiOutputSenderWithApiForTest(fakeApi(), false, clocking);
  EXPECT_TRUE(inner != nullptr) << "NDI output is built: the sender must exist";
  if (!inner) return result;
  AsyncOutputSender sender(std::move(inner));
  const std::vector<std::string> destinations{"ndi"};
  OutputDestinationSettings settings;
  settings.id = "ndi"; settings.protocol = "ndi"; settings.ndiName = "Test"; settings.fps = 60;
  const std::vector<OutputDestinationSettings> allSettings{settings};
  auto nv12 = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(64) * 36 * 3 / 2, 0x80);

  const auto start = Clock::now();
  const auto end = start + std::chrono::seconds(3);
  const auto stallAt = start + std::chrono::seconds(1);
  std::atomic<bool> stop{false};
  std::thread audio([&] {
    std::vector<float> pcm(static_cast<size_t>(480) * 2, 0.1f);
    for (int block = 0;; ++block) {
      const auto at = start + std::chrono::milliseconds(10) * block;
      if (at >= end || stop) break;
      std::this_thread::sleep_until(at);
      sender.submitAudioAt(pcm, 2, 48000, steady100ns(at));
    }
  });
  bool stallArmed = false;
  for (int64_t tick = 0;; ++tick) {
    const auto at = start + std::chrono::microseconds(16667) * tick;
    if (at >= end) break;
    std::this_thread::sleep_until(at);
    if (!stallArmed && at >= stallAt) { fake.stallNextVideo = true; stallArmed = true; }
    ProgramFrame frame;
    frame.frameNumber = tick + 1;
    frame.width = 64; frame.height = 36;
    frame.programNv12Shared = nv12; frame.programNv12Width = 64; frame.programNv12Height = 36;
    frame.timelineTimestamp100ns = steady100ns(at);
    const auto session = sender.sync(destinations, &frame, static_cast<double>(tick) * 16.667, allSettings);
    for (const auto& s : session.senders)
      if (s.destination == "ndi" && s.lastResultCode == "output-behind") result.sawBehind = true;
  }
  stop = true;
  audio.join();
  result.sessionAtEnd = sender.session();
  for (const auto& s : result.sessionAtEnd.senders)
    if (s.destination == "ndi" && s.lastResultCode == "output-behind") result.sawBehind = true;
  sender.drainForTest(std::chrono::seconds(10));

  std::lock_guard<std::mutex> lock(fake.mutex);
  EXPECT_EQ(fake.creates, 1);
  const auto stallEnd = stallAt + fake.stall;
  for (const auto& v : fake.video) {
    if (v.at >= end - std::chrono::seconds(1) && v.at < end) ++result.videoLastSecond;
    if (v.at > stallEnd && v.at <= stallEnd + std::chrono::milliseconds(100)) ++result.videoFirst100msAfterStall;
  }
  for (size_t i = 1; i < fake.audio.size(); ++i) {
    const auto& a = fake.audio[i - 1];
    const auto expected = a.timecode + static_cast<int64_t>(a.samples) * 10'000'000LL / a.rate;
    result.maxAudioTimecodeGapMs = (std::max)(result.maxAudioTimecodeGapMs,
        std::abs(static_cast<double>(fake.audio[i].timecode - expected)) / 10'000.0);
  }
  g_fake = nullptr;
  return result;
}
}  // namespace

// The sender asks libNDI to clock video only (the NDI SDK: one thread submitting
// both streams should clock one of them, video being the better choice).
TEST(NdiOutputSender, ClocksVideoOnly) {
  FakeNdi fake;
  g_fake = &fake;
  if (!ndiOutputBuiltOrSkip("ClocksVideoOnly")) { g_fake = nullptr; return; }
  auto sender = createNdiOutputSenderWithApiForTest(fakeApi());
  ASSERT_TRUE(sender != nullptr) << "NDI output is built: the sender must exist";
  OutputDestinationSettings settings;
  settings.id = "ndi"; settings.protocol = "ndi"; settings.ndiName = "Test"; settings.fps = 60;
  ProgramFrame frame;
  frame.frameNumber = 1; frame.width = 64; frame.height = 36;
  frame.programNv12Shared = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(64) * 36 * 3 / 2, 0x80);
  frame.programNv12Width = 64; frame.programNv12Height = 36;
  sender->sync({"ndi"}, &frame, 0, {settings});
  {
    std::lock_guard<std::mutex> lock(fake.mutex);
    EXPECT_EQ(fake.creates, 1);
    EXPECT_TRUE(fake.clockVideo);
    EXPECT_FALSE(fake.clockAudio);
  }
  sender.reset();
  g_fake = nullptr;
}

// One slow frame (65 ms) on the NDI worker: Program recovers to full rate within a
// frame or two and stays there; audio keeps its own timeline through the backlog.
TEST(NdiOutputSender, AStallRecoversWithinAFrameOrTwoAndAudioKeepsItsTimeline) {
  if (!ndiOutputBuiltOrSkip("AStallRecoversWithinAFrameOrTwoAndAudioKeepsItsTimeline")) return;
  const auto show = runShow(NdiSendClocking::production());
  EXPECT_GE(show.videoFirst100msAfterStall, 4) << "back to ~60 fps right after the stall";
  EXPECT_GE(show.videoLastSecond, 55) << "full rate for the rest of the show";
  EXPECT_LE(show.maxAudioTimecodeGapMs, 1.0) << "audio sent late keeps its own (contiguous) timecodes";
  for (const auto& s : show.sessionAtEnd.senders) {
    if (s.destination != "ndi") continue;
    EXPECT_EQ(s.status, "live") << s.warning;
    ASSERT_TRUE(s.asyncWorker.has_value());
    EXPECT_FALSE(s.asyncWorker->behind);
    EXPECT_LE(s.asyncWorker->pendingAudioMs, 40);
  }
}

// The old configuration (both streams clocked) under the same stall never recovers
// (the field failure), and the sender says so loudly instead of reading "live".
TEST(NdiOutputSender, BothStreamsClockedNeverRecoversAndReadsBehind) {
  if (!ndiOutputBuiltOrSkip("BothStreamsClockedNeverRecoversAndReadsBehind")) return;
  NdiSendClocking both;
  both.video = true;
  both.audio = true;
  const auto show = runShow(both);
  EXPECT_LT(show.videoLastSecond, 40) << "the model reproduces the #1683 collapse";
  EXPECT_TRUE(show.sawBehind) << "a worker that cannot keep up reads output-behind";
}

// #1683: a worker that applies fewer syncs than it is given reads "Behind" with its
// numbers (labels and values), and returns to live once it keeps up again.
TEST(AsyncOutputSenderBehind, ASlowWorkerReadsBehindThenLiveAgain) {
  class SlowSender final : public IOutputSender {
   public:
    std::atomic<int> delayMs{0};
    OutputSenderSession sync(const std::vector<std::string>&, const ProgramFrame*, double,
        const std::vector<OutputDestinationSettings>&, const std::vector<float>*, int, int) override {
      std::this_thread::sleep_for(std::chrono::milliseconds(delayMs.load()));
      return session();
    }
    OutputSenderSession fail(const std::string&, const std::string&, double) override { return session(); }
    OutputSenderSession recover(const std::string&, double, const std::string&) override { return session(); }
    OutputSenderSession session() const override {
      OutputSenderSession result;
      OutputSender sender;
      sender.destination = "ndi"; sender.status = "live"; sender.destinationHealth = "ok"; sender.lastResultCode = "ok";
      result.senders = {sender};
      result.status = "live";
      result.activeSenderCount = 1;
      return result;
    }
  };
  auto inner = std::make_unique<SlowSender>();
  auto* slow = inner.get();
  slow->delayMs = 100;  // 10 syncs a second applied of 60 submitted
  AsyncOutputSender sender(std::move(inner));
  const auto feed = [&](std::chrono::milliseconds span) {
    const auto start = Clock::now();
    for (int tick = 0; Clock::now() - start < span; ++tick) {
      std::this_thread::sleep_until(start + std::chrono::microseconds(16667) * tick);
      ProgramFrame frame; frame.frameNumber = tick + 1;
      sender.sync({"ndi"}, &frame, 0, {});
    }
  };
  feed(std::chrono::milliseconds(2200));
  auto session = sender.session();
  ASSERT_EQ(session.senders.size(), 1u);
  EXPECT_EQ(session.senders[0].status, "warning");
  EXPECT_EQ(session.senders[0].lastResultCode, "output-behind");
  EXPECT_NE(session.senders[0].warning.find("Behind: "), std::string::npos) << session.senders[0].warning;
  ASSERT_TRUE(session.senders[0].asyncWorker.has_value());
  EXPECT_TRUE(session.senders[0].asyncWorker->behind);
  EXPECT_LT(session.senders[0].asyncWorker->syncsSentLastSecond, 20);
  EXPECT_GE(session.senders[0].asyncWorker->syncsSubmittedLastSecond, 50);
  EXPECT_EQ(session.status, "warning");

  slow->delayMs = 0;
  feed(std::chrono::milliseconds(2200));
  session = sender.session();
  EXPECT_EQ(session.senders[0].status, "live") << session.senders[0].warning;
  EXPECT_FALSE(session.senders[0].asyncWorker->behind);
}
