// CVP Remote video - live WHIP measurement harness (docs/reference/remote-video-whip.md).
//
// Not a regression test: skipped unless COREVIDEO_WHIP_LIVE=1, because it needs
// a real GPU encoder, a local WHIP ingest (MediaMTX) and Chrome. Run it with
// scripts/qa/remote-webrtc/run-whip-live.sh, which isolates LOCALAPPDATA,
// APPDATA, TEMP and the vcam SHM dir, starts MediaMTX bound to 127.0.0.1 and the
// measurement page server, and samples nvidia-smi.
//
// What runs is the shipping path: the REAL D3D11 compositor renders Program and
// a 16-tile 1080p multiview at 60 Hz (one clock tile, fifteen tiles of
// per-frame noise: the encoder's worst case) -> the dedicated multiview encoder
// export -> MultiviewEncodeHub (Media Foundation H.264 low-latency) ->
// WhipPublisher (libdatachannel RTP, Opus) -> WHIP POST to MediaMTX -> WHEP to a
// fresh headless Chrome profile that decodes and presents the picture.
//
// Glass-to-glass is read back from the picture itself: the clock tile carries
// the SYSTEM time (Unix microseconds mod 2^48, plus a 16-bit check) as 8x8
// black/white cells, so the browser on the same machine and clock decodes it
// from a canvas in requestVideoFrameCallback and subtracts. The Program audio
// carries a 5 ms 1 kHz click at every whole second of the same clock; an
// AudioWorklet in the page detects it and getOutputTimestamp() maps it to the
// output time. Their latencies' difference is the A/V offset as played.
//
// Env: COREVIDEO_WHIP_LIVE=1 (required), COREVIDEO_WHIP_URL (default
// http://127.0.0.1:8889/cvp/whip), COREVIDEO_WHIP_PAGE (default
// http://127.0.0.1:8899/whep-measure.html), COREVIDEO_WHIP_RESULTS (directory
// the page server writes <phase>.json into), COREVIDEO_WHIP_SECONDS (default
// 30), COREVIDEO_WHIP_PHASES (comma list of fps:kbps:lossPercent, default
// "30:4000:0,60:6000:0,60:6000:2,60:6000:5"), COREVIDEO_WHIP_CHROME (path),
// COREVIDEO_WHIP_PROFILE_ROOT (fresh Chrome profiles go here).
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_D3D11 && COREVIDEO_HAS_WEBRTC

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "modules/EncoderCapacityProbe.h"
#include "modules/Interfaces.h"
#include "modules/MediaFoundationGpuVideoEncoder.h"
#include "modules/MultiviewEncodeHub.h"
#include "modules/MultiviewEncodeTap.h"
#include "modules/MultiviewSrtOutput.h"
#include "modules/RemoteAudioTap.h"
#include "modules/RemoteMediaClock.h"
#include "modules/WhipPublisher.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace modules = corevideo::modules;

