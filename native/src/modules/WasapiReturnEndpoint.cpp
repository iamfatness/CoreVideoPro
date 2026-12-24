// WASAPI render endpoint for an audio return device output (#1538 spec §6.2, docs/reference/audio-returns.md).
//
// Event-driven. Exclusive mode first (48 kHz stereo: float32, then 32-bit, 24-in-32 and 16-bit PCM), so the
// interface plays CVP's samples untouched; when the device refuses exclusive (in use, or its format differs) it falls
// back to shared mode with the engine's converter (AUTOCONVERTPCM), still 48 kHz float stereo on our side. Runs only on
// the output's own thread (AudioReturnDeviceOutput), with MMCSS "Pro Audio". A device that disappears returns false
// from writableFrames/write and the output retries. Never used by tests (they inject a fake endpoint).

#include "modules/AudioReturnDeviceOutput.h"

#if defined(_WIN32) && defined(COREVIDEO_WITH_WASAPI_MONITOR) && COREVIDEO_WITH_WASAPI_MONITOR

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <propkeydef.h>
#include <functiondiscoverykeys_devpkey.h>
#include <propidl.h>
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>
#pragma comment(lib, "avrt")

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace corevideo::modules {
namespace {

template <typename T>
void release(T*& pointer) {
  if (pointer != nullptr) {
    pointer->Release();
    pointer = nullptr;
  }
}

std::string narrow(const wchar_t* wide) {
  if (wide == nullptr) return {};
  const int needed = ::WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
  if (needed <= 1) return {};
  std::string out(static_cast<size_t>(needed), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), needed, nullptr, nullptr);
  out.pop_back();
  return out;
}

std::string hex(HRESULT hr) {
  char text[16];
  std::snprintf(text, sizeof(text), "0x%08lX", static_cast<unsigned long>(hr));
  return text;
}

std::string friendlyName(IMMDevice* device) {
  IPropertyStore* store = nullptr;
  std::string name;
  if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &store)) && store != nullptr) {
    PROPVARIANT value;
    ::PropVariantInit(&value);
    if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &value)) && value.vt == VT_LPWSTR) name = narrow(value.pwszVal);
    ::PropVariantClear(&value);
  }
  release(store);
  return name;
}

