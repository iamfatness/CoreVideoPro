// REMOTE MULTIVIEW SPIKE - measurement harness (docs/reference/remote-multiview-spike.md).
//
// Not a regression test: it is skipped unless COREVIDEO_MV_SPIKE=1, because it
// needs a real GPU encoder, FFmpeg on PATH and ~2 minutes. It drives the REAL
// D3D11 compositor's renderMultiview (so the dedicated encoder export, the
// cadence and the decoupled hand-off are the shipping code), the real
// MultiviewSrtOutput (Media Foundation hardware H.264 + FFmpeg SRT muxer), and
// a local FFmpeg SRT receiver decoding with -fflags nobuffer -flags low_delay
// (ffplay's low-latency flags) to raw pixels.
//
// Glass-to-glass is measured with an embedded clock: every source frame carries
// its own steady-clock time (microseconds, 48 bits + 16-bit check) as black/
// white blocks in the top-left multiview tile. The receiver reads the blocks
// back from the decoded picture and subtracts. Same process, same clock, no
// photographs. What it does NOT include is the viewer's display path
// (presentation + scanout + panel), which the write-up adds as an estimate.
//
// Phases (each prints its wall-clock window for nvidia-smi correlation):
//   A  baseline: compositor rendering Program + a 16-tile multiview, output off
//   B  multiview output on: latency, encode ms, fps out, CPU
//   C  ISO-like load: N hardware H.264 encoders at 1080p30 fed noise, output off
//   D  load + multiview output: does a session exist, and its latency if so
//
// Env: COREVIDEO_MV_SPIKE=1 (required), COREVIDEO_MV_SPIKE_SECONDS (phase
// length, default 30), COREVIDEO_MV_SPIKE_PORT (default 39017),
// COREVIDEO_MV_SPIKE_SRT_LATENCY_US (default 20000), COREVIDEO_MV_SPIKE_KBPS
// (default 4000), COREVIDEO_MV_SPIKE_LOAD_ENCODERS (default 9 = Program
// recording + 8 ISOs), COREVIDEO_MV_SPIKE_PHASES (default "ABCD").
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_D3D11

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>

#include "modules/EncoderCapacityProbe.h"
#include "modules/GpuVideoEncoder.h"
#include "modules/Interfaces.h"
#include "modules/MediaFoundationGpuVideoEncoder.h"
#include "modules/MultiviewEncodeTap.h"
#include "modules/MultiviewSrtOutput.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace modules = corevideo::modules;
using Microsoft::WRL::ComPtr;

