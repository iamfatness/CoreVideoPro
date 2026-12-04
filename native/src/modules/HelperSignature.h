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

#include <sys/stat.h>



namespace corevideo::modules::helper_signature {

enum class Verdict { Valid, WrongTeam, Unsigned, Invalid };

struct FileIdentity {
  long long device = 0, inode = 0, mtimeSec = 0, mtimeNsec = 0, size = 0;
  bool operator==(const FileIdentity& other) const {
    return device == other.device && inode == other.inode && mtimeSec == other.mtimeSec &&
           mtimeNsec == other.mtimeNsec && size == other.size;
  }
};

inline std::optional<FileIdentity> fileIdentity(const std::string& path) {
  struct stat info {};
  if (::stat(path.c_str(), &info) != 0) return std::nullopt;
  FileIdentity id;
  id.device = static_cast<long long>(info.st_dev);
  id.inode = static_cast<long long>(info.st_ino);
#if defined(__APPLE__)
  id.mtimeSec = static_cast<long long>(info.st_mtimespec.tv_sec);
  id.mtimeNsec = static_cast<long long>(info.st_mtimespec.tv_nsec);
#else
  id.mtimeSec = static_cast<long long>(info.st_mtim.tv_sec);
  id.mtimeNsec = static_cast<long long>(info.st_mtim.tv_nsec);
#endif
  id.size = static_cast<long long>(info.st_size);
  return id;
}

// The real checks (HelperSignature.cpp; Security.framework on Apple, "no team" elsewhere).
std::optional<std::string> runningTeamIdentifier();
Verdict checkSignature(const std::string& path, const std::string& team);

struct Policy {
  bool shipped = false;
  std::function<std::optional<std::string>()> ownTeam;
  std::function<Verdict(const std::string& path, const std::string& team)> check;
  std::function<std::optional<FileIdentity>(const std::string&)> identity = fileIdentity;
};

inline std::string refusalSentence(const std::string& helperName) {
  return "CoreVideo Pro will not start " + helperName +
         ": its signature does not match this copy of CoreVideo Pro; reinstall CoreVideo Pro.";
}

class Cache {
 public:
  // "" when the helper may run (or the check does not apply), else the operator sentence.
  std::string refusal(const std::string& path, const std::string& helperName, const Policy& policy) {
    if (!policy.shipped) return {};
    const auto team = policy.ownTeam ? policy.ownTeam() : std::nullopt;
    if (!team || team->empty()) return {};  // ad-hoc / unsigned running core: a developer build
    const auto id = policy.identity(path);
    if (!id) return refusalSentence(helperName);  // missing or unreadable: never run unchecked
    {
      std::lock_guard<std::mutex> lock(mutex_);
      const auto found = entries_.find(path);
      if (found != entries_.end() && found->second.identity == *id) {
        return found->second.verdict == Verdict::Valid ? std::string() : refusalSentence(helperName);
      }
    }
    const Verdict verdict = policy.check(path, *team);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      entries_[path] = Entry{*id, verdict};
    }
    return verdict == Verdict::Valid ? std::string() : refusalSentence(helperName);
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

// The one call every spawn/load site makes.
inline std::string refusalFor(const std::string& path, const std::string& helperName) {
  return processCache().refusal(path, helperName, activePolicy());
}

// Verify `paths` on a detached background thread so the spawn-time call is a cache hit.
void prewarm(std::vector<std::pair<std::string, std::string>> pathsAndNames);

}  // namespace corevideo::modules::helper_signature
