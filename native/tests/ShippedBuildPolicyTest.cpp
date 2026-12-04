// A SHIPPED core (COREVIDEO_SHIPPED_BUILD) executes and loads only what it can trust
// (modules/ShippedBuildPolicy.h). Every rule is tested on BOTH settings in every build: the setting
// is a parameter, and the build flag only picks its default.
#include "modules/NdiRuntimeCandidates.h"
#include "modules/PosixChildProcess.h"
#include "modules/PosixExecutableLocator.h"
#include "modules/ShippedBuildPolicy.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

namespace {
namespace fs = std::filesystem;
using namespace corevideo::modules;
using shipped::PathStatus;

// An lstat over a described tree: path -> (uid, mode). Anything not described does not exist.
struct FakeTree {
  std::map<std::string, PathStatus> nodes;
  std::map<std::string, std::string> links;  // realpath answers
  shipped::LstatFn lstat() const {
    return [this](const std::string& path) -> std::optional<PathStatus> {
      const auto found = nodes.find(path);
      if (found == nodes.end()) return std::nullopt;
      return found->second;
    };
  }
  shipped::RealpathFn realpath() const {
    return [this](const std::string& path) -> std::optional<std::string> {
      const auto link = links.find(path);
      if (link != links.end()) return link->second;
      if (nodes.count(path)) return path;
      return std::nullopt;
    };
  }
};

constexpr mode_t kDir = S_IFDIR | 0755, kFile = S_IFREG | 0755, kLink = S_IFLNK | 0777;

FakeTree rootOwnedNdiTree() {
  FakeTree tree;
  tree.nodes = {{"/", {0, kDir}}, {"/usr", {0, kDir}}, {"/usr/local", {0, kDir}}, {"/usr/local/lib", {0, kDir}},
                {"/usr/local/lib/libndi.dylib", {0, kFile}},
                {"/Library", {0, kDir}}, {"/Library/NDI SDK for Apple", {0, kDir}},
                {"/Library/NDI SDK for Apple/lib", {0, kDir}}, {"/Library/NDI SDK for Apple/lib/macOS", {0, kDir}},
                {"/Library/NDI SDK for Apple/lib/macOS/libndi.dylib", {0, kFile}}};
  return tree;
}

struct FakeEnv {
  std::map<std::string, std::string> values;
  const char* operator()(const char* name) const {
    const auto found = values.find(name);
    return found == values.end() ? nullptr : found->second.c_str();
  }
};

struct TempTree {
  fs::path root;
  TempTree() {
    char pattern[] = "/tmp/cvp-shipped-policy-XXXXXX";
    root = fs::path(::mkdtemp(pattern));
    root = fs::canonical(root);
  }
  ~TempTree() {
    std::error_code ignored;
    fs::remove_all(root, ignored);
  }
  fs::path file(const fs::path& relative, bool executable = true) const {
    const auto path = root / relative;
    fs::create_directories(path.parent_path());
    std::ofstream(path) << "#!/bin/sh\nexit 0\n";
    ::chmod(path.c_str(), executable ? 0755 : 0644);
    return path;
  }
};
}  // namespace

TEST(ShippedBuildPolicy, RootLockedChainNeedsRootOwnershipAndNoGroupOrOtherWrite) {
  auto tree = rootOwnedNdiTree();
  EXPECT_TRUE(shipped::rootLockedChain("/usr/local/lib/libndi.dylib", tree.lstat()));
  EXPECT_FALSE(shipped::rootLockedChain("usr/local/lib/libndi.dylib", tree.lstat())) << "relative is refused";
  EXPECT_FALSE(shipped::rootLockedChain("/usr/local/lib/missing.dylib", tree.lstat())) << "missing is refused";
  auto userFile = tree;
  userFile.nodes["/usr/local/lib/libndi.dylib"] = {501, kFile};
  EXPECT_FALSE(shipped::rootLockedChain("/usr/local/lib/libndi.dylib", userFile.lstat())) << "a user-owned file";
  auto groupWritableDir = tree;
  groupWritableDir.nodes["/usr/local"] = {0, S_IFDIR | 0775};
  EXPECT_FALSE(shipped::rootLockedChain("/usr/local/lib/libndi.dylib", groupWritableDir.lstat()))
      << "a group-writable directory anywhere in the chain";
  auto userDir = tree;
  userDir.nodes["/usr/local/lib"] = {501, kDir};
  EXPECT_FALSE(shipped::rootLockedChain("/usr/local/lib/libndi.dylib", userDir.lstat())) << "a user-owned directory";
  auto otherWritableFile = tree;
  otherWritableFile.nodes["/usr/local/lib/libndi.dylib"] = {0, S_IFREG | 0757};
  EXPECT_FALSE(shipped::rootLockedChain("/usr/local/lib/libndi.dylib", otherWritableFile.lstat()));
}

