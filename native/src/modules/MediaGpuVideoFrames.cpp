#include "modules/MediaGpuVideoFrames.h"

#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER

#include "modules/D3DVideoFrame.h"
#include "core/BoundedAsyncLog.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <map>
#include <mutex>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace corevideo::modules {
namespace {

// The process-wide residency budgets D3DVideoFramePool enforces.
constexpr size_t kProductionBudget = 512u * 1024u * 1024u;
constexpr size_t kMonitorBudget = 256u * 1024u * 1024u;

std::string hresultText(const std::string& step, HRESULT hr) {
  char text[48]{};
  std::snprintf(text, sizeof(text), " (hr=0x%08lx)", static_cast<unsigned long>(hr));
  return step + text;
}

std::string narrow(const wchar_t* value) {
  std::string out;
  for (const wchar_t* p = value; p && *p; ++p) out.push_back(*p < 0x80 ? static_cast<char>(*p) : '?');
  return out;
}

bool sameLuid(const LUID& a, const LUID& b) { return a.LowPart == b.LowPart && a.HighPart == b.HighPart; }

std::string megabytes(size_t bytes) { return std::to_string((bytes + 512 * 1024) / (1024 * 1024)) + " MB"; }

size_t poolBytes(size_t slots, int width, int height) {
  return slots * static_cast<size_t>((std::max)(width, 1)) * static_cast<size_t>((std::max)(height, 1)) * 4;
}

std::string budgetRefusal(const char* which, int width, int height, size_t needed, size_t used, size_t budget) {
  return std::string("residency-budget: ") + which + std::to_string(width) + "x" + std::to_string(height) + " needs " +
         megabytes(needed) + ", " + megabytes(used) + " of " + megabytes(budget) + " GPU frame budget in use";
}

int64_t steadyMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// The Program compositor's adapter: the first registered non-monitor consumer.
std::optional<LUID> programAdapter() {
  for (const auto& consumer : D3DVideoConsumers::snapshot())
    if (!consumer->monitor) return consumer->adapter;
  return std::nullopt;
}

// The consumers a pool must open views for (production or monitor, on one
// adapter). A pool is rebuilt only when this set changes, not on every
// registration anywhere in the process.
std::vector<uint64_t> consumerSet(const LUID& adapter, bool monitor) {
  std::vector<uint64_t> ids;
  for (const auto& consumer : D3DVideoConsumers::snapshot())
    if (consumer->monitor == monitor && sameLuid(consumer->adapter, adapter)) ids.push_back(consumer->id);
  std::sort(ids.begin(), ids.end());
  return ids;
}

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

// How the decoded picture is converted, matching the CPU path (Media
// Foundation's colour converter): the YCbCr matrix and range only, never a
// change of primaries or transfer. BT.601/BT.709 use the D3D11.0 colour-space
// description, which carries no primaries, so no driver gamut-maps them.
// BT.2020 needs ID3D11VideoContext1; its output keeps the input's primaries
// and transfer (a PQ clip stays PQ-coded: no tone-mapping, as on the CPU).
struct Conversion {
  bool bt2020 = false;
  D3D11_VIDEO_PROCESSOR_COLOR_SPACE input{};
  D3D11_VIDEO_PROCESSOR_COLOR_SPACE output{};
  DXGI_COLOR_SPACE_TYPE input1 = DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
  DXGI_COLOR_SPACE_TYPE output1 = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
};

Conversion conversionFor(IMFMediaType* type, int height) {
  UINT32 matrix = 0, range = 0, transfer = 0;
  if (type) {
    (void)type->GetUINT32(MF_MT_YUV_MATRIX, &matrix);
    (void)type->GetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, &range);
    (void)type->GetUINT32(MF_MT_TRANSFER_FUNCTION, &transfer);
  }
  const bool full = range == MFNominalRange_0_255;
  Conversion out;
  out.output.RGB_Range = 0;  // full-range RGB, what the compositor samples
  if (matrix == MFVideoTransferMatrix_BT2020_10 || matrix == MFVideoTransferMatrix_BT2020_12) {
    out.bt2020 = true;
    const bool pq = transfer == MFVideoTransFunc_2084;
    out.input1 = pq ? DXGI_COLOR_SPACE_YCBCR_STUDIO_G2084_LEFT_P2020
                    : full ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P2020 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P2020;
    out.output1 = pq ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P2020;
    return out;
  }
  const bool bt601 = matrix == MFVideoTransferMatrix_BT601 || (matrix != MFVideoTransferMatrix_BT709 && height < 720);
  out.input.YCbCr_Matrix = bt601 ? 0 : 1;
  out.input.Nominal_Range = full ? D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255 : D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
  out.output.YCbCr_Matrix = out.input.YCbCr_Matrix;
  return out;
}

