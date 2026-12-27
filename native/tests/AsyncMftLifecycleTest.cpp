// Hardware lifecycle churn for asynchronous Media Foundation encoder MFTs
// (rehearsal crash 2026-12-20, same signature as #570): an NVIDIA H.264 MFT's
// queued RTWorkQ item entered a critical section the MFT had already freed,
// minutes into a remote-video disable / re-enable cycle. These tests churn the
// three code paths that create and destroy hardware MFTs in this core - the
// capacity probe, the GPU encoder, and the multiview hub's restart - with real
// frames in flight. A regression is a process crash (or a hang), so each test
// also asserts that the encoder and probe report what they did.
//
// Self-skips (MISSING_EVIDENCE line) where no hardware H.264 encoder exists, so
// CI runners without a GPU stay green. COREVIDEO_MFT_CHURN_CYCLES scales the
// loops for a local soak (the repro used 200).
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_D3D11
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "modules/AsyncMftLifecycle.h"
#include "modules/EncoderCapacityProbe.h"
#include "modules/GpuVideoEncoder.h"
#include "modules/MediaFoundationGpuVideoEncoder.h"
#include "modules/MultiviewEncodeHub.h"
#include "modules/MultiviewEncodeTap.h"

#include <d3d11.h>
#include <dxgi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wrl/client.h>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <thread>
#include <vector>

namespace modules = corevideo::modules;
using Microsoft::WRL::ComPtr;

namespace {

int churnCycles(int fallback) {
  size_t len = 0;
  char buf[16]{};
  if (getenv_s(&len, buf, sizeof(buf), "COREVIDEO_MFT_CHURN_CYCLES") != 0 || len == 0) return fallback;
  const int n = std::atoi(buf);
  return n > 0 ? n : fallback;
}

// A probe never runs while an encoder (or one still being retired) holds a
// lease, and answers Pending instead. That is NOT "no hardware": wait for the
// earlier tests' retirements, and fail loudly if the probe never settles.
bool hardwareH264Present() {
  modules::EncoderProbeKey key{"h264", 1920, 1080, 30};
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
  for (;;) {
    const auto probe = modules::probeEncoderCapacity(key);
    if (probe.status != modules::EncoderProbeStatus::Pending)
      return probe.status == modules::EncoderProbeStatus::Ready && probe.hardwareAvailable;
    if (std::chrono::steady_clock::now() >= deadline) {
      EXPECT_TRUE(false) << "the capacity probe stayed pending for 15 s: " << probe.detail;
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
}

// The compositor's encoder export, reduced to what the encoder reads: a BGRA
// texture with a legacy keyed-mutex shared handle, released to key 1 at 30 fps.
class SharedTextureProducer {
 public:
  bool start(int width, int height) {
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr,
                                 0, D3D11_SDK_VERSION, &device_, nullptr, &context_)))
      return false;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(width);
    desc.Height = static_cast<UINT>(height);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &texture_))) return false;
    if (FAILED(device_->CreateRenderTargetView(texture_.Get(), nullptr, &rtv_))) return false;
    if (FAILED(texture_.As(&mutex_))) return false;
    ComPtr<IDXGIResource> resource;
    HANDLE shared = nullptr;
    if (FAILED(texture_.As(&resource)) || FAILED(resource->GetSharedHandle(&shared)) || !shared) return false;
    char hex[32];
    std::snprintf(hex, sizeof(hex), "0x%llX", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(shared)));
    handleHex_ = hex;
    width_ = width;
    height_ = height;
    published_ = std::make_shared<std::atomic<int64_t>>(0);
    running_ = true;
    thread_ = std::thread([this] { loop(); });
    return true;
  }
  ~SharedTextureProducer() { stop(); }
  void stop() {
    if (running_.exchange(false) && thread_.joinable()) thread_.join();
  }
  modules::GpuVideoEncoderFrame frame() const {
    modules::GpuVideoEncoderFrame f;
    f.sharedHandleHex = handleHex_;
    f.width = width_;
    f.height = height_;
    f.frameNumber = frames_.load();
    f.publishedFrameNumber = published_;
    return f;
  }
  const std::string& handleHex() const { return handleHex_; }
  std::shared_ptr<std::atomic<int64_t>> published() const { return published_; }

 private:
  void loop() {
    auto next = std::chrono::steady_clock::now();
    while (running_) {
      if (mutex_->AcquireSync(0, 50) == S_OK) {
        const int64_t n = frames_.fetch_add(1) + 1;
        const float v = static_cast<float>(n % 60) / 60.0f;
        const float colour[4] = {v, 0.5f, 1.0f - v, 1.0f};
        context_->ClearRenderTargetView(rtv_.Get(), colour);
        published_->store(n, std::memory_order_release);
        context_->Flush();
        mutex_->ReleaseSync(1);
      }
      next += std::chrono::microseconds(33'333);
      std::this_thread::sleep_until(next);
    }
  }
  ComPtr<ID3D11Device> device_;
  ComPtr<ID3D11DeviceContext> context_;
  ComPtr<ID3D11Texture2D> texture_;
  ComPtr<ID3D11RenderTargetView> rtv_;
  ComPtr<IDXGIKeyedMutex> mutex_;
  std::string handleHex_;
  int width_ = 0, height_ = 0;
  std::shared_ptr<std::atomic<int64_t>> published_;
  std::atomic<int64_t> frames_{0};
  std::atomic<bool> running_{false};
  std::thread thread_;
};

modules::GpuVideoEncoderConfig remoteVideoConfig() {
  // Exactly the multiview hub's remote-video session (MultiviewEncodeHub::startEncoder).
  modules::GpuVideoEncoderConfig config;
  config.width = 1920;
  config.height = 1080;
  config.fps = 30;
  config.bitrateKbps = 4000;
  config.keyframeIntervalSeconds = 1.0;
  config.rateControl = "cbr";
  config.h264Profile = "high";
  config.codec = "h264";
  config.lowLatency = true;
  config.sourceWidth = 1920;
  config.sourceHeight = 1080;
  return config;
}