TEST(ShippedBuildPolicy, ATrustedLibraryIsCheckedAsNamedAndAsResolved) {
  auto tree = rootOwnedNdiTree();
  EXPECT_TRUE(shipped::trustedSystemLibrary("/usr/local/lib/libndi.dylib", tree.lstat(), tree.realpath()));
  // A root-owned symlink into a user-writable place: the resolved chain fails.
  auto link = tree;
  link.nodes["/usr/local/lib/libndi.dylib"] = {0, kLink};
  link.nodes["/Users"] = {0, kDir};
  link.nodes["/Users/x"] = {501, kDir};
  link.nodes["/Users/x/libndi.dylib"] = {501, kFile};
  link.links["/usr/local/lib/libndi.dylib"] = "/Users/x/libndi.dylib";
  EXPECT_FALSE(shipped::trustedSystemLibrary("/usr/local/lib/libndi.dylib", link.lstat(), link.realpath()));
  // A root-owned symlink to a root-locked versioned file: accepted.
  auto versioned = tree;
  versioned.nodes["/usr/local/lib/libndi.dylib"] = {0, kLink};
  versioned.nodes["/usr/local/lib/libndi.5.dylib"] = {0, kFile};
  versioned.links["/usr/local/lib/libndi.dylib"] = "/usr/local/lib/libndi.5.dylib";
  EXPECT_TRUE(shipped::trustedSystemLibrary("/usr/local/lib/libndi.dylib", versioned.lstat(), versioned.realpath()));
  // A directory where a file should be.
  auto directory = tree;
  directory.nodes["/usr/local/lib/libndi.dylib"] = {0, kDir};
  EXPECT_FALSE(shipped::trustedSystemLibrary("/usr/local/lib/libndi.dylib", directory.lstat(), directory.realpath()));
  // The real file system: a file this test creates is not root-owned.
  TempTree temp;
  EXPECT_FALSE(shipped::trustedSystemLibrary(temp.file("libndi.dylib").string()));
}

#if defined(__APPLE__)
TEST(ShippedBuildPolicy, NdiCandidatesDeveloperSettingIsUnchanged) {
  FakeEnv env{{{"NDI_RUNTIME_DIR", "/tmp/evil"}}};
  const auto candidates = ndiLibraryCandidates(env, /*shipped=*/false, [](const std::string&) -> std::optional<std::string> { return std::nullopt; });
  const std::vector<std::string> expected = {"/tmp/evil/libndi.dylib", "/usr/local/lib/libndi.dylib",
                                             "/Library/NDI SDK for Apple/lib/macOS/libndi.dylib", "libndi.dylib"};
  EXPECT_EQ(candidates, expected) << "developer: environment, install locations, the bare leaf name";
}

TEST(ShippedBuildPolicy, NdiCandidatesShippedSettingTrustsOnlyRootLockedInstalls) {
  FakeEnv env{{{"NDI_RUNTIME_DIR", "/tmp/evil"}, {"NDI_RUNTIME_DIR_V5", "/tmp/evil"}, {"NDI_RUNTIME_DIR_V6", "/tmp/evil"}}};
  auto tree = rootOwnedNdiTree();
  const auto trusted = [&](const std::string& path) {
    return shipped::trustedSystemLibraryPath(path, tree.lstat(), tree.realpath());
  };
  const std::vector<std::string> both = {"/usr/local/lib/libndi.dylib", "/Library/NDI SDK for Apple/lib/macOS/libndi.dylib"};
  EXPECT_EQ(ndiLibraryCandidates(env, /*shipped=*/true, trusted), both)
      << "shipped: no NDI_RUNTIME_DIR*, no bare leaf name, only root-locked installs";
  tree.nodes["/usr/local"] = {501, kDir};  // e.g. an Intel Homebrew /usr/local
  EXPECT_EQ(ndiLibraryCandidates(env, true, trusted),
            std::vector<std::string>{"/Library/NDI SDK for Apple/lib/macOS/libndi.dylib"});
  EXPECT_TRUE(ndiLibraryCandidates(env, true, [](const std::string&) -> std::optional<std::string> { return std::nullopt; }).empty())
      << "nothing trusted: no candidate, so NDI reports runtime-missing";
  for (const auto& candidate : ndiLibraryCandidates(env, true, [](const std::string& p) -> std::optional<std::string> { return p; })) {
    EXPECT_EQ(candidate.front(), '/') << "shipped never tries a leaf name: " << candidate;
  }
}
#endif

