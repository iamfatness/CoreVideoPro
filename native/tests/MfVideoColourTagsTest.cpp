// #1452: what Windows outputs SAY their Y'CbCr is, and proof that Media
// Foundation's own NV12 -> RGB step reads the label (the virtual camera's
// advertised media type uses exactly these attributes; an MF consumer that
// converts with the Video Processor MFT therefore decodes the camera's BT.709
// limited NV12 to the canvas colours).
#include <gtest/gtest.h>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mfreadwrite.h>
#include <wmcodecdsp.h>
#include <wrl/client.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "modules/Bt709Limited.h"
#include "modules/MfVideoColourTags.h"
#include "modules/VirtualCameraFrame.h"

using Microsoft::WRL::ComPtr;
using namespace corevideo::modules;

namespace {

struct MfScope {
  bool ok = false;
  MfScope() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ok = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE));
  }
  ~MfScope() {
    if (ok) MFShutdown();
    CoUninitialize();
  }
};

UINT32 attr(IMFMediaType* type, const GUID& key) {
  UINT32 value = 0xFFFFFFFF;
  type->GetUINT32(key, &value);
  return value;
}

// Converts a solid BT.709 limited NV12 frame of (r,g,b) through the Video
// Processor MFT to RGB32, with or without the colour attributes on the input
// type, and returns the centre pixel's R,G,B.
bool videoProcessorDecode(int r, int g, int b, bool tagged, int rgbOut[3]) {
  constexpr UINT32 kW = 64, kH = 64;
  std::vector<std::uint8_t> bgra(kW * kH * 4);
  for (size_t i = 0; i < bgra.size(); i += 4) {
    bgra[i] = static_cast<std::uint8_t>(b);
    bgra[i + 1] = static_cast<std::uint8_t>(g);
    bgra[i + 2] = static_cast<std::uint8_t>(r);
    bgra[i + 3] = 255;
  }
  std::vector<std::uint8_t> nv12;
  if (!convertBgraToNv12(bgra.data(), kW, kH, nv12)) return false;

  ComPtr<IMFTransform> vp;
  if (FAILED(CoCreateInstance(CLSID_VideoProcessorMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&vp))))
    return false;
  ComPtr<IMFMediaType> in, out;
  MFCreateMediaType(&in);
  in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
  in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
  in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
  MFSetAttributeSize(in.Get(), MF_MT_FRAME_SIZE, kW, kH);
  MFSetAttributeRatio(in.Get(), MF_MT_FRAME_RATE, 30, 1);
  MFSetAttributeRatio(in.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
  if (tagged) applyMfColourTags(in.Get(), programOutputColourTags());
  MFCreateMediaType(&out);
  out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
  out->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
  out->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
  MFSetAttributeSize(out.Get(), MF_MT_FRAME_SIZE, kW, kH);
  MFSetAttributeRatio(out.Get(), MF_MT_FRAME_RATE, 30, 1);
  MFSetAttributeRatio(out.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
  if (FAILED(vp->SetInputType(0, in.Get(), 0)) || FAILED(vp->SetOutputType(0, out.Get(), 0))) return false;

  ComPtr<IMFMediaBuffer> inBuf;
  if (FAILED(MFCreateMemoryBuffer(static_cast<DWORD>(nv12.size()), &inBuf))) return false;
  BYTE* p = nullptr;
  inBuf->Lock(&p, nullptr, nullptr);
  std::memcpy(p, nv12.data(), nv12.size());
  inBuf->Unlock();
  inBuf->SetCurrentLength(static_cast<DWORD>(nv12.size()));
  ComPtr<IMFSample> inSample;
  MFCreateSample(&inSample);
  inSample->AddBuffer(inBuf.Get());
  inSample->SetSampleTime(0);
  inSample->SetSampleDuration(333333);
  if (FAILED(vp->ProcessInput(0, inSample.Get(), 0))) return false;

  ComPtr<IMFMediaBuffer> outBuf;
  MFCreateMemoryBuffer(kW * kH * 4, &outBuf);
  ComPtr<IMFSample> outSample;
  MFCreateSample(&outSample);
  outSample->AddBuffer(outBuf.Get());
  MFT_OUTPUT_DATA_BUFFER od{};
  od.pSample = outSample.Get();
  DWORD status = 0;
  if (FAILED(vp->ProcessOutput(0, 1, &od, &status))) return false;
  if (od.pEvents) od.pEvents->Release();
  outBuf->Lock(&p, nullptr, nullptr);
  const BYTE* px = p + ((kH / 2) * kW + kW / 2) * 4;  // centre: orientation-free on a solid frame
  rgbOut[0] = px[2];
  rgbOut[1] = px[1];
  rgbOut[2] = px[0];
  outBuf->Unlock();
  return true;
}

}  // namespace