template <typename Pred>
bool waitUntil(Pred pred, int ms) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (pred()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return pred();
}

// Nothing handed off and not yet released, nothing created and not released,
// and no accounting error. Every "wait for the lifecycle" goes through this.
bool lifecycleIdle(int ms) {
  return waitUntil([] {
    const auto c = modules::asyncMftLifecycleCounters();
    return c.pending == 0 && c.live == 0;
  }, ms) && modules::asyncMftLifecycleCounters().accountingErrors == 0;
}

// #1654: the same idle condition, for tests that drive REAL hardware MFTs. The
// reaper retires them one after another (bounded drain and quiesce, then a 1 s
// grace each), and on a box where other processes are encoding, a final
// Release can take more than a second. A fixed budget made that a failure.
// This waits while the reaper is still moving (any MFT retired, shut down or
// released) and fails only when it makes no move for `stallMs` - longer than
// one MFT's worst case - or when the whole wait passes `ceilingMs`. A leaked or
// stuck MFT still fails: it never reaches release, so the reaper stops moving.
bool lifecycleSettles(int stallMs = 10000, int ceilingMs = 120000) {
  const auto begin = std::chrono::steady_clock::now();
  auto lastMove = begin;
  auto signature = [] {
    const auto c = modules::asyncMftLifecycleCounters();
    return c.retired + c.shutDown + c.released + c.created;
  };
  uint64_t last = signature();
  for (;;) {
    const auto c = modules::asyncMftLifecycleCounters();
    if (c.pending == 0 && c.live == 0) return c.accountingErrors == 0;
    const auto now = std::chrono::steady_clock::now();
    const auto value = signature();
    if (value != last) { last = value; lastMove = now; }
    if (now - lastMove >= std::chrono::milliseconds(stallMs) || now - begin >= std::chrono::milliseconds(ceilingMs)) {
      std::fprintf(stderr, "[lifecycle] did not settle: live=%llu pending=%llu released=%llu created=%llu (%s)\n",
                   static_cast<unsigned long long>(c.live), static_cast<unsigned long long>(c.pending),
                   static_cast<unsigned long long>(c.released), static_cast<unsigned long long>(c.created),
                   now - lastMove >= std::chrono::milliseconds(stallMs) ? "the reaper stopped moving" : "ceiling");
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
}

}  // namespace

// The capacity probe opens up to its cap of hardware sessions and takes each to
// BEGIN_STREAMING, which starts the driver's asynchronous work. It released
// them with END_STREAMING alone - no IMFShutdown - nine at a time.
TEST(AsyncMftLifecycle, ProbeChurnRetiresEveryHardwareSession) {
  if (!hardwareH264Present()) {
    std::fprintf(stderr, "MISSING_EVIDENCE: no hardware H.264 encoder; probe churn did not run\n");
    return;
  }
  const int cycles = churnCycles(5);
  // Earlier tests' MFTs may still be in the reaper's grace period.
  ASSERT_TRUE(lifecycleSettles());
  const auto before = modules::asyncMftLifecycleCounters();
  // #1654: the ceiling is the sessions FREE on this machine, and other
  // processes (a game, Zoom, OBS, another test suite) take and return sessions
  // while the test runs. So the reference is the highest ceiling seen (a
  // session another process returned is free to us too), and a lower reading
  // is re-probed for up to 20 s before it counts. A slot that one of OUR
  // retired sessions kept never comes back, and each later cycle would leak
  // another: that still fails. The live/pending/shutDown checks below prove
  // our own release independently of the ceiling.
  int referenceCeiling = -1;
  for (int i = 0; i < cycles; ++i) {
    auto probe = modules::probeEncoderCapacity(modules::EncoderProbeKey{"h264", 1920, 1080, 30});
    ASSERT_EQ(probe.status, modules::EncoderProbeStatus::Ready) << "cycle " << i << ": " << probe.detail;
    if (i == 0 && probe.hardwareSessionCeiling == 0) {
      std::fprintf(stderr, "MISSING_EVIDENCE: other processes hold every hardware H.264 session (%s); "
                   "probe churn did not run\n", probe.detail.c_str());
      return;
    }
    ASSERT_GT(probe.hardwareSessionCeiling, 0) << "cycle " << i << ": " << probe.detail;
    const auto reprobeDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (probe.hardwareSessionCeiling < referenceCeiling && std::chrono::steady_clock::now() < reprobeDeadline) {
      std::fprintf(stderr, "[probe-churn] cycle %d: ceiling %d < %d (%s); re-probing\n", i,
                   probe.hardwareSessionCeiling, referenceCeiling, probe.detail.c_str());
      std::this_thread::sleep_for(std::chrono::milliseconds(500));
      probe = modules::probeEncoderCapacity(modules::EncoderProbeKey{"h264", 1920, 1080, 30});
    }
    EXPECT_GE(probe.hardwareSessionCeiling, referenceCeiling)
        << "cycle " << i << ": a hardware slot stayed taken for 20 s after this probe released its sessions: "
        << probe.detail;
    referenceCeiling = (std::max)(referenceCeiling, probe.hardwareSessionCeiling);
  }
  const auto after = modules::asyncMftLifecycleCounters();
  EXPECT_GT(after.shutDown, before.shutDown) << "the probe released hardware MFTs without the orderly retirement";
  EXPECT_EQ(after.shutDown - before.shutDown, after.created - before.created)
      << "every hardware MFT the probe created must be retired through IMFShutdown";
  EXPECT_EQ(after.noShutdownInterface, before.noShutdownInterface) << "an NVIDIA probe MFT had no IMFShutdown";
  EXPECT_EQ(after.shutdownFailures, before.shutdownFailures);
  // The probe waits for its own sessions' release before it answers.
  EXPECT_EQ(after.live, 0u) << "a probe returned while its sessions were still held";
  EXPECT_EQ(after.pending, 0u);
  EXPECT_EQ(after.accountingErrors, 0u);
}

// The GPU encoder with real frames in flight, stopped at the same point the hub
// stops it (the last consumer detached) and restarted at once.
TEST(AsyncMftLifecycle, EncoderRestartChurnWithFramesInFlight) {
  if (!hardwareH264Present()) {
    std::fprintf(stderr, "MISSING_EVIDENCE: no hardware H.264 encoder; encoder churn did not run\n");
    return;
  }
  SharedTextureProducer producer;
  ASSERT_TRUE(producer.start(1920, 1080));
  const int cycles = churnCycles(10);
  for (int i = 0; i < cycles; ++i) {
    auto encoder = modules::createMediaFoundationGpuVideoEncoder();
    ASSERT_TRUE(encoder);
    std::atomic<int> chunks{0};
    ASSERT_TRUE(encoder->start(remoteVideoConfig(), [&](const modules::GpuEncodedChunk&) { chunks++; }))
        << "cycle " << i << ": " << encoder->lastFailure();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(150 + (i % 5) * 40);
    while (std::chrono::steady_clock::now() < deadline) {
      ASSERT_TRUE(encoder->submit(producer.frame())) << "cycle " << i;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_TRUE(waitUntil([&] { return chunks.load() > 0; }, 3000)) << "cycle " << i << " encoded nothing";
    // stop() only hands the MFT to the reaper (review of #1508): it never
    // waits for the driver's drain, quiesce or release.
    const auto stopBegan = std::chrono::steady_clock::now();
    encoder->stop();
    const auto stopMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - stopBegan).count();
    EXPECT_LT(stopMs, 150) << "cycle " << i << ": stop() took " << stopMs << " ms";
    EXPECT_TRUE(encoder->healthy()) << "cycle " << i;
    encoder.reset();
  }
  EXPECT_TRUE(lifecycleSettles())
      << "an encoder's MFT outlived its stop(): live=" << modules::asyncMftLifecycleCounters().live
      << " pending=" << modules::asyncMftLifecycleCounters().pending
      << " accountingErrors=" << modules::asyncMftLifecycleCounters().accountingErrors;
}

// The rehearsal sequence: the hub's remote-video lane is attached, encodes,
// loses its last consumer, and a new consumer attaches while the capacity probe
// is churning hardware sessions on its own thread.
TEST(AsyncMftLifecycle, HubReattachChurnWithARealEncoderAndAConcurrentProbe) {
  if (!hardwareH264Present()) {
    std::fprintf(stderr, "MISSING_EVIDENCE: no hardware H.264 encoder; hub churn did not run\n");
    return;
  }
  SharedTextureProducer producer;
  ASSERT_TRUE(producer.start(1920, 1080));
  auto tap = std::make_shared<modules::MultiviewEncodeTap>();
  tap->publish(producer.handleHex(), 1920, 1080, producer.published());
  modules::MultiviewEncodeHub hub(tap);  // the default (Media Foundation) factory

  std::atomic<bool> probing{true};
  std::atomic<int> probes{0};
  std::thread prober([&] {
    while (probing) {
      (void)modules::probeEncoderCapacity(modules::EncoderProbeKey{"h264", 1920, 1080, 30});
      probes++;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  });

  const modules::MultiviewEncodeProfile profile{1920, 1080, 30, 4000, 1.0};
  const int cycles = churnCycles(10);
  for (int i = 0; i < cycles; ++i) {
    std::atomic<int> units{0};
    std::atomic<int> failures{0};
    modules::MultiviewEncodeHub::Consumer c;
    c.name = "whip";
    c.profile = profile;
    c.onUnit = [&](const modules::MultiviewEncodedUnit&) { units++; };
    c.onFailure = [&](const std::string& reason, const std::string& sentence) {
      std::fprintf(stderr, "cycle %d consumer failure %s: %s\n", i, reason.c_str(), sentence.c_str());
      failures++;
    };
    const auto id = hub.attach(std::move(c));
    EXPECT_TRUE(waitUntil([&] { return units.load() > 2 || failures.load() > 0; }, 8000)) << "cycle " << i;
    EXPECT_EQ(failures.load(), 0) << "cycle " << i;
    hub.detach(id);  // the last consumer leaves
    // Even cycles: the rehearsal shape (the 30 s grace expired, the session was
    // released and its encoder stopped) before the next consumer attaches.
    // Odd cycles: the next consumer attaches at once.
    if (i % 2 == 0)
      EXPECT_TRUE(waitUntil([&] { return hub.status().lanesInUse == 0; }, 5000)) << "cycle " << i;
  }
  probing = false;
  prober.join();
  EXPECT_GT(probes.load(), 0);
  {
    // The worst a starting output (an encoder start, a recording's
    // BeginWriting) can wait for the lifecycle gate, measured under this churn.
    const auto c = modules::asyncMftLifecycleCounters();
    std::fprintf(stderr, "[mft-gate] longest hold %.1f ms, longest wait %.1f ms over %d cycles and %d probes\n",
                 c.gateHoldMaxUs / 1000.0, c.gateWaitMaxUs / 1000.0, cycles, probes.load());
  }
  EXPECT_TRUE(lifecycleSettles())
      << "a hardware MFT outlived the hub session that owned it: created="
      << modules::asyncMftLifecycleCounters().created << " shutDown=" << modules::asyncMftLifecycleCounters().shutDown
      << " released=" << modules::asyncMftLifecycleCounters().released;
}

// Review of #1508, item 6: does a retired MFT (shut down, still held through
// the reaper's grace) keep its NVENC session? Open encoders to the driver's
// limit, stop one, and start another AT ONCE: a re-attach must never hit a
// phantom cap.
//
// #1654: "the limit" is the sessions FREE on this machine, and another process
// (a game, Zoom, OBS, a second test suite) can take the slot our stop freed
// before our restart reaches the driver. That is not a phantom cap. A phantom
// cap is deterministic: our retired MFT holds the slot for its whole grace, so
// EVERY immediate restart fails. Another process's grab is not. So each round
// that fails is diagnosed: once our own retirement has been released, a slot
// still taken belongs to someone else (the round is retried with another of
// our sessions), while a restart that succeeds only after our release is the
// phantom cap this test exists to catch, and fails it. Three clean immediate
// restarts are required; a box where other processes leave no session to
// test with says so (MISSING_EVIDENCE) instead of passing.
TEST(AsyncMftLifecycle, AStoppedEncodersSessionIsFreeForAnImmediateRestart) {
  if (!hardwareH264Present()) {
    std::fprintf(stderr, "MISSING_EVIDENCE: no hardware H.264 encoder; session-limit check did not run\n");
    return;
  }
  SharedTextureProducer producer;
  ASSERT_TRUE(producer.start(1920, 1080));
  std::vector<std::unique_ptr<modules::GpuVideoEncoder>> open;
  for (int i = 0; i < 40; ++i) {
    auto encoder = modules::createMediaFoundationGpuVideoEncoder();
    if (!encoder->start(remoteVideoConfig(), [](const modules::GpuEncodedChunk&) {})) break;
    (void)encoder->submit(producer.frame());
    open.push_back(std::move(encoder));
  }
  const size_t limit = open.size();
  std::fprintf(stderr, "[session-limit] %zu concurrent hardware H.264 sessions opened\n", limit);
  if (limit == 0) {
    std::fprintf(stderr, "MISSING_EVIDENCE: other processes hold every hardware H.264 session; "
                 "session-limit check did not run\n");
    return;
  }
  ASSERT_LT(limit, 40u) << "no driver limit reached; the check cannot run";
  // Our retirements only (the open encoders stay live): the stopped encoder's
  // MFT has been released when nothing is pending.
  const auto ourRetirementReleased = [] {
    return waitUntil([] { return modules::asyncMftLifecycleCounters().pending == 0; }, 30000);
  };
  int cleanRestarts = 0, contendedRounds = 0, phantomLikeRounds = 0;
  for (int round = 0; cleanRestarts < 3 && round < 12 && !open.empty(); ++round) {
    open.back()->stop();
    open.pop_back();
    auto again = modules::createMediaFoundationGpuVideoEncoder();
    const auto began = std::chrono::steady_clock::now();
    const bool started = again->start(remoteVideoConfig(), [](const modules::GpuEncodedChunk&) {});
    std::fprintf(stderr, "[session-limit] round %d: restart at the cap took %lld ms (%s)\n", round,
                 static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                     std::chrono::steady_clock::now() - began).count()),
                 started ? "started" : again->lastFailure().c_str());
    if (started) {
      ++cleanRestarts;
      open.push_back(std::move(again));
      continue;
    }
    // Refused straight after our stop. Was the slot ours (still held through
    // the retired MFT's grace) or another process's? Wait for our release and
    // try once more.
    ASSERT_TRUE(ourRetirementReleased()) << "round " << round << ": our stopped encoder's MFT was never released";
    auto afterRelease = modules::createMediaFoundationGpuVideoEncoder();
    const bool startedAfterRelease = afterRelease->start(remoteVideoConfig(), [](const modules::GpuEncodedChunk&) {});
    if (startedAfterRelease) {
      // Refused at once, accepted after our release: the phantom-cap pattern.
      // One such round can also be another process returning its session at
      // the same moment, so it must repeat to count.
      ++phantomLikeRounds;
      std::fprintf(stderr, "[session-limit] round %d: refused at once (%s), accepted after our MFT's release\n",
                   round, again->lastFailure().c_str());
      open.push_back(std::move(afterRelease));
      continue;
    }
    // Still refused with our MFT released: another process holds that slot.
    ++contendedRounds;
    std::fprintf(stderr, "[session-limit] round %d: another process took the freed session (%s); retrying\n",
                 round, afterRelease->lastFailure().c_str());
  }
  // A retired MFT that keeps its session refuses EVERY immediate restart and
  // frees the slot at its release, round after round.
  EXPECT_FALSE(cleanRestarts == 0 && phantomLikeRounds >= 3)
      << "no immediate restart succeeded and " << phantomLikeRounds
      << " restarts succeeded only after our retired MFT's final release: a retired MFT keeps its hardware session";
  EXPECT_TRUE(cleanRestarts >= 3 || phantomLikeRounds + contendedRounds > 0)
      << "only " << cleanRestarts << " restarts ran";
  if (cleanRestarts < 3) {
    std::fprintf(stderr, "MISSING_EVIDENCE: other processes contended for the freed hardware session (%d rounds, "
                 "%d accepted only after release); %d of 3 immediate restarts could be tested\n",
                 contendedRounds, phantomLikeRounds, cleanRestarts);
  }
  for (auto& encoder : open) encoder->stop();
  open.clear();
  EXPECT_TRUE(lifecycleSettles());
}

