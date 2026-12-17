#pragma once

// VideoColourTags.h -> Media Foundation media-type attributes (#1452). Used by
// the Program/ISO MP4 writers (MediaFoundationEncoderAdapter.cpp) and by the
// virtual-camera DLL's advertised NV12 type (virtualcam-dll/MediaSource.cpp),
// so the H.264/HEVC VUI, the MP4 colr box and the camera's media type all say
// exactly what the samples are. Windows only.

#ifdef _WIN32

#ifndef NOMINMAX
#define NOMINMAX  // this header can be the first to pull in windows.h
#endif
#include <mfapi.h>
#include <mfobjects.h>

#include "modules/VideoColourTags.h"

namespace corevideo::modules {

inline void applyMfColourTags(IMFMediaType* type, const VideoColourTags& tags) {
  if (type == nullptr) return;
  type->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
  type->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
  type->SetUINT32(MF_MT_YUV_MATRIX, tags.matrix == ColourMatrix::Bt601 ? MFVideoTransferMatrix_BT601
                                                                         : MFVideoTransferMatrix_BT709);
  type->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, tags.fullRange ? MFNominalRange_0_255 : MFNominalRange_16_235);
}

}  // namespace corevideo::modules

#endif  // _WIN32
