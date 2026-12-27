#include "modules/EncoderCapacityProbe.h"

#include "modules/AsyncMftLifecycle.h"

#include "core/BoundedAsyncLog.h"

#include <algorithm>
#include <future>
#include <chrono>
#include <cstdlib>
#include <sstream>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32) && COREVIDEO_WITH_MF_ENCODER && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS
#define COREVIDEO_HAS_MF_ENCODER_PROBE 1
#else
#define COREVIDEO_HAS_MF_ENCODER_PROBE 0
#endif

#if COREVIDEO_HAS_MF_ENCODER_PROBE
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <dxgi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <objbase.h>
#include <wrl/client.h>
#endif

namespace corevideo::modules {

namespace {

// How many concurrent hardware sessions the probe will try to create before it
// stops asking. Cover the complete supported recording inventory (Program plus
// eight ISOs), without creating dozens of sessions to find an exact ceiling.
// Stopping below that inventory would force software placement even on a driver
// with sufficient hardware sessions. Actual creation still determines capacity;
// this is never a throughput guarantee. A bounded support override remains.

// The reference workload the software budget is expressed against.
constexpr double kReferencePixelRate = 1920.0 * 1080.0 * 30.0;

int envInt(const char* name, int fallback) {
  const char* raw = std::getenv(name);
  if (raw == nullptr || *raw == '\0') return fallback;
  char* end = nullptr;
  const long parsed = std::strtol(raw, &end, 10);
  if (end == raw) return fallback;
  return static_cast<int>(parsed);
}

bool probeDisabledByEnv() { return envInt("COREVIDEO_ENCODER_PROBE", 1) == 0; }

int probeSessionCap() {
  const int cap = envInt("COREVIDEO_ENCODER_PROBE_MAX_SESSIONS", kDefaultEncoderProbeSessionCap);
  return (std::max)(1, (std::min)(cap, 32));
}

}  // namespace

const char* encoderProbeStatusId(EncoderProbeStatus status) {
  switch (status) {
    case EncoderProbeStatus::Pending:
      return "pending";
    case EncoderProbeStatus::Ready:
      return "ready";
    case EncoderProbeStatus::Failed:
      return "failed";
    case EncoderProbeStatus::Disabled:
      return "disabled";
  }
  return "pending";
}

std::string EncoderProbeKey::describe() const {
  std::ostringstream out;
  out << codec << " " << width << "x" << height << "@" << fps;
  return out.str();
}

std::string ProbedEncoderCapacity::describe() const {
  std::ostringstream out;
  out << "probe=" << encoderProbeStatusId(status) << " workload=" << key.describe();
  if (!adapterDescription.empty()) {
    out << " adapter=\"" << adapterDescription << "\"";
  }
  out << " hw=" << (hardwareAvailable ? "yes" : "no");
  if (hardwareAvailable) {
    out << " sessions<=" << hardwareSessionCeiling << (ceilingIsCreationProofOnly ? " (creation-proof only)" : "");
    if (hardwareSessionCeiling >= probeSessionCap && probeSessionCap > 0) {
      out << " (probe cap reached; true ceiling may be higher)";
    }
    if (!hardwareEncoderName.empty()) {
      out << " mft=\"" << hardwareEncoderName << "\"";
    }
  }
  out << " sw=" << (softwareAvailable ? "yes" : "no") << " cpus=" << logicalProcessors
      << " tookMs=" << probeDurationMs;
  if (!detail.empty()) {
    out << " detail=\"" << detail << "\"";
  }
  return out.str();
}

// ---------------------------------------------------------------------------
// Pure helpers
// ---------------------------------------------------------------------------

int softwareSessionBudget(unsigned logicalProcessors, int width, int height, int fps) {
  if (logicalProcessors == 0) {
    return -1;  // Unknown: never let an unknown cause a refusal.
  }
  const double pixelRate = static_cast<double>((std::max)(1, width)) *
                           static_cast<double>((std::max)(1, height)) *
                           static_cast<double>((std::max)(1, fps));
  // A 1080p30 H.264 software encode costs roughly a couple of cores once the
  // colour convert and the mux are counted, so a quarter of the logical
  // processors is the per-1080p30-stream allowance. Scaled inversely by pixel
  // rate: the same box that takes four 1080p30 stems takes none at 4K60.
  const double perStream = static_cast<double>(logicalProcessors) / 4.0;
  const double scaled = perStream * (kReferencePixelRate / pixelRate);
  const int budget = static_cast<int>(scaled);
  return (std::max)(0, (std::min)(budget, 8));
}

IsoEncoderCapacity assumedIsoEncoderCapacity(int reservedForProgram) {
  // EXACTLY what the product assumed before this probe existed. Keeping the old
  // numbers as the fallback is deliberate: a machine we cannot interrogate gets
  // today's behaviour, not a new and untested restriction.
  IsoEncoderCapacity capacity;
  capacity.hardwareSessionLimit = 8;
  capacity.reservedHardwareSessions = (std::max)(0, reservedForProgram);
  capacity.hardwareAvailable = true;
  capacity.softwareAvailable = true;
  capacity.softwareSessionLimit = -1;  // unknown => admission may warn, never refuse
  return capacity;
}

IsoEncoderCapacity toIsoEncoderCapacity(const ProbedEncoderCapacity& probe, int reservedForProgram) {
  if (!probe.probed) {
    return assumedIsoEncoderCapacity(reservedForProgram);
  }
  IsoEncoderCapacity capacity;
  capacity.hardwareSessionLimit = (std::max)(0, probe.hardwareSessionCeiling);
  capacity.reservedHardwareSessions = (std::max)(0, reservedForProgram);
  capacity.hardwareAvailable = probe.hardwareAvailable && probe.hardwareSessionCeiling > 0;
  capacity.softwareAvailable = probe.softwareAvailable;
  capacity.softwareSessionLimit =
      probe.softwareAvailable
          ? softwareSessionBudget(probe.logicalProcessors, probe.key.width, probe.key.height, probe.key.fps)
          : 0;
  return capacity;
}

// ---------------------------------------------------------------------------
// The platform probe
// ---------------------------------------------------------------------------

#if COREVIDEO_HAS_MF_ENCODER_PROBE

namespace {

using Microsoft::WRL::ComPtr;

std::string narrow(const wchar_t* wide) {
  if (wide == nullptr) return {};
  const int needed = ::WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
  if (needed <= 1) return {};
  std::string out(static_cast<size_t>(needed - 1), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), needed, nullptr, nullptr);
  return out;
}

std::string hr(HRESULT result) {
  std::ostringstream out;
  out << "0x" << std::hex << std::uppercase << static_cast<unsigned long>(result);
  return out.str();
}

GUID subtypeForCodec(const std::string& codec) {
  if (codec == "hevc" || codec == "h265" || codec == "hvc1") return MFVideoFormat_HEVC;
  if (codec == "av1" || codec == "av01") return MFVideoFormat_AV1;
  return MFVideoFormat_H264;
}

// Identify the adapter Media Foundation's hardware encoder will actually sit
// on: DXGI adapter 0, skipping the Basic Render Driver. A support bundle that
// names the GPU is half of diagnosing a machine nobody watched.
void fillAdapterIdentity(ProbedEncoderCapacity& out) {
  ComPtr<IDXGIFactory1> factory;
  HRESULT result = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
  if (FAILED(result) || !factory) {
    out.detail += "dxgi-factory-failed(" + hr(result) + ") ";
    return;
  }
  for (UINT index = 0;; ++index) {
    ComPtr<IDXGIAdapter1> adapter;
    if (factory->EnumAdapters1(index, &adapter) == DXGI_ERROR_NOT_FOUND) break;
    DXGI_ADAPTER_DESC1 desc{};
    if (FAILED(adapter->GetDesc1(&desc))) continue;
    if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) continue;  // WARP is not an encoder
    out.adapterDescription = narrow(desc.Description);
    out.vendorId = desc.VendorId;
    out.deviceId = desc.DeviceId;
    out.adapterLuid = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(desc.AdapterLuid.HighPart)) << 32) |
                      static_cast<std::uint32_t>(desc.AdapterLuid.LowPart);
    return;
  }
  out.detail += "no-hardware-dxgi-adapter ";
}

