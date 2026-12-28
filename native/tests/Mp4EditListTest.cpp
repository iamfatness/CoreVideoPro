#include "modules/Mp4EditList.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

// #1409. Media Foundation's MP4/MOV source ignores the container edit list, so
// these tests pin the parser that recovers it: an AAC track's priming (the
// first `media_time` samples) and a B-frame video track's composition shift.

namespace {

using Bytes = std::vector<uint8_t>;

void be32(Bytes& out, uint32_t value) {
  for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<uint8_t>(value >> shift));
}
void be64(Bytes& out, uint64_t value) {
  be32(out, static_cast<uint32_t>(value >> 32));
  be32(out, static_cast<uint32_t>(value));
}
Bytes box(const char* type, const Bytes& payload) {
  Bytes out;
  be32(out, static_cast<uint32_t>(8 + payload.size()));
  out.insert(out.end(), type, type + 4);
  out.insert(out.end(), payload.begin(), payload.end());
  return out;
}
Bytes cat(std::initializer_list<Bytes> parts) {
  Bytes out;
  for (const auto& part : parts) out.insert(out.end(), part.begin(), part.end());
  return out;
}
Bytes mvhd(uint32_t timescale) {
  Bytes p;
  be32(p, 0);               // version 0, flags
  be32(p, 0); be32(p, 0);   // creation, modification
  be32(p, timescale);
  be32(p, 0);               // duration
  p.resize(p.size() + 80, 0);
  return box("mvhd", p);
}
Bytes mdhd(uint32_t timescale, int version = 0) {
  Bytes p;
  be32(p, static_cast<uint32_t>(version) << 24);
  if (version == 1) { be64(p, 0); be64(p, 0); be32(p, timescale); be64(p, 0); }
  else { be32(p, 0); be32(p, 0); be32(p, timescale); be32(p, 0); }
  be32(p, 0);  // language, pre_defined
  return box("mdhd", p);
}
Bytes hdlr(const char* handler) {
  Bytes p;
  be32(p, 0); be32(p, 0);
  p.insert(p.end(), handler, handler + 4);
  p.resize(p.size() + 12 + 1, 0);
  return box("hdlr", p);
}
struct Edit { int64_t duration; int64_t mediaTime; };
Bytes elst(const std::vector<Edit>& edits, int version = 0) {
  Bytes p;
  be32(p, static_cast<uint32_t>(version) << 24);
  be32(p, static_cast<uint32_t>(edits.size()));
  for (const auto& edit : edits) {
    if (version == 1) { be64(p, static_cast<uint64_t>(edit.duration)); be64(p, static_cast<uint64_t>(edit.mediaTime)); }
    else { be32(p, static_cast<uint32_t>(edit.duration)); be32(p, static_cast<uint32_t>(edit.mediaTime)); }
    be32(p, 0x00010000);  // media_rate 1.0
  }
  return box("elst", p);
}
Bytes trak(const char* handler, uint32_t mediaTimescale, const std::vector<Edit>& edits, int elstVersion = 0) {
  const Bytes stbl = box("stbl", Bytes(64, 0));  // opaque: the parser never reads sample tables
  const Bytes minf = box("minf", stbl);
  const Bytes mdia = box("mdia", cat({mdhd(mediaTimescale), hdlr(handler), minf}));
  Bytes tkhd = box("tkhd", Bytes(84, 0));
  if (edits.empty()) return box("trak", cat({tkhd, mdia}));
  return box("trak", cat({tkhd, box("edts", elst(edits, elstVersion)), mdia}));
}
// #1670: a video trak whose tkhd carries display matrix a, b, c, d (16.16).
Bytes rotatedVideoTrak(int32_t a, int32_t b, int32_t c, int32_t d, int version = 0) {
  Bytes p;
  be32(p, static_cast<uint32_t>(version) << 24);
  p.resize(p.size() + (version == 1 ? 48 : 36), 0);  // times, track id, duration, reserved, layer, volume
  for (int32_t v : {a, b, 0, c, d, 0, 0, 0, 0x40000000}) be32(p, static_cast<uint32_t>(v));
  be32(p, 0); be32(p, 0);  // width, height
  const Bytes mdia = box("mdia", cat({mdhd(600), hdlr("vide"), box("minf", box("stbl", Bytes(64, 0)))}));
  return box("trak", cat({box("tkhd", p), mdia}));
}
Bytes movie(std::initializer_list<Bytes> traks, uint32_t movieTimescale = 1000, bool moovFirst = true) {
  Bytes moovPayload = mvhd(movieTimescale);
  for (const auto& t : traks) moovPayload.insert(moovPayload.end(), t.begin(), t.end());
  const Bytes ftyp = box("ftyp", Bytes{'i', 's', 'o', 'm', 0, 0, 2, 0});
  const Bytes mdat = box("mdat", Bytes(4096, 0x5a));
  return moovFirst ? cat({ftyp, box("moov", moovPayload), mdat}) : cat({ftyp, mdat, box("moov", moovPayload)});
}

