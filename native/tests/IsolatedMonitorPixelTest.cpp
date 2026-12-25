#include "GraphicsMotionFixture.h"
#include "modules/Sha256.h"
#include "modules/Interfaces.h"
#include "modules/DeliveryCounterPattern.h"
#include "modules/MultiviewEncodeTap.h"
#include "modules/MultiviewEncodeTapSet.h"
#include "compositor/AdvancedGrade.h"
#include "core/ComApartmentLifetime.h"
#include "graphics/GraphicsInstances.h"
#include <gtest/gtest.h>
#include <chrono>
#include <thread>
#include <cstdlib>
#include <future>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>

#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_D3D11
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include "compositor/ComPtrLite.h"
#include "modules/D3DVideoFrame.h"
#include "modules/CpuSourcePreparation.h"
#include "modules/CapturePresentationWindow.h"
#include "modules/D3D11CompositorTestSeams.h"
#include "compositor/ProgramSourcePlaceholder.h"
#include "compositor/CompositorLayout.h"

namespace {
using namespace corevideo::modules;

std::unique_ptr<ICompositor> isolatedCompositor(bool prepareCpuSources = false) {
  const char* raw = std::getenv("COREVIDEO_ISOLATE_MONITORS");
  const std::string previous = raw ? raw : "";
  _putenv_s("COREVIDEO_ISOLATE_MONITORS", "1");
  auto result = createD3D11Compositor(prepareCpuSources);
  _putenv_s("COREVIDEO_ISOLATE_MONITORS", previous.c_str());
  return result;
}

// Independently opens and consumes the exported pixels, rather than trusting
// the job's metadata or the compositor's submission counter.
template <typename Texture>
std::vector<uint32_t> consumeSamples(const Texture& exported, const std::vector<std::array<float,2>>& samples) {
  ComPtrLite<ID3D11Device> device;
  ComPtrLite<ID3D11DeviceContext> context;
  if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
      device.put(), nullptr, context.put()))) return {};
  const auto handle = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(
      std::stoull(exported.sharedHandleHex, nullptr, 16)));
  ComPtrLite<ID3D11Texture2D> texture, staging;
  ComPtrLite<IDXGIKeyedMutex> key;
  if (FAILED(device->OpenSharedResource(handle, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(texture.put()))) ||
      FAILED(texture->QueryInterface(__uuidof(IDXGIKeyedMutex), reinterpret_cast<void**>(key.put())))) return {};
  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0; desc.MiscFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  if (FAILED(device->CreateTexture2D(&desc, nullptr, staging.put())) || key->AcquireSync(1, 1000) != S_OK) return {};
  context->CopyResource(staging.get(), texture.get());
  context->Flush();
  key->ReleaseSync(0);
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (FAILED(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped))) return {};
  std::vector<uint32_t> pixels;
  for(const auto& xy:samples) {
    const auto* p = static_cast<const uint8_t*>(mapped.pData) +
        static_cast<size_t>(desc.Height * xy[1]) * mapped.RowPitch +
        static_cast<size_t>(desc.Width * xy[0]) * 4;
    pixels.push_back((uint32_t(p[3]) << 24) | (uint32_t(p[2]) << 16) | (uint32_t(p[1]) << 8) | p[0]);
  }
  context->Unmap(staging.get(), 0);
  return pixels;
}

template <typename Texture>
uint32_t consumeCenter(const Texture& exported, float x = .5f) {
  const auto pixels=consumeSamples(exported,{{x,.5f}});
  return pixels.empty() ? 0 : pixels[0];
}

MonitorRenderRequest requestAtSize(int size) {
  MonitorRenderRequest request;
  request.previewActive = request.multiviewActive = true;
  request.previewPlan.width = request.previewPlan.height = size;
  request.previewPlan.skipCpuReadback = true;
  CompositorRenderPlanLayer layer;
  layer.kind = "participant-video"; layer.participantId = "test";
  layer.sourceId = "test"; layer.layerId = "monitor:test";
  layer.rect = {0, 0, 1, 1}; layer.borderStyle = "none";
  request.previewPlan.layers.push_back(layer);
  request.multiviewPlan = request.programPlan = request.previewPlan;
  VideoFrame frame;
  frame.participantId = "test"; frame.frameId = 1;
  frame.width = frame.pixelWidth = frame.naturalWidth = 64;
  frame.height = frame.pixelHeight = frame.naturalHeight = 64;
  frame.pixelStride = 256;
  auto bytes = std::make_shared<std::vector<uint8_t>>(64 * 64 * 4);
  for (size_t i = 0; i < bytes->size(); i += 4) {
    (*bytes)[i] = 33; (*bytes)[i + 1] = 99; (*bytes)[i + 2] = 177; (*bytes)[i + 3] = 255;
  }
  frame.pixels = bytes;
  request.frames.push_back(frame);
  return request;
}
}


