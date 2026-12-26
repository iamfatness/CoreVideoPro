# #1612 canvas / render-size outputs drills (2026-12-26)

Release-gate evidence requested in the review of PR #1615. Build: worktree `D:\dev\cvp-1612` (branch
`fix/1612-canvas-output-scaling`), staged with `scripts\package-alpha.ps1` (`beta-2026-12-26-r1612b` for runs a/b,
`-r1612c` for run c: the same code plus the encoder held-frame counter), launched by `scripts\qa\outputs-drill.ps1`
on an isolated profile (`-InstallRoot` the staged folder, never the installed app). Evidence folders under
`D:\CoreVideo-QA\drills\`.

## Box state (checked before every launch)

- No `testhost`, `corevideo-native`, `corevideo-browser-host`, `corevideo-native-tests` or `CoreVideoPro.WinUI` process
  from any worktree (`Get-Process ... | Path`); the #1609 rig (`D:\dev\cvp-1571-t8`) had ended at 17:37Z and the
  `D:\dev\cvp-1618` test loop's last `testhost` had exited (90 s quiet window measured at 18:16Z).
- No `TiWorker` / `MpCmdRun`; `MsMpEng` CPU time unchanged over 3-5 s before each launch.
- The owner's installed app was not running at any point.

## Common to every run

- `-NoWebcam` (camera rig off the bench): Program is the synthetic 1080p60 motion clip; local sources only.
- `-SkipVirtualCamera`: the registered Windows camera is the installed app's, and the drill refuses to register a
  staged build's DLL over it, so the OS camera never appeared for the staged app (run aborted at 18:28Z with
  "Registered Windows camera did not appear in device discovery"). Without the camera interval the Program recording and
  stream rows read **UNBOUNDED** (whole-file identity range judged; they cannot read PASS by the drill's rule) and the
  overall verdict is NOT JUDGED / FAIL by construction. The per-frame counts below are the evidence.
- The stream is the drill's loopback SRT sink (MPEG-TS), not E-RTMP: the HEVC GPU-direct encoder and its Program-texture
  input are the code under test; the FLV/E-RTMP muxer is not exercised (it was proven at 1080p by the owner's own stream).
- **Found while running and fixed in this PR:** #1590's GPU-decoded media frames carried source epoch 0 and no capture
  time, so Program source admission could not prove them and every `-NoWebcam` drill on main refused readiness
  ("Program source admissions not ready"; first attempt 18:22Z). They now carry a nonzero epoch and a capture time.
- **Found and fixed in the judge:** the QA counter band is 32 rows of the Program at any canvas, so a 4K canvas's band is
  16 rows of a 1080p output and the judge's fixed row 16 missed it (every frame "invalid"). The sampled row is now the
  band's middle scaled from the largest canvas the run used (`recording-pixel-verdict.py --program-height`).
- "Program GPU deadlines" (supplementary, never part of the verdict) reads FAIL on every run with
  `selected source has no preceding exact GPU completion` and 0 gaps / 0 misses: a #1590 trace-evidence gap for GPU media
  frames, not a delivery fault.

## (a) Incident configuration: canvas 4K, stream 4K HEVC GPU-direct (8 Mbps)

`20261226-132827-1612a-4k4k-hevc`

| Output | Frames decoded | Missing | Repeated | Invalid (black/garbage) |
|---|---|---|---|---|
| Program recording (1920x1080 H.264) | 15828 | 0 | 0 | 0 |
| Stream (3840x2160 HEVC, SRT) | 15816 | 0 | 0 | 0 |

Render sizes PASS (Program 3840x2160 = canvas, stream encoded 3840x2160, no `blank` verdict, no
`outputsWithoutPicture`). Stream capture: 271 MB over 263.6 s = 8.2 Mbps (the incident: 0.038 Mbps). Program source
admissions verified (170 samples, 0 failed).

## (b) Canvas 4K, stream 1080p (H.264), recording 720p

`20261226-133750-1612b-4k-1080-720`

| Output | Frames decoded | Missing | Repeated | Invalid |
|---|---|---|---|---|
| Program recording (1280x720 H.264, sized tap from the 4K canvas) | 15836 | 0 | 0 | 0 |
| Stream (1920x1080) | 15808 | 0 | 0 | 0 |

Render sizes PASS. Frame grab of the 720p recording (60 s in): `frame-720p-of-4k-canvas.png` in the evidence folder -
clean edges on the test pattern's circle and bars, no aliasing; the 3:1 downscale goes through the box-filtered sized
tap.

## (c) Live canvas change 1080p -> 4K -> 1080p while streaming (1080p HEVC) and recording (1080p)

`20261226-140556-1612c-live-canvas` (the earlier run `20261226-134328-1612c-live-canvas`, without the held-frame
counter, measured the same gaps).

| Switch | Program at the new size after | Program buffer | Recording (1080p tap) | Stream (GPU encoder) |
|---|---|---|---|---|
| 1080p -> 4K | 545 ms (build 149 ms) | gen 1 -> 2, underruns 0, deadline misses 0, `liveResizes` 1 | 0 lost, 0 repeated | 3 Program frames held (previous picture, PTS advance kept), counted: `videoPicture.heldFrames` 0 -> 3, log `held the previous picture over 3 Program frame(s)` |
| 4K -> 1080p | 432 ms (build 149 ms) | gen 2 -> 3, underruns 0, `liveResizes` 2 | 0 lost, 0 repeated | 3 held, counted (3 -> 6) |

Whole files: Program recording 15858 decoded, 0 missing / 0 repeated / 0 invalid across both switches. Stream 15830
decoded, **missing 6** (8855 -> 8859, 12436 -> 12440: exactly the 6 the encoder reports holding), 0 repeated,
**0 invalid (never black)**. Render sizes PASS (problems are not checked for 2 s after a switch).

What each output does at a switch:

- **Program recording, virtual camera, NDI Program, Zoom feed** all read the Program buffer's 1080p NV12 tap. The buffer
  no longer drops anything at a switch (the old one serves until the new one is built, then retires and is drained
  first): the 1080p recording shows every frame, in order. The virtual camera (delivery callback), NDI and the Zoom feed
  consume the same delivered frames; **they were not run in these drills** (camera: see above; NDI needs `-GraphicsFtb`;
  the Zoom feed needs a meeting), so for them this is inferred from the shared tap, not measured.
- **Recording at another size** (sized tap): not switched live in these runs (run c records at 1080p).
- **Stream (GPU-direct)**: the encoder re-opens the Program-sized texture and rebuilds its input stage at each switch;
  the ~3 Program frames published meanwhile are not encoded. The previous picture is held over them (never black, no
  wrong size), and the hold is counted (`outputSenderSession.senders[].videoPicture.heldFrames`, one log line per hold).
  **Re-judged under owner ruling #1038 ("held frames pass when counted")**, from the saved evidence: the judge
  (`apply_counted_switch_holds`) excuses a judged-missing run only inside a switch window (Program frames 8823-9003 and
  12408-12588, from `canvas-switches.json`) and only when the misses in each window equal the holds the sender counted
  there (3 and 3). Stream row: **UNBOUNDED, missing 0, held=6 counted** (`judges/stream-counted-holds.json`); it reads
  UNBOUNDED, not PASS, only because the OS camera interval is absent (see above). An uncounted miss, a miss outside a
  switch, one more miss than counted, any repeat or any invalid (black) frame still fails.

Before this PR (sync rebuild) the in-process test measured 2 Program slots lost and 16 underruns over the same
1080p -> 4K -> 1080p sequence; with the off-thread rebuild: 240 of 240 slots delivered, 0 gaps, 0 underruns
(`D3DProgramBuffer.ALiveCanvasChangeDeliversEveryFrameInOrder`).

## Not covered

- The OS virtual camera, NDI and the Zoom feed at a live switch (above).
- E-RTMP to a real ingest (YouTube) at 4K: owner check.
- A live switch while recording at a non-1080p size.
- The 30-minute duration: these are 180 s runs.
