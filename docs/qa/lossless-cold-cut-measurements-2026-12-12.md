# Lossless cold cut: measurements (2026-12-11 / 2026-12-12)

The raw numbers behind `docs/reference/persistent-media-source.md` ("Measured through
the hold path" and "Real-app check"). Branch `feat/lossless-cold-cut`, Windows dev build
(Release), on the owner's dev PC. Owner data was read only.

## 1. Open-time harness (Task 8)

Test: `MediaFrameSourceCompatibility.MeasureColdCutOpenTimesOfRealClips`
(`COREVIDEO_MEASURE_CLIP_OPEN` = `|`-separated paths, `COREVIDEO_MEASURE_CLIP_MODE` =
`hold` or `live`). Files cached, 5 runs per clip.

What each field means (read the test, `native/tests/MediaFrameSourceCompatibilityTest.cpp`):

- `take_lands_ms`: from the modelled Take (`cutAt`) to the poll where the transport has a
  selected picture (`firstPictureReady`) AND its first audio (`firstAudioReady`), capped at
  750 ms (`capped=1`).
- `first_window_ms_after_live` / `first_audible_ms_after_live`: from `resumeAt` to the first
  window the 20 ms pacer popped / the first popped window with a non-zero sample. `resumeAt`
  is read just BEFORE `transports.apply()` turns the clip Live, so these times include the
  apply. The few statements between the ready poll and `resumeAt` are in neither number.
- End-to-end (Take to first audible) is therefore approximately `take_lands_ms` +
  `first_audible_ms_after_live`.
- Real files carry no timecode in their PCM, so none of these fields says WHICH media
  position a window carries. They are times only.

Per-run end-to-end (take_lands + first audible after Resume), from the raw lines below:

| clip | run 1 | run 2 | run 3 | run 4 | run 5 |
|---|---|---|---|---|---|
| `flash-beep.mp4` (first second silent) | 79+1010=1089 | 38+1012=1050 | 40+1012=1052 | 38+1012=1050 | 38+1012=1050 |
| `v12044gd0000cu65vpfog65m1t1hn0jg.mov` | 40+49=89 | 32+59=91 | 33+57=90 | 33+58=91 | 32+57=89 |
| `IMG_8393.MOV` | 45+45=90 | 37+53=90 | 44+46=90 | 36+55=91 | 40+49=89 |
| `Thank You Jesus for the Blood.mp4` | 65+3=68 | 61+8=69 | 60+10=70 | 63+6=69 | 63+8=71 |
| `2025-03-08 16-06-22.mp4` (#1407) | no audio | no audio | no audio | no audio | no audio |
| `OH2_EarthBG_03-HQ.mov` (no audio track) | no audio | no audio | no audio | no audio | no audio |

Owner paths are shortened to file names below; the full paths were under
`%LOCALAPPDATA%\CoreVideoPro\media\` (`stinger\` or `.trash\`).

### Raw hold lines

```
[clip-open] mode=hold run=1 take_lands_ms=79 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=10 first_audible_ms_after_live=1010 file=<media>\stinger\flash-beep.mp4
[clip-open] mode=hold run=2 take_lands_ms=38 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=12 first_audible_ms_after_live=1012 file=<media>\stinger\flash-beep.mp4
[clip-open] mode=hold run=3 take_lands_ms=40 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=11 first_audible_ms_after_live=1012 file=<media>\stinger\flash-beep.mp4
[clip-open] mode=hold run=4 take_lands_ms=38 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=12 first_audible_ms_after_live=1012 file=<media>\stinger\flash-beep.mp4
[clip-open] mode=hold run=5 take_lands_ms=38 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=11 first_audible_ms_after_live=1012 file=<media>\stinger\flash-beep.mp4
[clip-open] mode=hold run=1 take_lands_ms=40 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=10 first_audible_ms_after_live=49 file=<media>\stinger\v12044gd0000cu65vpfog65m1t1hn0jg.mov
[clip-open] mode=hold run=2 take_lands_ms=32 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=19 first_audible_ms_after_live=59 file=<media>\stinger\v12044gd0000cu65vpfog65m1t1hn0jg.mov
[clip-open] mode=hold run=3 take_lands_ms=33 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=17 first_audible_ms_after_live=57 file=<media>\stinger\v12044gd0000cu65vpfog65m1t1hn0jg.mov
[clip-open] mode=hold run=4 take_lands_ms=33 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=17 first_audible_ms_after_live=58 file=<media>\stinger\v12044gd0000cu65vpfog65m1t1hn0jg.mov
[clip-open] mode=hold run=5 take_lands_ms=32 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=18 first_audible_ms_after_live=57 file=<media>\stinger\v12044gd0000cu65vpfog65m1t1hn0jg.mov
[clip-open] mode=hold run=1 take_lands_ms=45 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=4 first_audible_ms_after_live=45 file=<media>\.trash\IMG_8393.MOV
[clip-open] mode=hold run=2 take_lands_ms=37 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=14 first_audible_ms_after_live=53 file=<media>\.trash\IMG_8393.MOV
[clip-open] mode=hold run=3 take_lands_ms=44 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=6 first_audible_ms_after_live=46 file=<media>\.trash\IMG_8393.MOV
[clip-open] mode=hold run=4 take_lands_ms=36 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=15 first_audible_ms_after_live=55 file=<media>\.trash\IMG_8393.MOV
[clip-open] mode=hold run=5 take_lands_ms=40 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=10 first_audible_ms_after_live=49 file=<media>\.trash\IMG_8393.MOV
[clip-open] mode=hold run=1 take_lands_ms=65 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=3 first_audible_ms_after_live=3 file=<media>\.trash\Thank You Jesus for the Blood.mp4
[clip-open] mode=hold run=2 take_lands_ms=61 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=8 first_audible_ms_after_live=8 file=<media>\.trash\Thank You Jesus for the Blood.mp4
[clip-open] mode=hold run=3 take_lands_ms=60 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=10 first_audible_ms_after_live=10 file=<media>\.trash\Thank You Jesus for the Blood.mp4
[clip-open] mode=hold run=4 take_lands_ms=63 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=6 first_audible_ms_after_live=6 file=<media>\.trash\Thank You Jesus for the Blood.mp4
[clip-open] mode=hold run=5 take_lands_ms=63 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=8 first_audible_ms_after_live=8 file=<media>\.trash\Thank You Jesus for the Blood.mp4
[clip-open] mode=hold run=1 take_lands_ms=214 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=-1 first_audible_ms_after_live=-1 file=<media>\stinger\2025-03-08 16-06-22.mp4
[clip-open]   warning: Media asset measure-21 could not be opened for Program audio.
[clip-open] mode=hold run=2 take_lands_ms=142 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=-1 first_audible_ms_after_live=-1 file=<media>\stinger\2025-03-08 16-06-22.mp4
[clip-open]   warning: Media asset measure-22 could not be opened for Program audio.
[clip-open] mode=hold run=3 take_lands_ms=160 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=-1 first_audible_ms_after_live=-1 file=<media>\stinger\2025-03-08 16-06-22.mp4
[clip-open]   warning: Media asset measure-23 could not be opened for Program audio.
[clip-open] mode=hold run=4 take_lands_ms=156 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=-1 first_audible_ms_after_live=-1 file=<media>\stinger\2025-03-08 16-06-22.mp4
[clip-open]   warning: Media asset measure-24 could not be opened for Program audio.
[clip-open] mode=hold run=5 take_lands_ms=144 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=-1 first_audible_ms_after_live=-1 file=<media>\stinger\2025-03-08 16-06-22.mp4
[clip-open]   warning: Media asset measure-25 could not be opened for Program audio.
[clip-open] mode=hold run=1 take_lands_ms=118 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=-1 first_audible_ms_after_live=-1 file=<media>\stinger\OH2_EarthBG_03-HQ.mov
[clip-open] mode=hold run=2 take_lands_ms=104 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=-1 first_audible_ms_after_live=-1 file=<media>\stinger\OH2_EarthBG_03-HQ.mov
[clip-open] mode=hold run=3 take_lands_ms=119 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=-1 first_audible_ms_after_live=-1 file=<media>\stinger\OH2_EarthBG_03-HQ.mov
[clip-open] mode=hold run=4 take_lands_ms=118 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=-1 first_audible_ms_after_live=-1 file=<media>\stinger\OH2_EarthBG_03-HQ.mov
[clip-open] mode=hold run=5 take_lands_ms=118 capped=0 picture_ready=1 audio_ready=1 first_window_ms_after_live=-1 first_audible_ms_after_live=-1 file=<media>\stinger\OH2_EarthBG_03-HQ.mov
```

### Raw live lines (the pre-hold behaviour, re-run the same day)

```
[clip-open] mode=live run=1 first_picture_ms=77 first_audio_window_ms=70 first_audible_ms=1010 file=<media>\stinger\flash-beep.mp4
[clip-open] mode=live run=2 first_picture_ms=43 first_audio_window_ms=31 first_audible_ms=1010 file=<media>\stinger\flash-beep.mp4
[clip-open] mode=live run=3 first_picture_ms=41 first_audio_window_ms=31 first_audible_ms=1010 file=<media>\stinger\flash-beep.mp4
[clip-open] mode=live run=4 first_picture_ms=42 first_audio_window_ms=29 first_audible_ms=1009 file=<media>\stinger\flash-beep.mp4
[clip-open] mode=live run=5 first_picture_ms=42 first_audio_window_ms=30 first_audible_ms=1010 file=<media>\stinger\flash-beep.mp4
[clip-open] mode=live run=1 first_picture_ms=32 first_audio_window_ms=30 first_audible_ms=50 file=<media>\stinger\v12044gd0000cu65vpfog65m1t1hn0jg.mov
[clip-open] mode=live run=2 first_picture_ms=33 first_audio_window_ms=30 first_audible_ms=49 file=<media>\stinger\v12044gd0000cu65vpfog65m1t1hn0jg.mov
[clip-open] mode=live run=3 first_picture_ms=32 first_audio_window_ms=30 first_audible_ms=50 file=<media>\stinger\v12044gd0000cu65vpfog65m1t1hn0jg.mov
[clip-open] mode=live run=4 first_picture_ms=33 first_audio_window_ms=32 first_audible_ms=52 file=<media>\stinger\v12044gd0000cu65vpfog65m1t1hn0jg.mov
[clip-open] mode=live run=5 first_picture_ms=38 first_audio_window_ms=30 first_audible_ms=50 file=<media>\stinger\v12044gd0000cu65vpfog65m1t1hn0jg.mov
[clip-open] mode=live run=1 first_picture_ms=43 first_audio_window_ms=29 first_audible_ms=49 file=<media>\.trash\IMG_8393.MOV
[clip-open] mode=live run=2 first_picture_ms=39 first_audio_window_ms=29 first_audible_ms=49 file=<media>\.trash\IMG_8393.MOV
[clip-open] mode=live run=3 first_picture_ms=41 first_audio_window_ms=29 first_audible_ms=50 file=<media>\.trash\IMG_8393.MOV
[clip-open] mode=live run=4 first_picture_ms=39 first_audio_window_ms=29 first_audible_ms=50 file=<media>\.trash\IMG_8393.MOV
[clip-open] mode=live run=5 first_picture_ms=39 first_audio_window_ms=29 first_audible_ms=50 file=<media>\.trash\IMG_8393.MOV
[clip-open] mode=live run=1 first_picture_ms=177 first_audio_window_ms=29 first_audible_ms=29 file=<media>\.trash\Thank You Jesus for the Blood.mp4
[clip-open] mode=live run=2 first_picture_ms=176 first_audio_window_ms=29 first_audible_ms=29 file=<media>\.trash\Thank You Jesus for the Blood.mp4
[clip-open] mode=live run=3 first_picture_ms=176 first_audio_window_ms=30 first_audible_ms=30 file=<media>\.trash\Thank You Jesus for the Blood.mp4
[clip-open] mode=live run=4 first_picture_ms=179 first_audio_window_ms=30 first_audible_ms=30 file=<media>\.trash\Thank You Jesus for the Blood.mp4
[clip-open] mode=live run=5 first_picture_ms=177 first_audio_window_ms=30 first_audible_ms=30 file=<media>\.trash\Thank You Jesus for the Blood.mp4
[clip-open] mode=live run=1 first_picture_ms=196 first_audio_window_ms=-1 first_audible_ms=-1 file=<media>\stinger\2025-03-08 16-06-22.mp4
[clip-open]   warning: Media asset measure-21 could not be opened for Program audio.
[clip-open] mode=live run=2 first_picture_ms=158 first_audio_window_ms=-1 first_audible_ms=-1 file=<media>\stinger\2025-03-08 16-06-22.mp4
[clip-open]   warning: Media asset measure-22 could not be opened for Program audio.
[clip-open] mode=live run=3 first_picture_ms=164 first_audio_window_ms=-1 first_audible_ms=-1 file=<media>\stinger\2025-03-08 16-06-22.mp4
[clip-open]   warning: Media asset measure-23 could not be opened for Program audio.
[clip-open] mode=live run=4 first_picture_ms=164 first_audio_window_ms=-1 first_audible_ms=-1 file=<media>\stinger\2025-03-08 16-06-22.mp4
[clip-open]   warning: Media asset measure-24 could not be opened for Program audio.
[clip-open] mode=live run=5 first_picture_ms=159 first_audio_window_ms=-1 first_audible_ms=-1 file=<media>\stinger\2025-03-08 16-06-22.mp4
[clip-open]   warning: Media asset measure-25 could not be opened for Program audio.
[clip-open] mode=live run=1 first_picture_ms=207 first_audio_window_ms=-1 first_audible_ms=-1 file=<media>\stinger\OH2_EarthBG_03-HQ.mov
[clip-open] mode=live run=2 first_picture_ms=217 first_audio_window_ms=-1 first_audible_ms=-1 file=<media>\stinger\OH2_EarthBG_03-HQ.mov
[clip-open] mode=live run=3 first_picture_ms=213 first_audio_window_ms=-1 first_audible_ms=-1 file=<media>\stinger\OH2_EarthBG_03-HQ.mov
[clip-open] mode=live run=4 first_picture_ms=210 first_audio_window_ms=-1 first_audible_ms=-1 file=<media>\stinger\OH2_EarthBG_03-HQ.mov
[clip-open] mode=live run=5 first_picture_ms=214 first_audio_window_ms=-1 first_audible_ms=-1 file=<media>\stinger\OH2_EarthBG_03-HQ.mov
```

## 2. Real-app check (Task 9, 2026-12-12)

Evidence folder: `D:\CoreVideo-QA\cold-cut-20261212\` (not in the repo). Build: the branch at
`a9c1b73d`, `corevideo-native.exe` Release 4,933,632 bytes. Two drives: the real core over its
IPC with `scripts/qa/media-take-ab.py --record-only` (commit `0be63fc2`; the same
`begin-take-transition` + `load-scene-graph` + `set-preview-scene` batch as the shell's Take,
Program recorded), and the full WinUI app over the control API on an isolated profile.
Judges in the evidence folder: `judge.py` (per-frame YAVG, slate-like frames 35-46,
silencedetect), `onset.py` (first sample above -40 dBFS), `xcorr.py` (cross-correlates source
audio 0.5-2.5 s against the recording; places the source's t=0 in the recording and compares
the first 80 ms in 10 ms RMS windows).

Clip ground truth (measured from the files): `flash-beep.mp4` 1080p60 H.264 + 48 kHz AAC,
frames 0-59 black, 60-65 white, then 24/12/30/18 runs, first sample above -40 dBFS at
1.00002 s; `IMG_8393.MOV` 720p30 H.264 + 44.1 kHz AAC, loud from sample 0, frame-0 YAVG 102.0;
`OH2_EarthBG_03-HQ.mov` 4K ProRes HQ, no audio.

| check | recording (under `work\` unless noted) | what was measured |
|---|---|---|
| Cold cut, `flash-beep.mp4` | `rec-c1-flash-cold\ab-20261212-031303\Program.mp4`, `rec-c1b-flash-cold\ab-20261212-031522\Program.mp4` | Outgoing pattern up to the take frame, then clip black. No frame reads 35-46 (no warming or failed slate). Recorded runs 61/6/24/12/30/18 vs the clip's 60/6/24/12/30/18. xcorr: source t=0 at 1.07288 s (c1) and 1.20002 s (c1b), correlation 1.0; beep onsets spaced as in the source. |
| Warm control, `flash-beep.mp4` | `rec-c5-flash-warm\ab-20261212-031411\Program.mp4` | First run exactly 60 frames. |
| Fade (1000 ms) to cold `OH2_EarthBG_03-HQ.mov` | `rec-c2-earth-fade-cold\ab-20261212-031451\Program.mp4` | Snapshot `warming` with `coldSourceIds:["media:earth"]` for 198-229 ms, then `active`. Fade progress starts at 0.03 on the first fade frame and rises to 1.0 over ~57 frames; chroma V moves with no step (a slate-to-clip switch would step ~9). Luma alone could not exclude the slate (clip ~35 vs slate 42). |
| Cold cut to looping `IMG_8393.MOV` | `rec-c3-img-loop-cold\ab-20261212-031506\Program.mp4` | -84.8 dBFS in the 0.3 s before the clip audio; silencedetect silent 0-1.212 s. xcorr: source t=0 at 1.21248 s (correlation 0.999); the first eight 10 ms windows match the source within 0.1 dB, from -40.5 dBFS in 0-10 ms. Take frame #69 reads 101.75 (source frame 0) and the following runs map one-to-one onto source frames 0-6. |
| Full app, cold `transport.take` to `flash-beep.mp4` (sent ~8 ms after `scene.cueWithRoutes`) | `app\a1-flash-cold.jsonl`, `app\recordings\outputs-drill-20261212-032247\Program.mp4` | +91 ms `warming`, `onAirSceneId` the outgoing scene; +160 ms `active`; +444 ms `completed`. Flash exactly 60 frames after the first clip frame; beep +13.6 ms after the flash. |

A/V alignment, audio clip clock minus picture clock (`flash-beep.mp4`):

| run | vs first displayed frame | vs flash frame |
|---|---|---|
| warm c5 | +18.5 ms | +18.5 ms |
| cold c1 | +39.6 ms | +22.9 ms |
| cold c1b | +33.3 ms | +16.7 ms |

`IMG_8393.MOV`: cold loop c3 +45.8 ms, warm non-loop c7 +46.0 ms, cold non-loop c6 +42.8 ms.

**Finding A.** On a cold cut the clip's frame 0 stays on air one extra output frame (16.7 ms
at 60 fps): the first run is 61 frames in both cold `flash-beep` runs (60 warm), and the cold
`IMG_8393` frame 0 is shown for 3 output ticks instead of 2. It is frame 0, not a black or
slate frame. Against the flash (the picture clock) cold matches warm within -1.8..+4.4 ms,
inside one frame; against the first displayed frame cold is about one frame later because of
the extra frame 0.

**Finding B.** Every recording, warm included, has an absolute audio-late offset (+18.5 ms on
the 48 kHz clip, +46 ms on the 44.1 kHz clip). It is not caused by the cold cut; its cause was
not investigated.

Not checked in Task 9: a cold scene background, dips and wipes, the 750 ms cap path, and the
shell's "Taking…" label.

## 3. Follow-ups re-measured (2026-12-14, branch `fix/cold-cut-followups`)

Evidence folder: `D:\CoreVideo-QA\cold-cut-followups-20261214\` (not in the repo). The dev core
from the branch over its IPC with `scripts/qa/media-take-ab.py --record-only`, the fake Zoom
engine, Program recorded into the folder; `COREVIDEO_VCAM_SHM_DIR`, `TEMP`/`TMP` and
`COREVIDEO_APP_DATA_DIR` redirected into it. The owner's app was not touched. Not the WinUI
app: the shell's "Taking…" label was not exercised here.

**Finding A (two-tick release).** Cold cut to `flash-beep.mp4` (`--skip-cue`), judged with
`judge.py` (copied from the Task 9 folder):

| run | first black run (frames) | audio onset minus first displayed frame | audio onset minus flash frame |
|---|---|---|---|
| cold fa1 | 60 | +19.0 ms | +19.0 ms |
| cold fa2 | 61 | +22.6 ms | +5.9 ms |
| cold fa3 | 60 | +22.9 ms | +22.9 ms |
| cold fa4 | 59 | +5.6 ms | +22.3 ms |
| warm fw1 (control) | 60 | +19.2 ms | +19.2 ms |

Before the fix (section 2): cold 61 and 61 frames, +39.6 / +33.3 ms against the first
displayed frame; warm 60 frames, +18.5 ms. The cold first frame now lands where a warm
Take's does, within the one-frame spread of the clip clock's start on the 20 ms audio grid.
The absolute ~+19 ms in every run, warm included, is #1409 (not touched here). No frame in
any run reads 35-46 (no slate).

**#1410 (fade away).** New `--away-mode fade --away-duration-ms 1000`: after the clip is on
Program, Take back to the participant scene with a fade, the clip returning to Preview.
`fadejudge.py` (in the evidence folder) prints the per-frame YAVG through the fade.
- `fo1`: the clip had ENDED (held on its last frame, YAVG 16.1). The snapshot through the
  fade shows the clip `ended`, onProgram and onPreview; the recording fades smoothly from
  16.1 upward (median step 2.6 per frame), no frame held in the slate band.
- `fo2`: the clip still rolling. The outgoing picture keeps rolling through the fade (one of
  its white flashes blends in at frame 450 and fades out), no slate.
