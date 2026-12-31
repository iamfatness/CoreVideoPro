#pragma once

#include "modules/GpuVideoEncoder.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

namespace corevideo::modules {

// Single-program MPEG-TS for the encoder -> FFmpeg pipe: one HEVC or H.264
// stream and, when constructed with audio, the shared Program AAC (ADTS) on a
// second PID. This is an internal timestamp envelope, not the network muxer:
// FFmpeg copies both streams into FLV/SRT/HLS and never assigns time itself.
// No decode, re-encode or frame padding.
// PES carries the core's PTS/DTS (video: compositor frame clock; audio: the
// ProgramStreamClock sample clock); PAT/PMT and PCR permit ordinary TS demuxers
// to consume it. One per-process epoch - the first written video DTS - is
// subtracted from BOTH PIDs, so it is a container offset only: it preserves
// every gap and cannot change the A/V relation.
class EncodedVideoTransportStream {
 public:
  enum class Codec { Hevc, H264 };
  explicit EncodedVideoTransportStream(Codec codec = Codec::Hevc, bool withAudio = false)
      : codec_(codec), withAudio_(withAudio) {}

  // Fix the epoch before the first video access unit so audio can precede it
  // in the byte stream (FFmpeg then probes both streams before the large IDR).
  void begin(int64_t epochDts100ns, std::vector<uint8_t>& output) {
    output.clear();
    if (started_) return;
    epoch_ = epochDts100ns;
    lastDts_ = epochDts100ns - 1;
    started_ = true;
    tables(output);
    tableDts_ = 0;
  }

  [[nodiscard]] bool started() const { return started_; }

  // One ADTS access unit at a Program-clock PTS. Refused (caller drops) before
  // begin(), before the epoch, or out of order - never re-timed.
  bool packetizeAudio(const uint8_t* adts, size_t size, int64_t pts100ns, std::vector<uint8_t>& output) {
    output.clear();
    if (!withAudio_ || !started_ || !adts || size < 7 || adts[0] != 0xff || (adts[1] & 0xf0) != 0xf0 ||
        pts100ns < epoch_ || (audioStarted_ && pts100ns <= lastAudioPts_)) return false;
    audioStarted_ = true;
    lastAudioPts_ = pts100ns;
    const uint64_t pts = ticks(pts100ns - epoch_);
    const size_t pesLength = 3 + 5 + size;
    if (pesLength > 0xffff) return false;
    std::vector<uint8_t> pes{0, 0, 1, 0xc0, static_cast<uint8_t>(pesLength >> 8),
                             static_cast<uint8_t>(pesLength), 0x80, 0x80, 5};
    timestamp(pes, 2, pts);
    pes.insert(pes.end(), adts, adts + size);
    emit(output, pes, kAudioPid, audioCounter_, nullptr, true);
    return true;
  }

