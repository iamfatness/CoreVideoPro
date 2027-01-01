// OGraf lane 2 Task 4: the core <-> OGraf host channel framing (a 4-byte
// little-endian length, then UTF-8 JSON; at most 1 MiB).

#ifdef COREVIDEO_USE_SYSTEM_GTEST
#include <gtest/gtest.h>
#else
#include "gtest/gtest.h"
#endif

#include "modules/OgrafFraming.h"

#include <string>

namespace ograf = corevideo::ograf;

TEST(OgrafFraming, RoundTripsSplitAcrossReads) {
  const std::string a = R"({"op":"ready"})";
  const std::string b = R"({"op":"result","seq":7,"statusCode":200})";
  const std::string wire = ograf::encodeFrame(a) + ograf::encodeFrame(b) + ograf::encodeFrame("");
  ASSERT_EQ(wire.size(), a.size() + b.size() + 12);
  EXPECT_EQ(static_cast<size_t>(static_cast<unsigned char>(wire[0])), a.size());
  ograf::FrameDecoder decoder;
  std::vector<std::string> frames;
  std::string error;
  for (const char byte : wire) {  // one byte per read: every split point
    for (auto& frame : decoder.push(std::string_view(&byte, 1), error)) frames.push_back(std::move(frame));
    ASSERT_TRUE(error.empty()) << error;
  }
  ASSERT_EQ(frames.size(), 3u);
  EXPECT_EQ(frames[0], a);
  EXPECT_EQ(frames[1], b);
  EXPECT_EQ(frames[2], std::string());
  ograf::FrameDecoder whole;
  EXPECT_EQ(whole.push(wire, error).size(), 3u);
}

TEST(OgrafFraming, OversizedFrameIsAnError) {
  std::string header(4, '\0');
  const uint32_t length = ograf::kOgrafMaxFrameBytes + 1;
  for (int i = 0; i < 4; ++i) header[i] = static_cast<char>((length >> (8 * i)) & 0xFF);
  ograf::FrameDecoder decoder;
  std::string error;
  EXPECT_TRUE(decoder.push(header, error).empty());
  EXPECT_FALSE(error.empty());
  // The decoder stays failed: the channel is closed, nothing after it is read.
  std::string later;
  EXPECT_TRUE(decoder.push(ograf::encodeFrame("{}"), later).empty());
  EXPECT_FALSE(later.empty());
  EXPECT_TRUE(ograf::encodeFrame(std::string(ograf::kOgrafMaxFrameBytes + 1, 'x')).empty());
}
