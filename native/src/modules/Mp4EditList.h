#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

// #1409. An MP4/MOV track's edit list (`moov/trak/edts/elst`) says which part of
// its media timeline plays and when. Encoders use it to hide what is not
// content: FFmpeg's AAC writes 1024 priming samples and Apple's 2112, each
// trimmed by an edit whose media_time skips them; a B-frame H.264 track is
// shifted by its composition delay the same way.
//
// MEDIA FOUNDATION IGNORES IT. Its MPEG-4 source reports raw media times
// (measured 2026-12-14 on Windows 11 26300: the first AAC sample at 0, the first
// B-frame picture at 66.7 ms, an empty edit not applied), so a clip's audio ran
// 21-48 ms behind its picture (or, with B-frames, ahead of it) in Program and in
// every recording of it. The adapter reads the edit here and maps each sample
// time itself. FFmpeg and AVFoundation apply edit lists on their own.
//
// The model is one edit per track: optional leading empty edits (a delay), then
// one media edit at rate 1. Anything beyond that sets `unsupportedEdits`; the
// first media edit still applies.
namespace corevideo::modules {

struct Mp4TrackEdit {
  bool present = false;               // the track has an edit list we applied
  int64_t mediaStart100ns = 0;        // media time of the first presented sample
  int64_t emptyLead100ns = 0;         // presentation delay from leading empty edits
  int64_t segmentDuration100ns = -1;  // presented length of the media edit; -1 = to the end
  bool unsupportedEdits = false;      // more edits than the model above; the first one applied

  // Media Foundation's (media) sample time -> the time the sample is presented.
  [[nodiscard]] int64_t presentationTime100ns(int64_t mediaTime100ns) const {
    return mediaTime100ns - mediaStart100ns + emptyLead100ns;
  }
  // The inverse, for seeking a reader to a presentation time.
  [[nodiscard]] int64_t mediaTime100ns(int64_t presentationTime100ns) const {
    return presentationTime100ns - emptyLead100ns + mediaStart100ns;
  }
  // Presentation time at which the edit ends; -1 when it runs to the end of the media.
  [[nodiscard]] int64_t presentationEnd100ns() const {
    return segmentDuration100ns < 0 ? -1 : emptyLead100ns + segmentDuration100ns;
  }
};

struct Mp4EditTimings {
  Mp4TrackEdit video;  // the first `vide` track
  Mp4TrackEdit audio;  // the first `soun` track
  // #1670: the first `vide` track's display rotation from its `tkhd` matrix,
  // atan2(b, a) in quarter turns (0, 90, 180 or 270; FFmpeg's -display_rotation 90
  // reads 270 here, its angle being anticlockwise). Only a quarter turn matters
  // to the decode size. A 90/270 clip (a portrait
  // phone recording stored landscape) is shown with width and height swapped;
  // FFmpeg rotates it on decode, so the software path's frame size must too.
  int videoRotationDegrees = 0;
};

// One decoded audio chunk mapped onto the edit: drop `dropFrames` from its
// head (priming, or media before the edit), keep the next `keepFrames`, which
// start at presentation sample `firstSample`. `pastEnd`: the chunk starts at or
// after the edit's end, so the track's presented audio is over.
struct EditedAudioChunk {
  int64_t firstSample = 0;
  size_t dropFrames = 0;
  size_t keepFrames = 0;
  bool pastEnd = false;
};
EditedAudioChunk trimAudioChunkToEdit(const Mp4TrackEdit& edit, int64_t mediaTime100ns, size_t frames, int sampleRate);

// nullopt: not an ISO BMFF / QuickTime file, or no readable `moov`.
std::optional<Mp4EditTimings> parseMp4EditTimings(const uint8_t* data, size_t size);
// Reads only box headers and the few small boxes needed (seeks past mdat and
// the sample tables), so a long file costs a handful of small reads.
std::optional<Mp4EditTimings> readMp4EditTimings(const std::string& utf8Path);

}  // namespace corevideo::modules
