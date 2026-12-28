#include "modules/SharedGpuVideoEncoder.h"
#include "modules/ProgramStreamClock.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <vector>

using namespace corevideo::modules;

namespace {
struct Counts {
  int builds = 0;
  int starts = 0;
  int stops = 0;
  int submits = 0;
  int keyframeRequests = 0;
};

class FakeEncoder final : public GpuVideoEncoder {
 public:
  explicit FakeEncoder(Counts& counts) : counts_(counts) { ++counts_.builds; }
  bool start(const GpuVideoEncoderConfig&, GpuEncodedChunkSink sink) override {
    ++counts_.starts;
    sink_ = std::move(sink);
    running_ = true;
    return true;
  }
  bool submit(const GpuVideoEncoderFrame& frame) override {
    if (!running_) return false;
    ++counts_.submits;
    const uint8_t bytes[]{0, 0, 0, 1, 0x65, 0x88};
    GpuEncodedChunk chunk;
    chunk.data = bytes;
    chunk.size = sizeof(bytes);
    chunk.keyframe = true;
    chunk.frameNumber = frame.frameNumber;
    sink_(chunk);
    return true;
  }
  bool requestKeyframe() override {
    if (!running_) return false;
    ++counts_.keyframeRequests;
    return true;
  }
  void stop() override {
    if (running_) ++counts_.stops;
    running_ = false;
  }
  bool healthy() const override { return running_; }
  int programTickRate(const GpuVideoEncoderConfig&) const override { return 60; }
 private:
  Counts& counts_;
  GpuEncodedChunkSink sink_;
  bool running_ = false;
};
}

TEST(SharedGpuVideoEncoder, TwoMatchingDestinationsShareOneEncodeAndStopIndependently) {
  Counts counts;
  SharedGpuVideoEncoderPool pool([&] { return std::make_unique<FakeEncoder>(counts); });
  auto rtmp = pool.createClient();
  auto srt = pool.createClient();
  GpuVideoEncoderConfig profile;
  int rtmpFrames = 0, srtFrames = 0;
  ASSERT_TRUE(rtmp->start(profile, [&](const GpuEncodedChunk&) { ++rtmpFrames; }));
  ASSERT_TRUE(srt->start(profile, [&](const GpuEncodedChunk&) { ++srtFrames; }));
  EXPECT_EQ(counts.builds, 1);
  EXPECT_EQ(counts.starts, 1);
  GpuVideoEncoderFrame frame;
  frame.frameNumber = 10;
  ASSERT_TRUE(rtmp->submit(frame));
  ASSERT_TRUE(srt->submit(frame));
  EXPECT_EQ(counts.submits, 1) << "the same Program frame was encoded twice";
  frame.frameNumber = 9;
  ASSERT_TRUE(srt->submit(frame));
  EXPECT_EQ(counts.submits, 1) << "a late destination re-encoded an older Program frame";
  EXPECT_EQ(rtmpFrames, 1);
  EXPECT_EQ(srtFrames, 1);
  ASSERT_TRUE(srt->requestKeyframe());
  EXPECT_EQ(counts.keyframeRequests, 1) << "the destination's resync request never reached the shared encoder";

  rtmp->stop();
  EXPECT_EQ(counts.stops, 0) << "stopping RTMP tore down SRT's encoder";
  ASSERT_TRUE(srt->requestKeyframe());
  EXPECT_EQ(counts.keyframeRequests, 2);
  frame.frameNumber = 11;
  ASSERT_TRUE(srt->submit(frame));
  EXPECT_EQ(rtmpFrames, 1);
  EXPECT_EQ(srtFrames, 2);
  srt->stop();
  EXPECT_EQ(counts.stops, 1);
  EXPECT_FALSE(srt->requestKeyframe());
}

TEST(SharedGpuVideoEncoder, IncompatibleProfilesUseSeparateEncoders) {
  Counts counts;
  SharedGpuVideoEncoderPool pool([&] { return std::make_unique<FakeEncoder>(counts); });
  auto rtmp = pool.createClient();
  auto srt = pool.createClient();
  GpuVideoEncoderConfig profile;
  GpuVideoEncoderConfig other = profile;
  other.bitrateKbps += 1000;
  ASSERT_TRUE(rtmp->start(profile, [](const GpuEncodedChunk&) {}));
  ASSERT_TRUE(srt->start(other, [](const GpuEncodedChunk&) {}));
  EXPECT_EQ(counts.builds, 2);
  rtmp->stop();
  srt->stop();
  EXPECT_EQ(counts.stops, 2);
}

