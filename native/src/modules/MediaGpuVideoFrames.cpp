#include "modules/MediaGpuVideoFrames.h"

#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER

#include "modules/D3DVideoFrame.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <map>
#include <thread>
#include <utility>
#include <vector>

namespace corevideo::modules {
namespace {

std::string hresultText(const char* step, HRESULT hr) {
  char text[96]{};
  std::snprintf(text, sizeof(text), "%s (hr=0x%08lx)", step, static_cast<unsigned long>(hr));
  return text;
}

std::string narrow(const wchar_t* value) {
  std::string out;
  for (const wchar_t* p = value; p && *p; ++p) out.push_back(*p < 0x80 ? static_cast<char>(*p) : '?');
  return out;
}

bool sameLuid(const LUID& a, const LUID& b) { return a.LowPart == b.LowPart && a.HighPart == b.HighPart; }

// The picture inside the decoder's (macroblock-aligned) surface: 1920x1080
// inside a 1920x1088 H.264 surface. Minimum display aperture first, then the
// geometric aperture, then the frame size; always clamped to the texture.
RECT displayRect(IMFMediaType* type, UINT textureWidth, UINT textureHeight) {
  RECT rect{0, 0, static_cast<LONG>(textureWidth), static_cast<LONG>(textureHeight)};
  if (!type) return rect;
  UINT32 frameWidth = 0, frameHeight = 0;
  if (SUCCEEDED(MFGetAttributeSize(type, MF_MT_FRAME_SIZE, &frameWidth, &frameHeight)) && frameWidth && frameHeight) {
    rect.right = static_cast<LONG>((std::min)(frameWidth, textureWidth));
    rect.bottom = static_cast<LONG>((std::min)(frameHeight, textureHeight));
  }
  for (const GUID& key : {MF_MT_MINIMUM_DISPLAY_APERTURE, MF_MT_GEOMETRIC_APERTURE}) {
    MFVideoArea area{};
    UINT32 size = 0;
    if (FAILED(type->GetBlob(key, reinterpret_cast<UINT8*>(&area), sizeof(area), &size)) || size < sizeof(area)) continue;
    const LONG left = area.OffsetX.value, top = area.OffsetY.value;
    const LONG right = left + area.Area.cx, bottom = top + area.Area.cy;
    if (area.Area.cx <= 0 || area.Area.cy <= 0 || left < 0 || top < 0 ||
        right > static_cast<LONG>(textureWidth) || bottom > static_cast<LONG>(textureHeight)) continue;
    rect = {left, top, right, bottom};
    break;
  }
  return rect;
}

// The decoded picture's YCbCr encoding from its media type. Unlabelled video
// follows the usual convention: BT.709 from 720 lines up, BT.601 below, and
// studio (16-235) range.
DXGI_COLOR_SPACE_TYPE inputColorSpace(IMFMediaType* type, int height) {
  UINT32 matrix = 0, range = 0, transfer = 0;
  if (type) {
    (void)type->GetUINT32(MF_MT_YUV_MATRIX, &matrix);
    (void)type->GetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, &range);
    (void)type->GetUINT32(MF_MT_TRANSFER_FUNCTION, &transfer);
  }
  const bool full = range == MFNominalRange_0_255;
  if (matrix == MFVideoTransferMatrix_BT2020_10 || matrix == MFVideoTransferMatrix_BT2020_12) {
    if (transfer == MFVideoTransFunc_2084) return DXGI_COLOR_SPACE_YCBCR_STUDIO_G2084_LEFT_P2020;
    return full ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P2020 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P2020;
  }
  const bool bt601 = matrix == MFVideoTransferMatrix_BT601 || (matrix != MFVideoTransferMatrix_BT709 && height < 720);
  if (bt601) return full ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601;
  return full ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
}

// The legacy (pre-11.1) description of the same encoding, for drivers without
// ID3D11VideoContext1. It cannot express BT.2020; those clips use BT.709.
D3D11_VIDEO_PROCESSOR_COLOR_SPACE legacyColorSpace(DXGI_COLOR_SPACE_TYPE space) {
  D3D11_VIDEO_PROCESSOR_COLOR_SPACE out{};
  out.Usage = 0;
  out.RGB_Range = 0;
  const bool full = space == DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601 ||
                    space == DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709 ||
                    space == DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P2020;
  out.YCbCr_Matrix = (space == DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601 ||
                      space == DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601) ? 0 : 1;
  out.Nominal_Range = full ? D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255 : D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
  return out;
}

// Holds the device through the DXGI device manager while this object drives
// the decode device's immediate context, so a decoder thread inside Media
// Foundation never interleaves a multi-call sequence with ours.
class DeviceLock {
 public:
  DeviceLock(IMFDXGIDeviceManager* manager, HANDLE handle) : manager_(manager), handle_(handle) {
    ComPtr<ID3D11Device> device;
    HRESULT hr = manager_->LockDevice(handle_, IID_PPV_ARGS(&device), TRUE);
    locked_ = SUCCEEDED(hr);
    status_ = hr;
  }
  ~DeviceLock() { if (locked_) manager_->UnlockDevice(handle_, FALSE); }
  bool locked() const { return locked_; }
  HRESULT status() const { return status_; }
 private:
  IMFDXGIDeviceManager* manager_;
  HANDLE handle_;
  bool locked_ = false;
  HRESULT status_ = S_OK;
};

std::atomic<uint64_t> nextPoolGeneration{1u << 20};

}  // namespace