std::string lower(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

// The endpoint id as the shell stores it (a WinRT device path carries the MMDevice id after "mmdevapi#").
std::string normalizedId(std::string value) {
  value = lower(std::move(value));
  const auto marker = value.find("mmdevapi#");
  if (marker == std::string::npos) return value;
  const auto start = marker + 9;
  const auto end = value.find('#', start);
  return value.substr(start, end == std::string::npos ? std::string::npos : end - start);
}

WAVEFORMATEXTENSIBLE stereoFormat(bool isFloat, WORD containerBits, WORD validBits) {
  WAVEFORMATEXTENSIBLE format{};
  format.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
  format.Format.nChannels = 2;
  format.Format.nSamplesPerSec = 48000;
  format.Format.wBitsPerSample = containerBits;
  format.Format.nBlockAlign = static_cast<WORD>(2 * containerBits / 8);
  format.Format.nAvgBytesPerSec = 48000 * format.Format.nBlockAlign;
  format.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
  format.Samples.wValidBitsPerSample = validBits;
  format.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
  format.SubFormat = isFloat ? KSDATAFORMAT_SUBTYPE_IEEE_FLOAT : KSDATAFORMAT_SUBTYPE_PCM;
  return format;
}

class WasapiReturnEndpoint final : public IAudioRenderEndpoint {
 public:
  ~WasapiReturnEndpoint() override { close(); }

  bool open(const std::string& deviceId, AudioRenderFormat& format, std::string& error) override {
    close();
    const HRESULT comHr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    comInitialized_ = SUCCEEDED(comHr);
    DWORD taskIndex = 0;
    mmcss_ = ::AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);

    IMMDeviceEnumerator* enumerator = nullptr;
    HRESULT hr = ::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                    reinterpret_cast<void**>(&enumerator));
    if (FAILED(hr) || enumerator == nullptr) {
      error = "Audio devices unavailable (" + hex(hr) + ").";
      return false;
    }
    device_ = find(enumerator, deviceId);
    release(enumerator);
    if (device_ == nullptr) {
      error = "Device not found.";  // never a silent fall back to another device
      return false;
    }
    format.deviceName = friendlyName(device_);

    if (openExclusive(format) || openShared(format, error)) {
      renderClient_ = nullptr;
      hr = client_->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&renderClient_));
      if (FAILED(hr) || renderClient_ == nullptr) {
        error = "The device has no render client (" + hex(hr) + ").";
        close();
        return false;
      }
      // Pre-roll one buffer of silence so the first event does not underrun the device.
      BYTE* data = nullptr;
      if (SUCCEEDED(renderClient_->GetBuffer(bufferFrames_, &data))) renderClient_->ReleaseBuffer(bufferFrames_, AUDCLNT_BUFFERFLAGS_SILENT);
      hr = client_->Start();
      if (FAILED(hr)) {
        error = "The device would not start (" + hex(hr) + ").";
        close();
        return false;
      }
      format.sampleRate = 48000;
      format.bufferFrames = bufferFrames_;
      format.periodFrames = exclusive_ ? bufferFrames_ : periodFrames_;
      format.exclusive = exclusive_;
      return true;
    }
    close();
    return false;
  }

  bool waitForPeriod(int timeoutMs) override {
    return event_ != nullptr && ::WaitForSingleObject(event_, static_cast<DWORD>(timeoutMs)) == WAIT_OBJECT_0;
  }

  bool writableFrames(size_t& frames, std::string& error) override {
    if (client_ == nullptr) {
      error = "The device is closed.";
      return false;
    }
    // GetCurrentPadding also reports a removed device (AUDCLNT_E_DEVICE_INVALIDATED), in both modes.
    UINT32 padding = 0;
    const HRESULT hr = client_->GetCurrentPadding(&padding);
    if (FAILED(hr)) {
      error = hr == AUDCLNT_E_DEVICE_INVALIDATED ? "Device removed." : "The device stopped (" + hex(hr) + ").";
      return false;
    }
    if (exclusive_) {
      frames = bufferFrames_;  // exclusive event mode: one whole buffer per event
      queued_ = bufferFrames_;
      return true;
    }
    queued_ = padding;
    frames = bufferFrames_ > padding ? bufferFrames_ - padding : 0;
    return true;
  }

  size_t queuedFrames() const override { return queued_; }

  bool write(const float* stereo, size_t frames, std::string& error) override {
    BYTE* data = nullptr;
    HRESULT hr = renderClient_->GetBuffer(static_cast<UINT32>(frames), &data);
    if (FAILED(hr) || data == nullptr) {
      error = hr == AUDCLNT_E_DEVICE_INVALIDATED ? "Device removed." : "The device stopped (" + hex(hr) + ").";
      return false;
    }
    convert(stereo, frames, data);
    hr = renderClient_->ReleaseBuffer(static_cast<UINT32>(frames), 0);
    if (FAILED(hr)) {
      error = hr == AUDCLNT_E_DEVICE_INVALIDATED ? "Device removed." : "The device stopped (" + hex(hr) + ").";
      return false;
    }
    return true;
  }

  void close() override {
    if (client_ != nullptr) client_->Stop();
    release(renderClient_);
    release(client_);
    release(device_);
    if (event_ != nullptr) {
      ::CloseHandle(event_);
      event_ = nullptr;
    }
    if (mmcss_ != nullptr) {
      ::AvRevertMmThreadCharacteristics(mmcss_);
      mmcss_ = nullptr;
    }
    if (comInitialized_) {
      ::CoUninitialize();
      comInitialized_ = false;
    }
  }

 private:
  IMMDevice* find(IMMDeviceEnumerator* enumerator, const std::string& deviceId) {
    IMMDeviceCollection* collection = nullptr;
    if (FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &collection)) || collection == nullptr) return nullptr;
    IMMDevice* match = nullptr;
    UINT count = 0;
    collection->GetCount(&count);
    const auto wanted = normalizedId(deviceId);
    for (UINT index = 0; index < count && match == nullptr; ++index) {
      IMMDevice* candidate = nullptr;
      if (FAILED(collection->Item(index, &candidate)) || candidate == nullptr) continue;
      LPWSTR rawId = nullptr;
      bool same = false;
      if (SUCCEEDED(candidate->GetId(&rawId)) && rawId != nullptr) {
        same = normalizedId(narrow(rawId)) == wanted;
        ::CoTaskMemFree(rawId);
      }
      if (same || (!deviceId.empty() && friendlyName(candidate) == deviceId)) {
        match = candidate;
      } else {
        release(candidate);
      }
    }
    release(collection);
    return match;
  }

  bool activate() {
    release(client_);
    return SUCCEEDED(device_->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client_))) &&
           client_ != nullptr;
  }

  bool armEvent() {
    if (event_ == nullptr) event_ = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    return event_ != nullptr && SUCCEEDED(client_->SetEventHandle(event_));
  }

  bool openExclusive(AudioRenderFormat&) {
    struct Candidate { bool isFloat; WORD container; WORD valid; };
    const Candidate candidates[] = {{true, 32, 32}, {false, 32, 32}, {false, 32, 24}, {false, 16, 16}};
    for (const auto& candidate : candidates) {
      if (!activate()) return false;
      auto wanted = stereoFormat(candidate.isFloat, candidate.container, candidate.valid);
      if (client_->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &wanted.Format, nullptr) != S_OK) continue;
      REFERENCE_TIME defaultPeriod = 0, minimumPeriod = 0;
      client_->GetDevicePeriod(&defaultPeriod, &minimumPeriod);
      REFERENCE_TIME period = defaultPeriod > 0 ? defaultPeriod : 100'000;
      HRESULT hr = client_->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, period, period,
                                       &wanted.Format, nullptr);
      if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
        UINT32 aligned = 0;
        client_->GetBufferSize(&aligned);
        period = static_cast<REFERENCE_TIME>(10'000'000.0 * aligned / 48000 + 0.5);
        if (!activate()) return false;
        hr = client_->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, period, period,
                                 &wanted.Format, nullptr);
      }
      if (FAILED(hr) || !armEvent() || FAILED(client_->GetBufferSize(&bufferFrames_)) || bufferFrames_ == 0) continue;
      exclusive_ = true;
      sampleFormat_ = candidate.isFloat ? SampleFormat::Float32 : candidate.container == 16 ? SampleFormat::Int16 : SampleFormat::Int32;
      deviceChannels_ = 2;
      return true;
    }
    return false;
  }

  bool openShared(AudioRenderFormat&, std::string& error) {
    if (!activate()) {
      error = "The device could not be activated.";
      return false;
    }
    auto wanted = stereoFormat(true, 32, 32);
    constexpr REFERENCE_TIME kBuffer = 200'000;  // 20 ms
    const HRESULT hr = client_->Initialize(
        AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
        kBuffer, 0, &wanted.Format, nullptr);
    if (FAILED(hr)) {
      error = hr == AUDCLNT_E_DEVICE_IN_USE ? "Device in use by another app." : "The device refused the stream (" + hex(hr) + ").";
      return false;
    }
    if (!armEvent() || FAILED(client_->GetBufferSize(&bufferFrames_)) || bufferFrames_ == 0) {
      error = "The device has no buffer.";
      return false;
    }
    REFERENCE_TIME defaultPeriod = 0, minimumPeriod = 0;
    client_->GetDevicePeriod(&defaultPeriod, &minimumPeriod);
    periodFrames_ = static_cast<UINT32>(defaultPeriod * 48000 / 10'000'000);
    exclusive_ = false;
    sampleFormat_ = SampleFormat::Float32;
    deviceChannels_ = 2;
    return true;
  }

  void convert(const float* stereo, size_t frames, BYTE* data) const {
    const size_t samples = frames * deviceChannels_;
    switch (sampleFormat_) {
      case SampleFormat::Float32:
        std::memcpy(data, stereo, samples * sizeof(float));
        break;
      case SampleFormat::Int32: {
        auto* out = reinterpret_cast<int32_t*>(data);
        for (size_t i = 0; i < samples; ++i)
          out[i] = static_cast<int32_t>(std::clamp(static_cast<double>(stereo[i]), -1.0, 1.0) * 2147483647.0);
        break;
      }
      case SampleFormat::Int16: {
        auto* out = reinterpret_cast<int16_t*>(data);
        for (size_t i = 0; i < samples; ++i)
          out[i] = static_cast<int16_t>(std::clamp(static_cast<double>(stereo[i]), -1.0, 1.0) * 32767.0);
        break;
      }
    }
  }

  enum class SampleFormat { Float32, Int32, Int16 };
  IMMDevice* device_ = nullptr;
  IAudioClient* client_ = nullptr;
  IAudioRenderClient* renderClient_ = nullptr;
  HANDLE event_ = nullptr;
  HANDLE mmcss_ = nullptr;
  bool comInitialized_ = false;
  bool exclusive_ = false;
  UINT32 bufferFrames_ = 0;
  UINT32 periodFrames_ = 0;
  size_t queued_ = 0;
  size_t deviceChannels_ = 2;
  SampleFormat sampleFormat_ = SampleFormat::Float32;
};

}  // namespace

AudioRenderEndpointFactory defaultAudioRenderEndpointFactory() {
  return [] { return std::make_unique<WasapiReturnEndpoint>(); };
}

}  // namespace corevideo::modules

#endif
