#include <gtest/gtest.h>

#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_D3D11
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
#include "modules/D3DSharedTextureImport.h"

using Microsoft::WRL::ComPtr;
using corevideo::modules::ImportedBgraTexture;

// The local gtest shim's ASSERT_* does not return; setup failures must.
#define REQUIRE(condition) do { const bool ok_ = static_cast<bool>(condition); ASSERT_TRUE(ok_) << #condition; if (!ok_) return; } while (0)

namespace {
constexpr int kSize = 64;
constexpr uint32_t kPixel = 0x80402010u;  // BGRA bytes 10 20 40 80

std::wstring uniqueName() {
  static std::atomic<int> counter{0};
  return L"Local\\CoreVideoPro.test.texture-import." + std::to_wstring(GetCurrentProcessId()) + L"." +
         std::to_wstring(++counter);
}

// A producer (the browser host's role) and a consumer (the core's render device)
// on the same WARP adapter in one process.
struct Rig {
  ComPtr<ID3D11Device> producer;
  ComPtr<ID3D11DeviceContext> producerContext;
  ComPtr<ID3D11Device1> consumer;
  ComPtr<ID3D11DeviceContext> consumerContext;
  LUID adapter{};

  bool start() {
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr, 0, D3D11_SDK_VERSION, &producer, nullptr, &producerContext))) return false;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> dxgiAdapter;
    DXGI_ADAPTER_DESC desc{};
    if (FAILED(producer.As(&dxgi)) || FAILED(dxgi->GetAdapter(&dxgiAdapter)) || FAILED(dxgiAdapter->GetDesc(&desc)))
      return false;
    adapter = desc.AdapterLuid;
    ComPtr<ID3D11Device> device;
    if (FAILED(D3D11CreateDevice(dxgiAdapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr,
            &consumerContext))) return false;
    return SUCCEEDED(device.As(&consumer));
  }

  // The host's ring texture: BGRA, NT-handle + keyed mutex, exported under a name.
  struct Exported {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<IDXGIKeyedMutex> mutex;
    HANDLE handle = nullptr;
    ~Exported() { if (handle) CloseHandle(handle); }
  };
  bool exportTexture(const std::wstring& name, Exported& out) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = kSize;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    std::vector<uint32_t> pixels(kSize * kSize, kPixel);
    D3D11_SUBRESOURCE_DATA data{pixels.data(), kSize * 4, 0};
    if (FAILED(producer->CreateTexture2D(&desc, &data, &out.texture))) return false;
    if (FAILED(out.texture.As(&out.mutex))) return false;
    ComPtr<IDXGIResource1> resource;
    if (FAILED(out.texture.As(&resource))) return false;
    if (FAILED(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
            name.c_str(), &out.handle))) return false;
    producerContext->Flush();
    return true;
  }

  uint32_t firstPixel(ID3D11ShaderResourceView* srv) {
    ComPtr<ID3D11Resource> resource;
    srv->GetResource(&resource);
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = kSize;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(consumer->CreateTexture2D(&desc, nullptr, &staging))) return 0;
    consumerContext->CopyResource(staging.Get(), resource.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(consumerContext->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return 0;
    const uint32_t value = *static_cast<const uint32_t*>(mapped.pData);
    consumerContext->Unmap(staging.Get(), 0);
    return value;
  }
};
}  // namespace

TEST(D3DSharedTextureImport, OpensNamedKeyedMutexTextureAndReadsPixels) {
  Rig rig;
  REQUIRE(rig.start());
  const auto name = uniqueName();
  Rig::Exported exported;
  REQUIRE(rig.exportTexture(name, exported));

  std::string error;
  auto imported = ImportedBgraTexture::open(rig.consumer.Get(), name, rig.adapter, error);
  ASSERT_TRUE(imported != nullptr) << error;
  if (!imported) return;
  EXPECT_TRUE(error.empty());
  EXPECT_EQ(imported->backend, corevideo::modules::GpuVideoFrame::Backend::D3D11Bgra);
  EXPECT_EQ(imported->width, kSize);
  EXPECT_EQ(imported->height, kSize);
  REQUIRE(imported->srv() != nullptr);

  ASSERT_TRUE(imported->acquire());
  EXPECT_EQ(rig.firstPixel(imported->srv()), kPixel);
  imported->release();

  // A held (no change) frame is sampled again from the same texture.
  ASSERT_TRUE(imported->acquire());
  EXPECT_EQ(rig.firstPixel(imported->srv()), kPixel);
  imported->release();

  // The producer can take the texture back for its next write.
  EXPECT_EQ(exported.mutex->AcquireSync(0, 0), S_OK);
  exported.mutex->ReleaseSync(0);
}