struct MediaGpuVideoFrames::State {
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  ComPtr<ID3D11VideoDevice> videoDevice;
  ComPtr<ID3D11VideoContext> videoContext;
  ComPtr<ID3D11VideoContext1> videoContext1;
  ComPtr<IMFDXGIDeviceManager> manager;
  HANDLE deviceHandle = nullptr;
  std::string adapterName;

  // Video processor for one (input format, surface size, output size).
  ComPtr<ID3D11VideoProcessorEnumerator> enumerator;
  ComPtr<ID3D11VideoProcessor> processor;
  DXGI_FORMAT processorFormat = DXGI_FORMAT_UNKNOWN;
  UINT processorInputWidth = 0, processorInputHeight = 0;
  int outputWidth = 0, outputHeight = 0;
  ComPtr<ID3D11Texture2D> output;
  ComPtr<ID3D11VideoProcessorOutputView> outputView;
  // The decoder recycles a fixed set of surfaces: one input view per surface.
  std::map<std::pair<ID3D11Texture2D*, UINT>, std::pair<ComPtr<ID3D11Texture2D>, ComPtr<ID3D11VideoProcessorInputView>>> inputViews;

  std::unique_ptr<D3DVideoFramePool> pool, monitorPool;
  std::vector<std::unique_ptr<D3DVideoFramePool>> retired;
  uint64_t poolRevision = 0, monitorRevision = 0;
  int poolWidth = 0, poolHeight = 0;

  struct Pending { int slot = -1; int monitorSlot = -1; int width = 0; int height = 0; };
  std::optional<Pending> pending;

  void pruneRetired() {
    retired.erase(std::remove_if(retired.begin(), retired.end(),
        [&](const auto& old) { return !old || old->idle(context.Get()); }), retired.end());
  }

