// Remote multiview spike (set-multiview-output): the pure rules, the output's
// loud failure when the multiview is not rendering, and the core RPC/snapshot
// seam. Portable: no GPU, no FFmpeg. The hardware measurement harness is
// MultiviewSrtSpikeTest.cpp. docs/reference/remote-multiview-spike.md.
#include "core/MediaCore.h"
#include "core/Protocol.h"
#include "modules/AnnexBAudPlacement.h"
#include "modules/EncodedVideoTransportStream.h"
#include "modules/Interfaces.h"
#include "modules/MultiviewEncodeTap.h"
#include "modules/MultiviewEncodeTapSet.h"
#include "modules/MultiviewOutputPolicy.h"
#include "modules/MultiviewSrtOutput.h"
#include "modules/OutputFfmpegProcess.h"
#include "rpc/Json.h"
#include "rpc/JsonRpcServer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <mutex>
#include <fstream>
#include <iterator>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace modules = corevideo::modules;
using corevideo::rpc::Json;

namespace {

modules::MultiviewOutputRequest validRequest() {
  modules::MultiviewOutputRequest request;
  request.enabled = true;
  request.url = "srt://203.0.113.7:9000?mode=caller&latency=120000";
  request.bitrateKbps = 4000;
  request.fps = 30;
  return request;
}

}  // namespace

TEST(MultiviewOutputPolicy, AcceptsASrtCallerUrlAndDisableWithoutUrl) {
  EXPECT_TRUE(modules::validateMultiviewOutputRequest(validRequest()).ok);
  modules::MultiviewOutputRequest off;
  off.enabled = false;
  EXPECT_TRUE(modules::validateMultiviewOutputRequest(off).ok) << "disable needs no url";
}

TEST(MultiviewOutputPolicy, RefusesEveryUnsafeOrUnsupportedRequestByName) {
  const auto reasonFor = [](auto edit) {
    auto request = validRequest();
    edit(request);
    return modules::validateMultiviewOutputRequest(request).reason;
  };
  EXPECT_EQ(reasonFor([](auto& r) { r.url.clear(); }), "missing-url");
  EXPECT_EQ(reasonFor([](auto& r) { r.url = "rtmp://a/b"; }), "unsupported-protocol");
  EXPECT_EQ(reasonFor([](auto& r) { r.url = "srt://:9000"; }), "invalid-url");
  // Anything that could close the quoted FFmpeg argument is refused, not escaped.
  EXPECT_EQ(reasonFor([](auto& r) { r.url = "srt://h:1\" -f null x"; }), "invalid-url");
  EXPECT_EQ(reasonFor([](auto& r) { r.url = "srt://h:1 -y"; }), "invalid-url");
  EXPECT_EQ(reasonFor([](auto& r) { r.url = "srt://h:1\\x"; }), "invalid-url");
  EXPECT_EQ(reasonFor([](auto& r) { r.url = std::string("srt://h:1?x=\x01"); }), "invalid-url");
  EXPECT_EQ(reasonFor([](auto& r) { r.url = "srt://" + std::string(1100, 'a'); }), "invalid-url");
  EXPECT_EQ(reasonFor([](auto& r) { r.bitrateKbps = 100; }), "invalid-bitrate");
  EXPECT_EQ(reasonFor([](auto& r) { r.bitrateKbps = 50000; }), "invalid-bitrate");
  EXPECT_EQ(reasonFor([](auto& r) { r.fps = 5; }), "invalid-fps");
  EXPECT_EQ(reasonFor([](auto& r) { r.fps = 120; }), "invalid-fps");
  EXPECT_EQ(reasonFor([](auto& r) { r.width = 1921; }), "invalid-size");
}

TEST(MultiviewOutputPolicy, RedactsPassphraseAndStreamIdEverywhere) {
  const auto redacted = modules::redactMultiviewOutputUrl(
      "srt://h:1?passphrase=secret123456&streamid=room&latency=20000");
  EXPECT_EQ(redacted.find("secret"), std::string::npos);
  EXPECT_EQ(redacted.find("room"), std::string::npos);
  EXPECT_NE(redacted.find("latency=20000"), std::string::npos);
}

TEST(MultiviewOutputPolicy, MuxerArgvOnlyCopiesAndFlushesEveryPacket) {
  const auto argv = modules::buildMultiviewSrtMuxArgv("ffmpeg.exe", "srt://h:1?mode=caller", 30);
  const auto has = [&](const std::string& a, const std::string& b) {
    for (size_t i = 0; i + 1 < argv.size(); ++i) if (argv[i] == a && argv[i + 1] == b) return true;
    return false;
  };
  EXPECT_TRUE(has("-c:v", "copy")) << "FFmpeg must never re-encode the hardware bitstream";
  EXPECT_TRUE(has("-f", "h264"));
  EXPECT_TRUE(has("-flush_packets", "1"));
  EXPECT_TRUE(has("-muxdelay", "0"));
  EXPECT_TRUE(has("-use_wallclock_as_timestamps", "1"));
  EXPECT_TRUE(has("-r", "30"));
  EXPECT_EQ(argv.back(), "srt://h:1?mode=caller&pkt_size=1316");
  EXPECT_EQ(modules::buildMultiviewSrtMuxArgv("f", "srt://h:1", 30).back(), "srt://h:1?pkt_size=1316");
  EXPECT_EQ(modules::buildMultiviewSrtMuxArgv("f", "srt://h:1?pkt_size=1456", 30).back(), "srt://h:1?pkt_size=1456");
  EXPECT_EQ(modules::quoteMultiviewArgv({"a b", "c", "/c", ""}), "\"a b\" c /c \"\"");
}

