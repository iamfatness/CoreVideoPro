#include "cef/FrameRingWriter.h"

#include "cef/HostExit.h"

#include <d3d11_4.h>
#include <dxgi1_2.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>

using Microsoft::WRL::ComPtr;
namespace browserring = corevideo::modules::browserring;

namespace corevideo::browserhost {

namespace {

int64_t nowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

int64_t nowUs() {
  return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

std::wstring widen(const std::string& value) {
  if (value.empty()) return {};
  const int needed = MultiByteToWideChar(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), nullptr, 0);
  std::wstring out(needed > 0 ? static_cast<size_t>(needed) : 0, L'\0');
  if (needed > 0) {
    MultiByteToWideChar(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), out.data(), needed);
  }
  return out;
}

int64_t environmentInt(const wchar_t* name) {
  wchar_t buffer[32] = {};
  const DWORD n = GetEnvironmentVariableW(name, buffer, 32);
  if (n == 0 || n >= 32) return 0;
  return _wtoi64(buffer);
}

bool sameLuid(const LUID& a, const AdapterLuid& b) {
  return a.HighPart == b.high && a.LowPart == b.low;
}

}  // namespace

FrameRingWriter::FrameRingWriter(const HostOptions& options, HostExit& exit)
    : options_(options), exit_(exit), stopEvent_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {
  startMs_ = nowMs();
  lastStatsMs_ = startMs_;
  const int64_t latePaint = environmentInt(L"COREVIDEO_BROWSER_TEST_LATE_PAINT");
  if (latePaint > 0) {
    latePaintHook_ = static_cast<uint64_t>(latePaint);
    std::fprintf(stderr, "[browser-host] TEST hook armed: paint %lld lands after the core's read\n",
                 static_cast<long long>(latePaint));
  }
  const int64_t removeAfter = environmentInt(L"COREVIDEO_BROWSER_TEST_REMOVE_DEVICE_AFTER_MS");
  if (removeAfter > 0) {
    removeDeviceAtMs_ = startMs_ + removeAfter;
    std::fprintf(stderr, "[browser-host] TEST hook armed: simulated device removal after %lld ms\n",
                 static_cast<long long>(removeAfter));
  }
  const int64_t skipAfter = environmentInt(L"COREVIDEO_BROWSER_TEST_SKIP_PAINT_AFTER_MS");
  if (skipAfter > 0) {
    skipPaintAtMs_ = startMs_ + skipAfter;
    std::fprintf(stderr, "[browser-host] TEST hook armed: the first paint after %lld ms is skipped (never painted)\n",
                 static_cast<long long>(skipAfter));
  }
  const int64_t dropAfter = environmentInt(L"COREVIDEO_BROWSER_TEST_DROP_PAINTS_AFTER_MS");
  if (dropAfter > 0) {
    dropPaintsAtMs_ = startMs_ + dropAfter;
    std::fprintf(stderr, "[browser-host] TEST hook armed: every paint ignored after %lld ms\n",
                 static_cast<long long>(dropAfter));
  }
}

FrameRingWriter::~FrameRingWriter() {
  stop();
  for (HANDLE& handle : ringHandle_) {
    if (handle != nullptr) CloseHandle(handle);
    handle = nullptr;
  }
  if (control_ != nullptr) UnmapViewOfFile(control_);
  if (controlMapping_ != nullptr) CloseHandle(controlMapping_);
  if (doorbell_ != nullptr) CloseHandle(doorbell_);
  if (stopEvent_ != nullptr) CloseHandle(stopEvent_);
}

int FrameRingWriter::create(std::string& error) {
  if (const int code = createDevice(error); code != 0) return code;
  if (const int code = createRing(error); code != 0) return code;
  // The control block last: once the core can map it, the textures and the
  // doorbell it names already exist.
  if (options_.clocked) {
    if (const int code = createControl(error); code != 0) return code;
  }
  return 0;
}

int FrameRingWriter::createDevice(std::string& error) {
  ComPtr<IDXGIFactory1> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())))) {
    error = "CreateDXGIFactory1 failed";
    return kExitStartFailed;
  }
  ComPtr<IDXGIAdapter1> chosen;
  DXGI_ADAPTER_DESC1 chosenDesc{};
  ComPtr<IDXGIAdapter1> adapter;
  for (UINT i = 0; factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf()) != DXGI_ERROR_NOT_FOUND; ++i) {
    DXGI_ADAPTER_DESC1 desc{};
    adapter->GetDesc1(&desc);
    if (options_.hasAdapterLuid ? sameLuid(desc.AdapterLuid, options_.adapterLuid) : i == 0) {
      chosen = adapter;
      chosenDesc = desc;
      break;
    }
  }
  if (chosen == nullptr) {
    error = "adapter " + std::to_string(options_.adapterLuid.high) + ":" + std::to_string(options_.adapterLuid.low) +
            " (the core's render adapter) is not present";
    return kExitAdapterMismatch;
  }
  adapter_ = AdapterLuid{chosenDesc.AdapterLuid.HighPart, chosenDesc.AdapterLuid.LowPart};
  adapterName_ = chosenDesc.Description;
  if ((chosenDesc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) {
    // Chromium ignores a software adapter and paints in software (spike): a
    // CPU path, which the spec forbids.
    error = "the render adapter is a software adapter; Chromium would paint on the CPU";
    return kExitAdapterMismatch;
  }
  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
  const HRESULT hr = D3D11CreateDevice(chosen.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                       D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 2, D3D11_SDK_VERSION,
                                       device_.GetAddressOf(), nullptr, context_.GetAddressOf());
  if (FAILED(hr) || FAILED(device_.As(&device1_))) {
    char text[96];
    std::snprintf(text, sizeof(text), "D3D11CreateDevice on the render adapter failed (0x%08lx)",
                  static_cast<unsigned long>(hr));
    error = text;
    return kExitStartFailed;
  }
  // The main thread dumps on the same immediate context as the UI thread's
  // copies: without the runtime lock that is a race.
  ComPtr<ID3D11Multithread> multithread;
  if (FAILED(context_.As(&multithread))) {
    error = "ID3D11Multithread is not available on the device; the host cannot share its context safely";
    return kExitStartFailed;
  }
  multithread->SetMultithreadProtected(TRUE);
  if (!multithread->GetMultithreadProtected()) {
    error = "SetMultithreadProtected(TRUE) did not take effect; the host cannot share its context safely";
    return kExitStartFailed;
  }
  std::fprintf(stderr, "[browser-host] D3D11 device on adapter %ls (luid %ld:%lu)\n", adapterName_.c_str(),
               static_cast<long>(adapter_.high), static_cast<unsigned long>(adapter_.low));
  return 0;
}