TEST(MfVideoColourTags, ProgramTagsAreBt709LimitedOnTheMediaType) {
  MfScope mf;
  ASSERT_TRUE(mf.ok);
  ComPtr<IMFMediaType> type;
  ASSERT_TRUE(SUCCEEDED(MFCreateMediaType(&type)));
  applyMfColourTags(type.Get(), programOutputColourTags());
  EXPECT_EQ(attr(type.Get(), MF_MT_VIDEO_PRIMARIES), static_cast<UINT32>(MFVideoPrimaries_BT709));
  EXPECT_EQ(attr(type.Get(), MF_MT_TRANSFER_FUNCTION), static_cast<UINT32>(MFVideoTransFunc_709));
  EXPECT_EQ(attr(type.Get(), MF_MT_YUV_MATRIX), static_cast<UINT32>(MFVideoTransferMatrix_BT709));
  EXPECT_EQ(attr(type.Get(), MF_MT_VIDEO_NOMINAL_RANGE), static_cast<UINT32>(MFNominalRange_16_235));
}

TEST(MfVideoColourTags, ZoomIsoTagsAreBt709FullRange) {
  MfScope mf;
  ASSERT_TRUE(mf.ok);
  ComPtr<IMFMediaType> type;
  ASSERT_TRUE(SUCCEEDED(MFCreateMediaType(&type)));
  applyMfColourTags(type.Get(), isoI420ColourTags(true, false));
  EXPECT_EQ(attr(type.Get(), MF_MT_YUV_MATRIX), static_cast<UINT32>(MFVideoTransferMatrix_BT709));
  EXPECT_EQ(attr(type.Get(), MF_MT_VIDEO_NOMINAL_RANGE), static_cast<UINT32>(MFNominalRange_0_255));
  applyMfColourTags(type.Get(), isoI420ColourTags(false, true));
  EXPECT_EQ(attr(type.Get(), MF_MT_YUV_MATRIX), static_cast<UINT32>(MFVideoTransferMatrix_BT601));
  EXPECT_EQ(attr(type.Get(), MF_MT_VIDEO_NOMINAL_RANGE), static_cast<UINT32>(MFNominalRange_16_235));
}

// Media Foundation honours the label: the virtual camera's NV12, labelled the
// way the DLL labels it, decodes back to the canvas R'G'B' of every RP 219 bar.
TEST(MfVideoColourTags, VideoProcessorDecodesTheLabelledTapBackToTheBars) {
  MfScope mf;
  ASSERT_TRUE(mf.ok);
  const int bars[][3] = {{191, 191, 0}, {0, 191, 191}, {0, 191, 0}, {191, 0, 191},
                         {191, 0, 0},   {0, 0, 191},   {191, 191, 191}, {255, 0, 0}};
  for (const auto& bar : bars) {
    int tagged[3] = {}, untagged[3] = {};
    ASSERT_TRUE(videoProcessorDecode(bar[0], bar[1], bar[2], true, tagged)) << "Video Processor MFT refused NV12 -> RGB32";
    ASSERT_TRUE(videoProcessorDecode(bar[0], bar[1], bar[2], false, untagged));
    std::printf("[mf-vp] rgb %3d,%3d,%3d -> tagged %3d,%3d,%3d  untagged %3d,%3d,%3d\n", bar[0], bar[1], bar[2],
                tagged[0], tagged[1], tagged[2], untagged[0], untagged[1], untagged[2]);
    for (int c = 0; c < 3; ++c) EXPECT_NEAR(tagged[c], bar[c], 3) << "channel " << c;
  }
}

