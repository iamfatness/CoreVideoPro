#pragma once

// Before a SHIPPED core (ShippedBuildPolicy.h) starts one of its helpers (the Zoom engine, the plug-in
// host, the child guard, ffmpeg, the browser host, its own sink helper), the helper's code signature must
// be valid and signed by the SAME Team ID as this running core, under a Developer ID requirement
// (requirementFor). The team is read from the running process's OWN signature after it is validated
// dynamically (SecCodeCopySelf + SecCodeCheckValidity); a shipped core that is not validly signed, has no
// team, or hits any Security.framework error REFUSES every helper (fail closed). Only a developer build
// (no COREVIDEO_SHIPPED_BUILD) skips the check. Every check uses kSecCSNoNetworkAccess (an offline show Mac
// or a stalled OCSP host can never block or fail a start) and runs under a deadline on a worker thread:
// 5 s for a single Mach-O or a running process, 15 s for the engine bundle (measured 0.35-0.6 s for a
// 611 MB bundle on this Mac; ten times that is still a refusal worth a support call, not a hang). A
// timeout refuses (code H-timeout-<ms>) and never holds the per-path lock past the deadline.
//
// Files: verified once per path per process, cached by the file's identity (device, inode, size, mtime,
// ctime) and re-verified when it changes; one verification per path at a time. An app-bundle executable
// (the Zoom engine) is verified as a BUNDLE with nested code and resources, never cached, once per start,
// next to its spawn.
//
// Running children: posix_child::spawn starts a helper suspended, verifies the running process by pid, and
// only then continues it (else kills it). The child guard does the same for its own target.
//
// What this check gives, exactly:
//  - It defeats a helper REPLACED ON DISK by something not signed by this app's team: refused, logged, not run.
//  - It does NOT defeat a same-user process racing the launch: (i) the engine runs with
//    disable-library-validation; the pid check covers its main executable, and Contents/Frameworks has a
//    window between the bundle check and dyld loading them; (ii) a suspended child can be continued (SIGCONT)
//    by any process of the same user before the verdict; (iii) the shell's launch of the core, the camera
//    probe, SRT ingest's ffmpeg, the browser host and the camera sink helper get the FILE check only (no pid
//    check), so a writer of the helper's folder can swap the file between that check and the exec; (iv) root,
//    or the same user replacing the whole app with a copy signed by someone else.
//
// Every refusal writes ONE log line (stage self|file|bundle|pid|timeout, OSStatus number and text, the
// helper's bundle-relative name, pid where relevant) and the operator sentence ends with the same code:
// "... reinstall CoreVideo Pro. (code H-<stage>-<status>)".

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <climits>
#include <cstdlib>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace corevideo::modules::helper_signature {

enum class Verdict { Valid, WrongTeam, Unsigned, Invalid };

// A verdict with the OSStatus that produced it (0 when not from Security.framework).
struct Outcome {
  Verdict verdict = Verdict::Invalid;
  int status = 0;
  Outcome() = default;
  Outcome(Verdict v, int s = 0) : verdict(v), status(s) {}  // NOLINT: implicit on purpose (seams return Verdict)
};

// The running process's validated team and the OSStatus of the self check.
struct TeamResult {
  std::optional<std::string> team;
  int status = 0;
  TeamResult() = default;
  TeamResult(std::optional<std::string> t, int s = 0) : team(std::move(t)), status(s) {}  // NOLINT: implicit
};

struct FileIdentity {
  long long device = 0, inode = 0, mtimeSec = 0, mtimeNsec = 0, ctimeSec = 0, ctimeNsec = 0, size = 0;
  bool operator==(const FileIdentity& other) const {
    return device == other.device && inode == other.inode && mtimeSec == other.mtimeSec &&
           mtimeNsec == other.mtimeNsec && ctimeSec == other.ctimeSec && ctimeNsec == other.ctimeNsec &&
           size == other.size;
  }
  bool operator!=(const FileIdentity& other) const { return !(*this == other); }
};