TEST(AnnexBAudPlacement, MovesTheLeadingH264AudToTheEnd) {
  const std::vector<uint8_t> au{0, 0, 0, 1, 0x09, 0x10, 0, 0, 0, 1, 0x65, 0xAA};
  const auto out = modules::moveLeadingAudToEnd(au.data(), au.size(), modules::AnnexBCodec::H264);
  const std::vector<uint8_t> expected{0, 0, 0, 1, 0x65, 0xAA, 0, 0, 0, 1, 0x09, 0xF0};
  EXPECT_TRUE(out == expected);
  // A 3-byte start code before the next NAL, and no leading AUD at all.
  const std::vector<uint8_t> short3{0, 0, 1, 0x09, 0x30, 0, 0, 1, 0x41, 0xBB};
  const auto moved3 = modules::moveLeadingAudToEnd(short3.data(), short3.size(), modules::AnnexBCodec::H264);
  EXPECT_TRUE((std::vector<uint8_t>(moved3.begin(), moved3.begin() + 5) == std::vector<uint8_t>{0, 0, 1, 0x41, 0xBB}));
  const std::vector<uint8_t> bare{0, 0, 0, 1, 0x41, 0xBB};
  const auto closed = modules::moveLeadingAudToEnd(bare.data(), bare.size(), modules::AnnexBCodec::H264);
  EXPECT_EQ(closed.size(), bare.size() + 6);
  EXPECT_TRUE(std::equal(bare.begin(), bare.end(), closed.begin()));
}

TEST(AnnexBAudPlacement, MovesTheLeadingHevcAudToTheEnd) {
  const std::vector<uint8_t> au{0, 0, 0, 1, 0x46, 0x01, 0x10, 0, 0, 0, 1, 0x02, 0x01, 0xAA};
  const auto out = modules::moveLeadingAudToEnd(au.data(), au.size(), modules::AnnexBCodec::Hevc);
  const std::vector<uint8_t> expected{0, 0, 0, 1, 0x02, 0x01, 0xAA, 0, 0, 0, 1, 0x46, 0x01, 0x50};
  EXPECT_TRUE(out == expected);
}

// The proof the shipping bytes change ONLY by AUD placement: across a whole
// stream, the concatenation equals the encoder's with its first delimiter
// removed and one generic delimiter after the last picture, once every
// per-picture delimiter is normalised to the generic one.
TEST(AnnexBAudPlacement, AStreamChangesOnlyByWhereEachDelimiterSits) {
  std::vector<std::vector<uint8_t>> units;
  for (int i = 0; i < 6; ++i) {
    const uint8_t type = i % 3 == 0 ? 0x10 : 0x30;  // I then P pictures, differing primary_pic_type
    std::vector<uint8_t> au{0, 0, 0, 1, 0x09, type};
    if (i % 3 == 0) au.insert(au.end(), {0, 0, 0, 1, 0x67, 0x42, 0, 0, 0, 1, 0x68, 0xCE});
    au.insert(au.end(), {0, 0, 0, 1, static_cast<uint8_t>(i % 3 == 0 ? 0x65 : 0x41), static_cast<uint8_t>(0x80 + i)});
    units.push_back(au);
  }
  std::vector<uint8_t> original, moved;
  for (const auto& au : units) {
    std::vector<uint8_t> generic = au;
    generic[5] = 0xF0;
    original.insert(original.end(), generic.begin(), generic.end());
    const auto out = modules::moveLeadingAudToEnd(au.data(), au.size(), modules::AnnexBCodec::H264);
    moved.insert(moved.end(), out.begin(), out.end());
  }
  std::vector<uint8_t> expected(original.begin() + 6, original.end());
  expected.insert(expected.end(), {0, 0, 0, 1, 0x09, 0xF0});
  EXPECT_TRUE(moved == expected);
  modules::AnnexBCodec codec;
  EXPECT_TRUE(modules::annexBCodecFromName("h264", codec));
  EXPECT_TRUE(modules::annexBCodecFromName("hevc", codec) && codec == modules::AnnexBCodec::Hevc);
  EXPECT_FALSE(modules::annexBCodecFromName("av1", codec)) << "AV1 is OBUs, never Annex-B";
}

namespace {

// The payloads of the video PES packets (PID 0x100) in a TS byte stream.
std::vector<std::vector<uint8_t>> videoPesPayloads(const std::vector<uint8_t>& ts) {
  std::vector<std::vector<uint8_t>> pes;
  for (size_t at = 0; at + 188 <= ts.size(); at += 188) {
    const uint8_t* p = ts.data() + at;
    if (p[0] != 0x47 || (((p[1] & 0x1F) << 8) | p[2]) != 0x100) continue;
    size_t offset = 4;
    if (p[3] & 0x20) offset += 1 + p[4];
    if (p[3] & 0x10) {
      if (p[1] & 0x40) {
        pes.emplace_back();
        offset += 9 + p[offset + 8];  // PES header + header_data_length
      }
      if (!pes.empty() && offset < 188) pes.back().insert(pes.back().end(), p + offset, p + 188);
    }
  }
  return pes;
}

// H.264 AUD positions in an Annex-B payload.
std::vector<size_t> audPositions(const std::vector<uint8_t>& payload) {
  std::vector<size_t> found;
  for (size_t i = 0; i + 3 < payload.size(); ++i)
    if (payload[i] == 0 && payload[i + 1] == 0 && payload[i + 2] == 1 && (payload[i + 3] & 0x1F) == 9) found.push_back(i);
  return found;
}

std::vector<std::vector<uint8_t>> shippingAccessUnits() {
  std::vector<std::vector<uint8_t>> units;
  for (int i = 0; i < 4; ++i) {
    std::vector<uint8_t> au{0, 0, 0, 1, 0x09, 0xF0, 0, 0, 0, 1, static_cast<uint8_t>(i == 0 ? 0x65 : 0x41)};
    au.insert(au.end(), 40, static_cast<uint8_t>(0x80 + i));
    units.push_back(au);
  }
  return units;
}

std::vector<std::vector<uint8_t>> packetizeShipping(bool audAtEndRequested) {
  corevideo::modules::EncodedVideoTransportStream transport(corevideo::modules::EncodedVideoTransportStream::Codec::H264);
  std::vector<uint8_t> ts, wire;
  int64_t n = 0;
  for (const auto& au : shippingAccessUnits()) {
    // Exactly what the shipping bitstream writer does for H.264 (envelope).
    const auto bytes = modules::prepareFfmpegBitstream(au.data(), au.size(), "h264", audAtEndRequested, true);
    modules::GpuEncodedChunk chunk;
    chunk.data = bytes.data();
    chunk.size = bytes.size();
    chunk.keyframe = n == 0;
    chunk.pts100ns = chunk.dts100ns = n * 333333;
    chunk.timingValid = true;
    ++n;
    EXPECT_TRUE(transport.packetize(chunk, wire));
    ts.insert(ts.end(), wire.begin(), wire.end());
  }
  return videoPesPayloads(ts);
}

}  // namespace

