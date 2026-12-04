#pragma once

#include <string>

namespace corevideo::modules::helper_signature {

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

}  // namespace corevideo::modules::helper_signature

#if defined(__APPLE__)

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

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <system_error>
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
  std::string stage = "self";  // "self", or "timeout"/"busy" when the self check did not complete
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
  id.mtimeSec = static_cast<long long>(info.st_mtimespec.tv_sec);
  id.mtimeNsec = static_cast<long long>(info.st_mtimespec.tv_nsec);
  id.ctimeSec = static_cast<long long>(info.st_ctimespec.tv_sec);
  id.ctimeNsec = static_cast<long long>(info.st_ctimespec.tv_nsec);
  id.size = static_cast<long long>(info.st_size);
  return id;
}

inline std::optional<FileIdentity> fileIdentity(const std::string& path) {
  struct stat info {};
  if (::stat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode)) return std::nullopt;
  return identityOf(info);
}

inline std::optional<FileIdentity> descriptorIdentity(int fd) {
  struct stat info {};
  if (::fstat(fd, &info) != 0) return std::nullopt;
  if (!S_ISREG(info.st_mode)) {
    errno = EINVAL;
    return std::nullopt;
  }
  return identityOf(info);
}

// The real checks use Security.framework (HelperSignature.cpp). Every call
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

inline std::string selfRefusalSentence(int status = 0, const std::string& stage = "self") {
  if (stage == "timeout" || stage == "busy") {
    return "CoreVideo Pro could not finish checking its own signature in time and will not start its helpers yet; "
           "try again in a moment." + codeSuffix(stage, status);
  }
  return "This copy of CoreVideo Pro is not signed by its developer and will not start its helpers; reinstall CoreVideo Pro." +
         codeSuffix("self", status);
}

