// Windows half of the graphics raster parity standard (Metal graphics backend
// G4 Task 7) and the D3D11 instantiation of the overlay raster contract
// (spec 7.1; OverlayRasterContractCases.h).
//
// Written on the Mac (no D3D11 headers there). First compiled on Windows
// 2026-11-26 (Release, Windows build 26300): it compiled unchanged. Keep it to
// CompositorOverlayRaster's public surface.
//
// - OverlayRasterContract.*: every contract case except the Metal-only emoji
//   case. A red case is a real Windows/Mac contract difference: record it, do
//   not edit the Windows raster in the parity plan.
// - GraphicsRasterReference.WriteWindowsReference: runs only when
//   COREVIDEO_WRITE_GRAPHICS_REFERENCE=<repo root> is set. Renders every
//   fixture in native/tests/fixtures/graphics-parity/index.json through
//   CompositorOverlayRaster (strict), reads the texture back through a staging
//   copy, writes native/tests/golden/windows-graphics/<name>.png (verbatim
//   premultiplied samples, see GraphicsRasterParity.h), re-reads it asserting
//   byte equality, and writes contracts/graphics-raster-reference.json.
// - GraphicsRasterReference.WindowsMatchesItsOwnReference: re-renders and
//   judges against the committed reference (catches a later Windows font or OS
//   update).

#if COREVIDEO_WITH_D3D11 && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <d2d1.h>
#include <d3d11.h>
#include <wincodec.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <map>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>

#include "GraphicsRasterParity.h"
#include "OverlayRasterContractCases.h"
#include "compositor/ComPtrLite.h"
#include "compositor/CompositorOverlayRaster.h"
#include "modules/Sha256.h"

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "version.lib")

namespace corevideo::graphics::parity {

namespace {
using corevideo::modules::ComPtrLite;

struct ComScope {
  bool ok = false;
  ComScope() { ok = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)); }
  ~ComScope() { if (ok) CoUninitialize(); }
};

ComPtrLite<IWICImagingFactory> wic() {
  ComPtrLite<IWICImagingFactory> factory;
  CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.put()));
  return factory;
}

std::wstring widen(const std::string& s) {
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
  std::wstring out(size_t(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), out.data(), n);
  return out;
}
}  // namespace

// The Windows implementation of the verbatim-sample container. The WIC PNG
// codec's 8-bit RGBA format is GUID_WICPixelFormat32bppBGRA (straight in
// WIC's terms; 32bppRGBA is not a PNG codec format), so the premultiplied
// B,G,R,A bytes go in as given and are stored as the PNG's R,G,B,A samples,
// with no premultiply or gamma step: the same layout the Mac writes.
bool writeParityPng(const std::string& path, const ParityImage& image, std::string& error) {
  ComScope com;
  auto factory = wic();
  if (!factory) { error = "WIC unavailable"; return false; }
  std::vector<uint8_t> bgra = image.bgraPremultiplied;  // WritePixels takes a non-const buffer
  ComPtrLite<IWICStream> stream;
  ComPtrLite<IWICBitmapEncoder> encoder;
  ComPtrLite<IWICBitmapFrameEncode> frame;
  WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
  const auto wide = widen(path);
  if (FAILED(factory->CreateStream(stream.put())) || FAILED(stream->InitializeFromFilename(wide.c_str(), GENERIC_WRITE)) ||
      FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.put())) ||
      FAILED(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache)) ||
      FAILED(encoder->CreateNewFrame(frame.put(), nullptr)) || FAILED(frame->Initialize(nullptr)) ||
      FAILED(frame->SetSize(UINT(image.width), UINT(image.height))) || FAILED(frame->SetPixelFormat(&format)) ||
      !IsEqualGUID(format, GUID_WICPixelFormat32bppBGRA) ||
      FAILED(frame->WritePixels(UINT(image.height), UINT(image.width) * 4, UINT(bgra.size()), bgra.data())) ||
      FAILED(frame->Commit()) || FAILED(encoder->Commit())) {
    error = "PNG write failed: " + path;
    return false;
  }
  return true;
}

bool readParityPng(const std::string& path, ParityImage& image, std::string& error) {
  ComScope com;
  image = ParityImage{};
  auto factory = wic();
  ComPtrLite<IWICBitmapDecoder> decoder;
  ComPtrLite<IWICBitmapFrameDecode> frame;
  const auto wide = widen(path);
  if (!factory || FAILED(factory->CreateDecoderFromFilename(wide.c_str(), nullptr, GENERIC_READ,
                                                            WICDecodeMetadataCacheOnDemand, decoder.put())) ||
      FAILED(decoder->GetFrame(0, frame.put()))) {
    error = "PNG read failed: " + path;
    return false;
  }
  WICPixelFormatGUID format{};
  UINT w = 0, h = 0;
  frame->GetPixelFormat(&format);
  frame->GetSize(&w, &h);
  if (!IsEqualGUID(format, GUID_WICPixelFormat32bppBGRA)) {
    error = "not an 8-bit RGBA PNG (verbatim samples required): " + path;
    return false;
  }
  image.bgraPremultiplied.resize(size_t(w) * h * 4);
  if (FAILED(frame->CopyPixels(nullptr, w * 4, UINT(image.bgraPremultiplied.size()), image.bgraPremultiplied.data()))) {
    error = "PNG samples unavailable: " + path;
    image = ParityImage{};
    return false;
  }
  image.width = int(w);
  image.height = int(h);
  return true;
}

}  // namespace corevideo::graphics::parity

namespace {
using namespace corevideo::graphics::parity;
using corevideo::modules::ComPtrLite;
using corevideo::rpc::Json;
namespace fs = std::filesystem;

struct D3DDevice {
  ComPtrLite<ID3D11Device> device;
  ComPtrLite<ID3D11DeviceContext> context;
  D3DDevice() {
    const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, nullptr, 0, D3D11_SDK_VERSION,
                                 device.put(), nullptr, context.put())))
      D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, nullptr, 0, D3D11_SDK_VERSION, device.put(),
                        nullptr, context.put());
  }
};
D3DDevice& sharedDevice() {
  static D3DDevice device;
  return device;
}