namespace {
GradePreviewSurface awaitGrade(ICompositor& compositor, MonitorRenderRequest request, const std::string& id, int64_t revision) {
  static std::atomic<int64_t> sequence{0};
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (std::chrono::steady_clock::now() < end) {
    request.sequence = ++sequence;
    compositor.submitGradePreviews(request);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    auto result = compositor.latestGradePreviews();
    if (!result) continue;
    for (const auto& surface : result->gradePreviews)
      if (surface.demand.instanceId == id && surface.demand.revision == revision &&
          (surface.status == "ready" || surface.status == "held") && !surface.texture.sharedHandleHex.empty()) return surface;
  }
  return {};
}
uint32_t previewCenter(const ProgramFrame& frame) {
  const auto& bytes = frame.preview.bgra;
  const auto at = ((frame.preview.height / 2) * frame.preview.width + frame.preview.width / 2) * 4;
  if (bytes.size() < static_cast<size_t>(at + 4)) return 0;
  return (uint32_t(bytes[at+3]) << 24) | (uint32_t(bytes[at+2]) << 16) | (uint32_t(bytes[at+1]) << 8) | bytes[at];
}
void gradePixelParity(bool i420, bool advanced = false, bool fullRange = true, bool bt601 = false) {
  auto compositor = isolatedCompositor(); ASSERT_TRUE(compositor != nullptr);
  ASSERT_TRUE(compositor->supportsGradePreview());
  auto request = requestAtSize(64); request.programPlan.skipCpuReadback = false;
  auto& source = request.frames.front(); source.sourceEpoch = 8; source.captureTimestamp100ns = 1234;
  if (i420) {
    source.pixels.reset(); source.pixelStride = 0;
    source.i420 = std::make_shared<std::vector<uint8_t>>(64*64*3/2, 110);
    source.i420Width = source.i420Height = 64; source.i420FullRange=fullRange;source.i420Bt601=bt601;
  }
  const auto neutral = previewCenter(compositor->render(request.programPlan, request.frames)); ASSERT_NE(neutral, 0u);
  request.previewActive = request.multiviewActive = false;
  CompositorColorGrade warm; warm.lut = "warm-film";
  if(advanced) {
    const corevideo::rpc::Json line=corevideo::rpc::Json::Array{corevideo::rpc::Json::Object{{"x",0},{"y",0}},corevideo::rpc::Json::Object{{"x",1},{"y",1}}};
    ASSERT_TRUE(readAdvancedGrade(corevideo::rpc::Json::Object{{"version",2},{"colorSpace","rec709-sdr"},
        {"operations",corevideo::rpc::Json::Array{corevideo::rpc::Json::Object{{"id","primary"},{"kind","primaries"},{"exposureStops",.5},
        {"curves",corevideo::rpc::Json::Array{line,line,line,line}}}}}},warm.advanced));
  }
  request.gradePreviews.push_back({"draft", "test", 1, warm});
  auto grade = awaitGrade(*compositor, request, "draft", 1);
  ASSERT_EQ(grade.demand.revision, 1); EXPECT_EQ(grade.sourceEpoch, 8u);
  EXPECT_EQ(grade.sourceFrameId, source.frameId); EXPECT_EQ(grade.captureTimestamp100ns, 1234);
  const auto pixel = consumeCenter(grade.texture); ASSERT_NE(pixel, 0u); EXPECT_NE(pixel, neutral);
  // Editing a private preview leaves Program unchanged.
  EXPECT_EQ(previewCenter(compositor->render(request.programPlan, request.frames)), neutral);
  request.programPlan.layers[0].hasColorGrade = true; request.programPlan.layers[0].colorGrade = warm;
  const auto applied = previewCenter(compositor->render(request.programPlan, request.frames));
  for (int shift : {0, 8, 16}) EXPECT_LE(std::abs(int((pixel >> shift) & 255) - int((applied >> shift) & 255)), 1);
  // A held source is regraded without changing its source frame identity.
  request.gradePreviews[0].revision = 2; request.gradePreviews[0].grade = {};
  grade = awaitGrade(*compositor, request, "draft", 2);
  ASSERT_EQ(grade.demand.revision, 2); EXPECT_EQ(grade.sourceFrameId, source.frameId);
  const auto reset = consumeCenter(grade.texture);
  for (int shift : {0, 8, 16}) EXPECT_LE(std::abs(int((reset >> shift) & 255) - int((neutral >> shift) & 255)), 1);
  // A second editor has its own export; its churn cannot prune the held first editor.
  request.gradePreviews.push_back({"other", "test", 1, warm});
  auto other = awaitGrade(*compositor, request, "other", 1);
  ASSERT_NE(other.texture.sharedHandleHex, grade.texture.sharedHandleHex);
  for (int revision = 2; revision < 38; ++revision) {
    request.gradePreviews[1].revision = revision;
    ASSERT_EQ(awaitGrade(*compositor, request, "other", revision).demand.revision, revision);
  }
  ASSERT_EQ(awaitGrade(*compositor, request, "draft", 2).demand.instanceId, "draft");
  request.frames.clear();
  grade = awaitGrade(*compositor, request, "draft", 2);
  ASSERT_EQ(grade.status, "held"); EXPECT_EQ(grade.sourceEpoch, 8u);
  compositor->submitGradePreviews({});
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < end) {
    auto latest = compositor->latestGradePreviews();
    if (latest && latest->gradePreviews.empty()) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_TRUE(compositor->latestGradePreviews()->gradePreviews.empty());
  EXPECT_EQ(compositor->gradePreviewDiagnostics().retainedInputs, 0u);
}
}
TEST(IsolatedMonitorPixels, CaptureClockRendersPublishedHeadPixelsDespiteLaggingIngest) {
  auto compositor = isolatedCompositor(); ASSERT_TRUE(compositor);
  const auto readyBy = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (compositor->monitorDiagnostics().readiness == "starting" && std::chrono::steady_clock::now() < readyBy)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  ASSERT_EQ(compositor->monitorDiagnostics().readiness, "ready");
  auto request = requestAtSize(128); request.multiviewActive = false; request.sequence = 1;
  auto first = request.frames.front(); first.pixels.reset();
  first.sourceEpoch = 7; first.frameId = 100; first.captureTimestamp100ns = 1000;
  first.i420Width = first.i420Height = 64; first.i420FullRange = true;
  auto low = std::make_shared<std::vector<uint8_t>>(64 * 64 * 3 / 2, 128);
  std::fill(low->begin(), low->begin() + 64 * 64, 40); first.i420 = low;
  auto current = first; current.frameId = 101; current.captureTimestamp100ns = 2000;
  auto high = std::make_shared<std::vector<uint8_t>>(*low);
  std::fill(high->begin(), high->begin() + 64 * 64, 150); current.i420 = high;
  auto window = std::make_shared<CapturePresentationWindow>(); window->configure(60, 1);
  window->publish(first); window->publish(current); first.capturePresentation = window;
  request.frames = {first};
  const auto anchor = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
  compositor->setProgramProductionTiming(0, anchor);
  std::shared_ptr<const MonitorRenderResult> result;
  uint32_t pixel = 0;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  do {
    compositor->submitMonitors(request);
    ++request.sequence;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    result = compositor->latestMonitors();
    if (result && result->preview.frameNumber >= 1 && !result->preview.sharedHandleHex.empty()) {
      pixel = consumeCenter(result->preview);
      if (pixel) break; // unavailable startup key is not a sampled image
    }
  } while (std::chrono::steady_clock::now() < deadline);
  ASSERT_TRUE(result); ASSERT_FALSE(result->preview.sharedHandleHex.empty());
  ASSERT_EQ(result->inputs.size(), 1u); EXPECT_EQ(result->inputs.front().frameId, 101);
  ASSERT_NE(pixel, 0u);
  std::fprintf(stderr, "[monitor-cadence-pixel] selected=%lld export=%lld pixel=%08x\n",
      static_cast<long long>(result->inputs.front().frameId), static_cast<long long>(result->preview.frameNumber), pixel);
  EXPECT_NEAR(pixel & 255, 150, 2);
}
// Rehearsal 2026-12-20: with isolated monitors (the app's default) the multiview is drawn by the
// monitor worker's own backend compositor, which never received the CVP Remote encode taps, so the
// remote video output waited forever for a picture ("no-multiview-picture") while the multiview
// rendered fine. The taps set on the compositor must reach whichever backend draws the multiview,
// and a tap that is replaced, cleared or outlived by its compositor must never keep advertising a
// shared texture (review of #1494).
namespace {
std::shared_ptr<MultiviewEncodeTap> enabledEncodeTap() {
  auto tap = std::make_shared<MultiviewEncodeTap>();
  tap->beginSession(); tap->fps.store(60); tap->enabled.store(true);
  return tap;
}
bool advertises(const MultiviewEncodeTap& tap) { return !tap.publication().sharedHandleHex.empty(); }
bool exporting(const MultiviewEncodeTap& tap) { return advertises(tap) && tap.submitted.load() > 0; }
template <typename Done>
bool waitUntil(Done done, std::chrono::milliseconds limit = std::chrono::seconds(3)) {
  const auto deadline = std::chrono::steady_clock::now() + limit;
  while (!done()) {
    if (std::chrono::steady_clock::now() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return true;
}
// Submits monitor batches (the backend draws the multiview) until `done` or the limit.
template <typename Done>
bool pumpMonitorsUntil(ICompositor& compositor, MonitorRenderRequest& request, Done done,
                       std::chrono::milliseconds limit = std::chrono::seconds(3)) {
  const auto deadline = std::chrono::steady_clock::now() + limit;
  while (!done()) {
    if (std::chrono::steady_clock::now() >= deadline) return false;
    compositor.submitMonitors(request);
    ++request.sequence;
    std::this_thread::sleep_for(std::chrono::milliseconds(16));
  }
  return true;
}
void pumpMonitors(ICompositor& compositor, MonitorRenderRequest& request, int batches) {
  for (int i = 0; i < batches; ++i) {
    compositor.submitMonitors(request);
    ++request.sequence;
    std::this_thread::sleep_for(std::chrono::milliseconds(16));
  }
}
}

TEST(IsolatedMonitorPixels, MultiviewEncodeTapPublishesFromTheMonitorBackend) {
  auto compositor = isolatedCompositor(); ASSERT_TRUE(compositor);
  ASSERT_TRUE(compositor->hasIsolatedMonitors());
  auto tap = enabledEncodeTap();
  auto lane2 = std::make_shared<MultiviewEncodeTap>();
  compositor->setMultiviewEncodeTap(tap);
  compositor->addMultiviewEncodeTap(lane2);
  auto request = requestAtSize(128); request.sequence = 1;
  // The shell's multiview export and the encoder export are both created off the worker's thread,
  // so wait for both rather than read the monitor result the moment the encoder publishes.
  const auto drewMultiview = [&] {
    const auto latest = compositor->latestMonitors();
    return latest && !latest->multiview.sharedHandleHex.empty();
  };
  const bool published = pumpMonitorsUntil(*compositor, request, [&] { return exporting(*tap) && drewMultiview(); });
  ASSERT_TRUE(drewMultiview()) << "the monitor worker never drew the multiview; the test proves nothing";
  EXPECT_GT(tap->passes.load(), 0u) << "the multiview backend never saw the encode tap";
  ASSERT_TRUE(published) << "no encoder export was published and fed within 3 s";
  EXPECT_EQ(tap->publication().width, 128);
  EXPECT_EQ(tap->liveExporters.load(), 1);
  // A disabled lane costs nothing: no pass, no export.
  EXPECT_EQ(lane2->passes.load(), 0u);
  EXPECT_EQ(lane2->liveExporters.load(), 0);
  EXPECT_FALSE(advertises(*lane2));
  // Lane 2 (addMultiviewEncodeTap) reaches the backend too, with its own export.
  lane2->beginSession(); lane2->fps.store(30); lane2->enabled.store(true);
  ASSERT_TRUE(pumpMonitorsUntil(*compositor, request, [&] { return exporting(*lane2); }))
      << "lane 2 never published from the monitor backend";
  EXPECT_NE(lane2->publication().sharedHandleHex, tap->publication().sharedHandleHex);
  EXPECT_EQ(lane2->liveExporters.load(), 1);
  // Disabled, the lane retires its export and withdraws the publication; lane 2 is untouched.
  tap->enabled.store(false);
  EXPECT_TRUE(pumpMonitorsUntil(*compositor, request, [&] { return !advertises(*tap) && tap->liveExporters.load() == 0; }))
      << "a disabled tap kept its export (live=" << tap->liveExporters.load() << ")";
  EXPECT_TRUE(advertises(*lane2));
  EXPECT_EQ(lane2->liveExporters.load(), 1);
}

// Review of #1494 (1): a replacement tap starts from a fresh lane: its own export, publication,
// sequence and counters, never the old tap's handle or drop counts.
TEST(IsolatedMonitorPixels, ReplacedEncodeTapGetsAFreshExportAndCounters) {
  auto compositor = isolatedCompositor(); ASSERT_TRUE(compositor);
  auto first = enabledEncodeTap();
  compositor->setMultiviewEncodeTap(first);
  auto request = requestAtSize(128); request.sequence = 1;
  ASSERT_TRUE(pumpMonitorsUntil(*compositor, request, [&] { return exporting(*first) && first->submitted.load() >= 3; }));
  auto second = enabledEncodeTap();
  compositor->setMultiviewEncodeTap(second);
  EXPECT_FALSE(advertises(*first)) << "a replaced tap kept advertising the old export";
  ASSERT_TRUE(pumpMonitorsUntil(*compositor, request, [&] { return exporting(*second); }))
      << "the new tap was never published (it inherited the old lane's published handle)";
  int64_t submittedAt = 0;
  EXPECT_TRUE(second->submitTime(0, submittedAt)) << "the new tap's sequence did not restart at 0";
  EXPECT_LE(second->unreadReplaced.load(), second->submitted.load()) << "the new tap inherited the old export's drop counts";
  EXPECT_TRUE(waitUntil([&] { return first->liveExporters.load() == 0; })) << "the old tap's export was never retired";
  EXPECT_EQ(second->liveExporters.load(), 1);
  EXPECT_FALSE(advertises(*first));
}

// Review of #1494 (2): clearing a tap retires the lane's export (it leaked until the backend died).
TEST(IsolatedMonitorPixels, ClearedEncodeTapRetiresItsExport) {
  auto compositor = isolatedCompositor(); ASSERT_TRUE(compositor);
  auto tap = enabledEncodeTap();
  compositor->setMultiviewEncodeTap(tap);
  auto request = requestAtSize(128); request.sequence = 1;
  ASSERT_TRUE(pumpMonitorsUntil(*compositor, request, [&] { return exporting(*tap); }));
  compositor->setMultiviewEncodeTap(nullptr);
  pumpMonitors(*compositor, request, 5);
  EXPECT_TRUE(waitUntil([&] { return tap->liveExporters.load() == 0; })) << "a cleared tap's export leaked";
  EXPECT_FALSE(advertises(*tap));
}

// Review of #1494 (3): a tap change while the monitors are idle (no batch to carry it) withdraws the
// old publication at once and retires the old export promptly.
TEST(IsolatedMonitorPixels, EncodeTapChangeWhileMonitorsIdleWithdrawsTheOldExport) {
  auto compositor = isolatedCompositor(); ASSERT_TRUE(compositor);
  auto first = enabledEncodeTap();
  auto lane2 = enabledEncodeTap();
  compositor->setMultiviewEncodeTap(first);
  compositor->addMultiviewEncodeTap(lane2);
  auto request = requestAtSize(128); request.sequence = 1;
  ASSERT_TRUE(pumpMonitorsUntil(*compositor, request, [&] { return exporting(*first) && exporting(*lane2); }));
  std::this_thread::sleep_for(std::chrono::milliseconds(100));  // the monitor worker is idle from here
  auto second = enabledEncodeTap();
  compositor->setMultiviewEncodeTap(second);
  EXPECT_FALSE(advertises(*first)) << "the replaced tap still advertised its export with the monitors idle";
  EXPECT_TRUE(waitUntil([&] { return first->liveExporters.load() == 0; }, std::chrono::seconds(1)))
      << "the replaced tap's export stayed alive while the monitors were idle";
  EXPECT_TRUE(advertises(*lane2)) << "an unchanged lane lost its publication";
  EXPECT_EQ(lane2->liveExporters.load(), 1);
}

// Review of #1494 (4): destroying the compositor (and with it the monitor backend) withdraws every
// publication it made, so a hub/SRT consumer never opens a dead handle.
TEST(IsolatedMonitorPixels, DestroyedCompositorWithdrawsEncodeTapPublications) {
  auto compositor = isolatedCompositor(); ASSERT_TRUE(compositor);
  auto tap = enabledEncodeTap();
  auto lane2 = enabledEncodeTap();
  compositor->setMultiviewEncodeTap(tap);
  compositor->addMultiviewEncodeTap(lane2);
  auto request = requestAtSize(128); request.sequence = 1;
  ASSERT_TRUE(pumpMonitorsUntil(*compositor, request, [&] { return exporting(*tap) && exporting(*lane2); }));
  compositor.reset();
  EXPECT_FALSE(advertises(*tap)) << "lane 1 still advertised a handle after its compositor died";
  EXPECT_FALSE(advertises(*lane2)) << "lane 2 still advertised a handle after its compositor died";
  EXPECT_EQ(tap->liveExporters.load(), 0);
  EXPECT_EQ(lane2->liveExporters.load(), 0);
}

// Review of #1494 (5): with isolated monitors the backend is the only compositor that exports a
// tap. A multiview pass on the owner must not export it too (two exporters flap the encoder).
TEST(IsolatedMonitorPixels, OwnerNeverExportsAnEncodeTapTheMonitorBackendOwns) {
  auto compositor = isolatedCompositor(); ASSERT_TRUE(compositor);
  auto tap = enabledEncodeTap();
  compositor->setMultiviewEncodeTap(tap);
  auto request = requestAtSize(128); request.sequence = 1;
  for (int i = 0; i < 10; ++i) {
    (void)compositor->renderMultiview(request.multiviewPlan, request.frames);
    std::this_thread::sleep_for(std::chrono::milliseconds(16));
  }
  EXPECT_EQ(tap->passes.load(), 0u) << "the owner exported a tap the isolated monitor backend owns";
  EXPECT_FALSE(advertises(*tap));
  EXPECT_EQ(tap->liveExporters.load(), 0);
  ASSERT_TRUE(pumpMonitorsUntil(*compositor, request, [&] { return exporting(*tap); }));
  const auto generation = tap->publication().generation;
  for (int i = 0; i < 10; ++i) {
    (void)compositor->renderMultiview(request.multiviewPlan, request.frames);
    pumpMonitors(*compositor, request, 1);
  }
  EXPECT_EQ(tap->publication().generation, generation) << "two compositors published to one tap";
  EXPECT_EQ(tap->liveExporters.load(), 1);
}

// Review of #1494 round 2 (1): the exporter follows each lane's assignment generation, not the tap's
// identity. A -> none -> A before the exporting thread adopts either change still starts the lane
// over, so A is published again. The inline compositor adopts only on its render thread, so this
// sequence is deterministic there.
namespace {
std::unique_ptr<ICompositor> inlineCompositor() {
  const char* raw = std::getenv("COREVIDEO_ISOLATE_MONITORS");
  const std::string previous = raw ? raw : "";
  _putenv_s("COREVIDEO_ISOLATE_MONITORS", "0");
  auto result = createD3D11Compositor(false);
  _putenv_s("COREVIDEO_ISOLATE_MONITORS", previous.c_str());
  return result;
}
template <typename Done>
bool renderInlineUntil(ICompositor& compositor, const MonitorRenderRequest& request, Done done,
                       std::chrono::milliseconds limit = std::chrono::seconds(3)) {
  const auto deadline = std::chrono::steady_clock::now() + limit;
  while (!done()) {
    if (std::chrono::steady_clock::now() >= deadline) return false;
    (void)compositor.render(request.programPlan, request.frames);
    (void)compositor.renderMultiview(request.multiviewPlan, request.frames);
    std::this_thread::sleep_for(std::chrono::milliseconds(16));
  }
  return true;
}
}

TEST(MultiviewEncodeTapLanes, ReassignedTapIsPublishedAgainBeforeTheExporterAdopts) {
  auto compositor = inlineCompositor(); ASSERT_TRUE(compositor);
  ASSERT_FALSE(compositor->hasIsolatedMonitors());
  auto tap = enabledEncodeTap();
  compositor->setMultiviewEncodeTap(tap);
  auto request = requestAtSize(128);
  ASSERT_TRUE(renderInlineUntil(*compositor, request, [&] { return exporting(*tap); }));
  compositor->setMultiviewEncodeTap(nullptr);
  compositor->setMultiviewEncodeTap(tap);  // no frame in between: the render thread sees only A -> A
  EXPECT_FALSE(advertises(*tap)) << "clearing the lane withdraws the tap's publication";
  EXPECT_TRUE(renderInlineUntil(*compositor, request, [&] { return advertises(*tap); }))
      << "a re-assigned tap was never published again (the exporter compared tap identity)";
  EXPECT_EQ(tap->liveExporters.load(), 1);
}

// Review of #1494 round 2 (2): a monitor backend that throws after claiming the encode taps releases
// the claim, so a rebuilt backend claims them and exports. Destroying it releases them again.
TEST(MultiviewEncodeTapLanes, BackendThatFailsAfterClaimingLetsARebuiltBackendExport) {
  auto taps = std::make_shared<MultiviewEncodeTapSet>();
  auto tap = enabledEncodeTap();
  (void)taps->assign(0, tap);
  failMonitorBackendsAfterClaimForTest(1);
  bool threw = false;
  try { (void)createD3D11MonitorBackendForTest(taps); } catch (const std::exception&) { threw = true; }
  EXPECT_TRUE(threw) << "the injected fault after claiming never fired; the test proves nothing";
  failMonitorBackendsAfterClaimForTest(0);
  auto backend = createD3D11MonitorBackendForTest(taps);
  ASSERT_TRUE(backend.compositor);
  auto request = requestAtSize(128);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (!exporting(*tap) && std::chrono::steady_clock::now() < deadline) {
    (void)backend.adoptEncodeTaps();
    (void)backend.compositor->renderMultiview(request.multiviewPlan, request.frames);
    std::this_thread::sleep_for(std::chrono::milliseconds(16));
  }
  EXPECT_TRUE(exporting(*tap)) << "the failed backend kept the taps claimed; the rebuilt backend could not export";
  EXPECT_EQ(tap->exporterStatus().state, MultiviewEncodeTap::Exporter::Ready);
  backend = {};
  EXPECT_FALSE(advertises(*tap)) << "a destroyed backend left its publication behind";
  EXPECT_EQ(tap->liveExporters.load(), 0);
  EXPECT_EQ(tap->exporterStatus().state, MultiviewEncodeTap::Exporter::None)
      << "nothing exports the tap any more, and its status must say so";
}

TEST(GradePreviewPixels, BgraDraftMatchesNativeProgramAndRetiresPrivateEditors) { gradePixelParity(false); }
TEST(GradePreviewPixels, I420DraftMatchesNativeProgramAndRetiresPrivateEditors) { gradePixelParity(true); }
TEST(GradePreviewPixels, AdvancedBgraDraftMatchesProgramAndHeldEdits) { gradePixelParity(false,true); }
TEST(GradePreviewPixels, AdvancedI420DraftMatchesProgramAndHeldEdits) { for(bool full:{false,true}) for(bool bt601:{false,true}) gradePixelParity(true,true,full,bt601); }
TEST(GradePreviewPixels, AdvancedCurvesPreserveChannelsAndNativeScopesHaveIndependentTap) {
  auto compositor=isolatedCompositor(); ASSERT_TRUE(compositor);
  auto request=requestAtSize(64); request.programPlan.skipCpuReadback=false;
  const auto points=[](float end) {return corevideo::rpc::Json::Array{
    corevideo::rpc::Json::Object{{"x",0},{"y",0}},corevideo::rpc::Json::Object{{"x",1},{"y",double(end)}}};};
  const corevideo::rpc::Json doc=corevideo::rpc::Json::Object{{"version",2},{"colorSpace","rec709-sdr"},{"operations",corevideo::rpc::Json::Array{
    corevideo::rpc::Json::Object{{"id","red-half"},{"kind","curves"},{"curves",corevideo::rpc::Json::Array{points(1),points(.5f),points(1),points(1)}}}}}};
  CompositorColorGrade grade;ASSERT_TRUE(readAdvancedGrade(doc,grade.advanced));
  request.programPlan.layers[0].hasColorGrade=true; request.programPlan.layers[0].colorGrade=grade;
  const auto pixel=previewCenter(compositor->render(request.programPlan,request.frames));
  EXPECT_LE(std::abs(int((pixel>>16)&255)-89),1); EXPECT_EQ((pixel>>8)&255,99u); EXPECT_EQ(pixel&255,33u);
  GradePreviewDemand demand{"advanced","test",1,grade};demand.scopesEnabled=true;request.gradePreviews.push_back(demand);
  GradePreviewSurface surface; const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(15);
  do {surface=awaitGrade(*compositor,request,"advanced",1); if(!surface.scopes.texture.sharedHandleHex.empty()) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(20));} while(std::chrono::steady_clock::now()<end);
  ASSERT_FALSE(surface.scopes.texture.sharedHandleHex.empty()); EXPECT_EQ(surface.scopes.sourceFrameId,request.frames[0].frameId);
  const auto monitor=consumeCenter(surface.texture);for(int shift:{0,8,16}) EXPECT_LE(std::abs(int((monitor>>shift)&255)-int((pixel>>shift)&255)),1);
  const auto redCode=(monitor>>16)&255;
  auto histogram=consumeCenter(surface.scopes.texture,(float(redCode)+.5f)/256.f/3.f);
  EXPECT_GT((histogram>>16)&255,128u);
  request.gradePreviews[0].revision=2;request.gradePreviews[0].scopesOriginal=true;
  do {surface=awaitGrade(*compositor,request,"advanced",2);if(surface.scopes.revision==2 && !surface.scopes.texture.sharedHandleHex.empty()) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(20));} while(std::chrono::steady_clock::now()<end);
  ASSERT_EQ(surface.scopes.revision,2); EXPECT_TRUE(surface.scopes.original);
  histogram=consumeCenter(surface.scopes.texture,(177.5f)/256.f/3.f);EXPECT_GT((histogram>>16)&255,128u);
  EXPECT_EQ(previewCenter(compositor->render(request.programPlan,request.frames)),pixel);
  compositor->submitGradePreviews({});
}

