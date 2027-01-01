# OGraf MP4 spike (Task 7a): interim

Plan: `docs/superpowers/plans/2027-01-01-ograf-lanes-2-4.md` Task 7a. Status: **in progress**. The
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

## Not yet measured

- Option (c): `canPlayType` / `MediaSource.isTypeSupported` / `VideoDecoder.isConfigSupported` in the
  pinned CEF 158 host, with and without the Media Foundation feature flags.
- Option (b): the copy served through the scheme handler in each embedding pattern, the audio capture,
  and the Program run (video counter per frame, audio gaps and blip alignment, first frame within 10 s).
- Option (a): the proprietary-codecs CEF build cost. Measured only if (b) fails its gate.