// Review of #1473, round 2: with COREVIDEO_GPU_ENCODE_AUD_AT_END=1 the shipping
// H.264 path must still be conformant through the REAL TS wrapper: every PES
// opens with exactly one AUD and holds no other (no AUD + picture + AUD empty
// access unit, no delimiter of the next picture under this picture's PTS).
TEST(AnnexBAudPlacement, TheShippingTsEnvelopeStaysConformantWithTheFlagOn) {
  for (const bool requested : {false, true}) {
    const auto pes = packetizeShipping(requested);
    ASSERT_EQ(pes.size(), 4u);
    for (size_t i = 0; i < pes.size(); ++i) {
      const auto auds = audPositions(pes[i]);
      ASSERT_EQ(auds.size(), 1u) << "PES " << i << " requested=" << requested;
      EXPECT_LE(auds[0], 1u) << "the AUD must open the PES";
    }
  }
  EXPECT_FALSE(modules::audAtEndApplies(true, "h264", /*timestampedEnvelope=*/true));
  EXPECT_FALSE(modules::audAtEndApplies(true, "hevc", true));
  EXPECT_TRUE(modules::audAtEndApplies(true, "h264", /*raw wallclock stream*/ false));
  EXPECT_FALSE(modules::audAtEndApplies(false, "h264", false));
  EXPECT_FALSE(modules::audAtEndApplies(true, "av1", false));
  // What the first fix did, for the record: moving the AUD inside the envelope
  // leaves the wrapper's own AUD in front and the moved one behind.
  corevideo::modules::EncodedVideoTransportStream transport(corevideo::modules::EncodedVideoTransportStream::Codec::H264);
  const auto au = shippingAccessUnits()[1];
  const auto moved = modules::moveLeadingAudToEnd(au.data(), au.size(), modules::AnnexBCodec::H264);
  modules::GpuEncodedChunk chunk;
  chunk.data = moved.data();
  chunk.size = moved.size();
  chunk.keyframe = true;
  chunk.timingValid = true;
  std::vector<uint8_t> wire;
  ASSERT_TRUE(transport.packetize(chunk, wire));
  EXPECT_EQ(audPositions(videoPesPayloads(wire).at(0)).size(), 2u) << "the hazard this guard exists for";
}

TEST(MultiviewOutputPolicy, SecretsNeverReachTheLogInAnySpelling) {
  const std::string url = "srt://h:1?mode=caller&passphrase=s3cr%26tvalue&streamid=room-42&latency=20000";
  const auto secrets = modules::multiviewOutputSecrets(url);
  ASSERT_EQ(secrets.size(), 3u) << "raw passphrase, decoded passphrase, streamid";
  const std::string ffmpegLine =
      "[srt @ 0x1] Connection to srt://h:1?mode=caller&passphrase=s3cr%26tvalue&streamid=room-42 failed: I/O error\n";
  const auto redacted = modules::redactMuxerLogLine(ffmpegLine, secrets);
  EXPECT_EQ(redacted.find("s3cr"), std::string::npos) << redacted;
  EXPECT_EQ(redacted.find("room-42"), std::string::npos) << redacted;
  EXPECT_NE(redacted.find("I/O error"), std::string::npos);
  EXPECT_EQ(modules::redactMuxerLogLine("bad key s3cr&tvalue here", secrets).find("s3cr&tvalue"), std::string::npos);
}

TEST(MultiviewOutputPolicy, OldMuxerLogsAreDeletedByAgeAndCount) {
  std::vector<modules::MuxerLogFile> logs;
  for (int i = 0; i < 14; ++i) logs.push_back({"log" + std::to_string(i), i * 60});
  logs.push_back({"ancient", 10 * 24 * 3600});
  const auto stale = modules::selectStaleMuxerLogs(logs);
  EXPECT_EQ(stale.size(), 5u) << "keep the newest 10";
  EXPECT_NE(std::find(stale.begin(), stale.end(), "ancient"), stale.end());
  EXPECT_EQ(std::find(stale.begin(), stale.end(), "log0"), stale.end());
  EXPECT_TRUE(modules::selectStaleMuxerLogs({{"old", 4 * 24 * 3600}}).size() == 1u);
}

TEST(MultiviewOutputPolicy, PictureWaitIsBoundedOrExplicitlyForever) {
  auto request = validRequest();
  request.pictureWaitMs = modules::kMultiviewWaitForever;
  EXPECT_TRUE(modules::validateMultiviewOutputRequest(request).ok);
  request.pictureWaitMs = 0;
  EXPECT_EQ(modules::validateMultiviewOutputRequest(request).reason, "invalid-picture-wait");
}

// Review of #1473, round 2: a refused retirement leaves the failed exporter in
// place for later passes. It is the SAME failed creation, so it must not count
// again: the compositor's sequence (create when allowed, invalid, retire refused
// for a while) gives up only after five back-offs, about 3.75 s, never in five
// 16 ms passes.
TEST(MultiviewEncoderExportBackoff, ARefusedRetirementDoesNotBurnTheBudget) {
  using Clock = modules::MultiviewEncoderExportBackoff::Clock;
  modules::MultiviewEncoderExportBackoff backoff;
  const auto t0 = Clock::now();
  bool exporterPresent = false;
  uint64_t attempt = 0;
  int refusedRetirements = 0;
  Clock::time_point gaveUpAt{};
  for (int pass = 0; pass < 2000 && gaveUpAt == Clock::time_point{}; ++pass) {
    const auto now = t0 + std::chrono::milliseconds(pass * 16);
    if (!exporterPresent) {
      if (!backoff.mayAttempt(now)) continue;
      exporterPresent = true;  // created; turns out invalid
      ++attempt;
    }
    // The compositor tries to retire every pass; the bounded retirement
    // refuses the first 10 tries of every attempt.
    if (refusedRetirements < 10) ++refusedRetirements;
    else { exporterPresent = false; refusedRetirements = 0; }
    if (backoff.noteFailure(now, attempt)) gaveUpAt = now;
  }
  ASSERT_NE(gaveUpAt, Clock::time_point{});
  EXPECT_EQ(attempt, 5u);
  EXPECT_GE(gaveUpAt - t0, std::chrono::milliseconds(3750)) << "gave up before backing off";
}

