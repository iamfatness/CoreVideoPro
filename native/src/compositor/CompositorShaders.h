#pragma once

// GPU compositor HLSL shader sources + the pure shader/format helpers, extracted
// VERBATIM from the anonymous namespace of D3D11CompositorAdapter.cpp (move-only
// refactor, no behavior change). This is the self-contained shader-string cluster
// named by the prior compositor split (PR #321): the vertex + pixel shader source
// strings, the constant-buffer struct layout, the per-frame YUV->RGB parameter
// descriptor + its pure helpers, and the D3DCompile wrapper. A single character
// change to any shader string breaks rendering, so they are moved byte-for-byte.
//
// Nothing here reads compositor member state (device_/context_/etc.) — those are
// the resource-lifetime cluster, a later split. Everything is a pure string,
// POD struct, or free helper, so the header carries `inline` definitions (one
// definition across TUs; the constants are `inline constexpr`).

// Only meaningful in the real D3D11 dev build; the stub build compiles this to
// nothing (same gate as D3D11CompositorAdapter.cpp / CompositorOverlayRaster.h).
#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_D3D11

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <d3dcompiler.h>

#include <cstring>
#include <string>

#include "compositor/ComPtrLite.h"
// LayerShaderConstants / YuvShaderParams / yuvShaderParamsForFrame /
// applyYuvParams moved (verbatim) to the portable CompositorShaderParams.h so
// the Metal adapter shares them; the HLSL cbuffers below still mirror that
// exact 80-byte layout.
#include "compositor/CompositorShaderParams.h"
#include "compositor/AdvancedGradeShaders.h"
#include "modules/Bt709Limited.h"
#include "modules/Interfaces.h"

namespace corevideo::modules {

inline constexpr char kCompositorVertexShader[] = R"(
struct VSOut {
  float4 pos : SV_Position;
  float2 uv : TEXCOORD0;
};

VSOut main(uint vid : SV_VertexID) {
  float2 uv = float2((vid << 1) & 2, vid & 2);
  VSOut output;
  output.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
  output.uv = uv;
  return output;
}
)";

inline constexpr char kCompositorPixelShader[] = R"(
cbuffer LayerConstants : register(b0) {
  float4 color;
  float exposure;
  float contrast;
  float saturation;
  float temperature;
  float2 uvScale;
  float2 uvOffset;
  float4 yuvTransform;
  float4 yuvCoeffs;
  float4 chromaKeyColor;
  float4 chromaKeyParams;
  float4 tileRect;
  float4 tileShape;
  float4 tileBorder;
  float4 tileGlow;
  float4 tileFalloff;
};
float4 decorateTile(float4 sampleColor, float2 pixel) {
#ifdef COREVIDEO_DISABLE_TILES_EFFECT
  return sampleColor;
#else
  if (tileShape.x < 0.5) return sampleColor;
  float2 q = abs(pixel - tileRect.xy) - (tileRect.zw - tileShape.y);
  float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - tileShape.y;
  float aa = max(fwidth(d), 0.0001);
  if (tileShape.w > 0.5) {
    float t = saturate(d / max(tileFalloff.x, 0.0001));
    float ramp = 1.0 - t;
    return float4(tileGlow.rgb, saturate(ramp * ramp * (1.0 + tileFalloff.y * t)) * tileGlow.a * sampleColor.a);
  }
  float alpha = tileShape.y > 0.0 ? 1.0 - smoothstep(-aa, aa, d) : 1.0;
  float3 rgb = sampleColor.rgb;
  if (tileShape.z > 0.0) {
    float inner = 1.0 - smoothstep(-aa, aa, d + tileShape.z);
    rgb = lerp(tileBorder.rgb, rgb, inner);
  }
  return float4(rgb, sampleColor.a * alpha);
#endif
}