  bool ensureProcessor(DXGI_FORMAT format, UINT inputWidth, UINT inputHeight, int width, int height, std::string& reason) {
    if (processor && format == processorFormat && inputWidth == processorInputWidth &&
        inputHeight == processorInputHeight && width == outputWidth && height == outputHeight) return true;
    processor.Reset(); enumerator.Reset(); output.Reset(); outputView.Reset(); inputViews.clear();
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
    content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    content.InputFrameRate = {30, 1};
    content.InputWidth = inputWidth; content.InputHeight = inputHeight;
    content.OutputFrameRate = {30, 1};
    content.OutputWidth = static_cast<UINT>(width); content.OutputHeight = static_cast<UINT>(height);
    content.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    if (const HRESULT hr = videoDevice->CreateVideoProcessorEnumerator(&content, &enumerator); FAILED(hr)) {
      reason = hresultText("video processor enumerator", hr); return false;
    }
    UINT support = 0;
    if (FAILED(enumerator->CheckVideoProcessorFormat(format, &support)) ||
        !(support & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT)) {
      reason = "the video processor cannot read decoder format " + std::to_string(static_cast<int>(format)); return false;
    }
    support = 0;
    if (FAILED(enumerator->CheckVideoProcessorFormat(DXGI_FORMAT_B8G8R8A8_UNORM, &support)) ||
        !(support & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT)) {
      reason = "the video processor cannot write BGRA"; return false;
    }
    if (const HRESULT hr = videoDevice->CreateVideoProcessor(enumerator.Get(), 0, &processor); FAILED(hr)) {
      reason = hresultText("create video processor", hr); return false;
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(width); desc.Height = static_cast<UINT>(height);
    desc.MipLevels = desc.ArraySize = 1; desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (const HRESULT hr = device->CreateTexture2D(&desc, nullptr, &output); FAILED(hr)) {
      reason = hresultText("create BGRA target", hr); processor.Reset(); return false;
    }
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC viewDesc{};
    viewDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    if (const HRESULT hr = videoDevice->CreateVideoProcessorOutputView(output.Get(), enumerator.Get(), &viewDesc, &outputView); FAILED(hr)) {
      reason = hresultText("create video processor output view", hr); processor.Reset(); return false;
    }
    // No driver "enhancement" (noise reduction, edge enhancement, skin tone):
    // the clip is shown as encoded. Opaque alpha: video is never see-through.
    videoContext->VideoProcessorSetStreamAutoProcessingMode(processor.Get(), 0, FALSE);
    videoContext->VideoProcessorSetStreamFrameFormat(processor.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    videoContext->VideoProcessorSetOutputAlphaFillMode(processor.Get(), D3D11_VIDEO_PROCESSOR_ALPHA_FILL_MODE_OPAQUE, 0);
    const RECT target{0, 0, width, height};
    videoContext->VideoProcessorSetOutputTargetRect(processor.Get(), TRUE, &target);
    videoContext->VideoProcessorSetStreamDestRect(processor.Get(), 0, TRUE, &target);
    if (videoContext1) {
      videoContext1->VideoProcessorSetOutputColorSpace1(processor.Get(), DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    } else {
      D3D11_VIDEO_PROCESSOR_COLOR_SPACE outSpace{};
      outSpace.RGB_Range = 0;  // full-range RGB, what the compositor samples
      outSpace.YCbCr_Matrix = 1;
      videoContext->VideoProcessorSetOutputColorSpace(processor.Get(), &outSpace);
    }
    processorFormat = format; processorInputWidth = inputWidth; processorInputHeight = inputHeight;
    outputWidth = width; outputHeight = height;
    return true;
  }

  ID3D11VideoProcessorInputView* inputView(ID3D11Texture2D* texture, UINT slice, std::string& reason) {
    const auto key = std::make_pair(texture, slice);
    if (auto found = inputViews.find(key); found != inputViews.end()) return found->second.second.Get();
    if (inputViews.size() >= 64) inputViews.clear();  // a decoder that keeps allocating surfaces
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC desc{};
    desc.FourCC = 0;
    desc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    desc.Texture2D.MipSlice = 0;
    desc.Texture2D.ArraySlice = slice;
    ComPtr<ID3D11VideoProcessorInputView> view;
    if (const HRESULT hr = videoDevice->CreateVideoProcessorInputView(texture, enumerator.Get(), &desc, &view); FAILED(hr)) {
      reason = hresultText("create video processor input view", hr); return nullptr;
    }
    auto& entry = inputViews[key];
    entry.first = texture;
    entry.second = view;
    return view.Get();
  }

  // The production pool for this size and the current consumer set, rebuilt
  // when either changes. The old pool retires until every frame it lent out
  // is gone; it never blocks the new one (a held on-air frame would otherwise
  // keep the old pool busy for ever).
  bool ensurePools(int width, int height, std::string& reason) {
    pruneRetired();
    const auto revision = D3DVideoConsumers::revision();
    if (!pool || poolWidth != width || poolHeight != height || poolRevision != revision) {
      auto candidate = std::make_unique<D3DVideoFramePool>();
      if (!candidate->initialize(device.Get(), width, height, nextPoolGeneration.fetch_add(1), false, false,
              kProductionSlots)) {
        const auto& failure = candidate->initFailure();
        reason = std::string("GPU frame pool ") + (failure.step ? failure.step : "failed") +
                 (failure.hr != S_OK ? hresultText("", failure.hr) : std::string{});
        return false;
      }
      if (pool) retired.push_back(std::move(pool));
      pool = std::move(candidate);
      poolWidth = width; poolHeight = height; poolRevision = revision;
    }
    const auto consumers = D3DVideoConsumers::snapshot();
    const bool monitorDemand = std::any_of(consumers.begin(), consumers.end(), [](const auto& c) { return c->monitor; });
    if (!monitorDemand) {
      if (monitorPool) retired.push_back(std::move(monitorPool));
      return true;
    }
    if (!monitorPool || !monitorPool->dimensions(width, height) || monitorRevision != revision) {
      // Optional: a monitor pool that cannot be built leaves Program untouched.
      auto candidate = std::make_unique<D3DVideoFramePool>();
      if (candidate->initialize(device.Get(), width, height, nextPoolGeneration.fetch_add(1), true, false, kMonitorSlots)) {
        if (monitorPool) retired.push_back(std::move(monitorPool));
        monitorPool = std::move(candidate);
        monitorRevision = revision;
      } else if (monitorPool && !monitorPool->dimensions(width, height)) {
        retired.push_back(std::move(monitorPool));
      }
    }
    return true;
  }
};

MediaGpuVideoFrames::MediaGpuVideoFrames(std::unique_ptr<State> state) : state_(std::move(state)) {}

MediaGpuVideoFrames::~MediaGpuVideoFrames() {
  if (!state_) return;
  state_->pending.reset();
  state_->pool.reset(); state_->monitorPool.reset(); state_->retired.clear();
  if (state_->manager && state_->deviceHandle) state_->manager->CloseDeviceHandle(state_->deviceHandle);
}

std::unique_ptr<MediaGpuVideoFrames> MediaGpuVideoFrames::create(std::string& reason) {
  // The Program compositor's adapter: frames are shared to it by handle, which
  // only works on the same adapter.
  const auto consumers = D3DVideoConsumers::snapshot();
  const auto program = std::find_if(consumers.begin(), consumers.end(), [](const auto& c) { return !c->monitor; });
  if (program == consumers.end()) { reason = "no GPU compositor"; return nullptr; }
  const LUID luid = (*program)->adapter;
  ComPtr<IDXGIFactory1> factory;
  if (const HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory)); FAILED(hr)) { reason = hresultText("DXGI factory", hr); return nullptr; }
  ComPtr<IDXGIAdapter1> adapter;
  DXGI_ADAPTER_DESC1 adapterDesc{};
  for (UINT index = 0;; ++index) {
    ComPtr<IDXGIAdapter1> candidate;
    if (factory->EnumAdapters1(index, &candidate) == DXGI_ERROR_NOT_FOUND) break;
    DXGI_ADAPTER_DESC1 desc{};
    if (SUCCEEDED(candidate->GetDesc1(&desc)) && sameLuid(desc.AdapterLuid, luid)) {
      adapter = candidate; adapterDesc = desc; break;
    }
  }
  if (!adapter) { reason = "the compositor's adapter was not found"; return nullptr; }
  auto state = std::make_unique<State>();
  state->adapterName = narrow(adapterDesc.Description);
  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
  HRESULT hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
      D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 2, D3D11_SDK_VERSION,
      &state->device, nullptr, &state->context);
  if (FAILED(hr)) { reason = hresultText(("decode device on " + state->adapterName).c_str(), hr); return nullptr; }
  ComPtr<ID3D10Multithread> multithread;
  if (SUCCEEDED(state->device.As(&multithread))) multithread->SetMultithreadProtected(TRUE);
  if (FAILED(hr = state->device.As(&state->videoDevice)) || FAILED(hr = state->context.As(&state->videoContext))) {
    reason = hresultText("the device has no video interface", hr); return nullptr;
  }
  (void)state->context.As(&state->videoContext1);
  UINT token = 0;
  if (FAILED(hr = MFCreateDXGIDeviceManager(&token, &state->manager))) { reason = hresultText("DXGI device manager", hr); return nullptr; }
  if (FAILED(hr = state->manager->ResetDevice(state->device.Get(), token))) { reason = hresultText("DXGI device manager reset", hr); return nullptr; }
  if (FAILED(hr = state->manager->OpenDeviceHandle(&state->deviceHandle))) { reason = hresultText("DXGI device handle", hr); return nullptr; }
  return std::unique_ptr<MediaGpuVideoFrames>(new MediaGpuVideoFrames(std::move(state)));
}

