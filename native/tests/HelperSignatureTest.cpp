// A shipped core starts only helpers signed by its own team (modules/HelperSignature.h). The decision is
// tested through the policy seam on every build; the Security.framework calls get a real smoke test.
#include "modules/HelperSignature.h"
#include "modules/PosixChildProcess.h"

#include <gtest/gtest.h>

#include <climits>
#include <cstdlib>
#include <algorithm>
#include <atomic>
#include <tuple>
#include <chrono>
#include <fstream>
#include <thread>

#include <spawn.h>
#include <sys/wait.h>
#include <string>

#include <unistd.h>

extern char** environ;

namespace {
using namespace corevideo::modules;
using helper_signature::Policy;
using helper_signature::Verdict;

// The test executable is unsigned. In a COREVIDEO_SHIPPED_BUILD test build the production policy refuses
// every helper (fail closed), so this test process runs with the developer policy; the shipped behaviour is
// tested through the seams below and by ProductionPolicyInAShippedBuildFailsClosedForThisUnsignedBinary.
const bool kDeveloperPolicyForThisTestProcess = [] {
  helper_signature::activePolicy().shipped = false;
  return true;
}();

Policy shippedPolicy(Verdict verdict, int* checks, std::optional<std::string> team = std::string("TEAM123456"),
                     Verdict running = Verdict::Valid) {
  Policy policy;
  policy.shipped = true;
  policy.ownTeam = [team] { return team; };
  policy.check = [verdict, checks](const std::string&, const std::string& expectedTeam) {
    if (checks) ++*checks;
    EXPECT_EQ(expectedTeam, "TEAM123456") << "the requirement is built from the running team";
    return verdict;
  };
  policy.checkRunning = [running](pid_t, const std::string&) { return running; };
  return policy;
}

std::string tempFile(const std::string& contents) {
  char pattern[] = "/tmp/cvp-sig-helper-XXXXXX";
  const int fd = ::mkstemp(pattern);
  EXPECT_GE(fd, 0);
  (void)!::write(fd, contents.data(), contents.size());
  ::close(fd);
  return pattern;
}
}  // namespace

TEST(HelperSignature, OnlyADeveloperBuildSkipsTheCheck) {
  helper_signature::Cache cache;
  int checks = 0;
  auto developer = shippedPolicy(Verdict::WrongTeam, &checks);
  developer.shipped = false;
  EXPECT_EQ(cache.refusal("/x/engine", "the Zoom engine", developer), "") << "a developer build skips";
  EXPECT_EQ(checks, 0);
}

TEST(HelperSignature, AShippedCoreWithNoValidTeamRefusesEveryHelper) {
  helper_signature::Cache cache;
  const auto file = tempFile("helper");
  // No team: not validly signed itself, ad hoc, or any Security.framework error (all report nullopt).
  EXPECT_EQ(cache.refusal(file, "the Zoom engine", shippedPolicy(Verdict::Valid, nullptr, std::nullopt)),
            "This copy of CoreVideo Pro is not signed by its developer and will not start its helpers; reinstall CoreVideo Pro. (code H-self-0)");
  EXPECT_EQ(cache.runningRefusal(1, "/x", "x", shippedPolicy(Verdict::Valid, nullptr, std::nullopt)),
            helper_signature::selfRefusalSentence()) << "the running check fails closed too";
  // A team that is not ten upper-case letters or digits never reaches a requirement string.
  for (const char* bad : {"team123456", "TEAM12345", "TEAM\" or 1", ""}) {
    EXPECT_EQ(cache.refusal(file, "x", shippedPolicy(Verdict::Valid, nullptr, std::string(bad))), helper_signature::selfRefusalSentence()) << bad;
    EXPECT_EQ(helper_signature::requirementFor(bad), "");
  }
  EXPECT_EQ(helper_signature::requirementFor("ABCDE12345"),
            "anchor apple generic and certificate 1[field.1.2.840.113635.100.6.2.6] exists and "
            "certificate leaf[field.1.2.840.113635.100.6.1.13] exists and certificate leaf[subject.OU] = \"ABCDE12345\"")
      << "the Developer ID requirement";
  ::unlink(file.c_str());
}

#if defined(COREVIDEO_SHIPPED_BUILD) && COREVIDEO_SHIPPED_BUILD && defined(__APPLE__)
TEST(HelperSignature, ProductionPolicyInAShippedBuildFailsClosedForThisUnsignedBinary) {
  const auto policy = helper_signature::productionPolicy();
  EXPECT_TRUE(policy.shipped);
  EXPECT_EQ(policy.ownTeam().team, std::nullopt) << "this unsigned test binary has no validated team";
  EXPECT_NE(policy.ownTeam().status, 0) << "and the self check's OSStatus is kept for the code";
  helper_signature::Cache cache;
  EXPECT_EQ(cache.refusal("/usr/bin/true", "x", policy), helper_signature::selfRefusalSentence(policy.ownTeam().status));
}
#endif

