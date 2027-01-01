// OGraf lane 1, Task 5 (#1571): the core adapter on the CEF frame ring.
//
// The D3D tests run an IN-PROCESS FAKE HOST: the control block, the doorbell and
// 3 keyed-mutex ring textures under the names the adapter expects
// (browserring::*Name), made on a second WARP device on the same adapter. The
// adapter's launcher is replaced (setLaunchHookForTest) so no real host starts:
// the fake "process" is a suspended cmd.exe, so liveness, TerminateProcess and
// exit codes are real. The adapter's clock is injected so the 2 s rules run
// without sleeping 2 s. The BR-1 supervision tests stay in BrowserSourceTest.cpp.

#ifdef COREVIDEO_USE_SYSTEM_GTEST
#include <gtest/gtest.h>
#else
#include "gtest/gtest.h"
#endif

#include "core/MediaCore.h"
#include "modules/BrowserHostExitMessage.h"
#include "modules/BrowserHostRestartPolicy.h"
#include "modules/BrowserSourceHostAdapter.h"
#include "ograf/OgrafCorePipe.h"

#include <cstdlib>
#include <string>
#include <vector>

using corevideo::core::MediaCore;
using corevideo::modules::BrowserHostRestartPolicy;
using corevideo::modules::BrowserSourceHostAdapter;
using corevideo::rpc::Json;

// The local gtest shim's ASSERT_* does not return; setup failures must.
#define REQUIRE(condition) do { const bool ok_ = static_cast<bool>(condition); ASSERT_TRUE(ok_) << #condition; if (!ok_) return; } while (0)

namespace {

struct PinnedNonexistentHost {
  std::string previous;
  bool hadValue = false;
  PinnedNonexistentHost() {
    if (const char* value = std::getenv("COREVIDEO_BROWSER_HOST_PATH")) { previous = value; hadValue = true; }
#ifdef _WIN32
    _putenv_s("COREVIDEO_BROWSER_HOST_PATH", "C:\\nonexistent\\corevideo-browser-host.exe");
#else
    setenv("COREVIDEO_BROWSER_HOST_PATH", "/nonexistent/corevideo-browser-host", 1);
#endif
  }
  ~PinnedNonexistentHost() {
#ifdef _WIN32
    _putenv_s("COREVIDEO_BROWSER_HOST_PATH", previous.c_str());
#else
    if (hadValue) setenv("COREVIDEO_BROWSER_HOST_PATH", previous.c_str(), 1);
    else unsetenv("COREVIDEO_BROWSER_HOST_PATH");
#endif
  }
};

std::vector<uint64_t> slotsWithPrefix(const std::vector<std::string>& trace, char prefix) {
  std::vector<uint64_t> slots;
  for (const auto& entry : trace)
    if (!entry.empty() && entry[0] == prefix) slots.push_back(std::stoull(entry.substr(1)));
  return slots;
}

}  // namespace

// ---------------------------------------------------------------------------
// Portable: restart policy and MediaCore tick wiring.
// ---------------------------------------------------------------------------

TEST(BrowserHostRestartPolicy, DeviceRemovedRestartsAtOnceButStillCounts) {
  BrowserHostRestartPolicy policy;
  policy.onFailureRetryNow();
  EXPECT_EQ(policy.consecutiveFailures(), 1);
  EXPECT_TRUE(policy.shouldAttemptRestart(0));  // no backoff
  for (int i = 0; i < 4; ++i) policy.onFailureRetryNow();
  EXPECT_TRUE(policy.gaveUp());  // a device that keeps disappearing still gives up after 5
  EXPECT_FALSE(policy.shouldAttemptRestart(1000000));
}

TEST(MediaCoreBrowser, BeginFrameCalledOncePerDisplayTickWithIncreasingSlot) {
  const PinnedNonexistentHost pinned;
  MediaCore core(corevideo::modules::createStubModules());
  (void)core.applyCommand(Json::Object{{"type", "browser-add"}, {"url", "https://example.com/g"}});
  auto* browser = core.browserSourcesForTest();
  REQUIRE(browser != nullptr);
  browser->enableCallTraceForTest();
  // Production slots 10..13, then a cadence re-anchor back to 0, then a direct
  // (slot-less) tick: the host's slot never repeats or goes back.
  for (const int64_t slot : {10, 11, 12, 13, 0, -1}) core.renderDisplayTick(slot, slot >= 0 ? 1'000'000'000 : 0);
  const auto begins = slotsWithPrefix(browser->callTraceForTest(), 'B');
  ASSERT_EQ(begins.size(), 6u);
  if (begins.size() != 6u) return;
  EXPECT_EQ(begins[0], 11u);  // slot + 1: the host ignores slot 0
  for (size_t i = 1; i < begins.size(); ++i) EXPECT_GT(begins[i], begins[i - 1]);
  EXPECT_EQ(begins[3], 14u);
  EXPECT_EQ(begins[4], 15u);
}

TEST(MediaCoreBrowser, SamplesBeforeRingingSoAFastHostNeverStealsTheTick) {
  const PinnedNonexistentHost pinned;
  MediaCore core(corevideo::modules::createStubModules());
  (void)core.applyCommand(Json::Object{{"type", "browser-add"}, {"url", "https://example.com/g"}});
  auto* browser = core.browserSourcesForTest();
  REQUIRE(browser != nullptr);
  browser->enableCallTraceForTest();
  for (int64_t slot = 20; slot < 24; ++slot) core.renderDisplayTick(slot, 1'000'000'000);
  // Each tick: P<n> (sample the outcome for n-1) strictly BEFORE B<n> (ring n).
  const std::vector<std::string> expected = {"P21", "B21", "P22", "B22", "P23", "B23", "P24", "B24"};
  EXPECT_TRUE(browser->callTraceForTest() == expected);
}

// ---------------------------------------------------------------------------
// Windows D3D11: the adapter against an in-process fake host.
// ---------------------------------------------------------------------------

#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_D3D11
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <algorithm>
#include <cstdio>

#include "modules/BrowserFrameRing.h"
#include "modules/D3DSharedTextureImport.h"
#include "modules/SourceVideoDemand.h"
#include "modules/D3DVideoFrame.h"

using Microsoft::WRL::ComPtr;
using corevideo::modules::BrowserHostLaunch;
using corevideo::modules::D3DVideoConsumer;
using corevideo::modules::D3DVideoConsumers;
using corevideo::modules::D3DVideoImage;
using corevideo::modules::VideoFrame;
namespace browserring = corevideo::modules::browserring;

namespace {

constexpr int kSize = 32;

std::wstring widen(const std::string& s) { return std::wstring(s.begin(), s.end()); }

// One host generation's ring, made the way FrameRingWriter makes it.
struct FakeRing {
  ID3D11Device* device = nullptr;
  ID3D11DeviceContext* context = nullptr;
  ComPtr<ID3D11Texture2D> texture[3];
  ComPtr<IDXGIKeyedMutex> mutex[3];
  HANDLE textureHandle[3] = {};
  HANDLE mapping = nullptr;
  browserring::ControlBlock* control = nullptr;
  HANDLE doorbell = nullptr;
  uint64_t generation = 0;

  ~FakeRing() {
    for (HANDLE h : textureHandle) if (h) CloseHandle(h);
    if (control) UnmapViewOfFile(control);
    if (mapping) CloseHandle(mapping);
    if (doorbell) CloseHandle(doorbell);
  }

  bool create(ID3D11Device* d, ID3D11DeviceContext* c, const BrowserHostLaunch& launch, bool textures = true) {
    device = d; context = c; generation = launch.generation;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(launch.width);
    desc.Height = static_cast<UINT>(launch.height);
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    for (int k = 0; textures && k < 3; ++k) {
      if (FAILED(device->CreateTexture2D(&desc, nullptr, &texture[k])) || FAILED(texture[k].As(&mutex[k]))) return false;
      ComPtr<IDXGIResource1> resource;
      if (FAILED(texture[k].As(&resource))) return false;
      const auto name = widen(browserring::textureName(launch.corePid, launch.ordinal, launch.generation, k));
      if (FAILED(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                                              name.c_str(), &textureHandle[k]))) return false;
    }
    doorbell = CreateEventW(nullptr, FALSE, FALSE,
                            widen(browserring::doorbellName(launch.corePid, launch.ordinal, launch.generation)).c_str());
    if (!doorbell) return false;
    mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                 static_cast<DWORD>(browserring::kControlBlockBytes),
                                 widen(browserring::controlName(launch.corePid, launch.ordinal, launch.generation)).c_str());
    if (!mapping) return false;
    control = static_cast<browserring::ControlBlock*>(
        MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, browserring::kControlBlockBytes));
    if (!control) return false;
    browserring::initialize(*control, static_cast<uint32_t>(launch.width), static_cast<uint32_t>(launch.height),
                            launch.generation);
    return true;
  }

  // The host's paint: fill ring slot k under its keyed mutex.
  bool fill(int k, uint32_t bgra) {
    if (mutex[k]->AcquireSync(browserring::kKeyedMutexKey, 1000) != S_OK) return false;
    std::vector<uint32_t> pixels(static_cast<size_t>(kSize) * kSize, bgra);
    context->UpdateSubresource(texture[k].Get(), 0, nullptr, pixels.data(), kSize * 4, 0);
    mutex[k]->ReleaseSync(browserring::kKeyedMutexKey);
    context->Flush();
    return true;
  }
  void publish(uint64_t slot, browserring::Outcome outcome, uint32_t ring) {
    browserring::publish(*control, browserring::Entry{slot, outcome, ring});
  }
  void steady() { browserring::setHostFlags(*control, browserring::kHostSteady); }
  uint64_t requested() const { return control->requestedSlot.load(std::memory_order_acquire); }
};