int FrameRingWriter::createRing(std::string& error) {
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = static_cast<UINT>(options_.width);
  desc.Height = static_cast<UINT>(options_.height);
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
  desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
  for (int k = 0; k < browserring::kRingDepth; ++k) {
    HRESULT hr = device_->CreateTexture2D(&desc, nullptr, ring_[k].GetAddressOf());
    if (SUCCEEDED(hr)) hr = ring_[k].As(&mutex_[k]);
    if (SUCCEEDED(hr) && options_.clocked) {
      ComPtr<IDXGIResource1> resource;
      hr = ring_[k].As(&resource);
      if (SUCCEEDED(hr)) {
        const std::wstring name =
            widen(browserring::textureName(options_.corePid, options_.ordinal, options_.generation, k));
        hr = resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                                          name.c_str(), &ringHandle_[k]);
      }
    }
    if (FAILED(hr)) {
      char text[128];
      std::snprintf(text, sizeof(text), "ring texture %d could not be created or exported (0x%08lx)", k,
                    static_cast<unsigned long>(hr));
      error = text;
      return kExitFrameOutputFailed;
    }
  }
  return 0;
}

int FrameRingWriter::createControl(std::string& error) {
  const std::wstring bell = widen(browserring::doorbellName(options_.corePid, options_.ordinal, options_.generation));
  doorbell_ = CreateEventW(nullptr, FALSE, FALSE, bell.c_str());
  if (doorbell_ == nullptr || GetLastError() == ERROR_ALREADY_EXISTS) {
    error = "begin-frame doorbell could not be created or already exists (err=" + std::to_string(GetLastError()) + ")";
    return kExitFrameOutputFailed;
  }
  const std::wstring ctl = widen(browserring::controlName(options_.corePid, options_.ordinal, options_.generation));
  controlMapping_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                       static_cast<DWORD>(browserring::kControlBlockBytes), ctl.c_str());
  if (controlMapping_ == nullptr || GetLastError() == ERROR_ALREADY_EXISTS) {
    error = "frame ring control block could not be created or already exists (err=" + std::to_string(GetLastError()) +
            ")";
    return kExitFrameOutputFailed;
  }
  control_ = static_cast<browserring::ControlBlock*>(
      MapViewOfFile(controlMapping_, FILE_MAP_ALL_ACCESS, 0, 0, browserring::kControlBlockBytes));
  if (control_ == nullptr) {
    error = "frame ring control block could not be mapped (err=" + std::to_string(GetLastError()) + ")";
    return kExitFrameOutputFailed;
  }
  browserring::initialize(*control_, static_cast<uint32_t>(options_.width), static_cast<uint32_t>(options_.height),
                          options_.generation);
  std::fprintf(stderr, "[browser-host] frame ring %s (3 textures, doorbell)\n",
               browserring::controlName(options_.corePid, options_.ordinal, options_.generation).c_str());
  return 0;
}

void FrameRingWriter::startClock(PostToUi post, PostDelayedToUi postDelayed, std::function<bool()> sendBeginFrame,
                                 std::function<void()> invalidate) {
  post_ = std::move(post);
  postDelayed_ = std::move(postDelayed);
  sendBeginFrame_ = std::move(sendBeginFrame);
  invalidate_ = std::move(invalidate);
  const int fps = frameClockFps(options_);
  if (fps > 0) {
    std::fprintf(stderr, "[browser-host] frame clock: host timer at %d fps (self-test)\n", fps);
    clock_ = std::thread([this, fps] { freeRunLoop(fps); });
  } else {
    std::fprintf(stderr, "[browser-host] frame clock: the core's doorbell\n");
    clock_ = std::thread([this] { doorbellLoop(); });
  }
}

