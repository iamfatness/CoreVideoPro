#include "modules/BitstreamQueueTestAccess.h"
#include "modules/FfmpegChildRetirement.h"
#include "modules/Interfaces.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <vector>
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

// #1707: a stream stop wrote the last frames into FFmpeg's stdin only partly (the
// writer was cancelled mid-write and the queue was cleared), so the receiver kept
// a partial last frame. Now a stop drains: every unit already queued is written
// WHOLE, FFmpeg gets EOF only after that, and the stop is reported (lastStop).
// The transport stand-in copies its stdin to a file and exits at EOF like FFmpeg.
TEST(FfmpegChildRetirement, AStreamStopWritesEveryQueuedUnitWholeBeforeClosing) {
#if COREVIDEO_WITH_RTMP_OUTPUT
  namespace fs = std::filesystem;
  const fs::path folder = fs::temp_directory_path() /
      ("corevideo-stop-drain-" + std::to_string(::GetCurrentProcessId()));
  std::error_code error;
  fs::create_directories(folder, error);
  ASSERT_FALSE(error) << error.message();
  const fs::path ffmpeg = folder / "ffmpeg.exe";
  const fs::path capture = folder / "stdin.ts";
  fs::copy_file(COREVIDEO_STUBBORN_FFMPEG_PATH, ffmpeg, fs::copy_options::overwrite_existing, error);
  ASSERT_FALSE(error) << error.message();
  ASSERT_TRUE(::SetEnvironmentVariableA("COREVIDEO_TEST_FFMPEG_CAPTURE_STDIN", capture.string().c_str()));

  struct Emitted {
    std::atomic<int64_t> chunks{0};
    std::atomic<int> burst{0};  // extra units the next submit emits at once
  };
  auto emitted = std::make_shared<Emitted>();
  class BurstEncoder final : public corevideo::modules::GpuVideoEncoder {
   public:
    explicit BurstEncoder(std::shared_ptr<Emitted> emitted) : emitted_(std::move(emitted)) {}
    bool start(const corevideo::modules::GpuVideoEncoderConfig&, corevideo::modules::GpuEncodedChunkSink sink) override {
      sink_ = std::move(sink);
      return true;
    }
    bool submit(const corevideo::modules::GpuVideoEncoderFrame&) override {
      const int count = 1 + emitted_->burst.exchange(0);
      for (int i = 0; i < count; ++i) emit();
      return true;
    }
    void stop() override { sink_ = nullptr; }
    bool healthy() const override { return true; }
   private:
    void emit() {
      // A 256 KiB IDR access unit: the writer is mid-write when the stop lands.
      std::vector<uint8_t> au(256 * 1024, 0x5a);
      au[0] = 0; au[1] = 0; au[2] = 0; au[3] = 1; au[4] = 0x65;
      corevideo::modules::GpuEncodedChunk chunk;
      chunk.data = au.data();
      chunk.size = au.size();
      chunk.keyframe = true;
      chunk.frameNumber = index_;
      chunk.pts100ns = 10'000'000 + index_ * 166'667;
      chunk.dts100ns = chunk.pts100ns;
      chunk.duration100ns = 166'667;
      chunk.timingValid = true;
      ++index_;
      if (sink_) sink_(chunk);
      emitted_->chunks.fetch_add(1);
    }
    std::shared_ptr<Emitted> emitted_;
    corevideo::modules::GpuEncodedChunkSink sink_;
    int64_t index_ = 0;
  };

  auto rig = corevideo::modules::createRtmpOutputSenderForTest();
  ASSERT_NE(rig.sender, nullptr);
  rig.queue->setGpuVideoEncoderFactoryForTest([emitted] { return std::make_unique<BurstEncoder>(emitted); });
  corevideo::modules::OutputDestinationSettings settings;
  settings.id = "rtmp";
  settings.label = "RTMP";
  settings.protocol = "rtmp";
  settings.url = "rtmp://127.0.0.1:1/live";
  settings.streamKey = "stop-drain";
  settings.ffmpegBinDirectory = folder.string();
  settings.videoCodec = "h264";
  const auto frameAt = [](int64_t number) {
    corevideo::modules::ProgramFrame frame{320, 180, number, 7, "stop-drain", "d3d11"};
    frame.programFullBgra.width = 320;
    frame.programFullBgra.height = 180;
    frame.programFullBgra.bgra.assign(320u * 180u * 4u, 0x10);
    frame.encoderSharedTexture.sharedHandleHex = "0x1707";
    frame.encoderSharedTexture.width = 320;
    frame.encoderSharedTexture.height = 180;
    frame.encoderSharedTexture.frameNumber = number;
    return frame;
  };
  double elapsedMs = 0;
  int64_t number = 10;
  corevideo::modules::OutputSenderSession session;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
  while (emitted->chunks.load() < 20 && std::chrono::steady_clock::now() < deadline) {
    auto frame = frameAt(number++);
    session = rig.sender->sync({"rtmp"}, &frame, elapsedMs, {settings});
    elapsedMs += 16.7;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ASSERT_GE(emitted->chunks.load(), 20) << "the GPU path never ran: "
                                        << (session.senders.empty() ? "" : session.senders.front().lastResultCode);
  // A burst of 12 units (3 MiB) lands right before the stop: the queue holds them.
  emitted->burst.store(12);
  {
    auto frame = frameAt(number++);
    rig.sender->sync({"rtmp"}, &frame, elapsedMs, {settings});
  }
  const int64_t total = emitted->chunks.load();
  session = rig.sender->sync({}, nullptr, elapsedMs + 1);  // Stop
  ASSERT_FALSE(session.senders.empty());
  const auto& stopped = session.senders.front();
  ASSERT_TRUE(stopped.lastStop.has_value()) << "the stop was not reported";
  EXPECT_FALSE(stopped.lastStop->drainTimedOut);
  EXPECT_FALSE(stopped.lastStop->ffmpegTerminated) << "the transport was ended before it flushed";
  EXPECT_EQ(stopped.lastStop->queuedChunksDiscarded, 0);
  EXPECT_EQ(stopped.lastStop->videoUnitsWritten, total) << "queued units were dropped at the stop";
  const auto captured = fs::file_size(capture, error);
  ASSERT_FALSE(error) << error.message();
  EXPECT_GT(captured, static_cast<uintmax_t>(total) * 256 * 1024) << "the transport received less than every unit";
  EXPECT_EQ(captured % 188, 0u) << "the transport stream ends mid-packet (a cut frame)";

  rig.sender.reset();
  ::SetEnvironmentVariableA("COREVIDEO_TEST_FFMPEG_CAPTURE_STDIN", nullptr);
  fs::remove_all(folder, error);
#endif
}

// #1718 review: the live progress the supervisor reads is VIDEO payload, not
// stdin bytes. Audio and PAT/PMT keep flowing into stdin when the video path is
// wedged; counted, they would vouch for a stream that delivers no picture.
TEST(FfmpegChildRetirement, LiveTransportProgressCountsVideoPayloadOnly) {
#if COREVIDEO_WITH_RTMP_OUTPUT
  namespace fs = std::filesystem;
  const fs::path folder = fs::temp_directory_path() /
      ("corevideo-live-progress-" + std::to_string(::GetCurrentProcessId()));
  std::error_code error;
  fs::create_directories(folder, error);
  const fs::path ffmpeg = folder / "ffmpeg.exe";
  const fs::path capture = folder / "stdin.ts";
  fs::copy_file(COREVIDEO_STUBBORN_FFMPEG_PATH, ffmpeg, fs::copy_options::overwrite_existing, error);
  ASSERT_FALSE(error) << error.message();
  ASSERT_TRUE(::SetEnvironmentVariableA("COREVIDEO_TEST_FFMPEG_CAPTURE_STDIN", capture.string().c_str()));
  ASSERT_TRUE(::SetEnvironmentVariableA("COREVIDEO_GPU_ENCODE", "0"));  // raw path: frame bytes on stdin
  auto sender = corevideo::modules::createRtmpOutputSender();
  ASSERT_NE(sender, nullptr);
  EXPECT_EQ(sender->liveTransportProgressUnits("srt"), -1) << "another destination's progress";
  corevideo::modules::OutputDestinationSettings settings;
  settings.id = "rtmp";
  settings.label = "RTMP";
  settings.protocol = "rtmp";
  settings.url = "rtmp://127.0.0.1:1/live";
  settings.streamKey = "live-progress";
  settings.ffmpegBinDirectory = folder.string();
  settings.videoCodec = "h264";
  constexpr int kWidth = 16, kHeight = 16;
  const int64_t before = sender->liveTransportProgressUnits("rtmp");
  EXPECT_EQ(before, 0);
  int64_t frameNumber = 1;
  double elapsedMs = 0;
  corevideo::modules::OutputSenderSession session;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
  while (std::chrono::steady_clock::now() < deadline) {
    corevideo::modules::ProgramFrame frame{kWidth, kHeight, frameNumber++, 7, "live-progress", "d3d11"};
    frame.programFullBgra.width = kWidth;
    frame.programFullBgra.height = kHeight;
    frame.programFullBgra.bgra.assign(kWidth * kHeight * 4u, 0x10);
    session = sender->sync({"rtmp"}, &frame, elapsedMs, {settings}, nullptr, 2, 48000);
    const std::vector<float> pcm(800u * 2u, 0.0f);
    sender->submitAudio(pcm, 2, 48000);  // audio rides its own pipe, never the video counter
    elapsedMs += 33.3;
    if (!session.senders.empty() && session.senders.front().framesSent >= 3) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_FALSE(session.senders.empty());
  const auto& rtmp = session.senders.front();
  ASSERT_GE(rtmp.framesSent, 3);
  EXPECT_EQ(sender->liveTransportProgressUnits("rtmp"), rtmp.framesSent * kWidth * kHeight * 4)
      << "live progress is not exactly the video frames written";
  sender->sync({}, nullptr, elapsedMs + 1);
  sender.reset();
  ::SetEnvironmentVariableA("COREVIDEO_GPU_ENCODE", nullptr);
  ::SetEnvironmentVariableA("COREVIDEO_TEST_FFMPEG_CAPTURE_STDIN", nullptr);
  fs::remove_all(folder, error);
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