// Reads an SRV's texture back through a staging copy.
bool readBack(ID3D11ShaderResourceView* view, ParityImage& image) {
  if (!view) return false;
  ComPtrLite<ID3D11Resource> resource;
  view->GetResource(resource.put());
  ComPtrLite<ID3D11Texture2D> texture;
  if (!resource || FAILED(resource->QueryInterface(IID_PPV_ARGS(texture.put())))) return false;
  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  desc.MiscFlags = 0;
  ComPtrLite<ID3D11Texture2D> staging;
  auto& d = sharedDevice();
  if (FAILED(d.device->CreateTexture2D(&desc, nullptr, staging.put()))) return false;
  d.context->CopyResource(staging.get(), texture.get());
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (FAILED(d.context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
  image.width = int(desc.Width);
  image.height = int(desc.Height);
  image.bgraPremultiplied.resize(size_t(desc.Width) * desc.Height * 4);
  for (UINT y = 0; y < desc.Height; ++y)
    std::memcpy(image.bgraPremultiplied.data() + size_t(y) * desc.Width * 4,
                static_cast<const uint8_t*>(mapped.pData) + size_t(y) * mapped.RowPitch, size_t(desc.Width) * 4);
  d.context->Unmap(staging.get(), 0);
  return true;
}

// ── D3D11 contract backend ──────────────────────────────────────────────────

struct D3D11ContractBackend {
  using Raster = corevideo::modules::CompositorOverlayRaster;
  using Device = ID3D11Device*;
  static constexpr auto kind = corevideo::graphics::GraphicsPreparedResource::Backend::D3D11;
  // CompositorOverlayRaster exposes no cache counters: assert state only.
  static constexpr bool kCountsCacheFailures = false;
  static Device device() { return sharedDevice().device.get(); }
  static bool raster(Raster& raster, Device device, const corevideo::modules::CompositorOverlayContent& overlay,
                     int width, int height, bool strict, overlayContract::PreparedPtr prepared) {
    raster.beginFrame();
    return raster.rasterOverlayTexture(device, sharedDevice().context.get(), overlay, {0.f, 0.f, 1.f, 1.f}, width,
                                       height, {}, strict, std::move(prepared)) != nullptr;
  }
  static uint64_t failedPreparations(Raster&) { return 0; }
  static uint64_t completedPreparations(Raster&) { return 0; }
  static uint64_t refusedPreparations(Raster&) { return 0; }
};
using B = D3D11ContractBackend;

// ── Reference writer ────────────────────────────────────────────────────────

struct Rendered {
  ParityImage image;
  Json layout;
  std::string state, warning;
};

Rendered renderFixture(const ParityFixture& fixture, const std::string& fixturesDir, bool backdropOnly = false) {
  Rendered out;
  ParityInput input;
  std::string error;
  if (!parityInput(fixture, fixturesDir, input, error, backdropOnly)) { out.state = "input-failed"; out.warning = error; return out; }
  out.layout = fixtureLayout(fixture, input);
  corevideo::modules::CompositorOverlayRaster raster;
  ID3D11ShaderResourceView* view = nullptr;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  do {
    raster.beginFrame();
    view = raster.rasterOverlayTexture(sharedDevice().device.get(), sharedDevice().context.get(), input.overlay,
                                       {0.f, 0.f, 1.f, 1.f}, input.width, input.height, {}, true);
    out.state = raster.preparationState();
    if (out.state == "ready" || out.state == "failed") break;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  } while (std::chrono::steady_clock::now() < deadline);
  out.warning = raster.lastWarning();
  readBack(view, out.image);
  if (fixture.textBackdrop && !backdropOnly && out.state == "ready") {
    auto backdrop = renderFixture(fixture, fixturesDir, true);
    if (backdrop.state != "ready" || backdrop.image.width != out.image.width ||
        backdrop.image.height != out.image.height ||
        backdrop.image.bgraPremultiplied.size() != out.image.bgraPremultiplied.size()) {
      out.warning = "text backdrop " + backdrop.state + " (" +
          std::to_string(backdrop.image.width) + "x" + std::to_string(backdrop.image.height) + ", expected " +
          std::to_string(out.image.width) + "x" + std::to_string(out.image.height) + "): " + backdrop.warning;
      out.state = "text-backdrop-failed";
    } else {
      out.image.textBackdropBgra = std::move(backdrop.image.bgraPremultiplied);
    }
  }
  return out;
}

std::string hex(const std::array<uint8_t, 32>& digest) {
  static const char* digits = "0123456789abcdef";
  std::string s;
  for (auto b : digest) { s += digits[b >> 4]; s += digits[b & 15]; }
  return s;
}
std::string fileSha256(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), {});
  return hex(corevideo::modules::hashing::sha256(bytes.data(), bytes.size()));
}
std::string fileVersion(const std::wstring& path) {
  DWORD handle = 0;
  const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &handle);
  if (!size) return "unknown";
  std::vector<uint8_t> data(size);
  if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) return "unknown";
  VS_FIXEDFILEINFO* info = nullptr;
  UINT length = 0;
  if (!VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &length) || !info) return "unknown";
  char buffer[64];
  std::snprintf(buffer, sizeof(buffer), "%u.%u.%u.%u", HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS),
                HIWORD(info->dwFileVersionLS), LOWORD(info->dwFileVersionLS));
  return buffer;
}
// A font file carries no version resource: record its size and timestamp, which
// change with every Windows font update.
std::string fontStamp(const std::wstring& name) {
  WIN32_FILE_ATTRIBUTE_DATA data{};
  const auto path = std::wstring(L"C:\\Windows\\Fonts\\") + name;
  if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return "missing";
  ULARGE_INTEGER time{};
  time.LowPart = data.ftLastWriteTime.dwLowDateTime;
  time.HighPart = data.ftLastWriteTime.dwHighDateTime;
  return std::to_string((uint64_t(data.nFileSizeHigh) << 32) | data.nFileSizeLow) + "@" + std::to_string(time.QuadPart);
}
std::string windowsBuild() {
  char build[64] = {};
  DWORD size = sizeof(build);
  if (RegGetValueA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", "CurrentBuild",
                   RRF_RT_REG_SZ, nullptr, build, &size) != ERROR_SUCCESS) return "unknown";
  return build;
}

// Three non-transparent pixels, spread through the image, so the Mac proves it
// reads the PNG verbatim.
Json samples(const ParityImage& image) {
  Json::Array out;
  std::vector<size_t> opaque;
  for (size_t i = 0; i < image.bgraPremultiplied.size(); i += 4)
    if (image.bgraPremultiplied[i + 3] > 0) opaque.push_back(i / 4);
  if (opaque.empty()) return out;
  for (size_t k : {opaque.size() / 4, opaque.size() / 2, (3 * opaque.size()) / 4}) {
    const size_t p = opaque[std::min(k, opaque.size() - 1)];
    const auto* s = image.bgraPremultiplied.data() + p * 4;
    out.push_back(Json::Object{{"x", double(p % image.width)}, {"y", double(p / image.width)},
                               {"bgra", Json::Array{double(s[0]), double(s[1]), double(s[2]), double(s[3])}}});
  }
  return out;
}

}  // namespace

// The container first: a wrong WIC format fails here in one test, before
// any fixture is rendered.
TEST(ParityPng, RoundTripKeepsPremultipliedSamplesVerbatim) {
  ParityImage image;
  image.width = 4;
  image.height = 1;
  image.bgraPremultiplied = {10, 20, 30, 40, 0, 0, 0, 0, 255, 255, 255, 255, 1, 0, 0, 1};
  const auto path = (fs::temp_directory_path() / "corevideo-parity-roundtrip.png").string();
  std::string error;
  ASSERT_TRUE(writeParityPng(path, image, error)) << error;
  ParityImage back;
  ASSERT_TRUE(readParityPng(path, back, error)) << error;
  EXPECT_TRUE(back.bgraPremultiplied == image.bgraPremultiplied) << "PNG samples were not stored verbatim";
  std::error_code ec;
  fs::remove(path, ec);
}