// Configure one encoder MFT at the recording's ACTUAL frame size and rate. This
// is the resolution/fps term: a GPU whose encoder will not take 4K60 fails here
// and is reported honestly as zero capacity for 4K60, while still reporting a
// healthy ceiling for 1080p30.
bool configureEncoder(IMFTransform* transform, const EncoderProbeKey& key, std::string& why) {
  // A hardware encoder MFT is an ASYNC MFT and refuses SetInputType with
  // MF_E_TRANSFORM_ASYNC_LOCKED (0xC00D6D77) until the caller declares it
  // understands the async model. Without this the probe reported "no hardware
  // encoder" on an RTX 4090 — a false negative that would have been far worse
  // than the hard-coded literal it replaced.
  ComPtr<IMFAttributes> attributes;
  if (SUCCEEDED(transform->GetAttributes(&attributes)) && attributes) {
    UINT32 isAsync = 0;
    if (SUCCEEDED(attributes->GetUINT32(MF_TRANSFORM_ASYNC, &isAsync)) && isAsync != 0) {
      attributes->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
    }
  }

  ComPtr<IMFMediaType> outputType;
  HRESULT result = MFCreateMediaType(&outputType);
  if (FAILED(result)) {
    why = "create-output-type " + hr(result);
    return false;
  }
  const UINT32 bitrate = static_cast<UINT32>(
      (std::min)(120.0, (std::max)(2.0, static_cast<double>(key.width) * key.height * key.fps / 100000.0)) *
      1000000.0);
  outputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
  outputType->SetGUID(MF_MT_SUBTYPE, subtypeForCodec(key.codec));
  outputType->SetUINT32(MF_MT_AVG_BITRATE, bitrate);
  outputType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
  MFSetAttributeSize(outputType.Get(), MF_MT_FRAME_SIZE, static_cast<UINT32>(key.width),
                     static_cast<UINT32>(key.height));
  MFSetAttributeRatio(outputType.Get(), MF_MT_FRAME_RATE, static_cast<UINT32>(key.fps), 1);
  MFSetAttributeRatio(outputType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

  result = transform->SetOutputType(0, outputType.Get(), 0);
  if (FAILED(result)) {
    why = "set-output-type " + hr(result);
    return false;
  }

  ComPtr<IMFMediaType> inputType;
  result = MFCreateMediaType(&inputType);
  if (FAILED(result)) {
    why = "create-input-type " + hr(result);
    return false;
  }
  inputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
  inputType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
  inputType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
  MFSetAttributeSize(inputType.Get(), MF_MT_FRAME_SIZE, static_cast<UINT32>(key.width),
                     static_cast<UINT32>(key.height));
  MFSetAttributeRatio(inputType.Get(), MF_MT_FRAME_RATE, static_cast<UINT32>(key.fps), 1);
  MFSetAttributeRatio(inputType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

  result = transform->SetInputType(0, inputType.Get(), 0);
  if (FAILED(result)) {
    why = "set-input-type " + hr(result);
    return false;
  }
  return true;
}

}  // namespace

ProbedEncoderCapacity probeEncoderCapacity(const EncoderProbeKey& key) {
  // ONE PROBE AT A TIME, PROCESS-WIDE. Two probes for different workloads (the
  // sink's default-profile prewarm and the configureRecording prewarm) ran
  // concurrently on the dev rig and cannibalised each other's encoder sessions:
  // the second reported "no hardware encoder on an RTX 4090", which is the
  // worst possible answer because it is confidently wrong. Serialising costs a
  // second on a background thread and removes the whole class.
  static std::mutex serializer;
  std::lock_guard<std::mutex> probeLock(serializer);

  ProbedEncoderCapacity out;
  out.key = key;
  out.logicalProcessors = std::thread::hardware_concurrency();
  out.probeSessionCap = probeSessionCap();
  const auto startedAt = std::chrono::steady_clock::now();
  if (!EncoderCapacityCache::instance().probingAllowed()) {
    out.status = EncoderProbeStatus::Pending;
    out.detail = "capacity probe deferred while encoding is active";
    return out;
  }

  if (probeDisabledByEnv()) {
    out.status = EncoderProbeStatus::Disabled;
    out.detail = "COREVIDEO_ENCODER_PROBE=0";
    return out;
  }

  const HRESULT comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  const bool comInitialized = SUCCEEDED(comResult);
  // Process-lifetime Media Foundation (AsyncMftLifecycle.h): the probe never
  // calls MFShutdown, which could tear RTWorkQ down under queued driver work.
  const bool mfStarted = ensureMediaFoundationForProcess();
  if (!mfStarted) {
    out.status = EncoderProbeStatus::Failed;
    out.detail = "MFStartup failed";
    if (comInitialized) CoUninitialize();
    return out;
  }

  fillAdapterIdentity(out);

  MFT_REGISTER_TYPE_INFO outputInfo{MFMediaType_Video, subtypeForCodec(key.codec)};

  // --- software MFT presence -------------------------------------------------
  {
    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    const HRESULT result = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER,
                                     MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT |
                                         MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_TRANSCODE_ONLY |
                                         MFT_ENUM_FLAG_SORTANDFILTER,
                                     nullptr, &outputInfo, &activates, &count);
    if (SUCCEEDED(result)) {
      out.softwareAvailable = count > 0;
      for (UINT32 i = 0; i < count; ++i) activates[i]->Release();
      CoTaskMemFree(activates);
    } else {
      out.detail += "software-enum-failed(" + hr(result) + ") ";
    }
  }

  // --- hardware MFT: does one exist, and how many sessions can we CREATE? -----
  CLSID encoderClsid{};
  bool haveClsid = false;
  {
    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    const HRESULT result =
        MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
                  nullptr, &outputInfo, &activates, &count);
    if (SUCCEEDED(result) && count > 0) {
      WCHAR* name = nullptr;
      UINT32 nameLength = 0;
      if (SUCCEEDED(activates[0]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &name, &nameLength))) {
        out.hardwareEncoderName = narrow(name);
        CoTaskMemFree(name);
      }
      if (SUCCEEDED(activates[0]->GetGUID(MFT_TRANSFORM_CLSID_Attribute, &encoderClsid))) {
        haveClsid = true;
      }
    } else if (FAILED(result)) {
      out.detail += "hardware-enum-failed(" + hr(result) + ") ";
    } else {
      out.detail += "no-hardware-encoder-mft ";
    }
    for (UINT32 i = 0; i < count; ++i) activates[i]->Release();
    CoTaskMemFree(activates);
  }

  if (haveClsid) {
    // CoCreateInstance rather than IMFActivate::ActivateObject: an activate
    // caches ONE object, and we need independent instances to find out how many
    // sessions coexist. Every instance is taken all the way to
    // NOTIFY_BEGIN_STREAMING, because that — not construction — is where the
    // driver's session limit is enforced.
    std::vector<ComPtr<IMFTransform>> sessions;
    // Every MFT created here - counted or refused - is retired, never just
    // released: BEGIN_STREAMING starts the driver's asynchronous work, and an
    // NVIDIA MFT freed under a queued item crashed the core (rehearsal
    // 2026-12-20). See AsyncMftLifecycle.h.
    std::vector<AsyncMftToRetire> toRetire;
    std::string why;
    // Did the encoder REFUSE this codec/size/rate (a real capability answer), or
    // did we simply fail to get an object (an environmental answer)? The
    // difference decides whether a zero count is trustworthy — see below.
    bool refusedTheWorkload = false;
    bool interrupted = false;
    for (int index = 0; index < out.probeSessionCap; ++index) {
      if (!EncoderCapacityCache::instance().probingAllowed()) {
        interrupted = true;
        break;
      }
      // Never overlap the encoder's own MFT creation or retirement.
      auto gate = lockAsyncMftLifecycle("encoder-probe create");
      ComPtr<IMFTransform> transform;
      HRESULT result = CoCreateInstance(encoderClsid, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&transform));
      if (FAILED(result) || !transform) {
        why = "cocreate " + hr(result);
        break;
      }
      noteAsyncMftCreated();
      AsyncMftToRetire created;
      created.transform = transform;
      if (!configureEncoder(transform.Get(), key, why)) {
        toRetire.push_back(std::move(created));
        refusedTheWorkload = true;
        break;
      }
      result = transform->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
      created.streaming = true;  // even a refused BEGIN may have queued driver work: END_STREAMING it
      toRetire.push_back(std::move(created));
      if (FAILED(result)) {
        why = "begin-streaming " + hr(result);
        break;
      }
      sessions.push_back(transform);
    }
    out.hardwareSessionCeiling = static_cast<int>(sessions.size());
    out.hardwareAvailable = out.hardwareSessionCeiling > 0;
    if (!why.empty()) {
      out.detail += "stopped-at-" + std::to_string(sessions.size()) + "(" + why + ") ";
    }
    sessions.clear();
    {
      // Handed to the lifecycle reaper (never released here). The probe runs
      // on its own background thread, so it waits for its sessions to be
      // released: its answer and the next probe never measure under them.
      auto released = std::make_shared<std::promise<void>>();
      auto done = released->get_future();
      retireAsyncMfts(std::move(toRetire), "encoder-probe", [released] { released->set_value(); });
      if (done.wait_for(std::chrono::seconds(10)) != std::future_status::ready) {
        ::corevideo::core::nativeLogf("[encoder-probe] its sessions were not released within 10 s\n");
      }
    }
    if (interrupted) {
      out.status = EncoderProbeStatus::Pending;
      out.detail = "capacity probe interrupted by live encoding";
      if (comInitialized) CoUninitialize();
      return out;
    }

    // A hardware encoder MFT is registered but we could not even CREATE one
    // session, and it never got as far as refusing the format. That is far more
    // likely to be contention (another application, or an encoder we already
    // have open) than a machine that genuinely cannot encode. Reporting it as
    // "no hardware" would refuse ISO on a capable box, so report it as an
    // INCONCLUSIVE probe instead: the caller falls back to the assumed capacity
    // and, by the never-refuse-on-an-assumption rule, cannot block the show.
    if (out.hardwareSessionCeiling == 0 && !refusedTheWorkload) {
      out.detail += "inconclusive-no-session-created ";
      out.status = EncoderProbeStatus::Failed;
      out.probeDurationMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - startedAt)
                                .count();
      if (comInitialized) CoUninitialize();
      return out;
    }
  }

  out.status = EncoderProbeStatus::Ready;
  out.probed = true;
  out.ceilingIsCreationProofOnly = true;
  out.probeDurationMs =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startedAt)
          .count();

  if (comInitialized) CoUninitialize();
  return out;
}