float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  float3 rgb = color.rgb;
  float3 ungraded = rgb;
  rgb = (rgb - 0.5) * (1.0 + contrast) + 0.5 + exposure;
  float luma = dot(rgb, float3(0.299, 0.587, 0.114));
  rgb = lerp(float3(luma, luma, luma), rgb, 1.0 + saturation);
  rgb.r += temperature * 0.05;
  rgb.b -= temperature * 0.05;
  return decorateTile(float4(advancedGrade(saturate(rgb),ungraded), color.a), pos.xy);
}
)";

// Textured variant: samples a participant's decoded BGRA frame and applies the
// same color grade, falling back implicitly to the solid-color shader when a
// layer has no frame (the renderer binds the appropriate shader per layer).
inline constexpr char kCompositorTexturedPixelShader[] = R"(
cbuffer LayerConstants : register(b0) {
  float4 color;
  float exposure;
  float contrast;
  float saturation;
  float temperature;
  float2 uvScale;
  float2 uvOffset;
  // Declared even though this shader ignores them: the key fields sit AFTER
  // them in the shared layout, so the offsets only line up with the full struct.
  float4 yuvTransform;
  float4 yuvCoeffs;
  float4 chromaKeyColor;
  float4 chromaKeyParams;
  float4 tileRect;
  float4 tileShape;
  float4 tileBorder;
  float4 tileGlow;
  float4 tileFalloff;
};
float4 decorateTile(float4 sampleColor, float2 pixel) {
#ifdef COREVIDEO_DISABLE_TILES_EFFECT
  return sampleColor;
#else
  if (tileShape.x < 0.5) return sampleColor;
  float2 q = abs(pixel - tileRect.xy) - (tileRect.zw - tileShape.y);
  float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - tileShape.y;
  float aa = max(fwidth(d), 0.0001);
  if (tileShape.w > 0.5) {
    float t = saturate(d / max(tileFalloff.x, 0.0001));
    float ramp = 1.0 - t;
    return float4(tileGlow.rgb, saturate(ramp * ramp * (1.0 + tileFalloff.y * t)) * tileGlow.a * sampleColor.a);
  }
  float alpha = tileShape.y > 0.0 ? 1.0 - smoothstep(-aa, aa, d) : 1.0;
  float3 rgb = sampleColor.rgb;
  if (tileShape.z > 0.0) {
    float inner = 1.0 - smoothstep(-aa, aa, d + tileShape.z);
    rgb = lerp(tileBorder.rgb, rgb, inner);
  }
  return float4(rgb, sampleColor.a * alpha);
#endif
}


// CHROMA KEY — the HLSL twin of the MSL implementation in
// MetalCompositorShaders.h. Keep the two in step: they share one cbuffer
// layout (LayerShaderConstants) and must produce the same matte, or a show cut
// between platforms would change on air.
//
// Distance is measured in the CHROMA plane (Cb/Cr), not RGB, so an unevenly lit
// screen keys consistently instead of surviving in shadow and vanishing in
// highlight.
float2 rgbToChroma(float3 rgb) {
  float y = dot(rgb, float3(0.299, 0.587, 0.114));
  return float2(rgb.b - y, rgb.r - y);
}

float chromaKeyAlpha(float3 rgb) {
  if (chromaKeyColor.w < 0.5) {
    return 1.0;
  }
  float2 pixel = rgbToChroma(rgb);
  float2 key = rgbToChroma(chromaKeyColor.rgb);
  float distance = length(pixel - key);
  float similarity = max(chromaKeyParams.x, 0.0001);
  float smoothness = max(chromaKeyParams.y, 0.0001);
  return smoothstep(similarity, similarity + smoothness, distance);
}

float3 suppressSpill(float3 rgb) {
  float amount = chromaKeyParams.z;
  if (chromaKeyColor.w < 0.5 || amount <= 0.0) {
    return rgb;
  }
  float3 key = saturate(chromaKeyColor.rgb);
  float keyness = dot(rgb, key) / max(dot(key, key), 0.0001);
  float neutral = (rgb.r + rgb.g + rgb.b) / 3.0;
  return lerp(rgb, float3(neutral, neutral, neutral), saturate(keyness * amount));
}