inline FileIdentity identityOf(const struct stat& info) {
  FileIdentity id;
  id.device = static_cast<long long>(info.st_dev);
  id.inode = static_cast<long long>(info.st_ino);
#if defined(__APPLE__)
  id.mtimeSec = static_cast<long long>(info.st_mtimespec.tv_sec);
  id.mtimeNsec = static_cast<long long>(info.st_mtimespec.tv_nsec);
  id.ctimeSec = static_cast<long long>(info.st_ctimespec.tv_sec);
  id.ctimeNsec = static_cast<long long>(info.st_ctimespec.tv_nsec);
#else
  id.mtimeSec = static_cast<long long>(info.st_mtim.tv_sec);
  id.mtimeNsec = static_cast<long long>(info.st_mtim.tv_nsec);
  id.ctimeSec = static_cast<long long>(info.st_ctim.tv_sec);
  id.ctimeNsec = static_cast<long long>(info.st_ctim.tv_nsec);
#endif
  id.size = static_cast<long long>(info.st_size);
  return id;
}

inline std::optional<FileIdentity> fileIdentity(const std::string& path) {
  struct stat info {};
  if (::stat(path.c_str(), &info) != 0) return std::nullopt;
  return identityOf(info);
}

inline std::optional<FileIdentity> descriptorIdentity(int fd) {
  struct stat info {};
  if (::fstat(fd, &info) != 0) return std::nullopt;
  return identityOf(info);
}

// The real checks (HelperSignature.cpp; Security.framework on Apple, "no team" elsewhere). Every call
// passes kSecCSNoNetworkAccess.
TeamResult runningTeamIdentifier();
Outcome checkSignature(const std::string& path, const std::string& team);
Outcome checkRunningProcess(pid_t pid, const std::string& team);
Outcome checkPathWithRequirement(const std::string& path, const std::string& requirement, bool asBundle);
Outcome checkPidWithRequirement(pid_t pid, const std::string& requirement);
std::string securityMessage(int status);  // SecCopyErrorMessageString text, "" off Apple

struct Policy {
  bool shipped = false;
  std::function<TeamResult()> ownTeam;
  std::function<Outcome(const std::string& path, const std::string& team)> check;
  std::function<Outcome(pid_t pid, const std::string& team)> checkRunning;
  std::chrono::milliseconds fileDeadline{5000};
  std::chrono::milliseconds bundleDeadline{15000};
  std::chrono::milliseconds pidDeadline{5000};
};

inline std::string codeSuffix(const std::string& stage, long long status) {
  return " (code H-" + stage + "-" + std::to_string(status) + ")";
}

inline std::string selfRefusalSentence(int status = 0) {
  return "This copy of CoreVideo Pro is not signed by its developer and will not start its helpers; reinstall CoreVideo Pro." +
         codeSuffix("self", status);
}

inline std::string refusalSentence(const std::string& helperName, const std::string& stage = "file", long long status = 0) {
  return "CoreVideo Pro will not start " + helperName +
         ": its signature does not match this copy of CoreVideo Pro; reinstall CoreVideo Pro." + codeSuffix(stage, status);
}

// A Team ID is exactly ten upper-case letters or digits; anything else is never put into a requirement.
inline bool plausibleTeam(const std::string& team) {
  if (team.size() != 10) return false;
  for (const char c : team) {
    if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) return false;
  }
  return true;
}

inline std::string requirementFor(const std::string& team) {
  if (!plausibleTeam(team)) return {};
  return "anchor apple generic and certificate 1[field.1.2.840.113635.100.6.2.6] exists and "
         "certificate leaf[field.1.2.840.113635.100.6.1.13] exists and certificate leaf[subject.OU] = \"" +
         team + "\"";
}

inline std::string enclosingBundleOfExecutable(const std::string& path) {
  const auto macos = path.rfind("/Contents/MacOS/");
  if (macos == std::string::npos) return {};
  const auto bundle = path.substr(0, macos);
  return bundle.size() > 4 && bundle.compare(bundle.size() - 4, 4, ".app") == 0 ? bundle : std::string();
}

