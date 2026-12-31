#pragma once

// Pure FFmpeg command-line builder for the RTMP program sender.
//
// Kept free of FFmpeg/dev-gate dependencies so the argument layout is
// unit-testable in the default stub build. The GPU path copies one core-
// timestamped MPEG-TS from pipe:0 carrying hardware video and the shared
// in-process AAC (#538 Slice 8); the raw-video/PCM path remains a compatibility
// fallback. Encoder choice is
// resolved upstream from RtmpCompatibility.h.

#include <algorithm>
#include <cmath>
#include <sstream>
#include <string>
#include <string_view>

#include "modules/HlsOutputPolicy.h"
#include "modules/VideoColourTags.h"

namespace corevideo::modules {

// The media-core output worker runs at the audio block cadence (normally 50 Hz),
// while an RTMP video profile may be 24/30 fps. Feeding every worker tick into
// FFmpeg overproduces large raw BGRA frames until its stdin pipe backpressures.
// This small deadline pacer admits at most the configured video rate while the
// caller can continue feeding audio on every worker tick.
//
// The GPU-direct path at or below the Program rate does not use this: there the
// Program tick is the timestamp and picks the pictures (chooseStreamVideoPacing).
// This pacer serves the raw path (FFmpeg stamps raw frames N/fps, so the count
// it admits IS the video clock), frames with no Program tick (D3D11) and
// encoders timed by the destination fps.
class RtmpVideoFramePacer {
 public:
  // How early a frame may arrive and still take its slot. The caller samples a
  // whole-millisecond steady clock after the tick's render, wake-up and pre-send
  // work, so arrivals trail the Program slot by a few milliseconds that vary
  // every tick; the grid below is anchored on the FIRST arrival, whose own delay
  // is arbitrary. This tolerance used to be 1 ms: a 60 fps destination on the
  // 60 Hz Program then refused every frame that arrived >1 ms earlier, relative
  // to the first, than a frame that had used up the slack - 2 to 152 lost
  // pictures per 30 s, depending mostly on how late the first frame happened to
  // be (mac 1.0.0 measurement A). Half a 60 Hz Program tick, in whole ms: a
  // frame up to that early is this slot's; the previous Program frame (a full
  // tick early) never is, so 30 fps on 60 Hz still takes every other frame.
  // Never more than half the destination interval.
  static constexpr double kMaxEarlyToleranceMs = 8.0;

  bool shouldWrite(double elapsedMs, int fps) {
    const double intervalMs = 1000.0 / static_cast<double>((std::max)(1, fps));
    const double toleranceMs = (std::min)(kMaxEarlyToleranceMs, intervalMs / 2.0);
    // After any admission nextWriteAtMs_ <= elapsed + interval + tolerance, so
    // only a clock that went backwards lands here.
    if (!initialized_ || elapsedMs + intervalMs + toleranceMs < nextWriteAtMs_) {
      initialized_ = true;
      nextWriteAtMs_ = elapsedMs + intervalMs;
      return true;
    }

    if (elapsedMs + toleranceMs < nextWriteAtMs_) {
      return false;
    }

    // Advance from the prior deadline rather than from the current tick. This
    // avoids a 50 Hz producer quantizing a requested 30 fps stream down to 25,
    // and it is what bounds the long-run rate: every admission moves the
    // deadline one full interval, so over any window at most one frame (the
    // tolerance) runs ahead of fps.
    nextWriteAtMs_ += intervalMs;
    // A frame later than a whole interval plus the tolerance means the producer
    // stalled. Drop the missed slots instead of "catching up" on them with a
    // burst, but keep the tolerance of slack so the tick that was queued behind
    // the stall still gets its own slot.
    while (nextWriteAtMs_ <= elapsedMs - toleranceMs) {
      nextWriteAtMs_ += intervalMs;
    }
    return true;
  }

  void reset() {
    initialized_ = false;
    nextWriteAtMs_ = 0.0;
  }

