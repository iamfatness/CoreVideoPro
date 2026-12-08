#pragma once

// Per-primitive raster cache (perf/designer-layer-cache, step 3 of the live
// Designer canvas). Portable: no D2D/D3D types.
//
// What it caches: the premultiplied BGRA pixels ONE draw call left on a
// transparent target, cropped to the pixels it can touch, keyed on the exact
// inputs of that draw call (absolute device geometry included). The graphics
// raster composites a hit with one nearest-neighbour, 1:1, integer-offset
// bitmap draw, which is byte-identical to issuing the draw call itself on the
// D2D software target: SrcOver of a single draw is exact there, while grouping
// two overlapping draws into one bitmap is not (it differs by up to 1 LSB). So
// the cache unit is one draw call, never a layer of several.
//
// Why the key is absolute: D2D maps template coordinates to pixels in float.
// Re-using a raster at another position would need the float mapping of the
// moved primitive to land on the same sub-pixel phase bit for bit, which is
// not guaranteed for a fractional scale or offset. An absolute key cannot be
// wrong; it hits for every primitive a revision did not touch (move one layer,
// the others hit; type in one field, the shadow and the other layers hit).
//
// Bounds: at most Capacity entries and ByteBudget bytes, least recently used
// evicted first, and every entry's bytes are charged to the process graphics
// budget (GraphicsResourceBudget::tryRetain) for as long as it is cached. A
// refused charge just skips caching. The cache belongs to one
// CompositorOverlayRaster and is touched only by its preparation owner, so it
// dies with that raster (the Designer's private preview backend is destroyed
// when its demand ends: closing the Designer frees it).

#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "graphics/GraphicsResourceBudget.h"

namespace corevideo::compositor {

class PrimitiveRasterCache {
 public:
  static constexpr size_t Capacity = 64;
  static constexpr uint64_t ByteBudget = 16ull * 1024 * 1024;
  struct Entry {
    int x = 0, y = 0, width = 0, height = 0;  // device pixels of the crop
    std::vector<uint8_t> bgra;                  // premultiplied, width * 4 stride
    std::string warning;                        // re-applied on a hit, as the draw would
  };
  struct Counters { uint64_t hits = 0, misses = 0, stored = 0, refused = 0, evicted = 0, bytes = 0, entries = 0; };

  explicit PrimitiveRasterCache(graphics::GraphicsResourceBudget* budget = &graphics::GraphicsResourceBudget::process())
      : budget_(budget) {}

  const Entry* find(const std::string& key) {
    const auto found = entries_.find(key);
    if (found == entries_.end()) { ++counters_.misses; return nullptr; }
    found->second.lastUse = ++clock_;
    ++counters_.hits;
    return &found->second.entry;
  }
  // Returns the stored entry, or null when it was not kept (too large, budget
  // refused). The caller draws from its own copy either way.
  const Entry* store(const std::string& key, Entry entry) {
    const uint64_t bytes = entry.bgra.size() + key.size() + sizeof(Slot);
    if (bytes > ByteBudget) { ++counters_.refused; return nullptr; }
    erase(key);
    while (!entries_.empty() && (entries_.size() >= Capacity || bytes_ + bytes > ByteBudget)) evictOldest();
    auto lease = budget_ ? budget_->tryRetain(bytes) : nullptr;
    if (budget_ && !lease) { ++counters_.refused; return nullptr; }
    auto& slot = entries_[key];
    slot.entry = std::move(entry); slot.bytes = bytes; slot.lease = std::move(lease); slot.lastUse = ++clock_;
    bytes_ += bytes; ++counters_.stored;
    return &slot.entry;
  }
  void clear() { entries_.clear(); bytes_ = 0; }
  Counters counters() const { auto c = counters_; c.bytes = bytes_; c.entries = entries_.size(); return c; }

  // Exact key builders: every number by its bit pattern, every string with its
  // length, so two different inputs can never share a key.
  static void put(std::string& key, double value) {
    uint64_t bits; std::memcpy(&bits, &value, sizeof bits);
    static constexpr char digits[] = "0123456789abcdef";
    for (int shift = 60; shift >= 0; shift -= 4) key += digits[(bits >> shift) & 15];
    key += ',';
  }
  static void put(std::string& key, const std::string& value) { key += std::to_string(value.size()); key += ':'; key += value; key += ','; }
  static void put(std::string& key, uint64_t value) { key += std::to_string(value); key += ','; }

 private:
  struct Slot { Entry entry; uint64_t bytes = 0, lastUse = 0; std::shared_ptr<graphics::GraphicsResourceBudget::RetainedLease> lease; };
  void erase(const std::string& key) {
    const auto found = entries_.find(key);
    if (found == entries_.end()) return;
    bytes_ -= found->second.bytes; entries_.erase(found);
  }
  void evictOldest() {
    auto oldest = entries_.begin();
    for (auto it = entries_.begin(); it != entries_.end(); ++it) if (it->second.lastUse < oldest->second.lastUse) oldest = it;
    bytes_ -= oldest->second.bytes; entries_.erase(oldest); ++counters_.evicted;
  }
  graphics::GraphicsResourceBudget* budget_;
  std::map<std::string, Slot> entries_;
  uint64_t bytes_ = 0, clock_ = 0;
  Counters counters_;
};

}  // namespace corevideo::compositor