IMFDXGIDeviceManager* MediaGpuVideoFrames::deviceManager() const { return state_->manager.Get(); }
const std::string& MediaGpuVideoFrames::adapterName() const { return state_->adapterName; }
bool MediaGpuVideoFrames::pending() const { return state_->pending.has_value(); }
void MediaGpuVideoFrames::discardPending() { state_->pending.reset(); }

bool MediaGpuVideoFrames::canAccept() {
  auto& s = *state_;
  if (s.pending) return false;
  if (!s.pool || s.poolRevision != D3DVideoConsumers::revision()) return true;  // a new pool is built on submit
  DeviceLock lock(s.manager.Get(), s.deviceHandle);
  if (!lock.locked()) return false;
  return s.pool->hasFreeSlot(s.context.Get());
}

MediaGpuVideoFrames::Submit MediaGpuVideoFrames::submit(IMFSample* sample, IMFMediaType* type, std::string& reason) {
  auto& s = *state_;
  if (s.pending) { reason = "a frame is still converting"; return Submit::Failed; }
  ComPtr<IMFMediaBuffer> buffer;
  if (HRESULT hr = sample->GetBufferByIndex(0, &buffer); FAILED(hr)) { reason = hresultText("sample buffer", hr); return Submit::Failed; }
  ComPtr<IMFDXGIBuffer> dxgiBuffer;
  if (FAILED(buffer.As(&dxgiBuffer))) { reason = "the decoder returned system-memory frames"; return Submit::NotGpu; }
  ComPtr<ID3D11Texture2D> texture;
  UINT subresource = 0;
  if (HRESULT hr = dxgiBuffer->GetResource(IID_PPV_ARGS(&texture)); FAILED(hr)) { reason = hresultText("decoder texture", hr); return Submit::Failed; }
  if (HRESULT hr = dxgiBuffer->GetSubresourceIndex(&subresource); FAILED(hr)) { reason = hresultText("decoder subresource", hr); return Submit::Failed; }
  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  if (desc.Format != DXGI_FORMAT_NV12 && desc.Format != DXGI_FORMAT_P010) {
    reason = "decoder texture format " + std::to_string(static_cast<int>(desc.Format)) + " is not NV12/P010";
    return Submit::Failed;
  }
  const RECT source = displayRect(type, desc.Width, desc.Height);
  const int width = (source.right - source.left) & ~1;
  const int height = (source.bottom - source.top) & ~1;
  if (width <= 0 || height <= 0) { reason = "empty decoded picture"; return Submit::Failed; }

  DeviceLock lock(s.manager.Get(), s.deviceHandle);
  if (!lock.locked()) { reason = hresultText("lock decode device", lock.status()); return Submit::Failed; }
  if (!s.ensureProcessor(desc.Format, desc.Width, desc.Height, width, height, reason)) return Submit::Failed;
  const UINT slice = desc.MipLevels ? subresource / desc.MipLevels : subresource;
  auto* input = s.inputView(texture.Get(), slice, reason);
  if (!input) return Submit::Failed;
  const RECT crop{source.left, source.top, source.left + width, source.top + height};
  s.videoContext->VideoProcessorSetStreamSourceRect(s.processor.Get(), 0, TRUE, &crop);
  const auto space = inputColorSpace(type, height);
  if (s.videoContext1) s.videoContext1->VideoProcessorSetStreamColorSpace1(s.processor.Get(), 0, space);
  else {
    const auto legacy = legacyColorSpace(space);
    s.videoContext->VideoProcessorSetStreamColorSpace(s.processor.Get(), 0, &legacy);
  }
  D3D11_VIDEO_PROCESSOR_STREAM stream{};
  stream.Enable = TRUE;
  stream.pInputSurface = input;
  if (const HRESULT hr = s.videoContext->VideoProcessorBlt(s.processor.Get(), s.outputView.Get(), 0, 1, &stream); FAILED(hr)) {
    reason = hresultText("video processor blit", hr); return Submit::Failed;
  }
  if (!s.ensurePools(width, height, reason)) return Submit::Failed;
  const int slot = s.pool->beginCopy(s.context.Get(), s.output.Get());
  if (slot < 0) { reason = "no free GPU frame slot"; return Submit::Failed; }
  const int monitorSlot = s.monitorPool ? s.monitorPool->beginCopy(s.context.Get(), s.output.Get()) : -1;
  s.context->Flush();
  s.pending = State::Pending{slot, monitorSlot, width, height};
  return Submit::Started;
}

std::optional<MediaGpuVideoFrame> MediaGpuVideoFrames::completed(int waitMs) {
  auto& s = *state_;
  if (!s.pending) return std::nullopt;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(waitMs);
  for (;;) {
    {
      DeviceLock lock(s.manager.Get(), s.deviceHandle);
      if (lock.locked()) {
        if (auto gpu = s.pool->completed(s.context.Get(), s.pending->slot)) {
          MediaGpuVideoFrame frame;
          frame.gpu = std::move(gpu);
          if (s.monitorPool && s.pending->monitorSlot >= 0)
            frame.monitorGpu = s.monitorPool->completed(s.context.Get(), s.pending->monitorSlot);
          frame.width = s.pending->width; frame.height = s.pending->height;
          s.pending.reset();
          return frame;
        }
      }
    }
    if (std::chrono::steady_clock::now() >= deadline) return std::nullopt;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

}  // namespace corevideo::modules

#endif