#else

ProbedEncoderCapacity probeEncoderCapacity(const EncoderProbeKey& key) {
  ProbedEncoderCapacity out;
  out.key = key;
  out.logicalProcessors = std::thread::hardware_concurrency();
  out.status = EncoderProbeStatus::Disabled;
  out.detail = "no encoder probe in this build/platform";
  return out;
}

#endif

// ---------------------------------------------------------------------------
// The cache
// ---------------------------------------------------------------------------

namespace {
// A probe re-runs at most this often per workload. It transiently occupies
// hardware encoder sessions, so it must not fire on every arm of a repeating
// sync command.
constexpr std::chrono::seconds kMinReprobeInterval{60};

std::map<EncoderProbeKey, std::chrono::steady_clock::time_point>& lastProbeAt() {
  // Intentionally leaked, for the same reason the cache below is: a detached
  // probe thread may still be running at process exit and must not touch a
  // destroyed object.
  static auto* map = new std::map<EncoderProbeKey, std::chrono::steady_clock::time_point>();
  return *map;
}
}  // namespace

EncoderCapacityCache& EncoderCapacityCache::instance() {
  // DELIBERATELY LEAKED. Probes run on detached threads that publish back into
  // this cache; a function-local static would be destroyed during process
  // teardown while such a thread could still be mid-publish. Leaking a
  // process-lifetime singleton is the same trade `startPluginHostScan` makes by
  // capturing a MediaCore that outlives every caller.
  static auto* cache = new EncoderCapacityCache();
  return *cache;
}

