#include "modules/EncodedVideoTransportStream.h"
#include "modules/ProgramStreamClock.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdlib>
#include <map>
#include <optional>
#include <vector>

// #538 Slice 8: one Program stream clock at the mux boundary. Video PTS is the
// compositor frame number; AAC PTS is the shared encoder's sample count from a
// session anchor; both leave the core in ONE TS so FFmpeg never assigns time.

namespace {
using namespace corevideo::modules;

constexpr int kFps = 60;
constexpr int64_t kFrameTicks = 90000 / kFps;  // 1500

std::vector<uint8_t> fakeAdts() {
  // 7-byte ADTS header (AAC-LC, 48 kHz, stereo) + payload. Content is
  // irrelevant here: a muted block is just a different payload at the same time.
  return {0xff, 0xf1, 0x4c, 0x80, 0x02, 0x1f, 0xfc, 0x21, 0x10, 0x04};
}

struct PesTimes {
  std::vector<int64_t> video;
  std::vector<int64_t> audio;
};

int64_t readPts(const uint8_t* p) {
  return (int64_t((p[0] >> 1) & 7) << 30) | (int64_t(p[1]) << 22) |
         (int64_t(p[2] >> 1) << 15) | (int64_t(p[3]) << 7) | (p[4] >> 1);
}

// Walk 188-byte packets and collect the PTS of every PES start per PID.
void collect(const std::vector<uint8_t>& wire, PesTimes& times) {
  ASSERT_EQ(wire.size() % 188, size_t{0});
  for (size_t i = 0; i < wire.size(); i += 188) {
    ASSERT_EQ(wire[i], 0x47);
    const bool start = wire[i + 1] & 0x40;
    const int pid = ((wire[i + 1] & 0x1f) << 8) | wire[i + 2];
    if (!start || (pid != 0x100 && pid != 0x101)) continue;
    const size_t payload = i + 4 + ((wire[i + 3] & 0x20) ? 1 + wire[i + 4] : 0);
    ASSERT_EQ(wire[payload + 2], 1);
    (pid == 0x100 ? times.video : times.audio).push_back(readPts(&wire[payload + 9]));
  }
}

GpuEncodedChunk videoChunk(std::vector<uint8_t>& payload, int64_t frame, bool keyframe) {
  GpuEncodedChunk chunk;
  chunk.data = payload.data();
  chunk.size = payload.size();
  chunk.timingValid = true;
  chunk.keyframe = keyframe;
  chunk.frameNumber = frame;
  // Exactly MediaFoundationGpuVideoEncoder::processInput's stamp.
  chunk.pts100ns = chunk.dts100ns = frame * 10'000'000LL / kFps;
  return chunk;
}
}  // namespace

