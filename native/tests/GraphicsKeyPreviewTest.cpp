// Studio key preview (graphics 1.3.0, W4 Task 4.4): the core's leased live
// picture of what the NDI graphics key carries, for the Studio graphics rail.
// docs/reference/ndi-graphics-key.md, "Studio key preview". Review focus 5:
// a lease left running must stop within 3 s of its last renewal.
#include "core/MediaCore.h"
#include "core/Protocol.h"
#include "modules/GraphicsKeyPixels.h"
#include "modules/GraphicsKeyPreview.h"
#include "modules/Interfaces.h"
#include "rpc/Json.h"
#include "rpc/JsonRpcServer.h"

#if COREVIDEO_WITH_D3D11
#include "core/ProgramBlackout.h"
#include "graphics/GraphicsInstances.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11.h>
#include <dxgi.h>
#include <tlhelp32.h>
#include <cwctype>
#include "compositor/ComPtrLite.h"
using corevideo::modules::ComPtrLite;
#endif

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace modules = corevideo::modules;
using corevideo::rpc::Json;
using Clock = modules::GraphicsKeyPreviewLease::Clock;
using Action = modules::GraphicsKeyPreviewCadence::Action;

namespace {

// Records every Program plan; publishes a preview texture only for a plan that
// asked for one, as the D3D11 compositor does once its exporter is ready.
class PreviewCountingCompositor final : public modules::ICompositor {
 public:
  explicit PreviewCountingCompositor(bool supported) : supported_(supported) {}
  std::string rendererName() const override { return "preview-counting"; }
  modules::ProgramFrame render(const modules::CompositorRenderPlan& plan, const std::vector<modules::VideoFrame>&) override {
    flags.push_back(plan.graphicsKeyPreview);
    leasedLast_ = plan.graphicsKeyPreview;
    return {};
  }
  bool supportsGraphicsKeyPreview() const override { return supported_; }
  modules::ProgramFrameSharedTexture graphicsKeyPreviewTexture(uint64_t& epoch) const override {
    epoch = 0;
    if (!leasedLast_) return {};
    epoch = 7;
    modules::ProgramFrameSharedTexture texture;
    texture.sharedHandleHex = "0x00000000000000AB";
    texture.width = modules::kGraphicsKeyPreviewWidth;
    texture.height = modules::kGraphicsKeyPreviewHeight;
    texture.frameNumber = 12;
    return texture;
  }
  std::vector<bool> flags;

 private:
  bool supported_;
  bool leasedLast_ = false;
};

struct CoreRig {
  explicit CoreRig(bool supported = true) {
    auto parts = modules::createStubModules();
    auto counting = std::make_unique<PreviewCountingCompositor>(supported);
    compositor = counting.get();
    parts.compositor = std::move(counting);
    core = std::make_unique<corevideo::core::MediaCore>(std::move(parts));
  }
  void tick(int count) { for (int i = 0; i < count; ++i) (void)core->applyCommands(Json::Array{}); }
  std::string state() {
    const auto snapshot = core->sessionState();
    const auto* node = snapshot.get("graphicsKeyPreview");
    return node ? node->getString("state") : std::string("missing");
  }
  PreviewCountingCompositor* compositor = nullptr;
  std::unique_ptr<corevideo::core::MediaCore> core;
};

Json::Object demand(double leaseMs) {
  return Json::Object{{"id", "lease"}, {"type", "set-graphics-key-preview-demand"}, {"leaseMs", leaseMs}};
}

}  // namespace

// ── Lease and cadence (pure) ────────────────────────────────────────────────

TEST(GraphicsKeyPreview, LeaseExpiresAfterThreeSeconds) {
  const auto t0 = Clock::now();
  modules::GraphicsKeyPreviewLease lease;
  EXPECT_FALSE(lease.active(t0)) << "no lease until the shell asks";
  lease.renew(3000, t0);  // and no renewal after this one
  EXPECT_TRUE(lease.active(t0 + std::chrono::milliseconds(2999)));
  EXPECT_FALSE(lease.active(t0 + std::chrono::milliseconds(3001)));
  lease.renew(3000, t0);
  lease.renew(0, t0 + std::chrono::milliseconds(10));
  EXPECT_FALSE(lease.active(t0 + std::chrono::milliseconds(11))) << "leaseMs 0 releases at once";
}