TEST(ShippedBuildPolicy, TrustedRootsAreTheCoreDirectoryItsAppAndThePkgApp) {
  EXPECT_EQ(shipped::trustedHelperRoots("/Applications/CoreVideo Pro.app/Contents/Resources",
                                        [](const std::string& p) { return std::optional<std::string>(p); }),
            (std::vector<std::string>{"/Applications/CoreVideo Pro.app/Contents/Resources", "/Applications/CoreVideo Pro.app"}));
  EXPECT_EQ(shipped::trustedHelperRoots("/Library/Application Support/CoreVideo Pro",
                                        [](const std::string& p) { return std::optional<std::string>(p); }),
            (std::vector<std::string>{"/Library/Application Support/CoreVideo Pro", "/Applications/CoreVideo Pro.app"}));
  EXPECT_EQ(shipped::trustedHelperRoots("/Users/x/build", [](const std::string& p) { return std::optional<std::string>(p); }),
            std::vector<std::string>{"/Users/x/build"});
  EXPECT_TRUE(shipped::trustedHelperRoots("relative").empty());
}

TEST(ShippedBuildPolicy, AHelperPathIsAcceptedOnlyInsideTheRootsWithSymlinksResolved) {
  TempTree temp;
  const auto app = temp.root / "CoreVideo Pro.app";
  const auto engine = temp.file("CoreVideo Pro.app/Contents/Resources/corevideo-zoom-engine");
  const auto evil = temp.file("evil/engine");
  fs::create_symlink(evil, app / "Contents/Resources/sneaky");
  fs::create_directories(temp.root / "CoreVideo Pro.app-evil");
  const auto lookalike = temp.file("CoreVideo Pro.app-evil/engine");
  const auto roots = shipped::trustedHelperRoots((app / "Contents/Resources").string());
  EXPECT_EQ(shipped::acceptHelperPath(engine.c_str(), true, roots), engine.string());
  EXPECT_EQ(shipped::acceptHelperPath(evil.c_str(), true, roots), "") << "outside the bundle";
  EXPECT_EQ(shipped::acceptHelperPath((app / "Contents/Resources/sneaky").c_str(), true, roots), "")
      << "a symlink inside the bundle that points outside it";
  EXPECT_EQ(shipped::acceptHelperPath((app / "Contents/Resources/../../../evil/engine").c_str(), true, roots), "")
      << "dot-dot out of the bundle";
  EXPECT_EQ(shipped::acceptHelperPath(lookalike.c_str(), true, roots), "") << "a sibling whose name starts like the bundle";
  EXPECT_EQ(shipped::acceptHelperPath((app / "Contents/Resources/missing").c_str(), true, roots), "") << "missing";
  EXPECT_EQ(shipped::acceptHelperPath(evil.c_str(), false, roots), evil.string()) << "developer: unchanged";
  EXPECT_EQ(shipped::acceptHelperPath("", true, roots), "");
  EXPECT_EQ(shipped::acceptHelperPath(nullptr, false, roots), "");
}

namespace {
posix_exec::FfmpegSearch hostileSearch(const TempTree& temp, bool shippedSetting, const fs::path& exeDir) {
  posix_exec::FfmpegSearch search;
  const auto evil = (temp.root / "evil").string();
  search.getenv = [evil](const char* name) -> const char* {
    static std::string value;
    value = evil;
    const std::string n(name);
    return (n == "COREVIDEO_FFMPEG_BIN_DIR" || n == "COREVIDEO_FFMPEG_DIR" || n == "FFMPEG_BIN_DIR") ? value.c_str() : nullptr;
  };
  search.configuredDirectory = evil;
  search.executableDirectory = exeDir;
  search.currentDirectory = temp.root / "cwd";
  search.pathEnvironment = (temp.root / "path").string();
  search.fallbacks = {temp.root / "homebrew"};
  search.shipped = shippedSetting;
  return search;
}
}  // namespace

