#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_D3D11

#include "modules/BrowserFrameRingReader.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>

namespace corevideo::modules {
namespace {
using Microsoft::WRL::ComPtr;

std::wstring widen(const std::string& text) { return std::wstring(text.begin(), text.end()); }  // names are ASCII

std::string hexError(const char* what, unsigned long code) {
  char text[160];
  std::snprintf(text, sizeof(text), "%s (0x%08lX)", what, code);
  return text;
}
}  // namespace

std::unique_ptr<BrowserFrameRingReader> BrowserFrameRingReader::open(const Names& names,
                                                                     const std::shared_ptr<D3DVideoConsumer>& target,
                                                                     OpenFailure& failure) {
  failure = {};
  if (!target || !target->device) {
    failure.error = "browser frame ring: no compositor device";
    return nullptr;
  }
  ComPtr<ID3D11Device1> device1;
  if (FAILED(target->device.As(&device1))) {
    failure.error = "browser frame ring: the compositor device has no ID3D11Device1";
    return nullptr;
  }
  std::unique_ptr<BrowserFrameRingReader> reader(new BrowserFrameRingReader());
  reader->names_ = names;
  reader->target_ = target;
  reader->adapter_ = target->adapter;
  target->device->GetImmediateContext(&reader->context_);

  // The host creates the textures and the doorbell first and the control block
  // last (FrameRingWriter::create), so a compatible control block means the
  // rest exist.
  const std::wstring control =
      widen(browserring::controlName(names.corePid, names.ordinal, names.generation));
  HANDLE mapping = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, control.c_str());
  if (mapping == nullptr) {
    failure.error = hexError("browser frame ring control block not found", GetLastError());
    return nullptr;
  }
  reader->mapping_ = mapping;
  reader->control_ = static_cast<browserring::ControlBlock*>(
      MapViewOfFile(mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, browserring::kControlBlockBytes));
  if (reader->control_ == nullptr) {
    failure.error = hexError("browser frame ring control block could not be mapped", GetLastError());
    return nullptr;
  }
  if (!browserring::isCompatible(*reader->control_, names.generation, static_cast<uint32_t>(names.width),
                                 static_cast<uint32_t>(names.height))) {
    failure.error = "browser frame ring control block is not this generation or size";
    return nullptr;
  }
  const std::wstring bell = widen(browserring::doorbellName(names.corePid, names.ordinal, names.generation));
  reader->doorbell_ = OpenEventW(EVENT_MODIFY_STATE, FALSE, bell.c_str());
  if (reader->doorbell_ == nullptr) {
    failure.error = hexError("browser frame ring doorbell not found", GetLastError());
    return nullptr;
  }
  for (int k = 0; k < browserring::kRingDepth; ++k) {
    const std::wstring name = widen(browserring::textureName(names.corePid, names.ordinal, names.generation, k));
    if (k == 0) failure.firstTextureName = name;
    std::string error;
    auto texture = ImportedBgraTexture::open(device1.Get(), name, target->adapter, error);
    if (!texture) {
      failure.error = error;
      failure.textureInvalidArg = error.find("open 0x80070057") != std::string::npos;
      return nullptr;
    }
    if (texture->width != names.width || texture->height != names.height) {
      failure.error = "browser frame ring texture is not the source's size";
      return nullptr;
    }
    reader->textures_[static_cast<size_t>(k)] = std::move(texture);
  }
  // The copy targets are made here, on the supervisor thread, never on the
  // render tick. The CPU/ISO branch is made later, on the first ISO demand.
  if (!reader->ensureImages()) {
    failure.error = "browser frame ring: the copy textures could not be created on the compositor device";
    return nullptr;
  }
  return reader;
}

std::shared_ptr<D3DCaptureCpuBranch> BrowserFrameRingReader::buildCpuBranch(
    const std::shared_ptr<D3DVideoConsumer>& target, const std::string& sourceId) {
  if (!target || !target->device) return nullptr;
  try {
    auto cpu = std::make_shared<D3DCaptureCpuBranch>(target->device.Get(), sourceId);
    if (cpu->valid()) return cpu;
  } catch (...) {
  }
  return nullptr;
}

void BrowserFrameRingReader::installCpuBranch(std::shared_ptr<D3DCaptureCpuBranch> branch) {
  cpu_ = std::move(branch);
  cpuDemanded_ = false;  // the next demanded tick starts with the shown picture
}

