#include "modules/MediaFoundationGpuVideoEncoder.h"

#include <algorithm>
#include <limits>

#include "core/ScopedVideoScheduling.h"
#include "modules/AsyncMftLifecycle.h"
#include "modules/EncoderCapacityProbe.h"
#include "modules/MfVideoColourTags.h"
#include "modules/ProgramStreamClock.h"
#include "modules/VideoColourTags.h"

#if defined(_WIN32)

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <future>
#include <map>
#include <utility>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <d3d11.h>
#include <dxgi1_2.h>
#include <codecapi.h>
#include <icodecapi.h>  // ICodecAPI (codecapi.h supplies only the property GUIDs).
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wrl/client.h>

#include "core/BoundedAsyncLog.h"

#pragma comment(lib, "d3d11")
#pragma comment(lib, "dxgi")
#pragma comment(lib, "mfplat")
#pragma comment(lib, "mfuuid")

namespace corevideo::modules {
namespace {

using Microsoft::WRL::ComPtr;

// Parse the compositor's keyed-mutex shared HANDLE, serialised as hex (e.g.
// "0x400002C2") in ProgramFrameSharedTexture::sharedHandleHex.
HANDLE handleFromHex(const std::string& hex) {
  if (hex.empty()) return nullptr;
  return reinterpret_cast<HANDLE>(static_cast<uintptr_t>(std::stoull(hex, nullptr, 0)));
}

GUID subtypeForCodec(const std::string& codec) {
  if (codec == "hevc" || codec == "h265") return MFVideoFormat_HEVC;
  if (codec == "av1") return MFVideoFormat_AV1;
  return MFVideoFormat_H264;
}

UINT32 profileForCodec(const std::string& codec) {
  if (codec == "hevc" || codec == "h265") return eAVEncH265VProfile_Main_420_8;
  if (codec == "av1") return eAVEncAV1VProfile_Main_420_8;
  return eAVEncH264VProfile_High;
}

// COREVIDEO_GPU_ENCODE_CHUNK_TRACE=<n>: trace the first n output chunks (0/unset
// = off). Bounded by construction so a stray env var cannot flood a show's log.
int chunkTraceBudgetFromEnv() {
  size_t len = 0;
  char buf[16]{};
  if (getenv_s(&len, buf, sizeof(buf), "COREVIDEO_GPU_ENCODE_CHUNK_TRACE") != 0 || len == 0) return 0;
  const int n = std::atoi(buf);
  return n <= 0 ? 0 : (n > 200 ? 200 : n);
}

// #597 Task 8 Step 3b support. Walk an Annex-B elementary-stream chunk and name
// the NAL unit types it carries, so the acceptance gate's report can state
// whether a keyframe sample is a self-contained IDR (parameter sets IN BAND)
// or a bare slice whose headers arrived in some earlier sample. Named types
// only for the ones the question turns on; everything else prints its number.
//
// H.264 (Annex B): one header byte, type = byte & 0x1F.
// HEVC  (Annex B): two header bytes, type = (byte0 >> 1) & 0x3F.
// AV1 is NOT Annex-B (it is an OBU stream), so it is reported as such rather
// than mis-parsed - the gate refuses AV1 anyway (codec-not-deliverable).
void describeAnnexBNalTypes(const unsigned char* data, size_t size, const std::string& codec,
                            char* out, size_t outSize) {
  if (!out || outSize == 0) return;
  out[0] = '\0';
  if (!data || size == 0) { snprintf(out, outSize, "(empty)"); return; }
  const bool hevc = (codec == "hevc" || codec == "h265");
  if (codec == "av1") { snprintf(out, outSize, "(av1-obu, not annex-b)"); return; }
  size_t used = 0;
  int emitted = 0;
  for (size_t i = 0; i + 3 < size && emitted < 12; ++i) {
    // Start code: 00 00 01 or 00 00 00 01.
    if (data[i] != 0 || data[i + 1] != 0) continue;
    size_t payload = 0;
    if (data[i + 2] == 1) payload = i + 3;
    else if (data[i + 2] == 0 && data[i + 3] == 1) payload = i + 4;
    else continue;
    if (payload >= size) break;
    int type = hevc ? ((data[payload] >> 1) & 0x3F) : (data[payload] & 0x1F);
    const char* name = nullptr;
    if (hevc) {
      switch (type) {
        case 32: name = "VPS"; break;
        case 33: name = "SPS"; break;
        case 34: name = "PPS"; break;
        case 19: name = "IDR_W_RADL"; break;
        case 20: name = "IDR_N_LP"; break;
        case 21: name = "CRA"; break;
        case 1:  name = "TRAIL_R"; break;
        case 0:  name = "TRAIL_N"; break;
        case 39: name = "PREFIX_SEI"; break;
        case 40: name = "SUFFIX_SEI"; break;
        case 35: name = "AUD"; break;
        default: break;
      }
    } else {
      switch (type) {
        case 7: name = "SPS"; break;
        case 8: name = "PPS"; break;
        case 5: name = "IDR"; break;
        case 1: name = "non-IDR"; break;
        case 6: name = "SEI"; break;
        case 9: name = "AUD"; break;
        default: break;
      }
    }
    char piece[48];
    if (name) snprintf(piece, sizeof(piece), "%s%s(%d)", emitted ? "," : "", name, type);
    else snprintf(piece, sizeof(piece), "%s%d", emitted ? "," : "", type);
    const size_t len = strlen(piece);
    if (used + len + 1 >= outSize) break;
    memcpy(out + used, piece, len + 1);
    used += len;
    ++emitted;
    i = payload;  // continue the scan past this header byte
  }
  if (emitted == 0) snprintf(out, outSize, "(no annex-b start code)");
}

// Owns a dedicated D3D11 device + the MF hardware encoder MFT + a D3D11 video
// processor for BGRA->NV12, and drives the async MFT on its own thread. Every
// method is called by the sender; the encode loop is the only other thread.
class MediaFoundationGpuVideoEncoderImpl final : public GpuVideoEncoder {
 public:
  ~MediaFoundationGpuVideoEncoderImpl() override { stop(); }

  bool start(const GpuVideoEncoderConfig& config, GpuEncodedChunkSink sink) override {
    if (running_.load()) return true;
    // Taken BEFORE the attempt: a refused attempt hands its own MFT to the
    // reaper (fail() -> stop()), and that MFT's release frees no session, so
    // only retirements queued before this ticket may satisfy the wait below
    // (#1508 review round 4). A lone refusal therefore fails at once.
    const uint64_t ticket = asyncMftRetirementTicket();
    if (startOnce(config, sink)) return true;
    // SESSION LIMIT WITH RETIREMENTS PENDING (#1508 review, item 6). A retired
    // MFT keeps its hardware session until its final Release, which the reaper
    // holds back for the grace period. Measured on an RTX 4090 at its
    // 12-session limit: a start straight after a stop was refused at
    // SetOutputType. Only THAT refusal (that HRESULT), and only with a retirement pending, is
    // retried: wait (grace intact; nothing is released early) for the next MFT
    // release, then start again. Bounded by what the reaper has queued; a
    // budget it cannot meet fails at once with the reason.
    // The refusal at the session limit, measured on an RTX 4090 (driver
    // 32.0.16.2147): SetOutputType -> MF_E_UNSUPPORTED_D3D_TYPE (0xC00D6D76).
    constexpr int kSessionWaitBudgetMs = 3000;
    const auto sessionRefused = [&] {
      return lastFailure_ == "set-output-type" && lastFailureHr_ == MF_E_UNSUPPORTED_D3D_TYPE;
    };
    for (int attempt = 0; attempt < 3 && sessionRefused(); ++attempt) {
      std::string why;
      const auto began = std::chrono::steady_clock::now();
      const bool freed = waitForAnAsyncMftRelease(ticket, kSessionWaitBudgetMs, &why);
      const auto waitedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - began).count();
      ::corevideo::core::nativeLogf(
          "[gpu-encode] start refused at set-output-type (hr=0x%08lX): %s after %lld ms%s\n",
          static_cast<unsigned long>(lastFailureHr_),
          freed ? "an earlier retired MFT released its session" : why.c_str(), static_cast<long long>(waitedMs),
          freed ? "; retrying" : "; refusing");
      if (!freed) {
        lastFailure_ += " (" + why + ")";
        return false;
      }
      if (startOnce(config, sink)) return true;
    }
    return false;
  }