TEST(GradePreviewPixels, HistogramWaveformAndVectorscopeConsumeKnownNeutralRgbAndSkinPatches) {
  auto compositor=isolatedCompositor(); ASSERT_TRUE(compositor);
  auto request=requestAtSize(64);
  GradePreviewDemand demand{"scope-patches","test",1,{}};
  demand.scopesEnabled=true; demand.histogramMode=0; demand.waveformMode=0;
  request.gradePreviews.push_back(demand);
  const int patches[][3]={{0,0,0},{255,255,255},{128,128,128},
                         {255,0,0},{0,255,0},{0,0,255},{190,134,110}};
  int64_t revision=0;
  for(const auto& patch:patches) {
    auto pixels=std::make_shared<std::vector<uint8_t>>(64*64*4);
    for(size_t i=0;i<pixels->size();i+=4) {
      (*pixels)[i]=uint8_t(patch[2]); (*pixels)[i+1]=uint8_t(patch[1]);
      (*pixels)[i+2]=uint8_t(patch[0]); (*pixels)[i+3]=255;
    }
    request.frames[0].pixels=pixels; request.frames[0].frameId=++revision;
    request.gradePreviews[0].revision=revision;
    GradePreviewSurface surface;
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    do {
      surface=awaitGrade(*compositor,request,"scope-patches",revision);
      if(surface.scopes.revision==revision && !surface.scopes.texture.sharedHandleHex.empty()) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    } while(std::chrono::steady_clock::now()<deadline);
    ASSERT_EQ(surface.scopes.revision,revision);
    ASSERT_FALSE(surface.scopes.texture.sharedHandleHex.empty());
    // Independent Rec.709 equations predict the actual GPU density locations.
    const float r=patch[0]/255.f,g=patch[1]/255.f,b=patch[2]/255.f;
    const float luma=.2126f*r+.7152f*g+.0722f*b;
    const int histogramBin=std::min(255,int(luma*255));
    const int waveformBin=std::min(255,int(luma*255));
    const int cb=std::min(255,std::max(0,int(((b-luma)/1.8556f+.5f)*255)));
    const int cr=std::min(255,std::max(0,int(((r-luma)/1.5748f+.5f)*255)));
    const auto samples=consumeSamples(surface.scopes.texture,{
        {(histogramBin+.5f)/768.f,.5f},
        {.5f,1-(waveformBin+.5f)/256.f},
        {(2+(cb+.5f)/256.f)/3.f,1-(cr+.5f)/256.f}});
    ASSERT_EQ(samples.size(),3u);
    EXPECT_GT((samples[0]>>8)&255,180u);
    EXPECT_GT((samples[1]>>8)&255,240u);
    EXPECT_GT((samples[2]>>8)&255,240u);
    EXPECT_GT(samples[2]&255,150u);
  }
  compositor->submitGradePreviews({});
}

TEST(GradePreviewPixels, RoiSamplesOnlySelectedPixelsAndWaveformSpansSelectedRegion) {
  auto compositor=isolatedCompositor(); ASSERT_TRUE(compositor);
  auto request=requestAtSize(64);request.programPlan.skipCpuReadback=false;
  auto pixels=std::make_shared<std::vector<uint8_t>>(64*64*4,0);
  for(int y=0;y<64;++y) for(int x=0;x<64;++x) {
    const size_t i=(y*64+x)*4;(*pixels)[i+2]=x>=32?255:0;(*pixels)[i+3]=255;
  }
  request.frames[0].pixels=pixels;request.frames[0].frameId=500;
  const auto before=previewCenter(compositor->render(request.programPlan,request.frames));
  GradePreviewDemand demand{"roi-pixels","test",1,{}};demand.scopesEnabled=true;demand.histogramMode=demand.waveformMode=0;
  demand.scopeRoi={true,.75,.5,1./64,1./64,1};request.gradePreviews.push_back(demand);
  GradePreviewSurface surface;const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
  do { surface=awaitGrade(*compositor,request,"roi-pixels",1);if(surface.scopes.revision==1 && !surface.scopes.texture.sharedHandleHex.empty()) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(10)); } while(std::chrono::steady_clock::now()<deadline);
  ASSERT_EQ(surface.scopes.revision,1);ASSERT_FALSE(surface.scopes.texture.sharedHandleHex.empty());
  EXPECT_EQ(surface.scopes.roiPixels.width,1);EXPECT_EQ(surface.scopes.roiPixels.height,1);
  const auto samples=consumeSamples(surface.scopes.texture,{{54.5f/768,.5f},{.36f,1-54.5f/256},{.64f,1-54.5f/256},{.5f/768,.5f}});
  ASSERT_EQ(samples.size(),4u);EXPECT_GT((samples[0]>>8)&255,180u);
  EXPECT_GT((samples[1]>>8)&255,240u);EXPECT_GT((samples[2]>>8)&255,240u);EXPECT_LT((samples[3]>>8)&255,80u);
  EXPECT_EQ(previewCenter(compositor->render(request.programPlan,request.frames)),before);
  compositor->submitGradePreviews({});
}

TEST(GradePreviewPixels, CircleMaskExcludesCornerColorsFromAllThreeScopesWithoutChangingProgram) {
  auto compositor=isolatedCompositor();ASSERT_TRUE(compositor);auto request=requestAtSize(64);request.programPlan.skipCpuReadback=false;
  auto pixels=std::make_shared<std::vector<uint8_t>>(64*64*4,0);
  for(int y=0;y<64;++y) for(int x=0;x<64;++x) {
    const double nx=(x+.5)/32-1,ny=(y+.5)/32-1;const bool corner=nx*nx+ny*ny>1.08;
    const auto i=(y*64+x)*4;(*pixels)[i+1]=corner?0:255;(*pixels)[i+2]=corner?255:0;(*pixels)[i+3]=255;
  }
  request.frames[0].pixels=pixels;request.frames[0].frameId=501;
  const auto before=previewCenter(compositor->render(request.programPlan,request.frames));
  GradePreviewDemand demand{"circle-pixels","test",1,{}};demand.scopesEnabled=true;demand.scopeRoi.enabled=true;
  demand.histogramMode=demand.waveformMode=0;
  request.gradePreviews.push_back(demand);
  auto measure=[&](int revision,const std::string& shape) {
    request.gradePreviews[0].revision=revision;request.gradePreviews[0].scopeRoi.shape=shape;
    GradePreviewSurface surface;const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
    do {surface=awaitGrade(*compositor,request,"circle-pixels",revision);
      if(surface.scopes.revision==revision && !surface.scopes.texture.sharedHandleHex.empty()) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));} while(std::chrono::steady_clock::now()<deadline);
    EXPECT_EQ(surface.scopes.revision,revision);EXPECT_FALSE(surface.scopes.texture.sharedHandleHex.empty());
    const float redLuma=.2126f;const int cb=int(((-redLuma)/1.8556f+.5f)*255),cr=std::min(255,int(((1-redLuma)/1.5748f+.5f)*255));
    return consumeSamples(surface.scopes.texture,{{54.5f/768,.9f},{(1+.05f)/3,1-54.5f/256},{(2+(cb+.5f)/256)/3,1-(cr+.5f)/256}});
  };
  const auto rectangle=measure(1,"rectangle"),circle=measure(2,"circle");
  ASSERT_EQ(rectangle.size(),3u);ASSERT_EQ(circle.size(),3u);
  for(int i=0;i<3;++i) {
    std::fprintf(stderr,"[circle-mask-pixels] scope=%d rectangle=%u circle=%u\n",i,(rectangle[i]>>8)&255,(circle[i]>>8)&255);
    EXPECT_GT((rectangle[i]>>8)&255,30u);EXPECT_LT((circle[i]>>8)&255,30u);
  }
  EXPECT_EQ(previewCenter(compositor->render(request.programPlan,request.frames)),before);compositor->submitGradePreviews({});
}

TEST(GradePreviewPixels, LowerThirdDraftUsesNativeRasterWithoutChangingProgram) {
  auto compositor=isolatedCompositor();ASSERT_TRUE(compositor);auto request=requestAtSize(64);request.programPlan.skipCpuReadback=false;
  const auto before=previewCenter(compositor->render(request.programPlan,request.frames));
  GradePreviewDemand demand{"appearance","preview:lower-third",1,{}};CompositorOverlayContent overlay;
  overlay.appearance.enabled=true;overlay.appearance.showLogo=false;overlay.appearance.backgroundOpacity=1;
  overlay.appearance.backgroundColor="#FF0000";overlay.text="Example guest";overlay.title="Producer";demand.lowerThirdPreview=overlay;
  request.gradePreviews.push_back(demand);const auto surface=awaitGrade(*compositor,request,"appearance",1);
  ASSERT_FALSE(surface.texture.sharedHandleHex.empty());
  const auto samples=consumeSamples(surface.texture,{{.6f,.9f}});ASSERT_EQ(samples.size(),1u);
  const auto pixel=samples[0];EXPECT_GT((pixel>>16)&255,220u);EXPECT_LT((pixel>>8)&255,20u);
  EXPECT_EQ(previewCenter(compositor->render(request.programPlan,request.frames)),before);compositor->submitGradePreviews({});
}

