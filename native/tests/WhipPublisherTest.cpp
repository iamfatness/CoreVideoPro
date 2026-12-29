// CVP Remote video (set-remote-video-output, WHIP/WebRTC publisher;
// docs/reference/remote-video-whip.md).
//
// Portable suites (every build): the pure policy (validation, redaction, WHIP
// Location and status rules, backoff, congestion), RTCP feedback parsing,
// H.264 access-unit normalisation, the shared media clock and Opus framing,
// the wait-free audio tap, and the shared multiview encode hub with a fake
// encoder. With libdatachannel (COREVIDEO_HAS_WEBRTC): RTP packetization of
// known access units, Opus encoding, the WinHTTP client against a local fake
// server, and an in-process WHIP loopback (a fake WHIP endpoint answering with a
// second libdatachannel PeerConnection): 201 + Location, 4xx parks, 5xx
// retries, DELETE on stop, IDR on the receiver's PLI, frames arriving intact,
// the encoder callback never blocking, and the bearer token never logged.
// winsock2 before anything that pulls in windows.h.
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#endif
#include "core/MediaCore.h"
#include "core/Protocol.h"
#include "modules/H264AccessUnit.h"
#include "modules/MultiviewEncodeHub.h"
#include "modules/MultiviewSrtOutput.h"
#include "modules/RemoteAudioTap.h"
#include "modules/RemoteMediaClock.h"
#include "modules/WhipHttpClient.h"
#include "modules/WhipPolicy.h"
#include "modules/WhipPublisher.h"
#include "rpc/Json.h"
#include "rpc/JsonRpcServer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#if COREVIDEO_HAS_WEBRTC
#include <opus.h>
#include <rtc/rtc.hpp>
#endif


namespace modules = corevideo::modules;
using corevideo::rpc::Json;

namespace {

modules::RemoteVideoOutputRequest validWhip() {
  modules::RemoteVideoOutputRequest r;
  r.enabled = true;
  r.whipUrl = "https://whip.example.com/show/abc/whip";
  r.bearerToken = "s3cr3t-T0KEN-value";
  r.fps = 60;
  r.videoKbps = 6000;
  return r;
}

template <typename Pred>
bool waitFor(Pred pred, int ms) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (pred()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return pred();
}

// Annex-B access units the way the NVIDIA MFT emits them: AUD first.
std::vector<uint8_t> nal(uint8_t header, size_t payload, uint8_t fill) {
  std::vector<uint8_t> out{0, 0, 0, 1, header};
  for (size_t i = 0; i < payload; ++i) out.push_back(static_cast<uint8_t>(fill + (i % 7)));
  return out;
}
const std::vector<uint8_t> kAud{0, 0, 0, 1, 0x09, 0xF0};
std::vector<uint8_t> concat(std::initializer_list<std::vector<uint8_t>> parts) {
  std::vector<uint8_t> out;
  for (const auto& p : parts) out.insert(out.end(), p.begin(), p.end());
  return out;
}
std::vector<uint8_t> sps() { return nal(0x67, 12, 0x40); }
std::vector<uint8_t> pps() { return nal(0x68, 4, 0x50); }
std::vector<uint8_t> idrSlice(size_t n = 3000) { return nal(0x65, n, 0x21); }
std::vector<uint8_t> pSlice(size_t n = 800) { return nal(0x41, n, 0x31); }

}  // namespace

// ---- policy ----------------------------------------------------------------------

TEST(WhipPolicy, AcceptsAWhipRequestAndADisableWithNothingElse) {
  EXPECT_TRUE(modules::validateRemoteVideoRequest(validWhip()).ok);
  modules::RemoteVideoOutputRequest off;
  EXPECT_TRUE(modules::validateRemoteVideoRequest(off).ok);
}

TEST(WhipPolicy, RefusesEveryBadRequestByName) {
  const auto reason = [](auto mutate) {
    auto r = validWhip();
    mutate(r);
    return modules::validateRemoteVideoRequest(r).reason;
  };
  EXPECT_EQ(reason([](auto& r) { r.whipUrl.clear(); }), "missing-whip-url");
  EXPECT_EQ(reason([](auto& r) { r.whipUrl = "srt://x:1"; }), "unsupported-protocol");
  EXPECT_EQ(reason([](auto& r) { r.whipUrl = "https://a b/whip"; }), "invalid-whip-url");
  EXPECT_EQ(reason([](auto& r) { r.whipUrl = "https:///whip"; }), "invalid-whip-url");
  EXPECT_EQ(reason([](auto& r) { r.bearerToken = "has space"; }), "invalid-bearer-token");
  EXPECT_EQ(reason([](auto& r) { r.fps = 25; }), "invalid-fps");
  EXPECT_EQ(reason([](auto& r) { r.videoKbps = 100; }), "invalid-bitrate");
  EXPECT_EQ(reason([](auto& r) { r.videoKbps = 50000; }), "invalid-bitrate");
  EXPECT_EQ(reason([](auto& r) { r.width = 1921; }), "invalid-size");
  EXPECT_EQ(reason([](auto& r) { r.multiview = r.programAudio = r.monitorAudio = false; }), "no-tracks");
  EXPECT_EQ(reason([](auto& r) { r.iceServers = {"http://stun"}; }), "invalid-ice-server");
  EXPECT_EQ(reason([](auto& r) { r.iceServers = {"stun:stun.cloudflare.com:3478"}; }), "");
}

TEST(WhipPolicy, RedactsQueryAndUserInfo) {
  EXPECT_EQ(modules::redactWhipUrl("https://h/whip?token=abc"), "https://h/whip?<redacted>");
  EXPECT_EQ(modules::redactWhipUrl("https://user:pw@h:8889/a/whip"), "https://<redacted>@h:8889/a/whip");
  EXPECT_EQ(modules::redactWhipUrl("http://127.0.0.1:8889/mv/whip"), "http://127.0.0.1:8889/mv/whip");
}

TEST(WhipPolicy, ResolvesTheSessionLocationAgainstTheEndpoint) {
  const std::string ep = "https://rtc.example.com/v1/apps/x/whip?a=1";
  EXPECT_EQ(modules::resolveWhipLocation(ep, "https://other/s/1"), "https://other/s/1");
  EXPECT_EQ(modules::resolveWhipLocation(ep, "/v1/sessions/9"), "https://rtc.example.com/v1/sessions/9");
  EXPECT_EQ(modules::resolveWhipLocation(ep, "sess/9"), "https://rtc.example.com/v1/apps/x/sess/9");
  EXPECT_EQ(modules::resolveWhipLocation("http://127.0.0.1:8889/mv/whip", "/mv/whip/1d2e"),
            "http://127.0.0.1:8889/mv/whip/1d2e");
  EXPECT_EQ(modules::resolveWhipLocation(ep, ""), "");
}

TEST(WhipPolicy, ClassifiesWhipResponses) {
  using K = modules::WhipFailureKind;
  EXPECT_EQ(modules::classifyWhipResponse(201, false, true, true).kind, K::None);
  const auto unauthorized = modules::classifyWhipResponse(401, false, false, false);
  EXPECT_EQ(unauthorized.kind, K::Permanent);
  EXPECT_EQ(unauthorized.reason, "whip-http-401");
  EXPECT_EQ(modules::classifyWhipResponse(404, false, false, false).kind, K::Permanent);
  EXPECT_EQ(modules::classifyWhipResponse(429, false, false, false).kind, K::Retry);
  EXPECT_EQ(modules::classifyWhipResponse(503, false, false, false).reason, "whip-http-503");
  EXPECT_EQ(modules::classifyWhipResponse(503, false, false, false).kind, K::Retry);
  EXPECT_EQ(modules::classifyWhipResponse(0, true, false, false).reason, "whip-unreachable");
  EXPECT_EQ(modules::classifyWhipResponse(201, false, true, false).reason, "whip-no-location");
  EXPECT_EQ(modules::classifyWhipResponse(201, false, false, true).reason, "whip-no-answer");
  // CVP Remote gateway (#1490): 409 = a newer POST from this CVP already won.
  const auto superseded = modules::classifyWhipResponse(409, false, false, false);
  EXPECT_EQ(superseded.kind, K::Superseded);
  EXPECT_EQ(superseded.reason, "whip-superseded");
}

TEST(WhipPolicy, ADeleteThatFindsTheSessionAlreadyRetiredIsSuccess) {
  EXPECT_STREQ(modules::whipDeleteOutcome(200, false), "deleted");
  EXPECT_STREQ(modules::whipDeleteOutcome(204, false), "deleted");
  EXPECT_STREQ(modules::whipDeleteOutcome(404, false), "already-retired");
  EXPECT_STREQ(modules::whipDeleteOutcome(0, true), "unreachable");
  EXPECT_STREQ(modules::whipDeleteOutcome(500, false), "refused");
}

// The shell retries a parked failure only when the core says it can clear
// (remote-protocol.md section 9). The WHIP network reasons reconnect inside the
// publisher instead, and a refused request never clears by waiting.
TEST(WhipPolicy, OnlyHubAndEncoderParkedFailuresAreRetryable) {
  for (const char* reason : {"no-multiview-picture", "no-multiview-exporter", "multiview-export-failed", "no-free-encoder-session",
                             "encoder-start-timeout", "encoder-unhealthy"})
    EXPECT_TRUE(modules::isRetryableParkedReason(reason)) << reason;
  for (const char* reason : {"whip-http-401", "whip-http-403", "whip-http-404", "whip-no-location", "no-hardware-encoder",
                             "webrtc-unavailable", "no-multiview-encoder", "whip-unreachable", "whip-http-503", ""})
    EXPECT_FALSE(modules::isRetryableParkedReason(reason)) << reason;
}

TEST(WhipPolicy, BacksOffOneTwoFourUpToThirtySeconds) {
  EXPECT_EQ(modules::whipReconnectDelayMs(0), 1000);
  EXPECT_EQ(modules::whipReconnectDelayMs(1), 2000);
  EXPECT_EQ(modules::whipReconnectDelayMs(3), 8000);
  EXPECT_EQ(modules::whipReconnectDelayMs(5), 30000);
  EXPECT_EQ(modules::whipReconnectDelayMs(40), 30000);
}

TEST(WhipPolicy, CongestionStepsDownOnLossAndRecoversSlowlyWithinBounds) {
  modules::WhipBitrateController c(6000);
  EXPECT_EQ(c.targetKbps(), 6000);
  EXPECT_FALSE(c.onSecond(-1));  // no report: no change
  EXPECT_TRUE(c.onSecond(0.15));  // heavy loss
  EXPECT_EQ(c.targetKbps(), 4200);
  EXPECT_TRUE(c.onSecond(0.05));  // moderate loss
  EXPECT_EQ(c.targetKbps(), 3570);
  for (int i = 0; i < 4; ++i) EXPECT_FALSE(c.onSecond(0.0));
  EXPECT_TRUE(c.onSecond(0.0));  // 5 clean seconds: +8 %
  EXPECT_GT(c.targetKbps(), 3570);
  for (int i = 0; i < 200; ++i) c.onSecond(0.0);
  EXPECT_EQ(c.targetKbps(), 6000) << "never above the configured ceiling";
  for (int i = 0; i < 50; ++i) c.onSecond(0.5);
  EXPECT_EQ(c.targetKbps(), c.floorKbps()) << "never below the floor";
  EXPECT_EQ(c.floorKbps(), 750);
  modules::WhipBitrateController r(6000);
  EXPECT_TRUE(r.onRemb(2500));
  EXPECT_EQ(r.targetKbps(), 2500);
}

// ---- RTCP feedback ---------------------------------------------------------------

namespace {
void put32(std::vector<uint8_t>& v, uint32_t x) {
  v.push_back(static_cast<uint8_t>(x >> 24));
  v.push_back(static_cast<uint8_t>(x >> 16));
  v.push_back(static_cast<uint8_t>(x >> 8));
  v.push_back(static_cast<uint8_t>(x));
}
std::vector<uint8_t> rr(uint32_t sender, uint32_t media, uint8_t fraction, uint32_t lost, uint32_t lsr, uint32_t dlsr) {
  std::vector<uint8_t> v{0x81, 201, 0, 7};
  put32(v, sender);
  put32(v, media);
  v.push_back(fraction);
  v.push_back(static_cast<uint8_t>(lost >> 16));
  v.push_back(static_cast<uint8_t>(lost >> 8));
  v.push_back(static_cast<uint8_t>(lost));
  put32(v, 1000);  // highest seq
  put32(v, 42);    // jitter
  put32(v, lsr);
  put32(v, dlsr);
  return v;
}
std::vector<uint8_t> psfb(uint8_t fmt, uint8_t pt, uint32_t sender, uint32_t media, std::vector<uint8_t> fci) {
  std::vector<uint8_t> v{static_cast<uint8_t>(0x80 | fmt), pt, 0, static_cast<uint8_t>(2 + fci.size() / 4)};
  put32(v, sender);
  put32(v, media);
  v.insert(v.end(), fci.begin(), fci.end());
  return v;
}
}  // namespace

TEST(WhipRtcp, ParsesReceiverReportNackPliFirAndRembForOurSsrcOnly) {
  constexpr uint32_t us = 0x11223344, other = 0x55667788;
  auto compound = rr(9, us, 64, 12, 0xABCD0000u, 0x00010000u);
  const auto otherRr = rr(9, other, 255, 99, 0, 0);
  compound.insert(compound.end(), otherRr.begin(), otherRr.end());
  const auto nack = psfb(1, 205, 9, us, {0x00, 0x10, 0x00, 0x05});  // PID 16, BLP bits 0 and 2
  const auto pli = psfb(1, 206, 9, us, {});
  auto firFci = std::vector<uint8_t>{};
  put32(firFci, us);
  put32(firFci, 0x01000000u);
  const auto fir = psfb(4, 206, 9, 0, firFci);
  auto rembFci = std::vector<uint8_t>{'R', 'E', 'M', 'B', 1, static_cast<uint8_t>((3 << 2) | 0), 0x30, 0xD4};
  put32(rembFci, us);
  const auto remb = psfb(15, 206, 9, 0, rembFci);
  for (const auto* part : {&nack, &pli, &fir, &remb}) compound.insert(compound.end(), part->begin(), part->end());
  ASSERT_TRUE(modules::looksLikeRtcp(compound.data(), compound.size()));
  modules::RtcpFeedback fb;
  modules::parseRtcpFeedback(compound.data(), compound.size(), us, fb);
  EXPECT_EQ(fb.receiverReports, 1);
  EXPECT_EQ(fb.fractionLost, 64);
  EXPECT_EQ(fb.cumulativeLost, 12);
  EXPECT_EQ(fb.jitter, 42u);
  EXPECT_EQ(fb.lastSr, 0xABCD0000u);
  EXPECT_EQ(fb.nackPackets, 1);
  EXPECT_EQ(fb.nackLostPackets, 3);
  EXPECT_EQ(fb.pli, 1);
  EXPECT_EQ(fb.fir, 1);
  EXPECT_EQ(fb.rembBps, static_cast<int64_t>(0x30D4) << 3);
  modules::RtcpFeedback none;
  modules::parseRtcpFeedback(pli.data(), pli.size(), other, none);
  EXPECT_EQ(none.pli, 0) << "a PLI for another SSRC is not ours";
}

TEST(WhipRtcp, RoundTripFromLsrAndDlsr) {
  // now = 100.5 s (middle 32 bits), LSR = 100.0 s, DLSR = 0.25 s -> RTT 250 ms.
  const uint64_t ntpNow = (100ull << 32) | (1ull << 31);
  const uint32_t lsr = 100u << 16;
  const uint32_t dlsr = 1u << 14;
  EXPECT_NEAR(modules::rtcpRoundTripMs(ntpNow, lsr, dlsr), 250.0, 0.1);
  EXPECT_EQ(modules::rtcpRoundTripMs(ntpNow, 0, dlsr), -1.0);
}

