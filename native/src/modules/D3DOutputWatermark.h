#pragma once

// The D3D11 trial output-watermark stage (platform phase 2, Task 7;
// docs/reference/output-watermark.md, contract P2 in docs/reference/cvp-licence.md).
//
// The mark is drawn on a COPY of Program, never on Program itself: apply()
// copies the finished Program target into this stage's own texture of the
// same format and size and draws the approved image there with one quad. The
// compositor hands that copy to every output tap (virtual camera, encoder
// texture, Program-buffer NV12) while the display texture, the multiview, the
// Studio pixel signature and every operator monitor keep reading the clean
// Program target. drawOnto() draws the same quad onto another target (the NDI
// graphics key, premultiplied; its tap publishes straight alpha).
//
// Licensed (no image): the compositor never calls this class, so a licensed
// frame takes no extra copy, allocation or draw (the counters below stay 0).
//
// Render-thread only, like the compositor immediate context it draws with.
// A failure returns nullptr / false; the compositor then fails open (clean
// outputs, warning output-watermark-unavailable, state Unavailable).

// Only meaningful in the real D3D11 dev build (same gate as CompositorShaders.h).
#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_D3D11

#include "compositor/ComPtrLite.h"
#include "compositor/CompositorShaders.h"
#include "compositor/OutputWatermark.h"

#include <d3d11.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <string>

namespace corevideo::modules {

// Test seams (tests only; inert in a shipped build: nothing else writes them).
struct OutputWatermarkCountersForTest {
  std::atomic<std::uint64_t> watermarkCopies{0};      // apply(): Program copied into the stage
  std::atomic<std::uint64_t> stageAllocations{0};     // stage target textures created
  std::atomic<std::uint64_t> slotOutputTextures{0};   // Program-buffer slot output textures created
  std::atomic<std::uint64_t> cpuPreviewMarks{0};      // output-fallback thumbnails marked on the CPU
  std::atomic<std::uint64_t> stateTransitionsLogged{0};  // [output-watermark] state=... lines written
};
inline OutputWatermarkCountersForTest& outputWatermarkCountersForTest() {
  static OutputWatermarkCountersForTest counters;
  return counters;
}
inline void resetOutputWatermarkCountersForTest() {
  auto& counters = outputWatermarkCountersForTest();
  counters.watermarkCopies.store(0);
  counters.stageAllocations.store(0);
  counters.slotOutputTextures.store(0);
  counters.cpuPreviewMarks.store(0);
  counters.stateTransitionsLogged.store(0);
}
// Fault seam, a bit set: Apply makes apply() and drawOnto() fail (nullptr /
// false); Prepare makes prepare() fail; SlotOutput makes a Program-buffer slot's
// output texture allocation fail (D3DProgramBuffer::ensureSlotOutput).
enum OutputWatermarkFaultForTest : int { kWatermarkFaultApply = 1, kWatermarkFaultPrepare = 2, kWatermarkFaultSlotOutput = 4 };
inline std::atomic<int>& outputWatermarkFaultForTest() {
  static std::atomic<int> fault{0};
  return fault;
}
inline bool outputWatermarkFaultArmed(int fault) {
  return (outputWatermarkFaultForTest().load(std::memory_order_relaxed) & fault) != 0;
}

class D3DOutputWatermark {
 public:
  D3DOutputWatermark() = default;
  D3DOutputWatermark(const D3DOutputWatermark&) = delete;
  D3DOutputWatermark& operator=(const D3DOutputWatermark&) = delete;
  ~D3DOutputWatermark() { release(); }