namespace {

int envInt(const char* name, int fallback) {
  const char* value = std::getenv(name);
  return value && *value ? std::atoi(value) : fallback;
}
std::string envString(const char* name, const char* fallback) {
  const char* value = std::getenv(name);
  return value && *value ? std::string(value) : std::string(fallback);
}

// System clock in Unix microseconds: the clock the browser reads as
// performance.timeOrigin + performance.now().
int64_t systemUs() {
  FILETIME ft;
  GetSystemTimePreciseAsFileTime(&ft);
  const uint64_t t = (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
  return static_cast<int64_t>((t - 116444736000000000ull) / 10);
}
int64_t steadyUs() {
  return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

std::string wallClock() {
  const auto now = std::chrono::system_clock::now();
  const auto t = std::chrono::system_clock::to_time_t(now);
  std::tm local{};
  localtime_s(&local, &t);
  char buffer[64];
  std::snprintf(buffer, sizeof(buffer), "%04d/%02d/%02d %02d:%02d:%02d", local.tm_year + 1900, local.tm_mon + 1,
                local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec);
  return buffer;
}

constexpr int kSrcW = 384, kSrcH = 216;
constexpr int kCols = 8, kRows = 8;

uint16_t check16(uint64_t ts) {
  return static_cast<uint16_t>((ts & 0xFFFF) ^ ((ts >> 16) & 0xFFFF) ^ ((ts >> 32) & 0xFFFF) ^ 0xA5C3);
}

modules::VideoFrame clockFrame(int64_t frameId, uint64_t stampUs) {
  modules::VideoFrame frame;
  frame.participantId = "whip-clock";
  frame.width = frame.pixelWidth = frame.naturalWidth = kSrcW;
  frame.height = frame.pixelHeight = frame.naturalHeight = kSrcH;
  frame.pixelStride = kSrcW * 4;
  frame.frameId = frameId;
  frame.timestampMs = static_cast<int64_t>(stampUs / 1000);
  const uint64_t ts = stampUs & 0xFFFFFFFFFFFFull;
  const uint64_t word = ts | (static_cast<uint64_t>(check16(ts)) << 48);
  auto pixels = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(kSrcW) * kSrcH * 4, 0);
  for (int y = 0; y < kSrcH; ++y) {
    const int row = y * kRows / kSrcH;
    for (int x = 0; x < kSrcW; ++x) {
      const int col = x * kCols / kSrcW;
      const bool bit = (word >> (row * kCols + col)) & 1u;
      uint8_t* p = pixels->data() + (static_cast<size_t>(y) * kSrcW + x) * 4;
      p[0] = p[1] = p[2] = bit ? 255 : 0;
      p[3] = 255;
    }
  }
  frame.pixels = std::move(pixels);
  return frame;
}

modules::VideoFrame noiseFrame(int64_t frameId, std::mt19937& rng) {
  modules::VideoFrame frame;
  frame.participantId = "whip-noise";
  frame.width = frame.pixelWidth = frame.naturalWidth = kSrcW;
  frame.height = frame.pixelHeight = frame.naturalHeight = kSrcH;
  frame.pixelStride = kSrcW * 4;
  frame.frameId = frameId;
  auto pixels = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(kSrcW) * kSrcH * 4);
  auto* words = reinterpret_cast<uint32_t*>(pixels->data());
  for (size_t i = 0; i < pixels->size() / 4; ++i) words[i] = rng() | 0xFF000000u;
  frame.pixels = std::move(pixels);
  return frame;
}

modules::CompositorRenderPlanLayer layer(const std::string& id, const std::string& participant, float x, float y,
                                         float w, float h) {
  modules::CompositorRenderPlanLayer l;
  l.layerId = id;
  l.kind = "participant-video";
  l.participantId = participant;
  l.sourceId = "zoom:" + participant;
  l.rect = {x, y, w, h};
  l.borderStyle = "none";
  return l;
}

struct Rig {
  std::unique_ptr<modules::ICompositor> compositor;
  std::shared_ptr<modules::MultiviewEncodeTap> tap = std::make_shared<modules::MultiviewEncodeTap>();
  std::shared_ptr<modules::MultiviewEncodeTap> tap2 = std::make_shared<modules::MultiviewEncodeTap>();
  std::atomic<bool> rendering{false};
  std::thread renderThread;
  std::atomic<uint64_t> renderTicks{0};
  std::atomic<int64_t> worstTickUs{0};

