#pragma once

// macOS Program buffer Stage 2 Task 8 (S5a): the recording derivative pool.
// Objective-C++ only.
//
// A fixed set of IOSurface-backed BGRA CVPixelBuffers at the Program buffer's
// slot size, each with a Metal texture over its IOSurface, allocated all at once
// by create() (off the render thread: at startup, or by the resize preparer).
// The Metal compositor encodes one blit slot -> pool texture into the SLOT'S
// command buffer before committing it, so the GPU completion that makes the slot
// deliverable has also finished the recording picture. The delivered frame
// carries the pixel buffer (ProgramFrame::recordingPixelBuffer) to the recorder,
// which appends it to AVAssetWriter without a copy. Recording never holds a slot
// (G8).
//
// Ownership:
// - acquire() (render thread) never blocks and never allocates a buffer; it
//   returns nullopt when no buffer is free, and counts it (exhausted()).
// - The Lease's pixelBuffer is a shared_ptr whose LAST release returns the
//   buffer to the pool, from any thread, without touching Metal (a leaf lock and
//   a push onto a pre-reserved free list).
// - A returned buffer is handed out again only once nothing else retains it:
//   AVAssetWriter / VideoToolbox retain an appended CVPixelBuffer past our own
//   release while they encode it, and the writer keeps the last appended one for
//   its tail. acquire() skips a free buffer whose CF retain count is above the
//   pool's own reference, so a picture is never rewritten under a reader
//   (Review Focus 4; MetalProgramBufferOutputs.APoolBufferIsNeverRewrittenWhile-
//   TheWriterStillReadsIt judges it in a decoded file). IOSurfaceIsInUse is NOT
//   a usable second condition: measured true for every buffer of the pool at all
//   times (its own Metal texture keeps a use count), free ones included. So a
//   reader that kept only the IOSurface (no CVPixelBuffer retain) would not be
//   seen; nothing in this process does that. Conservative: an autoreleased
//   extra retain only delays reuse.
// - The pool's state is shared with every outstanding lease, so buffers carried
//   past their generation (a resize's carry-over, a frame a consumer still
//   holds) stay valid after the generation and its pool object are gone.

#import <Metal/Metal.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace corevideo::compositor {

class MetalRecordingPool {
 public:
  struct State;  // defined in the .mm
  struct Lease {
    id<MTLTexture> texture = nil;
    std::shared_ptr<const void> pixelBuffer;  // a CVPixelBufferRef
  };

  // Allocates `capacity` buffers now. Null with `error` set on failure.
  static std::shared_ptr<MetalRecordingPool> create(id<MTLDevice> device, int width, int height, int capacity,
                                                    std::string& error);
  ~MetalRecordingPool();
  MetalRecordingPool(const MetalRecordingPool&) = delete;
  MetalRecordingPool& operator=(const MetalRecordingPool&) = delete;

  // Render thread. Never blocks, never allocates a buffer (the lease's control
  // block is the only allocation). Nullopt when every buffer is out or still
  // retained by a reader; that call is counted in exhausted().
  std::optional<Lease> acquire();
  std::uint64_t exhausted() const;
  // Bytes of pixel storage the pool holds (every buffer, in or out).
  std::size_t bytes() const;
  int capacity() const;
  int width() const;
  int height() const;
  // Buffers acquire() could hand out right now (test observation).
  int availableForTest() const;

 private:
  MetalRecordingPool() = default;
  std::shared_ptr<State> state_;
};

}  // namespace corevideo::compositor