void BrowserFrameRingReader::seedShown(const std::shared_ptr<const GpuVideoFrame>& image, int64_t frameId,
                                       int64_t capture100ns) {
  auto shown = std::dynamic_pointer_cast<const D3DVideoImage>(image);
  if (!shown || shown->width != names_.width || shown->height != names_.height) return;
  shown_ = std::move(shown);
  shownFrameId_ = frameId;
  shownCapture100ns_ = capture100ns;
  monitorRecopy_ = true;
}

BrowserFrameRingReader::~BrowserFrameRingReader() {
  // Never acquired outside sample(): nothing to release here. The CPU branch's
  // destructor stops its own workers (its own device); pending copies on the
  // compositor's context are released with their textures, which D3D keeps
  // alive until the GPU is done. Nothing here touches context_.
  cpu_.reset();
  if (control_ != nullptr) UnmapViewOfFile(control_);
  if (mapping_ != nullptr) CloseHandle(static_cast<HANDLE>(mapping_));
  if (doorbell_ != nullptr) CloseHandle(static_cast<HANDLE>(doorbell_));
}

void BrowserFrameRingReader::ring(uint64_t slot, int64_t time100ns) {
  control_->requestedTime100ns.store(time100ns, std::memory_order_relaxed);
  control_->requestedSlot.store(slot, std::memory_order_release);  // the host reads it after the doorbell
  SetEvent(static_cast<HANDLE>(doorbell_));
}

bool BrowserFrameRingReader::ensureImages() {
  if (images_[0]) return true;
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = static_cast<UINT>(names_.width);
  desc.Height = static_cast<UINT>(names_.height);
  desc.MipLevels = desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  std::array<std::shared_ptr<D3DVideoImage>, kImages> made{};
  for (auto& image : made) {
    image = std::make_shared<D3DVideoImage>();
    image->backend = GpuVideoFrame::Backend::D3D11Bgra;
    image->width = names_.width;
    image->height = names_.height;
    image->generation = names_.generation;
    D3DVideoImage::View view;
    view.consumer = target_->id;
    if (FAILED(target_->device->CreateTexture2D(&desc, nullptr, &image->producer)) ||
        FAILED(target_->device->CreateShaderResourceView(image->producer.Get(), nullptr, &view.srv))) {
      return false;
    }
    view.texture = image->producer;
    image->views.push_back(std::move(view));
  }
  images_ = std::move(made);
  return true;
}

std::shared_ptr<D3DVideoImage> BrowserFrameRingReader::freeImage() {
  // Free = nobody but this reader holds it: no VideoFrame, no admission "held"
  // entry and no read lease (whose GPU read is then complete) still owns it.
  for (auto& image : images_)
    if (image && image.use_count() == 1 && image != shown_) return image;
  return nullptr;
}

BrowserFrameRingReader::MonitorPool BrowserFrameRingReader::buildMonitorPool(
    const std::shared_ptr<D3DVideoConsumer>& target, int width, int height) {
  static std::atomic<uint64_t> generations{0};
  MonitorPool result;
  if (!target) return result;
  const auto consumers = D3DVideoConsumers::snapshot();
  result.consumers = std::any_of(consumers.begin(), consumers.end(), [&](const auto& consumer) {
    return consumer->monitor && consumer->adapter.LowPart == target->adapter.LowPart &&
           consumer->adapter.HighPart == target->adapter.HighPart;
  });
  if (!result.consumers) return result;
  auto pool = std::make_unique<D3DVideoFramePool>();
  if (pool->initialize(target->device.Get(), width, height, ++generations, true)) {
    result.pool = std::move(pool);
  } else {
    const auto& why = pool->initFailure();
    char text[160];
    std::snprintf(text, sizeof(text), "%s (0x%08lX)%s", why.step ? why.step : "unknown",
                  static_cast<unsigned long>(why.hr), pool->capacityRefused() ? ", monitor residency budget" : "");
    result.failure = text;
  }
  return result;
}

void BrowserFrameRingReader::installMonitorPool(MonitorPool pool) {
  nextMonitorPool_ = std::move(pool);
  hasNextMonitorPool_ = true;
}

