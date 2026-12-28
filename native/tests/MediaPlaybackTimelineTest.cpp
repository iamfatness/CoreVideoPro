#include "MediaTestSupport.h"
#include "modules/Interfaces.h"
#include "modules/MediaPlaybackTimeline.h"
#include "modules/MediaVideoPresentation.h"
#include <gtest/gtest.h>
#include <algorithm>
#include <atomic>
using namespace corevideo::modules;
TEST(MediaPlaybackTimeline, VideoUsesPtsAcrossRepeatedAndIrregularPolls) {
  MediaPlaybackTimeline clock;
  clock.configure("clip:play1", true, 10000000);
  EXPECT_TRUE(clock.videoDue(0, 10000000));
  EXPECT_FALSE(clock.videoDue(333333, 10166667)); // 30fps sample held across a60Hz poll.
  EXPECT_TRUE(clock.videoDue(333333, 10333333));
  EXPECT_FALSE(clock.videoDue(10000000, 19999999));
  EXPECT_TRUE(clock.videoDue(10000000, 20000000)); // A source second stays a second.
  EXPECT_TRUE(clock.videoDue(7000000, 18000000)); // Stall does not move epoch.
}
// Rewritten for T1.2 (was RestartAndPauseResetSharedGeneration, which pinned
// the retired contract "a pause resets the clock"). A new IDENTITY (a new
// go-live generation) still resets; a pause is a clock state and does not.
TEST(MediaPlaybackTimeline, RestartResetsSharedGenerationButPauseDoesNot) {
  MediaPlaybackTimeline clock;
  EXPECT_TRUE(clock.configure("clip:play1", true, 100));
  const auto generation = clock.generation();
  EXPECT_FALSE(clock.configure("clip:play1", true, 10000000));
  EXPECT_EQ(clock.generation(), generation);
  EXPECT_FALSE(clock.configure("clip:play1", false, 10000000));
  EXPECT_EQ(clock.generation(), generation);
  EXPECT_TRUE(clock.paused());
  EXPECT_EQ(clock.elapsed100ns(20000000), 10000000 - 100);
  EXPECT_TRUE(clock.configure("clip:play2", true, 20000000));
  EXPECT_EQ(clock.generation(), generation + 1);
  EXPECT_FALSE(clock.paused());
  EXPECT_EQ(clock.elapsed100ns(20000000), 0);
}
TEST(MediaPlaybackTimeline, PauseFreezesElapsedAndResumeContinues) {
  MediaPlaybackTimeline clock;
  clock.configure("clip:live:1", true, 0);
  const auto generation = clock.generation();
  EXPECT_EQ(clock.elapsed100ns(10'000'000), 10'000'000);
  EXPECT_FALSE(clock.configure("clip:live:1", false, 10'000'000));
  EXPECT_TRUE(clock.paused());
  EXPECT_EQ(clock.elapsed100ns(50'000'000), 10'000'000); // Frozen while paused.
  EXPECT_FALSE(clock.configure("clip:live:1", false, 30'000'000)); // Repeat pause keeps the first instant.
  EXPECT_EQ(clock.elapsed100ns(50'000'000), 10'000'000);
  EXPECT_FALSE(clock.configure("clip:live:1", true, 50'000'000));
  EXPECT_FALSE(clock.paused());
  EXPECT_EQ(clock.elapsed100ns(50'000'000), 10'000'000); // No jump to 0, no skip of the pause.
  EXPECT_EQ(clock.elapsed100ns(60'000'000), 20'000'000);
  EXPECT_EQ(clock.generation(), generation);
  // Video due-times follow the resumed clock: the frame at media 1.5 s is due
  // 0.5 s after resume, not 4 s earlier (which a stale epoch would claim).
  EXPECT_FALSE(clock.videoDue(15'000'000, 54'999'999));
  EXPECT_TRUE(clock.videoDue(15'000'000, 55'000'000));
}
TEST(MediaPlaybackTimeline, ANewIdentityStillResets) {
  MediaPlaybackTimeline clock;
  clock.configure("clip:live:1", true, 0);
  clock.configure("clip:live:1", false, 10'000'000);
  const auto generation = clock.generation();
  EXPECT_TRUE(clock.configure("clip:live:2", true, 40'000'000));
  EXPECT_EQ(clock.generation(), generation + 1);
  EXPECT_FALSE(clock.paused());
  EXPECT_EQ(clock.elapsed100ns(40'000'000), 0);
  EXPECT_EQ(clock.elapsed100ns(45'000'000), 5'000'000);
  // A new identity that starts paused (a cue poster) sits at 0 until played.
  EXPECT_TRUE(clock.configure("clip:cue", false, 50'000'000));
  EXPECT_EQ(clock.elapsed100ns(90'000'000), 0);
  clock.configure("clip:cue", true, 90'000'000);
  EXPECT_EQ(clock.elapsed100ns(91'000'000), 1'000'000);
}
TEST(MediaAudioWindows, DecoderPacketBoundariesDoNotChangeSampleDuration) {
  MediaAudioWindows audio(48000, 1);
  for (int packet = 0; packet < 15; ++packet) {
    std::vector<float> pcm(1024);
    for (int n = 0; n < 1024; ++n) pcm[n] = static_cast<float>(packet * 1024 + n);
    audio.append(static_cast<int64_t>(packet) * 1024 * 10000000 / 48000, std::move(pcm));
  }
  for (int tick = 0; tick < 16; ++tick) {
    const auto pcm = audio.take(960);
    EXPECT_EQ(pcm.size(), 960u);
    for (int n = 0; n < 960; ++n) EXPECT_EQ(pcm[n], static_cast<float>(tick * 960 + n));
  }
}
TEST(MediaAudioWindows, PreservesPtsGapAndClearsOldAudioOnRestart) {
  MediaAudioWindows audio(48000, 1);
  audio.append(100000, std::vector<float>(480, 0.5f)); // First10ms are absent.
  const auto pcm = audio.take(960);
  EXPECT_EQ(pcm[0], 0.f); EXPECT_EQ(pcm[479], 0.f);
  EXPECT_EQ(pcm[480], 0.5f); EXPECT_EQ(pcm[959], 0.5f);
  audio.append(200000, std::vector<float>(960, 0.9f));
  audio.reset(48000, 1);
  EXPECT_EQ(audio.cursor(), 0);
  EXPECT_EQ(audio.take(960).back(), 0.f);
}

#include <condition_variable>

namespace {
struct DecodeGate {
  std::mutex mutex;
  std::condition_variable changed;
  bool released = false;
  std::atomic<int> blocked{0}, audioReads{0}, destroyed{0};
};
class TestDecoder final : public IMediaDecoder {
 public:
  explicit TestDecoder(std::shared_ptr<DecodeGate> gate) : gate_(std::move(gate)) {}
  ~TestDecoder() override { ++gate_->destroyed; }
  std::vector<VideoFrame> pollMediaFrames(const MediaDecodeRequest& request, int64_t) override {
    if (request.assetId == "blocked") {
      ++gate_->blocked;
      std::unique_lock<std::mutex> lock(gate_->mutex);
      gate_->changed.wait(lock, [&] { return gate_->released; });
    }
    VideoFrame frame;
    frame.participantId = request.sourceId;
    frame.width = frame.pixelWidth = frame.height = frame.pixelHeight = 1;
    frame.pixelStride = 4; frame.frameId = request.assetId == "blocked" ? 1 : 2;
    frame.pixels = std::make_shared<std::vector<uint8_t>>(4, 255);
    return {frame};
  }
  std::vector<AudioFrame> pollMediaAudioFrames(const MediaDecodeRequest& request, int64_t) override {
    ++gate_->audioReads;
    AudioFrame frame; frame.participantId = request.sourceId;
    frame.sampleRate = 48000; frame.channels = 2; frame.sampleCount = 960; frame.pcm.resize(1920, 0.5f);
    return {frame};
  }
  std::vector<std::string> warnings() const override { return {}; }
 private:
  std::shared_ptr<DecodeGate> gate_;
};
}


namespace {
// The one copy lives in MediaTestSupport.h (#535 slice 3b Task 5) so this
// file and the MediaCore behaviour tests cannot drift apart.
using corevideo::testing::CountingDecoder;
int64_t steadyNowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
bool hasNonSilentPcm(const std::vector<AudioFrame>& frames) {
  for (const auto& frame : frames)
    for (const auto sample : frame.pcm) if (sample != 0.f) return true;
  return false;
}
}


TEST(MediaAudioDemandClock, JitterKeepsAnchorAndInterruptedPollSkipsExpiredWindows) {
  MediaAudioDemandClock clock(100);
  EXPECT_EQ(*clock.takeDue(100), 100);
  EXPECT_FALSE(clock.takeDue(119).has_value());
  EXPECT_EQ(*clock.takeDue(121), 120);
  EXPECT_EQ(*clock.takeDue(142), 140);
  EXPECT_EQ(clock.skipped(), 0u);
  EXPECT_EQ(*clock.takeDue(241), 240);
  EXPECT_EQ(clock.skipped(), 4u);
  EXPECT_EQ(clock.nextTimeMs(), 260);
  EXPECT_FALSE(clock.takeDue(242).has_value());
}

TEST(MediaAudioWindows, LoopBoundaryWindowStartsNextReaderAtZeroAndKeepsBothHalves) {
  // A clip ends10ms into a20ms window. Its next loop contributes the rest;
  // the reader's seek must be zero even though this window began earlier.
  EXPECT_EQ(mediaLoopSeek100ns(200000, 300000), 0);
  EXPECT_EQ(mediaLoopSeek100ns(400000, 300000), 100000);
  MediaAudioWindows audio(48000, 1);
  audio.seek(960);
  audio.append(200000, std::vector<float>(480, 0.25f));
  audio.append(300000, std::vector<float>(480, 0.75f));
  const auto window = audio.take(960);
  EXPECT_EQ(window[0], 0.25f); EXPECT_EQ(window[479], 0.25f);
  EXPECT_EQ(window[480], 0.75f); EXPECT_EQ(window[959], 0.75f);
}

TEST(MediaVideoPresentation, RenderSelectsPreparedFrameAtDeadlineWithoutWorkerWake) {
  MediaVideoPresentation queue;
  const auto sample = [](int64_t id, int64_t due) {
    VideoFrame frame; frame.frameId = id;
    frame.width = frame.pixelWidth = frame.height = frame.pixelHeight = 1; frame.pixelStride = 4;
    frame.pixels = std::make_shared<std::vector<uint8_t>>(4, static_cast<uint8_t>(id));
    return ScheduledMediaVideo{frame, due};
  };
  queue.push(sample(1, 1000000)); queue.push(sample(2, 1166667)); queue.push(sample(3, 1333334));
  EXPECT_FALSE(queue.hasRoom());
  EXPECT_FALSE(queue.select(999999).hasPixels());
  EXPECT_EQ(queue.select(1000000).frameId, 1);
  EXPECT_EQ(queue.select(1166666).frameId, 1);
  // No worker call/publish happens between these render selections. The
  // already prepared next image becomes visible on its exact scheduled tick.
  EXPECT_EQ(queue.select(1166667).frameId, 2);
  EXPECT_EQ(queue.select(1400000).frameId, 3);
  EXPECT_EQ(queue.queued(), 0u);
  EXPECT_TRUE(queue.hasRoom());
}

// A paused clip holds the frame on air; frames already prepared behind it are
// kept and re-timed by the paused duration on resume, so the next image is
// the next frame of the clip, due exactly as late as the pause lasted.
TEST(MediaVideoPresentation, HoldKeepsTheOnAirFrameAndShiftRetimesPreparedFrames) {
  MediaVideoPresentation queue;
  const auto sample = [](int64_t id, int64_t due) {
    VideoFrame frame; frame.frameId = id;
    frame.width = frame.pixelWidth = frame.height = frame.pixelHeight = 1; frame.pixelStride = 4;
    frame.pixels = std::make_shared<std::vector<uint8_t>>(4, static_cast<uint8_t>(id));
    return ScheduledMediaVideo{frame, due};
  };
  // An empty presentation's hold shows the first prepared frame (a poster).
  queue.push(sample(1, 5'000'000));
  EXPECT_EQ(queue.hold().frameId, 1);
  queue.push(sample(2, 1'333'333)); queue.push(sample(3, 1'666'666));
  EXPECT_EQ(queue.hold().frameId, 1); // Held regardless of the queued due times.
  EXPECT_EQ(queue.current().frameId, 1);
  EXPECT_EQ(queue.queued(), 2u);
  queue.shift(10'000'000);            // Paused for one second.
  EXPECT_EQ(queue.select(11'333'332).frameId, 1);
  EXPECT_EQ(queue.select(11'333'333).frameId, 2);
  EXPECT_EQ(queue.select(11'666'666).frameId, 3);
}

// Samples decoded ahead of the clock but never heard (dropped when the clip
// paused) must replay when the clock seeks back to the paused position,
// instead of turning into silence and skipping that media.
TEST(MediaAudioWindows, ABackwardSeekWithinRecentHistoryReplaysDecodedSamples) {
  MediaAudioWindows audio(48000, 1);
  for (int packet = 0; packet < 5; ++packet) { // 20 ms decoder packets.
    std::vector<float> pcm(960);
    for (int n = 0; n < 960; ++n) pcm[n] = static_cast<float>(packet * 960 + n + 1);
    audio.append(static_cast<int64_t>(packet) * 200000, std::move(pcm));
  }
  (void)audio.take(960); (void)audio.take(960); (void)audio.take(960); // Cursor 2880; packets 0-2 consumed.
  audio.seek(1920);                                                    // Back 20 ms.
  const auto replay = audio.take(960);
  EXPECT_EQ(replay.front(), 1921.f);
  EXPECT_EQ(replay.back(), 2880.f);
  EXPECT_EQ(audio.take(960).front(), 2881.f);
  // History is bounded: a seek far behind it is silent, never stale.
  MediaAudioWindows longClip(48000, 1);
  for (int second = 0; second < 3; ++second)
    longClip.append(static_cast<int64_t>(second) * 10'000'000, std::vector<float>(48000, 1.f + second));
  longClip.seek(48000 * 2 + 24000);
  EXPECT_EQ(longClip.take(960).front(), 3.f);
  longClip.seek(0);
  EXPECT_EQ(longClip.take(960).front(), 0.f);
}


// ---------------------------------------------------------------------------
// core::MediaTransports (#535 slice 3b). The media decoder owner, driven by a
// command-time DESIRED SET instead of the render plan's layers. Task 3 swapped
// MediaCore onto it and deleted OwnedMediaFrameSource outright.
// ---------------------------------------------------------------------------
#include "core/MediaTransports.h"

using corevideo::core::MediaOperatorAction;
using corevideo::core::MediaTransportDesired;
using corevideo::core::MediaTransports;
using corevideo::core::MediaTransportState;

namespace {
MediaTransportDesired testDesired(bool onProgram, bool onPreview, bool loop = false) {
  MediaTransportDesired d;
  d.sourceId = loop ? "background:test" : "media:test";
  d.assetId = "test";
  d.path = "test.wav";
  d.kind = loop ? "background" : "video";
  d.loop = loop;
  d.onProgram = onProgram;
  d.onPreview = onPreview;
  return d;
}
// A bounded wait driving the static per-entry selector the bus source will call each tick.
int64_t pollUntilFrame(MediaTransports::Entry& entry, int64_t greaterThan = 0) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < deadline) {
    const auto frame = MediaTransports::selectVideo(entry, steadyNowMs() * 10000);
    if (frame && frame->frameId > greaterThan) return frame->frameId;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return -1;
}
// The playback identity no longer carries a playback key, so a retired
// generation is separated by its PATH (a Reopen) - which is exactly the
// transition this test now covers.
class PathGatedDecoder final : public IMediaDecoder {
 public:
  explicit PathGatedDecoder(std::shared_ptr<DecodeGate> gate) : gate_(std::move(gate)) {}
  ~PathGatedDecoder() override { ++gate_->destroyed; }
  std::vector<VideoFrame> pollMediaFrames(const MediaDecodeRequest& request, int64_t) override {
    const bool blocked = request.assetPath == "blocked.wav";
    if (blocked) {
      ++gate_->blocked;
      std::unique_lock<std::mutex> lock(gate_->mutex);
      gate_->changed.wait(lock, [&] { return gate_->released; });
    }
    VideoFrame frame;
    frame.participantId = request.sourceId;
    frame.width = frame.pixelWidth = frame.height = frame.pixelHeight = 1;
    frame.pixelStride = 4; frame.frameId = blocked ? 1 : 2;
    frame.pixels = std::make_shared<std::vector<uint8_t>>(4, 255);
    return {frame};
  }
  std::vector<AudioFrame> pollMediaAudioFrames(const MediaDecodeRequest& request, int64_t) override {
    ++gate_->audioReads;
    AudioFrame frame; frame.participantId = request.sourceId;
    frame.sampleRate = 48000; frame.channels = 2; frame.sampleCount = 960; frame.pcm.resize(1920, 0.5f);
    return {frame};
  }
  std::vector<std::string> warnings() const override { return {}; }
 private:
  std::shared_ptr<DecodeGate> gate_;
};
}  // namespace