// The adapter, a WARP "compositor" device as its render target, and the fake host.
struct Rig {
  ComPtr<ID3D11Device> consumerDevice;
  ComPtr<ID3D11DeviceContext> consumerContext;
  std::shared_ptr<D3DVideoConsumer> consumer;
  ComPtr<ID3D11Device> hostDevice;
  ComPtr<ID3D11DeviceContext> hostContext;
  std::atomic<int64_t> now{10'000'000};
  std::unique_ptr<BrowserSourceHostAdapter> adapter;

  std::mutex mutex;
  std::map<uint64_t, std::shared_ptr<FakeRing>> rings;  // by generation
  std::vector<BrowserHostLaunch> launches;
  std::vector<HANDLE> processes;  // our duplicates, to end a fake host with an exit code
  std::atomic<bool> createTextures{true};  // false: a host that never exports its ring textures
  uint64_t slot = 0;

  ~Rig() {
    adapter.reset();  // terminates and closes its process handles first
    for (HANDLE h : processes) { TerminateProcess(h, 0); CloseHandle(h); }
  }

  bool start() {
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                 D3D11_SDK_VERSION, &consumerDevice, nullptr, &consumerContext))) return false;
    // The host's device on the consumer's own adapter (the core names it).
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> dxgiAdapter;
    if (FAILED(consumerDevice.As(&dxgi)) || FAILED(dxgi->GetAdapter(&dxgiAdapter))) return false;
    if (FAILED(D3D11CreateDevice(dxgiAdapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                 nullptr, 0, D3D11_SDK_VERSION, &hostDevice, nullptr, &hostContext))) return false;
    // The hook creates the ring on the supervisor thread while the test paints.
    ComPtr<ID3D11Multithread> multithread;
    if (FAILED(hostContext.As(&multithread))) return false;
    multithread->SetMultithreadProtected(TRUE);
    consumer = D3DVideoConsumers::add(consumerDevice.Get());
    if (!consumer) return false;
    adapter = std::make_unique<BrowserSourceHostAdapter>(std::string("C:\\nonexistent\\corevideo-browser-host.exe"));
    adapter->setRenderTarget(consumer);
    adapter->setClockForTest([this] { return now.load(); });
    adapter->setLaunchHookForTest([this](const BrowserHostLaunch& launch, void*& process, void*& stdinWrite,
                                         std::string& error) {
      auto ring = std::make_shared<FakeRing>();
      if (!ring->create(hostDevice.Get(), hostContext.Get(), launch, createTextures.load())) {
        error = "fake ring";
        return false;
      }
      wchar_t system[MAX_PATH] = {};
      GetSystemDirectoryW(system, MAX_PATH);
      std::wstring exe = std::wstring(system) + L"\\cmd.exe";
      std::wstring commandLine = L"\"" + exe + L"\"";
      STARTUPINFOW startup{}; startup.cb = sizeof(startup);
      PROCESS_INFORMATION info{};
      if (!CreateProcessW(exe.c_str(), commandLine.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW,
                          nullptr, nullptr, &startup, &info)) { error = "fake process"; return false; }
      CloseHandle(info.hThread);
      HANDLE ours = nullptr;
      DuplicateHandle(GetCurrentProcess(), info.hProcess, GetCurrentProcess(), &ours, 0, FALSE, DUPLICATE_SAME_ACCESS);
      std::lock_guard<std::mutex> lock(mutex);
      rings[launch.generation] = ring;
      launches.push_back(launch);
      processes.push_back(ours);
      process = info.hProcess;
      stdinWrite = nullptr;
      return true;
    });
    return true;
  }

  std::shared_ptr<FakeRing> ring(uint64_t generation) {
    std::lock_guard<std::mutex> lock(mutex);
    auto it = rings.find(generation);
    return it == rings.end() ? nullptr : it->second;
  }
  size_t launchCount() {
    std::lock_guard<std::mutex> lock(mutex);
    return launches.size();
  }

  template <class Predicate> static bool await(Predicate predicate, int ms = 5000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < deadline) {
      if (predicate()) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return predicate();
  }

  // Waits (real time) until the adapter has opened generation `g`'s ring: its
  // doorbell writes reach that control block.
  bool awaitRingOpen(uint64_t generation) {
    return await([&] {
      auto r = ring(generation);
      if (!r) return false;
      adapter->beginFrame(++slot, 0);
      return r->requested() == slot;
    });
  }

  // One render tick: sample for `slot`, then ring it. Returns this tick's frames.
  std::vector<VideoFrame> tick() {
    ++slot;
    now += 16;
    auto frames = adapter->pollVideoFrames(slot * 16, slot);
    adapter->beginFrame(slot, static_cast<int64_t>(slot) * 166'667);
    return frames;
  }

  corevideo::modules::BrowserSourceTelemetry telemetry() {
    auto items = adapter->telemetry();
    return items.empty() ? corevideo::modules::BrowserSourceTelemetry{} : items.front();
  }

  uint32_t pixel(const VideoFrame& frame) {
    auto image = std::dynamic_pointer_cast<const D3DVideoImage>(frame.gpuPixels);
    if (!image) return 0;
    const auto* view = image->view(consumer->id);
    if (!view) return 0;
    D3D11_TEXTURE2D_DESC desc{};
    view->texture->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0; desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(consumerDevice->CreateTexture2D(&desc, nullptr, &staging))) return 0;
    consumerContext->CopyResource(staging.Get(), view->texture.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(consumerContext->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return 0;
    const uint32_t value = *static_cast<const uint32_t*>(mapped.pData);
    consumerContext->Unmap(staging.Get(), 0);
    return value;
  }
};

constexpr uint32_t kRed = 0xFF0000FFu;    // BGRA bytes FF 00 00 FF... as a little-endian word
constexpr uint32_t kGreen = 0xFF00FF00u;
constexpr uint32_t kBlue = 0xFFFF0000u;

}  // namespace

TEST(BrowserRing, AdapterEmitsGpuFrameForPreviousSlot) {
  Rig rig;
  REQUIRE(rig.start());
  std::string error;
  REQUIRE(!rig.adapter->addSource("https://example.com/g", kSize, kSize, 60, error).empty());
  REQUIRE(rig.awaitRingOpen(1));
  auto ring = rig.ring(1);
  REQUIRE(ring->fill(2, kRed));
  ring->publish(41, browserring::Outcome::Painted, 2);

  const auto frames = rig.adapter->pollVideoFrames(1234, 42);
  ASSERT_EQ(frames.size(), 1u);
  if (frames.size() != 1u) return;
  const auto& frame = frames.front();
  EXPECT_EQ(frame.participantId, "capture:browser:1");
  EXPECT_TRUE(frame.hasGpuPixels());
  EXPECT_FALSE(frame.hasPixels());
  EXPECT_FALSE(frame.hasI420());
  EXPECT_EQ(frame.width, kSize);
  EXPECT_EQ(frame.height, kSize);
  EXPECT_EQ(rig.pixel(frame), kRed);  // the compositor's device sees the host's paint
  const auto stats = rig.telemetry();
  EXPECT_EQ(stats.framesPainted, 1);
  EXPECT_EQ(stats.generation, 1u);
  EXPECT_EQ(stats.adapterLuid, std::to_string(rig.consumer->adapter.HighPart) + ":" +
                                   std::to_string(rig.consumer->adapter.LowPart));

  // The outcome for slot 42 belongs to tick 43, never shown at tick 42.
  REQUIRE(ring->fill(0, kGreen));
  ring->publish(42, browserring::Outcome::Painted, 0);
  const auto early = rig.adapter->pollVideoFrames(1250, 42);
  ASSERT_EQ(early.size(), 1u);
  if (early.size() == 1u) EXPECT_EQ(rig.pixel(early.front()), kRed);
  const auto next = rig.adapter->pollVideoFrames(1267, 43);
  ASSERT_EQ(next.size(), 1u);
  if (next.size() == 1u) EXPECT_EQ(rig.pixel(next.front()), kGreen);
}