TEST(OverlayRasterContract, MetadataBound) { overlayContract::contractMetadataBound<B>(); }
TEST(OverlayRasterContract, Dimensions) { overlayContract::contractDimensions<B>(); }
TEST(OverlayRasterContract, CompatibleSameSizeIsAdoptedOnTheFirstCall) {
  overlayContract::contractCompatibleSameSizeIsAdoptedOnTheFirstCall<B>();
}
TEST(OverlayRasterContract, ForeignDeviceOrHashIsNeverAdopted) { overlayContract::contractForeignDeviceOrHashIsNeverAdopted<B>(); }
// CompositorOverlayRaster::prepareRaster calls
// compositor::invokeOverlayRasterPrepareHook(), so this case blocks the D3D11
// worker the same way it blocks the Core Text worker.
TEST(OverlayRasterContract, ScaleRetentionDrawsTheAcceptedRaster) { overlayContract::contractScaleRetentionDrawsTheAcceptedRaster<B>(); }
// KNOWN RED ON D3D11 (2026-11-26), a recorded Windows/Mac difference: the
// corrupt-pixel image (valid header, zeroed IDAT payload) prepares "ready"
// with no warning on Windows, so neither the failed state nor the decode
// wording appears. Metal fails it (forced decode, outcomes bug 1). Not fixed
// here: the parity plan does not edit the Windows raster.
TEST(OverlayRasterContract, FailedScaleKeepsTheAcceptedRaster) { overlayContract::contractFailedScaleKeepsTheAcceptedRaster<B>(); }
TEST(OverlayRasterContract, CapacityWordingAtTheResidentLimit) { overlayContract::contractCapacityWordingAtTheResidentLimit<B>(); }
TEST(OverlayRasterContract, BudgetWaitIsRetryableNotSticky) { overlayContract::contractBudgetWaitIsRetryableNotSticky<B>(); }
TEST(OverlayRasterContract, AtlasSpaceFailureWording) { overlayContract::contractAtlasSpaceFailureWording<B>(); }
// KNOWN RED ON D3D11 (2026-11-26): same cause as FailedScaleKeepsTheAcceptedRaster.
TEST(OverlayRasterContract, ImageDecodeFailureWording) { overlayContract::contractImageDecodeFailureWording<B>(); }
// CompositorOverlayRaster.cpp admits through graphics::overlayAdmissionBytes,
// so a crawl at the item limit is admitted at its atlas bound on D3D11 too.
TEST(OverlayRasterContract, CrawlAtTheItemLimitPreparesOrFailsWithAtlasWording) {
  overlayContract::contractCrawlAtTheItemLimitPreparesOrFailsWithAtlasWording<B>();
}
// W6 fix round 1 (D3): a data crawl as the Designer makes it (GraphicsCrawlData.Manifest: 1440x64 bounds, 34 px text, three items)
// prepares on a 3840x2160 Program canvas, where its raster is 2880x128. It used to stay "Graphics preparation pending." forever.
TEST(D3D11OverlayRaster, DataCrawlPreparesOnA4KCanvas) {
  auto* device = B::device();
  if (!device) { std::fprintf(stderr, "[d3d11-raster] unavailable: no graphics device\n"); return; }
  std::string error;
  const auto overlay = overlayContract::templateOverlay(overlayContract::simpleManifest("w6-crawl-4k", 1440, 64,
      R"([{"id":"data-crawl","type":"crawl","x":0,"y":0,"width":1440,"height":64,"speed":120,"gap":48,"direction":"left","mode":"loop",)"
      R"("font":"Arial","fontSize":34,"color":"#FFFFFF","items":{"field":"crawl-items"}}])",
      R"([{"id":"crawl-items","type":"string","default":"[\"Alpha headline\",\"Second headline\",\"Third headline\"]","maxLength":4096}])"), {}, &error);
  ASSERT_TRUE(overlay.graphicsTemplate && overlay.graphicsTemplate->definition) << error;
  if (!overlay.graphicsTemplate || !overlay.graphicsTemplate->definition) return;
  corevideo::modules::CompositorOverlayRaster raster;
  // As on air: another graphic is prepared and its resource is held (a Tile names plate, a lower third), so the cache is never empty.
  const auto other = overlayContract::legacyLowerThird("W6 HELD PLATE", "ON AIR");
  ASSERT_EQ(overlayContract::waitTerminal<B>(raster, device, other, 600, 120).state, "ready");
  const auto held = raster.preparedResource();
  ASSERT_TRUE(held);
  const auto admission = overlayAdmissionBytes(overlay.graphicsTemplate.get(), 2880, 128);
  // Cost of the bound on the render thread (called each frame only while this crawl waits for its preparation).
  const auto timed = std::chrono::steady_clock::now();
  uint64_t sink = 0;
  for (int i = 0; i < 1000; ++i) sink += overlayAdmissionBytes(overlay.graphicsTemplate.get(), 2880, 128);
  const double perCallUs = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - timed).count() / 1000;
  std::fprintf(stderr, "[w6-crawl-4k] overlayAdmissionBytes %.2f us per call (sink %llu)\n", perCallUs, (unsigned long long)(sink & 1));
  const auto out = overlayContract::waitTerminal<B>(raster, device, overlay, 2880, 128, true);
  const auto counters = raster.preparationCounters();
  std::fprintf(stderr, "[w6-crawl-4k] admission=%llu state=%s warning=%s admitted=%llu refused=%llu completed=%llu failed=%llu\n",
      (unsigned long long)admission, out.state.c_str(), out.warning.c_str(), (unsigned long long)counters.admitted,
      (unsigned long long)counters.refused, (unsigned long long)counters.completed, (unsigned long long)counters.failed);
  ASSERT_EQ(out.state, "ready") << out.warning;
  EXPECT_TRUE(out.texture);
  // The bound counts this crawl's three items, not the 64-item maximum: well inside the 256 MiB budget beside resident graphics.
  EXPECT_LT(admission, 64ull * 1024 * 1024);
}

// W6 fix round 1 review: the bound counts the items the instance's own fields hold, not the template default.
TEST(D3D11OverlayRaster, CrawlAdmissionCountsTheFieldsItems) {
  std::string error;
  const auto overlay = overlayContract::templateOverlay(overlayContract::limitCrawlManifest(), {}, &error);
  ASSERT_TRUE(overlay.graphicsTemplate && overlay.graphicsTemplate->definition) << error;
  if (!overlay.graphicsTemplate || !overlay.graphicsTemplate->definition) return;
  auto two = std::make_shared<corevideo::graphics::GraphicsTemplateInput>(*overlay.graphicsTemplate);
  two->fields = *corevideo::rpc::Json::parse(R"({"crawl-items":"[\"One\",\"Two\"]"})");
  EXPECT_EQ(2u, corevideo::graphics::crawlItemCount(*two));
  EXPECT_EQ(64u, corevideo::graphics::crawlItemCount(*overlay.graphicsTemplate));
  EXPECT_LT(corevideo::graphics::overlayAdmissionBytes(two.get(), 1920, 96), corevideo::graphics::overlayAdmissionBytes(overlay.graphicsTemplate.get(), 1920, 96));
}