namespace {

// What the fake driver saw. Shared with the test so it outlives the MFT.
struct FakeDriverRecord {
  std::mutex mutex;
  int queuedItems = 0;        // driver work items scheduled and not yet finished
  int itemsRun = 0;
  int itemsAfterShutdown = 0; // a work item running after Shutdown: the rehearsal crash
  bool shutdownWithWorkQueued = false;
  bool releasedWithWorkQueued = false;
  bool shutDown = false;
  bool destroyed = false;
  std::chrono::steady_clock::time_point shutdownAt{}, destroyedAt{}, lastItemAt{};
};

// Process-wide view of fake MFT creation and destruction: the rehearsal crash
// needs a destruction overlapping another MFT's destruction or creation.
struct DestructionTracker {
  std::atomic<int> destroying{0}, maxDestroying{0}, creating{0}, destroyedWhileCreating{0};
  void reset() {
    destroying = 0;
    maxDestroying = 0;
    creating = 0;
    destroyedWhileCreating = 0;
  }
};
DestructionTracker& tracker() {
  static DestructionTracker t;
  return t;
}

// An asynchronous MFT reduced to its lifecycle: END_STREAMING leaves `items`
// driver work items queued, `spacingMs` apart, each of which posts
// METransformNeedInput through the event queue - like the NVIDIA MFT's serial
// work queue after a drain. Its destruction takes `destroyMs` (the driver
// tearing its state down). Created through the lifecycle (noteAsyncMftCreated)
// so the live counter means something.
class FakeAsyncMft final : public IMFTransform, public IMFMediaEventGenerator, public IMFShutdown {
 public:
  FakeAsyncMft(std::shared_ptr<FakeDriverRecord> record, int items, int spacingMs, int destroyMs = 0)
      : record_(std::move(record)), items_(items), spacingMs_(spacingMs), destroyMs_(destroyMs) {
    modules::noteAsyncMftCreated();
  }