void FrameRingWriter::stop() {
  // Once only: the destructor calls stop() again after CefShutdown, and nothing
  // may call into CEF by then.
  if (stopped_) return;
  stopped_ = true;
  if (stopEvent_ != nullptr) SetEvent(stopEvent_);
  if (clock_.joinable()) clock_.join();
  // UI-thread tasks already queued check exit_.requested() and do nothing; the
  // callbacks themselves hold the browser client, so let it go now. post_ is
  // dropped too (the clock thread, its only other user, is joined above).
  PostToUi post = std::move(post_);
  post_ = nullptr;
  postDelayed_ = nullptr;
  if (post) {
    post([this] {
      sendBeginFrame_ = nullptr;
      invalidate_ = nullptr;
    });
  }
}

void FrameRingWriter::doorbellLoop() {
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
  const HANDLE waits[2] = {stopEvent_, doorbell_};
  uint64_t lastPosted = 0;
  for (;;) {
    const DWORD r = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
    if (r != WAIT_OBJECT_0 + 1) return;
    // The core writes requestedSlot before it signals; coalesced doorbells
    // collapse to the newest slot.
    const uint64_t slot = control_->requestedSlot.load(std::memory_order_acquire);
    if (slot == 0 || slot == lastPosted) continue;
    lastPosted = slot;
    postBeginFrame(slot);
  }
}

void FrameRingWriter::freeRunLoop(int fps) {
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
  HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  LARGE_INTEGER frequency{};
  QueryPerformanceFrequency(&frequency);
  LARGE_INTEGER start{};
  QueryPerformanceCounter(&start);
  for (uint64_t slot = 1;; ++slot) {
    // Anchored to start + slot / fps, never to the previous wake (no drift).
    const int64_t target = start.QuadPart + static_cast<int64_t>(slot) * frequency.QuadPart / fps;
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    if (target > now.QuadPart && timer != nullptr) {
      LARGE_INTEGER due{};
      due.QuadPart = -((target - now.QuadPart) * 10'000'000LL / frequency.QuadPart);
      if (due.QuadPart < 0) SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
      const HANDLE waits[2] = {stopEvent_, timer};
      if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) == WAIT_OBJECT_0) break;
    } else if (WaitForSingleObject(stopEvent_, 0) == WAIT_OBJECT_0) {
      break;
    }
    postBeginFrame(slot);
  }
  if (timer != nullptr) CloseHandle(timer);
}

void FrameRingWriter::postBeginFrame(uint64_t slot) {
  post_([this, slot] { beginFrame(slot); });
}

void FrameRingWriter::beginFrame(uint64_t slot) {
  if (exit_.requested()) return;
  const int64_t now = nowMs();
  // #1607: is CEF still painting? Judged before the begin frame is sent, so a
  // probe's Invalidate rides this begin frame. Unarmed until the first paint.
  if (gpuRelaunched_.exchange(false, std::memory_order_acq_rel)) liveness_.onGpuRelaunch();
  const PaintLiveness::Action action = liveness_.onBeginFrame(now);
  syncLivenessCounters();
  if (action == PaintLiveness::Action::Dead) {
    char reason[224];
    std::snprintf(reason, sizeof(reason),
                  "CEF stopped painting: no paint %lld ms after asking it to repaint (Invalidate); Chromium GPU "
                  "process launches=%d",
                  static_cast<long long>(PaintLiveness::kDeadAfterFirstProbeMs),
                  gpuLaunches_.load(std::memory_order_relaxed));
    exit_.request(kExitGpuLost, reason);
    return;
  }
  if (action == PaintLiveness::Action::Probe && invalidate_) invalidate_();
  // Set before sending: the paint for this begin frame arrives later, on this
  // thread, and is attributed to currentSlot_.
  const uint64_t previous = currentSlot_;
  const bool previousAnswered = currentAnswered_;
  currentSlot_ = slot;
  currentAnswered_ = false;
  currentByDeadline_ = false;
  if (!sendBeginFrame_ || !sendBeginFrame_()) {
    currentSlot_ = previous;
    currentAnswered_ = previousAnswered;
    return;  // no browser yet
  }
  currentBeginUs_ = nowUs();
  // The previous begin frame got no outcome at all: the next one arrived
  // before its paint and before its deadline ran (a UI thread stall). The core
  // reads that slot as Late; count it so the stall is visible.
  if (!previousAnswered && previous != 0 && lastPublished_ >= 0) {
    unanswered_.fetch_add(1, std::memory_order_relaxed);
    lastLateMs_.store(now, std::memory_order_relaxed);
    classify(browserring::PageTick::NoAnswer, previous);
  }
  if (needRepaint_ && invalidate_) invalidate_();
  beginFrames_.fetch_add(1, std::memory_order_relaxed);
  lastSlot_.store(slot, std::memory_order_relaxed);
  postDelayed_([this, slot] { deadline(slot); }, kPaintDeadlineMs);
}

