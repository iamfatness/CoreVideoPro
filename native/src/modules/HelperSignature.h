#pragma once

// Before a SHIPPED core (ShippedBuildPolicy.h) starts or loads one of its helpers (the Zoom engine, the
// plug-in host, the child guard, ffmpeg, the browser host, its own sink helper), the helper's code
// signature must be valid and signed by the SAME Team ID as this running core, under a Developer ID
// requirement (requirementFor). The team is read from the running process's OWN signature after that
// signature is validated dynamically (SecCodeCopySelf + SecCodeCheckValidity); a shipped core that is not
// validly signed, has no team, or hits any Security.framework error REFUSES every helper (fail closed) with
// selfRefusalSentence(). Only a developer build (no COREVIDEO_SHIPPED_BUILD) skips the check.
//
// Files: verified once per path per process and cached by the file's identity (device, inode, size,
// mtime, ctime), re-verified when it changes; ONE verification per path at a time (a second caller waits
// for the first's result). An app-bundle executable (the Zoom engine: …/X.app/Contents/MacOS/X) is verified
// as a BUNDLE with nested code and resources, and is never cached (a change inside Contents/Frameworks does
// not change CodeResources or the main executable, so no cheap key detects it): it is verified on every
// start, on the engine-start thread, before the join.
//
// Running children: posix_child::spawn starts a helper SUSPENDED (POSIX_SPAWN_START_SUSPENDED), verifies
// the RUNNING process by pid against the same requirement, and only then lets it run (SIGCONT); on failure
// it kills it. A guarded child is checked the same way by the guard itself (child-guard: --require-team),
// which starts its target suspended, verifies it by pid, and only then continues it. So a file swapped
// after the last stat is caught before the helper runs a single instruction of its own.
//
// What remains (honest boundary): root; the same user replacing the WHOLE app with a copy signed by
// someone else; and the three spawn sites that do not go through posix_child::spawn (SRT ingest's ffmpeg,
// the browser host, the virtual-camera sink helper = this core's own binary), which get the file check
// only, so a writer of the helper's folder can swap the file between the check and their fork/exec. Those
// are listed as release-qualification items.

#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <memory>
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

// The real checks (HelperSignature.cpp; Security.framework on Apple, "no team" elsewhere).
// The running process's team after a DYNAMIC validity check of itself; nullopt on any failure.
std::optional<std::string> runningTeamIdentifier();
// A file (or, for …/X.app/Contents/MacOS/X, the whole bundle with nested code and resources).
Verdict checkSignature(const std::string& path, const std::string& team);
// A running process by pid.
Verdict checkRunningProcess(pid_t pid, const std::string& team);
// Test hooks over the same calls with an explicit requirement ("" = validity only).
Verdict checkPathWithRequirement(const std::string& path, const std::string& requirement, bool asBundle);
Verdict checkPidWithRequirement(pid_t pid, const std::string& requirement);

struct Policy {
  bool shipped = false;
  // The running process's validated team, or nullopt (not validly signed / no team / framework error).
  std::function<std::optional<std::string>()> ownTeam;
  std::function<Verdict(const std::string& path, const std::string& team)> check;
  std::function<Verdict(pid_t pid, const std::string& team)> checkRunning;
};

inline std::string selfRefusalSentence() {
  return "This copy of CoreVideo Pro is not signed by its developer and will not start its helpers; reinstall CoreVideo Pro.";
}

// A Team ID is exactly ten upper-case letters or digits; anything else is never put into a requirement.
inline bool plausibleTeam(const std::string& team) {
  if (team.size() != 10) return false;
  for (const char c : team) {
    if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) return false;
  }
  return true;
}

// The Developer ID requirement for `team` ("" for an implausible team: the caller refuses).
inline std::string requirementFor(const std::string& team) {
  if (!plausibleTeam(team)) return {};
  return "anchor apple generic and certificate 1[field.1.2.840.113635.100.6.2.6] exists and "
         "certificate leaf[field.1.2.840.113635.100.6.1.13] exists and certificate leaf[subject.OU] = \"" +
         team + "\"";
}

// …/Name.app/Contents/MacOS/<exe>: the bundle path, else "".
inline std::string enclosingBundleOfExecutable(const std::string& path) {
  const auto macos = path.rfind("/Contents/MacOS/");
  if (macos == std::string::npos) return {};
  const auto bundle = path.substr(0, macos);
  return bundle.size() > 4 && bundle.compare(bundle.size() - 4, 4, ".app") == 0 ? bundle : std::string();
}

inline std::string refusalSentence(const std::string& helperName) {
  return "CoreVideo Pro will not start " + helperName +
         ": its signature does not match this copy of CoreVideo Pro; reinstall CoreVideo Pro.";
}