inline std::string refusalSentence(const std::string& helperName, const std::string& stage = "file", long long status = 0) {
  if (stage == "timeout" || stage == "busy") {  // no verdict was reached: say so, never "does not match"
    return "CoreVideo Pro could not finish checking " + helperName + " in time and has not started it; try again in a moment." +
           codeSuffix(stage, status);
  }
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

inline void logRefusal(const std::string& stage, long long status, const std::string& path, pid_t pid = 0) {
  const bool noVerdict = stage == "timeout" || stage == "busy";  // status is ms / a worker count, not an OSStatus
  const auto message = noVerdict ? std::string() : securityMessage(static_cast<int>(status));
  std::fprintf(stderr, "[helper-signature] refused stage=%s status=%lld (%s) helper=%s pid=%d\n", stage.c_str(), status,
               message.empty() ? "-" : message.c_str(), displayName(path).c_str(), static_cast<int>(pid));
}

// Reserve capacity before launching a check so concurrent timeouts cannot exceed the cap.
inline constexpr int kMaxAbandonedWorkers = 4;

inline std::atomic<int>& verificationWorkers() {
  static std::atomic<int> count{0};
  return count;
}

inline long long steadyNowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Publish verification timing only to the operation that asked for it on this calling thread.
inline thread_local std::atomic<long long>* verificationObserver = nullptr;

class ObserveVerification {
 public:
  explicit ObserveVerification(std::atomic<long long>& started)
      : previous_(std::exchange(verificationObserver, &started)) {}
  ObserveVerification(const ObserveVerification&) = delete;
  ObserveVerification& operator=(const ObserveVerification&) = delete;
  ~ObserveVerification() { verificationObserver = previous_; }

 private:
  std::atomic<long long>* previous_;
};

class VerificationScope {
 public:
  VerificationScope()
      : observer_(verificationObserver), previous_(observer_ ? observer_->exchange(steadyNowMs()) : 0) {}
  ~VerificationScope() {
    if (observer_) observer_->store(previous_);
  }

 private:
  std::atomic<long long>* observer_;
  long long previous_;
};

inline std::atomic<int>& abandonedWorkers() {
  static std::atomic<int> count{0};
  return count;
}

// Waits (bounded) until no abandoned worker is left; true when none is.
inline bool waitForAbandonedWorkers(std::chrono::milliseconds limit, const std::function<bool()>& cancelled = {}) {
  const auto deadline = std::chrono::steady_clock::now() + limit;
  while (abandonedWorkers().load() > 0) {
    if (std::chrono::steady_clock::now() >= deadline || (cancelled && cancelled())) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  return true;
}

struct DeadlineResult {
  enum class Kind { Done, TimedOut, Busy } kind = Kind::TimedOut;
  Outcome outcome;
};

// Runs `fn` on a worker. Done with its outcome, TimedOut when it did not finish within `deadline` (the
// worker finishes on its own and is counted as abandoned until then), Busy when no worker slot is available.
template <class F>
DeadlineResult runWithDeadline(F fn, std::chrono::milliseconds deadline) {
  VerificationScope verifying;
  struct State {
    std::mutex mutex;
    std::condition_variable done;
    bool finished = false;
    bool abandoned = false;
    Outcome outcome;
  };
  auto state = std::make_shared<State>();
  auto& workers = verificationWorkers();
  int count = workers.load();
  do {
    if (count >= kMaxAbandonedWorkers) return {DeadlineResult::Kind::Busy, {}};
  } while (!workers.compare_exchange_weak(count, count + 1));
  try {
    std::thread([state, fn = std::move(fn)]() mutable {
      Outcome outcome = fn();
      {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->outcome = outcome;
        state->finished = true;
        verificationWorkers().fetch_sub(1);
        if (state->abandoned) abandonedWorkers().fetch_sub(1);
      }
      state->done.notify_all();
    }).detach();
  } catch (const std::system_error&) {
    workers.fetch_sub(1);
    return {DeadlineResult::Kind::Busy, {}};
  }
  std::unique_lock<std::mutex> lock(state->mutex);
  if (!state->done.wait_for(lock, deadline, [&] { return state->finished; })) {
    state->abandoned = true;
    abandonedWorkers().fetch_add(1);
    return {DeadlineResult::Kind::TimedOut, {}};
  }
  return {DeadlineResult::Kind::Done, state->outcome};
}

// The process's own team, through the same deadline; ONLY a completed self check is cached (a timed-out or
// busy attempt is retried at the next helper start, bounded by the worker cap).
class SelfTeamCache {
 public:
  TeamResult get(const std::function<TeamResult()>& body, std::chrono::milliseconds deadline) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (completed_) return *completed_;
    }
    auto shared = std::make_shared<TeamResult>();
    const auto result = runWithDeadline(
        [body, shared] {
          *shared = body();
          return Outcome{shared->team ? Verdict::Valid : Verdict::Invalid, shared->status};
        },
        deadline);
    if (result.kind != DeadlineResult::Kind::Done) {
      TeamResult failed;
      failed.stage = result.kind == DeadlineResult::Kind::Busy ? "busy" : "timeout";
      failed.status = result.kind == DeadlineResult::Kind::Busy ? verificationWorkers().load()
                                                                 : static_cast<int>(deadline.count());
      return failed;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    completed_ = *shared;
    return *completed_;
  }

 private:
  std::mutex mutex_;
  std::optional<TeamResult> completed_;
};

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
      logRefusal(team.stage, team.status, path);
      result.refusal = selfRefusalSentence(team.status, team.stage);  // fail closed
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
    const int fd = ::open(real, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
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
    const auto started = std::chrono::steady_clock::now();
    // One deadline per caller: the wait behind another caller's check and our own check share it.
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
          logRefusal(stage, found->second.outcome.status, path);  // a cached refusal still logs its one line
          result.refusal = refusalSentence(helperName, stage, found->second.outcome.status);
        }
        return result;
      }
    }
    const std::string realPath = result.resolvedPath, teamId = *team.team;
    auto check = policy.check;
    const auto remaining = std::max(std::chrono::milliseconds(1),
        deadline - std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started));
    const auto ran = runWithDeadline([check, realPath, teamId] { return check(realPath, teamId); }, remaining);
    if (ran.kind == DeadlineResult::Kind::Busy) {
      const int workers = verificationWorkers().load();
      logRefusal("busy", workers, path);
      result.refusal = refusalSentence(helperName, "busy", workers);
      return result;
    }
    if (ran.kind == DeadlineResult::Kind::TimedOut) {
      logRefusal("timeout", deadline.count(), path);
      result.refusal = refusalSentence(helperName, "timeout", deadline.count());
      return result;
    }
    const std::optional<Outcome> outcome = ran.outcome;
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
      logRefusal(team.stage, team.status, path, pid);
      return selfRefusalSentence(team.status, team.stage);
    }
    if (!policy.checkRunning) {
      logRefusal("pid", 0, path, pid);
      return refusalSentence(helperName, "pid", 0);
    }
    auto checkRunning = policy.checkRunning;
    const std::string teamId = *team.team;
    const auto ran = runWithDeadline([checkRunning, pid, teamId] { return checkRunning(pid, teamId); }, policy.pidDeadline);
    if (ran.kind == DeadlineResult::Kind::Busy) {
      const int workers = verificationWorkers().load();
      logRefusal("busy", workers, path, pid);
      return refusalSentence(helperName, "busy", workers);
    }
    if (ran.kind == DeadlineResult::Kind::TimedOut) {
      logRefusal("timeout", policy.pidDeadline.count(), path, pid);
      return refusalSentence(helperName, "timeout", policy.pidDeadline.count());
    }
    const std::optional<Outcome> outcome = ran.outcome;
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
    // Detached prewarming can still be running while main returns.
    static auto* const cache = new SelfTeamCache;
    return cache->get(runningTeamIdentifier, std::chrono::milliseconds(5000));
  };
  policy.check = checkSignature;
  policy.checkRunning = checkRunningProcess;
  return policy;
}