void EncoderCapacityCache::setProbeFunctionForTesting(ProbeFn fn) {
  std::lock_guard<std::mutex> lock(mutex_);
  ++cacheEpoch_;
  probeFn_ = std::move(fn);
  cache_.clear();
  inFlight_.clear();
  preempted_.clear();
  lastProbeAt().clear();
  haveObservedAdapter_ = false;
  observedAdapterLuid_ = 0;
}

void EncoderCapacityCache::invalidate() {
  std::lock_guard<std::mutex> lock(mutex_);
  ++cacheEpoch_;
  cache_.clear();
  inFlight_.clear();
  lastProbeAt().clear();
  probeSettled_.notify_all();
}

void EncoderCapacityCache::setArmWaitForTesting(std::chrono::milliseconds wait) {
  std::lock_guard<std::mutex> lock(mutex_);
  armWait_ = wait;
}

EncoderCapacityCache::ArmWait EncoderCapacityCache::awaitProbe(const EncoderProbeKey& key) {
  std::unique_lock<std::mutex> lock(mutex_);
  if (forcedCapacityActive_ || cache_.find(key) != cache_.end()) {
    return {0, ArmWaitOutcome::Cached};
  }
  const auto flight = inFlight_.find(key);
  if (flight == inFlight_.end() || !flight->second) {
    // Deliberately does NOT start a probe: arm only waits for one that
    // configureRecording already launched. A cold arm keeps the old
    // non-blocking contract and the honest "pending" verdict.
    return {0, ArmWaitOutcome::NotStarted};
  }
  const auto epoch = cacheEpoch_;
  const auto began = std::chrono::steady_clock::now();
  armWaiters_.fetch_add(1, std::memory_order_acq_rel);
  const bool settled = probeSettled_.wait_for(lock, armWait_, [&] {
    if (epoch != cacheEpoch_ || cache_.find(key) != cache_.end()) return true;
    const auto it = inFlight_.find(key);
    return it == inFlight_.end() || !it->second;
  });
  armWaiters_.fetch_sub(1, std::memory_order_acq_rel);
  ArmWait result;
  result.waitedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - began).count();
  if (!settled) {
    result.outcome = ArmWaitOutcome::TimedOut;
  } else if (cache_.find(key) != cache_.end()) {
    result.outcome = ArmWaitOutcome::Cached;
  } else {
    result.outcome = ArmWaitOutcome::Discarded;
  }
  return result;
}