// Holds the device through the DXGI device manager while one clip drives the
// shared decode device's immediate context. The lock is exclusive across
// every clip's handle and every Media Foundation decoder thread, so no
// multi-call sequence interleaves with another.
class DeviceLock {
 public:
  DeviceLock(IMFDXGIDeviceManager* manager, HANDLE handle) : manager_(manager), handle_(handle) {
    ComPtr<ID3D11Device> device;
    status_ = manager_->LockDevice(handle_, IID_PPV_ARGS(&device), TRUE);
    locked_ = SUCCEEDED(status_);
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

// One video processor (and its BGRA target) per conversion shape, shared by
// every clip on the device. Used only under the device lock.
struct Processor {
  ComPtr<ID3D11VideoProcessorEnumerator> enumerator;
  ComPtr<ID3D11VideoProcessor> processor;
  ComPtr<ID3D11Texture2D> output;
  ComPtr<ID3D11VideoProcessorOutputView> outputView;
  uint64_t lastUse = 0;
  uint64_t id = 0;  // unique for the process: input views are keyed by it, never by a pointer
};
using ProcessorKey = std::tuple<int, UINT, UINT, int, int, bool>;

// The decode device of one adapter, shared by every clip decoder on it.
struct SharedDevice {
  LUID luid{};
  std::string adapterName;
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  ComPtr<ID3D11VideoDevice> videoDevice;
  ComPtr<ID3D11VideoContext> videoContext;
  ComPtr<ID3D11VideoContext1> videoContext1;
  ComPtr<ID3D11DeviceContext4> context4;
  ComPtr<ID3D11Fence> fence;  // completion wake; null on drivers without ID3D11Device5
  ComPtr<IMFDXGIDeviceManager> manager;
  // Under the device lock:
  uint64_t fenceValue = 0;
  uint64_t processorUses = 0;
  uint64_t nextProcessorId = 0;
  std::map<ProcessorKey, Processor> processors;
  bool removed() const { return device->GetDeviceRemovedReason() != S_OK; }

  Processor* processorFor(DXGI_FORMAT format, UINT inputWidth, UINT inputHeight, int width, int height, bool bt2020,
                          std::string& reason) {
    const ProcessorKey key{static_cast<int>(format), inputWidth, inputHeight, width, height, bt2020};
    if (auto found = processors.find(key); found != processors.end()) {
      found->second.lastUse = ++processorUses;
      return &found->second;
    }
    if (processors.size() >= 8) {  // bounded: drop the least recently used shape
      auto oldest = std::min_element(processors.begin(), processors.end(),
          [](const auto& a, const auto& b) { return a.second.lastUse < b.second.lastUse; });
      processors.erase(oldest);
    }
    Processor made;
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
    content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    content.InputFrameRate = {30, 1};
    content.InputWidth = inputWidth; content.InputHeight = inputHeight;
    content.OutputFrameRate = {30, 1};
    content.OutputWidth = static_cast<UINT>(width); content.OutputHeight = static_cast<UINT>(height);
    content.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    if (const HRESULT hr = videoDevice->CreateVideoProcessorEnumerator(&content, &made.enumerator); FAILED(hr)) {
      reason = hresultText("video processor enumerator", hr); return nullptr;
    }
    UINT support = 0;
    if (FAILED(made.enumerator->CheckVideoProcessorFormat(format, &support)) ||
        !(support & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT)) {
      reason = "the video processor cannot read decoder format " + std::to_string(static_cast<int>(format)); return nullptr;
    }
    support = 0;
    if (FAILED(made.enumerator->CheckVideoProcessorFormat(DXGI_FORMAT_B8G8R8A8_UNORM, &support)) ||
        !(support & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT)) {
      reason = "the video processor cannot write BGRA"; return nullptr;
    }
    if (const HRESULT hr = videoDevice->CreateVideoProcessor(made.enumerator.Get(), 0, &made.processor); FAILED(hr)) {
      reason = hresultText("create video processor", hr); return nullptr;
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(width); desc.Height = static_cast<UINT>(height);
    desc.MipLevels = desc.ArraySize = 1; desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (const HRESULT hr = device->CreateTexture2D(&desc, nullptr, &made.output); FAILED(hr)) {
      reason = hresultText("create BGRA target", hr); return nullptr;
    }
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC viewDesc{};
    viewDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    if (const HRESULT hr = videoDevice->CreateVideoProcessorOutputView(made.output.Get(), made.enumerator.Get(), &viewDesc,
                                                                      &made.outputView); FAILED(hr)) {
      reason = hresultText("create video processor output view", hr); return nullptr;
    }
    // No driver "enhancement" (noise reduction, edge enhancement, skin tone):
    // the clip is shown as encoded. Opaque alpha: video is never see-through.
    videoContext->VideoProcessorSetStreamAutoProcessingMode(made.processor.Get(), 0, FALSE);
    videoContext->VideoProcessorSetStreamFrameFormat(made.processor.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    videoContext->VideoProcessorSetOutputAlphaFillMode(made.processor.Get(), D3D11_VIDEO_PROCESSOR_ALPHA_FILL_MODE_OPAQUE, 0);
    const RECT target{0, 0, width, height};
    videoContext->VideoProcessorSetOutputTargetRect(made.processor.Get(), TRUE, &target);
    videoContext->VideoProcessorSetStreamDestRect(made.processor.Get(), 0, TRUE, &target);
    made.lastUse = ++processorUses;
    made.id = ++nextProcessorId;
    return &(processors[key] = std::move(made));
  }
};

std::mutex registryMutex;
std::vector<std::weak_ptr<SharedDevice>> registry;

std::shared_ptr<SharedDevice> acquireDevice(const LUID& luid, MediaGpuRefusal& refusal) {
  std::lock_guard<std::mutex> lock(registryMutex);
  registry.erase(std::remove_if(registry.begin(), registry.end(), [](const auto& weak) { return weak.expired(); }),
                 registry.end());
  for (const auto& weak : registry) {
    auto shared = weak.lock();
    if (shared && sameLuid(shared->luid, luid) && !shared->removed()) return shared;
  }
  refusal.retryable = true;  // every failure below is the device, not the codec
  ComPtr<IDXGIFactory1> factory;
  if (const HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory)); FAILED(hr)) {
    refusal.reason = hresultText("DXGI factory", hr); return nullptr;
  }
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
  if (!adapter) { refusal.reason = "the compositor's adapter was not found"; return nullptr; }
  auto shared = std::make_shared<SharedDevice>();
  shared->luid = luid;
  shared->adapterName = narrow(adapterDesc.Description);
  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
  HRESULT hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
      D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 2, D3D11_SDK_VERSION,
      &shared->device, nullptr, &shared->context);
  if (FAILED(hr)) { refusal.reason = hresultText("decode device on " + shared->adapterName, hr); return nullptr; }
  ComPtr<ID3D10Multithread> multithread;
  if (SUCCEEDED(shared->device.As(&multithread))) multithread->SetMultithreadProtected(TRUE);
  if (FAILED(hr = shared->device.As(&shared->videoDevice)) || FAILED(hr = shared->context.As(&shared->videoContext))) {
    refusal.reason = hresultText("the device has no video interface", hr); return nullptr;
  }
  (void)shared->context.As(&shared->videoContext1);
  ComPtr<ID3D11Device5> device5;
  if (SUCCEEDED(shared->device.As(&device5)) && SUCCEEDED(shared->context.As(&shared->context4)) &&
      FAILED(device5->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&shared->fence)))) {
    shared->fence.Reset();
  }
  if (!shared->fence)
    core::nativeLogf("[media-decoder] %s: no D3D11 fence; GPU frames are polled\n", shared->adapterName.c_str());
  UINT token = 0;
  if (FAILED(hr = MFCreateDXGIDeviceManager(&token, &shared->manager))) {
    refusal.reason = hresultText("DXGI device manager", hr); return nullptr;
  }
  if (FAILED(hr = shared->manager->ResetDevice(shared->device.Get(), token))) {
    refusal.reason = hresultText("DXGI device manager reset", hr); return nullptr;
  }
  registry.push_back(shared);
  return shared;
}

