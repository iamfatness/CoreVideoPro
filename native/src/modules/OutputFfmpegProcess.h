#pragma once

#include <string>

// FFmpeg child helpers owned by RtmpOutputSenderAdapter.cpp, shared with the
// multiview output (review of #1473) so there is one resolution order and one
// kill-on-close output job, each with its loud failure logging.
namespace corevideo::modules {

// ffmpeg.exe from the configured folder, COREVIDEO_FFMPEG_BIN_DIR,
// FFMPEG_BIN_DIR, beside the core, the working directory, then PATH. Empty
// when none is found or this build has no FFmpeg output support.
[[nodiscard]] std::string resolveOutputFfmpegExecutable(const std::string& configuredBinDirectory);

// Windows: assign the child (a process HANDLE) to the output job that kills it
// when the core dies; logs loudly when that fails. A no-op elsewhere.
void adoptOutputFfmpegChild(void* process, const char* protocolTag);

}  // namespace corevideo::modules