  // IUnknown
  STDMETHODIMP QueryInterface(REFIID riid, void** out) override {
    if (!out) return E_POINTER;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IMFTransform)) *out = static_cast<IMFTransform*>(this);
    else if (riid == __uuidof(IMFMediaEventGenerator)) *out = static_cast<IMFMediaEventGenerator*>(this);
    else if (riid == __uuidof(IMFShutdown)) *out = static_cast<IMFShutdown*>(this);
    else { *out = nullptr; return E_NOINTERFACE; }
    AddRef();
    return S_OK;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
  STDMETHODIMP_(ULONG) Release() override {
    const ULONG left = --refs_;
    if (left == 0) {
      auto& t = tracker();
      const int now = ++t.destroying;
      int seen = t.maxDestroying.load();
      while (now > seen && !t.maxDestroying.compare_exchange_weak(seen, now)) {}
      if (t.creating.load() > 0) ++t.destroyedWhileCreating;
      if (destroyMs_ > 0) std::this_thread::sleep_for(std::chrono::milliseconds(destroyMs_));
      if (t.creating.load() > 0) ++t.destroyedWhileCreating;
      --t.destroying;
      {
        std::lock_guard<std::mutex> lock(record_->mutex);
        record_->destroyed = true;
        record_->destroyedAt = std::chrono::steady_clock::now();
        if (record_->queuedItems > 0) record_->releasedWithWorkQueued = true;
      }
      if (driver_.joinable()) driver_.detach();  // it holds no reference; the record outlives us
      delete this;
    }
    return left;
  }