std::atomic<uint64_t> nextPoolGeneration{1u << 20};

// The one wake the thread pool delivers for a clip's fence event. Owned
// jointly by the clip and the registered wait, so neither outlives the other.
struct WakeTarget {
  std::function<void()> wake;
};

VOID CALLBACK onGpuWorkDone(PVOID context, BOOLEAN) {
  auto* target = static_cast<WakeTarget*>(context);
  if (target && target->wake) target->wake();
}

}  // namespace

struct MediaGpuVideoFrames::State {
  std::shared_ptr<SharedDevice> shared;
  HANDLE deviceHandle = nullptr;
  // Input views of this clip's decoder surfaces (per processor). A view holds
  // its decoder surface alive, so views not used for kInputViewIdle frames
  // are dropped, and all are dropped on a new reader or a seek (a decoder
  // that reallocates its surfaces then frees the old ones). Before this, a
  // looping 4K clip kept every previous loop's surface array alive until 64
  // views piled up: hundreds of MB of VRAM per loop and growing holds at each
  // loop point with three clips decoding (#1602).
  struct InputView {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11VideoProcessorInputView> view;
    uint64_t lastUse = 0;
  };
  static constexpr uint64_t kInputViewIdle = 48;
  std::map<std::tuple<uint64_t, ID3D11Texture2D*, UINT>, InputView> inputViews;
  uint64_t inputViewUses = 0;
  std::unique_ptr<D3DVideoFramePool> pool, monitorPool;
  std::vector<std::unique_ptr<D3DVideoFramePool>> retired;
  std::vector<uint64_t> poolConsumers, monitorConsumers;
  int poolWidth = 0, poolHeight = 0;
  // Consumer sets, recomputed only when D3DVideoConsumers::revision() moves
  // (no snapshot allocation per frame).
  uint64_t consumerRevision = ~uint64_t{0};
  std::vector<uint64_t> productionNow, monitorsNow;
  // A pool that could not be built is not retried on every frame (each try
  // used to allocate shared textures and open them on every consumer, under
  // the device lock every clip and decoder thread waits on: #1602). It is
  // retried when its consumer set or size changes, or after kPoolRetryMs.
  struct Failed {
    std::vector<uint64_t> consumers;
    int width = 0, height = 0;
    int64_t retryAtMs = 0;
    bool active = false;
    bool blocks(const std::vector<uint64_t>& now, int w, int h) const {
      return active && now == consumers && w == width && h == height && steadyMs() < retryAtMs;
    }
    void mark(const std::vector<uint64_t>& now, int w, int h) {
      consumers = now; width = w; height = h; retryAtMs = steadyMs() + kPoolRetryMs; active = true;
    }
  };
  static constexpr int64_t kPoolRetryMs = 2000;
  Failed productionFailed, monitorFailed;
  std::string productionFailure;
  uint64_t lastFenceValue = 0;
  bool monitorRefusalLogged = false;
  uint64_t monitorMisses = 0;
  HANDLE event = nullptr;
  HANDLE wait = nullptr;
  std::unique_ptr<WakeTarget> wakeTarget;