using corevideo::modules::Mp4EditTimings;
using corevideo::modules::parseMp4EditTimings;

}  // namespace

// The measured case (D:\CoreVideo-QA\cold-cut-20261212 flash-beep.mp4, FFmpeg's
// AAC): 1024 priming samples at 48 kHz, one edit covering 14 s of the movie.
TEST(Mp4EditList, AacPrimingBecomesTheAudioTracksMediaStart) {
  const auto file = movie({trak("vide", 15360, {{14000, 0}}), trak("soun", 48000, {{14000, 1024}})});
  const auto timings = parseMp4EditTimings(file.data(), file.size());
  ASSERT_TRUE(timings.has_value());
  EXPECT_TRUE(timings->audio.present);
  EXPECT_EQ(timings->audio.mediaStart100ns, 213333);  // 1024 / 48000 s
  EXPECT_EQ(timings->audio.emptyLead100ns, 0);
  EXPECT_EQ(timings->audio.segmentDuration100ns, 140000000);
  EXPECT_TRUE(timings->video.present);
  EXPECT_EQ(timings->video.mediaStart100ns, 0);
  // A sample Media Foundation reports at media time 1.0213 s plays at 1.0 s.
  EXPECT_EQ(timings->audio.presentationTime100ns(10213333), 10000000);
}

// An iPhone MOV (IMG_8393.MOV): Apple's 2112-sample priming at 44.1 kHz, the
// ~48 ms of "digital silence" the issue saw at the head of the clip.
TEST(Mp4EditList, ApplePrimingAt44100) {
  const auto file = movie({trak("soun", 44100, {{6637, 2112}}), trak("vide", 600, {{6640, 0}})}, 600);
  const auto timings = parseMp4EditTimings(file.data(), file.size());
  ASSERT_TRUE(timings.has_value());
  EXPECT_EQ(timings->audio.mediaStart100ns, 478912);  // 2112 / 44100 s, rounded to the nearest 100 ns
  EXPECT_EQ(timings->audio.segmentDuration100ns, 110616667);  // 6637 / 600 s
}

// FFmpeg/x264 with B-frames shifts the video track by its composition delay
// (here 1024 ticks of 15360 = two frames at 30 fps). Media Foundation reports
// the first picture at 66.7 ms; it must play at 0.
TEST(Mp4EditList, BFrameCompositionShiftBecomesTheVideoTracksMediaStart) {
  const auto file = movie({trak("vide", 15360, {{1000, 1024}}), trak("soun", 48000, {{1000, 1024}})});
  const auto timings = parseMp4EditTimings(file.data(), file.size());
  ASSERT_TRUE(timings.has_value());
  EXPECT_EQ(timings->video.mediaStart100ns, 666667);  // rounded to the nearest 100 ns
  EXPECT_EQ(timings->video.presentationTime100ns(666667), 0);
}

// An empty edit (media_time -1) delays the track: its first sample plays after it.
TEST(Mp4EditList, LeadingEmptyEditDelaysTheTrack) {
  const auto file = movie({trak("soun", 48000, {{500, -1}, {2000, 1024}})});
  const auto timings = parseMp4EditTimings(file.data(), file.size());
  ASSERT_TRUE(timings.has_value());
  EXPECT_EQ(timings->audio.emptyLead100ns, 5000000);
  EXPECT_EQ(timings->audio.mediaStart100ns, 213333);
  EXPECT_EQ(timings->audio.presentationTime100ns(213333), 5000000);
  EXPECT_EQ(timings->audio.presentationEnd100ns(), 25000000);
  EXPECT_FALSE(timings->audio.unsupportedEdits);
}

