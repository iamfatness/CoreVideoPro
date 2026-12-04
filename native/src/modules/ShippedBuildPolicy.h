#pragma once

// What a SHIPPED core (CMake -DCOREVIDEO_SHIPPED_BUILD=ON, set only by scripts/release-macos.sh)
// may execute or load. OFF by default, so developer, CI and Windows builds behave exactly as before.
//
// The macOS app launches this core and none of its children disclaim responsibility, so TCC charges
// their camera, microphone and screen access to the app; the core is also signed with
// disable-library-validation (it dlopens the operator's NDI runtime). So in a shipped build:
//   - a helper path from the environment or a command (COREVIDEO_ZOOM_ENGINE_PATH,
//     COREVIDEO_CHILD_GUARD_PATH, COREVIDEO_PLUGIN_HOST_PATH, the ffmpeg directories) is used only
//     when it resolves (symlinks followed) inside the core's own trusted roots: its own directory, the
//     enclosing .app, and, for the pkg-installed copy in /Library/Application Support/CoreVideo Pro,
//     /Applications/CoreVideo Pro.app (where the same pkg installs the app);
//   - a library (libndi) is loaded only from an absolute path whose file and every directory up to /
//     are root-owned and writable by nobody else, with symlinks resolved and the real path checked
//     too (the rule mac-shell CoreLocation.rootOwnedAndLocked applies to the installed core).
// Pure: file-system access is injected, so tests can describe root-owned trees a test cannot create.

#if !defined(_WIN32)

#include <climits>
#include <cstdlib>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <sys/stat.h>
#if defined(__APPLE__)
#include <sys/acl.h>
#endif