// Review of #1473: lowLatency and the source size change what the hardware
// session is (B-frames, pipeline depth, scaler input), so a destination that
// differs only there must never be handed another destination's encoder.
TEST(SharedGpuVideoEncoder, LowLatencyAndSourceSizeAreProfileFields) {
  for (int field = 0; field < 3; ++field) {
    Counts counts;
    SharedGpuVideoEncoderPool pool([&] { return std::make_unique<FakeEncoder>(counts); });
    auto a = pool.createClient();
    auto b = pool.createClient();
    GpuVideoEncoderConfig profile;
    GpuVideoEncoderConfig other = profile;
    if (field == 0) other.lowLatency = true;
    if (field == 1) other.sourceWidth = 3840;
    if (field == 2) other.sourceHeight = 2160;
    ASSERT_TRUE(a->start(profile, [](const GpuEncodedChunk&) {}));
    ASSERT_TRUE(b->start(other, [](const GpuEncodedChunk&) {}));
    EXPECT_EQ(counts.builds, 2) << "field " << field << " was ignored by the profile match";
    a->stop();
    b->stop();
  }
}

TEST(SharedGpuVideoEncoder, ASubscriberCanRequestIdrFromAnEncoderCallback) {
  Counts counts;
  SharedGpuVideoEncoderPool pool([&] { return std::make_unique<FakeEncoder>(counts); });
  auto client = pool.createClient();
  bool requested = false;
  GpuVideoEncoderConfig profile;
  ASSERT_TRUE(client->start(profile, [&](const GpuEncodedChunk&) {
    requested = client->requestKeyframe();
  }));
  GpuVideoEncoderFrame frame;
  frame.frameNumber = 1;
  ASSERT_TRUE(client->submit(frame));
  EXPECT_TRUE(requested);
  EXPECT_EQ(counts.keyframeRequests, 1);
  client->stop();
}

// The sender converts the shared AAC clock with whatever rate the REAL encoder
// stamps pictures in; the pool client must not answer with the interface default.
TEST(SharedGpuVideoEncoder, ClientReportsTheSharedEncodersProgramTickRate) {
  Counts counts;
  SharedGpuVideoEncoderPool pool([&] { return std::make_unique<FakeEncoder>(counts); });
  auto client = pool.createClient();
  GpuVideoEncoderConfig profile;
  profile.fps = 30;
  ASSERT_TRUE(client->start(profile, [](const GpuEncodedChunk&) {}));
  EXPECT_EQ(client->programTickRate(profile), 60);
  client->stop();
}

// Each destination picks its own pictures on its own writer thread. When one of
// them misses a tick (coalescing, or joining mid-period) it picks the next one;
// the shared 30 fps encoder must still get ONE picture per 30 fps period.
TEST(SharedGpuVideoEncoder, OnePicturePerDestinationPeriodAcrossDestinations) {
  Counts counts;
  SharedGpuVideoEncoderPool pool([&] { return std::make_unique<FakeEncoder>(counts); });
  auto first = pool.createClient();
  auto lagging = pool.createClient();
  GpuVideoEncoderConfig profile;
  profile.fps = 30;
  ASSERT_TRUE(first->start(profile, [](const GpuEncodedChunk&) {}));
  ASSERT_TRUE(lagging->start(profile, [](const GpuEncodedChunk&) {}));
  const auto submit = [](GpuVideoEncoder& client, int64_t tick) {
    GpuVideoEncoderFrame frame;
    frame.frameNumber = tick - 40;  // renders: skipped slots are not counted
    frame.programTick = tick;
    return client.submit(frame);
  };
  EXPECT_TRUE(submit(*first, 100));
  EXPECT_TRUE(submit(*first, 102));
  EXPECT_TRUE(submit(*lagging, 103)) << "a repeat is accepted, not a failure";
  EXPECT_EQ(counts.submits, 2) << "ticks 102 and 103 are the same 30 fps period";
  EXPECT_TRUE(submit(*lagging, 105));
  EXPECT_EQ(counts.submits, 3);
  first->stop();
  lagging->stop();
}

// An encoder timed by the destination fps (Media Foundation) is not thinned by
// the pool: only the frame number dedupes, as before.
TEST(SharedGpuVideoEncoder, ADestinationClockEncoderIsOnlyDedupedByFrameNumber) {
  Counts counts;
  SharedGpuVideoEncoderPool pool([&] { return std::make_unique<FakeEncoder>(counts); });
  auto client = pool.createClient();
  GpuVideoEncoderConfig profile;
  profile.fps = 60;  // equals the fake's tick rate
  ASSERT_TRUE(client->start(profile, [](const GpuEncodedChunk&) {}));
  for (int64_t tick = 1; tick <= 4; ++tick) {
    GpuVideoEncoderFrame frame;
    frame.frameNumber = tick;
    ASSERT_TRUE(client->submit(frame));
  }
  EXPECT_EQ(counts.submits, 4);
  client->stop();
}