// 64-bit edit and media header fields (version 1), and a moov after the mdat
// (the common non-faststart layout).
TEST(Mp4EditList, Version1BoxesAndMoovAfterMdat) {
  const auto file = movie({trak("soun", 48000, {{3000, 2112}}, 1)}, 1000, false);
  const auto timings = parseMp4EditTimings(file.data(), file.size());
  ASSERT_TRUE(timings.has_value());
  EXPECT_EQ(timings->audio.mediaStart100ns, 440000);
  EXPECT_EQ(timings->audio.segmentDuration100ns, 30000000);
}

// No edit list: Media Foundation's times are already presentation times.
TEST(Mp4EditList, NoEditListLeavesTimesUnchanged) {
  const auto file = movie({trak("vide", 30000, {}), trak("soun", 48000, {})});
  const auto timings = parseMp4EditTimings(file.data(), file.size());
  ASSERT_TRUE(timings.has_value());
  EXPECT_FALSE(timings->audio.present);
  EXPECT_FALSE(timings->video.present);
  EXPECT_EQ(timings->audio.presentationTime100ns(1234567), 1234567);
  EXPECT_EQ(timings->audio.presentationEnd100ns(), -1);
}

// A second media edit (a cut inside the track) is beyond the one-edit model.
// The first edit still applies and the file is flagged, never silently wrong.
TEST(Mp4EditList, MoreThanOneMediaEditIsFlagged) {
  const auto file = movie({trak("soun", 48000, {{1000, 1024}, {1000, 96000}})});
  const auto timings = parseMp4EditTimings(file.data(), file.size());
  ASSERT_TRUE(timings.has_value());
  EXPECT_EQ(timings->audio.mediaStart100ns, 213333);
  EXPECT_TRUE(timings->audio.unsupportedEdits);
}

// Only the FIRST track of each kind counts: that is the one Media Foundation's
// FIRST_AUDIO_STREAM / FIRST_VIDEO_STREAM selects.
TEST(Mp4EditList, FirstTrackOfEachKindWins) {
  const auto file = movie({trak("soun", 48000, {{1000, 1024}}), trak("soun", 48000, {{1000, 2048}})});
  const auto timings = parseMp4EditTimings(file.data(), file.size());
  ASSERT_TRUE(timings.has_value());
  EXPECT_EQ(timings->audio.mediaStart100ns, 213333);
}

// Not an ISO BMFF file (a WAV, a truncated download): no timings, no crash.
TEST(Mp4EditList, NonMp4AndTruncatedInputsReturnNothing) {
  const std::string wav = "RIFF\x24\0\0\0WAVEfmt ";
  EXPECT_FALSE(parseMp4EditTimings(reinterpret_cast<const uint8_t*>(wav.data()), wav.size()).has_value());
  auto file = movie({trak("soun", 48000, {{1000, 1024}})});
  for (size_t cut = 0; cut < file.size(); cut += 7) {
    (void)parseMp4EditTimings(file.data(), cut);  // must not read past `cut`
  }
  Bytes bogus = box("moov", cat({mvhd(1000), box("trak", Bytes{0, 0, 0, 1, 'x', 'x', 'x', 'x'})}));
  (void)parseMp4EditTimings(bogus.data(), bogus.size());
}

// The file reader walks the same boxes from disk, seeking past mdat.
TEST(Mp4EditList, ReadsTimingsFromAFile) {
  const auto file = movie({trak("soun", 48000, {{14000, 1024}})}, 1000, false);
  const auto path = std::filesystem::temp_directory_path() / "corevideo-mp4-edit-list-test.mp4";
  {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
  }
  const auto timings = corevideo::modules::readMp4EditTimings(path.string());
  std::error_code ignored;
  std::filesystem::remove(path, ignored);
  ASSERT_TRUE(timings.has_value());
  EXPECT_EQ(timings->audio.mediaStart100ns, 213333);
  EXPECT_FALSE(corevideo::modules::readMp4EditTimings((path.string() + ".missing")).has_value());
}

// The audio trim the Media Foundation adapter applies to each decoded chunk.
using corevideo::modules::Mp4TrackEdit;
using corevideo::modules::trimAudioChunkToEdit;

