// corevideo-child-guard: keeps a helper child (ffmpeg) from outliving the
// media core on POSIX, the job of the Windows job object.
//
//   corevideo-child-guard --lifeline-fd <N> -- <executable> <args...>
//
// <N> is the read end of a pipe whose write end only the core holds
// (modules/PosixChildProcess.h). The guard forks and execs the target, which
// keeps descriptors 0..N-1 exactly as handed over, then closes its own copies
// of everything but stderr and the lifeline, and waits on both:
//   - lifeline EOF (the core died, even by SIGKILL): SIGTERM the target, wait
//     up to 2 s, SIGKILL it, reap it, exit 125;
//   - SIGTERM/SIGINT/SIGHUP to the guard: forwarded to the target;
//   - target exits N: the guard exits N; target dies by signal S: the guard
//     raises S on itself, so the core's waitpid sees exactly what ffmpeg did.
// Exit 126 = bad usage, 127 = the target could not be executed.

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <chrono>
#include <thread>

#include <fcntl.h>
#include <spawn.h>
#include <poll.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "modules/HelperSignature.h"

extern char** environ;

namespace {

volatile sig_atomic_t g_forward = 0;

void onSignal(int signal) { g_forward = signal; }

long long nowMs() {
  timespec ts{};
  ::clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<long long>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

[[noreturn]] void mirror(int status) {
  if (WIFEXITED(status)) ::_exit(WEXITSTATUS(status));
  if (WIFSIGNALED(status)) {
    const int signal = WTERMSIG(status);
    std::signal(signal, SIG_DFL);
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, signal);
    ::sigprocmask(SIG_UNBLOCK, &set, nullptr);
    ::raise(signal);
    ::_exit(128 + signal);
  }
  ::_exit(125);
}

[[noreturn]] void endChild(pid_t child) {
  ::kill(child, SIGTERM);
  int status = 0;
  const long long deadline = nowMs() + 2000;
  while (nowMs() < deadline) {
    if (::waitpid(child, &status, WNOHANG) == child) ::_exit(125);
    ::usleep(20000);
  }
  ::kill(child, SIGKILL);
  while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {}
  ::_exit(125);
}

}  // namespace