TEST(GraphicsKeyPreview, LeaseIsCappedAtThreeSeconds) {
  const auto t0 = Clock::now();
  modules::GraphicsKeyPreviewLease lease;
  lease.renew(60000, t0);
  EXPECT_TRUE(lease.active(t0 + std::chrono::milliseconds(2999)));
  EXPECT_FALSE(lease.active(t0 + std::chrono::milliseconds(3001))) << "60000 is treated as 3000";

  // The public command reports the lease it actually granted, and refuses junk.
  CoreRig rig;
  corevideo::rpc::JsonRpcServer rpc(*rig.core);
  const auto granted = rpc.handle(demand(60000));
  ASSERT_TRUE(granted.get("ok")->asBool());
  EXPECT_EQ(granted.getString("type"), "graphics-key-preview-demand-leased");
  EXPECT_EQ(granted.getNumber("leaseMs"), 3000);
  for (const auto& invalid : Json::Array{nullptr, "3000", -1, Json::Array{}, Json::Object{}}) {
    const auto refused = rpc.handle(Json::Object{{"id", "bad"}, {"type", "set-graphics-key-preview-demand"}, {"leaseMs", invalid}});
    EXPECT_FALSE(refused.get("ok")->asBool());
  }
  const auto missing = rpc.handle(Json::Object{{"id", "missing"}, {"type", "set-graphics-key-preview-demand"}});
  EXPECT_FALSE(missing.get("ok")->asBool());
}

TEST(GraphicsKeyPreview, RendersEverySecondProgramFrame) {
  modules::GraphicsKeyPreviewCadence cadence;
  int draws = 0;
  for (int frame = 0; frame < 60; ++frame) {
    const auto action = cadence.next(true);
    if (action == Action::Draw) { ++draws; cadence.exported(false); }
    else EXPECT_EQ(action, Action::Skip);
  }
  EXPECT_EQ(draws, 30) << "30 Hz at 60";
}

TEST(GraphicsKeyPreview, NothingOnAirExportsOneTransparentFrameThenSkips) {
  modules::GraphicsKeyPreviewCadence cadence;
  EXPECT_EQ(cadence.next(false), Action::Clear);
  // The deferred exporter was not ready: the clear is repeated when next due.
  EXPECT_EQ(cadence.next(false), Action::Skip);
  EXPECT_EQ(cadence.next(false), Action::Clear);
  cadence.exported(true);
  for (int frame = 0; frame < 40; ++frame) EXPECT_EQ(cadence.next(false), Action::Skip) << frame;
  // A graphic comes on: drawn on the next due frame; when it leaves, one clear.
  Action action = cadence.next(true);
  if (action == Action::Skip) action = cadence.next(true);
  ASSERT_EQ(action, Action::Draw);
  cadence.exported(false);
  action = cadence.next(false);
  if (action == Action::Skip) action = cadence.next(false);
  EXPECT_EQ(action, Action::Clear);
  cadence.exported(true);
  for (int frame = 0; frame < 10; ++frame) EXPECT_EQ(cadence.next(false), Action::Skip);
}

// ── MediaCore: the plan flag, the snapshot and the fact ─────────────────────