TEST(MultiviewEncoderExportBackoff, BacksOffThenGivesUp) {
  modules::MultiviewEncoderExportBackoff backoff;
  const auto t0 = modules::MultiviewEncoderExportBackoff::Clock::now();
  EXPECT_TRUE(backoff.mayAttempt(t0));
  EXPECT_FALSE(backoff.noteFailure(t0));
  EXPECT_FALSE(backoff.mayAttempt(t0 + std::chrono::milliseconds(100))) << "never retried on the next pass";
  EXPECT_TRUE(backoff.mayAttempt(t0 + std::chrono::milliseconds(260)));
  for (int i = 1; i < modules::MultiviewEncoderExportBackoff::kMaxFailures - 1; ++i) EXPECT_FALSE(backoff.noteFailure(t0));
  EXPECT_TRUE(backoff.noteFailure(t0)) << "the fifth failure gives up";
  EXPECT_FALSE(backoff.mayAttempt(t0 + std::chrono::hours(1)));
  backoff.reset();
  EXPECT_TRUE(backoff.mayAttempt(t0));
}

TEST(MultiviewOutputPolicy, CadenceTakesEverySecondSixtyHertzPassAtThirtyFps) {
  modules::MultiviewEncodeCadence cadence;
  const auto t0 = modules::MultiviewEncodeCadence::Clock::now();
  int taken = 0;
  bool previous = false;
  for (int tick = 0; tick < 600; ++tick) {  // 10 s of 60 Hz passes with +-2 ms jitter
    const auto jitter = std::chrono::microseconds((tick % 5) * 1000 - 2000);
    const bool due = cadence.due(t0 + std::chrono::microseconds(tick * 16667) + jitter, 30);
    if (due) ++taken;
    EXPECT_FALSE(due && previous) << "two consecutive 60 Hz passes taken at tick " << tick;
    previous = due;
  }
  EXPECT_NEAR(taken, 300, 2);
}

TEST(MultiviewOutputPolicy, CadenceTakesEveryPassWhenMonitorsAreShedBelowTheOutputRate) {
  modules::MultiviewEncodeCadence cadence;
  const auto t0 = modules::MultiviewEncodeCadence::Clock::now();
  int taken = 0;
  for (int tick = 0; tick < 200; ++tick)  // 20 Hz monitor cadence (divisor 3)
    if (cadence.due(t0 + std::chrono::milliseconds(tick * 50), 30)) ++taken;
  EXPECT_EQ(taken, 200);
  // A long stall resynchronises instead of bursting to catch up.
  const auto later = t0 + std::chrono::seconds(60);
  EXPECT_TRUE(cadence.due(later, 30));
  EXPECT_FALSE(cadence.due(later + std::chrono::milliseconds(16), 30));
}

TEST(MultiviewOutputPolicy, TapRingAnswersOnlyTheSequenceItHolds) {
  modules::MultiviewEncodeTap tap;
  tap.noteSubmit(5, 1234);
  int64_t ns = 0;
  ASSERT_TRUE(tap.submitTime(5, ns));
  EXPECT_EQ(ns, 1234);
  EXPECT_FALSE(tap.submitTime(5 + modules::MultiviewEncodeTap::kRing, ns)) << "a wrapped slot is not that sequence";
  EXPECT_FALSE(tap.submitTime(-1, ns));
  tap.publish("0x1", 1920, 1080, nullptr);
  const auto first = tap.publication();
  tap.clearPublication();
  EXPECT_GT(tap.publication().generation, first.generation);
  EXPECT_TRUE(tap.publication().sharedHandleHex.empty());
}

TEST(MultiviewOutputPolicy, RateWindowIsKilobitsPerSecond) {
  const auto rate = modules::multiviewRate(30, 500000, 1.0);
  EXPECT_NEAR(rate.fps, 30, 1e-9);
  EXPECT_NEAR(rate.kbps, 4000, 1e-9);
  EXPECT_NEAR(modules::multiviewRate(30, 1, 0).fps, 0, 1e-9);
}