TEST(HelperSignature, AnAppBundleExecutableIsVerifiedAsABundleOnEveryStart) {
  EXPECT_EQ(helper_signature::enclosingBundleOfExecutable("/A/CoreVideo Pro.app/Contents/Resources/corevideo-zoom-engine.app/Contents/MacOS/corevideo-zoom-engine"),
            "/A/CoreVideo Pro.app/Contents/Resources/corevideo-zoom-engine.app");
  EXPECT_EQ(helper_signature::enclosingBundleOfExecutable("/A/Resources/ffmpeg"), "");
  char dir[] = "/tmp/cvp-sig-bundle-XXXXXX";
  ASSERT_NE(::mkdtemp(dir), nullptr);
  const std::string exe = std::string(dir) + "/E.app/Contents/MacOS/E";
  ASSERT_EQ(std::system(("/bin/mkdir -p '" + std::string(dir) + "/E.app/Contents/MacOS'").c_str()), 0);
  { std::ofstream out(exe); out << "x"; }
  helper_signature::Cache cache;
  int checks = 0;
  const auto policy = shippedPolicy(Verdict::Valid, &checks);
  EXPECT_EQ(cache.refusal(exe, "the Zoom engine", policy), "");
  EXPECT_EQ(cache.refusal(exe, "the Zoom engine", policy), "");
  EXPECT_EQ(checks, 2) << "never cached: a change inside Contents/Frameworks changes no cheap key";
  std::system(("/bin/rm -rf '" + std::string(dir) + "'").c_str());
}

TEST(HelperSignature, OneVerificationPerHelperAtATime) {
  const auto file = tempFile("helper");
  helper_signature::Cache cache;
  std::atomic<int> concurrent{0}, maxConcurrent{0}, checks{0};
  Policy policy = shippedPolicy(Verdict::Valid, nullptr);
  policy.check = [&](const std::string&, const std::string&) {
    const int now = ++concurrent;
    int seen = maxConcurrent.load();
    while (now > seen && !maxConcurrent.compare_exchange_weak(seen, now)) {}
    ++checks;
    ::usleep(100000);
    --concurrent;
    return Verdict::Valid;
  };
  std::thread a([&] { (void)cache.refusal(file, "x", policy); });
  std::thread b([&] { (void)cache.refusal(file, "x", policy); });
  a.join();
  b.join();
  EXPECT_EQ(maxConcurrent.load(), 1) << "the second caller waited";
  EXPECT_EQ(checks.load(), 1) << "and used the first caller's result";
  ::unlink(file.c_str());
}

TEST(HelperSignature, ValidRunsWrongTeamUnsignedAndInvalidAreRefusedWithOneSentence) {
  const auto file = tempFile("helper");
  for (const auto& [verdict, allowed] : std::vector<std::pair<Verdict, bool>>{
           {Verdict::Valid, true}, {Verdict::WrongTeam, false}, {Verdict::Unsigned, false}, {Verdict::Invalid, false}}) {
    helper_signature::Cache cache;
    const auto refusal = cache.refusal(file, "the Zoom engine", shippedPolicy(verdict, nullptr));
    if (allowed) {
      EXPECT_EQ(refusal, "");
    } else {
      EXPECT_EQ(refusal, "CoreVideo Pro will not start the Zoom engine: its signature does not match this copy of "
                         "CoreVideo Pro; reinstall CoreVideo Pro. (code H-file-0)");
    }
  }
  helper_signature::Cache cache;
  EXPECT_NE(cache.refusal("/nonexistent/cvp-helper", "ffmpeg", shippedPolicy(Verdict::Valid, nullptr)), "")
      << "a missing helper is never run unchecked";
  ::unlink(file.c_str());
}

TEST(HelperSignature, VerifiedOncePerFileIdentityAndAgainWhenTheFileChanges) {
  const auto file = tempFile("v1");
  helper_signature::Cache cache;
  int checks = 0;
  auto policy = shippedPolicy(Verdict::Valid, &checks);
  EXPECT_EQ(cache.refusal(file, "ffmpeg", policy), "");
  EXPECT_EQ(cache.refusal(file, "ffmpeg", policy), "");
  EXPECT_EQ(checks, 1) << "an unchanged file is verified once";
  {
    std::ofstream out(file, std::ios::app);
    out << "replaced after verification";
  }
  policy.check = [&checks](const std::string&, const std::string&) { ++checks; return Verdict::WrongTeam; };
  EXPECT_NE(cache.refusal(file, "ffmpeg", policy), "") << "a changed file is verified again and refused";
  EXPECT_EQ(checks, 2);
  ::unlink(file.c_str());
}