EncoderCapacityCache::ArmWait EncoderCapacityCache::preemptProbe(const EncoderProbeKey& key) {
  std::lock_guard<std::mutex> lock(mutex_);
  // The take's recording hold (a #1636 token) BEFORE anything opens: the probe
  // loop checks probingAllowed() before every session and stops; the bumped epoch
  // discards whatever it measured.
  if (!recordingLiveLocked()) ++activityEpoch_;
  ArmWait result;
  result.recordingToken = nextRecordingToken_++;
  recordingTokens_.insert(result.recordingToken);
  if (forcedCapacityActive_ || cache_.find(key) != cache_.end()) {
    result.outcome = ArmWaitOutcome::Cached;
    return result;
  }
  const auto flight = inFlight_.find(key);
  if (flight == inFlight_.end() || !flight->second) return result;  // NotStarted
  preempted_.insert(key);
  ::corevideo::core::nativeLogf("[encoder-probe] preempted by Record for %s; it re-runs when idle\n",
                                key.describe().c_str());
  result.outcome = ArmWaitOutcome::Preempted;
  return result;
}

void EncoderCapacityCache::restartPreemptedLocked() {
  if (recordingLiveLocked() || liveEncoders_ > 0) return;
  for (auto it = preempted_.begin(); it != preempted_.end();) {
    const auto flight = inFlight_.find(*it);
    if (flight != inFlight_.end() && flight->second) { ++it; continue; }  // still retiring; its thread re-arms the timer
    lastProbeAt().erase(*it);
    const auto key = *it;
    it = preempted_.erase(it);
    startProbeLocked(key);
  }
}

