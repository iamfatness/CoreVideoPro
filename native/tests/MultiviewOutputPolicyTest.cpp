// Remote multiview spike (set-multiview-output): the pure rules, the output's
// loud failure when the multiview is not rendering, and the core RPC/snapshot
// seam. Portable: no GPU, no FFmpeg. The hardware measurement harness is
// MultiviewSrtSpikeTest.cpp. docs/reference/remote-multiview-spike.md.
#include "core/MediaCore.h"
#include "core/Protocol.h"
#include "modules/Interfaces.h"
#include "modules/MultiviewEncodeTap.h"
#include "modules/MultiviewOutputPolicy.h"
#include "modules/MultiviewSrtOutput.h"
#include "rpc/Json.h"
#include "rpc/JsonRpcServer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <memory>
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
  EXPECT_EQ(modules::quoteMultiviewArgv({"a b", "c"}), "\"a b\" \"c\"");
}

TEST(MultiviewOutputPolicy, MovesTheLeadingAudToTheEndSoTheParserClosesThePictureNow) {
  const std::vector<uint8_t> au{0, 0, 0, 1, 0x09, 0xF0, 0, 0, 0, 1, 0x65, 0xAA};
  const auto out = modules::closeAccessUnitNow(au.data(), au.size());
  const std::vector<uint8_t> expected{0, 0, 0, 1, 0x65, 0xAA, 0, 0, 0, 1, 0x09, 0xF0};
  EXPECT_TRUE(out == expected);
  // No leading AUD: nothing removed, one appended.
  const std::vector<uint8_t> bare{0, 0, 0, 1, 0x41, 0xBB};
  const auto closed = modules::closeAccessUnitNow(bare.data(), bare.size());
  EXPECT_EQ(closed.size(), bare.size() + 6);
  EXPECT_TRUE(std::equal(bare.begin(), bare.end(), closed.begin()));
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