// W6 fix round 2 (ruling I5): a crawl whose bound reaches the whole 256 MiB budget (64 long items on a 4K canvas) can never be
// admitted beside a resident graphic. It fails on the first call with the reason code and its numbers, never "pending" forever.
TEST(D3D11OverlayRaster, CrawlBeyondThePreparationBudgetFailsAtOnceWithItsReason) {
  auto* device = B::device();
  if (!device) { std::fprintf(stderr, "[d3d11-raster] unavailable: no graphics device\n"); return; }
  std::string error;
  const auto overlay = overlayContract::templateOverlay(overlayContract::limitCrawlManifest(), {}, &error);
  ASSERT_TRUE(overlay.graphicsTemplate && overlay.graphicsTemplate->definition) << error;
  if (!overlay.graphicsTemplate || !overlay.graphicsTemplate->definition) return;
  corevideo::modules::CompositorOverlayRaster raster;
  const auto other = overlayContract::legacyLowerThird("W6 HELD PLATE B", "ON AIR");
  ASSERT_EQ(overlayContract::waitTerminal<B>(raster, device, other, 600, 120).state, "ready");
  const auto held = raster.preparedResource();
  const auto admission = overlayAdmissionBytes(overlay.graphicsTemplate.get(), 3840, 192);
  ASSERT_GE(admission, corevideo::modules::CompositorOverlayRaster::kPreparationBudgetBytes) << "fixture must reach the budget";
  const auto first = overlayContract::call<B>(raster, device, overlay, 3840, 192, true);
  EXPECT_EQ(first.state, "failed");
  EXPECT_EQ(first.warning, "crawl-exceeds-preparation-space:64:256");
  EXPECT_FALSE(first.texture);
  EXPECT_TRUE(held);
  EXPECT_EQ(1u, raster.preparationCounters().admitted) << "only the held plate was admitted";
}

// Final review I3: an on-air crawl whose new size can no longer fit (a resize, an output-resolution change, a re-prepare)
// keeps drawing the picture already on Program and refuses the resize loudly. It never stops drawing: Program changes only
// through an operator action. The refusal text is built once per refusal, not on every frame.
TEST(D3D11OverlayRaster, AnOnAirCrawlResizedBeyondTheBudgetKeepsItsPictureAndRefusesLoudly) {
  auto* device = B::device();
  if (!device) { std::fprintf(stderr, "[d3d11-raster] unavailable: no graphics device\n"); return; }
  std::string error;
  const auto overlay = overlayContract::templateOverlay(overlayContract::limitCrawlManifest(), {}, &error);
  ASSERT_TRUE(overlay.graphicsTemplate && overlay.graphicsTemplate->definition) << error;
  if (!overlay.graphicsTemplate || !overlay.graphicsTemplate->definition) return;
  ASSERT_LT(overlayAdmissionBytes(overlay.graphicsTemplate.get(), 1920, 96), corevideo::modules::CompositorOverlayRaster::kPreparationBudgetBytes)
      << "fixture: the 1080p crawl must fit";
  ASSERT_GE(overlayAdmissionBytes(overlay.graphicsTemplate.get(), 3840, 192), corevideo::modules::CompositorOverlayRaster::kPreparationBudgetBytes)
      << "fixture: the 4K crawl must not fit";
  corevideo::modules::CompositorOverlayRaster onAir;
  const auto accepted = overlayContract::waitTerminal<B>(onAir, device, overlay, 1920, 96, true);
  ASSERT_EQ(accepted.state, "ready") << accepted.warning;
  const auto prepared = onAir.preparedResource();
  ASSERT_TRUE(prepared);
  const auto admittedBefore = onAir.preparationCounters().admitted;

  // Program re-plans the same crawl at 4K, with the accepted picture as its prepared resource.
  const auto first = overlayContract::call<B>(onAir, device, overlay, 3840, 192, true, prepared);
  EXPECT_TRUE(first.texture) << "the crawl on Program stopped drawing";
  EXPECT_EQ(first.state, "failed");
  EXPECT_EQ(first.warning, "crawl-exceeds-preparation-space:64:256 Retaining the accepted raster.");
  EXPECT_TRUE(onAir.failedThisFrame());
  const auto warning = onAir.sharedWarning();
  for (int frame = 0; frame < 120; ++frame) {
    const auto again = overlayContract::call<B>(onAir, device, overlay, 3840, 192, true, prepared);
    EXPECT_TRUE(again.texture) << "frame " << frame;
    EXPECT_EQ(again.warning, first.warning);
    EXPECT_EQ(onAir.sharedWarning().get(), warning.get()) << "frame " << frame << ": the refusal text was rebuilt";
  }
  EXPECT_EQ(onAir.preparationCounters().admitted, admittedBefore) << "an unfittable crawl was queued";

  // With nothing on Program it is still refused at once, with its reason.
  corevideo::modules::CompositorOverlayRaster fresh;
  const auto refused = overlayContract::call<B>(fresh, device, overlay, 3840, 192, true);
  EXPECT_FALSE(refused.texture);
  EXPECT_EQ(refused.state, "failed");
  EXPECT_EQ(refused.warning, "crawl-exceeds-preparation-space:64:256");
}

// Final review I3 (b): an image crawl is charged its atlas plus 128 MiB for the image. The refusal compares that charge, so
// an image crawl between budget - 128 MiB and the budget fails with its reason instead of waiting forever.
TEST(D3D11OverlayRaster, AnImageCrawlIsRefusedOnItsWholeCharge) {
  auto* device = B::device();
  if (!device) { std::fprintf(stderr, "[d3d11-raster] unavailable: no graphics device\n"); return; }
  std::string error;
  auto overlay = overlayContract::templateOverlay(overlayContract::limitCrawlManifest(), {}, &error);
  ASSERT_TRUE(overlay.graphicsTemplate && overlay.graphicsTemplate->definition) << error;
  if (!overlay.graphicsTemplate || !overlay.graphicsTemplate->definition) return;
  constexpr uint64_t budget = corevideo::modules::CompositorOverlayRaster::kPreparationBudgetBytes;
  constexpr uint64_t image = 128ull * 1024 * 1024;
  int width = 0, height = 0;
  uint64_t atlas = 0;
  for (int h = 96; h <= 192 && !width; h += 2) {
    const int w = h * 20;
    const auto bytes = overlayAdmissionBytes(overlay.graphicsTemplate.get(), w, h);
    if (bytes + image >= budget && bytes < budget) { width = w; height = h; atlas = bytes; }
  }
  ASSERT_GT(width, 0) << "fixture: no size whose atlas fits but whose atlas plus the image charge does not";
  overlay.imageUri = "data:image/png;base64,iVBORw0KGgo=";
  corevideo::modules::CompositorOverlayRaster raster;
  const auto out = overlayContract::call<B>(raster, device, overlay, width, height, true);
  EXPECT_FALSE(out.texture);
  EXPECT_EQ(out.state, "failed") << "the image crawl waits instead of failing (" << width << "x" << height << ", atlas " << atlas << ")";
  EXPECT_TRUE(overlayContract::startsWith(out.warning, "crawl-exceeds-preparation-space:64:")) << out.warning;
  EXPECT_EQ(0u, raster.preparationCounters().admitted);
}

TEST(OverlayRasterContract, StaggeredWordsPrepareWithinTheirAdmission) {
  overlayContract::contractStaggeredWordsPrepareWithinTheirAdmission<B>();
}

// ── Windows-session agenda (G3-G5 outcomes, item 4) ─────────────────────────

namespace {
// A legacy lower third in a family DirectWrite cannot find: legacy (non-strict)
// mode substitutes Segoe UI and warns. The family name is deliberately absurd
// so no customer PC has it.
corevideo::modules::CompositorOverlayContent missingFontLowerThird(const std::string& name) {
  auto overlay = overlayContract::legacyLowerThird(name, "WARNING BY REFERENCE");
  overlay.appearance.enabled = true;
  overlay.appearance.fontFamily = "CoreVideo Missing Font 7f3a91";
  overlay.fontFamily = overlay.appearance.fontFamily;
  return overlay;
}
}  // namespace

