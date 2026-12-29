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
#include "modules/GraphicsKeyPixels.h"
#include "modules/NdiSendApi.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>
#endif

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
  struct VideoSend { Clock::time_point at; int64_t timecode; uintptr_t instance = 0; };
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
  return reinterpret_cast<NDIlib_send_instance_t>(static_cast<uintptr_t>(g_fake->creates));
}
void fakeSendDestroy(NDIlib_send_instance_t) {}
void fakeVideo(NDIlib_send_instance_t instance, const NDIlib_video_frame_v2_t* frame) {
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
  // libNDI synthesizes a timecode (INT64_MAX) from the moment it is sent, in UTC.
  int64_t timecode = frame->timecode;
  if (timecode == INT64_MAX)
    timecode = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count() / 100;
  std::lock_guard<std::mutex> lock(g_fake->mutex);
  g_fake->video.push_back({Clock::now(), timecode, reinterpret_cast<uintptr_t>(instance)});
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

// Production timestamps come from two clocks: video carries its Program deadline
// (ProgramFrame::timelineTimestamp100ns) and audio the audio worker's scheduled time
// (outputScheduled100ns). Different, constant offsets from the capture instant.
constexpr auto kVideoClockOffset = std::chrono::milliseconds(50);
constexpr auto kAudioClockOffset = std::chrono::milliseconds(33);

struct ShowResult {
  int submitted = 0;              // Program frames handed to the NDI worker
  int sent = 0;                   // frames libNDI received
  int64_t droppedSyncs = 0;       // frames the worker superseded (counted)
  bool sentInOrder = true;        // every send's timecode later than the previous one
  int videoLast1500ms = 0;        // the last 1.5 s (robust to timer granularity)
  int videoFirst150msAfterStall = 0;
  // Each send's timecode measured against its OWN stream's media-clock grid (UTC):
  // video ticks of 1/60 s, audio blocks of 10 ms. 0 = exactly on its grid. With
  // both on their grids, audio-to-video offset is the constant clock difference.
  double maxVideoGridErrorMs = 0, maxAudioGridErrorMs = 0;
  OutputSenderSession sessionAtEnd;
  bool sawBehind = false;
  double maxAudioTimecodeGapMs = 0;  // |tc[i+1] - (tc[i] + duration_i)|
};

// 3 s of a 60 fps show with 10 ms Program audio blocks; at 1 s one video send
// stalls (the slow frame). Producers run on their own threads like the render
// tick and the audio worker.
ShowResult runShow(NdiSendClocking clocking, std::size_t maxPendingSyncs = kNdiMaxPendingSyncs,
                   std::chrono::milliseconds stall = std::chrono::milliseconds(65)) {
#if defined(_WIN32)
  struct TimerResolution {  // the production core runs at 1 ms (JsonRpcServer)
    TimerResolution() { timeBeginPeriod(1); }
    ~TimerResolution() { timeEndPeriod(1); }
  } timerResolution;
#endif
  FakeNdi fake;
  fake.stall = stall;
  g_fake = &fake;
  ShowResult result;
  auto inner = createNdiOutputSenderWithApiForTest(fakeApi(), false, clocking);
  EXPECT_TRUE(inner != nullptr) << "NDI output is built: the sender must exist";
  if (!inner) return result;
  AsyncOutputSender::Options options;
  options.maxPendingSyncs = maxPendingSyncs;  // production wires kNdiMaxPendingSyncs for NDI
  options.label = "ndi";
  AsyncOutputSender sender(std::move(inner), options);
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
      sender.submitAudioAt(pcm, 2, 48000, steady100ns(at + kAudioClockOffset));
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
    frame.timelineTimestamp100ns = steady100ns(at + kVideoClockOffset);
    const auto session = sender.sync(destinations, &frame, static_cast<double>(tick) * 16.667, allSettings);
    ++result.submitted;
    for (const auto& s : session.senders)
      if (s.destination == "ndi" && s.lastResultCode == "output-behind") result.sawBehind = true;
  }
  stop = true;
  audio.join();
  result.sessionAtEnd = sender.session();
  for (const auto& s : result.sessionAtEnd.senders)
    if (s.destination == "ndi" && s.lastResultCode == "output-behind") result.sawBehind = true;
  sender.drainForTest(std::chrono::seconds(10));
  for (const auto& s : sender.session().senders)
    if (s.destination == "ndi" && s.asyncWorker) result.droppedSyncs = s.asyncWorker->droppedSyncs;

  std::lock_guard<std::mutex> lock(fake.mutex);
  result.sent = static_cast<int>(fake.video.size());
  for (size_t i = 1; i < fake.video.size(); ++i)
    if (fake.video[i].timecode <= fake.video[i - 1].timecode) result.sentInOrder = false;
  EXPECT_EQ(fake.creates, 1);
  const auto stallEnd = stallAt + fake.stall;
  for (const auto& v : fake.video) {
    if (v.at >= end - std::chrono::milliseconds(1500) && v.at < end) ++result.videoLast1500ms;
    if (v.at > stallEnd && v.at <= stallEnd + std::chrono::milliseconds(150)) ++result.videoFirst150msAfterStall;
  }
  // Steady -> UTC as the sender converts (the two clocks do not drift measurably here).
  const auto utcOffset100ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::system_clock::now().time_since_epoch()).count() / 100 - steady100ns(Clock::now());
  const auto gridError = [&](int64_t timecode, Clock::duration clockOffset, double periodMs) {
    const double ms = static_cast<double>(timecode - utcOffset100ns - steady100ns(start + clockOffset)) / 10'000.0;
    const double phase = std::fmod(std::fmod(ms, periodMs) + periodMs, periodMs);
    return (std::min)(phase, periodMs - phase);
  };
  for (const auto& v : fake.video)
    result.maxVideoGridErrorMs = (std::max)(result.maxVideoGridErrorMs, gridError(v.timecode, kVideoClockOffset, 1000.0 * 16667 / 1000000));
  for (const auto& a : fake.audio)
    result.maxAudioGridErrorMs = (std::max)(result.maxAudioGridErrorMs, gridError(a.timecode, kAudioClockOffset, 10.0));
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

