// A shipped core starts only helpers signed by its own team (modules/HelperSignature.h). The decision is
// tested through the policy seam on every build; the Security.framework calls get a real smoke test.
#include "modules/HelperSignature.h"
#include "modules/PosixChildProcess.h"

#include <gtest/gtest.h>

#include <fstream>
#include <string>

#include <unistd.h>

namespace {
using namespace corevideo::modules;
using helper_signature::FileIdentity;
using helper_signature::Policy;
using helper_signature::Verdict;

Policy shippedPolicy(Verdict verdict, int* checks, std::optional<std::string> team = std::string("TEAM123456"),
                     FileIdentity* identity = nullptr) {
  Policy policy;
  policy.shipped = true;
  policy.ownTeam = [team] { return team; };
  policy.check = [verdict, checks](const std::string&, const std::string& expectedTeam) {
    if (checks) ++*checks;
    EXPECT_EQ(expectedTeam, "TEAM123456") << "the requirement is built from the running team";
    return verdict;
  };
  if (identity) policy.identity = [identity](const std::string&) { return std::optional<FileIdentity>(*identity); };
  else policy.identity = [](const std::string&) { return std::optional<FileIdentity>(FileIdentity{1, 2, 3, 4, 5}); };
  return policy;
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
  for (const auto& [verdict, allowed] : std::vector<std::pair<Verdict, bool>>{
           {Verdict::Valid, true}, {Verdict::WrongTeam, false}, {Verdict::Unsigned, false}, {Verdict::Invalid, false}}) {
    helper_signature::Cache cache;
    const auto refusal = cache.refusal("/x/engine", "the Zoom engine", shippedPolicy(verdict, nullptr));
    if (allowed) {
      EXPECT_EQ(refusal, "");
    } else {
      EXPECT_EQ(refusal, "CoreVideo Pro will not start the Zoom engine: its signature does not match this copy of "
                         "CoreVideo Pro; reinstall CoreVideo Pro.");
    }
  }
}

TEST(HelperSignature, VerifiedOncePerFileIdentityAndAgainWhenTheFileChanges) {
  helper_signature::Cache cache;
  int checks = 0;
  FileIdentity identity{1, 2, 3, 4, 5};
  auto policy = shippedPolicy(Verdict::Valid, &checks, std::string("TEAM123456"), &identity);
  EXPECT_EQ(cache.refusal("/x/ffmpeg", "ffmpeg", policy), "");
  EXPECT_EQ(cache.refusal("/x/ffmpeg", "ffmpeg", policy), "");
  EXPECT_EQ(checks, 1) << "the second call is a cache hit";
  identity.mtimeSec = 99;  // replaced after verification
  policy.check = [&checks](const std::string&, const std::string&) { ++checks; return Verdict::WrongTeam; };
  EXPECT_NE(cache.refusal("/x/ffmpeg", "ffmpeg", policy), "") << "a changed file is verified again and refused";
  EXPECT_EQ(checks, 2);
  auto missing = policy;
  missing.identity = [](const std::string&) { return std::optional<FileIdentity>(); };
  EXPECT_NE(cache.refusal("/x/gone", "ffmpeg", missing), "") << "a missing helper is never run unchecked";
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
