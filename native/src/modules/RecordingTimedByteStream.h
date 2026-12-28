#pragma once
// #1658: a forwarding IMFByteStream that times every write-side call the
// fragmented MP4 sink makes on a recording file, and logs the slow ones. A
// recording write that blocks (two ISOs' writes blocked 503 ms at the same
// instant under load) can then be attributed to the file system or not.
// Windows only; everything else is forwarded unchanged.
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <mfidl.h>
#include <mfapi.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>

#include "core/BoundedAsyncLog.h"

namespace corevideo::modules {

class RecordingTimedByteStream final : public IMFByteStream {
 public:
  RecordingTimedByteStream(Microsoft::WRL::ComPtr<IMFByteStream> inner, std::string label)
      : inner_(std::move(inner)), label_(std::move(label)) {}

  // Slow (>= kSlowMs) write-side calls seen, and the longest, in ms.
  uint64_t slowCalls() const { return slowCalls_.load(std::memory_order_relaxed); }
  uint64_t longestMs() const { return longestMs_.load(std::memory_order_relaxed); }

  // IUnknown
  STDMETHODIMP QueryInterface(REFIID riid, void** out) override {
    if (!out) return E_POINTER;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IMFByteStream)) {
      *out = static_cast<IMFByteStream*>(this);
      AddRef();
      return S_OK;
    }
    // Attributes, buffering control and the rest: the real file stream's.
    return inner_->QueryInterface(riid, out);
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
  STDMETHODIMP_(ULONG) Release() override {
    const ULONG left = --refs_;
    if (left == 0) delete this;
    return left;
  }

  // IMFByteStream
  STDMETHODIMP GetCapabilities(DWORD* caps) override { return inner_->GetCapabilities(caps); }
  STDMETHODIMP GetLength(QWORD* length) override { return inner_->GetLength(length); }
  STDMETHODIMP SetLength(QWORD length) override {
    const auto begin = Clock::now();
    const auto hr = inner_->SetLength(length);
    note("SetLength", begin, 0);
    return hr;
  }
  STDMETHODIMP GetCurrentPosition(QWORD* position) override { return inner_->GetCurrentPosition(position); }
  STDMETHODIMP SetCurrentPosition(QWORD position) override {
    const auto begin = Clock::now();
    const auto hr = inner_->SetCurrentPosition(position);
    note("SetCurrentPosition", begin, 0);
    return hr;
  }
  STDMETHODIMP IsEndOfStream(BOOL* end) override { return inner_->IsEndOfStream(end); }
  STDMETHODIMP Read(BYTE* data, ULONG size, ULONG* read) override { return inner_->Read(data, size, read); }
  STDMETHODIMP BeginRead(BYTE* data, ULONG size, IMFAsyncCallback* callback, IUnknown* state) override {
    return inner_->BeginRead(data, size, callback, state);
  }
  STDMETHODIMP EndRead(IMFAsyncResult* result, ULONG* read) override { return inner_->EndRead(result, read); }
  STDMETHODIMP Write(const BYTE* data, ULONG size, ULONG* written) override {
    const auto begin = Clock::now();
    const auto hr = inner_->Write(data, size, written);
    note("Write", begin, size);
    return hr;
  }
  STDMETHODIMP BeginWrite(const BYTE* data, ULONG size, IMFAsyncCallback* callback, IUnknown* state) override {
    const auto begin = Clock::now();
    asyncWriteBegan_.store(begin.time_since_epoch().count(), std::memory_order_relaxed);
    asyncWriteBytes_.store(size, std::memory_order_relaxed);
    const auto hr = inner_->BeginWrite(data, size, callback, state);
    note("BeginWrite", begin, size);
    return hr;
  }
  STDMETHODIMP EndWrite(IMFAsyncResult* result, ULONG* written) override {
    const auto hr = inner_->EndWrite(result, written);
    const auto began = asyncWriteBegan_.load(std::memory_order_relaxed);
    if (began) note("BeginWrite->EndWrite", Clock::time_point(Clock::duration(began)), asyncWriteBytes_.load());
    return hr;
  }
  STDMETHODIMP Seek(MFBYTESTREAM_SEEK_ORIGIN origin, LONGLONG offset, DWORD flags, QWORD* position) override {
    const auto begin = Clock::now();
    const auto hr = inner_->Seek(origin, offset, flags, position);
    note("Seek", begin, 0);
    return hr;
  }
  STDMETHODIMP Flush() override {
    const auto begin = Clock::now();
    const auto hr = inner_->Flush();
    note("Flush", begin, 0);
    return hr;
  }
  STDMETHODIMP Close() override {
    const auto begin = Clock::now();
    const auto hr = inner_->Close();
    note("Close", begin, 0);
    return hr;
  }

 private:
  using Clock = std::chrono::steady_clock;
  static constexpr int64_t kSlowMs = 100;
  void note(const char* op, Clock::time_point begin, uint64_t bytes) {
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - begin).count();
    if (ms < kSlowMs) return;
    slowCalls_.fetch_add(1, std::memory_order_relaxed);
    auto longest = longestMs_.load(std::memory_order_relaxed);
    while (static_cast<uint64_t>(ms) > longest &&
           !longestMs_.compare_exchange_weak(longest, static_cast<uint64_t>(ms), std::memory_order_relaxed)) {}
    if (slowCalls_.load(std::memory_order_relaxed) <= 10)
      ::corevideo::core::nativeLogf("[recording-io] file=%s %s took %lld ms (%llu bytes)\n", label_.c_str(), op,
                                    static_cast<long long>(ms), static_cast<unsigned long long>(bytes));
  }
  Microsoft::WRL::ComPtr<IMFByteStream> inner_;
  std::string label_;
  std::atomic<ULONG> refs_{1};
  std::atomic<uint64_t> slowCalls_{0}, longestMs_{0};
  std::atomic<Clock::rep> asyncWriteBegan_{0};
  std::atomic<uint64_t> asyncWriteBytes_{0};
};

}  // namespace corevideo::modules
#endif
