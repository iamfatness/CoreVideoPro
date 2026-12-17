#pragma once

// Metal Shading Language twins of the D3D11 compositor shaders
// (CompositorShaders.h). Ported 1:1 — the color-grade expression order, the
// Rec.601 luma weights, and the parameterized YCbCr->RGB math are kept
// byte-identical in expression so GPU output matches the D3D11 adapter and
// the CPU preview's expectations. LayerConstants mirrors the 80-byte
// LayerShaderConstants wire layout (CompositorShaderParams.h): float4 (0),
// four floats (16..32), two float2 (32..48), two float4 (48..80) — MSL and
// HLSL agree on every offset, no padding.
//
// Compiled at runtime via newLibraryWithSource: (the Metal equivalent of the
// D3DCompile-at-startup approach) — fail-loud at pipeline init, no offline
// metallib step. Gated like the adapter; the stub build compiles this to
// nothing.

#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_METAL

namespace corevideo::modules {

inline constexpr char kMetalCompositorShaderSource[] = R"MSL(
#include <metal_stdlib>
using namespace metal;

struct LayerConstants {
  float4 color;
  float exposure;
  float contrast;
  float saturation;
  float temperature;
  float2 uvScale;
  float2 uvOffset;
  float4 yuvTransform; // x = yScale, y = yOffset, z = chromaScale, w = unused
  float4 yuvCoeffs;    // x = rV, y = gU, z = gV, w = bU
  float4 chromaKeyColor;  // xyz = key colour, w = 1 when keying is enabled
  float4 chromaKeyParams; // x = similarity, y = smoothness, z = spill
  float4 tileRect;
  float4 tileShape;
  float4 tileBorder;
  float4 tileGlow;
  float4 tileFalloff;
  float4 revealEdge; // overlay only (P5 feather): xy normal, z normal.lead, w 1/width (px)
};
float4 decorateTile(float4 sampleColor, float2 pixel, constant LayerConstants& c) {
#ifdef COREVIDEO_DISABLE_TILES_EFFECT
  return sampleColor;
#else
  if (c.tileShape.x < 0.5) return sampleColor;
  float2 q = abs(pixel - c.tileRect.xy) - (c.tileRect.zw - c.tileShape.y);
  float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - c.tileShape.y;
  float aa = max(fwidth(d), 0.0001);
  if (c.tileShape.w > 0.5) {
    float t = saturate(d / max(c.tileFalloff.x, 0.0001));
    float ramp = 1.0 - t;
    return float4(c.tileGlow.rgb, saturate(ramp * ramp * (1.0 + c.tileFalloff.y * t)) * c.tileGlow.a * sampleColor.a);
  }
  float alpha = c.tileShape.y > 0.0 ? 1.0 - smoothstep(-aa, aa, d) : 1.0;
  float3 rgb = sampleColor.rgb;
  if (c.tileShape.z > 0.0) {
    float inner = 1.0 - smoothstep(-aa, aa, d + c.tileShape.z);
    rgb = mix(c.tileBorder.rgb, rgb, inner);
  }
  return float4(rgb, sampleColor.a * alpha);
#endif
}


struct VSOut {
  float4 pos [[position]];
  float2 uv;
};

// Fullscreen triangle from the vertex id — the same (vid << 1) & 2 trick as
// the HLSL vertex shader; clip-space y is flipped so uv (0,0) is top-left.
vertex VSOut compositorVertex(uint vid [[vertex_id]]) {
  float2 uv = float2((vid << 1) & 2, vid & 2);
  VSOut out;
  out.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
  out.uv = uv;
  return out;
}

struct GradeOp { float4 meta; float4 primary; float4 balance; float4 domainMin; float4 domainMax; };
struct AdvancedConstants { float4 header; GradeOp operations[8]; };
float3 rec709Linear(float3 v) { return float3(v.r < .081 ? v.r / 4.5 : pow((v.r+.099)/1.099, 1.0/.45), v.g < .081 ? v.g / 4.5 : pow((v.g+.099)/1.099, 1.0/.45), v.b < .081 ? v.b / 4.5 : pow((v.b+.099)/1.099, 1.0/.45)); }
float3 rec709Encode(float3 v) { return float3(v.r < .018 ? 4.5*v.r : 1.099*pow(v.r,.45)-.099, v.g < .018 ? 4.5*v.g : 1.099*pow(v.g,.45)-.099, v.b < .018 ? 4.5*v.b : 1.099*pow(v.b,.45)-.099); }
float curveValue(float x,uint row,uint channel,texture2d<float> gradeCurves) {
  x=saturate(x); uint y=row*4+channel; float2 a=gradeCurves.read(uint2(0,y)).xy;
  for(uint i=1;i<16;++i) { float2 b=gradeCurves.read(uint2(i,y)).xy;
    if(x<=b.x) return mix(a.y,b.y,(x-a.x)/(b.x-a.x)); a=b;
  }
  return a.y;
}

float3 advancedGrade(float3 rgb, float3 original, constant AdvancedConstants& a, texture2d<float> gradeCurves, array<texture3d<float>,8> gradeLuts) {
  if (a.header.z < .5) return rgb;
  for (uint i = 0; i < (uint)a.header.x; ++i) {
    GradeOp o = a.operations[i]; if (o.meta.y <= 0) continue;
    float3 v = rgb;
    if (o.meta.x < 1.5) {
      v = rec709Encode(rec709Linear(saturate(v))*exp2(o.primary.x));
      v = (v-o.primary.z)*o.primary.y+o.primary.z;
      float y = dot(v,float3(.2126,.7152,.0722)); v = mix(float3(y),v,o.primary.w);
      v += float3(o.balance.x*.1-o.balance.y*.05,o.balance.y*.1,-o.balance.x*.1-o.balance.y*.05);
      v = pow(max((v+o.balance.z)*o.meta.z,0),1.0/o.balance.w);
    } else if(o.meta.x > 2.5) {
      float3 uv=saturate((v-o.domainMin.xyz)/(o.domainMax.xyz-o.domainMin.xyz));
      uv=(uv*(o.meta.w-1)+.5)/o.meta.w;
      constexpr sampler cubeSampler(coord::normalized,address::clamp_to_edge,filter::linear);
      v=gradeLuts[i].sample(cubeSampler,uv).rgb;
    } else {
      v = float3(curveValue(v.r,i,0,gradeCurves),curveValue(v.g,i,0,gradeCurves),curveValue(v.b,i,0,gradeCurves));
      v = float3(curveValue(v.r,i,1,gradeCurves),curveValue(v.g,i,2,gradeCurves),curveValue(v.b,i,3,gradeCurves));
    }
    rgb = mix(rgb,saturate(v),o.meta.y);
  }
  return mix(original,rgb,a.header.y);
}

static inline float3 applyGrade(float3 rgb, constant LayerConstants& c) {
  rgb = (rgb - 0.5) * (1.0 + c.contrast) + 0.5 + c.exposure;
  float luma = dot(rgb, float3(0.299, 0.587, 0.114));
  rgb = mix(float3(luma, luma, luma), rgb, 1.0 + c.saturation);
  rgb.r += c.temperature * 0.05;
  rgb.b -= c.temperature * 0.05;
  return saturate(rgb);
}

// CHROMA KEY. Distance is measured in the CHROMA plane (Cb/Cr), not in RGB:
// RGB distance keys on brightness too, so a shadowed patch of the same screen
// survives while a bright one vanishes. Comparing only chroma makes the key
// tolerant of uneven screen lighting, which is what a real set has.
//
// Returns alpha 0 (fully keyed) to 1 (kept), with a smoothstep transition of
// width `smoothness` so edges do not alias into a hard jagged matte.
static inline float2 rgbToChroma(float3 rgb) {
  float y = dot(rgb, float3(0.299, 0.587, 0.114));
  return float2(rgb.b - y, rgb.r - y);  // Cb, Cr
}

static inline float chromaKeyAlpha(float3 rgb, constant LayerConstants& c) {
  if (c.chromaKeyColor.w < 0.5) {
    return 1.0;
  }
  float2 pixel = rgbToChroma(rgb);
  float2 key = rgbToChroma(c.chromaKeyColor.rgb);
  float distance = length(pixel - key);
  float similarity = max(c.chromaKeyParams.x, 0.0001);
  float smoothness = max(c.chromaKeyParams.y, 0.0001);
  return smoothstep(similarity, similarity + smoothness, distance);
}

// Spill suppression: a keyed subject still carries the screen's hue on hair and
// shoulders. Pull any channel that dominates toward the average of the other
// two, scaled by how much the operator asked for.
static inline float3 suppressSpill(float3 rgb, constant LayerConstants& c) {
  float amount = c.chromaKeyParams.z;
  if (c.chromaKeyColor.w < 0.5 || amount <= 0.0) {
    return rgb;
  }
  float3 key = saturate(c.chromaKeyColor.rgb);
  // Weight by how strongly this pixel leans on the key's dominant channel.
  float keyness = dot(rgb, key) / max(dot(key, key), 0.0001);
  float neutral = (rgb.r + rgb.g + rgb.b) / 3.0;
  return mix(rgb, float3(neutral), saturate(keyness * amount));
}

fragment float4 compositorSolid(VSOut in [[stage_in]],
                                constant AdvancedConstants& a [[buffer(1)]],
                                texture2d<float> gradeCurves [[texture(3)]],
                                array<texture3d<float>,8> gradeLuts [[texture(4)]],
                                constant LayerConstants& c [[buffer(0)]]) {
  return decorateTile(float4(advancedGrade(applyGrade(c.color.rgb, c), c.color.rgb, a, gradeCurves, gradeLuts), c.color.a), in.pos.xy, c);
}

// Textured variant: samples a decoded BGRA frame and applies the same grade.
fragment float4 compositorTextured(VSOut in [[stage_in]],
                                   constant AdvancedConstants& a [[buffer(1)]],
                                texture2d<float> gradeCurves [[texture(3)]],
                                array<texture3d<float>,8> gradeLuts [[texture(4)]],
                                constant LayerConstants& c [[buffer(0)]],
                                   texture2d<float> layerTexture [[texture(0)]],
                                   sampler layerSampler [[sampler(0)]]) {
  float2 sourceUv = c.uvOffset + in.uv * c.uvScale;
  float4 sampled = layerTexture.sample(layerSampler, sourceUv);
  float keyAlpha = chromaKeyAlpha(sampled.rgb, c);
  float3 rgb = suppressSpill(sampled.rgb, c);
  return decorateTile(float4(advancedGrade(applyGrade(rgb, c), rgb, a, gradeCurves, gradeLuts), sampled.a * c.color.a * keyAlpha), in.pos.xy, c);
}

// Overlay variant: the raster texture is PREMULTIPLIED alpha; fading it means
// scaling ALL FOUR channels by the layer alpha, drawn with the premultiplied
// blend pipeline. No color grade: brand styling is baked into the raster.
fragment float4 compositorOverlay(VSOut in [[stage_in]],
                                  constant LayerConstants& c [[buffer(0)]],
                                  texture2d<float> layerTexture [[texture(0)]],
                                  sampler layerSampler [[sampler(0)]]) {
  float4 sampled = layerTexture.sample(layerSampler, c.uvOffset + in.uv * c.uvScale);
  // P5 reveal feather, the same expression as kCompositorOverlayPixelShader.
  float edge = c.revealEdge.w > 0.0 ? saturate((c.revealEdge.z - dot(c.revealEdge.xy, in.pos.xy)) * c.revealEdge.w) : 1.0;
  return sampled * (c.color.a * edge);
}

// I420 variant: three single-channel planes, parameterized YCbCr->RGB (BT.709
// or BT.601, full or studio swing) then the shared grade — the same math as
// kCompositorYuvPixelShader.
fragment float4 compositorI420(VSOut in [[stage_in]],
                               constant AdvancedConstants& a [[buffer(1)]],
                                texture2d<float> gradeCurves [[texture(3)]],
                                array<texture3d<float>,8> gradeLuts [[texture(4)]],
                                constant LayerConstants& c [[buffer(0)]],
                               texture2d<float> yTexture [[texture(0)]],
                               texture2d<float> uTexture [[texture(1)]],
                               texture2d<float> vTexture [[texture(2)]],
                               sampler layerSampler [[sampler(0)]]) {
  float2 sourceUv = c.uvOffset + in.uv * c.uvScale;
  float Y = (yTexture.sample(layerSampler, sourceUv).r - c.yuvTransform.y) * c.yuvTransform.x;
  float U = (uTexture.sample(layerSampler, sourceUv).r - 0.5) * c.yuvTransform.z;
  float V = (vTexture.sample(layerSampler, sourceUv).r - 0.5) * c.yuvTransform.z;
  float3 rgb;
  rgb.r = Y + c.yuvCoeffs.x * V;
  rgb.g = Y - c.yuvCoeffs.y * U - c.yuvCoeffs.z * V;
  rgb.b = Y + c.yuvCoeffs.w * U;
  rgb = saturate(rgb);
  float keyAlpha = chromaKeyAlpha(rgb, c);
  rgb = suppressSpill(rgb, c);
  return decorateTile(float4(advancedGrade(applyGrade(rgb, c), rgb, a, gradeCurves, gradeLuts), c.color.a * keyAlpha), in.pos.xy, c);
}
)MSL";