 private:
  bool initialized_ = false;
  double nextWriteAtMs_ = 0.0;
};

struct RtmpFfmpegArgsConfig {
  bool timestampedVideoInput = false;
  int width = 0;
  int height = 0;
  // #1612: the destination's render size. The raw pipe carries the Program tap
  // (width x height); when this differs FFmpeg scales to it, up or down, so the
  // stream is the operator's render size whatever Program renders. 0 = as input.
  int outputWidth = 0;
  int outputHeight = 0;
  int fps = 30;
  int bitrateKbps = 6000;
  std::string videoInputPixelFormat = "bgra";  // raw pipe:0 pixel layout
  std::string videoEncoder = "libx264";        // resolved hardware/cpu encoder
  std::string videoEncoderExtraArgs;            // encoder-specific tuning args
  double keyframeIntervalSeconds = 2.0;
  std::string rateControl = "cbr";
  std::string h264Profile = "high";
  int bFrames = 2;
  std::string endpoint;                         // already-quoted by caller? no -> quoted here
  // QA only: duplicate the exact muxed packets to a local FLV during an RTMP
  // send. This isolates our muxer timeline from receiver/transcode timing.
  std::string localFlvTapPath;
  // rtmps:// only: verify the server certificate against this PEM bundle and
  // the URL's host name. Empty = ffmpeg's TLS default, which VERIFIES NOTHING
  // with the bundled static OpenSSL (review finding 6, mac streaming Phase 2).
  // The POSIX sender passes macOS's root bundle, /etc/ssl/cert.pem.
  std::string tlsCaFile;
  // https HLS only (C15 Task 8): ask the hls muxer to verify the origin's
  // certificate against tlsCaFile. Set ONLY when HlsTlsPolicy.h says Verified,
  // i.e. the ffmpeg launched lists the muxer's tls_verify/ca_file options (the
  // pinned macOS patch). Upstream's muxer has neither, so false (the default,
  // and always on Windows) keeps today's argument string byte for byte.
  bool hlsTlsVerify = false;
  // Program audio over a second FFmpeg input. When `hasAudio` is false the
  // builder falls back to the silent `anullsrc` source so the FLV mux still
  // carries a valid AAC track. The stream sender never asks for that fallback
  // (#1708): with no Program audio it writes its own silence into a PCM input
  // and sets `hasAudio`, because `anullsrc` never ends and FFmpeg then never
  // reaches EOF to flush at a stop.
  bool hasAudio = false;
  bool audioBitstreamInput = false;  // shared AAC ADTS on the second pipe
  // #538 Slice 8: the shared AAC rides pipe:0's timestamped TS envelope with
  // the video (both PTS written by the core). Requires timestampedVideoInput
  // and audioBitstreamInput; there is then no second input at all.
  bool audioInTransportStream = false;
  // #1732: the SRT stop ends the core's TS with an access unit delimiter in a
  // PES of its own (EncodedVideoTransportStream::endVideo), so FFmpeg's parser
  // releases the last picture while the connection is held. The delimiter
  // itself is left as an access unit with no picture; filter_units drops it
  // (the mpegts muxer writes the delimiter back on every picture).
  bool endOfVideoDelimiter = false;
  int audioChannels = 2;
  int audioSampleRate = 48000;
  int audioBitrateKbps = 160;
  std::string audioSampleFormat = "f32le";      // raw PCM format on the audio pipe
  // Path/identifier of the second input. On Windows this is the inherited pipe
  // handle exposed as "pipe:3"; on POSIX it is the read end fd exposed as
  // "pipe:<fd>" or a named-pipe path.
  std::string audioInput = "pipe:3";
  // Output container. FLV is RTMP's transport; SRT carries MPEG-TS. Everything
  // else in this builder (raw pipes, pacing, encoder selection, AAC) is shared
  // between the two, which is why SRT delivery rides this same path instead of
  // linking libsrt into the core.
  std::string container = "flv";
  // #521 slice 1: when true the video input is a pre-encoded H.264 elementary
  // stream (GPU-direct hardware encode), so ffmpeg COPIES video instead of
  // re-encoding a 186 MB/s raw pipe. Shared AAC can also be copied.
  bool videoBitstreamInput = false;
  // 2026-09-20: which raw elementary stream arrives on pipe:0 in bitstream mode.
  // "h264" (Annex-B), "hevc" (Annex-B, B-frames OFF — the FLV muxer refuses
  // reordered raw HEVC) or "av1" (low-overhead OBU). Selects the raw demuxer only.
  std::string videoBitstreamCodec = "h264";
};

inline std::string quoteRtmpArgument(const std::string& value) {
  std::string quoted = "\"";
  for (const char ch : value) {
    if (ch == '"') {
      quoted += "\\\"";
    } else {
      quoted += ch;
    }
  }
  quoted += "\"";
  return quoted;
}

// The raw-stream demuxer FFmpeg needs for a GPU-direct bitstream on pipe:0.
// Unknown spellings fall back to h264, the path every build has shipped.
inline const char* rawDemuxerForBitstreamCodec(std::string_view codec) {
  if (codec == "hevc" || codec == "h265") return "hevc";
  if (codec == "av1") return "obu";
  return "h264";
}

inline void appendFfmpegMuxerOutput(std::ostringstream& args, const RtmpFfmpegArgsConfig& config) {
  if (config.container == "flv" && !config.localFlvTapPath.empty()) {
    // FFmpeg's tee parser treats backslash as an escape, even inside a quoted
    // Windows command-line argument. Use forward slashes for the local path.
    std::string tapPath = config.localFlvTapPath;
    std::replace(tapPath.begin(), tapPath.end(), '\\', '/');
    // A timestamped TS input carries its PMT stream types as codec tags (H.264
    // 27, ADTS AAC 15). A direct FLV output re-tags them itself; tee passes them
    // through and each FLV slave refuses the header ("Tag [27] incompatible").
    // Give tee the FLV ids explicitly. H.264 only: HEVC uses enhanced-FLV fourccs.
    // Tee also skips the automatic bitstream filters a direct FLV output adds:
    // the core's TS opens with audio and a bounded probe, so the slaves start
    // with no H.264 extradata and would write Annex-B units as AVC NALs.
    const bool timestampedH264 = config.videoBitstreamInput && config.timestampedVideoInput &&
        std::string_view(rawDemuxerForBitstreamCodec(config.videoBitstreamCodec)) == "h264";
    std::string slave = "[f=flv:onfail=abort]";
    if (timestampedH264) {
      args << " -tag:v 7";
      if (config.hasAudio) args << " -tag:a 10";
      slave = "[f=flv:onfail=abort:bsfs/v=extract_extradata" +
              std::string(config.hasAudio ? ":bsfs/a=aac_adtstoasc" : "") + "]";
    }
    args << " -f tee " << quoteRtmpArgument(slave + tapPath + "|" + slave + config.endpoint);
    return;
  }
  if (config.container == "hls") {
    // NEVER add -http_persistent (or anything that sets it). hlsenc's "retry with
    // a new http session" path (hlsenc.c:2598, :2808 in the pinned 8.1.3)
    // reopens with an options dict the first connection already consumed, so
    // that retry would connect WITHOUT tls_verify/ca_file: an unverified upload
    // behind a "verified" sender. Pinned by
    // HlsTlsPolicy.HlsArgumentsNeverAskForPersistentHttp.
    args << " -hls_time 2 -hls_list_size 6"
         << " -hls_flags delete_segments+omit_endlist"
         << " -hls_start_number_source epoch_us"
         << " -hls_segment_filename " << quoteRtmpArgument(hlsSegmentUrl(config.endpoint))
         << " -method PUT";
    if (config.hlsTlsVerify && !config.tlsCaFile.empty()) {
      // Muxer options of the patched hlsenc: forwarded to every playlist,
      // segment and delete request's tls:// transport.
      args << " -tls_verify 1 -ca_file " << quoteRtmpArgument(config.tlsCaFile);
    }
    args << " -f hls " << quoteRtmpArgument(config.endpoint);
    return;
  }
  if (!config.tlsCaFile.empty() && config.endpoint.rfind("rtmps://", 0) == 0) {
    // Protocol options: the rtmp protocol hands them to its tls:// transport.
    args << " -tls_verify 1 -ca_file " << quoteRtmpArgument(config.tlsCaFile);
  }
  args << " -f " << (config.container.empty() ? std::string("flv") : config.container) << " "
       << quoteRtmpArgument(config.endpoint);
}

// #1452: the raw path's colour. A BGRA pipe is full-range R'G'B' that FFmpeg's
// own scaler turns into Y'CbCr, and swscale's default is BT.601: pin it to
// BT.709 limited like every other output. An NV12 pipe is the compositor tap,
// already BT.709 limited (Bt709Limited.h), and must only be reformatted.
// `setparams` LABELS the frames entering the encoder: FFmpeg 8 negotiates
// colourspace, so encoder tags alone on an unlabelled NV12 pipe made it treat
// the tap as BT.601 and convert it again (measured: yellow 75 % 168 -> 175,
// green 133 -> 155). The encoder flags then write the VUI.
// #1612: `scaleWidth` x `scaleHeight` (both > 0) resizes the picture to the
// destination's render size in the same scale filter; the NV12 tap is already
// BT.709 limited, so scaling it keeps its matrix and range (in = out).
inline void appendProgramColourArguments(std::ostringstream& args, const std::string& inputPixelFormat,
                                         int scaleWidth = 0, int scaleHeight = 0) {
  const auto tags = programOutputColourTags();
  const bool rgb = inputPixelFormat == "bgra" || inputPixelFormat == "rgba" || inputPixelFormat == "bgr0";
  const bool resize = scaleWidth > 0 && scaleHeight > 0;
  args << " -vf ";
  if (rgb) {
    args << "scale=";
    if (resize) args << scaleWidth << ":" << scaleHeight << ":";
    args << "out_color_matrix=" << ffmpegColourSpace(tags) << ":out_range=" << ffmpegColourRange(tags) << ",";
  } else if (resize) {
    args << "scale=" << scaleWidth << ":" << scaleHeight << ":in_color_matrix=" << ffmpegColourSpace(tags)
         << ":out_color_matrix=" << ffmpegColourSpace(tags) << ":in_range=" << ffmpegColourRange(tags)
         << ":out_range=" << ffmpegColourRange(tags) << ",";
  }
  args << "setparams=range=" << ffmpegColourRange(tags) << ":colorspace=" << ffmpegColourSpace(tags)
       << ":color_primaries=bt709:color_trc=bt709";
  args << " -colorspace " << ffmpegColourSpace(tags) << " -color_primaries bt709 -color_trc bt709"
       << " -color_range " << ffmpegColourRange(tags);
}

inline std::string buildRtmpFfmpegArguments(const RtmpFfmpegArgsConfig& config) {
  const int fps = (std::max)(1, config.fps);
  const int bitrateKbps = (std::max)(1, config.bitrateKbps);
  const int audioBitrateKbps = (std::max)(32, config.audioBitrateKbps);
  const int bufferKbps = bitrateKbps * 2;
  const int maxrateKbps = config.rateControl == "vbr" ? bitrateKbps * 3 / 2 : bitrateKbps;
  const int keyframeFrames = (std::max)(1, static_cast<int>(std::round(
      static_cast<double>(fps) * (std::max)(0.5, (std::min)(10.0, config.keyframeIntervalSeconds)))));
  std::ostringstream args;
  if (config.videoBitstreamInput) {
    const bool hevc = config.videoBitstreamCodec == "hevc" || config.videoBitstreamCodec == "h265";
    // GPU-direct video is already encoded; FFmpeg only muxes/transports it.
    // HEVC's timestamped envelope preserves the encoder clock across pipe
    // bursts and missing frames. Legacy elementary inputs lack that clock.
    // Formats/rate are explicit. Bound stream analysis so FFmpeg does not
    // buffer seconds of live input before draining both pipes. The default
    // analysis exhausted the bounded encoder queue and restarted HEVC every
    // few seconds on the YouTube receiver test (#569). A nonzero duration is
    // intentional: zero selects FFmpeg's automatic/default analysis duration.
    args << " -hide_banner -loglevel warning -stats -stats_period 1";
    // Only legacy raw inputs need arrival timing for the two-input scheduler.
    // Never override timestamps carried by the H.264/HEVC transport envelope.
    if (!config.timestampedVideoInput) args << " -use_wallclock_as_timestamps 1 -r " << fps;
    args << " -f " << (config.timestampedVideoInput ? "mpegts" : rawDemuxerForBitstreamCodec(config.videoBitstreamCodec))
         << " -probesize 65536 -analyzeduration 1"
         << " -thread_queue_size 512 -i pipe:0";
    const bool unifiedInput = config.timestampedVideoInput && config.hasAudio &&
                              config.audioBitstreamInput && config.audioInTransportStream;
    if (unifiedInput) {
      // One input, one clock: FFmpeg reads both PTS streams from the core's TS
      // and only remuxes. No -re, no wallclock, no resample clock (#538 S8).
    } else if (config.hasAudio) {
      const int channels = (std::max)(1, config.audioChannels);
      const int sampleRate = (std::max)(8000, config.audioSampleRate);
      // Live PCM is already paced by the mixer. A second read-rate clock can
      // prolong video pipe blocking after an output stall while audio catches
      // up (#615). Only the synthetic, unbounded silence source needs -re.
      if (config.audioBitstreamInput) {
        args << " -thread_queue_size 512 -probesize 65536 -analyzeduration 1 -f aac -i " << config.audioInput;
      } else {
        args << " -thread_queue_size 512 -probesize 32 -analyzeduration 1 -f " << config.audioSampleFormat << " -ar " << sampleRate
             << " -ac " << channels << " -i " << config.audioInput;
      }
    } else {
      args << " -re -f lavfi -i anullsrc=channel_layout=stereo:sample_rate=48000";
    }
    args << " -map 0:v:0 -map " << (unifiedInput ? "0" : "1") << ":a:0 -c:v copy";
    if (unifiedInput && config.endOfVideoDelimiter)
      args << " -bsf:v filter_units=remove_types=" << (hevc ? "35" : "9");
    if (hevc && !config.timestampedVideoInput) args << " -bsf:v setts=ts=N/(" << fps << "*TB)";
    // Only REAL shared AAC is copied. The silent fallback input is anullsrc
    // PCM, which FLV refuses to carry raw; it is encoded like any PCM.
    if (config.hasAudio && config.audioBitstreamInput) args << " -c:a copy";
    else args << " -c:a aac -b:a " << audioBitrateKbps << "k -ar 48000"
              << " -af aresample=async=1:first_pts=0";
    if (config.endpoint.rfind("rtmp://", 0) == 0 || config.endpoint.rfind("rtmps://", 0) == 0) {
      // FFmpeg emits RTMP chunk headers and payloads as small socket writes.
      // Disabling coalescing amplified a 10 Mbps stream to ~12k packets/s on
      // the Windows live rig (#615). Keep TCP coalescing enabled; the bounded
      // asynchronous bitstream writer handles transport backpressure without
      // blocking the encoder event thread. This option does not apply to SRT.
      args << " -tcp_nodelay 0";
    }
    appendFfmpegMuxerOutput(args, config);
    return args.str();
  }
  args << " -hide_banner -loglevel warning -stats -stats_period 1"
       // The video pipe is read GREEDILY — deliberately NO -re (owner live
       // incident 2026-09-13). The application already paces writes at the 60Hz
       // video-output tick, so this input is realtime by construction. -re here
       // double-throttled it: when the RTMP push to the destination could not
       // sustain the bitrate, FFmpeg kept reading at wallclock into its internal
       // buffer while the output drained slower, so the encode fell progressively
       // behind live — measured 0.7s -> 124s of lag over ~8 min of a YouTube
       // stream ("Resumed reading ... after a lag of 123s"), which the ingest
       // read as "poor / not enough data". Without -re the pipe fills under
       // backpressure, the sender's write blocks, and AsyncOutputSender's
       // newest-wins DROPS stale frames to stay live — the standard live-encoder
       // behaviour (OBS drops "network" frames the same way). It also gets the
       // first video keyframe + decoder config to the muxer sooner, so it cannot
       // reintroduce the audio-races-ahead / no-video close the AUDIO -re guards.
       << " -thread_queue_size 512"
       << " -f rawvideo -pix_fmt " << config.videoInputPixelFormat << " -s " << config.width << "x" << config.height
       << " -r " << fps << " -i pipe:0";
  if (config.hasAudio) {
    const int channels = (std::max)(1, config.audioChannels);
    const int sampleRate = (std::max)(8000, config.audioSampleRate);
    // Real PCM can arrive in coalesced blocks after encoder startup. Pace it by
    // sample count so AAC cannot race several seconds ahead of the RTMP video
    // clock and make the ingest stall. This -re is DELIBERATELY KEPT while the
    // video pipe's was removed (see above): audio is ~256 kbps and never backs
    // up the link, so pacing it costs no live-lag, and pacing it is what keeps
    // the A/V startup ordering that prevents the audio-before-video-config close.
    // `aresample=async=1` below holds sync while video drops to live.
    args << " -re -thread_queue_size 512 -f " << config.audioSampleFormat << " -ar " << sampleRate
         << " -ac " << channels << " -i " << config.audioInput;
  } else {
    // -re is REQUIRED here. lavfi generates silence as fast as the CPU allows,
    // so without wallclock pacing the AAC stream races seconds ahead of the
    // 60fps video pipe. The muxer then emits audio packets far in advance of the
    // first video packet, and an RTMP endpoint probing the stream finds an
    // advertised h264 track with no decoder configuration ("unspecified size")
    // and closes the connection before any picture arrives. Symptom: the stream
    // connects and carries perfect audio with NO VIDEO. The real-audio branch
    // above already paces for exactly this reason; the silent branch did not.
    args << " -re -f lavfi -i anullsrc=channel_layout=stereo:sample_rate=48000";
  }
  args << " -map 0:v:0 -map 1:a:0"
       << " -c:v " << config.videoEncoder << config.videoEncoderExtraArgs
       << " -b:v " << bitrateKbps << "k -maxrate " << maxrateKbps << "k -bufsize " << bufferKbps << "k"
       << " -g " << keyframeFrames;
  if (!config.h264Profile.empty() && config.h264Profile != "auto") {
    args << " -profile:v " << config.h264Profile;
  }
  args << " -bf " << (std::max)(0, (std::min)(4, config.bFrames)) << " -pix_fmt yuv420p";
  const bool resize = config.outputWidth > 0 && config.outputHeight > 0 &&
                      (config.outputWidth != config.width || config.outputHeight != config.height);
  appendProgramColourArguments(args, config.videoInputPixelFormat, resize ? config.outputWidth : 0,
                               resize ? config.outputHeight : 0);
  args
       << " -c:a aac -b:a " << audioBitrateKbps << "k -ar 48000"
       // Keep the audio clock tied to wallclock-paced video so A/V stays in sync
       // when the PCM pipe briefly under/overruns relative to the frame pipe.
       << " -af aresample=async=1:first_pts=0";
  appendFfmpegMuxerOutput(args, config);
  return args.str();
}

}  // namespace corevideo::modules