TEST(HelperSignature, NonRegularHelperIsRefusedBeforeSignatureValidation) {
  helper_signature::Cache cache;
  int checks = 0;
  const auto refusal = cache.refusal("/dev/null", "test helper", shippedPolicy(Verdict::Valid, &checks));
  EXPECT_NE(refusal.find("(code H-file-" + std::to_string(EINVAL) + ")"), std::string::npos);
  EXPECT_EQ(checks, 0);
}

TEST(HelperSignature, AFileSwappedDuringTheCheckIsRefusedAndNotCached) {
  const auto file = tempFile("original");
  const auto other = tempFile("attacker");
  helper_signature::Cache cache;
  int checks = 0;
  auto policy = shippedPolicy(Verdict::Valid, &checks);
  policy.check = [&](const std::string&, const std::string&) {
    if (++checks == 1) ::rename(other.c_str(), file.c_str());  // swapped mid-verification
    return Verdict::Valid;
  };
  const auto swapped = cache.acquire(file, "ffmpeg", policy);
  EXPECT_NE(swapped.refusal, "") << "the verified file is not the one at the path any more";
  const auto next = cache.acquire(file, "ffmpeg", policy);
  EXPECT_EQ(next.refusal, "") << "the new file is verified afresh";
  EXPECT_EQ(checks, 2) << "the swapped verdict was never cached";
  EXPECT_GE(next.fd, 0) << "the verified file is held open for the spawn";
  char real[PATH_MAX] = {};
  ASSERT_NE(::realpath(file.c_str(), real), nullptr);
  EXPECT_EQ(next.resolvedPath, std::string(real)) << "the resolved path is what gets spawned";
  ::unlink(file.c_str());
}

TEST(HelperSignature, ARunningChildThatFailsItsPidCheckIsKilledBeforeItRuns) {
  char marker[] = "/tmp/cvp-sig-running-XXXXXX";
  const int fd = ::mkstemp(marker);
  ASSERT_GE(fd, 0);
  ::close(fd);
  ::unlink(marker);
  {
    // The file check passes; the RUNNING process does not (e.g. swapped after the stat).
    helper_signature::ScopedPolicyForTest seam(shippedPolicy(Verdict::Valid, nullptr, std::string("TEAM123456"), Verdict::WrongTeam));
    posix_child::SpawnRequest request;
    request.executable = COREVIDEO_POSIX_CHILD_PROBE_PATH;
    request.arguments = {"sleep", "0", marker};
    request.guard = false;
    const auto result = posix_child::spawn(request);
    EXPECT_EQ(result.pid, 0);
    EXPECT_EQ(result.error, EPERM);
    EXPECT_NE(result.refusal.find("its signature does not match"), std::string::npos);
  }
  ::usleep(200000);
  EXPECT_NE(::access(marker, F_OK), 0) << "started suspended and killed: it never ran an instruction of its own";
}

TEST(HelperSignature, TheSpawnSeamStartsNothingForARefusedHelper) {
  char marker[] = "/tmp/cvp-sig-marker-XXXXXX";
  const int fd = ::mkstemp(marker);
  ASSERT_GE(fd, 0);
  ::close(fd);
  ::unlink(marker);
  {
    helper_signature::ScopedPolicyForTest seam(shippedPolicy(Verdict::WrongTeam, nullptr));
    posix_child::SpawnRequest request;
    request.executable = COREVIDEO_POSIX_CHILD_PROBE_PATH;
    request.arguments = {"sleep", "0", marker};
    request.guard = false;
    const auto result = posix_child::spawn(request);
    EXPECT_EQ(result.pid, 0);
    EXPECT_EQ(result.error, EPERM);
    EXPECT_NE(result.refusal.find("its signature does not match this copy of CoreVideo Pro"), std::string::npos);
  }
  ::usleep(200000);
  EXPECT_NE(::access(marker, F_OK), 0) << "the refused helper never ran";
  {
    helper_signature::ScopedPolicyForTest seam(shippedPolicy(Verdict::Valid, nullptr));
    posix_child::SpawnRequest request;
    request.executable = COREVIDEO_POSIX_CHILD_PROBE_PATH;
    request.arguments = {"sleep", "0", marker};
    request.guard = false;
    const auto result = posix_child::spawn(request);
    ASSERT_GT(result.pid, 0);
    int status = 0;
    ::waitpid(result.pid, &status, 0);
  }
  EXPECT_EQ(::access(marker, F_OK), 0) << "a valid helper runs";
  ::unlink(marker);
}

