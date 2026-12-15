# Output colour: BT.709 limited range everywhere (#1452)

**Owner ruling 2026-12-14: "Fix all outputs to BT.709 now."** Every output converts the
full-range R'G'B' Program canvas to Y'CbCr with the **ITU-R BT.709 matrix, limited range**
(8-bit Y' 16..235, Cb/Cr 16..240), and every file, stream and camera **says so**
(primaries BT.709, transfer BT.709, matrix BT.709, range limited / `tv`).

## One set of numbers

`native/src/modules/Bt709Limited.h` is the only R'G'B' -> Y'CbCr definition:

- `bt709::luma/cb/cr` - 16.16 fixed point, bias and rounding folded in, so every numerator is
  non-negative and `>> 16` rounds identically in C++ and MSL. Chroma rows sum to zero (greys are
  exactly 128).
- `COREVIDEO_BT709_LIMITED_HLSL` - the same matrix on UNORM floats for the D3D11 tap shaders.
- The Metal tap kernel (`MetalCompositorShaders.h`, `vcamBgraToNv12`) repeats the integer
  constants inline; `MetalCompositorTest.VcamTapMatchesTheCpuOracleBitForBitAt1080p` pins it to
  `convertBgraToNv12`.

`native/src/modules/VideoColourTags.h` decides what each output SAYS (`programOutputColourTags()`,
`isoI420ColourTags(fullRange, bt601)`); `MfVideoColourTags.h` writes it onto Media Foundation
types; `RtmpFfmpegArgs.h` (`appendProgramColourArguments`) onto FFmpeg arguments.

## Per output

| Output | Conversion | Label |
|---|---|---|
| Program recording, Windows 1080p (NV12 tap) | `kVcamNv12Y/UvPixelShader` (`CompositorShaders.h`), shared by `D3DProgramBuffer` and the vcam tap | MF types via `applyMfColourTags` -> VUI + colr `bt709/bt709/bt709/tv` |
| Program recording, Windows BGRA writer (non-1080p) and capture ISOs (BGRA) | Media Foundation's own converter, steered by the output type's tags | same tags on the output type (test: `MfVideoColourTags.BgraWriterPathConvertsAndLabelsBt709Limited`, software and hardware MFT) |
| Zoom ISO (I420 passed through, no convert) | none: Zoom I420 is full-range BT.709 at the core (`BT709_F`; limited frames expanded in the engine, `i420-range-expand.h`) | the frame's own flags: Zoom = BT.709 **full** (`pc`); a limited / BT.601 capture I420 says that |
| Stream, GPU-direct (H.264 / HEVC / AV1) | D3D11 video processor, output colour space BT.709 16-235 for **every** codec | MF types -> VUI `bt709/tv` |
| Stream, FFmpeg raw fallback (`COREVIDEO_GPU_ENCODE=0`, or no hardware encoder) | NV12 tap pipe: reformat only; BGRA pipe: `scale=out_color_matrix=bt709:out_range=tv` | `setparams` labels the frames, then `-colorspace/-color_primaries/-color_trc bt709 -color_range tv` |
| NDI Program (UYVY) | byte shuffle of the NV12 tap (`nv12ToUyvy`); CPU fallback `convertBgraToUyvy` | NDI's convention: HD UYVY is BT.709 (measured: the NDI 6 runtime decodes it to the canvas R'G'B') |
| NDI graphics key | none: BGRA fill + straight alpha | n/a (R'G'B') |
| Virtual camera, Windows | the NV12 tap | the DLL's media type (`MediaSource::BuildMediaType`) carries `MF_MT_YUV_MATRIX` BT.709, `MF_MT_VIDEO_NOMINAL_RANGE` 16-235, primaries/transfer 709 |
| Virtual camera, macOS | Metal `vcamBgraToNv12` | CVBuffer attachments + the extension's format description: 709 matrix/primaries/transfer, `420v` video range |
| Program recording, macOS | AVFoundation from BGRA | `AVVideoColorPropertiesKey` 709 (BGRA input only) |
| Stream, macOS (VideoToolbox) | VideoToolbox from BGRA tagged 709 (unchanged) | VT compression properties 709 (unchanged) |
| Webcam framer overlays (`WebcamFramer.hlsl` / `.metal`) | already BT.709 limited; now consistent with the NV12 it draws on | n/a |

**Not changed (input direction):** decoding Zoom I420, media, capture and SRT/RTMP ingest into the
canvas follows each source's own matrix and range (`VideoFrame::i420FullRange / i420Bt601`,
`CompositorShaderParams.h`). The limited-range history (every Zoom frame lifted-black) lives there.