TEST(GraphicsKeyPreview, IdleCostsNothing) {
  CoreRig rig;
  rig.tick(30);
  ASSERT_EQ(rig.compositor->flags.size(), 30u);
  EXPECT_TRUE(std::none_of(rig.compositor->flags.begin(), rig.compositor->flags.end(), [](bool f) { return f; }))
      << "no lease: no preview work is planned";
  EXPECT_EQ(rig.state(), "off");
  for (const auto& event : rig.core->drainResourceEvents())
    EXPECT_NE(event.getString("type"), std::string(corevideo::core::kGraphicsKeyPreviewSharedTextureFact));

  // Leased: planned every tick, announced once on the resource event path.
  (void)rig.core->applyCommands(Json::Array{demand(3000)});
  rig.tick(5);
  EXPECT_TRUE(rig.compositor->flags.back());
  EXPECT_EQ(rig.state(), "live");
  int facts = 0;
  for (const auto& event : rig.core->drainResourceEvents()) {
    if (event.getString("type") != std::string(corevideo::core::kGraphicsKeyPreviewSharedTextureFact)) continue;
    ++facts;
    EXPECT_EQ(event.getString("sharedHandleHex"), "0x00000000000000AB");
    EXPECT_EQ(event.getNumber("width"), 480);
    EXPECT_EQ(event.getNumber("height"), 270);
    EXPECT_EQ(event.getNumber("frameNumber"), 12);
    EXPECT_EQ(event.getNumber("epoch"), 7);
  }
  EXPECT_EQ(facts, 1) << "structural change only, never per frame";

  // Released with leaseMs 0: the very next plan stops asking.
  (void)rig.core->applyCommands(Json::Array{Json::Object{{"type", "set-graphics-key-preview-demand"}, {"leaseMs", 0}}});
  rig.tick(1);
  EXPECT_FALSE(rig.compositor->flags.back());
  EXPECT_EQ(rig.state(), "off");
}

// Mac (Metal) and stub compositors have no preview: the state says so and a
// lease never plans work they cannot do.
TEST(GraphicsKeyPreview, CompositorWithoutThePassIsUnsupported) {
  CoreRig rig(false);
  (void)rig.core->applyCommands(Json::Array{demand(3000)});
  rig.tick(5);
  EXPECT_TRUE(std::none_of(rig.compositor->flags.begin(), rig.compositor->flags.end(), [](bool f) { return f; }));
  EXPECT_EQ(rig.state(), "unsupported");

  corevideo::core::MediaCore stub(modules::createStubModules());
  const auto snapshot = stub.sessionState();
  ASSERT_NE(snapshot.get("graphicsKeyPreview"), nullptr);
  EXPECT_EQ(snapshot.get("graphicsKeyPreview")->getString("state"), "unsupported");
  EXPECT_EQ(snapshot.get("graphicsKeyPreview")->getNumber("width"), 480);
  EXPECT_EQ(snapshot.get("graphicsKeyPreview")->getNumber("height"), 270);
}

#if COREVIDEO_WITH_D3D11
// ── D3D11: real GPU passes ──────────────────────────────────────────────────
namespace {

modules::VideoFrame greyFrame(const std::string& participantId, int width, int height) {
  modules::VideoFrame frame;
  frame.participantId = participantId;
  frame.width = frame.naturalWidth = width;
  frame.height = frame.naturalHeight = height;
  frame.timestampMs = 16;
  frame.frameId = 1;
  const size_t y = static_cast<size_t>(width) * static_cast<size_t>(height);
  auto planes = std::make_shared<std::vector<uint8_t>>(y + y / 2, static_cast<uint8_t>(128));
  std::fill(planes->begin(), planes->begin() + static_cast<std::ptrdiff_t>(y), static_cast<uint8_t>(200));
  frame.i420 = std::move(planes);
  frame.i420Width = width;
  frame.i420Height = height;
  return frame;
}

struct GpuRig {
  std::unique_ptr<modules::ICompositor> compositor = modules::createD3D11Compositor();
  corevideo::graphics::GraphicsInstances graphics{"test-core", std::function<double()>{}};
  modules::VideoFrame video = greyFrame("p-key", 320, 180);
  int width = 320, height = 180, sequence = 0;