TEST(BrowserRing, BeginFrameNeverBlocks) {
  Rig rig;
  REQUIRE(rig.start());
  std::string error;
  REQUIRE(!rig.adapter->addSource("https://example.com/g", kSize, kSize, 60, error).empty());
  REQUIRE(rig.awaitRingOpen(1));
  // The fake host is stalled: it never reads the doorbell or answers. Bounds
  // that hold on a loaded runner: per-call p99 under 1 ms, 1000 calls under 50 ms.
  std::vector<int64_t> callsNs;
  callsNs.reserve(1000);
  const auto start = std::chrono::steady_clock::now();
  for (int i = 0; i < 1000; ++i) {
    const auto before = std::chrono::steady_clock::now();
    rig.adapter->beginFrame(++rig.slot, 0);
    callsNs.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - before).count());
  }
  const auto totalUs =
      std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
  std::sort(callsNs.begin(), callsNs.end());
  const auto p99Ns = callsNs[989];
  std::fprintf(stderr, "[browser-ring-test] 1000 beginFrame calls: total %lld us, p50 %lld ns, p99 %lld ns\n",
               static_cast<long long>(totalUs), static_cast<long long>(callsNs[499]), static_cast<long long>(p99Ns));
  EXPECT_LT(p99Ns, 1'000'000) << "p99 " << p99Ns << " ns";
  EXPECT_LT(totalUs, 50'000) << "1000 beginFrame calls took " << totalUs << " us";
  EXPECT_EQ(rig.ring(1)->requested(), rig.slot);
}

TEST(BrowserRing, WedgedHostIsTreatedAsDeadAfterTwoSeconds) {
  Rig rig;
  REQUIRE(rig.start());
  std::string error;
  REQUIRE(!rig.adapter->addSource("https://example.com/g", kSize, kSize, 60, error).empty());
  REQUIRE(rig.awaitRingOpen(1));
  auto ring = rig.ring(1);
  REQUIRE(ring->fill(1, kBlue));
  ring->steady();
  // A healthy host answers each doorbell.
  for (int i = 0; i < 5; ++i) {
    rig.tick();
    ring->publish(rig.slot, browserring::Outcome::Painted, 1);
  }
  ASSERT_EQ(rig.tick().size(), 1u);  // samples the last answer; this doorbell is never answered
  const int64_t wedgedAt = rig.now.load();
  // Alive (the process runs) but silent: frames are Late, the last frame holds.
  while (rig.now.load() - wedgedAt < 1900) EXPECT_EQ(rig.tick().size(), 1u);
  EXPECT_NE(rig.telemetry().health, "failed");
  EXPECT_TRUE(rig.telemetry().running);
  EXPECT_GT(rig.telemetry().framesLate, 100);

  rig.now += 200;  // 2.1 s without an answer
  rig.tick();      // judged on a tick that samples (a paused loop never trips it)
  REQUIRE(Rig::await([&] { return rig.telemetry().health == "failed"; }, 3000));
  const auto stats = rig.telemetry();
  EXPECT_EQ(stats.lastError, "browser host stopped producing frames");
  EXPECT_FALSE(stats.running);
  EXPECT_FALSE(stats.gaveUp);
  EXPECT_EQ(stats.consecutiveFailures, 1);
  EXPECT_TRUE(rig.tick().empty());  // the 2 s hold is over: the slate shows

  // A restart is scheduled (the normal 5 s backoff) under a new generation.
  rig.now += 5001;
  REQUIRE(Rig::await([&] { return rig.launchCount() == 2; }, 3000));
  EXPECT_TRUE(rig.awaitRingOpen(2));
}

TEST(BrowserRing, RespawnOpensOnlyTheNewGeneration) {
  Rig rig;
  REQUIRE(rig.start());
  std::string error;
  REQUIRE(!rig.adapter->addSource("https://example.com/g", kSize, kSize, 60, error).empty());
  REQUIRE(rig.awaitRingOpen(1));
  auto oldRing = rig.ring(1);
  REQUIRE(oldRing->fill(0, kRed));
  oldRing->steady();
  rig.tick();
  oldRing->publish(rig.slot, browserring::Outcome::Painted, 0);
  auto frames = rig.tick();
  REQUIRE(frames.size() == 1u);
  EXPECT_EQ(rig.pixel(frames.front()), kRed);

  // Device removed in the host: exit 8 restarts at once (no backoff).
  HANDLE process = nullptr;
  { std::lock_guard<std::mutex> lock(rig.mutex); process = rig.processes.front(); }
  TerminateProcess(process, 8);
  REQUIRE(Rig::await([&] { return rig.launchCount() == 2; }, 3000));
  REQUIRE(rig.awaitRingOpen(2));
  // A fresh host starts from nothing: the slate, and not "live", until it paints.
  EXPECT_TRUE(rig.tick().empty());
  EXPECT_NE(rig.telemetry().health, "live");
  const uint64_t oldRequested = oldRing->requested();
  auto newRing = rig.ring(2);
  REQUIRE(newRing->fill(0, kGreen));
  newRing->steady();
  for (int i = 0; i < 10; ++i) {
    frames = rig.tick();
    // The old generation keeps publishing (a stale writer the core still has
    // handles to) a different picture for the same slots.
    oldRing->publish(rig.slot, browserring::Outcome::Painted, 0);
    newRing->publish(rig.slot, browserring::Outcome::Painted, 0);
  }
  frames = rig.tick();
  REQUIRE(frames.size() == 1u);
  EXPECT_EQ(rig.pixel(frames.front()), kGreen);
  EXPECT_EQ(oldRing->requested(), oldRequested);  // never rung again after the respawn
  const auto stats = rig.telemetry();
  EXPECT_EQ(stats.generation, 2u);
  EXPECT_EQ(stats.restartCount, 2);
  std::lock_guard<std::mutex> lock(rig.mutex);
  EXPECT_EQ(rig.launches.back().generation, 2u);
}

TEST(BrowserRing, CountersSplitPaintedHeldLate) {
  Rig rig;
  REQUIRE(rig.start());
  std::string error;
  REQUIRE(!rig.adapter->addSource("https://example.com/g", kSize, kSize, 60, error).empty());
  REQUIRE(rig.awaitRingOpen(1));
  auto ring = rig.ring(1);
  REQUIRE(ring->fill(0, kRed) && ring->fill(1, kGreen) && ring->fill(2, kBlue));
  using browserring::Outcome;
  // Before steady: unanswered ticks are not Late (the host is starting).
  rig.tick();
  rig.tick();
  EXPECT_EQ(rig.telemetry().framesLate, 0);
  EXPECT_EQ(rig.telemetry().health, "starting");
  EXPECT_FALSE(rig.telemetry().steady);
  EXPECT_EQ(rig.telemetry().generation, 1u);
  // #1608: before steady a hold is not counted either (a start-up stall must not
  // pass the release gate as a hold). The paint still counts and shows.
  rig.tick();
  ring->publish(rig.slot, Outcome::Painted, 0);
  rig.tick();
  for (int i = 0; i < 2; ++i) {
    ring->publish(rig.slot, Outcome::NoChange, 0);
    rig.tick();
  }
  EXPECT_EQ(rig.telemetry().framesPainted, 1);
  EXPECT_EQ(rig.telemetry().framesHeld, 0);
  EXPECT_EQ(rig.telemetry().framesLate, 0);
  EXPECT_EQ(rig.telemetry().health, "starting");
  ring->steady();
  struct Step { bool answer; Outcome outcome; uint32_t ring; bool hostHoldsTheSlot; };
  const Step script[] = {
      {true, Outcome::Painted, 0, false},   // painted 1
      {true, Outcome::Painted, 1, false},   // painted 2
      {true, Outcome::NoChange, 1, false},  // held 1 (static page)
      {true, Outcome::NoChange, 1, false},  // held 2
      {false, Outcome::None, 0, false},     // late 1 (no answer)
      {true, Outcome::None, 0, false},      // late 2 (a lost paint)
      {true, Outcome::Painted, 2, true},    // dropped 1 (the host is writing that slot: never a hold)
      {true, Outcome::Painted, 2, false},   // painted 3
      {true, Outcome::NoChange, 2, false},  // held 3
  };
  // Each step spans two ticks: the first rings the slot the step answers (and
  // samples the previous step's second slot, which nobody answers: Late), the
  // second samples the answer.
  for (const auto& step : script) {
    rig.tick();
    if (step.hostHoldsTheSlot) ring->mutex[step.ring]->AcquireSync(browserring::kKeyedMutexKey, 1000);
    if (step.answer) ring->publish(rig.slot, step.outcome, step.ring);
    rig.tick();  // samples this step
    if (step.hostHoldsTheSlot) ring->mutex[step.ring]->ReleaseSync(browserring::kKeyedMutexKey);
  }
  const auto stats = rig.telemetry();
  // Every step adds one unanswered tick (its first tick samples a slot nobody
  // answered): 9 Late, plus the 2 the script makes. Painted includes the one
  // before steady; held does not include the two before steady.
  EXPECT_EQ(stats.framesPainted, 1 + 3);
  EXPECT_EQ(stats.framesHeld, 3);
  EXPECT_EQ(stats.framesDropped, 1);
  EXPECT_EQ(stats.framesLate, 9 + 2);
  EXPECT_EQ(stats.health, "live");
  EXPECT_TRUE(stats.steady);
}