TEST(GradePreviewPixels, DeclarativeDraftAndCompareProduceIndependentNativePixelsWithoutCueOrProgramMutation) {
  using J = corevideo::rpc::Json;
  corevideo::graphics::GraphicsInstances graphics{"private-preview-core"};
  const auto untouched = graphics.snapshot().stringify();
  auto compositor = isolatedCompositor(); ASSERT_TRUE(compositor);
  auto request = requestAtSize(64); request.programPlan.skipCpuReadback = false;
  const auto before = previewCenter(compositor->render(request.programPlan, request.frames));
  const auto sample = [&](const char* plate, int revision) {
    auto content = graphics.authoringPreview(J::Object{{"templateId", "corporate-lower-third"}, {"templateVersion", 1},
        {"fields", J::Object{{"name", "Private native — 日本語"}, {"title", ""}}},
        {"style", J::Object{{"backgroundColor", plate}, {"backgroundOpacity", 1}}}});
    ASSERT_TRUE(content.has_value());
    GradePreviewDemand demand{"declarative-authoring", "preview:lower-third", revision, {}};
    demand.lowerThirdPreview = *content; demand.lowerThirdPreviewSignature = plate;
    request.gradePreviews = {demand};
    const auto surface = awaitGrade(*compositor, request, demand.instanceId, revision);
    ASSERT_FALSE(surface.texture.sharedHandleHex.empty());
    const auto pixels = consumeSamples(surface.texture, {{.5f, .9f}});
    ASSERT_EQ(1u, pixels.size());
    return pixels[0];
  };
  const auto red = sample("#FF0000", 1), green = sample("#00FF00", 2);
  EXPECT_GT((red >> 16) & 255, 220u); EXPECT_LT((red >> 8) & 255, 30u);
  EXPECT_GT((green >> 8) & 255, 220u); EXPECT_LT((green >> 16) & 255, 30u);
  EXPECT_NE(red, green);
  EXPECT_EQ(before, previewCenter(compositor->render(request.programPlan, request.frames)));
  EXPECT_EQ(untouched, graphics.snapshot().stringify()); EXPECT_FALSE(graphics.hasCue());
  compositor->submitGradePreviews({});
}

TEST(GradePreviewPixels, SceneRehearsalShowsRoutedVideoItsGraphicsAndThePrivateDraftOnce) {
  using J = corevideo::rpc::Json;
  corevideo::graphics::GraphicsInstances graphics{"rehearsal"};
  const auto untouched = graphics.snapshot().stringify();
  auto compositor = isolatedCompositor();
  ASSERT_TRUE(compositor);
  auto request = requestAtSize(64);
  request.programPlan.skipCpuReadback = false;
  const auto program = previewCenter(compositor->render(request.programPlan, request.frames));
  request.previewPlan.width = 1280; request.previewPlan.height = 720;
  request.previewPlan.sceneId = "panel";
  CompositorRenderPlanLayer plate;
  plate.kind = "background"; plate.hasFillColor = true;
  plate.graphicsInstanceId = "playlist-question"; plate.layerId = "old-card";
  plate.rect = {.05f, .1f, .3f, .3f}; plate.fillColor = "#FF00FF"; plate.order = 5;
  request.previewPlan.layers.push_back(plate);
  plate.graphicsInstanceId = "playlist-question-copy"; plate.layerId = "other-graphic";
  plate.rect = {.65f, .1f, .3f, .3f}; plate.fillColor = "#00FF00"; plate.order = 6;
  request.previewPlan.layers.push_back(plate);
  auto overlay = graphics.authoringPreview(J::Object{{"templateId", "corporate-lower-third"}, {"templateVersion", 1},
      {"fields", J::Object{{"name", "Private rehearsal"}, {"title", ""}}},
      {"style", J::Object{{"backgroundColor", "#FF0000"}, {"backgroundOpacity", 1}}}});
  ASSERT_TRUE(overlay.has_value());
  GradePreviewDemand demand{"rehearsal-test", "preview:lower-third", 1, {}};
  demand.lowerThirdPreview = *overlay; demand.rehearsalReplace = {"playlist-question"};
  request.gradePreviews = {demand};
  const auto result = awaitGrade(*compositor, request, demand.instanceId, 1);
  ASSERT_FALSE(result.texture.sharedHandleHex.empty());
  const auto pixels = consumeSamples(result.texture, {{.15f,.2f}, {.75f,.2f}, {.5f,.90f}});
  ASSERT_EQ(3u, pixels.size());
  EXPECT_EQ(program, pixels[0]); // actual camera where the superseded card used to be
  EXPECT_GT((pixels[1] >> 8) & 255, 230u); EXPECT_LT((pixels[1] >> 16) & 255, 25u);
  EXPECT_GT((pixels[2] >> 16) & 255, 220u); EXPECT_LT((pixels[2] >> 8) & 255, 30u);
  EXPECT_EQ(program, previewCenter(compositor->render(request.programPlan, request.frames)));
  EXPECT_EQ(untouched, graphics.snapshot().stringify());
  compositor->submitGradePreviews({});
}

TEST(GradePreviewPixels, SceneRehearsalReusesCameraTexturesAndReleasesDepartedSources) {
  auto compositor = isolatedCompositor();
  ASSERT_TRUE(compositor);
  auto request = requestAtSize(64);
  request.multiviewActive = false;
  auto secondCamera = request.frames.front();
  secondCamera.participantId = "panelist";
  secondCamera.pixels.reset();
  secondCamera.i420Width = secondCamera.i420Height = 64;
  secondCamera.i420 = std::make_shared<std::vector<uint8_t>>(64 * 64 * 3 / 2, 110);
  request.frames.push_back(secondCamera);
  auto secondTile = request.previewPlan.layers.front();
  secondTile.participantId = secondTile.sourceId = "panelist";
  secondTile.layerId = "panelist-tile";
  secondTile.rect = {.5f, 0, .5f, 1};
  request.previewPlan.layers.front().rect.width = .5f;
  request.previewPlan.layers.push_back(secondTile);
  GradePreviewDemand demand{"rehearsal-textures", "preview:lower-third", 0, {}};
  demand.lowerThirdPreview.emplace();
  demand.lowerThirdPreview->text = "Private editor";
  demand.rehearsalReplace.emplace();
  request.gradePreviews = {demand};

  const auto check = [&](uint64_t creates, uint64_t uploads) {
    const auto revision = ++request.gradePreviews.front().revision;
    ASSERT_FALSE(awaitGrade(*compositor, request, demand.instanceId, revision).texture.sharedHandleHex.empty());
    const auto result = compositor->latestGradePreviews();
    ASSERT_TRUE(result);
    EXPECT_EQ(creates, result->sourceTextureCreates);
    EXPECT_EQ(uploads, result->sourceTextureUploads);
  };
  check(2, 2);
  check(2, 2); // A held BGRA and I420 camera both reuse their uploaded frames.
  ++request.frames.back().frameId;
  check(2, 3);
  ++request.frames.back().sourceEpoch; // A restarted source may reuse frame IDs and buffer addresses.
  check(2, 4);
  request.previewPlan.layers.pop_back();
  check(2, 4); // The source is still available but no longer routed in the scene.
  request.previewPlan.layers.push_back(secondTile);
  check(3, 5);
  compositor->submitGradePreviews({});
}

TEST(GradePreviewPixels, ScratchLayerEditsProducePrivateNativePixelsWithoutInstallingOrChangingProgram) {
  using J=corevideo::rpc::Json; corevideo::graphics::GraphicsInstances graphics{"scratch-core"};const auto unchanged=graphics.snapshot().stringify();
  auto compositor=isolatedCompositor();ASSERT_TRUE(compositor);auto request=requestAtSize(64);request.programPlan.skipCpuReadback=false;
  const auto before=previewCenter(compositor->render(request.programPlan,request.frames));
  const auto sample=[&](const char* fill,int revision) {
    auto document=corevideo::graphics::GraphicsTemplate::corporateLowerThird()->document().asObject();auto layers=document["layers"].asArray();auto plate=layers[0].asObject();plate["fill"]=fill;layers[0]=plate;document["layers"]=layers;
    const auto manifest=J(document).stringify();const auto digest=corevideo::modules::hashing::sha256(reinterpret_cast<const uint8_t*>(manifest.data()),manifest.size());
    std::string hash;static constexpr char hex[]="0123456789abcdef";for(auto b:digest) {hash+=hex[b>>4];hash+=hex[b&15];}
    auto overlay=graphics.authoringPreview(J::Object{{"templateId","corporate-lower-third"},{"templateVersion",1},{"fields",J::Object{{"name","Private"},{"title",""}}},{"scratch",J::Object{{"manifest",manifest},{"hash",hash}}}});ASSERT_TRUE(overlay);
    GradePreviewDemand demand{"scratch-authoring","preview:lower-third",revision,{}};demand.lowerThirdPreview=*overlay;demand.lowerThirdPreviewSignature=hash;request.gradePreviews={demand};
    auto surface=awaitGrade(*compositor,request,demand.instanceId,revision);ASSERT_FALSE(surface.texture.sharedHandleHex.empty());return consumeSamples(surface.texture,{{.5f,.9f}})[0];
  };
  const auto red=sample("#FF0000",1),green=sample("#00FF00",2);
  EXPECT_GT((red>>16)&255,220u);EXPECT_LT((red>>8)&255,30u);EXPECT_GT((green>>8)&255,220u);EXPECT_LT((green>>16)&255,30u);
  EXPECT_EQ(before,previewCenter(compositor->render(request.programPlan,request.frames)));EXPECT_EQ(unchanged,graphics.snapshot().stringify());compositor->submitGradePreviews({});
}

TEST(GradePreviewPixels, PrivatePreviewPlaysLayerMotionWithoutTouchingProgram) {
  using namespace corevideo;
  auto compositor = isolatedCompositor();
  ASSERT_TRUE(compositor);
  auto request = requestAtSize(64);
  request.programPlan.skipCpuReadback = false;
  const auto before = previewCenter(compositor->render(request.programPlan, request.frames));
  graphics::GraphicsInstances instances{"private-motion"};
  const auto unchanged = instances.snapshot().stringify();
  auto input = std::make_shared<graphics::GraphicsTemplateInput>();
  std::string error;
  input->definition = graphics::GraphicsTemplate::load(graphics::test::motionFixture("bar-first.json"), error);
  ASSERT_TRUE(input->definition) << error;
  input->fields = input->definition->defaultFields();
  input->brand = graphics::test::motionBrand();
  input->placement = input->definition->defaultPlacement();
  CompositorOverlayContent overlay;
  overlay.appearance.enabled = true;
  overlay.graphicsTemplate = std::move(input);
  overlay.graphicsMotion = graphics::GraphicsMotionState{graphics::GraphicsMotionPhase::Settled, 0,
      {"fade","left","ease-out",250},{"fade","left","ease-in",200}};
  const auto sample = [&](const char* mode, double elapsed, int revision) {
    GradePreviewDemand demand{"private-motion", "preview:lower-third", revision, {}};
    demand.lowerThirdPreview = overlay;
    demand.playMode = mode;
    demand.playElapsedMs = elapsed;
    request.gradePreviews = {demand};
    const auto surface = awaitGrade(*compositor, request, demand.instanceId, revision);
    ASSERT_FALSE(surface.texture.sharedHandleHex.empty());
    const auto pixels = consumeSamples(surface.texture, {{.46f,.94f}});
    ASSERT_EQ(1u, pixels.size());
    return pixels[0];
  };
  const auto early = sample("in", 100, 1);
  EXPECT_NE(early, sample("in", 600, 2));
  EXPECT_EQ(early, sample("out", 700, 3));
  EXPECT_EQ(before, previewCenter(compositor->render(request.programPlan, request.frames)));
  EXPECT_EQ(unchanged, instances.snapshot().stringify());
  compositor->submitGradePreviews({});
}