  bool command(const std::string& type, Json::Object payload) {
    payload["schemaVersion"] = 1; payload["requestId"] = "preview-request-" + std::to_string(++sequence);
    payload["clientId"] = "gpu-qa"; payload["coreEpoch"] = "test-core"; payload["instanceId"] = "featured";
    return static_cast<bool>(graphics.apply(Json::Object{{"type", type}, {"graphics", std::move(payload)}}));
  }
  bool showInstance() {
    return command("graphics-instance-create", {{"scope", "global"}, {"templateId", "compact-solid"},
               {"templateVersion", 1}, {"fields", Json::Object{{"name", "Key Speaker"}, {"title", "Key preview"}}}}) &&
           command("graphics-instance-cue", {{"expectedRevision", 1}}) &&
           command("graphics-instance-trigger", {{"expectedRevision", 1}, {"action", "show"}});
  }
  modules::CompositorRenderPlan plan(bool preview, bool withGraphics = true) {
    modules::CompositorRenderPlan value;
    value.renderPlanId = "key-preview";
    value.width = width; value.height = height;
    value.layers.push_back({"route:p-key", "participant-video", "zoom:p-key", "p-key", 0, {0.f, 0.f, 1.f, 1.f}, 1.f});
    if (withGraphics) graphics.append(value, false);
    value.graphicsKeyPreview = preview;
    return value;
  }
  modules::ProgramFrame render(const modules::CompositorRenderPlan& value) {
    auto frame = compositor->render(value, {video});
    graphics.observe(frame);
    return frame;
  }
  bool waitUntilOnAir() {
    const auto row = [&]() -> const Json& { return graphics.snapshot().get("instances")->asArray().front(); };
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (row().getNumber("firstDrawSubmittedFrame") <= 0 && std::chrono::steady_clock::now() < limit) {
      render(plan(false)); std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return row().getNumber("firstDrawSubmittedFrame") > 0;
  }
  // Renders `value` until the preview exporter has taken at least `exports` frames.
  bool renderUntilExports(const modules::CompositorRenderPlan& value, uint64_t exports) {
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (compositor->graphicsKeyPreviewObservation().exports < exports) {
      if (std::chrono::steady_clock::now() >= limit) return false;
      render(value); std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
  }
};

// The shell's side: open the preview by handle on its own device, take key 1
// (a newly published frame) and read every pixel back.
bool readPreview(HANDLE handle, std::vector<uint32_t>& pixels) {
  ComPtrLite<ID3D11Device> device;
  ComPtrLite<ID3D11DeviceContext> context;
  if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                               nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put()))) return false;
  ComPtrLite<ID3D11Texture2D> opened;
  if (FAILED(device->OpenSharedResource(handle, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(opened.put())))) return false;
  ComPtrLite<IDXGIKeyedMutex> mutex;
  if (FAILED(opened->QueryInterface(__uuidof(IDXGIKeyedMutex), reinterpret_cast<void**>(mutex.put())))) return false;
  if (mutex->AcquireSync(1, 500) != S_OK) return false;
  D3D11_TEXTURE2D_DESC desc{};
  opened->GetDesc(&desc);
  desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ; desc.MiscFlags = 0;
  ComPtrLite<ID3D11Texture2D> staging;
  bool ok = false;
  if (SUCCEEDED(device->CreateTexture2D(&desc, nullptr, staging.put()))) {
    context->CopyResource(staging.get(), opened.get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped))) {
      pixels.resize(static_cast<size_t>(desc.Width) * desc.Height);
      for (UINT y = 0; y < desc.Height; ++y)
        std::memcpy(&pixels[static_cast<size_t>(y) * desc.Width], static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch, desc.Width * 4);
      context->Unmap(staging.get(), 0);
      ok = true;
    }
  }
  mutex->ReleaseSync(0);
  return ok;
}

HANDLE previewHandle(const modules::ICompositor& compositor) {
  uint64_t epoch = 0;
  const auto texture = compositor.graphicsKeyPreviewTexture(epoch);
  if (texture.sharedHandleHex.empty()) return nullptr;
  return reinterpret_cast<HANDLE>(static_cast<uintptr_t>(std::stoull(texture.sharedHandleHex, nullptr, 16)));
}

