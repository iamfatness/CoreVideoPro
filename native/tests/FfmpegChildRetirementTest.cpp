#include "modules/FfmpegChildRetirement.h"
#include "modules/Interfaces.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <thread>

namespace {
// #1672: the stub child creates its pid file and writes the pid as two steps
// (open with truncate, then write). Reading as soon as the file EXISTS raced
// that write under suite load and read pid 0 ("the sender never launched the
// stubborn transport child" while it had). Wait until the file holds a whole,
// positive pid, within the same bound the callers already use.
long long awaitPidFile(const std::filesystem::path& marker, std::chrono::steady_clock::time_point deadline,
                       const std::function<void()>& poll = {}) {
  for (;;) {
    if (poll) poll();
    std::error_code error;
    if (std::filesystem::exists(marker, error)) {
      std::ifstream input(marker);
      long long pid = 0;
      if (input >> pid && pid > 0 && (input >> std::ws).eof()) return pid;
    }
    if (std::chrono::steady_clock::now() >= deadline) return 0;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
}

// #1672: the race itself. The file exists, empty, before its pid is written.
TEST(FfmpegChildRetirement, PidFileIsReadOnlyOnceItHoldsAWholePid) {
  namespace fs = std::filesystem;
  const fs::path marker = fs::temp_directory_path() /
      ("corevideo-pid-race-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".pid");
  { std::ofstream create(marker, std::ios::trunc); }  // exists, no pid yet
  std::thread writer([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    std::ofstream output(marker, std::ios::trunc);
    output << 4242;
  });
  EXPECT_EQ(awaitPidFile(marker, std::chrono::steady_clock::now() + std::chrono::seconds(10)), 4242);
  writer.join();
  { std::ofstream empty(marker, std::ios::trunc); }
  EXPECT_EQ(awaitPidFile(marker, std::chrono::steady_clock::now() + std::chrono::milliseconds(50)), 0)
      << "an empty pid file is not a pid";
  std::error_code error;
  fs::remove(marker, error);
}
}  // namespace

#ifdef _WIN32
#include <string>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

namespace {

HANDLE startStubbornChild() {
  STARTUPINFOA startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION child{};
  if (!::CreateProcessA(COREVIDEO_STUBBORN_FFMPEG_PATH, nullptr, nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &child)) {
    return nullptr;
  }
  ::CloseHandle(child.hThread);
  return child.hProcess;
}

TEST(FfmpegChildRetirement, StopReapsUncooperativeChildBeforeReplacementStarts) {
  HANDLE oldChild = startStubbornChild();
  ASSERT_NE(oldChild, nullptr) << "could not start the test child: " << ::GetLastError();
  ASSERT_EQ(::WaitForSingleObject(oldChild, 0), WAIT_TIMEOUT);

  // The child never reads stdin. The graceful timeout therefore expires, just
  // like an egress FFmpeg wedged on a slow destination.
  ASSERT_TRUE(corevideo::modules::retireFfmpegChild(oldChild, 20));
  EXPECT_EQ(::WaitForSingleObject(oldChild, 0), WAIT_OBJECT_0)
      << "a replacement would overlap a still-publishing child";

  HANDLE replacement = startStubbornChild();
  ASSERT_NE(replacement, nullptr);
  EXPECT_EQ(::WaitForSingleObject(oldChild, 0), WAIT_OBJECT_0);
  EXPECT_EQ(::WaitForSingleObject(replacement, 0), WAIT_TIMEOUT);
  EXPECT_TRUE(corevideo::modules::retireFfmpegChild(replacement, 20));
  ::CloseHandle(replacement);
  ::CloseHandle(oldChild);
}

TEST(FfmpegChildRetirement, SenderStopReapsItsActualTransportChild) {
#if COREVIDEO_WITH_RTMP_OUTPUT
  namespace fs = std::filesystem;
  const fs::path folder = fs::temp_directory_path() /
      ("corevideo-stop-child-" + std::to_string(::GetCurrentProcessId()));
  std::error_code error;
  fs::create_directories(folder, error);
  ASSERT_FALSE(error) << error.message();
  const fs::path ffmpeg = folder / "ffmpeg.exe";
  const fs::path marker = folder / "child.pid";
  fs::remove(marker, error);
  fs::copy_file(COREVIDEO_STUBBORN_FFMPEG_PATH, ffmpeg,
                fs::copy_options::overwrite_existing, error);
  ASSERT_FALSE(error) << error.message();
  ASSERT_TRUE(::SetEnvironmentVariableA("COREVIDEO_TEST_FFMPEG_PID_FILE", marker.string().c_str()));

  auto sender = corevideo::modules::createRtmpOutputSender();
  ASSERT_NE(sender, nullptr);
  corevideo::modules::OutputDestinationSettings settings;
  settings.id = "rtmp";
  settings.label = "RTMP";
  settings.protocol = "rtmp";
  settings.url = "rtmp://127.0.0.1:1/live";
  settings.streamKey = "stop-child";
  settings.ffmpegBinDirectory = folder.string();
  settings.videoCodec = "h264";
  corevideo::modules::ProgramFrame frame{16, 16, 2, 7, "stop-child", "d3d11"};
  frame.programFullBgra.width = 16;
  frame.programFullBgra.height = 16;
  frame.programFullBgra.bgra.assign(16u * 16u * 4u, 0x10);
  const auto opened = sender->sync({"rtmp"}, &frame, 0, {settings});
  ASSERT_FALSE(opened.senders.empty());

  // #754: a wait bound, not a budget. These tests condition-wait and only this
  // bound fails them, so it is sized for a loaded shared CI runner, not for the
  // quiet dev box where 2-3 s always sufficed.
  constexpr auto kWaitBound = std::chrono::seconds(60);
  const DWORD childPid = static_cast<DWORD>(awaitPidFile(marker, std::chrono::steady_clock::now() + kWaitBound));
  HANDLE child = childPid ? ::OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, childPid) : nullptr;
  EXPECT_NE(child, nullptr) << "the sender never launched the stubborn transport child";
  if (child) EXPECT_EQ(::WaitForSingleObject(child, 0), WAIT_TIMEOUT);

  sender->sync({}, nullptr, 1);
  if (child) {
    const DWORD stopped = ::WaitForSingleObject(child, 0);
    EXPECT_EQ(stopped, WAIT_OBJECT_0) << "the sender returned Stop while its old child was still alive";
    if (stopped != WAIT_OBJECT_0) {
      ::TerminateProcess(child, 1);
      ::WaitForSingleObject(child, 1000);
    }
  }
  fs::remove(marker, error);
  sender->sync({"rtmp"}, &frame, 2, {settings});
  const DWORD replacementPid =
      static_cast<DWORD>(awaitPidFile(marker, std::chrono::steady_clock::now() + kWaitBound));
  EXPECT_NE(replacementPid, 0u) << "restart did not launch a replacement child";
  EXPECT_NE(replacementPid, childPid);
  if (child) EXPECT_EQ(::WaitForSingleObject(child, 0), WAIT_OBJECT_0);
  sender->sync({}, nullptr, 3);
  if (child) ::CloseHandle(child);
  sender.reset();
  ::SetEnvironmentVariableA("COREVIDEO_TEST_FFMPEG_PID_FILE", nullptr);
  fs::remove(marker, error);
  fs::remove(ffmpeg, error);
  fs::remove(folder, error);
#endif
}

// #519: bytesSent is the byte count the FFmpeg child's stdin pipe actually
// accepted, not a configured-bitrate estimate that assumed 30 fps.
TEST(FfmpegChildRetirement, BytesSentCountsBytesWrittenToTransportStdin) {
#if COREVIDEO_WITH_RTMP_OUTPUT
  namespace fs = std::filesystem;
  const fs::path folder = fs::temp_directory_path() /
      ("corevideo-bytes-sent-" + std::to_string(::GetCurrentProcessId()));
  std::error_code error;
  fs::create_directories(folder, error);
  ASSERT_FALSE(error) << error.message();
  const fs::path ffmpeg = folder / "ffmpeg.exe";
  fs::copy_file(COREVIDEO_STUBBORN_FFMPEG_PATH, ffmpeg, fs::copy_options::overwrite_existing, error);
  ASSERT_FALSE(error) << error.message();
  // Raw CPU path: the bytes on stdin are then exactly the BGRA frames we hand over.
  ASSERT_TRUE(::SetEnvironmentVariableA("COREVIDEO_GPU_ENCODE", "0"));

  auto sender = corevideo::modules::createRtmpOutputSender();
  ASSERT_NE(sender, nullptr);
  corevideo::modules::OutputDestinationSettings settings;
  settings.id = "rtmp";
  settings.label = "RTMP";
  settings.protocol = "rtmp";
  settings.url = "rtmp://127.0.0.1:1/live";
  settings.streamKey = "bytes-sent";
  settings.ffmpegBinDirectory = folder.string();
  settings.videoCodec = "h264";
  constexpr int kWidth = 16, kHeight = 16;
  constexpr int64_t kFrameBytes = int64_t{kWidth} * kHeight * 4;

  // The stubborn child never drains stdin, so stay well inside the pipe buffer:
  // two frames are 2 KiB.
  constexpr auto kWaitBound = std::chrono::seconds(60);
  const auto deadline = std::chrono::steady_clock::now() + kWaitBound;
  corevideo::modules::OutputSenderSession session;
  int64_t frameNumber = 1;
  double elapsedMs = 0;
  while (std::chrono::steady_clock::now() < deadline) {
    corevideo::modules::ProgramFrame frame{kWidth, kHeight, frameNumber, 7, "bytes-sent", "d3d11"};
    frame.programFullBgra.width = kWidth;
    frame.programFullBgra.height = kHeight;
    frame.programFullBgra.bgra.assign(static_cast<size_t>(kFrameBytes), 0x10);
    session = sender->sync({"rtmp"}, &frame, elapsedMs, {settings});
    ++frameNumber;
    elapsedMs += 33.3;
    if (!session.senders.empty() && session.senders.front().framesSent >= 2) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_FALSE(session.senders.empty());
  const auto& rtmp = session.senders.front();
  EXPECT_GE(rtmp.framesSent, 2) << "the sender never accepted two frames: " << rtmp.lastResultCode
                                << " " << rtmp.warning;
  EXPECT_EQ(rtmp.bytesSent, rtmp.framesSent * kFrameBytes);
  EXPECT_FALSE(rtmp.latencyMs.has_value());

  sender->sync({}, nullptr, elapsedMs + 1);
  sender.reset();
  ::SetEnvironmentVariableA("COREVIDEO_GPU_ENCODE", nullptr);
  fs::remove(ffmpeg, error);
  fs::remove(folder, error);
#endif
}

// #1674: the raw FFmpeg path writes a Program-buffer held repeat as a picture
// and counts it (programHeldFrames). Repeats arrive on their own slots, so the
// wall pacer takes each; a burst after a stall (several at one instant) takes
// the first and refuses the rest, which are still counted as held frames because
// FFmpeg's constant-rate output repeats the same picture over those slots.
TEST(FfmpegChildRetirement, RawPathWritesAndCountsProgramBufferHeldRepeats) {
#if COREVIDEO_WITH_RTMP_OUTPUT
  namespace fs = std::filesystem;
  const fs::path folder = fs::temp_directory_path() /
      ("corevideo-held-repeats-" + std::to_string(::GetCurrentProcessId()));
  std::error_code error;
  fs::create_directories(folder, error);
  ASSERT_FALSE(error) << error.message();
  const fs::path ffmpeg = folder / "ffmpeg.exe";
  fs::copy_file(COREVIDEO_STUBBORN_FFMPEG_PATH, ffmpeg, fs::copy_options::overwrite_existing, error);
  ASSERT_FALSE(error) << error.message();
  ASSERT_TRUE(::SetEnvironmentVariableA("COREVIDEO_GPU_ENCODE", "0"));
  auto sender = corevideo::modules::createRtmpOutputSender();
  ASSERT_NE(sender, nullptr);
  corevideo::modules::OutputDestinationSettings settings;
  settings.id = "rtmp"; settings.label = "RTMP"; settings.protocol = "rtmp";
  settings.url = "rtmp://127.0.0.1:1/live"; settings.streamKey = "held-repeats";
  settings.ffmpegBinDirectory = folder.string(); settings.videoCodec = "h264"; settings.fps = 60;
  constexpr int kWidth = 16, kHeight = 16;
  auto frameAt = [&](int64_t number, int64_t slot) {
    corevideo::modules::ProgramFrame frame{kWidth, kHeight, number, 7, "held-repeats", "d3d11"};
    frame.programFullBgra.width = kWidth; frame.programFullBgra.height = kHeight;
    frame.programFullBgra.bgra.assign(kWidth * kHeight * 4, 0x10);
    frame.productionSlot = slot; frame.deliverySequence = slot + 1;
    return frame;
  };
  // Start: wait until the transport child accepts a first frame.
  double elapsedMs = 0;
  corevideo::modules::OutputSenderSession session;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
  int64_t slot = 0;
  while (std::chrono::steady_clock::now() < deadline) {
    auto frame = frameAt(slot + 1, slot);
    session = sender->sync({"rtmp"}, &frame, elapsedMs, {settings});
    ++slot; elapsedMs += 1000.0 / 60.0;
    if (!session.senders.empty() && session.senders.front().framesSent >= 1) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_FALSE(session.senders.empty());
  ASSERT_GE(session.senders.front().framesSent, 1);
  const auto sentBefore = session.senders.front().framesSent;
  // Two repeats on their own slots: both written, both counted.
  auto last = frameAt(slot, slot - 1);
  for (int i = 0; i < 2; ++i) {
    auto held = last;
    held.programBufferHeld = true; held.heldFromSlot = slot - 1; held.productionSlot = slot; held.deliverySequence = slot + 1;
    session = sender->sync({"rtmp"}, &held, elapsedMs, {settings});
    ++slot; elapsedMs += 1000.0 / 60.0;
  }
  ASSERT_FALSE(session.senders.empty());
  EXPECT_EQ(session.senders.front().programHeldFrames, 2);
  EXPECT_EQ(session.senders.front().framesSent, sentBefore + 2) << "a repeat on its slot is written";
  // A burst of three at one instant (a stall): one written, all three counted.
  for (int i = 0; i < 3; ++i) {
    auto held = last;
    held.programBufferHeld = true; held.heldFromSlot = slot - 1; held.productionSlot = slot; held.deliverySequence = slot + 1;
    session = sender->sync({"rtmp"}, &held, elapsedMs, {settings});
    ++slot;
  }
  EXPECT_EQ(session.senders.front().programHeldFrames, 5) << "every repeat is a counted held frame";
  EXPECT_EQ(session.senders.front().framesPacerRejected, 0) << "a refused repeat is not a lost picture";
  sender->sync({}, nullptr, elapsedMs + 1);
  sender.reset();
  ::SetEnvironmentVariableA("COREVIDEO_GPU_ENCODE", nullptr);
  fs::remove(ffmpeg, error);
  fs::remove(folder, error);
#endif
}

}  // namespace
#else  // POSIX

#include <atomic>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

#include <unistd.h>
#if defined(__APPLE__)
#include <libproc.h>
#endif

namespace {

// P1 (mac streaming Phase 2): on POSIX the sender's transport child runs
// under corevideo-child-guard, in its own process group, and Stop leaves
// neither the guard nor the child behind, even a child that ignores both
// stdin EOF and SIGTERM. The "ffmpeg" here is the probe in stubborn mode.
TEST(FfmpegChildRetirement, PosixSenderRunsFfmpegUnderTheGuardAndStopReapsIt) {
#if COREVIDEO_WITH_RTMP_OUTPUT && defined(__APPLE__)
  namespace fs = std::filesystem;
  const fs::path folder = fs::temp_directory_path() / ("corevideo-posix-stop-child-" + std::to_string(::getpid()));
  std::error_code error;
  fs::create_directories(folder, error);
  ASSERT_FALSE(error) << error.message();
  const fs::path ffmpeg = folder / "ffmpeg";
  const fs::path marker = folder / "child.pid";
  fs::remove(marker, error);
  fs::copy_file(COREVIDEO_POSIX_CHILD_PROBE_PATH, ffmpeg, fs::copy_options::overwrite_existing, error);
  ASSERT_FALSE(error) << error.message();
  ::setenv("COREVIDEO_TEST_PROBE_MODE", "stubborn", 1);
  ::setenv("COREVIDEO_TEST_FFMPEG_PID_FILE", marker.c_str(), 1);

  auto sender = corevideo::modules::createRtmpOutputSender();
  ASSERT_NE(sender, nullptr);
  corevideo::modules::OutputDestinationSettings settings;
  settings.id = "rtmp";
  settings.label = "RTMP";
  settings.protocol = "rtmp";
  settings.url = "rtmp://127.0.0.1:1/live";
  settings.streamKey = "posix-stop-child";
  settings.ffmpegBinDirectory = folder.string();
  settings.videoCodec = "h264";
  corevideo::modules::ProgramFrame frame{16, 16, 2, 7, "posix-stop-child", "metal"};
  frame.programFullBgra.width = 16;
  frame.programFullBgra.height = 16;
  frame.programFullBgra.bgra.assign(16u * 16u * 4u, 0x10);

  constexpr auto kWaitBound = std::chrono::seconds(60);  // a bound, not a budget (#754)
  const auto deadline = std::chrono::steady_clock::now() + kWaitBound;
  double elapsedMs = 0;
  const pid_t child = static_cast<pid_t>(awaitPidFile(marker, deadline, [&] {
    sender->sync({"rtmp"}, &frame, elapsedMs, {settings});
    elapsedMs += 33.3;
  }));
  ASSERT_GT(child, 0) << "the sender never launched its transport child";
  // The snapshot says so, so the shell can warn when it is false (review item 1).
  const auto published = sender->sync({"rtmp"}, &frame, elapsedMs, {settings});
  ASSERT_FALSE(published.senders.empty());
  EXPECT_EQ(published.senders.front().childGuarded, std::optional<bool>(true))
      << "the sender must publish that its ffmpeg runs under the child guard";
  proc_bsdinfo info{};
  ASSERT_EQ(::proc_pidinfo(child, PROC_PIDTBSDINFO, 0, &info, sizeof(info)), static_cast<int>(sizeof(info)));
  EXPECT_NE(static_cast<pid_t>(info.pbi_ppid), ::getpid())
      << "ffmpeg is a direct child of the core: nothing ends it if the core is SIGKILLed";
  EXPECT_NE(static_cast<pid_t>(info.pbi_pgid), ::getpgrp())
      << "ffmpeg shares the core's process group";

  sender->sync({}, nullptr, elapsedMs + 1);
  bool gone = false;
  const auto stopDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < stopDeadline) {
    if (::kill(child, 0) != 0) { gone = true; break; }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  EXPECT_TRUE(gone) << "Stop returned and the stubborn transport child (pid " << child << ") survived";
  if (!gone) ::kill(child, SIGKILL);
  sender.reset();
  ::unsetenv("COREVIDEO_TEST_PROBE_MODE");
  ::unsetenv("COREVIDEO_TEST_FFMPEG_PID_FILE");
  fs::remove_all(folder, error);
#endif
}

// Review finding 7: interrupt() arrives on another thread. It used to read
// and signal ffmpegPid_ unlocked while the writer reaped and cleared it, so a
// late interrupt could SIGTERM a recycled pid's whole process group. Signal
// and reap are now serialized (ffmpegPidMutex_); this hammers interrupt()
// through a stop of a child that ignores SIGTERM (the stopGroup path).
// Meaningful as a race check under the TSan job; here it proves stop still
// reaps the child with interrupt() contending for the lock.
TEST(FfmpegChildRetirement, InterruptRacingStopNeverOutlivesTheReap) {
#if COREVIDEO_WITH_RTMP_OUTPUT && defined(__APPLE__)
  namespace fs = std::filesystem;
  const fs::path folder = fs::temp_directory_path() / ("corevideo-posix-race-" + std::to_string(::getpid()));
  std::error_code error;
  fs::create_directories(folder, error);
  ASSERT_FALSE(error) << error.message();
  const fs::path ffmpeg = folder / "ffmpeg";
  const fs::path marker = folder / "child.pid";
  fs::remove(marker, error);
  fs::copy_file(COREVIDEO_POSIX_CHILD_PROBE_PATH, ffmpeg, fs::copy_options::overwrite_existing, error);
  ASSERT_FALSE(error) << error.message();
  ::setenv("COREVIDEO_TEST_PROBE_MODE", "stubborn", 1);
  ::setenv("COREVIDEO_TEST_FFMPEG_PID_FILE", marker.c_str(), 1);

  auto sender = corevideo::modules::createRtmpOutputSender();
  ASSERT_NE(sender, nullptr);
  corevideo::modules::OutputDestinationSettings settings;
  settings.id = "rtmp";
  settings.label = "RTMP";
  settings.protocol = "rtmp";
  settings.url = "rtmp://127.0.0.1:1/live";
  settings.streamKey = "posix-race-child";
  settings.ffmpegBinDirectory = folder.string();
  settings.videoCodec = "h264";
  corevideo::modules::ProgramFrame frame{16, 16, 2, 7, "posix-race-child", "metal"};
  frame.programFullBgra.width = 16;
  frame.programFullBgra.height = 16;
  frame.programFullBgra.bgra.assign(16u * 16u * 4u, 0x10);

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);  // a bound (#754)
  double elapsedMs = 0;
  const pid_t child = static_cast<pid_t>(awaitPidFile(marker, deadline, [&] {
    sender->sync({"rtmp"}, &frame, elapsedMs, {settings});
    elapsedMs += 33.3;
  }));
  ASSERT_GT(child, 0) << "the sender never launched its transport child";

  std::atomic<bool> stopHammer{false};
  std::atomic<int> interrupts{0};
  std::thread hammer([&] {
    while (!stopHammer.load()) {
      sender->interrupt("rtmp");
      interrupts.fetch_add(1);
    }
  });
  sender->sync({}, nullptr, elapsedMs + 1);   // stop while interrupt() contends
  // Keep interrupting AFTER the reap: these must find no pid to signal.
  const int afterStop = interrupts.load();
  while (interrupts.load() < afterStop + 1000) std::this_thread::yield();
  stopHammer = true;
  hammer.join();

  bool gone = false;
  const auto stopDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < stopDeadline) {
    if (::kill(child, 0) != 0) { gone = true; break; }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  EXPECT_TRUE(gone) << "the transport child (pid " << child << ") survived a stop raced by interrupt()";
  if (!gone) ::kill(child, SIGKILL);
  sender.reset();
  ::unsetenv("COREVIDEO_TEST_PROBE_MODE");
  ::unsetenv("COREVIDEO_TEST_FFMPEG_PID_FILE");
  fs::remove_all(folder, error);
#endif
}

}  // namespace
#endif