// The name a log line uses: bundle-relative after the outermost "*.app/", else the file name (never an
// absolute path with a home folder in it).
inline std::string displayName(const std::string& path) {
  const auto app = path.find(".app/");
  if (app != std::string::npos) {
    const auto start = path.rfind('/', app);
    return path.substr(start == std::string::npos ? 0 : start + 1);
  }
  const auto slash = path.find_last_of('/');
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

inline void logRefusal(const std::string& stage, long long status, const std::string& path, pid_t pid = 0) {
  const auto message = securityMessage(static_cast<int>(status));
  std::fprintf(stderr, "[helper-signature] refused stage=%s status=%lld (%s) helper=%s pid=%d\n", stage.c_str(), status,
               message.empty() ? "-" : message.c_str(), displayName(path).c_str(), static_cast<int>(pid));
}

// Runs `fn` on a worker; nullopt when it did not finish within `deadline` (the worker is left to finish
// on its own and its result discarded).
template <class F>
std::optional<Outcome> runWithDeadline(F fn, std::chrono::milliseconds deadline) {
  struct State {
    std::mutex mutex;
    std::condition_variable done;
    bool finished = false;
    Outcome outcome;
  };
  auto state = std::make_shared<State>();
  std::thread([state, fn]() mutable {
    Outcome outcome = fn();
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      state->outcome = outcome;
      state->finished = true;
    }
    state->done.notify_all();
  }).detach();
  std::unique_lock<std::mutex> lock(state->mutex);
  if (!state->done.wait_for(lock, deadline, [&] { return state->finished; })) return std::nullopt;
  return state->outcome;
}

// A verified helper: the resolved path to spawn and the descriptor holding the verified inode open until
// the spawn has happened (closed by the destructor). `refusal` non-empty = do not start it.
struct Acquired {
  std::string refusal;
  std::string resolvedPath;
  int fd = -1;
  Acquired() = default;
  Acquired(const Acquired&) = delete;
  Acquired& operator=(const Acquired&) = delete;
  Acquired(Acquired&& other) noexcept : refusal(std::move(other.refusal)), resolvedPath(std::move(other.resolvedPath)), fd(other.fd) {
    other.fd = -1;
  }
  ~Acquired() {
    if (fd >= 0) ::close(fd);
  }
};

class Cache {
 public:
  Acquired acquire(const std::string& path, const std::string& helperName, const Policy& policy) {
    Acquired result;
    result.resolvedPath = path;
    if (!policy.shipped) return result;
    const TeamResult team = policy.ownTeam ? policy.ownTeam() : TeamResult{};
    if (!team.team || !plausibleTeam(*team.team)) {
      logRefusal("self", team.status, path);
      result.refusal = selfRefusalSentence(team.status);  // fail closed
      return result;
    }
    char real[PATH_MAX] = {};
    if (::realpath(path.c_str(), real) == nullptr) {
      const int error = errno;
      logRefusal("file", error, path);
      result.refusal = refusalSentence(helperName, "file", error);
      return result;
    }
    result.resolvedPath = real;
    const int fd = ::open(real, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    const auto before = fd >= 0 ? descriptorIdentity(fd) : std::nullopt;
    if (!before) {
      const int error = errno;
      if (fd >= 0) ::close(fd);
      logRefusal("file", error, path);
      result.refusal = refusalSentence(helperName, "file", error);
      return result;
    }
    result.fd = fd;
    const bool bundle = !enclosingBundleOfExecutable(result.resolvedPath).empty();
    const std::string stage = bundle ? "bundle" : "file";
    std::shared_ptr<std::timed_mutex> pathLock;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      auto& slot = inFlight_[result.resolvedPath];
      if (!slot) slot = std::make_shared<std::timed_mutex>();
      pathLock = slot;
    }
    const auto deadline = bundle ? policy.bundleDeadline : policy.fileDeadline;
    // Never wait on another caller's verification past our own deadline.
    std::unique_lock<std::timed_mutex> serialize(*pathLock, std::defer_lock);
    if (!serialize.try_lock_for(deadline)) {
      logRefusal("timeout", deadline.count(), path);
      result.refusal = refusalSentence(helperName, "timeout", deadline.count());
      return result;
    }
    if (!bundle) {
      std::lock_guard<std::mutex> lock(mutex_);
      const auto found = entries_.find(result.resolvedPath);
      if (found != entries_.end() && found->second.identity == *before && fileIdentity(result.resolvedPath) == before) {
        if (found->second.outcome.verdict != Verdict::Valid) {
          result.refusal = refusalSentence(helperName, stage, found->second.outcome.status);
        }
        return result;
      }
    }
    const std::string realPath = result.resolvedPath, teamId = *team.team;
    auto check = policy.check;
    const auto outcome = runWithDeadline([check, realPath, teamId] { return check(realPath, teamId); }, deadline);
    if (!outcome) {
      logRefusal("timeout", deadline.count(), path);
      result.refusal = refusalSentence(helperName, "timeout", deadline.count());
      return result;
    }
    const auto after = descriptorIdentity(fd);
    const auto pathNow = fileIdentity(result.resolvedPath);
    if (after != before || pathNow != before) {
      constexpr int kChanged = -67034;  // errSecCSStaticCodeChanged: swapped or changed while checked
      logRefusal(stage, kChanged, path);
      result.refusal = refusalSentence(helperName, stage, kChanged);
      return result;
    }
    if (!bundle) {
      std::lock_guard<std::mutex> lock(mutex_);
      entries_[result.resolvedPath] = Entry{*before, *outcome};
    }
    if (outcome->verdict != Verdict::Valid) {
      logRefusal(stage, outcome->status, path);
      result.refusal = refusalSentence(helperName, stage, outcome->status);
    }
    return result;
  }

