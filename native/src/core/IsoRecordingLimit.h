#pragma once

#include <cstddef>

namespace corevideo::core {

// The most ISO recordings one take carries. Reported to the shells as
// hardware.maxIsoRecordings and enforced where the core reads a take's ISO
// selection, so a shell cannot arm more than the platform was qualified for.
//
// Eight on every platform. On the Mac the hardware encoder carries about six
// concurrent 1080p60 encodes, so the recorder places the first ISO files on
// hardware and encodes the rest in software (AVFoundationEncoderAdapter,
// hardwareIsoSlots).
inline constexpr std::size_t kMaxIsoRecordings = 8;

}  // namespace corevideo::core
