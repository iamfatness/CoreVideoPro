#pragma once
// Windows-only (built under COREVIDEO_WITH_D3D11). Opens a BGRA texture that
// another process exported by name and wraps it as a GpuVideoFrame
// (Backend::D3D11Bgra) the compositor samples with no upload.
//
// The producer is the CEF browser host (OGraf lane 1, #1571; spec
// docs/superpowers/specs/2026-12-24-ograf-cef-design.md §8.2 step 3). It owns
// a ring of 3 textures per host generation (modules/BrowserFrameRing.h names
// them Local\CoreVideoPro.browser.<pid>.<n>.<gen>.tex<k>), each created with
// D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX
// and exported with IDXGIResource1::CreateSharedHandle under that name. CEF's
// own OnAcceleratedPaint texture has no keyed mutex; the host copies each paint
// into the ring, so this class only ever sees ring textures.
//
// Keyed mutex convention: key 0 on BOTH sides, used as plain mutual exclusion.
//   host:  AcquireSync(0) -> copy the paint in -> ReleaseSync(0) -> publish
//   core:  AcquireSync(0, 0 ms) -> sample -> ReleaseSync(0)
// Which texture is fresh is decided by the control block's published outcome
// (browserring::selectForTick), never by the key. A 1 -> 0 hand-off would force
// strict alternation: the core could not re-sample a held (no change) texture,
// and the host would stall on a slot the core skipped. The host writes slot
// (k+1) % 3, never the one it last published, so the core's 0 ms acquire of a
// published slot fails only while the host is writing that slot (the caller
// counts that as Held). The core holds a key only for one render pass. This is
// the convention the Task 0 spike ran over 220 000 frames without a failed
// acquire.
//
// The adapter is checked loudly, never worked around with a CPU path (spec
// §8.1): the consumer device's adapter LUID must equal the one the host was
// told to render on, and a cross-adapter open (E_INVALIDARG, seen in the spike)
// reports the same error.
#include "modules/GpuVideoFrame.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <memory>
#include <string>

namespace corevideo::modules {

class ImportedBgraTexture final : public GpuVideoFrame {  // backend D3D11Bgra
 public:
  static constexpr UINT64 kKey = 0;
  static constexpr const char* kAdapterMismatch = "browser texture adapter mismatch";
  static constexpr const char* kOpenFailed = "browser texture open failed";

  // Opens the named texture on `device`. On failure returns null and sets
  // `error` to kAdapterMismatch, or to text starting with kOpenFailed.
  static std::shared_ptr<ImportedBgraTexture> open(ID3D11Device1* device, const std::wstring& name,
                                                   LUID expectedAdapter, std::string& error);

  ~ImportedBgraTexture() override;
  ImportedBgraTexture(const ImportedBgraTexture&) = delete;
  ImportedBgraTexture& operator=(const ImportedBgraTexture&) = delete;

  // Acquire with 0 ms timeout; false = producer holds it (caller treats as Held).
  // Never waits. Idempotent while held. Render thread only.
  bool acquire();
  void release();
  ID3D11ShaderResourceView* srv() const { return srv_.Get(); }
  ID3D11Texture2D* texture() const { return texture_.Get(); }
  // The last AcquireSync result: S_OK, WAIT_TIMEOUT, WAIT_ABANDONED (the host
  // died holding the key) or a failure HRESULT, for health and logs.
  HRESULT lastAcquireResult() const { return lastAcquire_; }

 private:
  ImportedBgraTexture() = default;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture_;
  Microsoft::WRL::ComPtr<IDXGIKeyedMutex> mutex_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv_;
  HRESULT lastAcquire_ = S_OK;
  bool held_ = false;
};

}  // namespace corevideo::modules