// macOS virtual camera GPU NV12 tap (roadmap M9.2; docs/virtual-camera-macos-spec.md
// §4 law 4). ONE compute pass after the program pass does resize + mirror +
// BGRA->NV12 so the CPU only ever copies finished NV12. One thread per 2x2 luma
// block of the fixed 1920x1080 destination. BT.709 LIMITED RANGE (#1452): the
// arithmetic is Bt709Limited.h's 16.16 integer fixed point with the bias folded
// in (every numerator non-negative, so >> 16 is the same in MSL and C++) and the
// same rounded 2x2 chroma average, so the output matches convertBgraToNv12
// (VirtualCameraFrame.h) bit for bit on a 1080p canvas. Keep the constants
// below identical to Bt709Limited.h (MetalCompositorTest pins the parity).
// Kept in its own library so a failure here can never take the program
// pipeline down with it.
inline constexpr char kVcamNv12KernelSource[] = R"MSL(
#include <metal_stdlib>
using namespace metal;

struct VcamNv12Params {
  uint srcWidth;
  uint srcHeight;
  uint mirror;
  uint exact;   // canvas is exactly 1920x1080: texel reads, no filtering
};

constant uint kVcamDstW = 1920;
constant uint kVcamDstH = 1080;

static int3 vcamSourceRgb(texture2d<float, access::sample> src, uint x, uint y,
                          constant VcamNv12Params& p) {
  const uint sx = p.mirror != 0 ? (kVcamDstW - 1u - x) : x;
  float4 c;
  if (p.exact != 0) {
    c = src.read(uint2(sx, y));
  } else {
    constexpr sampler bilinear(coord::normalized, filter::linear, address::clamp_to_edge);
    c = src.sample(bilinear, float2((float(sx) + 0.5) / float(kVcamDstW),
                                    (float(y) + 0.5) / float(kVcamDstH)));
  }
  return int3(int(round(c.r * 255.0)), int(round(c.g * 255.0)), int(round(c.b * 255.0)));
}