#if defined(__APPLE__)
TEST(HelperSignature, RealFrameworkAcceptsAValidlySignedSystemBinaryAndItsRunningProcess) {
  // Positive: /bin/sleep is signed by Apple; a requirement for its own anchor accepts it, as a file and
  // as a running (suspended) process, so the code path does accept something.
  EXPECT_EQ(helper_signature::checkPathWithRequirement("/bin/sleep", "anchor apple", false).verdict, Verdict::Valid);
  pid_t pid = 0;
  posix_spawnattr_t attributes;
  posix_spawnattr_init(&attributes);
  posix_spawnattr_setflags(&attributes, POSIX_SPAWN_START_SUSPENDED);
  const char* argv[] = {"/bin/sleep", "5", nullptr};
  ASSERT_EQ(::posix_spawn(&pid, "/bin/sleep", nullptr, &attributes, const_cast<char**>(argv), environ), 0);
  posix_spawnattr_destroy(&attributes);
  EXPECT_EQ(helper_signature::checkPidWithRequirement(pid, "anchor apple").verdict, Verdict::Valid) << "the running process by pid";
  EXPECT_EQ(helper_signature::checkRunningProcess(pid, "ABCDE12345").verdict, Verdict::WrongTeam) << "not that Developer ID team";
  ::kill(pid, SIGKILL);
  int status = 0;
  ::waitpid(pid, &status, 0);
}

TEST(HelperSignature, ABundleWithAModifiedNestedFileIsInvalid) {
  char dir[] = "/tmp/cvp-sig-nested-XXXXXX";
  ASSERT_NE(::mkdtemp(dir), nullptr);
  const std::string root = dir, app = root + "/N.app";
  const std::string script =
      "set -e; mkdir -p '" + app + "/Contents/MacOS' '" + app + "/Contents/Frameworks';"
      "cp /usr/bin/true '" + app + "/Contents/MacOS/N';"
      "cp /usr/bin/true '" + app + "/Contents/Frameworks/helper';"
      "printf '<?xml version=\"1.0\"?><plist version=\"1.0\"><dict><key>CFBundleExecutable</key><string>N</string>"
      "<key>CFBundleIdentifier</key><string>test.cvp.nested</string></dict></plist>' > '" + app + "/Contents/Info.plist';"
      "/usr/bin/codesign --force -s - '" + app + "/Contents/Frameworks/helper' 2>/dev/null;"
      "/usr/bin/codesign --force -s - '" + app + "' 2>/dev/null";
  ASSERT_EQ(std::system(script.c_str()), 0) << "ad-hoc signing a temp bundle";
  const auto exe = app + "/Contents/MacOS/N";
  EXPECT_EQ(helper_signature::checkPathWithRequirement(exe, "", true).verdict, Verdict::Valid) << "intact: valid as a bundle";
  { std::ofstream out(app + "/Contents/Frameworks/helper", std::ios::app); out << "tampered"; }
  EXPECT_NE(helper_signature::checkPathWithRequirement(exe, "", true).verdict, Verdict::Valid)
      << "one nested file modified: the bundle check (nested code) fails";
  std::system(("/bin/rm -rf '" + root + "'").c_str());
}

TEST(HelperSignature, RealSecurityFrameworkSmoke) {
  EXPECT_EQ(helper_signature::runningTeamIdentifier().team, std::nullopt) << "the test binary is not Developer ID signed: no validated team";
  EXPECT_EQ(helper_signature::checkSignature("/usr/bin/true", "ABCDE12345").verdict, Verdict::WrongTeam)
      << "Apple-signed, not that team";
  char script[] = "/tmp/cvp-sig-unsigned-XXXXXX";
  const int fd = ::mkstemp(script);
  ASSERT_GE(fd, 0);
  ::write(fd, "#!/bin/sh\nexit 0\n", 17);
  ::close(fd);
  EXPECT_NE(helper_signature::checkSignature(script, "ABCDE12345").verdict, Verdict::Valid) << "an unsigned file";
  ::unlink(script);
}
#endif

#if defined(__APPLE__)
TEST(HelperSignature, TheGuardStartsItsTargetOnlyWhenTheRunningTargetMatchesTheTeam) {
  char marker[] = "/tmp/cvp-sig-guard-XXXXXX";
  const int fd = ::mkstemp(marker);
  ASSERT_GE(fd, 0);
  ::close(fd);
  ::unlink(marker);
  int lifeline[2];
  ASSERT_EQ(::pipe(lifeline), 0);
  const std::string command = std::string("'") + COREVIDEO_CHILD_GUARD_PATH + "' --lifeline-fd " + std::to_string(lifeline[0]) +
                              " --require-team ABCDE12345 -- '" + COREVIDEO_POSIX_CHILD_PROBE_PATH + "' sleep 0 " + marker + " 2>&1";
  FILE* pipe = ::popen(command.c_str(), "r");
  ASSERT_NE(pipe, nullptr);
  std::string output;
  char buffer[512] = {};
  while (std::fgets(buffer, sizeof(buffer), pipe)) output += buffer;
  const int status = ::pclose(pipe);
  ::close(lifeline[0]);
  ::close(lifeline[1]);
  EXPECT_NE(output.find("[helper-signature] refused stage=pid status="), std::string::npos) << output;
  EXPECT_NE(output.find("its signature does not match this copy of CoreVideo Pro; reinstall CoreVideo Pro. (code H-pid-"),
            std::string::npos) << output;
  EXPECT_EQ(WEXITSTATUS(status), 126);
  EXPECT_NE(::access(marker, F_OK), 0) << "the unsigned target was started suspended and killed by the guard";
}
#endif