// #1609: the host answers NoChange when nothing painted by its deadline, also when
// Chromium skipped a frame of an animating page. The core counts that tick Late
// (and framesMissed), not Held, once the page paints again; a page whose
// animation ends is Held on every tick, with no false Late.
TEST(BrowserRing, AnimatingPageMissedFrameCountsLateNotHeld) {
  Rig rig;
  REQUIRE(rig.start());
  std::string error;
  REQUIRE(!rig.adapter->addSource("https://example.com/g", kSize, kSize, 60, error).empty());
  REQUIRE(rig.awaitRingOpen(1));
  auto ring = rig.ring(1);
  REQUIRE(ring->fill(0, kRed) && ring->fill(1, kGreen) && ring->fill(2, kBlue));
  using browserring::Outcome;
  ring->steady();
  rig.tick();  // samples the slot awaitRingOpen rang, which nobody answers: Late
  const int64_t lateBefore = rig.telemetry().framesLate;
  uint32_t k = 0;
  // The host answers every slot as it is rung; the next tick samples it.
  auto answer = [&](Outcome outcome) {
    if (outcome == Outcome::Painted) k = (k + 1) % 3;
    ring->publish(rig.slot, outcome, k);
    rig.tick();
  };
  for (int i = 0; i < 30; ++i) answer(Outcome::Painted);
  // Chromium skipped one frame: NoChange. Nothing counts until the gap closes.
  answer(Outcome::NoChange);
  EXPECT_EQ(rig.telemetry().framesHeld, 0);
  EXPECT_EQ(rig.telemetry().framesLate - lateBefore, 0);
  answer(Outcome::Painted);
  auto stats = rig.telemetry();
  EXPECT_EQ(stats.framesHeld, 0);
  EXPECT_EQ(stats.framesLate - lateBefore, 1);
  EXPECT_EQ(stats.framesMissed, 1);
  // #1609's machine-wide stall: one NoChange plus one unanswered begin frame.
  for (int i = 0; i < 30; ++i) answer(Outcome::Painted);
  answer(Outcome::NoChange);
  rig.tick();  // nobody answered this slot: Late at once
  answer(Outcome::Painted);
  stats = rig.telemetry();
  EXPECT_EQ(stats.framesHeld, 0);
  EXPECT_EQ(stats.framesLate - lateBefore, 1 + 2);
  EXPECT_EQ(stats.framesMissed, 1 + 1);
  // The animation ends: the page stays still. Every tick is Held, none Late.
  for (int i = 0; i < 30; ++i) answer(Outcome::Painted);
  for (int i = 0; i < 120; ++i) answer(Outcome::NoChange);
  stats = rig.telemetry();
  EXPECT_EQ(stats.framesHeld, 120);
  EXPECT_EQ(stats.framesLate - lateBefore, 3);
  EXPECT_EQ(stats.framesMissed, 2);
  EXPECT_EQ(stats.framesPainted, 30 + 1 + 30 + 1 + 30);
  EXPECT_EQ(stats.health, "live");
}

TEST(BrowserRing, SamplesBeforeRingingSoAFastHostNeverStealsTheTick) {
  Rig rig;
  REQUIRE(rig.start());
  std::string error;
  REQUIRE(!rig.adapter->addSource("https://example.com/g", kSize, kSize, 60, error).empty());
  REQUIRE(rig.awaitRingOpen(1));
  auto ring = rig.ring(1);
  REQUIRE(ring->fill(0, kRed));
  ring->steady();
  // A host that answers the doorbell at once, faster than the core's next tick.
  std::atomic<bool> stop{false};
  std::thread host([&] {
    while (!stop.load()) {
      if (WaitForSingleObject(ring->doorbell, 20) != WAIT_OBJECT_0) continue;
      ring->publish(ring->requested(), browserring::Outcome::Painted, 0);
    }
  });
  const auto answered = [&] {
    browserring::Entry latest{};
    return browserring::readLatest(*ring->control, latest) && latest.beginSlot == rig.slot;
  };
  // The doorbell awaitRingOpen left signalled is answered first.
  REQUIRE(Rig::await(answered, 2000));
  int ticks = 0;
  for (; ticks < 60; ++ticks) {
    rig.tick();  // samples the answer to the previous doorbell, THEN rings
    REQUIRE(Rig::await(answered, 2000));  // the host answers before the next tick
  }
  stop.store(true);
  host.join();
  const auto stats = rig.telemetry();
  // The host always answered within the tick, so every sample is Fresh: had the
  // adapter rung before sampling, it would have read the NEW slot's outcome
  // and counted every tick Late.
  EXPECT_EQ(stats.framesLate, 0) << "late=" << stats.framesLate << " painted=" << stats.framesPainted;
  EXPECT_EQ(stats.framesPainted, ticks);
}

namespace {
// Adds a source, waits for its ring, paints kRed into slot 0 and shows it once.
bool startShowing(Rig& rig, std::shared_ptr<FakeRing>& ring, uint32_t colour = kRed) {
  std::string error;
  if (rig.adapter->addSource("https://example.com/g", kSize, kSize, 60, error).empty()) return false;
  if (!rig.awaitRingOpen(1)) return false;
  ring = rig.ring(1);
  if (!ring || !ring->fill(0, colour)) return false;
  ring->steady();
  rig.tick();
  ring->publish(rig.slot, browserring::Outcome::Painted, 0);
  return rig.tick().size() == 1u;
}
// One static-page tick: the host answers the doorbell with NoChange.
std::vector<VideoFrame> staticTick(Rig& rig, FakeRing& ring) {
  auto frames = rig.tick();
  ring.publish(rig.slot, browserring::Outcome::NoChange, 0);
  return frames;
}
struct MonitorRenderer {
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  std::shared_ptr<D3DVideoConsumer> consumer;
  bool start(Rig& rig) {
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> dxgiAdapter;
    if (FAILED(rig.consumerDevice.As(&dxgi)) || FAILED(dxgi->GetAdapter(&dxgiAdapter))) return false;
    if (FAILED(D3D11CreateDevice(dxgiAdapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                 nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context))) return false;
    consumer = D3DVideoConsumers::add(device.Get(), true);
    return consumer != nullptr;
  }
  // The first pixel of `frame`'s monitor copy as this renderer sees it (0 if none).
  uint32_t pixel(const VideoFrame& frame) {
    auto image = std::dynamic_pointer_cast<const D3DVideoImage>(frame.monitorGpuPixels);
    const auto* view = image && image->monitorPrivate ? image->view(consumer->id) : nullptr;
    if (!view) return 0;
    D3D11_TEXTURE2D_DESC desc{};
    view->texture->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0; desc.MiscFlags = 0; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) return 0;
    context->CopyResource(staging.Get(), view->texture.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return 0;
    const uint32_t value = *static_cast<const uint32_t*>(mapped.pData);
    context->Unmap(staging.Get(), 0);
    return value;
  }
};
HANDLE firstProcess(Rig& rig) {
  std::lock_guard<std::mutex> lock(rig.mutex);
  return rig.processes.front();
}
}  // namespace

// #1609 follow-up (rig run C): the hold after host death starts when the picture
// last moved. A host that lost its GPU process answers NoChange for about 0.5 s
// (until its paint-liveness probe fails) before it exits 9; those holds must not
// extend the 2 s hold of an animating page, or the slate comes 2.5 s after the
// picture froze.
TEST(BrowserRing, DeathHoldStartsAtTheLastFreshFrameOfAMovingPage) {
  Rig rig;
  REQUIRE(rig.start());
  std::shared_ptr<FakeRing> ring;
  REQUIRE(startShowing(rig, ring));
  for (int i = 0; i < 30; ++i) {  // animating
    rig.tick();
    ring->publish(rig.slot, browserring::Outcome::Painted, 0);
  }
  rig.tick();  // samples the last Painted: the picture is now frozen
  const int64_t frozenAt = rig.now.load();
  // The dying host answers NoChange for 0.5 s, then exits 9.
  while (rig.now.load() - frozenAt < 500) {
    ring->publish(rig.slot, browserring::Outcome::NoChange, 0);
    EXPECT_EQ(rig.tick().size(), 1u);
  }
  TerminateProcess(firstProcess(rig), corevideo::modules::kBrowserHostExitGpuLost);
  REQUIRE(Rig::await([&] { return !rig.telemetry().running; }, 3000));
  rig.now = frozenAt + 1900;
  EXPECT_EQ(rig.tick().size(), 1u);  // still the held picture, 1.9 s after it froze
  rig.now = frozenAt + 2100;
  EXPECT_TRUE(rig.tick().empty());   // the slate 2 s after the picture froze (was 2.5 s)
}