  void start() {
    compositor = modules::createD3D11Compositor();
    compositor->setMultiviewEncodeTap(tap);
    compositor->addMultiviewEncodeTap(tap2);
    rendering = true;
    renderThread = std::thread([this] {
      SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
      modules::CompositorRenderPlan program;
      program.sceneId = program.renderPlanId = "whip-program";
      program.width = 1920;
      program.height = 1080;
      program.fps = 60;
      program.skipCpuReadback = true;
      program.layers.push_back(layer("route:clock", "whip-clock", 0.f, 0.f, 1.f, 1.f));
      modules::CompositorRenderPlan multiview = program;
      multiview.sceneId = multiview.renderPlanId = "whip-multiview";
      multiview.layers.clear();
      for (int i = 0; i < 16; ++i) {
        const float x = static_cast<float>(i % 4) * 0.25f, y = static_cast<float>(i / 4) * 0.25f;
        multiview.layers.push_back(layer("mv:" + std::to_string(i), i == 0 ? "whip-clock" : "whip-noise", x, y, 0.25f, 0.25f));
      }
      std::mt19937 rng(1);
      auto next = std::chrono::steady_clock::now();
      int64_t frameId = 1;
      while (rendering) {
        const auto tickStart = steadyUs();
        std::vector<modules::VideoFrame> frames{clockFrame(frameId, static_cast<uint64_t>(systemUs())),
                                                noiseFrame(frameId, rng)};
        (void)compositor->render(program, frames);
        (void)compositor->renderMultiview(multiview, frames);
        const auto took = steadyUs() - tickStart;
        if (took > worstTickUs.load()) worstTickUs.store(took);
        ++frameId;
        ++renderTicks;
        next += std::chrono::microseconds(16667);
        const auto now = std::chrono::steady_clock::now();
        if (next < now - std::chrono::milliseconds(50)) next = now;
        std::this_thread::sleep_until(next);
      }
    });
  }
  void stop() {
    rendering = false;
    if (renderThread.joinable()) renderThread.join();
    compositor.reset();
  }
  ~Rig() { stop(); }
};

// The audio worker stand-in: 20 ms blocks of 48 kHz stereo on a steady grid,
// each stamped with its last sample's steady time like outputScheduled100ns.
// Program: silence with a 5 ms 1 kHz click starting exactly at each whole
// second of the SYSTEM clock. Monitor: a quiet 440 Hz tone.
struct AudioFeeder {
  std::shared_ptr<modules::RemoteAudioTaps> taps;
  std::atomic<bool> running{false};
  std::thread thread;
  std::atomic<uint64_t> clicks{0};