TEST(HelperSignature, EveryRefusalCarriesItsStageAndStatusAndLogsOneLine) {
  const auto file = tempFile("helper");
  helper_signature::Cache cache;
  Policy policy = shippedPolicy(Verdict::Valid, nullptr);
  policy.check = [](const std::string&, const std::string&) { return helper_signature::Outcome{Verdict::WrongTeam, -67050}; };
  // Capture this process's stderr while refusing.
  int saved = ::dup(2), pipeFds[2];
  ASSERT_EQ(::pipe(pipeFds), 0);
  ::dup2(pipeFds[1], 2);
  const auto refusal = cache.refusal(file, "ffmpeg", policy);
  std::fflush(stderr);
  ::dup2(saved, 2);
  ::close(saved);
  ::close(pipeFds[1]);
  char buffer[1024] = {};
  const auto got = ::read(pipeFds[0], buffer, sizeof(buffer) - 1);
  ::close(pipeFds[0]);
  EXPECT_NE(refusal.find("reinstall CoreVideo Pro. (code H-file--67050)"), std::string::npos) << refusal;
  const std::string line(buffer, got > 0 ? static_cast<size_t>(got) : 0);
  EXPECT_NE(line.find("[helper-signature] refused stage=file status=-67050 ("), std::string::npos) << line;
  EXPECT_EQ(std::count(line.begin(), line.end(), '\n'), 1) << "exactly one line";
  EXPECT_EQ(helper_signature::displayName("/Users/x/Applications/CoreVideo Pro.app/Contents/Resources/ffmpeg"),
            "CoreVideo Pro.app/Contents/Resources/ffmpeg") << "bundle-relative, never the home folder";
  EXPECT_EQ(helper_signature::displayName("/opt/x/ffmpeg"), "ffmpeg");
#if defined(__APPLE__)
  EXPECT_FALSE(helper_signature::securityMessage(-67050).empty()) << "the OSStatus text";
#endif
  ::unlink(file.c_str());
}

TEST(HelperSignature, AStalledVerificationIsRefusedAtItsDeadlineWithItsOwnCode) {
  const auto file = tempFile("helper");
  helper_signature::Cache cache;
  Policy policy = shippedPolicy(Verdict::Valid, nullptr);
  policy.fileDeadline = std::chrono::milliseconds(200);
  policy.check = [](const std::string&, const std::string&) {
    std::this_thread::sleep_for(std::chrono::seconds(2));  // a stalled framework call
    return helper_signature::Outcome{Verdict::Valid, 0};
  };
  const auto start = std::chrono::steady_clock::now();
  const auto refusal = cache.refusal(file, "ffmpeg", policy);
  const auto took = std::chrono::steady_clock::now() - start;
  EXPECT_NE(refusal.find("(code H-timeout-200)"), std::string::npos) << refusal;
  EXPECT_LT(took, std::chrono::milliseconds(1500)) << "refused at the deadline, not after the stall";
  // The path lock is not held past the deadline: a second caller is not blocked for the stall either.
  const auto again = std::chrono::steady_clock::now();
  (void)cache.refusal(file, "ffmpeg", policy);
  EXPECT_LT(std::chrono::steady_clock::now() - again, std::chrono::milliseconds(1500));
  // A stalled running check refuses too (the spawn site then kills the suspended child).
  Policy running = shippedPolicy(Verdict::Valid, nullptr);
  running.pidDeadline = std::chrono::milliseconds(200);
  running.checkRunning = [](pid_t, const std::string&) {
    std::this_thread::sleep_for(std::chrono::seconds(2));
    return helper_signature::Outcome{Verdict::Valid, 0};
  };
  EXPECT_NE(cache.runningRefusal(1, file, "ffmpeg", running).find("(code H-timeout-200)"), std::string::npos);
  EXPECT_TRUE(helper_signature::waitForAbandonedWorkers(std::chrono::seconds(10))) << "the stalled workers finish and are uncounted";
  ::unlink(file.c_str());
}