// The BGRA writer path (capture-source ISOs, a non-1080p Program): Media
// Foundation does the R'G'B' -> Y'CbCr step itself, so the output type's tags
// are what steer it. Configured exactly like Mp4Writer::open (RGB32 top-down in,
// H.264 out with applyMfColourTags(programOutputColourTags())), written, then
// decoded back to NV12 by Media Foundation: the samples are BT.709 limited and
// the decoded stream says so.
namespace {
struct DecodedSolid { int y = -1, cb = -1, cr = -1; UINT32 matrix = 0, range = 0; };
bool writeBgraAndDecode(bool hardware, int r, int g, int b, DecodedSolid& out) {
  constexpr UINT32 kW = 1280, kH = 720, kFps = 30;
  const auto path = std::filesystem::temp_directory_path() /
                    ("cvp-1452-bgra-" + std::to_string(GetCurrentProcessId()) + (hardware ? "-hw" : "-sw") + ".mp4");
  std::error_code ec;
  std::filesystem::remove(path, ec);
  {
    ComPtr<IMFAttributes> attrs;
    MFCreateAttributes(&attrs, 1);
    attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, hardware ? TRUE : FALSE);
    ComPtr<IMFSinkWriter> writer;
    if (FAILED(MFCreateSinkWriterFromURL(path.wstring().c_str(), nullptr, attrs.Get(), &writer))) return false;
    ComPtr<IMFMediaType> outType, inType;
    MFCreateMediaType(&outType);
    outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    outType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    outType->SetUINT32(MF_MT_AVG_BITRATE, 20'000'000);
    outType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(outType.Get(), MF_MT_FRAME_SIZE, kW, kH);
    MFSetAttributeRatio(outType.Get(), MF_MT_FRAME_RATE, kFps, 1);
    MFSetAttributeRatio(outType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    applyMfColourTags(outType.Get(), programOutputColourTags());
    DWORD stream = 0;
    if (FAILED(writer->AddStream(outType.Get(), &stream))) return false;
    MFCreateMediaType(&inType);
    inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    inType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    inType->SetUINT32(MF_MT_DEFAULT_STRIDE, static_cast<UINT32>(-static_cast<int>(kW * 4)));
    MFSetAttributeSize(inType.Get(), MF_MT_FRAME_SIZE, kW, kH);
    MFSetAttributeRatio(inType.Get(), MF_MT_FRAME_RATE, kFps, 1);
    MFSetAttributeRatio(inType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (FAILED(writer->SetInputMediaType(stream, inType.Get(), nullptr)) || FAILED(writer->BeginWriting())) return false;
    for (int f = 0; f < 15; ++f) {
      ComPtr<IMFMediaBuffer> buffer;
      MFCreateMemoryBuffer(kW * kH * 4, &buffer);
      BYTE* p = nullptr;
      buffer->Lock(&p, nullptr, nullptr);
      for (UINT32 i = 0; i < kW * kH; ++i) { p[i * 4] = BYTE(b); p[i * 4 + 1] = BYTE(g); p[i * 4 + 2] = BYTE(r); p[i * 4 + 3] = 255; }
      buffer->Unlock();
      buffer->SetCurrentLength(kW * kH * 4);
      ComPtr<IMFSample> sample;
      MFCreateSample(&sample);
      sample->AddBuffer(buffer.Get());
      sample->SetSampleTime(f * 10'000'000LL / kFps);
      sample->SetSampleDuration(10'000'000LL / kFps);
      if (FAILED(writer->WriteSample(stream, sample.Get()))) return false;
    }
    if (FAILED(writer->Finalize())) return false;
  }
  ComPtr<IMFSourceReader> reader;
  if (FAILED(MFCreateSourceReaderFromURL(path.wstring().c_str(), nullptr, &reader))) return false;
  ComPtr<IMFMediaType> native;
  if (SUCCEEDED(reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &native))) {
    native->GetUINT32(MF_MT_YUV_MATRIX, &out.matrix);
    native->GetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, &out.range);
  }
  ComPtr<IMFMediaType> want;
  MFCreateMediaType(&want);
  want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
  want->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);  // the decoder's own output: no colour convert
  if (FAILED(reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, want.Get()))) return false;
  for (int attempt = 0; attempt < 30; ++attempt) {
    DWORD flags = 0;
    LONGLONG ts = 0;
    ComPtr<IMFSample> sample;
    if (FAILED(reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, &ts, &sample))) return false;
    if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
    if (!sample) continue;
    ComPtr<IMFMediaBuffer> buffer;
    sample->ConvertToContiguousBuffer(&buffer);
    BYTE* p = nullptr;
    DWORD len = 0;
    buffer->Lock(&p, nullptr, &len);
    // Solid frame: any luma byte, and the LAST chroma pair (inside the UV plane
    // whatever the decoder's row padding).
    out.y = p[kW * (kH / 2) + kW / 2];
    out.cb = p[len - 2];
    out.cr = p[len - 1];
    buffer->Unlock();
    break;
  }
  reader.Reset();
  std::filesystem::remove(path, ec);
  return out.y >= 0;
}
}  // namespace

TEST(MfVideoColourTags, BgraWriterPathConvertsAndLabelsBt709Limited) {
  MfScope mf;
  ASSERT_TRUE(mf.ok);
  struct Case { const char* name; int r, g, b, y, cb, cr; };
  const Case cases[] = {{"yellow75", 191, 191, 0, 168, 44, 136}, {"green75", 0, 191, 0, 133, 63, 52},
                        {"red100", 255, 0, 0, 63, 102, 240}, {"black", 0, 0, 0, 16, 128, 128}};
  for (const bool hardware : {false, true}) {
    for (const auto& c : cases) {
      DecodedSolid got;
      ASSERT_TRUE(writeBgraAndDecode(hardware, c.r, c.g, c.b, got)) << c.name << " hw=" << hardware;
      std::printf("[mf-bgra-writer] hw=%d %s -> %d/%d/%d matrix=%u range=%u\n", hardware ? 1 : 0, c.name, got.y,
                  got.cb, got.cr, got.matrix, got.range);
      EXPECT_NEAR(got.y, c.y, 2) << c.name << " hw=" << hardware;
      EXPECT_NEAR(got.cb, c.cb, 2) << c.name << " hw=" << hardware;
      EXPECT_NEAR(got.cr, c.cr, 2) << c.name << " hw=" << hardware;
      EXPECT_EQ(got.matrix, static_cast<UINT32>(MFVideoTransferMatrix_BT709)) << c.name;
      EXPECT_EQ(got.range, static_cast<UINT32>(MFNominalRange_16_235)) << c.name;
    }
  }
}

#endif  // _WIN32