// G2 review 2 on D3D11: the adapter's graphicsPreparations loop copied the
// raster's warning into a fact every Program frame. The raster now hands the
// same text out by reference: a prepared result's own warning keeps ONE
// identity across ticks (no per-tick copy), and fixed wording is interned, so
// two different pending graphics share one string. Fixture invariant: the
// warning is longer than the small-string buffer, so a copy would allocate.
TEST(D3D11OverlayRaster, WarningsTravelByReferenceWithoutAPerTickCopy) {
  auto* device = B::device();
  if (!device) { std::fprintf(stderr, "[d3d11-raster] unavailable: no graphics device\n"); return; }
  corevideo::modules::CompositorOverlayRaster raster;
  const auto overlay = missingFontLowerThird("SHARED WARNING NAME");
  const auto ready = overlayContract::waitTerminal<B>(raster, device, overlay, 600, 120);
  ASSERT_EQ(ready.state, "ready") << ready.warning;
  ASSERT_EQ(ready.warning, "Font unavailable; using Segoe UI.");
  ASSERT_GT(ready.warning.size(), 15u) << "fixture must exceed the small-string buffer";
  const auto first = raster.sharedWarning();
  ASSERT_TRUE(first);
  bool same = true;
  for (int tick = 0; tick < 20; ++tick) {
    B::raster(raster, device, overlay, 600, 120, false, {});
    same = same && raster.sharedWarning() == first && raster.lastWarning() == *first;
  }
  EXPECT_TRUE(same) << "the prepared warning must keep one identity and match lastWarning()";
  // No warning -> no shared text (facts read an empty reasonText()).
  const auto clean = overlayContract::legacyLowerThird("CLEAN NAME", "NO WARNING");
  ASSERT_EQ(overlayContract::waitTerminal<B>(raster, device, clean, 600, 120).state, "ready");
  EXPECT_FALSE(raster.sharedWarning());
  EXPECT_TRUE(raster.lastWarning().empty());
  // Fixed wording is interned: two different cold graphics share one string.
  const auto coldA = overlayContract::legacyLowerThird("COLD A NEVER SEEN", "PENDING");
  const auto coldB = overlayContract::legacyLowerThird("COLD B NEVER SEEN", "PENDING");
  ASSERT_EQ(overlayContract::call<B>(raster, device, coldA, 600, 120).state, "preparing");
  const auto pendingA = raster.sharedWarning();
  ASSERT_EQ(overlayContract::call<B>(raster, device, coldB, 600, 120).state, "preparing");
  ASSERT_TRUE(pendingA);
  EXPECT_EQ(*pendingA, "Graphics preparation pending.");
  EXPECT_EQ(raster.sharedWarning(), pendingA);
}

// G2 D7 on D3D11: the facts loop calls preparedResource() for every
// preparation on every Program tick. Once anyone holds the resource, the same
// prepared texture must yield the SAME resource pointer (it used to allocate a
// new one per call). Identity matters: the adapter pushes a "ready" fact only
// when the resource differs from the plan's accepted one. Fixture invariant:
// no prepared resource is passed in, so the raster builds the resource itself
// rather than adopting one (adoption always returned the caller's pointer).
TEST(D3D11OverlayRaster, PreparedResourceIsStableWhileHeld) {
  auto* device = B::device();
  if (!device) { std::fprintf(stderr, "[d3d11-raster] unavailable: no graphics device\n"); return; }
  corevideo::modules::CompositorOverlayRaster raster;
  const auto overlay = overlayContract::legacyLowerThird("PREPARED RESOURCE NAME LONGER THAN SSO", "STABLE IDENTITY");
  ASSERT_EQ(overlayContract::waitTerminal<B>(raster, device, overlay, 400, 80).state, "ready");
  const auto held = raster.preparedResource();
  ASSERT_TRUE(held);
  EXPECT_EQ(held->backend, corevideo::graphics::GraphicsPreparedResource::Backend::D3D11);
  EXPECT_EQ(held->width, 400);
  EXPECT_EQ(held->height, 80);
  bool same = true;
  for (int tick = 0; tick < 50; ++tick) {
    B::raster(raster, device, overlay, 400, 80, false, {});
    same = same && raster.preparedResource() == held;
  }
  EXPECT_TRUE(same) << "the same prepared texture must keep one resource identity";
  // Different content is a different resource.
  const auto other = overlayContract::legacyLowerThird("ANOTHER NAME", "ANOTHER TITLE");
  ASSERT_EQ(overlayContract::waitTerminal<B>(raster, device, other, 400, 80).state, "ready");
  EXPECT_NE(raster.preparedResource(), held);
}

TEST(GraphicsRasterReference, WriteWindowsReference) {
  const char* root = std::getenv("COREVIDEO_WRITE_GRAPHICS_REFERENCE");
  if (!root || !*root) {
    std::fprintf(stderr, "[reference] not requested (set COREVIDEO_WRITE_GRAPHICS_REFERENCE=<repo root>)\n");
    return;
  }
  ASSERT_TRUE(sharedDevice().device) << "no D3D11 device";
  if (!sharedDevice().device) return;  // the vendored ASSERT_* does not abort
  const std::string repo = root;
  const std::string fixturesDir = repo + "/native/tests/fixtures/graphics-parity";
  const std::string outDir = repo + "/native/tests/golden/windows-graphics";
  fs::create_directories(outDir);
  std::string error;
  const auto fixtures = loadParityIndex(fixturesDir + "/index.json", error);
  ASSERT_TRUE(error.empty()) << error;
  Json::Array rows;
  for (const auto& fixture : fixtures) {
    const auto rendered = renderFixture(fixture, fixturesDir);
    // A reference of a failure would pin the failure.
    EXPECT_EQ("ready", rendered.state) << fixture.name << ": " << rendered.warning;
    EXPECT_FALSE(rendered.image.bgraPremultiplied.empty()) << fixture.name << ": no pixels read back";
    Json::Object row{{"name", fixture.name}, {"state", rendered.state}, {"warning", rendered.warning},
                     {"layout", rendered.layout}, {"width", double(rendered.image.width)},
                     {"height", double(rendered.image.height)}};
    if (!rendered.image.bgraPremultiplied.empty()) {
      const std::string relative = "native/tests/golden/windows-graphics/" + fixture.name + ".png";
      const auto path = repo + "/" + relative;
      const bool written = writeParityPng(path, rendered.image, error);
      EXPECT_TRUE(written) << error;
      if (!written) continue;
      ParityImage back;
      const bool reread = readParityPng(path, back, error);
      EXPECT_TRUE(reread) << error;
      if (!reread) continue;
      EXPECT_TRUE(back.bgraPremultiplied == rendered.image.bgraPremultiplied) << fixture.name << ": PNG not verbatim";
      row["png"] = relative;
      row["sha256"] = fileSha256(path);
      row["samples"] = samples(rendered.image);
      if (fixture.textBackdrop) {
        const std::string backdropPath = "native/tests/golden/windows-graphics/" + fixture.name + "-text-backdrop.png";
        const ParityImage backdrop{rendered.image.width, rendered.image.height, rendered.image.textBackdropBgra};
        EXPECT_TRUE(writeParityPng(repo + "/" + backdropPath, backdrop, error)) << error;
        row["textBackdropPng"] = backdropPath;
      }
    }
    rows.push_back(std::move(row));
  }
  const char* commit = std::getenv("COREVIDEO_GRAPHICS_REFERENCE_COMMIT");
  const Json reference = Json::Object{
      {"schemaVersion", 1}, {"generator", "GraphicsRasterReference.WriteWindowsReference"},
      {"commit", commit ? commit : "unknown"},
      {"environment", Json::Object{{"windowsBuild", windowsBuild()},
          {"fonts", Json::Object{{"arial.ttf", fontStamp(L"arial.ttf")}, {"georgia.ttf", fontStamp(L"georgia.ttf")},
                                 {"segoeui.ttf", fontStamp(L"segoeui.ttf")}, {"seguisb.ttf", fontStamp(L"seguisb.ttf")}}},
          {"d2d1.dll", fileVersion(L"C:\\Windows\\System32\\d2d1.dll")},
          {"dwrite.dll", fileVersion(L"C:\\Windows\\System32\\dwrite.dll")}}},
      {"fixtures", std::move(rows)}};
  fs::create_directories(repo + "/contracts");
  std::ofstream(repo + "/contracts/graphics-raster-reference.json", std::ios::binary) << reference.stringify();
  std::fprintf(stderr, "[reference] wrote %zu fixtures to %s\n", fixtures.size(), outDir.c_str());
}