// "Never waits": the 0 ms acquire returns at once while the host holds the key.
// Bounded at 50 ms, not 2 ms, so a loaded CI runner cannot flake it; a real
// wait would block until the producer released (forever here). One warm-up
// acquire/release first so first-call driver work is not timed.
TEST(D3DSharedTextureImport, AcquireTimesOutWithoutBlockingWhileProducerHoldsIt) {
  Rig rig;
  REQUIRE(rig.start());
  const auto name = uniqueName();
  Rig::Exported exported;
  REQUIRE(rig.exportTexture(name, exported));
  std::string error;
  auto imported = ImportedBgraTexture::open(rig.consumer.Get(), name, rig.adapter, error);
  ASSERT_TRUE(imported != nullptr) << error;
  if (!imported) return;
  REQUIRE(imported->acquire());  // warm-up
  imported->release();

  ASSERT_EQ(exported.mutex->AcquireSync(0, 0), S_OK);  // the host is writing
  const auto started = std::chrono::steady_clock::now();
  const bool acquired = imported->acquire();
  const auto elapsed = std::chrono::steady_clock::now() - started;
  EXPECT_FALSE(acquired);
  EXPECT_EQ(imported->lastAcquireResult(), static_cast<HRESULT>(WAIT_TIMEOUT));
  EXPECT_LT(elapsed, std::chrono::milliseconds(50));

  exported.mutex->ReleaseSync(0);
  EXPECT_TRUE(imported->acquire());
  imported->release();
}

// Plan Review Focus 3 (hybrid GPU). Two ways a texture from another adapter
// shows up:
//  (a) the consumer's adapter is not the expected one: open() refuses it.
//  (b) the consumer's LUID matches, but the host made the texture on another
//      adapter: open() fails with E_INVALIDARG (indistinguishable from a
//      missing name), and the one-shot diagnosis names the mismatch.
// (b) runs a WARP texture against a hardware device; it passed on the owner's
// RTX 4090 box (2026-12-25). It prints [SKIPPED] on a box with no hardware
// adapter, or if some driver opens a WARP texture after all.
TEST(D3DSharedTextureImport, RefusesTextureFromAnotherAdapter) {
  Rig rig;
  REQUIRE(rig.start());  // producer on WARP
  const auto name = uniqueName();
  Rig::Exported exported;
  REQUIRE(rig.exportTexture(name, exported));

  std::string error;
  LUID other{};
  other.LowPart = 1;
  other.HighPart = 1;
  EXPECT_EQ(ImportedBgraTexture::open(rig.consumer.Get(), name, other, error), nullptr);
  EXPECT_EQ(error, "browser texture adapter mismatch");

  ComPtr<IDXGIFactory1> factory;
  REQUIRE(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))));
  ComPtr<IDXGIAdapter1> adapter;
  ComPtr<ID3D11Device1> hardware;
  LUID hardwareLuid{};
  for (UINT i = 0; !hardware && factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i, adapter.Reset()) {
    DXGI_ADAPTER_DESC1 desc{};
    if (FAILED(adapter->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
    if (desc.AdapterLuid.LowPart == rig.adapter.LowPart && desc.AdapterLuid.HighPart == rig.adapter.HighPart) continue;
    ComPtr<ID3D11Device> device;
    if (FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr)) || FAILED(device.As(&hardware))) continue;
    hardwareLuid = desc.AdapterLuid;
  }
  if (!hardware) {
    std::printf("[SKIPPED] D3DSharedTextureImport cross-adapter open: needs a hardware adapter besides WARP\n");
    return;
  }

  auto imported = ImportedBgraTexture::open(hardware.Get(), name, hardwareLuid, error);
  if (imported) {
    std::printf("[SKIPPED] D3DSharedTextureImport cross-adapter open: this driver opened a WARP texture\n");
    return;
  }
  EXPECT_EQ(error, "browser texture open failed: open 0x80070057");
  EXPECT_TRUE(ImportedBgraTexture::existsOnAnotherAdapter(name, hardwareLuid));
}

// A name the host has not created yet: open() fails fast and never probes the
// other adapters (the supervisor retries it while the host starts).
TEST(D3DSharedTextureImport, MissingNameFailsLoudly) {
  Rig rig;
  REQUIRE(rig.start());
  const auto diagnosesBefore = ImportedBgraTexture::diagnosisCount();
  std::string error;
  auto imported = ImportedBgraTexture::open(rig.consumer.Get(), uniqueName(), rig.adapter, error);
  EXPECT_EQ(imported, nullptr);
  EXPECT_EQ(error.rfind("browser texture open failed", 0), 0u) << error;
  EXPECT_EQ(ImportedBgraTexture::diagnosisCount(), diagnosesBefore);
}

// The end-of-retry diagnosis for a name that exists nowhere says "not on
// another adapter", so the supervisor reports open failed, not a mismatch.
TEST(D3DSharedTextureImport, DiagnosisFindsNoOtherAdapterForMissingName) {
  Rig rig;
  REQUIRE(rig.start());
  EXPECT_FALSE(ImportedBgraTexture::existsOnAnotherAdapter(uniqueName(), rig.adapter));
}

#endif