// P5: a reveal's leading edge is a feather ramp drawn by the overlay shader,
// not a hard scissor. Fixture invariant (reveal-plate.json): a 1060x168 red
// plate at x 96 / 1920 reveals from the left over 1000 ms, linear, feather 200.
// At 500 ms its lead is at plate x 630 (normalized 0.378) and the ramp starts
// at plate x 430 (0.274), so 0.15 is fully covered, 0.326 is mid-ramp and
// 0.45 is not yet revealed.
TEST(GradePreviewPixels, RevealFeatherRampsCoverageAcrossItsLeadingEdge) {
  using namespace corevideo;
  auto compositor = isolatedCompositor();
  ASSERT_TRUE(compositor);
  auto request = requestAtSize(64);
  request.programPlan.skipCpuReadback = false;
  auto input = std::make_shared<graphics::GraphicsTemplateInput>();
  std::string error;
  input->definition = graphics::GraphicsTemplate::load(graphics::test::motionFixture("reveal-plate.json"), error);
  ASSERT_TRUE(input->definition) << error;
  if (!input->definition) return;
  input->fields = input->definition->defaultFields();
  input->brand = graphics::test::motionBrand();
  input->placement = input->definition->defaultPlacement();
  CompositorOverlayContent overlay;
  overlay.appearance.enabled = true;
  overlay.graphicsTemplate = std::move(input);
  overlay.graphicsMotion = graphics::GraphicsMotionState{graphics::GraphicsMotionPhase::Settled, 0,
      {"fade","left","ease-out",250},{"fade","left","ease-in",200}};
  // Samples {0.15, 0.326, 0.45} at y 0.9 with the move at `elapsed` ms.
  const auto sample = [&](double elapsed, int revision) {
    GradePreviewDemand demand{"private-reveal", "preview:lower-third", revision, {}};
    demand.lowerThirdPreview = overlay;
    demand.playMode = "in";
    demand.playElapsedMs = elapsed;
    request.gradePreviews = {demand};
    const auto surface = awaitGrade(*compositor, request, demand.instanceId, revision);
    EXPECT_FALSE(surface.texture.sharedHandleHex.empty());
    if (surface.texture.sharedHandleHex.empty()) return std::vector<uint32_t>{};
    return consumeSamples(surface.texture, {{.15f, .9f}, {.326f, .9f}, {.45f, .9f}});
  };
  const auto red = [](uint32_t argb) { return int((argb >> 16) & 255); };
  const auto blank = sample(0, 1);      // nothing revealed yet: the bare background
  const auto half = sample(500, 2);
  const auto whole = sample(1000, 3);   // settled: the whole plate
  ASSERT_EQ(3u, blank.size());
  ASSERT_EQ(3u, half.size());
  ASSERT_EQ(3u, whole.size());
  if (blank.size() != 3 || half.size() != 3 || whole.size() != 3) return;
  EXPECT_GT(red(whole[1]), 220) << std::hex << whole[1];
  EXPECT_GT(red(whole[1]) - red(blank[1]), 100) << "plate and background must differ for the ramp to be measurable";
  EXPECT_EQ(whole[0], half[0]) << "behind the ramp the plate is fully covered: " << std::hex << half[0];
  EXPECT_EQ(blank[2], half[2]) << "past the lead nothing is drawn: " << std::hex << half[2];
  // Mid-ramp coverage is near half: well inside (25%, 75%) of the way from blank to whole.
  // A hard edge (no feather) would draw the whole plate colour here.
  const int none = red(blank[1]), full = red(whole[1]), mid = red(half[1]);
  EXPECT_GT(mid, none + (full - none) / 4) << std::hex << half[1];
  EXPECT_LT(mid, none + 3 * (full - none) / 4) << std::hex << half[1];
  compositor->submitGradePreviews({});
}

TEST(AdvancedGradePixels, ExposurePrimariesStackOrderLutDomainAndGlobalIntensityHaveIndependentExpectedValues) {
  auto compositor=isolatedCompositor(); ASSERT_TRUE(compositor);
  auto request=requestAtSize(64);request.programPlan.skipCpuReadback=false;
  using J=corevideo::rpc::Json;
  const J::Array line{J::Object{{"x",0},{"y",0}},J::Object{{"x",1},{"y",1}}};
  const J::Array curves{line,line,line,line};
  auto primary=J::Object{{"id","primary"},{"kind","primaries"},{"curves",curves},{"exposureStops",1}};
  auto half=J::Object{{"id","half"},{"kind","curves"},{"curves",J::Array{line,
      J::Array{J::Object{{"x",0},{"y",0}},J::Object{{"x",1},{"y",.5}}},line,line}}};
  auto render=[&](J::Array operations,float intensity=1,float legacyExposure=0,bool bypass=false) {
    CompositorColorGrade grade; grade.exposure=legacyExposure;
    ASSERT_TRUE(readAdvancedGrade(J::Object{{"version",2},{"colorSpace","rec709-sdr"},{"operations",operations},
        {"intensity",double(intensity)},{"bypass",bypass}},grade.advanced));
    request.programPlan.layers[0].hasColorGrade=true; request.programPlan.layers[0].colorGrade=grade;
    return previewCenter(compositor->render(request.programPlan,request.frames));
  };
  // Independent Rec.709 transfer reference, never calls the production translator.
  const auto exposure=[](double encoded) {double l=encoded<.081?encoded/4.5:std::pow((encoded+.099)/1.099,1/.45);
    l*=2;return std::clamp(l<.018?4.5*l:1.099*std::pow(l,.45)-.099,0.,1.);};
  const auto code=[](uint32_t p,int shift){return int((p>>shift)&255);};
  const auto check=[&](uint32_t pixel,int shift,double expected){EXPECT_LE(std::abs(code(pixel,shift)-int(std::round(expected*255))),1);};
  auto pixel=render({primary});for(auto [shift,value]:{std::pair{0,33},std::pair{8,99},std::pair{16,177}}) check(pixel,shift,exposure(value/255.));
  pixel=render({primary,half});check(pixel,16,exposure(177/255.)*.5);
  const auto reverse=render({half,primary});check(reverse,16,exposure(177/255.*.5)); EXPECT_NE(code(pixel,16),code(reverse,16));
  primary["exposureStops"]=0;primary["saturation"]=0;
  pixel=render({primary}); const double luma=(.2126*177+.7152*99+.0722*33)/255.;for(int shift:{0,8,16}) check(pixel,shift,luma);
  // An empty advanced stack still controls legacy intensity and bypass.
  pixel=render({},0,20);check(pixel,16,177/255.);check(pixel,8,99/255.);
  pixel=render({},1,20,true);check(pixel,16,177/255.);check(pixel,8,99/255.);
  // 2^3 RGB-red-fastest cube, explicit domain, asymmetric output catches axis swaps.
  std::string text="LUT_3D_SIZE 2\nDOMAIN_MIN 0 0 0\nDOMAIN_MAX 2 2 2\n";
  for(int b=0;b<2;++b) for(int g=0;g<2;++g) for(int r=0;r<2;++r) text+=std::to_string(b)+" "+std::to_string(r)+" "+std::to_string(g)+"\n";
  const auto digest=hashing::sha256(reinterpret_cast<const uint8_t*>(text.data()),text.size());
  std::ostringstream hash;hash<<std::hex<<std::setfill('0');for(auto b:digest) hash<<std::setw(2)<<int(b);
  auto cube=parseGradeCube(text,hash.str());ASSERT_TRUE(cube);
  const J::Object lut{{"id","cube"},{"kind","cube"},{"curves",curves},{"cubeText",text},{"cubeSha256",cube->hash}};
  pixel=render({lut});check(pixel,16,33/255./2);check(pixel,8,177/255./2);check(pixel,0,99/255./2);
}

TEST(PreparedSourcePixels, BgraGpuViewKeepsCpuI420ForIsoWithoutSelectingYuvShader) {
  const char* gpuRaw = std::getenv("COREVIDEO_GPU_CAPTURE");
  const std::string gpuPrevious = gpuRaw ? gpuRaw : "";
  const char* monitorRaw = std::getenv("COREVIDEO_ISOLATE_MONITORS");
  const std::string monitorPrevious = monitorRaw ? monitorRaw : "";
  _putenv_s("COREVIDEO_GPU_CAPTURE", "1");
  _putenv_s("COREVIDEO_ISOLATE_MONITORS", "0");
  auto compositor = createD3D11Compositor();
  _putenv_s("COREVIDEO_GPU_CAPTURE", gpuPrevious.c_str());
  _putenv_s("COREVIDEO_ISOLATE_MONITORS", monitorPrevious.c_str());
  ASSERT_TRUE(compositor != nullptr);
  ComPtrLite<ID3D11Device> producer;
  ComPtrLite<ID3D11DeviceContext> context;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
      producer.put(), nullptr, context.put())));
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = desc.Height = 64; desc.MipLevels = desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = D3D11_BIND_RENDER_TARGET;
  ComPtrLite<ID3D11Texture2D> texture;
  ComPtrLite<ID3D11RenderTargetView> target;
  ASSERT_TRUE(SUCCEEDED(producer->CreateTexture2D(&desc, nullptr, texture.put())));
  ASSERT_TRUE(SUCCEEDED(producer->CreateRenderTargetView(texture.get(), nullptr, target.put())));
  const float red[] = {201.f / 255, 0, 0, 1};
  context->ClearRenderTargetView(target.get(), red);
  D3DVideoFramePool pool;
  ASSERT_TRUE(pool.initialize(producer.get(), 64, 64, 1));
  const int slot = pool.beginCopy(context.get(), texture.get());
  ASSERT_GE(slot, 0); context->Flush();
  auto request = requestAtSize(64);
  auto& frame = request.frames.front();
  frame.pixels.reset(); frame.pixelWidth = frame.pixelHeight = frame.pixelStride = 0;
  // Deliberately different representations prove both shader selection and
  // export sizing use the admitted GPU view. CPU planes must remain available.
  auto cpu = std::make_shared<std::vector<uint8_t>>(128 * 128 * 3 / 2, 128);
  frame.i420 = cpu; frame.i420Width = frame.i420Height = 128;
  frame.sourceEpoch = 7; frame.frameId = 19; frame.captureTimestamp100ns = 123456;
  const auto readyBy = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!(frame.gpuPixels = pool.completed(context.get(), slot)) && std::chrono::steady_clock::now() < readyBy)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  ASSERT_TRUE(frame.gpuPixels != nullptr);
  auto plan = request.programPlan; plan.skipCpuReadback = false;
  auto result = compositor->render(plan, request.frames);
  ASSERT_FALSE(result.preview.bgra.empty());
  const size_t center = (result.preview.height / 2 * result.preview.width + result.preview.width / 2) * 4;
  EXPECT_EQ(result.preview.bgra[center], 0);
  EXPECT_EQ(result.preview.bgra[center + 1], 0);
  EXPECT_NEAR(result.preview.bgra[center + 2], 201, 1);
  uint32_t exportedPixel = 0;
  const auto exportBy = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  do {
    result = compositor->render(plan, request.frames);
    if (!result.participantSharedTextures.empty()) {
      const auto& source = result.participantSharedTextures.front();
      EXPECT_EQ(source.width, 64); EXPECT_EQ(source.height, 64);
      ProgramFrameSharedTexture exported;
      exported.sharedHandleHex = source.sharedHandleHex;
      exportedPixel = consumeCenter(exported);
    }
    if (exportedPixel != 0xffc90000u) std::this_thread::sleep_for(std::chrono::milliseconds(2));
  } while (exportedPixel != 0xffc90000u && std::chrono::steady_clock::now() < exportBy);
  EXPECT_EQ(exportedPixel, 0xffc90000u);
  auto gpuOnly = frame;
  gpuOnly.i420.reset(); gpuOnly.i420Width = gpuOnly.i420Height = 0;
  ++gpuOnly.frameId;
  result = compositor->render(plan, {gpuOnly});
  ASSERT_FALSE(result.preview.bgra.empty());
  EXPECT_NEAR(result.preview.bgra[center + 2], 201, 1);
  exportedPixel = 0;
  const auto gpuOnlyBy = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  do {
    result = compositor->render(plan, {gpuOnly});
    if (!result.participantSharedTextures.empty()) {
      const auto& source = result.participantSharedTextures.front();
      EXPECT_EQ(source.width, 64); EXPECT_EQ(source.height, 64);
      ProgramFrameSharedTexture exported;
      exported.sharedHandleHex = source.sharedHandleHex;
      exportedPixel = consumeCenter(exported);
    }
    if (exportedPixel != 0xffc90000u) std::this_thread::sleep_for(std::chrono::milliseconds(2));
  } while (exportedPixel != 0xffc90000u && std::chrono::steady_clock::now() < gpuOnlyBy);
  EXPECT_EQ(exportedPixel, 0xffc90000u);
  EXPECT_EQ(compositor->sourceTexStats().cachedUploads, 0u);
  EXPECT_EQ(compositor->sourceTexStats().scratchUploads, 0u);
  EXPECT_EQ(frame.i420, cpu); EXPECT_EQ(frame.sourceEpoch, 7u);
  EXPECT_EQ(frame.frameId, 19); EXPECT_EQ(frame.captureTimestamp100ns, 123456);
  // An image without an imported consumer view must keep the legacy CPU
  // fallback usable. The shader follows what was actually admitted.
  auto unavailable = std::make_shared<GpuVideoFrame>();
  unavailable->width = unavailable->height = 64;
  auto fallback = frame; fallback.gpuPixels = unavailable; ++fallback.frameId;
  result = compositor->render(plan, {fallback});
  ASSERT_FALSE(result.preview.bgra.empty());
  for (size_t channel = 0; channel < 3; ++channel)
    EXPECT_NEAR(result.preview.bgra[center + channel], 128, 12);
  EXPECT_EQ(compositor->sourceTexStats().cachedUploads, 1u);
}

// #1562 (owner report 2026-12-24 16:20). Program draws a source only from its
// own prepared view; the isolated Preview owner uploads the CPU frame itself.
namespace {
struct ProgramFaultReset {
  ~ProgramFaultReset() { corevideo::compositor::clearProgramSourcePreparationFaultsForTest(); }
};
uint32_t programPixel(const ProgramFrame& frame, float x, float y) {
  const auto& p = frame.preview;
  if (p.width <= 0 || p.height <= 0) return 0;
  const int px = std::clamp(static_cast<int>(p.width * x), 0, p.width - 1);
  const int py = std::clamp(static_cast<int>(p.height * y), 0, p.height - 1);
  const size_t at = (static_cast<size_t>(py) * p.width + px) * 4;
  return (uint32_t(p.bgra[at + 3]) << 24) | (uint32_t(p.bgra[at + 2]) << 16) | (uint32_t(p.bgra[at + 1]) << 8) | p.bgra[at];
}
// Pixels in the placeholder label band (bottom 8%, left 90%) unlike `expected`.
int programLabelPixelsUnlike(const ProgramFrame& frame, uint32_t expected) {
  int unlike = 0;
  for (float y = .93f; y < 1.f; y += .01f)
    for (float x = .01f; x < .9f; x += .01f)
      if (programPixel(frame, x, y) != expected) ++unlike;
  return unlike;
}
std::shared_ptr<const MonitorRenderResult> awaitPreview(ICompositor& compositor, MonitorRenderRequest& request, int64_t& sequence) {
  std::shared_ptr<const MonitorRenderResult> result;
  const auto first = sequence + 1;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  do {
    request.sequence = ++sequence; compositor.submitMonitors(request);
    std::this_thread::sleep_for(std::chrono::milliseconds(5)); result = compositor.latestMonitors();
  } while ((!result || result->preview.sharedHandleHex.empty() || result->preview.frameNumber < first) &&
      std::chrono::steady_clock::now() < deadline);
  return result;
}
constexpr uint32_t kSourceColour = 0xffb16321u;  // requestAtSize's BGRA bytes 33, 99, 177
// The label text rasters on the overlay preparation owner; render until it lands.
ProgramFrame renderUntilLabelled(ICompositor& compositor, const CompositorRenderPlan& plan, const std::vector<VideoFrame>& frames) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  for (;;) {
    auto frame = compositor.render(plan, frames);
    if (programLabelPixelsUnlike(frame, corevideo::compositor::kWarmingSlateRgba) > 0 ||
        std::chrono::steady_clock::now() >= deadline) return frame;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
}
}