TEST(GraphicsRasterReference, WindowsMatchesItsOwnReference) {
  const std::string repo = COREVIDEO_REPO_ROOT;
  const auto referencePath = repo + "/contracts/graphics-raster-reference.json";
  if (!fs::exists(referencePath)) {
    std::fprintf(stderr, "[reference] UNVERIFIED: no committed Windows reference yet\n");
    return;
  }
  ASSERT_TRUE(sharedDevice().device) << "no D3D11 device";
  if (!sharedDevice().device) return;
  std::ifstream file(referencePath, std::ios::binary);
  const auto reference = Json::parse(std::string(std::istreambuf_iterator<char>(file), {}));
  ASSERT_TRUE(reference && reference->get("fixtures"));
  if (!reference || !reference->get("fixtures")) return;
  std::string error;
  const auto fixturesDir = repo + "/native/tests/fixtures/graphics-parity";
  const auto fixtures = loadParityIndex(fixturesDir + "/index.json", error);
  std::map<std::string, Json> rows;
  for (const auto& row : reference->get("fixtures")->asArray()) rows[row.getString("name")] = row;
  for (const auto& fixture : fixtures) {
    const auto found = rows.find(fixture.name);
    EXPECT_TRUE(found != rows.end()) << fixture.name << ": missing from the reference";
    if (found == rows.end() || found->second.getString("png").empty()) continue;
    EXPECT_EQ("ready", found->second.getString("state")) << fixture.name << ": the reference pins a failure";
    ParityImage committed;
    const bool read = readParityPng(repo + "/" + found->second.getString("png"), committed, error);
    EXPECT_TRUE(read) << error;
    if (!read) continue;
    if (fixture.textBackdrop) {
      ParityImage backdrop;
      const auto path = found->second.getString("textBackdropPng");
      ASSERT_TRUE(!path.empty() && readParityPng(repo + "/" + path, backdrop, error)) << error;
      ASSERT_EQ(committed.width, backdrop.width);
      ASSERT_EQ(committed.height, backdrop.height);
      committed.textBackdropBgra = std::move(backdrop.bgraPremultiplied);
    }
    const auto rendered = renderFixture(fixture, fixturesDir);
    EXPECT_EQ("ready", rendered.state) << fixture.name << ": " << rendered.warning;
    if (rendered.image.bgraPremultiplied.empty()) continue;
    const auto regions = regionsFromLayout(*found->second.get("layout"));
    for (const auto& verdict : {judgeGeometry(committed, rendered.image, regions),
                                judgeText(committed, rendered.image, regions, fixture.textTolerance),
                                judgeLayout(*found->second.get("layout"), rendered.layout)})
      for (const auto& f : verdict.failures) EXPECT_TRUE(false) << fixture.name << ": " << f;
  }
}

// ── perf/designer-layer-cache: the primitive raster cache is byte-identical ──
//
// Every check compares bytes exactly (no tolerance): a raster with the
// primitive cache on (cold, then warm) against the same overlay drawn with the
// cache off (every primitive drawn directly, the pre-cache raster).

namespace {
using corevideo::rpc::Json;
using corevideo::graphics::GraphicsAssets;
using corevideo::graphics::GraphicsTemplate;
using corevideo::graphics::GraphicsTemplateInput;
using corevideo::graphics::loadGraphicsAssets;

ParityImage renderExact(corevideo::modules::CompositorOverlayRaster& raster,
                        const corevideo::modules::CompositorOverlayContent& overlay, int width, int height) {
  ParityImage image;
  ID3D11ShaderResourceView* view = nullptr;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  std::string state;
  do {
    raster.beginFrame();
    view = raster.rasterOverlayTexture(sharedDevice().device.get(), sharedDevice().context.get(), overlay,
                                       {0.f, 0.f, 1.f, 1.f}, width, height, {}, true);
    state = raster.preparationState();
    if (state == "ready" || state == "failed") break;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  } while (std::chrono::steady_clock::now() < deadline);
  EXPECT_EQ("ready", state) << raster.lastWarning();
  readBack(view, image);
  return image;
}

// A distinct content hash per revision, so the whole-graphic cache never
// serves one revision for another and every revision really re-rasters.
std::array<uint8_t, 32> revisionHash(const std::string& identity) {
  return corevideo::modules::hashing::sha256(reinterpret_cast<const uint8_t*>(identity.data()), identity.size());
}

Json withLayer(const Json& node, const std::string& id, const std::string& key, const Json& value) {
  if (node.isArray()) {
    Json::Array out;
    for (const auto& child : node.asArray()) out.push_back(withLayer(child, id, key, value));
    return out;
  }
  if (!node.isObject()) return node;
  Json::Object out = node.asObject();
  if (out.count("id") && out["id"].isString() && out["id"].asString() == id) out[key] = value;
  for (auto& [name, child] : out) if (name == "layers" || name == "children") child = withLayer(child, id, key, value);
  return out;
}

struct Revision {
  std::string label;
  Json document;
  Json fields;
  Json brand;
};

Json packBrand(const std::string& primary) {
  return Json::Object{{"brand.primary", primary}, {"brand.secondary", "#E1E9F2FF"}, {"brand.accent", "#44C1A1FF"},
      {"brand.onPrimary", "#FFFFFFFF"}, {"brand.onPrimaryMuted", "#E1E9F2FF"}, {"brand.onSecondary", "#111111FF"},
      {"brand.onAccent", "#111111FF"}, {"brand.surface", "#0C1118B3"}, {"brand.background", primary},
      {"brand.foreground", "#FFFFFFFF"}, {"brand.fontBody", "Montserrat"}, {"brand.fontHeading", "Montserrat"}};
}

bool overlayFor(const Revision& revision, const std::string& packRoot, corevideo::modules::CompositorOverlayContent& overlay,
                int& width, int& height, std::string& error) {
  const auto manifest = revision.document.stringify();
  GraphicsAssets assets;
  if (!loadGraphicsAssets(revision.document, packRoot, assets, error)) return false;
  auto definition = GraphicsTemplate::load(manifest, error, std::move(assets));
  if (!definition) return false;
  auto input = std::make_shared<GraphicsTemplateInput>();
  input->definition = definition;
  auto fields = definition->defaultFields().asObject();
  if (revision.fields.isObject()) for (const auto& [key, value] : revision.fields.asObject()) fields[key] = value;
  input->fields = Json(std::move(fields));
  input->brand = revision.brand;
  overlay = {};
  overlay.appearance.enabled = true;
  overlay.graphicsTemplate = std::move(input);
  overlay.graphicsContentHash = revisionHash(manifest + overlay.graphicsTemplate->fields.stringify() + revision.brand.stringify());
  overlay.hasGraphicsContentHash = true;
  width = int(std::lround(definition->width()));
  height = int(std::lround(definition->height()));
  return true;
}

// Where two same-size images first differ, and how many pixels do (for a failure message).
std::string firstDifference(const ParityImage& a, const ParityImage& b) {
  if (a.width != b.width || a.height != b.height || a.bgraPremultiplied.size() != b.bgraPremultiplied.size())
    return " (sizes differ: " + std::to_string(a.width) + "x" + std::to_string(a.height) + " vs " + std::to_string(b.width) + "x" + std::to_string(b.height) + ")";
  size_t pixels = 0; std::string first;
  for (size_t i = 0; i < a.bgraPremultiplied.size(); i += 4) {
    if (std::equal(a.bgraPremultiplied.begin() + i, a.bgraPremultiplied.begin() + i + 4, b.bgraPremultiplied.begin() + i)) continue;
    if (pixels++ == 0) {
      const size_t p = i / 4;
      first = " first at " + std::to_string(p % a.width) + "," + std::to_string(p / a.width) + ": direct bgra " +
          std::to_string(a.bgraPremultiplied[i]) + "/" + std::to_string(a.bgraPremultiplied[i + 1]) + "/" + std::to_string(a.bgraPremultiplied[i + 2]) + "/" + std::to_string(a.bgraPremultiplied[i + 3]) +
          " vs " + std::to_string(b.bgraPremultiplied[i]) + "/" + std::to_string(b.bgraPremultiplied[i + 1]) + "/" + std::to_string(b.bgraPremultiplied[i + 2]) + "/" + std::to_string(b.bgraPremultiplied[i + 3]);
    }
  }
  return pixels ? " (" + std::to_string(pixels) + " pixels differ;" + first + ")" : std::string();
}

size_t differingBytes(const ParityImage& a, const ParityImage& b) {
  if (a.width != b.width || a.height != b.height || a.bgraPremultiplied.size() != b.bgraPremultiplied.size()) return SIZE_MAX;
  size_t count = 0;
  for (size_t i = 0; i < a.bgraPremultiplied.size(); ++i) count += a.bgraPremultiplied[i] != b.bgraPremultiplied[i];
  return count;
}

}  // namespace