namespace {

int envInt(const char* name, int fallback) {
  const char* value = std::getenv(name);
  return value && *value ? std::atoi(value) : fallback;
}

std::string envString(const char* name, const char* fallback) {
  const char* value = std::getenv(name);
  return value && *value ? std::string(value) : std::string(fallback);
}

int64_t steadyUs() {
  return std::chrono::duration_cast<std::chrono::microseconds>(
             std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string wallClock() {
  const auto now = std::chrono::system_clock::now();
  const auto t = std::chrono::system_clock::to_time_t(now);
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
  std::tm local{};
  localtime_s(&local, &t);
  char buffer[64];
  std::snprintf(buffer, sizeof(buffer), "%04d/%02d/%02d %02d:%02d:%02d.%03d", local.tm_year + 1900, local.tm_mon + 1,
                local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec, static_cast<int>(ms));
  return buffer;
}

// ---- embedded clock ---------------------------------------------------------
constexpr int kSrcW = 384, kSrcH = 216;  // 16:9, 8x8 cells of 48x27
constexpr int kCols = 8, kRows = 8;

uint16_t check16(uint64_t ts) {
  return static_cast<uint16_t>((ts & 0xFFFF) ^ ((ts >> 16) & 0xFFFF) ^ ((ts >> 32) & 0xFFFF) ^ 0xA5C3);
}

modules::VideoFrame clockFrame(int64_t frameId, uint64_t timestampUs) {
  modules::VideoFrame frame;
  frame.participantId = "mv-clock";
  frame.width = frame.pixelWidth = frame.naturalWidth = kSrcW;
  frame.height = frame.pixelHeight = frame.naturalHeight = kSrcH;
  frame.pixelStride = kSrcW * 4;
  frame.frameId = frameId;
  frame.timestampMs = static_cast<int64_t>(timestampUs / 1000);
  const uint64_t word = (timestampUs & 0xFFFFFFFFFFFFull) | (static_cast<uint64_t>(check16(timestampUs)) << 48);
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
  frame.participantId = "mv-noise";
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

// Receiver: decode the top-left tile to 160x90 gray, nearest-neighbour.
constexpr int kRxW = 160, kRxH = 90;

bool decodeClock(const uint8_t* gray, uint64_t& timestampUs) {
  uint64_t word = 0;
  for (int row = 0; row < kRows; ++row) {
    for (int col = 0; col < kCols; ++col) {
      const int x = col * kRxW / kCols + kRxW / kCols / 2;
      const int y = row * kRxH / kRows + kRxH / kRows / 2;
      if (gray[y * kRxW + x] > 128) word |= 1ull << (row * kCols + col);
    }
  }
  timestampUs = word & 0xFFFFFFFFFFFFull;
  return static_cast<uint16_t>(word >> 48) == check16(timestampUs);
}

struct Child {
  HANDLE process = nullptr;
  HANDLE stdoutRead = nullptr;
  DWORD pid = 0;
};

Child spawnReader(const std::string& commandLine) {
  Child child;
  SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
  HANDLE writeEnd = nullptr;
  if (!CreatePipe(&child.stdoutRead, &writeEnd, &inherit, 1 << 20)) return {};
  SetHandleInformation(child.stdoutRead, HANDLE_FLAG_INHERIT, 0);
  HANDLE nul = CreateFileA("NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                           OPEN_EXISTING, 0, nullptr);
  STARTUPINFOA startup{};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdInput = nul;
  startup.hStdOutput = writeEnd;
  startup.hStdError = nul;
  std::vector<char> line(commandLine.begin(), commandLine.end());
  line.push_back('\0');
  PROCESS_INFORMATION info{};
  const BOOL ok = CreateProcessA(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr,
                                 &startup, &info);
  CloseHandle(writeEnd);
  CloseHandle(nul);
  if (!ok) {
    CloseHandle(child.stdoutRead);
    return {};
  }
  CloseHandle(info.hThread);
  child.process = info.hProcess;
  child.pid = info.dwProcessId;
  return child;
}

void stopChild(Child& child) {
  if (child.process) {
    TerminateProcess(child.process, 0);
    WaitForSingleObject(child.process, 2000);
    CloseHandle(child.process);
  }
  if (child.stdoutRead) CloseHandle(child.stdoutRead);
  child = {};
}

double cpuSeconds(HANDLE process) {
  FILETIME created, exited, kernel, user;
  if (!GetProcessTimes(process, &created, &exited, &kernel, &user)) return 0;
  const auto toSeconds = [](FILETIME t) {
    return static_cast<double>((static_cast<uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime) / 1e7;
  };
  return toSeconds(kernel) + toSeconds(user);
}

double cpuSecondsOfPid(DWORD pid) {
  if (!pid) return 0;
  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!process) return 0;
  const double seconds = cpuSeconds(process);
  CloseHandle(process);
  return seconds;
}

struct Percentiles {
  double p50 = 0, p95 = 0, p99 = 0, max = 0, min = 0;
  size_t n = 0;
};
Percentiles percentiles(std::vector<double> values) {
  Percentiles p;
  if (values.empty()) return p;
  std::sort(values.begin(), values.end());
  const auto at = [&](double q) { return values[std::min(values.size() - 1, static_cast<size_t>(q * values.size()))]; };
  p.p50 = at(0.50);
  p.p95 = at(0.95);
  p.p99 = at(0.99);
  p.max = values.back();
  p.min = values.front();
  p.n = values.size();
  return p;
}

// ISO-like encoder load: N hardware H.264 sessions, each fed its own keyed-mutex
// 1080p texture at 30 fps from two alternating noise pictures.
struct LoadEncoders {
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  ComPtr<ID3D11Texture2D> noise[2];
  struct Slot {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<IDXGIKeyedMutex> mutex;
    std::unique_ptr<modules::GpuVideoEncoder> encoder;
    std::atomic<uint64_t> chunks{0};
  };
  std::vector<std::unique_ptr<Slot>> slots;
  std::atomic<bool> running{false};
  std::thread feeder;
  int started = 0;

  bool create(int count) {
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                 nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context)))
      return false;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = 1920;
    desc.Height = 1080;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    std::mt19937 rng(7);
    std::vector<uint32_t> pixels(1920 * 1080);
    for (auto& tex : noise) {
      for (auto& p : pixels) p = rng() | 0xFF000000u;
      D3D11_SUBRESOURCE_DATA init{pixels.data(), 1920 * 4, 0};
      if (FAILED(device->CreateTexture2D(&desc, &init, &tex))) return false;
    }
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    for (int i = 0; i < count; ++i) {
      auto slot = std::make_unique<Slot>();
      HANDLE handle = nullptr;
      ComPtr<IDXGIResource> resource;
      if (FAILED(device->CreateTexture2D(&desc, nullptr, &slot->texture)) || FAILED(slot->texture.As(&slot->mutex)) ||
          FAILED(slot->texture.As(&resource)) || FAILED(resource->GetSharedHandle(&handle)))
        return false;
      slot->encoder = modules::createMediaFoundationGpuVideoEncoder();
      modules::GpuVideoEncoderConfig config;
      config.width = 1920;
      config.height = 1080;
      config.fps = 30;
      config.bitrateKbps = 8000;
      auto* raw = slot.get();
      if (slot->encoder && slot->encoder->start(config, [raw](const modules::GpuEncodedChunk&) { ++raw->chunks; })) {
        char hex[32];
        std::snprintf(hex, sizeof(hex), "0x%llX", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(handle)));
        modules::GpuVideoEncoderFrame frame;
        frame.sharedHandleHex = hex;
        frame.width = 1920;
        frame.height = 1080;
        (void)slot->encoder->submit(frame);
        ++started;
      } else {
        std::fprintf(stderr, "[mv-spike] load encoder %d did not start: %s\n", i,
                     slot->encoder ? slot->encoder->lastFailure().c_str() : "no encoder");
        slot->encoder.reset();
      }
      slots.push_back(std::move(slot));
    }
    running = true;
    feeder = std::thread([this] {
      uint64_t tick = 0;
      auto next = std::chrono::steady_clock::now();
      while (running) {
        for (auto& slot : slots) {
          if (!slot->encoder) continue;
          if (slot->mutex->AcquireSync(0, 0) != S_OK) continue;
          context->CopyResource(slot->texture.Get(), noise[tick & 1].Get());
          slot->mutex->ReleaseSync(1);
        }
        context->Flush();
        ++tick;
        next += std::chrono::microseconds(33333);
        std::this_thread::sleep_until(next);
      }
    });
    return true;
  }

  uint64_t totalChunks() const {
    uint64_t n = 0;
    for (const auto& slot : slots) n += slot->chunks.load();
    return n;
  }

  void stop() {
    running = false;
    if (feeder.joinable()) feeder.join();
    for (auto& slot : slots)
      if (slot->encoder) slot->encoder->stop();
    slots.clear();
  }
  ~LoadEncoders() { stop(); }
};

struct Rig {
  std::unique_ptr<modules::ICompositor> compositor;
  std::shared_ptr<modules::MultiviewEncodeTap> tap = std::make_shared<modules::MultiviewEncodeTap>();
  std::atomic<bool> rendering{false};
  std::thread renderThread;
  std::atomic<uint64_t> renderTicks{0};
  std::atomic<int64_t> worstTickUs{0};