  struct Pending { int slot = -1; int monitorSlot = -1; int width = 0; int height = 0; };
  std::optional<Pending> pending;

  ID3D11DeviceContext* context() const { return shared->context.Get(); }

  void pruneRetired() {
    retired.erase(std::remove_if(retired.begin(), retired.end(),
        [&](const auto& old) { return !old || old->idle(context()); }), retired.end());
  }

  void refreshConsumers() {
    const auto revision = D3DVideoConsumers::revision();
    if (revision == consumerRevision) return;
    consumerRevision = revision;
    productionNow = consumerSet(shared->luid, false);
    monitorsNow = consumerSet(shared->luid, true);
  }

  ID3D11VideoProcessorInputView* inputView(Processor& processor, ID3D11Texture2D* texture, UINT slice, std::string& reason) {
    const auto key = std::make_tuple(processor.id, texture, slice);
    ++inputViewUses;
    if (inputViewUses % 16 == 0) {
      for (auto it = inputViews.begin(); it != inputViews.end();)
        it = inputViewUses - it->second.lastUse > kInputViewIdle ? inputViews.erase(it) : std::next(it);
    }
    if (auto found = inputViews.find(key); found != inputViews.end()) {
      found->second.lastUse = inputViewUses;
      return found->second.view.Get();
    }
    if (inputViews.size() >= 64) inputViews.clear();  // a decoder that keeps allocating surfaces
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC desc{};
    desc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    desc.Texture2D.ArraySlice = slice;
    ComPtr<ID3D11VideoProcessorInputView> view;
    if (const HRESULT hr = shared->videoDevice->CreateVideoProcessorInputView(texture, processor.enumerator.Get(), &desc, &view);
        FAILED(hr)) {
      reason = hresultText("create video processor input view", hr); return nullptr;
    }
    inputViews[key] = InputView{texture, view, inputViewUses};
    return view.Get();
  }