TEST(ProgramStreamClock, AnchorsOncePerSessionAndStampsBySampleCount) {
  ProgramStreamClock clock;
  ProgramAacPacket packet;
  packet.sampleIndex = 4096;
  clock.beginAudioBlock(0, 0);
  clock.stamp(packet);
  EXPECT_LT(packet.anchorFrameNumber, 0) << "no Program frame yet: no invented time";

  clock.observeProgramFrame(600, 0, true);
  clock.beginAudioBlock(2048, 0);
  clock.stamp(packet);
  ASSERT_EQ(packet.anchorFrameNumber, 600);
  ASSERT_EQ(packet.anchorSampleIndex, 2048);
  int64_t pts = 0;
  ASSERT_TRUE(programAudioPts100ns(packet, kFps, pts));
  EXPECT_EQ(pts, 100'000'000LL + 2048LL * 10'000'000 / 48'000);

  // Later video ticks, bursts, reconnects: the anchor never moves mid-session.
  clock.observeProgramFrame(9000, 0, true);
  clock.beginAudioBlock(999'999, 0);
  clock.stamp(packet);
  EXPECT_EQ(packet.anchorFrameNumber, 600);
  EXPECT_EQ(packet.anchorSampleIndex, 2048);

  // Only the end of the whole stream session re-anchors.
  clock.observeProgramFrame(0, 0, false);
  clock.observeProgramFrame(12000, 0, true);
  clock.beginAudioBlock(1'000'000, 0);
  clock.stamp(packet);
  EXPECT_EQ(packet.anchorFrameNumber, 12000);
  EXPECT_EQ(packet.anchorSampleIndex, 1'000'000);
}

// The anchor is sub-frame: the audio block's steady-clock time minus the
// latest frame's timeline time is carried, so the session relation does not
// depend on which frame happened to be latest when audio first arrived.
TEST(ProgramStreamClock, AnchorCarriesTheSubFrameTimelineOffset) {
  for (const int64_t audioLate100ns : {int64_t{0}, int64_t{41'000}, int64_t{166'000}}) {
    ProgramStreamClock clock;
    // Frame 600 was delivered at timeline 5 s; the first PCM block's timeline
    // is 4.1 ms / 16.6 ms later, still before the next frame is observed.
    clock.observeProgramFrame(600, 50'000'000, true);
    clock.beginAudioBlock(0, 50'000'000 + audioLate100ns);
    ProgramAacPacket packet;
    packet.sampleIndex = 48'000;  // one second of samples later
    clock.stamp(packet);
    int64_t pts = 0;
    ASSERT_TRUE(programAudioPts100ns(packet, kFps, pts));
    EXPECT_EQ(pts, 600LL * 10'000'000 / kFps + audioLate100ns + 10'000'000);
  }
  // Missing timeline evidence falls back to the frame boundary, never garbage.
  ProgramStreamClock clock;
  clock.observeProgramFrame(600, 0, true);
  clock.beginAudioBlock(0, 50'000'000);
  ProgramAacPacket packet;
  clock.stamp(packet);
  EXPECT_EQ(packet.anchorOffset100ns, 0);
}

TEST(EncodedVideoTransportStream, AudioPidSharesTheVideoEpochAndDeclaresAdtsAac) {
  EncodedVideoTransportStream stream(EncodedVideoTransportStream::Codec::H264, true);
  const auto adts = fakeAdts();
  std::vector<uint8_t> wire;
  EXPECT_FALSE(stream.packetizeAudio(adts.data(), adts.size(), 100'000'000, wire))
      << "no epoch yet: audio cannot open the stream";
  stream.begin(100'000'000, wire);
  ASSERT_EQ(wire.size(), size_t{2 * 188});
  EXPECT_EQ(wire[188 + 5 + 2], 23) << "PMT section carries two elementary streams";
  EXPECT_EQ(wire[188 + 5 + 17], 0x0f) << "second stream_type: ADTS AAC";
  EXPECT_FALSE(stream.packetizeAudio(adts.data(), adts.size(), 99'999'999, wire)) << "before epoch";
  ASSERT_TRUE(stream.packetizeAudio(adts.data(), adts.size(), 100'213'333, wire));
  PesTimes times;
  collect(wire, times);
  ASSERT_EQ(times.audio.size(), size_t{1});
  EXPECT_EQ(times.audio[0], 1920);
  EXPECT_FALSE(stream.packetizeAudio(adts.data(), adts.size(), 100'213'333, wire)) << "not monotonic";
}

// Acceptance 7: the single TS FFmpeg reads carries monotonically increasing
// PTS on both PIDs from the core's session clock, and neither a mute gap nor a
// video dropout produces a jump FFmpeg could treat as wall-time catch-up.
TEST(ProgramStreamClock, UnifiedTransportStaysMonotonicThroughMuteAndVideoDropout) {
  ProgramStreamClock clock;
  EncodedVideoTransportStream stream(EncodedVideoTransportStream::Codec::H264, true);
  std::vector<uint8_t> idr{0, 0, 0, 1, 0x65, 0x88, 0x84, 0x21};
  std::vector<uint8_t> inter{0, 0, 0, 1, 0x41, 0x9a, 0x02};
  const auto adts = fakeAdts();
  std::vector<uint8_t> wire;
  PesTimes times;

  int64_t acceptedSamples = 0;
  int64_t nextPacketSample = 0;
  bool begun = false;
  // 20 s of Program at 60 fps; the audio worker delivers a 960-sample block
  // every 20 ms. Frames 400..459 never reach the encoder (a one-second source
  // video dropout / encoder skip). Blocks 300..399 are an explicit mute: the
  // core feeds exact silent samples, so the sample count simply continues.
  for (int64_t frame = 1; frame <= 20 * kFps; ++frame) {
    clock.observeProgramFrame(frame, 0, true);
    const bool dropped = frame >= 400 && frame < 460;
    if (!dropped) {
      auto chunk = videoChunk(frame % 120 == 1 ? idr : inter, frame, frame % 120 == 1);
      if (!begun) {
        stream.begin(chunk.dts100ns, wire);
        collect(wire, times);
        begun = true;
      }
      ASSERT_TRUE(stream.packetize(chunk, wire));
      collect(wire, times);
    }
    // Audio blocks land on a different (50 Hz) cadence from video.
    while (acceptedSamples * kFps < frame * 48'000LL) {
      clock.beginAudioBlock(acceptedSamples, 0);
      acceptedSamples += 960;  // muted or not: 960 exact samples per block
      for (; nextPacketSample + 1024 <= acceptedSamples; nextPacketSample += 1024) {
        ProgramAacPacket packet;
        packet.adts = adts;
        packet.sampleIndex = nextPacketSample;
        clock.stamp(packet);
        int64_t pts = 0;
        ASSERT_TRUE(programAudioPts100ns(packet, kFps, pts));
        if (!stream.packetizeAudio(packet.adts.data(), packet.adts.size(), pts, wire)) continue;
        collect(wire, times);
      }
    }
  }

  ASSERT_GT(times.video.size(), size_t{1000});
  ASSERT_GT(times.audio.size(), size_t{900});
  std::map<int64_t, int> videoSteps;
  for (size_t i = 1; i < times.video.size(); ++i) {
    ASSERT_GT(times.video[i], times.video[i - 1]);
    ++videoSteps[times.video[i] - times.video[i - 1]];
  }
  // Every step is one frame except the dropout, which preserves the exact
  // missing duration (61 frame slots) instead of collapsing or catching up.
  ASSERT_EQ(videoSteps.size(), size_t{2});
  EXPECT_EQ(videoSteps.begin()->first, kFrameTicks);
  EXPECT_EQ(videoSteps.rbegin()->first, 61 * kFrameTicks);
  EXPECT_EQ(videoSteps.rbegin()->second, 1);
  for (size_t i = 1; i < times.audio.size(); ++i) {
    const int64_t step = times.audio[i] - times.audio[i - 1];
    // 1024 samples = 1920 ticks at 90 kHz; ±1 is 100 ns → 90 kHz rounding.
    ASSERT_LE(std::llabs(step - 1920), 1) << "audio packet " << i << " jumped across mute/dropout";
  }
  // One clock: the session anchored sample 0 to frame 1 (TS time 0), so the
  // packet starting at 8 s of samples (index 375 x 1024 = 384000) sits exactly
  // on frame 481's time, across the mute - and 16 s likewise, after the dropout.
  EXPECT_EQ(times.audio.front(), 0);
  EXPECT_LE(std::llabs(times.audio.at(375) - 480 * kFrameTicks), 1);
  EXPECT_LE(std::llabs(times.audio.at(750) - 960 * kFrameTicks), 1);
}

// A destination reconnect is a new FFmpeg process with a new TS epoch; the
// session clock underneath is untouched, so the A/V relation is identical.
TEST(ProgramStreamClock, ReconnectKeepsTheSessionRelationBetweenAudioAndVideo) {
  ProgramStreamClock clock;
  clock.observeProgramFrame(300, 0, true);
  clock.beginAudioBlock(0, 0);
  const auto adts = fakeAdts();
  std::vector<uint8_t> idr{0, 0, 0, 1, 0x65, 0x88, 0x84, 0x21};

  auto relation = [&](int64_t firstFrame) {
    EncodedVideoTransportStream stream(EncodedVideoTransportStream::Codec::H264, true);
    std::vector<uint8_t> wire;
    PesTimes times;
    auto chunk = videoChunk(idr, firstFrame, true);
    stream.begin(chunk.dts100ns, wire);
    // Audio for the same Program instant as the IDR: (firstFrame - 300) frames
    // after the anchor, i.e. that many 800-sample frame slots.
    ProgramAacPacket packet;
    packet.adts = adts;
    packet.sampleIndex = (firstFrame - 300) * 800;
    clock.stamp(packet);
    int64_t pts = 0;
    EXPECT_TRUE(programAudioPts100ns(packet, kFps, pts));
    EXPECT_TRUE(stream.packetizeAudio(packet.adts.data(), packet.adts.size(), pts, wire));
    collect(wire, times);
    EXPECT_TRUE(stream.packetize(chunk, wire));
    collect(wire, times);
    return times.audio.at(0) - times.video.at(0);
  };
  EXPECT_EQ(relation(900), 0);
  EXPECT_EQ(relation(54'000), 0) << "15 minutes later, a fresh process: same relation";
}

// Frame numbers count rendered frames; the delivery grid counts slots. A render
// stall moves K = timeline - frame/fps by whole slots, and only then.
TEST(ProgramSlotClock, RecordsOnlyWholeSlotStepsInTheDeliveryGrid) {
  ProgramSlotClock clock;
  EXPECT_FALSE(clock.kFor(10).has_value());
  const int64_t slot = 10'000'000LL / kFps;
  const int64_t base = 50'000'000;
  for (int64_t f = 1; f <= 26; ++f) clock.observe(f, base + f * slot, kFps);
  // Frame 27 is delivered 6 slots late (slots 27..32 carried no new frame).
  for (int64_t f = 27; f <= 40; ++f) clock.observe(f, base + (f + 6) * slot + (f % 3) * 1000, kFps);
  EXPECT_EQ(*clock.kFor(20), base);
  EXPECT_EQ(slotsSinceAnchor(*clock.kFor(30), base, kFps), 6);
  EXPECT_EQ(slotsSinceAnchor(*clock.kFor(26), base, kFps), 0);
  // A frame encoded (live) before it is delivered uses the newest known step.
  EXPECT_EQ(slotsSinceAnchor(*clock.kFor(45), base, kFps), 6);
}

// The measured defect (2026-09-30): the audio anchor was taken at frame 18, a
// 6-slot render stall followed, and the stream's video sat 100 ms early against
// its audio for the rest of the session. With the slot correction the frame
// delivered at wall time T and the audio sample for T get the same PTS.
TEST(ProgramSlotClock, ARenderStallAfterTheAnchorBecomesAVideoGapNotAnAvOffset) {
  ProgramStreamClock streamClock;
  ProgramSlotClock slots;
  const int64_t slot = 10'000'000LL / kFps;
  const int64_t base = 90'000'000;
  auto timelineOf = [&](int64_t frame) { return base + (frame + (frame >= 27 ? 6 : 0)) * slot; };
  for (int64_t f = 1; f <= 18; ++f) {
    streamClock.observeProgramFrame(f, timelineOf(f), true);
    slots.observe(f, timelineOf(f), kFps);
  }
  streamClock.beginAudioBlock(0, timelineOf(18));  // anchor: sample 0 at frame 18's time
  ProgramAacPacket anchorProbe;
  streamClock.stamp(anchorProbe);
  const auto k0 = anchorK100ns(anchorProbe, kFps);
  ASSERT_TRUE(k0.has_value());
  for (int64_t f = 19; f <= 200; ++f) slots.observe(f, timelineOf(f), kFps);

  // Frame 120 is delivered at timelineOf(120); the audio sample at that instant
  // is (timelineOf(120) - timelineOf(18)) * 48 kHz after the anchor.
  const int64_t frame = 120;
  const int64_t videoPts = frame * 10'000'000LL / kFps;
  const int64_t corrected = (frame + slotsSinceAnchor(*slots.kFor(frame), *k0, kFps)) * 10'000'000LL / kFps;
  ProgramAacPacket packet;
  streamClock.stamp(packet);
  packet.sampleIndex = (timelineOf(frame) - timelineOf(18)) * 48'000 / 10'000'000LL;
  int64_t audioPts = 0;
  ASSERT_TRUE(programAudioPts100ns(packet, kFps, audioPts));
  // One audio sample (~208 hns) of truncation from the sample index.
  EXPECT_GE(std::llabs(videoPts - audioPts), 6 * slot - 250) << "uncorrected: the measured 100 ms offset";
  EXPECT_LE(std::llabs(corrected - audioPts), 250) << "corrected: same instant, same PTS";
}

// 30 on 60: every even tick, whatever order the odd ones arrive in; a lost even
// tick moves the pick to the odd one after it; a repeated frame is not a second
// picture; a restarted clock is not stuck behind the old one.
TEST(ProgramCadenceDecimator, PicksOnePictureForEachDestinationPeriodOfTheTickGrid) {
  ProgramCadenceDecimator cadence;
  std::vector<int64_t> picked;
  for (const int64_t tick : {100, 101, 102, 102, 103, 104, 105, 107, 108, 109, 110, 117, 118}) {
    if (cadence.shouldEncode(tick, 60, 30)) picked.push_back(tick);
  }
  EXPECT_EQ(picked, (std::vector<int64_t>{100, 102, 104, 107, 108, 110, 117, 118}));
  EXPECT_TRUE(cadence.shouldEncode(4, 60, 30)) << "the clock restarted";
  cadence.reset();
  EXPECT_TRUE(cadence.shouldEncode(4, 60, 30)) << "a new encoder session takes its first frame";
}

TEST(ProgramCadenceDecimator, NonIntegerRatiosKeepTheDestinationRate) {
  for (const int fps : {24, 25, 30, 50, 60}) {
    ProgramCadenceDecimator cadence;
    int picked = 0;
    for (int64_t tick = 6000; tick < 6600; ++tick) picked += cadence.shouldEncode(tick, 60, fps) ? 1 : 0;
    EXPECT_NEAR(picked, fps * 10, 1) << fps << " fps over 10 s";
  }
}

// At a destination rate equal to the Program clock, every new tick is a
// picture: repeats are refused, a skipped tick is an honest hole, and wall
// time plays no part - a late tick and the one right behind it are both kept.
TEST(ProgramCadenceDecimator, AtTheProgramRateKeepsEveryNewTickAndRefusesRepeats) {
  ProgramCadenceDecimator cadence;
  std::vector<int64_t> picked;
  for (const int64_t tick : {100, 101, 101, 102, 104, 105, 105, 106}) {
    if (cadence.shouldEncode(tick, kProgramTickRate, kProgramTickRate)) picked.push_back(tick);
  }
  EXPECT_EQ(picked, (std::vector<int64_t>{100, 101, 102, 104, 105, 106}));
}

// Which pacer picks a destination's pictures (mac 1.0.0 measurement A: the
// wall pacer refused up to 152 of 1800 frames at 60 fps on the 60 Hz Program).
TEST(StreamVideoPacing, ProgramTicksPickThePicturesWheneverTheTickIsTheTimestamp) {
  // GPU-direct below the Program rate: the tick grid, as before.
  EXPECT_EQ(chooseStreamVideoPacing(true, kProgramTickRate, 30, true), StreamVideoPacing::ProgramTicks);
  EXPECT_EQ(chooseStreamVideoPacing(true, kProgramTickRate, 30, false), StreamVideoPacing::ProgramTicks);
  // GPU-direct AT the Program rate with a real Program tick (Metal): the
  // encoder stamps that tick, so each new tick is a picture.
  EXPECT_EQ(chooseStreamVideoPacing(true, kProgramTickRate, kProgramTickRate, true),
            StreamVideoPacing::ProgramTicks);
  // No Program tick on the frame (D3D11 counts renders in frameNumber): wall.
  EXPECT_EQ(chooseStreamVideoPacing(true, kProgramTickRate, kProgramTickRate, false),
            StreamVideoPacing::WallClock);
  // An encoder timed by the destination fps (MediaFoundation reports fps as
  // its tick rate): its "ticks" are not the Program clock, so a 30 fps
  // destination there must never take every 60 Hz frame.
  EXPECT_EQ(chooseStreamVideoPacing(true, 30, 30, true), StreamVideoPacing::WallClock);
  // The raw path: FFmpeg stamps N/fps, so only the wall pacer may decide.
  EXPECT_EQ(chooseStreamVideoPacing(false, kProgramTickRate, kProgramTickRate, true),
            StreamVideoPacing::WallClock);
  EXPECT_EQ(chooseStreamVideoPacing(false, kProgramTickRate, 30, true), StreamVideoPacing::WallClock);
}

// The anchor is taken in Program TICKS, the unit the pictures are stamped in.
TEST(ProgramStreamClock, AProgramFrameAnchorsOnItsTickNotItsFrameNumber) {
  ProgramStreamClock clock;
  ProgramFrame frame;
  frame.frameNumber = 500;
  frame.programTick = 612;  // 112 slots were skipped before the stream started
  clock.observeProgramFrame(&frame, true);
  clock.beginAudioBlock(0, 0);
  ProgramAacPacket packet;
  clock.stamp(packet);
  EXPECT_EQ(packet.anchorFrameNumber, 612);
  // Windows frames carry no tick: the frame number, as before.
  ProgramStreamClock windows;
  frame.programTick = 0;
  windows.observeProgramFrame(&frame, true);
  windows.beginAudioBlock(0, 0);
  windows.stamp(packet);
  EXPECT_EQ(packet.anchorFrameNumber, 500);
}

// #1684 / #538 (coordinator decisions 2026-12-28): ONE delivery grid per encoder
// session, shared by every destination.
namespace {
constexpr int kGridFps = 60;
constexpr int64_t kSlot = 10'000'000LL / kGridFps;
// Frame f's delivery deadline: on the grid, plus `lateSlots` (a stall's lateness).
int64_t deadline(int64_t f, int64_t lateSlots) { return 5'000'000'000LL + f * kSlot + lateSlots * kSlot; }
}  // namespace

TEST(ProgramGridClock, AnchorsOnTheFirstBufferedFrameAndFollowsTheGridBothWays) {
  corevideo::modules::ProgramGridClock clock;
  EXPECT_FALSE(clock.anchorK100ns().has_value());
  clock.observe(1, 0, kGridFps);  // unbuffered: ignored
  EXPECT_FALSE(clock.anchorK100ns().has_value());
  for (int64_t f = 1; f <= 30; ++f) clock.observe(f, deadline(f, 0), kGridFps);
  ASSERT_TRUE(clock.anchorK100ns().has_value());
  EXPECT_EQ(clock.offsetFor(30, kGridFps), 0);
  for (int64_t f = 31; f <= 60; ++f) clock.observe(f, deadline(f, 1), kGridFps);  // one slot late
  EXPECT_EQ(clock.offsetFor(45, kGridFps), 1);
  for (int64_t f = 61; f <= 90; ++f) clock.observe(f, deadline(f, 0), kGridFps);  // recovered
  EXPECT_EQ(clock.offsetFor(80, kGridFps), 0) << "the offset follows the grid back (never a permanent shift)";
  clock.reset();
  EXPECT_FALSE(clock.anchorK100ns().has_value());
}

// Two destinations share one encoder session through a grid move forward and
// back. The encoded grid is ONE continuous grid (repeats forward, an absorbed
// picture back); each destination adds only the constant between the session
// anchor and its own audio anchor. Destination B anchored its audio while the
// grid was one slot late (it joined mid-move). Both A/V offsets end at 0.
TEST(ProgramGridClock, TwoDestinationsShareOneContinuousGridAndBothEndInSync) {
  corevideo::modules::ProgramGridClock session;
  std::vector<int64_t> encoded;  // the session's encoded slots (pictures and repeats)
  int64_t last = 0, repeats = 0, absorbed = 0;
  std::optional<int64_t> anchorA, anchorB;  // each destination's audio anchor K
  const auto lateAt = [](int64_t f) { return f >= 40 && f < 90 ? 1 : 0; };
  for (int64_t f = 1; f <= 150; ++f) {
    session.observe(f, deadline(f, lateAt(f)), kGridFps);
    const int64_t k = deadline(f, lateAt(f)) - f * kSlot;
    if (f == 5) anchorA = k;   // A anchored before the move
    if (f == 50) anchorB = k;  // B anchored during it
    const int64_t next = f + session.offsetFor(f, kGridFps);
    const auto decision = corevideo::modules::programGridDecision(last, next, 1, 120);
    if (decision.absorb) { ++absorbed; continue; }
    for (int64_t r = 0; r < decision.plan.repeats; ++r) encoded.push_back(decision.plan.firstRepeatFrame + r);
    repeats += decision.plan.repeats;
    encoded.push_back(next);
    last = next;
  }
  for (size_t i = 1; i < encoded.size(); ++i) ASSERT_EQ(encoded[i], encoded[i - 1] + 1) << "a hole in the shared grid";
  EXPECT_EQ(repeats, 1);
  EXPECT_EQ(absorbed, 1);
  const auto sessionK = *session.anchorK100ns();
  const int64_t constA = corevideo::modules::slotsSinceAnchor(sessionK, *anchorA, kGridFps);
  const int64_t constB = corevideo::modules::slotsSinceAnchor(sessionK, *anchorB, kGridFps);
  EXPECT_EQ(constA, 0);
  EXPECT_EQ(constB, -1);
  // The last frame's video slot at each destination against where its audio is
  // (#538: frame + slots(K now - that destination's anchor)).
  const int64_t f = 150, kNow = deadline(f, 0) - f * kSlot;
  const int64_t videoSlot = f + session.offsetFor(f, kGridFps);
  EXPECT_EQ(videoSlot + constA - (f + corevideo::modules::slotsSinceAnchor(kNow, *anchorA, kGridFps)), 0);
  EXPECT_EQ(videoSlot + constB - (f + corevideo::modules::slotsSinceAnchor(kNow, *anchorB, kGridFps)), 0);
}

// #1690 follow-up: a destination's constant offset to its encoder's session grid
// (what the stream sender applies; its sink thread touches nothing else).
TEST(SessionGridShift, LatchesOncePerRunAndOnlyOnTheGridPath) {
  corevideo::modules::SessionGridShift shift;
  constexpr int64_t kSlot = 10'000'000LL / 60;
  // Not a grid session (VideoToolbox, or no GPU encoder): never a shift.
  shift.beginRun(false);
  shift.noteSessionAnchor(1000);
  EXPECT_FALSE(shift.needsSessionAnchor());
  EXPECT_FALSE(shift.shiftSlots(1000, 60).has_value());
  // A grid session: nothing until both anchors exist, then one latched value.
  shift.beginRun(true);
  EXPECT_TRUE(shift.needsSessionAnchor());
  EXPECT_FALSE(shift.shiftSlots(1000, 60).has_value()) << "no session anchor yet";
  shift.noteSessionAnchor(1000);
  EXPECT_FALSE(shift.needsSessionAnchor());
  EXPECT_FALSE(shift.shiftSlots(corevideo::modules::SessionGridShift::kNone, 60).has_value()) << "no audio anchor yet";
  EXPECT_EQ(shift.shiftSlots(1000 + kSlot, 60), -1);  // this destination anchored one slot late
  EXPECT_EQ(shift.shiftSlots(1000 + 5 * kSlot, 60), -1) << "latched: a later anchor never re-times a running stream";
  // One announcement per run (the latch's log line), again after a restart.
  EXPECT_TRUE(shift.takeAnnouncement());
  EXPECT_FALSE(shift.takeAnnouncement());
  shift.beginRun(true);
  EXPECT_TRUE(shift.takeAnnouncement());
}

// A stream stopped and restarted on the same sender: the constant is recomputed
// from the NEW run's anchors, never the previous run's.
TEST(SessionGridShift, ARestartedStreamRecomputesFromItsNewAnchors) {
  corevideo::modules::SessionGridShift shift;
  constexpr int64_t kSlot = 10'000'000LL / 60;
  shift.beginRun(true);
  shift.noteSessionAnchor(5000);
  ASSERT_EQ(shift.shiftSlots(5000 + 2 * kSlot, 60), -2);
  shift.beginRun(true);  // stop, then start again
  EXPECT_TRUE(shift.needsSessionAnchor());
  EXPECT_FALSE(shift.shiftSlots(5000 + 2 * kSlot, 60).has_value()) << "the previous run's latch carried over";
  shift.noteSessionAnchor(9000);
  EXPECT_EQ(shift.shiftSlots(9000, 60), 0);
}
