// #440 / T3.2. A browser source whose host died reported "browser host exited
// (code 3)" and showed a stalled tile. Exit 3 is the browser runtime missing
// beside the host (WebView2 until OGraf lane 1 Task 4, CEF since), and that is
// the one thing a tester can actually act on.

#include "modules/BrowserHostExitMessage.h"

#include <gtest/gtest.h>

#include "modules/BrowserHostRestartPolicy.h"

using corevideo::modules::browserHostExitMessage;
using corevideo::modules::BrowserHostRestartPolicy;
using corevideo::modules::isPermanentBrowserHostExit;
using corevideo::modules::kBrowserHostExitAdapterMismatch;
using corevideo::modules::kBrowserHostExitDeviceRemoved;
using corevideo::modules::kBrowserHostExitProfileFolderRefused;

TEST(BrowserHostExitMessage, TheMissingRuntimeSaysWhatToInstall) {
  const auto message = browserHostExitMessage(3);
  EXPECT_NE(message.find("libcef.dll"), std::string::npos) << message;
  EXPECT_EQ(message.find("WebView2"), std::string::npos) << message;
  // It must carry the action, not just the diagnosis.
  EXPECT_NE(message.find("Reinstall"), std::string::npos) << message;
  // And must not leak the raw code, which is what it replaces.
  EXPECT_EQ(message.find("code 3"), std::string::npos) << message;
}

// An unknown code keeps its number. Flattening every other death into a generic
// sentence would recreate the silence this replaces — the same rule the Zoom
// join reasons follow.
TEST(BrowserHostExitMessage, AnUnknownExitKeepsItsNumber) {
  for (const int code : {0, 1, 70, -1073741819}) {
    const auto message = browserHostExitMessage(code);
    EXPECT_NE(message.find(std::to_string(code)), std::string::npos) << message;
    EXPECT_EQ(message.find("WebView2"), std::string::npos) << message;
  }
}

// #1503 review: a refused profile folder (COREVIDEO_APP_DATA_DIR set but not an
// absolute path) is its own exit code and its own sentence, and it is
// permanent: restarting cannot fix the environment, so the adapter gives up at
// once instead of respawning five times.
TEST(BrowserHostExitMessage, ARefusedProfileFolderNamesTheVariableAndIsPermanent) {
  const auto message = browserHostExitMessage(kBrowserHostExitProfileFolderRefused);
  EXPECT_NE(message.find("COREVIDEO_APP_DATA_DIR"), std::string::npos) << message;
  EXPECT_EQ(message.find("WebView2 Runtime"), std::string::npos) << message;
  EXPECT_TRUE(isPermanentBrowserHostExit(kBrowserHostExitProfileFolderRefused));
  EXPECT_FALSE(isPermanentBrowserHostExit(3));
  EXPECT_FALSE(isPermanentBrowserHostExit(1));
  EXPECT_NE(kBrowserHostExitProfileFolderRefused, 3);
  EXPECT_NE(kBrowserHostExitProfileFolderRefused, 4);
}

// OGraf lane 1 Task 4 (#1571): the CEF host's own exits. An adapter mismatch
// is the words the core's texture import uses (Task 3) and is permanent; a
// removed device is not (the respawned host builds a new ring).
TEST(BrowserHostExitMessage, AdapterMismatchIsPermanentAndDeviceRemovedRestarts) {
  EXPECT_EQ(browserHostExitMessage(kBrowserHostExitAdapterMismatch), "browser texture adapter mismatch");
  EXPECT_TRUE(isPermanentBrowserHostExit(kBrowserHostExitAdapterMismatch));
  EXPECT_FALSE(isPermanentBrowserHostExit(kBrowserHostExitDeviceRemoved));
  EXPECT_NE(browserHostExitMessage(kBrowserHostExitDeviceRemoved).find("device removed"), std::string::npos);
  // 4 is the frame output, 5 the profile folder; 6 stays free for the Mac host plan.
  for (const int taken : {1, 2, 3, 4, 5, 6}) {
    EXPECT_NE(kBrowserHostExitAdapterMismatch, taken);
    EXPECT_NE(kBrowserHostExitDeviceRemoved, taken);
  }
}

// CEF's bootstrap ends with a FATAL check (STATUS_BREAKPOINT) when the host DLL
// is missing; the core reads the DWORD exit code as a negative int.
TEST(BrowserHostExitMessage, TheBootstrapFatalCheckNamesTheHostDll) {
  const auto message = browserHostExitMessage(static_cast<int>(0x80000003u));
  EXPECT_NE(message.find("corevideo-browser-host.dll"), std::string::npos) << message;
  EXPECT_NE(message.find("0x80000003"), std::string::npos) << message;
  EXPECT_FALSE(isPermanentBrowserHostExit(static_cast<int>(0x80000003u)));
}

TEST(BrowserHostRestartPolicy, APermanentFailureGivesUpAtOnceUntilReload) {
  BrowserHostRestartPolicy policy;
  policy.onPermanentFailure();
  EXPECT_TRUE(policy.gaveUp());
  EXPECT_FALSE(policy.shouldAttemptRestart(1'000'000'000));
  policy.reset();  // the operator reloads the source
  EXPECT_TRUE(policy.shouldAttemptRestart(0));
}

// #1607: a lost Chromium GPU process (CEF stops painting and does not answer a
// repaint request) is exit 9. It names the GPU and is not permanent: the normal
// backoff restart builds a new host with a fresh GPU process.
TEST(BrowserHostExitMessage, ExitNineNamesTheLostGpuProcessAndRestarts) {
  EXPECT_EQ(corevideo::modules::kBrowserHostExitGpuLost, 9);
  const auto message = browserHostExitMessage(corevideo::modules::kBrowserHostExitGpuLost);
  EXPECT_NE(message.find("GPU process"), std::string::npos) << message;
  EXPECT_NE(message.find("restarting"), std::string::npos) << message;
  EXPECT_EQ(message.find("code 9"), std::string::npos) << message;
  EXPECT_FALSE(isPermanentBrowserHostExit(corevideo::modules::kBrowserHostExitGpuLost));
  for (const int taken : {1, 2, 3, 4, 5, 6, 7, 8}) EXPECT_NE(corevideo::modules::kBrowserHostExitGpuLost, taken);
}

// OGraf lane 2 Task 4: an OGraf target host whose control pipe to the core is
// lost exits 10 and is restarted with backoff.
TEST(BrowserHostExitMessage, ExitTenNamesTheControlChannelAndRestarts) {
  EXPECT_EQ(corevideo::modules::kBrowserHostExitControlPipeLost, 10);
  const auto message = browserHostExitMessage(corevideo::modules::kBrowserHostExitControlPipeLost);
  EXPECT_EQ(message, std::string("OGraf renderer lost its control channel"));
  EXPECT_FALSE(isPermanentBrowserHostExit(corevideo::modules::kBrowserHostExitControlPipeLost));
}