TEST(ProgramPlaceholderPixels, ForcedPreparationFailureLabelsProgramOnlyAndRecoveryClearsIt) {
  ProgramFaultReset reset;
  auto compositor = isolatedCompositor(); ASSERT_TRUE(compositor != nullptr);
  const auto readyBy = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (compositor->monitorDiagnostics().readiness == "starting" && std::chrono::steady_clock::now() < readyBy)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  ASSERT_EQ(compositor->monitorDiagnostics().readiness, "ready");
  auto request = requestAtSize(128);
  request.programPlan.skipCpuReadback = false;
  for (auto* plan : {&request.programPlan, &request.previewPlan}) plan->layers.front().sourceDisplayName = "Guest One";
  request.frames.front().sourceEpoch = 1;
  int64_t sequence = 0;

  const auto healthy = compositor->render(request.programPlan, request.frames);
  EXPECT_EQ(programPixel(healthy, .5f, .5f), kSourceColour);
  EXPECT_EQ(programLabelPixelsUnlike(healthy, kSourceColour), 0);

  corevideo::compositor::setProgramSourcePreparationFaultForTest("test", true);
  const auto failed = renderUntilLabelled(*compositor, request.programPlan, request.frames);
  EXPECT_EQ(programPixel(failed, .5f, .5f), corevideo::compositor::kWarmingSlateRgba);
  EXPECT_GT(programLabelPixelsUnlike(failed, corevideo::compositor::kWarmingSlateRgba), 0) << "the placeholder carries its label";
  EXPECT_EQ(failed.health, "degraded");
  EXPECT_NE(std::find(failed.warnings.begin(), failed.warnings.end(), "source-preparation:test:unavailable:preparation-failed"),
            failed.warnings.end());
  ASSERT_FALSE(failed.sourceAdmissions.empty());
  EXPECT_EQ(failed.sourceAdmissions.front().state, "unavailable");

  // Preview, at the same moment and with the same forced failure, still shows the picture.
  const auto preview = awaitPreview(*compositor, request, sequence);
  ASSERT_TRUE(preview != nullptr);
  const auto previewPixels = consumeSamples(preview->preview, {{.5f, .5f}, {.1f, .97f}});
  ASSERT_EQ(previewPixels.size(), 2u);
  EXPECT_EQ(previewPixels[0], kSourceColour);
  EXPECT_EQ(previewPixels[1], kSourceColour) << "Preview never draws the placeholder";

  // Recovery: the next frame the source draws removes the placeholder.
  corevideo::compositor::setProgramSourcePreparationFaultForTest("test", false);
  const auto recovered = compositor->render(request.programPlan, request.frames);
  EXPECT_EQ(programPixel(recovered, .5f, .5f), kSourceColour);
  EXPECT_EQ(programLabelPixelsUnlike(recovered, kSourceColour), 0);
  EXPECT_EQ(recovered.health, "live");
}

// The 2026-12-24 shape without any injected fault: production preparation on,
// and no prepared view for the source. Program cannot draw it; the isolated
// Preview uploads the CPU frame and can. Program now says so in its pixels.
TEST(ProgramPlaceholderPixels, StrictProgramWithoutAPreparedViewLabelsTheSourceWhilePreviewDrawsIt) {
  auto compositor = isolatedCompositor(true); ASSERT_TRUE(compositor != nullptr);
  const auto readyBy = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (compositor->monitorDiagnostics().readiness == "starting" && std::chrono::steady_clock::now() < readyBy)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  ASSERT_EQ(compositor->monitorDiagnostics().readiness, "ready");
  auto request = requestAtSize(128);
  request.programPlan.skipCpuReadback = false;
  for (auto* plan : {&request.programPlan, &request.previewPlan}) plan->layers.front().sourceDisplayName = "Guest One";
  request.frames.front().sourceEpoch = 1;
  int64_t sequence = 0;
  const auto program = renderUntilLabelled(*compositor, request.programPlan, request.frames);
  EXPECT_EQ(programPixel(program, .5f, .5f), corevideo::compositor::kWarmingSlateRgba);
  EXPECT_GT(programLabelPixelsUnlike(program, corevideo::compositor::kWarmingSlateRgba), 0);
  ASSERT_FALSE(program.sourceAdmissions.empty());
  EXPECT_EQ(program.sourceAdmissions.front().state, "unavailable");
  const auto preview = awaitPreview(*compositor, request, sequence);
  ASSERT_TRUE(preview != nullptr);
  EXPECT_EQ(consumeCenter(preview->preview), kSourceColour);
}

TEST(IsolatedMonitorPixels, UnavailableInputHoldsItsPixelsWhileOtherInputsAdvanceAndRecover) {
  const char* raw = std::getenv("COREVIDEO_GPU_CAPTURE"); const std::string previous = raw ? raw : "";
  _putenv_s("COREVIDEO_GPU_CAPTURE", "1");
  auto compositor = isolatedCompositor(); _putenv_s("COREVIDEO_GPU_CAPTURE", previous.c_str());
  ASSERT_TRUE(compositor != nullptr);
  const auto readyBy = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (compositor->monitorDiagnostics().readiness == "starting" && std::chrono::steady_clock::now() < readyBy)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  ASSERT_EQ(compositor->monitorDiagnostics().readiness, "ready");
  auto request = requestAtSize(128);
  auto fault = request.frames.front(); fault.participantId = "fault"; fault.sourceEpoch = 1;
  auto bytes = std::make_shared<std::vector<uint8_t>>(64 * 64 * 4, 0);
  for (size_t i = 0; i < bytes->size(); i += 4) { (*bytes)[i] = 211; (*bytes)[i + 3] = 255; }
  ComPtrLite<ID3D11Device> producer; ComPtrLite<ID3D11DeviceContext> context;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, producer.put(), nullptr, context.put())));
  D3D11_TEXTURE2D_DESC desc{}; desc.Width = desc.Height = 64; desc.MipLevels = desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = D3D11_BIND_RENDER_TARGET;
  ComPtrLite<ID3D11Texture2D> source; ComPtrLite<ID3D11RenderTargetView> target;
  ASSERT_TRUE(SUCCEEDED(producer->CreateTexture2D(&desc, nullptr, source.put())));
  ASSERT_TRUE(SUCCEEDED(producer->CreateRenderTargetView(source.get(), nullptr, target.put())));
  const float blue[] = {0, 0, 211.f / 255, 1}; context->ClearRenderTargetView(target.get(), blue);
  D3DVideoFramePool privatePool; ASSERT_TRUE(privatePool.initialize(producer.get(), 64, 64, 9, true));
  const int slot = privatePool.beginCopy(context.get(), source.get()); ASSERT_GE(slot, 0); context->Flush();
  std::shared_ptr<const GpuVideoFrame> image;
  const auto copyBy = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!(image = privatePool.completed(context.get(), slot)) && std::chrono::steady_clock::now() < copyBy)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  ASSERT_TRUE(image != nullptr);
  auto production = std::make_shared<GpuVideoFrame>(); production->width = production->height = 64; production->generation = 44;
  fault.pixels.reset(); fault.gpuPixels = production; fault.monitorGpuPixels = image;
  request.frames.push_back(fault);
  request.sourceExports.push_back({"fault", SourceMonitorConsumer::Inspector, "qa"});
  request.multiviewPlan.layers.front().rect = {0, 0, .5f, 1};
  auto layer = request.multiviewPlan.layers.front(); layer.participantId = layer.sourceId = "fault";
  layer.layerId = "monitor:fault"; layer.rect = {.5f, 0, .5f, 1};
  request.multiviewPlan.layers.push_back(layer);
  int64_t sequence = 0;
  const auto publish = [&](uint64_t held, uint64_t ready) {
    std::shared_ptr<const MonitorRenderResult> result;
    const auto firstSequence = sequence + 1;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    do {
      request.sequence = ++sequence; compositor->submitMonitors(request);
      std::this_thread::sleep_for(std::chrono::milliseconds(5)); result = compositor->latestMonitors();
    } while ((!result || result->heldInputs != held || result->readyInputs != ready ||
        result->sequence < request.sequence - 1 || result->preview.sharedHandleHex.empty() ||
        result->preview.frameNumber < firstSequence || result->multiview.frameNumber < firstSequence ||
        result->sources.empty() || result->sources.front().frameNumber == 0 ||
        result->multiview.sharedHandleHex.empty()) && std::chrono::steady_clock::now() < deadline);
    return result;
  };
  auto initial = publish(0, 2); ASSERT_TRUE(initial != nullptr);
  EXPECT_EQ(consumeCenter(initial->multiview, .75f), 0xff0000d3u);
  // Lose only the optional private copy, while production itself remains valid.
  request.frames[1].pixels.reset(); request.frames[1].monitorGpuPixels.reset(); request.frames[1].gpuPixels = production;
  request.frames[1].sourceEpoch = 2; request.frames[1].frameId = 22;
  auto green = std::make_shared<std::vector<uint8_t>>(64 * 64 * 4, 0);
  for (size_t i = 0; i < green->size(); i += 4) { (*green)[i + 1] = 201; (*green)[i + 3] = 255; }
  request.frames[0].pixels = green; request.frames[0].frameId = 2;
  auto mixed = publish(1, 1); ASSERT_TRUE(mixed != nullptr);
  EXPECT_EQ(mixed->heldInputs, 1u); EXPECT_EQ(mixed->readyInputs, 1u);
  EXPECT_EQ(consumeCenter(mixed->preview), 0xff00c900u);
  EXPECT_EQ(consumeCenter(mixed->multiview, .25f), 0xff00c900u);
  // Reading the same export twice requires a new publication/key transfer.
  mixed = publish(1, 1);
  EXPECT_EQ(consumeCenter(mixed->multiview, .75f), 0xff0000d3u);
  auto identity = std::find_if(mixed->inputs.begin(), mixed->inputs.end(), [](const auto& input) { return input.sourceId == "fault"; });
  ASSERT_TRUE(identity != mixed->inputs.end());
  EXPECT_EQ(identity->state, "held"); EXPECT_EQ(identity->sourceEpoch, 1u);
  EXPECT_EQ(identity->requestedEpoch, 2u); EXPECT_EQ(identity->frameId, 1);
  request.frames[0].pixels.reset(); request.frames[0].gpuPixels = production;
  auto allHeld = publish(2, 0); ASSERT_TRUE(allHeld != nullptr);
  EXPECT_EQ(allHeld->heldInputs, 2u); EXPECT_EQ(consumeCenter(allHeld->preview), 0xff00c900u);
  request.frames[0].gpuPixels.reset(); request.frames[0].pixels = green;
  request.frames[1].gpuPixels.reset(); request.frames[1].pixels = green;
  request.frames[1].frameId = 1; // reconnect can restart IDs; epoch must invalidate export dedup
  auto recovered = publish(0, 2); ASSERT_TRUE(recovered != nullptr);
  EXPECT_EQ(recovered->heldInputs, 0u); EXPECT_EQ(recovered->readyInputs, 2u);
  uint32_t sourcePixel = 0;
  const auto exportBy = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  do {
    recovered = publish(0, 2);
    if (!recovered->sources.empty()) {
      ProgramFrameSharedTexture exported; const auto& source = recovered->sources.front();
      exported.sharedHandleHex = source.sharedHandleHex; exported.width = source.width; exported.height = source.height;
      sourcePixel = consumeCenter(exported);
    }
  } while (sourcePixel != 0xff00c900u && std::chrono::steady_clock::now() < exportBy);
  EXPECT_EQ(sourcePixel, 0xff00c900u);
  EXPECT_EQ(compositor->monitorDiagnostics().failed, 0u);
  request = {}; request.sequence = ++sequence; compositor->submitMonitors(request);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (compositor->monitorDiagnostics().lastSequence != sequence && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  EXPECT_EQ(compositor->monitorDiagnostics().retainedInputs, 0u);
}