  void start() {
    running = true;
    thread = std::thread([this] {
      SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
      // One mapping steady -> system for the whole run (both are this
      // machine's clocks; the drift over a run is far below a sample).
      const int64_t sysMinusSteadyUs = systemUs() - steadyUs();
      std::vector<float> pgm(960 * 2), mon(960 * 2);
      double phase = 0;
      auto next = std::chrono::steady_clock::now();
      while (running) {
        next += std::chrono::milliseconds(20);
        std::this_thread::sleep_until(next);
        // Like the audio worker: the block is stamped with its FIRST sample's
        // time; its samples cover the 20 ms that just ended.
        const int64_t endSteadyNs = modules::remoteSteadyNowNs();
        const int64_t startSteadyNs = endSteadyNs - 20'000'000LL;
        const int64_t endSysUs = endSteadyNs / 1000 + sysMinusSteadyUs;
        for (int i = 0; i < 960; ++i) {
          // System time of sample i (the block's LAST sample ends at endSysUs).
          const int64_t sampleUs = endSysUs - static_cast<int64_t>(960 - i) * 1'000'000 / 48000;
          const int64_t intoSecondUs = ((sampleUs % 1'000'000) + 1'000'000) % 1'000'000;
          float v = 0.f;
          if (intoSecondUs < 5000) {
            v = 0.8f * static_cast<float>(std::sin(2.0 * 3.14159265358979 * 1000.0 * intoSecondUs / 1e6));
            if (intoSecondUs < 21) clicks++;
          }
          pgm[2 * i] = pgm[2 * i + 1] = v;
          const float tone = 0.05f * static_cast<float>(std::sin(phase));
          phase += 2.0 * 3.14159265358979 * 440.0 / 48000.0;
          mon[2 * i] = mon[2 * i + 1] = tone;
        }
        if (taps->program.wanted.load()) taps->program.push(pgm.data(), 960, 2, 48000, startSteadyNs);
        if (taps->monitor.wanted.load()) taps->monitor.push(mon.data(), 960, 2, 48000, startSteadyNs);
      }
    });
  }
  void stop() {
    running = false;
    if (thread.joinable()) thread.join();
  }
  ~AudioFeeder() { stop(); }
};

double cpuSeconds(HANDLE process) {
  FILETIME created, exited, kernel, user;
  if (!GetProcessTimes(process, &created, &exited, &kernel, &user)) return 0;
  const auto toSeconds = [](FILETIME t) {
    return static_cast<double>((static_cast<uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime) / 1e7;
  };
  return toSeconds(kernel) + toSeconds(user);
}

// Chrome in a kill-on-close job: closing the job ends exactly the browser
// this harness started (and its children), never anyone else's Chrome.
struct Browser {
  HANDLE job = nullptr;
  HANDLE process = nullptr;
  bool start(const std::string& chrome, const std::string& profile, const std::string& url) {
    job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    const std::string line = "\"" + chrome + "\" --headless=new --user-data-dir=\"" + profile +
                             "\" --no-first-run --no-default-browser-check --disable-extensions "
                             "--autoplay-policy=no-user-gesture-required --disable-background-timer-throttling "
                             "--disable-renderer-backgrounding --window-size=1920,1080 \"" + url + "\"";
    std::vector<char> mutableLine(line.begin(), line.end());
    mutableLine.push_back('\0');
    STARTUPINFOA startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    if (!CreateProcessA(nullptr, mutableLine.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                        nullptr, nullptr, &startup, &info))
      return false;
    AssignProcessToJobObject(job, info.hProcess);
    ResumeThread(info.hThread);
    CloseHandle(info.hThread);
    process = info.hProcess;
    return true;
  }
  void stop() {
    if (job) {
      TerminateJobObject(job, 0);
      CloseHandle(job);
      job = nullptr;
    }
    if (process) {
      WaitForSingleObject(process, 3000);
      CloseHandle(process);
      process = nullptr;
    }
  }
  ~Browser() { stop(); }
};

struct Phase {
  int fps = 30;
  int kbps = 4000;
  int lossPercent = 0;
  std::string name() const {
    return "fps" + std::to_string(fps) + "-kbps" + std::to_string(kbps) + "-loss" + std::to_string(lossPercent);
  }
};

std::vector<Phase> parsePhases(const std::string& spec) {
  std::vector<Phase> phases;
  std::stringstream ss(spec);
  std::string item;
  while (std::getline(ss, item, ',')) {
    Phase p;
    if (std::sscanf(item.c_str(), "%d:%d:%d", &p.fps, &p.kbps, &p.lossPercent) >= 2) phases.push_back(p);
  }
  return phases;
}

void runPhase(Rig& rig, const Phase& phase) {
  const std::string whip = envString("COREVIDEO_WHIP_URL", "http://127.0.0.1:8889/cvp/whip");
  const std::string page = envString("COREVIDEO_WHIP_PAGE", "http://127.0.0.1:8899/whep-measure.html");
  const std::filesystem::path results = envString("COREVIDEO_WHIP_RESULTS", ".");
  const std::filesystem::path profiles = envString("COREVIDEO_WHIP_PROFILE_ROOT", ".");
  const std::string chrome = envString("COREVIDEO_WHIP_CHROME", "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe");
  const int seconds = envInt("COREVIDEO_WHIP_SECONDS", 30);

  if (phase.fps == 0) {  // baseline: compositor only, output off, same window length
    const double cpuBefore = cpuSeconds(GetCurrentProcess());
    const auto ticksBefore = rig.renderTicks.load();
    rig.worstTickUs.store(0);
    const std::string startWall = wallClock();
    const auto start = std::chrono::steady_clock::now();
    std::this_thread::sleep_for(std::chrono::seconds(seconds));
    const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::fprintf(stderr, "[whip-live] phase=baseline-off window=\"%s\"..\"%s\" seconds=%.1f cpu_onecore_pct=%.1f "
                 "render_ticks=%llu worst_tick_us=%lld\n", startWall.c_str(), wallClock().c_str(), elapsed,
                 100.0 * (cpuSeconds(GetCurrentProcess()) - cpuBefore) / elapsed,
                 static_cast<unsigned long long>(rig.renderTicks.load() - ticksBefore),
                 static_cast<long long>(rig.worstTickUs.load()));
    return;
  }

  auto hub = std::make_shared<modules::MultiviewEncodeHub>(
      std::vector<std::shared_ptr<modules::MultiviewEncodeTap>>{rig.tap, rig.tap2});
  auto taps = std::make_shared<modules::RemoteAudioTaps>();
  AudioFeeder feeder;
  feeder.taps = taps;
  feeder.start();
  modules::WhipPublisherOptions options;
  options.hub = hub;
  options.audioTaps = taps;
  options.testOutgoingLossFraction = phase.lossPercent / 100.0;
  modules::WhipPublisher publisher(std::move(options));
  modules::RemoteVideoOutputRequest request;
  request.enabled = true;
  request.whipUrl = whip;
  request.fps = phase.fps;
  request.videoKbps = phase.kbps;
  // MediaMTX takes one video + one audio track per WHIP session, so the A1
  // monitor bus is its own session here (the one-session, three-track form is
  // covered by the in-process loopback test).
  request.monitorAudio = false;
  ASSERT_TRUE(publisher.configure(request).ok);
  modules::WhipPublisherOptions monitorOptions;
  monitorOptions.audioTaps = taps;
  modules::WhipPublisher monitorPublisher(std::move(monitorOptions));
  modules::RemoteVideoOutputRequest monitorRequest;
  monitorRequest.enabled = true;
  monitorRequest.whipUrl = whip.substr(0, whip.rfind("/whip")) + "-mon/whip";
  monitorRequest.multiview = monitorRequest.programAudio = false;
  monitorRequest.monitorAudio = true;
  ASSERT_TRUE(monitorPublisher.configure(monitorRequest).ok);
  const auto liveDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
  while (std::chrono::steady_clock::now() < liveDeadline && publisher.status().state != "live" &&
         publisher.status().state != "failed")
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  const auto liveStatus = publisher.status();
  std::fprintf(stderr, "[whip-live] phase=%s publisher=%s reason=%s error=%s connectMs=%lld\n", phase.name().c_str(),
               liveStatus.state.c_str(), liveStatus.reason.c_str(), liveStatus.error.c_str(),
               static_cast<long long>(liveStatus.connectMs));
  ASSERT_EQ(liveStatus.state, "live") << liveStatus.error;
  // Optional: the SRT output on the SAME hub at the same time (one NVENC
  // session for both), into an FFmpeg SRT listener that discards.
  std::unique_ptr<modules::MultiviewSrtOutput> srt;
  Browser srtSink;  // reused for its kill-on-close job
  if (envInt("COREVIDEO_WHIP_ALSO_SRT", 0) == 1) {
    const std::string listen = "srt://127.0.0.1:39117?mode=listener&latency=20000";
    char ffmpegPath[MAX_PATH] = {};
    if (SearchPathA(nullptr, "ffmpeg.exe", nullptr, MAX_PATH, ffmpegPath, nullptr) > 0) {
      srtSink.job = CreateJobObjectW(nullptr, nullptr);
      JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
      limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
      SetInformationJobObject(srtSink.job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
      std::string line = std::string("\"") + ffmpegPath + "\" -hide_banner -loglevel error -i \"" + listen + "\" -f null -";
      std::vector<char> mutableLine(line.begin(), line.end());
      mutableLine.push_back('\0');
      STARTUPINFOA startup{};
      startup.cb = sizeof(startup);
      PROCESS_INFORMATION info{};
      if (CreateProcessA(nullptr, mutableLine.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                         nullptr, nullptr, &startup, &info)) {
        AssignProcessToJobObject(srtSink.job, info.hProcess);
        ResumeThread(info.hThread);
        CloseHandle(info.hThread);
        srtSink.process = info.hProcess;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(500));
      srt = std::make_unique<modules::MultiviewSrtOutput>(hub);
      modules::MultiviewOutputRequest srtRequest;
      srtRequest.enabled = true;
      srtRequest.url = "srt://127.0.0.1:39117?mode=caller&latency=20000";
      // Same profile as WHIP by default (one shared session); set
      // COREVIDEO_WHIP_SRT_FPS / _KBPS to differ (two sessions, two lanes).
      srtRequest.fps = envInt("COREVIDEO_WHIP_SRT_FPS", phase.fps);
      srtRequest.bitrateKbps = envInt("COREVIDEO_WHIP_SRT_KBPS", phase.kbps);
      (void)srt->configure(srtRequest);
    }
  }
  std::this_thread::sleep_for(std::chrono::seconds(2));

  const auto resultFile = results / (phase.name() + ".json");
  std::error_code ec;
  std::filesystem::remove(resultFile, ec);
  const auto profile = profiles / ("chrome-" + phase.name() + "-" + std::to_string(steadyUs()));
  std::filesystem::create_directories(profile, ec);
  Browser browser;
  const std::string url = page + "?phase=" + phase.name() + "&seconds=" + std::to_string(seconds) +
                          "&whep=" + whip.substr(0, whip.rfind("/whip")) + "/whep";
  ASSERT_TRUE(browser.start(chrome, profile.string(), url)) << "Chrome did not start";

  // Wait for the page to connect (it posts a "started" marker via the result
  // server), then measure the publisher side over the same window.
  const double cpuBefore = cpuSeconds(GetCurrentProcess());
  const auto ticksBefore = rig.renderTicks.load();
  rig.worstTickUs.store(0);
  const auto start = std::chrono::steady_clock::now();
  const std::string startWall = wallClock();
  std::vector<modules::RemoteVideoOutputStatus> samples;
  const auto deadline = start + std::chrono::seconds(seconds + 30);
  while (std::chrono::steady_clock::now() < deadline && !std::filesystem::exists(resultFile)) {
    std::this_thread::sleep_for(std::chrono::seconds(1));
    samples.push_back(publisher.status());
  }
  const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  const double cpu = cpuSeconds(GetCurrentProcess()) - cpuBefore;
  const std::string endWall = wallClock();
  browser.stop();
  const auto end = publisher.status();
  double kbps = 0, fps = 0, encAvg = 0, encP95 = 0, rtt = 0, loss = 0;
  int n = 0, nRtt = 0;
  int minTarget = phase.kbps;
  for (const auto& s : samples) {
    if (s.state != "live") continue;
    kbps += s.videoKbpsOut;
    fps += s.videoFpsOut;
    encAvg += s.encodeMsAvg;
    encP95 = std::max(encP95, s.encodeMsP95);
    if (s.rttMs >= 0) {
      rtt += s.rttMs;
      ++nRtt;
    }
    loss = std::max(loss, s.packetLossPct);
    minTarget = std::min(minTarget, s.targetKbps);
    ++n;
  }
  SYSTEM_INFO info{};
  GetSystemInfo(&info);
  std::fprintf(stderr,
               "[whip-live] phase=%s window=\"%s\"..\"%s\" seconds=%.1f result=%s cpu_onecore_pct=%.1f "
               "cpu_machine_pct=%.2f video_kbps=%.0f video_fps=%.1f encode_ms avg=%.2f p95=%.2f rtt_ms=%.2f "
               "max_loss_pct=%.1f min_target_kbps=%d nack=%llu nack_lost=%llu pli=%llu keyframe_requests=%llu "
               "sent_video=%llu sent_pgm=%llu sent_mon=%llu drops overflow=%llu idr_wait=%llu not_conn=%llu "
               "send_fail=%llu audio_ring=%llu test_loss=%llu cb_max_us=%.0f gpu_encoders=%u render_ticks=%llu "
               "worst_tick_us=%lld tap_refused=%llu clicks=%llu state=%s reason=%s\n",
               phase.name().c_str(), startWall.c_str(), endWall.c_str(), elapsed,
               std::filesystem::exists(resultFile) ? "yes" : "MISSING", 100.0 * cpu / elapsed,
               100.0 * cpu / elapsed / std::max<DWORD>(1, info.dwNumberOfProcessors), n ? kbps / n : 0,
               n ? fps / n : 0, n ? encAvg / n : 0, encP95, nRtt ? rtt / nRtt : -1.0, loss, minTarget,
               static_cast<unsigned long long>(end.nackCount), static_cast<unsigned long long>(end.nackLostPackets),
               static_cast<unsigned long long>(end.pliCount), static_cast<unsigned long long>(end.keyframeRequests),
               static_cast<unsigned long long>(end.videoFramesSent),
               static_cast<unsigned long long>(end.programAudioFramesSent),
               static_cast<unsigned long long>(end.monitorAudioFramesSent),
               static_cast<unsigned long long>(end.droppedVideoQueueOverflow),
               static_cast<unsigned long long>(end.droppedVideoWaitingForIdr),
               static_cast<unsigned long long>(end.droppedVideoNotConnected),
               static_cast<unsigned long long>(end.droppedVideoSendFailed),
               static_cast<unsigned long long>(end.droppedAudioRingFull),
               static_cast<unsigned long long>(end.droppedTestLoss), end.encoderCallbackMaxUs, end.liveGpuEncoders,
               static_cast<unsigned long long>(rig.renderTicks.load() - ticksBefore),
               static_cast<long long>(rig.worstTickUs.load()),
               static_cast<unsigned long long>(hub->status().submitRefused),
               static_cast<unsigned long long>(feeder.clicks.load()), end.state.c_str(), end.reason.c_str());
  EXPECT_TRUE(std::filesystem::exists(resultFile)) << "the measurement page posted no result for " << phase.name();
  const auto mon = monitorPublisher.status();
  std::fprintf(stderr, "[whip-live] phase=%s monitor-session state=%s reason=%s sent_mon=%llu audio_kbps=%.0f\n",
               phase.name().c_str(), mon.state.c_str(), mon.reason.c_str(),
               static_cast<unsigned long long>(mon.monitorAudioFramesSent), mon.audioKbpsOut);
  if (srt) {
    const auto st = srt->status();
    const auto hs = hub->status();
    std::fprintf(stderr, "[whip-live] phase=%s srt-on-shared-hub state=%s reason=%s fps_out=%.1f kbps_out=%.0f "
                 "srt_session_consumers=%d hub_lanes_in_use=%d hub_consumers=%d gpu_encoders_live=%u\n",
                 phase.name().c_str(), st.state.c_str(), st.reason.c_str(), st.fpsOut, st.kbpsOut, st.sharedConsumers,
                 hs.lanesInUse, hs.consumers, hs.liveGpuEncoders);
    srt.reset();
    srtSink.stop();
  }
  modules::RemoteVideoOutputRequest monitorOff;
  (void)monitorPublisher.configure(monitorOff);
  modules::RemoteVideoOutputRequest off;
  (void)publisher.configure(off);
  const auto offDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < offDeadline && publisher.status().state != "off")
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  feeder.stop();
  std::this_thread::sleep_for(std::chrono::seconds(2));
}

}  // namespace

TEST(WhipLiveHarness, MeasureGlassToGlassAvSyncAndCost) {
  if (envInt("COREVIDEO_WHIP_LIVE", 0) != 1) {
    std::fprintf(stderr, "MISSING_EVIDENCE: COREVIDEO_WHIP_LIVE!=1; the WHIP live harness did not run\n");
    return;
  }
  if (!modules::createMediaFoundationGpuVideoEncoder()) {
    std::fprintf(stderr, "MISSING_EVIDENCE: no Media Foundation GPU encoder on this build\n");
    return;
  }
  Rig rig;
  rig.start();
  std::this_thread::sleep_for(std::chrono::seconds(2));
  for (const auto& phase : parsePhases(envString("COREVIDEO_WHIP_PHASES", "30:4000:0,60:6000:0,60:6000:2,60:6000:5")))
    runPhase(rig, phase);
  rig.stop();
}

#endif
