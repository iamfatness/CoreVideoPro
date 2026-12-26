#pragma once
// Windows-only (built under COREVIDEO_WITH_D3D11). Opens a BGRA texture that
// another process exported by name and wraps it as a GpuVideoFrame
// (Backend::D3D11Bgra) with an SRV on the opening device.
//
// NOT YET SAMPLED BY THE COMPOSITOR. D3D11CompositorAdapter only accepts
// D3DVideoImage / D3DI420VideoImage (dynamic_pointer_cast + view(consumerId)
// in program admission and acquireSourceTex). Task 5 of
// docs/superpowers/plans/2026-12-24-cef-browser-host-lane1.md must open this
// on the compositor's own device and teach admission + acquireSourceTex this
// type (or wrap it), or the frame is refused as incompatible.
//
// The producer is the CEF browser host (OGraf lane 1, #1571; spec
// docs/superpowers/specs/2026-12-24-ograf-cef-design.md §8.2 step 3). It owns
// a ring of 3 textures per host generation (modules/BrowserFrameRing.h names
// them Local\CoreVideoPro.browser.<pid>.<n>.<gen>.tex<k>), each created with
// D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX
// and exported with IDXGIResource1::CreateSharedHandle under that name. CEF's
// own OnAcceleratedPaint texture has no keyed mutex; the host copies each paint
// into the ring, so this class only ever sees ring textures. The core opens
// them with DXGI_SHARED_RESOURCE_READ only: it samples and never writes.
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
// Threading: unlike other GpuVideoFrames (immutable once published), this
// object is mutable: acquire()/release() change its keyed-mutex state. It is
// owned by the render thread; acquire() and release() run only there, and it
// must not be acquired when its last reference drops (the destructor logs and
// asserts rather than releasing off-thread).
//
// Adapter checks are loud, never a CPU fallback (spec §8.1):
//   - open() refuses a consumer device whose adapter LUID is not the one the
//     host was told to render on: error kAdapterMismatch.
//   - OpenSharedResourceByName returns E_INVALIDARG BOTH for a texture made on
//     another adapter (seen in the Task 0 spike) and for a name that does not
//     exist yet. open() never probes; it reports kOpenFailed. The supervisor
//     retries open() while a host starts and, only once the retry window ends
//     still failing with E_INVALIDARG, calls existsOnAnotherAdapter() once to
//     choose between kAdapterMismatch and kOpenFailed. Never per retry or tick:
//     it creates a D3D11 device on every other adapter.
#include "modules/GpuVideoFrame.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

namespace corevideo::modules {

class ImportedBgraTexture final : public GpuVideoFrame {  // backend D3D11Bgra
 public:
  static constexpr UINT64 kKey = 0;
  static constexpr const char* kAdapterMismatch = "browser texture adapter mismatch";
  static constexpr const char* kOpenFailed = "browser texture open failed";

  // Opens the named texture on `device`. Cheap and never probes other
  // adapters. On failure returns null and sets `error` to kAdapterMismatch
  // (LUID mismatch) or to "browser texture open failed: <step> 0x<hr>".
  static std::shared_ptr<ImportedBgraTexture> open(ID3D11Device1* device, const std::wstring& name,
                                                   LUID expectedAdapter, std::string& error);

  // Diagnosis, slow (a D3D11 device per other adapter): true when `name` opens
  // on an adapter other than `ownAdapter`. Call once after the open retry
  // window ends with E_INVALIDARG; true means kAdapterMismatch.
  static bool existsOnAnotherAdapter(const std::wstring& name, LUID ownAdapter);
  // How many diagnoses ran in this process (tests assert open() never probes).
  static uint64_t diagnosisCount() { return diagnoses_.load(std::memory_order_relaxed); }

  ~ImportedBgraTexture() override;
  ImportedBgraTexture(const ImportedBgraTexture&) = delete;
  ImportedBgraTexture& operator=(const ImportedBgraTexture&) = delete;

  // Acquire with 0 ms timeout; false = producer holds it (caller treats as Held).
  // Never waits. Idempotent while held. Render thread only.
  bool acquire();
  // Render thread only. Call before the frame's last reference can drop.
  void release();
  ID3D11ShaderResourceView* srv() const { return srv_.Get(); }
  ID3D11Texture2D* texture() const { return texture_.Get(); }
  // The last AcquireSync result: S_OK, WAIT_TIMEOUT, WAIT_ABANDONED (the host
  // died or dropped the texture holding the key: reopen the ring) or a failure
  // HRESULT, for health and logs.
  HRESULT lastAcquireResult() const { return lastAcquire_; }

 private:
  ImportedBgraTexture() = default;
  inline static std::atomic<uint64_t> diagnoses_{0};
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture_;
  Microsoft::WRL::ComPtr<IDXGIKeyedMutex> mutex_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv_;
  HRESULT lastAcquire_ = S_OK;
  bool held_ = false;
};

}  // namespace corevideo::modules