TEST(MediaTransports, ACuedClipEnteringProgramRollsTheSameDecoderWithAudio) {
  std::atomic<int> created{0};
  MediaTransports t([&created] { ++created; return std::make_unique<CountingDecoder>(); });
  auto ch = t.apply({testDesired(false, true)}, 0);
  ASSERT_EQ(ch.size(), 1u);
  if (ch.empty()) return;
  auto e = ch.front().entry;
  const auto poster = pollUntilFrame(*e);
  ASSERT_GT(poster, 0);
  // Cued: holds the poster (frameId does not advance) and emits no audio.
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  const auto held = MediaTransports::selectVideo(*e, steadyNowMs() * 10000);
  ASSERT_TRUE(held.has_value());
  if (held) EXPECT_EQ(held->frameId, poster);
  EXPECT_TRUE(t.popAudio(steadyNowMs()).empty());
  EXPECT_TRUE(t.apply({testDesired(true, true)}, 0).empty());  // membership unchanged: no Change rows
  ASSERT_GT(pollUntilFrame(*e, poster), 0);                    // rolls
  EXPECT_EQ(created.load(), 1);                                // the SAME decoder
  bool audio = false;
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!audio && std::chrono::steady_clock::now() < until) {
    audio = hasNonSilentPcm(t.popAudio(steadyNowMs()));
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_TRUE(audio);
}

