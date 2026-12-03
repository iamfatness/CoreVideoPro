#pragma once

// DirectWrite/WIC/D2D overlay-texture preparation. This owner manages the
// factories and the content-signature texture cache, and turns overlay content
// (lower-third / caption text + optional image) into a cached GPU texture whose
// SRV the compositor composites over the brand band.
//
// Cache misses run on a persistent preparation owner using a CPU WIC/D2D target.
// It never borrows the compositor's immediate context. The render thread only
// adopts immutable prepared textures; pending content uses the existing fallback.

// Only meaningful in the real D3D11 dev build; the stub build compiles this to
// nothing (same gate as D3D11CompositorAdapter.cpp).
#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_D3D11

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <d2d1.h>
#include <d3d11.h>
#include <dwrite.h>
#include <wincodec.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <map>
#include <string>
#include <compare>

#include "compositor/ComPtrLite.h"
#include "compositor/PrimitiveRasterCache.h"
#include "graphics/PreparationCache.h"
#include "graphics/GraphicsResourceBudget.h"
#include "graphics/GraphicsTemplate.h"
#include "compositor/CompositorLayout.h"
#include "modules/Interfaces.h"

namespace corevideo::modules {

class CompositorOverlayRaster {
 public:
  // The shared overlay preparation cache budget (one cache per D3D11 adapter).
  static constexpr uint64_t kPreparationBudgetBytes = 256ull * 1024 * 1024;
  CompositorOverlayRaster();
  ~CompositorOverlayRaster();
  void beginFrame() {
    pendingThisFrame_ = failedThisFrame_ = false;
    activeLease_.reset(); activeResource_.reset(); lastState_ = "unprepared";
  }
  bool pendingThisFrame() const { return pendingThisFrame_; }
  bool failedThisFrame() const { return failedThisFrame_; }
  const char* preparationState() const {
    return lastState_;
  }
  std::shared_ptr<const graphics::GraphicsRunLayout> activeRuns() const;
  // Wall time the preparation owner spent on the active raster (diagnostics).
  double activePrepareMs() const;
  // Test seam and diagnostics for the primitive raster cache. Disabling it
  // draws every primitive directly (the reference the cache must equal).
  void setPrimitiveCacheEnabled(bool enabled) { primitiveCacheEnabled_.store(enabled, std::memory_order_relaxed); }
  // Read only while no preparation runs (tests).
  compositor::PrimitiveRasterCache::Counters primitiveCacheCounters() const { return primitiveCache_.counters(); }
  // Admission and completion counters of the preparation cache (tests and diagnostics; safe at any time).
  auto preparationCounters() const { return cache_.counters(); }
  // The exact cache key of one plain text draw call (public for its tests).
  static std::string textCacheKey(const graphics::GraphicsPrimitive& p, float scale, float offsetX, float offsetY, D2D1_SIZE_U size);
  // P9 glass plates of the last call's prepared raster; null when it has none.
  std::shared_ptr<const graphics::GraphicsBackdropSet> activeBackdrops() const;
  std::shared_ptr<const void> lease() const { return activeLease_; }
  std::shared_ptr<const graphics::GraphicsPreparedResource> preparedResource();
  void refuseGpuLease() {
    failedThisFrame_ = true;
    setWarning(internedWarning("Graphics GPU retirement capacity unavailable."));
  }
  const std::string& lastWarning() const { return lastWarning_; }
  // The same text by reference, for per-frame facts (null when empty): copying
  // it into each fact would allocate on the render thread every frame (Metal
  // graphics G2 review 2; CoreTextOverlayRaster::sharedWarning is the twin).
  const std::shared_ptr<const std::string>& sharedWarning() const { return sharedWarning_; }
  // Called by the package/library worker only. Uses the exact native typography,
  // layout and image decoder, never a shell approximation or Program texture.
  std::vector<uint8_t> thumbnailPng(const CompositorOverlayContent& overlay, int width, int height, std::string& warning);
  // Rasters the overlay's accent bar + text (+ optional WIC image) into a GPU
  // texture using DirectWrite/D2D and returns its SRV, or nullptr to fall back
  // to the accent-bar draw. The texture holds PREMULTIPLIED alpha over a
  // transparent background (the brand band is drawn separately as a quad so its
  // alpha animation matches the CPU mirror exactly). Cached by
  // overlayContentSignature: re-rastered only when text/brand/size changes.
  // Geometry comes from computeOverlayTileLayout (OverlayTileRaster.h) — the
  // same resolver the portable CPU tile rasters — so preview and program agree
  // on placement by construction.
  //
  // `device` supplies free-threaded immutable texture creation. `context` is
  // retained in the call signature for compatibility and is never accessed.
  // Target dimensions select the raster scale; cold content returns pending.
  ID3D11ShaderResourceView* rasterOverlayTexture(
      ID3D11Device* device,
      ID3D11DeviceContext* context,
      const CompositorOverlayContent& overlay,
      const compositor::LayerRect& rect,
      int targetWidth,
      int targetHeight,
      const std::string& preparationSlot = {},
      bool strictResources = false,
      std::shared_ptr<const graphics::GraphicsPreparedResource> prepared = {});

