# OGraf MP4 spike (Task 7a): interim

Plan: `docs/superpowers/plans/2027-01-01-ograf-lanes-2-4.md` Task 7a. Status: **in progress; (b) passing every row measured so far, (c) fails.** The
transcode rows of option (b) are measured; the playback, embedding, audio and Program rows need the
harness-mode host (Task 4) built on this PC, which waited on the 20 GB free-commit gate on 2027-01-01.

## Machine

RTX 4090 box (owner's PC), Windows 11 26300. FFmpeg: the runtime installed with v1.6.1,
`N-124714-g49a77d37be-20260531`, built `--enable-version3` (LGPL v3; no GPL, no x264/x265).

## Option (b): encoders present

| Encoder | Present |
|---|---|
| `av1_nvenc`, `av1_qsv`, `av1_amf` | yes |
| `libsvtav1`, `libaom-av1` | yes |
| `libvpx-vp9`, `vp9_qsv` | yes |
| `libopus`, `opus` | yes |
| H.264 decode on the GPU | `d3d11va` (also `cuda`, `qsv`, `d3d12va`) |

## Option (b): transcode time

Input: a 60 s 1920x1080 60 fps H.264 High clip (12 Mb/s, NVENC) with AAC 48 kHz stereo carrying a
1 kHz 10 ms blip every second; 92 MB. Output: AV1 + Opus 160 kb/s in WebM.

| Path | Time for 60 s of 1080p60 | Output |
|---|---|---|
| `d3d11va` decode, `av1_nvenc -preset p5 -b:v 8M` | 8.4 s | 64 MB |
| software decode, `libsvtav1 -preset 10 -crf 35`, 2 encoder lanes | 19.6 s | 73 MB |

Gate "60 s or less on the RTX 4090 box": **holds** (8.4 s). The no-hardware path is recorded: 19.6 s.

## In the pinned CEF 158 host (harness mode, 1920x1080, 2027-01-01 13:35 and 14:5x)

A throwaway probe graphic loaded through the control pipe (`D:\dev\_tmp\ograf-mp4spike`) reports the
browser's own answers, then plays files served from the revision cache.

| Check | Standard flags | `--enable-features=MediaFoundationClearPlayback,PlatformHEVCDecoderSupport` |
|---|---|---|
| `canPlayType` H.264 (`avc1.64002a`) / AAC | no / no | no / no |
| `MediaSource.isTypeSupported` H.264 / AV1 WebM | false / true | false / true |
| WebCodecs `isConfigSupported` H.264 / AAC / AV1 | false / false / true | false / false / true |
| `<video>` plays the AV1 + Opus WebM | yes | **no** (`PIPELINE_ERROR_INITIALIZATION_FAILED`) |
| `<video>` plays the MP4 | no (`DEMUXER_ERROR_NO_SUPPORTED_STREAMS`) | no |

**Option (c) fails:** the standard build has no H.264 or AAC on any path, and the Media Foundation flag
breaks the WebM path instead of adding MP4.

**Option (b), playback of the cached copy** (4 s each after `play()` resolves):

| Pattern | Presented frames in 4 s | Dropped | First frame |
|---|---|---|---|
| `video.src`, muted | 235-236 | 0-1 | 77-89 ms |
| `video.src`, with sound | 232 (first run: refused by the autoplay policy; fixed in harness mode, `--autoplay-policy=no-user-gesture-required`) | 0 | 12 ms |
| `fetch` -> `Blob` -> object URL | 236-237 | 0-1 | 14-20 ms |
| MSE with AV1 WebM | supported (`isTypeSupported` true); MSE MP4 is refused by the harness shim | - | - |

60 fps would be 240 in 4 s; the window includes the first frames after `play()`. This is the page's own
`requestVideoFrameCallback` count, not yet the Program verdict.

## Not yet measured


- Option (b): the `<source type="video/mp4">` pattern through the served copy, the graphics audio capture
  (gaps, blip alignment; needs the Task 7b audio handler), and the Program run (the clip counter per
  Program frame with `browser-frame-verdict.py --region`).
- Option (a): the proprietary-codecs CEF build cost. Measured only if (b) fails its gate.