struct PreviewStats { size_t transparent = 0, partial = 0, opaque = 0; };
PreviewStats stats(const std::vector<uint32_t>& pixels) {
  PreviewStats s;
  for (const auto pixel : pixels) {
    const auto alpha = pixel >> 24;
    if (pixel == 0) ++s.transparent; else if (alpha == 255) ++s.opaque; else ++s.partial;
  }
  return s;
}

// Keep rendering the same plan until a published preview frame satisfies
// `settled` (the exporter publishes asynchronously, a frame or two behind).
template <typename Settled>
bool previewUntil(GpuRig& rig, const modules::CompositorRenderPlan& value, std::vector<uint32_t>& pixels, Settled settled) {
  const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < limit) {
    rig.render(value); rig.render(value);  // one due frame in every two
    if (const auto handle = previewHandle(*rig.compositor); handle && readPreview(handle, pixels) && settled(stats(pixels)))
      return true;
  }
  return false;
}

}  // namespace

TEST(GraphicsKeyPreview, DrawsOnlyGraphicsInstanceLayers) {
  GpuRig rig;
  ASSERT_NE(rig.compositor, nullptr);
  ASSERT_TRUE(rig.compositor->supportsGraphicsKeyPreview());
  // The rule the preview uses is the key's: a video layer is never selected.
  const auto planned = rig.plan(true, false);
  EXPECT_FALSE(modules::graphicsKeyLayerSelected(planned.layers.front()));

  ASSERT_TRUE(rig.showInstance());
  ASSERT_TRUE(rig.waitUntilOnAir());
  std::vector<uint32_t> pixels;
  ASSERT_TRUE(previewUntil(rig, rig.plan(true), pixels,
      [](const PreviewStats& s) { return s.opaque + s.partial > 2000u; })) << "the graphic is in the preview";
  ASSERT_EQ(pixels.size(), static_cast<size_t>(480 * 270));
  const auto onAir = stats(pixels);
  EXPECT_GT(onAir.transparent, pixels.size() / 2) << "the full-frame grey video is not";
  for (const auto pixel : pixels) {
    // Premultiplied over transparency: no colour channel may exceed alpha.
    const auto a = pixel >> 24;
    ASSERT_LE((pixel >> 16) & 0xff, a); ASSERT_LE((pixel >> 8) & 0xff, a); ASSERT_LE(pixel & 0xff, a);
  }
  EXPECT_FALSE(rig.compositor->graphicsKeyActive()) << "the preview never starts the NDI key reader";
}

// Recorded decision: the preview shows what the key carries, so it follows
// Fade to black exactly as the key does (transparent at full black).
TEST(GraphicsKeyPreview, MirrorsTheKeyUnderFadeToBlack) {
  GpuRig rig;
  ASSERT_NE(rig.compositor, nullptr);
  ASSERT_TRUE(rig.showInstance());
  ASSERT_TRUE(rig.waitUntilOnAir());
  corevideo::core::ProgramBlackout fade;
  fade.set(true); fade.advance(300);  // fully black; the graphic keeps running underneath
  auto black = rig.plan(true);
  fade.append(black);
  std::vector<uint32_t> pixels;
  ASSERT_TRUE(previewUntil(rig, black, pixels, [&](const PreviewStats& s) { return s.transparent == pixels.size(); }))
      << "fully black: nothing on the key, nothing in the preview";
  fade.set(false); fade.advance(300);
  auto up = rig.plan(true);
  fade.append(up);
  ASSERT_TRUE(previewUntil(rig, up, pixels, [](const PreviewStats& s) { return s.opaque + s.partial > 2000u; }))
      << "faded back up: the graphic returns (opaque " << stats(pixels).opaque << ", partial " << stats(pixels).partial << ")";
}