TEST(ShippedBuildPolicy, FfmpegShippedRunsOnlyTheBundlesCopy) {
  TempTree temp;
  for (const char* dir : {"evil", "cwd", "path", "homebrew"}) temp.file(fs::path(dir) / "ffmpeg");
  const auto resources = temp.root / "CoreVideo Pro.app/Contents/Resources";
  fs::create_directories(resources);
  // Shipped, bundle has no ffmpeg: nothing (the destination fails with ffmpeg-missing), never a fallback.
  EXPECT_EQ(posix_exec::resolveFfmpeg(hostileSearch(temp, true, resources)), "");
  // Shipped, the bundle's copy: that one.
  const auto bundled = temp.file("CoreVideo Pro.app/Contents/Resources/ffmpeg");
  EXPECT_EQ(posix_exec::resolveFfmpeg(hostileSearch(temp, true, resources)), bundled.string());
  // Shipped, the shell's variable naming the bundle's directory: accepted.
  auto named = hostileSearch(temp, true, temp.root / "elsewhere");
  named.configuredDirectory.clear();
  named.trustedRoots = std::vector<std::string>{resources.string()};
  named.getenv = [dir = resources.string()](const char* name) -> const char* {
    return std::string(name) == "COREVIDEO_FFMPEG_BIN_DIR" ? dir.c_str() : nullptr;
  };
  EXPECT_EQ(posix_exec::resolveFfmpeg(named), bundled.string());
}

TEST(ShippedBuildPolicy, FfmpegDeveloperSettingKeepsEveryFallback) {
  TempTree temp;
  const auto resources = temp.root / "CoreVideo Pro.app/Contents/Resources";
  fs::create_directories(resources);
  const auto evil = temp.file("evil/ffmpeg");
  EXPECT_EQ(posix_exec::resolveFfmpeg(hostileSearch(temp, false, resources)), evil.string())
      << "developer: the configured directory wins, as before";
  fs::remove(evil);
  const auto cwd = temp.file("cwd/ffmpeg");
  EXPECT_EQ(posix_exec::resolveFfmpeg(hostileSearch(temp, false, resources)), cwd.string()) << "then the cwd";
  fs::remove(cwd);
  const auto path = temp.file("path/ffmpeg");
  EXPECT_EQ(posix_exec::resolveFfmpeg(hostileSearch(temp, false, resources)), path.string()) << "then PATH";
  fs::remove(path);
  const auto brew = temp.file("homebrew/ffmpeg");
  EXPECT_EQ(posix_exec::resolveFfmpeg(hostileSearch(temp, false, resources)), brew.string()) << "then Homebrew";
}

TEST(ShippedBuildPolicy, TheBuildFlagOnlyPicksTheDefault) {
  posix_exec::FfmpegSearch search;
  EXPECT_EQ(search.shipped, shipped::kShippedBuild);
#if defined(COREVIDEO_SHIPPED_BUILD) && COREVIDEO_SHIPPED_BUILD
  EXPECT_TRUE(shipped::kShippedBuild);
#else
  EXPECT_FALSE(shipped::kShippedBuild);
#endif
}

// The path that was CHECKED is the path that runs: every accepting function returns the resolved real
// path, never the original value (a symlink swapped after the check cannot redirect the exec).
TEST(ShippedBuildPolicy, TheResolvedPathIsReturnedNeverTheLink) {
  TempTree temp;
  const auto resources = temp.root / "CoreVideo Pro.app/Contents/Resources";
  const auto engine = temp.file("CoreVideo Pro.app/Contents/Resources/corevideo-zoom-engine");
  const auto outside = temp.file("evil/engine");
  fs::create_symlink(engine, resources / "engine-link");
  fs::create_symlink(outside, resources / "outside-link");
  const auto roots = shipped::trustedHelperRoots(resources.string());
  const auto viaLink = (resources / "engine-link").string();
  EXPECT_EQ(shipped::acceptHelperPath(viaLink.c_str(), true, roots), engine.string())
      << "a link inside pointing inside returns the TARGET's real path, not the link";
  EXPECT_EQ(shipped::resolvedInsideTrustedRoots(viaLink, roots), std::optional<std::string>(engine.string()));
  EXPECT_EQ(shipped::acceptHelperPath((resources / "outside-link").c_str(), true, roots), "")
      << "a link inside pointing outside is refused";
  // ffmpeg: the returned (= spawned) path is the real one.
  const auto realFfmpeg = temp.file("CoreVideo Pro.app/Contents/Resources/bin/ffmpeg");
  fs::create_symlink(realFfmpeg, resources / "ffmpeg");
  posix_exec::FfmpegSearch search;
  search.getenv = [](const char*) -> const char* { return nullptr; };
  search.executableDirectory = resources;
  search.shipped = true;
  EXPECT_EQ(posix_exec::resolveFfmpeg(search), realFfmpeg.string()) << "the spawned ffmpeg is the checked real file";
}