void BrowserFrameRingReader::serviceMonitor() {
  if (retiredMonitorPool_ && retiredMonitorPool_->idle(context_.Get())) retiredMonitorPool_.reset();
  if (hasNextMonitorPool_ && !retiredMonitorPool_) {
    // Swap in the supervisor's pool; the shown picture must reach it even if
    // the page never paints again (a static page and a late monitor).
    retiredMonitorPool_ = std::move(monitorPool_);
    monitorPool_ = std::move(nextMonitorPool_.pool);
    nextMonitorPool_ = {};
    hasNextMonitorPool_ = false;
    monitorPending_ = -1;
    monitorRecopy_ = true;
    // The old pool's image must go, or the retired pool never idles and no
    // later pool can swap in. With no pool (no monitor renderer) there is no
    // monitor copy at all; with a new one the shown picture is re-copied.
    monitorShown_.reset();
  }
  if (monitorPool_ && monitorPending_ >= 0) {
    if (auto completed = monitorPool_->completed(context_.Get(), monitorPending_)) {
      monitorShown_ = std::move(completed);
      monitorPending_ = -1;
    }
  }
  if (monitorRecopy_ && shown_ && monitorPool_) {
    const int slot = monitorPool_->beginCopy(context_.Get(), shown_->producer.Get());
    if (slot >= 0) {  // else every slot is still read: retried next tick
      monitorPending_ = slot;  // newest wins; an older pending copy is simply not shown
      monitorRecopy_ = false;
    }
  }
}

void BrowserFrameRingReader::serviceCpu(const SampleContext& context) {
  if (!cpu_) return;
  if (context.cpuDemanded && !cpuDemanded_) cpuShownCopyPending_ = true;  // demand started: the shown picture
  cpuDemanded_ = context.cpuDemanded;
  if (!cpuDemanded_) cpuShownCopyPending_ = false;
  if (cpuShownCopyPending_ && shown_) {
    // copy() never waits: the branch converts on its own device and workers. A
    // refusal (its pool still being prepared, every slot busy) is retried next
    // tick with the newest shown picture.
    const auto before = cpu_->stats().copied;
    cpu_->copy(context_.Get(), shown_->producer.Get(), shownFrameId_, names_.generation, shownCapture100ns_);
    if (cpu_->stats().copied > before) {
      cpuShownCopyPending_ = false;
      // The branch polls the copy's completion without flushing; submit it now
      // so the ISO frame does not wait for the next flush of this context.
      // Non-blocking, and only while an ISO records this source.
      context_->Flush();
    }
  } else {
    cpu_->publishReady(context_.Get());  // retire completed copies to the converter
  }
}

std::vector<VideoFrame> BrowserFrameRingReader::takeCpuFrames() {
  return cpu_ ? cpu_->take() : std::vector<VideoFrame>{};
}

BrowserFrameRingReader::Tick BrowserFrameRingReader::sample(const SampleContext& context) {
  Tick tick;
  tick.steady = (browserring::hostFlags(*control_) & browserring::kHostSteady) != 0;
  tick.readOk = browserring::readLatest(*control_, tick.latest);
  const auto selected = tick.readOk ? browserring::selectForTick(tick.latest, context.tickSlot, lastShownRing_)
                                    : browserring::Sample{browserring::SampleKind::Late, lastShownRing_};
  tick.kind = selected.kind;
  if (selected.kind == browserring::SampleKind::Fresh) {
    auto& texture = textures_[static_cast<size_t>(selected.ringIndex)];
    auto target = freeImage();
    if (!target) {
      tick.dropped = true;  // every copy target is still read by the GPU or held by admission
    } else if (!texture->acquire()) {
      tick.abandoned = texture->lastAcquireResult() == static_cast<HRESULT>(WAIT_ABANDONED);
      tick.dropped = true;  // the host is writing it (or ended holding it)
    } else {
      context_->CopyResource(target->producer.Get(), texture->texture());
      texture->release();  // after the copy is queued: the host's next acquire waits for it on the GPU
      shown_ = target;
      lastShownRing_ = selected.ringIndex;
      shownFrameId_ = context.nextFrameId;
      shownCapture100ns_ = context.capture100ns;
      tick.copied = true;
      monitorRecopy_ = true;
      if (context.cpuDemanded) cpuShownCopyPending_ = true;
    }
  }
  serviceMonitor();
  serviceCpu(context);
  return tick;
}

}  // namespace corevideo::modules

#endif