// #1656: probing just became allowed (recording stopped, last live encoder
// ended). Back-to-back takes 0.5 s apart used to restart the preempted probe at
// every stop and preempt it again at the next Record, so it never completed and
// placement stayed on the assumed capacity. Now it re-runs only once probing has
// stayed allowed for idleReprobeDelay_; Record still preempts it at once.
void EncoderCapacityCache::becameIdleLocked() {
  if (recordingLiveLocked() || liveEncoders_ > 0) return;
  idleSince_ = std::chrono::steady_clock::now();
  ensureIdleTimerLocked();
}

void EncoderCapacityCache::ensureIdleTimerLocked() {
  if (preempted_.empty()) return;
  if (idleTimerRunning_) { idleTimerCv_.notify_all(); return; }
  idleTimerRunning_ = true;
  // Detached, like the probe threads: the cache is a leaked process singleton.
  std::thread([this] {
    std::unique_lock<std::mutex> lock(mutex_);
    while (!preempted_.empty()) {
      if (recordingLiveLocked() || liveEncoders_ > 0) {
        idleTimerCv_.wait(lock);  // becameIdleLocked restarts the idle period and wakes us
        continue;
      }
      const auto due = idleSince_ + idleReprobeDelay_;
      if (std::chrono::steady_clock::now() < due) {
        idleTimerCv_.wait_until(lock, due);
        continue;
      }
      restartPreemptedLocked();
      // Anything left is a probe still retiring; its thread re-arms us.
      if (!preempted_.empty()) idleTimerCv_.wait(lock);
    }
    idleTimerRunning_ = false;
  }).detach();
}