Texture2D layerTexture : register(t0);
SamplerState layerSampler : register(s0);

float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  // Framing: map the on-screen [0,1] uv into the sampled source region. fit
  // (letterbox) shrinks the on-screen content rect (handled by the viewport),
  // fill (cover) and zoom/pan narrow the sampled region via uvScale/uvOffset.
  float2 sourceUv = uvOffset + uv * uvScale;
  float4 sampled = layerTexture.Sample(layerSampler, sourceUv);
  float keyAlpha = chromaKeyAlpha(sampled.rgb);
  float3 keyed = suppressSpill(sampled.rgb);
  float3 rgb = keyed;
  float3 ungraded = rgb;
  rgb = (rgb - 0.5) * (1.0 + contrast) + 0.5 + exposure;
  float luma = dot(rgb, float3(0.299, 0.587, 0.114));
  rgb = lerp(float3(luma, luma, luma), rgb, 1.0 + saturation);
  rgb.r += temperature * 0.05;
  rgb.b -= temperature * 0.05;
  return decorateTile(float4(advancedGrade(saturate(rgb),ungraded), sampled.a * color.a * keyAlpha), pos.xy);
}
)";

// Overlay variant: samples the DirectWrite/D2D overlay raster texture, whose
// content is PREMULTIPLIED alpha (D2D's native output). Fading premultiplied
// content means scaling ALL FOUR channels by the layer alpha; it must be drawn
// with the premultiplied blend state (SrcBlend = ONE), not the straight-alpha
// one, or the glyph edges fringe. No color grade: brand styling is baked into
// the raster.
inline constexpr char kCompositorOverlayPixelShader[] = R"(
cbuffer LayerConstants : register(b0) {
  float4 color;
  float exposure;
  float contrast;
  float saturation;
  float temperature;
  float2 uvScale;
  float2 uvOffset;
  float4 layerReserved[9]; // yuvTransform .. tileFalloff: unused here
  float4 revealEdge;       // P5 feather: xy normal, z normal.lead, w 1/width (px)
};

Texture2D layerTexture : register(t0);
SamplerState layerSampler : register(s0);

float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  float4 sampled = layerTexture.Sample(layerSampler, uvOffset + uv * uvScale);
  float edge = revealEdge.w > 0.0 ? saturate((revealEdge.z - dot(revealEdge.xy, pos.xy)) * revealEdge.w) : 1.0;
  return sampled * (color.a * edge);
}
)";

// I420 (YUV 4:2:0 planar) variant: samples a participant's Y/U/V planes from
// three single-channel (R8_UNORM) textures, converts to RGB in-shader, then
// applies the same color grade as the textured BGRA path. This moves the Zoom
// I420->BGRA color conversion off the CPU and onto the GPU (the way OBS /
// CasparCG do it). The chroma planes are half resolution; sampling them with the
// same [0,1] UV (and a linear sampler) up-samples them for free.
inline constexpr char kCompositorYuvPixelShader[] = R"(
cbuffer LayerConstants : register(b0) {
  float4 color;
  float exposure;
  float contrast;
  float saturation;
  float temperature;
  float2 uvScale;
  float2 uvOffset;
  float4 yuvTransform; // x = yScale, y = yOffset, z = chromaScale, w = unused
  float4 yuvCoeffs;    // x = rV, y = gU, z = gV, w = bU
  float4 chromaKeyColor;  // xyz = key colour, w = 1 when enabled
  float4 chromaKeyParams; // x = similarity, y = smoothness, z = spill
  float4 tileRect;
  float4 tileShape;
  float4 tileBorder;
  float4 tileGlow;
  float4 tileFalloff;
};
float4 decorateTile(float4 sampleColor, float2 pixel) {
#ifdef COREVIDEO_DISABLE_TILES_EFFECT
  return sampleColor;
#else
  if (tileShape.x < 0.5) return sampleColor;
  float2 q = abs(pixel - tileRect.xy) - (tileRect.zw - tileShape.y);
  float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - tileShape.y;
  float aa = max(fwidth(d), 0.0001);
  if (tileShape.w > 0.5) {
    float t = saturate(d / max(tileFalloff.x, 0.0001));
    float ramp = 1.0 - t;
    return float4(tileGlow.rgb, saturate(ramp * ramp * (1.0 + tileFalloff.y * t)) * tileGlow.a * sampleColor.a);
  }
  float alpha = tileShape.y > 0.0 ? 1.0 - smoothstep(-aa, aa, d) : 1.0;
  float3 rgb = sampleColor.rgb;
  if (tileShape.z > 0.0) {
    float inner = 1.0 - smoothstep(-aa, aa, d + tileShape.z);
    rgb = lerp(tileBorder.rgb, rgb, inner);
  }
  return float4(rgb, sampleColor.a * alpha);
#endif
}