TEST(PrimitiveRasterCache, EveryParityFixtureIsByteIdenticalColdAndWarm) {
  ASSERT_TRUE(sharedDevice().device) << "no D3D11 device";
  const std::string repo = COREVIDEO_REPO_ROOT;
  std::string error;
  const auto fixturesDir = repo + "/native/tests/fixtures/graphics-parity";
  const auto fixtures = loadParityIndex(fixturesDir + "/index.json", error);
  ASSERT_FALSE(fixtures.empty()) << error;
  corevideo::modules::CompositorOverlayRaster warm;
  uint64_t hits = 0;
  for (const auto& fixture : fixtures) {
    ParityInput input;
    if (!parityInput(fixture, fixturesDir, input, error) || !input.templated) continue;
    // parityInput keys the revision on the template alone; two fixtures of one template with different fields (the oh2
    // question with and without an asker) would otherwise share the warm raster's prepared resource.
    input.overlay.graphicsContentHash = revisionHash(fixture.name);
    corevideo::modules::CompositorOverlayRaster direct;
    direct.setPrimitiveCacheEnabled(false);
    const auto expected = renderExact(direct, input.overlay, input.width, input.height);
    const auto cold = renderExact(warm, input.overlay, input.width, input.height);
    auto again = input.overlay;  // the same revision under another identity: re-rasterised from the primitive cache
    again.graphicsContentHash = revisionHash(fixture.name + ":again");
    const auto before = warm.primitiveCacheCounters().hits;
    const auto hot = renderExact(warm, again, input.width, input.height);
    hits += warm.primitiveCacheCounters().hits - before;
    EXPECT_EQ(0u, differingBytes(expected, cold)) << fixture.name << ": cold cache differs from the direct raster";
    EXPECT_EQ(0u, differingBytes(expected, hot)) << fixture.name << ": warm cache differs from the direct raster";
  }
  EXPECT_GT(hits, 0u) << "no fixture exercised a cache hit";
}

// Task 8.2 fix round 1: large plain text (no shadow, no outline, so it goes through the primitive cache) must be byte-identical
// to the direct draw on the first (missing) raster and on a hit, at every size, on a plate and on nothing. Found by Studio Hour's
// 180 px countdown digits (Barlow Condensed 700 on an ink card): from about 100 px DirectWrite draws outlines, whose coverage the
// cache could not keep exactly (1 LSB off at a few edge pixels); such text is now drawn directly. Ordinary sizes still hit.
TEST(PrimitiveRasterCache, LargePlainTextIsByteIdenticalColdAndWarm) {
  ASSERT_TRUE(sharedDevice().device) << "no D3D11 device";
  uint64_t smallHits = 0;
  for (const auto& [font, weight] : {std::pair<std::string, int>{"Barlow Condensed", 700}, {"Barlow Condensed", 600}, {"Segoe UI", 700}, {"Segoe UI", 400}})
    for (const std::string text : {"00:05:00", "Ada Otieno"})
      for (const int size : {40, 60, 80, 96, 99, 100, 101, 110, 120, 140, 180, 240})
        for (const bool plate : {true, false}) {
          const auto label = font + " " + std::to_string(weight) + " " + std::to_string(size) + "px '" + text + "'" + (plate ? " on a plate" : "");
          const int lineBox = int(size * 1.2), height = lineBox + 40;
          std::string layers = plate
              ? R"({"id":"card","type":"rect","x":0,"y":0,"width":1200,"height":)" + std::to_string(height) + R"(,"fill":"#0C1626FF","cornerRadius":27},)"
              : std::string();
          layers += R"({"id":"t","type":"text","text":")" + text + R"(","x":40,"y":20,"width":1120,"height":)" + std::to_string(lineBox) +
              R"(,"font":")" + font + R"(","fontWeight":)" + std::to_string(weight) + R"(,"fontSize":)" + std::to_string(size) +
              R"(,"lineHeight":1.2,"color":"#FFFFFFFF","align":"center","maxLines":1,"overflow":"ellipsis"})";
          const auto manifest = R"({"schemaVersion":1,"templateId":"large-text-probe","templateVersion":1,"name":"Large text","family":"title",)"
              R"("canvas":{"width":1920,"height":1080},"bounds":{"width":1200,"height":)" + std::to_string(height) +
              R"(},"brandTokens":[],"fields":[],"layers":[)" + layers +
              R"(],"animations":{"in":{"type":"none"},"out":{"type":"none"}},"defaultPlacement":{"anchor":"center","x":0,"y":0,"scale":1}})";
          const auto parsed = Json::parse(manifest);
          ASSERT_TRUE(parsed) << label;
          Revision revision{label, *parsed, Json::Object{}, Json::Object{}};
          corevideo::modules::CompositorOverlayContent overlay;
          int width = 0, h = 0;
          std::string error;
          ASSERT_TRUE(overlayFor(revision, "", overlay, width, h, error)) << label << ": " << error;
          corevideo::modules::CompositorOverlayRaster direct;
          direct.setPrimitiveCacheEnabled(false);
          corevideo::modules::CompositorOverlayRaster cached;  // a fresh cache: the first raster misses
          const auto expected = renderExact(direct, overlay, width, h);
          const auto cold = renderExact(cached, overlay, width, h);
          auto again = overlay;
          again.graphicsContentHash = revisionHash(label + ":again");
          const auto before = cached.primitiveCacheCounters().hits;
          const auto hot = renderExact(cached, again, width, h);
          if (size <= 60) smallHits += cached.primitiveCacheCounters().hits - before;
          EXPECT_EQ(0u, differingBytes(expected, cold)) << label << ": cold cache differs from the direct raster" << firstDifference(expected, cold);
          EXPECT_EQ(0u, differingBytes(expected, hot)) << label << ": warm cache differs from the direct raster" << firstDifference(expected, hot);
        }
  EXPECT_GT(smallHits, 0u) << "ordinary-size text must still be drawn from the cache";
}

