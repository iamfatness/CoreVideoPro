#include "cef/OgrafChannel.h"

#include "cef/HostExit.h"
#include "modules/OgrafFraming.h"

#include <cstdio>
#include <utility>

namespace corevideo::browserhost {

OgrafChannel::OgrafChannel(std::shared_ptr<HostExit> exit, std::wstring pipeName, OnMessage onMessage)
    : exit_(std::move(exit)),
      pipeName_(std::move(pipeName)),
      onMessage_(std::move(onMessage)),
      stop_(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
      writeEvent_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}

OgrafChannel::~OgrafChannel() {
  stop();
  if (pipe_ != INVALID_HANDLE_VALUE) CloseHandle(pipe_);
  if (stop_) CloseHandle(stop_);
  if (writeEvent_) CloseHandle(writeEvent_);
}

bool OgrafChannel::connect(std::string& error) {
  const ULONGLONG deadline = GetTickCount64() + 5000;
  for (;;) {
    pipe_ = CreateFileW(pipeName_.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                        FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
    if (pipe_ != INVALID_HANDLE_VALUE) break;
    const DWORD code = GetLastError();
    if (GetTickCount64() >= deadline || (code != ERROR_PIPE_BUSY && code != ERROR_FILE_NOT_FOUND)) {
      error = "the OGraf control pipe could not be opened (error " + std::to_string(code) + ")";
      return false;
    }
    if (code == ERROR_PIPE_BUSY) WaitNamedPipeW(pipeName_.c_str(), 250);
    else Sleep(50);
  }
  DWORD mode = PIPE_READMODE_BYTE;
  SetNamedPipeHandleState(pipe_, &mode, nullptr, nullptr);
  return true;
}

void OgrafChannel::start() { reader_ = std::thread([this] { run(); }); }

void OgrafChannel::stop() {
  {
    std::lock_guard lock(writeMutex_);
    stopped_ = true;
  }
  if (stop_) SetEvent(stop_);
  if (reader_.joinable()) reader_.join();
}

void OgrafChannel::send(std::string_view json) {
  const std::string frame = ograf::encodeFrame(json);
  if (frame.empty()) {
    std::fprintf(stderr, "[browser-host] OGraf frame of %zu bytes dropped (over 1 MiB)\n", json.size());
    return;
  }
  std::lock_guard lock(writeMutex_);
  if (stopped_ || pipe_ == INVALID_HANDLE_VALUE) return;
  OVERLAPPED overlapped{};
  overlapped.hEvent = writeEvent_;
  ResetEvent(writeEvent_);
  DWORD written = 0;
  if (!WriteFile(pipe_, frame.data(), static_cast<DWORD>(frame.size()), nullptr, &overlapped) &&
      GetLastError() != ERROR_IO_PENDING) {
    exit_->request(kExitControlPipeLost, "OGraf control pipe write failed");
    return;
  }
  if (!GetOverlappedResult(pipe_, &overlapped, &written, TRUE) || written != frame.size()) {
    exit_->request(kExitControlPipeLost, "OGraf control pipe write failed");
  }
}

void OgrafChannel::run() {
  HANDLE readEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  ograf::FrameDecoder decoder;
  char buffer[64 * 1024];
  const char* reason = nullptr;
  for (;;) {
    OVERLAPPED overlapped{};
    overlapped.hEvent = readEvent;
    ResetEvent(readEvent);
    DWORD bytes = 0;
    if (!ReadFile(pipe_, buffer, sizeof(buffer), nullptr, &overlapped) && GetLastError() != ERROR_IO_PENDING) {
      reason = "OGraf control pipe closed";
      break;
    }
    const HANDLE waits[2] = {stop_, readEvent};
    if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) {
      CancelIoEx(pipe_, &overlapped);
      GetOverlappedResult(pipe_, &overlapped, &bytes, TRUE);
      break;  // stop(): no exit request
    }
    if (!GetOverlappedResult(pipe_, &overlapped, &bytes, FALSE) && GetLastError() != ERROR_MORE_DATA) {
      reason = "OGraf control pipe closed";
      break;
    }
    if (bytes == 0) continue;
    std::string error;
    auto frames = decoder.push(std::string_view(buffer, bytes), error);
    for (auto& frame : frames) onMessage_(std::move(frame));
    if (!error.empty()) {
      std::fprintf(stderr, "[browser-host] %s\n", error.c_str());
      reason = "OGraf control pipe protocol error";
      break;
    }
  }
  CloseHandle(readEvent);
  if (reason != nullptr) exit_->request(kExitControlPipeLost, reason);
}

}  // namespace corevideo::browserhost