  bool startOnce(const GpuVideoEncoderConfig& config, GpuEncodedChunkSink sink) {
    lastFailure_.clear();
    lastFailureHr_ = S_OK;
    {
      std::lock_guard<std::mutex> lock(queueMutex_);
      haveHandle_ = false;
      latestHandle_.clear();
      latestFrameNumber_ = 0;
      latestPublishedFrameNumber_.reset();
    }
    config_ = config;
    sink_ = std::move(sink);
    forceKeyframeRequested_.store(false);
    forceKeyframeSupported_.store(true);
    pendingBitrateKbps_.store(0);
    liveBitrateSupported_.store(true);
    if (config_.width <= 0 || config_.height <= 0 || config_.fps <= 0 || !sink_) {
      return fail("invalid-config");
    }
    // The codec API takes UINT32 bits/s. Reject an unrepresentable target
    // rather than wrapping it into a different operator bitrate.
    const auto peakMultiplier = config_.rateControl == "vbr" ? 1500u : 1000u;
    if (config_.bitrateKbps <= 0 ||
        static_cast<unsigned int>(config_.bitrateKbps) >
            (std::numeric_limits<unsigned int>::max)() / peakMultiplier) {
      return fail("invalid-bitrate");
    }
    EncoderCapacityCache::instance().beginLiveEncoding();
    capacityLeaseActive_ = true;
    // Process-lifetime Media Foundation (AsyncMftLifecycle.h): never MFShutdown
    // per encoder, which tore RTWorkQ down under the driver's queued work.
    if (!ensureMediaFoundationForProcess()) return fail("mfstartup");
    if (!createDevice()) return false;
    {
      // Never overlap another hardware MFT's creation or retirement (the
      // capacity probe churns sessions on its own thread).
      auto gate = lockAsyncMftLifecycle("gpu-encode create");
      if (!createEncoder()) return false;
    }
    if (!createVideoProcessor()) return false;

    healthy_.store(true);
    running_.store(true);
    thread_ = std::thread([this] { encodeLoop(); });
    ::corevideo::core::nativeLogf("[gpu-encode] started %dx%d@%d %dkbps mft=hardware-%s\n",
                                 config_.width, config_.height, config_.fps, config_.bitrateKbps,
                                 config_.codec.c_str());
    return true;
  }

  bool submit(const GpuVideoEncoderFrame& frame) override {
    if (!running_.load() || !healthy_.load()) return false;
    if (frame.sharedHandleHex.empty()) return true;  // nothing to encode this tick
    {
      std::lock_guard<std::mutex> lock(queueMutex_);
      // Publish the latest handle; the encode loop reads it on the MFT's next
      // NeedInput. The keyed mutex — not a per-submit wait — paces the encoder to
      // the producer's frame rate: convertToNv12's AcquireSync(1) only succeeds
      // once the compositor has released a new frame.
      latestHandle_ = frame.sharedHandleHex;
      latestFrameNumber_ = frame.frameNumber;
      latestPublishedFrameNumber_ = frame.publishedFrameNumber;
      latestGridSlotOffset_ = sessionGridOffset(frame);
      haveHandle_ = true;
    }
    // #1684: a Program texture of a new size (a live canvas change) has its input
    // stage built now, on the stage builder, before the encode thread reaches it.
    if (frame.width > 0 && frame.height > 0 && config_.sourceWidth <= 0 && config_.sourceHeight <= 0)
      requestInputStage(frame.width, frame.height);
    queueCv_.notify_one();
    return true;
  }

  bool requestKeyframe() override {
    if (!running_.load() || !healthy_.load() || !forceKeyframeSupported_.load()) return false;
    forceKeyframeRequested_.store(true);
    return true;
  }

  // CVP Remote congestion control: applied on the encode thread before the
  // next input, through the same ICodecAPI call start() uses. A refusal turns
  // the feature off for this session (logged once), like the IDR request.
  bool setTargetBitrateKbps(int kbps) override {
    if (!running_.load() || !healthy_.load() || !liveBitrateSupported_.load()) return false;
    if (kbps <= 0 || kbps > 4'000'000) return false;
    pendingBitrateKbps_.store(kbps);
    return true;
  }

  void stop() override {
    const bool wasRunning = running_.exchange(false);
    queueCv_.notify_all();
    if (thread_.joinable()) thread_.join();
    {
      // #1684: an input stage still building holds the device; it finishes first.
      std::unique_lock<std::mutex> lock(stageMutex_);
      if (stageBuild_.valid()) {
        auto build = std::move(stageBuild_);
        lock.unlock();
        build.wait();
        lock.lock();
      }
      stages_.clear();
      stageFailures_.clear();  // a size this device refused may work on the next session's device
      stageBuildKey_ = {0, 0};
    }
    // Hand the MFT to the AsyncMftLifecycle reaper and return: it drains and
    // discards the driver's accepted samples (every consumer has detached by
    // now), END_STREAMs, waits for the driver's queued work to go quiet, shuts
    // the MFT down and releases it - then the D3D device it encoded on - on its
    // one thread (rehearsal crash 2026-12-20, #1506, #570). Nothing here waits
    // for the driver, so no caller that serves live frames is held up.
    std::function<void()> endLease;
    if (capacityLeaseActive_) {
      capacityLeaseActive_ = false;
      // The encoder session is free only once the MFT is released: until then
      // it still counts as live, so the probe never measures under it.
      endLease = [] { EncoderCapacityCache::instance().endLiveEncoding(); };
    }
    if (encoder_ || activation_) {
      AsyncMftToRetire retire;
      retire.transform = encoder_;
      retire.activation = activation_;
      retire.streaming = streaming_;
      retire.drain = wasRunning;
      if (deviceManager_) retire.keepAlive.emplace_back(deviceManager_);
      if (device_) retire.keepAlive.emplace_back(device_);
      eventGen_.Reset();
      encoder_.Reset();
      activation_.Reset();
      if (retire.transform) {
        std::vector<AsyncMftToRetire> batch;
        batch.push_back(std::move(retire));
        retireAsyncMfts(std::move(batch), "gpu-encode", std::move(endLease));
        endLease = nullptr;
      } else if (retire.activation) {
        retire.activation->ShutdownObject();  // an activation that never made an object: nothing queued
      }
    }
    if (endLease) endLease();
    streaming_ = false;
    videoProcessor_.Reset();
    videoProcessorEnum_.Reset();
    videoContext_.Reset();
    videoDevice_.Reset();
    nv12_.Reset();
    repeatNv12_.Reset();
    bgraSource_.Reset();
    inputWidth_ = inputHeight_ = 0;
    repeatsPending_ = 0;
    holdingNewPicture_ = false;
    haveEncodedPicture_ = false;
    gridClock_.reset();
    loggedGridOffset_ = 0;
    openedTexture_.Reset();
    openedMutex_.Reset();
    openedHandleHex_.clear();
    deviceManager_.Reset();
    context_.Reset();
    device_.Reset();
  }

  [[nodiscard]] bool healthy() const override { return healthy_.load(); }
  [[nodiscard]] uint64_t skippedProgramFrames() const override { return skippedProgramFrames_.load(std::memory_order_relaxed); }
  [[nodiscard]] int64_t programPicturesTaken() const override { return programPicturesTaken_.load(std::memory_order_relaxed); }
  [[nodiscard]] uint64_t repeatedProgramFrames() const override { return repeatedProgramFrames_.load(std::memory_order_relaxed); }
  [[nodiscard]] double longestInputStepMs() const override { return longestInputStepUs_.load(std::memory_order_relaxed) / 1000.0; }
  [[nodiscard]] bool appliesGridSlotOffset() const override { return true; }
  [[nodiscard]] std::optional<int64_t> gridAnchorK100ns() const override { return gridClock_.anchorK100ns(); }
  [[nodiscard]] uint64_t absorbedProgramFrames() const override { return absorbedProgramFrames_.load(std::memory_order_relaxed); }

  // The last fail() detail, so the sender can quote it in the refusal sentence.
  // Written only on the caller's thread inside start() (every fail() site is on
  // the create path) and read by that same caller right after start() returns.
  [[nodiscard]] std::string lastFailure() const override { return lastFailure_; }

 private:
  bool fail(const char* why) {
    ::corevideo::core::nativeLogf("[gpu-encode] init failed: %s\n", why);
    lastFailure_ = why ? why : "";
    healthy_.store(false);
    stop();
    return false;
  }

  int64_t programStride() const {
    return (std::max)(int64_t{1}, static_cast<int64_t>(
        std::llround(static_cast<double>(kProgramTickRate) / (std::max)(1, config_.fps))));
  }

  // Encode thread: count the Program frames due at this encoder's rate that it
  // did not take a new picture for (a gap in the Program frame numbers it
  // converted). #1684: the plan's repeats are encoded as explicit repeats of the
  // previous picture (encodeLoop), so the stream's frame grid has no hole.
  ProgramRepeatPlan noteEncodedProgramFrame(int64_t frameNumber, const ProgramRepeatPlan& plan) {
    if (frameNumber <= 0) return {};
    if (plan.missed > 0) {
      skippedProgramFrames_.fetch_add(static_cast<uint64_t>(plan.missed), std::memory_order_relaxed);
      repeatedProgramFrames_.fetch_add(static_cast<uint64_t>(plan.repeats), std::memory_order_relaxed);
      if (plan.missed >= 2 || plan.repeats != plan.missed)
        ::corevideo::core::nativeLogf(
            "[gpu-encode] repeated the previous picture over %lld of %lld missed Program frame(s) (%lld -> %lld)%s\n",
            static_cast<long long>(plan.repeats), static_cast<long long>(plan.missed),
            static_cast<long long>(lastEncodedProgramFrame_), static_cast<long long>(frameNumber),
            plan.repeats != plan.missed ? " - past the repeat bound, the rest is a counted gap" : "");
    }
    if (frameNumber > lastEncodedProgramFrame_) lastEncodedProgramFrame_ = frameNumber;
    return plan;
  }

  // Two seconds of slots: a canvas change costs a few; anything longer is an
  // outage the stream reports, not one to replay in a burst.
  int64_t maxRepeatsPerGap() const { return 2 * (std::max)(1, config_.fps); }

  int sourceWidth() const { return config_.sourceWidth > 0 ? config_.sourceWidth : config_.width; }
  int sourceHeight() const { return config_.sourceHeight > 0 ? config_.sourceHeight : config_.height; }

