#include "ograf/OgrafCorePipe.h"

#include "modules/OgrafFraming.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <sddl.h>

#include <atomic>
#include <deque>
#include <mutex>
#include <thread>
#endif

#include <cstdio>

namespace corevideo::ograf {

std::string ografPipeName(uint32_t corePid, uint32_t ordinal, uint64_t generation) {
  return "\\\\.\\pipe\\CoreVideoPro.ograf." + std::to_string(corePid) + "." + std::to_string(ordinal) + "." +
         std::to_string(generation);
}

#if defined(_WIN32)
namespace {

std::wstring widen(const std::string& text) { return std::wstring(text.begin(), text.end()); }  // ASCII names

// "D:P(A;;GA;;;<current user SID>)": only this user may open the pipe.
bool currentUserOnly(SECURITY_ATTRIBUTES& attributes, PSECURITY_DESCRIPTOR& descriptor) {
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
  DWORD size = 0;
  GetTokenInformation(token, TokenUser, nullptr, 0, &size);
  std::string buffer(size, '\0');
  bool ok = GetTokenInformation(token, TokenUser, buffer.data(), size, &size) != 0;
  CloseHandle(token);
  if (!ok) return false;
  LPWSTR sid = nullptr;
  if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &sid)) return false;
  const std::wstring sddl = L"D:P(A;;GA;;;" + std::wstring(sid) + L")";
  LocalFree(sid);
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr))
    return false;
  attributes.nLength = sizeof(attributes);
  attributes.lpSecurityDescriptor = descriptor;
  attributes.bInheritHandle = FALSE;
  return true;
}

class WinCorePipe final : public OgrafCorePipe {
 public:
  WinCorePipe(HANDLE pipe, OnMessage onMessage)
      : pipe_(pipe),
        onMessage_(std::move(onMessage)),
        stop_(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
        wake_(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {
    thread_ = std::thread([this] { run(); });
  }
  ~WinCorePipe() override {
    close();
    if (stop_) CloseHandle(stop_);
    if (wake_) CloseHandle(wake_);
  }
  bool send(const std::string& json) override {
    std::string frame = encodeFrame(json);
    if (frame.empty()) return false;
    {
      std::lock_guard lock(mutex_);
      if (closed_) return false;
      queue_.push_back(std::move(frame));
    }
    SetEvent(wake_);
    return true;
  }
  void close() override {
    {
      std::lock_guard lock(mutex_);
      if (closed_) return;
      closed_ = true;
    }
    SetEvent(stop_);
    if (thread_.joinable()) thread_.join();
    if (pipe_ != INVALID_HANDLE_VALUE) CloseHandle(pipe_);
    pipe_ = INVALID_HANDLE_VALUE;
  }

 private:
  void run() {
    HANDLE ioEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    OVERLAPPED connect{};
    connect.hEvent = ioEvent;
    bool connected = false;
    if (!ConnectNamedPipe(pipe_, &connect)) {
      const DWORD code = GetLastError();
      if (code == ERROR_PIPE_CONNECTED) connected = true;
      else if (code != ERROR_IO_PENDING) return finish(ioEvent);
    } else {
      connected = true;
    }
    if (!connected) {
      const HANDLE waits[2] = {stop_, ioEvent};
      if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) {
        CancelIoEx(pipe_, &connect);
        return finish(ioEvent);
      }
      DWORD ignored = 0;
      if (!GetOverlappedResult(pipe_, &connect, &ignored, FALSE)) return finish(ioEvent);
    }
    FrameDecoder decoder;
    char buffer[64 * 1024];
    OVERLAPPED read{};
    HANDLE readEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    bool reading = false;
    for (;;) {
      if (!reading) {
        read = OVERLAPPED{};
        read.hEvent = readEvent;
        ResetEvent(readEvent);
        if (!ReadFile(pipe_, buffer, sizeof(buffer), nullptr, &read) && GetLastError() != ERROR_IO_PENDING) break;
        reading = true;
      }
      const HANDLE waits[3] = {stop_, readEvent, wake_};
      const DWORD which = WaitForMultipleObjects(3, waits, FALSE, INFINITE);
      if (which == WAIT_OBJECT_0) break;
      if (which == WAIT_OBJECT_0 + 1) {
        reading = false;
        DWORD bytes = 0;
        if (!GetOverlappedResult(pipe_, &read, &bytes, FALSE) && GetLastError() != ERROR_MORE_DATA) break;
        std::string error;
        for (auto& frame : decoder.push(std::string_view(buffer, bytes), error)) onMessage_(frame);
        if (!error.empty()) {
          std::fprintf(stderr, "[ograf] %s; closing the control pipe\n", error.c_str());
          break;
        }
      }
      // Writes (woken, or after a read): the pipe buffer is 64 KiB; frames are small.
      std::deque<std::string> pending;
      {
        std::lock_guard lock(mutex_);
        pending.swap(queue_);
      }
      bool failed = false;
      for (const auto& frame : pending) {
        OVERLAPPED write{};
        write.hEvent = ioEvent;
        ResetEvent(ioEvent);
        DWORD written = 0;
        if (!WriteFile(pipe_, frame.data(), static_cast<DWORD>(frame.size()), nullptr, &write) &&
            GetLastError() != ERROR_IO_PENDING) {
          failed = true;
          break;
        }
        const HANDLE writeWaits[2] = {stop_, ioEvent};
        if (WaitForMultipleObjects(2, writeWaits, FALSE, INFINITE) != WAIT_OBJECT_0 + 1 ||
            !GetOverlappedResult(pipe_, &write, &written, FALSE)) {
          CancelIoEx(pipe_, &write);
          failed = true;
          break;
        }
      }
      if (failed) break;
    }
    if (reading) {
      CancelIoEx(pipe_, &read);
      DWORD ignored = 0;
      GetOverlappedResult(pipe_, &read, &ignored, TRUE);
    }
    CloseHandle(readEvent);
    finish(ioEvent);
  }
  void finish(HANDLE ioEvent) {
    if (ioEvent) CloseHandle(ioEvent);
    std::lock_guard lock(mutex_);
    queue_.clear();
  }

  HANDLE pipe_;
  OnMessage onMessage_;
  HANDLE stop_;
  HANDLE wake_;
  std::mutex mutex_;
  std::deque<std::string> queue_;
  bool closed_ = false;
  std::thread thread_;
};

}  // namespace

std::shared_ptr<OgrafCorePipe> OgrafCorePipe::create(const std::string& name, OnMessage onMessage, std::string& error) {
  SECURITY_ATTRIBUTES attributes{};
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (!currentUserOnly(attributes, descriptor)) {
    error = "the OGraf control pipe's access list could not be built";
    return nullptr;
  }
  HANDLE pipe = CreateNamedPipeW(widen(name).c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                 PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1,
                                 64 * 1024, 64 * 1024, 0, &attributes);
  LocalFree(descriptor);
  if (pipe == INVALID_HANDLE_VALUE) {
    error = "the OGraf control pipe could not be created (error " + std::to_string(GetLastError()) + ")";
    return nullptr;
  }
  return std::make_shared<WinCorePipe>(pipe, std::move(onMessage));
}
#else
std::shared_ptr<OgrafCorePipe> OgrafCorePipe::create(const std::string&, OnMessage, std::string& error) {
  error = "OGraf targets need the Windows CEF host";
  return nullptr;
}
#endif

}  // namespace corevideo::ograf