  bool packetize(const GpuEncodedChunk& chunk, std::vector<uint8_t>& output) {
    output.clear();
    if (!chunk.data || chunk.size < 6 || !chunk.timingValid || chunk.dts100ns < 0 ||
        chunk.pts100ns < chunk.dts100ns ||
        (started_ && chunk.dts100ns <= lastDts_)) return false;
    if (chunk.data[0] != 0 || chunk.data[1] != 0 ||
        !(chunk.data[2] == 1 || (chunk.data[2] == 0 && chunk.data[3] == 1))) return false;
    if (!started_) epoch_ = chunk.dts100ns;
    const uint64_t pts = ticks(chunk.pts100ns - epoch_);
    const uint64_t dts = ticks(chunk.dts100ns - epoch_);
    if (!started_ || chunk.keyframe || dts - tableDts_ >= 9000) {
      tables(output);
      tableDts_ = dts;
    }
    started_ = true;
    lastDts_ = chunk.dts100ns;
    lastPts_ = (std::max)(lastPts_, pts);
    lastDuration_ = chunk.duration100ns > 0 ? ticks(chunk.duration100ns) : lastDuration_;

    std::vector<uint8_t> pes{0, 0, 1, 0xe0, 0, 0, 0x80,
                             static_cast<uint8_t>(pts == dts ? 0x80 : 0xc0),
                             static_cast<uint8_t>(pts == dts ? 5 : 10)};
    timestamp(pes, pts == dts ? 2 : 3, pts);
    if (pts != dts) timestamp(pes, 1, dts);
    // An AUD makes the access-unit boundary explicit even for MFTs which omit
    // AUD NALs. Duplicate AUDs are avoided by inspecting the first start code.
    const size_t prefix = chunk.size >= 4 && chunk.data[2] == 0 ? 4 : 3;
    const bool aud = chunk.size > prefix && (codec_ == Codec::Hevc
        ? ((chunk.data[prefix] >> 1) & 63) == 35
        : (chunk.data[prefix] & 31) == 9);
    if (!aud) {
      if (codec_ == Codec::Hevc) pes.insert(pes.end(), {0, 0, 0, 1, 0x46, 1, 0x50});
      else pes.insert(pes.end(), {0, 0, 0, 1, 0x09, 0xf0});
    }
    pes.insert(pes.end(), chunk.data, chunk.data + chunk.size);
    // #1707: a PES that fits declares its length, so a demuxer hands the picture
    // on the moment its last byte arrives. Left open (0, allowed for video only)
    // it waits for the NEXT picture's start: one frame interval of latency on
    // every picture (measured: FFmpeg's own delay per picture 33.8 -> 17.0 ms
  // median at 60 fps), and the last picture of a stream waits for EOF. Larger
    // pictures (big keyframes) stay open. endVideo() releases the last one at a stop.
    if (pes.size() - 6 <= 0xffff) {
      pes[4] = static_cast<uint8_t>((pes.size() - 6) >> 8);
      pes[5] = static_cast<uint8_t>(pes.size() - 6);
    }
    emit(output, pes, kVideoPid, videoCounter_, &dts, chunk.keyframe);
    return true;
  }

  // #1707/#1732: ends the stream's video at a stop. FFmpeg's TS demuxer hands
  // each video PES to its H.264/HEVC parser, which completes an access unit
  // only when the NEXT one starts: the last picture of a stream stayed inside
  // FFmpeg until stdin closed, went out with the SRT close, and the receiver
  // dropped what was still in its latency buffer (#1732: the last picture cut
  // to 77 of 93 TS packets). A padding PES (0xBE, the first #1707 attempt)
  // completes an open-ended PES but never reaches the parser, so it did not
  // release the picture. This is an access unit delimiter in a PES of its own,
  // one frame after the last picture: the parser sees the next unit start and
  // hands the last picture on at once, so it is sent at the start of the stop's
  // hold. The delimiter is left as an access unit with no picture; the SRT
  // sender drops it with filter_units (srtEndOfVideoDelimiterBsf), so no
  // receiver ever sees it ("missing picture in access unit").
  bool endVideo(std::vector<uint8_t>& output) {
    output.clear();
    if (!started_) return false;
    const uint64_t pts = lastPts_ + (lastDuration_ > 0 ? lastDuration_ : 1);
    std::vector<uint8_t> pes{0, 0, 1, 0xe0, 0, 0, 0x80, 0x80, 5};
    timestamp(pes, 2, pts);
    if (codec_ == Codec::Hevc) pes.insert(pes.end(), {0, 0, 0, 1, 0x46, 1, 0x50});
    else pes.insert(pes.end(), {0, 0, 0, 1, 0x09, 0xf0});
    pes[4] = static_cast<uint8_t>((pes.size() - 6) >> 8);
    pes[5] = static_cast<uint8_t>(pes.size() - 6);
    emit(output, pes, kVideoPid, videoCounter_, nullptr, false);
    return true;
  }

 private:
  static constexpr uint16_t kVideoPid = 0x100;
  static constexpr uint16_t kAudioPid = 0x101;