// CHROMA KEY — the HLSL twin of the MSL implementation in
// MetalCompositorShaders.h. Keep the two in step: they share one cbuffer
// layout (LayerShaderConstants) and must produce the same matte, or a show cut
// between platforms would change on air.
//
// Distance is measured in the CHROMA plane (Cb/Cr), not RGB, so an unevenly lit
// screen keys consistently instead of surviving in shadow and vanishing in
// highlight.
float2 rgbToChroma(float3 rgb) {
  float y = dot(rgb, float3(0.299, 0.587, 0.114));
  return float2(rgb.b - y, rgb.r - y);
}

float chromaKeyAlpha(float3 rgb) {
  if (chromaKeyColor.w < 0.5) {
    return 1.0;
  }
  float2 pixel = rgbToChroma(rgb);
  float2 key = rgbToChroma(chromaKeyColor.rgb);
  float distance = length(pixel - key);
  float similarity = max(chromaKeyParams.x, 0.0001);
  float smoothness = max(chromaKeyParams.y, 0.0001);
  return smoothstep(similarity, similarity + smoothness, distance);
}

float3 suppressSpill(float3 rgb) {
  float amount = chromaKeyParams.z;
  if (chromaKeyColor.w < 0.5 || amount <= 0.0) {
    return rgb;
  }
  float3 key = saturate(chromaKeyColor.rgb);
  float keyness = dot(rgb, key) / max(dot(key, key), 0.0001);
  float neutral = (rgb.r + rgb.g + rgb.b) / 3.0;
  return lerp(rgb, float3(neutral, neutral, neutral), saturate(keyness * amount));
}

Texture2D yTexture : register(t0);
Texture2D uTexture : register(t1);
Texture2D vTexture : register(t2);
SamplerState layerSampler : register(s0);

float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  float2 sourceUv = uvOffset + uv * uvScale;
  float Y = (yTexture.Sample(layerSampler, sourceUv).r - yuvTransform.y) * yuvTransform.x;
  float U = (uTexture.Sample(layerSampler, sourceUv).r - 0.5) * yuvTransform.z;
  float V = (vTexture.Sample(layerSampler, sourceUv).r - 0.5) * yuvTransform.z;
  // Parametrized YCbCr->RGB. The default constants (yuvTransform = 1,0,1;
  // BT.709 coefficients 403/256, 48/256, 120/256, 475/256) reproduce the prior
  // hard-coded full-range BT.709 math bit-for-bit for Zoom frames. Limited
  // range (native UVC cameras) sets yScale/yOffset/chromaScale to expand
  // studio swing, and BT.601 frames swap the coefficient set.
  float3 rgb;
  rgb.r = Y + yuvCoeffs.x * V;
  rgb.g = Y - yuvCoeffs.y * U - yuvCoeffs.z * V;
  rgb.b = Y + yuvCoeffs.w * U;
  rgb = saturate(rgb);
  float keyAlpha = chromaKeyAlpha(rgb);
  rgb = suppressSpill(rgb);
  float3 ungraded = rgb;
  rgb = (rgb - 0.5) * (1.0 + contrast) + 0.5 + exposure;
  float luma = dot(rgb, float3(0.299, 0.587, 0.114));
  rgb = lerp(float3(luma, luma, luma), rgb, 1.0 + saturation);
  rgb.r += temperature * 0.05;
  rgb.b -= temperature * 0.05;
  return decorateTile(float4(advancedGrade(saturate(rgb),ungraded), color.a * keyAlpha), pos.xy);
}
)";