TEST(ShippedBuildPolicy, NdiDlopensTheResolvedPathThatPassedTheOwnershipCheck) {
  auto tree = rootOwnedNdiTree();
  tree.nodes["/usr/local/lib/libndi.dylib"] = {0, kLink};
  tree.nodes["/usr/local/lib/libndi.6.dylib"] = {0, kFile};
  tree.links["/usr/local/lib/libndi.dylib"] = "/usr/local/lib/libndi.6.dylib";
  EXPECT_EQ(shipped::trustedSystemLibraryPath("/usr/local/lib/libndi.dylib", tree.lstat(), tree.realpath()),
            std::optional<std::string>("/usr/local/lib/libndi.6.dylib"));
#if defined(__APPLE__)
  const auto candidates = ndiLibraryCandidates(FakeEnv{}, true, [&](const std::string& path) {
    return shipped::trustedSystemLibraryPath(path, tree.lstat(), tree.realpath());
  });
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ(candidates.front(), "/usr/local/lib/libndi.6.dylib") << "the dlopen candidate is the resolved file, not the link";
#endif
}

// The seam: the child guard posix_spawn receives is resolveChildGuard()'s return (PosixChildProcess.h).
TEST(ShippedBuildPolicy, TheChildGuardSpawnedIsTheResolvedPathInsideTheCoreDirectory) {
  const auto exeDir = posix_exec::currentExecutableDirectory();
  ASSERT_FALSE(exeDir.empty());
  const auto real = exeDir / "corevideo-child-guard";
  ASSERT_TRUE(posix_exec::isExecutableFile(real)) << "the build puts corevideo-child-guard beside the test binary";
  const auto link = exeDir / "cvp-shipped-policy-guard-link";
  std::error_code ignored;
  fs::remove(link, ignored);
  fs::create_symlink(real, link);
  ::setenv("COREVIDEO_CHILD_GUARD_PATH", link.c_str(), 1);
  EXPECT_EQ(posix_child::resolveChildGuard(/*shippedBuild=*/true), fs::canonical(real).string()) << "shipped: the real path, not the link";
  EXPECT_EQ(posix_child::resolveChildGuard(/*shippedBuild=*/false), link.string()) << "developer: unchanged";
  ::setenv("COREVIDEO_CHILD_GUARD_PATH", "/bin/sh", 1);
  EXPECT_EQ(posix_child::resolveChildGuard(true), "") << "shipped: outside the core's directory is refused";
  ::unsetenv("COREVIDEO_CHILD_GUARD_PATH");
  fs::remove(link, ignored);
}

TEST(ShippedBuildPolicy, AnAclThatAllowsWritingFailsTheChainLikeModeBits) {
  auto tree = rootOwnedNdiTree();
  EXPECT_TRUE(shipped::rootLockedChain("/usr/local/lib/libndi.dylib", tree.lstat()));
  tree.nodes["/usr/local/lib"].aclAllowsWrite = true;
  EXPECT_FALSE(shipped::rootLockedChain("/usr/local/lib/libndi.dylib", tree.lstat())) << "an ACL granting write on a folder";
#if defined(__APPLE__)
  TempTree temp;
  const auto file = temp.file("acl-target");
  EXPECT_FALSE(shipped::aclAllowsWrite(file.string())) << "no extended ACL";
  ASSERT_EQ(std::system(("/bin/chmod +a 'everyone allow write' '" + file.string() + "'").c_str()), 0);
  EXPECT_TRUE(shipped::aclAllowsWrite(file.string())) << "an everyone-allow-write ACL is seen";
#endif
}

#if defined(__APPLE__)
TEST(ShippedBuildPolicy, APresentButUntrustedNdiInstallIsNamedNotCalledMissing) {
  const auto exists = [](const std::string& path) { return path == "/usr/local/lib/libndi.dylib"; };
  const auto untrusted = [](const std::string&) -> std::optional<std::string> { return std::nullopt; };
  const auto path = ndiUntrustedInstall(true, exists, untrusted);
  EXPECT_EQ(path, "/usr/local/lib/libndi.dylib");
  EXPECT_EQ(ndiRuntimeMissingWarning("missing", path),
            "NDI is installed where other software can change it (/usr/local/lib/libndi.dylib); CoreVideo Pro will not "
            "load it. Reinstall NDI Tools.");
  EXPECT_EQ(ndiUntrustedInstall(false, exists, untrusted), "") << "developer builds: unchanged";
  EXPECT_EQ(ndiUntrustedInstall(true, [](const std::string&) { return false; }, untrusted), "") << "nothing installed";
  EXPECT_EQ(ndiRuntimeMissingWarning("missing", ""),
            "NDI output needs the NDI runtime. Install NDI Tools from ndi.video, then restart CoreVideo Pro.");
}
#endif