  // IMFTransform: only ProcessMessage matters here.
  void throwOnEndStreaming() { throwOnEndStreaming_ = true; }
  STDMETHODIMP ProcessMessage(MFT_MESSAGE_TYPE message, ULONG_PTR) override {
    if (message == MFT_MESSAGE_NOTIFY_END_STREAMING && throwOnEndStreaming_)
      throw std::runtime_error("fake driver threw in END_STREAMING");
    if (message != MFT_MESSAGE_NOTIFY_END_STREAMING || items_ == 0) return S_OK;
    {
      std::lock_guard<std::mutex> lock(record_->mutex);
      record_->queuedItems = items_;
    }
    auto record = record_;
    auto events = events_;
    const int items = items_, spacing = spacingMs_;
    driver_ = std::thread([record, events, items, spacing] {
      for (int i = 0; i < items; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(spacing));
        std::lock_guard<std::mutex> lock(record->mutex);
        if (record->shutDown) ++record->itemsAfterShutdown;
        ++record->itemsRun;
        --record->queuedItems;
        record->lastItemAt = std::chrono::steady_clock::now();
        events->post(METransformNeedInput);
      }
    });
    return S_OK;
  }
  STDMETHODIMP GetStreamLimits(DWORD*, DWORD*, DWORD*, DWORD*) override { return E_NOTIMPL; }
  STDMETHODIMP GetStreamCount(DWORD*, DWORD*) override { return E_NOTIMPL; }
  STDMETHODIMP GetStreamIDs(DWORD, DWORD*, DWORD, DWORD*) override { return E_NOTIMPL; }
  STDMETHODIMP GetInputStreamInfo(DWORD, MFT_INPUT_STREAM_INFO*) override { return E_NOTIMPL; }
  STDMETHODIMP GetOutputStreamInfo(DWORD, MFT_OUTPUT_STREAM_INFO*) override { return E_NOTIMPL; }
  STDMETHODIMP GetAttributes(IMFAttributes**) override { return E_NOTIMPL; }
  STDMETHODIMP GetInputStreamAttributes(DWORD, IMFAttributes**) override { return E_NOTIMPL; }
  STDMETHODIMP GetOutputStreamAttributes(DWORD, IMFAttributes**) override { return E_NOTIMPL; }
  STDMETHODIMP DeleteInputStream(DWORD) override { return E_NOTIMPL; }
  STDMETHODIMP AddInputStreams(DWORD, DWORD*) override { return E_NOTIMPL; }
  STDMETHODIMP GetInputAvailableType(DWORD, DWORD, IMFMediaType**) override { return E_NOTIMPL; }
  STDMETHODIMP GetOutputAvailableType(DWORD, DWORD, IMFMediaType**) override { return E_NOTIMPL; }
  STDMETHODIMP SetInputType(DWORD, IMFMediaType*, DWORD) override { return E_NOTIMPL; }
  STDMETHODIMP SetOutputType(DWORD, IMFMediaType*, DWORD) override { return E_NOTIMPL; }
  STDMETHODIMP GetInputCurrentType(DWORD, IMFMediaType**) override { return E_NOTIMPL; }
  STDMETHODIMP GetOutputCurrentType(DWORD, IMFMediaType**) override { return E_NOTIMPL; }
  STDMETHODIMP GetInputStatus(DWORD, DWORD*) override { return E_NOTIMPL; }
  STDMETHODIMP GetOutputStatus(DWORD*) override { return E_NOTIMPL; }
  STDMETHODIMP SetOutputBounds(LONGLONG, LONGLONG) override { return E_NOTIMPL; }
  STDMETHODIMP ProcessEvent(DWORD, IMFMediaEvent*) override { return E_NOTIMPL; }
  STDMETHODIMP ProcessInput(DWORD, IMFSample*, DWORD) override { return E_NOTIMPL; }
  STDMETHODIMP ProcessOutput(DWORD, DWORD, MFT_OUTPUT_DATA_BUFFER*, DWORD*) override { return E_NOTIMPL; }

  // IMFMediaEventGenerator
  STDMETHODIMP GetEvent(DWORD flags, IMFMediaEvent** event) override {
    if (!(flags & MF_EVENT_FLAG_NO_WAIT)) return E_NOTIMPL;
    return events_->pop(event);
  }
  STDMETHODIMP BeginGetEvent(IMFAsyncCallback*, IUnknown*) override { return E_NOTIMPL; }
  STDMETHODIMP EndGetEvent(IMFAsyncResult*, IMFMediaEvent**) override { return E_NOTIMPL; }
  STDMETHODIMP QueueEvent(MediaEventType, REFGUID, HRESULT, const PROPVARIANT*) override { return E_NOTIMPL; }

  // IMFShutdown
  STDMETHODIMP Shutdown() override {
    std::lock_guard<std::mutex> lock(record_->mutex);
    record_->shutDown = true;
    record_->shutdownAt = std::chrono::steady_clock::now();
    if (record_->queuedItems > 0) record_->shutdownWithWorkQueued = true;
    return S_OK;
  }
  STDMETHODIMP GetShutdownStatus(MFSHUTDOWN_STATUS* status) override {
    if (status) *status = MFSHUTDOWN_COMPLETED;
    return S_OK;
  }

 private:
  struct Events {
    std::mutex mutex;
    std::vector<MediaEventType> queue;
    void post(MediaEventType type) {
      std::lock_guard<std::mutex> lock(mutex);
      queue.push_back(type);
    }
    HRESULT pop(IMFMediaEvent** out) {
      MediaEventType type;
      {
        std::lock_guard<std::mutex> lock(mutex);
        if (queue.empty()) return MF_E_NO_EVENTS_AVAILABLE;
        type = queue.front();
        queue.erase(queue.begin());
      }
      return MFCreateMediaEvent(type, GUID_NULL, S_OK, nullptr, out);
    }
  };
  std::atomic<ULONG> refs_{1};
  std::shared_ptr<FakeDriverRecord> record_;
  std::shared_ptr<Events> events_ = std::make_shared<Events>();
  int items_, spacingMs_, destroyMs_;
  bool throwOnEndStreaming_ = false;
  std::thread driver_;
};