inline Cache& processCache() {
  // Prewarming uses this cache across a bounded wait and can outlive main.
  static auto* const cache = new Cache;
  return *cache;
}

// The policy in force: the production one; tests swap in a seam with ScopedPolicyForTest. Reachable only
// in-process (no environment variable, argument or file can change it).
inline Policy& activePolicy() {
  // A detached prewarm can still read the policy during process shutdown.
  static auto* const policy = new Policy(productionPolicy());
  return *policy;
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
  return activePolicy().shipped;
}

inline std::string teamForGuard() {
  const auto& policy = activePolicy();
  if (!policy.shipped || !policy.ownTeam) return {};
  const auto team = policy.ownTeam();
  return team.team && plausibleTeam(*team.team) ? *team.team : std::string();
}

// The join-status label for an engine start: "retrying" while the one automatic retry after a timed-out
// check runs, "checking" while a verification has run longer than 2 s, else "". Pure, for the tests.
inline std::string engineCheckLabel(bool retrying, long long verifyingSinceMs, long long nowMs) {
  if (retrying) return "retrying";
  if (verifyingSinceMs > 0 && nowMs - verifyingSinceMs > 2000) return "checking";
  return {};
}

// Only a completed wait that exceeded its deadline qualifies for an automatic retry.
inline bool isTimeoutRefusal(const std::string& message) {
  return message.find("(code H-timeout-") != std::string::npos;
}

// Runs `attempt` (returns true on success, fills `error`); when it failed ONLY because a check timed out, waits
// until the timed-out verification has finished (or `waitLimit`) and tries exactly once more, telling
// `onRetrying` first. A real signature refusal never retries.
inline bool startWithTimeoutRetry(const std::function<bool(std::string& error)>& attempt, const std::function<void(bool)>& onRetrying,
                                  std::chrono::milliseconds waitLimit, const std::function<bool()>& cancelled,
                                  std::string& error) {
  if (attempt(error)) return true;
  if (!isTimeoutRefusal(error) || (cancelled && cancelled())) return false;
  if (onRetrying) onRetrying(true);
  (void)waitForAbandonedWorkers(waitLimit, cancelled);
  const bool ok = !(cancelled && cancelled()) && attempt(error);
  if (onRetrying) onRetrying(false);
  return ok;
}

// Verify `paths` on a detached background thread so the spawn-time call is a cache hit.
void prewarm(std::vector<std::pair<std::string, std::string>> pathsAndNames);

}  // namespace corevideo::modules::helper_signature

#else

namespace corevideo::modules::helper_signature {

struct Acquired {
  std::string refusal;
  std::string resolvedPath;
};

inline Acquired acquire(const std::string& path, const std::string&) { return {{}, path}; }
inline std::string refusalFor(const std::string&, const std::string&) { return {}; }
inline std::string runningRefusalFor(int, const std::string&, const std::string&) { return {}; }
inline bool verifiesRunningChildren() { return false; }
inline std::string teamForGuard() { return {}; }

}  // namespace corevideo::modules::helper_signature

#endif  // __APPLE__