 private:
  // Lazily creates the D2D/DirectWrite (and best-effort WIC) factories used by
  // the overlay raster. Failed content keys stay failed rather than retrying
  // every frame; a repaired revision can retry without restarting the owner.
  bool ensureOverlayRasterFactories();

  struct ImageInput {
    ComPtrLite<IWICBitmapFrameDecode> frame;
    uint64_t cpuBytes = 0;
    // False when the packaged PNG's pixel stream does not inflate. WIC would
    // decode it to blank pixels with S_OK (see pngPixelStreamDecodes).
    bool pixelsDecode = true;
  };
  // Probe and retain the same decoder frame before reserving conversion memory.
  // No path is reopened between sizing and decode. Native instance assets will
  // additionally use the versioned package importer; this preserves legacy URIs.
  ImageInput openOverlayImage(const std::string& imageUri);
  ImageInput openPackagedImage(const graphics::GraphicsAsset& asset);
  ComPtrLite<ID2D1Bitmap> decodeOverlayImage(ID2D1RenderTarget* target, const ImageInput& image, bool referenceDpi = false);

  // Draws one line of text into `box`, vertically centered, trimmed with an
  // ellipsis when it overflows. Returns false only on factory/format failure.
  bool drawOverlayTextLine(
      ID2D1RenderTarget* target,
      const std::string& text,
      const std::string& fontFamily,
      DWRITE_FONT_WEIGHT weight,
      const D2D1_RECT_F& box,
      const D2D1_COLOR_F& color, float explicitFontSize = 0.f);
  bool drawTemplate(ID2D1RenderTarget* target, const graphics::GraphicsDrawing& drawing, float scale,
                    const std::map<std::string, ImageInput>& images, size_t first, size_t count,
                    float offsetX = 0, float offsetY = 0, bool cachePrimitives = false);
  bool drawVector(ID2D1RenderTarget* target, const graphics::GraphicsPrimitive& p);
  bool drawCachedText(ID2D1RenderTarget* target, const graphics::GraphicsPrimitive& p, float scale, float offsetX, float offsetY);
  // True when DirectWrite draws this text as outlines (large sizes): such text is never cached (drawCachedText).
  bool textDrawsAsOutline(const graphics::GraphicsPrimitive& p, float scale);