  // The production pool for this size and this adapter's production
  // consumers, rebuilt when either changes. The old pool retires until every
  // frame it lent is gone. Before any allocation the budget is checked, so a
  // refused build allocates nothing. A failed build is not retried until its
  // consumer set or size changes or kPoolRetryMs passes. A rebuild refused
  // while the old pool still fits the size keeps the old pool (a new consumer
  // lacks views until the retry), so a transient double allocation can never
  // push the clip off the GPU.
  bool ensurePools(int width, int height, MediaGpuRefusal& refusal) {
    pruneRetired();
    refreshConsumers();
    if (productionNow.empty()) { refusal = {"no GPU compositor on " + shared->adapterName, true}; return false; }
    const bool sameSize = pool && poolWidth == width && poolHeight == height;
    if ((!sameSize || productionNow != poolConsumers) && !productionFailed.blocks(productionNow, width, height)) {
      const size_t needed = poolBytes(kProductionSlots, width, height);
      const size_t used = D3DVideoImage::residentBytes.load();
      // A same-size rebuild retires the old pool, so it needs room for both.
      bool built = false;
      if (used + needed > kProductionBudget) {
        productionFailure = budgetRefusal("", width, height, needed, used, kProductionBudget);
      } else {
        auto candidate = std::make_unique<D3DVideoFramePool>();
        if (candidate->initialize(shared->device.Get(), width, height, nextPoolGeneration.fetch_add(1), false, false,
                kProductionSlots)) {
          if (pool) retired.push_back(std::move(pool));
          pool = std::move(candidate);
          poolWidth = width; poolHeight = height; poolConsumers = productionNow;
          productionFailed.active = false;
          built = true;
        } else {
          const auto& failure = candidate->initFailure();
          const std::string step = failure.step ? failure.step : "failed";
          productionFailure = step == "residency-budget"
              ? budgetRefusal("", width, height, needed, D3DVideoImage::residentBytes.load(), kProductionBudget)
              : "GPU frame pool " + step + (failure.hr != S_OK ? hresultText("", failure.hr) : std::string{});
        }
      }
      if (!built) productionFailed.mark(productionNow, width, height);
    }
    if (!pool || poolWidth != width || poolHeight != height) {
      refusal = {productionFailure.empty() ? std::string("GPU frame pool unavailable") : productionFailure, true};
      return false;
    }
    if (monitorsNow.empty()) {
      if (monitorPool) retired.push_back(std::move(monitorPool));
      monitorConsumers.clear();
      return true;
    }
    if ((!monitorPool || !monitorPool->dimensions(width, height) || monitorsNow != monitorConsumers) &&
        !monitorFailed.blocks(monitorsNow, width, height)) {
      // Optional: a monitor pool that cannot be built leaves Program untouched.
      const size_t needed = poolBytes(kMonitorSlots, width, height);
      const size_t used = D3DVideoImage::monitorResidentBytes.load();
      std::string why;
      bool built = false;
      if (used + needed > kMonitorBudget) {
        why = budgetRefusal("monitor ", width, height, needed, used, kMonitorBudget);
      } else {
        auto candidate = std::make_unique<D3DVideoFramePool>();
        if (candidate->initialize(shared->device.Get(), width, height, nextPoolGeneration.fetch_add(1), true, false,
                kMonitorSlots)) {
          if (monitorPool) retired.push_back(std::move(monitorPool));
          monitorPool = std::move(candidate);
          monitorConsumers = monitorsNow;
          monitorFailed.active = false;
          monitorRefusalLogged = false;
          built = true;
        } else {
          why = std::string("monitor pool ") + (candidate->initFailure().step ? candidate->initFailure().step : "failed");
        }
      }
      if (!built) {
        monitorFailed.mark(monitorsNow, width, height);
        if (monitorPool && !monitorPool->dimensions(width, height)) retired.push_back(std::move(monitorPool));
        if (!monitorRefusalLogged) {
          monitorRefusalLogged = true;
          core::nativeLogf("[media-decoder] monitor copy refused (%s): monitors hold their last picture of this clip\n",
                           why.c_str());
        }
      }
    }
    return true;
  }
};