void FrameRingWriter::deadline(uint64_t slot) {
  if (slot != currentSlot_ || currentAnswered_) return;
  currentAnswered_ = true;
  currentByDeadline_ = true;
  if (lastPublished_ < 0) return;  // nothing painted yet: still starting, the core reads Late
  if (needRepaint_) {
    // The shown frame is stale (a paint was lost): Late, never "no change".
    publish({slot, browserring::Outcome::None, 0});
    classify(browserring::PageTick::NoAnswer, slot);
    return;
  }
  if (liveness_.stale(nowMs())) {
    // #1607: CEF has not answered a repaint request for 500 ms, so the page may
    // have moved on without us. Late, never "no change", until it paints.
    publish({slot, browserring::Outcome::None, 0});
    staleSlots_.fetch_add(1, std::memory_order_relaxed);
    classify(browserring::PageTick::NoAnswer, slot);
    return;
  }
  if (repeatLatest_) {
    // The last paint landed after a deadline, so the core may have read
    // NoChange for its slot and never shown it. Painted with the same ring
    // index is safe (the host never overwrites the slot it last published).
    repeatLatest_ = false;
    publish({slot, browserring::Outcome::Painted, static_cast<uint32_t>(lastPublished_)});
    repeats_.fetch_add(1, std::memory_order_relaxed);
    classify(browserring::PageTick::Painted, slot);
    return;
  }
  publish({slot, browserring::Outcome::NoChange, static_cast<uint32_t>(lastPublished_)});
  noChange_.fetch_add(1, std::memory_order_relaxed);
  classify(browserring::PageTick::NoChange, slot);
}

void FrameRingWriter::lostPaint(uint64_t slot) {
  dropped_.fetch_add(1, std::memory_order_relaxed);
  if (!currentAnswered_) {
    publish({slot, browserring::Outcome::None, 0});
    classify(browserring::PageTick::NoAnswer, slot);
  }
  currentAnswered_ = true;
  // A loss that never heals (a permanent size or format mismatch) must not
  // repaint the page 60 times a second forever: end loudly instead.
  if (++consecutiveDrops_ >= kMaxConsecutiveDrops) {
    needRepaint_ = false;
    exit_.request(kExitFrameOutputFailed, "120 paints in a row could not be placed in the frame ring");
    return;
  }
  needRepaint_ = true;
  // Ask for the whole view again; beginFrame repeats this until a paint lands.
  if (invalidate_) invalidate_();
}

void FrameRingWriter::publish(const browserring::Entry& entry) {
  if (control_ != nullptr) browserring::publish(*control_, entry);
}

