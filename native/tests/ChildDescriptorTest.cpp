// The Zoom engine and the plug-in scan start through posix_child::spawn (close-on-exec by default,
// cwd "/"), so a descriptor the core opened WITHOUT close-on-exec never reaches them. The probe child
// reports what it has open. POSIX only (the Windows build starts both with CreateProcess, unchanged).
#include "core/PluginHostScan.h"
#include "modules/ZoomEngineProcess.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
// A descriptor the parent opened without close-on-exec, the shape every bare fork/exec leaked.
struct LeakyFd {
  int fd = ::open("/dev/null", O_RDONLY);  // no O_CLOEXEC on purpose
  ~LeakyFd() { if (fd >= 0) ::close(fd); }
};

bool reportHasFd(const std::string& report, int fd) {
  const auto line = report.substr(0, report.find('\n'));
  std::istringstream in(line.substr(line.find('=') + 1));
  int value = -1;
  while (in >> value) {
    if (value == fd) return true;
  }
  return false;
}
}  // namespace

TEST(ChildDescriptors, ThePluginScanChildGetsNoStrayCoreDescriptorAndRunsInRoot) {
  LeakyFd leaky;
  ASSERT_GE(leaky.fd, 3);
  ASSERT_EQ(::fcntl(leaky.fd, F_GETFD) & FD_CLOEXEC, 0);
  const auto report = corevideo::core::runPluginHostProcess(COREVIDEO_POSIX_CHILD_PROBE_PATH, {"report-fds"});
  ASSERT_NE(report.find("fds="), std::string::npos) << report;
  EXPECT_FALSE(reportHasFd(report, leaky.fd)) << "the scan child inherited fd " << leaky.fd << ": " << report;
  EXPECT_TRUE(reportHasFd(report, 1) && reportHasFd(report, 2)) << "stdout/stderr are the pipe: " << report;
  EXPECT_NE(report.find("cwd=/\n"), std::string::npos) << report;
}

TEST(ChildDescriptors, TheEngineChildGetsNoStrayCoreDescriptorAndRunsInRoot) {
  LeakyFd leaky;
  ASSERT_GE(leaky.fd, 3);
  char pattern[] = "/tmp/cvp-engine-fds-XXXXXX";
  const int out = ::mkstemp(pattern);
  ASSERT_GE(out, 0);
  ::close(out);
  ::setenv("COREVIDEO_TEST_PROBE_MODE", (std::string("report-fds-to ") + pattern).c_str(), 1);
  const pid_t pid = corevideo::modules::spawnZoomEngineChild(COREVIDEO_POSIX_CHILD_PROBE_PATH, "token-123").pid;
  ::unsetenv("COREVIDEO_TEST_PROBE_MODE");
  ASSERT_GT(pid, 0);
  int status = 0;
  ASSERT_EQ(::waitpid(pid, &status, 0), pid);
  std::ifstream in(pattern);
  std::stringstream text;
  text << in.rdbuf();
  ::unlink(pattern);
  const auto report = text.str();
  ASSERT_NE(report.find("fds="), std::string::npos) << report;
  EXPECT_FALSE(reportHasFd(report, leaky.fd)) << "the engine inherited fd " << leaky.fd << ": " << report;
  EXPECT_NE(report.find("cwd=/\n"), std::string::npos) << report;
}