#if defined(__APPLE__) && defined(COREVIDEO_CHILD_GUARD_TEST_PATH)
namespace {
// Starts the TEST build of the guard with a lifeline pipe on fd 5; returns its pid.
pid_t startTestGuard(const std::vector<std::string>& args, int lifelineRead) {
  std::vector<std::string> all = {COREVIDEO_CHILD_GUARD_TEST_PATH, "--lifeline-fd", "5"};
  all.insert(all.end(), args.begin(), args.end());
  std::vector<char*> argv;
  for (auto& a : all) argv.push_back(const_cast<char*>(a.c_str()));
  argv.push_back(nullptr);
  // As the core starts it: close-on-exec by default, only stdio and the lifeline (fd 5) inherited, so the
  // write end of the lifeline stays in this test process alone.
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, lifelineRead, 5);
  posix_spawn_file_actions_addinherit_np(&actions, 1);
  posix_spawn_file_actions_addinherit_np(&actions, 2);
  posix_spawnattr_t attributes;
  posix_spawnattr_init(&attributes);
  posix_spawnattr_setflags(&attributes, POSIX_SPAWN_CLOEXEC_DEFAULT);
  pid_t pid = 0;
  const int rc = ::posix_spawn(&pid, all[0].c_str(), &actions, &attributes, argv.data(), environ);
  posix_spawn_file_actions_destroy(&actions);
  posix_spawnattr_destroy(&attributes);
  return rc == 0 ? pid : -1;
}

int childrenOf(pid_t parent) {
  FILE* p = ::popen(("/usr/bin/pgrep -P " + std::to_string(parent)).c_str(), "r");
  int count = 0;
  char line[64];
  while (p && std::fgets(line, sizeof(line), p)) ++count;
  if (p) ::pclose(p);
  return count;
}
}  // namespace

TEST(HelperSignature, TheGuardSuccessPathRunsTheChildAndTheLifelineStillEndsIt) {
  int lifeline[2];
  ASSERT_EQ(::pipe(lifeline), 0);
  char marker[] = "/tmp/cvp-sig-ran-XXXXXX";
  const int markerFd = ::mkstemp(marker);
  ASSERT_GE(markerFd, 0);
  ::close(markerFd);
  ::unlink(marker);
  // /bin/sh is Apple-signed (satisfies `anchor apple`): it proves it RAN by writing the marker, then waits.
  const pid_t guard = startTestGuard(
      {"--require-requirement", "anchor apple", "--", "/bin/sh", "-c", std::string("echo ran > ") + marker + "; exec /bin/sleep 30"},
      lifeline[0]);
  ASSERT_GT(guard, 0);
  ::close(lifeline[0]);
  ::usleep(1500000);
  EXPECT_EQ(::waitpid(guard, nullptr, WNOHANG), 0) << "the guard survived verification and its descriptor close";
  EXPECT_EQ(childrenOf(guard), 1) << "the verified child is running";
  EXPECT_EQ(::access(marker, F_OK), 0) << "the verified child ran (it wrote its marker)";
  ::unlink(marker);
  ::close(lifeline[1]);  // the core goes away
  int status = 0;
  pid_t reaped = 0;
  for (int i = 0; i < 100 && reaped == 0; ++i) {
    reaped = ::waitpid(guard, &status, WNOHANG);
    if (reaped == 0) ::usleep(50000);
  }
  EXPECT_EQ(reaped, guard) << "the lifeline still ends the guard (and its child)";
}

TEST(HelperSignature, AGuardHungInVerificationTimesOutOrFollowsTheLifelineWithNoOrphan) {
  char marker[] = "/tmp/cvp-sig-stall-XXXXXX";
  const int fd = ::mkstemp(marker);
  ASSERT_GE(fd, 0);
  ::close(fd);
  ::unlink(marker);
  {
    int lifeline[2];
    ASSERT_EQ(::pipe(lifeline), 0);
    const pid_t guard = startTestGuard({"--require-requirement", "stall", "--", COREVIDEO_POSIX_CHILD_PROBE_PATH, "sleep", "0", marker},
                                       lifeline[0]);
    ASSERT_GT(guard, 0);
    ::close(lifeline[0]);
    int status = 0;
    ASSERT_EQ(::waitpid(guard, &status, 0), guard);
    EXPECT_EQ(WEXITSTATUS(status), 126) << "refused at the (test) deadline";
    ::close(lifeline[1]);
  }
  {
    int lifeline[2];
    ASSERT_EQ(::pipe(lifeline), 0);
    const pid_t guard = startTestGuard({"--require-requirement", "stall", "--", COREVIDEO_POSIX_CHILD_PROBE_PATH, "sleep", "0", marker},
                                       lifeline[0]);
    ASSERT_GT(guard, 0);
    ::close(lifeline[0]);
    ::usleep(100000);
    ::close(lifeline[1]);  // the core goes away mid-verification
    int status = 0;
    ASSERT_EQ(::waitpid(guard, &status, 0), guard);
    EXPECT_EQ(WEXITSTATUS(status), 125) << "the guard followed its lifeline and killed the suspended child";
  }
  ::usleep(200000);
  EXPECT_NE(::access(marker, F_OK), 0) << "the suspended target never ran in either case";
}
#endif