// FFmpeg's 1024 priming samples arrive as the first 1024-frame chunk at media
// time 0: all of it is hidden; the next chunk starts the clip at sample 0.
TEST(Mp4EditList, PrimingChunkIsDroppedAndTheNextStartsAtZero) {
  Mp4TrackEdit edit;
  edit.present = true;
  edit.mediaStart100ns = 213333;
  edit.segmentDuration100ns = 140000000;
  const auto priming = trimAudioChunkToEdit(edit, 0, 1024, 48000);
  EXPECT_EQ(priming.keepFrames, 0u);
  EXPECT_FALSE(priming.pastEnd);
  const auto first = trimAudioChunkToEdit(edit, 213333, 1024, 48000);
  EXPECT_EQ(first.dropFrames, 0u);
  EXPECT_EQ(first.keepFrames, 1024u);
  EXPECT_EQ(first.firstSample, 0);
}

// A chunk straddling the edit start keeps only its tail (Apple's 2112 = two
// 1024 chunks plus 64 samples of the third).
TEST(Mp4EditList, ChunkStraddlingTheEditStartKeepsItsTail) {
  Mp4TrackEdit edit;
  edit.present = true;
  edit.mediaStart100ns = 440000;  // 2112 samples at 48 kHz
  const auto chunk = trimAudioChunkToEdit(edit, 426667, 1024, 48000);  // media samples 2048..3071
  EXPECT_EQ(chunk.dropFrames, 64u);
  EXPECT_EQ(chunk.keepFrames, 960u);
  EXPECT_EQ(chunk.firstSample, 0);
}

// The edit's end trims the tail: a 14 s edit over 14.037 s of decoded AAC ends
// the clip's audio at exactly 14 s, the length a loop repeats at.
TEST(Mp4EditList, EditEndTrimsTheTailAndEndsTheStream) {
  Mp4TrackEdit edit;
  edit.present = true;
  edit.mediaStart100ns = 213333;
  edit.segmentDuration100ns = 140000000;
  // Presentation samples 671744..672767 straddle the end at 672000.
  const auto straddle = trimAudioChunkToEdit(edit, 140160000, 1024, 48000);
  EXPECT_EQ(straddle.firstSample, 671744);
  EXPECT_EQ(straddle.keepFrames, 256u);
  EXPECT_FALSE(straddle.pastEnd);
  const auto after = trimAudioChunkToEdit(edit, 140373333, 1024, 48000);
  EXPECT_EQ(after.keepFrames, 0u);
  EXPECT_TRUE(after.pastEnd);
}

// No edit list: the chunk is untouched (a WAV, an MP4 without edts).
TEST(Mp4EditList, NoEditLeavesTheChunkWhole) {
  const auto chunk = trimAudioChunkToEdit(Mp4TrackEdit{}, 200000, 960, 48000);
  EXPECT_EQ(chunk.firstSample, 960);
  EXPECT_EQ(chunk.dropFrames, 0u);
  EXPECT_EQ(chunk.keepFrames, 960u);
  EXPECT_FALSE(chunk.pastEnd);
}

// #1670 review: the software decode path sizes a rotated clip by its display
// size, so the parser reports the video track's quarter-turn rotation.
TEST(Mp4EditList, ReadsTheVideoTracksDisplayRotation) {
  constexpr int32_t one = 0x10000;
  const auto rotation = [](const Bytes& file) {
    const auto timings = parseMp4EditTimings(file.data(), file.size());
    return timings ? timings->videoRotationDegrees : -1;
  };
  EXPECT_EQ(rotation(movie({rotatedVideoTrak(one, 0, 0, one)})), 0);
  EXPECT_EQ(rotation(movie({rotatedVideoTrak(0, one, -one, 0)})), 90);
  EXPECT_EQ(rotation(movie({rotatedVideoTrak(-one, 0, 0, -one)})), 180);
  EXPECT_EQ(rotation(movie({rotatedVideoTrak(0, -one, one, 0)})), 270);
  EXPECT_EQ(rotation(movie({rotatedVideoTrak(0, one, -one, 0, 1)})), 90);
  // The existing fixtures' all-zero matrix is no rotation.
  EXPECT_EQ(rotation(movie({trak("vide", 600, {})})), 0);
}