  // S_OK when the encode device is alive; a DXGI removed/reset/hung HRESULT when
  // it has been lost (TDR, driver upgrade, hardware fault). The encode loop uses
  // this to distinguish a genuine device loss from a transient encode miss.
  HRESULT deviceRemovedReason() const { return device_ ? device_->GetDeviceRemovedReason() : S_OK; }

  bool createDevice() {
    UINT flags = D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    D3D_FEATURE_LEVEL level{};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, nullptr, 0,
                                   D3D11_SDK_VERSION, &device_, &level, &context_);
    if (FAILED(hr) || !device_) return fail("d3d11-create-device");
    // A device shared between MF and our threads must be multithread-protected.
    ComPtr<ID3D10Multithread> mt;
    if (SUCCEEDED(device_.As(&mt)) && mt) mt->SetMultithreadProtected(TRUE);

    UINT token = 0;
    if (FAILED(MFCreateDXGIDeviceManager(&token, &deviceManager_)) || !deviceManager_) {
      return fail("create-dxgi-device-manager");
    }
    if (FAILED(deviceManager_->ResetDevice(device_.Get(), token))) return fail("reset-device-manager");
    return true;
  }

  bool createEncoder() {
    MFT_REGISTER_TYPE_INFO outInfo{MFMediaType_Video, subtypeForCodec(config_.codec)};
    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    HRESULT hr = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER,
                           MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
                           nullptr, &outInfo, &activates, &count);
    if (FAILED(hr) || count == 0) {
      if (activates) CoTaskMemFree(activates);
      const std::string why = "no-hardware-mft-" + config_.codec;
      return fail(why.c_str());
    }
    activation_ = activates[0];
    hr = activation_->ActivateObject(IID_PPV_ARGS(&encoder_));
    for (UINT32 i = 0; i < count; ++i) activates[i]->Release();
    CoTaskMemFree(activates);
    if (FAILED(hr) || !encoder_) return fail("activate-mft");
    noteAsyncMftCreated();