// ---- H.264 access units --------------------------------------------------------------

TEST(H264AccessUnit, DropsAudAndFillerAndKeepsTheEncodersParameterSets) {
  modules::H264ParameterSetCache cache;
  const auto au = concat({kAud, sps(), pps(), idrSlice(100), nal(0x0C, 20, 0xFF)});
  const auto out = cache.normalize(au.data(), au.size());
  EXPECT_TRUE(out.idr);
  EXPECT_TRUE(out.carriedParameterSets);
  EXPECT_FALSE(out.injectedParameterSets);
  EXPECT_EQ(out.nalCount, 3);
  EXPECT_EQ(out.annexB, concat({sps(), pps(), idrSlice(100)}));
}

TEST(H264AccessUnit, PutsCachedSpsPpsInFrontOfAnIdrThatLacksThem) {
  modules::H264ParameterSetCache cache;
  const auto first = concat({kAud, sps(), pps(), idrSlice(50)});
  (void)cache.normalize(first.data(), first.size());
  const auto p = concat({kAud, pSlice(40)});
  EXPECT_EQ(cache.normalize(p.data(), p.size()).annexB, pSlice(40));
  const auto bareIdr = concat({kAud, idrSlice(60)});
  const auto out = cache.normalize(bareIdr.data(), bareIdr.size());
  EXPECT_TRUE(out.injectedParameterSets);
  EXPECT_EQ(out.annexB, concat({sps(), pps(), idrSlice(60)}));
  modules::H264ParameterSetCache empty;
  EXPECT_TRUE(empty.normalize(bareIdr.data(), bareIdr.size()).missingParameterSets);
}

TEST(H264AccessUnit, ConvertsAvccAndThreeByteStartCodes) {
  std::vector<uint8_t> avcc;
  for (const auto& n : {sps(), pps(), idrSlice(30)}) {
    put32(avcc, static_cast<uint32_t>(n.size() - 4));
    avcc.insert(avcc.end(), n.begin() + 4, n.end());
  }
  EXPECT_EQ(modules::detectH264Framing(avcc.data(), avcc.size()), modules::H264Framing::Avcc);
  modules::H264ParameterSetCache cache;
  EXPECT_EQ(cache.normalize(avcc.data(), avcc.size()).annexB, concat({sps(), pps(), idrSlice(30)}));
  std::vector<uint8_t> shortCodes{0, 0, 1, 0x67, 1, 2, 0, 0, 1, 0x68, 3, 0, 0, 1, 0x65, 9, 9};
  modules::H264ParameterSetCache c2;
  const auto out = c2.normalize(shortCodes.data(), shortCodes.size());
  EXPECT_EQ(out.nalCount, 3);
  EXPECT_EQ(out.annexB, (std::vector<uint8_t>{0, 0, 0, 1, 0x67, 1, 2, 0, 0, 0, 1, 0x68, 3, 0, 0, 0, 1, 0x65, 9, 9}));
}

// ---- media clock and Opus framing ---------------------------------------------------------