void FrameRingWriter::onAcceleratedPaint(HANDLE sharedTexture) {
  if (exit_.requested()) return;
  const int64_t now = nowMs();
  if (dropPaintsAtMs_ > 0 && now >= dropPaintsAtMs_) {
    if (!dropPaintsLogged_) {
      dropPaintsLogged_ = true;
      std::fprintf(stderr, "[browser-host] TEST hook: ignoring every paint from now on\n");
    }
    return;
  }
  if (skipPaintAtMs_ > 0 && !skipPaintDone_ && now >= skipPaintAtMs_ && lastPublished_ >= 0 && !currentAnswered_) {
    // Test hook (#1609): as if Chromium never painted this frame. The deadline
    // answers the slot NoChange; the page keeps animating on the next one.
    skipPaintDone_ = true;
    std::fprintf(stderr, "[browser-host] TEST hook: paint for slot %llu skipped (never painted)\n",
                 static_cast<unsigned long long>(currentSlot_));
    return;
  }
  // Any paint, placed or lost, proves CEF still paints (#1607).
  const bool answersProbe = liveness_.probing();
  liveness_.onPaint(now);
  syncLivenessCounters();
  const uint64_t slot = currentSlot_;
  // This paint answers its begin frame (no outcome published for it yet), so the
  // slot's one classify() call happens below. A late paint's slot was already
  // classified by its deadline, a second paint's by the first.
  const bool answersBeginFrame = !currentAnswered_;
  auto drop = [&] { lostPaint(slot); };

  ComPtr<ID3D11Texture2D> source;
  const HRESULT openHr = device1_->OpenSharedResource1(sharedTexture, IID_PPV_ARGS(source.GetAddressOf()));
  if (FAILED(openHr)) {
    if (deviceRemoved()) {
      onDeviceRemoved();
      return;
    }
    // A texture made on another adapter fails with E_INVALIDARG (spike). Prove
    // it by opening it on the other adapters before calling it a mismatch: on
    // the first failure of a run and every 30th after (a device per adapter is
    // too slow for every paint), and always before giving up below, so a real
    // mismatch ends as the permanent exit 7, never exit 1.
    const bool diagnose = consecutiveOpenFailures_ % 30 == 0 || consecutiveOpenFailures_ + 1 >= 120;
    if (openHr == E_INVALIDARG && diagnose) {
      if (opensOnAnotherAdapter(sharedTexture)) {
        exit_.request(kExitAdapterMismatch,
                      "CEF painted on another adapter than the core's (--use-adapter-luid was not honoured)");
        return;
      }
    }
    if (consecutiveOpenFailures_++ % 300 == 0) {
      std::fprintf(stderr, "[browser-host] WARNING OpenSharedResource1 on CEF's paint texture failed (0x%08lx)\n",
                   static_cast<unsigned long>(openHr));
    }
    drop();
    if (consecutiveOpenFailures_ >= 120) {
      exit_.request(kExitStartFailed, "CEF's paint textures cannot be opened (120 paints in a row)");
    }
    return;
  }
  consecutiveOpenFailures_ = 0;

  D3D11_TEXTURE2D_DESC desc{};
  source->GetDesc(&desc);
  if (desc.Width != static_cast<UINT>(options_.width) || desc.Height != static_cast<UINT>(options_.height) ||
      desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) {
    static bool logged = false;
    if (!logged) {
      logged = true;
      std::fprintf(stderr, "[browser-host] WARNING CEF painted %ux%u format %d, expected %dx%d BGRA; frame dropped\n",
                   desc.Width, desc.Height, static_cast<int>(desc.Format), options_.width, options_.height);
    }
    drop();
    return;
  }

  // Never the slot last published (the core may be sampling it).
  const int first = (lastPublished_ + 1) % browserring::kRingDepth;
  const int second = (lastPublished_ + 2 + browserring::kRingDepth) % browserring::kRingDepth;
  const int candidates[2] = {first, lastPublished_ < 0 ? 1 : second};
  int chosen = -1;
  // WAIT_ABANDONED means the reader ended while holding the key: the ring is
  // no longer trustworthy. Exit 4 so the core (if it is still there) respawns
  // a fresh ring under a new generation.
  auto failed = [&](HRESULT hr, int k) {
    if (hr == DXGI_ERROR_DEVICE_REMOVED) {
      onDeviceRemoved();
      return true;
    }
    if (hr == static_cast<HRESULT>(WAIT_ABANDONED)) {
      char text[128];
      std::snprintf(text, sizeof(text), "ring texture %d keyed mutex abandoned (its reader ended holding it)", k);
      exit_.request(kExitFrameOutputFailed, text);
      return true;
    }
    return false;
  };
  for (const int k : candidates) {
    const HRESULT hr = mutex_[k]->AcquireSync(browserring::kKeyedMutexKey, 0);
    if (hr == S_OK) {
      chosen = k;
      break;
    }
    if (failed(hr, k)) return;
  }
  if (chosen < 0) {
    const HRESULT hr = mutex_[first]->AcquireSync(browserring::kKeyedMutexKey, kAcquireTimeoutMs);
    if (hr == S_OK) {
      chosen = first;
    } else if (failed(hr, first)) {
      return;
    }
  }
  if (chosen < 0) {
    drop();  // the core holds both free slots: this paint is lost, counted Late
    return;
  }

  context_->CopyResource(ring_[chosen].Get(), source.Get());
  mutex_[chosen]->ReleaseSync(browserring::kKeyedMutexKey);

  const uint64_t paintNumber = paints_.load(std::memory_order_relaxed) + 1;
  const bool hookedLate = latePaintHook_ != 0 && paintNumber == latePaintHook_;
  if (hookedLate) {
    // Test hook: as if this paint landed after the deadline AND after the core
    // read the slot: the slot answers NoChange and this Painted is never read.
    std::fprintf(stderr, "[browser-host] TEST hook: paint %llu (ring %d) treated as landing after the core's read\n",
                 static_cast<unsigned long long>(paintNumber), chosen);
    if (lastPublished_ >= 0) {
      publish({slot, browserring::Outcome::NoChange, static_cast<uint32_t>(lastPublished_)});
      if (answersBeginFrame) classify(browserring::PageTick::NoChange, slot);
    }
  } else {
    publish({slot, browserring::Outcome::Painted, static_cast<uint32_t>(chosen)});
    if (answersBeginFrame) classify(browserring::PageTick::Painted, slot);
  }
  const bool late = currentByDeadline_ || hookedLate;
  // A paint answering the host's own repaint request on a page that had stopped
  // is not a missed deadline (the page did not change); it still republishes.
  if (late && !answersProbe) {
    latePaints_.fetch_add(1, std::memory_order_relaxed);
    markLate(now);
  }
  // In time = the core reads it for this slot; late = republish on the next
  // unpainted slot (deadline()).
  repeatLatest_ = late;
  needRepaint_ = false;
  consecutiveDrops_ = 0;
  lastPublished_ = chosen;
  currentAnswered_ = true;
  newestRing_.store(chosen, std::memory_order_release);
  paints_.fetch_add(1, std::memory_order_relaxed);
  if (deviceRemoved()) onDeviceRemoved();
}

void FrameRingWriter::onSoftwarePaint() {
  // Chromium paints in software when its GPU process cannot use the adapter it
  // was told to (a WARP LUID) or gave up on the GPU: a CPU path (spec §8.1).
  exit_.request(kExitAdapterMismatch, "Chromium painted in software (OnPaint), not on the core's adapter");
}

void FrameRingWriter::onBrowserCreated() { browserCreatedMs_.store(nowMs(), std::memory_order_release); }

void FrameRingWriter::onChildProcessLaunch(const std::string& type) {
  const int64_t now = nowMs();
  const int64_t created = browserCreatedMs_.load(std::memory_order_acquire);
  int gpu = 0;
  if (type == "gpu-process") {
    gpu = gpuLaunches_.fetch_add(1, std::memory_order_acq_rel) + 1;
    if (gpu >= 2) gpuRelaunched_.store(true, std::memory_order_release);
  }
  char since[64] = "before browser creation";
  if (created > 0) {
    std::snprintf(since, sizeof(since), "+%lld ms after browser creation", static_cast<long long>(now - created));
  }
  std::fprintf(stderr, "[browser-host] child process launch %s at +%lld ms (%s)%s\n",
               type.empty() ? "(no type)" : type.c_str(), static_cast<long long>(now - startMs_), since,
               gpu >= 2 ? ": GPU process RELAUNCHED (the previous one ended); probing paint liveness" : "");
}

