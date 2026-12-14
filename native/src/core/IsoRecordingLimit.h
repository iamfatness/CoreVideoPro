#pragma once

#include <cstddef>

namespace corevideo::core {

// The most ISO recordings one take carries. Reported to the shells as
// hardware.maxIsoRecordings and enforced where the core reads a take's ISO
// selection, so a shell cannot arm more than the platform was qualified for.
//
// Mac: four, the count the hardware encoder carries beside Program and one
// stream at 1080p60 (measured 2026-12-12 on an M3 Max: about six concurrent
// encodes). The target is eight, by encoding the overflow in software; this
// rises when that lands and is qualified.
// Windows and the other builds: eight, the count the full-workload soaks ran.
#if defined(__APPLE__)
inline constexpr std::size_t kMaxIsoRecordings = 4;
#else
inline constexpr std::size_t kMaxIsoRecordings = 8;
#endif

}  // namespace corevideo::core