MediaGpuVideoFrames::MediaGpuVideoFrames(std::unique_ptr<State> state) : state_(std::move(state)) {}

MediaGpuVideoFrames::~MediaGpuVideoFrames() {
  if (!state_) return;
  auto& s = *state_;
  // Blocks until a running wake callback returns. Cannot deadlock: the
  // callback (MediaTransports' wake) takes only the entry's mutex, briefly,
  // and the decoder that owns this object is destroyed on its media worker
  // with that mutex NOT held (MediaTransports::run: the decoder is a local of
  // the worker, replaced outside every entry lock on a restart).
  if (s.wait) UnregisterWaitEx(s.wait, INVALID_HANDLE_VALUE);
  {
    DeviceLock lock(s.shared->manager.Get(), s.deviceHandle);
    s.pending.reset();
    s.inputViews.clear();
    s.pool.reset(); s.monitorPool.reset(); s.retired.clear();
  }
  if (s.deviceHandle) s.shared->manager->CloseDeviceHandle(s.deviceHandle);
  if (s.event) {
    // The shared fence outlives this object and still holds our event for the
    // last value we asked about. Close it only once that value is reached;
    // otherwise leak the handle rather than let the fence signal a handle the
    // process may have reused.
    bool reached = !s.shared->fence || s.lastFenceValue == 0;
    for (int waited = 0; !reached && waited < 200; ++waited) {
      reached = s.shared->fence->GetCompletedValue() >= s.lastFenceValue;
      if (!reached) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (reached) CloseHandle(s.event);
    else core::nativeLogf("[media-decoder] GPU work still pending at teardown; completion event left open\n");
  }
}

uint64_t MediaGpuVideoFrames::consumerRevision() { return D3DVideoConsumers::revision(); }

bool MediaGpuVideoFrames::feasible(int width, int height, MediaGpuRefusal& refusal) {
  if (!programAdapter()) { refusal = {"no GPU compositor", true}; return false; }
  // Hysteresis: room for the pool AND one rebuild of it (a consumer change
  // retires the old pool while the new one is built). A clip that only just
  // fits would otherwise flap between the paths, each GPU attempt a reader
  // reopen that costs a 4K decoder 250 ms to 1.4 s.
  const size_t needed = poolBytes(kProductionSlots, width, height);
  const size_t used = D3DVideoImage::residentBytes.load();
  if (used + 2 * needed > kProductionBudget) {
    refusal = {budgetRefusal("", width, height, needed, used, kProductionBudget) + " (and room for one rebuild)", true};
    return false;
  }
  return true;
}

std::unique_ptr<MediaGpuVideoFrames> MediaGpuVideoFrames::create(std::function<void()> wake, MediaGpuRefusal& refusal) {
  const auto luid = programAdapter();
  if (!luid) { refusal = {"no GPU compositor", true}; return nullptr; }
  auto state = std::make_unique<State>();
  state->shared = acquireDevice(*luid, refusal);
  if (!state->shared) return nullptr;
  if (const HRESULT hr = state->shared->manager->OpenDeviceHandle(&state->deviceHandle); FAILED(hr)) {
    refusal = {hresultText("DXGI device handle", hr), true};
    return nullptr;
  }
  if (state->shared->fence) {
    state->event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    state->wakeTarget = std::make_unique<WakeTarget>(WakeTarget{std::move(wake)});
    if (!state->event || !RegisterWaitForSingleObject(&state->wait, state->event, onGpuWorkDone,
                                                      state->wakeTarget.get(), INFINITE, WT_EXECUTEDEFAULT)) {
      const auto error = GetLastError();
      state->wait = nullptr;
      if (state->event) CloseHandle(state->event);
      state->event = nullptr;
      state->shared->manager->CloseDeviceHandle(state->deviceHandle);
      state->deviceHandle = nullptr;
      refusal = {"GPU completion wake unavailable (error " + std::to_string(error) + ")", true};
      core::nativeLogf("[media-decoder] %s\n", refusal.reason.c_str());
      return nullptr;
    }
  }
  return std::unique_ptr<MediaGpuVideoFrames>(new MediaGpuVideoFrames(std::move(state)));
}

IMFDXGIDeviceManager* MediaGpuVideoFrames::deviceManager() const { return state_->shared->manager.Get(); }
const std::string& MediaGpuVideoFrames::adapterName() const { return state_->shared->adapterName; }
bool MediaGpuVideoFrames::pending() const { return state_->pending.has_value(); }
void MediaGpuVideoFrames::discardPending() { state_->pending.reset(); }
uint64_t MediaGpuVideoFrames::monitorMisses() const { return state_->monitorMisses; }

void MediaGpuVideoFrames::newReader() {
  DeviceLock lock(state_->shared->manager.Get(), state_->deviceHandle);
  state_->inputViews.clear();
}

bool MediaGpuVideoFrames::usable() const {
  if (state_->shared->removed()) return false;
  const auto luid = programAdapter();
  return luid && sameLuid(*luid, state_->shared->luid);
}

bool MediaGpuVideoFrames::canAccept() {
  auto& s = *state_;
  if (s.pending) return false;
  DeviceLock lock(s.shared->manager.Get(), s.deviceHandle);
  if (!lock.locked()) return false;
  s.pruneRetired();
  s.refreshConsumers();
  // A new pool is built on submit (unless a failed build is waiting out its retry).
  if (!s.pool || (s.productionNow != s.poolConsumers && !s.productionFailed.blocks(s.productionNow, s.poolWidth, s.poolHeight)))
    return true;
  return s.pool->hasFreeSlot(s.context());
}

MediaGpuVideoFrames::Submit MediaGpuVideoFrames::submit(IMFSample* sample, IMFMediaType* type, MediaGpuRefusal& refusal) {
  auto& s = *state_;
  refusal = {};
  if (s.pending) { refusal = {"a frame is still converting", true}; return Submit::Failed; }
  ComPtr<IMFMediaBuffer> buffer;
  if (HRESULT hr = sample->GetBufferByIndex(0, &buffer); FAILED(hr)) {
    refusal = {hresultText("sample buffer", hr), true}; return Submit::Failed;
  }
  ComPtr<IMFDXGIBuffer> dxgiBuffer;
  if (FAILED(buffer.As(&dxgiBuffer))) { refusal = {"the decoder returned system-memory frames", false}; return Submit::NotGpu; }
  ComPtr<ID3D11Texture2D> texture;
  UINT subresource = 0;
  if (HRESULT hr = dxgiBuffer->GetResource(IID_PPV_ARGS(&texture)); FAILED(hr)) {
    refusal = {hresultText("decoder texture", hr), true}; return Submit::Failed;
  }
  if (HRESULT hr = dxgiBuffer->GetSubresourceIndex(&subresource); FAILED(hr)) {
    refusal = {hresultText("decoder subresource", hr), true}; return Submit::Failed;
  }
  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  if (desc.Format != DXGI_FORMAT_NV12 && desc.Format != DXGI_FORMAT_P010) {
    refusal = {"decoder texture format " + std::to_string(static_cast<int>(desc.Format)) + " is not NV12/P010", false};
    return Submit::Failed;
  }
  const RECT source = displayRect(type, desc.Width, desc.Height);
  const int width = (source.right - source.left) & ~1;
  const int height = (source.bottom - source.top) & ~1;
  if (width <= 0 || height <= 0) { refusal = {"empty decoded picture", false}; return Submit::Failed; }
  const auto conversion = conversionFor(type, height);
  if (conversion.bt2020 && !s.shared->videoContext1) {
    refusal = {"BT.2020 needs ID3D11VideoContext1", false};
    return Submit::Failed;
  }

  DeviceLock lock(s.shared->manager.Get(), s.deviceHandle);
  if (!lock.locked()) { refusal = {hresultText("lock decode device", lock.status()), true}; return Submit::Failed; }
  if (s.shared->removed()) {
    refusal = {hresultText("decode device removed", s.shared->device->GetDeviceRemovedReason()), true};
    return Submit::Failed;
  }
  std::string reason;
  auto* processor = s.shared->processorFor(desc.Format, desc.Width, desc.Height, width, height, conversion.bt2020, reason);
  if (!processor) { refusal = {reason, true}; return Submit::Failed; }
  const UINT slice = desc.MipLevels ? subresource / desc.MipLevels : subresource;
  auto* input = s.inputView(*processor, texture.Get(), slice, reason);
  if (!input) { refusal = {reason, true}; return Submit::Failed; }
  auto& video = *s.shared->videoContext.Get();
  const RECT crop{source.left, source.top, source.left + width, source.top + height};
  video.VideoProcessorSetStreamSourceRect(processor->processor.Get(), 0, TRUE, &crop);
  if (conversion.bt2020) {
    s.shared->videoContext1->VideoProcessorSetStreamColorSpace1(processor->processor.Get(), 0, conversion.input1);
    s.shared->videoContext1->VideoProcessorSetOutputColorSpace1(processor->processor.Get(), conversion.output1);
  } else {
    video.VideoProcessorSetStreamColorSpace(processor->processor.Get(), 0, &conversion.input);
    video.VideoProcessorSetOutputColorSpace(processor->processor.Get(), &conversion.output);
  }
  D3D11_VIDEO_PROCESSOR_STREAM stream{};
  stream.Enable = TRUE;
  stream.pInputSurface = input;
  if (const HRESULT hr = video.VideoProcessorBlt(processor->processor.Get(), processor->outputView.Get(), 0, 1, &stream);
      FAILED(hr)) {
    refusal = {hresultText("video processor blit", hr), true}; return Submit::Failed;
  }
  if (!s.ensurePools(width, height, refusal)) return Submit::Failed;
  const int slot = s.pool->beginCopy(s.context(), processor->output.Get());
  if (slot < 0) { refusal = {"no free GPU frame slot", true}; return Submit::Failed; }
  const int monitorSlot = s.monitorPool ? s.monitorPool->beginCopy(s.context(), processor->output.Get()) : -1;
  if (!s.monitorsNow.empty() && monitorSlot < 0) ++s.monitorMisses;
  if (s.shared->fence && s.event) {
    const uint64_t value = ++s.shared->fenceValue;
    s.shared->context4->Signal(s.shared->fence.Get(), value);
    s.shared->fence->SetEventOnCompletion(value, s.event);
    s.lastFenceValue = value;
  }
  s.context()->Flush();
  s.pending = State::Pending{slot, monitorSlot, width, height};
  return Submit::Started;
}

std::optional<MediaGpuVideoFrame> MediaGpuVideoFrames::completed(int waitMs) {
  auto& s = *state_;
  if (!s.pending) return std::nullopt;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(waitMs);
  for (;;) {
    {
      DeviceLock lock(s.shared->manager.Get(), s.deviceHandle);
      if (lock.locked()) {
        if (auto gpu = s.pool->completed(s.context(), s.pending->slot)) {
          MediaGpuVideoFrame frame;
          frame.gpu = std::move(gpu);
          if (s.monitorPool && s.pending->monitorSlot >= 0)
            frame.monitorGpu = s.monitorPool->completed(s.context(), s.pending->monitorSlot);
          frame.width = s.pending->width; frame.height = s.pending->height;
          s.pending.reset();
          s.pruneRetired();
          return frame;
        }
      }
    }
    // Poll; never wait on the fence event here. The thread-pool wait owns that
    // (auto-reset) event, so the completion wake is never consumed by this
    // short wait and lost: a frame this wait gives up on always wakes the
    // worker when it completes.
    if (std::chrono::steady_clock::now() >= deadline) return std::nullopt;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

}  // namespace corevideo::modules

#endif