void FrameRingWriter::syncLivenessCounters() {
  probes_.store(liveness_.probes(), std::memory_order_relaxed);
  probeTimeouts_.store(liveness_.probeTimeouts(), std::memory_order_relaxed);
  probesAnswered_.store(liveness_.answered(), std::memory_order_relaxed);
  slowestProbeMs_.store(liveness_.slowestAnswerMs(), std::memory_order_relaxed);
  livenessStalls_.store(liveness_.stalls(), std::memory_order_relaxed);
}

void FrameRingWriter::markLate(int64_t now) {
  lastLateMs_.store(now, std::memory_order_relaxed);
  // #1608: where the start-up stall sits. The first 20 late paints and every
  // 100th after, with the begin -> paint delay and the time since creation.
  const uint64_t n = ++lateLogged_;
  if (n <= 20 || n % 100 == 0) {
    const int64_t created = browserCreatedMs_.load(std::memory_order_acquire);
    std::fprintf(stderr,
                 "[browser-host] late paint #%llu: %.1f ms after its begin frame (deadline %d ms), slot %llu, "
                 "+%lld ms after browser creation%s\n",
                 static_cast<unsigned long long>(n), static_cast<double>(nowUs() - currentBeginUs_) / 1000.0,
                 kPaintDeadlineMs, static_cast<unsigned long long>(currentSlot_),
                 static_cast<long long>(created > 0 ? now - created : -1),
                 steady_.load(std::memory_order_relaxed) ? " (steady)" : "");
  }
}

void FrameRingWriter::classify(browserring::PageTick tick, uint64_t slot) {
  const bool wasInGap = missedFrames_.inGap();
  const browserring::MissedFramesVerdict verdict = missedFrames_.onTick(tick);
  if (wasInGap && !missedFrames_.inGap() && verdict.missed == 0 && verdict.held > 0) {
    // The gap ran past MissedFrames::kMaxGapTicks: the animation ended, its
    // NoChange slots were holds (no false late).
    if (++animationEndsLogged_ <= 20) {
      std::fprintf(stderr, "[browser-host] animation ended: %lld NoChange slot(s) up to slot %llu counted held\n",
                   static_cast<long long>(verdict.held), static_cast<unsigned long long>(slot));
    }
  }
  if (verdict.missed <= 0) return;
  missed_.fetch_add(static_cast<uint64_t>(verdict.missed), std::memory_order_relaxed);
  // A missed frame is a late frame: it holds back the steady flag like a late
  // paint (#1608), so a start-up stall never counts after steady.
  const int64_t now = nowMs();
  lastLateMs_.store(now, std::memory_order_relaxed);
  const uint64_t n = ++missedLogged_;
  if (n <= 20 || n % 100 == 0) {
    const int64_t created = browserCreatedMs_.load(std::memory_order_acquire);
    std::fprintf(stderr,
                 "[browser-host] missed frame #%llu: %lld NoChange slot(s) before slot %llu on an animating page "
                 "(it painted again), +%lld ms after browser creation%s\n",
                 static_cast<unsigned long long>(n), static_cast<long long>(verdict.missed),
                 static_cast<unsigned long long>(slot), static_cast<long long>(created > 0 ? now - created : -1),
                 steady_.load(std::memory_order_relaxed) ? " (steady)" : "");
  }
}

bool FrameRingWriter::opensOnAnotherAdapter(HANDLE sharedTexture) {
  ComPtr<IDXGIFactory1> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())))) return false;
  ComPtr<IDXGIAdapter1> adapter;
  for (UINT i = 0; factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf()) != DXGI_ERROR_NOT_FOUND; ++i) {
    DXGI_ADAPTER_DESC1 desc{};
    adapter->GetDesc1(&desc);
    if (sameLuid(desc.AdapterLuid, adapter_)) continue;
    ComPtr<ID3D11Device> device;
    if (FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                 nullptr, 0, D3D11_SDK_VERSION, device.GetAddressOf(), nullptr, nullptr))) {
      continue;
    }
    ComPtr<ID3D11Device1> device1;
    ComPtr<ID3D11Texture2D> texture;
    if (SUCCEEDED(device.As(&device1)) &&
        SUCCEEDED(device1->OpenSharedResource1(sharedTexture, IID_PPV_ARGS(texture.GetAddressOf())))) {
      std::fprintf(stderr, "[browser-host] FATAL CEF's paint texture belongs to adapter %ls (luid %ld:%lu)\n",
                   desc.Description, static_cast<long>(desc.AdapterLuid.HighPart),
                   static_cast<unsigned long>(desc.AdapterLuid.LowPart));
      return true;
    }
  }
  return false;
}

bool FrameRingWriter::deviceRemoved() {
  return simulateRemoved_.load(std::memory_order_acquire) || device_->GetDeviceRemovedReason() != S_OK;
}

void FrameRingWriter::onDeviceRemoved() {
  if (removedHandled_.exchange(true)) return;
  const HRESULT reason = simulateRemoved_.load() ? DXGI_ERROR_DEVICE_REMOVED : device_->GetDeviceRemovedReason();
  // Plan Task 4: the respawned host builds its ring under generation + 1 (the
  // core bumps the generation on every spawn), so the core never reopens this
  // ring.
  std::fprintf(stderr, "browser-host: device removed, new generation %llu\n",
               static_cast<unsigned long long>(options_.generation + 1));
  char text[96];
  std::snprintf(text, sizeof(text), "D3D11 device removed (reason 0x%08lx%s)", static_cast<unsigned long>(reason),
                simulateRemoved_.load() ? ", simulated by the test hook" : "");
  exit_.request(kExitDeviceRemoved, text);
}