TEST(IsolatedMonitorPixels, IndependentDeviceReceivesPreviewAndMultiviewAcrossResizeAndRetirement) {
  auto compositor = isolatedCompositor();
  ASSERT_TRUE(compositor != nullptr);
  ASSERT_TRUE(compositor->hasIsolatedMonitors());
  int64_t sequence = 0;
  for (int size : {64, 96, 64}) {
    auto request = requestAtSize(size);
    std::shared_ptr<const MonitorRenderResult> result;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    do {
      request.sequence = ++sequence;
      compositor->submitMonitors(request);
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      result = compositor->latestMonitors();
    } while ((!result || result->preview.width != size || result->multiview.width != size ||
              result->preview.sharedHandleHex.empty() || result->multiview.sharedHandleHex.empty()) &&
             std::chrono::steady_clock::now() < deadline);
    ASSERT_TRUE(result != nullptr);
    ASSERT_FALSE(result->preview.sharedHandleHex.empty());
    ASSERT_FALSE(result->multiview.sharedHandleHex.empty());
    EXPECT_EQ(result->preview.width, size);
    EXPECT_EQ(result->multiview.width, size);
    EXPECT_EQ(consumeCenter(result->preview), 0xffb16321u);
    EXPECT_EQ(consumeCenter(result->multiview), 0xffb16321u);
    EXPECT_TRUE(result->sources.empty()); // composite demand does not export individual sources
  }
  MonitorRenderRequest retired;
  retired.sequence = ++sequence;
  compositor->submitMonitors(retired);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (compositor->latestMonitors()->sequence != sequence && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  EXPECT_EQ(compositor->latestMonitors()->sequence, sequence);
  EXPECT_TRUE(compositor->latestMonitors()->preview.sharedHandleHex.empty());
  EXPECT_TRUE(compositor->latestMonitors()->multiview.sharedHandleHex.empty());
  EXPECT_EQ(compositor->monitorDiagnostics().failed, 0u);
}

TEST(GpuCaptureIngress, IndependentProducerImageComposesWithoutCpuPixelsOrAnUpload) {
  const char* raw = std::getenv("COREVIDEO_GPU_CAPTURE");
  const std::string previous = raw ? raw : "";
  _putenv_s("COREVIDEO_GPU_CAPTURE", "1");
  auto compositor = isolatedCompositor();
  _putenv_s("COREVIDEO_GPU_CAPTURE", previous.c_str());
  ASSERT_TRUE(compositor != nullptr);
  ComPtrLite<ID3D11Device> producer;
  ComPtrLite<ID3D11DeviceContext> context;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
      producer.put(), nullptr, context.put())));
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = desc.Height = 64; desc.MipLevels = desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = D3D11_BIND_RENDER_TARGET;
  ComPtrLite<ID3D11Texture2D> source;
  ComPtrLite<ID3D11RenderTargetView> target;
  ASSERT_TRUE(SUCCEEDED(producer->CreateTexture2D(&desc, nullptr, source.put())));
  ASSERT_TRUE(SUCCEEDED(producer->CreateRenderTargetView(source.get(), nullptr, target.put())));
  const float original[] = {177.f / 255, 99.f / 255, 33.f / 255, 1};
  context->ClearRenderTargetView(target.get(), original);
  D3DVideoFramePool pool;
  ASSERT_TRUE(pool.initialize(producer.get(), 64, 64, 1));
  const int slot = pool.beginCopy(context.get(), source.get());
  ASSERT_GE(slot, 0);
  context->Flush();
  std::shared_ptr<const GpuVideoFrame> image;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!(image = pool.completed(context.get(), slot)) && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  ASSERT_TRUE(image != nullptr);
  const float overwritten[] = {0, 0, 0, 1};
  context->ClearRenderTargetView(target.get(), overwritten);
  context->Flush();
  auto request = requestAtSize(64);
  auto frame = request.frames.front();
  frame.pixels.reset();
  frame.gpuPixels = image;
  request.programPlan.skipCpuReadback = false;
  const auto result = compositor->render(request.programPlan, {frame});
  ASSERT_FALSE(result.preview.bgra.empty());
  const auto offset = static_cast<size_t>((result.preview.height / 2) * result.preview.width + result.preview.width / 2) * 4;
  EXPECT_EQ(result.preview.bgra[offset], 33);
  EXPECT_EQ(result.preview.bgra[offset + 1], 99);
  EXPECT_EQ(result.preview.bgra[offset + 2], 177);
  EXPECT_EQ(compositor->sourceTexStats().cachedUploads, 0u);
  EXPECT_EQ(compositor->sourceTexStats().scratchUploads, 0u);
  // All three leases held => no writer may overwrite one to make room.
  std::vector<std::shared_ptr<const GpuVideoFrame>> held{image};
  for (int i = 0; i < 2; ++i) {
    const int next = pool.beginCopy(context.get(), source.get());
    ASSERT_GE(next, 0);
    context->Flush();
    std::shared_ptr<const GpuVideoFrame> lease;
    while (!(lease = pool.completed(context.get(), next)) && std::chrono::steady_clock::now() < deadline)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    ASSERT_TRUE(lease != nullptr);
    held.push_back(std::move(lease));
  }
  EXPECT_EQ(pool.beginCopy(context.get(), source.get()), -1);
  held.pop_back();
  EXPECT_GE(pool.beginCopy(context.get(), source.get()), 0);
  context->Flush();

  // A separately colored private image proves the monitor actually samples its
  // branch, while a fake production lease must never survive monitor admission.
  const auto monitorDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  const auto monitorRegistered = [] {
    const auto consumers = D3DVideoConsumers::snapshot();
    return std::any_of(consumers.begin(), consumers.end(), [](const auto& consumer) { return consumer->monitor; });
  };
  while (!monitorRegistered() && std::chrono::steady_clock::now() < monitorDeadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  ASSERT_TRUE(monitorRegistered());
  D3DVideoFramePool monitorPool;
  ASSERT_TRUE(monitorPool.initialize(producer.get(), 64, 64, 2, true));
  const float privateColor[] = {0, 1, 0, 1};
  context->ClearRenderTargetView(target.get(), privateColor);
  const int privateSlot = monitorPool.beginCopy(context.get(), source.get());
  ASSERT_GE(privateSlot, 0);
  context->Flush();
  std::shared_ptr<const GpuVideoFrame> privateImage;
  while (!(privateImage = monitorPool.completed(context.get(), privateSlot)) &&
      std::chrono::steady_clock::now() < monitorDeadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  ASSERT_TRUE(privateImage != nullptr);
  auto productionOnly = std::make_shared<GpuVideoFrame>();
  productionOnly->width = productionOnly->height = 64;
  std::weak_ptr<const GpuVideoFrame> productionLease = productionOnly;
  auto monitorRequest = requestAtSize(64);
  monitorRequest.frames.front().pixels.reset();
  monitorRequest.frames.front().gpuPixels = std::move(productionOnly);
  monitorRequest.frames.front().monitorGpuPixels = privateImage;
  monitorRequest.sequence = 99;
  compositor->submitMonitors(std::move(monitorRequest));
  EXPECT_TRUE(productionLease.expired());
  std::shared_ptr<const MonitorRenderResult> monitorResult;
  do {
    monitorResult = compositor->latestMonitors();
    if (monitorResult && monitorResult->sequence == 99 && !monitorResult->preview.sharedHandleHex.empty()) break;
    auto again = requestAtSize(64);
    again.sequence = 99;
    again.frames.front().pixels.reset();
    again.frames.front().gpuPixels = image;
    again.frames.front().monitorGpuPixels = privateImage;
    compositor->submitMonitors(std::move(again));
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  } while (std::chrono::steady_clock::now() < monitorDeadline);
  ASSERT_TRUE(monitorResult != nullptr);
  ASSERT_FALSE(monitorResult->preview.sharedHandleHex.empty());
  EXPECT_EQ(consumeCenter(monitorResult->preview), 0xff00ff00u);
}

TEST(IsolatedMonitorPixels, CameraIdentityBelongsToTheDeliveredNv12Packet) {
  const char* counter = std::getenv("COREVIDEO_QA_PROGRAM_COUNTER");
  const std::string previousCounter = counter ? counter : "";
  _putenv_s("COREVIDEO_QA_PROGRAM_COUNTER", "1");
  auto compositor = isolatedCompositor();
  _putenv_s("COREVIDEO_QA_PROGRAM_COUNTER", previousCounter.c_str());
  ASSERT_TRUE(compositor != nullptr);
  compositor->configureProgramBuffer(2);
  compositor->prepareProgramBuffer(1920, 1080);
  struct Observation {
    int64_t sequence = 0, deliveredAt = 0;
    std::shared_ptr<const std::vector<uint8_t>> pixels;
  } observed;
  std::promise<void> arrived;
  auto arrival = arrived.get_future();
  compositor->setIdentifiedVcamFrameSink([&](auto bytes, int, int, int64_t sequence, int64_t deliveredAt) {
    observed = {sequence, deliveredAt, std::move(bytes)};
    arrived.set_value();
  });
  auto request = requestAtSize(64);
  request.programPlan.width = 1920;
  request.programPlan.height = 1080;
  request.programPlan.fullProgramReadback = true;
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
  compositor->setProgramProductionTiming(0,
      std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count());
  const auto produced = compositor->render(request.programPlan, request.frames);
  ProgramFrame delivered;
  const bool received = compositor->takeDeliveredProgramFrame(delivered, 2000);
  const bool notified = arrival.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
  compositor->setVcamFrameSink({}); // also clears the identified sink; callee teardown barrier
  ASSERT_TRUE(received);
  ASSERT_TRUE(notified);
  EXPECT_EQ(observed.sequence, produced.frameNumber);
  EXPECT_EQ(observed.sequence, delivered.frameNumber);
  EXPECT_EQ(observed.deliveredAt, delivered.deliveredAt100ns);
  EXPECT_GT(observed.deliveredAt, 0);
  EXPECT_TRUE(observed.pixels != nullptr);
  EXPECT_TRUE(observed.pixels == delivered.programNv12Shared);
  const auto decoded = decodeDeliveryCounter(observed.pixels->data(), observed.pixels->size(), 1920, 1080, 1920);
  ASSERT_TRUE(decoded.has_value());
  EXPECT_EQ(*decoded, static_cast<uint32_t>(observed.sequence));
}

#if COREVIDEO_WITH_WGC
namespace {
// Own a small non-activating moving window: WGC need not produce another frame
// for a static desktop. This generates changes without operator interaction.
class WgcTestMotion {
 public:
  WgcTestMotion() {
    std::promise<bool> initialized; auto ready = initialized.get_future();
    thread_ = std::thread([this, initialized = std::move(initialized)]() mutable {
      POINT origin{20, 20};
      EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR monitor, HDC, LPRECT, LPARAM data) -> BOOL {
        MONITORINFO info{}; info.cbSize = sizeof(info);
        if (GetMonitorInfo(monitor, &info)) {
          auto* point = reinterpret_cast<POINT*>(data);
          point->x = info.rcMonitor.left + 20; point->y = info.rcMonitor.top + 20;
        }
        return FALSE;
      }, reinterpret_cast<LPARAM>(&origin));
      const auto window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
          L"STATIC", L"CoreVideo capture validation", WS_POPUP,
          origin.x, origin.y, 160, 90, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
      if (window) ShowWindow(window, SW_SHOWNOACTIVATE);
      initialized.set_value(window != nullptr);
      unsigned sequence = 0;
      while (window && !stopping_.load()) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
          TranslateMessage(&message); DispatchMessageW(&message);
        }
        const auto dc = GetDC(window);
        RECT rect{0, 0, 160, 90};
        const auto brush = CreateSolidBrush(RGB(++sequence % 256, 64, 192));
        FillRect(dc, &rect, brush); DeleteObject(brush); ReleaseDC(window, dc);
        GdiFlush(); // flush this thread's batched GDI writes before sleeping
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
      }
      if (window) DestroyWindow(window);
    });
    valid_ = ready.get();
  }
  ~WgcTestMotion() { stopping_.store(true); if (thread_.joinable()) thread_.join(); }
  bool valid() const { return valid_; }
 private:
  std::atomic<bool> stopping_{false}; bool valid_ = false; std::thread thread_;
};
}
TEST(WgcCpuPreparation, OptInRealCpuCaptureMatchesReferencePixelsWithoutProgramUploads) {
  const char* enabled = std::getenv("COREVIDEO_CAPTURE_TESTS");
  if (!enabled || std::string(enabled) != "1") {
    std::fprintf(stderr, "[capture-test] SKIPPED CPU WGC pixel test; enable COREVIDEO_CAPTURE_TESTS=1\n");
    return;
  }
  struct Flags {
    std::string cpu, gpu, monitor;
    Flags() {
      const char* raw = std::getenv("COREVIDEO_CPU_SOURCE_PREPARATION"); cpu = raw ? raw : "";
      raw = std::getenv("COREVIDEO_GPU_CAPTURE"); gpu = raw ? raw : "";
      raw = std::getenv("COREVIDEO_ISOLATE_MONITORS"); monitor = raw ? raw : "";
      _putenv_s("COREVIDEO_GPU_CAPTURE", "0"); _putenv_s("COREVIDEO_ISOLATE_MONITORS", "0");
    }
    ~Flags() {
      _putenv_s("COREVIDEO_CPU_SOURCE_PREPARATION", cpu.c_str());
      _putenv_s("COREVIDEO_GPU_CAPTURE", gpu.c_str());
      _putenv_s("COREVIDEO_ISOLATE_MONITORS", monitor.c_str());
    }
  } flags;
  WgcTestMotion motion; ASSERT_TRUE(motion.valid());
  corevideo::core::ComApartmentLifetime apartment;
  _putenv_s("COREVIDEO_CPU_SOURCE_PREPARATION", "0");
  auto reference = createD3D11Compositor(); ASSERT_TRUE(reference);
  _putenv_s("COREVIDEO_CPU_SOURCE_PREPARATION", "1");
  auto prepared = createD3D11Compositor(); ASSERT_TRUE(prepared);
  auto owner = std::make_shared<CpuSourcePreparation>(true);
  auto capture = createWgcScreenCaptureDevice(owner); ASSERT_TRUE(capture);
  const auto devices = capture->enumerate(); ASSERT_FALSE(devices.empty());
  capture->connect(devices.front().id);
  struct Consumer : ICaptureVideoConsumer {
    VideoFrame frame;
    void publish(VideoFrame value) override { frame = std::move(value); }
    void end(const std::string&) override {}
  } consumer;
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (!consumer.frame.preparedGpu && std::chrono::steady_clock::now() < deadline) {
    capture->deliverVideo(consumer, 0); std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ASSERT_TRUE(consumer.frame.hasPixels()); ASSERT_TRUE(consumer.frame.preparedGpu);
  EXPECT_FALSE(consumer.frame.hasGpuPixels());
  const auto cpu = consumer.frame.pixels;
  const auto observed = consumer.frame.captureTimestamp100ns;
  ASSERT_GT(observed, 0);
  deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!consumer.frame.preparedGpu->acquire(true) && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  ASSERT_TRUE(consumer.frame.preparedGpu->acquire(false));
  auto request = requestAtSize(64);
  request.programPlan.skipCpuReadback = false;
  auto& layer = request.programPlan.layers.front();
  layer.participantId = layer.sourceId = consumer.frame.participantId;
  auto original = consumer.frame; original.preparedGpu.reset();
  const auto expected = reference->render(request.programPlan, {original});
  const auto actual = prepared->render(request.programPlan, {consumer.frame});
  ASSERT_FALSE(actual.preview.bgra.empty()); EXPECT_EQ(actual.preview.bgra, expected.preview.bgra);
  EXPECT_EQ(actual.sourceAdmissions.front().state, "ready");
  EXPECT_EQ(prepared->sourceTexStats().cachedUploads, 0u);
  EXPECT_EQ(prepared->sourceTexStats().scratchUploads, 0u);
  EXPECT_EQ(prepared->sourceTexStats().textureCreates, 0u);
  EXPECT_EQ(consumer.frame.pixels, cpu); EXPECT_EQ(consumer.frame.captureTimestamp100ns, observed);
  EXPECT_EQ(consumer.frame.sourceEpoch, consumer.frame.preparedGpu->sourceEpoch);
  const auto firstId = consumer.frame.frameId;
  deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (consumer.frame.frameId <= firstId && std::chrono::steady_clock::now() < deadline) {
    capture->deliverVideo(consumer, 0); std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_GT(consumer.frame.frameId, firstId);
  std::fprintf(stderr, "[capture-test] CPU WGC prepared real %dx%d pixels; source advanced; Program uploads=0\n",
      consumer.frame.pixelWidth, consumer.frame.pixelHeight);
  capture->disconnect(devices.front().id);
  capture->connect(devices.front().id);
  deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (consumer.frame.sourceEpoch <= original.sourceEpoch && std::chrono::steady_clock::now() < deadline) {
    capture->deliverVideo(consumer, 0); std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ASSERT_GT(consumer.frame.sourceEpoch, original.sourceEpoch);
  ASSERT_TRUE(consumer.frame.preparedGpu);
  deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!consumer.frame.preparedGpu->acquire(true) && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  ASSERT_TRUE(consumer.frame.preparedGpu->acquire(false));
  // Use a fresh independent reference so a restarted capture sequence cannot
  // reuse the legacy comparator's prior frame-id texture cache.
  _putenv_s("COREVIDEO_CPU_SOURCE_PREPARATION", "0");
  auto reconnectReference = createD3D11Compositor(); ASSERT_TRUE(reconnectReference);
  _putenv_s("COREVIDEO_CPU_SOURCE_PREPARATION", "1");
  auto freshCpu = consumer.frame; freshCpu.preparedGpu.reset();
  const auto expectedReconnect = reconnectReference->render(request.programPlan, {freshCpu});
  const auto actualReconnect = prepared->render(request.programPlan, {consumer.frame});
  EXPECT_EQ(actualReconnect.preview.bgra, expectedReconnect.preview.bgra);
  EXPECT_EQ(actualReconnect.sourceAdmissions.front().actualEpoch, consumer.frame.sourceEpoch);
  EXPECT_EQ(actualReconnect.sourceAdmissions.front().actualFrameId, consumer.frame.frameId);
  EXPECT_EQ(prepared->sourceTexStats().cachedUploads, 0u);
  EXPECT_EQ(prepared->sourceTexStats().scratchUploads, 0u);
  EXPECT_EQ(prepared->sourceTexStats().textureCreates, 0u);
  EXPECT_EQ(original.pixels, cpu); EXPECT_EQ(original.captureTimestamp100ns, observed);
  capture->disconnect(devices.front().id);
}

TEST(GpuCaptureIngress, DefaultRealWgcFrameUsesPreparedGpuViewAndIndependentCpuConsumers) {
  const char* enabled = std::getenv("COREVIDEO_CAPTURE_TESTS");
  if (!enabled || std::string(enabled) != "1") {
    std::fprintf(stderr, "[capture-test] SKIPPED real WGC capture; enable COREVIDEO_CAPTURE_TESTS=1 on an interactive rig\n");
    return;
  }
  WgcTestMotion motion;
  ASSERT_TRUE(motion.valid());
  corevideo::core::ComApartmentLifetime apartment;
  const char* raw = std::getenv("COREVIDEO_GPU_CAPTURE");
  const std::string previous = raw ? raw : "";
  _putenv_s("COREVIDEO_GPU_CAPTURE", "");
  // Match production's preparation-enabled compositor consumer. The direct
  // legacy fixture otherwise has no production GPU consumer to import into.
  auto compositor = isolatedCompositor(true);
  auto capture = createWgcScreenCaptureDevice();
  ASSERT_TRUE(compositor != nullptr);
  ASSERT_TRUE(capture != nullptr);
  const auto devices = capture->enumerate();
  ASSERT_FALSE(devices.empty());
  capture->connect(devices.front().id);
  _putenv_s("COREVIDEO_GPU_CAPTURE", previous.c_str());
  struct Consumer : ICaptureVideoConsumer {
    VideoFrame frame;
    void publish(VideoFrame value) override { frame = std::move(value); }
    void end(const std::string&) override {}
  } consumer;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (!consumer.frame.hasGpuPixels() && std::chrono::steady_clock::now() < deadline) {
    capture->deliverVideo(consumer, 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_TRUE(consumer.frame.hasGpuPixels());
  EXPECT_FALSE(consumer.frame.hasPixels());
  std::vector<VideoFrame> cpuFrames;
  const auto cpuDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (cpuFrames.empty() && std::chrono::steady_clock::now() < cpuDeadline) {
    cpuFrames = capture->takeCpuVideoFrames();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_FALSE(cpuFrames.empty());
  EXPECT_TRUE(cpuFrames.front().hasPixels());
  EXPECT_EQ(cpuFrames.front().sourceEpoch, consumer.frame.sourceEpoch);
  EXPECT_GT(cpuFrames.front().captureTimestamp100ns, 0);
  EXPECT_EQ(cpuFrames.front().participantId, consumer.frame.participantId);
  EXPECT_EQ(consumer.frame.gpuPixels->width, consumer.frame.pixelWidth);
  EXPECT_EQ(consumer.frame.gpuPixels->height, consumer.frame.pixelHeight);
  auto request = requestAtSize(64);
  auto& layer = request.programPlan.layers.front();
  layer.participantId = layer.sourceId = consumer.frame.participantId;
  request.programPlan.skipCpuReadback = false;
  const auto output = compositor->render(request.programPlan, {consumer.frame});
  EXPECT_TRUE(output.gpuComposed);
  EXPECT_FALSE(output.preview.bgra.empty());
  EXPECT_EQ(compositor->sourceTexStats().cachedUploads, 0u);
  std::fprintf(stderr, "[capture-test] real WGC %dx%d GPU view consumed; separate CPU arrival verified; uploads=%llu\n",
      consumer.frame.pixelWidth, consumer.frame.pixelHeight,
      static_cast<unsigned long long>(compositor->sourceTexStats().cachedUploads));
  const auto mirroredId = consumer.frame.frameId;
  capture->setVideoConsumerDemand({});
  capture->takeCpuVideoFrames(); // drain work admitted before demand release
  const auto gpuOnlyDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < gpuOnlyDeadline) {
    capture->deliverVideo(consumer, 0);
    if (consumer.frame.frameId > mirroredId && consumer.frame.hasGpuPixels() && !consumer.frame.hasPixels()) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_GT(consumer.frame.frameId, mirroredId);
  ASSERT_TRUE(consumer.frame.hasGpuPixels());
  ASSERT_FALSE(consumer.frame.hasPixels());
  const auto gpuOnly = compositor->render(request.programPlan, {consumer.frame});
  EXPECT_TRUE(gpuOnly.gpuComposed);
  EXPECT_FALSE(gpuOnly.preview.bgra.empty());
  EXPECT_EQ(compositor->sourceTexStats().cachedUploads, 0u);
  const auto gpuOnlyId = consumer.frame.frameId;
  // Exhaust only the optional monitor pool. Production must continue receiving
  // GPU-only pictures rather than borrowing those slots or falling back to CPU.
  std::vector<std::shared_ptr<const GpuVideoFrame>> heldMonitors;
  const auto retainDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (heldMonitors.size() < 3 && std::chrono::steady_clock::now() < retainDeadline) {
    capture->deliverVideo(consumer, 0);
    const auto& image = consumer.frame.monitorGpuPixels;
    if (image && std::find(heldMonitors.begin(), heldMonitors.end(), image) == heldMonitors.end())
      heldMonitors.push_back(image);
    if (consumer.frame.hasGpuPixels()) compositor->render(request.programPlan, {consumer.frame});
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_EQ(heldMonitors.size(), 3u);
  auto lastId = consumer.frame.frameId;
  int advanced = 0;
  bool allGpuOnly = true;
  int polls = 0; int64_t renderUs = 0, captureUs = 0;
  const auto pressureDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (advanced < 20 && std::chrono::steady_clock::now() < pressureDeadline) {
    const auto captureStart = std::chrono::steady_clock::now();
    capture->deliverVideo(consumer, 0);
    captureUs += std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - captureStart).count();
    ++polls;
    if (consumer.frame.frameId > lastId) {
      lastId = consumer.frame.frameId;
      ++advanced;
      allGpuOnly = allGpuOnly && consumer.frame.hasGpuPixels() && !consumer.frame.hasPixels();
    }
    // Production keeps rendering held pictures. That also retires completed
    // GPU reads; only rendering on source changes can strand the test's leases.
    const auto renderStart = std::chrono::steady_clock::now();
    if (consumer.frame.hasGpuPixels()) compositor->render(request.programPlan, {consumer.frame});
    renderUs += std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - renderStart).count();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  heldMonitors.clear();
  std::fprintf(stderr, "[capture-test] pressure advanced=%d latest=%lld allGpuOnly=%d\n",
      advanced, static_cast<long long>(lastId), allGpuOnly ? 1 : 0);
  std::fprintf(stderr, "[capture-test] polls=%d captureUs=%lld renderUs=%lld\n", polls,
      static_cast<long long>(captureUs), static_cast<long long>(renderUs));
  EXPECT_EQ(advanced, 20);
  EXPECT_TRUE(allGpuOnly);
  EXPECT_EQ(compositor->sourceTexStats().cachedUploads, 0u);
  capture->setVideoConsumerDemand({{consumer.frame.participantId, SourceVideoConsumer::Iso,
      "recording", SourceVideoRepresentation::Cpu}});
  cpuFrames.clear();
  const auto isoDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < isoDeadline) {
    capture->deliverVideo(consumer, 0);
    if (consumer.frame.hasGpuPixels()) compositor->render(request.programPlan, {consumer.frame});
    auto arrived = capture->takeCpuVideoFrames();
    for (auto& frame : arrived) if (frame.frameId > lastId) cpuFrames.push_back(std::move(frame));
    if (!cpuFrames.empty()) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_GT(consumer.frame.frameId, gpuOnlyId);
  ASSERT_FALSE(cpuFrames.empty());
  EXPECT_TRUE(cpuFrames.front().hasPixels());
  EXPECT_EQ(cpuFrames.front().sourceEpoch, consumer.frame.sourceEpoch);
  EXPECT_GT(cpuFrames.front().captureTimestamp100ns, 0);
  EXPECT_FALSE(consumer.frame.hasPixels());
  EXPECT_TRUE(consumer.frame.hasGpuPixels());
  std::fprintf(stderr, "[capture-test] GPU-only/ISO transitions passed; %d new production frames with all monitor slots retained\n", advanced);
  for (int cycle = 0; cycle < 3; ++cycle) {
    const auto priorEpoch = consumer.frame.sourceEpoch;
    capture->disconnect(devices.front().id);
    capture->connect(devices.front().id);
    const auto reconnectBy = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (consumer.frame.sourceEpoch <= priorEpoch && std::chrono::steady_clock::now() < reconnectBy) {
      capture->deliverVideo(consumer, 0);
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_GT(consumer.frame.sourceEpoch, priorEpoch);
    ASSERT_TRUE(consumer.frame.hasGpuPixels());
    cpuFrames.clear();
    while (cpuFrames.empty() && std::chrono::steady_clock::now() < reconnectBy) {
      capture->deliverVideo(consumer, 0);
      compositor->render(request.programPlan, {consumer.frame});
      cpuFrames = capture->takeCpuVideoFrames();
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_FALSE(cpuFrames.empty());
    EXPECT_EQ(cpuFrames.front().sourceEpoch, consumer.frame.sourceEpoch);
  }
  std::fprintf(stderr, "[capture-test] three asynchronous reconnects produced fresh GPU/CPU epochs\n");
  capture->disconnect(devices.front().id);
}
#endif
#endif