  // Uploads the image (premultiplied BGRA, one mip) and builds the pipeline:
  // the compositor's full-viewport vertex shader, a bilinear pixel shader
  // (kPixelShader, see below) and the premultiplied "over" blend (ONE,
  // INV_SRC_ALPHA on colour and alpha), so the GPU result is the CPU reference
  // compositor::blendBgraPremultiplied. Creation calls only; no context use.
  bool prepare(ID3D11Device* device, const compositor::WatermarkImage& image, std::string& error) {
    release();
    if (!device) { error = "no device"; return false; }
    if (outputWatermarkFaultArmed(kWatermarkFaultPrepare)) { error = "prepare fault (test)"; return false; }
    if (image.width <= 0 || image.height <= 0 ||
        image.bgraPremultiplied.size() < static_cast<size_t>(image.width) * image.height * 4) {
      error = "empty watermark image";
      return false;
    }
    HRESULT hr = S_OK;
    const auto vs = compileShader(kCompositorVertexShader, "main", "vs_5_0", error, &hr);
    if (!vs) return fail("compile vertex shader", hr, error);
    const auto ps = compileShader(kPixelShader, "main", "ps_5_0", error, &hr);
    if (!ps) return fail("compile pixel shader", hr, error);
    hr = device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, vertexShader_.put());
    if (FAILED(hr)) return fail("vertex shader", hr, error);
    hr = device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, pixelShader_.put());
    if (FAILED(hr)) return fail("pixel shader", hr, error);

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(image.width);
    desc.Height = static_cast<UINT>(image.height);
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA initial{image.bgraPremultiplied.data(), static_cast<UINT>(image.width * 4), 0};
    hr = device->CreateTexture2D(&desc, &initial, imageTexture_.put());
    if (FAILED(hr)) return fail("image texture", hr, error);
    hr = device->CreateShaderResourceView(imageTexture_.get(), nullptr, imageView_.put());
    if (FAILED(hr)) return fail("image view", hr, error);

    D3D11_BLEND_DESC blend{};
    auto& target = blend.RenderTarget[0];
    target.BlendEnable = TRUE;
    target.SrcBlend = D3D11_BLEND_ONE;
    target.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    target.BlendOp = D3D11_BLEND_OP_ADD;
    target.SrcBlendAlpha = D3D11_BLEND_ONE;
    target.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    hr = device->CreateBlendState(&blend, blendState_.put());
    if (FAILED(hr)) return fail("blend state", hr, error);

    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    hr = device->CreateRasterizerState(&raster, rasterizerState_.put());
    if (FAILED(hr)) return fail("rasterizer state", hr, error);

    device_ = device;
    device_->AddRef();
    imageWidth_ = image.width;
    imageHeight_ = image.height;
    return true;
  }

  [[nodiscard]] bool prepared() const { return device_ != nullptr; }

  // Copies `program` (width x height, B8G8R8A8) into this stage's own target,
  // draws the mark there, and returns that target. nullptr on any failure; the
  // caller then hands the clean `program` to the outputs. The returned
  // texture stays valid until the next apply() at another size or release().
  ID3D11Texture2D* apply(ID3D11DeviceContext* context, ID3D11Texture2D* program, int width, int height) {
    if (!prepared() || !context || !program || width <= 0 || height <= 0) return nullptr;
    if (outputWatermarkFaultArmed(kWatermarkFaultApply)) return nullptr;
    if (!ensureTarget(width, height)) return nullptr;
    context->CopyResource(target_.get(), program);
    outputWatermarkCountersForTest().watermarkCopies.fetch_add(1, std::memory_order_relaxed);
    if (!drawOnto(context, targetView_.get(), width, height)) return nullptr;
    return target_.get();
  }

  // Draws the mark with the premultiplied "over" blend onto `target`, a
  // width x height render target, at watermarkPlacement(width, height). Leaves
  // no shader resource bound. False (nothing drawn) on failure. An output too
  // small for a mark draws nothing and succeeds.
  bool drawOnto(ID3D11DeviceContext* context, ID3D11RenderTargetView* target, int width, int height) {
    if (!prepared() || !context || !target) return false;
    if (outputWatermarkFaultArmed(kWatermarkFaultApply)) return false;
    const auto rect = compositor::watermarkPlacement(width, height, imageWidth_, imageHeight_);
    if (rect.empty()) return true;
    context->OMSetRenderTargets(1, &target, nullptr);
    const D3D11_VIEWPORT viewport{static_cast<float>(rect.x), static_cast<float>(rect.y),
                                  static_cast<float>(rect.width), static_cast<float>(rect.height), 0.f, 1.f};
    context->RSSetViewports(1, &viewport);
    context->RSSetState(rasterizerState_.get());
    context->OMSetBlendState(blendState_.get(), nullptr, 0xffffffffu);
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vertexShader_.get(), nullptr, 0);
    context->PSSetShader(pixelShader_.get(), nullptr, 0);
    ID3D11ShaderResourceView* views[] = {imageView_.get()};
    context->PSSetShaderResources(0, 1, views);
    context->Draw(3, 0);
    ID3D11ShaderResourceView* none[] = {nullptr};
    context->PSSetShaderResources(0, 1, none);
    return true;
  }

  void release() {
    target_ = {};
    targetView_ = {};
    targetWidth_ = targetHeight_ = 0;
    imageTexture_ = {};
    imageView_ = {};
    vertexShader_ = {};
    pixelShader_ = {};
    blendState_ = {};
    rasterizerState_ = {};
    imageWidth_ = imageHeight_ = 0;
    if (device_) device_->Release();
    device_ = nullptr;
  }

 private:
  // The bilinear scale of the image into the rect, texel centres aligned and
  // clamped at the edge: exactly compositor::blendBgraPremultiplied's sample.
  // Four Loads with full-precision weights rather than the sampler's linear
  // filter, whose 8-bit sub-texel fraction (the D3D11 minimum; WARP's too)
  // put the result 2 code values from the CPU reference. Premultiplied texels
  // interpolate correctly; the blend state does "over".
  static constexpr char kPixelShader[] = R"(