  std::string refusal(const std::string& path, const std::string& helperName, const Policy& policy) {
    return acquire(path, helperName, policy).refusal;
  }

  // The RUNNING child by pid (started suspended): "" = may continue; else the sentence (caller kills it).
  std::string runningRefusal(pid_t pid, const std::string& path, const std::string& helperName, const Policy& policy) {
    if (!policy.shipped) return {};
    const TeamResult team = policy.ownTeam ? policy.ownTeam() : TeamResult{};
    if (!team.team || !plausibleTeam(*team.team)) {
      logRefusal("self", team.status, path, pid);
      return selfRefusalSentence(team.status);
    }
    if (!policy.checkRunning) return refusalSentence(helperName, "pid", 0);
    auto checkRunning = policy.checkRunning;
    const std::string teamId = *team.team;
    const auto outcome = runWithDeadline([checkRunning, pid, teamId] { return checkRunning(pid, teamId); }, policy.pidDeadline);
    if (!outcome) {
      logRefusal("timeout", policy.pidDeadline.count(), path, pid);
      return refusalSentence(helperName, "timeout", policy.pidDeadline.count());
    }
    if (outcome->verdict == Verdict::Valid) return {};
    logRefusal("pid", outcome->status, path, pid);
    return refusalSentence(helperName, "pid", outcome->status);
  }

  void reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();
  }

 private:
  struct Entry {
    FileIdentity identity;
    Outcome outcome;
  };
  std::mutex mutex_;
  std::unordered_map<std::string, Entry> entries_;
  std::unordered_map<std::string, std::shared_ptr<std::timed_mutex>> inFlight_;
};

inline Policy productionPolicy() {
  Policy policy;
#if defined(COREVIDEO_SHIPPED_BUILD) && COREVIDEO_SHIPPED_BUILD
  policy.shipped = true;
#endif
  policy.ownTeam = [] {
    static const TeamResult team = runningTeamIdentifier();
    return team;
  };
  policy.check = checkSignature;
  policy.checkRunning = checkRunningProcess;
  return policy;
}

inline Cache& processCache() {
  static Cache cache;
  return cache;
}

// The policy in force: the production one; tests swap in a seam with ScopedPolicyForTest. Reachable only
// in-process (no environment variable, argument or file can change it).
inline Policy& activePolicy() {
  static Policy policy = productionPolicy();
  return policy;
}

struct ScopedPolicyForTest {
  explicit ScopedPolicyForTest(Policy replacement) : saved(activePolicy()) {
    activePolicy() = std::move(replacement);
    processCache().reset();
  }
  ~ScopedPolicyForTest() {
    activePolicy() = saved;
    processCache().reset();
  }
  Policy saved;
};

inline Acquired acquire(const std::string& path, const std::string& helperName) {
  return processCache().acquire(path, helperName, activePolicy());
}

inline std::string refusalFor(const std::string& path, const std::string& helperName) {
  return processCache().refusal(path, helperName, activePolicy());
}

inline std::string runningRefusalFor(pid_t pid, const std::string& path, const std::string& helperName) {
  return processCache().runningRefusal(pid, path, helperName, activePolicy());
}

inline bool verifiesRunningChildren() {
#if defined(__APPLE__)
  return activePolicy().shipped;
#else
  return false;
#endif
}

inline std::string teamForGuard() {
  const auto& policy = activePolicy();
  if (!policy.shipped || !policy.ownTeam) return {};
  const auto team = policy.ownTeam();
  return team.team && plausibleTeam(*team.team) ? *team.team : std::string();
}

// Verify `paths` on a detached background thread so the spawn-time call is a cache hit.
void prewarm(std::vector<std::pair<std::string, std::string>> pathsAndNames);

}  // namespace corevideo::modules::helper_signature