void retireOne(std::shared_ptr<FakeDriverRecord> record, int items, int spacingMs, int destroyMs,
               const modules::AsyncMftRetirePolicy& policy) {
  modules::AsyncMftToRetire mft;
  {
    // Creation happens under the lifecycle gate, as in the encoder and probe.
    auto gate = modules::lockAsyncMftLifecycle();
    ++tracker().creating;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    mft.transform.Attach(new FakeAsyncMft(std::move(record), items, spacingMs, destroyMs));
    --tracker().creating;
  }
  mft.streaming = true;
  std::vector<modules::AsyncMftToRetire> batch;
  batch.push_back(std::move(mft));
  modules::retireAsyncMfts(std::move(batch), "test", {}, policy);
}

// Two threads (the probe, the hub) create and retire MFTs at the same time.
// Returns {max destructions at once, destructions that overlapped a creation}.
std::pair<int, int> churnFromTwoThreads(int perThread) {
  tracker().reset();
  modules::AsyncMftRetirePolicy policy;
  policy.quietMs = 2;
  policy.minSettleMs = 2;
  policy.releaseGraceMs = 5;
  auto work = [&] {
    for (int i = 0; i < perThread; ++i)
      retireOne(std::make_shared<FakeDriverRecord>(), /*items=*/0, 0, /*destroyMs=*/4, policy);
  };
  std::thread a(work), b(work);
  a.join();
  b.join();
  EXPECT_TRUE(lifecycleIdle(10000)) << "the two-thread churn never settled";
  return {tracker().maxDestroying.load(), tracker().destroyedWhileCreating.load()};
}

}  // namespace

// The ordering contract, without hardware: the caller returns at once; on the
// reaper, Shutdown only after the driver's queued items have all run (its event
// queue went quiet), the final release only after the grace, and no item ever
// runs against a shut-down MFT.
TEST(AsyncMftLifecycle, RetirementWaitsForQueuedDriverWorkBeforeShutdownAndRelease) {
  ASSERT_TRUE(modules::ensureMediaFoundationForProcess());
  ASSERT_TRUE(lifecycleIdle(10000));
  auto record = std::make_shared<FakeDriverRecord>();
  modules::AsyncMftRetirePolicy policy;
  policy.quietMs = 60;
  policy.minSettleMs = 60;
  policy.maxQuiesceMs = 2000;
  policy.releaseGraceMs = 300;
  const auto before = modules::asyncMftLifecycleCounters();
  const auto began = std::chrono::steady_clock::now();
  retireOne(record, /*items=*/5, /*spacingMs=*/25, /*destroyMs=*/0, policy);
  EXPECT_LT(std::chrono::steady_clock::now() - began, std::chrono::milliseconds(50))
      << "the caller waited for the retirement";
  ASSERT_TRUE(waitUntil([&] { std::lock_guard<std::mutex> lock(record->mutex); return record->destroyed; }, 5000));
  std::lock_guard<std::mutex> lock(record->mutex);
  EXPECT_TRUE(record->shutDown);
  EXPECT_EQ(record->itemsRun, 5);
  EXPECT_FALSE(record->shutdownWithWorkQueued) << "Shutdown ran before the driver's queued work finished";
  EXPECT_GE(record->shutdownAt - record->lastItemAt, std::chrono::milliseconds(policy.quietMs - 5));
  EXPECT_GE(record->destroyedAt - record->shutdownAt, std::chrono::milliseconds(policy.releaseGraceMs - 5));
  EXPECT_EQ(record->itemsAfterShutdown, 0);
  EXPECT_FALSE(record->releasedWithWorkQueued);
  const auto after = modules::asyncMftLifecycleCounters();
  EXPECT_EQ(after.lateEvents - before.lateEvents, 5u) << "every queued item's event is counted";
  EXPECT_EQ(after.shutDown - before.shutDown, 1u);
  EXPECT_EQ(after.noShutdownInterface, before.noShutdownInterface);
  EXPECT_EQ(after.quiesceTimeouts, before.quiesceTimeouts);
  EXPECT_TRUE(lifecycleIdle(2000));
}