// A static page's Held ticks do prove its picture: its host dying still holds the
// last picture 2 s from the death, as before.
TEST(BrowserRing, DeathHoldOfAStaticPageStartsAtItsLastHeldTick) {
  Rig rig;
  REQUIRE(rig.start());
  std::shared_ptr<FakeRing> ring;
  REQUIRE(startShowing(rig, ring));
  rig.tick();
  const int64_t paintedAt = rig.now.load();
  while (rig.now.load() - paintedAt < 3000) staticTick(rig, *ring);  // a page that stopped 3 s ago
  rig.tick();  // samples the last NoChange
  const int64_t lastHeld = rig.now.load();
  TerminateProcess(firstProcess(rig), corevideo::modules::kBrowserHostExitGpuLost);
  REQUIRE(Rig::await([&] { return !rig.telemetry().running; }, 3000));
  rig.now = lastHeld + 1900;
  EXPECT_EQ(rig.tick().size(), 1u);
  rig.now = lastHeld + 2100;
  EXPECT_TRUE(rig.tick().empty());
}

// Review 2: liveness is judged on ticks that sample. A render loop that pauses
// for longer than 2 s after ringing a doorbell is not the host's fault.
TEST(BrowserRing, PausedRenderLoopNeverKillsTheHost) {
  Rig rig;
  REQUIRE(rig.start());
  std::shared_ptr<FakeRing> ring;
  REQUIRE(startShowing(rig, ring));
  rig.tick();  // rings a doorbell, then the render loop stops
  rig.now += 3000;
  std::this_thread::sleep_for(std::chrono::milliseconds(700));  // several supervisor passes
  EXPECT_TRUE(rig.telemetry().running);
  EXPECT_NE(rig.telemetry().health, "failed");
  EXPECT_EQ(rig.launchCount(), 1u);
  // The host answered meanwhile; the loop resumes and samples it.
  ring->publish(rig.slot, browserring::Outcome::NoChange, 0);
  EXPECT_EQ(rig.tick().size(), 1u);
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  EXPECT_TRUE(rig.telemetry().running);
  EXPECT_EQ(rig.telemetry().health, "live");
}

// Review 6: an alive host that never answers is restarted after the
// first-paint deadline (judged on sampling ticks).
TEST(BrowserRing, AliveButNeverPaintingHostIsRestarted) {
  Rig rig;
  REQUIRE(rig.start());
  std::string error;
  REQUIRE(!rig.adapter->addSource("https://example.com/g", kSize, kSize, 60, error).empty());
  REQUIRE(rig.awaitRingOpen(1));
  for (int i = 0; i < 200; ++i) {  // 200 ticks, ~23 s: under the 30 s deadline
    rig.tick();
    rig.now += 100;
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  EXPECT_TRUE(rig.telemetry().running);
  for (int i = 0; i < 100; ++i) {  // past 30 s
    rig.tick();
    rig.now += 100;
  }
  REQUIRE(Rig::await([&] { return rig.telemetry().health == "failed"; }, 3000));
  EXPECT_EQ(rig.telemetry().lastError, "browser host never painted");
  EXPECT_FALSE(rig.telemetry().gaveUp);
}

// Review 5: a fresh frame the core cannot place is Dropped, never Held.
TEST(BrowserRing, NoFreeCopyTargetCountsDroppedNotHeld) {
  Rig rig;
  REQUIRE(rig.start());
  std::string error;
  REQUIRE(!rig.adapter->addSource("https://example.com/g", kSize, kSize, 60, error).empty());
  REQUIRE(rig.awaitRingOpen(1));
  auto ring = rig.ring(1);
  REQUIRE(ring->fill(0, kRed) && ring->fill(1, kGreen) && ring->fill(2, kBlue));
  ring->steady();
  std::vector<VideoFrame> keep;  // e.g. admission and read leases holding every copy
  const auto freshStep = [&](uint32_t k) {
    rig.tick();
    ring->publish(rig.slot, browserring::Outcome::Painted, k);
    auto frames = rig.tick();
    keep.insert(keep.end(), frames.begin(), frames.end());
  };
  for (uint32_t i = 0; i < 6; ++i) freshStep(i % 3);
  auto stats = rig.telemetry();
  EXPECT_EQ(stats.framesPainted, 6);
  freshStep(0);  // all 6 copy targets are held
  stats = rig.telemetry();
  EXPECT_EQ(stats.framesPainted, 6);
  EXPECT_EQ(stats.framesDropped, 1);
  EXPECT_EQ(stats.framesHeld, 0);
  keep.clear();
  freshStep(1);
  EXPECT_EQ(rig.telemetry().framesPainted, 7);
}

// Review 3: a monitor (Preview/multiview renderer) that registers after the page
// went static still gets the picture: the supervisor builds the pool, the render
// thread swaps it in and re-copies the shown picture on a Held tick.
TEST(BrowserRing, StaticPageReachesALateRegisteredMonitor) {
  Rig rig;
  REQUIRE(rig.start());
  std::shared_ptr<FakeRing> ring;
  REQUIRE(startShowing(rig, ring, kGreen));
  for (int i = 0; i < 5; ++i) staticTick(rig, *ring);
  ComPtr<IDXGIDevice> dxgi;
  ComPtr<IDXGIAdapter> dxgiAdapter;
  REQUIRE(SUCCEEDED(rig.consumerDevice.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&dxgiAdapter)));
  ComPtr<ID3D11Device> monitorDevice;
  ComPtr<ID3D11DeviceContext> monitorContext;
  REQUIRE(SUCCEEDED(D3D11CreateDevice(dxgiAdapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &monitorDevice,
                                      nullptr, &monitorContext)));
  auto monitor = D3DVideoConsumers::add(monitorDevice.Get(), true);
  REQUIRE(monitor != nullptr);
  VideoFrame shown;
  REQUIRE(Rig::await([&] {
    auto frames = staticTick(rig, *ring);
    if (frames.size() != 1 || !frames[0].monitorGpuPixels) return false;
    shown = frames[0];
    return true;
  }, 5000));
  EXPECT_EQ(rig.telemetry().framesPainted, 1);  // the page never painted again
  auto image = std::dynamic_pointer_cast<const D3DVideoImage>(shown.monitorGpuPixels);
  REQUIRE(image && image->monitorPrivate);
  const auto* view = image->view(monitor->id);
  REQUIRE(view != nullptr);
  D3D11_TEXTURE2D_DESC desc{};
  view->texture->GetDesc(&desc);
  desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0; desc.MiscFlags = 0; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtr<ID3D11Texture2D> staging;
  REQUIRE(SUCCEEDED(monitorDevice->CreateTexture2D(&desc, nullptr, &staging)));
  monitorContext->CopyResource(staging.Get(), view->texture.Get());
  D3D11_MAPPED_SUBRESOURCE mapped{};
  REQUIRE(SUCCEEDED(monitorContext->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
  EXPECT_EQ(*static_cast<const uint32_t*>(mapped.pData), kGreen);
  monitorContext->Unmap(staging.Get(), 0);
}

// Re-review 2: the monitor renderer goes away, the consumer set changes with
// no monitor at all (a null pool is swapped in), then a new monitor renderer
// starts: the static page must reach it (the retired pool must drain).
TEST(BrowserRing, StaticPageReachesAMonitorRendererThatComesBack) {
  Rig rig;
  REQUIRE(rig.start());
  std::shared_ptr<FakeRing> ring;
  REQUIRE(startShowing(rig, ring, kBlue));
  const auto awaitMonitorPixel = [&](MonitorRenderer& monitor) {
    uint32_t seen = 0;
    const bool ok = Rig::await([&] {
      auto frames = staticTick(rig, *ring);
      seen = frames.size() == 1 ? monitor.pixel(frames[0]) : 0;
      return seen == kBlue;
    }, 5000);
    return ok;
  };
  {
    MonitorRenderer first;
    REQUIRE(first.start(rig));
    REQUIRE(awaitMonitorPixel(first));
  }  // the first monitor renderer is gone
  // A non-monitor consumer changes the set while no monitor exists.
  auto other = D3DVideoConsumers::add(rig.consumerDevice.Get(), false);
  REQUIRE(other != nullptr);
  REQUIRE(Rig::await([&] {
    auto frames = staticTick(rig, *ring);
    return frames.size() == 1 && !frames[0].monitorGpuPixels;  // the null pool is in
  }, 5000));
  MonitorRenderer second;
  REQUIRE(second.start(rig));
  EXPECT_TRUE(awaitMonitorPixel(second)) << "the new monitor renderer never got the static page";
  EXPECT_EQ(rig.telemetry().framesPainted, 1);
}

// Review 4: WAIT_ABANDONED reopens the ring once; a second abandon in the same
// generation restarts the host under a new generation.
TEST(BrowserRing, SecondAbandonRestartsUnderANewGeneration) {
  Rig rig;
  REQUIRE(rig.start());
  std::shared_ptr<FakeRing> ring;
  REQUIRE(startShowing(rig, ring));
  REQUIRE(ring->fill(1, kBlue));
  {
    // A writer that ends holding slot 1's key (its device goes away mid-write).
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> dxgiAdapter;
    REQUIRE(SUCCEEDED(rig.consumerDevice.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&dxgiAdapter)));
    ComPtr<ID3D11Device> thief;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(dxgiAdapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &thief,
                                        nullptr, nullptr)));
    ComPtr<ID3D11Device1> thief1;
    REQUIRE(SUCCEEDED(thief.As(&thief1)));
    ComPtr<ID3D11Texture2D> stolen;
    const auto name = widen(browserring::textureName(GetCurrentProcessId(), 1, 1, 1));
    REQUIRE(SUCCEEDED(thief1->OpenSharedResourceByName(name.c_str(),
                                                       DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                                                       IID_PPV_ARGS(&stolen))));
    ComPtr<IDXGIKeyedMutex> key;
    REQUIRE(SUCCEEDED(stolen.As(&key)));
    REQUIRE(key->AcquireSync(browserring::kKeyedMutexKey, 1000) == S_OK);
  }  // released while held: the key is abandoned
  const uint64_t before = ring->requested();
  rig.tick();
  ring->publish(rig.slot, browserring::Outcome::Painted, 1);
  rig.tick();  // abandoned -> dropped, reopen requested
  EXPECT_EQ(rig.telemetry().framesDropped, 1);
  // The reopen: doorbells reach the same generation's ring again.
  REQUIRE(Rig::await([&] {
    rig.adapter->beginFrame(++rig.slot, 0);
    return ring->requested() == rig.slot;
  }, 3000));
  EXPECT_GT(ring->requested(), before);
  EXPECT_TRUE(rig.telemetry().running);
  EXPECT_EQ(rig.launchCount(), 1u);
  {
    // Re-review 5: the reopened reader starts from the picture shown before,
    // so an ISO that starts now still gets the static page.
    using corevideo::modules::SourceVideoConsumer;
    using corevideo::modules::SourceVideoRepresentation;
    rig.adapter->setVideoConsumerDemand(
        {{"capture:browser:1", SourceVideoConsumer::Iso, "recording", SourceVideoRepresentation::Cpu}});
    VideoFrame cpu;
    const bool got = Rig::await([&] {
      staticTick(rig, *ring);
      for (auto& frame : rig.adapter->takeCpuVideoFrames()) { cpu = frame; return true; }
      return false;
    }, 5000);
    EXPECT_TRUE(got);
    if (got && cpu.pixels && cpu.pixels->size() >= 4) {
      EXPECT_EQ(*reinterpret_cast<const uint32_t*>(cpu.pixels->data()), kRed);
      EXPECT_EQ(cpu.frameId, 1);
    }
    rig.adapter->setVideoConsumerDemand({});
  }
  // Abandoned again (the key stays abandoned): restart, never reopen forever.
  ring->publish(rig.slot, browserring::Outcome::Painted, 1);
  rig.tick();
  REQUIRE(Rig::await([&] { return rig.telemetry().health == "failed"; }, 3000));
  EXPECT_EQ(rig.telemetry().lastError, "browser ring texture abandoned again");
  EXPECT_FALSE(rig.telemetry().gaveUp);
  rig.now += 5001;
  REQUIRE(Rig::await([&] { return rig.launchCount() == 2; }, 3000));
  EXPECT_TRUE(rig.awaitRingOpen(2));
}