  // Split one PES into 188-byte packets. `pcr` (video only) rides the first
  // packet's adaptation field; the last packet is padded with stuffing.
  static void emit(std::vector<uint8_t>& output, const std::vector<uint8_t>& pes, uint16_t pid,
                   uint8_t& counter, const uint64_t* pcr, bool randomAccess) {
    size_t offset = 0;
    while (offset < pes.size()) {
      std::array<uint8_t, 188> packet;
      packet.fill(0xff);
      const bool first = offset == 0;
      packet[0] = 0x47;
      packet[1] = static_cast<uint8_t>((pid >> 8) | (first ? 0x40 : 0));
      packet[2] = static_cast<uint8_t>(pid);
      packet[3] = 0x10 | (counter++ & 15);
      const size_t count = (std::min)(pes.size() - offset, first && pcr ? size_t{176} : size_t{184});
      const size_t adaptation = 184 - count;
      if (adaptation) {
        packet[3] |= 0x20;
        packet[4] = static_cast<uint8_t>(adaptation - 1);
        if (adaptation > 1) packet[5] = first ? ((pcr ? 0x10 : 0) | (randomAccess ? 0x40 : 0)) : 0;
        if (first && pcr) {
          const uint64_t value = *pcr & ((uint64_t{1} << 33) - 1);
          packet[6] = static_cast<uint8_t>(value >> 25);
          packet[7] = static_cast<uint8_t>(value >> 17);
          packet[8] = static_cast<uint8_t>(value >> 9);
          packet[9] = static_cast<uint8_t>(value >> 1);
          packet[10] = static_cast<uint8_t>((value << 7) | 0x7e);
          packet[11] = 0;
        }
      }
      std::copy_n(pes.data() + offset, count, packet.data() + 4 + adaptation);
      output.insert(output.end(), packet.begin(), packet.end());
      offset += count;
    }
  }

  static uint64_t ticks(int64_t hns) {
    // Quotient/remainder avoids overflowing on a long-running program clock.
    return static_cast<uint64_t>(hns / 1000) * 9 +
           static_cast<uint64_t>((hns % 1000) * 9 + 500) / 1000;
  }

  static void timestamp(std::vector<uint8_t>& bytes, uint8_t prefix, uint64_t time) {
    bytes.push_back(static_cast<uint8_t>((prefix << 4) | (((time >> 30) & 7) << 1) | 1));
    bytes.push_back(static_cast<uint8_t>(time >> 22));
    bytes.push_back(static_cast<uint8_t>((time >> 14) | 1));
    bytes.push_back(static_cast<uint8_t>(time >> 7));
    bytes.push_back(static_cast<uint8_t>((time << 1) | 1));
  }

  static void section(std::vector<uint8_t>& output, uint16_t pid, uint8_t& counter,
                      std::vector<uint8_t> bytes) {
    uint32_t crc = 0xffffffff;
    for (uint8_t byte : bytes) {
      crc ^= static_cast<uint32_t>(byte) << 24;
      for (int bit = 0; bit < 8; ++bit)
        crc = (crc & 0x80000000) ? (crc << 1) ^ 0x04c11db7 : crc << 1;
    }
    for (int shift = 24; shift >= 0; shift -= 8) bytes.push_back(static_cast<uint8_t>(crc >> shift));
    std::array<uint8_t, 188> packet;
    packet.fill(0xff);
    packet[0] = 0x47;
    packet[1] = static_cast<uint8_t>(0x40 | (pid >> 8));
    packet[2] = static_cast<uint8_t>(pid);
    packet[3] = 0x10 | (counter++ & 15);
    packet[4] = 0; // section pointer
    std::copy(bytes.begin(), bytes.end(), packet.begin() + 5);
    output.insert(output.end(), packet.begin(), packet.end());
  }

  void tables(std::vector<uint8_t>& output) {
    section(output, 0, patCounter_, {0, 0xb0, 13, 0, 1, 0xc1, 0, 0, 0, 1, 0xf0, 0});
    std::vector<uint8_t> pmt{2, 0xb0, static_cast<uint8_t>(withAudio_ ? 23 : 18), 0, 1, 0xc1, 0, 0, 0xe1, 0, 0xf0, 0,
                             static_cast<uint8_t>(codec_ == Codec::Hevc ? 0x24 : 0x1b), 0xe1, 0, 0xf0, 0};
    // Stream type 0x0f: ISO/IEC 13818-7 AAC with ADTS framing.
    if (withAudio_) pmt.insert(pmt.end(), {0x0f, 0xe1, 0x01, 0xf0, 0});
    section(output, 0x1000, pmtCounter_, std::move(pmt));
  }

  Codec codec_;
  bool withAudio_ = false;
  bool started_ = false, audioStarted_ = false;
  int64_t epoch_ = 0, lastDts_ = 0, lastAudioPts_ = 0;
  uint64_t tableDts_ = 0;
  uint64_t lastPts_ = 0, lastDuration_ = 0;  // 90 kHz: the latest picture PTS and step, for endVideo()
  uint8_t patCounter_ = 0, pmtCounter_ = 0, videoCounter_ = 0, audioCounter_ = 0;
};

} // namespace corevideo::modules