    // Hardware encoder MFTs are ASYNC and refuse SetInputType until the caller
    // declares it understands the async model (EncoderCapacityProbe comment).
    ComPtr<IMFAttributes> attrs;
    if (SUCCEEDED(encoder_->GetAttributes(&attrs)) && attrs) {
      attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
    }
    // Bind the encoder to our D3D11 device so it takes D3D surfaces on input.
    if (FAILED(encoder_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER,
                                        reinterpret_cast<ULONG_PTR>(deviceManager_.Get())))) {
      return fail("set-d3d-manager");
    }

    // EVERY CODEC BUT H.264: NO DEEP PIPELINE / NO REORDERED FRAMES.
    //
    // This path is a LIVE stream: FFmpeg is demoted to a muxer reading a raw
    // elementary stream off a pipe and stamping each arriving access unit with
    // the wallclock. Two things break that. (a) Reordered frames - the FLV muxer
    // refuses raw HEVC with B-frames outright ("Packet is missing PTS", measured
    // 2026-09-20). (b) A deep encoder pipeline - measured 2026-09-20, NVENC AV1
    // at its defaults (lookahead / alt-ref reordering) starved the muxer: the MFT
    // bound, emitted a normal first chunk, then the muxed stream flatlined at
    // ~18.4 kbit/s over 29 s against a configured 6 Mbps, three times, with the
    // GPU encoder otherwise idle. A 12-frame round-trip fits inside that pipeline
    // and cannot see it; only the sustained gate can.
    //
    // So both are asked for, in one ladder, for every non-H.264 codec:
    // CODECAPI_AVEncMPVDefaultBPictureCount = 0 first, and on rejection
    // CODECAPI_AVLowLatencyMode + MF_LOW_LATENCY, which on NVENC means no
    // B-frames AND no deep pipeline. Measured on this rig (RTX 4090, driver
    // 616.92) the NVIDIA HEVC and AV1 Encoder MFTs both reject the B-picture
    // count with E_INVALIDARG (0x80070057) - for HEVC, before AND after
    // SetOutputType - so low-latency mode is what actually takes here; the
    // per-rig proof is each codec's round-trip test (raw stream copy-muxed into
    // FLV) plus scripts/validate-gpu-encode.mjs for the sustained rate. start()
    // fails only when BOTH are refused: a stream the muxer starves on or rejects
    // twenty frames in is far worse than a start() that refuses loudly.
    //
    // H.264 IS EXCLUDED FROM *THIS* LADDER (b-frames / low latency) and only
    // from this one: it is the shipped, gate-proven path, it holds 60.0 fps
    // with sink speed ~1.37x at the MFT defaults, and it has nothing to gain
    // from the b-frame ladder. It is NOT excluded from the codec API in
    // general - see applyRateControl() below, which runs for every codec
    // including H.264 (#601); both codecs have measured bitrate tests.
    if (config_.codec != "h264") {
      ComPtr<ICodecAPI> codecApi;
      if (FAILED(encoder_.As(&codecApi)) || !codecApi) return fail("no-codec-api");

      VARIANT bframes;
      VariantInit(&bframes);
      bframes.vt = VT_UI4;
      bframes.ulVal = 0;
      const HRESULT bhr = codecApi->SetValue(&CODECAPI_AVEncMPVDefaultBPictureCount, &bframes);
      if (SUCCEEDED(bhr)) {
        ::corevideo::core::nativeLogf("[gpu-encode] %s b-frames off via bpicture-count\n", config_.codec.c_str());
      } else {
        // Name the rejecting HRESULT: the bare detail string Task 8 reports to
        // the operator cannot tell a controller WHICH mechanism was refused.
        ::corevideo::core::nativeLogf(
            "[gpu-encode] %s MFT refused CODECAPI_AVEncMPVDefaultBPictureCount hr=0x%08lX\n",
            config_.codec.c_str(), static_cast<unsigned long>(bhr));
        VARIANT lowLatency;
        VariantInit(&lowLatency);
        lowLatency.vt = VT_BOOL;
        lowLatency.boolVal = VARIANT_TRUE;
        const HRESULT lhr = codecApi->SetValue(&CODECAPI_AVLowLatencyMode, &lowLatency);
        // The transform attribute is the other half of the same request: the
        // codec-API property configures the encoder, MF_LOW_LATENCY tells the
        // MFT pipeline not to buffer. `attrs` may be null on an MFT with no
        // attribute store, which is not itself a failure - the codec-API result
        // is what decides.
        if (attrs) attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
        if (FAILED(lhr)) {
          ::corevideo::core::nativeLogf(
              "[gpu-encode] %s MFT refused CODECAPI_AVLowLatencyMode hr=0x%08lX\n",
              config_.codec.c_str(), static_cast<unsigned long>(lhr));
          return fail("set-bframes-off");
        }
        ::corevideo::core::nativeLogf("[gpu-encode] %s b-frames off via low-latency-mode\n", config_.codec.c_str());
      }
    }

    // Remote multiview spike only (config_.lowLatency, never set by a shipping
    // output): the same ladder for H.264, but BOTH are attempted, because a
    // remote operator's monitor needs no reordering AND no deep pipeline.
    // Refused only when neither is accepted.
    if (config_.lowLatency && config_.codec == "h264") {
      ComPtr<ICodecAPI> codecApi;
      if (FAILED(encoder_.As(&codecApi)) || !codecApi) return fail("no-codec-api");
      VARIANT bframes;
      VariantInit(&bframes);
      bframes.vt = VT_UI4;
      bframes.ulVal = 0;
      const HRESULT bhr = codecApi->SetValue(&CODECAPI_AVEncMPVDefaultBPictureCount, &bframes);
      VARIANT lowLatency;
      VariantInit(&lowLatency);
      lowLatency.vt = VT_BOOL;
      lowLatency.boolVal = VARIANT_TRUE;
      const HRESULT lhr = codecApi->SetValue(&CODECAPI_AVLowLatencyMode, &lowLatency);
      if (attrs) attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
      ::corevideo::core::nativeLogf(
          "[gpu-encode] h264 low-latency request: bpicture-count=0 hr=0x%08lX low-latency-mode hr=0x%08lX\n",
          static_cast<unsigned long>(bhr), static_cast<unsigned long>(lhr));
      if (FAILED(bhr) && FAILED(lhr)) return fail("set-low-latency");
    }

    // Make the operator's CBR/VBR choice explicit before negotiating types.
    // MF_MT_AVG_BITRATE alone can also control rate, but does not select the
    // mode or bound the HRD buffer. Success is verified on emitted bytes in
    // the hardware tests, not by reading these settings back.
    if (!applyRateControl()) return false;

    // A driver default GOP can run far beyond the operator's two-second
    // interval. SRT joins, HLS segments and the sender's queue cut all need a
    // bounded clean point. Configure the hardware MFT before type negotiation;
    // a refused value must not masquerade as an applied stream setting.
    {
      ComPtr<ICodecAPI> codecApi;
      if (FAILED(encoder_.As(&codecApi)) || !codecApi) return fail("no-codec-api");
      VARIANT gop;
      VariantInit(&gop);
      gop.vt = VT_UI4;
      gop.ulVal = configuredGopFrames(config_.fps, config_.keyframeIntervalSeconds);
      const HRESULT hr = codecApi->SetValue(&CODECAPI_AVEncMPVGOPSize, &gop);
      if (FAILED(hr)) {
        ::corevideo::core::nativeLogf(
            "[gpu-encode] %s MFT refused GOP=%lu hr=0x%08lX\n",
            config_.codec.c_str(), static_cast<unsigned long>(gop.ulVal),
            static_cast<unsigned long>(hr));
        return fail("set-gop-size");
      }
      ::corevideo::core::nativeLogf("[gpu-encode] %s GOP=%lu input frames\n",
          config_.codec.c_str(), static_cast<unsigned long>(gop.ulVal));
    }

    // Output type FIRST (encoders require it), then input.
    ComPtr<IMFMediaType> outType;
    MFCreateMediaType(&outType);
    outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    outType->SetGUID(MF_MT_SUBTYPE, subtypeForCodec(config_.codec));
    outType->SetUINT32(MF_MT_AVG_BITRATE, static_cast<UINT32>(config_.bitrateKbps) * 1000u);
    outType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    outType->SetUINT32(MF_MT_MPEG2_PROFILE, profileForCodec(config_.codec));
    setProgramColorType(outType.Get());
    MFSetAttributeSize(outType.Get(), MF_MT_FRAME_SIZE, static_cast<UINT32>(config_.width),
                       static_cast<UINT32>(config_.height));
    MFSetAttributeRatio(outType.Get(), MF_MT_FRAME_RATE, static_cast<UINT32>(config_.fps), 1);
    MFSetAttributeRatio(outType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (const HRESULT hr = encoder_->SetOutputType(0, outType.Get(), 0); FAILED(hr)) {
      lastFailureHr_ = hr;
      return fail("set-output-type");
    }

    ComPtr<IMFMediaType> inType;
    MFCreateMediaType(&inType);
    inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    inType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    setProgramColorType(inType.Get());
    MFSetAttributeSize(inType.Get(), MF_MT_FRAME_SIZE, static_cast<UINT32>(config_.width),
                       static_cast<UINT32>(config_.height));
    MFSetAttributeRatio(inType.Get(), MF_MT_FRAME_RATE, static_cast<UINT32>(config_.fps), 1);
    MFSetAttributeRatio(inType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (FAILED(encoder_->SetInputType(0, inType.Get(), 0))) return fail("set-input-type");

    if (FAILED(encoder_.As(&eventGen_)) || !eventGen_) return fail("no-event-generator");
    encoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    streaming_ = true;
    encoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    return true;
  }

  // Map the product's own rate-control vocabulary onto the MFT (#601). The
  // product already carries rateControl ("cbr" | "vbr") from
  // OutputDestinationSettings through RtmpOutputSenderAdapter's
  // configuredRateControl_ into GpuVideoEncoderConfig::rateControl; it simply
  // never reached the encoder. Nothing new is invented here - the vbr peak
  // mirrors the CPU path's maxrate rule in RtmpFfmpegArgs.
  bool applyRateControl() {
    ComPtr<ICodecAPI> codecApi;
    if (FAILED(encoder_.As(&codecApi)) || !codecApi) return fail("no-codec-api");

    VARIANT mode;
    VariantInit(&mode);
    mode.vt = VT_UI4;
    mode.ulVal = mediaFoundationRateControlMode(config_.rateControl);
    const HRESULT mhr = codecApi->SetValue(&CODECAPI_AVEncCommonRateControlMode, &mode);
    if (FAILED(mhr)) {
      ::corevideo::core::nativeLogf(
          "[gpu-encode] %s MFT refused CODECAPI_AVEncCommonRateControlMode(%s) hr=0x%08lX\n",
          config_.codec.c_str(), config_.rateControl.c_str(), static_cast<unsigned long>(mhr));
      return fail("set-rate-control-mode");
    }

    VARIANT mean;
    VariantInit(&mean);
    mean.vt = VT_UI4;
    mean.ulVal = static_cast<UINT32>((std::max)(1, config_.bitrateKbps)) * 1000u;
    const HRESULT bhr = codecApi->SetValue(&CODECAPI_AVEncCommonMeanBitRate, &mean);
    if (FAILED(bhr)) {
      // Do not advertise a configuration the driver refused.
      ::corevideo::core::nativeLogf(
          "[gpu-encode] %s MFT refused CODECAPI_AVEncCommonMeanBitRate hr=0x%08lX\n",
          config_.codec.c_str(), static_cast<unsigned long>(bhr));
      return fail("set-mean-bitrate");
    }

    VARIANT peak;
    VariantInit(&peak);
    peak.vt = VT_UI4;
    peak.ulVal = mediaFoundationPeakBitrateBps(config_.rateControl, config_.bitrateKbps);
    // MaxBitRate is defined for peak-constrained VBR. In CBR the mean
    // bitrate is the HRD drain rate; do not require an inapplicable property.
    const HRESULT phr = config_.rateControl == "vbr"
                            ? codecApi->SetValue(&CODECAPI_AVEncCommonMaxBitRate, &peak)
                            : S_OK;
    if (FAILED(phr)) {
      ::corevideo::core::nativeLogf(
          "[gpu-encode] %s MFT refused CODECAPI_AVEncCommonMaxBitRate hr=0x%08lX\n",
          config_.codec.c_str(), static_cast<unsigned long>(phr));
      return fail("set-peak-bitrate");
    }

    // H.264/HEVC express their HRD size in BYTES, unlike NVENC's bit units.
    // One second of target video rate limits startup/burst headroom without
    // changing frame cadence. AV1 uses its driver buffer convention.
    if (config_.codec == "h264" || config_.codec == "hevc" || config_.codec == "h265") {
      VARIANT buffer;
      VariantInit(&buffer);
      buffer.vt = VT_UI4;
      buffer.ulVal = mean.ulVal / 8;
      const HRESULT hr = codecApi->SetValue(&CODECAPI_AVEncCommonBufferSize, &buffer);
      if (FAILED(hr)) {
        ::corevideo::core::nativeLogf(
            "[gpu-encode] %s MFT refused CODECAPI_AVEncCommonBufferSize hr=0x%08lX\n",
            config_.codec.c_str(), static_cast<unsigned long>(hr));
        return fail("set-rate-control-buffer");
      }
    }

    ::corevideo::core::nativeLogf(
        "[gpu-encode] %s rate-control=%s mean=%lu bps peak=%lu bps (mode hr=0x%08lX)\n",
        config_.codec.c_str(), config_.rateControl.c_str(),
        static_cast<unsigned long>(mean.ulVal), static_cast<unsigned long>(peak.ulVal),
        static_cast<unsigned long>(mhr));
    return true;
  }

  static void setProgramColorType(IMFMediaType* type) {
    // Match the explicit BGRA -> limited-range BT.709 NV12 conversion below.
    // Missing VUI leaves downstream ingest guessing the matrix and transfer.
    // EVERY codec (#1452): #569 did this for HEVC only, so H.264 streams went
    // out untagged and the video processor's undefined default range (measured
    // BT.709 FULL range on an RTX 4090) instead of BT.709 limited.
    applyMfColourTags(type, programOutputColourTags());
  }

  bool createVideoProcessor() {
    if (FAILED(device_.As(&videoDevice_)) || !videoDevice_) return fail("no-video-device");
    if (FAILED(context_.As(&videoContext_)) || !videoContext_) return fail("no-video-context");
    // NV12 encode target, bindable as a video processor output. Always the
    // encoded size; only the input side follows the shared texture (#1612).
    D3D11_TEXTURE2D_DESC nv{};
    nv.Width = static_cast<UINT>(config_.width);
    nv.Height = static_cast<UINT>(config_.height);
    nv.MipLevels = 1;
    nv.ArraySize = 1;
    nv.Format = DXGI_FORMAT_NV12;
    nv.SampleDesc.Count = 1;
    nv.Usage = D3D11_USAGE_DEFAULT;
    nv.BindFlags = D3D11_BIND_RENDER_TARGET;
    if (FAILED(device_->CreateTexture2D(&nv, nullptr, &nv12_))) return fail("nv12-texture");
    // #1684: the last encoded picture, kept for explicit repeats of missed slots.
    if (FAILED(device_->CreateTexture2D(&nv, nullptr, &repeatNv12_))) return fail("repeat-nv12-texture");
    const char* failure = nullptr;
    auto stage = createInputStage(device_.Get(), videoDevice_.Get(), sourceWidth(), sourceHeight(), config_.width,
                                  config_.height, failure);
    if (!stage) return fail(failure);
    {
      std::lock_guard<std::mutex> lock(stageMutex_);
      rememberStage(stage);
    }
    applyInputStage(*stage);
    return true;
  }

  // The input half of the conversion for a shared texture of `width` x `height`:
  // the video processor (sized for that input and the encoded output) and the
  // private BGRA copy of the compositor's texture. The private copy MUST match the
  // shared texture exactly: CopyResource between textures of different sizes does
  // nothing at all, and the encoder then encodes the copy's untouched (black)
  // contents - the black YouTube stream of #1612.
  //
  // #1684: a live canvas change used to rebuild this on the encode thread (~50 ms,
  // 3 Program frames, 6 under a render stall), leaving a hole in the stream's
  // frame grid. Now the device half (createInputStage: device calls only, which
  // are free-threaded) is built on a stage builder thread as soon as submit()
  // sees the new size, kept per size (a switch back is instant), and the encode
  // thread only applies it (applyInputStage: a few context calls). Any slot
  // missed meanwhile is encoded as an explicit, counted repeat.
  struct InputStage {
    int width = 0;
    int height = 0;
    ComPtr<ID3D11VideoProcessorEnumerator> enumerator;
    ComPtr<ID3D11VideoProcessor> processor;
    ComPtr<ID3D11Texture2D> bgra;
    double buildMs = 0;
  };
  using StageKey = std::pair<int, int>;
  static constexpr size_t kMaxCachedStages = 3;  // e.g. 1080p, 1440p and 4K Program for one encoder

  // Device calls only (any thread). Null with `failure` set when the device cannot.
  static std::shared_ptr<InputStage> createInputStage(ID3D11Device* device, ID3D11VideoDevice* videoDevice, int width,
                                                      int height, int outWidth, int outHeight, const char*& failure) {
    const auto started = std::chrono::steady_clock::now();
    failure = nullptr;
    if (width <= 0 || height <= 0) { failure = "video-processor-input-size"; return nullptr; }
    auto stage = std::make_shared<InputStage>();
    stage->width = width;
    stage->height = height;
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc{};
    desc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    desc.InputWidth = static_cast<UINT>(width);
    desc.InputHeight = static_cast<UINT>(height);
    desc.OutputWidth = static_cast<UINT>(outWidth);
    desc.OutputHeight = static_cast<UINT>(outHeight);
    desc.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    if (FAILED(videoDevice->CreateVideoProcessorEnumerator(&desc, &stage->enumerator))) {
      failure = "video-processor-enum";
      return nullptr;
    }
    if (FAILED(videoDevice->CreateVideoProcessor(stage->enumerator.Get(), 0, &stage->processor))) {
      failure = "video-processor";
      return nullptr;
    }
    // Private copy of the compositor's shared BGRA. The keyed mutex must be
    // released before the video-processor blit: holding it for the blit makes
    // the exporter drop every newer frame (its unreported consumer-busy path)
    // for as long as this conversion runs.
    D3D11_TEXTURE2D_DESC bgra{};
    bgra.Width = static_cast<UINT>(width);
    bgra.Height = static_cast<UINT>(height);
    bgra.MipLevels = 1;
    bgra.ArraySize = 1;
    bgra.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    bgra.SampleDesc.Count = 1;
    bgra.Usage = D3D11_USAGE_DEFAULT;
    bgra.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    if (FAILED(device->CreateTexture2D(&bgra, nullptr, &stage->bgra))) {
      failure = "bgra-source";
      return nullptr;
    }
    stage->buildMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    return stage;
  }

  // Encode thread (or start(), before it runs): make `stage` the input stage.
  // Context calls only - colour spaces and rectangles, no allocation.
  void applyInputStage(const InputStage& stage) {
    videoProcessorEnum_ = stage.enumerator;
    videoProcessor_ = stage.processor;
    bgraSource_ = stage.bgra;
    {
      // Every codec (#1452): full-range R'G'B' in, BT.709 limited Y'CbCr out,
      // the same conversion as the compositor's NV12 tap (Bt709Limited.h).
      D3D11_VIDEO_PROCESSOR_COLOR_SPACE inputColor{};
      inputColor.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
      videoContext_->VideoProcessorSetStreamColorSpace(videoProcessor_.Get(), 0, &inputColor);
      D3D11_VIDEO_PROCESSOR_COLOR_SPACE outputColor{};
      outputColor.YCbCr_Matrix = 1;  // BT.709; the D3D11 default is BT.601.
      outputColor.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
      videoContext_->VideoProcessorSetOutputColorSpace(videoProcessor_.Get(), &outputColor);
    }
    {
      // Scale the whole input into the encoded frame, keeping its shape: a
      // Program of another aspect ratio is centred with black bars, never
      // stretched (#1612: every output scales from Program, up or down).
      const auto fit = gpuEncodeFitRect(stage.width, stage.height, config_.width, config_.height);
      RECT source{0, 0, stage.width, stage.height};
      RECT target{fit.x, fit.y, fit.x + fit.width, fit.y + fit.height};
      videoContext_->VideoProcessorSetStreamSourceRect(videoProcessor_.Get(), 0, TRUE, &source);
      videoContext_->VideoProcessorSetStreamDestRect(videoProcessor_.Get(), 0, TRUE, &target);
      RECT whole{0, 0, config_.width, config_.height};
      videoContext_->VideoProcessorSetOutputTargetRect(videoProcessor_.Get(), TRUE, &whole);
      D3D11_VIDEO_COLOR black{};
      black.YCbCr = {16.f / 255.f, 0.5f, 0.5f, 1.f};
      videoContext_->VideoProcessorSetOutputBackgroundColor(videoProcessor_.Get(), TRUE, &black);
    }
    inputWidth_ = stage.width;
    inputHeight_ = stage.height;
  }

  // Caller holds stageMutex_. Most recent first; the oldest beyond the bound goes.
  void rememberStage(const std::shared_ptr<InputStage>& stage) {
    std::erase_if(stages_, [&](const auto& kept) { return kept->width == stage->width && kept->height == stage->height; });
    stages_.insert(stages_.begin(), stage);
    if (stages_.size() > kMaxCachedStages) stages_.pop_back();
  }

  // Caller holds stageMutex_. A finished build joins the cache (or records why it failed).
  void collectFinishedBuildLocked() {
    if (!stageBuild_.valid() || stageBuild_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    auto result = stageBuild_.get();
    if (result.stage) {
      rememberStage(result.stage);
      ::corevideo::core::nativeLogf("[gpu-encode] input stage for %dx%d built off the encode thread in %.1f ms\n",
                                    result.stage->width, result.stage->height, result.stage->buildMs);
    } else {
      stageFailures_[stageBuildKey_] = result.failure ? result.failure : "input-stage";
    }
    stageBuildKey_ = {0, 0};
  }

  // Any thread: start building the input stage for `width` x `height` unless it is
  // cached, building, or failed. One build at a time.
  void requestInputStage(int width, int height) {
    const StageKey key{width, height};
    std::lock_guard<std::mutex> lock(stageMutex_);
    if (!running_.load() || !device_ || !videoDevice_) return;  // running_ first: stop() resets the device
    collectFinishedBuildLocked();
    if (stageBuildKey_ == key || stageFailures_.count(key)) return;
    for (const auto& kept : stages_)
      if (kept->width == width && kept->height == height) return;
    if (stageBuild_.valid()) return;  // another size is building; the encode thread asks again
    stageBuildKey_ = key;
    ComPtr<ID3D11Device> device = device_;
    ComPtr<ID3D11VideoDevice> videoDevice = videoDevice_;
    const int outWidth = config_.width, outHeight = config_.height;
    stageBuild_ = std::async(std::launch::async, [device, videoDevice, width, height, outWidth, outHeight] {
      StageBuildResult result;
      result.stage = createInputStage(device.Get(), videoDevice.Get(), width, height, outWidth, outHeight, result.failure);
      return result;
    });
  }

  enum class StageSwitch { Ready, Pending, Failed };

  // Encode thread: switch to the input stage for `width` x `height` if it is ready.
  // Pending while it builds (the slot is held; the next picture fills the gap with
  // counted repeats); Failed when the device cannot process that size.
  StageSwitch switchInputStage(int width, int height, const char*& failure) {
    std::shared_ptr<InputStage> stage;
    {
      std::lock_guard<std::mutex> lock(stageMutex_);
      collectFinishedBuildLocked();
      if (auto failed = stageFailures_.find({width, height}); failed != stageFailures_.end()) {
        failure = failed->second;
        return StageSwitch::Failed;
      }
      for (const auto& kept : stages_)
        if (kept->width == width && kept->height == height) stage = kept;
    }
    if (!stage) {
      requestInputStage(width, height);
      return StageSwitch::Pending;
    }
    applyInputStage(*stage);
    return StageSwitch::Ready;
  }

  // Open (and cache) the compositor's keyed-mutex BGRA shared texture by handle.
  bool ensureOpened(const std::string& hex) {
    if (openedTexture_ && openedHandleHex_ == hex && !stageSwitchPending_) return true;
    if (!(openedTexture_ && openedHandleHex_ == hex)) {
      openedTexture_.Reset();
      openedMutex_.Reset();
      openedHandleHex_.clear();
      HANDLE handle = handleFromHex(hex);
      if (!handle) return false;
      if (FAILED(device_->OpenSharedResource(handle, IID_PPV_ARGS(&openedTexture_))) || !openedTexture_) {
        return false;
      }
      openedTexture_.As(&openedMutex_);
      openedHandleHex_ = hex;
    }
    // ONLY for a session that declared its source size (sourceWidth/Height:
    // the multiview output, WHIP). Such a session's texture can never
    // legitimately change size, so a mismatch is unrecoverable: logged once,
    // the encoder goes unhealthy, submit() fails and the owner restarts it.
    // A shipping Program stream (no declared source) keeps main's behaviour
    // exactly: during a Program resolution change the encoder texture can
    // change size before the sender's size-change restart, and in that
    // window it encodes stale pixels rather than failing (review of #1473).
    D3D11_TEXTURE2D_DESC opened{};
    openedTexture_->GetDesc(&opened);
    const bool declaredSource = config_.sourceWidth > 0 || config_.sourceHeight > 0;
    if (declaredSource &&
        (opened.Width != static_cast<UINT>(sourceWidth()) || opened.Height != static_cast<UINT>(sourceHeight()))) {
      ::corevideo::core::nativeLogf("[gpu-encode] shared texture %ux%u does not match the configured source %dx%d; "
          "encoder unhealthy -> supervisor\n", opened.Width, opened.Height, sourceWidth(), sourceHeight());
      openedTexture_.Reset();
      openedMutex_.Reset();
      openedHandleHex_.clear();
      healthy_.store(false);
      return false;
    }
    // A Program stream (no declared source) reads the Program-sized encoder
    // texture, whatever size Program renders: the canvas can change live, and
    // the stream's own render size is independent of it (#1612). Rebuild the
    // input stage for the new size and keep encoding at the configured size.
    // A size this device cannot process is unrecoverable for this session:
    // unhealthy, so submit() fails and the supervisor restarts the sender -
    // never a silent black encode.
    stageSwitchPending_ = false;
    if (!declaredSource &&
        (static_cast<int>(opened.Width) != inputWidth_ || static_cast<int>(opened.Height) != inputHeight_)) {
      const int fromWidth = inputWidth_, fromHeight = inputHeight_;
      const char* failure = nullptr;
      switch (switchInputStage(static_cast<int>(opened.Width), static_cast<int>(opened.Height), failure)) {
        case StageSwitch::Failed:
          ::corevideo::core::nativeLogf("[gpu-encode] Program texture %ux%u cannot be scaled to %dx%d (%s); "
              "encoder unhealthy -> supervisor\n", opened.Width, opened.Height, config_.width, config_.height, failure);
          openedTexture_.Reset();
          openedMutex_.Reset();
          openedHandleHex_.clear();
          healthy_.store(false);
          return false;
        case StageSwitch::Pending:
          stageSwitchPending_ = true;  // not a failure: held until the stage is built
          return false;
        case StageSwitch::Ready:
          break;
      }
      ::corevideo::core::nativeLogf("[gpu-encode] Program %dx%d -> %ux%u; scaling to the encoded %dx%d\n",
          fromWidth, fromHeight, opened.Width, opened.Height, config_.width, config_.height);
    }
    return true;
  }

  // BGRA (shared) -> NV12 (encode target) on the GPU via the driver's video
  // processor. Acquires the keyed mutex (key 1) held by the producer, then releases
  // key 0 for it to continue rendering.
  bool convertToNv12(const std::string& hex, const std::shared_ptr<std::atomic<int64_t>>& published, int64_t& frameNumber,
                     int64_t gridSlotOffset = 0) {
    const auto openStarted = std::chrono::steady_clock::now();
    const bool opened = ensureOpened(hex);
    noteInputStep(openStarted);  // #1684: opening / switching the input stage, never the producer wait
    if (!opened || !openedMutex_ || !bgraSource_) return false;
    // Wait up to ~2 frame periods for the producer (the 60Hz render thread) to
    // release key 1. A 4ms wait missed the 16ms production cadence on almost
    // every frame, so most converts timed out, wasted the MFT's input slot and
    // starved the encoder to ~2fps. Bounded so stop() is never blocked for long.
    if (openedMutex_->AcquireSync(1, 34) != S_OK) return false;
    if (published) frameNumber = published->load(std::memory_order_acquire);
    frameNumber += gridSlotOffset * programStride();  // #1684 / #538: the delivery grid's number for this picture
    // #1684: a gap before this picture is filled with repeats of the PREVIOUS
    // one, so keep it before the blit overwrites nv12_ (GPU-ordered copy).
    if (haveEncodedPicture_ &&
        programRepeatPlan(lastEncodedProgramFrame_, frameNumber, programStride(), maxRepeatsPerGap()).repeats > 0)
      context_->CopyResource(repeatNv12_.Get(), nv12_.Get());
    // Copy out and hand the key back before the blit. VideoProcessorBlt can
    // sit on a busy GPU for a whole frame period; the exporter's publish is
    // non-blocking and previously discarded those frames with no counter the
    // sender reports.
    context_->CopyResource(bgraSource_.Get(), openedTexture_.Get());
    openedMutex_->ReleaseSync(0);
    // #1679: a Program picture is in. bgraSource_ always matches the opened
    // texture's size (buildInputStage, #1612), so this copy is a real one.
    programPicturesTaken_.fetch_add(1, std::memory_order_relaxed);
    bool ok = false;
    do {
      D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd{};
      ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
      ivd.Texture2D.MipSlice = 0;
      ComPtr<ID3D11VideoProcessorInputView> inView;
      if (FAILED(videoDevice_->CreateVideoProcessorInputView(bgraSource_.Get(),
                                                             videoProcessorEnum_.Get(), &ivd, &inView))) {
        break;
      }
      D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd{};
      ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
      ovd.Texture2D.MipSlice = 0;
      ComPtr<ID3D11VideoProcessorOutputView> outView;
      if (FAILED(videoDevice_->CreateVideoProcessorOutputView(nv12_.Get(), videoProcessorEnum_.Get(),
                                                             &ovd, &outView))) {
        break;
      }
      D3D11_VIDEO_PROCESSOR_STREAM stream{};
      stream.Enable = TRUE;
      stream.pInputSurface = inView.Get();
      ok = SUCCEEDED(videoContext_->VideoProcessorBlt(videoProcessor_.Get(), outView.Get(), 0, 1, &stream));
    } while (false);
    return ok;
  }

  // Feed the NV12 encode target to the MFT as a D3D-backed sample.
  bool processInput(int64_t frameNumber, ID3D11Texture2D* picture = nullptr) {
    ComPtr<IMFMediaBuffer> buffer;
    if (FAILED(MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), picture ? picture : nv12_.Get(), 0, FALSE,
                                         &buffer))) {
      return false;
    }
    ComPtr<IMF2DBuffer2> b2d;
    if (SUCCEEDED(buffer.As(&b2d))) {
      DWORD len = 0;
      if (SUCCEEDED(b2d->GetContiguousLength(&len))) buffer->SetCurrentLength(len);
    }
    ComPtr<IMFSample> sample;
    if (FAILED(MFCreateSample(&sample))) return false;
    sample->AddBuffer(buffer.Get());
    const LONGLONG hns = static_cast<LONGLONG>(frameNumber) * 10000000LL / (std::max)(1, config_.fps);
    sample->SetSampleTime(hns);
    sample->SetSampleDuration(10000000LL / (std::max)(1, config_.fps));
    if (const int kbps = pendingBitrateKbps_.exchange(0); kbps > 0) {
      ComPtr<ICodecAPI> rateApi;
      VARIANT mean;
      VariantInit(&mean);
      mean.vt = VT_UI4;
      mean.ulVal = static_cast<UINT32>(kbps) * 1000u;
      const HRESULT hr = SUCCEEDED(encoder_.As(&rateApi)) && rateApi
          ? rateApi->SetValue(&CODECAPI_AVEncCommonMeanBitRate, &mean) : E_NOINTERFACE;
      if (FAILED(hr)) {
        liveBitrateSupported_.store(false);
        ::corevideo::core::nativeLogf("[gpu-encode] %s live bitrate change to %d kbps refused hr=0x%08lX\n",
            config_.codec.c_str(), kbps, static_cast<unsigned long>(hr));
      } else {
        config_.bitrateKbps = kbps;
      }
    }
    if (forceKeyframeRequested_.exchange(false)) {
      ComPtr<ICodecAPI> codecApi;
      VARIANT force;
      VariantInit(&force);
      force.vt = VT_UI4;
      force.ulVal = 1;
      const HRESULT hr = SUCCEEDED(encoder_.As(&codecApi)) && codecApi
          ? codecApi->SetValue(&CODECAPI_AVEncVideoForceKeyFrame, &force) : E_NOINTERFACE;
      if (FAILED(hr)) {
        forceKeyframeSupported_.store(false);
        ::corevideo::core::nativeLogf("[gpu-encode] %s IDR request refused hr=0x%08lX\n",
            config_.codec.c_str(), static_cast<unsigned long>(hr));
      }
    }
    return SUCCEEDED(encoder_->ProcessInput(0, sample.Get(), 0));
  }

  // DRAIN every ready output on each METransformHaveOutput, rather than taking
  // exactly one. A strict generalization: an MFT with only one output ready
  // exits on the first MF_E_TRANSFORM_NEED_MORE_INPUT and behaves exactly as
  // before, so this is correct for any MFT rather than for the ones we happen to
  // have measured. NeedInput credit retention is untouched - that fix is
  // separate and load-bearing.
  //
  // It was written to test the hypothesis that the NVIDIA AV1 Encoder MFT queues
  // several outputs per event and was therefore being starved by a one-per-event
  // reader. THAT HYPOTHESIS IS FALSE, measured 2026-09-20 on this rig (RTX 4090,
  // driver 616.92) by the counter below: over a 30 s 1080p60 AV1 stream the MFT
  // reported events=1260 samples=1260 mean=1.00 max-per-event=1. Exactly one
  // output per event, so the drain changes nothing for AV1 and the ~18.4 kbit/s
  // AV1 stall has some other cause. The drain stays because it is correct; do
  // not read it as a fix for that stall.
  // Returns how many samples this event actually yielded.
  int drainOutput() {
    int produced_count = 0;
    for (;;) {
      MFT_OUTPUT_STREAM_INFO info{};
      encoder_->GetOutputStreamInfo(0, &info);
      MFT_OUTPUT_DATA_BUFFER out{};
      ComPtr<IMFSample> sample;
      const bool mftAllocates =
          (info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
      if (!mftAllocates) {
        if (FAILED(MFCreateSample(&sample))) return produced_count;
        ComPtr<IMFMediaBuffer> buf;
        MFCreateMemoryBuffer((std::max<DWORD>)(info.cbSize, 1u << 20), &buf);
        sample->AddBuffer(buf.Get());
        out.pSample = sample.Get();
      }
      DWORD status = 0;
      HRESULT hr = encoder_->ProcessOutput(0, 1, &out, &status);
      if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return produced_count;
      if (FAILED(hr)) return produced_count;
      ComPtr<IMFSample> produced;
      if (mftAllocates) produced.Attach(out.pSample);
      else produced = sample;
      if (out.pEvents) out.pEvents->Release();
      if (!produced) return produced_count;
      emit(produced.Get());
      ++produced_count;
    }
  }

  // #1684 / #538: this session's grid offset for a submitted frame (ONE grid for
  // every destination sharing this encoder). Logs each move once.
  int64_t sessionGridOffset(const GpuVideoEncoderFrame& frame) {
    gridClock_.observe(frame.frameNumber, frame.deliveryTimeline100ns, (std::max)(1, config_.fps));
    const int64_t offset = gridClock_.offsetFor(frame.frameNumber, (std::max)(1, config_.fps));
    if (offset != loggedGridOffset_) {
      ::corevideo::core::nativeLogf(
          "[gpu-encode] session delivery grid moved %s%lld slot(s) at frame %lld (offset now %lld); %s (counted)\n",
          offset > loggedGridOffset_ ? "+" : "", static_cast<long long>(offset - loggedGridOffset_),
          static_cast<long long>(frame.frameNumber), static_cast<long long>(offset),
          offset > loggedGridOffset_ ? "the slots become repeats" : "pictures on encoded slots are absorbed");
      loggedGridOffset_ = offset;
    }
    return offset;
  }

  // #1684 diagnostic: the longest time the encode thread spent opening a Program
  // texture or switching its input stage (not waiting for the producer).
  void noteInputStep(std::chrono::steady_clock::time_point started) {
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count();
    if (us > longestInputStepUs_.load(std::memory_order_relaxed)) longestInputStepUs_.store(us, std::memory_order_relaxed);
  }

  // One bounded, quotable line saying how many samples each HaveOutput event
  // actually yields, so "one output per event" is never assumed again for a new
  // MFT. Encode-thread only; no lock needed.
  void noteDrain(int samples) {
    ++drainEvents_;
    drainSamples_ += static_cast<uint64_t>(samples);
    if (samples > drainMaxPerEvent_) drainMaxPerEvent_ = samples;
    if (drainSamples_ >= drainLogNextAt_) {
      drainLogNextAt_ = drainSamples_ + 600;
      ::corevideo::core::nativeLogf(
          "[gpu-encode] %s output drain: events=%llu samples=%llu mean=%.2f max-per-event=%d\n",
          config_.codec.c_str(), static_cast<unsigned long long>(drainEvents_),
          static_cast<unsigned long long>(drainSamples_),
          drainEvents_ ? static_cast<double>(drainSamples_) / static_cast<double>(drainEvents_) : 0.0,
          drainMaxPerEvent_);
    }
  }

  void emit(IMFSample* sample) {
    ComPtr<IMFMediaBuffer> buffer;
    if (FAILED(sample->ConvertToContiguousBuffer(&buffer)) || !buffer) return;
    BYTE* data = nullptr;
    DWORD len = 0;
    if (FAILED(buffer->Lock(&data, nullptr, &len))) return;
    UINT32 clean = 0;
    sample->GetUINT32(MFSampleExtension_CleanPoint, &clean);
    LONGLONG hns = 0;
    const bool hasTime = SUCCEEDED(sample->GetSampleTime(&hns));
    LONGLONG duration = 0, dts = hns;
    sample->GetSampleDuration(&duration);
    UINT64 decodeTime = 0;
    if (SUCCEEDED(sample->GetUINT64(MFSampleExtension_DecodeTimestamp, &decodeTime)))
      dts = static_cast<LONGLONG>(decodeTime);
    GpuEncodedChunk chunk{};
    chunk.data = data;
    chunk.size = len;
    chunk.keyframe = clean != 0;
    chunk.frameNumber = hns * (std::max)(1, config_.fps) / 10000000LL;
    chunk.pts100ns = hns;
    chunk.dts100ns = dts;
    chunk.duration100ns = duration;
    chunk.timingValid = hasTime;
    if (!firstEmitLogged_) {
      firstEmitLogged_ = true;
      ::corevideo::core::nativeLogf("[gpu-encode] first output chunk size=%zu keyframe=%d\n", chunk.size,
                                   chunk.keyframe ? 1 : 0);
    }
    // #597 Task 8, Step 3b - THE PARAMETER-SET EVIDENCE.
    //
    // Lever B (StreamBackpressurePolicy's GOP-tail discard) drops every chunk
    // ahead of the first keyframe in the outgoing queue. That is safe ONLY if
    // each CleanPoint sample is a SELF-CONTAINED IDR carrying its own
    // VPS/SPS/PPS in band. Nothing in this tree configures sequence-header
    // repetition, so "does this MFT ever emit the parameter sets as a SEPARATE
    // non-CleanPoint sample just before the IDR?" cannot be settled by reading
    // code - only by looking at real chunks off the real hardware encoder.
    // This trace is how the acceptance gate looks, for h264 and for hevc.
    //
    // Deliberately env-gated and BOUNDED: it is a diagnostic, not telemetry,
    // and a per-chunk NAL walk has no business on a live show's hot path.
    // COREVIDEO_GPU_ENCODE_CHUNK_TRACE=<n> traces the first n chunks.
    if (chunkTraceRemaining_ > 0) {
      --chunkTraceRemaining_;
      char nals[256];
      describeAnnexBNalTypes(chunk.data, chunk.size, config_.codec, nals, sizeof(nals));
      ::corevideo::core::nativeLogf(
          "[gpu-encode] chunk-trace #%d codec=%s size=%zu keyframe=%d nal=%s\n",
          chunkTraceIndex_++, config_.codec.c_str(), chunk.size, chunk.keyframe ? 1 : 0, nals);
    }
    if (sink_) sink_(chunk);
    buffer->Unlock();
  }

  void encodeLoop() {
    // #1629: this is a deadline-bearing video worker. The producer publishes the
    // shared texture once per output frame and never waits for us (its key-0
    // acquire is non-blocking), so an encode thread the scheduler parks for more
    // than one frame period misses a publication: the stream/recording holds the
    // previous picture over it (counted, skippedProgramFrames) while the render
    // thread kept time. Measured on a loaded
    // box (full native suite alongside): 599/600 chunks at 60 fps with zero missed
    // production slots. Same MMCSS registration as the program render, delivery
    // and monitor owners; constructed and reverted on this thread.
    core::ScopedVideoScheduling scheduling("gpu-encode");
    while (running_.load()) {
      ComPtr<IMFMediaEvent> event;
      // Do not block in the MFT event queue during stop. Join this client
      // worker before ShutdownObject, so it never calls an already shut MFT.
      HRESULT hr = eventGen_->GetEvent(MF_EVENT_FLAG_NO_WAIT, &event);
      if (FAILED(hr) || !event) {
        if (!running_.load()) break;
        std::unique_lock<std::mutex> lock(queueMutex_);
        queueCv_.wait_for(lock, std::chrono::milliseconds(1), [&] { return !running_.load(); });
        continue;
      }
      MediaEventType type = MEUnknown;
      event->GetType(&type);
      if (type == METransformNeedInput) {
        // A NeedInput event grants an input credit; a missing texture or mutex
        // timeout does not consume it. Retain it until ProcessInput succeeds.
        // Dropping credits eventually starves an async MFT permanently.
        // #1684: repeats of the previous picture for missed slots, then the new
        // picture they precede, each on its own input credit and its own time.
        if (repeatsPending_ > 0 || holdingNewPicture_) {
          const bool repeat = repeatsPending_ > 0;
          const int64_t at = repeat ? repeatNextFrame_ : heldNewFrame_;
          if (!processInput(at, repeat ? repeatNv12_.Get() : nullptr)) {
            ::corevideo::core::nativeLogf("[gpu-encode] ProcessInput failed on a %s; encoder unhealthy\n",
                                          repeat ? "repeated picture" : "picture after repeats");
            healthy_.store(false);
            return;
          }
          if (repeat) {
            --repeatsPending_;
            repeatNextFrame_ += programStride();
          } else {
            holdingNewPicture_ = false;
          }
          continue;  // this input credit was consumed
        }
        while (running_.load()) {
          std::string handle;
          int64_t frameNumber = 0;
          std::shared_ptr<std::atomic<int64_t>> published;
          int64_t gridSlotOffset = 0;
          bool have = false;
          {
            std::unique_lock<std::mutex> lock(queueMutex_);
            // Only wait during startup, before the first frame ever arrives. Once we
            // have a handle we take the latest immediately: the per-NeedInput wait
            // used to serialize with the mutex wait (~20ms + ~16ms) and halved the
            // encode rate to ~30fps. The keyed mutex does the pacing.
            if (!haveHandle_) {
              queueCv_.wait_for(lock, std::chrono::milliseconds(20),
                                [this] { return haveHandle_ || !running_.load(); });
            }
            if (haveHandle_) {
              handle = latestHandle_;
              frameNumber = latestFrameNumber_;
              published = latestPublishedFrameNumber_;
              gridSlotOffset = latestGridSlotOffset_;
              have = true;
            }
          }
          if (!running_.load()) break;
          if (have) {
            if (convertToNv12(handle, published, frameNumber, gridSlotOffset)) {
              // #1684 / #538: the grid decision (GpuVideoEncoder.h, unit-tested):
              // a picture on a slot already encoded (the grid moved back) is
              // absorbed (counted) and the credit kept; else the missed slots
              // before it become repeats.
              const auto decision = programGridDecision(haveEncodedPicture_ ? lastEncodedProgramFrame_ : 0, frameNumber,
                                                        programStride(), haveEncodedPicture_ ? maxRepeatsPerGap() : 0);
              if (decision.absorb) {
                absorbedProgramFrames_.fetch_add(1, std::memory_order_relaxed);
                ::corevideo::core::nativeLogf("[gpu-encode] absorbed Program frame %lld: its slot was already encoded "
                    "(the delivery grid moved back; A/V offset returns to 0)\n", static_cast<long long>(frameNumber));
                continue;
              }
              const auto plan = noteEncodedProgramFrame(frameNumber, decision.plan);
              haveEncodedPicture_ = true;
              if (plan.repeats > 0) {
                // This credit takes the first repeat; the rest and then the new
                // picture (already in nv12_) take the next credits, in order.
                repeatsPending_ = plan.repeats - 1;
                repeatNextFrame_ = plan.firstRepeatFrame + programStride();
                holdingNewPicture_ = true;
                heldNewFrame_ = frameNumber;
                if (!processInput(plan.firstRepeatFrame, repeatNv12_.Get())) {
                  ::corevideo::core::nativeLogf("[gpu-encode] ProcessInput failed on a repeated picture; encoder unhealthy\n");
                  healthy_.store(false);
                  return;
                }
                break;  // this input credit was consumed by the first repeat
              }
              if (!processInput(frameNumber)) {
                const HRESULT removed = deviceRemovedReason();
                if (removed != S_OK) {
                  ::corevideo::core::nativeLogf(
                      "[gpu-encode] device lost (0x%08lx) during encode; encoder unhealthy -> supervisor\n",
                      static_cast<unsigned long>(removed));
                } else {
                  ::corevideo::core::nativeLogf("[gpu-encode] ProcessInput failed; encoder unhealthy\n");
                }
                healthy_.store(false);
                return;
              }
              break;  // this input credit was consumed by ProcessInput
            } else if (const HRESULT removed = deviceRemovedReason(); removed != S_OK) {
              // A failed BGRA->NV12 blit with a removed device is a device loss, not
              // a transient miss: retire so submit() fails and the supervisor restarts
              // the sender, which re-decides the encode path against the new device.
              ::corevideo::core::nativeLogf(
                  "[gpu-encode] device lost (0x%08lx) during convert; encoder unhealthy -> supervisor\n",
                  static_cast<unsigned long>(removed));
              healthy_.store(false);
              return;
            }
            if (!healthy_.load()) return;  // e.g. a shared texture of the wrong size
            // A stage for a new Program size still building (#1684): the credit is
            // kept; the slots missed meanwhile become counted repeats.
            // An invalid/stale handle can fail before AcquireSync has waited.
            // Bound retry CPU usage until the producer publishes a usable one.
            std::unique_lock<std::mutex> retryLock(queueMutex_);
            queueCv_.wait_for(retryLock, std::chrono::milliseconds(2),
                              [this] { return !running_.load(); });
          }
        }
      } else if (type == METransformHaveOutput) {
        noteDrain(drainOutput());
      }
    }
  }

  GpuVideoEncoderConfig config_{};
  GpuEncodedChunkSink sink_;
  std::shared_ptr<std::atomic<int64_t>> latestPublishedFrameNumber_;
  std::atomic<bool> running_{false};
  std::atomic<bool> healthy_{false};
  std::atomic<bool> forceKeyframeRequested_{false};
  std::atomic<bool> forceKeyframeSupported_{true};
  std::atomic<int> pendingBitrateKbps_{0};
  std::atomic<bool> liveBitrateSupported_{true};
  bool streaming_ = false;  // BEGIN_STREAMING sent to encoder_
  std::string lastFailure_;
  HRESULT lastFailureHr_ = S_OK;
  bool capacityLeaseActive_ = false;
  bool firstEmitLogged_ = false;
  // #597 Task 8 Step 3b: bounded, env-gated parameter-set trace (see emit()).
  int chunkTraceRemaining_ = chunkTraceBudgetFromEnv();
  int chunkTraceIndex_ = 0;
  // Output-drain accounting (encode thread only).
  uint64_t drainEvents_ = 0;
  uint64_t drainSamples_ = 0;
  uint64_t drainLogNextAt_ = 60;
  int drainMaxPerEvent_ = 0;

  ComPtr<ID3D11Device> device_;
  ComPtr<ID3D11DeviceContext> context_;
  ComPtr<IMFDXGIDeviceManager> deviceManager_;
  ComPtr<IMFTransform> encoder_;
  ComPtr<IMFActivate> activation_;
  ComPtr<IMFMediaEventGenerator> eventGen_;
  ComPtr<ID3D11VideoDevice> videoDevice_;
  ComPtr<ID3D11VideoContext> videoContext_;
  ComPtr<ID3D11VideoProcessorEnumerator> videoProcessorEnum_;
  ComPtr<ID3D11VideoProcessor> videoProcessor_;
  ComPtr<ID3D11Texture2D> nv12_;
  ComPtr<ID3D11Texture2D> bgraSource_;
  std::atomic<uint64_t> skippedProgramFrames_{0};
  std::atomic<uint64_t> repeatedProgramFrames_{0};  // #1684
  std::atomic<uint64_t> absorbedProgramFrames_{0};  // #1684 / #538
  std::atomic<int64_t> longestInputStepUs_{0};      // #1684 diagnostic
  std::atomic<int64_t> programPicturesTaken_{0};  // #1679
  int64_t lastEncodedProgramFrame_ = 0;  // encode thread
  // #1684, encode thread: explicit repeats of missed slots, then the held new picture.
  ComPtr<ID3D11Texture2D> repeatNv12_;
  bool haveEncodedPicture_ = false;
  int64_t repeatsPending_ = 0;
  int64_t repeatNextFrame_ = 0;
  bool holdingNewPicture_ = false;
  int64_t heldNewFrame_ = 0;
  bool stageSwitchPending_ = false;
  // #1684: input stages per Program size, and the one building (stageMutex_).
  struct StageBuildResult {
    std::shared_ptr<InputStage> stage;
    const char* failure = nullptr;
  };
  std::mutex stageMutex_;
  std::vector<std::shared_ptr<InputStage>> stages_;
  std::future<StageBuildResult> stageBuild_;
  StageKey stageBuildKey_{0, 0};
  std::map<StageKey, const char*> stageFailures_;
  int inputWidth_ = 0;   // bgraSource_ and the video processor's input (encode thread)
  int inputHeight_ = 0;
  ComPtr<ID3D11Texture2D> openedTexture_;
  ComPtr<IDXGIKeyedMutex> openedMutex_;
  std::string openedHandleHex_;

  std::thread thread_;
  std::mutex queueMutex_;
  std::condition_variable queueCv_;
  std::string latestHandle_;
  int64_t latestFrameNumber_ = 0;
  int64_t latestGridSlotOffset_ = 0;  // #1684 / #538 (queueMutex_)
  ProgramGridClock gridClock_;        // #1684 / #538: this session's one delivery grid
  int64_t loggedGridOffset_ = 0;      // (queueMutex_)
  bool haveHandle_ = false;
};

}  // namespace