void FrameRingWriter::tick() {
  const int64_t now = nowMs();
  if (removeDeviceAtMs_ > 0 && now >= removeDeviceAtMs_ && !simulateRemoved_.load()) {
    std::fprintf(stderr, "[browser-host] TEST hook: simulating device removal now\n");
    simulateRemoved_.store(true, std::memory_order_release);
  }
  if (device_ != nullptr && deviceRemoved()) onDeviceRemoved();

  const int64_t created = browserCreatedMs_.load(std::memory_order_acquire);
  const uint64_t paints = paints_.load(std::memory_order_relaxed);
  if (!steady_.load() && created > 0 && now - created >= kSettleMs && paints > 0) {
    // #1608: past the start-up stall, and quiet: no late paint and no
    // unanswered begin frame for kSteadyQuietMs (or the cap has passed).
    const int64_t lastLate = lastLateMs_.load(std::memory_order_relaxed);
    const bool quiet = lastLate == 0 || now - lastLate >= kSteadyQuietMs;
    const bool capped = now - created >= kSteadyCapMs;
    if (quiet || capped) {
      const uint64_t late = latePaints_.load(std::memory_order_relaxed);
      const uint64_t unanswered = unanswered_.load(std::memory_order_relaxed);
      latePaintsAtSteady_.store(late, std::memory_order_relaxed);
      unansweredAtSteady_.store(unanswered, std::memory_order_relaxed);
      missedAtSteady_.store(missed_.load(std::memory_order_relaxed), std::memory_order_relaxed);
      steady_.store(true);
      if (control_ != nullptr) browserring::setHostFlags(*control_, browserring::kHostSteady);
      std::fprintf(stderr,
                   "[browser-host] steady (%lld ms after browser creation, paints=%llu latePaints=%llu "
                   "unanswered=%llu)%s\n",
                   static_cast<long long>(now - created), static_cast<unsigned long long>(paints),
                   static_cast<unsigned long long>(late), static_cast<unsigned long long>(unanswered),
                   quiet ? "" : " WITHOUT a quiet window: late paints are still arriving");
    }
  }

  if (now - lastStatsMs_ >= 5000) {
    const uint64_t begins = beginFrames_.load(std::memory_order_relaxed);
    const double seconds = static_cast<double>(now - lastStatsMs_) / 1000.0;
    std::fprintf(stderr,
                 "[browser-host] paint fps=%.1f begin fps=%.1f (begins=%llu paints=%llu nochange=%llu dropped=%llu "
                 "latePaints=%llu repeats=%llu unanswered=%llu missed=%llu probes=%llu probeTimeouts=%llu stale=%llu "
                 "stalls=%llu slot=%llu)\n",
                 static_cast<double>(paints - lastStatsPaints_) / seconds,
                 static_cast<double>(begins - lastStatsBegins_) / seconds, static_cast<unsigned long long>(begins),
                 static_cast<unsigned long long>(paints),
                 static_cast<unsigned long long>(noChange_.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(dropped_.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(latePaints_.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(repeats_.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(unanswered_.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(missed_.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(probes_.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(probeTimeouts_.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(staleSlots_.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(livenessStalls_.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(lastSlot_.load(std::memory_order_relaxed)));
    lastStatsMs_ = now;
    lastStatsPaints_ = paints;
    lastStatsBegins_ = begins;
  }
}

void FrameRingWriter::logFinalCounters() {
  std::fprintf(stderr,
               "[browser-host] final counters begins=%llu paints=%llu nochange=%llu dropped=%llu latePaints=%llu "
               "latePaintsAtSteady=%llu unanswered=%llu unansweredAtSteady=%llu missed=%llu missedAtSteady=%llu "
               "repeats=%llu probes=%llu "
               "probesAnswered=%llu probeTimeouts=%llu slowestProbeMs=%lld stale=%llu stalls=%llu gpuLaunches=%d "
               "steady=%d\n",
               static_cast<unsigned long long>(beginFrames_.load()), static_cast<unsigned long long>(paints_.load()),
               static_cast<unsigned long long>(noChange_.load()), static_cast<unsigned long long>(dropped_.load()),
               static_cast<unsigned long long>(latePaints_.load()),
               static_cast<unsigned long long>(latePaintsAtSteady_.load()),
               static_cast<unsigned long long>(unanswered_.load()),
               static_cast<unsigned long long>(unansweredAtSteady_.load()),
               static_cast<unsigned long long>(missed_.load()), static_cast<unsigned long long>(missedAtSteady_.load()),
               static_cast<unsigned long long>(repeats_.load()), static_cast<unsigned long long>(probes_.load()),
               static_cast<unsigned long long>(probesAnswered_.load()),
               static_cast<unsigned long long>(probeTimeouts_.load()), static_cast<long long>(slowestProbeMs_.load()),
               static_cast<unsigned long long>(staleSlots_.load()),
               static_cast<unsigned long long>(livenessStalls_.load()), gpuLaunches_.load(), steady_.load() ? 1 : 0);
  std::fflush(stderr);
}

bool FrameRingWriter::readBack(int ringIndex, std::vector<uint8_t>& bgra) {
  D3D11_TEXTURE2D_DESC desc{};
  ring_[ringIndex]->GetDesc(&desc);
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = 0;
  desc.MiscFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtr<ID3D11Texture2D> staging;
  if (FAILED(device_->CreateTexture2D(&desc, nullptr, staging.GetAddressOf()))) return false;
  // Main thread, self-test only: a bounded wait is fine here (never on the paint path).
  const HRESULT acquired = mutex_[ringIndex]->AcquireSync(browserring::kKeyedMutexKey, 200);
  if (acquired != S_OK) return false;
  context_->CopyResource(staging.Get(), ring_[ringIndex].Get());
  mutex_[ringIndex]->ReleaseSync(browserring::kKeyedMutexKey);
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (FAILED(context_->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
  const std::size_t row = static_cast<std::size_t>(desc.Width) * 4;
  bgra.resize(row * desc.Height);
  for (UINT y = 0; y < desc.Height; ++y) {
    std::memcpy(bgra.data() + y * row, static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch, row);
  }
  context_->Unmap(staging.Get(), 0);
  return true;
}

void FrameRingWriter::dump(const std::string& bmpPath) {
  const int k = newestRing_.load(std::memory_order_acquire);
  std::vector<uint8_t> bgra;
  if (k < 0 || !readBack(k, bgra)) {
    std::fprintf(stderr, "[browser-host] DUMP no frame painted yet\n");
    return;
  }
  const int width = options_.width;
  const int height = options_.height;
  uint64_t sum[4] = {0, 0, 0, 0};
  uint64_t nonzero = 0;
  const std::size_t pixels = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  for (std::size_t i = 0; i < pixels; ++i) {
    const uint8_t* p = bgra.data() + i * 4;
    for (int c = 0; c < 4; ++c) sum[c] += p[c];
    if (p[0] != 0 || p[1] != 0 || p[2] != 0) ++nonzero;
  }
  std::fprintf(stderr, "[browser-host] DUMP %dx%d nonzeroPixels=%llu/%llu meanBGRA=%.1f,%.1f,%.1f,%.1f\n", width,
               height, static_cast<unsigned long long>(nonzero), static_cast<unsigned long long>(pixels),
               sum[0] / double(pixels), sum[1] / double(pixels), sum[2] / double(pixels), sum[3] / double(pixels));
  for (const int x : {width / 4, width / 2, 3 * width / 4}) {
    const uint8_t* p = bgra.data() + (static_cast<std::size_t>(height / 2) * width + x) * 4;
    std::fprintf(stderr, "[browser-host] DUMP sample (%d,%d) BGRA=%u,%u,%u,%u\n", x, height / 2, p[0], p[1], p[2],
                 p[3]);
  }
  std::fprintf(stderr,
               "[browser-host] DUMP begins=%llu paints=%llu nochange=%llu dropped=%llu repeats=%llu unanswered=%llu "
               "missed=%llu latePaints=%llu latePaintsAtSteady=%llu probes=%llu probesAnswered=%llu probeTimeouts=%llu "
               "slowestProbeMs=%lld stale=%llu stalls=%llu slot=%llu ring=%d\n",
               static_cast<unsigned long long>(beginFrames_.load()), static_cast<unsigned long long>(paints_.load()),
               static_cast<unsigned long long>(noChange_.load()), static_cast<unsigned long long>(dropped_.load()),
               static_cast<unsigned long long>(repeats_.load()), static_cast<unsigned long long>(unanswered_.load()),
               static_cast<unsigned long long>(missed_.load()), static_cast<unsigned long long>(latePaints_.load()),
               static_cast<unsigned long long>(latePaintsAtSteady_.load()),
               static_cast<unsigned long long>(probes_.load()), static_cast<unsigned long long>(probesAnswered_.load()),
               static_cast<unsigned long long>(probeTimeouts_.load()), static_cast<long long>(slowestProbeMs_.load()),
               static_cast<unsigned long long>(staleSlots_.load()),
               static_cast<unsigned long long>(livenessStalls_.load()), static_cast<unsigned long long>(lastSlot_.load()),
               k);
  if (bmpPath.empty()) return;
  BITMAPFILEHEADER fileHeader{};
  BITMAPINFOHEADER infoHeader{};
  const DWORD imageBytes = static_cast<DWORD>(bgra.size());
  fileHeader.bfType = 0x4D42;
  fileHeader.bfOffBits = sizeof(fileHeader) + sizeof(infoHeader);
  fileHeader.bfSize = fileHeader.bfOffBits + imageBytes;
  infoHeader.biSize = sizeof(infoHeader);
  infoHeader.biWidth = width;
  infoHeader.biHeight = -height;  // top-down
  infoHeader.biPlanes = 1;
  infoHeader.biBitCount = 32;
  infoHeader.biCompression = BI_RGB;
  infoHeader.biSizeImage = imageBytes;
  std::ofstream out(widen(bmpPath).c_str(), std::ios::binary);
  out.write(reinterpret_cast<const char*>(&fileHeader), sizeof(fileHeader));
  out.write(reinterpret_cast<const char*>(&infoHeader), sizeof(infoHeader));
  out.write(reinterpret_cast<const char*>(bgra.data()), static_cast<std::streamsize>(bgra.size()));
  std::fprintf(stderr, "[browser-host] DUMP wrote %s\n", bmpPath.c_str());
}

}  // namespace corevideo::browserhost