TEST(HelperSignature, ASelfCheckThatStallsIsRefusedWithATimeoutAndRetriedNextTime) {
  helper_signature::SelfTeamCache cache;
  const auto stalled = cache.get([] {
    std::this_thread::sleep_for(std::chrono::milliseconds(800));
    return helper_signature::TeamResult{std::string("TEAM123456"), 0};
  }, std::chrono::milliseconds(100));
  EXPECT_EQ(stalled.team, std::nullopt);
  EXPECT_EQ(stalled.stage, "timeout");
  EXPECT_NE(helper_signature::selfRefusalSentence(stalled.status, stalled.stage).find("(code H-timeout-100)"), std::string::npos);
  const auto completed = cache.get([] { return helper_signature::TeamResult{std::string("TEAM123456"), 0}; }, std::chrono::milliseconds(1000));
  EXPECT_EQ(completed.team, std::optional<std::string>("TEAM123456")) << "a timed-out attempt is not cached: the next one runs";
  const auto cached = cache.get([] { return helper_signature::TeamResult{std::nullopt, -1}; }, std::chrono::milliseconds(1000));
  EXPECT_EQ(cached.team, std::optional<std::string>("TEAM123456")) << "a completed result is cached";
  // Through the policy: a shipped acquire refuses with the timeout code, stage self.
  const auto file = tempFile("helper");
  Policy policy = shippedPolicy(Verdict::Valid, nullptr);
  auto selfCache = std::make_shared<helper_signature::SelfTeamCache>();
  policy.ownTeam = [selfCache] {
    return selfCache->get([] {
      std::this_thread::sleep_for(std::chrono::milliseconds(800));
      return helper_signature::TeamResult{std::string("TEAM123456"), 0};
    }, std::chrono::milliseconds(100));
  };
  helper_signature::Cache c;
  EXPECT_NE(c.refusal(file, "x", policy).find("(code H-timeout-100)"), std::string::npos);
  EXPECT_TRUE(helper_signature::waitForAbandonedWorkers(std::chrono::seconds(5)));
  ::unlink(file.c_str());
}

TEST(HelperSignature, AbandonedWorkersAreCappedAndABusyCheckRefusesAtOnce) {
  ASSERT_TRUE(helper_signature::waitForAbandonedWorkers(std::chrono::seconds(10)));
  for (int i = 0; i < helper_signature::kMaxAbandonedWorkers; ++i) {
    const auto r = helper_signature::runWithDeadline([] {
      std::this_thread::sleep_for(std::chrono::milliseconds(700));
      return helper_signature::Outcome{Verdict::Valid, 0};
    }, std::chrono::milliseconds(10));
    EXPECT_EQ(r.kind, helper_signature::DeadlineResult::Kind::TimedOut);
  }
  EXPECT_EQ(helper_signature::abandonedWorkers().load(), helper_signature::kMaxAbandonedWorkers);
  const auto busy = helper_signature::runWithDeadline([] { return helper_signature::Outcome{Verdict::Valid, 0}; }, std::chrono::seconds(1));
  EXPECT_EQ(busy.kind, helper_signature::DeadlineResult::Kind::Busy) << "no fifth thread: refused at once";
  const auto file = tempFile("helper");
  helper_signature::Cache cache;
  EXPECT_NE(cache.refusal(file, "x", shippedPolicy(Verdict::Valid, nullptr)).find("(code H-busy-4)"), std::string::npos);
  EXPECT_TRUE(helper_signature::waitForAbandonedWorkers(std::chrono::seconds(5))) << "they finish and the count drops";
  EXPECT_EQ(cache.refusal(file, "x", shippedPolicy(Verdict::Valid, nullptr)), "") << "and checks run again";
  ::unlink(file.c_str());
}

TEST(HelperSignature, ConcurrentChecksCannotOverbookWorkerSlots) {
  ASSERT_TRUE(helper_signature::waitForAbandonedWorkers(std::chrono::seconds(5)));
  constexpr int attempts = helper_signature::kMaxAbandonedWorkers + 1;
  std::atomic<int> ready{0};
  std::atomic<int> busy{0};
  std::vector<std::thread> callers;
  for (int i = 0; i < attempts; ++i) {
    callers.emplace_back([&] {
      ++ready;
      while (ready.load() < attempts) std::this_thread::yield();
      const auto result = helper_signature::runWithDeadline([] {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        return helper_signature::Outcome{Verdict::Valid};
      }, std::chrono::milliseconds(100));
      if (result.kind == helper_signature::DeadlineResult::Kind::Busy) ++busy;
    });
  }
  for (auto& caller : callers) caller.join();
  EXPECT_EQ(busy.load(), 1);
  EXPECT_LE(helper_signature::abandonedWorkers().load(), helper_signature::kMaxAbandonedWorkers);
  EXPECT_TRUE(helper_signature::waitForAbandonedWorkers(std::chrono::seconds(5)));
}