// A driver that never stops posting is bounded, shut down anyway, and LOUD
// (counted and logged), never a hang - and never on the caller's thread.
TEST(AsyncMftLifecycle, ADriverStillPostingAtTheDeadlineIsCountedNotWaitedForever) {
  ASSERT_TRUE(modules::ensureMediaFoundationForProcess());
  auto record = std::make_shared<FakeDriverRecord>();
  modules::AsyncMftRetirePolicy policy;
  policy.maxQuiesceMs = 300;
  policy.releaseGraceMs = 50;
  const auto before = modules::asyncMftLifecycleCounters();
  const auto began = std::chrono::steady_clock::now();
  retireOne(record, /*items=*/200, /*spacingMs=*/10, 0, policy);
  EXPECT_LT(std::chrono::steady_clock::now() - began, std::chrono::milliseconds(50));
  ASSERT_TRUE(waitUntil(
      [&] { return modules::asyncMftLifecycleCounters().quiesceTimeouts == before.quiesceTimeouts + 1; }, 3000));
  // Let the fake driver finish before the record is released.
  ASSERT_TRUE(waitUntil([&] { std::lock_guard<std::mutex> lock(record->mutex); return record->queuedItems == 0; }, 5000));
}

// Review of #1508, item 10: the real risk. The probe's thread and the hub's
// worker create and retire MFTs at the same time. Ordered (the reaper), no two
// destructions ever overlap, and none overlaps a creation.
TEST(AsyncMftLifecycle, TwoThreadsRetiringMftsNeverDestroyConcurrently) {
  ASSERT_TRUE(modules::ensureMediaFoundationForProcess());
  const auto [maxAtOnce, duringCreation] = churnFromTwoThreads(40);
  EXPECT_EQ(maxAtOnce, 1) << "two hardware MFTs were destroyed at the same time";
  EXPECT_EQ(duringCreation, 0) << "an MFT was destroyed while another was being created";
  EXPECT_TRUE(lifecycleIdle(0));
}

// The same detector catches the pre-#1506 behaviour (each thread releasing its
// own MFTs at once, no gate): proof the test above can fail.
TEST(AsyncMftLifecycle, TheDetectorCatchesUnorderedRetirement) {
  ASSERT_TRUE(modules::ensureMediaFoundationForProcess());
  modules::setAsyncMftRetireModeForTesting(modules::AsyncMftRetireModeForTesting::Unordered);
  const auto [maxAtOnce, duringCreation] = churnFromTwoThreads(40);
  modules::setAsyncMftRetireModeForTesting(modules::AsyncMftRetireModeForTesting::Ordered);
  EXPECT_TRUE(maxAtOnce > 1 || duringCreation > 0)
      << "unordered retirement from two threads never overlapped; the detector is blind";
}

// #1508 review, item A: the idle wait every test uses must not return while an
// MFT is still held for its grace.
TEST(AsyncMftLifecycle, TheIdleWaitNeverReturnsBeforeTheFinalRelease) {
  ASSERT_TRUE(modules::ensureMediaFoundationForProcess());
  ASSERT_TRUE(lifecycleIdle(10000));
  auto record = std::make_shared<FakeDriverRecord>();
  modules::AsyncMftRetirePolicy policy;
  policy.quietMs = 5;
  policy.minSettleMs = 5;
  policy.releaseGraceMs = 400;
  retireOne(record, 0, 0, 0, policy);
  EXPECT_FALSE(lifecycleIdle(100)) << "the lifecycle read idle while an MFT was still held for its grace";
  ASSERT_TRUE(lifecycleIdle(5000));
  std::lock_guard<std::mutex> lock(record->mutex);
  EXPECT_TRUE(record->destroyed);
}