// Exit 7 (adapter mismatch) is permanent: the loud error, no restart.
TEST(BrowserRing, ExitSevenGivesUpWithTheAdapterMismatchError) {
  Rig rig;
  REQUIRE(rig.start());
  std::shared_ptr<FakeRing> ring;
  REQUIRE(startShowing(rig, ring));
  TerminateProcess(firstProcess(rig), 7);
  REQUIRE(Rig::await([&] { return rig.telemetry().health == "failed"; }, 3000));
  EXPECT_EQ(rig.telemetry().lastError, "browser texture adapter mismatch");
  EXPECT_TRUE(rig.telemetry().gaveUp);
  rig.now += 120000;
  std::this_thread::sleep_for(std::chrono::milliseconds(600));
  EXPECT_EQ(rig.launchCount(), 1u);
}

// #1607: exit 9 (CEF stopped painting: a lost Chromium GPU process) is a
// normal host failure: the last frame holds 2 s, then the slate; health failed
// with the GPU named in lastError; a restart after the normal backoff (not at
// once like exit 8, not never like exit 7) under a new generation.
TEST(BrowserRing, ExitNineRestartsWithBackoffAndNamesTheGpu) {
  Rig rig;
  REQUIRE(rig.start());
  std::shared_ptr<FakeRing> ring;
  REQUIRE(startShowing(rig, ring));
  TerminateProcess(firstProcess(rig), corevideo::modules::kBrowserHostExitGpuLost);
  REQUIRE(Rig::await([&] { return rig.telemetry().health == "failed"; }, 3000));
  const auto stats = rig.telemetry();
  EXPECT_NE(stats.lastError.find("GPU process"), std::string::npos) << stats.lastError;
  EXPECT_FALSE(stats.gaveUp);
  EXPECT_FALSE(stats.running);
  EXPECT_EQ(stats.consecutiveFailures, 1);
  // The last picture holds for 2 s from the last frame, then the slate.
  const auto held = rig.tick();
  REQUIRE(held.size() == 1u);
  EXPECT_EQ(rig.pixel(held.front()), kRed);
  rig.now += 2100;
  EXPECT_TRUE(rig.tick().empty());
  // Backoff, not an immediate restart: nothing before the 5 s window opens...
  std::this_thread::sleep_for(std::chrono::milliseconds(600));
  EXPECT_EQ(rig.launchCount(), 1u);
  // ...then a new host under generation 2.
  rig.now += 5001;
  REQUIRE(Rig::await([&] { return rig.launchCount() == 2; }, 3000));
  EXPECT_TRUE(rig.awaitRingOpen(2));
  EXPECT_NE(rig.telemetry().health, "live");  // starting until it paints and settles
}

// #1614 review: a GPU that keeps getting lost. Each new host paints (and goes
// steady) and then exits 9 again within seconds. Painting must not reset the
// failure streak (only 60 s of steady frames does), so the fifth exit gives up
// loudly instead of restarting about every 15 s forever.
TEST(BrowserRing, RepeatedGpuLossGivesUpAfterFive) {
  Rig rig;
  REQUIRE(rig.start());
  std::string error;
  REQUIRE(!rig.adapter->addSource("https://example.com/g", kSize, kSize, 60, error).empty());
  for (uint64_t generation = 1; generation <= 5; ++generation) {
    REQUIRE(Rig::await([&] { return rig.launchCount() == generation; }, 3000));
    REQUIRE(rig.awaitRingOpen(generation));
    auto ring = rig.ring(generation);
    REQUIRE(ring && ring->fill(0, kRed));
    ring->steady();
    for (int i = 0; i < 120; ++i) {  // 2 s of paints on the injected clock
      rig.tick();
      ring->publish(rig.slot, browserring::Outcome::Painted, 0);
    }
    REQUIRE(rig.tick().size() == 1u);
    EXPECT_EQ(rig.telemetry().health, "live") << "generation " << generation;
    HANDLE process = nullptr;
    {
      std::lock_guard<std::mutex> lock(rig.mutex);
      process = rig.processes[generation - 1];
    }
    TerminateProcess(process, corevideo::modules::kBrowserHostExitGpuLost);
    REQUIRE(Rig::await([&] { return rig.telemetry().health == "failed"; }, 3000));
    EXPECT_EQ(rig.telemetry().consecutiveFailures, static_cast<int>(generation));
    if (generation < 5) {
      EXPECT_FALSE(rig.telemetry().gaveUp) << "generation " << generation;
      rig.now += BrowserHostRestartPolicy::backoffDelayMs(static_cast<int>(generation)) + 1;
    }
  }
  const auto stats = rig.telemetry();
  EXPECT_TRUE(stats.gaveUp);
  EXPECT_EQ(stats.health, "failed");
  EXPECT_NE(stats.lastError.find("GPU process"), std::string::npos) << stats.lastError;
  rig.now += 600'000;
  std::this_thread::sleep_for(std::chrono::milliseconds(600));
  EXPECT_EQ(rig.launchCount(), 5u);
}