// Review of #1508: a hardware start can take tens of milliseconds (or wait on
// the MFT lifecycle gate). It must never hold the pool lock that every
// destination's submit() takes: a running stream keeps encoding meanwhile.
namespace {
class SlowStartEncoder final : public GpuVideoEncoder {
 public:
  SlowStartEncoder(std::atomic<bool>& inStart, int startMs) : inStart_(inStart), startMs_(startMs) {}
  bool start(const GpuVideoEncoderConfig&, GpuEncodedChunkSink sink) override {
    inStart_ = true;
    std::this_thread::sleep_for(std::chrono::milliseconds(startMs_));
    inStart_ = false;
    sink_ = std::move(sink);
    running_ = true;
    return true;
  }
  bool submit(const GpuVideoEncoderFrame&) override { return running_; }
  void stop() override { running_ = false; }
  bool healthy() const override { return running_; }

 private:
  std::atomic<bool>& inStart_;
  int startMs_;
  GpuEncodedChunkSink sink_;
  std::atomic<bool> running_{false};
};
}  // namespace

TEST(SharedGpuVideoEncoder, ARunningStreamKeepsSubmittingWhileAnotherProfileStartsSlowly) {
  std::atomic<bool> inStart{false};
  std::atomic<int> built{0};
  SharedGpuVideoEncoderPool pool([&]() -> std::unique_ptr<GpuVideoEncoder> {
    // The first encoder starts at once; the second takes 600 ms.
    return std::make_unique<SlowStartEncoder>(inStart, built++ == 0 ? 0 : 600);
  });
  auto running = pool.createClient();
  auto starting = pool.createClient();
  GpuVideoEncoderConfig a;
  GpuVideoEncoderConfig b = a;
  b.bitrateKbps += 1000;
  ASSERT_TRUE(running->start(a, [](const GpuEncodedChunk&) {}));
  std::thread slow([&] { EXPECT_TRUE(starting->start(b, [](const GpuEncodedChunk&) {})); });
  while (!inStart.load()) std::this_thread::yield();
  double worstMs = 0;
  int submitted = 0;
  for (int64_t n = 1; inStart.load(); ++n) {
    GpuVideoEncoderFrame frame;
    frame.frameNumber = n;
    const auto t0 = std::chrono::steady_clock::now();
    EXPECT_TRUE(running->submit(frame));
    worstMs = (std::max)(worstMs, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    ++submitted;
    // Short sleeps: a loaded runner (macOS CI) oversleeps a 16 ms frame period
    // badly; the count only proves the stream kept submitting during the start.
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  slow.join();
  EXPECT_GE(submitted, 5) << "the stream stopped submitting while another profile started";
  EXPECT_LT(worstMs, 50.0) << "a stream's submit waited " << worstMs << " ms behind another profile's encoder start";
  running->stop();
  starting->stop();
}

TEST(SharedGpuVideoEncoder, TwoStartsOfOneProfileStillShareOneEncoderWhenTheStartIsSlow) {
  std::atomic<bool> inStart{false};
  std::atomic<int> built{0};
  SharedGpuVideoEncoderPool pool([&]() -> std::unique_ptr<GpuVideoEncoder> {
    built++;
    return std::make_unique<SlowStartEncoder>(inStart, 300);
  });
  auto first = pool.createClient();
  auto second = pool.createClient();
  GpuVideoEncoderConfig profile;
  std::thread t([&] { EXPECT_TRUE(first->start(profile, [](const GpuEncodedChunk&) {})); });
  while (!inStart.load()) std::this_thread::yield();
  EXPECT_TRUE(second->start(profile, [](const GpuEncodedChunk&) {}));
  t.join();
  EXPECT_EQ(built.load(), 1) << "a second start of the same profile built its own encoder";
  first->stop();
  second->stop();
}

// #1684 / #538 (review of #1690): every destination shares the encoder, so the
// grid offset must be the SESSION's. This fake keeps one ProgramGridClock like
// MediaFoundationGpuVideoEncoder and emits each encoded slot (pictures and
// repeats) as a chunk numbered by its slot.
namespace {
class GridEncoder final : public GpuVideoEncoder {
 public:
  bool start(const GpuVideoEncoderConfig&, GpuEncodedChunkSink sink) override { sink_ = std::move(sink); running_ = true; return true; }
  bool submit(const GpuVideoEncoderFrame& frame) override {
    if (!running_) return false;
    clock_.observe(frame.frameNumber, frame.deliveryTimeline100ns, 60);
    const int64_t next = frame.frameNumber + clock_.offsetFor(frame.frameNumber, 60);
    const auto decision = programGridDecision(last_, next, 1, 120);
    if (decision.absorb) { ++absorbed; return true; }
    for (int64_t r = 0; r < decision.plan.repeats; ++r) emit(decision.plan.firstRepeatFrame + r);
    repeated += static_cast<uint64_t>(decision.plan.repeats);
    emit(next);
    last_ = next;
    return true;
  }
  void stop() override { running_ = false; }
  bool healthy() const override { return running_; }
  int programTickRate(const GpuVideoEncoderConfig&) const override { return 60; }
  bool appliesGridSlotOffset() const override { return true; }
  std::optional<int64_t> gridAnchorK100ns() const override { return clock_.anchorK100ns(); }
  uint64_t absorbedProgramFrames() const override { return absorbed; }
  uint64_t repeatedProgramFrames() const override { return repeated; }
  uint64_t absorbed = 0, repeated = 0;
 private:
  void emit(int64_t slot) {
    const uint8_t bytes[]{0, 0, 0, 1, 0x65, 0x88};
    GpuEncodedChunk chunk;
    chunk.data = bytes; chunk.size = sizeof(bytes); chunk.keyframe = true;
    chunk.frameNumber = slot; chunk.pts100ns = slot * 10'000'000LL / 60; chunk.timingValid = true;
    sink_(chunk);
  }
  ProgramGridClock clock_;
  GpuEncodedChunkSink sink_;
  int64_t last_ = 0;
  bool running_ = false;
};

struct Received {
  std::mutex mutex;
  std::vector<int64_t> slots;
  GpuEncodedChunkSink sink() {
    return [this](const GpuEncodedChunk& chunk) { std::lock_guard<std::mutex> lock(mutex); slots.push_back(chunk.frameNumber); };
  }
  bool continuous() {
    std::lock_guard<std::mutex> lock(mutex);
    for (size_t i = 1; i < slots.size(); ++i) if (slots[i] != slots[i - 1] + 1) return false;
    return !slots.empty();
  }
};

GpuVideoEncoderFrame gridFrame(int64_t f, int64_t lateSlots) {
  GpuVideoEncoderFrame frame;
  frame.frameNumber = f;
  frame.deliveryTimeline100ns = 5'000'000'000LL + (f + lateSlots) * 10'000'000LL / 60;
  return frame;
}
}  // namespace

// Two destinations submit every frame (the pool lets one through per frame,
// whichever comes first). The grid moves forward one slot and back: both get
// the SAME continuous grid, one repeat and one absorbed picture, whatever order
// they submit in. A third destination joins mid-session and gets a continuous
// grid from its first chunk; the first leaves and the others keep theirs.
TEST(SharedGpuVideoEncoder, DestinationsSharingAnEncoderGetOneContinuousSessionGrid) {
  GridEncoder* encoder = nullptr;
  SharedGpuVideoEncoderPool pool([&] { auto made = std::make_unique<GridEncoder>(); encoder = made.get(); return made; });
  GpuVideoEncoderConfig profile;
  profile.fps = 60;
  Received a, b, c;
  auto clientA = pool.createClient();
  auto clientB = pool.createClient();
  auto clientC = pool.createClient();
  ASSERT_TRUE(clientA->start(profile, a.sink()));
  ASSERT_TRUE(clientB->start(profile, b.sink()));
  const auto lateAt = [](int64_t f) { return f >= 40 && f < 90 ? 1 : 0; };
  for (int64_t f = 1; f <= 200; ++f) {
    if (f == 60) ASSERT_TRUE(clientC->start(profile, c.sink()));  // joins during the move
    if (f == 150) clientA->stop();                               // leaves
    // Alternate which destination submits first: the winner must not matter.
    auto& first = f % 2 ? clientB : clientA;
    auto& second = f % 2 ? clientA : clientB;
    if (f < 150 || &first != &clientA) ASSERT_TRUE(first->submit(gridFrame(f, lateAt(f))));
    if (f < 150 || &second != &clientA) ASSERT_TRUE(second->submit(gridFrame(f, lateAt(f))));
    if (f >= 60) ASSERT_TRUE(clientC->submit(gridFrame(f, lateAt(f))));
  }
  ASSERT_NE(encoder, nullptr);
  EXPECT_EQ(encoder->repeated, 1u);
  EXPECT_EQ(encoder->absorbed, 1u) << "alternating submitters must not cause extra absorbs or repeats";
  EXPECT_TRUE(a.continuous());
  EXPECT_TRUE(b.continuous());
  EXPECT_TRUE(c.continuous());
  EXPECT_EQ(clientB->gridAnchorK100ns(), clientC->gridAnchorK100ns()) << "one session anchor for every destination";
  EXPECT_TRUE(clientB->appliesGridSlotOffset());
  clientB->stop();
  clientC->stop();
}
