#pragma once

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <string>
#include <utility>

#include "modules/SrtFfmpegArgs.h"

namespace corevideo::modules {

// The ONE place FFmpeg's own stderr becomes an operator-readable sentence, in the
// `ZoomJoinFailureMessage.h` / `OutputLifecyclePolicy.h` shape: pure, header-only,
// unit-testable without a process.
//
// WHY THIS EXISTS (owner report, 2026-09-12). A stream that would not start was
// reported to the operator as "RTMP output failed. Check the server URL, stream
// key, and network.", so the owner re-entered credentials that were already
// correct. FFmpeg had written the actual reason to its stderr temp file on the
// very first attempt:
//
//   [out#0/flv] Error opening output rtmp://a.rtmp.youtube.com/live2/<key>: I/O error
//   Error opening output files: I/O error
//
// The destination refused the connection. The stream key in that URL is the SAME
// key that worked two minutes later. Nothing read that file, so the one line
// naming the cause was thrown away - the identical gap #473/#494 closed for the
// media decoder, and the rule CLAUDE.md already states twice for this sender:
// read FFmpeg's own stderr before theorising.

// Written by the encoder callback and pipe worker; retain the initiating fault
// if a blocked pipe also breaks during recovery.
enum class BitstreamFailure { None, QueueOverflow, PipeWrite, InvalidTiming };
class BitstreamFailureState {
 public:
  void reset() { reason_.store(BitstreamFailure::None); }
  void record(BitstreamFailure reason) {
    auto expected = BitstreamFailure::None;
    reason_.compare_exchange_strong(expected, reason);
  }
  [[nodiscard]] BitstreamFailure reason() const { return reason_.load(); }
  [[nodiscard]] bool failed() const { return reason() != BitstreamFailure::None; }
 private:
  std::atomic<BitstreamFailure> reason_{BitstreamFailure::None};
};

namespace detail {

inline bool isPlausibleSecret(const std::string& secret) {
  // A 2-character "secret" matches inside ordinary words ("error", "output") and
  // would shred the very message this exists to preserve. Redaction must never
  // destroy the diagnostic it is protecting.
  return secret.size() >= 6;
}

inline void replaceAll(std::string& text, const std::string& needle, const std::string& replacement) {
  if (needle.empty()) {
    return;
  }
  std::size_t at = 0;
  while ((at = text.find(needle, at)) != std::string::npos) {
    text.replace(at, needle.size(), replacement);
    at += replacement.size();
  }
}

}  // namespace detail

/// Strips every secret that can appear in FFmpeg's diagnostics.
///
/// This runs AT THE SOURCE rather than leaving it to the snapshot redactor,
/// because `lastError` reaches `/snapshot`, the support bundle and the log, and
/// because that redactor's rtmp rule is greedy over non-whitespace (CLAUDE.md) -
/// one URL in a `lastError` eats the properties after it. The HOST deliberately
/// survives: it is the diagnostic, and it is not a secret.
[[nodiscard]] inline std::string redactFfmpegDiagnostics(std::string text,
                                                         const std::string& streamKey,
                                                         const std::string& passphrase,
                                                         const std::string& streamId = "") {
  const auto scrub = [&text](const std::string& secret, const std::string& replacement) {
    if (!detail::isPlausibleSecret(secret)) {
      return;
    }
    const auto encoded = percentEncodeSrtValue(secret);
    detail::replaceAll(text, secret, replacement);
    if (encoded != secret) {
      detail::replaceAll(text, encoded, replacement);
    }
  };
  scrub(streamKey, "<stream-key>");
  scrub(passphrase, "<passphrase>");
  scrub(streamId, "<stream-id>");
  return text;
}

/// The ffmpeg invocation as it may be written to the core log.
///
/// Review finding (mac streaming Phase 2): the one-shot "[rtmp] ffmpeg <args>"
/// line printed the output URL whole, so the RTMP stream key and the SRT
/// passphrase/Stream ID reached corevideo-native.log and every support bundle.
/// The whole raw endpoint is replaced by the redacted form the snapshot already
/// publishes FIRST - that covers a key of any length, where the secret scrub
/// below skips anything shorter than six characters - then every secret is
/// scrubbed in case the arguments carry it in another shape (percent-encoded).
[[nodiscard]] inline std::string redactFfmpegInvocation(std::string arguments,
                                                        const std::string& rawEndpoint,
                                                        const std::string& redactedEndpoint,
                                                        const std::string& streamKey,
                                                        const std::string& passphrase,
                                                        const std::string& streamId = "") {
  if (!rawEndpoint.empty() && rawEndpoint != redactedEndpoint) {
    detail::replaceAll(arguments, rawEndpoint, redactedEndpoint);
  }
  return redactFfmpegDiagnostics(std::move(arguments), streamKey, passphrase, streamId);
}

// Read enough bytes before the display tail to include a secret that straddles
// its boundary. SRT URL values can expand to three bytes per input byte when
// percent-encoded. Redact BEFORE flattenFfmpegStderrTail truncates the text.
[[nodiscard]] inline std::size_t ffmpegStderrReadBytes(std::size_t maxTailBytes,
                                                       const std::string& streamKey,
                                                       const std::string& passphrase,
                                                       const std::string& streamId) {
  return maxTailBytes + 3 * (std::max)({streamKey.size(), passphrase.size(), streamId.size()});
}

/// The last `maxBytes` of an FFmpeg stderr log, flattened to a single bounded line.
///
/// The tail and not the head: FFmpeg names the fatal reason last, and an
/// unbounded blob in `lastError` would roll the diagnosis out of a bounded log.
/// One line because `lastError` is rendered as a sentence in operator surfaces.
[[nodiscard]] inline std::string flattenFfmpegStderrTail(const std::string& raw,
                                                         std::size_t maxBytes = 2048) {
  if (raw.empty() || maxBytes == 0) {
    return "";
  }

  const std::size_t start = raw.size() > maxBytes ? raw.size() - maxBytes : 0;
  std::string tail = raw.substr(start);

  // Collapse every run of whitespace (newlines included) into a single separator
  // so multi-line FFmpeg output stays one readable sentence.
  std::string flattened;
  flattened.reserve(tail.size());
  bool pendingBreak = false;
  for (const char raw_ch : tail) {
    const auto ch = static_cast<unsigned char>(raw_ch);
    if (ch == '\r' || ch == '\n') {
      pendingBreak = !flattened.empty();
      continue;
    }
    if (std::isspace(ch) != 0) {
      if (!flattened.empty() && !pendingBreak) {
        flattened.push_back(' ');
      }
      continue;
    }
    if (pendingBreak) {
      flattened += " | ";
      pendingBreak = false;
    }
    flattened.push_back(raw_ch);
  }

  // Trim a trailing separator left by the collapse above.
  while (!flattened.empty() && (flattened.back() == ' ' || flattened.back() == '|')) {
    flattened.pop_back();
  }
  // Collapsing runs can still leave more than the budget (the " | " separators
  // are added, not removed). Trim from the FRONT: FFmpeg names the fatal reason
  // LAST, so cutting the end would drop the one line this exists to carry - the
  // bug the bounded-log test caught on the first green run.
  if (flattened.size() > maxBytes) {
    flattened.erase(0, flattened.size() - maxBytes);
  }
  return flattened;
}

/// The operator sentence: the generic failure, plus FFmpeg's own words.
///
/// An ABSENT tail leaves the generic sentence exactly as it was - inventing
/// detail we do not have would be the same lie pointing the other way.
[[nodiscard]] inline std::string describeFfmpegSenderFailure(const std::string& generic,
                                                             const std::string& redactedTail) {
  const auto firstReal = redactedTail.find_first_not_of(" \t\r\n|");
  if (firstReal == std::string::npos) {
    return generic;
  }
  if (generic.empty()) {
    return "ffmpeg: " + redactedTail;
  }
  return generic + " ffmpeg: " + redactedTail;
}

namespace detail {
inline std::string lowercaseCopy(std::string text) {
  for (auto& ch : text) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return text;
}
}  // namespace detail

/// #1316: FFmpeg could not open its output at all - the destination refused the
/// connection (RTMP/SRT connect, DNS, a rejected stream key: YouTube closes the
/// socket and FFmpeg says "I/O error"). FFmpeg opens its output before it reads
/// a single frame, and "Error opening output" is the one phrase it uses for
/// every one of those (owner show 2026-12-31 21:06, repeated for 15 minutes).
[[nodiscard]] inline bool ffmpegRefusedOutputOpen(const std::string& stderrText) {
  const auto text = detail::lowercaseCopy(stderrText);
  return text.find("error opening output") != std::string::npos;
}

/// The core's own lead sentence for that case, in place of "FFmpeg stdin write
/// failed": the pipe broke BECAUSE the far end refused, and that is what the
/// operator can act on. FFmpeg's words still follow it.
[[nodiscard]] inline std::string destinationRefusedSentence(const std::string& destination) {
  std::string name = destination;
  for (auto& ch : name) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  if (name.empty()) name = "stream";
  return "The " + name + " destination refused the connection. Check the stream key and that the destination is accepting a stream.";
}

/// #759: FFmpeg has opened its output and is muxing. FFmpeg opens every output
/// (the RTMP/SRT connect, an SRT listener's caller) before its transcode loop,
/// and only that loop prints the `-stats` progress line ("frame= ... size= ...
/// time= ... speed=..."). Until this line appears FFmpeg may have accepted
/// frames into its input pipe without being connected to anything - the state
/// that read "Live" while the sender was still connecting.
[[nodiscard]] inline bool ffmpegStderrShowsProgress(const std::string& stderrText) {
  const auto text = detail::lowercaseCopy(stderrText);
  const auto time = text.find("time=");
  if (time == std::string::npos) return false;
  return text.find("speed=", time) != std::string::npos;
}

}  // namespace corevideo::modules