// A host whose ring textures never appear: open retries for 2 s, then ONE
// adapter diagnosis (never per retry), the open error, and a backoff restart.
TEST(BrowserRing, OpenWindowExpiresWithASingleDiagnosis) {
  Rig rig;
  REQUIRE(rig.start());
  rig.createTextures = false;
  const auto diagnosesBefore = corevideo::modules::ImportedBgraTexture::diagnosisCount();
  std::string error;
  REQUIRE(!rig.adapter->addSource("https://example.com/g", kSize, kSize, 60, error).empty());
  REQUIRE(Rig::await([&] { return rig.launchCount() == 1; }, 3000));
  std::this_thread::sleep_for(std::chrono::milliseconds(400));  // ~20 retries inside the window
  EXPECT_EQ(corevideo::modules::ImportedBgraTexture::diagnosisCount(), diagnosesBefore);
  EXPECT_TRUE(rig.telemetry().running);
  rig.now += 2001;
  REQUIRE(Rig::await([&] { return rig.telemetry().health == "failed"; }, 3000));
  const auto stats = rig.telemetry();
  EXPECT_EQ(stats.lastError.rfind("browser texture open failed", 0), 0u) << stats.lastError;
  EXPECT_FALSE(stats.running);
  EXPECT_FALSE(stats.gaveUp);
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  EXPECT_EQ(corevideo::modules::ImportedBgraTexture::diagnosisCount(), diagnosesBefore + 1);
}

// #1600: an ISO of a browser source gets CPU frames, converted off the render
// thread: the shown picture of a static page when the demand starts, then each
// fresh frame, with the GPU frame's identity (source id, epoch, frame id).
TEST(BrowserRing, IsoDemandGetsCpuFramesForShownAndFreshPictures) {
  Rig rig;
  REQUIRE(rig.start());
  std::shared_ptr<FakeRing> ring;
  REQUIRE(startShowing(rig, ring, kRed));
  EXPECT_TRUE(rig.adapter->takeCpuVideoFrames().empty());  // no demand, no CPU copy
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  EXPECT_FALSE(rig.telemetry().isoReady);  // no ISO, no second device or workers
  using corevideo::modules::SourceVideoConsumer;
  using corevideo::modules::SourceVideoRepresentation;
  rig.adapter->setVideoConsumerDemand(
      {{"capture:browser:1", SourceVideoConsumer::Iso, "recording", SourceVideoRepresentation::Cpu}});
  const auto awaitCpu = [&](VideoFrame& out) {
    return Rig::await([&] {
      staticTick(rig, *ring);
      for (auto& frame : rig.adapter->takeCpuVideoFrames()) {
        out = frame;
        return true;
      }
      return false;
    }, 5000);
  };
  const auto firstPixel = [](const VideoFrame& frame) {
    return frame.pixels && frame.pixels->size() >= 4 ? *reinterpret_cast<const uint32_t*>(frame.pixels->data()) : 0u;
  };
  VideoFrame cpu;
  REQUIRE(awaitCpu(cpu));  // the static page's shown picture
  EXPECT_TRUE(rig.telemetry().isoReady);
  EXPECT_TRUE(rig.telemetry().isoError.empty());
  EXPECT_EQ(cpu.participantId, "capture:browser:1");
  EXPECT_EQ(cpu.frameId, 1);
  EXPECT_EQ(cpu.sourceEpoch, 1u);
  EXPECT_EQ(cpu.pixelWidth, kSize);
  EXPECT_EQ(firstPixel(cpu), kRed);
  REQUIRE(ring->fill(1, kGreen));
  rig.tick();
  ring->publish(rig.slot, browserring::Outcome::Painted, 1);
  REQUIRE(awaitCpu(cpu));  // the fresh frame
  EXPECT_EQ(cpu.frameId, 2);
  EXPECT_EQ(firstPixel(cpu), kGreen);
  // Demand off: no more CPU copies.
  rig.adapter->setVideoConsumerDemand({});
  REQUIRE(ring->fill(2, kBlue));
  rig.tick();
  ring->publish(rig.slot, browserring::Outcome::Painted, 2);
  for (int i = 0; i < 10; ++i) staticTick(rig, *ring);
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  for (int i = 0; i < 3; ++i) staticTick(rig, *ring);
  EXPECT_TRUE(rig.adapter->takeCpuVideoFrames().empty());
}


// #1609 ruling 2026-12-26 (option b): before the host is steady, a repeat that
// reaches Program is counted. Program shows a new host from its first paint, and
// every host start has one start-up stall about 4 s in (#1608).
namespace presteady {
using corevideo::modules::SourceVideoConsumer;
using corevideo::modules::SourceVideoRepresentation;
void onProgram(Rig& rig, bool on) {
  if (on) {
    rig.adapter->setVideoConsumerDemand(
        {{"capture:browser:1", SourceVideoConsumer::Program, "program", SourceVideoRepresentation::Gpu}});
  } else {
    rig.adapter->setVideoConsumerDemand({});
  }
}
// The host answers each rung slot; the next tick samples it. 30 paints, one
// frame Chromium skipped (NoChange), 30 paints.
void animateWithOneSkip(Rig& rig, FakeRing& ring) {
  uint32_t k = 0;
  auto answer = [&](browserring::Outcome outcome) {
    if (outcome == browserring::Outcome::Painted) k = (k + 1) % 3;
    ring.publish(rig.slot, outcome, k);
    rig.tick();
  };
  for (int i = 0; i < 30; ++i) answer(browserring::Outcome::Painted);
  answer(browserring::Outcome::NoChange);
  for (int i = 0; i < 30; ++i) answer(browserring::Outcome::Painted);
}
}  // namespace presteady

// A restarted host (generation 2) misses a frame during its start-up settle while
// the source is on Program: counted Late and Missed, not hidden by #1608.
TEST(BrowserRing, RestartedHostPreSteadyMissOnProgramCountsLate) {
  Rig rig;
  REQUIRE(rig.start());
  std::shared_ptr<FakeRing> ring;
  REQUIRE(startShowing(rig, ring));
  presteady::onProgram(rig, true);
  TerminateProcess(firstProcess(rig), 1);  // the host dies: a restart
  REQUIRE(Rig::await([&] { return rig.telemetry().health == "failed"; }, 3000));
  rig.now += 5001;
  REQUIRE(Rig::await([&] { return rig.launchCount() == 2; }, 3000));
  REQUIRE(rig.awaitRingOpen(2));
  auto ring2 = rig.ring(2);
  REQUIRE(ring2->fill(0, kRed) && ring2->fill(1, kGreen) && ring2->fill(2, kBlue));
  rig.tick();
  const auto before = rig.telemetry();
  EXPECT_FALSE(before.steady);  // generation 2 has not settled
  presteady::animateWithOneSkip(rig, *ring2);
  const auto after = rig.telemetry();
  EXPECT_FALSE(after.steady);
  EXPECT_EQ(after.framesLate - before.framesLate, 1);
  EXPECT_EQ(after.framesMissed - before.framesMissed, 1);
  EXPECT_EQ(after.framesHeld - before.framesHeld, 0);
}

// The same on a FIRST start that is already on Program (a scene that routes the
// source when it is added): counted the same way.
TEST(BrowserRing, FirstStartOnProgramPreSteadyMissCountsLate) {
  Rig rig;
  REQUIRE(rig.start());
  std::string error;
  REQUIRE(!rig.adapter->addSource("https://example.com/g", kSize, kSize, 60, error).empty());
  presteady::onProgram(rig, true);
  REQUIRE(rig.awaitRingOpen(1));
  auto ring = rig.ring(1);
  REQUIRE(ring->fill(0, kRed) && ring->fill(1, kGreen) && ring->fill(2, kBlue));
  rig.tick();
  presteady::animateWithOneSkip(rig, *ring);
  const auto stats = rig.telemetry();
  EXPECT_FALSE(stats.steady);
  EXPECT_EQ(stats.framesMissed, 1);
  // Exactly the missed frame: the slot the first tick sampled (rung by awaitRingOpen,
  // never answered) is before the first picture, the slate, and is not counted.
  EXPECT_EQ(stats.framesLate, 1);
  EXPECT_EQ(stats.framesHeld, 0);
}

// Not on Program: #1608 holds. Nothing is counted before steady.
TEST(BrowserRing, PreSteadyMissOffProgramIsNotCounted) {
  Rig rig;
  REQUIRE(rig.start());
  std::string error;
  REQUIRE(!rig.adapter->addSource("https://example.com/g", kSize, kSize, 60, error).empty());
  presteady::onProgram(rig, false);
  REQUIRE(rig.awaitRingOpen(1));
  auto ring = rig.ring(1);
  REQUIRE(ring->fill(0, kRed) && ring->fill(1, kGreen) && ring->fill(2, kBlue));
  rig.tick();
  presteady::animateWithOneSkip(rig, *ring);
  const auto stats = rig.telemetry();
  EXPECT_FALSE(stats.steady);
  EXPECT_EQ(stats.framesLate, 0);
  EXPECT_EQ(stats.framesMissed, 0);
  EXPECT_EQ(stats.framesHeld, 0);
  EXPECT_EQ(stats.framesPainted, 60);
}