Texture2D markTex : register(t0);

float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  uint width, height;
  markTex.GetDimensions(width, height);
  const float2 size = float2(width, height);
  const float2 s = clamp(uv * size - 0.5, float2(0.0, 0.0), size - 1.0);
  const int2 p0 = int2(floor(s));
  const int2 p1 = min(p0 + 1, int2(width, height) - 1);
  const float2 f = s - float2(p0);
  const float4 top = lerp(markTex.Load(int3(p0.x, p0.y, 0)), markTex.Load(int3(p1.x, p0.y, 0)), f.x);
  const float4 bottom = lerp(markTex.Load(int3(p0.x, p1.y, 0)), markTex.Load(int3(p1.x, p1.y, 0)), f.x);
  return lerp(top, bottom, f.y);
}
)";

  bool fail(const char* step, HRESULT hr, std::string& error) {
    char code[16];
    std::snprintf(code, sizeof(code), "0x%08lx", static_cast<unsigned long>(hr));
    error = std::string(step) + " failed hr=" + code + (error.empty() ? "" : ": " + error);
    release();
    return false;
  }

  // The stage's copy of Program. Allocated on the first trial frame (and on a
  // Program size change), never on a licensed frame.
  bool ensureTarget(int width, int height) {
    if (target_ && targetWidth_ == width && targetHeight_ == height) return true;
    target_ = {};
    targetView_ = {};
    targetWidth_ = targetHeight_ = 0;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(width);
    desc.Height = static_cast<UINT>(height);
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, target_.put())) ||
        FAILED(device_->CreateRenderTargetView(target_.get(), nullptr, targetView_.put()))) {
      target_ = {};
      targetView_ = {};
      return false;
    }
    outputWatermarkCountersForTest().stageAllocations.fetch_add(1, std::memory_order_relaxed);
    targetWidth_ = width;
    targetHeight_ = height;
    return true;
  }

  ID3D11Device* device_ = nullptr;
  ComPtrLite<ID3D11Texture2D> imageTexture_;
  ComPtrLite<ID3D11ShaderResourceView> imageView_;
  ComPtrLite<ID3D11VertexShader> vertexShader_;
  ComPtrLite<ID3D11PixelShader> pixelShader_;
  ComPtrLite<ID3D11BlendState> blendState_;
  ComPtrLite<ID3D11RasterizerState> rasterizerState_;
  ComPtrLite<ID3D11Texture2D> target_;
  ComPtrLite<ID3D11RenderTargetView> targetView_;
  int targetWidth_ = 0, targetHeight_ = 0;
  int imageWidth_ = 0, imageHeight_ = 0;
};

}  // namespace corevideo::modules

#endif  // !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_D3D11