// A verified helper: the resolved path to spawn and the descriptor holding the verified inode open until
// the spawn has happened (closed by the destructor). There is no fexecve on macOS, so the spawn is by path;
// the window left is a rename inside the helper's folder after the last stat, which needs write access to
// the app bundle (the stated boundary). `refusal` non-empty = do not start it.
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
  // Opens the helper (resolved path, O_NOFOLLOW on the final component), verifies THAT file, and accepts it
  // only when the descriptor's identity before and after the check and the path's identity after it are all
  // equal (device, inode, size, mtime, ctime). A file swapped during the check is refused and nothing is
  // cached. A cached verdict is reused only while the path still has the cached identity.
  Acquired acquire(const std::string& path, const std::string& helperName, const Policy& policy) {
    Acquired result;
    result.resolvedPath = path;
    if (!policy.shipped) return result;
    const auto team = policy.ownTeam ? policy.ownTeam() : std::nullopt;
    if (!team || !plausibleTeam(*team)) {
      result.refusal = selfRefusalSentence();  // fail closed: a shipped core must be validly signed itself
      return result;
    }
    char real[PATH_MAX] = {};
    if (::realpath(path.c_str(), real) == nullptr) {
      result.refusal = refusalSentence(helperName);
      return result;
    }
    result.resolvedPath = real;
    const int fd = ::open(real, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    const auto before = fd >= 0 ? descriptorIdentity(fd) : std::nullopt;
    if (!before) {
      if (fd >= 0) ::close(fd);
      result.refusal = refusalSentence(helperName);  // missing or unreadable: never run unchecked
      return result;
    }
    result.fd = fd;
    const bool cacheable = enclosingBundleOfExecutable(result.resolvedPath).empty();
    // One verification per path at a time: a second caller waits here, then usually hits the cache.
    std::shared_ptr<std::mutex> pathLock;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      auto& slot = inFlight_[result.resolvedPath];
      if (!slot) slot = std::make_shared<std::mutex>();
      pathLock = slot;
    }
    std::lock_guard<std::mutex> serialize(*pathLock);
    if (cacheable) {
      std::lock_guard<std::mutex> lock(mutex_);
      const auto found = entries_.find(result.resolvedPath);
      if (found != entries_.end() && found->second.identity == *before && fileIdentity(result.resolvedPath) == before) {
        if (found->second.verdict != Verdict::Valid) result.refusal = refusalSentence(helperName);
        return result;
      }
    }
    const Verdict verdict = policy.check(result.resolvedPath, *team);
    const auto after = descriptorIdentity(fd);
    const auto pathNow = fileIdentity(result.resolvedPath);
    if (after != before || pathNow != before) {
      result.refusal = refusalSentence(helperName);  // swapped or changed while checked: refuse, cache nothing
      return result;
    }
    if (cacheable) {
      std::lock_guard<std::mutex> lock(mutex_);
      entries_[result.resolvedPath] = Entry{*before, verdict};
    }
    if (verdict != Verdict::Valid) result.refusal = refusalSentence(helperName);
    return result;
  }

  // The RUNNING child by pid (started suspended): "" = may continue; else the sentence.
  std::string runningRefusal(pid_t pid, const std::string& helperName, const Policy& policy) {
    if (!policy.shipped) return {};
    const auto team = policy.ownTeam ? policy.ownTeam() : std::nullopt;
    if (!team || !plausibleTeam(*team)) return selfRefusalSentence();
    if (!policy.checkRunning) return refusalSentence(helperName);
    return policy.checkRunning(pid, *team) == Verdict::Valid ? std::string() : refusalSentence(helperName);
  }

  // "" when the helper may run (or the check does not apply), else the operator sentence.
  std::string refusal(const std::string& path, const std::string& helperName, const Policy& policy) {
    return acquire(path, helperName, policy).refusal;
  }

  void reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();
  }

 private:
  struct Entry {
    FileIdentity identity;
    Verdict verdict = Verdict::Invalid;
  };
  std::mutex mutex_;
  std::unordered_map<std::string, Entry> entries_;
  std::unordered_map<std::string, std::shared_ptr<std::mutex>> inFlight_;
};

inline Policy productionPolicy() {
  Policy policy;
#if defined(COREVIDEO_SHIPPED_BUILD) && COREVIDEO_SHIPPED_BUILD
  policy.shipped = true;
#endif
  policy.ownTeam = [] {
    static const std::optional<std::string> team = runningTeamIdentifier();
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

// The policy in force: the production one; tests swap in a seam (and must restore it) with
// ScopedPolicyForTest. Read on every call, so a swap applies to every spawn site at once.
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

// The calls every spawn/load site makes: acquire() when the site can hold the verified file open across
// its spawn (posix_child::spawn), refusalFor() otherwise.
inline Acquired acquire(const std::string& path, const std::string& helperName) {
  return processCache().acquire(path, helperName, activePolicy());
}

inline std::string refusalFor(const std::string& path, const std::string& helperName) {
  return processCache().refusal(path, helperName, activePolicy());
}

inline std::string runningRefusalFor(pid_t pid, const std::string& helperName) {
  return processCache().runningRefusal(pid, helperName, activePolicy());
}

// Whether spawns must start suspended for the running check (shipped builds on Apple).
inline bool verifiesRunningChildren() {
#if defined(__APPLE__)
  return activePolicy().shipped;
#else
  return false;
#endif
}

// The team the guard is told to require of its own child (shipped builds); "" when none applies.
inline std::string teamForGuard() {
  const auto& policy = activePolicy();
  if (!policy.shipped || !policy.ownTeam) return {};
  const auto team = policy.ownTeam();
  return team && plausibleTeam(*team) ? *team : std::string();
}

// Verify `paths` on a detached background thread so the spawn-time call is a cache hit.
void prewarm(std::vector<std::pair<std::string, std::string>> pathsAndNames);

}  // namespace corevideo::modules::helper_signature