TEST(GraphicsKeyPreview, NothingOnAirExportsOneTransparentFrameThenSkipsOnTheGpu) {
  GpuRig rig;
  ASSERT_NE(rig.compositor, nullptr);
  ASSERT_TRUE(rig.renderUntilExports(rig.plan(true, false), 1));
  for (int frame = 0; frame < 30; ++frame) rig.render(rig.plan(true, false));
  const auto observed = rig.compositor->graphicsKeyPreviewObservation();
  EXPECT_EQ(observed.exports, 1u) << "one transparent frame, then nothing";
  EXPECT_EQ(observed.draws, 0u) << "a video layer never draws into the preview";
  std::vector<uint32_t> pixels;
  ASSERT_TRUE(readPreview(previewHandle(*rig.compositor), pixels));
  EXPECT_EQ(stats(pixels).transparent, pixels.size());
}

TEST(GraphicsKeyPreview, RendersEverySecondProgramFrameOnTheGpu) {
  GpuRig rig;
  ASSERT_NE(rig.compositor, nullptr);
  ASSERT_TRUE(rig.showInstance());
  ASSERT_TRUE(rig.waitUntilOnAir());
  const auto before = rig.compositor->graphicsKeyPreviewObservation().draws;
  for (int frame = 0; frame < 60; ++frame) rig.render(rig.plan(true));
  EXPECT_EQ(rig.compositor->graphicsKeyPreviewObservation().draws - before, 30u);
}

TEST(GraphicsKeyPreview, ExporterIsCreatedDeferred) {
  GpuRig rig;
  ASSERT_NE(rig.compositor, nullptr);
  ASSERT_TRUE(rig.renderUntilExports(rig.plan(true, false), 1));
  const auto observed = rig.compositor->graphicsKeyPreviewObservation();
  EXPECT_TRUE(observed.exporterReady);
  EXPECT_TRUE(observed.exporterCreatedOffCallerThread)
      << "Creation::Deferred: the exporter's D3D device was created on its own thread, not the render thread";
}

// Review focus 5 on the GPU: idle allocates nothing, and the first tick after
// the lease lapses retires the target and the exporter.
TEST(GraphicsKeyPreview, IdleAllocatesNothingAndALapsedLeaseRetiresEverything) {
  GpuRig rig;
  ASSERT_NE(rig.compositor, nullptr);
  ASSERT_TRUE(rig.showInstance());
  ASSERT_TRUE(rig.waitUntilOnAir());
  for (int frame = 0; frame < 30; ++frame) rig.render(rig.plan(false));
  auto observed = rig.compositor->graphicsKeyPreviewObservation();
  EXPECT_FALSE(observed.targetAllocated);
  EXPECT_FALSE(observed.exporterAllocated);
  EXPECT_EQ(observed.allocations, 0u);
  EXPECT_EQ(observed.draws + observed.clears + observed.exports, 0u);

  ASSERT_TRUE(rig.renderUntilExports(rig.plan(true), 1));
  rig.render(rig.plan(false));  // the lease lapsed
  observed = rig.compositor->graphicsKeyPreviewObservation();
  EXPECT_FALSE(observed.targetAllocated);
  EXPECT_FALSE(observed.exporterAllocated);
  uint64_t epoch = 0;
  EXPECT_TRUE(rig.compositor->graphicsKeyPreviewTexture(epoch).sharedHandleHex.empty());
}

// Render-cost evidence (printed, not a gate; the plan's STOP rule is judged on
// these numbers): 1080p Program with a graphic on air, paced at 60 Hz, render()
// wall time in alternating lease-off / lease-on blocks in one process, judged
// pair by pair so intermittent load from other builds on the box skews both
// halves of a pair alike. Each block reports whether a heavy cl / MSBuild /
// dotnet / link process was running at its start or end.
// COREVIDEO_KEY_PREVIEW_COST_BLOCK_SECONDS (default 1) and
// COREVIDEO_KEY_PREVIEW_COST_PAIRS (default 1) size the run.
namespace {
std::string heavyProcessesRunning() {
  std::string found;
  const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snapshot == INVALID_HANDLE_VALUE) return "unknown";
  PROCESSENTRY32W entry{};
  entry.dwSize = sizeof(entry);
  for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry)) {
    std::wstring name = entry.szExeFile;
    std::transform(name.begin(), name.end(), name.begin(), [](wchar_t c) { return static_cast<wchar_t>(towlower(c)); });
    for (const wchar_t* heavy : {L"cl.exe", L"msbuild.exe", L"dotnet.exe", L"link.exe", L"testhost.exe", L"vbcscompiler.exe"}) {
      if (name == heavy) {
        std::string narrow;
        for (const wchar_t c : name) narrow.push_back(static_cast<char>(c));
        if (found.find(narrow) == std::string::npos) found += (found.empty() ? "" : "+") + narrow;
      }
    }
  }
  CloseHandle(snapshot);
  return found.empty() ? "none" : found;
}