// Program GPU BGRA->NV12 convert (the Program buffer's NV12 and the vcam tap on
// device2, see vcamTapLoop). This NV12 feeds the 1080p Program recording, NDI
// (UYVY is a byte shuffle of it) and the virtual camera. Two fullscreen-triangle
// passes turn the 1080p BGRA texture into NV12 planes ON the GPU, so the CPU
// reads back ~3MB of finished NV12 (R8 luma + half-res R8G8 chroma stagings)
// instead of ~8MB of BGRA.
//
// BT.709 LIMITED RANGE (#1452, owner ruling 2026-12-14). Before #1452 this was
// BT.601 studio swing while the recording said BT.709 full range, so every
// saturated colour decoded wrong. The weights are Bt709Limited.h's, on [0,1]
// UNORM values (byte offsets /255); the UNORM render-target store rounds to
// nearest, the same rounding the C++ fixed point does (convertBgraToNv12).
inline constexpr char kVcamNv12YPixelShader[] = COREVIDEO_BT709_LIMITED_HLSL R"(
Texture2D srcTex : register(t0);
SamplerState srcSampler : register(s0);

float main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  float3 rgb = srcTex.Sample(srcSampler, uv).rgb;
  return dot(rgb, kBt709Y) + 16.0 / 255.0;
}
)";

// Chroma pass at half resolution (960x540 for the fixed 1080p vcam). Each
// target pixel's interpolated uv lands exactly on the source 2x2 block CENTER
// ((2i+1)/W, (2j+1)/H), so a single linear-filtered sample IS the 2x2 box
// average convertBgraToNv12 computes before its Cb/Cr dot products. R8G8 output
// = interleaved Cb (.x) then Cr (.y), NV12's UV-plane byte order.
inline constexpr char kVcamNv12UvPixelShader[] = COREVIDEO_BT709_LIMITED_HLSL R"(
Texture2D srcTex : register(t0);
SamplerState srcSampler : register(s0);

float2 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  float3 rgb = srcTex.Sample(srcSampler, uv).rgb;
  float u = dot(rgb, kBt709Cb) + 128.0 / 255.0;
  float v = dot(rgb, kBt709Cr) + 128.0 / 255.0;
  return float2(u, v);
}
)";

// Review of #1615 (#1612): the Program buffer's SIZED tap (a recording at its own
// render size) can downscale by a non-integer ratio, e.g. 3840 -> 1280 (3:1). One
// linear sample per target pixel covers 2x2 source texels and aliases at 3:1. These
// variants box-filter the target pixel's whole footprint: nx x ny linear samples
// (each covering up to 2x2 texels) spread over it, nx = ceil(texels / 2), at most
// 4 x 4. At 2:1 or less (and upscaling) nx = ny = 1: exactly the single centred
// sample of the shaders above. The footprint comes from the uv derivatives of the
// fullscreen pass, so no constant buffer is needed.
// (boxSample is repeated in both shaders: a multi-line raw string cannot live in a macro.)