// The sender asks libNDI to clock neither stream: syncs arrive on the Program render
// clock already, and clocking either stream stops a stall from being caught up.
TEST(NdiOutputSender, ClocksNeitherStream) {
  FakeNdi fake;
  g_fake = &fake;
  if (!ndiOutputBuiltOrSkip("ClocksNeitherStream")) { g_fake = nullptr; return; }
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
    EXPECT_FALSE(fake.clockVideo);
    EXPECT_FALSE(fake.clockAudio);
  }
  sender.reset();
  g_fake = nullptr;
}

// A slow frame (45 ms, under the kNdiMaxPendingSyncs bound) on the NDI worker: every
// Program frame is still sent, in order, each with its own timecode (a continuous
// frame grid); Program is back at full rate at once; audio keeps its own timeline.
TEST(NdiOutputSender, AStallIsCaughtUpFrameExact) {
  if (!ndiOutputBuiltOrSkip("AStallIsCaughtUpFrameExact")) return;
  const auto show = runShow(NdiSendClocking::production(), kNdiMaxPendingSyncs, std::chrono::milliseconds(45));
  EXPECT_EQ(show.droppedSyncs, 0) << "nothing superseded within the bound";
  EXPECT_EQ(show.sent, show.submitted) << "every Program frame sent";
  EXPECT_TRUE(show.sentInOrder);
  EXPECT_GE(show.videoLast1500ms, 80) << "full rate for the rest of the show (90 due)";
  EXPECT_LE(show.maxVideoGridErrorMs, 1.0);
  EXPECT_LE(show.maxAudioGridErrorMs, 1.0);
}

