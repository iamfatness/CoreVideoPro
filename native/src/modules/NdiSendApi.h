#pragma once

// The minimal libNDI send ABI the NDI output sender resolves at runtime, and the
// sender's clocking policy. Declared here (not in the SDK header, which we never
// include) so the build stays hermetic and tests can drive a sender through
// emulated entrypoints (#1683).

#include "modules/Interfaces.h"

#include <cstddef>
#include <cstdint>
#include <memory>

namespace corevideo::modules {

// ---------------------------------------------------------------------------
// Minimal libNDI ABI surface. The struct layouts match the published
// `Processing.NDI.Lib.h` v5 ABI. We runtime-probe Processing.NDI.Lib.x64.dll /
// the POSIX shared object and resolve the v5 C entrypoints by name.
extern "C" {

typedef enum {
  NDIlib_FourCC_type_UYVY = 0x59565955,  // 'UYVY'
  NDIlib_FourCC_type_BGRA = 0x41524742,  // 'BGRA'
} NDIlib_FourCC_video_type_e;

typedef enum {
  NDIlib_frame_format_type_progressive = 1,
} NDIlib_frame_format_type_e;

typedef enum {
  NDIlib_FourCC_audio_type_FLTP = 0x70746C66,  // 'fltp'
} NDIlib_FourCC_audio_type_e;

typedef struct {
  const char* p_ndi_name;
  const char* p_groups;
  bool clock_video;
  bool clock_audio;
} NDIlib_send_create_t;

typedef struct {
  int xres;
  int yres;
  NDIlib_FourCC_video_type_e FourCC;
  int frame_rate_N;
  int frame_rate_D;
  float picture_aspect_ratio;
  NDIlib_frame_format_type_e frame_format_type;
  int64_t timecode;
  const uint8_t* p_data;
  int line_stride_in_bytes;
  const char* p_metadata;
  int64_t timestamp;
} NDIlib_video_frame_v2_t;

typedef struct {
  int sample_rate;
  int no_channels;
  int no_samples;
  int64_t timecode;
  const float* p_data;
  int channel_stride_in_bytes;
  const char* p_metadata;
  int64_t timestamp;
} NDIlib_audio_frame_v2_t;

}  // extern "C"

using NDIlib_send_instance_t = void*;

struct NdiSendApi {
  bool (*initialize)() = nullptr;
  void (*destroy)() = nullptr;
  NDIlib_send_instance_t (*send_create)(const NDIlib_send_create_t*) = nullptr;
  void (*send_destroy)(NDIlib_send_instance_t) = nullptr;
  void (*send_video)(NDIlib_send_instance_t, const NDIlib_video_frame_v2_t*) = nullptr;
  void (*send_audio)(NDIlib_send_instance_t, const NDIlib_audio_frame_v2_t*) = nullptr;
  int (*get_no_connections)(NDIlib_send_instance_t, uint32_t) = nullptr;
  bool complete() const {
    return initialize && destroy && send_create && send_destroy && send_video && send_audio;
  }
};

// #1683: which streams libNDI clocks (paces to real time inside the send call).
// NEITHER. Video and audio are sent from ONE serial worker (AsyncOutputSender), and
// our syncs already arrive on the Program render clock, so libNDI pacing adds
// nothing but a limit on catching up:
// - with audio clocked, a single render stall left an audio backlog the clocked
//   send could only drain at real time while new audio kept arriving: the worker
//   never caught up and NDI Program ran at ~3 fps for the rest of the show (the
//   NDI SDK: a sender submitting both from one thread should clock at most one);
// - with video clocked, a stall that overran a frame could never be caught up,
//   so a frame was lost. The NDI worker keeps a few pending frames
//   (kNdiMaxPendingSyncs) and sends them in order, faster than real time, each
//   with its own timecode, so every Program frame is sent.
struct NdiSendClocking {
  bool video = false;
  bool audio = false;
  static constexpr NdiSendClocking production() { return {}; }
};

// #1683: pending distinct Program frames the NDI worker keeps (in order) before it
// supersedes the oldest (counted in droppedSyncs, logged).
inline constexpr std::size_t kNdiMaxPendingSyncs = 3;

// #1683 test seam: a Program (or graphics-key) NDI sender driven by the given
// entrypoints instead of a loaded libNDI, with the given clocking (production
// by default). nullptr when NDI output is not built.
std::unique_ptr<IOutputSender> createNdiOutputSenderWithApiForTest(
    const NdiSendApi& api, bool graphicsKey = false, NdiSendClocking clocking = NdiSendClocking::production());

}  // namespace corevideo::modules
