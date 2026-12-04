// A shipped core starts only helpers signed by its own team (modules/HelperSignature.h). The decision is
// tested through the policy seam on every build; the Security.framework calls get a real smoke test.
#include "modules/HelperSignature.h"
#include "modules/PosixChildProcess.h"

#include <gtest/gtest.h>

#include <climits>
#include <cstdlib>
#include <fstream>
#include <string>

#include <unistd.h>

namespace {
using namespace corevideo::modules;
using helper_signature::Policy;
using helper_signature::Verdict;

Policy shippedPolicy(Verdict verdict, int* checks, std::optional<std::string> team = std::string("TEAM123456")) {
  Policy policy;
  policy.shipped = true;
  policy.ownTeam = [team] { return team; };
  policy.check = [verdict, checks](const std::string&, const std::string& expectedTeam) {
    if (checks) ++*checks;
    EXPECT_EQ(expectedTeam, "TEAM123456") << "the requirement is built from the running team";
    return verdict;
  };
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

TEST(HelperSignature, ADeveloperBuildOrAnAdHocCoreNeverChecks) {
  helper_signature::Cache cache;
  int checks = 0;
  auto developer = shippedPolicy(Verdict::WrongTeam, &checks);
  developer.shipped = false;
  EXPECT_EQ(cache.refusal("/x/engine", "the Zoom engine", developer), "");
  auto adHoc = shippedPolicy(Verdict::WrongTeam, &checks, std::nullopt);
  EXPECT_EQ(cache.refusal("/x/engine", "the Zoom engine", adHoc), "") << "no team on the running core: a developer build";
  EXPECT_EQ(checks, 0);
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
                         "CoreVideo Pro; reinstall CoreVideo Pro.");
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
TEST(HelperSignature, RealSecurityFrameworkSmoke) {
  EXPECT_EQ(helper_signature::runningTeamIdentifier(), std::nullopt) << "the test binary is ad-hoc: no team";
  EXPECT_EQ(helper_signature::checkSignature("/usr/bin/true", "ABCDE12345"), Verdict::WrongTeam)
      << "Apple-signed, not that team";
  char script[] = "/tmp/cvp-sig-unsigned-XXXXXX";
  const int fd = ::mkstemp(script);
  ASSERT_GE(fd, 0);
  ::write(fd, "#!/bin/sh\nexit 0\n", 17);
  ::close(fd);
  EXPECT_NE(helper_signature::checkSignature(script, "ABCDE12345"), Verdict::Valid) << "an unsigned file";
  ::unlink(script);
}
#endif