TEST(PrimitiveRasterCache, DesignerEditsStayByteIdenticalToAFreshRaster) {
  ASSERT_TRUE(sharedDevice().device) << "no D3D11 device";
  const std::string repo = COREVIDEO_REPO_ROOT;
  const auto packRoot = repo + "/native/resources/graphics-packs/corporate-clarity";
  for (const std::string name : {"lower-third", "glass-lower-third"}) {
    std::ifstream file(packRoot + "/templates/" + name + ".json", std::ios::binary);
    const auto parsed = Json::parse(std::string(std::istreambuf_iterator<char>(file), {}));
    ASSERT_TRUE(parsed) << name;
    const auto base = *parsed;
    const std::string mover = name == "glass-lower-third" ? "glass" : "plate";
    const auto brand = packBrand("#172433E6");
    const Json typed = Json::Object{{"name", "Alexandra Whitfield"}};
    const std::vector<Revision> revisions{
        {"open", base, {}, brand},
        {"move the back plate 6 px", withLayer(base, mover, "x", name == "glass-lower-third" ? 6 : 54), {}, brand},
        {"move it a fractional 0.37 px", withLayer(base, mover, "x", name == "glass-lower-third" ? 6.37 : 54.37), {}, brand},
        {"move the strip (text over moved content)", withLayer(base, "strip", "x", 30), {}, brand},
        {"move the name text", withLayer(base, "name-text", "y", 20), {}, brand},
        {"resize the name box (wrap width)", withLayer(base, "name-text", "width", 420), {}, brand},
        {"type a name", base, typed, brand},
        {"type one more letter", base, Json::Object{{"name", "Alexandra Whitfield-O"}}, brand},
        {"change the palette", base, typed, packBrand("#7A1F2BE6")},
        {"back to the start", base, {}, brand},
    };
    corevideo::modules::CompositorOverlayRaster warm;
    for (const auto& revision : revisions) {
      corevideo::modules::CompositorOverlayContent overlay;
      int width = 0, height = 0;
      std::string error;
      ASSERT_TRUE(overlayFor(revision, packRoot, overlay, width, height, error)) << name << " " << revision.label << ": " << error;
      corevideo::modules::CompositorOverlayRaster direct;
      direct.setPrimitiveCacheEnabled(false);
      const auto expected = renderExact(direct, overlay, width, height);
      const auto cached = renderExact(warm, overlay, width, height);
      EXPECT_EQ(0u, differingBytes(expected, cached)) << name << ": " << revision.label;
    }
    const auto counters = warm.primitiveCacheCounters();
    EXPECT_GT(counters.hits, 0u) << name << ": unchanged primitives were not reused";
    EXPECT_LE(counters.bytes, corevideo::compositor::PrimitiveRasterCache::ByteBudget);
  }
}

TEST(PrimitiveRasterCache, EveryTextPropertyIsInTheKey) {
  // Any input of the draw call changes the key; position does too (absolute key).
  corevideo::graphics::GraphicsPrimitive p;
  p.type = "text"; p.text = "Name"; p.font = "Montserrat"; p.align = "left"; p.overflow = "ellipsis";
  p.box = {10, 20, 300, 40}; p.clip = {10, 20, 300, 40};
  const D2D1_SIZE_U size{640, 120};
  const auto key = [&](const corevideo::graphics::GraphicsPrimitive& q, float scale = 1, float x = 0, float y = 0, D2D1_SIZE_U s = {640, 120}) {
    return corevideo::modules::CompositorOverlayRaster::textCacheKey(q, scale, x, y, s);
  };
  const auto base = key(p);
  EXPECT_EQ(base, key(p));
  std::vector<std::pair<std::string, corevideo::graphics::GraphicsPrimitive>> changed;
  const auto vary = [&](const std::string& label, auto&& edit) { auto q = p; edit(q); changed.emplace_back(label, q); };
  vary("text", [](auto& q) { q.text = "Name!"; });
  vary("font", [](auto& q) { q.font = "Arial"; });
  vary("weight", [](auto& q) { q.fontWeight = 700; });
  vary("italic", [](auto& q) { q.italic = true; });
  vary("size", [](auto& q) { q.fontSize = 29; });
  vary("line height", [](auto& q) { q.lineHeight = 1.3; });
  vary("max lines", [](auto& q) { q.maxLines = 2; });
  vary("align", [](auto& q) { q.align = "center"; });
  vary("overflow", [](auto& q) { q.overflow = "wrap-then-ellipsis"; });
  vary("letter spacing", [](auto& q) { q.letterSpacing = 0.5; });
  vary("colour", [](auto& q) { q.color = 0xff00ff00; });
  vary("opacity", [](auto& q) { q.opacity = 0.5; });
  vary("gradient", [](auto& q) { q.gradient = corevideo::graphics::GraphicsGradient{false, 90, .5, .5, {{0, 0xff000000}, {1, 0xffffffff}}}; });
  vary("x", [](auto& q) { q.box.x = 11; });
  vary("y", [](auto& q) { q.box.y = 20.5; });
  vary("wrap width", [](auto& q) { q.box.width = 299; });
  vary("height", [](auto& q) { q.box.height = 41; });
  vary("clip", [](auto& q) { q.clip.width = 200; });
  for (const auto& [label, q] : changed) EXPECT_NE(base, key(q)) << label;
  EXPECT_NE(base, key(p, 1.5f)) << "scale";
  EXPECT_NE(base, key(p, 1, 0.25f)) << "offset x (sub-pixel phase)";
  EXPECT_NE(base, key(p, 1, 0, 3)) << "offset y";
  EXPECT_NE(base, key(p, 1, 0, 0, {641, 120})) << "target size";
  auto gradient = p; gradient.gradient = corevideo::graphics::GraphicsGradient{false, 90, .5, .5, {{0, 0xff000000}, {1, 0xffffffff}}};
  auto stop = gradient; stop.gradient->stops[1].color = 0xfffffffe;
  EXPECT_NE(key(gradient), key(stop)) << "gradient stop";
}

#endif  // COREVIDEO_WITH_D3D11 && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS
