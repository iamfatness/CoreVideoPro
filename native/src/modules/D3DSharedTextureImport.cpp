#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_D3D11

#include "modules/D3DSharedTextureImport.h"

#include <dxgi1_2.h>

#include <cstdio>

namespace corevideo::modules {
namespace {
using Microsoft::WRL::ComPtr;

std::string openFailed(const char* step, HRESULT hr) {
  char text[96];
  std::snprintf(text, sizeof(text), "%s: %s 0x%08lX", ImportedBgraTexture::kOpenFailed, step,
                static_cast<unsigned long>(hr));
  return text;
}

bool sameLuid(const LUID& a, const LUID& b) { return a.LowPart == b.LowPart && a.HighPart == b.HighPart; }

// OpenSharedResourceByName returns E_INVALIDARG both for a name that does not
// exist and for a texture made on another adapter. Failure path only (once per
// host generation): try the name on every other adapter to tell them apart.
bool opensOnAnotherAdapter(const std::wstring& name, const LUID& own) {
  ComPtr<IDXGIFactory1> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
  ComPtr<IDXGIAdapter1> adapter;
  for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i, adapter.Reset()) {
    DXGI_ADAPTER_DESC1 desc{};
    if (FAILED(adapter->GetDesc1(&desc)) || sameLuid(desc.AdapterLuid, own)) continue;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11Device1> device1;
    if (FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr)) || FAILED(device.As(&device1))) continue;
    ComPtr<ID3D11Texture2D> probe;
    if (SUCCEEDED(device1->OpenSharedResourceByName(name.c_str(), DXGI_SHARED_RESOURCE_READ, IID_PPV_ARGS(&probe))))
      return true;
  }
  return false;
}
}  // namespace

std::shared_ptr<ImportedBgraTexture> ImportedBgraTexture::open(ID3D11Device1* device, const std::wstring& name,
                                                               LUID expectedAdapter, std::string& error) {
  error.clear();
  if (!device) { error = openFailed("no device", E_POINTER); return {}; }
  if (name.empty()) { error = openFailed("no name", E_INVALIDARG); return {}; }

  ComPtr<IDXGIDevice> dxgi;
  ComPtr<IDXGIAdapter> adapter;
  DXGI_ADAPTER_DESC adapterDesc{};
  if (HRESULT hr = device->QueryInterface(IID_PPV_ARGS(&dxgi)); FAILED(hr)) { error = openFailed("adapter", hr); return {}; }
  if (HRESULT hr = dxgi->GetAdapter(&adapter); FAILED(hr)) { error = openFailed("adapter", hr); return {}; }
  if (HRESULT hr = adapter->GetDesc(&adapterDesc); FAILED(hr)) { error = openFailed("adapter", hr); return {}; }
  if (!sameLuid(adapterDesc.AdapterLuid, expectedAdapter)) { error = kAdapterMismatch; return {}; }

  auto image = std::shared_ptr<ImportedBgraTexture>(new ImportedBgraTexture());
  HRESULT hr = device->OpenSharedResourceByName(name.c_str(), DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                                                IID_PPV_ARGS(&image->texture_));
  if (FAILED(hr)) {
    // The texture was made on another adapter (the spike's cross-adapter open).
    if (hr == E_INVALIDARG && opensOnAnotherAdapter(name, adapterDesc.AdapterLuid)) error = kAdapterMismatch;
    else error = openFailed("open", hr);
    return {};
  }

  D3D11_TEXTURE2D_DESC desc{};
  image->texture_->GetDesc(&desc);
  if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM || desc.ArraySize != 1 || desc.SampleDesc.Count != 1 ||
      !(desc.MiscFlags & D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX) || !(desc.BindFlags & D3D11_BIND_SHADER_RESOURCE)) {
    error = openFailed("not a keyed-mutex BGRA texture", E_INVALIDARG);
    return {};
  }
  if (hr = image->texture_.As(&image->mutex_); FAILED(hr)) { error = openFailed("keyed mutex", hr); return {}; }
  if (hr = device->CreateShaderResourceView(image->texture_.Get(), nullptr, &image->srv_); FAILED(hr)) {
    error = openFailed("view", hr);
    return {};
  }
  image->backend = Backend::D3D11Bgra;
  image->width = static_cast<int>(desc.Width);
  image->height = static_cast<int>(desc.Height);
  return image;
}

ImportedBgraTexture::~ImportedBgraTexture() { release(); }

bool ImportedBgraTexture::acquire() {
  if (held_) return true;
  lastAcquire_ = mutex_->AcquireSync(kKey, 0);
  held_ = lastAcquire_ == S_OK;
  return held_;
}

void ImportedBgraTexture::release() {
  if (!held_) return;
  mutex_->ReleaseSync(kKey);
  held_ = false;
}

}  // namespace corevideo::modules

#endif