namespace corevideo::modules::shipped {

#if defined(COREVIDEO_SHIPPED_BUILD) && COREVIDEO_SHIPPED_BUILD
inline constexpr bool kShippedBuild = true;
#else
inline constexpr bool kShippedBuild = false;
#endif

// One lstat result (the link itself, not its target).
struct PathStatus {
  uid_t uid = 0;
  mode_t mode = 0;
  bool aclAllowsWrite = false;  // an extended ACL entry ALLOWS someone to write, add or delete here
};
using LstatFn = std::function<std::optional<PathStatus>(const std::string&)>;
using RealpathFn = std::function<std::optional<std::string>(const std::string&)>;

// True when an extended ACL on `path` (the entry itself, not a link target) allows any write-class right.
inline bool aclAllowsWrite(const std::string& path) {
#if defined(__APPLE__)
  acl_t acl = ::acl_get_link_np(path.c_str(), ACL_TYPE_EXTENDED);
  if (acl == nullptr) return false;  // no extended ACL
  bool allows = false;
  acl_entry_t entry = nullptr;
  for (int id = ACL_FIRST_ENTRY; ::acl_get_entry(acl, id, &entry) == 0; id = ACL_NEXT_ENTRY) {
    acl_tag_t tag;
    if (::acl_get_tag_type(entry, &tag) != 0 || tag != ACL_EXTENDED_ALLOW) continue;
    acl_permset_t perms = nullptr;
    if (::acl_get_permset(entry, &perms) != 0) continue;
    for (const acl_perm_t perm : {ACL_WRITE_DATA, ACL_APPEND_DATA, ACL_ADD_SUBDIRECTORY, ACL_DELETE_CHILD, ACL_DELETE,
                                  ACL_WRITE_ATTRIBUTES, ACL_WRITE_EXTATTRIBUTES, ACL_WRITE_SECURITY, ACL_CHANGE_OWNER}) {
      if (::acl_get_perm_np(perms, perm) == 1) allows = true;
    }
  }
  ::acl_free(acl);
  return allows;
#else
  (void)path;
  return false;
#endif
}

inline std::optional<PathStatus> systemLstat(const std::string& path) {
  struct stat info {};
  if (::lstat(path.c_str(), &info) != 0) return std::nullopt;
  return PathStatus{info.st_uid, info.st_mode, aclAllowsWrite(path)};
}

inline std::optional<std::string> systemRealpath(const std::string& path) {
  char resolved[PATH_MAX] = {};
  if (::realpath(path.c_str(), resolved) == nullptr) return std::nullopt;
  return std::string(resolved);
}

inline std::string parentOf(const std::string& path) {
  const auto slash = path.find_last_of('/');
  if (slash == std::string::npos || slash == 0) return "/";
  return path.substr(0, slash);
}

// `path` and every directory above it exist and are root-owned; none but a symlink (whose own mode
// means nothing) is group- or other-writable. `path` must be absolute.
inline bool rootLockedChain(const std::string& path, const LstatFn& lstatFn) {
  if (path.empty() || path.front() != '/') return false;
  std::string current = path;
  while (true) {
    const auto status = lstatFn(current);
    if (!status || status->uid != 0) return false;
    if (!S_ISLNK(status->mode) && (status->mode & (S_IWGRP | S_IWOTH)) != 0) return false;
    if (status->aclAllowsWrite) return false;  // an ACL that lets someone else write is as open as the mode bits
    if (current == "/") return true;
    current = parentOf(current);
  }
}

// A library a shipped core may dlopen: absolute, root-locked as named AND as resolved, and the
// resolved file is a regular file. Returns the RESOLVED path, which is what the caller must dlopen: the
// path that was checked, never the original name (a link could be swapped after the check).
inline std::optional<std::string> trustedSystemLibraryPath(const std::string& path, const LstatFn& lstatFn = systemLstat,
                                                           const RealpathFn& realpathFn = systemRealpath) {
  if (!rootLockedChain(path, lstatFn)) return std::nullopt;
  const auto real = realpathFn(path);
  if (!real || !rootLockedChain(*real, lstatFn)) return std::nullopt;
  const auto leaf = lstatFn(*real);
  if (!leaf || !S_ISREG(leaf->mode)) return std::nullopt;
  return real;
}

inline bool trustedSystemLibrary(const std::string& path, const LstatFn& lstatFn = systemLstat,
                                 const RealpathFn& realpathFn = systemRealpath) {
  return trustedSystemLibraryPath(path, lstatFn, realpathFn).has_value();
}

inline constexpr const char* kInstalledCoreDirectory = "/Library/Application Support/CoreVideo Pro";
inline constexpr const char* kInstalledAppPath = "/Applications/CoreVideo Pro.app";

// The directories a shipped core trusts helpers in, from its own (resolved) executable directory.
inline std::vector<std::string> trustedHelperRoots(const std::string& executableDirectory,
                                                   const RealpathFn& realpathFn = systemRealpath) {
  std::vector<std::string> roots;
  if (executableDirectory.empty() || executableDirectory.front() != '/') return roots;
  const auto add = [&](const std::string& root) {
    roots.push_back(realpathFn(root).value_or(root));
  };
  add(executableDirectory);
  // The enclosing bundle: the nearest ancestor named *.app.
  for (std::string current = executableDirectory; current != "/"; current = parentOf(current)) {
    if (current.size() > 4 && current.compare(current.size() - 4, 4, ".app") == 0) {
      add(current);
      break;
    }
  }
  const auto self = realpathFn(executableDirectory).value_or(executableDirectory);
  const auto installed = realpathFn(kInstalledCoreDirectory).value_or(kInstalledCoreDirectory);
  if (self == installed) add(kInstalledAppPath);
  return roots;
}

// The REAL path of `path` (symlinks followed) when it lies at or below one of `roots`, else nullopt. A
// path that does not resolve (missing) is never inside. Callers spawn the returned real path, never the
// original value, so what runs is what was checked.
//
// The remaining window, stated honestly: between this check and the exec a component of the real path
// could still be replaced, but only by someone who can write inside a trusted root (root, or the owner of
// the app bundle / build folder). For a signed app in /Applications installed by the pkg that is root,
// which is outside this threat model (a local process setting environment variables).
inline std::optional<std::string> resolvedInsideTrustedRoots(const std::string& path, const std::vector<std::string>& roots,
                                                             const RealpathFn& realpathFn = systemRealpath) {
  if (path.empty()) return std::nullopt;
  const auto real = realpathFn(path);
  if (!real) return std::nullopt;
  for (const auto& root : roots) {
    if (root.empty()) continue;
    if (*real == root) return real;
    const std::string prefix = root.back() == '/' ? root : root + "/";
    if (real->compare(0, prefix.size(), prefix) == 0) return real;
  }
  return std::nullopt;
}

inline bool insideTrustedRoots(const std::string& path, const std::vector<std::string>& roots,
                               const RealpathFn& realpathFn = systemRealpath) {
  return resolvedInsideTrustedRoots(path, roots, realpathFn).has_value();
}

// A helper path from the environment or a command: unchanged in a non-shipped build; in a shipped
// build its REAL path when that lies inside the trusted roots, else "" (the caller's "not configured").
inline std::string acceptHelperPath(const char* value, bool shipped, const std::vector<std::string>& roots,
                                    const RealpathFn& realpathFn = systemRealpath) {
  if (value == nullptr || value[0] == '\0') return {};
  if (!shipped) return value;
  return resolvedInsideTrustedRoots(value, roots, realpathFn).value_or(std::string());
}

}  // namespace corevideo::modules::shipped

#endif  // !_WIN32
