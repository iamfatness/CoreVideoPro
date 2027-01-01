// OGraf lane 2 Task 5: the core's end of a target's control pipe, against a
// client that plays the host (browser-host/cef/OgrafChannel's side).

#ifdef COREVIDEO_USE_SYSTEM_GTEST
#include <gtest/gtest.h>
#else
#include "gtest/gtest.h"
#endif

#include "modules/OgrafFraming.h"
#include "ograf/OgrafCorePipe.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <vector>

TEST(OgrafCorePipe, RoundTripsFramesWithTheHost) {
  namespace ograf = corevideo::ograf;
  EXPECT_EQ(ograf::ografPipeName(42, 3, 7), std::string("\\\\.\\pipe\\CoreVideoPro.ograf.42.3.7"));
  const std::string name = ograf::ografPipeName(GetCurrentProcessId(), 900 + (GetTickCount() % 90), GetTickCount64());
  std::mutex mutex;
  std::vector<std::string> received;
  std::string error;
  auto pipe = ograf::OgrafCorePipe::create(name, [&](const std::string& json) {
    std::lock_guard lock(mutex);
    received.push_back(json);
  }, error);
  ASSERT_TRUE(pipe != nullptr) << error;
  // A second server on the same name is refused (one instance, first wins).
  std::string second;
  EXPECT_TRUE(ograf::OgrafCorePipe::create(name, [](const std::string&) {}, second) == nullptr);

  const std::wstring wide(name.begin(), name.end());
  HANDLE client = INVALID_HANDLE_VALUE;
  for (int i = 0; i < 50 && client == INVALID_HANDLE_VALUE; ++i) {
    client = CreateFileW(wide.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (client == INVALID_HANDLE_VALUE) std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  ASSERT_TRUE(client != INVALID_HANDLE_VALUE);
  const std::string frame = ograf::encodeFrame(R"({"op":"ready"})");
  DWORD written = 0;
  ASSERT_TRUE(WriteFile(client, frame.data(), static_cast<DWORD>(frame.size()), &written, nullptr));
  for (int i = 0; i < 100; ++i) {
    {
      std::lock_guard lock(mutex);
      if (!received.empty()) break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  {
    std::lock_guard lock(mutex);
    ASSERT_EQ(received.size(), 1u);
    EXPECT_EQ(received[0], std::string(R"({"op":"ready"})"));
  }
  ASSERT_TRUE(pipe->send(R"({"op":"show","instanceId":"og-1"})"));
  char buffer[256];
  DWORD read = 0;
  ASSERT_TRUE(ReadFile(client, buffer, sizeof(buffer), &read, nullptr));
  corevideo::ograf::FrameDecoder decoder;
  const auto frames = decoder.push(std::string_view(buffer, read), error);
  ASSERT_EQ(frames.size(), 1u);
  EXPECT_EQ(frames[0], std::string(R"({"op":"show","instanceId":"og-1"})"));
  pipe->close();
  EXPECT_FALSE(pipe->send("{}"));
  // The host sees EOF (its exit 10).
  EXPECT_FALSE(ReadFile(client, buffer, sizeof(buffer), &read, nullptr));
  CloseHandle(client);
}
#endif