  // DirectWrite/D2D overlay raster cache: overlayContentSignature (FNV-1a over
  // text/brand/font/size, deliberately excluding animation state) -> rendered
  // text texture. Rasters happen only on content/size change; frames reuse the
  // SRV.
  struct OverlayRasterTex {
    std::vector<uint8_t> thumbnail;
    std::shared_ptr<const graphics::GraphicsRunLayout> runs;
    std::shared_ptr<const graphics::GraphicsBackdropSet> backdrops;
    // Declared first so the texture/view release before their budget charge.
    std::shared_ptr<graphics::GraphicsResourceBudget::Lease> budget;
    ComPtrLite<ID3D11Texture2D> texture;
    ComPtrLite<ID3D11ShaderResourceView> view;
    double prepareMs = 0;  // layout + raster + upload on the preparation owner
  };
  struct Request {
    std::shared_ptr<ID3D11Device> device;
    CompositorOverlayContent overlay;
    int width = 0, height = 0;
    bool strictResources = false;
    bool thumbnail = false;
  };
  struct Key {
    uintptr_t device = 0;
    uint64_t signature = 0;
    std::array<uint8_t, 32> contentHash{};
    bool hasContentHash = false;
    auto operator<=>(const Key&) const = default;
  };
  using Cache = graphics::PreparationCache<Key, Request, OverlayRasterTex>;
  Cache::Result prepareRaster(const Request& request);
  static std::shared_ptr<const std::string> internedWarning(const char* text);
  // Keeps lastWarning_ (reused capacity) and sharedWarning_ in step.
  void setWarning(std::shared_ptr<const std::string> warning);
  ComPtrLite<ID2D1Factory> d2dFactory_;
  ComPtrLite<IDWriteFactory> dwriteFactory_;
  // Pinned text rendering params (see ensureOverlayRasterFactories).
  ComPtrLite<IDWriteRenderingParams> textRenderingParams_;
  ComPtrLite<IWICImagingFactory> wicFactory_;
  std::string lastWarning_;
  std::shared_ptr<const std::string> sharedWarning_;
  // Final review I3: the crawl-beyond-budget refusal text, built once per (items, charged bytes, retained) and reused on
  // every frame the refusal holds, so the render thread does not allocate or format it per frame.
  struct CrawlRefusalKey {
    uint64_t items = 0, bytes = 0;
    bool retained = false;
    bool operator==(const CrawlRefusalKey&) const = default;
  };
  CrawlRefusalKey crawlRefusalKey_{};
  std::shared_ptr<const std::string> crawlRefusal_;
  const std::shared_ptr<const std::string>& crawlRefusalWarning(uint64_t items, uint64_t bytes, bool retained);
  std::string workerWarning_;
  bool pendingThisFrame_ = false, failedThisFrame_ = false;
  const char* lastState_ = "unprepared";
  std::shared_ptr<const Cache::Result> activeLease_;
  std::shared_ptr<const graphics::GraphicsPreparedResource> activeResource_;
  uintptr_t activeDevice_ = 0;
  uint64_t activeSignature_ = 0;
  int activeWidth_ = 0, activeHeight_ = 0;
  std::array<uint8_t, 32> activeContentHash_{};
  bool activeHasContentHash_ = false;
  // Weak, fixed-size memo of resources handed out (preparedResource(); Metal
  // graphics G2 D7, the twin of CoreTextOverlayRaster::resourceCache_).
  struct CachedResource {
    const void* source = nullptr;
    std::weak_ptr<const graphics::GraphicsPreparedResource> resource;
  };
  std::array<CachedResource, 32> resourceCache_{};
  size_t resourceCacheNext_ = 0;
  // Primitive raster cache (PrimitiveRasterCache.h) and its scratch target:
  // preparation owner only. Declared before cache_ so the owner is joined first.
  compositor::PrimitiveRasterCache primitiveCache_;
  ComPtrLite<IWICBitmap> scratchBitmap_;
  ComPtrLite<ID2D1RenderTarget> scratchTarget_;
  UINT32 scratchWidth_ = 0, scratchHeight_ = 0;
  std::atomic<bool> primitiveCacheEnabled_{true};
  // Last member: join the owner before destroying its factories or callback state.
  Cache cache_;
};

}  // namespace corevideo::modules

#endif  // !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_D3D11