// (b) The slate before the generation's first picture is never counted: the host
// has not answered yet (Late outcomes), the source is on Program, nothing counts.
TEST(BrowserRing, PreSteadySlateBeforeTheFirstPictureIsNotCounted) {
  Rig rig;
  REQUIRE(rig.start());
  std::string error;
  REQUIRE(!rig.adapter->addSource("https://example.com/g", kSize, kSize, 60, error).empty());
  presteady::onProgram(rig, true);
  REQUIRE(rig.awaitRingOpen(1));
  for (int i = 0; i < 30; ++i) rig.tick();  // no answer at all: the slate shows
  const auto stats = rig.telemetry();
  EXPECT_EQ(stats.framesLate, 0);
  EXPECT_EQ(stats.framesHeld, 0);
  EXPECT_EQ(stats.framesMissed, 0);
  EXPECT_EQ(stats.framesPainted, 0);
}

// (c) The source leaves Program in the middle of a gap: the pending hold is
// counted once (Held: nothing says the page resumed), then nothing more counts.
TEST(BrowserRing, PreSteadyOffProgramMidGapFlushesOnce) {
  Rig rig;
  REQUIRE(rig.start());
  std::string error;
  REQUIRE(!rig.adapter->addSource("https://example.com/g", kSize, kSize, 60, error).empty());
  presteady::onProgram(rig, true);
  REQUIRE(rig.awaitRingOpen(1));
  auto ring = rig.ring(1);
  REQUIRE(ring->fill(0, kRed) && ring->fill(1, kGreen) && ring->fill(2, kBlue));
  rig.tick();
  uint32_t k = 0;
  for (int i = 0; i < 30; ++i) {
    k = (k + 1) % 3;
    ring->publish(rig.slot, browserring::Outcome::Painted, k);
    rig.tick();
  }
  ring->publish(rig.slot, browserring::Outcome::NoChange, k);
  rig.tick();  // a gap opens on an animating page: pending, uncounted
  EXPECT_EQ(rig.telemetry().framesHeld + rig.telemetry().framesLate, 0);
  presteady::onProgram(rig, false);
  for (int i = 0; i < 20; ++i) {
    ring->publish(rig.slot, browserring::Outcome::NoChange, k);
    rig.tick();
  }
  ring->publish(rig.slot, browserring::Outcome::Painted, (k + 1) % 3);
  rig.tick();
  const auto stats = rig.telemetry();
  EXPECT_EQ(stats.framesHeld, 1);    // the pending hold, flushed once when the source left Program
  EXPECT_EQ(stats.framesLate, 0);    // never resolved as a miss after it left Program
  EXPECT_EQ(stats.framesMissed, 0);
}

// (d) WAIT_ABANDONED: the ring is reopened under the SAME generation (same host,
// same picture), so shownThisGeneration stays set and pre-steady counting goes on;
// only a new generation (a respawn) starts from "nothing shown".
TEST(BrowserRing, PreSteadyCountingSurvivesAnAbandonReopenOfTheSameGeneration) {
  Rig rig;
  REQUIRE(rig.start());
  std::string error;
  REQUIRE(!rig.adapter->addSource("https://example.com/g", kSize, kSize, 60, error).empty());
  presteady::onProgram(rig, true);
  REQUIRE(rig.awaitRingOpen(1));
  auto ring = rig.ring(1);
  REQUIRE(ring->fill(0, kRed) && ring->fill(1, kBlue) && ring->fill(2, kGreen));
  rig.tick();
  ring->publish(rig.slot, browserring::Outcome::Painted, 0);
  rig.tick();  // the first picture of generation 1
  {
    // A writer that ends holding slot 1's key: the key is abandoned.
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> dxgiAdapter;
    REQUIRE(SUCCEEDED(rig.consumerDevice.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&dxgiAdapter)));
    ComPtr<ID3D11Device> thief;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(dxgiAdapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &thief,
                                        nullptr, nullptr)));
    ComPtr<ID3D11Device1> thief1;
    REQUIRE(SUCCEEDED(thief.As(&thief1)));
    ComPtr<ID3D11Texture2D> stolen;
    const auto name = widen(browserring::textureName(GetCurrentProcessId(), 1, 1, 1));
    REQUIRE(SUCCEEDED(thief1->OpenSharedResourceByName(name.c_str(),
                                                       DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                                                       IID_PPV_ARGS(&stolen))));
    ComPtr<IDXGIKeyedMutex> key;
    REQUIRE(SUCCEEDED(stolen.As(&key)));
    REQUIRE(key->AcquireSync(browserring::kKeyedMutexKey, 1000) == S_OK);
  }
  ring->publish(rig.slot, browserring::Outcome::Painted, 1);
  rig.tick();  // abandoned -> dropped, reopen requested
  REQUIRE(Rig::await([&] {
    rig.adapter->beginFrame(++rig.slot, 0);
    return ring->requested() == rig.slot;
  }, 3000));
  EXPECT_EQ(rig.launchCount(), 1u);
  EXPECT_EQ(rig.telemetry().generation, 1u);
  const auto before = rig.telemetry();
  // Slots 0 and 2 only (slot 1's key stays abandoned): 30 paints, one skipped frame, 30 paints.
  uint32_t k = 0;
  auto answer = [&](browserring::Outcome outcome) {
    if (outcome == browserring::Outcome::Painted) k = k == 0 ? 2 : 0;
    ring->publish(rig.slot, outcome, k);
    rig.tick();
  };
  for (int i = 0; i < 30; ++i) answer(browserring::Outcome::Painted);
  answer(browserring::Outcome::NoChange);
  for (int i = 0; i < 30; ++i) answer(browserring::Outcome::Painted);
  const auto after = rig.telemetry();
  EXPECT_FALSE(after.steady);
  EXPECT_EQ(after.framesMissed - before.framesMissed, 1);
  EXPECT_EQ(after.framesLate - before.framesLate, 1);
}


// OGraf lane 2 Task 5: an OGraf target is one more host kind on the same ring.
TEST(BrowserRing, OgrafTargetIsNotEnumeratedAndKeysItsFrames) {
  Rig rig;
  REQUIRE(rig.start());
  std::string error;
  const auto id = rig.adapter->addOgrafTarget("program-1", kSize, kSize, "C:\cvp-test-ograf-cache", error);
  REQUIRE(id == "ograf:program-1");
  EXPECT_TRUE(rig.adapter->enumerate().empty());
  REQUIRE(rig.awaitRingOpen(1));
  auto ring = rig.ring(1);
  REQUIRE(ring->fill(1, kBlue));
  ring->publish(rig.slot, browserring::Outcome::Painted, 1);
  const auto frames = rig.adapter->pollVideoFrames(1234, rig.slot + 1);
  ASSERT_EQ(frames.size(), 1u);
  if (frames.size() == 1u) EXPECT_EQ(frames.front().participantId, "ograf:program-1");
  const auto stats = rig.telemetry();
  EXPECT_EQ(stats.kind, "ograf-target");
  EXPECT_EQ(stats.id, "ograf:program-1");
  EXPECT_TRUE(rig.adapter->removeOgrafTarget("program-1"));
  EXPECT_FALSE(rig.adapter->removeOgrafTarget("program-1"));
}

TEST(BrowserRing, OgrafTargetLaunchCarriesHarnessArguments) {
  Rig rig;
  REQUIRE(rig.start());
  std::string error;
  REQUIRE(!rig.adapter->addOgrafTarget("program-1", kSize, kSize, "C:\cvp-test-ograf-cache", error).empty());
  REQUIRE(Rig::await([&] { return rig.launchCount() == 1; }));
  BrowserHostLaunch launch;
  {
    std::lock_guard<std::mutex> lock(rig.mutex);
    launch = rig.launches.front();
  }
  const auto args = corevideo::modules::browserHostArguments(launch);
  const auto valueOf = [&](const std::string& flag) {
    for (size_t i = 0; i + 1 < args.size(); ++i)
      if (args[i] == flag) return args[i + 1];
    return std::string("<missing>");
  };
  EXPECT_TRUE(std::find(args.begin(), args.end(), "--ograf-harness") != args.end());
  EXPECT_TRUE(std::find(args.begin(), args.end(), "--url") == args.end());
  EXPECT_EQ(valueOf("--profile-key"), "ograf-program-1");
  EXPECT_EQ(valueOf("--ograf-cache"), "C:\cvp-test-ograf-cache");
  EXPECT_EQ(valueOf("--control-pipe"),
            corevideo::ograf::ografPipeName(launch.corePid, launch.ordinal, launch.generation));
  EXPECT_EQ(valueOf("--generation"), std::to_string(launch.generation));
  // A browser source keeps --url and no harness arguments.
  BrowserHostLaunch page;
  page.url = "https://example.com/";
  page.width = page.height = 64;
  const auto pageArgs = corevideo::modules::browserHostArguments(page);
  EXPECT_EQ(pageArgs[0], "--url");
  EXPECT_TRUE(std::find(pageArgs.begin(), pageArgs.end(), "--ograf-harness") == pageArgs.end());
}

#endif  // Windows D3D11