TEST(MediaTransports, LeavingProgramWhileCuedRestartsBehindTheHeldFrame) {
  std::atomic<int> created{0};
  MediaTransports t([&created] { ++created; return std::make_unique<CountingDecoder>(); });
  auto opened = t.apply({testDesired(true, true)}, 0);
  ASSERT_EQ(opened.size(), 1u);
  if (opened.empty()) return;
  auto e = opened.front().entry;
  auto id = pollUntilFrame(*e);
  id = pollUntilFrame(*e, id + 3);
  ASSERT_GT(id, 0);
  EXPECT_TRUE(t.apply({testDesired(false, true)}, 0).empty());
  // The very next select still returns a frame (the held one), never nothing.
  ASSERT_TRUE(MediaTransports::selectVideo(*e, steadyNowMs() * 10000).has_value());
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  bool restarted = false;
  while (!restarted && std::chrono::steady_clock::now() < until) {
    restarted = created.load() == 2;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_TRUE(restarted);
  const auto status = t.snapshot();
  ASSERT_EQ(status.size(), 1u);
  if (!status.empty()) EXPECT_TRUE(status.front().state == MediaTransportState::Cued);
}

TEST(MediaTransports, ALoopNeverPausesAndNeverRestartsAcrossATake) {
  std::atomic<int> created{0};
  MediaTransports t([&created] { ++created; return std::make_unique<CountingDecoder>(); });
  auto opened = t.apply({testDesired(false, true, true)}, 0);
  ASSERT_EQ(opened.size(), 1u);
  if (opened.empty()) return;
  auto e = opened.front().entry;
  auto id = pollUntilFrame(*e);
  ASSERT_GT(id, 0);
  std::string reason;
  EXPECT_FALSE(t.operatorAction("test", MediaOperatorAction::Pause, reason));
  EXPECT_TRUE(!reason.empty());
  EXPECT_TRUE(t.apply({testDesired(true, false, true)}, 0).empty());
  ASSERT_GT(pollUntilFrame(*e, id), 0);
  EXPECT_EQ(created.load(), 1);
}

TEST(MediaTransports, AnIdenticalApplyIsANoOp) {
  std::atomic<int> created{0};
  MediaTransports t([&created] { ++created; return std::make_unique<CountingDecoder>(); });
  auto opened = t.apply({testDesired(true, false)}, 0);
  ASSERT_EQ(opened.size(), 1u);
  if (opened.empty()) return;
  auto e = opened.front().entry;
  auto id = pollUntilFrame(*e);
  ASSERT_GT(id, 0);
  for (int i = 0; i < 5; ++i) EXPECT_TRUE(t.apply({testDesired(true, false)}, 0).empty());
  ASSERT_GT(pollUntilFrame(*e, id), 0);
  EXPECT_EQ(created.load(), 1);
}

// Ported from the retired OwnedMediaFrameSource.SlowRetiredGenerationCannotBlockOrOverwrite
// NewPlayback. The replacement is now a Reopen (the path changed), which is a
// remove Change followed by an add Change: two SEPARATE entries, so the blocked
// generation cannot reach the new presentation even in principle.
TEST(MediaTransports, ASlowRetiredGenerationCannotBlockOrOverwriteNewPlayback) {
  auto gate = std::make_shared<DecodeGate>();
  MediaTransports transports([gate] { return std::make_unique<PathGatedDecoder>(gate); });
  struct ReleaseGate {
    std::shared_ptr<DecodeGate> gate;
    ~ReleaseGate() { { std::lock_guard<std::mutex> lock(gate->mutex); gate->released = true; } gate->changed.notify_all(); }
  } release{gate};
  auto blocked = testDesired(true, false);
  blocked.path = "blocked.wav";
  ASSERT_EQ(transports.apply({blocked}, 0).size(), 1u);
  const auto blockedDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!gate->blocked.load() && std::chrono::steady_clock::now() < blockedDeadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  EXPECT_TRUE(gate->blocked.load() > 0);
  const auto changes = transports.apply({testDesired(true, false)}, 0);
  ASSERT_EQ(changes.size(), 2u);
  if (changes.size() != 2) return;
  EXPECT_FALSE(changes.front().added);
  EXPECT_TRUE(changes.back().added);
  auto fresh = changes.back().entry;
  ASSERT_TRUE(static_cast<bool>(fresh));
  if (!fresh) return;
  EXPECT_EQ(pollUntilFrame(*fresh), 2);
  { std::lock_guard<std::mutex> lock(gate->mutex); gate->released = true; }
  gate->changed.notify_all();
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  const auto after = MediaTransports::selectVideo(*fresh, steadyNowMs() * 10000);
  ASSERT_TRUE(after.has_value());
  if (after) EXPECT_EQ(after->frameId, 2);
}

TEST(MediaTransports, AudioPrefetchIsBoundedAndDecoderStopsOnDestruction) {
  auto gate = std::make_shared<DecodeGate>();
  {
    MediaTransports transports([gate] { return std::make_unique<TestDecoder>(gate); });
    const auto changes = transports.apply({testDesired(true, false)}, 0);
    ASSERT_EQ(changes.size(), 1u);
    if (changes.empty()) return;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    // Bounded at the owner's audio queue depth (kAudioQueueWindows) with no consumer pulling.
    const int bound = static_cast<int>(MediaTransports::kAudioQueueWindows);
    while (gate->audioReads.load() < bound && std::chrono::steady_clock::now() < deadline)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_EQ(gate->audioReads.load(), bound);
    std::vector<AudioFrame> frames;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (frames.empty() && std::chrono::steady_clock::now() < until) {
      frames = transports.popAudio(steadyNowMs());
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ASSERT_TRUE(!frames.empty());
    if (!frames.empty()) EXPECT_EQ(frames.front().sampleCount, 960);
  }
  EXPECT_EQ(gate->destroyed.load(), 1);
}

TEST(MediaTransports, TheCapWarningNamesTheAssetItRefused) {
  auto gate = std::make_shared<DecodeGate>();
  MediaTransports transports([gate] { return std::make_unique<TestDecoder>(gate); });
  std::vector<MediaTransportDesired> desired;
  // Zero-padded ids so the desired map's lexicographic order matches admission
  // order 0..16 - an unpadded "asset-16" would sort ahead of "asset-9".
  for (int i = 0; i < 17; ++i) {
    auto row = testDesired(true, false);
    char id[16]; std::snprintf(id, sizeof(id), "asset-%02d", i);
    row.assetId = id;
    row.sourceId = "media:" + row.assetId;
    desired.push_back(row);
  }
  (void)transports.apply(desired, 0);
  const auto warnings = transports.warnings();
  const bool named = std::any_of(warnings.begin(), warnings.end(), [](const std::string& w) {
    return w.find("Media decoder capacity reached") != std::string::npos &&
           w.find("media:asset-16") != std::string::npos;
  });
  EXPECT_TRUE(named);
}

TEST(MediaTransports, PauseAndResumeKeepOneDecoder) {
  std::atomic<int> created{0};
  MediaTransports t([&created] { ++created; return std::make_unique<CountingDecoder>(); });
  auto opened = t.apply({testDesired(true, false)}, 0);
  ASSERT_EQ(opened.size(), 1u);
  if (opened.empty()) return;
  auto e = opened.front().entry;
  ASSERT_GT(pollUntilFrame(*e), 0);
  EXPECT_EQ(created.load(), 1);
  std::string reason;
  EXPECT_TRUE(t.operatorAction("test", MediaOperatorAction::Pause, reason));
  const auto pauseEnd = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
  while (std::chrono::steady_clock::now() < pauseEnd) {
    (void)MediaTransports::selectVideo(*e, steadyNowMs() * 10000);
    (void)t.popAudio(steadyNowMs());
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_EQ(created.load(), 1);
  EXPECT_TRUE(t.operatorAction("test", MediaOperatorAction::Play, reason));
  ASSERT_GT(pollUntilFrame(*e), 0);
  const auto settle = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
  while (std::chrono::steady_clock::now() < settle) {
    (void)MediaTransports::selectVideo(*e, steadyNowMs() * 10000);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_EQ(created.load(), 1);
}

TEST(MediaTransports, PauseHoldsTheOnAirFrame) {
  MediaTransports t([] { return std::make_unique<CountingDecoder>(); });
  auto opened = t.apply({testDesired(true, false)}, 0);
  ASSERT_EQ(opened.size(), 1u);
  if (opened.empty()) return;
  auto e = opened.front().entry;
  int64_t held = pollUntilFrame(*e);
  ASSERT_GT(held, 0);
  held = pollUntilFrame(*e, held + 2);  // Let it roll a few frames.
  ASSERT_GT(held, 0);
  std::string reason;
  EXPECT_TRUE(t.operatorAction("test", MediaOperatorAction::Pause, reason));
  int polls = 0;
  const auto start = std::chrono::steady_clock::now();
  const auto minEnd = start + std::chrono::milliseconds(250);
  const auto ceiling = start + std::chrono::seconds(3);
  while ((std::chrono::steady_clock::now() < minEnd || polls < 20) && std::chrono::steady_clock::now() < ceiling) {
    const auto frame = MediaTransports::selectVideo(*e, steadyNowMs() * 10000);
    ASSERT_TRUE(frame.has_value());
    if (frame) EXPECT_EQ(frame->frameId, held);
    ++polls;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_TRUE(polls >= 20);
  EXPECT_TRUE(t.operatorAction("test", MediaOperatorAction::Play, reason));
  EXPECT_TRUE(pollUntilFrame(*e, held) > held);
}

TEST(MediaTransports, NoAudioWhilePausedAndAudioResumes) {
  std::atomic<int> created{0};
  MediaTransports t([&created] { ++created; return std::make_unique<CountingDecoder>(); });
  auto opened = t.apply({testDesired(true, false)}, 0);
  ASSERT_EQ(opened.size(), 1u);
  if (opened.empty()) return;
  auto e = opened.front().entry;
  bool sawAudio = false;
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!sawAudio && std::chrono::steady_clock::now() < deadline) {
    (void)MediaTransports::selectVideo(*e, steadyNowMs() * 10000);
    sawAudio = hasNonSilentPcm(t.popAudio(steadyNowMs()));
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  ASSERT_TRUE(sawAudio);
  std::string reason;
  EXPECT_TRUE(t.operatorAction("test", MediaOperatorAction::Pause, reason));
  const auto pauseEnd = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
  while (std::chrono::steady_clock::now() < pauseEnd) {
    (void)MediaTransports::selectVideo(*e, steadyNowMs() * 10000);
    EXPECT_TRUE(t.popAudio(steadyNowMs()).empty());  // Not even silence.
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_TRUE(t.operatorAction("test", MediaOperatorAction::Play, reason));
  sawAudio = false;
  deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!sawAudio && std::chrono::steady_clock::now() < deadline) {
    (void)MediaTransports::selectVideo(*e, steadyNowMs() * 10000);
    sawAudio = hasNonSilentPcm(t.popAudio(steadyNowMs()));
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_TRUE(sawAudio);
  EXPECT_EQ(created.load(), 1);
}

// --- Review round 1 coverage -----------------------------------------------
namespace {
// A prefetch decoder that can be told to stop producing (end of media) or to
// stall for a few worker iterations, and that reports a position/duration the
// way MediaFoundationMediaFrameSource does.
struct ProbeState {
  std::atomic<bool> producing{true};
  // Real end of stream, as opposed to merely not producing (an open that has
  // not finished, a stall, a resume attempt).
  std::atomic<bool> ended{false};
  std::atomic<int> stallTicks{0};
  std::atomic<int64_t> positionMs{4200}, durationMs{9000};
  std::atomic<int64_t> frameId{0};
};
class ProbePrefetchDecoder final : public IMediaDecoder, public IMediaVideoPrefetch {
 public:
  explicit ProbePrefetchDecoder(std::shared_ptr<ProbeState> state) : state_(std::move(state)) {}
  std::vector<VideoFrame> pollMediaFrames(const MediaDecodeRequest& request, int64_t) override {
    if (!state_->producing.load()) return {};
    if (state_->stallTicks.load() > 0) { state_->stallTicks.fetch_sub(1); return {}; }
    VideoFrame frame;
    frame.participantId = request.sourceId;
    frame.width = frame.pixelWidth = frame.height = frame.pixelHeight = 1;
    frame.pixelStride = 4; frame.frameId = state_->frameId.fetch_add(1) + 1;
    frame.pixels = std::make_shared<std::vector<uint8_t>>(4, 255);
    return {frame};
  }
  std::vector<ScheduledMediaVideo> prefetchMediaVideo(
      const MediaDecodeRequest& request, int64_t nowMs) override {
    std::vector<ScheduledMediaVideo> result;
    for (auto& frame : pollMediaFrames(request, nowMs)) result.push_back({std::move(frame), nowMs * 10000});
    return result;
  }
  std::vector<AudioFrame> pollMediaAudioFrames(const MediaDecodeRequest& request, int64_t) override {
    if (!state_->producing.load()) return {};
    AudioFrame frame; frame.participantId = request.sourceId;
    frame.sampleRate = 48000; frame.channels = 2; frame.sampleCount = 960; frame.pcm.resize(1920, 0.5f);
    return {frame};
  }
  std::vector<std::string> warnings() const override { return {}; }
  int64_t playbackPositionMs() const override { return state_->positionMs.load(); }
  int64_t mediaDurationMs() const override { return state_->durationMs.load(); }
  bool mediaEnded() const override { return state_->ended.load(); }
 private:
  std::shared_ptr<ProbeState> state_;
};
std::optional<MediaTransports::Status> statusOf(const MediaTransports& transports, const std::string& sourceId) {
  for (const auto& row : transports.snapshot()) if (row.sourceId == sourceId) return row;
  return std::nullopt;
}
}  // namespace

// Finding 1. The ended window measures "the decoder has stopped producing".
// A clip deliberately not being read produced nothing for a different reason,
// so a pause longer than kEndedAfterNoNewFrameMs must not end it: the first
// resumed iteration (before any frame can arrive) used to trip the rule, which
// froze and silenced the clip ON AIR and made the next Play restart from 0.
TEST(MediaTransports, APauseLongerThanTheEndedWindowResumesRollingAndIsNeverEnded) {
  auto probe = std::make_shared<ProbeState>();
  MediaTransports t([probe] { return std::make_unique<ProbePrefetchDecoder>(probe); });
  auto opened = t.apply({testDesired(true, false)}, 0);
  ASSERT_EQ(opened.size(), 1u);
  if (opened.empty()) return;
  auto e = opened.front().entry;
  const auto rolled = pollUntilFrame(*e);
  ASSERT_GT(rolled, 0);
  std::string reason;
  EXPECT_TRUE(t.operatorAction("test", MediaOperatorAction::Pause, reason));
  // Held for comfortably longer than the 500 ms ended window.
  const auto pauseEnd = std::chrono::steady_clock::now() + std::chrono::milliseconds(800);
  while (std::chrono::steady_clock::now() < pauseEnd) {
    (void)MediaTransports::selectVideo(*e, steadyNowMs() * 10000);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  // The first resumed iterations yield nothing, which is exactly the window in
  // which a stale anchor declared the clip over.
  probe->stallTicks.store(3);
  EXPECT_TRUE(t.operatorAction("test", MediaOperatorAction::Play, reason));
  EXPECT_TRUE(pollUntilFrame(*e, rolled) > rolled);
  const auto status = statusOf(t, "media:test");
  ASSERT_TRUE(status.has_value());
  if (status) EXPECT_TRUE(status->state == MediaTransportState::Live);
}

// Finding 2. A cap refusal is not a verdict for the life of the process: the
// source must stay NAMED while the cap still bites (warnings_ is rebuilt every
// apply) and must open the moment a decoder frees.
TEST(MediaTransports, ARefusedSourceStaysNamedAndOpensOnceADecoderFrees) {
  auto gate = std::make_shared<DecodeGate>();
  MediaTransports transports([gate] { return std::make_unique<TestDecoder>(gate); });
  std::vector<MediaTransportDesired> full;
  for (int i = 0; i < 17; ++i) {
    auto row = testDesired(true, false);
    char id[16]; std::snprintf(id, sizeof(id), "asset-%02d", i);
    row.assetId = id;
    row.sourceId = "media:" + row.assetId;
    full.push_back(row);
  }
  const auto names17th = [](const std::vector<std::string>& warnings) {
    return std::any_of(warnings.begin(), warnings.end(), [](const std::string& w) {
      return w.find("Media decoder capacity reached") != std::string::npos &&
             w.find("media:asset-16") != std::string::npos;
    });
  };
  (void)transports.apply(full, 0);
  EXPECT_TRUE(names17th(transports.warnings()));
  // The SAME desired set again: the refusal is still true, so it is still said.
  (void)transports.apply(full, 0);
  EXPECT_TRUE(names17th(transports.warnings()));
  // Release one. The freed slot is not available until its worker has been
  // reaped, so re-assert the set until the refused source is admitted.
  // Release carries a short grace now, measured against the CALLER's nowNs, so
  // the re-assertions advance that clock past it (nothing here sleeps for real
  // time: the grace is decided from the number apply() is handed).
  std::vector<MediaTransportDesired> without(full.begin() + 1, full.end());
  bool opened = false;
  std::int64_t nowNs = 0;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!opened && std::chrono::steady_clock::now() < deadline) {
    nowNs += 1'000'000'000;
    for (const auto& change : transports.apply(without, nowNs))
      if (change.added && change.sourceId == "media:asset-16") opened = true;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_TRUE(opened);
  EXPECT_FALSE(names17th(transports.warnings()));
}

// Finding 3. One asset can be two sources. The operator transport names the
// ROUTE; `background:` sorts first in the map and must not answer for it.
TEST(MediaTransports, AnOperatorPauseResolvesTheRouteNotTheBackgroundLoop) {
  MediaTransports t([] { return std::make_unique<CountingDecoder>(); });
  auto route = testDesired(true, false);             // media:test, not a loop
  auto background = testDesired(true, false, true);  // background:test, same asset, a loop
  const auto opened = t.apply({route, background}, 0);
  ASSERT_EQ(opened.size(), 2u);
  if (opened.size() != 2) return;
  std::string reason;
  EXPECT_TRUE(t.operatorAction("test", MediaOperatorAction::Pause, reason));
  const auto clip = statusOf(t, "media:test");
  const auto loop = statusOf(t, "background:test");
  ASSERT_TRUE(clip.has_value());
  ASSERT_TRUE(loop.has_value());
  if (clip) EXPECT_TRUE(clip->state == MediaTransportState::Paused);
  if (loop) EXPECT_TRUE(loop->state == MediaTransportState::Live);  // a loop never pauses
}

// Finding 4a. Ended is BOOKKEEPING: the worker keeps holding the last picture
// and emits no audio; only the published state and the operator Play rule
// change.
TEST(MediaTransports, ANonLoopClipThatStopsProducingEndsAndKeepsItsLastFrame) {
  auto probe = std::make_shared<ProbeState>();
  MediaTransports t([probe] { return std::make_unique<ProbePrefetchDecoder>(probe); });
  auto opened = t.apply({testDesired(true, false)}, 0);
  ASSERT_EQ(opened.size(), 1u);
  if (opened.empty()) return;
  auto e = opened.front().entry;
  ASSERT_GT(pollUntilFrame(*e), 0);
  // THE DECODER SAYS IT ENDED. That is the evidence now; merely not producing
  // is a stall, and is judged by the (much longer) backstop below.
  probe->producing.store(false);
  probe->ended.store(true);
  bool ended = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
  while (!ended && std::chrono::steady_clock::now() < deadline) {
    (void)MediaTransports::selectVideo(*e, steadyNowMs() * 10000);
    const auto status = statusOf(t, "media:test");
    ended = status && status->state == MediaTransportState::Ended;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_TRUE(ended);
  const auto held = MediaTransports::selectVideo(*e, steadyNowMs() * 10000);
  EXPECT_TRUE(held.has_value());  // still serving its last picture, never nothing
  EXPECT_TRUE(t.popAudio(steadyNowMs()).empty());
}

// Finding 4b/4c. snapshot() republishes what the decoder measured, and -1 (not
// 0) when it cannot say.
TEST(MediaTransports, SnapshotPublishesTheDecodersPositionAndDuration) {
  auto probe = std::make_shared<ProbeState>();
  MediaTransports t([probe] { return std::make_unique<ProbePrefetchDecoder>(probe); });
  ASSERT_EQ(t.apply({testDesired(true, false)}, 0).size(), 1u);
  bool published = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!published && std::chrono::steady_clock::now() < deadline) {
    const auto status = statusOf(t, "media:test");
    published = status && status->durationMs == 9000 && status->positionMs == 4200;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_TRUE(published);
}

TEST(MediaTransports, ADecoderThatCannotReportItsPositionPublishesMinusOne) {
  MediaTransports t([] { return std::make_unique<CountingDecoder>(); });
  auto opened = t.apply({testDesired(true, false)}, 0);
  ASSERT_EQ(opened.size(), 1u);
  if (opened.empty()) return;
  ASSERT_GT(pollUntilFrame(*opened.front().entry), 0);  // the worker has run
  const auto status = statusOf(t, "media:test");
  ASSERT_TRUE(status.has_value());
  if (status) {
    EXPECT_EQ(status->positionMs, -1);
    EXPECT_EQ(status->durationMs, -1);
  }
}

// Final review, CRITICAL 1. The frame-arrival window is now only a BACKSTOP
// for a decoder that cannot report EOS, and it is deliberately far longer than
// the FFmpeg resume ladder. A decoder that merely stops producing must NOT be
// called finished at the old 500 ms. This test is slow on purpose: the whole
// point of the constant is that it is long.
TEST(MediaTransports, ADecoderThatCannotSayItEndedIsOnlyJudgedByTheLongBackstop) {
  auto probe = std::make_shared<ProbeState>();
  MediaTransports t([probe] { return std::make_unique<ProbePrefetchDecoder>(probe); });
  auto opened = t.apply({testDesired(true, false)}, 0);
  ASSERT_EQ(opened.size(), 1u);
  if (opened.empty()) return;
  auto e = opened.front().entry;
  ASSERT_GT(pollUntilFrame(*e), 0);
  probe->producing.store(false);  // stopped, but the decoder never says "ended"

  const auto stateNow = [&] {
    const auto status = statusOf(t, "media:test");
    return status ? status->state : MediaTransportState::Cued;
  };
  // Well past the OLD 500 ms window and past the FFmpeg ladder's first rungs:
  // still rolling, because nothing has said the media ran out.
  const auto notYet = std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
  while (std::chrono::steady_clock::now() < notYet) {
    (void)MediaTransports::selectVideo(*e, steadyNowMs() * 10000);
    ASSERT_TRUE(stateNow() == MediaTransportState::Live)
        << "a stalled clip was called finished inside the resume ladder's window";
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  // The backstop still exists, so it eventually does end.
  bool ended = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (!ended && std::chrono::steady_clock::now() < deadline) {
    (void)MediaTransports::selectVideo(*e, steadyNowMs() * 10000);
    ended = stateNow() == MediaTransportState::Ended;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_TRUE(ended) << "the backstop is gone: a dead decoder never reads ended at all";
}

// Final review, CRITICAL 1(b). Ended is RECOVERABLE. A decoder that reported
// EOS and then hands back a picture (an FFmpeg resume off its ladder) brings
// the transport back to Live on its own, with no operator gesture - the only
// one available is Play, which is OpenLive and restarts the clip from 0.
TEST(MediaTransports, AnEndedClipComesBackToLiveWhenItsDecoderProducesAgain) {
  auto probe = std::make_shared<ProbeState>();
  MediaTransports t([probe] { return std::make_unique<ProbePrefetchDecoder>(probe); });
  auto opened = t.apply({testDesired(true, false)}, 0);
  ASSERT_EQ(opened.size(), 1u);
  if (opened.empty()) return;
  auto e = opened.front().entry;
  const auto rolledTo = pollUntilFrame(*e);
  ASSERT_GT(rolledTo, 0);
  probe->producing.store(false);
  probe->ended.store(true);

  const auto waitForState = [&](MediaTransportState want, int timeoutMs) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
      (void)MediaTransports::selectVideo(*e, steadyNowMs() * 10000);
      const auto status = statusOf(t, "media:test");
      if (status && status->state == want) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
  };
  ASSERT_TRUE(waitForState(MediaTransportState::Ended, 4000));
  probe->ended.store(false);
  probe->producing.store(true);
  EXPECT_TRUE(waitForState(MediaTransportState::Live, 4000))
      << "Ended is still terminal: nothing but an operator Play gets out of it";
  // The SAME decoder, carrying on from where it was - never a restart from 0.
  const auto after = MediaTransports::selectVideo(*e, steadyNowMs() * 10000);
  ASSERT_TRUE(after.has_value());
  if (after) EXPECT_GT(after->frameId, rolledTo);
}

// Final review, IMPORTANT 3. A source absent from both desired sets is kept
// for a short grace so ONE interleaved preview-only spine tick cannot destroy
// a warm decoder - and is released for real once the grace is up.
TEST(MediaTransports, AReleasedSourceSurvivesOneTickAndIsRetiredAfterTheGrace) {
  MediaTransports t([] { return std::make_unique<CountingDecoder>(); });
  const auto opened = t.apply({testDesired(false, true)}, 0);  // cued in Preview only
  ASSERT_EQ(opened.size(), 1u);
  if (opened.empty()) return;

  // The interleaved tick: on neither bus. No membership change, no retirement.
  EXPECT_TRUE(t.apply({}, 1'000'000).empty()) << "one absent tick retired the source";
  EXPECT_TRUE(statusOf(t, "media:test").has_value());

  // The Take lands behind it: the SAME entry resumes, no second decoder.
  const auto taken = t.apply({testDesired(true, false)}, 2'000'000);
  EXPECT_TRUE(taken.empty()) << "the re-claim churned bus membership";
  const auto live = statusOf(t, "media:test");
  ASSERT_TRUE(live.has_value());
  if (live) EXPECT_TRUE(live->state == MediaTransportState::Live);

  // Genuinely gone: absent past the grace, and it is retired.
  EXPECT_TRUE(t.apply({}, 2'100'000).empty());
  const auto retired = t.apply({}, 5'000'000'000);
  ASSERT_EQ(retired.size(), 1u);
  if (retired.size() == 1) EXPECT_FALSE(retired.front().added);
  EXPECT_FALSE(statusOf(t, "media:test").has_value());
}

// ...and the render tick's sweep retires it even when no further command ever
// arrives, which is the only path that runs with Engine off.
TEST(MediaTransports, TheRenderSweepRetiresASourceNoCommandEverMentionsAgain) {
  MediaTransports t([] { return std::make_unique<CountingDecoder>(); });
  ASSERT_EQ(t.apply({testDesired(true, false)}, 0).size(), 1u);
  EXPECT_TRUE(t.apply({}, 0).empty());  // grace opens
  EXPECT_TRUE(t.collectExpiredReleases(1'000'000).empty()) << "the sweep retired it inside the grace";
  const auto swept = t.collectExpiredReleases(5'000'000'000);
  ASSERT_EQ(swept.size(), 1u);
  if (swept.size() == 1) {
    EXPECT_FALSE(swept.front().added);
    EXPECT_EQ(swept.front().sourceId, "media:test");
  }
  EXPECT_FALSE(statusOf(t, "media:test").has_value());
}

// Fix-wave re-review (Important). The release grace deliberately KEEPS
// `Entry::desired` untouched - the re-claim transition is computed against
// exactly that row - but `snapshot()` publishes those same flags, so a clip
// that left Program kept reading `onProgram: true, state: "live"` for the whole
// 750 ms. The shell's MediaBinPlaybackProjection gates its selection rewrite on
// `OnProgram: true` and runs on every 250 ms poll, so one to three polls landed
// inside the grace and re-set SelectedMediaAssetPlaying after the Take had
// cleared it - stickily, because once the row goes the projection stops
// rewriting at all. Read-side only: the transition table must not change.
TEST(MediaTransports, ASourceInsideItsReleaseGraceIsPublishedOnNeitherBus) {
  std::atomic<int> created{0};
  MediaTransports t([&created] { ++created; return std::make_unique<CountingDecoder>(); });
  const auto added = t.apply({testDesired(true, false)}, 0);
  ASSERT_EQ(added.size(), 1u);
  ASSERT_GT(pollUntilFrame(*added.front().entry), 0);
  ASSERT_EQ(created.load(), 1);
  {
    const auto live = statusOf(t, "media:test");
    ASSERT_TRUE(live.has_value());
    if (live) EXPECT_TRUE(live->onProgram);
  }

  // The desired set drops it: the grace opens, nothing is retired.
  EXPECT_TRUE(t.apply({}, 1'000'000).empty());
  const auto graced = statusOf(t, "media:test");
  ASSERT_TRUE(graced.has_value()) << "the grace retired it instead of keeping it warm";
  if (graced) {
    EXPECT_FALSE(graced->onProgram) << "an off-air clip still published onProgram inside its grace";
    EXPECT_FALSE(graced->onPreview);
  }

  // ...and the entry itself is untouched, so the re-claim is still an ordinary
  // transition and the decoder is still the warm one.
  const auto reclaimed = t.apply({testDesired(true, false)}, 1'100'000);
  EXPECT_TRUE(reclaimed.empty()) << "the re-claim churned bus membership";
  const auto back = statusOf(t, "media:test");
  ASSERT_TRUE(back.has_value());
  if (back) {
    EXPECT_TRUE(back->onProgram);
    EXPECT_TRUE(back->state == MediaTransportState::Live);
  }
  EXPECT_EQ(created.load(), 1) << "reclaim must reuse the warm decoder";
}

// ---------------------------------------------------------------------------
// #1214. A NON-LOOPING CLIP PLAYS TO ITS LAST FRAME AND ITS LAST AUDIO WINDOW.
// The portable MediaClipDecoder (the macOS decoder's state machine) behind the
// REAL MediaTransports owner, fed by fake readers that are always ready - so
// the owner's prefetch runs as far ahead as its presentation queue allows,
// exactly as a real decoder that decodes faster than real time does.
//
// Fixture invariants: 30 video samples at 30 fps (1 s), sample i carries the
// colour byte i + 1, so the clip's last frame is 0x1E and "which frame is on
// air" is a fixture constant. 1 s of 48 kHz stereo audio in which every sample
// VALUE encodes its own media millisecond, value = (ms + 1) / 4096 (the
// MediaClipDecoderTest timecode), so the last media millisecond heard is read
// off the PCM, never off the code under test.
// ---------------------------------------------------------------------------
#include "modules/MediaClipDecoder.h"
#include <cmath>

namespace {
constexpr int64_t kEndFrame100ns = 333'333;
constexpr int kEndClipFrames = 30;
constexpr int kEndClipAudioMs = 1000;
class EndFakeVideoReader final : public IClipVideoReader {
 public:
  ClipReadStatus take(ClipVideoSample& out, std::string&) override {
    if (next_ >= kEndClipFrames) return ClipReadStatus::EndOfStream;
    out.width = 4; out.height = 2;
    out.bgra = std::make_shared<std::vector<uint8_t>>(4u * 2u * 4u, static_cast<uint8_t>(next_ + 1));
    out.pts100ns = next_ * kEndFrame100ns; out.duration100ns = kEndFrame100ns;
    ++next_;
    return ClipReadStatus::Ready;
  }
  int64_t duration100ns() const override { return kEndClipFrames * kEndFrame100ns; }
 private:
  int next_ = 0;
};
class EndFakeAudioReader final : public IClipAudioReader {
 public:
  explicit EndFakeAudioReader(int64_t start100ns) : frame_(start100ns * 48000 / 10'000'000) {}
  ClipReadStatus take(ClipAudioSample& out, std::string&) override {
    const int64_t total = int64_t{kEndClipAudioMs} * 48;
    if (frame_ >= total) return ClipReadStatus::EndOfStream;
    const int64_t count = (std::min)(int64_t{480}, total - frame_);
    out.pcm.resize(static_cast<size_t>(count) * 2u);
    for (int64_t i = 0; i < count; ++i) {
      const float value = static_cast<float>((frame_ + i) / 48 + 1) / 4096.f;
      out.pcm[static_cast<size_t>(i) * 2u] = value;
      out.pcm[static_cast<size_t>(i) * 2u + 1u] = value;
    }
    out.pts100ns = frame_ * 10'000'000 / 48000;
    frame_ += count;
    return ClipReadStatus::Ready;
  }
 private:
  int64_t frame_ = 0;
};
class EndFakeReaders final : public IClipReaderFactory {
 public:
  std::unique_ptr<IClipVideoReader> openVideo(const std::string&, std::function<void()>, std::string&) override {
    return std::make_unique<EndFakeVideoReader>();
  }
  std::unique_ptr<IClipAudioReader> openAudio(const std::string&, int64_t start100ns, std::function<void()>,
                                              std::string& error) override {
    error.clear();
    return std::make_unique<EndFakeAudioReader>(start100ns);
  }
  bool decodeStill(const std::string&, VideoFrame&, std::string&) override { return false; }
};
}  // namespace

namespace {
// THE CLIP-END TESTS RUN IN LOCKSTEP ON A VIRTUAL CLOCK, WITH THE PRODUCT'S
// AUDIO CONSUMER (audio-tail investigation, 2026-12-03). They used to call
// popAudio(steadyNowMs()) from the test thread every ~2 ms on the real clock:
// a consumer the product does NOT have. The production audio worker keeps a
// fixed 20 ms grid and, after a stall, runs the missed ticks back to back
// (bounded catch-up, up to 500 ms: rpc/JsonRpcServer.cpp audio pacer), and
// media demand is taken from that SCHEDULED time, not wall time
// (core/SourceAudioIngress.h, #968). So the product asks for every slot.
// The old wall-time consumer instead jumped over the slots a host pause
// covered, and MediaAudioDemandClock (correctly, for the slot it was asked
// for) dropped the windows queued for them: a ~60 ms pause of the test
// process landing on the clip's last 40 ms skipped exactly the windows these
// tests judge — "the clip's audio tail was cut" on a shared macOS runner, a
// failure the product's consumer cannot produce. Reproduced 30/100 (clip) and
// 10/30 (bed) by SIGSTOPping the test process for 60 ms at random intervals;
// 0/300 under 48-64 CPU spinners, which never pause a process.
//
// Here the worker reads the virtual clock; each step() advances it, presents
// video, runs every audio grid tick that is due (back to back, on its
// scheduled time, exactly like the production pacer), then waits until the
// decoder worker has completed one whole iteration that STARTED after the
// consumers ran. hold()/release() park the worker at its next clock read so a
// test can run catch-up ticks before the worker gets a turn. The real-time
// bounds are hang guards, not measurements.
struct LockstepTransport {
  std::atomic<int64_t> virtualMs{1'000'000};
  std::atomic<int> clockReads{0};  // one per decoder-worker iteration
  std::atomic<bool> holdWorker{false};
  std::atomic<int> parked{0};
  MediaTransports t;
  std::shared_ptr<MediaTransports::Entry> e;
  int lastColour = -1, lastHeardMs = -1;
  bool sawTransparent = false;
  int64_t demandMs = -1;            // the audio pacer's grid: first tick anchors it, then +20 ms
  std::vector<bool> heard = std::vector<bool>(16000, false);  // media ms heard, from the timecode
  std::vector<int> windowFirstMs;   // per popped window: first media ms heard, -1 = silent
  std::vector<int64_t> windowSlotMs; // per popped window: the grid tick it was popped on

  explicit LockstepTransport(MediaTransports::DecoderFactory factory) : t(std::move(factory)) {}
  ~LockstepTransport() { holdWorker.store(false); }
  bool open(const std::string& path, bool cued = false) {
    t.setWorkerClockForTesting([this] {
      clockReads.fetch_add(1);
      if (holdWorker.load()) {
        parked.fetch_add(1);
        while (holdWorker.load()) std::this_thread::yield();
      }
      return virtualMs.load();
    });
    auto desired = cued ? testDesired(false, true) : testDesired(true, false);
    desired.path = path;
    path_ = path;
    auto opened = t.apply({desired}, 0);
    if (opened.size() != 1u) return false;
    e = opened.front().entry;
    return true;
  }
  // The Take of a clip cued in Preview: the same entry goes Live in place.
  void takeToProgram() {
    auto desired = testDesired(true, true);
    desired.path = path_;
    (void)t.apply({desired}, 0);
  }
  std::string path_;
  int64_t nowMs() const { return virtualMs.load(); }
  std::optional<MediaTransportState> state() const {
    const auto status = statusOf(t, "media:test");
    return status ? std::optional<MediaTransportState>(status->state) : std::nullopt;
  }
  bool ended() const { const auto s = state(); return s && *s == MediaTransportState::Ended; }
  bool waitFor(const std::function<bool()>& done) {
    for (const auto deadline = steadyNowMs() + 20000; !done();) {
      if (steadyNowMs() > deadline) return false;
      std::this_thread::yield();
    }
    return true;
  }
  bool waitForClockReads(int count) { return waitFor([&] { return clockReads.load() >= count; }); }
  // selectVideo() also wakes the worker, which is what keeps the lockstep moving.
  void present(int64_t now) {
    if (const auto frame = MediaTransports::selectVideo(*e, now * 10000)) {
      if (frame->hasPixels()) {
        lastColour = (*frame->pixels)[0];
        sawTransparent = sawTransparent || (*frame->pixels)[3] == 0;
      }
    }
  }
  void popTick(int64_t scheduledMs) {
    for (const auto& window : t.popAudio(scheduledMs)) {
      int first = -1;
      for (size_t i = 0; i < window.pcm.size(); i += 2) {
        if (window.pcm[i] == 0.f) continue;
        const int ms = static_cast<int>(std::lround(window.pcm[i] * 4096.f)) - 1;
        if (first < 0) first = ms;
        lastHeardMs = (std::max)(lastHeardMs, ms);
        if (ms >= 0 && ms < static_cast<int>(heard.size())) heard[static_cast<size_t>(ms)] = true;
      }
      windowFirstMs.push_back(first);
      windowSlotMs.push_back(scheduledMs);
    }
  }
  // Every grid tick due at `now`, back to back, each on its scheduled time.
  void runAudioTicks(int64_t now) {
    if (demandMs < 0) { demandMs = now; popTick(demandMs); }
    while (demandMs + 20 <= now) { demandMs += 20; popTick(demandMs); }
  }
  // `ms` is the render cadence; the audio grid is independent of it.
  bool step(int64_t ms = 1) {
    const auto now = virtualMs.fetch_add(ms) + ms;
    present(now);
    runAudioTicks(now);
    // Any clock read counted after `reads` starts an iteration that began after
    // the consumers above; the read after THAT one proves it finished.
    const int reads = clockReads.load();
    if (!waitForClockReads(reads + 1)) return false;
    present(now);
    return waitForClockReads(reads + 2);
  }
  // Parks the decoder worker at its next clock read (nothing held, no lock).
  bool hold() {
    const int before = parked.load();
    holdWorker.store(true);
    present(nowMs());  // wake it so it reaches the clock read
    return waitFor([&] { return parked.load() > before; });
  }
  void release() { holdWorker.store(false); }
  // One whole worker iteration that STARTED after this call, with the clock
  // and the audio grid left where they are (step() without the time).
  bool settle() {
    const int reads = clockReads.load();
    present(nowMs());
    if (!waitForClockReads(reads + 1)) return false;
    present(nowMs());
    return waitForClockReads(reads + 2);
  }
  // Advance the clock, present and run the audio grid WITHOUT waiting for the
  // decoder worker (which may be parked or blocked).
  void tickWithoutWorker(int64_t ms = 1) {
    const auto now = virtualMs.fetch_add(ms) + ms;
    present(now);
    runAudioTicks(now);
  }
  size_t queuedAudio() {
    std::lock_guard<std::mutex> lock(e->mutex);
    return e->audio.size();
  }
  int firstHeardMs() const {
    for (size_t ms = 0; ms < heard.size(); ++ms) if (heard[ms]) return static_cast<int>(ms);
    return -1;
  }
  // Every media ms in [from, to] heard? Returns the first one missing, or -1.
  int firstGap(int from, int to) const {
    for (int ms = from; ms <= to; ++ms) if (!heard[static_cast<size_t>(ms)]) return ms;
    return -1;
  }
};
}  // namespace

TEST(MediaTransports, ANonLoopingClipEndsOnItsLastFrameWithItsWholeAudio) {
  LockstepTransport rig([] { return std::make_unique<MediaClipDecoder>(std::make_shared<EndFakeReaders>()); });
  ASSERT_TRUE(rig.open("/fixture/end.mp4"));

  // Render + audio consumers once per virtual millisecond, until the clip has
  // been Ended for a while (an ended clip holds).
  int colourWhenEnded = -1;
  int64_t endedAtMs = -1;
  const auto start = rig.nowMs();
  while (rig.nowMs() - start < 4000) {
    ASSERT_TRUE(rig.step()) << "the decoder worker stopped running";
    if (endedAtMs < 0 && rig.ended()) {
      endedAtMs = rig.nowMs();
      colourWhenEnded = rig.lastColour;
    }
    if (endedAtMs >= 0 && rig.nowMs() - endedAtMs > 300) break;
  }
  const int lastColour = rig.lastColour, lastHeardMs = rig.lastHeardMs;
  std::fprintf(stderr, "[clip-end] on air when Ended: 0x%02X, held after: 0x%02X (last = 0x%02X); "
               "last audio ms heard %d of %d\n", colourWhenEnded, lastColour, kEndClipFrames, lastHeardMs,
               kEndClipAudioMs);
  ASSERT_GE(endedAtMs, 0) << "the clip never reached Ended";
  EXPECT_EQ(lastColour, kEndClipFrames) << "the clip froze short of its last frame";
  EXPECT_EQ(colourWhenEnded, kEndClipFrames) << "Ended was entered before the last frame went on air";
  // Within one 20 ms window of the end of the media.
  EXPECT_GE(lastHeardMs, kEndClipAudioMs - 1 - 20) << "the clip's audio tail was cut";
}

// A CLIP WHOSE AUDIO DECODE IS MOMENTARILY BEHIND AT ITS TAIL IS NOT ENDED
// EARLY, AND ITS LAST WINDOW IS HEARD. (What the reader could not decode in
// time is an underrun, as anywhere in a clip; this pins only that the stall
// does not END the clip.) The owner ended a clip on "the decoder's video is at EOS, every
// frame is on air, and an audio poll came back EMPTY with nothing queued". An
// empty poll is not the end of the audio: a real reader decodes on its own
// queue (AvfClipAudioReader hands back one buffer and decodes the next
// asynchronously) and says Pending while it is behind, which on a loaded
// machine is ordinary. Mid-clip that is a brief underrun the clip recovers
// from; in the last few hundred milliseconds it ENDED the clip and silenced
// everything the reader had not yet decoded. Fixture invariants: the video is
// the 1 s, 30-frame clip above; the audio runs 1200 ms (inside the owner's
// 500 ms post-EOS drain cap, so a healthy owner waits for it) with the same
// (ms + 1) / 4096 timecode, and its reader says Pending while `pending` is set.
namespace {
constexpr int kLongTailAudioMs = 1200;
struct AudioDecodeGate {
  std::atomic<bool> pending{false};
  // `block`: the next take() parks INSIDE the reader (so inside the worker's
  // audio poll, outside every lock) and sets `blocked` until `block` clears.
  std::atomic<bool> block{false}, blocked{false};
};
class PendableAudioReader final : public IClipAudioReader {
 public:
  PendableAudioReader(int64_t start100ns, std::shared_ptr<AudioDecodeGate> gate, int64_t totalMs = kLongTailAudioMs)
      : frame_(start100ns * 48000 / 10'000'000), gate_(std::move(gate)), totalMs_(totalMs) {}
  ClipReadStatus take(ClipAudioSample& out, std::string&) override {
    if (gate_->block.load()) {
      gate_->blocked.store(true);
      while (gate_->block.load()) std::this_thread::yield();
    }
    if (gate_->pending.load()) return ClipReadStatus::Pending;
    const int64_t total = totalMs_ * 48;
    if (frame_ >= total) return ClipReadStatus::EndOfStream;
    const int64_t count = (std::min)(int64_t{480}, total - frame_);
    out.pcm.resize(static_cast<size_t>(count) * 2u);
    for (int64_t i = 0; i < count; ++i) {
      const float value = static_cast<float>((frame_ + i) / 48 + 1) / 4096.f;
      out.pcm[static_cast<size_t>(i) * 2u] = value;
      out.pcm[static_cast<size_t>(i) * 2u + 1u] = value;
    }
    out.pts100ns = frame_ * 10'000'000 / 48000;
    frame_ += count;
    return ClipReadStatus::Ready;
  }
 private:
  int64_t frame_ = 0;
  std::shared_ptr<AudioDecodeGate> gate_;
  int64_t totalMs_;
};
class PendableAudioReaders final : public IClipReaderFactory {
 public:
  explicit PendableAudioReaders(std::shared_ptr<AudioDecodeGate> gate, int64_t totalMs = kLongTailAudioMs)
      : gate_(std::move(gate)), totalMs_(totalMs) {}
  std::unique_ptr<IClipVideoReader> openVideo(const std::string&, std::function<void()>, std::string&) override {
    return std::make_unique<EndFakeVideoReader>();
  }
  std::unique_ptr<IClipAudioReader> openAudio(const std::string&, int64_t start100ns, std::function<void()>,
                                              std::string& error) override {
    error.clear();
    return std::make_unique<PendableAudioReader>(start100ns, gate_, totalMs_);
  }
  bool decodeStill(const std::string&, VideoFrame&, std::string&) override { return false; }
 private:
  std::shared_ptr<AudioDecodeGate> gate_;
  int64_t totalMs_;
};
}  // namespace

// #1404: A COLD CUT OF A NEW SOURCE STARTS ON THE AUDIO GRID TOO. #1322 starts a clip's first roll on the
// next audio slot not yet taken, so that slot is media sample 0. That needs the entry's demand clock. In
// the app the audio pacer is already ticking on its 20 ms grid when the operator cuts; a source it had
// never seen got a clock only from its next tick after the cut, while the decoder worker starts the
// instant apply() admits the entry. The worker usually rolled first, found no grid, started the clip
// clock at the cut instant (off the grid), and 0-19 ms of the clip's first audio were never heard (28 ms
// here: 8 ms of phase plus a window decoded for target 0 that the tick then discarded). Here the pacer
// is running, the cut lands 12 ms after a tick, the worker is made to roll before the next tick, and
// the reader is ready at once, so nothing but the grid can lose a sample.
TEST(MediaTransports, AColdCutOfANewSourceIsHeardFromItsFirstSampleWhenTheDecoderRollsBeforeThePacer) {
  const auto gate = std::make_shared<AudioDecodeGate>();
  LockstepTransport rig([gate] { return std::make_unique<MediaClipDecoder>(std::make_shared<PendableAudioReaders>(gate)); });
  // The pacer is already ticking (no clip yet): two ticks on its grid, then the cut 12 ms after the last.
  rig.runAudioTicks(rig.nowMs());
  rig.virtualMs.fetch_add(20);
  rig.runAudioTicks(rig.nowMs());
  rig.virtualMs.fetch_add(12);
  ASSERT_TRUE(rig.open("/fixture/cold-new.mp4"));
  // The worker completes an iteration (two clock reads) before the next tick: it rolls before the pacer.
  ASSERT_TRUE(rig.waitForClockReads(2)) << "the decoder worker never ran";
  const auto cutAt = rig.nowMs();
  while (rig.lastHeardMs < 300 && rig.nowMs() - cutAt < 1500) ASSERT_TRUE(rig.step());
  const int firstHeard = rig.firstHeardMs();
  std::fprintf(stderr, "[cold-cut-new-source] first media ms heard %d\n", firstHeard);
  ASSERT_GE(firstHeard, 0) << "the clip was never heard";
  EXPECT_EQ(firstHeard, 0) << "the first " << firstHeard << " ms of a cold-cut clip's audio were lost";
  EXPECT_EQ(rig.firstGap(0, 300), -1) << "a gap in the clip's first 300 ms";
}

// Lossless cold cut (owner ruling 2026-12-11): the core holds the previous shot until the incoming clip's
// first picture AND first audio are ready, so the transport must say when a cued source's first audio is.
TEST(MediaTransports, ACuedClipReportsItsFirstAudioReadyOnlyAfterItsReaderDelivers) {
  const auto gate = std::make_shared<AudioDecodeGate>();
  LockstepTransport rig([gate] { return std::make_unique<MediaClipDecoder>(std::make_shared<PendableAudioReaders>(gate)); });
  gate->pending = true;
  ASSERT_TRUE(rig.open("/fixture/x.mp4", /*cued=*/true));
  for (int i = 0; i < 50; ++i) ASSERT_TRUE(rig.step()) << "the decoder worker stopped running";
  EXPECT_FALSE(rig.t.firstAudioReady("media:test")) << "ready before the reader delivered anything";
  EXPECT_TRUE(rig.t.firstAudioReady("media:unknown")) << "an unknown source has nothing to wait for";
  gate->pending = false;
  bool ready = false;
  for (int i = 0; i < 200 && !ready; ++i) {
    ASSERT_TRUE(rig.step()) << "the decoder worker stopped running";
    ready = rig.t.firstAudioReady("media:test");
  }
  EXPECT_TRUE(ready) << "never ready after the reader delivered";
}

// A decoder that cannot report audio readiness (no IMediaVideoPrefetch, e.g. the Mac adapter) must never be
// waited on: it is audio-ready, so a cold cut is no later than the picture-only rule.
TEST(MediaTransports, ACuedSourceWhoseDecoderCannotReportAudioReadinessIsAudioReady) {
  auto gate = std::make_shared<DecodeGate>();
  MediaTransports t([gate] { return std::make_unique<TestDecoder>(gate); });
  auto desired = testDesired(false, true);
  desired.path = "/fixture/x.mp4";
  ASSERT_EQ(t.apply({desired}, 0).size(), 1u);
  bool ready = false;
  for (int i = 0; i < 400 && !ready; ++i) {
    ready = t.firstAudioReady("media:test");
    if (!ready) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_TRUE(ready);
}

// Lossless cold cut Task 7 (round 2): a Take leaves out of its hold any source already ready at the
// press, so the transport must say whether a source already holds a picture. False for an unknown id
// (unlike firstAudioReady): a source with no transport has no picture to cut to.
TEST(MediaTransports, FirstPictureReadyOnlyOnceTheSourceHoldsAPicture) {
  auto gate = std::make_shared<DecodeGate>();
  MediaTransports t([gate] { return std::make_unique<TestDecoder>(gate); });
  auto desired = testDesired(false, true);
  desired.assetId = "blocked";  // the decoder blocks in its first poll until the gate opens
  desired.path = "/fixture/x.mp4";
  auto ch = t.apply({desired}, 0);
  ASSERT_EQ(ch.size(), 1u);
  if (ch.empty()) return;
  auto e = ch.front().entry;
  for (int i = 0; i < 400 && gate->blocked.load() == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  ASSERT_GT(gate->blocked.load(), 0) << "fixture: the decoder never polled";
  EXPECT_FALSE(t.firstPictureReady("media:test")) << "ready before the decoder produced a picture";
  EXPECT_FALSE(t.firstPictureReady("media:unknown")) << "an unknown source has no picture";
  {
    std::lock_guard<std::mutex> lock(gate->mutex);
    gate->released = true;
  }
  gate->changed.notify_all();
  bool ready = false;
  for (int i = 0; i < 400 && !ready; ++i) {
    (void)MediaTransports::selectVideo(*e, steadyNowMs() * 10000);  // a bus showing it, as a render tick does
    ready = t.firstPictureReady("media:test");
    if (!ready) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_TRUE(ready) << "never ready after the decoder produced a picture";
}

// Round 3: a poster only PREPARED (queued) does not count. The Cued->Live resume drops the queue and keeps
// only the selected picture, so a queued-only poster would leave the cut with no picture. It counts once a
// bus has selected it (the render tick's selectVideo).
TEST(MediaTransports, FirstPictureReadyCountsOnlyASelectedPicture) {
  auto gate = std::make_shared<DecodeGate>();
  MediaTransports t([gate] { return std::make_unique<TestDecoder>(gate); });
  auto ch = t.apply({testDesired(false, true)}, 0);
  ASSERT_EQ(ch.size(), 1u);
  if (ch.empty()) return;
  auto e = ch.front().entry;
  bool queued = false;
  for (int i = 0; i < 400 && !queued; ++i) {
    for (const auto& row : t.snapshot()) if (row.sourceId == "media:test" && row.videoQueued > 0) queued = true;
    if (!queued) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ASSERT_TRUE(queued) << "fixture: the decoder never prepared a poster";
  EXPECT_FALSE(t.firstPictureReady("media:test")) << "a poster only in the queue counted as ready";
  ASSERT_TRUE(MediaTransports::selectVideo(*e, steadyNowMs() * 10000).has_value());
  EXPECT_TRUE(t.firstPictureReady("media:test")) << "the selected poster did not count";
}

// A clip opened live is never primed; it is rolling, so it is not waiting for anything.
TEST(MediaTransports, ALiveOpenedClipIsAudioReadyWithoutBeingPrimed) {
  const auto gate = std::make_shared<AudioDecodeGate>();
  gate->pending = true;  // even with its reader pending
  LockstepTransport rig([gate] { return std::make_unique<MediaClipDecoder>(std::make_shared<PendableAudioReaders>(gate)); });
  ASSERT_TRUE(rig.open("/fixture/x.mp4", /*cued=*/false));
  bool ready = false;
  for (int i = 0; i < 200 && !ready; ++i) {
    ASSERT_TRUE(rig.step()) << "the decoder worker stopped running";
    ready = rig.t.firstAudioReady("media:test");
  }
  EXPECT_TRUE(ready);
}

TEST(MediaTransports, AClipWhoseAudioDecodeFallsBehindAtItsTailIsNotEndedEarlyAndItsLastWindowIsHeard) {
  const auto gate = std::make_shared<AudioDecodeGate>();
  LockstepTransport rig([gate] { return std::make_unique<MediaClipDecoder>(std::make_shared<PendableAudioReaders>(gate)); });
  ASSERT_TRUE(rig.open("/fixture/long-tail.mp4"));

  // Play until the last frame is on air: the video reader is at EOS and the
  // presentation queue is empty, so only the audio half keeps the clip Live.
  const auto start = rig.nowMs();
  while (rig.lastColour != kEndClipFrames && rig.nowMs() - start < 3000) {
    ASSERT_TRUE(rig.step()) << "the decoder worker stopped running";
  }
  ASSERT_EQ(rig.lastColour, kEndClipFrames) << "fixture: the last frame never went on air";
  ASSERT_FALSE(rig.ended()) << "fixture: the clip ended before its audio tail was reached";
  ASSERT_LT(rig.lastHeardMs, kLongTailAudioMs - 100) << "fixture: the audio tail was already heard";

  // The audio reader falls behind for 60 ms: the consumer drains the queue and
  // the worker's polls come back empty. Mid-clip this is an underrun.
  gate->pending.store(true);
  for (int i = 0; i < 60; ++i) ASSERT_TRUE(rig.step()) << "the decoder worker stopped running";
  const bool endedDuringTheStall = rig.ended();
  gate->pending.store(false);

  while (!rig.ended() && rig.nowMs() - start < 4000) ASSERT_TRUE(rig.step()) << "the decoder worker stopped running";
  std::fprintf(stderr, "[clip-tail-stall] ended during the decode stall: %s; last audio ms heard %d of %d\n",
               endedDuringTheStall ? "yes" : "no", rig.lastHeardMs, kLongTailAudioMs);
  EXPECT_FALSE(endedDuringTheStall) << "an empty audio poll ended the clip while its reader still had audio";
  ASSERT_TRUE(rig.ended()) << "the clip never reached Ended after its audio ran out";
  EXPECT_GE(rig.lastHeardMs, kLongTailAudioMs - 1 - 20) << "the clip's audio tail was cut";
}

// A STALL THAT COSTS THE AUDIO WORKER CATCH-UP TICKS LOSES NO CLIP AUDIO.
// After a stall the production pacer runs the missed 20 ms ticks back to back,
// each on its scheduled time. A host pause stops the decoder worker too, so
// those ticks can run before it gets a turn: every window they ask for must
// already be queued, or it becomes silence and the window arriving later is
// discarded as expired. Modelled exactly: the worker is parked, the clock
// jumps 60 ms, three ticks run, then the worker is released. Fixture: the
// 1 s video / 1.2 s timecoded-audio clip above, never pending.
TEST(MediaTransports, AStallThatCostsTheAudioWorkerCatchUpTicksLosesNoClipAudio) {
  const auto gate = std::make_shared<AudioDecodeGate>();
  LockstepTransport rig([gate] { return std::make_unique<MediaClipDecoder>(std::make_shared<PendableAudioReaders>(gate)); });
  ASSERT_TRUE(rig.open("/fixture/stall.mp4"));
  const auto start = rig.nowMs();
  while (rig.nowMs() - start < 400) ASSERT_TRUE(rig.step()) << "the decoder worker stopped running";
  ASSERT_GT(rig.lastHeardMs, 200) << "fixture: the clip is not playing audibly";

  ASSERT_TRUE(rig.hold()) << "fixture: the worker never parked";
  const size_t before = rig.windowFirstMs.size();
  rig.virtualMs.fetch_add(60);
  rig.runAudioTicks(rig.nowMs());  // three catch-up ticks, back to back, worker still parked
  const std::vector<int> catchUp(rig.windowFirstMs.begin() + static_cast<std::ptrdiff_t>(before), rig.windowFirstMs.end());
  rig.release();
  while (!rig.ended() && rig.nowMs() - start < 4000) ASSERT_TRUE(rig.step()) << "the decoder worker stopped running";

  std::string ticks;
  for (const auto first : catchUp) ticks += std::to_string(first) + " ";
  // From the first window heard: what a cold open does before its first
  // window is not this test's question.
  const int firstHeard = rig.firstHeardMs();
  const int gap = rig.firstGap((std::max)(firstHeard, 0), kLongTailAudioMs - 1);
  std::fprintf(stderr, "[catch-up] tick windows (first media ms, -1 = silent): %s; heard from %d, first unheard ms %d; "
               "last heard %d\n", ticks.c_str(), firstHeard, gap, rig.lastHeardMs);
  ASSERT_GE(firstHeard, 0);
  ASSERT_LT(firstHeard, 100) << "fixture: the clip's audio started late";
  ASSERT_EQ(catchUp.size(), 3u) << "fixture: a 60 ms stall is three grid ticks";
  for (const auto first : catchUp) EXPECT_GE(first, 0) << "a catch-up tick found no window queued and played silence";
  EXPECT_EQ(gap, -1) << "media ms " << gap << " was never heard: the stall cost the clip audio";
  EXPECT_GE(rig.lastHeardMs, kLongTailAudioMs - 1 - 20) << "the clip's audio tail was cut";
}

// THE POST-EOS DRAIN CAP COUNTS PLAYING TIME ONLY. Pause is a clock state: a
// clip paused after its video ended but before its audio finished must, on
// resume, play the rest of its audio, however long the pause. Fixture: the
// same 1 s video / 1.2 s audio clip, paused 600 ms (> kEndedAudioDrainCapMs).
TEST(MediaTransports, AClipPausedBetweenItsVideoEndAndItsAudioEndPlaysItsAudioTailOnResume) {
  const auto gate = std::make_shared<AudioDecodeGate>();
  LockstepTransport rig([gate] { return std::make_unique<MediaClipDecoder>(std::make_shared<PendableAudioReaders>(gate)); });
  ASSERT_TRUE(rig.open("/fixture/pause-tail.mp4"));
  const auto start = rig.nowMs();
  while (rig.lastColour != kEndClipFrames && rig.nowMs() - start < 3000) ASSERT_TRUE(rig.step());
  ASSERT_EQ(rig.lastColour, kEndClipFrames) << "fixture: the last frame never went on air";
  ASSERT_FALSE(rig.ended()) << "fixture: the clip ended before its audio tail";
  ASSERT_LT(rig.lastHeardMs, kLongTailAudioMs - 100) << "fixture: the audio tail was already heard";

  std::string reason;
  ASSERT_TRUE(rig.t.operatorAction("test", MediaOperatorAction::Pause, reason)) << reason;
  for (int i = 0; i < 600; ++i) ASSERT_TRUE(rig.step());
  ASSERT_FALSE(rig.ended()) << "a paused clip ended";
  ASSERT_TRUE(rig.t.operatorAction("test", MediaOperatorAction::Play, reason)) << reason;
  while (!rig.ended() && rig.nowMs() - start < 5000) ASSERT_TRUE(rig.step());
  // Pause is a clock state, and the windows prepared ahead (dropped by the
  // Pause) must be inside the decoder's replay history: nothing goes missing.
  // This checks GAPS only, not repeats: a resume can replay ~20-40 ms already
  // heard (phase-dependent, pre-existing), which `heard` cannot see.
  const int firstHeard = rig.firstHeardMs();
  const int gap = rig.firstGap((std::max)(firstHeard, 0), (std::min)(rig.lastHeardMs, kLongTailAudioMs - 1));
  std::fprintf(stderr, "[pause-tail] heard from %d, first unheard ms %d, last audio ms heard %d of %d\n", firstHeard,
               gap, rig.lastHeardMs, kLongTailAudioMs);
  ASSERT_TRUE(rig.ended()) << "the clip never reached Ended after its audio ran out";
  EXPECT_GE(rig.lastHeardMs, kLongTailAudioMs - 1 - 20) << "the time spent paused counted against the drain cap";
  EXPECT_EQ(gap, -1) << "media ms " << gap << " was skipped across the pause";
}

// #1323. AUDIO THAT OUTLASTS THE PICTURE PLAYS TO ITS END. A music tail or a
// VO over a held end card runs past the last video frame. The owner used to
// give the audio a fixed 500 ms after the video reader's EOS and then end the
// clip, cutting a longer tail although the decoder said its audio had not
// ended and was still delivering windows. Fixture: the 1 s, 30-frame video
// above with timecoded audio running `tailMs` past it. The 7 s case also
// outlasts kEndedBackstopNoNewFrameMs (6 s with no new picture).
namespace {
void expectAudioTailPlaysToItsEnd(int64_t tailMs) {
  const int64_t audioMs = kEndClipAudioMs + tailMs;
  const auto gate = std::make_shared<AudioDecodeGate>();
  LockstepTransport rig([gate, audioMs] {
    return std::make_unique<MediaClipDecoder>(std::make_shared<PendableAudioReaders>(gate, audioMs));
  });
  ASSERT_TRUE(rig.open("/fixture/audio-outlasts-video.mp4"));
  const auto start = rig.nowMs();
  int64_t lastFrameOnAirMs = -1;
  while (!rig.ended() && rig.nowMs() - start < audioMs + 3000) {
    ASSERT_TRUE(rig.step()) << "the decoder worker stopped running";
    if (lastFrameOnAirMs < 0 && rig.lastColour == kEndClipFrames) lastFrameOnAirMs = rig.nowMs();
  }
  const int firstHeard = rig.firstHeardMs();
  const int gap = rig.firstGap((std::max)(firstHeard, 0), static_cast<int>(audioMs) - 1);
  std::fprintf(stderr, "[audio-outlasts-video] tail %lld ms: last frame on air at +%lld ms, ended at +%lld ms, "
               "last audio ms heard %d of %lld, first unheard ms %d\n", static_cast<long long>(tailMs),
               static_cast<long long>(lastFrameOnAirMs - start), static_cast<long long>(rig.nowMs() - start),
               rig.lastHeardMs, static_cast<long long>(audioMs), gap);
  ASSERT_GE(lastFrameOnAirMs, 0) << "fixture: the last frame never went on air";
  ASSERT_TRUE(rig.ended()) << "the clip never reached Ended after its audio ran out";
  EXPECT_EQ(rig.lastColour, kEndClipFrames) << "the held end card is not the last frame";
  EXPECT_GE(rig.lastHeardMs, audioMs - 1 - 20) << "the audio that outlasts the picture was cut";
  EXPECT_EQ(gap, -1) << "media ms " << gap << " was never heard";
}
}  // namespace

TEST(MediaTransports, AClipWhoseAudioOutlastsItsVideoByTwoSecondsPlaysItsWholeAudio) {
  expectAudioTailPlaysToItsEnd(2000);
}

TEST(MediaTransports, AClipWhoseAudioOutlastsItsVideoPastTheNoNewFrameBackstopPlaysItsWholeAudio) {
  expectAudioTailPlaysToItsEnd(7000);
}

// #1323, the bound that stays. A reader that stops producing after the video
// ends and NEVER reports its end (Pending forever) must still end the clip:
// the drain cap measures from the last window it delivered.
TEST(MediaTransports, AnAudioReaderThatStallsForeverAfterTheVideoEndsStillEndsTheClip) {
  const auto gate = std::make_shared<AudioDecodeGate>();
  LockstepTransport rig([gate] {
    return std::make_unique<MediaClipDecoder>(std::make_shared<PendableAudioReaders>(gate, kEndClipAudioMs + 3000));
  });
  ASSERT_TRUE(rig.open("/fixture/stalls-forever.mp4"));
  const auto start = rig.nowMs();
  while (rig.lastColour != kEndClipFrames && rig.nowMs() - start < 3000) ASSERT_TRUE(rig.step());
  ASSERT_EQ(rig.lastColour, kEndClipFrames) << "fixture: the last frame never went on air";
  // Let the tail play for a while (past the old fixed cap), then stall for good.
  while (rig.nowMs() - start < 2000) ASSERT_TRUE(rig.step());
  ASSERT_FALSE(rig.ended()) << "fixture: the clip ended while its audio was still being delivered";
  gate->pending.store(true);
  const auto stalledAt = rig.nowMs();
  while (!rig.ended() && rig.nowMs() - stalledAt < 3000) ASSERT_TRUE(rig.step());
  std::fprintf(stderr, "[audio-stalls-forever] ended %lld ms after the reader stalled\n",
               static_cast<long long>(rig.nowMs() - stalledAt));
  ASSERT_TRUE(rig.ended()) << "a reader that never reports its end kept the clip Live";
  EXPECT_LE(rig.nowMs() - stalledAt, 1000) << "the drain cap no longer bounds a silent reader";
}

// #1322. THE START OF A CLIP'S AUDIO IS NOT LOST. A real audio reader takes
// time to open (a Media Foundation open is 95-250 ms; AVFoundation decodes
// asynchronously), and the transport used to open it only once the clip went
// Live: slots before the first window were skipped and the decoder then cut
// audio at the clock position, so a sting or a VO lost its first transient.
// Fixture: the 1 s video / 1.2 s timecoded audio clip; each audio reader says
// Pending for its first 60 virtual ms after it is opened.
namespace {
class SlowOpenAudioReader final : public IClipAudioReader {
 public:
  SlowOpenAudioReader(std::unique_ptr<IClipAudioReader> inner, std::function<int64_t()> clock, int64_t openMs)
      : inner_(std::move(inner)), clock_(std::move(clock)), readyAtMs_(clock_() + openMs) {}
  ClipReadStatus take(ClipAudioSample& out, std::string& error) override {
    if (clock_() < readyAtMs_) return ClipReadStatus::Pending;
    return inner_->take(out, error);
  }
 private:
  std::unique_ptr<IClipAudioReader> inner_;
  std::function<int64_t()> clock_;
  int64_t readyAtMs_;
};
class SlowOpenAudioReaders final : public IClipReaderFactory {
 public:
  SlowOpenAudioReaders(std::shared_ptr<AudioDecodeGate> gate, std::function<int64_t()> clock)
      : gate_(std::move(gate)), clock_(std::move(clock)) {}
  std::unique_ptr<IClipVideoReader> openVideo(const std::string&, std::function<void()>, std::string&) override {
    return std::make_unique<EndFakeVideoReader>();
  }
  std::unique_ptr<IClipAudioReader> openAudio(const std::string&, int64_t start100ns, std::function<void()>,
                                              std::string& error) override {
    error.clear();
    opened += 1;
    return std::make_unique<SlowOpenAudioReader>(std::make_unique<PendableAudioReader>(start100ns, gate_), clock_,
                                                 kSlowAudioOpenMs);
  }
  bool decodeStill(const std::string&, VideoFrame&, std::string&) override { return false; }
  static constexpr int64_t kSlowAudioOpenMs = 60;
  std::atomic<int> opened{0};
 private:
  std::shared_ptr<AudioDecodeGate> gate_;
  std::function<int64_t()> clock_;
};
int heardWindowsSoFar(const LockstepTransport& rig) {
  int count = 0;
  for (const auto first : rig.windowFirstMs) count += first >= 0 ? 1 : 0;
  return count;
}
}  // namespace

TEST(MediaTransports, AClipCuedInPreviewIsHeardFromItsFirstAudioSampleOnTheTake) {
  const auto gate = std::make_shared<AudioDecodeGate>();
  LockstepTransport* rigPtr = nullptr;
  std::shared_ptr<SlowOpenAudioReaders> readers;
  LockstepTransport rig([&] {
    readers = std::make_shared<SlowOpenAudioReaders>(gate, [&rigPtr] { return rigPtr->nowMs(); });
    return std::make_unique<MediaClipDecoder>(readers);
  });
  rigPtr = &rig;
  ASSERT_TRUE(rig.open("/fixture/sting.mp4", /*cued=*/true));
  // Cued for 300 ms (with the audio grid running): it must stay silent.
  for (int i = 0; i < 300; ++i) ASSERT_TRUE(rig.step()) << "the decoder worker stopped running";
  ASSERT_EQ(rig.state(), MediaTransportState::Cued) << "fixture: the clip is not cued";
  EXPECT_EQ(heardWindowsSoFar(rig), 0) << "a cued clip was heard";
  // Take it at several phases of the 20 ms audio grid.
  for (int i = 0; i < 7; ++i) ASSERT_TRUE(rig.step());
  rig.takeToProgram();
  const auto takenAt = rig.nowMs();
  while (rig.lastHeardMs < 300 && rig.nowMs() - takenAt < 1500) ASSERT_TRUE(rig.step());
  const int firstHeard = rig.firstHeardMs();
  std::fprintf(stderr, "[cue-take-start] first media ms heard %d (reader opens in %lld ms; readers opened %d)\n",
               firstHeard, static_cast<long long>(SlowOpenAudioReaders::kSlowAudioOpenMs), readers->opened.load());
  ASSERT_GE(firstHeard, 0) << "the clip was never heard after the Take";
  EXPECT_EQ(firstHeard, 0) << "the first " << firstHeard << " ms of the clip's audio were lost on the Take";
  EXPECT_EQ(rig.firstGap(0, 300), -1) << "a gap in the clip's first 300 ms";
}

// #1322, a cold cut: a clip never cued goes straight to Program. Its reader can
// only open now, so the open time is lost, and is STATED here; the clock still
// starts on the audio grid, so nothing beyond the open is lost.
TEST(MediaTransports, AColdCutLosesOnlyTheAudioReadersOpenTime) {
  const auto gate = std::make_shared<AudioDecodeGate>();
  LockstepTransport* rigPtr = nullptr;
  LockstepTransport rig([&] {
    return std::make_unique<MediaClipDecoder>(
        std::make_shared<SlowOpenAudioReaders>(gate, [&rigPtr] { return rigPtr->nowMs(); }));
  });
  rigPtr = &rig;
  // The pacer is already ticking when the operator cuts, as in the app (#1404): without it the first roll
  // raced the first tick for the grid and this test failed on CI (81 ms heard, main 2026-12-11).
  rig.runAudioTicks(rig.nowMs());
  for (int i = 0; i < 13; ++i) rig.virtualMs.fetch_add(1);
  ASSERT_TRUE(rig.open("/fixture/cold.mp4"));
  const auto start = rig.nowMs();
  while (rig.lastHeardMs < 300 && rig.nowMs() - start < 1500) ASSERT_TRUE(rig.step());
  const int firstHeard = rig.firstHeardMs();
  std::fprintf(stderr, "[cold-cut-start] first media ms heard %d with a %lld ms reader open\n", firstHeard,
               static_cast<long long>(SlowOpenAudioReaders::kSlowAudioOpenMs));
  ASSERT_GE(firstHeard, 0) << "the clip was never heard";
  EXPECT_LE(firstHeard, SlowOpenAudioReaders::kSlowAudioOpenMs + 20)
      << "a cold cut lost more than the reader's open time and one grid window";
  EXPECT_EQ(rig.firstGap(firstHeard, 300), -1) << "a gap after the first window heard";
}

namespace {
// The fixture video's frame on air at a clip elapsed time (colour = index + 1).
int endClipColourAt(int64_t elapsedMs) {
  return static_cast<int>((std::min)(int64_t{kEndClipFrames}, elapsedMs * 10000 / kEndFrame100ns + 1));
}
// A/V LOCK, judged from what actually left: the latest non-silent window
// popped at index >= fromIndex says which media ms the clip clock gave its
// grid tick, so the picture on air now must be the frame due at
//   that ms + (now - that tick).
// "" when aligned (or past the last frame, or no window yet), else a reason.
std::string avMismatch(const LockstepTransport& rig, size_t fromIndex) {
  for (size_t i = rig.windowFirstMs.size(); i > fromIndex; --i) {
    const int first = rig.windowFirstMs[i - 1];
    if (first < 0) continue;
    const int64_t elapsed = first + (rig.nowMs() - rig.windowSlotMs[i - 1]);
    if (elapsed * 10000 >= int64_t{kEndClipFrames - 1} * kEndFrame100ns) return "";
    const int expected = endClipColourAt(elapsed);
    if (rig.lastColour == expected) return "";
    return "at clip ms " + std::to_string(elapsed) + " frame " + std::to_string(rig.lastColour) +
           " was on air, the audio clock says frame " + std::to_string(expected);
  }
  return "";
}
}  // namespace

// A RESUME CONTINUES THE AUDIO EXACTLY WHERE THE LAST HEARD WINDOW ENDED, AT
// EVERY PHASE (main-red 2026-12-03: native-stub-tsan, "media ms 980 was
// skipped across the pause"). Audio leaves on a fixed 20 ms grid, but the
// decoder clock froze at the instant the WORKER saw the Pause and resumed at
// the instant it saw the Play, so the first resumed slot mapped to
//   frozen elapsed + (first slot - resume instant),
// which lands anywhere from 20 ms BEFORE to 19 ms AFTER the end of the last
// window heard: a repeat or a skip, set by where the press and the pause
// length fall on the grid. TSan only made the worker see the Pause one
// virtual ms late — a 599 ms pause on the clock — and skipped 1 ms. A 613 ms
// pause skipped 7 ms on every build. Here every pause phase is exercised with
// the prepared queue FULL (kAudioQueueWindows: the deepest read-ahead the
// decoder's history must cover), pausing 0 and 19 ms after a pop. The
// first resumed window must start exactly 20 ms after the last one heard
// before the pause — no skip and no repeat — nothing may be heard while
// paused, and the PICTURE must be re-timed by the same amount: from the first
// resumed window on, the frame on air is the one the audio clock says is due.
// Fixture: the 1.2 s timecoded-audio clip above, never pending.
//
// NAMED OPEN ITEM, NOT COVERED HERE: A WORKER STARVED AT PLAY. settle() after
// Play lets the decoder worker re-anchor and push the first resumed window
// before the next grid tick. If instead that tick runs first (the worker had
// no CPU at the press), the slot finds the queue empty — a Pause drops it, so
// kAudioQueueWindows cannot cover it — plays silence, and the window arriving
// late is discarded as expired: one window (20 ms) of media lost, exactly as
// in any underrun. That is a known gap (audio-tail-investigation.md, "Pause-
// tail failure on main"), deliberately excluded rather than asserted away.
TEST(MediaTransports, AResumeContinuesTheAudioExactlyWhereTheLastHeardWindowEndedAtEveryPhase) {
  const auto gate = std::make_shared<AudioDecodeGate>();
  std::string failures;
  int cases = 0;
  for (const int afterPop : {0, 19}) {
    for (int pausePhase = 0; pausePhase < 20; ++pausePhase) {
      LockstepTransport rig([gate] { return std::make_unique<MediaClipDecoder>(std::make_shared<PendableAudioReaders>(gate)); });
      ASSERT_TRUE(rig.open("/fixture/resume-phase.mp4"));
      const auto start = rig.nowMs();
      while (rig.nowMs() - start < 200) ASSERT_TRUE(rig.step());
      // Land `afterPop` ms after a grid tick.
      while ((rig.nowMs() - rig.demandMs) != afterPop) ASSERT_TRUE(rig.step());
      // Let the worker fill the whole prepared queue: worst-case read-ahead.
      for (int i = 0; i < 50 && rig.queuedAudio() < MediaTransports::kAudioQueueWindows; ++i) ASSERT_TRUE(rig.settle());
      ASSERT_EQ(rig.queuedAudio(), MediaTransports::kAudioQueueWindows) << "fixture: the prepared queue never filled";
      const size_t beforePause = rig.windowFirstMs.size();
      ASSERT_GT(beforePause, 0u);
      const int lastHeard = rig.windowFirstMs.back();
      ASSERT_GE(lastHeard, 0) << "fixture: the last window before the pause was silent";

      std::string reason;
      ASSERT_TRUE(rig.t.operatorAction("test", MediaOperatorAction::Pause, reason)) << reason;
      for (int i = 0; i < 100 + pausePhase; ++i) ASSERT_TRUE(rig.step());
      const size_t atResume = rig.windowFirstMs.size();
      ASSERT_TRUE(rig.t.operatorAction("test", MediaOperatorAction::Play, reason)) << reason;
      ASSERT_TRUE(rig.settle());  // the worker re-anchors before the next grid tick can run (open item above)
      std::string av;
      for (int i = 0; i < 60; ++i) {
        ASSERT_TRUE(rig.step());
        if (av.empty() && rig.windowFirstMs.size() > atResume) av = avMismatch(rig, atResume);
      }

      ++cases;
      const std::string label = "pause " + std::to_string(afterPop) + " ms after a pop for " +
                                std::to_string(100 + pausePhase) + " ms: ";
      if (atResume != beforePause) {
        failures += label + std::to_string(atResume - beforePause) + " window(s) emitted while paused\n";
        continue;
      }
      int firstResumed = -1;
      for (size_t i = atResume; i < rig.windowFirstMs.size(); ++i) {
        if (rig.windowFirstMs[i] >= 0) { firstResumed = rig.windowFirstMs[i]; break; }
      }
      if (firstResumed != lastHeard + 20) {
        failures += label + "last window heard began at media ms " + std::to_string(lastHeard) +
                    ", the first resumed one at " + std::to_string(firstResumed) +
                    (firstResumed > lastHeard + 20 ? " (SKIPPED " : " (repeated ") +
                    std::to_string(std::abs(firstResumed - lastHeard - 20)) + " ms)\n";
      }
      if (!av.empty()) failures += label + "picture not re-timed with the audio: " + av + "\n";
    }
  }
  std::fprintf(stderr, "[resume-phase] %d cases, %s\n", cases, failures.empty() ? "all continuous" : "failures below");
  EXPECT_TRUE(failures.empty()) << failures;
}

// MANY PAUSES IN ONE PLAYBACK ACCUMULATE NOTHING. Ten pause/resume cycles in
// one rig, each at a different grid phase (press 0-19 ms after a pop, pause
// 100-119 ms): every window heard from the first one on begins exactly 20 ms
// after the previous one (no skip, no repeat, no drift), none is heard while
// paused, and at every step of playback the picture on air is the frame the
// audio clock says is due. (Worker-starved-at-Play is the open item named
// above, excluded by the settle() after each Play.)
TEST(MediaTransports, TenPauseResumeCyclesKeepTheAudioContinuousAndThePictureLockedToIt) {
  const auto gate = std::make_shared<AudioDecodeGate>();
  LockstepTransport rig([gate] { return std::make_unique<MediaClipDecoder>(std::make_shared<PendableAudioReaders>(gate)); });
  ASSERT_TRUE(rig.open("/fixture/resume-cycles.mp4"));
  std::string av;
  size_t checkFrom = 0;
  const auto playFor = [&](int ms) {
    for (int i = 0; i < ms; ++i) {
      if (!rig.step()) return false;
      if (av.empty()) av = avMismatch(rig, checkFrom);
    }
    return true;
  };
  ASSERT_TRUE(playFor(150));
  std::string reason, paused;
  for (int cycle = 0; cycle < 10; ++cycle) {
    const int afterPop = (cycle * 7) % 20, pauseMs = 100 + (cycle * 13) % 20;
    while (rig.nowMs() - rig.demandMs != afterPop) ASSERT_TRUE(playFor(1));
    const size_t beforePause = rig.windowFirstMs.size();
    ASSERT_TRUE(rig.t.operatorAction("test", MediaOperatorAction::Pause, reason)) << reason;
    for (int i = 0; i < pauseMs; ++i) ASSERT_TRUE(rig.step());
    if (rig.windowFirstMs.size() != beforePause) paused += " cycle " + std::to_string(cycle);
    checkFrom = rig.windowFirstMs.size();
    ASSERT_TRUE(rig.t.operatorAction("test", MediaOperatorAction::Play, reason)) << reason;
    ASSERT_TRUE(rig.settle());
    ASSERT_TRUE(playFor(30));
  }
  ASSERT_TRUE(playFor(60));
  std::string sequence;
  int previous = -1, breaks = 0;
  for (const int first : rig.windowFirstMs) {
    if (first < 0) { if (previous >= 0) ++breaks, sequence += " [silent]"; continue; }
    if (previous >= 0 && first != previous + 20) { ++breaks; sequence += " [" + std::to_string(previous) + "->" + std::to_string(first) + "]"; }
    previous = first;
  }
  std::fprintf(stderr, "[resume-cycles] last window heard began at %d; discontinuities:%s\n", previous,
               sequence.empty() ? " none" : sequence.c_str());
  EXPECT_TRUE(paused.empty()) << "audio was emitted while paused in" << paused;
  EXPECT_EQ(breaks, 0) << "the heard audio was not continuous across the cycles:" << sequence;
  EXPECT_GT(previous, 150 + 10 * 30) << "fixture: the clip did not play through the cycles";
  EXPECT_TRUE(av.empty()) << "the picture drifted from the audio: " << av;
}

// PLAY THEN PAUSE AGAIN BEFORE THE WORKER RESUMED KEEPS THE FIRST STOP POINT.
// The clock is still frozen and nothing has been heard since the first
// Pause, so the second Pause must not record a new, later slot: the next
// resume would start that much later — a silent skip as long as the gap
// between the presses. Production path: the worker is parked (hold) across
// Play -> 47 ms of grid ticks -> Pause, then released.
TEST(MediaTransports, APlayThenPauseBeforeTheWorkerResumedKeepsTheFirstStopPoint) {
  const auto gate = std::make_shared<AudioDecodeGate>();
  LockstepTransport rig([gate] { return std::make_unique<MediaClipDecoder>(std::make_shared<PendableAudioReaders>(gate)); });
  ASSERT_TRUE(rig.open("/fixture/repause.mp4"));
  while (rig.nowMs() - rig.demandMs != 5 || rig.windowFirstMs.size() < 10) ASSERT_TRUE(rig.step());
  const size_t beforePause = rig.windowFirstMs.size();
  const int lastHeard = rig.windowFirstMs.back();
  ASSERT_GE(lastHeard, 0);
  std::string reason;
  ASSERT_TRUE(rig.t.operatorAction("test", MediaOperatorAction::Pause, reason)) << reason;
  for (int i = 0; i < 60; ++i) ASSERT_TRUE(rig.step());  // the worker freezes the clock
  ASSERT_TRUE(rig.hold()) << "fixture: the worker never parked";
  ASSERT_TRUE(rig.t.operatorAction("test", MediaOperatorAction::Play, reason)) << reason;
  for (int i = 0; i < 47; ++i) rig.tickWithoutWorker();  // grid ticks run; the clock is still frozen
  ASSERT_TRUE(rig.t.operatorAction("test", MediaOperatorAction::Pause, reason)) << reason;
  rig.release();
  for (int i = 0; i < 60; ++i) ASSERT_TRUE(rig.step());
  const size_t atResume = rig.windowFirstMs.size();
  ASSERT_TRUE(rig.t.operatorAction("test", MediaOperatorAction::Play, reason)) << reason;
  ASSERT_TRUE(rig.settle());
  for (int i = 0; i < 60; ++i) ASSERT_TRUE(rig.step());
  int firstResumed = -1;
  for (size_t i = atResume; i < rig.windowFirstMs.size(); ++i) {
    if (rig.windowFirstMs[i] >= 0) { firstResumed = rig.windowFirstMs[i]; break; }
  }
  std::fprintf(stderr, "[repause] last heard %d, first resumed %d, windows while paused %zu\n", lastHeard,
               firstResumed, atResume - beforePause);
  EXPECT_EQ(atResume, beforePause) << "audio was emitted while the clip was (re-)paused";
  EXPECT_EQ(firstResumed, lastHeard + 20) << "the resume did not start where the audio was first stopped";
}

// AN AUDIO WINDOW DECODED ACROSS A PAUSE IS NOT QUEUED AFTER IT. The worker
// polls the decoder outside the lock; here it is parked INSIDE that poll (the
// reader blocks), the operator pauses — clearing the queue — and the poll
// then completes. Its window was decoded for the timeline the Pause stopped:
// queued, popAudio() never drains it while paused, and on resume it offsets
// the worker's target by one slot (first resumed slot silent, its media
// skipped). The queue must still be empty at the resume, and the audio must
// resume exactly where it stopped.
TEST(MediaTransports, AnAudioWindowDecodedAcrossAPauseIsNotQueuedAfterIt) {
  const auto gate = std::make_shared<AudioDecodeGate>();
  LockstepTransport rig([gate] { return std::make_unique<MediaClipDecoder>(std::make_shared<PendableAudioReaders>(gate)); });
  ASSERT_TRUE(rig.open("/fixture/pause-mid-poll.mp4"));
  while (rig.nowMs() - rig.demandMs != 19 || rig.windowFirstMs.size() < 10) ASSERT_TRUE(rig.step());
  for (int i = 0; i < 50 && rig.queuedAudio() < MediaTransports::kAudioQueueWindows; ++i) ASSERT_TRUE(rig.settle());
  ASSERT_EQ(rig.queuedAudio(), MediaTransports::kAudioQueueWindows);
  gate->block.store(true);
  const size_t before = rig.windowFirstMs.size();
  rig.tickWithoutWorker();  // the next grid tick pops a window: the worker has room and polls
  ASSERT_EQ(rig.windowFirstMs.size(), before + 1) << "fixture: no grid tick ran";
  ASSERT_TRUE(rig.waitFor([&] { return gate->blocked.load(); })) << "fixture: the worker never entered its audio poll";
  const int lastHeard = rig.windowFirstMs.back();
  ASSERT_GE(lastHeard, 0);
  std::string reason;
  ASSERT_TRUE(rig.t.operatorAction("test", MediaOperatorAction::Pause, reason)) << reason;
  gate->block.store(false);  // the poll completes after the Pause cleared the queue
  ASSERT_TRUE(rig.settle());
  for (int i = 0; i < 100; ++i) ASSERT_TRUE(rig.step());
  const size_t queuedWhilePaused = rig.queuedAudio();
  const size_t atResume = rig.windowFirstMs.size();
  ASSERT_TRUE(rig.t.operatorAction("test", MediaOperatorAction::Play, reason)) << reason;
  ASSERT_TRUE(rig.settle());
  for (int i = 0; i < 60; ++i) ASSERT_TRUE(rig.step());
  std::string after;
  for (size_t i = atResume; i < rig.windowFirstMs.size() && i < atResume + 3; ++i) after += std::to_string(rig.windowFirstMs[i]) + " ";
  std::fprintf(stderr, "[pause-mid-poll] queued while paused %zu; last heard %d; resumed windows %s\n",
               queuedWhilePaused, lastHeard, after.c_str());
  EXPECT_EQ(queuedWhilePaused, 0u) << "a window decoded across the Pause was queued after the Pause cleared the queue";
  EXPECT_EQ(atResume, before + 1) << "audio was emitted while paused";
  ASSERT_GT(rig.windowFirstMs.size(), atResume);
  EXPECT_EQ(rig.windowFirstMs[atResume], lastHeard + 20) << "the first resumed slot was not the media where audio stopped";
}

// ---------------------------------------------------------------------------
// N3 (plan 2026-11-21 Task 1). AN AUDIO BED OUTLIVES THE NO-NEW-FRAME BACKSTOP.
// An audio-only asset has one (transparent) picture for its whole life, so "no
// new frame for 6 s" says nothing about it; its audio is the evidence that it
// is still playing. Fixture invariants: the video reader reports NoVideoTrack;
// 9 s of timecoded audio (value = (ms + 1) / 4096), so the bed is still
// playing at 6.6 s - past kEndedBackstopNoNewFrameMs - by construction.
// ---------------------------------------------------------------------------
namespace {
// 9 s, so the bed is still playing for 2.4 s after the 6.6 s check below: the
// check samples the FIRST observation at or after 6.6 s, never a narrow window
// a loaded box can skip (review 2026-11-21 item 3).
constexpr int kBedAudioMs = 9000;
class BedNoVideoReader final : public IClipVideoReader {
 public:
  ClipReadStatus take(ClipVideoSample&, std::string&) override { return ClipReadStatus::NoVideoTrack; }
  int64_t duration100ns() const override { return -1; }
};
class BedAudioReader final : public IClipAudioReader {
 public:
  explicit BedAudioReader(int64_t start100ns) : frame_(start100ns * 48000 / 10'000'000) {}
  ClipReadStatus take(ClipAudioSample& out, std::string&) override {
    const int64_t total = int64_t{kBedAudioMs} * 48;
    if (frame_ >= total) return ClipReadStatus::EndOfStream;
    const int64_t count = (std::min)(int64_t{480}, total - frame_);
    out.pcm.resize(static_cast<size_t>(count) * 2u);
    for (int64_t i = 0; i < count; ++i) {
      const float value = static_cast<float>((frame_ + i) / 48 + 1) / 4096.f;
      out.pcm[static_cast<size_t>(i) * 2u] = value;
      out.pcm[static_cast<size_t>(i) * 2u + 1u] = value;
    }
    out.pts100ns = frame_ * 10'000'000 / 48000;
    frame_ += count;
    return ClipReadStatus::Ready;
  }
  int64_t duration100ns() const override { return int64_t{kBedAudioMs} * 10'000; }
 private:
  int64_t frame_ = 0;
};
class BedReaders final : public IClipReaderFactory {
 public:
  std::unique_ptr<IClipVideoReader> openVideo(const std::string&, std::function<void()>, std::string&) override {
    return std::make_unique<BedNoVideoReader>();
  }
  std::unique_ptr<IClipAudioReader> openAudio(const std::string&, int64_t start100ns, std::function<void()>,
                                              std::string& error) override {
    error.clear();
    return std::make_unique<BedAudioReader>(start100ns);
  }
  bool decodeStill(const std::string&, VideoFrame&, std::string&) override { return false; }
};
}  // namespace

TEST(MediaTransports, AnAudioOnlyBedOutlivesTheNoNewFrameBackstop) {
  // Lockstep on a virtual clock (see LockstepTransport): the 6.6 s judgement
  // is taken AT 6.6 s, and the tail is not exposed to a host pause.
  LockstepTransport rig([] { return std::make_unique<MediaClipDecoder>(std::make_shared<BedReaders>()); });
  ASSERT_TRUE(rig.open("/fixture/bed.m4a"));
  const auto start = rig.nowMs();
  bool liveAt6600 = false, judged6600 = false;
  int64_t judgedAtMs = -1;
  int64_t endedAtMs = -1;
  while (rig.nowMs() - start < 11000) {
    ASSERT_TRUE(rig.step(4)) << "the decoder worker stopped running";
    const auto now = rig.nowMs();
    const auto state = rig.state();
    if (state && !judged6600 && now - start >= 6600) {
      judged6600 = true;
      judgedAtMs = now - start;
      liveAt6600 = *state == MediaTransportState::Live;
    }
    if (endedAtMs < 0 && state && *state == MediaTransportState::Ended) endedAtMs = now - start;
    if (endedAtMs >= 0 && !judged6600) { judged6600 = true; judgedAtMs = endedAtMs; liveAt6600 = false; }  // ended early
    if (endedAtMs >= 0) break;
  }
  const int lastHeardMs = rig.lastHeardMs;
  std::fprintf(stderr, "[audio-bed] ended at %lld ms, last audio ms heard %d of %d\n",
               static_cast<long long>(endedAtMs), lastHeardMs, kBedAudioMs);
  EXPECT_TRUE(rig.sawTransparent) << "the bed's picture is transparent";
  ASSERT_TRUE(judged6600 && judgedAtMs < kBedAudioMs - 500)
      << "harness starved: first observation after 6.6 s came at " << judgedAtMs << " ms, too late to judge";
  EXPECT_TRUE(liveAt6600) << "the bed was ended by the no-new-frame backstop while still playing (observed at "
                          << judgedAtMs << " ms)";
  ASSERT_GE(endedAtMs, 0) << "the bed never reached Ended after its audio ran out";
  EXPECT_GE(endedAtMs, kBedAudioMs - 100);
  EXPECT_GE(lastHeardMs, kBedAudioMs - 1 - 20) << "the bed's audio tail was cut";
}

// Review round (2026-11-22), item 2. An audio bed that stalls past the 6 s
// no-progress backstop (a NAS hiccup, a loaded box, a consumer that stopped
// pulling) went Ended FOR GOOD: the recovery branch only fired on a new video
// frame, which a bed never has, and Ended stopped polling its audio. A video
// clip in the same position recovers by itself, keeping its position. The
// worker runs on a VIRTUAL clock here, so the 6 s window is crossed in one
// lossless jump; the real-time bounds below are generous waits for a worker
// iteration, not measurements. Fixture invariants: the fake reports no video,
// never reports EOS, hands over one transparent 2x2 picture once, and a 20 ms
// stereo window per audio poll unless stalled.
namespace {
struct BedStall { std::atomic<bool> stalled{false}; std::atomic<int> windows{0}; };
class StallableBedDecoder final : public IMediaDecoder, public IMediaVideoPrefetch {
 public:
  explicit StallableBedDecoder(std::shared_ptr<BedStall> stall) : stall_(std::move(stall)) {}
  std::vector<VideoFrame> pollMediaFrames(const MediaDecodeRequest&, int64_t) override { return {}; }
  std::vector<ScheduledMediaVideo> prefetchMediaVideo(const MediaDecodeRequest& request, int64_t nowMs) override {
    if (sentPicture_) return {};
    sentPicture_ = true;
    VideoFrame f;
    f.participantId = request.sourceId;
    f.width = f.pixelWidth = f.naturalWidth = 2;
    f.height = f.pixelHeight = f.naturalHeight = 2;
    f.pixelStride = 8;
    f.frameId = 1;
    f.pixels = std::make_shared<const std::vector<uint8_t>>(16u, uint8_t{0});
    return {{std::move(f), nowMs * 10000}};
  }
  std::vector<AudioFrame> pollMediaAudioFrames(const MediaDecodeRequest& request, int64_t timestampMs) override {
    if (!request.playing || stall_->stalled.load()) return {};
    stall_->windows.fetch_add(1);
    AudioFrame a;
    a.participantId = request.sourceId;
    a.channels = 2;
    a.sampleCount = 960;
    a.timestampMs = timestampMs;
    a.pcm.assign(1920u, 0.25f);
    return {std::move(a)};
  }
  bool mediaHasVideo() const override { return false; }
  bool mediaEnded() const override { return false; }
 private:
  std::shared_ptr<BedStall> stall_;
  bool sentPicture_ = false;
};
}  // namespace

namespace {
// One bed on a virtual worker clock. The test thread is the audio consumer, so
// it decides whether popAudio() or the decoder worker acts first after a clock
// jump. That order decides how many prepared windows are queued when the
// backstop ends the bed, and each test below forces one order. Queue depth is
// read from the Entry; nothing here depends on how fast a thread is scheduled.
struct StalledBedRig {
  std::shared_ptr<BedStall> stall = std::make_shared<BedStall>();
  std::atomic<int64_t> virtualMs{1'000'000};
  std::atomic<int> clockReads{0};  // one per decoder-worker iteration
  MediaTransports t;
  std::shared_ptr<MediaTransports::Entry> e;
  int heard = 0;

  StalledBedRig() : t(corevideo::testing::mediaFactoryOf<StallableBedDecoder>(stall)) {}
  explicit StalledBedRig(MediaTransports::DecoderFactory factory) : t(std::move(factory)) {}

  bool open(bool loop) {
    t.setWorkerClockForTesting([this] { clockReads.fetch_add(1); return virtualMs.load(); });
    auto opened = t.apply({testDesired(true, false, loop)}, 0);
    if (opened.size() != 1u) return false;
    e = opened.front().entry;
    return true;
  }
  MediaTransportState state() {
    std::lock_guard<std::mutex> lock(e->mutex);
    return e->state;
  }
  size_t queued() {
    std::lock_guard<std::mutex> lock(e->mutex);
    return e->audio.size();
  }
  // Waits, WITHOUT pulling audio and without moving the clock. The limit only
  // stops a broken product from hanging the run; it measures nothing. Keep it
  // well above the ~200 pump steps a recovery takes at a 15.6 ms Windows sleep.
  static bool waitFor(const std::function<bool()>& done) {
    for (const auto deadline = steadyNowMs() + 20000; steadyNowMs() < deadline;) {
      if (done()) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
  }
  // Jumps the clock without pulling audio, then waits until the worker has run
  // at least one whole iteration at the new time.
  bool jumpAndLetTheWorkerRunFirst(int64_t ms) {
    virtualMs.fetch_add(ms);
    const int before = clockReads.load();
    return waitFor([&] { return clockReads.load() >= before + 3; });
  }
  // Drives the bus side on the virtual clock (1 virtual ms per real ms).
  bool pump(const std::function<bool()>& done) {
    return waitFor([&] {
      const auto now = virtualMs.fetch_add(1) + 1;
      MediaTransports::selectVideo(*e, now * 10000);
      for (const auto& window : t.popAudio(now)) {
        if (!window.pcm.empty() && window.pcm.front() != 0.f) ++heard;
      }
      return done();
    });
  }
  bool playAudibly() { return pump([&] { return state() == MediaTransportState::Live && heard > 0; }); }
  // "Recovered" is Live AND several further windows heard, so a bed that flips
  // to Live once and then wedges does not pass.
  bool recovers() {
    const int before = heard;
    return pump([&] { return state() == MediaTransportState::Live && heard >= before + 5; });
  }
};
constexpr int64_t kPastBedBackstopMs = 6500;  // past kEndedBackstopNoNewFrameMs in one jump
}  // namespace

// The decoder alone stalls: the consumer keeps pulling, so the queue is empty
// when the backstop fires. This covers the still-polled-while-Ended path.
TEST(MediaTransports, AnAudioBedStalledPastTheBackstopRecoversWhenItsAudioComesBack) {
  StalledBedRig rig;
  ASSERT_TRUE(rig.open(false));
  ASSERT_TRUE(rig.playAudibly()) << "the bed never went Live with audible audio";

  rig.stall->stalled.store(true);
  ASSERT_TRUE(rig.pump([&] { return rig.queued() == 0; })) << "fixture: the consumer never drained the queue";
  rig.virtualMs.fetch_add(kPastBedBackstopMs);
  ASSERT_TRUE(rig.pump([&] { return rig.state() == MediaTransportState::Ended; }))
      << "fixture: a bed with no audio for 6.5 s must reach the backstop's Ended";

  rig.stall->stalled.store(false);
  EXPECT_TRUE(rig.recovers()) << "the bed stayed Ended (and silent) after its audio came back";
}

// Everything stalls (a loaded or suspended machine) and the decoder worker is
// first to run again: the backstop fires with prepared windows still queued.
// popAudio() never drains an Ended entry, so a full queue used to leave the
// recovery poll no room, for good. This was the intermittent CI failure.
TEST(MediaTransports, AnAudioBedEndedWithAFullAudioQueueRecoversWhenItsAudioComesBack) {
  StalledBedRig rig;
  ASSERT_TRUE(rig.open(false));
  ASSERT_TRUE(rig.playAudibly()) << "the bed never went Live with audible audio";
  ASSERT_TRUE(StalledBedRig::waitFor([&] { return rig.queued() == MediaTransports::kAudioQueueWindows; })) << "fixture: the queue never filled";

  rig.stall->stalled.store(true);
  rig.virtualMs.fetch_add(kPastBedBackstopMs);
  ASSERT_TRUE(StalledBedRig::waitFor([&] { return rig.state() == MediaTransportState::Ended; }))
      << "fixture: a bed with no audio for 6.5 s must reach the backstop's Ended";

  rig.stall->stalled.store(false);
  EXPECT_TRUE(rig.recovers()) << "the bed stayed Ended (and silent) after its audio came back";
}

// Only the consumer stalls: the decoder is healthy throughout. The full queue
// stops the worker polling, so the backstop counts that as no progress.
TEST(MediaTransports, AnAudioBedWhoseConsumerStalledPastTheBackstopRecoversWhenPullingResumes) {
  StalledBedRig rig;
  ASSERT_TRUE(rig.open(false));
  ASSERT_TRUE(rig.playAudibly()) << "the bed never went Live with audible audio";
  ASSERT_TRUE(StalledBedRig::waitFor([&] { return rig.queued() == MediaTransports::kAudioQueueWindows; })) << "fixture: the queue never filled";

  ASSERT_TRUE(rig.jumpAndLetTheWorkerRunFirst(kPastBedBackstopMs)) << "fixture: the worker never ran";

  EXPECT_TRUE(rig.recovers()) << "the bed stayed Ended (and silent) after its consumer came back";
}

// The same, through the decoder that plays audio beds in production on the Mac
// (MediaClipDecoder behind AVFoundation), over the 9 s scripted bed above.
TEST(MediaTransports, AMediaClipDecoderBedWhoseConsumerStalledRecoversWhenPullingResumes) {
  StalledBedRig rig([] { return std::make_unique<MediaClipDecoder>(std::make_shared<BedReaders>()); });
  ASSERT_TRUE(rig.open(false));
  ASSERT_TRUE(rig.playAudibly()) << "the bed never went Live with audible audio";
  ASSERT_TRUE(StalledBedRig::waitFor([&] { return rig.queued() == MediaTransports::kAudioQueueWindows; })) << "fixture: the queue never filled";

  ASSERT_TRUE(rig.jumpAndLetTheWorkerRunFirst(kPastBedBackstopMs)) << "fixture: the worker never ran";

  EXPECT_TRUE(rig.recovers()) << "the bed stayed Ended (and silent) after its consumer came back";
}

// A LOOPING bed never takes the backstop at all.
TEST(MediaTransports, ALoopingAudioBedStaysLiveThroughAStallOfEverything) {
  StalledBedRig rig;
  ASSERT_TRUE(rig.open(true));
  ASSERT_TRUE(rig.playAudibly()) << "the bed never went Live with audible audio";
  ASSERT_TRUE(StalledBedRig::waitFor([&] { return rig.queued() == MediaTransports::kAudioQueueWindows; })) << "fixture: the queue never filled";

  rig.stall->stalled.store(true);
  ASSERT_TRUE(rig.jumpAndLetTheWorkerRunFirst(kPastBedBackstopMs)) << "fixture: the worker never ran";
  EXPECT_TRUE(rig.state() == MediaTransportState::Live) << "a loop must never be ended by the backstop";

  rig.stall->stalled.store(false);
  EXPECT_TRUE(rig.recovers()) << "the looping bed went silent after the stall";
}

// ---------------------------------------------------------------------------
// N4 (plan 2026-11-21 Task 4). A GPU-ONLY media frame - a native image with no
// CPU payload, as the Mac zero-copy decoder hands over - is content to every
// gate the owner has. Fixture invariants: FakeGpuOnlyFrame is 1920x1080 and
// the frames carry NO pixels and NO i420, so only hasGpuPixels() can admit them.
// ---------------------------------------------------------------------------
#include "core/MediaAssetSource.h"
namespace {
struct FakeGpuOnlyFrame final : corevideo::modules::GpuVideoFrame {
  FakeGpuOnlyFrame() { width = 1920; height = 1080; }
};
VideoFrame gpuOnlyFrame(const std::string& id, int64_t frameId) {
  VideoFrame f;
  f.participantId = id;
  f.width = f.naturalWidth = 1920;
  f.height = f.naturalHeight = 1080;
  f.frameId = frameId;
  f.gpuPixels = std::make_shared<const FakeGpuOnlyFrame>();
  return f;
}
class GpuOnlyDecoder final : public IMediaDecoder, public IMediaVideoPrefetch {
 public:
  std::vector<VideoFrame> pollMediaFrames(const MediaDecodeRequest& request, int64_t) override {
    return {gpuOnlyFrame(request.sourceId, ++next_)};
  }
  std::vector<ScheduledMediaVideo> prefetchMediaVideo(const MediaDecodeRequest& request, int64_t nowMs) override {
    if (!request.playing && next_ > 0) return {};
    return {{gpuOnlyFrame(request.sourceId, ++next_), nowMs * 10000}};
  }
  std::vector<AudioFrame> pollMediaAudioFrames(const MediaDecodeRequest&, int64_t) override { return {}; }
  std::vector<std::string> warnings() const override { return {}; }
 private:
  int64_t next_ = 0;
};
}  // namespace

TEST(MediaVideoPresentation, AGpuOnlyFrameIsQueuedHeldAndSelected) {
  corevideo::modules::MediaVideoPresentation p;
  p.push({gpuOnlyFrame("media:g", 1), 100});
  EXPECT_EQ(p.queued(), 1u) << "push dropped a GPU-only frame";
  EXPECT_TRUE(p.hasFrame());
  EXPECT_EQ(p.hold().frameId, 1) << "hold could not show a GPU-only poster";
  // A paused clip whose on-air frame is GPU-only must NOT advance to the next
  // prepared frame (hold() would, if it saw no content on air).
  p.push({gpuOnlyFrame("media:g", 2), 200});
  EXPECT_EQ(p.hold().frameId, 1) << "hold advanced past a GPU-only on-air frame";
  EXPECT_EQ(p.select(250).frameId, 2);
  EXPECT_TRUE(p.current().hasGpuPixels());
  EXPECT_EQ(p.queued(), 0u);
  EXPECT_TRUE(p.hasFrame()) << "a GPU-only frame on air with nothing queued is still a frame";
  int refreshed = 0;
  p.refreshPrepared([&](VideoFrame&) { ++refreshed; });
  EXPECT_EQ(refreshed, 1) << "refreshPrepared skipped the GPU-only frame on air";
}

TEST(MediaTransports, AGpuOnlyDecoderFrameReachesTheBusAndHolds) {
  MediaTransports t(corevideo::testing::mediaFactoryOf<GpuOnlyDecoder>());
  auto opened = t.apply({testDesired(true, false)}, 0);
  ASSERT_EQ(opened.size(), 1u);
  if (opened.empty()) return;
  corevideo::core::MediaAssetSource source("media:test", opened.front().entry);
  corevideo::core::SourceTick tick;
  for (const auto deadline = steadyNowMs() + 2000; steadyNowMs() < deadline && tick.video.empty();) {
    tick = source.poll(steadyNowMs() * 10000);
    if (tick.video.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  ASSERT_EQ(tick.video.size(), 1u) << "selectVideo refused a GPU-only frame";
  EXPECT_TRUE(tick.video.front().hasGpuPixels());
  EXPECT_FALSE(tick.video.front().hasPixels());
  EXPECT_EQ(source.descriptor().width, 1920) << "the bus descriptor size comes from the GPU image";
  EXPECT_EQ(source.descriptor().height, 1080);
  // Pause: the on-air GPU frame is held, same id.
  std::string reason;
  ASSERT_TRUE(t.operatorAction("test", MediaOperatorAction::Pause, reason)) << reason;
  std::this_thread::sleep_for(std::chrono::milliseconds(60));
  const auto held = MediaTransports::selectVideo(*opened.front().entry, steadyNowMs() * 10000);
  ASSERT_TRUE(held.has_value());
  std::this_thread::sleep_for(std::chrono::milliseconds(60));
  const auto later = MediaTransports::selectVideo(*opened.front().entry, steadyNowMs() * 10000);
  ASSERT_TRUE(later.has_value());
  EXPECT_EQ(later->frameId, held->frameId) << "a paused GPU-only clip must hold its frame";
}

// #1577. The decoder's clip audio status reaches the transport's snapshot row
// (and so `mediaSources[].audioStatus`), so the A1 strip can say why a clip is
// silent. A decoder that cannot say stays Unknown.
namespace {
class AudioStatusDecoder final : public IMediaDecoder, public IMediaVideoPrefetch {
 public:
  static inline std::atomic<int> status{static_cast<int>(MediaAudioStatus::Converting)};
  std::vector<VideoFrame> pollMediaFrames(const MediaDecodeRequest& request, int64_t) override {
    return {gpuOnlyFrame(request.sourceId, ++next_)};
  }
  std::vector<ScheduledMediaVideo> prefetchMediaVideo(const MediaDecodeRequest& request, int64_t nowMs) override {
    return {{gpuOnlyFrame(request.sourceId, ++next_), nowMs * 10000}};
  }
  std::vector<AudioFrame> pollMediaAudioFrames(const MediaDecodeRequest&, int64_t) override { return {}; }
  std::vector<std::string> warnings() const override { return {}; }
  MediaAudioStatus mediaAudioStatus() const override { return static_cast<MediaAudioStatus>(status.load()); }
 private:
  int64_t next_ = 0;
};
}  // namespace

TEST(MediaTransports, PublishesTheDecodersClipAudioStatus) {
  AudioStatusDecoder::status = static_cast<int>(MediaAudioStatus::Converting);
  MediaTransports t(corevideo::testing::mediaFactoryOf<AudioStatusDecoder>());
  auto opened = t.apply({testDesired(true, false)}, 0);
  ASSERT_EQ(opened.size(), 1u);
  const auto statusOf = [&] {
    const auto rows = t.snapshot();
    return rows.empty() ? MediaAudioStatus::Unknown : rows.front().audioStatus;
  };
  const auto waitFor = [&](MediaAudioStatus wanted) {
    for (const auto deadline = steadyNowMs() + 2000; steadyNowMs() < deadline;) {
      if (statusOf() == wanted) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
  };
  EXPECT_TRUE(waitFor(MediaAudioStatus::Converting)) << "converting never reached the snapshot row";
  AudioStatusDecoder::status = static_cast<int>(MediaAudioStatus::Ok);
  EXPECT_TRUE(waitFor(MediaAudioStatus::Ok)) << "the row did not follow the decoder to ok";
  EXPECT_EQ(std::string(mediaAudioStatusName(MediaAudioStatus::Unavailable)), "unavailable");
  EXPECT_EQ(std::string(mediaAudioStatusName(MediaAudioStatus::None)), "none");
  EXPECT_EQ(std::string(mediaAudioStatusName(MediaAudioStatus::Unknown)), "unknown");
}

// #1590. The decoder's video decode path (hardware GPU frames or the CPU)
// reaches the transport's snapshot row and so `mediaSources[].videoDecode`.
namespace {
class VideoDecodeDecoder final : public IMediaDecoder, public IMediaVideoPrefetch {
 public:
  static inline std::atomic<int> decode{static_cast<int>(MediaVideoDecode::Hardware)};
  std::vector<VideoFrame> pollMediaFrames(const MediaDecodeRequest& request, int64_t) override {
    return {gpuOnlyFrame(request.sourceId, ++next_)};
  }
  std::vector<ScheduledMediaVideo> prefetchMediaVideo(const MediaDecodeRequest& request, int64_t nowMs) override {
    return {{gpuOnlyFrame(request.sourceId, ++next_), nowMs * 10000}};
  }
  std::vector<AudioFrame> pollMediaAudioFrames(const MediaDecodeRequest&, int64_t) override { return {}; }
  std::vector<std::string> warnings() const override { return {}; }
  MediaVideoDecode mediaVideoDecode() const override { return static_cast<MediaVideoDecode>(decode.load()); }
  std::string mediaVideoDecodeReason() const override {
    return decode.load() == static_cast<int>(MediaVideoDecode::Software) ? "residency-budget: test" : "";
  }
 private:
  int64_t next_ = 0;
};
}  // namespace

TEST(MediaTransports, PublishesTheDecodersVideoDecodePath) {
  VideoDecodeDecoder::decode = static_cast<int>(MediaVideoDecode::Hardware);
  MediaTransports t(corevideo::testing::mediaFactoryOf<VideoDecodeDecoder>());
  auto opened = t.apply({testDesired(true, false)}, 0);
  ASSERT_EQ(opened.size(), 1u);
  const auto decodeOf = [&] {
    const auto rows = t.snapshot();
    return rows.empty() ? MediaVideoDecode::Unknown : rows.front().videoDecode;
  };
  const auto waitFor = [&](MediaVideoDecode wanted) {
    for (const auto deadline = steadyNowMs() + 2000; steadyNowMs() < deadline;) {
      if (decodeOf() == wanted) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
  };
  EXPECT_TRUE(waitFor(MediaVideoDecode::Hardware)) << "hardware never reached the snapshot row";
  VideoDecodeDecoder::decode = static_cast<int>(MediaVideoDecode::Software);
  EXPECT_TRUE(waitFor(MediaVideoDecode::Software)) << "the row did not follow the decoder to software";
  EXPECT_EQ(t.snapshot().front().videoDecodeReason, "residency-budget: test");
  EXPECT_EQ(std::string(mediaVideoDecodeName(MediaVideoDecode::Hardware)), "hardware");
  EXPECT_EQ(std::string(mediaVideoDecodeName(MediaVideoDecode::Software)), "software");
  EXPECT_EQ(std::string(mediaVideoDecodeName(MediaVideoDecode::Unknown)), "unknown");
}

// #1670. The decoder is handed the Program canvas, so a clip on the software
// path decodes at its own size capped at the canvas (MediaSoftwareDecodeSize.h)
// rather than a fixed 1920x1080. A canvas change reaches a running decoder's
// next request (it applies at its next open).
namespace {
class CanvasRecordingDecoder final : public IMediaDecoder {
 public:
  static inline std::atomic<int> width{-1}, height{-1};
  std::vector<VideoFrame> pollMediaFrames(const MediaDecodeRequest& request, int64_t) override {
    width = request.canvasWidth;
    height = request.canvasHeight;
    return {gpuOnlyFrame(request.sourceId, ++next_)};
  }
  std::vector<AudioFrame> pollMediaAudioFrames(const MediaDecodeRequest&, int64_t) override { return {}; }
  std::vector<std::string> warnings() const override { return {}; }
 private:
  int64_t next_ = 0;
};
}  // namespace

TEST(MediaTransports, HandsTheDecoderTheProgramCanvas) {
  CanvasRecordingDecoder::width = -1;
  CanvasRecordingDecoder::height = -1;
  MediaTransports t(corevideo::testing::mediaFactoryOf<CanvasRecordingDecoder>());
  t.setDecodeCanvas(3840, 2160);
  const auto opened = t.apply({testDesired(true, false)}, 0);
  ASSERT_EQ(opened.size(), 1u);
  if (opened.empty()) return;
  auto e = opened.front().entry;
  // #1691: the worker polls its decoder only while the 3-deep presentation queue has
  // room, so the wait takes frames as the render tick does. Without that the queue
  // filled after three polls and the canvas change reached the decoder only when it
  // landed before the third (2 of 10 runs missed it).
  const auto waitFor = [&](int w, int h) {
    for (const auto deadline = steadyNowMs() + 2000; steadyNowMs() < deadline;) {
      (void)MediaTransports::selectVideo(*e, steadyNowMs() * 10000);
      if (CanvasRecordingDecoder::width == w && CanvasRecordingDecoder::height == h) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
  };
  EXPECT_TRUE(waitFor(3840, 2160)) << "the decoder saw " << CanvasRecordingDecoder::width.load() << "x"
                                   << CanvasRecordingDecoder::height.load();
  t.setDecodeCanvas(1280, 720);
  EXPECT_TRUE(waitFor(1280, 720)) << "a canvas change did not reach the running decoder";
}
