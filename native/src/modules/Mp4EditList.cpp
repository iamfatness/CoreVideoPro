#include "modules/Mp4EditList.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <vector>

namespace corevideo::modules {
namespace {

// Random-access bytes: a memory buffer (tests) or a file (the adapter). Every
// read is bounds-checked against `size`; a short read is a parse failure.
class ByteSource {
 public:
  virtual ~ByteSource() = default;
  virtual bool read(uint64_t offset, void* out, size_t count) = 0;
  uint64_t size = 0;
};

class MemorySource final : public ByteSource {
 public:
  MemorySource(const uint8_t* data, size_t length) : data_(data) { size = length; }
  bool read(uint64_t offset, void* out, size_t count) override {
    if (offset > size || count > size - offset) return false;
    std::memcpy(out, data_ + offset, count);
    return true;
  }
 private:
  const uint8_t* data_;
};

class FileSource final : public ByteSource {
 public:
  explicit FileSource(const std::filesystem::path& path) : stream_(path, std::ios::binary) {
    if (!stream_) return;
    stream_.seekg(0, std::ios::end);
    const auto end = stream_.tellg();
    size = end > 0 ? static_cast<uint64_t>(end) : 0;
  }
  bool read(uint64_t offset, void* out, size_t count) override {
    if (!stream_ || offset > size || count > size - offset) return false;
    stream_.clear();
    stream_.seekg(static_cast<std::streamoff>(offset));
    stream_.read(static_cast<char*>(out), static_cast<std::streamsize>(count));
    return static_cast<size_t>(stream_.gcount()) == count;
  }
 private:
  std::ifstream stream_;
};

uint32_t be32(const uint8_t* p) {
  return (uint32_t{p[0]} << 24) | (uint32_t{p[1]} << 16) | (uint32_t{p[2]} << 8) | uint32_t{p[3]};
}
uint64_t be64(const uint8_t* p) { return (uint64_t{be32(p)} << 32) | be32(p + 4); }

struct Box {
  char type[4] = {};
  uint64_t payload = 0;  // offset of the payload
  uint64_t end = 0;      // offset one past the box
  [[nodiscard]] bool is(const char* name) const { return std::memcmp(type, name, 4) == 0; }
};

// Reads the box header at `offset` inside [.., parentEnd). False on anything
// malformed (a size that runs past its parent, a zero-length loop).
bool readBox(ByteSource& source, uint64_t offset, uint64_t parentEnd, Box& box) {
  uint8_t header[16];
  if (parentEnd < offset || parentEnd - offset < 8 || !source.read(offset, header, 8)) return false;
  std::memcpy(box.type, header + 4, 4);
  uint64_t size = be32(header);
  uint64_t headerSize = 8;
  if (size == 1) {
    if (parentEnd - offset < 16 || !source.read(offset + 8, header + 8, 8)) return false;
    size = be64(header + 8);
    headerSize = 16;
  } else if (size == 0) {
    size = parentEnd - offset;  // runs to the end of its parent
  }
  if (size < headerSize || size > parentEnd - offset) return false;
  box.payload = offset + headerSize;
  box.end = offset + size;
  return true;
}

// Calls `visit` for each child box of [begin, end); stops at the first malformed one.
template <typename Visit>
void forEachChild(ByteSource& source, uint64_t begin, uint64_t end, Visit&& visit) {
  for (uint64_t offset = begin; offset < end;) {
    Box child;
    if (!readBox(source, offset, end, child)) return;
    if (!visit(child)) return;
    offset = child.end;
  }
}

struct RawEdit { int64_t duration = 0; int64_t mediaTime = 0; int16_t rateInteger = 1; };
struct RawTrack {
  char handler[4] = {};
  int rotationDegrees = 0;  // from tkhd's display matrix (#1670)
  uint32_t mediaTimescale = 0;
  bool hasEditList = false;
  std::vector<RawEdit> edits;
};

constexpr size_t kMaxEdits = 64;  // real files carry one or two; a huge count is garbage

bool readElst(ByteSource& source, const Box& box, RawTrack& track) {
  uint8_t head[8];
  if (box.end - box.payload < 8 || !source.read(box.payload, head, 8)) return false;
  const uint8_t version = head[0];
  const uint32_t count = be32(head + 4);
  const size_t entryBytes = version == 1 ? 20 : 12;
  track.hasEditList = true;
  uint64_t offset = box.payload + 8;
  for (uint32_t i = 0; i < count && i < kMaxEdits; ++i, offset += entryBytes) {
    uint8_t entry[20];
    if (offset + entryBytes > box.end || !source.read(offset, entry, entryBytes)) return false;
    RawEdit edit;
    if (version == 1) {
      edit.duration = static_cast<int64_t>(be64(entry));
      edit.mediaTime = static_cast<int64_t>(be64(entry + 8));
      edit.rateInteger = static_cast<int16_t>((entry[16] << 8) | entry[17]);
    } else {
      edit.duration = be32(entry);
      edit.mediaTime = static_cast<int32_t>(be32(entry + 4));
      edit.rateInteger = static_cast<int16_t>((entry[8] << 8) | entry[9]);
    }
    track.edits.push_back(edit);
  }
  if (count > kMaxEdits) track.edits.push_back({0, 0, 0});  // forces unsupportedEdits
  return true;
}

void readMdia(ByteSource& source, const Box& mdia, RawTrack& track) {
  forEachChild(source, mdia.payload, mdia.end, [&](const Box& child) {
    uint8_t bytes[24];
    if (child.is("mdhd") && child.end - child.payload >= 24 && source.read(child.payload, bytes, 24)) {
      track.mediaTimescale = bytes[0] == 1 ? be32(bytes + 20) : be32(bytes + 12);
    } else if (child.is("hdlr") && child.end - child.payload >= 12 && source.read(child.payload, bytes, 12)) {
      std::memcpy(track.handler, bytes + 8, 4);
    }
    return true;  // minf (the sample tables) is skipped by its size
  });
}

// #1670. The display matrix [a b u; c d v; x y w] (16.16) in tkhd: at byte 40
// of a version 0 box, 52 of version 1. The rotation is atan2(b, a) snapped to a
// quarter turn (FFmpeg's display matrix convention); anything else is 0.
int readTkhdRotation(ByteSource& source, const Box& tkhd) {
  uint8_t version = 0;
  if (tkhd.end - tkhd.payload < 1 || !source.read(tkhd.payload, &version, 1)) return 0;
  const uint64_t matrixAt = tkhd.payload + (version == 1 ? 52 : 40);
  uint8_t matrix[20];
  if (tkhd.end < matrixAt + sizeof(matrix) || !source.read(matrixAt, matrix, sizeof(matrix))) return 0;
  const auto a = static_cast<int32_t>(be32(matrix)), b = static_cast<int32_t>(be32(matrix + 4));
  const auto absA = a < 0 ? -static_cast<int64_t>(a) : a, absB = b < 0 ? -static_cast<int64_t>(b) : b;
  if (absB > absA) return b > 0 ? 90 : 270;
  return a < 0 ? 180 : 0;
}

RawTrack readTrak(ByteSource& source, const Box& trak) {
  RawTrack track;
  forEachChild(source, trak.payload, trak.end, [&](const Box& child) {
    if (child.is("tkhd")) {
      track.rotationDegrees = readTkhdRotation(source, child);
    } else if (child.is("edts")) {
      forEachChild(source, child.payload, child.end, [&](const Box& edit) {
        if (edit.is("elst")) readElst(source, edit, track);
        return true;
      });
    } else if (child.is("mdia")) {
      readMdia(source, child, track);
    }
    return true;
  });
  return track;
}

// value / timescale seconds in 100 ns units, rounded to nearest, without
// overflowing int64 for large 64-bit edit fields.
int64_t to100ns(int64_t value, uint32_t timescale) {
  const int64_t ts = timescale;
  return (value / ts) * 10000000 + ((value % ts) * 10000000 + ts / 2) / ts;
}

Mp4TrackEdit resolve(const RawTrack& track, uint32_t movieTimescale) {
  Mp4TrackEdit result;
  if (!track.hasEditList || track.mediaTimescale == 0) return result;
  size_t index = 0;
  int64_t emptyLead = 0;
  for (; index < track.edits.size() && track.edits[index].mediaTime == -1; ++index) {
    emptyLead += track.edits[index].duration;
  }
  if (index == track.edits.size()) {
    result.unsupportedEdits = !track.edits.empty();  // only empty edits: nothing presented
    return result;
  }
  const auto& media = track.edits[index];
  if (media.mediaTime < 0) { result.unsupportedEdits = true; return result; }
  result.present = true;
  result.mediaStart100ns = to100ns(media.mediaTime, track.mediaTimescale);
  if (movieTimescale > 0) {
    result.emptyLead100ns = to100ns(emptyLead, movieTimescale);
    result.segmentDuration100ns = media.duration > 0 ? to100ns(media.duration, movieTimescale) : -1;
  } else {
    result.unsupportedEdits = emptyLead != 0;
  }
  if (media.rateInteger != 1 || index + 1 != track.edits.size()) result.unsupportedEdits = true;
  return result;
}

std::optional<Mp4EditTimings> parse(ByteSource& source) {
  std::optional<Box> moov;
  forEachChild(source, 0, source.size, [&](const Box& box) {
    if (box.is("moov")) { moov = box; return false; }
    return true;
  });
  if (!moov) return std::nullopt;
  uint32_t movieTimescale = 0;
  std::optional<RawTrack> video, audio;
  forEachChild(source, moov->payload, moov->end, [&](const Box& child) {
    uint8_t bytes[24];
    if (child.is("mvhd") && child.end - child.payload >= 24 && source.read(child.payload, bytes, 24)) {
      movieTimescale = bytes[0] == 1 ? be32(bytes + 20) : be32(bytes + 12);
    } else if (child.is("trak")) {
      auto track = readTrak(source, child);
      if (!video && std::memcmp(track.handler, "vide", 4) == 0) video = std::move(track);
      else if (!audio && std::memcmp(track.handler, "soun", 4) == 0) audio = std::move(track);
    }
    return true;
  });
  Mp4EditTimings timings;
  if (video) timings.video = resolve(*video, movieTimescale);
  if (video) timings.videoRotationDegrees = video->rotationDegrees;
  if (audio) timings.audio = resolve(*audio, movieTimescale);
  return timings;
}

}  // namespace

EditedAudioChunk trimAudioChunkToEdit(const Mp4TrackEdit& edit, int64_t mediaTime100ns, size_t frames, int sampleRate) {
  EditedAudioChunk chunk;
  const int64_t rate = sampleRate > 0 ? sampleRate : 48000;
  // Presentation time -> sample index, rounded to nearest (MF's 100 ns times
  // are themselves rounded from sample counts).
  const int64_t time = edit.presentationTime100ns(mediaTime100ns);
  const int64_t first = (time / 10000000) * rate +
      ((time % 10000000) * rate + (time >= 0 ? 5000000 : -5000000)) / 10000000;
  const int64_t count = static_cast<int64_t>(frames);
  const int64_t drop = first < 0 ? (std::min)(count, -first) : 0;
  chunk.dropFrames = static_cast<size_t>(drop);
  chunk.firstSample = first + drop;
  int64_t keep = count - drop;
  const int64_t end100ns = edit.presentationEnd100ns();
  if (end100ns >= 0 && keep > 0) {
    const int64_t endSample = (end100ns / 10000000) * rate + ((end100ns % 10000000) * rate + 5000000) / 10000000;
    if (chunk.firstSample >= endSample) {
      chunk.pastEnd = true;
      keep = 0;
    } else {
      keep = (std::min)(keep, endSample - chunk.firstSample);
    }
  }
  chunk.keepFrames = static_cast<size_t>(keep);
  return chunk;
}

std::optional<Mp4EditTimings> parseMp4EditTimings(const uint8_t* data, size_t size) {
  if (data == nullptr) return std::nullopt;
  MemorySource source(data, size);
  return parse(source);
}

std::optional<Mp4EditTimings> readMp4EditTimings(const std::string& utf8Path) {
  const std::u8string u8(reinterpret_cast<const char8_t*>(utf8Path.data()), utf8Path.size());
  FileSource source{std::filesystem::path(u8)};
  if (source.size == 0) return std::nullopt;
  return parse(source);
}

}  // namespace corevideo::modules