  void start() {
    compositor = modules::createD3D11Compositor();
    compositor->setMultiviewEncodeTap(tap);
    rendering = true;
    renderThread = std::thread([this] {
      SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
      modules::CompositorRenderPlan program;
      program.sceneId = program.renderPlanId = "mv-spike-program";
      program.width = 1920;
      program.height = 1080;
      program.fps = 60;
      program.skipCpuReadback = true;
      program.layers.push_back(layer("route:clock", "mv-clock", 0.f, 0.f, 1.f, 1.f));
      modules::CompositorRenderPlan multiview = program;
      multiview.sceneId = multiview.renderPlanId = "mv-spike-multiview";
      multiview.layers.clear();
      for (int i = 0; i < 16; ++i) {
        const float x = static_cast<float>(i % 4) * 0.25f, y = static_cast<float>(i / 4) * 0.25f;
        multiview.layers.push_back(layer("mv:" + std::to_string(i), i == 0 ? "mv-clock" : "mv-noise", x, y, 0.25f, 0.25f));
      }
      std::mt19937 rng(1);
      auto next = std::chrono::steady_clock::now();
      int64_t frameId = 1;
      while (rendering) {
        const auto tickStart = steadyUs();
        std::vector<modules::VideoFrame> frames{clockFrame(frameId, static_cast<uint64_t>(steadyUs())),
                                                noiseFrame(frameId, rng)};
        (void)compositor->render(program, frames);
        (void)compositor->renderMultiview(multiview, frames);
        const auto took = steadyUs() - tickStart;
        if (took > worstTickUs.load()) worstTickUs.store(took);
        ++frameId;
        ++renderTicks;
        next += std::chrono::microseconds(16667);
        const auto now = std::chrono::steady_clock::now();
        if (next < now - std::chrono::milliseconds(50)) next = now;  // never burst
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

struct PhaseResult {
  std::string name;
  std::string startWall, endWall;
  double seconds = 0;
  double coreCpuPctOfMachine = 0;  // this process (compositor + output + any load encoders)
  double coreCpuPctOfOneCore = 0;
  double muxerCpuPctOfOneCore = 0;
  std::string outputState;
  std::string outputReason;
  std::string outputError;
  Percentiles latencyMs;
  int decodeFailures = 0;
  double fpsOut = 0, kbpsOut = 0, encodeMsAvg = 0, encodeMsP95 = 0;
  uint64_t submitRefused = 0, unreadReplaced = 0, muxDropped = 0;
  unsigned liveGpuEncoders = 0;
  int loadEncodersStarted = 0;
  uint64_t renderTicks = 0;
  int64_t worstTickUs = 0;
};

void printPhase(const PhaseResult& r) {
  std::fprintf(stderr,
               "[mv-spike] phase=%s window=\"%s\"..\"%s\" seconds=%.1f cpu_core_machine_pct=%.2f cpu_core_onecore_pct=%.1f "
               "muxer_onecore_pct=%.2f output=%s reason=%s latency_ms p50=%.1f p95=%.1f p99=%.1f max=%.1f min=%.1f n=%zu "
               "decode_fail=%d fps_out=%.1f kbps_out=%.0f encode_ms avg=%.2f p95=%.2f drops refused=%llu unread=%llu "
               "mux=%llu gpu_encoders_live=%u load_started=%d render_ticks=%llu worst_tick_us=%lld\n",
               r.name.c_str(), r.startWall.c_str(), r.endWall.c_str(), r.seconds, r.coreCpuPctOfMachine,
               r.coreCpuPctOfOneCore, r.muxerCpuPctOfOneCore, r.outputState.c_str(), r.outputReason.c_str(),
               r.latencyMs.p50, r.latencyMs.p95, r.latencyMs.p99, r.latencyMs.max, r.latencyMs.min, r.latencyMs.n,
               r.decodeFailures, r.fpsOut, r.kbpsOut, r.encodeMsAvg, r.encodeMsP95,
               static_cast<unsigned long long>(r.submitRefused), static_cast<unsigned long long>(r.unreadReplaced),
               static_cast<unsigned long long>(r.muxDropped), r.liveGpuEncoders, r.loadEncodersStarted,
               static_cast<unsigned long long>(r.renderTicks), static_cast<long long>(r.worstTickUs));
  if (!r.outputError.empty()) std::fprintf(stderr, "[mv-spike] phase=%s output_error=%s\n", r.name.c_str(), r.outputError.c_str());
}

PhaseResult runPhase(const std::string& name, Rig& rig, bool withOutput, int loadCount, int seconds) {
  PhaseResult r;
  r.name = name;
  const int port = envInt("COREVIDEO_MV_SPIKE_PORT", 39017);
  const int latencyUs = envInt("COREVIDEO_MV_SPIKE_SRT_LATENCY_US", 20000);
  std::unique_ptr<LoadEncoders> load;
  if (loadCount > 0) {
    load = std::make_unique<LoadEncoders>();
    if (!load->create(loadCount)) std::fprintf(stderr, "[mv-spike] load encoder device creation failed\n");
    r.loadEncodersStarted = load->started;
    std::this_thread::sleep_for(std::chrono::seconds(2));
  }

  std::unique_ptr<modules::MultiviewSrtOutput> output;
  Child receiver;
  std::thread receiverThread;
  std::mutex samplesMutex;
  std::vector<double> latencies;
  std::atomic<int> decodeFailures{0};
  std::atomic<bool> measuring{false};
  if (withOutput) {
    const std::string listen = "srt://127.0.0.1:" + std::to_string(port) + "?mode=listener&latency=" + std::to_string(latencyUs);
    const std::string rx = "ffmpeg -hide_banner -loglevel error -fflags nobuffer -flags low_delay -probesize 32768 "
                           "-analyzeduration 0 " + envString("COREVIDEO_MV_SPIKE_RX_INPUT_OPTS", "") + " -i \"" + listen +
                           "\" -map 0:v:0 -fps_mode passthrough -vf \"crop=480:270:0:0,scale=" +
                           std::to_string(kRxW) + ":" + std::to_string(kRxH) +
                           ":flags=neighbor\" -pix_fmt gray -f rawvideo -flush_packets 1 pipe:1";
    receiver = spawnReader(rx);
    if (!receiver.process) {
      std::fprintf(stderr, "MISSING_EVIDENCE: could not start the ffmpeg SRT receiver\n");
    }
    receiverThread = std::thread([&] {
      std::vector<uint8_t> frame(kRxW * kRxH);
      for (;;) {
        size_t got = 0;
        while (got < frame.size()) {
          DWORD read = 0;
          if (!ReadFile(receiver.stdoutRead, frame.data() + got, static_cast<DWORD>(frame.size() - got), &read, nullptr) ||
              read == 0)
            return;
          got += read;
        }
        const auto arrivedUs = steadyUs();
        uint64_t stamped = 0;
        if (!decodeClock(frame.data(), stamped)) {
          if (measuring) ++decodeFailures;
          continue;
        }
        if (!measuring) continue;
        std::lock_guard<std::mutex> lock(samplesMutex);
        latencies.push_back(static_cast<double>(arrivedUs - static_cast<int64_t>(stamped)) / 1000.0);
      }
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(500));  // listener up
    output = std::make_unique<modules::MultiviewSrtOutput>(rig.tap);
    modules::MultiviewOutputRequest request;
    request.enabled = true;
    request.url = "srt://127.0.0.1:" + std::to_string(port) + "?mode=caller&latency=" + std::to_string(latencyUs);
    request.bitrateKbps = envInt("COREVIDEO_MV_SPIKE_KBPS", 4000);
    request.fps = envInt("COREVIDEO_MV_SPIKE_FPS", 30);
    const auto validation = output->configure(request);
    EXPECT_TRUE(validation.ok) << validation.message;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < deadline) {
      const auto state = output->status().state;
      if (state == "live" || state == "failed") break;
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    std::this_thread::sleep_for(std::chrono::seconds(3));  // settle: first GOP, receiver probe
  }

  const auto ticksBefore = rig.renderTicks.load();
  rig.worstTickUs.store(0);
  const double cpuBefore = cpuSeconds(GetCurrentProcess());
  const auto muxerPid = output ? output->status().muxerProcessId : 0;
  const double muxerBefore = cpuSecondsOfPid(muxerPid);
  const auto start = std::chrono::steady_clock::now();
  r.startWall = wallClock();
  measuring = true;
  std::vector<modules::MultiviewOutputStatus> samples;
  for (int s = 0; s < seconds; ++s) {
    std::this_thread::sleep_for(std::chrono::seconds(1));
    if (output) samples.push_back(output->status());
  }
  measuring = false;
  r.endWall = wallClock();
  r.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  const double cpu = cpuSeconds(GetCurrentProcess()) - cpuBefore;
  r.coreCpuPctOfOneCore = 100.0 * cpu / r.seconds;
  SYSTEM_INFO info{};
  GetSystemInfo(&info);
  r.coreCpuPctOfMachine = r.coreCpuPctOfOneCore / std::max<DWORD>(1, info.dwNumberOfProcessors);
  r.muxerCpuPctOfOneCore = 100.0 * (cpuSecondsOfPid(muxerPid) - muxerBefore) / r.seconds;
  r.renderTicks = rig.renderTicks.load() - ticksBefore;
  r.worstTickUs = rig.worstTickUs.load();
  if (output) {
    const auto status = output->status();
    r.outputState = status.state;
    r.outputReason = status.reason;
    r.outputError = status.error;
    r.submitRefused = status.submitRefused;
    r.unreadReplaced = status.unreadReplaced;
    r.muxDropped = status.muxDropped;
    r.liveGpuEncoders = status.liveGpuEncoders;
    double fps = 0, kbps = 0, encAvg = 0, encP95 = 0;
    int n = 0;
    for (const auto& sample : samples) {
      if (sample.state != "live") continue;
      fps += sample.fpsOut;
      kbps += sample.kbpsOut;
      encAvg += sample.encodeMsAvg;
      encP95 = std::max(encP95, sample.encodeMsP95);
      ++n;
    }
    if (n) {
      r.fpsOut = fps / n;
      r.kbpsOut = kbps / n;
      r.encodeMsAvg = encAvg / n;
      r.encodeMsP95 = encP95;
    }
    output.reset();
  } else {
    r.outputState = "off";
  }
  if (receiver.process) {
    stopChild(receiver);
    if (receiverThread.joinable()) receiverThread.join();
  } else if (receiverThread.joinable()) {
    receiverThread.join();
  }
  {
    std::lock_guard<std::mutex> lock(samplesMutex);
    r.latencyMs = percentiles(latencies);
  }
  r.decodeFailures = decodeFailures.load();
  if (load) {
    std::fprintf(stderr, "[mv-spike] phase=%s load_encoders=%d/%d chunks=%llu\n", name.c_str(), load->started, loadCount,
                 static_cast<unsigned long long>(load->totalChunks()));
    load->stop();
  }
  printPhase(r);
  std::this_thread::sleep_for(std::chrono::seconds(2));  // let the GPU settle between windows
  return r;
}

}  // namespace

// Review of #1473, issue 9: the SHIPPING GPU-direct SRT sender, Program at
// 1080p, one clock filling the frame, with the AUD left in front (leg off) and
// moved behind each access unit (leg on). Same receiver as the multiview legs.
Percentiles measureShippingSrt(bool audAtEnd, int seconds, int& decodeFailures, int& received) {
  _putenv_s("COREVIDEO_GPU_ENCODE_AUD_AT_END", audAtEnd ? "1" : "0");
  const int port = envInt("COREVIDEO_MV_SPIKE_PORT", 39017) + (audAtEnd ? 2 : 1);
  const int latencyUs = envInt("COREVIDEO_MV_SPIKE_SRT_LATENCY_US", 20000);
  const std::string listen = "srt://127.0.0.1:" + std::to_string(port) + "?mode=listener&latency=" + std::to_string(latencyUs);
  Child receiver = spawnReader(
      "ffmpeg -hide_banner -loglevel error -fflags nobuffer -flags low_delay -probesize 32768 -analyzeduration 0 -i \"" +
      listen + "\" -map 0:v:0 -fps_mode passthrough -vf \"scale=" + std::to_string(kRxW) + ":" + std::to_string(kRxH) +
      ":flags=neighbor\" -pix_fmt gray -f rawvideo -flush_packets 1 pipe:1");
  std::mutex samplesMutex;
  std::vector<double> latencies;
  std::atomic<bool> measuring{false};
  std::atomic<int> failures{0};
  std::thread reader([&] {
    std::vector<uint8_t> frame(kRxW * kRxH);
    for (;;) {
      size_t got = 0;
      while (got < frame.size()) {
        DWORD read = 0;
        if (!ReadFile(receiver.stdoutRead, frame.data() + got, static_cast<DWORD>(frame.size() - got), &read, nullptr) || !read)
          return;
        got += read;
      }
      const auto arrived = steadyUs();
      uint64_t stamped = 0;
      if (!decodeClock(frame.data(), stamped)) {
        if (measuring) ++failures;
        continue;
      }
      if (!measuring) continue;
      std::lock_guard<std::mutex> lock(samplesMutex);
      latencies.push_back(static_cast<double>(arrived - static_cast<int64_t>(stamped)) / 1000.0);
    }
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  auto compositor = modules::createD3D11Compositor();
  auto sender = modules::createSrtOutputSender();
  modules::OutputDestinationSettings settings;
  settings.id = "srt";
  settings.label = "SRT";
  settings.protocol = "srt";
  settings.host = "127.0.0.1";
  settings.port = port;
  settings.mode = "caller";
  settings.latencyUs = latencyUs;
  settings.fps = 30;
  settings.targetBitrateMbps = 4.0;
  settings.videoCodec = "h264";
  settings.keyframeIntervalSeconds = 1.0;
  modules::CompositorRenderPlan plan;
  plan.sceneId = plan.renderPlanId = "shipping-srt";
  plan.width = 1920;
  plan.height = 1080;
  plan.fps = 60;
  plan.skipCpuReadback = true;  // Program pixels reach the sender through the NV12 tap below
  plan.fullProgramReadback = true;
  plan.layers.push_back(layer("route:clock", "mv-clock", 0.f, 0.f, 1.f, 1.f));
  std::atomic<bool> rendering{true};
  std::thread render([&] {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    auto next = std::chrono::steady_clock::now();
    const auto start = next;
    int64_t id = 1;
    std::shared_ptr<const std::vector<std::uint8_t>> lastNv12;
    int lastNv12Width = 0, lastNv12Height = 0;
    while (rendering) {
      std::vector<modules::VideoFrame> frames{clockFrame(id++, static_cast<uint64_t>(steadyUs()))};
      auto frame = compositor->render(plan, frames);
      // As MediaCore does: the sender sizes the stream from the NV12 tap.
      std::shared_ptr<const std::vector<std::uint8_t>> nv12;
      int tapWidth = 0, tapHeight = 0;
      if (compositor->takeVcamNv12Shared(nv12, tapWidth, tapHeight)) {
        lastNv12 = nv12;
        lastNv12Width = tapWidth;
        lastNv12Height = tapHeight;
      }
      if (lastNv12 && !lastNv12->empty()) {
        frame.programNv12Width = lastNv12Width;
        frame.programNv12Height = lastNv12Height;
        frame.programNv12Shared = lastNv12;
      }
      const double elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
      const auto session = sender->sync({"srt"}, &frame, elapsed, {settings}, nullptr, 2, 48000);
      if (id % 120 == 0) {
        for (const auto& out : session.senders)
          std::fprintf(stderr, "[mv-spike] shipping sender status=%s code=%s warning=%s\n", out.status.c_str(),
                       out.lastResultCode.c_str(), out.warning.c_str());
      }
      next += std::chrono::microseconds(16667);
      std::this_thread::sleep_until(next);
    }
  });
  // Program audio on its own 50 Hz worker, as MediaCore feeds it: silence.
  std::thread audio([&] {
    const std::vector<float> silence(960 * 2, 0.0f);
    auto next = std::chrono::steady_clock::now();
    while (rendering) {
      sender->submitAudio(silence, 2, 48000);
      next += std::chrono::milliseconds(20);
      std::this_thread::sleep_until(next);
    }
  });
  std::this_thread::sleep_for(std::chrono::seconds(5));
  measuring = true;
  std::this_thread::sleep_for(std::chrono::seconds(seconds));
  measuring = false;
  rendering = false;
  render.join();
  audio.join();
  (void)sender->sync({}, nullptr, 0);
  sender.reset();
  compositor.reset();
  stopChild(receiver);
  reader.join();
  decodeFailures = failures.load();
  std::lock_guard<std::mutex> lock(samplesMutex);
  received = static_cast<int>(latencies.size());
  return percentiles(latencies);
}

TEST(MultiviewSrtSpike, ShippingSenderAudPlacementLatency) {
  if (envInt("COREVIDEO_MV_SPIKE", 0) != 1) {
    std::fprintf(stderr, "MISSING_EVIDENCE: COREVIDEO_MV_SPIKE!=1; the shipping-sender AUD legs did not run\n");
    return;
  }
  const int seconds = envInt("COREVIDEO_MV_SPIKE_SECONDS", 20);
  bool allLegsOk = true;
  for (const bool audAtEnd : {false, true, false, true}) {
    int failures = 0, received = 0;
    const auto p = measureShippingSrt(audAtEnd, seconds, failures, received);
    std::fprintf(stderr,
                 "[mv-spike] shipping-srt aud_at_end=%d latency_ms p50=%.1f p95=%.1f p99=%.1f max=%.1f min=%.1f "
                 "n=%zu decode_fail=%d fps_rx=%.1f\n",
                 audAtEnd ? 1 : 0, p.p50, p.p95, p.p99, p.max, p.min, p.n, failures,
                 static_cast<double>(received) / seconds);
    if (received < seconds * 25 || failures)
      std::fprintf(stderr, "[mv-spike] shipping-srt aud_at_end=%d FAILED: received=%d decode_fail=%d\n",
                   audAtEnd ? 1 : 0, received, failures);
    allLegsOk = allLegsOk && received >= seconds * 25 && failures == 0;
  }
  _putenv_s("COREVIDEO_GPU_ENCODE_AUD_AT_END", "");
  EXPECT_TRUE(allLegsOk) << "a shipping leg did not deliver ~30 decodable fps";
}

// Review of #1473, issue 6: the status reports THIS session's unread pictures,
// not the export's lifetime count. Nobody consumes the encoder export here, so
// every publish after the first replaces an unread picture.
TEST(MultiviewEncoderExport, ReportsUnreadPicturesPerSession) {
  auto compositor = modules::createD3D11Compositor();
  ASSERT_TRUE(compositor != nullptr);
  auto tap = std::make_shared<modules::MultiviewEncodeTap>();
  compositor->setMultiviewEncodeTap(tap);
  modules::CompositorRenderPlan plan;
  plan.sceneId = plan.renderPlanId = "mv-session";
  plan.width = 640;
  plan.height = 360;
  plan.fps = 60;
  plan.skipCpuReadback = true;
  plan.layers.push_back(layer("mv:0", "mv-clock", 0.f, 0.f, 1.f, 1.f));
  const auto pass = [&](int64_t id) {
    std::vector<modules::VideoFrame> frames{clockFrame(id, static_cast<uint64_t>(steadyUs()))};
    (void)compositor->render(plan, frames);
    (void)compositor->renderMultiview(plan, frames);
  };
  tap->beginSession();
  tap->fps.store(60);
  tap->enabled.store(true);
  for (int i = 0; i < 40; ++i) {
    pass(i + 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(17));
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  pass(100);
  const auto firstSession = tap->unreadReplaced.load();
  ASSERT_GT(firstSession, 5u) << "the export never replaced an unread picture; the test proves nothing";
  tap->beginSession();  // the output restarts (a new pipeline on the same export)
  pass(101);
  EXPECT_LE(tap->unreadReplaced.load(), 2u) << "a new session reported the previous session's drops";
  tap->enabled.store(false);
  pass(102);
}

TEST(MultiviewSrtSpike, MeasureLatencyCostAndSessions) {
  if (envInt("COREVIDEO_MV_SPIKE", 0) != 1) {
    std::fprintf(stderr, "MISSING_EVIDENCE: COREVIDEO_MV_SPIKE!=1; the multiview SRT spike harness did not run\n");
    return;
  }
  if (!modules::createMediaFoundationGpuVideoEncoder()) {
    std::fprintf(stderr, "MISSING_EVIDENCE: no Media Foundation GPU encoder on this build\n");
    return;
  }
  const int seconds = envInt("COREVIDEO_MV_SPIKE_SECONDS", 30);
  const int loadCount = envInt("COREVIDEO_MV_SPIKE_LOAD_ENCODERS", 9);
  const std::string phases = envString("COREVIDEO_MV_SPIKE_PHASES", "ABCD");
  // Warm the capacity probe so the status can quote a ceiling.
  (void)modules::EncoderCapacityCache::instance().lookup(modules::EncoderProbeKey{"h264", 1920, 1080, 30});
  std::this_thread::sleep_for(std::chrono::seconds(3));
  const auto probe = modules::EncoderCapacityCache::instance().lookup(modules::EncoderProbeKey{"h264", 1920, 1080, 30});
  std::fprintf(stderr, "[mv-spike] probe %s\n", probe.describe().c_str());

  Rig rig;
  rig.start();
  std::this_thread::sleep_for(std::chrono::seconds(2));
  if (phases.find('A') != std::string::npos) runPhase("A-baseline", rig, false, 0, seconds);
  if (phases.find('B') != std::string::npos) {
    const auto b = runPhase("B-multiview-output", rig, true, 0, seconds);
    EXPECT_EQ(b.outputState, "live") << b.outputError;
    EXPECT_GT(b.latencyMs.n, 0u) << "no decodable picture reached the receiver";
  }
  if (phases.find('C') != std::string::npos) runPhase("C-iso-load", rig, false, loadCount, seconds);
  if (phases.find('D') != std::string::npos) runPhase("D-iso-load-plus-multiview", rig, true, loadCount, seconds);
  rig.stop();
}

#endif