unsigned int mediaFoundationRateControlMode(std::string_view rateControl) {
  // "vbr" is peak-CONSTRAINED, not unconstrained: the product's vbr already
  // means "a target with a ceiling" everywhere else (RtmpFfmpegArgs sets
  // -maxrate to 1.5x the target), and an unconstrained VBR encoder on a live
  // uplink is the same class of surprise #601 is about.
  if (rateControl == "vbr") {
    return static_cast<unsigned int>(eAVEncCommonRateControlMode_PeakConstrainedVBR);
  }
  return static_cast<unsigned int>(eAVEncCommonRateControlMode_CBR);
}

unsigned int mediaFoundationPeakBitrateBps(std::string_view rateControl, int bitrateKbps) {
  const long long kbps = bitrateKbps > 0 ? bitrateKbps : 1;
  const long long peakBps = kbps * (rateControl == "vbr" ? 1500 : 1000);
  return static_cast<unsigned int>((std::min)(peakBps,
      static_cast<long long>((std::numeric_limits<unsigned int>::max)())));
}

bool mediaFoundationHardwareEncoderAvailable(int width, int height, int fps) {
  if (width <= 0 || height <= 0 || fps <= 0) return false;
  const auto capacity =
      EncoderCapacityCache::instance().lookup(EncoderProbeKey{"h264", width, height, fps});
  return capacity.probed && capacity.hardwareAvailable && capacity.hardwareSessionCeiling > 0;
}

std::unique_ptr<GpuVideoEncoder> createMediaFoundationGpuVideoEncoder() {
  return std::make_unique<MediaFoundationGpuVideoEncoderImpl>();
}

}  // namespace corevideo::modules

#else  // !_WIN32

namespace corevideo::modules {
bool mediaFoundationHardwareEncoderAvailable(int, int, int) { return false; }
std::unique_ptr<GpuVideoEncoder> createMediaFoundationGpuVideoEncoder() { return nullptr; }
}  // namespace corevideo::modules

#endif
