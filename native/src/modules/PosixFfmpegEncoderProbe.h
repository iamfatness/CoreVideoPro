#pragma once

// Is this ffmpeg encoder registered AND able to open on this machine? (POSIX,
// macOS parity Phase 4 Task 1 / O3.)
//
// The Windows probe (RtmpOutputSenderAdapter.cpp, ffmpegEncoderIsAvailable)
// encodes 30 synthetic frames and trusts only exit code 0, because
// `ffmpeg -h encoder=<name>` exits 0 even for an unknown name. Before this the
// POSIX branch answered `true` for every encoder, so a Mac asked for an encoder
// the bundled LGPL ffmpeg lacks (or whose hardware session cannot open) chose
// it anyway and failed at stream start instead of at selection.
//
// Same argv, same 5 s budget as Windows. The child runs under
// corevideo-child-guard (posix_child::spawn), so a core killed inside the
// window leaves nothing behind; a child that outlives the budget is stopped by
// process group. Blocking: call it from a writer thread, never the render tick
// or under a mutex a writer needs.

#if !defined(_WIN32)

#include "modules/PosixChildProcess.h"

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <thread>

#include <cerrno>
#include <sys/wait.h>
#include <unistd.h>

namespace corevideo::modules {

inline bool posixFfmpegEncoderIsAvailable(const std::string& executable, const std::string& encoderName,
                                          std::chrono::milliseconds budget = std::chrono::milliseconds(5000)) {
  if (executable.empty() || encoderName.empty()) {
    return false;
  }
  posix_child::SpawnRequest request;
  request.executable = executable;
  request.arguments = {"-hide_banner", "-loglevel", "quiet", "-nostdin",
                       "-f", "lavfi", "-i", "color=c=black:s=1280x720:r=30",
                       "-frames:v", "30", "-an", "-c:v", encoderName,
                       "-f", "null", "-"};
  const auto spawned = posix_child::spawn(request);
  if (spawned.pid <= 0) {
    return false;
  }
  const auto deadline = std::chrono::steady_clock::now() + budget;
  int status = 0;
  for (;;) {
    const pid_t reaped = ::waitpid(spawned.pid, &status, WNOHANG);
    if (reaped == spawned.pid) {
      // The guard mirrors its target's exit code (or terminating signal).
      return WIFEXITED(status) && WEXITSTATUS(status) == 0;
    }
    if (reaped < 0 && errno != EINTR) {
      return false;  // not ours any more; no evidence the encoder works
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      posix_child::stopGroup(spawned.pid, std::chrono::milliseconds(200), nullptr);
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
}

// `<executable> -hide_banner -h muxer=<muxer>`: the muxer's option list, or
// nullopt when the child did not exit 0 within the budget (C15 Task 8: does the
// hls muxer list tls_verify/ca_file?). Same guard, same budget and the same
// blocking rule as the encoder probe above: a writer thread, never the render
// tick, never under a mutex. Stdout goes to a private mkstemp file (spawn takes
// a path, not a pipe) that is removed before returning; at most 256 KiB is read.
inline std::optional<std::string> posixFfmpegMuxerHelp(
    const std::string& executable, const std::string& muxer,
    std::chrono::milliseconds budget = std::chrono::milliseconds(5000)) {
  if (executable.empty() || muxer.empty()) {
    return std::nullopt;
  }
  const char* tmp = std::getenv("TMPDIR");
  std::string pattern = std::string(tmp && *tmp ? tmp : "/tmp") + "/cvp-muxer-help-XXXXXX";
  const int fd = ::mkstemp(pattern.data());
  if (fd < 0) {
    return std::nullopt;
  }
  ::close(fd);
  struct Unlink {
    std::string path;
    ~Unlink() { ::unlink(path.c_str()); }
  } cleanup{pattern};
  posix_child::SpawnRequest request;
  request.executable = executable;
  request.arguments = {"-hide_banner", "-nostdin", "-h", "muxer=" + muxer};
  request.stdoutPath = pattern;
  const auto spawned = posix_child::spawn(request);
  if (spawned.pid <= 0) {
    return std::nullopt;
  }
  const auto deadline = std::chrono::steady_clock::now() + budget;
  int status = 0;
  for (;;) {
    const pid_t reaped = ::waitpid(spawned.pid, &status, WNOHANG);
    if (reaped == spawned.pid) {
      if (!(WIFEXITED(status) && WEXITSTATUS(status) == 0)) return std::nullopt;
      break;
    }
    if (reaped < 0 && errno != EINTR) {
      return std::nullopt;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      posix_child::stopGroup(spawned.pid, std::chrono::milliseconds(200), nullptr);
      return std::nullopt;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  std::ifstream in(pattern, std::ios::binary);
  std::string text;
  constexpr size_t kMaxHelpBytes = 256 * 1024;
  text.resize(kMaxHelpBytes);
  in.read(text.data(), static_cast<std::streamsize>(kMaxHelpBytes));
  text.resize(static_cast<size_t>(in.gcount()));
  return text;
}

}  // namespace corevideo::modules

#endif  // !_WIN32
