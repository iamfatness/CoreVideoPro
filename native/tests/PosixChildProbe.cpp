// corevideo-posix-child-probe: the child (and stand-in core) that the POSIX
// child-lifetime tests drive. Never shipped.
//
//   stubborn <pidfile>              ignores SIGTERM, never reads stdin, writes its pid, sleeps 120 s
//   eof-exit                        reads fd 0 until EOF, then exits 7
//   exit <n>                        exits n
//   sleep <seconds> <pidfile>       writes its pid, sleeps
//   fake-core <probe> <guard> <pidfile>
//                                   spawns "<probe> stubborn <pidfile>" through posix_child::spawn
//                                   with <guard>, then a sibling "<probe> sleep 30 <pidfile>.sibling"
//                                   with a PLAIN posix_spawn (no close-on-exec default, the way the
//                                   core's fork/exec children start), then sleeps: a core the test
//                                   can SIGKILL. The sibling must not hold the lifeline open.
//
//   argv-to <file>                  writes argv[1..] joined by single spaces to <file>, exits 0
//   copy-stdin-to <file>            copies stdin to <file> until EOF, exits 0
//   report-fds                      prints "fds=<n> <n> ..." (every open descriptor 0..1023) and
//                                   "cwd=<dir>" on stdout, exits 0 (the descriptor-leak tests)
//   report-fds-to <file>            the same into <file> (env form, for a child whose argv is fixed)
//   stubborn-stream <pidfile>       exits 0 when argv carries "null" (the encoder
//                                   probe's `-f null -`), else behaves as stubborn:
//                                   a wedged stream ffmpeg whose probe still passes
//
// When COREVIDEO_TEST_PROBE_MODE is set the mode comes from it and argv is
// ignored, so a copy named "ffmpeg" can stand in for the sender's transport
// child (FfmpegChildRetirementTest): COREVIDEO_TEST_PROBE_MODE=stubborn with
// the pidfile in COREVIDEO_TEST_FFMPEG_PID_FILE. The variable may also carry
// the mode's own arguments after a space ("exit 1", "stubborn <pidfile>",
// "argv-to <file>"), because the stand-in's argv is the caller's ffmpeg argv.

#include "modules/PosixChildProcess.h"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>

#include <fcntl.h>
#include <spawn.h>
#include <unistd.h>

extern char** environ;

namespace {

void writePid(const char* path) {
  std::ofstream out(path, std::ios::trunc);
  out << ::getpid();
}

int stubborn(const char* pidfile) {
  std::signal(SIGTERM, SIG_IGN);
  if (pidfile && *pidfile) writePid(pidfile);
  for (int i = 0; i < 1200; ++i) ::usleep(100000);
  return 0;
}

int eofExit() {
  char buffer[4096];
  for (;;) {
    const ssize_t got = ::read(0, buffer, sizeof(buffer));
    if (got == 0) return 7;
    if (got < 0 && errno != EINTR) return 9;
  }
}

int argvTo(const char* path, int argc, char** argv) {
  std::ofstream out(path, std::ios::trunc);
  for (int i = 1; i < argc; ++i) {
    if (i > 1) out << ' ';
    out << argv[i];
  }
  return 0;
}

int copyStdinTo(const char* path) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  char buffer[65536];
  for (;;) {
    const ssize_t got = ::read(0, buffer, sizeof(buffer));
    if (got == 0) return 0;
    if (got < 0) {
      if (errno == EINTR) continue;
      return 9;
    }
    out.write(buffer, got);
    out.flush();
  }
}

std::string fdReport() {
  std::string out = "fds=";
  for (int fd = 0; fd < 1024; ++fd) {
    if (::fcntl(fd, F_GETFD) != -1) out += std::to_string(fd) + " ";
  }
  char cwd[4096] = {};
  out += "\ncwd=";
  out += ::getcwd(cwd, sizeof(cwd)) ? cwd : "?";
  out += "\n";
  return out;
}

int reportFdsTo(const char* path) {
  const auto report = fdReport();  // before opening the output file
  std::ofstream out(path, std::ios::trunc);
  out << report;
  return 0;
}

int fakeCore(const char* probe, const char* guard, const char* pidfile) {
  corevideo::modules::posix_child::SpawnRequest request;
  request.executable = probe;
  request.arguments = {"stubborn", pidfile};
  request.guardExecutable = guard;
  const auto result = corevideo::modules::posix_child::spawn(request);
  if (result.pid <= 0) {
    std::fprintf(stderr, "fake-core: spawn failed (%s)\n", std::strerror(result.error));
    return 3;
  }
  const std::string siblingPidfile = std::string(pidfile) + ".sibling";
  const char* argv[] = {probe, "sleep", "30", siblingPidfile.c_str(), nullptr};
  pid_t sibling = 0;
  if (::posix_spawn(&sibling, probe, nullptr, nullptr, const_cast<char**>(argv), environ) != 0) return 4;
  std::printf("%d\n", static_cast<int>(result.pid));
  std::fflush(stdout);
  for (;;) ::pause();
}

}  // namespace

int main(int argc, char** argv) {
#if defined(__APPLE__)
  // An unsigned test helper: its own spawns (fake-core) use the developer policy even in a shipped test build.
  corevideo::modules::helper_signature::activePolicy().shipped = false;
#endif
  if (const char* mode = std::getenv("COREVIDEO_TEST_PROBE_MODE"); mode && *mode) {
    const std::string spec(mode);
    const auto space = spec.find(' ');
    const std::string name = spec.substr(0, space);
    const std::string arg = space == std::string::npos ? std::string() : spec.substr(space + 1);
    if (name == "stubborn") {
      return stubborn(arg.empty() ? std::getenv("COREVIDEO_TEST_FFMPEG_PID_FILE") : arg.c_str());
    }
    if (name == "eof-exit") return eofExit();
    if (name == "report-fds-to" && !arg.empty()) return reportFdsTo(arg.c_str());
    if (name == "exit" && !arg.empty()) return std::atoi(arg.c_str());
    if (name == "argv-to" && !arg.empty()) return argvTo(arg.c_str(), argc, argv);
    if (name == "copy-stdin-to" && !arg.empty()) return copyStdinTo(arg.c_str());
    if (name == "stubborn-stream" && !arg.empty()) {
      for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "null") return 0;
      }
      return stubborn(arg.c_str());
    }
    return 2;
  }
  if (argc < 2) return 2;
  const std::string mode = argv[1];
  if (mode == "stubborn" && argc >= 3) return stubborn(argv[2]);
  if (mode == "eof-exit") return eofExit();
  if (mode == "report-fds") {
    const auto report = fdReport();
    std::fwrite(report.data(), 1, report.size(), stdout);
    return 0;
  }
  if (mode == "sleep" && argc >= 4) {
    writePid(argv[3]);
    ::sleep(static_cast<unsigned>(std::atoi(argv[2])));
    return 0;
  }
  if (mode == "exit" && argc >= 3) return std::atoi(argv[2]);
  if (mode == "fake-core" && argc >= 5) return fakeCore(argv[2], argv[3], argv[4]);
  return 2;
}