kernel void vcamBgraToNv12(texture2d<float, access::sample> src [[texture(0)]],
                           device uchar* out [[buffer(0)]],
                           constant VcamNv12Params& p [[buffer(1)]],
                           uint2 gid [[thread_position_in_grid]]) {
  if (gid.x >= kVcamDstW / 2 || gid.y >= kVcamDstH / 2) {
    return;
  }
  int sr = 0;
  int sg = 0;
  int sb = 0;
  for (uint dy = 0; dy < 2; ++dy) {
    for (uint dx = 0; dx < 2; ++dx) {
      const uint x = gid.x * 2 + dx;
      const uint y = gid.y * 2 + dy;
      const int3 c = vcamSourceRgb(src, x, y, p);
      const int luma = (11966 * c.x + 40254 * c.y + 4064 * c.z + (16 << 16) + 32768) >> 16;
      out[y * kVcamDstW + x] = uchar(clamp(luma, 0, 255));
      sr += c.x;
      sg += c.y;
      sb += c.z;
    }
  }
  const int r = (sr + 2) / 4;
  const int g = (sg + 2) / 4;
  const int b = (sb + 2) / 4;
  const int u = (-6596 * r - 22188 * g + 28784 * b + (128 << 16) + 32768) >> 16;
  const int v = (28784 * r - 26145 * g - 2639 * b + (128 << 16) + 32768) >> 16;
  const uint uv = kVcamDstW * kVcamDstH + gid.y * kVcamDstW + gid.x * 2;
  out[uv] = uchar(clamp(u, 0, 255));
  out[uv + 1] = uchar(clamp(v, 0, 255));
}
)MSL";

}  // namespace corevideo::modules

#endif  // !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_METAL