double percentile(std::vector<double> v, double p) {
  std::sort(v.begin(), v.end());
  return v[(std::min)(v.size() - 1, static_cast<size_t>(p * static_cast<double>(v.size())))];
}
}  // namespace

TEST(GraphicsKeyPreview, RenderCostIsMeasuredWithAndWithoutTheLease) {
  GpuRig rig;
  ASSERT_NE(rig.compositor, nullptr);
  rig.width = 1920; rig.height = 1080;
  ASSERT_TRUE(rig.showInstance());
  ASSERT_TRUE(rig.waitUntilOnAir());
  int blockSeconds = 1, pairs = 1;
  if (const char* value = std::getenv("COREVIDEO_KEY_PREVIEW_COST_BLOCK_SECONDS")) blockSeconds = (std::max)(1, std::atoi(value));
  if (const char* value = std::getenv("COREVIDEO_KEY_PREVIEW_COST_PAIRS")) pairs = (std::max)(1, std::atoi(value));
  const int frames = blockSeconds * 60;
  for (const bool readback : {false, true}) {
    const char* mode = readback ? "gpu-inclusive(cpu-readback)" : "render-thread(skipCpuReadback)";
    std::vector<double> pairDeltas;
    for (int pair = 0; pair < pairs; ++pair) {
      double p99[2] = {0, 0};
      // Alternate which half goes first so a load trend cannot favour one side.
      const bool onFirst = (pair % 2) == 1;
      for (int half = 0; half < 2; ++half) {
        const bool leased = (half == 0) == onFirst;
        const auto loadBefore = heavyProcessesRunning();
        std::vector<double> samples;
        samples.reserve(static_cast<size_t>(frames));
        auto next = std::chrono::steady_clock::now();
        for (int i = 0; i < frames; ++i) {
          auto value = rig.plan(leased);
          value.skipCpuReadback = !readback;
          const auto start = std::chrono::steady_clock::now();
          rig.render(value);
          samples.push_back(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count());
          next += std::chrono::microseconds(16667);
          std::this_thread::sleep_until(next);
        }
        const auto loadAfter = heavyProcessesRunning();
        p99[leased ? 1 : 0] = percentile(samples, .99);
        std::printf("[key-preview-cost] mode=%s pair=%d lease=%s frames=%d p50=%.0fus p99=%.0fus max=%.0fus heavy-start=%s heavy-end=%s\n",
                    mode, pair, leased ? "on" : "off", frames, percentile(samples, .5), percentile(samples, .99),
                    percentile(samples, 1.0), loadBefore.c_str(), loadAfter.c_str());
      }
      pairDeltas.push_back(p99[1] - p99[0]);
      std::printf("[key-preview-cost] mode=%s pair=%d p99 delta(on-off)=%.0fus\n", mode, pair, p99[1] - p99[0]);
    }
    std::printf("[key-preview-cost] mode=%s pairs=%d median pair p99 delta=%.0fus min=%.0fus max=%.0fus\n", mode, pairs,
                percentile(pairDeltas, .5), percentile(pairDeltas, 0), percentile(pairDeltas, 1.0));
    std::fflush(stdout);
  }
}
#endif  // COREVIDEO_WITH_D3D11