inline constexpr char kNv12BoxYPixelShader[] = COREVIDEO_BT709_LIMITED_HLSL R"(
float3 boxSample(Texture2D tex, SamplerState smp, float2 uv) {
  float w, h;
  tex.GetDimensions(w, h);
  float2 footprint = float2(abs(ddx(uv.x)), abs(ddy(uv.y)));
  float2 texels = footprint * float2(w, h);
  int nx = clamp((int)ceil(texels.x * 0.5 - 0.001), 1, 4);
  int ny = clamp((int)ceil(texels.y * 0.5 - 0.001), 1, 4);
  float3 sum = float3(0, 0, 0);
  [loop] for (int j = 0; j < ny; ++j) {
    [loop] for (int i = 0; i < nx; ++i) {
      float2 offset = (float2(i + 0.5, j + 0.5) / float2(nx, ny) - 0.5) * footprint;
      sum += tex.SampleLevel(smp, uv + offset, 0).rgb;
    }
  }
  return sum / (nx * ny);
}

Texture2D srcTex : register(t0);
SamplerState srcSampler : register(s0);

float main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  float3 rgb = boxSample(srcTex, srcSampler, uv);
  return dot(rgb, kBt709Y) + 16.0 / 255.0;
}
)";

inline constexpr char kNv12BoxUvPixelShader[] = COREVIDEO_BT709_LIMITED_HLSL R"(
float3 boxSample(Texture2D tex, SamplerState smp, float2 uv) {
  float w, h;
  tex.GetDimensions(w, h);
  float2 footprint = float2(abs(ddx(uv.x)), abs(ddy(uv.y)));
  float2 texels = footprint * float2(w, h);
  int nx = clamp((int)ceil(texels.x * 0.5 - 0.001), 1, 4);
  int ny = clamp((int)ceil(texels.y * 0.5 - 0.001), 1, 4);
  float3 sum = float3(0, 0, 0);
  [loop] for (int j = 0; j < ny; ++j) {
    [loop] for (int i = 0; i < nx; ++i) {
      float2 offset = (float2(i + 0.5, j + 0.5) / float2(nx, ny) - 0.5) * footprint;
      sum += tex.SampleLevel(smp, uv + offset, 0).rgb;
    }
  }
  return sum / (nx * ny);
}

Texture2D srcTex : register(t0);
SamplerState srcSampler : register(s0);

float2 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  float3 rgb = boxSample(srcTex, srcSampler, uv);
  float u = dot(rgb, kBt709Cb) + 128.0 / 255.0;
  float v = dot(rgb, kBt709Cr) + 128.0 / 255.0;
  return float2(u, v);
}
)";

inline ComPtrLite<ID3DBlob> compileShader(const char* source, const char* entry, const char* profile, std::string& error, HRESULT* resultOut = nullptr) {
  ComPtrLite<ID3DBlob> blob;
  ComPtrLite<ID3DBlob> errors;
  const HRESULT result = D3DCompile(
      source,
      std::strlen(source),
      "CoreVideoD3D11Compositor",
      nullptr,
      nullptr,
      entry,
      profile,
      D3DCOMPILE_ENABLE_STRICTNESS,
      0,
      blob.putBlob(),
      errors.putBlob());
  if (resultOut) *resultOut = result;
  if (FAILED(result)) {
    if (errors) {
      error.assign(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
    } else {
      error = "D3DCompile failed without diagnostics.";
    }
    return {};
  }
  return blob;
}

// Retry without the optional effect on a Tiles shader failure. Callers disable
// all decorations together and skip halo quads when this fallback is selected.
inline ComPtrLite<ID3DBlob> compileTilesShader(const char* source, bool& available, std::string& error) {
  const std::string graded = std::string(kAdvancedGradeHlsl) + source;
  auto blob = available ? compileShader(graded.c_str(), "main", "ps_5_0", error) : ComPtrLite<ID3DBlob>{};
  if (blob) return blob;
  available = false;
  const std::string clean = std::string("#define COREVIDEO_DISABLE_TILES_EFFECT 1\n") + graded;
  return compileShader(clean.c_str(), "main", "ps_5_0", error);
}

}  // namespace corevideo::modules

#endif  // !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_D3D11