TEST(RemoteMediaClock, MapsOneSteadyClockOntoEveryRtpClock) {
  const int64_t epoch = 5'000'000'000LL;
  modules::RemoteMediaClock clock(epoch);
  EXPECT_EQ(clock.rtp(epoch, 90000, 1000), 1000u);
  EXPECT_EQ(clock.rtp(epoch + 1'000'000'000LL, 90000, 1000), 91000u);
  EXPECT_EQ(clock.rtp(epoch + 20'000'000LL, 48000, 0), 960u);
  EXPECT_EQ(clock.rtp(epoch - 1'000'000'000LL, 48000, 0), static_cast<uint32_t>(-48000));
  EXPECT_EQ(clock.rtp(epoch + 1'000'000'000LL * 86400 * 3, 90000, 0),
            static_cast<uint32_t>(90000ull * 86400 * 3));  // wraps mod 2^32, no overflow
  // The same instant read on both clocks is the same media time.
  const int64_t t = epoch + 1'234'567'890LL;
  const double videoSeconds = static_cast<double>(clock.rtp(t, 90000, 0)) / 90000.0;
  const double audioSeconds = static_cast<double>(clock.rtp(t, 48000, 0)) / 48000.0;
  EXPECT_NEAR(videoSeconds, audioSeconds, 1.0 / 48000.0);
}

// Convention (review finding 7): the core's audio grid time (outputScheduled100ns)
// is the SCHEDULED START of the tick, the time of the block's FIRST sample; the
// shipping stream sender stamps it the same way (#538). The tap carries it as
// the block's start and the assembler stamps from it.
TEST(OpusFrameAssembler, StampsEachFrameWithItsFirstSampleAndAdvancesBy960) {
  modules::OpusFrameAssembler a;
  std::vector<float> block(960 * 2, 0.25f);
  std::vector<modules::OpusFrameAssembler::Frame> frames;
  const int64_t start0 = 10'000'000'000LL;  // the block's FIRST sample
  EXPECT_EQ(a.push(block.data(), 960, start0, frames), 1);
  ASSERT_EQ(frames.size(), 1u);
  EXPECT_EQ(frames[0].firstSampleSteadyNs, start0) << "a block is stamped by its first sample, not its last";
  EXPECT_EQ(frames[0].pcm.size(), 1920u);
  // 10 ms blocks with jittery grid times keep the exact 20 ms cadence.
  frames.clear();
  std::vector<float> half(480 * 2, 0.5f);
  EXPECT_EQ(a.push(half.data(), 480, start0 + 20'300'000LL, frames), 0);
  EXPECT_EQ(a.push(half.data(), 480, start0 + 29'800'000LL, frames), 1);
  ASSERT_EQ(frames.size(), 1u);
  EXPECT_EQ(frames[0].firstSampleSteadyNs, start0 + 20'000'000LL);
  modules::RemoteMediaClock clock(0);
  EXPECT_EQ(clock.rtp(frames[0].firstSampleSteadyNs, 48000, 0) - clock.rtp(start0, 48000, 0), 960u);
  EXPECT_EQ(a.resyncs(), 0u);
}

// Rehearsal 2026-12-20: the A1 monitor audio played ~86 ms behind the picture. The browser's audio jitter
// buffer sat at ~80 ms (video 45 ms) because Opus left in bursts: it was sent after each video batch on the
// media thread. Audio now leaves on its own steady media clock (AudioPacer). Both tracks use 20 ms frames: 10 ms
// monitor frames measured no lower glass-to-ear (#1505 round 2) while the producer ticks every 20 ms.
// Portable (every build): the assembler, the pacer and the audio thread's wake planner.
TEST(WhipAudio, TheHotPathMakesOneTwentyMsFramePerTickWithoutAllocatingAFrame) {
  modules::OpusFrameAssembler a;
  std::vector<float> block(960 * 2, 0.2f);
  const int64_t start = 5'000'000'000LL;
  std::vector<int64_t> stamps;
  const auto collect = [&](const float* pcm, int64_t first) { ASSERT_TRUE(pcm); stamps.push_back(first); };
  EXPECT_EQ(a.pushEach(block.data(), 960, start, collect), 1) << "a 20 ms tick block makes one 20 ms frame";
  EXPECT_EQ(a.pushEach(block.data(), 960, start + 20'000'000LL, collect), 1);
  ASSERT_EQ(stamps.size(), 2u);
  EXPECT_EQ(stamps[0], start);
  EXPECT_EQ(stamps[1], start + 20'000'000LL);
}

namespace {
constexpr int64_t kMs = 1'000'000LL;
const unsigned char kOne[1] = {1};
}  // namespace

TEST(AudioPacer, SendsOnTheMediaClockWhileTheProducerIsBursty) {
  // 20 ms producer blocks (one 20 ms frame each) delivered in pairs every 40 ms (the old pattern behind each
  // video batch). Lateness is sampled once per block.
  modules::AudioPacer pacer;
  std::vector<int64_t> sentAt;
  std::vector<int64_t> order;
  int block = 0;
  for (int64_t now = 0; now <= 2100 * kMs; now += kMs) {
    while (block < 100 && (static_cast<int64_t>(block / 2) + 1) * 40 * kMs <= now) {
      pacer.noteBlock(block * 20 * kMs, now);
      pacer.add(block * 20 * kMs, now, kOne, 1);
      ++block;
    }
    while (const auto* p = pacer.peekDue(now)) { sentAt.push_back(now); order.push_back(p->firstSampleSteadyNs); pacer.pop(); }
  }
  ASSERT_EQ(sentAt.size(), 100u);
  for (size_t i = 1; i < sentAt.size(); ++i) {
    EXPECT_EQ(sentAt[i] - sentAt[i - 1], 20 * kMs) << "packet " << i << " left off the 20 ms grid";
    EXPECT_GT(order[i], order[i - 1]) << "never reordered";
  }
  EXPECT_LE(pacer.offsetNs(), 40 * kMs) << "held no longer than the producer's lateness";
}

TEST(AudioPacer, AThreeBlockStallNeitherHoldsTheStreamNorMovesThePicture) {
  // Review of #1505 (round 2): lateness is sampled once per producer BLOCK, so a 60 ms producer stall is 3 samples
  // in a 100-block window, which the p95 ignores.
  modules::AudioPacer pacer;
  const auto drain = [&] { while (pacer.peekDue(INT64_MAX - 1)) pacer.pop(); };
  int64_t block = 0;
  const auto deliver = [&](int64_t arrivalNs) {
    const int64_t start = block * 20 * kMs;
    pacer.noteBlock(start, arrivalNs);
    const int64_t d0 = pacer.add(start, arrivalNs, kOne, 1);
    ++block;
    return d0 - start;
  };
  for (int k = 0; k < 100; ++k) { deliver(block * 20 * kMs + 2 * kMs); drain(); }
  EXPECT_EQ(pacer.offsetNs(), 2 * kMs);
  // The stall: three blocks arrive together, 60 ms after the first one's start.
  const int64_t stallArrival = (block + 3) * 20 * kMs;
  for (int k = 0; k < 3; ++k) deliver(stallArrival);
  drain();
  EXPECT_EQ(pacer.offsetNs(), 2 * kMs) << "three late blocks are an outlier, not the new normal";
  for (int k = 0; k < 100; ++k) {
    EXPECT_EQ(deliver(block * 20 * kMs + 2 * kMs), 2 * kMs) << "block " << k << " after the stall held by it";
    drain();
  }
}

TEST(AudioPacer, ALateFrameGoesAtOnceTheQueueIsBoundedAndNothingAllocates) {
  modules::AudioPacer pacer;
  for (int k = 0; k < 20; ++k) { pacer.noteBlock(k * 20 * kMs, k * 20 * kMs + 2 * kMs); pacer.add(k * 20 * kMs, k * 20 * kMs + 2 * kMs, kOne, 1); }
  int popped = 0;
  while (pacer.peekDue(1'000 * kMs)) { pacer.pop(); ++popped; }
  EXPECT_EQ(popped, 20);
  EXPECT_EQ(pacer.add(400 * kMs, 435 * kMs, kOne, 1), 435 * kMs) << "a frame 35 ms late is due on arrival";
  EXPECT_LE(pacer.offsetNs(), modules::AudioPacer::kMaxOffsetNs);
  std::vector<unsigned char> huge(modules::AudioPacer::kMaxPacketBytes + 1, 0);
  EXPECT_EQ(pacer.add(410 * kMs, 411 * kMs, huge.data(), huge.size()), -1) << "larger than any Opus packet";
  EXPECT_EQ(pacer.refused(), 1u);
  for (size_t k = 0; k < modules::AudioPacer::kSlots + 5; ++k) pacer.add((500 + k) * kMs, (500 + k) * kMs, kOne, 1);
  EXPECT_EQ(pacer.queued(), modules::AudioPacer::kSlots) << "a full pool drops its oldest, never grows";
  EXPECT_GE(pacer.overflowed(), 5u);
  pacer.reset();
  EXPECT_EQ(pacer.offsetNs(), 0);
  EXPECT_EQ(pacer.queued(), 0u);
  EXPECT_EQ(pacer.nextDueNs(), INT64_MAX);
}

TEST(AudioTapWake, ANotifyBeforeTheWaitIsNeverLost) {
  // Review of #1505 (round 2): the real-time audio worker may not touch a condition variable. The wake is an
  // atomic sequence plus a latched platform event, so a notify that lands before the consumer waits still wakes it.
  modules::AudioTapWake wake;
  wake.notify();
  const auto t0 = std::chrono::steady_clock::now();
  EXPECT_TRUE(wake.wait(5'000 * kMs));
  EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::milliseconds(500));
  EXPECT_EQ(wake.seq(), 1u);
  EXPECT_FALSE(wake.wait(20 * kMs)) << "consumed: no second wake without a notify";
}

TEST(AudioTapWake, PingPongNeverLosesAWake) {
  modules::AudioTapWake wake;
  std::atomic<uint64_t> acked{0};
  constexpr uint64_t kRounds = 2000;
  std::thread producer([&] {
    for (uint64_t i = 1; i <= kRounds; ++i) {
      while (acked.load(std::memory_order_acquire) < i - 1) std::this_thread::yield();
      wake.notify();  // races the consumer's check-then-wait every round
    }
  });
  const auto t0 = std::chrono::steady_clock::now();
  bool timedOut = false;
  for (uint64_t i = 1; i <= kRounds && !timedOut; ++i) {
    while (wake.seq() < i) {
      if (!wake.wait(2'000 * kMs) && wake.seq() < i) { timedOut = true; break; }
    }
    acked.store(i, std::memory_order_release);
  }
  acked.store(kRounds, std::memory_order_release);
  producer.join();
  EXPECT_FALSE(timedOut) << "a wake was lost";
  EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(10));
}

TEST(RemoteAudioTap, APushRingsTheConsumersWakeWithoutBlocking) {
  modules::RemoteAudioTaps taps;
  std::vector<float> block(960 * 2, 0.f);
  EXPECT_TRUE(taps.monitor.push(block.data(), 960, 2, 48000, 1));
  EXPECT_EQ(taps.wake.seq(), 1u);
  EXPECT_TRUE(taps.wake.wait(0));
}

TEST(RemoteVideoOutputRpc, TheSnapshotNamesEveryAudioDropSeparately) {
  // Review of #1505 (round 2): audio drops are counted where they happen and reported under their own names.
  auto parts = modules::createStubModules();
  corevideo::core::MediaCore core(std::move(parts));
  const auto snapshot = core.sessionState();
  const auto* node = snapshot.get("compositor") ? snapshot.get("compositor")->get("remoteVideoOutput") : nullptr;
  ASSERT_TRUE(node && node->get("drops"));
  const auto* drops = node->get("drops");
  for (const char* key : {"audioRingFull", "audioNotConnected", "audioBadFormat", "audioTrackClosed", "audioPacerOverflow",
                          "audioPacerRefused", "audioSendFailed"})
    EXPECT_TRUE(drops->get(key) != nullptr) << key;
}

TEST(AudioWake, NothingOwnedAndNothingQueuedWaitsWithoutATimeout) {
  modules::AudioWakeInputs in;
  in.nowNs = 1'000 * kMs;
  EXPECT_FALSE(modules::audioWakeDeadline(in).has_value());
  in.nextDueNs = 900 * kMs;  // a stale queue on a disconnected publisher is no reason to wake
  EXPECT_FALSE(modules::audioWakeDeadline(in).has_value());
}

TEST(AudioWake, WakesForTheNextDuePacketOrTheNextExpectedBlockNeverSooner) {
  modules::AudioWakeInputs in;
  in.nowNs = 1'000 * kMs;
  in.owned = true;
  in.connected = true;
  in.nextDueNs = 1'003 * kMs;
  in.lastBlockArrivalNs = 995 * kMs;
  EXPECT_EQ(modules::audioWakeDeadline(in).value(), 1'003 * kMs);
  in.nextDueNs = INT64_MAX;
  EXPECT_EQ(modules::audioWakeDeadline(in).value(), 995 * kMs + 20 * kMs + modules::kAudioBlockSlackNs);
  in.nextDueNs = 999 * kMs;  // already due (sent this pass): never a zero wait
  EXPECT_EQ(modules::audioWakeDeadline(in).value(), 1'000 * kMs + modules::kAudioMinWaitNs);
}

TEST(AudioWake, ADisconnectedPublisherWithOverdueWorkCannotSpin) {
  // Review of #1505: overdue packets on a disconnected publisher made the thread wait_for(0) in a loop.
  modules::AudioWakeInputs in;
  in.owned = true;
  in.connected = false;
  in.nextDueNs = 1 * kMs;           // overdue, ignored while disconnected (the queue is dropped)
  in.lastBlockArrivalNs = 1 * kMs;  // no blocks arrive (the producer stopped)
  int wakeups = 0;
  for (in.nowNs = 10 * kMs; in.nowNs < 1'010 * kMs; ++wakeups) in.nowNs = modules::audioWakeDeadline(in).value();
  EXPECT_LE(wakeups, 1000 / 20 + 1) << "at most one wake per fallback period";
}

TEST(OpusFrameAssembler, ResyncsOnAGapInsteadOfPlayingLate) {
  modules::OpusFrameAssembler a;
  std::vector<float> block(960 * 2, 0.1f);
  std::vector<modules::OpusFrameAssembler::Frame> frames;
  a.push(block.data(), 960, 1'000'000'000LL, frames);
  frames.clear();
  // 200 ms of blocks never arrived (the tap dropped them).
  a.push(block.data(), 960, 1'220'000'000LL, frames);
  ASSERT_EQ(frames.size(), 1u);
  EXPECT_EQ(frames[0].firstSampleSteadyNs, 1'220'000'000LL);
  EXPECT_EQ(a.resyncs(), 1u);
}

// A/V alignment: a multiview pass submitted at T and the audio tick scheduled
// at T (its first sample) leave with the same media time on their RTP clocks.
TEST(RemoteMediaClock, AVideoPassAndTheAudioTickAtTheSameInstantGetTheSameMediaTime) {
  const int64_t t = 7'000'000'000LL;
  modules::RemoteMediaClock clock(t - 3'000'000'000LL);
  modules::OpusFrameAssembler a;
  std::vector<float> block(960 * 2, 0.f);
  std::vector<modules::OpusFrameAssembler::Frame> frames;
  a.push(block.data(), 960, t, frames);  // what the audio worker pushes for the tick at T
  ASSERT_EQ(frames.size(), 1u);
  const double audioSeconds = static_cast<double>(clock.rtp(frames[0].firstSampleSteadyNs, 48000, 0)) / 48000.0;
  const double videoSeconds = static_cast<double>(clock.rtp(t, 90000, 0)) / 90000.0;  // unit.contentSteadyNs = T
  EXPECT_NEAR(audioSeconds, videoSeconds, 1.0 / 48000.0) << "audio is off by "
      << (audioSeconds - videoSeconds) * 1000.0 << " ms";
}

// ---- audio tap: wait-free for the audio worker --------------------------------------------

TEST(RemoteAudioTap, PushNeverWaitsForAStalledConsumerAndCountsTheDrops) {
  modules::RemoteAudioRing ring;
  std::vector<float> pcm(960 * 2, 0.f);
  int64_t worstNs = 0;
  for (int i = 0; i < 5000; ++i) {
    const auto t0 = std::chrono::steady_clock::now();
    (void)ring.push(pcm.data(), 960, 2, 48000, i * 20'000'000LL);
    worstNs = std::max<int64_t>(worstNs, std::chrono::duration_cast<std::chrono::nanoseconds>(
                                             std::chrono::steady_clock::now() - t0).count());
  }
  EXPECT_EQ(ring.pushed(), static_cast<uint64_t>(modules::RemoteAudioRing::kSlots));
  EXPECT_EQ(ring.dropped(), 5000u - modules::RemoteAudioRing::kSlots);
  EXPECT_LT(worstNs, 2'000'000) << "push must be a bounded copy, never a wait";
  const auto* first = ring.peek();
  ASSERT_TRUE(first);
  EXPECT_EQ(first->startSteadyNs, 0);
  ring.release();
  EXPECT_TRUE(ring.push(pcm.data(), 960, 2, 48000, 1));
  EXPECT_FALSE(ring.push(pcm.data(), 960, 1, 48000, 1)) << "mono is refused, not misread";
  for (int i = 0; i < 4; ++i) { ASSERT_TRUE(ring.peek()); ring.release(); }  // room for the next push
  ring.requestDrain();  // any thread
  EXPECT_TRUE(ring.push(pcm.data(), 960, 2, 48000, 99)) << "the producer keeps working";
  const auto* after = ring.peek();  // the consumer executes the drain
  ASSERT_TRUE(after);
  EXPECT_EQ(after->startSteadyNs, 99) << "only blocks pushed after the drain request remain";
  ring.release();
  EXPECT_EQ(ring.peek(), nullptr);
}

// ---- shared multiview encode -----------------------------------------------------------------

namespace {

// Emits fake H.264 access units at the configured fps: an IDR (with SPS/PPS)
// first and on request, P-slices otherwise. PTS = sequence / fps, the MF
// encoder's stamp.
class FakeEncoder final : public modules::GpuVideoEncoder {
 public:
  struct Counters {
    std::atomic<int> starts{0}, stops{0}, keyframeRequests{0}, bitrateChanges{0};
    std::atomic<int> lastBitrate{0}, liveNow{0};
    std::atomic<int> idrsEmitted{0}, unitsEmitted{0};
    std::atomic<bool> refuseStart{false};
    std::atomic<bool> parameterSetsOnlyOnce{false};  // later IDRs carry no SPS/PPS
  };
  explicit FakeEncoder(std::shared_ptr<Counters> c) : c_(std::move(c)) {}
  ~FakeEncoder() override { stop(); }
  bool start(const modules::GpuVideoEncoderConfig& config, modules::GpuEncodedChunkSink sink) override {
    if (c_->refuseStart) return false;
    config_ = config;
    sink_ = std::move(sink);
    running_ = true;
    c_->starts++;
    c_->liveNow++;
    c_->lastBitrate = config.bitrateKbps;
    thread_ = std::thread([this] {
      int64_t seq = 0;
      auto next = std::chrono::steady_clock::now();
      while (running_) {
        const bool idr = seq == 0 || forceIdr_.exchange(false);
        const bool withSets = idr && (seq == 0 || !c_->parameterSetsOnlyOnce.load());
        const auto au = idr ? (withSets ? concat({kAud, sps(), pps(), idrSlice()}) : concat({kAud, idrSlice()}))
                            : concat({kAud, pSlice()});
        modules::GpuEncodedChunk chunk;
        chunk.data = au.data();
        chunk.size = au.size();
        chunk.keyframe = idr;
        chunk.pts100ns = seq * 10'000'000LL / config_.fps;
        chunk.timingValid = true;
        sink_(chunk);
        c_->unitsEmitted++;
        if (idr) c_->idrsEmitted++;
        ++seq;
        next += std::chrono::microseconds(1'000'000 / config_.fps);
        std::this_thread::sleep_until(next);
      }
    });
    return true;
  }
  bool submit(const modules::GpuVideoEncoderFrame&) override { return running_; }
  bool requestKeyframe() override {
    c_->keyframeRequests++;
    forceIdr_ = true;
    return true;
  }
  bool setTargetBitrateKbps(int kbps) override {
    c_->bitrateChanges++;
    c_->lastBitrate = kbps;
    return true;
  }
  void stop() override {
    if (running_.exchange(false)) {
      if (thread_.joinable()) thread_.join();
      c_->stops++;
      c_->liveNow--;
    }
  }
  bool healthy() const override { return true; }

 private:
  std::shared_ptr<Counters> c_;
  modules::GpuVideoEncoderConfig config_;
  modules::GpuEncodedChunkSink sink_;
  std::atomic<bool> running_{false};
  std::atomic<bool> forceIdr_{false};
  std::thread thread_;
};

std::shared_ptr<modules::MultiviewEncodeTap> publishedTap() {
  auto tap = std::make_shared<modules::MultiviewEncodeTap>();
  tap->publish("0x1234", 1920, 1080, nullptr);
  return tap;
}

std::shared_ptr<modules::MultiviewEncodeHub> fakeHub(std::shared_ptr<FakeEncoder::Counters> counters,
                                                     bool publishPicture = true, int lanes = 1) {
  std::vector<std::shared_ptr<modules::MultiviewEncodeTap>> taps;
  for (int i = 0; i < lanes; ++i) {
    auto tap = std::make_shared<modules::MultiviewEncodeTap>();
    if (publishPicture) tap->publish("0x1234", 1920, 1080, nullptr);
    taps.push_back(tap);
  }
  return std::make_shared<modules::MultiviewEncodeHub>(
      taps, [counters] { return std::make_unique<FakeEncoder>(counters); });
}

modules::MultiviewEncodeHub::Consumer consumer(const std::string& name, modules::MultiviewEncodeProfile profile,
                                               std::function<void(const modules::MultiviewEncodedUnit&)> onUnit = {},
                                               std::function<void(const std::string&, const std::string&)> onFailure = {}) {
  modules::MultiviewEncodeHub::Consumer c;
  c.name = name;
  c.profile = profile;
  c.onUnit = onUnit ? std::move(onUnit) : [](const modules::MultiviewEncodedUnit&) {};
  c.onFailure = std::move(onFailure);
  return c;
}

const modules::MultiviewEncodeProfile kSrt30{1920, 1080, 30, 4000, 1.0};
const modules::MultiviewEncodeProfile kWhip60{1920, 1080, 60, 6000, 1.0};

}  // namespace

// DESIGN RULE (2026-12-19): one output never degrades another. Consumers share
// an encoder only with an IDENTICAL profile; a different profile gets its own
// session (lane); with no free lane the NEWCOMER fails loudly and the running
// consumer is untouched; nobody's encoder restarts because another attached.

TEST(MultiviewEncodeHub, IdenticalProfilesShareOneSession) {
  auto counters = std::make_shared<FakeEncoder::Counters>();
  auto hub = fakeHub(counters, true, 2);
  std::atomic<int> a{0}, b{0};
  const auto idA = hub->attach(consumer("srt", kSrt30, [&](const auto&) { a++; }));
  ASSERT_TRUE(waitFor([&] { return a.load() > 3; }, 3000));
  const auto idB = hub->attach(consumer("whip", kSrt30, [&](const auto&) { b++; }));
  ASSERT_TRUE(waitFor([&] { return b.load() > 3; }, 3000));
  EXPECT_EQ(counters->starts.load(), 1) << "identical profiles share one encoder session";
  EXPECT_EQ(hub->consumerStatus(idA).lane, hub->consumerStatus(idB).lane);
  EXPECT_EQ(hub->consumerStatus(idA).consumers, 2);
  hub->detach(idA);
  const int afterDetach = a.load();
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  EXPECT_EQ(a.load(), afterDetach) << "no delivery after detach returns";
  EXPECT_EQ(counters->liveNow.load(), 1);
  hub->detach(idB);
  ASSERT_TRUE(waitFor([&] { return counters->liveNow.load() == 0; }, 2000)) << "the last detach frees the session";
}

TEST(MultiviewEncodeHub, ADifferentProfileGetsItsOwnSessionAndNeverRestartsTheFirst) {
  auto counters = std::make_shared<FakeEncoder::Counters>();
  auto hub = fakeHub(counters, true, 2);
  std::atomic<int> a{0}, b{0};
  std::atomic<int> aFps{0}, bFps{0};
  std::atomic<int> failures{0};
  const auto idA = hub->attach(consumer("srt", kSrt30, [&](const auto& u) { a++; aFps = u.fps; },
                                        [&](const std::string&, const std::string&) { failures++; }));
  ASSERT_TRUE(waitFor([&] { return a.load() > 3; }, 3000));
  const auto idB = hub->attach(consumer("whip", kWhip60, [&](const auto& u) { b++; bFps = u.fps; }));
  ASSERT_TRUE(waitFor([&] { return b.load() > 3; }, 3000));
  EXPECT_EQ(counters->starts.load(), 2) << "a different profile takes its own session";
  EXPECT_EQ(counters->stops.load(), 0) << "the running consumer's encoder was never restarted";
  EXPECT_EQ(aFps.load(), 30);
  EXPECT_EQ(bFps.load(), 60);
  EXPECT_NE(hub->consumerStatus(idA).lane, hub->consumerStatus(idB).lane);
  EXPECT_EQ(hub->consumerStatus(idA).active.fps, 30);
  EXPECT_EQ(hub->consumerStatus(idA).active.bitrateKbps, 4000);
  // Detaching the newcomer leaves the first consumer's session alone too.
  hub->detach(idB);
  const int before = a.load();
  // A condition, not a fixed window: a loaded runner may deliver fewer than six
  // 30 fps frames in any given 300 ms, which says nothing about the hub.
  EXPECT_TRUE(waitFor([&] { return a.load() > before + 5; }, 5000)) << "the first consumer kept receiving";
  EXPECT_EQ(counters->stops.load(), 1) << "only the newcomer's session stopped";
  EXPECT_EQ(failures.load(), 0);
  hub->detach(idA);
}

TEST(MultiviewEncodeHub, WithNoFreeLaneOnlyTheNewcomerFailsLoudly) {
  auto counters = std::make_shared<FakeEncoder::Counters>();
  auto hub = fakeHub(counters, true, 1);
  std::atomic<int> a{0}, aFailures{0};
  std::mutex m;
  std::string bReason, bSentence;
  const auto idA = hub->attach(consumer("srt", kSrt30, [&](const auto&) { a++; },
                                        [&](const std::string&, const std::string&) { aFailures++; }));
  ASSERT_TRUE(waitFor([&] { return a.load() > 3; }, 3000));
  const auto idB = hub->attach(consumer("whip", kWhip60, {}, [&](const std::string& r, const std::string& s) {
    std::lock_guard<std::mutex> lock(m);
    bReason = r;
    bSentence = s;
  }));
  ASSERT_TRUE(waitFor([&] { std::lock_guard<std::mutex> lock(m); return !bReason.empty(); }, 3000));
  EXPECT_EQ(bReason, "no-free-encoder-session");
  EXPECT_FALSE(bSentence.empty());
  const int before = a.load();
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  EXPECT_GT(a.load(), before + 5) << "the running consumer is untouched";
  EXPECT_EQ(aFailures.load(), 0) << "a failure reaches only the consumer it belongs to";
  EXPECT_EQ(counters->starts.load(), 1);
  EXPECT_EQ(counters->stops.load(), 0);
  EXPECT_EQ(hub->consumerStatus(idA).active.fps, 30);
  hub->detach(idB);
  hub->detach(idA);
}

TEST(MultiviewEncodeHub, BitrateChangesApplyOnlyToAnOwnedSession) {
  auto counters = std::make_shared<FakeEncoder::Counters>();
  auto hub = fakeHub(counters, true, 2);
  const auto idA = hub->attach(consumer("srt", kSrt30));
  ASSERT_TRUE(waitFor([&] { return hub->consumerStatus(idA).state == "running"; }, 3000));
  const auto idB = hub->attach(consumer("whip", kSrt30));
  ASSERT_TRUE(waitFor([&] { return hub->consumerStatus(idB).state == "running"; }, 3000));
  EXPECT_FALSE(hub->setBitrate(idB, 2000)) << "a shared session never changes rate for one consumer";
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  EXPECT_EQ(counters->bitrateChanges.load(), 0);
  EXPECT_EQ(hub->consumerStatus(idA).active.bitrateKbps, 4000);
  hub->detach(idA);
  ASSERT_TRUE(waitFor([&] { return hub->consumerStatus(idB).consumers == 1; }, 2000));
  EXPECT_TRUE(hub->setBitrate(idB, 2000)) << "an owned session takes live rate changes";
  ASSERT_TRUE(waitFor([&] { return counters->lastBitrate.load() == 2000; }, 2000));
  // A newcomer asking the original profile does not join the lowered session.
  const auto idC = hub->attach(consumer("srt", kSrt30));
  ASSERT_TRUE(waitFor([&] { return hub->consumerStatus(idC).state == "running"; }, 3000));
  EXPECT_NE(hub->consumerStatus(idC).lane, hub->consumerStatus(idB).lane);
  EXPECT_EQ(hub->consumerStatus(idC).active.bitrateKbps, 4000);
  hub->detach(idC);
  hub->detach(idB);
}

// Review of #1494 round 2 (3): with no compositor exporting the taps (none claims them, or the
// monitor renderer could not start) the output fails with that reason, never the silent
// "no-multiview-picture" wait.
TEST(MultiviewEncodeHub, NamesTheMissingExporterInsteadOfASilentWait) {
  auto counters = std::make_shared<FakeEncoder::Counters>();
  auto hub = fakeHub(counters, /*publishPicture=*/false);
  hub->tap()->setExporter(modules::MultiviewEncodeTap::Exporter::None,
                          "the monitor renderer could not start: monitor device unavailable");
  std::mutex m;
  std::string reason, sentence;
  auto profile = kSrt30;
  profile.pictureWaitMs = 300;
  const auto id = hub->attach(consumer("whip", profile, {}, [&](const std::string& r, const std::string& text) {
    std::lock_guard<std::mutex> lock(m);
    reason = r;
    sentence = text;
  }));
  ASSERT_TRUE(waitFor([&] { std::lock_guard<std::mutex> lock(m); return !reason.empty(); }, 3000));
  EXPECT_EQ(reason, "no-multiview-exporter");
  EXPECT_NE(sentence.find("monitor device unavailable"), std::string::npos) << sentence;
  EXPECT_EQ(hub->consumerStatus(id).reason, "no-multiview-exporter");
  EXPECT_EQ(hub->consumerStatus(id).exporter, "none");
  EXPECT_NE(hub->consumerStatus(id).exporterReason.find("monitor device unavailable"), std::string::npos);
  EXPECT_EQ(counters->starts.load(), 0);
  hub->detach(id);
}

// ... and with an exporter that is not drawing the multiview, the reason says so plainly.
TEST(MultiviewEncodeHub, SaysPlainlyWhenTheMultiviewIsNotDrawn) {
  auto counters = std::make_shared<FakeEncoder::Counters>();
  auto hub = fakeHub(counters, /*publishPicture=*/false);
  hub->tap()->setExporter(modules::MultiviewEncodeTap::Exporter::Ready, {});
  std::mutex m;
  std::string reason, sentence;
  auto profile = kSrt30;
  profile.pictureWaitMs = 300;
  const auto id = hub->attach(consumer("whip", profile, {}, [&](const std::string& r, const std::string& text) {
    std::lock_guard<std::mutex> lock(m);
    reason = r;
    sentence = text;
  }));
  ASSERT_TRUE(waitFor([&] { std::lock_guard<std::mutex> lock(m); return !reason.empty(); }, 3000));
  EXPECT_EQ(reason, "no-multiview-picture");
  EXPECT_NE(sentence.find("not being drawn"), std::string::npos) << sentence;
  EXPECT_EQ(hub->consumerStatus(id).exporter, "not-drawing");
  hub->detach(id);
}

TEST(MultiviewEncodeHub, FailsLoudlyAndTakesNoSessionWithoutAPicture) {
  auto counters = std::make_shared<FakeEncoder::Counters>();
  auto hub = fakeHub(counters, /*publishPicture=*/false);
  std::mutex m;
  std::string reason;
  auto profile = kSrt30;
  profile.pictureWaitMs = 300;
  const auto id = hub->attach(consumer("whip", profile, {}, [&](const std::string& r, const std::string&) {
    std::lock_guard<std::mutex> lock(m);
    reason = r;
  }));
  ASSERT_TRUE(waitFor([&] { std::lock_guard<std::mutex> lock(m); return !reason.empty(); }, 3000));
  EXPECT_EQ(reason, "no-multiview-picture");
  EXPECT_EQ(hub->consumerStatus(id).state, "failed");
  EXPECT_EQ(counters->starts.load(), 0);
  EXPECT_FALSE(hub->tap()->enabled.load());
  hub->detach(id);
}

TEST(MultiviewEncodeHub, NamesARefusedSession) {
  auto counters = std::make_shared<FakeEncoder::Counters>();
  counters->refuseStart = true;
  auto hub = fakeHub(counters);
  std::atomic<bool> failed{false};
  const auto id = hub->attach(consumer("whip", kSrt30, {}, [&](const std::string& r, const std::string& s) {
    if (r == "no-free-encoder-session" && s.find("Free a session") != std::string::npos) failed = true;
  }));
  ASSERT_TRUE(waitFor([&] { return failed.load(); }, 5000));
  hub->detach(id);
}

TEST(MultiviewEncodeHub, DetachWaitsForAnInFlightFailureCallbackAndNeverCallsAgain) {
  auto counters = std::make_shared<FakeEncoder::Counters>();
  auto hub = fakeHub(counters, /*publishPicture=*/false);
  std::atomic<bool> inCallback{false}, callbackDone{false};
  std::atomic<int> calls{0};
  auto profile = kSrt30;
  profile.pictureWaitMs = 100;
  const auto id = hub->attach(consumer("whip", profile, {}, [&](const std::string&, const std::string&) {
    calls++;
    inCallback = true;
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    callbackDone = true;
  }));
  ASSERT_TRUE(waitFor([&] { return inCallback.load(); }, 3000));
  hub->detach(id);
  EXPECT_TRUE(callbackDone.load()) << "detach returned while the consumer's failure callback was still running";
  const int callsAtDetach = calls.load();
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  EXPECT_EQ(calls.load(), callsAtDetach) << "a detached consumer was called again";
}

// Round 2, E: the encoder generation keys a consumer's SPS/PPS cache, so it
// must be unique across the hub, not restart at 1 in every session.
TEST(MultiviewEncodeHub, EncoderGenerationsAreUniqueAcrossSessions) {
  auto counters = std::make_shared<FakeEncoder::Counters>();
  auto hub = fakeHub(counters, true, 2);
  std::mutex m;
  std::set<uint64_t> genA, genB;
  const auto idA = hub->attach(consumer("srt", kSrt30, [&](const auto& u) {
    std::lock_guard<std::mutex> lock(m);
    genA.insert(u.encoderGeneration);
  }));
  const auto idB = hub->attach(consumer("whip", kWhip60, [&](const auto& u) {
    std::lock_guard<std::mutex> lock(m);
    genB.insert(u.encoderGeneration);
  }));
  ASSERT_TRUE(waitFor([&] { std::lock_guard<std::mutex> lock(m); return !genA.empty() && !genB.empty(); }, 3000));
  {
    std::lock_guard<std::mutex> lock(m);
    for (auto g : genA) EXPECT_EQ(genB.count(g), 0u) << "two encoder sessions share generation " << g;
  }
  hub->detach(idA);
  hub->detach(idB);
}

// Round 2, F: joiners extend a WAITING session's picture wait while its worker
// reads it. Under ThreadSanitizer (native-stub-tsan) an unsynchronised read is a
// reported race; functionally the longest wait any consumer asked for wins.
TEST(MultiviewEncodeHub, JoinersExtendAWaitingSessionsPictureWaitSafely) {
  auto counters = std::make_shared<FakeEncoder::Counters>();
  auto hub = fakeHub(counters, /*publishPicture=*/false);
  std::atomic<int> failures{0};
  auto first = kSrt30;
  first.pictureWaitMs = 200;
  std::vector<uint64_t> ids;
  ids.push_back(hub->attach(consumer("a", first, {}, [&](const std::string&, const std::string&) { failures++; })));
  for (int i = 0; i < 20; ++i) {  // joiners racing the worker's wait check
    auto joiner = kSrt30;
    joiner.pictureWaitMs = 1200;
    ids.push_back(hub->attach(consumer("j", joiner, {}, [&](const std::string&, const std::string&) { failures++; })));
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  EXPECT_EQ(failures.load(), 0) << "the joiners' longer wait did not apply";
  ASSERT_TRUE(waitFor([&] { return failures.load() == 21; }, 3000)) << "the session never failed: " << failures.load();
  for (auto id : ids) hub->detach(id);
}

TEST(MultiviewEncodeHub, KeyframeRequestsAreCoalescedAndDeferredNeverDropped) {
  auto counters = std::make_shared<FakeEncoder::Counters>();
  auto hub = fakeHub(counters);
  const auto id = hub->attach(consumer("whip", kSrt30));
  // Asked before the encoder exists: applied once it runs, not dropped.
  hub->requestKeyframe(id);
  ASSERT_TRUE(waitFor([&] { return hub->consumerStatus(id).state == "running"; }, 3000));
  ASSERT_TRUE(waitFor([&] { return counters->keyframeRequests.load() >= 1; }, 1000))
      << "a request made while the encoder was starting was dropped";
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  const int before = counters->keyframeRequests.load();
  for (int i = 0; i < 10; ++i) hub->requestKeyframe(id);  // a PLI burst: one IDR
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  hub->requestKeyframe(id);  // inside the 250 ms spacing: deferred, not dropped
  ASSERT_TRUE(waitFor([&] { return counters->keyframeRequests.load() >= before + 2; }, 1000))
      << "a request inside the spacing window was dropped";
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  EXPECT_EQ(counters->keyframeRequests.load(), before + 2) << "a burst must coalesce, not multiply";
  hub->detach(id);
}

// Review of #1508: one lane's encoder stop (a hardware MFT handing off, or a
// driver that drains slowly) must never hold up another lane. Lane A's
// encoder takes 1 s to stop; while it stops, lane B's IDR request is served
// within bounded latency and B keeps encoding. A consumer re-attaching on lane
// A starts a new encoder only after the old one's stop() has returned.
TEST(MultiviewEncodeHub, OneLanesSlowEncoderStopNeverHoldsUpAnotherLane) {
  using Clock = std::chrono::steady_clock;
  struct Trace {
    std::mutex mutex;
    std::map<int, int> open;  // by encoder fps (lane A = 30, lane B = 60)
    int maxOpenOnA = 0;
    Clock::time_point aStopReturned{}, aRestarted{};
    std::vector<Clock::time_point> keyframesOnB;
  };
  auto trace = std::make_shared<Trace>();
  class LaneEncoder final : public modules::GpuVideoEncoder {
   public:
    explicit LaneEncoder(std::shared_ptr<Trace> t) : t_(std::move(t)) {}
    ~LaneEncoder() override { stop(); }
    bool start(const modules::GpuVideoEncoderConfig& config, modules::GpuEncodedChunkSink sink) override {
      fps_ = config.fps;
      {
        std::lock_guard<std::mutex> lock(t_->mutex);
        const int open = ++t_->open[fps_];
        if (fps_ == 30) {
          t_->maxOpenOnA = std::max(t_->maxOpenOnA, open);
          if (t_->aStopReturned != Clock::time_point{}) t_->aRestarted = Clock::now();
        }
      }
      running_ = true;
      thread_ = std::thread([this, sink] {
        static const std::vector<uint8_t> au = concat({kAud, sps(), pps(), idrSlice()});
        int64_t seq = 0;
        while (running_) {
          modules::GpuEncodedChunk chunk;
          chunk.data = au.data();
          chunk.size = au.size();
          chunk.keyframe = true;
          chunk.pts100ns = seq++ * 10'000'000LL / fps_;
          chunk.timingValid = true;
          sink(chunk);
          std::this_thread::sleep_for(std::chrono::milliseconds(1000 / fps_));
        }
      });
      return true;
    }
    bool submit(const modules::GpuVideoEncoderFrame&) override { return running_; }
    bool requestKeyframe() override {
      if (fps_ == 60) {
        std::lock_guard<std::mutex> lock(t_->mutex);
        t_->keyframesOnB.push_back(Clock::now());
      }
      return true;
    }
    void stop() override {
      if (!running_.exchange(false)) return;
      if (thread_.joinable()) thread_.join();
      if (fps_ == 30) std::this_thread::sleep_for(std::chrono::milliseconds(1000));  // a slow stop on lane A
      std::lock_guard<std::mutex> lock(t_->mutex);
      --t_->open[fps_];
      if (fps_ == 30 && t_->aStopReturned == Clock::time_point{}) t_->aStopReturned = Clock::now();
    }
    bool healthy() const override { return true; }

   private:
    std::shared_ptr<Trace> t_;
    int fps_ = 30;
    std::atomic<bool> running_{false};
    std::thread thread_;
  };
  std::vector<std::shared_ptr<modules::MultiviewEncodeTap>> taps;
  for (int i = 0; i < 2; ++i) {
    auto tap = std::make_shared<modules::MultiviewEncodeTap>();
    tap->publish("0x1234", 1920, 1080, nullptr);
    taps.push_back(tap);
  }
  modules::MultiviewEncodeHub hub(taps, [trace] { return std::make_unique<LaneEncoder>(trace); });
  std::atomic<int> aUnits{0}, bUnits{0};
  const auto idA = hub.attach(consumer("srt", kSrt30, [&](const auto&) { aUnits++; }));
  const auto idB = hub.attach(consumer("whip", kWhip60, [&](const auto&) { bUnits++; }));
  ASSERT_TRUE(waitFor([&] { return aUnits.load() > 2 && bUnits.load() > 2; }, 3000));
  std::this_thread::sleep_for(std::chrono::milliseconds(300));  // past the hub's 250 ms IDR spacing

  hub.detach(idA);  // lane A's session retires; its encoder takes 1 s to stop
  ASSERT_TRUE(waitFor([&] { return hub.status().lanesInUse == 1; }, 2000));
  std::this_thread::sleep_for(std::chrono::milliseconds(100));  // the worker is now stopping lane A's encoder
  size_t before;
  {
    std::lock_guard<std::mutex> lock(trace->mutex);
    before = trace->keyframesOnB.size();
  }
  const auto asked = Clock::now();
  hub.requestKeyframe(idB);
  const int bBefore = bUnits.load();
  ASSERT_TRUE(waitFor([&] { std::lock_guard<std::mutex> lock(trace->mutex); return trace->keyframesOnB.size() > before; },
                      3000));
  Clock::time_point served;
  {
    std::lock_guard<std::mutex> lock(trace->mutex);
    served = trace->keyframesOnB.back();
  }
  const auto latencyMs = std::chrono::duration_cast<std::chrono::milliseconds>(served - asked).count();
  EXPECT_LT(latencyMs, 300) << "lane B's IDR waited " << latencyMs << " ms behind lane A's encoder stop";
  // Still inside lane A's one-second stop; a loaded runner oversleeps the fake's
  // 16 ms frame period, so a few units are the proof, not a frame rate.
  EXPECT_TRUE(waitFor([&] { return bUnits.load() > bBefore + 2; }, 600)) << "lane B stopped encoding while lane A stopped";

  // Re-attach on lane A while its old encoder may still be stopping.
  const auto idA2 = hub.attach(consumer("srt", kSrt30, [&](const auto&) { aUnits++; }));
  ASSERT_TRUE(waitFor([&] { return hub.consumerStatus(idA2).state == "running"; }, 5000));
  {
    std::lock_guard<std::mutex> lock(trace->mutex);
    EXPECT_EQ(trace->maxOpenOnA, 1) << "two encoders were open on lane A at once";
    ASSERT_NE(trace->aStopReturned, Clock::time_point{});
    EXPECT_GE(trace->aRestarted, trace->aStopReturned) << "lane A restarted before its old encoder's stop() returned";
  }
  hub.detach(idA2);
  hub.detach(idB);
}

// #1508 review round 3, item 4: a slow encoder START on lane A (a driver taking
// a second, or a start waiting for a retired MFT to free its session) must not
// hold up lane B either: B's IDR is served within bounded latency and B keeps
// encoding while A's start runs.
TEST(MultiviewEncodeHub, OneLanesSlowEncoderStartNeverHoldsUpAnotherLane) {
  using Clock = std::chrono::steady_clock;
  struct Trace {
    std::mutex mutex;
    std::atomic<bool> aStarting{false};
    std::vector<Clock::time_point> keyframesOnB;
  };
  auto trace = std::make_shared<Trace>();
  class StartEncoder final : public modules::GpuVideoEncoder {
   public:
    explicit StartEncoder(std::shared_ptr<Trace> t) : t_(std::move(t)) {}
    ~StartEncoder() override { stop(); }
    bool start(const modules::GpuVideoEncoderConfig& config, modules::GpuEncodedChunkSink sink) override {
      fps_ = config.fps;
      if (fps_ == 30) {  // lane A: a one-second start
        t_->aStarting = true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1000));
        t_->aStarting = false;
      }
      running_ = true;
      thread_ = std::thread([this, sink] {
        static const std::vector<uint8_t> au = concat({kAud, sps(), pps(), idrSlice()});
        int64_t seq = 0;
        while (running_) {
          modules::GpuEncodedChunk chunk;
          chunk.data = au.data();
          chunk.size = au.size();
          chunk.keyframe = true;
          chunk.pts100ns = seq++ * 10'000'000LL / fps_;
          chunk.timingValid = true;
          sink(chunk);
          std::this_thread::sleep_for(std::chrono::milliseconds(1000 / fps_));
        }
      });
      return true;
    }
    bool submit(const modules::GpuVideoEncoderFrame&) override { return running_; }
    bool requestKeyframe() override {
      if (fps_ == 60) {
        std::lock_guard<std::mutex> lock(t_->mutex);
        t_->keyframesOnB.push_back(Clock::now());
      }
      return true;
    }
    void stop() override {
      if (!running_.exchange(false)) return;
      if (thread_.joinable()) thread_.join();
    }
    bool healthy() const override { return true; }

   private:
    std::shared_ptr<Trace> t_;
    int fps_ = 30;
    std::atomic<bool> running_{false};
    std::thread thread_;
  };
  std::vector<std::shared_ptr<modules::MultiviewEncodeTap>> taps;
  for (int i = 0; i < 2; ++i) {
    auto tap = std::make_shared<modules::MultiviewEncodeTap>();
    tap->publish("0x1234", 1920, 1080, nullptr);
    taps.push_back(tap);
  }
  modules::MultiviewEncodeHub hub(taps, [trace] { return std::make_unique<StartEncoder>(trace); });
  std::atomic<int> bUnits{0};
  const auto idB = hub.attach(consumer("whip", kWhip60, [&](const auto&) { bUnits++; }));
  ASSERT_TRUE(waitFor([&] { return bUnits.load() > 2; }, 3000));
  std::this_thread::sleep_for(std::chrono::milliseconds(300));  // past the hub's 250 ms IDR spacing

  const auto idA = hub.attach(consumer("srt", kSrt30));  // lane A's start takes 1 s
  ASSERT_TRUE(waitFor([&] { return trace->aStarting.load(); }, 2000));
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  size_t before;
  {
    std::lock_guard<std::mutex> lock(trace->mutex);
    before = trace->keyframesOnB.size();
  }
  const auto asked = Clock::now();
  hub.requestKeyframe(idB);
  const int bBefore = bUnits.load();
  ASSERT_TRUE(waitFor([&] { std::lock_guard<std::mutex> lock(trace->mutex); return trace->keyframesOnB.size() > before; },
                      3000));
  Clock::time_point served;
  {
    std::lock_guard<std::mutex> lock(trace->mutex);
    served = trace->keyframesOnB.back();
  }
  const auto latencyMs = std::chrono::duration_cast<std::chrono::milliseconds>(served - asked).count();
  EXPECT_LT(latencyMs, 300) << "lane B's IDR waited " << latencyMs << " ms behind lane A's encoder start";
  EXPECT_TRUE(trace->aStarting.load()) << "the check ran after lane A's start finished; it proves nothing";
  // Still inside lane A's one-second start; a loaded runner oversleeps the fake's
  // 16 ms frame period, so a few units are the proof, not a frame rate.
  EXPECT_TRUE(waitFor([&] { return bUnits.load() > bBefore + 2; }, 600)) << "lane B stopped encoding while lane A started";
  ASSERT_TRUE(waitFor([&] { return hub.consumerStatus(idA).state == "running"; }, 5000));
  hub.detach(idA);
  hub.detach(idB);
}

// #1508 review round 4, item 2: lane ops are FIFO, so a start can sit behind a
// slow stop. Stale starts must not open hardware encoders, and a start that
// finishes after its session failed must not report it running.
namespace {
struct LaneOpsTrace {
  std::mutex mutex;
  int starts = 0, stops = 0, open = 0;
  std::atomic<bool> inStart{false};
};
class LaneOpsEncoder final : public modules::GpuVideoEncoder {
 public:
  LaneOpsEncoder(std::shared_ptr<LaneOpsTrace> t, int startMs, int stopMs)
      : t_(std::move(t)), startMs_(startMs), stopMs_(stopMs) {}
  ~LaneOpsEncoder() override { stop(); }
  bool start(const modules::GpuVideoEncoderConfig& config, modules::GpuEncodedChunkSink sink) override {
    t_->inStart = true;
    if (startMs_ > 0) std::this_thread::sleep_for(std::chrono::milliseconds(startMs_));
    {
      std::lock_guard<std::mutex> lock(t_->mutex);
      ++t_->starts;
      ++t_->open;
    }
    t_->inStart = false;
    running_ = true;
    thread_ = std::thread([this, sink, fps = config.fps] {
      static const std::vector<uint8_t> au = concat({kAud, sps(), pps(), idrSlice()});
      int64_t seq = 0;
      while (running_) {
        modules::GpuEncodedChunk chunk;
        chunk.data = au.data();
        chunk.size = au.size();
        chunk.keyframe = true;
        chunk.pts100ns = seq++ * 10'000'000LL / fps;
        chunk.timingValid = true;
        sink(chunk);
        std::this_thread::sleep_for(std::chrono::milliseconds(1000 / fps));
      }
    });
    return true;
  }
  bool submit(const modules::GpuVideoEncoderFrame&) override { return running_; }
  void stop() override {
    if (!running_.exchange(false)) return;
    if (thread_.joinable()) thread_.join();
    if (stopMs_ > 0) std::this_thread::sleep_for(std::chrono::milliseconds(stopMs_));
    std::lock_guard<std::mutex> lock(t_->mutex);
    ++t_->stops;
    --t_->open;
  }
  bool healthy() const override { return true; }

 private:
  std::shared_ptr<LaneOpsTrace> t_;
  int startMs_, stopMs_;
  std::atomic<bool> running_{false};
  std::thread thread_;
};
}  // namespace

// A consumer attaches while the lane's previous encoder is still stopping (its
// start queues behind that stop) and leaves again before the stop finishes:
// its queued start must be dropped, never open an encoder that would only be
// stopped into the grace period (and take a hardware session meanwhile).
TEST(MultiviewEncodeHub, AStartQueuedForASessionThatLostItsConsumersNeverOpensAnEncoder) {
  auto trace = std::make_shared<LaneOpsTrace>();
  auto tap = std::make_shared<modules::MultiviewEncodeTap>();
  tap->publish("0x1234", 1920, 1080, nullptr);
  modules::MultiviewEncodeHub hub(std::vector<std::shared_ptr<modules::MultiviewEncodeTap>>{tap},
                                  [trace] { return std::make_unique<LaneOpsEncoder>(trace, 0, 800); });
  std::atomic<int> units{0};
  const auto first = hub.attach(consumer("whip", kSrt30, [&](const auto&) { units++; }));
  ASSERT_TRUE(waitFor([&] { return units.load() > 0; }, 3000));
  hub.detach(first);  // its encoder takes 800 ms to stop on the lane thread
  ASSERT_TRUE(waitFor([&] { return hub.status().lanesInUse == 0; }, 2000));
  const auto stale = hub.attach(consumer("whip", kSrt30));  // its start queues behind that stop
  std::this_thread::sleep_for(std::chrono::milliseconds(150));  // the worker has queued it
  hub.detach(stale);                                            // ... and it is stale before it runs
  ASSERT_TRUE(waitFor([&] { std::lock_guard<std::mutex> lock(trace->mutex); return trace->stops == 1; }, 3000));
  std::this_thread::sleep_for(std::chrono::milliseconds(300));  // the queued op has run by now
  {
    std::lock_guard<std::mutex> lock(trace->mutex);
    EXPECT_EQ(trace->starts, 1) << "a stale queued start opened an encoder";
    EXPECT_EQ(trace->open, 0);
  }
  std::atomic<int> next{0};
  const auto fresh = hub.attach(consumer("whip", kSrt30, [&](const auto&) { next++; }));
  ASSERT_TRUE(waitFor([&] { return next.load() > 0; }, 3000)) << "the lane did not start again";
  hub.detach(fresh);
}

// fail() while the encoder start is in flight on the lane thread: when the
// start returns, the session stays failed (never reported running) and the
// encoder it opened is stopped.
TEST(MultiviewEncodeHub, AFailureWhileAStartIsInFlightKeepsTheSessionFailedAndStopsTheEncoder) {
  auto trace = std::make_shared<LaneOpsTrace>();
  auto tap = std::make_shared<modules::MultiviewEncodeTap>();
  tap->publish("0x1234", 1920, 1080, nullptr);
  modules::MultiviewEncodeHub hub(std::vector<std::shared_ptr<modules::MultiviewEncodeTap>>{tap},
                                  [trace] { return std::make_unique<LaneOpsEncoder>(trace, 600, 0); });
  std::mutex m;
  std::vector<std::string> reasons;
  const auto id = hub.attach(consumer("whip", kSrt30, {}, [&](const std::string& reason, const std::string&) {
    std::lock_guard<std::mutex> lock(m);
    reasons.push_back(reason);
  }));
  ASSERT_TRUE(waitFor([&] { return trace->inStart.load(); }, 3000));
  // The compositor loses the export while the start is in flight: the worker fails the session.
  tap->clearPublication();
  tap->exportFailed.store(true);
  ASSERT_TRUE(waitFor([&] { return hub.consumerStatus(id).state == "failed"; }, 2000));
  ASSERT_TRUE(waitFor([&] { return !trace->inStart.load(); }, 3000));  // the start has returned
  ASSERT_TRUE(waitFor([&] { std::lock_guard<std::mutex> lock(trace->mutex); return trace->stops == 1; }, 3000))
      << "the encoder a stale start opened was never stopped";
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  EXPECT_EQ(hub.consumerStatus(id).state, "failed") << "a late start overwrote the failure";
  {
    std::lock_guard<std::mutex> lock(trace->mutex);
    EXPECT_EQ(trace->open, 0);
  }
  {
    std::lock_guard<std::mutex> lock(m);
    ASSERT_EQ(reasons.size(), 1u);
    EXPECT_EQ(reasons[0], "multiview-export-failed");
  }
  hub.detach(id);
}

// ---- the core RPC seam ---------------------------------------------------------------------

TEST(RemoteVideoOutputRpc, CoreAnswersSetRemoteVideoOutputAndAlwaysReportsTheNode) {
  auto parts = modules::createStubModules();
  corevideo::core::MediaCore core(std::move(parts));
  EXPECT_NE(std::find(corevideo::core::kCoreRequestTypes.begin(), corevideo::core::kCoreRequestTypes.end(),
                      "set-remote-video-output"),
            corevideo::core::kCoreRequestTypes.end());
  corevideo::rpc::JsonRpcServer rpc(core);
  const auto missing = rpc.handle(Json::Object{{"id", "1"}, {"type", "set-remote-video-output"}});
  EXPECT_FALSE(missing.get("ok")->asBool());
  const auto badTrack = rpc.handle(Json::Object{{"id", "2"}, {"type", "set-remote-video-output"}, {"enabled", true},
                                                {"whipUrl", "https://h/whip"}, {"tracks", Json::Array{Json("video")}}});
  EXPECT_FALSE(badTrack.get("ok")->asBool());
  const auto badFps = rpc.handle(Json::Object{{"id", "3"}, {"type", "set-remote-video-output"}, {"enabled", true},
                                              {"whipUrl", "https://h/whip"}, {"fps", 25}});
  EXPECT_FALSE(badFps.get("ok")->asBool());
  const auto off = rpc.handle(Json::Object{{"id", "4"}, {"type", "set-remote-video-output"}, {"enabled", false}});
  ASSERT_TRUE(off.get("ok")->asBool());
  EXPECT_EQ(off.getString("type"), "remote-video-output");
  // An accepted request names its revision, and the status says which revision it describes and whether a
  // parked failure is retryable: the shell trusts only a status that has caught up with its request.
  const auto on = rpc.handle(Json::Object{{"id", "5"}, {"type", "set-remote-video-output"}, {"enabled", true},
                                          {"whipUrl", "https://h/whip"}});
  ASSERT_TRUE(on.get("ok")->asBool());
  ASSERT_TRUE(on.get("requestRevision") && on.get("requestRevision")->isNumber());
  const auto revision = on.get("requestRevision")->asNumber();
  EXPECT_GE(revision, 1);
  const auto again = rpc.handle(Json::Object{{"id", "6"}, {"type", "set-remote-video-output"}, {"enabled", false}});
  ASSERT_TRUE(again.get("ok")->asBool());
  const auto disableRevision = again.get("requestRevision")->asNumber();
  EXPECT_GT(disableRevision, revision) << "every accepted request is a new revision";
  // #1668: the publisher applies a request on its control thread (with WebRTC:
  // teardown of the enable first), so the status catches up asynchronously and
  // says which request it describes. Reading it right after the reply, under
  // load, found the enable's "starting"/"failed": the status was correct for
  // its revision, the test read too early. The contract the shell relies on:
  // a status at or past the disable's revision is "off", and no status claims
  // that revision before it is true. Wait on that condition, never on time.
  corevideo::rpc::Json snapshot;
  const corevideo::rpc::Json* node = nullptr;
  const auto caughtUp = waitFor([&] {
    snapshot = core.sessionState();
    node = snapshot.get("compositor") ? snapshot.get("compositor")->get("remoteVideoOutput") : nullptr;
    if (!node || !node->get("revision") || !node->get("revision")->isNumber()) return false;
    const auto described = node->get("revision")->asNumber();
    if (described < disableRevision) return false;
    EXPECT_EQ(node->getString("state"), "off") << "a status claiming the disable's revision must be off";
    return true;
  }, 10000);
  ASSERT_TRUE(node) << "compositor.remoteVideoOutput must always be present";
  ASSERT_TRUE(caughtUp) << "the status never caught up with the disable (revision " << disableRevision << "), state "
                        << node->getString("state");
  ASSERT_TRUE(node->get("revision") && node->get("revision")->isNumber());
  ASSERT_TRUE(node->get("retryable") && node->get("retryable")->isBool());
  EXPECT_EQ(node->getString("state"), "off");
  EXPECT_EQ(node->getString("bearerToken"), "none");
  ASSERT_TRUE(node->get("drops"));
  ASSERT_TRUE(node->get("feedback"));
  ASSERT_TRUE(node->get("sessions"));
}

TEST(RemoteVideoOutputRpc, TheBearerTokenNeverAppearsInTheReplyOrTheSnapshot) {
  auto parts = modules::createStubModules();
  corevideo::core::MediaCore core(std::move(parts));
  corevideo::rpc::JsonRpcServer rpc(core);
  const std::string token = "tok-DO-NOT-LEAK-91f2";
  // Unreachable on purpose (port 9 = discard): the request is accepted and
  // the output fails or retries by name; what matters here is the echo.
  const auto reply = rpc.handle(Json::Object{{"id", "1"}, {"type", "set-remote-video-output"}, {"enabled", true},
                                             {"whipUrl", "http://127.0.0.1:9/whip?key=querysecret"},
                                             {"bearerToken", token}, {"tracks", Json::Array{Json("pgm-audio")}}});
  ASSERT_TRUE(reply.get("ok")->asBool());
  EXPECT_EQ(reply.stringify().find(token), std::string::npos);
  EXPECT_EQ(reply.stringify().find("querysecret"), std::string::npos);
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  const auto snapshot = core.sessionState().stringify();
  EXPECT_EQ(snapshot.find(token), std::string::npos);
  EXPECT_EQ(snapshot.find("querysecret"), std::string::npos);
  EXPECT_NE(snapshot.find("\"bearerToken\":\"set\""), std::string::npos);
  (void)rpc.handle(Json::Object{{"id", "2"}, {"type", "set-remote-video-output"}, {"enabled", false}});
}

#if COREVIDEO_HAS_WEBRTC

// ---- RTP packetization of known access units ------------------------------------------------

TEST(WhipRtp, PacketizesAKnownIdrIntoFuaFragmentsWithOneTimestampAndAMarkerOnTheLast) {
  auto config = std::make_shared<rtc::RtpPacketizationConfig>(0xCAFE, "c", 96, 90000);
  config->sequenceNumber = 100;
  rtc::H264RtpPacketizer packetizer(rtc::NalUnit::Separator::StartSequence, config, 1188);
  modules::H264ParameterSetCache cache;
  const auto raw = concat({kAud, sps(), pps(), idrSlice(3000)});
  const auto au = cache.normalize(raw.data(), raw.size());
  rtc::message_vector messages;
  auto message = rtc::make_message(au.annexB.size(), rtc::Message::Binary);
  std::memcpy(message->data(), au.annexB.data(), au.annexB.size());
  message->frameInfo = std::make_shared<rtc::FrameInfo>(uint32_t{123456});
  messages.push_back(message);
  packetizer.outgoing(messages, [](rtc::message_ptr) {});
  // SPS and PPS fit in single-NAL packets; the 3001-byte IDR becomes FU-A.
  ASSERT_GE(messages.size(), 5u);
  std::vector<uint8_t> rebuiltIdr;
  for (size_t i = 0; i < messages.size(); ++i) {
    const auto* rtp = reinterpret_cast<const rtc::RtpHeader*>(messages[i]->data());
    EXPECT_EQ(rtp->timestamp(), 123456u);
    EXPECT_EQ(rtp->seqNumber(), static_cast<uint16_t>(100 + i));
    EXPECT_EQ(rtp->payloadType(), 96);
    EXPECT_EQ(rtp->marker() != 0, i + 1 == messages.size()) << "marker only on the picture's last packet";
    EXPECT_LE(messages[i]->size(), 1188u + 12u);
    const auto* payload = reinterpret_cast<const uint8_t*>(messages[i]->data()) + rtp->getSize();
    const size_t payloadSize = messages[i]->size() - rtp->getSize();
    if (i == 0) EXPECT_EQ(payload[0] & 0x1F, 7);
    if (i == 1) EXPECT_EQ(payload[0] & 0x1F, 8);
    if (i >= 2) {
      ASSERT_EQ(payload[0] & 0x1F, 28) << "FU-A";
      const bool start = payload[1] & 0x80, end = payload[1] & 0x40;
      EXPECT_EQ(start, i == 2);
      EXPECT_EQ(end, i + 1 == messages.size());
      EXPECT_EQ(payload[1] & 0x1F, 5);
      if (start) rebuiltIdr.push_back(static_cast<uint8_t>((payload[0] & 0xE0) | (payload[1] & 0x1F)));
      rebuiltIdr.insert(rebuiltIdr.end(), payload + 2, payload + payloadSize);
    }
  }
  const auto idr = idrSlice(3000);
  EXPECT_EQ(rebuiltIdr, std::vector<uint8_t>(idr.begin() + 4, idr.end())) << "FU-A reassembles byte-exact";
}

TEST(WhipRtp, OpusEncodesTwentyMsCeltStereoFramesAndThePacketizerKeepsTheirTimestamps) {
  int error = 0;
  OpusEncoder* encoder = opus_encoder_create(48000, 2, OPUS_APPLICATION_RESTRICTED_LOWDELAY, &error);
  ASSERT_TRUE(encoder && error == OPUS_OK);
  opus_encoder_ctl(encoder, OPUS_SET_BITRATE(128000));
  std::vector<float> pcm(960 * 2);
  for (size_t i = 0; i < pcm.size(); ++i) pcm[i] = 0.3f * static_cast<float>(std::sin(i * 0.05));
  unsigned char packet[4000];
  const int bytes = opus_encode_float(encoder, pcm.data(), 960, packet, sizeof(packet));
  opus_encoder_destroy(encoder);
  ASSERT_GT(bytes, 0);
  EXPECT_EQ(packet[0] >> 3, 31) << "TOC config 31: CELT-only, fullband, 20 ms";
  EXPECT_TRUE(packet[0] & 0x04) << "stereo";
  auto config = std::make_shared<rtc::RtpPacketizationConfig>(0xBEEF, "c", 111, 48000);
  rtc::OpusRtpPacketizer packetizer(config);
  modules::RemoteMediaClock clock(0);
  rtc::message_vector messages;
  for (int k = 0; k < 3; ++k) {
    auto m = rtc::make_message(static_cast<size_t>(bytes), rtc::Message::Binary);
    std::memcpy(m->data(), packet, static_cast<size_t>(bytes));
    m->frameInfo = std::make_shared<rtc::FrameInfo>(clock.rtp(1'000'000'000LL + k * 20'000'000LL, 48000, 7));
    messages.push_back(m);
  }
  packetizer.outgoing(messages, [](rtc::message_ptr) {});
  ASSERT_EQ(messages.size(), 3u);
  for (int k = 0; k < 3; ++k) {
    const auto* rtp = reinterpret_cast<const rtc::RtpHeader*>(messages[k]->data());
    EXPECT_EQ(rtp->timestamp(), 48007u + 960u * static_cast<uint32_t>(k));
  }
}

#if defined(_WIN32)

// ---- a local fake WHIP endpoint ------------------------------------------------------------

namespace {

struct HttpExchange {
  std::string method, path, body;
  std::map<std::string, std::string> headers;  // lower-case names
};
struct HttpReply {
  int status = 200;
  std::vector<std::pair<std::string, std::string>> headers;
  std::string body;
};

class FakeHttpServer {
 public:
  using Handler = std::function<HttpReply(const HttpExchange&)>;
  explicit FakeHttpServer(Handler handler) : handler_(std::move(handler)) {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    listen_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    bind(listen_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    int len = sizeof(addr);
    getsockname(listen_, reinterpret_cast<sockaddr*>(&addr), &len);
    port_ = ntohs(addr.sin_port);
    ::listen(listen_, 8);
    thread_ = std::thread([this] { loop(); });
  }
  ~FakeHttpServer() {
    stop_ = true;
    closesocket(listen_);
    if (thread_.joinable()) thread_.join();
  }
  int port() const { return port_; }
  std::vector<HttpExchange> log() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return log_;
  }
  int count(const std::string& method) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return static_cast<int>(std::count_if(log_.begin(), log_.end(), [&](const auto& e) { return e.method == method; }));
  }

 private:
  void loop() {
    while (!stop_) {
      SOCKET c = accept(listen_, nullptr, nullptr);
      if (c == INVALID_SOCKET) return;
      std::string data;
      char buf[8192];
      size_t headerEnd = std::string::npos;
      size_t contentLength = 0;
      for (;;) {
        const int n = recv(c, buf, sizeof(buf), 0);
        if (n <= 0) break;
        data.append(buf, static_cast<size_t>(n));
        if (headerEnd == std::string::npos) {
          headerEnd = data.find("\r\n\r\n");
          if (headerEnd != std::string::npos) {
            std::string lower = data.substr(0, headerEnd);
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char ch) { return std::tolower(ch); });
            const auto cl = lower.find("content-length:");
            if (cl != std::string::npos) contentLength = std::stoul(lower.substr(cl + 15));
          }
        }
        if (headerEnd != std::string::npos && data.size() >= headerEnd + 4 + contentLength) break;
      }
      HttpExchange ex;
      if (headerEnd != std::string::npos) {
        const auto firstLineEnd = data.find("\r\n");
        const auto line = data.substr(0, firstLineEnd);
        const auto sp1 = line.find(' '), sp2 = line.rfind(' ');
        ex.method = line.substr(0, sp1);
        ex.path = line.substr(sp1 + 1, sp2 - sp1 - 1);
        size_t pos = firstLineEnd + 2;
        while (pos < headerEnd) {
          const auto eol = data.find("\r\n", pos);
          const auto h = data.substr(pos, eol - pos);
          const auto colon = h.find(':');
          if (colon != std::string::npos) {
            std::string name = h.substr(0, colon);
            std::transform(name.begin(), name.end(), name.begin(), [](unsigned char ch) { return std::tolower(ch); });
            ex.headers[name] = h.substr(h.find_first_not_of(' ', colon + 1));
          }
          pos = eol + 2;
        }
        ex.body = data.substr(headerEnd + 4, contentLength);
      }
      {
        std::lock_guard<std::mutex> lock(mutex_);
        log_.push_back(ex);
      }
      const auto reply = handler_(ex);
      std::string out = "HTTP/1.1 " + std::to_string(reply.status) + " X\r\nConnection: close\r\nContent-Length: " +
                        std::to_string(reply.body.size()) + "\r\n";
      for (const auto& [k, v] : reply.headers) out += k + ": " + v + "\r\n";
      out += "\r\n" + reply.body;
      send(c, out.data(), static_cast<int>(out.size()), 0);
      shutdown(c, SD_SEND);
      closesocket(c);
    }
  }
  Handler handler_;
  SOCKET listen_ = INVALID_SOCKET;
  int port_ = 0;
  std::atomic<bool> stop_{false};
  std::thread thread_;
  mutable std::mutex mutex_;
  std::vector<HttpExchange> log_;
};

// The ingest side of a WHIP loopback: a libdatachannel PeerConnection that
// answers the offer, depacketizes H.264 and counts Opus frames.
struct LoopbackIngest {
  std::shared_ptr<rtc::PeerConnection> pc;
  std::mutex mutex;
  std::vector<std::shared_ptr<rtc::Track>> tracks;
  std::shared_ptr<rtc::Track> video;
  std::atomic<int> videoFrames{0}, idrFrames{0}, audioFrames{0};
  std::vector<uint8_t> firstIdr;

  std::string answer(const std::string& offer) {
    pc = std::make_shared<rtc::PeerConnection>(rtc::Configuration{});
    std::atomic<bool> gathered{false};
    pc->onGatheringStateChange([&](rtc::PeerConnection::GatheringState s) {
      if (s == rtc::PeerConnection::GatheringState::Complete) gathered = true;
    });
    pc->onTrack([this](std::shared_ptr<rtc::Track> track) {
      std::lock_guard<std::mutex> lock(mutex);
      tracks.push_back(track);
      if (track->description().type() == "video") {
        video = track;
        auto depacketizer = std::make_shared<rtc::H264RtpDepacketizer>(rtc::NalUnit::Separator::LongStartSequence);
        depacketizer->addToChain(std::make_shared<rtc::RtcpReceivingSession>());
        track->setMediaHandler(depacketizer);
        track->onFrame([this](rtc::binary frame, rtc::FrameInfo) {
          videoFrames++;
          for (size_t i = 0; i + 4 < frame.size(); ++i) {
            if (frame[i] == std::byte{0} && frame[i + 1] == std::byte{0} && frame[i + 2] == std::byte{0} &&
                frame[i + 3] == std::byte{1} && (static_cast<uint8_t>(frame[i + 4]) & 0x1F) == 5) {
              if (idrFrames++ == 0) {
                std::lock_guard<std::mutex> lock(mutex);
                for (auto b : frame) firstIdr.push_back(static_cast<uint8_t>(b));
              }
              break;
            }
          }
        });
      } else {
        auto session = std::make_shared<rtc::RtcpReceivingSession>();
        track->setMediaHandler(session);
        track->onMessage([this](rtc::message_variant) { audioFrames++; });
      }
    });
    pc->setRemoteDescription(rtc::Description(offer, rtc::Description::Type::Offer));
    waitFor([&] { return gathered.load(); }, 3000);
    const auto local = pc->localDescription();
    return local ? std::string(*local) : std::string();
  }
};

struct WhipRig {
  std::shared_ptr<FakeEncoder::Counters> counters = std::make_shared<FakeEncoder::Counters>();
  std::shared_ptr<modules::MultiviewEncodeHub> hub = fakeHub(counters);
  std::shared_ptr<modules::RemoteAudioTaps> taps = std::make_shared<modules::RemoteAudioTaps>();
  std::mutex logMutex;
  std::vector<std::string> logs;
  std::unique_ptr<modules::WhipPublisher> publisher;
  std::atomic<bool> feeding{false};
  std::thread audioFeeder;

  explicit WhipRig(double testLoss = 0, std::function<std::unique_ptr<modules::IWhipHttpClient>()> httpFactory = {}) {
    modules::WhipPublisherOptions options;
    options.hub = hub;
    if (httpFactory) options.httpFactory = std::move(httpFactory);
    options.testOutgoingLossFraction = testLoss;
    options.audioTaps = taps;
    options.log = [this](const std::string& line) {
      std::lock_guard<std::mutex> lock(logMutex);
      logs.push_back(line);
    };
    options.connectTimeoutMs = 6000;
    publisher = std::make_unique<modules::WhipPublisher>(std::move(options));
    feeding = true;
    audioFeeder = std::thread([this] {
      std::vector<float> pcm(960 * 2, 0.1f);
      auto next = std::chrono::steady_clock::now();
      while (feeding) {
        next += std::chrono::milliseconds(20);
        std::this_thread::sleep_until(next);
        const int64_t t = modules::remoteSteadyNowNs();
        if (taps->program.wanted) taps->program.push(pcm.data(), 960, 2, 48000, t);
        if (taps->monitor.wanted) taps->monitor.push(pcm.data(), 960, 2, 48000, t);
      }
    });
  }
  ~WhipRig() {
    publisher.reset();
    feeding = false;
    if (audioFeeder.joinable()) audioFeeder.join();
  }
  bool logged(const std::string& needle) {
    std::lock_guard<std::mutex> lock(logMutex);
    return std::any_of(logs.begin(), logs.end(), [&](const auto& l) { return l.find(needle) != std::string::npos; });
  }
};

}  // namespace

TEST(WhipHttp, WinHttpSendsTheOfferWithBearerAndReadsLocation) {
  FakeHttpServer server([](const HttpExchange& ex) {
    HttpReply r;
    r.status = ex.method == "POST" ? 201 : 200;
    r.headers = {{"Location", "/whip/s1"}, {"Content-Type", "application/sdp"},
                 {"Link", "<stun:stun.example.net>; rel=\"ice-server\""}};
    r.body = ex.method == "POST" ? "v=0\r\n" : "";
    return r;
  });
  auto client = modules::createPlatformWhipHttpClient();
  modules::WhipHttpRequest post;
  post.method = "POST";
  post.url = "http://127.0.0.1:" + std::to_string(server.port()) + "/whip";
  post.contentType = "application/sdp";
  post.body = "v=0\r\no=- 1 1 IN IP4 0.0.0.0\r\n";
  post.bearerToken = "abc.def";
  const auto response = client->send(post);
  EXPECT_EQ(response.transportError, "");
  EXPECT_EQ(response.status, 201);
  EXPECT_EQ(response.location, "/whip/s1");
  EXPECT_EQ(response.body, "v=0\r\n");
  ASSERT_EQ(response.links.size(), 1u);
  const auto log = server.log();
  ASSERT_EQ(log.size(), 1u);
  EXPECT_EQ(log[0].method, "POST");
  EXPECT_EQ(log[0].path, "/whip");
  EXPECT_EQ(log[0].headers.at("authorization"), "Bearer abc.def");
  EXPECT_EQ(log[0].headers.at("content-type"), "application/sdp");
  EXPECT_EQ(log[0].body, post.body);
  modules::WhipHttpRequest del;
  del.method = "DELETE";
  del.url = modules::resolveWhipLocation(post.url, response.location);
  EXPECT_EQ(client->send(del).status, 200);
  EXPECT_EQ(server.log().back().path, "/whip/s1");
  modules::WhipHttpRequest nowhere;
  nowhere.method = "POST";
  nowhere.url = "http://127.0.0.1:9/whip";
  nowhere.timeoutMs = 1000;
  EXPECT_NE(client->send(nowhere).transportError, "");
}

TEST(WhipPublisher, PublishesOverWhipThenDeletesTheSessionOnStop) {
  LoopbackIngest ingest;
  const std::string token = "Bearer-Value-7f3a-never-logged";
  FakeHttpServer server([&](const HttpExchange& ex) {
    HttpReply r;
    if (ex.method == "POST") {
      r.status = 201;
      r.headers = {{"Location", "/whip/session-1"}, {"Content-Type", "application/sdp"}};
      r.body = ingest.answer(ex.body);
    } else {
      r.status = 200;
    }
    return r;
  });
  WhipRig rig;
  auto request = validWhip();
  request.whipUrl = "http://127.0.0.1:" + std::to_string(server.port()) + "/mv/whip";
  request.bearerToken = token;
  request.fps = 30;
  ASSERT_TRUE(rig.publisher->configure(request).ok);
  ASSERT_TRUE(waitFor([&] { return rig.publisher->status().state == "live"; }, 10000))
      << rig.publisher->status().state << " " << rig.publisher->status().reason << " " << rig.publisher->status().error;
  ASSERT_TRUE(waitFor([&] { return ingest.idrFrames.load() >= 1 && ingest.videoFrames.load() > 20; }, 8000))
      << "frames=" << ingest.videoFrames.load();
  ASSERT_TRUE(waitFor([&] { return ingest.audioFrames.load() > 20; }, 5000)) << "audio=" << ingest.audioFrames.load();
  {
    std::lock_guard<std::mutex> lock(ingest.mutex);
    EXPECT_EQ(ingest.firstIdr, concat({sps(), pps(), idrSlice()})) << "the IDR arrives whole, SPS/PPS first, no AUD";
  }
  const auto post = server.log().front();
  EXPECT_EQ(post.headers.at("authorization"), "Bearer " + token);
  EXPECT_EQ(post.headers.at("content-type"), "application/sdp");
  EXPECT_NE(post.body.find("m=video"), std::string::npos);
  EXPECT_NE(post.body.find("H264/90000"), std::string::npos);
  EXPECT_NE(post.body.find("opus/48000/2"), std::string::npos);
  EXPECT_NE(post.body.find("a=mid:pgm-audio"), std::string::npos);
  EXPECT_NE(post.body.find("a=mid:monitor-audio"), std::string::npos);
  const auto live = rig.publisher->status();
  EXPECT_EQ(live.sessionUrl, request.whipUrl.substr(0, request.whipUrl.size() - 8) + "/whip/session-1");
  EXPECT_TRUE(live.bearerTokenSet);
  EXPECT_LT(live.encoderCallbackMaxUs, 5000.0) << "the encoder thread only copies";

  // IDR on the receiver's PLI.
  std::this_thread::sleep_for(std::chrono::milliseconds(400));  // past the hub's 250 ms rate limit
  const int idrsBefore = rig.counters->keyframeRequests.load();
  ASSERT_TRUE(ingest.video);
  ASSERT_TRUE(ingest.video->requestKeyframe());
  ASSERT_TRUE(waitFor([&] { return rig.counters->keyframeRequests.load() > idrsBefore; }, 3000))
      << "a PLI from the receiver must force an IDR";
  ASSERT_TRUE(waitFor([&] { return rig.publisher->status().pliCount >= 1; }, 3000));

  // Stop: DELETE the session URL with the same bearer token.
  modules::RemoteVideoOutputRequest off;
  ASSERT_TRUE(rig.publisher->configure(off).ok);
  ASSERT_TRUE(waitFor([&] { return server.count("DELETE") == 1; }, 4000));
  const auto log = server.log();
  const auto del = std::find_if(log.begin(), log.end(), [](const auto& e) { return e.method == "DELETE"; });
  EXPECT_EQ(del->path, "/whip/session-1");
  EXPECT_EQ(del->headers.at("authorization"), "Bearer " + token);
  ASSERT_TRUE(waitFor([&] { return rig.publisher->status().state == "off"; }, 3000));
  ASSERT_TRUE(waitFor([&] { return rig.counters->liveNow.load() == 0; }, 3000)) << "the encode session is released";
  EXPECT_FALSE(rig.taps->program.wanted.load());
  EXPECT_FALSE(rig.logged(token)) << "the bearer token must never be logged";
  EXPECT_TRUE(rig.logged("token=set"));
}

TEST(WhipPublisher, AForbiddenAnswerParksTheOutputWithoutRetrying) {
  FakeHttpServer server([](const HttpExchange&) {
    HttpReply r;
    r.status = 403;
    return r;
  });
  WhipRig rig;
  auto request = validWhip();
  request.whipUrl = "http://127.0.0.1:" + std::to_string(server.port()) + "/whip";
  ASSERT_TRUE(rig.publisher->configure(request).ok);
  ASSERT_TRUE(waitFor([&] { return rig.publisher->status().state == "failed"; }, 8000));
  const auto s = rig.publisher->status();
  EXPECT_EQ(s.reason, "whip-http-403");
  EXPECT_FALSE(s.retryable) << "a refused token never clears by waiting";
  EXPECT_NE(s.error.find("bearer token was refused"), std::string::npos);
  std::this_thread::sleep_for(std::chrono::milliseconds(2500));
  EXPECT_EQ(server.count("POST"), 1) << "a 4xx is the request itself; retrying cannot help";
  EXPECT_EQ(rig.counters->liveNow.load(), 0) << "a parked output holds no encode session";
  EXPECT_FALSE(rig.logged(request.bearerToken));
}

TEST(WhipPublisher, A409SupersededEndsTheAttemptQuietlyWithoutFailedOrRetry) {
  FakeHttpServer server([](const HttpExchange&) {
    HttpReply r;
    r.status = 409;
    r.body = "superseded";
    return r;
  });
  WhipRig rig;
  auto request = validWhip();
  request.whipUrl = "http://127.0.0.1:" + std::to_string(server.port()) + "/whip";
  ASSERT_TRUE(rig.publisher->configure(request).ok);
  ASSERT_TRUE(waitFor([&] { return rig.publisher->status().reason == "whip-superseded"; }, 8000));
  const auto s = rig.publisher->status();
  EXPECT_EQ(s.state, "off") << "superseded is not a failure";
  EXPECT_TRUE(s.error.empty());
  std::this_thread::sleep_for(std::chrono::milliseconds(2500));
  EXPECT_EQ(server.count("POST"), 1) << "never retried";
  EXPECT_EQ(server.count("DELETE"), 0) << "nothing of ours to delete";
  EXPECT_EQ(rig.counters->liveNow.load(), 0) << "the attempt holds no encode session";
  EXPECT_FALSE(rig.logged("FAILED"));
}

TEST(WhipPublisher, ADeleteAnswered404IsSuccessNotAnError) {
  LoopbackIngest ingest;
  FakeHttpServer server([&](const HttpExchange& ex) {
    HttpReply r;
    if (ex.method == "POST") {
      r.status = 201;
      r.headers = {{"Location", "/whip/session-1"}, {"Content-Type", "application/sdp"}};
      r.body = ingest.answer(ex.body);
    } else {
      r.status = 404;  // the gateway already retired this publish
    }
    return r;
  });
  WhipRig rig;
  auto request = validWhip();
  request.whipUrl = "http://127.0.0.1:" + std::to_string(server.port()) + "/whip";
  request.fps = 30;
  ASSERT_TRUE(rig.publisher->configure(request).ok);
  // Liveness bounds only (#1675): under full-suite load the connect and the
  // teardown are slow, not wrong. "off" is judged at the disable's revision.
  ASSERT_TRUE(waitFor([&] { return rig.publisher->status().state == "live"; }, 20000))
      << rig.publisher->status().state << " " << rig.publisher->status().reason;
  modules::RemoteVideoOutputRequest off;
  const auto disabled = rig.publisher->configure(off);
  ASSERT_TRUE(disabled.ok);
  ASSERT_TRUE(waitFor([&] {
    const auto s = rig.publisher->status();
    return s.revision >= disabled.revision && s.state == "off";
  }, 20000)) << rig.publisher->status().state;
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  EXPECT_EQ(server.count("DELETE"), 1) << "never retried";
  EXPECT_TRUE(rig.publisher->status().reason.empty());
  EXPECT_TRUE(rig.publisher->status().error.empty());
  EXPECT_TRUE(rig.logged("already-retired"));
}

namespace {
// #1675: the platform client, with a cancel that waits (up to 2 s) for a
// DELETE to have started before it is passed on. That forces the interleaving
// that, under load, cancelled a disable's own teardown DELETE.
struct DeleteRaceState {
  std::atomic<bool> deleteStarted{false};
  std::atomic<int> cancelsAfterDelete{0};
};
class DeleteRaceHttpClient final : public modules::IWhipHttpClient {
 public:
  explicit DeleteRaceHttpClient(std::shared_ptr<DeleteRaceState> state)
      : state_(std::move(state)), inner_(modules::createPlatformWhipHttpClient()) {}
  modules::WhipHttpResponse send(const modules::WhipHttpRequest& request) override {
    if (request.method == "DELETE") state_->deleteStarted.store(true);
    return inner_->send(request);
  }
  void cancelInFlight() override {
    waitFor([&] { return state_->deleteStarted.load(); }, 2000);
    if (state_->deleteStarted.load()) state_->cancelsAfterDelete++;
    inner_->cancelInFlight();
  }

 private:
  std::shared_ptr<DeleteRaceState> state_;
  std::unique_ptr<modules::IWhipHttpClient> inner_;
};
}  // namespace

// #1675: a disable's cancel of the old request's HTTP must never cancel the
// disable's own teardown DELETE. The cancel above is held until a DELETE has
// started if one can start first; the fixed publisher cancels before the
// control thread can adopt the disable, so no DELETE exists yet, the cancel
// hits nothing, and the DELETE then reaches the ingest (404: already retired).
TEST(WhipPublisher, ADisableNeverCancelsItsOwnTeardownDelete) {
  LoopbackIngest ingest;
  FakeHttpServer server([&](const HttpExchange& ex) {
    HttpReply r;
    if (ex.method == "POST") {
      r.status = 201;
      r.headers = {{"Location", "/whip/session-1"}, {"Content-Type", "application/sdp"}};
      r.body = ingest.answer(ex.body);
    } else {
      r.status = 404;
    }
    return r;
  });
  auto race = std::make_shared<DeleteRaceState>();
  WhipRig rig(0, [race] { return std::make_unique<DeleteRaceHttpClient>(race); });
  auto request = validWhip();
  request.whipUrl = "http://127.0.0.1:" + std::to_string(server.port()) + "/whip";
  request.fps = 30;
  const auto on = rig.publisher->configure(request);
  ASSERT_TRUE(on.ok);
  ASSERT_TRUE(waitFor([&] { return rig.publisher->status().state == "live"; }, 20000))
      << rig.publisher->status().state << " " << rig.publisher->status().reason;
  modules::RemoteVideoOutputRequest off;
  const auto disabled = rig.publisher->configure(off);
  ASSERT_TRUE(disabled.ok);
  ASSERT_TRUE(waitFor([&] {
    const auto s = rig.publisher->status();
    return s.revision >= disabled.revision && s.state == "off";
  }, 20000)) << rig.publisher->status().state;
  EXPECT_EQ(race->cancelsAfterDelete.load(), 0) << "the disable's cancel reached its own DELETE";
  EXPECT_EQ(server.count("DELETE"), 1);
  EXPECT_TRUE(rig.logged("already-retired")) << "the DELETE never got the ingest's answer";
  EXPECT_FALSE(rig.logged("status=0"));
}

// #1698: a disable then an immediate re-enable, with the disable's teardown
// DELETE still in flight. The re-enable's cancel (meant for an old POST) used
// to abandon that DELETE, leaving the old session live at the ingest, so the
// next publish could be refused 409. The DELETE now finishes and is answered,
// and the new publish goes live.
TEST(WhipPublisher, AQuickReEnableNeverAbandonsTheDisablesDelete) {
  LoopbackIngest ingest;
  std::atomic<int> posts{0};
  std::atomic<bool> deleteAnswered{false};
  FakeHttpServer server([&](const HttpExchange& ex) {
    HttpReply r;
    if (ex.method == "POST") {
      const int n = ++posts;
      r.status = 201;
      r.headers = {{"Location", "/whip/session-" + std::to_string(n)}, {"Content-Type", "application/sdp"}};
      r.body = ingest.answer(ex.body);
    } else if (ex.method == "DELETE") {
      std::this_thread::sleep_for(std::chrono::milliseconds(600));  // a slow ingest: the re-enable lands meanwhile
      r.status = 200;
      deleteAnswered = true;
    } else {
      r.status = 405;
    }
    return r;
  });
  WhipRig rig;
  auto request = validWhip();
  request.whipUrl = "http://127.0.0.1:" + std::to_string(server.port()) + "/whip";
  request.fps = 30;
  ASSERT_TRUE(rig.publisher->configure(request).ok);
  ASSERT_TRUE(waitFor([&] { return rig.publisher->status().state == "live"; }, 20000))
      << rig.publisher->status().state << " " << rig.publisher->status().reason;
  modules::RemoteVideoOutputRequest off;
  ASSERT_TRUE(rig.publisher->configure(off).ok);
  // The DELETE has reached the ingest and is waiting for its answer.
  ASSERT_TRUE(waitFor([&] { return server.count("DELETE") == 1; }, 20000));
  const auto again = rig.publisher->configure(request);
  ASSERT_TRUE(again.ok);
  ASSERT_TRUE(waitFor([&] {
    const auto s = rig.publisher->status();
    return s.revision >= again.revision && s.state == "live";
  }, 20000)) << rig.publisher->status().state << " " << rig.publisher->status().reason;
  EXPECT_TRUE(deleteAnswered.load());
  EXPECT_TRUE(rig.logged("status=200")) << "the disable's DELETE never got the ingest's answer";
  {
    std::lock_guard<std::mutex> lock(rig.logMutex);
    for (const auto& line : rig.logs)
      EXPECT_FALSE(line.find("DELETE session=") != std::string::npos && line.find("status=0") != std::string::npos)
          << "the re-enable abandoned the DELETE: " << line;
  }
  EXPECT_EQ(posts.load(), 2);
}

TEST(WhipPublisher, AServerErrorReconnectsWithBackoff) {
  std::atomic<int> posts{0};
  FakeHttpServer server([&](const HttpExchange&) {
    posts++;
    HttpReply r;
    r.status = 503;
    return r;
  });
  WhipRig rig;
  auto request = validWhip();
  request.whipUrl = "http://127.0.0.1:" + std::to_string(server.port()) + "/whip";
  ASSERT_TRUE(rig.publisher->configure(request).ok);
  ASSERT_TRUE(waitFor([&] { return rig.publisher->status().state == "reconnecting"; }, 8000));
  EXPECT_EQ(rig.publisher->status().reason, "whip-http-503");
  // Backoff 1 s then 2 s: a second and a third POST within ~4 s, not a storm.
  ASSERT_TRUE(waitFor([&] { return posts.load() >= 3; }, 6000)) << posts.load();
  EXPECT_LE(posts.load(), 4);
  EXPECT_GE(rig.publisher->status().reconnects, 2u);
  EXPECT_EQ(rig.counters->liveNow.load(), 1) << "a reconnect keeps its encode session";
  modules::RemoteVideoOutputRequest off;
  ASSERT_TRUE(rig.publisher->configure(off).ok);
  ASSERT_TRUE(waitFor([&] { return rig.counters->liveNow.load() == 0; }, 3000));
}


// Review finding 6: a hanging ingest never holds disable or exit hostage.
namespace {
// Accepts connections and never answers until released.
class HangingHttpServer {
 public:
  HangingHttpServer() {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    listen_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(listen_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    int len = sizeof(addr);
    getsockname(listen_, reinterpret_cast<sockaddr*>(&addr), &len);
    port_ = ntohs(addr.sin_port);
    ::listen(listen_, 8);
    thread_ = std::thread([this] {
      while (!stop_) {
        SOCKET c = accept(listen_, nullptr, nullptr);
        if (c == INVALID_SOCKET) return;
        accepted_++;
        std::lock_guard<std::mutex> lock(mutex_);
        held_.push_back(c);  // read nothing, answer nothing
      }
    });
  }
  ~HangingHttpServer() {
    stop_ = true;
    closesocket(listen_);
    if (thread_.joinable()) thread_.join();
    for (auto c : held_) closesocket(c);
  }
  int port() const { return port_; }
  int accepted() const { return accepted_.load(); }

 private:
  SOCKET listen_ = INVALID_SOCKET;
  int port_ = 0;
  std::atomic<bool> stop_{false};
  std::atomic<int> accepted_{0};
  std::thread thread_;
  std::mutex mutex_;
  std::vector<SOCKET> held_;
};
}  // namespace

TEST(WhipHttp, CancelInFlightEndsAHangingRequestAtOnce) {
  HangingHttpServer server;
  auto client = modules::createPlatformWhipHttpClient();
  modules::WhipHttpRequest post;
  post.method = "POST";
  post.url = "http://127.0.0.1:" + std::to_string(server.port()) + "/whip";
  post.body = "v=0\r\n";
  post.timeoutMs = 20000;
  std::thread canceller([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    client->cancelInFlight();
  });
  const auto t0 = std::chrono::steady_clock::now();
  const auto response = client->send(post);
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  canceller.join();
  EXPECT_NE(response.transportError, "");
  EXPECT_LT(ms, 1500) << "cancel took " << ms << " ms";
}

// Round 2, B: a cancel that lands before the request has registered itself
// still aborts it, so disable/exit never wait for a POST that started just
// before them.
TEST(WhipHttp, ACancelBeforeTheRequestRegistersStillAbortsIt) {
  HangingHttpServer server;
  auto client = modules::createPlatformWhipHttpClient();
  modules::WhipHttpRequest post;
  post.method = "POST";
  post.url = "http://127.0.0.1:" + std::to_string(server.port()) + "/whip";
  post.body = "v=0\r\n";
  post.timeoutMs = 5000;
  post.testPauseBeforeRegisterMs = 300;
  std::thread canceller([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));  // inside the pause: nothing registered yet
    client->cancelInFlight();
  });
  const auto t0 = std::chrono::steady_clock::now();
  const auto response = client->send(post);
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  canceller.join();
  EXPECT_EQ(response.transportError, "cancelled");
  EXPECT_LT(ms, 800) << "a cancel before registration was lost: the request took " << ms << " ms";
  // A request that starts after the cancel is not affected by it.
  modules::WhipHttpRequest later = post;
  later.testPauseBeforeRegisterMs = 0;
  later.timeoutMs = 300;
  EXPECT_NE(client->send(later).transportError, "cancelled");
}

// #1698: a request sent with cancellable=false (a teardown DELETE) is left to
// finish by cancelInFlight(), before or after it registers; its own deadline
// still bounds it.
TEST(WhipHttp, AnUncancellableRequestIgnoresCancelButKeepsItsDeadline) {
  HangingHttpServer server;
  auto client = modules::createPlatformWhipHttpClient();
  modules::WhipHttpRequest del;
  del.method = "DELETE";
  del.url = "http://127.0.0.1:" + std::to_string(server.port()) + "/whip/session-1";
  del.timeoutMs = 1200;
  del.cancellable = false;
  del.testPauseBeforeRegisterMs = 200;
  std::thread canceller([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));   // before it registers
    client->cancelInFlight();
    std::this_thread::sleep_for(std::chrono::milliseconds(400));  // while it is in flight
    client->cancelInFlight();
  });
  const auto t0 = std::chrono::steady_clock::now();
  const auto response = client->send(del);
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  canceller.join();
  EXPECT_NE(response.transportError, "cancelled") << "an uncancellable request was cancelled";
  EXPECT_NE(response.transportError.find("timeout"), std::string::npos) << response.transportError;
  EXPECT_GE(ms, 1100) << "it ended before its own deadline";
  EXPECT_LT(ms, 3000) << "its deadline did not bound it";
}

TEST(WhipHttp, ATotalDeadlineBoundsTheWholeRequest) {
  HangingHttpServer server;
  auto client = modules::createPlatformWhipHttpClient();
  modules::WhipHttpRequest post;
  post.method = "POST";
  post.url = "http://127.0.0.1:" + std::to_string(server.port()) + "/whip";
  post.body = "v=0\r\n";
  post.timeoutMs = 1000;
  const auto t0 = std::chrono::steady_clock::now();
  const auto response = client->send(post);
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  EXPECT_NE(response.transportError, "");
  EXPECT_LT(ms, 1600) << "a 1 s request took " << ms << " ms";
}

TEST(WhipPublisher, DisableAndDestructionNeverWaitOnAHangingIngest) {
  HangingHttpServer server;
  auto rig = std::make_unique<WhipRig>();
  auto request = validWhip();
  request.whipUrl = "http://127.0.0.1:" + std::to_string(server.port()) + "/whip";
  ASSERT_TRUE(rig->publisher->configure(request).ok);
  ASSERT_TRUE(waitFor([&] { return server.accepted() >= 1; }, 5000)) << "the POST never reached the ingest";
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  modules::RemoteVideoOutputRequest off;
  auto t0 = std::chrono::steady_clock::now();
  ASSERT_TRUE(rig->publisher->configure(off).ok);
  EXPECT_TRUE(waitFor([&] { return rig->publisher->status().state == "off"; }, 2000))
      << "disable waited on the hanging POST: state=" << rig->publisher->status().state;
  // Exit while a POST hangs: the destructor is bounded too.
  ASSERT_TRUE(rig->publisher->configure(request).ok);
  ASSERT_TRUE(waitFor([&] { return server.accepted() >= 2; }, 5000));
  t0 = std::chrono::steady_clock::now();
  rig->publisher.reset();
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  EXPECT_LT(ms, 2500) << "destruction took " << ms << " ms";
}

// Round 2, A: while WHIP shares the encode, congestion control may not change
// it and drifts to its floor; the moment WHIP owns the session alone, the
// controller's target must reach the encoder even though loss keeps the
// target unchanged from then on.
TEST(WhipPublisher, CongestionControlTakesOverWhenASharedEncodeBecomesItsOwn) {
  LoopbackIngest ingest;
  FakeHttpServer server([&](const HttpExchange& ex) {
    HttpReply r;
    if (ex.method == "POST") {
      r.status = 201;
      r.headers = {{"Location", "/whip/s"}, {"Content-Type", "application/sdp"}};
      r.body = ingest.answer(ex.body);
    }
    return r;
  });
  WhipRig rig(/*testLoss=*/0.25);
  // Another output holds the identical profile first: WHIP joins its session.
  const auto other = rig.hub->attach(consumer("srt", kSrt30));
  ASSERT_TRUE(waitFor([&] { return rig.hub->consumerStatus(other).state == "running"; }, 3000));
  auto request = validWhip();
  request.whipUrl = "http://127.0.0.1:" + std::to_string(server.port()) + "/whip";
  request.fps = kSrt30.fps;
  request.videoKbps = kSrt30.bitrateKbps;
  ASSERT_TRUE(rig.publisher->configure(request).ok);
  ASSERT_TRUE(waitFor([&] { return rig.publisher->status().state == "live"; }, 10000));
  ASSERT_TRUE(waitFor([&] { return rig.publisher->status().packetLossPct > 5; }, 8000))
      << "the receiver never reported loss; the test proves nothing";
  ASSERT_TRUE(waitFor([&] { return rig.publisher->status().sharedEncode; }, 5000));
  std::this_thread::sleep_for(std::chrono::seconds(8));  // the controller drifts to its floor while shared
  EXPECT_EQ(rig.counters->bitrateChanges.load(), 0) << "a shared encode changed rate";
  rig.hub->detach(other);  // WHIP now owns the session alone; loss continues
  ASSERT_TRUE(waitFor([&] { return rig.counters->bitrateChanges.load() >= 1; }, 5000))
      << "congestion control never took over the now-owned session";
  EXPECT_LT(rig.counters->lastBitrate.load(), kSrt30.bitrateKbps);
  ASSERT_TRUE(waitFor([&] { return !rig.publisher->status().sharedEncode; }, 3000));
}

// Review finding 5: libdatachannel callbacks may fire after the publisher is
// gone; destroying it mid-connect, repeatedly, must be safe.
TEST(WhipPublisher, DestroyingMidConnectIsSafe) {
  LoopbackIngest ingest;
  FakeHttpServer server([&](const HttpExchange& ex) {
    HttpReply r;
    if (ex.method == "POST") {
      r.status = 201;
      r.headers = {{"Location", "/whip/s"}, {"Content-Type", "application/sdp"}};
      r.body = ingest.answer(ex.body);
    }
    return r;
  });
  for (int i = 0; i < 8; ++i) {
    WhipRig rig;
    auto request = validWhip();
    request.whipUrl = "http://127.0.0.1:" + std::to_string(server.port()) + "/whip";
    ASSERT_TRUE(rig.publisher->configure(request).ok);
    std::this_thread::sleep_for(std::chrono::milliseconds(40 * i));
  }  // each rig (publisher, hub) destroyed at a different point of the connect
  EXPECT_TRUE(true) << "no crash";
}

// Review finding 9: an encoder that sends SPS/PPS only once must still give a
// reconnected viewer a decodable IDR (the cache belongs to the encode session,
// not to the PeerConnection).
TEST(WhipPublisher, AReconnectedViewerGetsAnIdrWithParameterSets) {
  std::mutex ingestMutex;
  std::vector<std::shared_ptr<LoopbackIngest>> ingests;
  FakeHttpServer server([&](const HttpExchange& ex) {
    HttpReply r;
    if (ex.method == "POST") {
      auto ingest = std::make_shared<LoopbackIngest>();
      r.status = 201;
      r.headers = {{"Location", "/whip/session"}, {"Content-Type", "application/sdp"}};
      r.body = ingest->answer(ex.body);
      std::lock_guard<std::mutex> lock(ingestMutex);
      ingests.push_back(ingest);
    } else {
      r.status = 200;
    }
    return r;
  });
  WhipRig rig;
  rig.counters->parameterSetsOnlyOnce = true;
  auto request = validWhip();
  request.whipUrl = "http://127.0.0.1:" + std::to_string(server.port()) + "/whip";
  request.fps = 30;
  ASSERT_TRUE(rig.publisher->configure(request).ok);
  const auto first = [&] { std::lock_guard<std::mutex> lock(ingestMutex); return ingests.empty() ? nullptr : ingests[0]; };
  ASSERT_TRUE(waitFor([&] { auto i = first(); return i && i->idrFrames.load() >= 1; }, 10000));
  // The viewer's side goes away: the publisher reconnects with a new session.
  first()->pc->close();
  ASSERT_TRUE(waitFor([&] { std::lock_guard<std::mutex> lock(ingestMutex); return ingests.size() >= 2; }, 25000))
      << "no reconnect: state=" << rig.publisher->status().state << " reason=" << rig.publisher->status().reason;
  std::shared_ptr<LoopbackIngest> second;
  {
    std::lock_guard<std::mutex> lock(ingestMutex);
    second = ingests[1];
  }
  ASSERT_TRUE(waitFor([&] { return second->idrFrames.load() >= 1; }, 8000))
      << "the reconnected viewer never got an IDR (frames=" << second->videoFrames.load() << ")";
  std::lock_guard<std::mutex> lock(second->mutex);
  ASSERT_GE(second->firstIdr.size(), 17u);
  EXPECT_EQ(std::vector<uint8_t>(second->firstIdr.begin(), second->firstIdr.begin() + 4 + 13),
            sps()) << "the IDR after the reconnect must carry SPS/PPS in band";
}

// The design rule seen from the SRT output: a WHIP consumer with a different
// profile attaching to and detaching from the core's hub never restarts or
// changes the SRT encode.
TEST(MultiviewSrtOutput, AConsumerWithADifferentProfileLeavesSrtUntouched) {
  auto counters = std::make_shared<FakeEncoder::Counters>();
  auto hub = fakeHub(counters, true, 2);
  modules::MultiviewSrtOutputOptions options;
  options.muxerCommand = [](const std::string&, int) {
    return std::vector<std::string>{"C:\\Windows\\System32\\findstr.exe", "zzzzqqqq"};  // reads stdin to EOF
  };
  modules::MultiviewSrtOutput srt(hub, options);
  modules::MultiviewOutputRequest request;
  request.enabled = true;
  request.url = "srt://127.0.0.1:9?mode=caller";
  request.fps = 30;
  request.bitrateKbps = 4000;
  ASSERT_TRUE(srt.configure(request).ok);
  ASSERT_TRUE(waitFor([&] { return srt.status().state == "live"; }, 8000)) << srt.status().error;
  ASSERT_TRUE(waitFor([&] { return srt.status().fpsOut > 25; }, 3000));
  const int startsBefore = counters->starts.load();
  const auto whip = hub->attach(consumer("whip", kWhip60));
  ASSERT_TRUE(waitFor([&] { return hub->consumerStatus(whip).state == "running"; }, 3000));
  std::this_thread::sleep_for(std::chrono::milliseconds(1500));
  auto s = srt.status();
  EXPECT_EQ(s.state, "live");
  EXPECT_EQ(counters->stops.load(), 0) << "the SRT encode was restarted when WHIP attached";
  EXPECT_EQ(counters->starts.load(), startsBefore + 1) << "WHIP took its own session";
  EXPECT_NEAR(s.fpsOut, 30.0, 3.0) << "SRT must keep its own 30 fps";
  EXPECT_EQ(s.sharedConsumers, 1) << "SRT's session is not shared with a different profile";
  hub->detach(whip);
  std::this_thread::sleep_for(std::chrono::milliseconds(1500));
  s = srt.status();
  EXPECT_EQ(s.state, "live");
  EXPECT_EQ(counters->stops.load(), 1) << "only WHIP's session stopped";
  EXPECT_NEAR(s.fpsOut, 30.0, 3.0);
}

#endif  // _WIN32
#endif  // COREVIDEO_HAS_WEBRTC
