// macOS Program buffer Stage 2 Task 8: the recording derivative pool (see the
// header). Compiled under the same gate as MetalProgramBuffer.mm.

#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_METAL

#include "compositor/MetalRecordingPool.h"

#import <CoreVideo/CoreVideo.h>
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#include <os/lock.h>

#include <atomic>
#include <vector>

namespace corevideo::compositor {

struct MetalRecordingPool::State {
  os_unfair_lock lock = OS_UNFAIR_LOCK_INIT;  // leaf: guards `free` only
  std::vector<CVPixelBufferRef> buffers;      // one pool reference each, released in the destructor
  std::vector<id<MTLTexture>> textures;       // over each buffer's IOSurface
  std::vector<char> free;                     // 1 = returned to the pool (maybe still read elsewhere)
  std::atomic<std::uint64_t> exhausted{0};
  int width = 0, height = 0;
  std::size_t bytes = 0;

  ~State() {
    @autoreleasepool {
      textures.clear();
      for (CVPixelBufferRef buffer : buffers)
        if (buffer) CVPixelBufferRelease(buffer);
    }
  }

  // Free and retained only by the pool: nothing (AVAssetWriter, VideoToolbox,
  // the writer's tail-hold picture) still holds the CVPixelBuffer. Not also
  // IOSurfaceIsInUse: measured (review round 1) to read true for every buffer
  // of the pool at all times, free ones included (the pool's own Metal texture
  // and the CVPixelBuffer hold the surface's use count), so it cannot tell a
  // reader from the pool; with it acquire() never succeeded.
  bool reusable(std::size_t i) const {
    return free[i] && CFGetRetainCount(buffers[i]) == 1;
  }
};

namespace {

struct UnfairLockGuard {
  explicit UnfairLockGuard(os_unfair_lock& l) : lock(l) { os_unfair_lock_lock(&lock); }
  ~UnfairLockGuard() { os_unfair_lock_unlock(&lock); }
  os_unfair_lock& lock;
};

}  // namespace

std::shared_ptr<MetalRecordingPool> MetalRecordingPool::create(id<MTLDevice> device, int width, int height,
                                                               int capacity, std::string& error) {
  if (!device || width <= 0 || height <= 0 || capacity <= 0) {
    error = "invalid recording pool request";
    return nullptr;
  }
  auto state = std::make_shared<State>();
  state->width = width;
  state->height = height;
  state->buffers.assign(static_cast<std::size_t>(capacity), nullptr);
  state->textures.resize(static_cast<std::size_t>(capacity));
  state->free.assign(static_cast<std::size_t>(capacity), 1);
  @autoreleasepool {
    NSDictionary* attributes = @{
      (__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey : @{},
      (__bridge NSString*)kCVPixelBufferMetalCompatibilityKey : @YES,
    };
    for (int i = 0; i < capacity; ++i) {
      CVPixelBufferRef buffer = nullptr;
      const CVReturn made = CVPixelBufferCreate(kCFAllocatorDefault, static_cast<size_t>(width),
                                                static_cast<size_t>(height), kCVPixelFormatType_32BGRA,
                                                (__bridge CFDictionaryRef)attributes, &buffer);
      if (made != kCVReturnSuccess || !buffer) {
        error = "CVPixelBufferCreate failed for recording pool buffer " + std::to_string(i) + " (" +
                std::to_string(made) + ")";
        return nullptr;
      }
      state->buffers[static_cast<std::size_t>(i)] = buffer;
      IOSurfaceRef surface = CVPixelBufferGetIOSurface(buffer);
      if (!surface) {
        error = "recording pool buffer " + std::to_string(i) + " has no IOSurface";
        return nullptr;
      }
      MTLTextureDescriptor* desc =
          [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                             width:static_cast<NSUInteger>(width)
                                                            height:static_cast<NSUInteger>(height)
                                                         mipmapped:NO];
      desc.usage = MTLTextureUsageShaderRead;
      desc.storageMode = MTLStorageModeShared;
      id<MTLTexture> texture = [device newTextureWithDescriptor:desc iosurface:surface plane:0];
      if (!texture) {
        error = "MTLTexture creation failed for recording pool buffer " + std::to_string(i);
        return nullptr;
      }
      state->textures[static_cast<std::size_t>(i)] = texture;
      state->bytes += CVPixelBufferGetDataSize(buffer);
    }
  }
  std::shared_ptr<MetalRecordingPool> pool(new MetalRecordingPool());
  pool->state_ = std::move(state);
  return pool;
}

MetalRecordingPool::~MetalRecordingPool() = default;

std::optional<MetalRecordingPool::Lease> MetalRecordingPool::acquire() {
  State& s = *state_;
  std::size_t index = s.buffers.size();
  {
    UnfairLockGuard guard(s.lock);
    for (std::size_t i = 0; i < s.buffers.size(); ++i) {
      if (s.reusable(i)) {
        s.free[i] = 0;
        index = i;
        break;
      }
    }
  }
  if (index == s.buffers.size()) {
    s.exhausted.fetch_add(1, std::memory_order_relaxed);
    return std::nullopt;
  }
  Lease lease;
  lease.texture = s.textures[index];
  // The deleter keeps the pool state alive and only flips a flag under the leaf
  // lock: no Metal, no allocation, any thread.
  std::shared_ptr<State> keep = state_;
  lease.pixelBuffer = std::shared_ptr<const void>(s.buffers[index], [keep, index](const void*) {
    UnfairLockGuard guard(keep->lock);
    keep->free[index] = 1;
  });
  return lease;
}

std::uint64_t MetalRecordingPool::exhausted() const { return state_->exhausted.load(std::memory_order_relaxed); }
std::size_t MetalRecordingPool::bytes() const { return state_->bytes; }
int MetalRecordingPool::capacity() const { return static_cast<int>(state_->buffers.size()); }
int MetalRecordingPool::width() const { return state_->width; }
int MetalRecordingPool::height() const { return state_->height; }

int MetalRecordingPool::availableForTest() const {
  UnfairLockGuard guard(state_->lock);
  int n = 0;
  for (std::size_t i = 0; i < state_->buffers.size(); ++i)
    if (state_->reusable(i)) ++n;
  return n;
}

}  // namespace corevideo::compositor

#endif  // !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_METAL