TEST(HelperSignature, ACachedRefusalStillLogsItsOneLine) {
  const auto file = tempFile("helper");
  helper_signature::Cache cache;
  const auto policy = shippedPolicy(Verdict::WrongTeam, nullptr);
  (void)cache.refusal(file, "x", policy);
  int saved = ::dup(2), fds[2];
  ASSERT_EQ(::pipe(fds), 0);
  ::dup2(fds[1], 2);
  const auto again = cache.refusal(file, "x", policy);  // a cache hit
  std::fflush(stderr);
  ::dup2(saved, 2);
  ::close(saved);
  ::close(fds[1]);
  char buffer[512] = {};
  const auto got = ::read(fds[0], buffer, sizeof(buffer) - 1);
  ::close(fds[0]);
  const std::string line(buffer, got > 0 ? static_cast<size_t>(got) : 0);
  EXPECT_NE(again, "");
  EXPECT_EQ(std::count(line.begin(), line.end(), '\n'), 1) << line;
  EXPECT_NE(line.find("[helper-signature] refused stage=file"), std::string::npos) << line;
  ::unlink(file.c_str());
}

TEST(HelperSignature, AWaiterBehindAStalledCheckGetsOneDeadlineNotTwo) {
  const auto file = tempFile("helper");
  helper_signature::Cache cache;
  Policy policy = shippedPolicy(Verdict::Valid, nullptr);
  policy.fileDeadline = std::chrono::milliseconds(400);
  policy.check = [](const std::string&, const std::string&) {
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    return helper_signature::Outcome{Verdict::Valid, 0};
  };
  std::thread first([&] { (void)cache.refusal(file, "x", policy); });
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  const auto start = std::chrono::steady_clock::now();
  (void)cache.refusal(file, "x", policy);
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(750)) << "wait + check share one deadline";
  first.join();
  EXPECT_TRUE(helper_signature::waitForAbandonedWorkers(std::chrono::seconds(5)));
  ::unlink(file.c_str());
}

TEST(HelperSignature, UnrelatedVerificationCannotClearEngineStatus) {
  std::atomic<long long> started{0};
  helper_signature::ObserveVerification observe(started);
  {
    helper_signature::VerificationScope engineCheck;
    const auto engineStart = started.load();
    ASSERT_GT(engineStart, 0);
    std::thread prewarm([] { helper_signature::VerificationScope unrelatedCheck; });
    prewarm.join();
    EXPECT_EQ(started.load(), engineStart);
  }
  EXPECT_EQ(started.load(), 0);
}

TEST(HelperSignature, OnlyATimedOutEngineStartIsRetriedOnceAndTheStatusSaysSo) {
  EXPECT_EQ(helper_signature::engineCheckLabel(false, 0, 10000), "");
  EXPECT_EQ(helper_signature::engineCheckLabel(false, 9000, 10000), "") << "under 2 s: nothing";
  EXPECT_EQ(helper_signature::engineCheckLabel(false, 7000, 10000), "checking") << "past 2 s: Checking the Zoom engine…";
  EXPECT_EQ(helper_signature::engineCheckLabel(true, 0, 10000), "retrying");
  const std::string timeout = "CoreVideo Pro will not start x: … (code H-timeout-15000)";
  const std::string refusal = "CoreVideo Pro will not start x: … (code H-bundle--67050)";
  const std::string busy = "CoreVideo Pro will not start x: … (code H-busy-4)";
  for (const auto& [first, second, wantOk, wantAttempts] :
       std::vector<std::tuple<std::string, std::string, bool, int>>{{timeout, "", true, 2}, {timeout, timeout, false, 2}, {refusal, "", false, 1}, {busy, "", false, 1}}) {
    int attempts = 0;
    std::vector<bool> retrying;
    std::string error;
    const bool ok = helper_signature::startWithTimeoutRetry(
        [&](std::string& e) {
          ++attempts;
          e = attempts == 1 ? first : second;
          return !e.empty() ? false : true;
        },
        [&](bool r) { retrying.push_back(r); }, std::chrono::milliseconds(100), {}, error);
    EXPECT_EQ(ok, wantOk) << first << " / " << second;
    EXPECT_EQ(attempts, wantAttempts) << "a real refusal never retries; a timeout retries exactly once";
    if (wantAttempts == 2) EXPECT_EQ(retrying, (std::vector<bool>{true, false})) << "the status shows the retry while it runs";
  }
}