// The output never sends black or waits forever: with no multiview picture it
// fails, by name, within its bounded wait, and the tap is released.
TEST(MultiviewSrtOutput, FailsLoudlyWhenTheMultiviewIsNotRendering) {
  auto tap = std::make_shared<modules::MultiviewEncodeTap>();
  int encodersMade = 0;
  modules::MultiviewSrtOutput output(tap, [&] {
    ++encodersMade;
    return std::unique_ptr<modules::GpuVideoEncoder>();
  });
  EXPECT_EQ(output.status().state, "off");
  ASSERT_TRUE(output.configure(validRequest()).ok);
  bool sawEnabled = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
  while (std::chrono::steady_clock::now() < deadline && output.status().state != "failed") {
    sawEnabled = sawEnabled || tap->enabled.load();
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  const auto status = output.status();
  EXPECT_TRUE(sawEnabled) << "the compositor was never asked for the encoder export";
  EXPECT_EQ(status.state, "failed");
  EXPECT_EQ(status.reason, "no-multiview-picture");
  EXPECT_FALSE(status.error.empty());
  EXPECT_EQ(status.url.find("passphrase"), std::string::npos);
  EXPECT_FALSE(tap->enabled.load()) << "a failed output must stop the compositor's encoder export";
  EXPECT_EQ(encodersMade, 0) << "no encoder session is taken before there is a picture";
}

namespace {

// Emits `chunkBytes` access units every `periodMs` from its own thread until stopped.
class StreamingFakeEncoder final : public modules::GpuVideoEncoder {
 public:
  StreamingFakeEncoder(size_t chunkBytes, int periodMs) : chunkBytes_(chunkBytes), periodMs_(periodMs) {}
  ~StreamingFakeEncoder() override { stop(); }
  bool start(const modules::GpuVideoEncoderConfig&, modules::GpuEncodedChunkSink sink) override {
    sink_ = std::move(sink);
    running_ = true;
    thread_ = std::thread([this] {
      std::vector<uint8_t> bytes(chunkBytes_, 0x11);
      const uint8_t head[] = {0, 0, 0, 1, 0x09, 0xF0, 0, 0, 0, 1, 0x65};
      std::copy(std::begin(head), std::end(head), bytes.begin());
      int64_t n = 0;
      while (running_) {
        modules::GpuEncodedChunk chunk;
        chunk.data = bytes.data();
        chunk.size = bytes.size();
        chunk.keyframe = (n % 30) == 0;
        chunk.frameNumber = n++;
        sink_(chunk);
        std::this_thread::sleep_for(std::chrono::milliseconds(periodMs_));
      }
    });
    return true;
  }
  bool submit(const modules::GpuVideoEncoderFrame&) override { return running_; }
  void stop() override {
    running_ = false;
    if (thread_.joinable()) thread_.join();
  }
  bool healthy() const override { return true; }

 private:
  size_t chunkBytes_;
  int periodMs_;
  modules::GpuEncodedChunkSink sink_;
  std::atomic<bool> running_{false};
  std::thread thread_;
};

std::string awaitState(const modules::MultiviewSrtOutput& output, const std::string& want, std::chrono::seconds bound) {
  const auto deadline = std::chrono::steady_clock::now() + bound;
  while (std::chrono::steady_clock::now() < deadline) {
    const auto state = output.status().state;
    if (state == want) return state;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return output.status().state;
}

}  // namespace

TEST(MultiviewSrtOutput, AnExportTheCompositorGaveUpOnFailsLoudlyByName) {
  auto tap = std::make_shared<modules::MultiviewEncodeTap>();
  modules::MultiviewSrtOutput output(tap, [] { return std::unique_ptr<modules::GpuVideoEncoder>(); });
  auto request = validRequest();
  request.pictureWaitMs = modules::kMultiviewWaitForever;
  ASSERT_TRUE(output.configure(request).ok);
  // The compositor's back-off gave up after the output began its session.
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!tap->enabled.load() && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  tap->exportFailed.store(true);
  EXPECT_EQ(awaitState(output, "failed", std::chrono::seconds(5)), "failed");
  EXPECT_EQ(output.status().reason, "multiview-export-failed");
}

#if defined(_WIN32)
// Review of #1473, issue 3: the COREVIDEO_MULTIVIEW_OUTPUT_URL startup path
// waits for the first multiview picture instead of parking in failed.
TEST(MultiviewSrtOutput, WaitsForTheFirstPictureWhenAskedToWaitForever) {
  auto tap = std::make_shared<modules::MultiviewEncodeTap>();
  modules::MultiviewSrtOutputOptions options;
  options.muxerCommand = [](const std::string&, int) {
    return std::vector<std::string>{"C:\\Windows\\System32\\findstr.exe", "zzzzqqqq"};  // reads stdin to EOF
  };
  modules::MultiviewSrtOutput output(tap, [] { return std::make_unique<StreamingFakeEncoder>(2000, 33); }, options);
  auto request = validRequest();
  request.pictureWaitMs = modules::kMultiviewWaitForever;
  ASSERT_TRUE(output.configure(request).ok);
  std::this_thread::sleep_for(std::chrono::milliseconds(3600));  // past the RPC's 3 s bound
  EXPECT_EQ(output.status().state, "starting");
  EXPECT_EQ(output.status().waitingFor, "multiview-picture");
  tap->publish("0x1", 1920, 1080, nullptr);
  EXPECT_EQ(awaitState(output, "live", std::chrono::seconds(8)), "live") << output.status().error;
  EXPECT_TRUE(output.status().waitingFor.empty());
}

// Review of #1473, issue 5 (round 2 asked for a test): when the multiview
// export is replaced, the restart must run under the revision that started the
// pipeline. A newer request that lands while the worker is already supervising
// wins; the stale configuration is never started again. The fake encoder's
// healthy() is the hook: supervise() calls it just before it notices the new
// export generation, so the newer request is posted at exactly that moment.
TEST(MultiviewSrtOutput, AnExportRestartNeverStartsAStaleRequest) {
  struct Hooks {
    std::mutex mutex;
    std::vector<int> startedFps;
    std::function<bool()> onHealthCheck;  // returns true once it has fired
  } hooks;
  class HookedEncoder final : public modules::GpuVideoEncoder {
   public:
    explicit HookedEncoder(Hooks& hooks) : hooks_(hooks), inner_(2000, 33) {}
    bool start(const modules::GpuVideoEncoderConfig& config, modules::GpuEncodedChunkSink sink) override {
      {
        std::lock_guard<std::mutex> lock(hooks_.mutex);
        hooks_.startedFps.push_back(config.fps);
      }
      return inner_.start(config, std::move(sink));
    }
    bool submit(const modules::GpuVideoEncoderFrame& frame) override { return inner_.submit(frame); }
    void stop() override { inner_.stop(); }
    bool healthy() const override {
      std::function<bool()> hook;
      {
        std::lock_guard<std::mutex> lock(hooks_.mutex);
        hook = hooks_.onHealthCheck;
      }
      if (hook && hook()) {
        std::lock_guard<std::mutex> lock(hooks_.mutex);
        hooks_.onHealthCheck = nullptr;
      }
      return true;
    }
   private:
    Hooks& hooks_;
    StreamingFakeEncoder inner_;
  };
  auto tap = std::make_shared<modules::MultiviewEncodeTap>();
  tap->publish("0x1", 1920, 1080, nullptr);
  modules::MultiviewSrtOutputOptions options;
  options.muxerCommand = [](const std::string&, int) {
    return std::vector<std::string>{"C:\\Windows\\System32\\findstr.exe", "zzzzqqqq"};
  };
  modules::MultiviewSrtOutput output(tap, [&] { return std::make_unique<HookedEncoder>(hooks); }, options);
  auto a = validRequest();
  a.fps = 30;
  ASSERT_TRUE(output.configure(a).ok);
  ASSERT_EQ(awaitState(output, "live", std::chrono::seconds(8)), "live");
  auto b = validRequest();
  b.fps = 60;
  const auto armedGeneration = tap->publication().generation;
  {
    std::lock_guard<std::mutex> lock(hooks.mutex);
    hooks.onHealthCheck = [&] {
      if (tap->publication().generation == armedGeneration) return false;  // wait for the new export
      (void)output.configure(b);
      return true;
    };
  }
  tap->publish("0x2", 1920, 1080, nullptr);  // the compositor replaced its export
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (std::chrono::steady_clock::now() < deadline) {
    if (output.status().state == "live" && output.status().fps == 60) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  EXPECT_EQ(output.status().fps, 60);
  std::lock_guard<std::mutex> lock(hooks.mutex);
  EXPECT_TRUE(!hooks.onHealthCheck) << "the hook never fired; the test proves nothing";
  ASSERT_EQ(hooks.startedFps.size(), 2u) << "the restart started the stale 30 fps request again";
  EXPECT_EQ(hooks.startedFps[0], 30);
  EXPECT_EQ(hooks.startedFps[1], 60);
}

// Review of #1473, issue 7: FFmpeg echoes the full url when SRT fails to
// connect. The muxer log on disk must not carry the passphrase or stream id.
TEST(MultiviewSrtOutput, TheMuxerLogNeverHoldsTheSrtSecrets) {
  if (modules::resolveOutputFfmpegExecutable({}).empty()) {
    std::fprintf(stderr, "MISSING_EVIDENCE: no ffmpeg.exe; the muxer-log redaction test did not run\n");
    return;
  }
  const auto logDirectory = std::filesystem::temp_directory_path() /
      ("corevideo-mv-log-test-" + std::to_string(GetCurrentProcessId()));
  std::error_code ec;
  std::filesystem::remove_all(logDirectory, ec);
  std::filesystem::create_directories(logDirectory, ec);
  auto tap = std::make_shared<modules::MultiviewEncodeTap>();
  tap->publish("0x1", 1920, 1080, nullptr);
  modules::MultiviewSrtOutputOptions options;
  options.logDirectory = logDirectory.string();
  {
    modules::MultiviewSrtOutput output(tap, [] { return std::make_unique<StreamingFakeEncoder>(2000, 33); }, options);
    auto request = validRequest();
    request.url = "srt://127.0.0.1:9?mode=caller&passphrase=topsecret9876&streamid=hidden-room&connect_timeout=500";
    ASSERT_TRUE(output.configure(request).ok);
    EXPECT_EQ(awaitState(output, "failed", std::chrono::seconds(15)), "failed") << "nothing listens on port 9";
    EXPECT_EQ(output.status().reason, "muxer-exited");
  }
  std::string all;
  for (const auto& entry : std::filesystem::directory_iterator(logDirectory, ec)) {
    std::ifstream in(entry.path(), std::ios::binary);
    all.append(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }
  EXPECT_FALSE(all.empty()) << "FFmpeg wrote nothing; the test proves nothing";
  EXPECT_EQ(all.find("topsecret9876"), std::string::npos) << all;
  EXPECT_EQ(all.find("hidden-room"), std::string::npos) << all;
  std::filesystem::remove_all(logDirectory, ec);
}

// Review of #1473, issue 1: a muxer that never reads, whose grandchild keeps
// the pipe open after the muxer itself is ended, must not wedge the stop (and
// with it ~MediaCore). The stand-in muxer hands its stdin to a grandchild that
// outlives it. #1673: this used `cmd /c ping -n 20 127.0.0.1`, which exited by
// itself (code 1) under a loaded suite, so the output failed "muxer-exited"
// before it went live. The repo's own stub cannot end early.
TEST(MultiviewSrtOutput, StopIsBoundedWhenAGrandchildHoldsTheMuxerPipe) {
  namespace fs = std::filesystem;
  const fs::path grandchildPid = fs::temp_directory_path() /
      ("corevideo-mv-grandchild-" + std::to_string(::GetCurrentProcessId()) + ".pid");
  std::error_code removeError;
  fs::remove(grandchildPid, removeError);
  auto tap = std::make_shared<modules::MultiviewEncodeTap>();
  tap->publish("0x1", 1920, 1080, nullptr);
  modules::MultiviewSrtOutputOptions options;
  options.muxerCommand = [grandchildPid](const std::string&, int) {
    return std::vector<std::string>{COREVIDEO_STUBBORN_FFMPEG_PATH, "--hold-stdin-grandchild",
                                    grandchildPid.string()};
  };
  auto output = std::make_unique<modules::MultiviewSrtOutput>(
      tap, [] { return std::make_unique<StreamingFakeEncoder>(512 * 1024, 5); }, options);
  ASSERT_TRUE(output->configure(validRequest()).ok);
  ASSERT_EQ(awaitState(*output, "live", std::chrono::seconds(8)), "live");
  std::this_thread::sleep_for(std::chrono::milliseconds(1500));  // the 1 MiB pipe is full; the writer is blocked
  const auto stopStart = std::chrono::steady_clock::now();
  modules::MultiviewOutputRequest off;
  off.enabled = false;
  ASSERT_TRUE(output->configure(off).ok);
  EXPECT_EQ(awaitState(*output, "off", std::chrono::seconds(10)), "off");
  output.reset();
  const auto stopMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - stopStart).count();
  EXPECT_LT(stopMs, 4000) << "stop waited on a pipe the muxer's grandchild still holds";
  std::fprintf(stderr, "[mv-test] stop with a stuck muxer took %lld ms\n", static_cast<long long>(stopMs));
  // The scenario really ran: the grandchild was alive, holding the pipe, when
  // stop returned. Then end it, so it does not linger after the test.
  DWORD pid = 0;
  {
    std::ifstream input(grandchildPid);
    input >> pid;
  }
  ASSERT_NE(pid, 0u) << "the stand-in muxer never started its grandchild";
  HANDLE grandchild = ::OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pid);
  ASSERT_NE(grandchild, nullptr);
  EXPECT_EQ(::WaitForSingleObject(grandchild, 0), WAIT_TIMEOUT) << "the grandchild was not holding the pipe";
  ::TerminateProcess(grandchild, 0);
  ::WaitForSingleObject(grandchild, 2000);
  ::CloseHandle(grandchild);
  fs::remove(grandchildPid, removeError);
}
#endif

TEST(MultiviewSrtOutput, AnInvalidRequestChangesNothing) {
  modules::MultiviewSrtOutput output(std::make_shared<modules::MultiviewEncodeTap>(),
                                     [] { return std::unique_ptr<modules::GpuVideoEncoder>(); });
  auto bad = validRequest();
  bad.url = "udp://x:1";
  const auto validation = output.configure(bad);
  EXPECT_FALSE(validation.ok);
  EXPECT_EQ(validation.reason, "unsupported-protocol");
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  EXPECT_EQ(output.status().state, "off");
}

namespace {

class TapRecordingCompositor final : public modules::ICompositor {
 public:
  std::string rendererName() const override { return "tap-recording"; }
  modules::ProgramFrame render(const modules::CompositorRenderPlan&, const std::vector<modules::VideoFrame>&) override {
    return {};
  }
  void setMultiviewEncodeTap(std::shared_ptr<modules::MultiviewEncodeTap> tap) override { tap_ = std::move(tap); }
  std::shared_ptr<modules::MultiviewEncodeTap> tap_;
};

}  // namespace

TEST(MultiviewOutputRpc, CoreInstallsTheTapAndAnswersSetMultiviewOutput) {
  auto parts = modules::createStubModules();
  auto recording = std::make_unique<TapRecordingCompositor>();
  auto* compositor = recording.get();
  parts.compositor = std::move(recording);
  corevideo::core::MediaCore core(std::move(parts));
  ASSERT_TRUE(compositor->tap_) << "the compositor must hold the tap before its first render";
  EXPECT_FALSE(compositor->tap_->enabled.load());

  EXPECT_NE(std::find(corevideo::core::kCoreRequestTypes.begin(), corevideo::core::kCoreRequestTypes.end(),
                      "set-multiview-output"),
            corevideo::core::kCoreRequestTypes.end());

  corevideo::rpc::JsonRpcServer rpc(core);
  const auto bad = rpc.handle(Json::Object{{"id", "1"}, {"type", "set-multiview-output"}, {"enabled", true},
                                           {"url", "rtmp://nope"}});
  EXPECT_FALSE(bad.get("ok")->asBool());
  const auto missing = rpc.handle(Json::Object{{"id", "2"}, {"type", "set-multiview-output"}});
  EXPECT_FALSE(missing.get("ok")->asBool());
  const auto off = rpc.handle(Json::Object{{"id", "3"}, {"type", "set-multiview-output"}, {"enabled", false}});
  ASSERT_TRUE(off.get("ok")->asBool());
  EXPECT_EQ(off.getString("type"), "multiview-output");

  const auto snapshot = core.sessionState();
  const auto* compositorNode = snapshot.get("compositor");
  ASSERT_TRUE(compositorNode);
  const auto* node = compositorNode->get("multiviewOutput");
  ASSERT_TRUE(node) << "compositor.multiviewOutput must always be present";
  EXPECT_EQ(node->getString("state"), "off");
  ASSERT_TRUE(node->get("sessions"));
  ASSERT_TRUE(node->get("drops"));
}

// Review of #1494: the encode taps one compositor owner hands to the one compositor that draws
// its multiview (MultiviewEncodeTapSet.h). Pure rules; the GPU paths are IsolatedMonitorPixels.*
// and MultiviewEncodeTapLanes.*.
namespace {
using Assignment = modules::MultiviewEncodeTapSet::Assignment;
using Exporter = modules::MultiviewEncodeTap::Exporter;
std::shared_ptr<std::atomic<int64_t>> frameCounter() { return std::make_shared<std::atomic<int64_t>>(0); }
bool advertises(const modules::MultiviewEncodeTap& tap) { return !tap.publication().sharedHandleHex.empty(); }
}  // namespace

TEST(MultiviewEncodeTapSet, OnlyOneCompositorMayExportTheTapsAtATime) {
  auto set = std::make_shared<modules::MultiviewEncodeTapSet>();
  auto first = modules::MultiviewEncodeTapSet::claimExporter(set);
  ASSERT_TRUE(first);
  EXPECT_FALSE(modules::MultiviewEncodeTapSet::claimExporter(set)) << "two compositors could export one set of taps";
  EXPECT_TRUE(set->claimed());
}

// Round 2 (2): the claim is released with its holder, including one whose constructor threw.
TEST(MultiviewEncodeTapSet, ClaimIsReleasedWithItsHolder) {
  auto set = std::make_shared<modules::MultiviewEncodeTapSet>();
  struct Holder {
    modules::MultiviewEncodeTapSet::Claim claim;
    explicit Holder(const std::shared_ptr<modules::MultiviewEncodeTapSet>& s) : claim(modules::MultiviewEncodeTapSet::claimExporter(s)) {
      throw std::runtime_error("constructor failed after claiming");
    }
  };
  bool threw = false;
  try { Holder holder(set); } catch (const std::runtime_error&) { threw = true; }
  EXPECT_TRUE(threw);
  EXPECT_FALSE(set->claimed()) << "a constructor that threw kept the claim";
  {
    auto claim = modules::MultiviewEncodeTapSet::claimExporter(set);
    ASSERT_TRUE(claim);
    auto moved = std::move(claim);
    EXPECT_FALSE(claim);
    EXPECT_TRUE(set->claimed());
  }
  EXPECT_FALSE(set->claimed()) << "a destroyed claim must free the set";
  EXPECT_TRUE(modules::MultiviewEncodeTapSet::claimExporter(set));
}

TEST(MultiviewEncodeTapSet, ATapSitsOnOneLaneOnly) {
  modules::MultiviewEncodeTapSet set;
  auto tap = std::make_shared<modules::MultiviewEncodeTap>();
  ASSERT_EQ(set.assign(0, tap), Assignment::Changed);
  EXPECT_EQ(set.assign(0, tap), Assignment::Unchanged) << "the same tap again changes nothing and wakes nobody";
  EXPECT_EQ(set.add(tap), -1) << "one tap on two lanes means two exports publishing to it";
  EXPECT_EQ(set.assign(1, tap), Assignment::Refused);
  EXPECT_EQ(set.assign(modules::kMultiviewEncoderLanes, std::make_shared<modules::MultiviewEncodeTap>()), Assignment::Refused);
  EXPECT_EQ(set.add(std::make_shared<modules::MultiviewEncodeTap>()), 1);
  EXPECT_EQ(set.add(std::make_shared<modules::MultiviewEncodeTap>()), -1) << "every lane is taken";
}

TEST(MultiviewEncodeTapSet, AReplacedTapStopsAdvertisingAndCannotBeRepublished) {
  modules::MultiviewEncodeTapSet set;
  auto first = std::make_shared<modules::MultiviewEncodeTap>();
  auto second = std::make_shared<modules::MultiviewEncodeTap>();
  ASSERT_EQ(set.assign(0, first), Assignment::Changed);
  const auto firstGeneration = set.snapshot().generations[0];
  ASSERT_TRUE(set.publishIfCurrent(0, firstGeneration, "1a2b", 1920, 1080, frameCounter()));
  ASSERT_TRUE(advertises(*first));
  ASSERT_EQ(set.assign(0, second), Assignment::Changed);
  EXPECT_FALSE(advertises(*first)) << "the replaced tap kept advertising until the exporter ran";
  // The exporter has not adopted the change and still follows the old generation: it can no longer
  // publish or withdraw anything, so the replaced tap stays withdrawn.
  EXPECT_FALSE(set.publishIfCurrent(0, firstGeneration, "3c4d", 1920, 1080, frameCounter()));
  EXPECT_FALSE(advertises(*first));
  EXPECT_FALSE(advertises(*second));
  const auto secondGeneration = set.snapshot().generations[0];
  EXPECT_TRUE(set.publishIfCurrent(0, secondGeneration, "3c4d", 1920, 1080, frameCounter()));
  EXPECT_TRUE(set.clearIfCurrent(0, secondGeneration));
  EXPECT_FALSE(advertises(*second));
  // Clearing a lane withdraws its tap too.
  ASSERT_TRUE(set.publishIfCurrent(0, secondGeneration, "5e6f", 1920, 1080, frameCounter()));
  ASSERT_EQ(set.assign(0, nullptr), Assignment::Changed);
  EXPECT_FALSE(advertises(*second));
  EXPECT_FALSE(set.publishIfCurrent(0, secondGeneration, "5e6f", 1920, 1080, frameCounter()));
}

// Round 2 (1): every assignment moves the lane's generation, so A -> none -> A is a change the
// exporter sees even though the tap is the same object, and the old generation can never publish.
TEST(MultiviewEncodeTapSet, ReassigningTheSameTapMovesTheLaneGeneration) {
  modules::MultiviewEncodeTapSet set;
  auto tap = std::make_shared<modules::MultiviewEncodeTap>();
  ASSERT_EQ(set.assign(0, tap), Assignment::Changed);
  const auto before = set.snapshot();
  ASSERT_EQ(set.assign(0, nullptr), Assignment::Changed);
  ASSERT_EQ(set.assign(0, tap), Assignment::Changed);
  const auto after = set.snapshot();
  EXPECT_EQ(after.taps[0], before.taps[0]);
  EXPECT_NE(after.generations[0], before.generations[0]);
  EXPECT_EQ(after.generations[1], before.generations[1]) << "another lane's generation never moves";
  EXPECT_GT(after.revision, before.revision);
  EXPECT_FALSE(set.publishIfCurrent(0, before.generations[0], "1a2b", 1920, 1080, frameCounter()));
  EXPECT_FALSE(advertises(*tap));
  EXPECT_TRUE(set.publishIfCurrent(0, after.generations[0], "1a2b", 1920, 1080, frameCounter()));
}

TEST(MultiviewEncodeTapSet, RevisionMovesOnlyOnAChange) {
  modules::MultiviewEncodeTapSet set;
  auto tap = std::make_shared<modules::MultiviewEncodeTap>();
  const auto start = set.revision();
  ASSERT_EQ(set.assign(0, tap), Assignment::Changed);
  const auto assigned = set.revision();
  EXPECT_GT(assigned, start);
  ASSERT_EQ(set.assign(0, tap), Assignment::Unchanged);
  EXPECT_EQ(set.revision(), assigned) << "re-assigning the same tap must not wake the exporter";
  const auto snapshot = set.snapshot();
  EXPECT_EQ(snapshot.revision, assigned);
  EXPECT_EQ(snapshot.taps[0], tap);
  EXPECT_EQ(snapshot.taps[1], nullptr);
  ASSERT_EQ(set.assign(0, nullptr), Assignment::Changed);
  EXPECT_GT(set.revision(), assigned);
}

// Round 2 (3): every tap says who exports it, with the reason while nothing does.
TEST(MultiviewEncodeTapSet, TapsReportWhetherAnythingExportsThem) {
  auto set = std::make_shared<modules::MultiviewEncodeTapSet>();
  auto tap = std::make_shared<modules::MultiviewEncodeTap>();
  EXPECT_EQ(tap->exporterStatus().state, Exporter::Unknown) << "a tap on no set makes no claim either way";
  ASSERT_EQ(set->assign(0, tap), Assignment::Changed);
  EXPECT_EQ(tap->exporterStatus().state, Exporter::None);
  EXPECT_FALSE(tap->exporterStatus().reason.empty());
  set->noteNoExporter("the monitor renderer could not start: monitor device unavailable");
  EXPECT_EQ(tap->exporterStatus().reason, "the monitor renderer could not start: monitor device unavailable");
  {
    auto claim = modules::MultiviewEncodeTapSet::claimExporter(set);
    EXPECT_EQ(tap->exporterStatus().state, Exporter::Ready);
    set->noteNoExporter("ignored while claimed");
    EXPECT_EQ(tap->exporterStatus().state, Exporter::Ready);
    auto lane2 = std::make_shared<modules::MultiviewEncodeTap>();
    EXPECT_EQ(set->add(lane2), 1);
    EXPECT_EQ(lane2->exporterStatus().state, Exporter::Ready) << "a tap added to a claimed set is exported";
  }
  EXPECT_EQ(tap->exporterStatus().state, Exporter::None) << "the exporter went away";
  EXPECT_FALSE(tap->exporterStatus().reason.empty());
  auto replacement = std::make_shared<modules::MultiviewEncodeTap>();
  ASSERT_EQ(set->assign(0, replacement), Assignment::Changed);
  EXPECT_EQ(tap->exporterStatus().state, Exporter::None);
  EXPECT_EQ(tap->exporterStatus().reason, "removed from its encoder lane");
}

// Round 2 (8): liveExporters is kept by an RAII guard held with the export, never by hand.
TEST(MultiviewEncodeTap, LiveExportGuardCountsExactlyTheExportsHeld) {
  auto tap = std::make_shared<modules::MultiviewEncodeTap>();
  {
    modules::MultiviewEncodeTap::LiveExport held(tap);
    EXPECT_EQ(tap->liveExporters.load(), 1);
    auto moved = std::move(held);
    EXPECT_EQ(tap->liveExporters.load(), 1) << "moving the guard with its export does not double-count";
    modules::MultiviewEncodeTap::LiveExport other(tap);
    EXPECT_EQ(tap->liveExporters.load(), 2);
    other = std::move(moved);
    EXPECT_EQ(tap->liveExporters.load(), 1) << "replacing a held guard releases the old hold";
    other.reset();
    EXPECT_EQ(tap->liveExporters.load(), 0);
    other.reset();
    EXPECT_EQ(tap->liveExporters.load(), 0);
  }
  EXPECT_EQ(tap->liveExporters.load(), 0);
}