int main(int argc, char** argv) {
  // Optional "--require-team <TEAM>" (a shipped core passes it): the target is started suspended and run
  // only when the RUNNING process is signed by that team (HelperSignature.h). A test-only build of this
  // guard (COREVIDEO_GUARD_TEST_REQUIREMENT, never shipped) also takes "--require-requirement <text>".
  int targetIndex = 4;
#if defined(__APPLE__)
  std::string requirement;
  if (argc >= 7 && std::string(argv[3]) == "--require-team" && std::string(argv[5]) == "--") {
    requirement = corevideo::modules::helper_signature::requirementFor(argv[4]);
    if (requirement.empty()) {
      std::fprintf(stderr, "%s\n", corevideo::modules::helper_signature::selfRefusalSentence(0).c_str());
      return 126;
    }
    targetIndex = 6;
  }
#if defined(COREVIDEO_GUARD_TEST_REQUIREMENT)
  if (argc >= 7 && std::string(argv[3]) == "--require-requirement" && std::string(argv[5]) == "--") {
    requirement = argv[4];
    targetIndex = 6;
  }
#endif
  constexpr const char* kTeamOption = " [--require-team <TEAM>]";
#else
  constexpr const char* kTeamOption = "";
#endif
  if (argc < targetIndex + 1 || std::string(argv[1]) != "--lifeline-fd" || std::string(argv[targetIndex - 1]) != "--") {
    std::fprintf(stderr, "usage: corevideo-child-guard --lifeline-fd <N>%s -- <executable> <args...>\n", kTeamOption);
    return 126;
  }
  char* end = nullptr;
  const long parsed = std::strtol(argv[2], &end, 10);
  if (end == argv[2] || *end != '\0' || parsed < 3 || parsed > 255) {
    std::fprintf(stderr, "corevideo-child-guard: bad lifeline descriptor '%s'\n", argv[2]);
    return 126;
  }
  const int lifeline = static_cast<int>(parsed);
  if (::fcntl(lifeline, F_GETFD) < 0) {
    std::fprintf(stderr, "corevideo-child-guard: lifeline descriptor %d is not open\n", lifeline);
    return 126;
  }
  // The target must not hold the lifeline.
  ::fcntl(lifeline, F_SETFD, FD_CLOEXEC);

  struct sigaction action{};
  action.sa_handler = onSignal;
  sigemptyset(&action.sa_mask);
  for (int signal : {SIGTERM, SIGINT, SIGHUP}) ::sigaction(signal, &action, nullptr);

  pid_t child = -1;
#if defined(__APPLE__)
  if (!requirement.empty()) {
    // Start the target suspended, release our copies of its descriptors FIRST (before any Security.framework
    // call can open descriptors of its own), then verify the RUNNING process by pid under a deadline while
    // still watching the lifeline, then continue it or kill it. No suspended orphan is ever left behind.
    posix_spawnattr_t attributes;
    posix_spawnattr_init(&attributes);
    sigset_t defaults;
    sigemptyset(&defaults);
    for (int signal : {SIGTERM, SIGINT, SIGHUP}) sigaddset(&defaults, signal);
    posix_spawnattr_setsigdefault(&attributes, &defaults);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_START_SUSPENDED);
    const int rc = ::posix_spawn(&child, argv[targetIndex], nullptr, &attributes, argv + targetIndex, environ);
    posix_spawnattr_destroy(&attributes);
    if (rc != 0) {
      std::fprintf(stderr, "corevideo-child-guard: cannot execute %s: %s\n",
                   corevideo::modules::helper_signature::displayName(argv[targetIndex]).c_str(), std::strerror(rc));
      return 127;
    }
    for (int fd = 0; fd < 256; ++fd) {
      if (fd != 2 && fd != lifeline) ::close(fd);
    }
    namespace hs = corevideo::modules::helper_signature;
    const std::string target = argv[targetIndex];
    // _exit, never return: a detached Security.framework call may still be live, and exit() would run
    // static destructors under it.
    const auto kill = [&](const std::string& sentence) {
      ::kill(child, SIGKILL);
      int status = 0;
      while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {}
      std::fprintf(stderr, "%s\n", sentence.c_str());
      std::fflush(stderr);
      ::_exit(126);
    };
    struct State {
      std::mutex mutex;
      bool finished = false;
      hs::Outcome outcome;
    };
    auto state = std::make_shared<State>();
    const pid_t verifyPid = child;
    std::thread([state, verifyPid, requirement] {
#if defined(COREVIDEO_GUARD_TEST_REQUIREMENT)
      if (requirement == "stall") std::this_thread::sleep_for(std::chrono::seconds(60));  // test: a hung check
#endif
      const auto outcome = hs::checkPidWithRequirement(verifyPid, requirement);
      std::lock_guard<std::mutex> lock(state->mutex);
      state->outcome = outcome;
      state->finished = true;
    }).detach();
#if defined(COREVIDEO_GUARD_TEST_REQUIREMENT)
    constexpr long long kDeadlineMs = 500;  // the test build: short, so the timeout path is testable
#else
    constexpr long long kDeadlineMs = 5000;  // a single Mach-O by pid; HelperSignature.h
#endif
    const long long deadline = nowMs() + kDeadlineMs;
    for (;;) {
      {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->finished) break;
      }
      pollfd watch{lifeline, POLLIN, 0};
      if (::poll(&watch, 1, 20) > 0 && (watch.revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) {
        ::kill(child, SIGKILL);  // the core went away while we verified: never leave a suspended orphan
        int status = 0;
        while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {}
        ::_exit(125);
      }
      if (nowMs() > deadline) {
        hs::logRefusal("timeout", kDeadlineMs, target, child);
        kill(hs::refusalSentence(hs::displayName(target), "timeout", kDeadlineMs));
      }
    }
    hs::Outcome outcome;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      outcome = state->outcome;
    }
    if (outcome.verdict != hs::Verdict::Valid) {
      hs::logRefusal("pid", outcome.status, target, child);
      kill(hs::refusalSentence(hs::displayName(target), "pid", outcome.status));
    }
    ::kill(child, SIGCONT);
  }
#endif
  if (child < 0) {
    child = ::fork();
    if (child < 0) {
      std::fprintf(stderr, "corevideo-child-guard: fork failed: %s\n", std::strerror(errno));
      return 127;
    }
    if (child == 0) {
      struct sigaction dfl{};
      dfl.sa_handler = SIG_DFL;
      for (int signal : {SIGTERM, SIGINT, SIGHUP}) ::sigaction(signal, &dfl, nullptr);
      ::execv(argv[targetIndex], argv + targetIndex);
      std::fprintf(stderr, "corevideo-child-guard: cannot execute %s: %s\n",
                   corevideo::modules::helper_signature::displayName(argv[targetIndex]).c_str(), std::strerror(errno));
      ::_exit(127);
    }
    // Our copies of the target's pipes would keep them open after it dies.
    for (int fd = 0; fd < 256; ++fd) {
      if (fd != 2 && fd != lifeline) ::close(fd);
    }
  }

  for (;;) {
    if (const int signal = g_forward; signal != 0) {
      g_forward = 0;
      ::kill(child, signal);
    }
    int status = 0;
    const pid_t reaped = ::waitpid(child, &status, WNOHANG);
    if (reaped == child) mirror(status);
    pollfd watch{lifeline, POLLIN, 0};
    const int ready = ::poll(&watch, 1, 50);
    if (ready > 0 && (watch.revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) {
      char byte = 0;
      const ssize_t got = ::read(lifeline, &byte, 1);
      if (got == 0 || (got < 0 && errno != EINTR && errno != EAGAIN)) endChild(child);
    }
  }
}