void EncoderCapacityCache::setIdleReprobeDelayForTesting(std::chrono::milliseconds delay) {
  std::lock_guard<std::mutex> lock(mutex_);
  idleReprobeDelay_ = delay;
  idleTimerCv_.notify_all();
}

void EncoderCapacityCache::setRecordingActive(bool active) {
  std::lock_guard<std::mutex> lock(mutex_);
  const bool wasLive = recordingLiveLocked();
  if (active && !wasLive) ++activityEpoch_;
  recordingActive_ = active;
  if (!active && wasLive) becameIdleLocked();
}

uint64_t EncoderCapacityCache::acquireRecordingToken() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!recordingLiveLocked()) ++activityEpoch_;
  const auto token = nextRecordingToken_++;
  recordingTokens_.insert(token);
  return token;
}

void EncoderCapacityCache::releaseRecordingToken(uint64_t token) {
  std::lock_guard<std::mutex> lock(mutex_);
  const bool wasLive = recordingLiveLocked();
  recordingTokens_.erase(token);
  if (wasLive) becameIdleLocked();  // #1656: the idle re-probe period starts at the last release
}

void EncoderCapacityCache::beginLiveEncoding() {
  std::lock_guard<std::mutex> lock(mutex_);
  ++liveEncoders_; ++activityEpoch_;
}

void EncoderCapacityCache::endLiveEncoding() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (liveEncoders_ > 0) --liveEncoders_;
  becameIdleLocked();
}

unsigned EncoderCapacityCache::liveEncoderCount() {
  std::lock_guard<std::mutex> lock(mutex_);
  return liveEncoders_;
}

bool EncoderCapacityCache::recordingActive() {
  std::lock_guard<std::mutex> lock(mutex_);
  return recordingLiveLocked();
}

bool EncoderCapacityCache::probingAllowed() {
  std::lock_guard<std::mutex> lock(mutex_);
  return !recordingLiveLocked() && liveEncoders_ == 0;
}

bool EncoderCapacityCache::probeInFlightForTesting() {
  std::lock_guard<std::mutex> lock(mutex_);
  for (const auto& item : inFlight_) if (item.second) return true;
  return false;
}

void EncoderCapacityCache::setForcedCapacityForTesting(const ProbedEncoderCapacity* capacity) {
  std::lock_guard<std::mutex> lock(mutex_);
  ++cacheEpoch_;
  inFlight_.clear();
  forcedCapacityActive_ = capacity != nullptr;
  forcedCapacity_ = capacity != nullptr ? *capacity : ProbedEncoderCapacity{};
  cache_.clear();
  lastProbeAt().clear();
}

