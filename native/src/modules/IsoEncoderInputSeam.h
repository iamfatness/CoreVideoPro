#pragma once

// Test seam (platform phase 2, Task 8): the exact picture an ISO writer hands
// its encoder, observed immediately before the encoder call. It proves that a
// licensed ISO is byte-identical to the tree before the trial watermark existed
// (IsoOutputWatermarkTest's golden) and that a trial ISO carries the mark at the
// writer's own size.
//
// Production never installs an observer: the cost is one acquire load of a null
// pointer per ISO frame. No copy, no allocation, no lock.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

namespace corevideo::modules {

enum class IsoEncoderInputFormat { Nv12, Bgra, I420 };

// The Program recording writer reports through the same seam under this id
// (L2 landing fix round 2: what a buffered Program recording actually muxes).
inline const std::string kProgramEncoderInputId = "program";

struct IsoEncoderInput {
  const std::string* sourceId = nullptr;
  int64_t frameId = 0;
  IsoEncoderInputFormat format = IsoEncoderInputFormat::Nv12;
  int width = 0;
  int height = 0;
  int stride = 0;  // bytes per row of the first plane
  const std::uint8_t* data = nullptr;
  std::size_t bytes = 0;
};

class IsoEncoderInputObserverForTest {
 public:
  virtual ~IsoEncoderInputObserverForTest() = default;
  // Called on the writer's own thread. Must not retain `input.data`.
  virtual void observe(const IsoEncoderInput& input) = 0;
};

inline std::atomic<IsoEncoderInputObserverForTest*> isoEncoderInputObserverForTest{nullptr};

inline void observeIsoEncoderInputForTest(const std::string& sourceId, int64_t frameId, IsoEncoderInputFormat format,
                                          int width, int height, int stride, const std::uint8_t* data,
                                          std::size_t bytes) {
  if (auto* observer = isoEncoderInputObserverForTest.load(std::memory_order_acquire)) {
    observer->observe(IsoEncoderInput{&sourceId, frameId, format, width, height, stride, data, bytes});
  }
}

}  // namespace corevideo::modules
