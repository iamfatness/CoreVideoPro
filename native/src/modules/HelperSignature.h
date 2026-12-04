#pragma once

// Before a SHIPPED core (ShippedBuildPolicy.h) starts or loads one of its helpers (the Zoom engine, the
// plug-in host, the child guard, ffmpeg, the browser host, its own sink helper), the helper's code
// signature must be valid and signed by the SAME Team ID as this running core. The team is read from the
// running process's own signature (no hard-coded team); an ad-hoc or unsigned running core (a developer
// build) skips the check, as does any build without COREVIDEO_SHIPPED_BUILD.
//
// Why: "inside my bundle" (ShippedBuildPolicy.h) is only as strong as who can write the bundle. A signature
// check ties the helper to the people who signed this copy of CoreVideo Pro.
//
// Cost: verified once per helper path per process, cached by the file's identity (device, inode, mtime,
// size) and re-verified when that changes. prewarm() verifies the known helpers on a background thread at
// startup, so the call at the spawn site is normally a cache hit (one stat). A cache miss verifies inline on
// the calling thread; the spawn sites are command, sender-start, scan and engine-start threads, never the
// render or the delivery thread.
//
// Boundary, honestly: root, or the same user replacing the WHOLE app (shell and core included) with a copy
// signed by someone else, is not stopped by this: the check compares against whoever signed the running
// core. A component swapped between the check and the exec needs write access inside a trusted root (see
// ShippedBuildPolicy.h).
//
// Which side checks which hop: the shell verifies the core before launching it (and the camera probe's
// core); the core verifies every helper itself, whether it runs from the app bundle or is the pkg copy in
// /Library/Application Support (whose helpers are under /Applications/CoreVideo Pro.app). No hop runs code
// nobody checked.

#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <climits>
#include <cstdlib>

#include <fcntl.h>
#include <sys/stat.h>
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
std::optional<std::string> runningTeamIdentifier();
Verdict checkSignature(const std::string& path, const std::string& team);

struct Policy {
  bool shipped = false;
  std::function<std::optional<std::string>()> ownTeam;
  std::function<Verdict(const std::string& path, const std::string& team)> check;
};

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
    if (!team || team->empty()) return result;  // ad-hoc / unsigned running core: a developer build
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
    {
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
    {
      std::lock_guard<std::mutex> lock(mutex_);
      entries_[result.resolvedPath] = Entry{*before, verdict};
    }
    if (verdict != Verdict::Valid) result.refusal = refusalSentence(helperName);
    return result;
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

// Verify `paths` on a detached background thread so the spawn-time call is a cache hit.
void prewarm(std::vector<std::pair<std::string, std::string>> pathsAndNames);

}  // namespace corevideo::modules::helper_signature