// One slow frame (65 ms) on the NDI worker: beyond the bound the oldest pending frame
// is superseded and COUNTED (sent + superseded == submitted); Program recovers to full
// rate within a frame or two; audio keeps its own timeline through the backlog.
TEST(NdiOutputSender, AStallRecoversWithinAFrameOrTwoAndAudioKeepsItsTimeline) {
  if (!ndiOutputBuiltOrSkip("AStallRecoversWithinAFrameOrTwoAndAudioKeepsItsTimeline")) return;
  const auto show = runShow(NdiSendClocking::production());
  EXPECT_EQ(show.sent + show.droppedSyncs, show.submitted) << "every frame sent or counted";
  EXPECT_LE(show.droppedSyncs, 1) << "only beyond the kNdiMaxPendingSyncs bound";
  EXPECT_TRUE(show.sentInOrder);
  EXPECT_GE(show.videoFirst150msAfterStall, 6) << "back to ~60 fps right after the stall";
  EXPECT_GE(show.videoLast1500ms, 80) << "full rate for the rest of the show (90 due)";
  EXPECT_LE(show.maxAudioTimecodeGapMs, 1.0) << "audio sent late keeps its own (contiguous) timecodes";
  // A/V offset stays the constant difference between the two clocks (17 ms here)
  // through the stall: every timecode sits on its own stream's media-clock grid, not
  // at the moment it was sent (a backlog sent late would land off grid).
  EXPECT_LE(show.maxVideoGridErrorMs, 1.0);
  EXPECT_LE(show.maxAudioGridErrorMs, 1.0);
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
  const auto show = runShow(both, 1);  // and only the newest pending frame, as before
  EXPECT_LT(show.videoLast1500ms, 60) << "the model reproduces the #1683 collapse";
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

namespace {
// An inner sender whose sync can be held, and which records every audio hand-off.
class RecordingSender final : public IOutputSender {
 public:
  std::atomic<bool> holdSync{false};
  std::atomic<int> firstSyncDelayMs{0}, recoverDelayMs{0};
  std::atomic<int> syncs{0};
  std::mutex mutex;
  struct AudioCall { size_t interleaved; int channels; int rate; int64_t timeline100ns; };
  std::vector<AudioCall> audio;
  struct SyncCall { int64_t frameNumber; std::vector<float> pcm; };
  std::vector<SyncCall> syncCalls;  // every applied sync, with the Program audio it carried
  OutputSenderSession sync(const std::vector<std::string>&, const ProgramFrame* frame, double,
      const std::vector<OutputDestinationSettings>&, const std::vector<float>* pcm, int, int) override {
    {
      std::lock_guard<std::mutex> lock(mutex);
      syncCalls.push_back({frame ? frame->frameNumber : 0, pcm ? *pcm : std::vector<float>{}});
    }
    if (syncs++ == 0 && firstSyncDelayMs > 0) std::this_thread::sleep_for(std::chrono::milliseconds(firstSyncDelayMs.load()));
    while (holdSync) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return session();
  }
  void submitAudioAt(const std::vector<float>& pcm, int channels, int rate, int64_t timeline100ns) override {
    std::lock_guard<std::mutex> lock(mutex);
    audio.push_back({pcm.size(), channels, rate, timeline100ns});
  }
  OutputSenderSession fail(const std::string&, const std::string&, double) override { return session(); }
  OutputSenderSession recover(const std::string&, double, const std::string&) override {
    std::this_thread::sleep_for(std::chrono::milliseconds(recoverDelayMs.load()));  // sender recreated
    return session();
  }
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
}  // namespace

// Review of #1688: the 5 s backlog cap drops the OLDEST audio, counts it
// (droppedAudioMs) and moves the block's start time by exactly what it dropped.
TEST(AsyncOutputSenderBehind, TheFiveSecondAudioCapCountsWhatItDropsAndAdvancesTheTimeline) {
  auto inner = std::make_unique<RecordingSender>();
  auto* raw = inner.get();
  raw->holdSync = true;
  AsyncOutputSender sender(std::move(inner));
  ProgramFrame frame; frame.frameNumber = 1;
  sender.sync({"ndi"}, &frame, 0, {});  // the worker is now held in this sync
  const auto deadline = Clock::now() + std::chrono::seconds(2);
  while (raw->syncs.load() == 0 && Clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  const int64_t t0 = 1'000'000'000;  // 100 s on the media clock
  std::vector<float> pcm(static_cast<size_t>(480) * 2, 0.1f);
  for (int block = 0; block < 600; ++block)  // 6 s of 10 ms blocks queue behind the held sync
    sender.submitAudioAt(pcm, 2, 48000, t0 + block * 100'000LL);
  EXPECT_EQ(sender.session().senders[0].asyncWorker->droppedAudioMs, 1000) << "1 s over the cap, counted";
  raw->holdSync = false;
  ASSERT_TRUE(sender.drainForTest(std::chrono::seconds(5)));
  std::lock_guard<std::mutex> lock(raw->mutex);
  ASSERT_EQ(raw->audio.size(), 1u) << "one merged block";
  EXPECT_EQ(raw->audio[0].interleaved, static_cast<size_t>(48000) * 5 * 2) << "the newest 5 s kept";
  EXPECT_EQ(raw->audio[0].timeline100ns, t0 + 10'000'000LL) << "its start moved by the 1 s dropped";
}

// Review of #1688: no false "Behind" while a sender is created (first sync) or
// recreated (recover): audio queues and the first rate window is partial then.
TEST(AsyncOutputSenderBehind, StartUpAndRecoverNeverReadBehind) {
  auto inner = std::make_unique<RecordingSender>();
  auto* raw = inner.get();
  raw->firstSyncDelayMs = 400;  // send_create on the first sync
  raw->recoverDelayMs = 400;    // the sender recreated
  AsyncOutputSender sender(std::move(inner));
  std::atomic<bool> sawBehind{false};
  std::vector<float> pcm(static_cast<size_t>(480) * 2, 0.1f);
  const auto run = [&](std::chrono::milliseconds span) {
    const auto start = Clock::now();
    for (int tick = 0; Clock::now() - start < span; ++tick) {
      std::this_thread::sleep_until(start + std::chrono::microseconds(16667) * tick);
      ProgramFrame frame; frame.frameNumber = tick + 1;
      const auto session = sender.sync({"ndi"}, &frame, 0, {});
      sender.submitAudioAt(pcm, 2, 48000, steady100ns(Clock::now()));
      for (const auto& s : session.senders) if (s.lastResultCode == "output-behind") sawBehind = true;
      if (tick % 3 == 0)
        for (const auto& s : sender.session().senders) if (s.lastResultCode == "output-behind") sawBehind = true;
    }
  };
  run(std::chrono::milliseconds(2500));  // start-up
  EXPECT_FALSE(sawBehind.load()) << "start-up read behind";
  sender.recover("ndi", 0, "test");
  run(std::chrono::milliseconds(2500));  // recreated
  EXPECT_FALSE(sawBehind.load()) << "recover read behind";
  ASSERT_TRUE(sender.session().senders[0].asyncWorker.has_value());
  EXPECT_FALSE(sender.session().senders[0].asyncWorker->behind);
  EXPECT_EQ(sender.session().senders[0].status, "live");
}

// Review of #1688: the overlay keeps "starting" (live, no receiver yet) visible.
TEST(AsyncOutputSenderBehind, BehindKeepsAStartingDestinationVisible) {
  class StartingSlowSender final : public IOutputSender {
   public:
    OutputSenderSession sync(const std::vector<std::string>&, const ProgramFrame*, double,
        const std::vector<OutputDestinationSettings>&, const std::vector<float>*, int, int) override {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      return session();
    }
    OutputSenderSession fail(const std::string&, const std::string&, double) override { return session(); }
    OutputSenderSession recover(const std::string&, double, const std::string&) override { return session(); }
    OutputSenderSession session() const override {
      OutputSenderSession result;
      OutputSender sender;
      sender.destination = "ndi"; sender.status = "live"; sender.destinationHealth = "starting";
      result.senders = {sender};
      return result;
    }
  };
  AsyncOutputSender sender(std::make_unique<StartingSlowSender>());
  const auto start = Clock::now();
  for (int tick = 0; Clock::now() - start < std::chrono::milliseconds(2800); ++tick) {
    std::this_thread::sleep_until(start + std::chrono::microseconds(16667) * tick);
    ProgramFrame frame; frame.frameNumber = tick + 1;
    sender.sync({"ndi"}, &frame, 0, {});
  }
  const auto session = sender.session();
  EXPECT_EQ(session.senders[0].lastResultCode, "output-behind");
  EXPECT_EQ(session.senders[0].destinationHealth, "starting") << "the overlay hid the starting state";
}

// #1688 follow-up: beyond the pending bound the OLDEST sync is superseded and the
// Program audio it carried moves to the NEXT pending sync, in order: no sample is
// lost or reordered, and the supersede is counted.
TEST(AsyncOutputSenderBehind, ASupersededSyncsAudioMovesToTheNextPendingFrame) {
  auto inner = std::make_unique<RecordingSender>();
  auto* raw = inner.get();
  raw->holdSync = true;
  AsyncOutputSender::Options options;
  options.maxPendingSyncs = 3;
  AsyncOutputSender sender(std::move(inner), options);
  const auto syncFrame = [&](int64_t number) {
    ProgramFrame frame; frame.frameNumber = number;
    std::vector<float> pcm(static_cast<size_t>(480) * 2, static_cast<float>(number));  // 10 ms tagged by frame
    sender.sync({"ndi"}, &frame, 0, {}, &pcm, 2, 48000);
  };
  syncFrame(1);  // the worker is held inside this sync
  const auto deadline = Clock::now() + std::chrono::seconds(2);
  while (raw->syncs.load() == 0 && Clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  ASSERT_EQ(raw->syncs.load(), 1);
  for (int64_t number = 2; number <= 6; ++number) syncFrame(number);  // 2 and 3 go beyond the bound of 3
  EXPECT_EQ(sender.session().senders[0].asyncWorker->droppedSyncs, 2);
  raw->holdSync = false;
  ASSERT_TRUE(sender.drainForTest(std::chrono::seconds(5)));
  std::lock_guard<std::mutex> lock(raw->mutex);
  ASSERT_EQ(raw->syncCalls.size(), 4u);
  const std::vector<int64_t> frames{raw->syncCalls[0].frameNumber, raw->syncCalls[1].frameNumber,
                                    raw->syncCalls[2].frameNumber, raw->syncCalls[3].frameNumber};
  EXPECT_TRUE(frames == (std::vector<int64_t>{1, 4, 5, 6})) << "the pending frames are sent in order";
  // Frame 4 carries 2's and 3's audio ahead of its own; every sample arrives once, in order.
  std::vector<float> heard;
  for (const auto& call : raw->syncCalls) heard.insert(heard.end(), call.pcm.begin(), call.pcm.end());
  ASSERT_EQ(heard.size(), static_cast<size_t>(480) * 2 * 6);
  for (size_t i = 0; i < heard.size(); ++i)
    ASSERT_EQ(heard[i], static_cast<float>(1 + i / (480 * 2))) << "sample " << i;
  EXPECT_EQ(raw->syncCalls[1].pcm.size(), static_cast<size_t>(480) * 2 * 3);
}

// #1688 follow-up: the NDI graphics key carries its Program frame's media-clock
// timecode, exactly as the fill does. A synthesized (send-time) key timecode drifted
// against the fill by up to the pending frames sent in a catch-up burst after a stall,
// visible on a downstream keyer.
TEST(NdiOutputSender, KeyAndFillTimecodesMatchFrameForFrameThroughAStall) {
  if (!ndiOutputBuiltOrSkip("KeyAndFillTimecodesMatchFrameForFrameThroughAStall")) return;
#if defined(_WIN32)
  struct TimerResolution {
    TimerResolution() { timeBeginPeriod(1); }
    ~TimerResolution() { timeEndPeriod(1); }
  } timerResolution;
#endif
  FakeNdi fake;
  fake.stall = std::chrono::milliseconds(45);
  g_fake = &fake;
  const auto makeSender = [](bool key) {
    AsyncOutputSender::Options options;
    options.maxPendingSyncs = kNdiMaxPendingSyncs;  // as production wires both NDI senders
    options.label = key ? kNdiGraphicsKeyDestination : "ndi";
    return std::make_unique<AsyncOutputSender>(createNdiOutputSenderWithApiForTest(fakeApi(), key), options);
  };
  auto fill = makeSender(false);
  auto key = makeSender(true);
  std::vector<OutputDestinationSettings> settings(2);
  settings[0].id = "ndi"; settings[0].protocol = "ndi"; settings[0].ndiName = "Fill"; settings[0].fps = 60;
  settings[1].id = kNdiGraphicsKeyDestination; settings[1].protocol = "ndi"; settings[1].ndiName = "Key"; settings[1].fps = 60;
  const std::vector<std::string> destinations{"ndi", kNdiGraphicsKeyDestination};
  auto nv12 = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(64) * 36 * 3 / 2, 0x80);
  auto bgra = std::make_shared<const std::vector<uint8_t>>(static_cast<size_t>(64) * 36 * 4, 0x40);
  const auto start = Clock::now();
  constexpr int kFrames = 60;
  for (int tick = 0; tick < kFrames; ++tick) {
    const auto at = start + std::chrono::microseconds(16667) * tick;
    std::this_thread::sleep_until(at);
    if (tick == 20) fake.stallNextVideo = true;  // one slow send (45 ms, within the bound): a catch-up burst follows
    ProgramFrame frame;
    frame.frameNumber = tick + 1;
    frame.width = 64; frame.height = 36;
    frame.programNv12Shared = nv12; frame.programNv12Width = 64; frame.programNv12Height = 36;
    frame.graphicsKeyBgraShared = bgra; frame.graphicsKeyWidth = 64; frame.graphicsKeyHeight = 36;
    frame.graphicsKeyFrameNumber = tick + 1;
    frame.timelineTimestamp100ns = steady100ns(at + kVideoClockOffset);
    fill->sync(destinations, &frame, static_cast<double>(tick) * 16.667, settings);
    key->sync(destinations, &frame, static_cast<double>(tick) * 16.667, settings);
  }
  ASSERT_TRUE(fill->drainForTest(std::chrono::seconds(5)));
  ASSERT_TRUE(key->drainForTest(std::chrono::seconds(5)));
  int64_t droppedFill = -1, droppedKey = -1;
  for (const auto& s : fill->session().senders) if (s.asyncWorker) droppedFill = s.asyncWorker->droppedSyncs;
  for (const auto& s : key->session().senders) if (s.asyncWorker) droppedKey = s.asyncWorker->droppedSyncs;
  fill.reset();
  key.reset();
  EXPECT_EQ(droppedFill, 0) << "a stall within the bound is caught up frame-exact";
  EXPECT_EQ(droppedKey, 0);
  std::lock_guard<std::mutex> lock(fake.mutex);
  EXPECT_EQ(fake.creates, 2);
  std::map<uintptr_t, std::vector<int64_t>> timecodes;
  for (const auto& v : fake.video) timecodes[v.instance].push_back(v.timecode);
  ASSERT_EQ(timecodes.size(), 2u);
  const auto& first = timecodes.begin()->second;
  const auto& second = std::next(timecodes.begin())->second;
  ASSERT_EQ(first.size(), static_cast<size_t>(kFrames));
  ASSERT_EQ(second.size(), static_cast<size_t>(kFrames));
  // The key's timecodes ARE the fill's, frame for frame, through the stall and its burst.
  for (size_t i = 0; i < first.size(); ++i) EXPECT_EQ(first[i], second[i]) << "frame " << i;
  g_fake = nullptr;
}