ProbedEncoderCapacity EncoderCapacityCache::lookup(const EncoderProbeKey& key) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (forcedCapacityActive_) {
    ProbedEncoderCapacity forced = forcedCapacity_;
    forced.key = key;
    return forced;
  }
  const auto found = cache_.find(key);
  if (found != cache_.end()) {
    return found->second;
  }
  // Cache miss on the arm path: DO NOT probe here (this call site runs under
  // coreMutex). Kick the background probe so the next arm is warm and report
  // Pending, which the caller turns into the assumed capacity.
  startProbeLocked(key);
  ProbedEncoderCapacity pending;
  pending.key = key;
  pending.status = EncoderProbeStatus::Pending;
  pending.detail = "capacity probe has not completed for this workload yet";
  return pending;
}

void EncoderCapacityCache::prewarm(const EncoderProbeKey& key) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (forcedCapacityActive_) {
    return;
  }
  const auto cached = cache_.find(key);
  if (cached != cache_.end()) {
    const auto at = lastProbeAt().find(key);
    if (at != lastProbeAt().end() && std::chrono::steady_clock::now() - at->second < kMinReprobeInterval) {
      return;
    }
  }
  startProbeLocked(key);
}

void EncoderCapacityCache::startProbeLocked(const EncoderProbeKey& key) {
  if (recordingLiveLocked() || liveEncoders_ > 0) {
    return;  // Never contend with a live show for encoder sessions.
  }
  // #1656: a preempted workload waits for the idle timer, never a configure or
  // lookup between back-to-back takes (it would only be preempted again).
  if (preempted_.count(key)) return;
  if (inFlight_[key]) {
    return;
  }
  inFlight_[key] = true;
  lastProbeAt()[key] = std::chrono::steady_clock::now();
  ProbeFn fn = probeFn_;
  const auto activity = activityEpoch_;
  const auto cacheEpoch = cacheEpoch_;

  // Detached, exactly like startPluginHostScan: COM activation, driver calls and
  // GPU session churn have no business inside anybody's lock budget. The cache
  // is a function-local static that outlives every caller.
  std::thread([this, key, fn, activity, cacheEpoch]() {
    ProbedEncoderCapacity result = fn ? fn(key) : probeEncoderCapacity(key);
    result.key = key;
    result.probed = result.status == EncoderProbeStatus::Ready;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (cacheEpoch != cacheEpoch_) return;
      if (activity != activityEpoch_ || recordingLiveLocked() || liveEncoders_ > 0) {
        // Configure can launch a probe immediately before Start. Even if the
        // show has since stopped, that measurement overlapped occupied slots.
        inFlight_[key] = false;
        lastProbeAt().erase(key);
        probeSettled_.notify_all();
        ::corevideo::core::nativeLogf("[encoder-probe] discarded result overlapping live encoding"
            " (%s: activity_changed=%d recording_live=%d live_encoders=%u)\n",
            key.describe().c_str(), activity != activityEpoch_ ? 1 : 0, recordingLiveLocked() ? 1 : 0, liveEncoders_);
        // #1656: a preempted probe that finished retiring: the idle timer
        // re-runs it once probing has stayed allowed long enough.
        ensureIdleTimerLocked();
        idleTimerCv_.notify_all();
        return;
      }
      // ADAPTER CHANGE INVALIDATION: an eGPU unplugged, a driver reinstall or a
      // switchable-graphics flip gives a different LUID. Every entry keyed to
      // the old adapter is now a lie, so drop the lot.
      if (result.adapterLuid != 0) {
        if (haveObservedAdapter_ && observedAdapterLuid_ != result.adapterLuid) {
          cache_.clear();
        }
        observedAdapterLuid_ = result.adapterLuid;
        haveObservedAdapter_ = true;
      }
      cache_[key] = result;
      inFlight_[key] = false;
      probeSettled_.notify_all();
    }
    ::corevideo::core::nativeLogf("[encoder-probe] %s\n", result.describe().c_str());
  }).detach();
}

}  // namespace corevideo::modules