// #1508 review, item 9: an exception on the reaper is caught, counted and
// logged; the batch's references still go through the grace and the ordered
// release; and the reaper keeps retiring later batches.
TEST(AsyncMftLifecycle, AnExceptionOnTheReaperIsCountedAndTheReaperKeepsGoing) {
  ASSERT_TRUE(modules::ensureMediaFoundationForProcess());
  ASSERT_TRUE(lifecycleIdle(10000));
  const auto before = modules::asyncMftLifecycleCounters();
  modules::AsyncMftRetirePolicy policy;
  policy.quietMs = 5;
  policy.minSettleMs = 5;
  policy.releaseGraceMs = 20;
  auto thrower = std::make_shared<FakeDriverRecord>();
  std::atomic<bool> callbackRan{false};
  {
    modules::AsyncMftToRetire mft;
    {
      auto gate = modules::lockAsyncMftLifecycle();
      auto* fake = new FakeAsyncMft(thrower, 0, 0);
      fake->throwOnEndStreaming();
      mft.transform.Attach(fake);
    }
    mft.streaming = true;
    std::vector<modules::AsyncMftToRetire> batch;
    batch.push_back(std::move(mft));
    modules::retireAsyncMfts(std::move(batch), "test-throws", [&] { callbackRan = true; }, policy);
  }
  ASSERT_TRUE(waitUntil(
      [&] { return modules::asyncMftLifecycleCounters().reaperExceptions == before.reaperExceptions + 1; }, 3000));
  ASSERT_TRUE(lifecycleIdle(3000)) << "the throwing batch's references were never released";
  {
    std::lock_guard<std::mutex> lock(thrower->mutex);
    EXPECT_TRUE(thrower->destroyed);
  }
  // #1508 review round 4, item 4: the release callback (an encoder's capacity
  // lease) still runs, or the live-encoder count would stay inflated.
  EXPECT_TRUE(callbackRan.load()) << "a throwing retirement lost its release callback";
  auto next = std::make_shared<FakeDriverRecord>();
  retireOne(next, 0, 0, 0, policy);
  ASSERT_TRUE(lifecycleIdle(3000)) << "the reaper stopped after an exception";
  std::lock_guard<std::mutex> lock(next->mutex);
  EXPECT_TRUE(next->destroyed);
  EXPECT_TRUE(next->shutDown);
}

// #1508 review round 4, item 1: a refused start hands its OWN MFT to the reaper
// (fail() -> stop()). Its release frees no session, so with nothing handed off
// before the start's ticket, the session wait fails at once.
TEST(AsyncMftLifecycle, ALoneRefusalFailsFastWithoutWaitingForItsOwnRetirement) {
  ASSERT_TRUE(modules::ensureMediaFoundationForProcess());
  ASSERT_TRUE(lifecycleIdle(10000));
  const uint64_t ticket = modules::asyncMftRetirementTicket();
  modules::AsyncMftRetirePolicy policy;  // the default 1 s grace
  auto own = std::make_shared<FakeDriverRecord>();
  retireOne(own, 0, 0, 0, policy);  // the refused attempt's own MFT
  std::string why;
  const auto began = std::chrono::steady_clock::now();
  EXPECT_FALSE(modules::waitForAnAsyncMftRelease(ticket, 3000, &why));
  EXPECT_LT(std::chrono::steady_clock::now() - began, std::chrono::milliseconds(50))
      << "a lone refusal waited for its own MFT's release";
  EXPECT_NE(why.find("pending before this start"), std::string::npos) << why;
  ASSERT_TRUE(lifecycleIdle(5000));
}

// Only a retirement handed off BEFORE the ticket satisfies the wait: the
// refused attempt's own MFT, released much sooner, does not.
TEST(AsyncMftLifecycle, TheSessionWaitIsMetOnlyByARetirementQueuedBeforeTheStart) {
  ASSERT_TRUE(modules::ensureMediaFoundationForProcess());
  ASSERT_TRUE(lifecycleIdle(10000));
  modules::AsyncMftRetirePolicy slow;
  slow.quietMs = 5;
  slow.minSettleMs = 5;
  slow.releaseGraceMs = 700;
  auto earlier = std::make_shared<FakeDriverRecord>();
  retireOne(earlier, 0, 0, 0, slow);  // a stopped encoder, still in its grace
  const uint64_t ticket = modules::asyncMftRetirementTicket();
  modules::AsyncMftRetirePolicy quick = slow;
  quick.releaseGraceMs = 20;
  auto own = std::make_shared<FakeDriverRecord>();
  retireOne(own, 0, 0, 0, quick);  // the refused attempt's own MFT: released first
  std::string why;
  ASSERT_TRUE(modules::waitForAnAsyncMftRelease(ticket, 3000, &why)) << why;
  {
    std::lock_guard<std::mutex> lock(earlier->mutex);
    EXPECT_TRUE(earlier->destroyed) << "the wait returned before the earlier MFT was released";
  }
  {
    std::lock_guard<std::mutex> lock(own->mutex);
    EXPECT_TRUE(own->destroyed);
  }
  ASSERT_TRUE(lifecycleIdle(5000));
}

// #1508 review round 4, item 5: the budget counts the work the reaper is doing
// now. A long retirement is in progress (its driver posts for ~600 ms); a
// short one handed off before the ticket waits behind it and must still be
// waited for, not refused on a budget that ignored the work ahead of it.
TEST(AsyncMftLifecycle, TheSessionWaitBudgetCountsTheReapersWorkInProgress) {
  ASSERT_TRUE(modules::ensureMediaFoundationForProcess());
  ASSERT_TRUE(lifecycleIdle(10000));
  modules::AsyncMftRetirePolicy busy;
  busy.quietMs = 60;
  busy.minSettleMs = 60;
  busy.maxQuiesceMs = 900;
  busy.releaseGraceMs = 20;
  auto inProgress = std::make_shared<FakeDriverRecord>();
  retireOne(inProgress, /*items=*/20, /*spacingMs=*/30, 0, busy);
  std::this_thread::sleep_for(std::chrono::milliseconds(50));  // the reaper has picked it up
  modules::AsyncMftRetirePolicy shortPolicy;
  shortPolicy.quietMs = 5;
  shortPolicy.minSettleMs = 5;
  shortPolicy.maxQuiesceMs = 50;
  shortPolicy.releaseGraceMs = 50;
  auto behind = std::make_shared<FakeDriverRecord>();
  retireOne(behind, 0, 0, 0, shortPolicy);
  const uint64_t ticket = modules::asyncMftRetirementTicket();
  std::string why;
  EXPECT_TRUE(modules::waitForAnAsyncMftRelease(ticket, 3000, &why))
      << "refused although an earlier MFT was released within the budget: " << why;
  ASSERT_TRUE(lifecycleIdle(5000));
  // Let the fake driver finish before its record is released.
  ASSERT_TRUE(waitUntil([&] { std::lock_guard<std::mutex> lock(inProgress->mutex); return inProgress->queuedItems == 0; },
                        3000));
}

#endif