## Measured 2026-12-14 (Bars & tone, headless core, RTX 4090, FFmpeg N-124549)

`node scripts/qa/bars-tone-e2e.mjs --out <dir> --outputs recording,srt,ndi [--raw-stream]`; core
before = `feat/colour-bars` 88054355, after = this change. Y'/Cb/Cr as stored (8-bit), RP 219 target
in brackets.

| Output | Label before -> after | Yellow 75 % [168/44/136] | Green 75 % [134/63/52] | Red 100 % [63/102/240] | Black / white 100 % [16 / 235] |
|---|---|---|---|---|---|
| Program recording | `bt709/pc` -> `bt709/tv` | 161/44/141 -> **168/44/136** | 112/73/58 -> **133/63/52** | 82/90/240 -> **63/102/240** | 16/235 -> 16/235 |
| SRT, GPU-direct H.264 | untagged -> `bt709/tv` | 177/32/137 (709 **full**) -> **168/44/136** | 137/54/41 -> **133/63/52** | 54/99/255 -> **63/102/240** | 0/255 -> 16/235 |
| SRT, FFmpeg raw | untagged -> `bt709/tv` | 161/44/141 -> **168/44/136** | 112/73/58 -> **133/63/52** | 82/90/240 -> **63/102/240** | 16/235 -> 16/235 |
| NDI Program (wire UYVY) | n/a | 161/44/141 -> **168/44/136** | 112/73/58 -> **133/63/52** | 82/90/240 -> **63/102/240** | 16/235 -> 16/235 |
| NDI as the NDI 6 runtime shows it (R'G'B', canvas 191/191/0 etc.) | n/a | 193/179/0 -> **192/190/1** | 0/160/0 -> **1/190/0** | 255/25/0 -> **255/1/1** | 1/255 -> 1/255 |

After: every RP 219 patch within +-1 on every output (green 75 % reads 133: an 8-bit canvas carries
191, not 191.25, see `Bt709LimitedTest`), and ffmpeg decoding each file by its tags returns the canvas
R'G'B' within 3. The -2 % PLUGE step reads 16 (an R'G'B' canvas cannot go below black).

Media Foundation honours the label (`MfVideoColourTags.VideoProcessorDecodesTheLabelledTapBackToTheBars`):
the Video Processor MFT decodes the tagged tap NV12 back to the canvas R'G'B' (yellow 75 % ->
191/191/0); the same bytes untagged decode as BT.601 (190/203/8).

## Unverified

- **What Zoom, Teams, OBS and browsers render from the virtual camera.** The camera now advertises
  BT.709 limited on its MF media type (Windows) and CoreVideo attachments (macOS), and MF's own
  converter honours that, but whether each consuming app reads the attribute, or assumes BT.601 for
  a webcam, was not measured (driving the OS camera headless would create a second camera next to
  the operator's). If a consumer is seen shifting greens/cyans, measure it with the bars on the
  camera before changing anything: the fallback is a camera-only 709 -> 601 matrix in the tap, not
  a revert of the other outputs.
- **Capture-source ISOs end to end** (the Bars source is not an ISO source: `written=0`); the writer
  path is covered by the MF sink-writer test above. Zoom ISO labels are unit-tested only.
- **Mac:** compiled in CI only; the Metal tap parity test and `scripts/macos-vcam-e2e.sh` (centre
  Y 63 for red) are the checks.
- **Letterbox bars in a resized Zoom ISO** are still Y 16 (`conformI420ToNv12`,
  `D3DIsoFrameConformer`) inside a full-range file: dark grey, not black. Pre-existing; not
  changed here (#1456).
