# Outputs drill (release gate, #443)

`scripts/qa/outputs-drill.ps1` runs the release-gate workload against an
already-installed CoreVideo Pro and writes a per-output, per-frame verdict.
Owner ruling 2026-10-22: the outputs are the release gate (Program recording,
every ISO, the registered OS virtual camera, the stream), judged by pixel
identity with zero tolerance. On-screen Studio cells are a UX metric with a
tolerance and are **not** part of this command.

**Amendment, owner ruling 2026-10-23 23:27 EDT (#1030, #1038):** a held frame passes the per-frame identity gate as a labelled, counted, source-caused repeat. A held frame is the last picture that an ISO writer re-submits while that source's video is stalled. It passes only when all three conditions hold: (1) it repeats the immediately preceding picture; (2) it lies at least 1 s, minus one frame period, after that picture; (3) the number of such repeats in the file equals the writer's `heldFrames` in the finalized recording snapshot. The close-time tail hold is excused the same way, only as the file's last frame when `tailFrames` is 1. Zero tolerance remains for anything the pipeline itself loses or duplicates: a missing arrival, any other repeat, a reorder, an invalid picture, or a hold count that disagrees with the writer still fails. A passing row with holds must read `held=N, source stalled`, so the stall is never a silent pass.

```powershell
# 30-minute local-sources drill (webcam + screen capture), all outputs:
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\qa\outputs-drill.ps1 -WebcamSourceId capture:<16 hex>

# Full workload with real remote feeds in the test meeting:
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\qa\outputs-drill.ps1 `
  -RemoteIds 16778240,16783360 -MeetingUrl '<full test-meeting link with pwd>' -WebcamSourceId capture:<16 hex>
```

**Owner data (final review I6, fix rounds 2 and 3, owner rule "probes and tests never touch real settings").** Neither
the drill nor the app it launches reads or writes the owner's settings, logs, meetings or Zoom sign-in in
`%LOCALAPPDATA%\CoreVideoPro`: not `production-output-preferences.json`, not `show-input-roster.json`, not the media
bin, not the logs, not `recent-meetings.json`, not `zoom-oauth.json`. It launches the installed app on a fresh profile in
`<Out>\profile`, seeded from `scripts\qa\outputs-drill-profile\production-output-preferences.json` (a 1080p60 template
with RTMP off, the OH Framer off and no SRT passphrase; `New-DrillIsolatedProfile`):
- `LOCALAPPDATA`, `APPDATA` and `COREVIDEO_BROWSER_PROFILE_DIR` point into `<Out>\profile` for the core and its children
  (the browser host reads `LOCALAPPDATA`; the core resolves no folder of its own);
- the .NET shell resolves its folders with the Known Folder API, which ignores those variables, so the shell's app
  folder is moved by `COREVIDEO_APP_DATA_DIR` (`CoreVideoAppData`): `launch.log`, `media-core.log`, `perf.log`,
  `recent-meetings.json` (written on `zoom.join`), the crash watermark, telemetry consent, update
  dismissal, the OAuth callback relay, support bundles, RTMP ingest sources, feed and social
  credentials and the Zoom token all follow it. The stores with their own override keep it: `COREVIDEO_OUTPUT_PREFS_DIR`,
  `COREVIDEO_SHOW_INPUT_ROSTER_DIR`, `COREVIDEO_MEDIA_BIN_DIR`, `COREVIDEO_SOURCES_WORKSPACE_PREFS_PATH`,
  `COREVIDEO_STUDIO_LAYOUT_PREFS_PATH`, `COREVIDEO_GRAPHICS_DOCUMENT_PATH` and `COREVIDEO_GRAPHICS_ASSET_ROOT`
  (`VerificationIsolation.Apply` sets the same set for the `--verify-*` probes). Every override must be an absolute
  path: a blank or relative `COREVIDEO_APP_DATA_DIR`, `COREVIDEO_ZOOM_TOKEN_PATH` or `COREVIDEO_ACCOUNT_DIR` (the platform
  account folder, `CoreVideoAppData.AccountDirectory`) makes the app refuse to start (exit 2,
  the reason on stderr and in `%TEMP%\CoreVideoPro-startup-refusal.txt`), so it can never write beside the install or
  fall back to the owner's folder;
- **Zoom (fix round 3)**: the drill never reads or uses the owner's Zoom sign-in. Zoom refresh tokens are single-use: a
  drill that refreshed the owner's token would spend it, and the owner's next join would get `invalid_grant` and lose
  the sign-in. A meeting run (`-RemoteIds`) uses the drill's own sign-in file, `D:\CoreVideo-QA\drill-credentials\zoom-oauth.json`
  by default (`-ZoomCredentialFolder`), named in `COREVIDEO_ZOOM_TOKEN_PATH`. It persists across runs, lives outside any
  evidence folder (evidence is shared; the token is DPAPI-protected but still a credential) and outside the owner's
  folder, and the app writes rotated tokens back to it normally. **One-time step, run by the owner:**
  `scripts\qa\outputs-drill.ps1 -SignInZoom` opens the isolated app in a normal window (profile under
  `<credential folder>\signin-<time>`); sign in with Zoom on the Zoom page, finish in the browser, close the app. The
  browser's callback reaches the isolated instance by redirected activation; while an isolated primary is up the
  browser-launched secondary skips its pending-callback file (it would land in the owner's folder; the kernel object
  `Local\CoreVideoPro.IsolatedPrimary` tells it). Fix round 4: the protocol is registered by hand as `"exe" "%1"`, so
  that hand-over arrives as a Launch activation; the running app reads the callback from the activation's own arguments
  (after the pending file, so a normal user's path is unchanged) and handles each callback once. Only the drill's app
  raises the marker (`COREVIDEO_OUTPUTS_DRILL=1`, set by this script alone, never by `--verify-*` probes), and while it is
  up the browser-launched copy writes its log to `%TEMP%\CoreVideoPro-drill-signin-callback`, not the owner's
  `launch.log`. `-SignInZoom` succeeds only if this run changed the drill's token file (last-write time and SHA-256
  compared before and after) and it now holds a refresh token; an unchanged file fails with the step to retry. A meeting run without a usable drill sign-in (missing, or the `{}`
  the app leaves after Zoom refuses a refresh) refuses before launch with one sentence naming `-SignInZoom`; a join the
  app refuses fails the run with the same step. A local run names no token and needs none;
- **The drill's CoreVideo account (platform phase 2, Task 12).** A licence build (its shell honours both
  `COREVIDEO_ACCOUNT_DIR` and `COREVIDEO_PLATFORM_HTTP_PROXY`; `Test-DrillLicenceSupport`) decides its licence at launch
  ([`cvp-licence.md`](../reference/cvp-licence.md) P4), so the drill runs it on its **own** signed-in account, never the
  owner's: `-AccountFolder`, default `%LOCALAPPDATA%\CoreVideoPro-drill-account`, named in `COREVIDEO_ACCOUNT_DIR`. Like
  the Zoom token it persists across runs, lives outside any evidence folder (it holds a DPAPI-protected refresh
  credential) and is renewed in place by the app. The drill refuses an account folder that is the owner's
  `%LOCALAPPDATA%\CoreVideoPro`, inside it or holding it, or that overlaps the evidence folder (`Test-DrillAccountFolder`,
  also applied to the launch environment by `Test-DrillOwnerDataIsolation`). Fix round 1: it takes only a local drive path
  (`\\?\`, `\\.\` and UNC spellings such as `\\localhost\C$\…` are refused outright) and compares canonical paths: the
  deepest existing ancestor of each side is resolved with `GetFinalPathNameByHandle` (junctions and symbolic links on the
  folder or any ancestor) and `GetLongPathName` (8.3 names such as `WALLA~1`), the part that does not exist yet is
  appended, and the comparison ignores case with a trailing separator (`Resolve-DrillCanonicalPath`). A side that exists but cannot be resolved (the account, the owner's folder or the evidence folder) is a problem, never compared as unresolved text. `COREVIDEO_PLATFORM_URL` and
  `COREVIDEO_ENROLMENT_TOKEN` are cleared for the launch and never set: a release build starts only on the production
  origin (ruling C1), and a drill never enrols a machine. **One-time step, run by the owner:**
  `scripts\qa\outputs-drill.ps1 -SignInCoreVideo -InstallRoot <staged licence build> [-Out D:\CoreVideo-QA\drills\corevideo-signin]`
  opens the isolated app in a normal window on that folder (profile under `<Out>\profile`); the launch gate shows
  `Sign in to CoreVideo`; approve this PC at `manage.corevideo.io/activate` (choose `Start trial` on a seatless org),
  then close the app. It succeeds only if `account.json` changed in this run and now holds a production-origin lease and
  a stored credential with no sign-out reason; its record (org, origin, the sign-in kind `device` or `enrolment` (never the raw `signed_in_by`: evidence folders
  get shared), the owner's crashes check; no secret) is
  `<Out>\corevideo-signin.json`. An already usable account is left alone. A run on a licence build without a usable
  account (none, signed out, another origin, no lease) refuses before launch with one sentence naming
  `-SignInCoreVideo` (`Get-DrillCoreVideoSignInNeeded`). An install that predates the licence honours neither variable
  and needs no account; one that honours only one is refused. A licence build's run records the `account` node at the
  start (`account-start.json`: `tier`, `runningTier`, the core's `watermark`, `enforcement`). A licence build whose
  `enforcement` is not `enforced` fails the run, named (`Get-DrillLicenceEnforcementProblem`; landing L3 I-2: a dev build
  carries the same account variables, so only the app's own node proves enforcement). The watermark verdict (landing L3
  I-1, `Get-DrillWatermarkInputs`, `Get-DrillWatermarkSection`) covers every output the owner ruled carries the mark: the
  core's `on` means every frame read must be `marked`, `off` means `clean`. After the judge it reads every 60th frame of
  every recording, ISO and the stream capture, and NDI Program's sampled capture (`watermark-verdict.json`), and the NDI
  key's sampled capture with `--key` (`watermark-verdict-key.json`); with `-GraphicsFtb` both NDI receivers run
  `ndi-receive.py --watermark-every N` (about 60 frames per capture, at most one a second, `<source>.watermark.bgra`). The
  virtual camera (and so the Zoom send) is read from its mapping (`Get-DrillVcamMappingPath`, read-only) 10 times 1 s apart,
  30 s into the measured interval while the OS camera receiver takes frames (`os-camera\watermark-vcam.json`). The section
  (`licence-verdict.json`, and one log line) is `PASS` only when all five outputs were judged and passed, `FAIL` when any
  failed, and otherwise `NOT JUDGED`, naming each output it could not read (`-SkipStream`, `-SkipVirtualCamera`, no
  `-GraphicsFtb`); `FAIL`, `NOT JUDGED` and a core that reported neither `on` nor `off` all fail the run. A full licence
  pass therefore needs the stream, the camera (`-CameraReceiver`) and `-GraphicsFtb`;
- before anything starts, the drill refuses when the installed shell does not contain every override name it relies on
  (`Test-DrillIsolationSupport`, including `COREVIDEO_APP_DATA_DIR`, and `COREVIDEO_ZOOM_TOKEN_PATH` for `-RemoteIds`;
  an older build would fall back to the owner's folder), and when any path in the launch environment is not absolute,
  lands outside the evidence folder or overlaps the owner's folder; the drill's token may sit outside the evidence
  folder but never in the owner's `CoreVideoPro` or roaming folder (`Test-DrillOwnerDataIsolation`, the same rule as the
  acceptance probe's `OwnerDataGuard`).

**The one thing the drill cannot redirect: Windows crash dumps.** The installer's WER LocalDumps key names
`%LOCALAPPDATA%\CoreVideoPro\crashes` (REG_EXPAND_SZ), which WerFault very likely expands in the user's own
environment rather than the drill's (unverified). So if the shell, core or engine crashes during a run, Windows likely
writes the dump into the owner's `crashes` folder. The drill lists that folder (metadata only: name, size, time) before
the launch and again after the app exits, or after the 10-minute wait if it did not; `drill.json` `ownerCrashCheck`
records `unchanged` or the added/changed entries with "OWNER FOLDER CHANGED", plus `appExited` (false means the second
listing was taken with the app still running, so a later crash is not covered), and the log and console say so in red.
`-SignInZoom` takes the same before/after listing and writes it to `<credential folder>\signin-<time>\signin.json`. Nothing is ever deleted; the owner decides. The drill-run app's own crash scan looks
only at its profile's `crashes` folder, so it does not offer the owner's dumps either.

Outside `%LOCALAPPDATA%\CoreVideoPro`: the drill reads the registered camera's serve log in `C:\ProgramData\CoreVideoPro`
(as before). Zoom, the registered virtual camera and NDI use their real paths, which need no owner file. An output that
cannot run isolated is reported NOT JUDGED with the reason rather than touching owner files; today every output runs
isolated. The cost of the rule: the drill exercises a fresh-profile app, not the owner's exact settings.

| Parameter | Default | Notes |
|---|---|---|
| `-InstallRoot` | target of the Start-menu "CoreVideo Pro" shortcut | folder holding `StartCoreVideo.cmd` |
| `-Seconds` | 1800 | measured interval, 60 to 7200 |
| `-Out` | `D:\CoreVideo-QA\drills\<timestamp>` | must be on D: and empty |
| `-RemoteIds` | none | Zoom participant ids (up to 8, slots 1-5,7-9), recorded as ISOs; needs `-MeetingUrl` |
| `-WebcamSourceId` | none; required unless `-NoWebcam` | the drill runs on a fresh profile, so it no longer reads the owner's preferences to find the webcam |
| `-NoWebcam` | off | run without the webcam (camera rig off the bench): Program is the single-route `intro` scene with the staged motion clip (`-MediaClip`), no screen is captured, a local-only run has no ISO, and the summary carries `Webcam source  NOT EXERCISED`; excludes `-WebcamSourceId` |
| `-MediaClip` | none (required with `-NoWebcam`) | a 1920x1080 H.264 clip at exactly 60 fps that outlasts `45 + Seconds + 55 + 360` s; `scripts\qa\outputs-drill-clip.ps1` makes one. Staged as `<Out>\profile\LocalAppData\CoreVideoPro\media\qa\outputs-drill-motion.mp4` (the isolated media bin, `COREVIDEO_MEDIA_BIN_DIR`) before launch and removed after |
| `-CameraReceiver` | `native\build-dev\corevideo-shared-camera-receiver.exe` | build target `corevideo-shared-camera-receiver`; it is not in the installer |
| `-SkipStream`, `-SkipVirtualCamera` | off | see below: skipping the camera means the run cannot PASS |
| `-ProbeMaxSessions` | unset | 1..16; sets `COREVIDEO_ENCODER_PROBE_MAX_SESSIONS` for the launch (discovery depth only) to force a software-ISO spill; recorded in `drill.json` and the workload line |
| `-GraphicsFtb` | off | graphics 1.3.0: a title on air and Fade to black, judged per frame on every output, plus NDI Program as an output; needs `-Seconds 120` or more, numpy and the NDI runtime. See the `-GraphicsFtb` section below |
| `-CanvasResolution`, `-StreamRenderResolution`, `-RecordingRenderResolution` | 1920x1080 each | #1612 mismatch configurations (1280x720, 1920x1080, 2560x1440, 3840x2160). Patched into the isolated preferences; each output is judged at its own size with its counter scaled from the canvas, and a **Render sizes** row fails the run on any problem. See the section below |
| `-SignInZoom` | off | one-time: opens the isolated app so the owner signs the drill in to Zoom by hand, saves it to the drill's credential file, starts no output and exits; required once before any `-RemoteIds` run (see Owner data) |
| `-ZoomCredentialFolder` | `D:\CoreVideo-QA\drill-credentials` | where the drill keeps its own Zoom sign-in (`zoom-oauth.json`); never the owner's folder |

Local-only runs never call `transport.engine.set`: the capture engine is the
Zoom media engine and the control is refused (HTTP 422) outside a meeting, while
webcam and screen capture route to Program without it. The drill also refuses,
before any output starts, when the `-WebcamSourceId` is not in the app's
capture-device list (unplugged or renamed), naming the UVC devices it did see.
A refused `/invoke` is reported with the action, its arguments and the router's
reason text.

Without `-RemoteIds` the drill uses local sources only: webcam and screen
capture in Program (scene `speaker-slides`), the webcam as the only ISO, and
the verdict says so. With `-NoWebcam` (added 2026-10-26, when the owner's
camera rig was off the bench and the profile's HD60 S+ had no device) Program
is a synthetic 1080p60 motion clip alone, cued through the catalog's
single-route `intro` scene (layout host-focus, route `intro-1`), the device
check is skipped, no screen is captured, and a local-only run records no ISO at
all, since a media clip carries no QA ISO identity; the preferences patch then
turns ISO recording off rather than arming an empty list.

**Why a clip and not the screen (owner ruling 2026-10-30).** The first
complete stamps-on run (2026-10-30, 30 min) routed `capture:screen:0`, which
is the owner's portrait secondary monitor. Screen capture is event-driven: the
display was dark and static, the core marked the source `stalled` after one
frame, Program carried that held black frame for 32 minutes (the three output
rows still passed, 108034/108034 each, as counted holds), and the drill's
progress rule failed from the first sample. Earlier runs had captured the live
desktop into the evidence. The media bin (`MediaBinClassifier.cs`) is a folder
scan of the media root at app start (the drill's isolated one, `COREVIDEO_MEDIA_BIN_DIR`), its asset id is
`media-` + the first 12 hex of SHA-256 over the forward-slash relative path, and
there is no control-API import; so the drill copies the clip to
`media\qa\outputs-drill-motion.mp4` before launch (asset `media-63a585ec7312`),
assigns `media:media-63a585ec7312` to slot 6, and deletes the copy after the app
exits. A bin clip plays once from Take and then holds its last frame as
`ended` (only a scene background loops), so the clip must outlast the run; the
drill refuses a short, non-1080p60 or non-H.264 clip with ffprobe before it
touches anything, readiness requires the clip's `mediaSources[]` transport to
be `live` on Program, and an `ended` transport aborts the collection. The
drill's `input.assign` calls persist into the isolated profile's roster
(`COREVIDEO_SHOW_INPUT_ROSTER_DIR`), never the owner's. Cueing `speaker-slides` with its webcam route null is
accepted, but the shell sends that route with mode `none`, the core logs
"unsupported mode none" and marks Program health degraded, and readiness
("Program source admissions not ready") never passes; the 2026-10-28 live run
spent its 300 s on that, so the empty-route form is not used.

The camera serving proof (`camera-serving-identity.json`: the installed DLL's
"Serving module path" line and a later `[vcam-delivery-v2]` line of that pid
with `historyReads > 0`) is built by `Get-DrillCameraServingProof` from plain
strings. The 2026-10-29 and 2026-10-30 live runs wedged right after "Outputs
ready" with outputs left live and one core at 100 %: the proof record held the
lines as `Get-Content` returned them, with their provider note properties
(`PSDrive`, `PSProvider`, ...), and `ConvertTo-Json -Depth 8` walked that object
graph without returning. The script now casts the tail to `[string[]]` and the
function returns strings; a unit check serializes a proof built from
`Get-Content` lines in under 5 s. Found with `Set-PSDebug -Trace 1` scoped to
the loop in a diagnostic copy of the script; a non-invasive `cdb -pv` stack of
the host had not reached the pipeline thread. `drill.json` carries `webcamExercised: false` and a null
`webcamSourceId`, the verdict gets `notExercised: ["Webcam source"]`, and the
summary prints `Webcam source  NOT EXERCISED` under the output rows. The
outputs are still judged with zero tolerance; the line says only that UVC
capture was not on the bench, so such a run is not evidence about the webcam. Screen capture carries no QA ISO identity stamp (only Zoom
and UVC sources call `traceQaIsoArrival`), so it is never ISO-recorded here.
With a webcam, media sources are not part of the workload.

## What it does

1. Refuses if `CoreVideoPro.WinUI`, `corevideo-native` or `corevideo-zoom-engine`
   is running, or anything answers on port 8011. Refuses when the installed
   shell cannot be isolated, or when no `-WebcamSourceId` is given without
   `-NoWebcam` (see "Owner data" above).
2. Creates `<Out>\profile` from the template and checks that every path in the
   launch environment stays inside the evidence folder.
3. Patches the isolated preferences: `RecordingTargetFolder` = `<Out>\recordings`, the ISO
   selection, RTMP **off**, the OH Framer **off** (`VirtualCameraFramerEnabled`:
   its frame graphic covers the edge identity pattern, so a framer-on profile
   makes every camera frame undecodable; 2026-11-12), SRT caller to
   `127.0.0.1:<free UDP port>`. Every
   value is written with the app model's JSON type (`StreamSrtPort` is a
   *string*). A patch that changes the JSON kind of any existing value is
   refused, because the app would reject the whole file and silently fall back
   to its `.bak`.
4. Starts the loopback SRT listener (ffmpeg, `stream-received.ts`) right after
   choosing the port. Then it launches `StartCoreVideo.cmd`. The drill runs at
   Normal priority for the whole live phase, so the app, the sink and the
   camera receiver all start at Normal; each one's priority is checked and
   recorded. The launch sets the isolated profile's variables,
   `COREVIDEO_QA_ISO_COUNTER=1`,
   `COREVIDEO_QA_PROGRAM_COUNTER=1` and a delivery trace (`all` stages) at
   `<Out>\arrival-trace.bin`. The trace path is fixed at launch. These
   counters change output pixels: use them for QA runs only, never a show.
5. Once the control API answers, re-reads the isolated preferences and **refuses to
   start any output** unless the patch is still there with the same types
   (`preferences-applied.json`). Readiness also fails hard if the recording
   writes outside `<Out>\recordings` or any RTMP sender appears.
6. Through the control API only: joins the meeting (remote mode), turns
   automation off, assigns inputs, verifies the planned scene is on the rail,
   cues and takes the scene, and starts record and stream. Both Program scenes
   the drill cues (`speaker-slides`, and `intro` with `-NoWebcam`) are catalog
   scenes, and since #1070 the operator can delete any catalog scene and the
   deletion persists in the profile. So before `scene.cueWithRoutes` the drill
   reads `scene.list`; when the planned scene is missing it invokes
   `scene.restoreStarters` once (re-seeds the missing catalog scenes at their
   catalog position with starter routes, so the `<scene>-1` / `-2` route ids
   the plan names exist again), re-reads the rail, and refuses to start any
   output if the scene is still absent. A restore is logged and recorded in the
   `notes` of `drill.json`; it never reaches the owner's profile, because the
   app runs on the isolated one. An installed app that predates
   `scene.list` (HTTP 400 "Unknown action") skips the check with a logged note
   and relies on `scene.cueWithRoutes` refusing an unknown scene. It then waits
   until every check has held for 30 s (300 s cap).
   The checks are remotes at 1920x1080, captures ingesting, every ISO writing,
   Program source admissions consistent, and one stream sender delivering at
   55 fps or more with no retry and no warnings. The sink must also have
   received bytes.
7. Enables the virtual camera and the independent OS camera receiver, and
   proves that the registered camera serves the installed DLL
   (`vcam-serve.log`). It settles for 45 s, then measures for `-Seconds`. Every
   second it checks invariants: a core restart, stopped recording, changed
   Program sources, an RTMP sender, or a dead sink or receiver aborts the run
   as FAIL. It also accumulates the throughout-assertions of the reference
   `Collect-Identity.ps1` into `measurement.json`:
   - `programEncoderHardwareThroughout`: Program's MEASURED
     `recording.encoder.encoderPath` is `hardware` on every sample (gating; owner
     ruling D8: Program on software is a FAIL for RC). The path is read back from
     the encoder MFT the Program writer instantiated, never inferred from the
     hardware request (`hardwareRequested`); absent fails.
   - `hardwareEncodersThroughout`: Program and every ISO on hardware. **Recorded
     as a fact only, never gating** (#935, D8): an ISO on the software encoder
     is a note. `encoderPlacement` lists each ISO's MEASURED `encoderPath`
     values (`not reported` until its writer began) and whether it changed.
   - `remotes1080Throughout`: every remote live at 1920x1080.
   - `sourceProgressThroughout`: every capture at 1920x1080 or larger, with frames advancing within 2 s.
   - `programSourcesAdmittedThroughout`.
   - `streamHealthyThroughout`.

   It also measures, once per second and supplementary only (it explains a
   FAIL, never causes one), `encoderCost`: the installed core process CPU %
   normalized to logical processors (mean and peak), and for each software ISO
   its `isoIndex`, mean and peak-interval encode work per frame
   (`videoWorkUs / muxVideoFrameCount`), `frameRate`, and `droppedFrames` at
   start and end. A value that could not be measured is null, never 0.
8. **Shutdown, in a `finally` that also runs on Ctrl-C:**
   - Stops in `Collect-Identity` order: stream, then record. It waits up to
     90 s for the recording to finalize.
   - The stream stops alone and first, the operator's way. `transport.stream.set false` is the
     Stream button's own path (`TransportCoordinator.SetStreamingAsync`, a graceful stop: drain,
     and on SRT the #1707 hold for the receiver). The drill waits up to 15 s for the sender's stop
     record (`lastStop`: units written, drain, `holdMs`, FFmpeg flush, `stopMs`) and keeps it in
     `stream-stop.json` before the recording stops. If no record arrives, `stream-stop.json` reads
     `stopped: false` and the drill logs a warning. It is not a stop problem, so it never writes
     `collection-failure.json` (which would make every row NOT JUDGED); the judge's note is its only effect.
   - The SRT sink is never killed early. Its FFmpeg ends by itself at EOF when the sender closes
     the connection. Only a sink still running 20 s after the stop is ended, and
     `srt-sink-stopped.json` records `exitedAtEof`, `killed`, `exitCode` and `waitedMs`.
   - The judge turns these into notes, never excuses: an SRT stop that held 0 ms, a stop that did
     not flush cleanly, no stop record, or a sink that had to be ended. Any of these can cut the
     receiver's last picture short (an `invalid` frame at the end of the stream).
   - Then the trace stop event, the virtual camera off, the engine off, and the
     trace finalize. It leaves the meeting.
   - It waits until the shell's close guard would have nothing to ask: not
     recording, not streaming, engine off, recording lifecycle settled, no
     live sender.
   - Only then it sends WM_CLOSE. If outputs are still live it does **not**
     send WM_CLOSE, because that would raise the "Stop outputs and close?"
     prompt and activate the window.
   - It waits up to 10 min for the app to exit. Nothing of the owner's is
     restored, because nothing was touched: the backup, the
     `preferences-restore-pending.json` file and exit code 3 are gone.
9. Judges offline with `scripts/qa/outputs-drill-judge.py`.

## Verdict

`<Out>\verdict.json` and `<Out>\summary.txt` have one line per output, with
identities expected / decoded / missing / repeated and one of these statuses:

- **PASS** or **FAIL**.
- **UNBOUNDED**: clean over the whole file, but no OS camera interval bounded it.
- **NOT JUDGED**: the judge could not run; the reason is given.

The overall verdict is PASS only when every enabled output is PASS (zero
missing, repeated, reordered or invalid identities inside the camera-bounded
interval) **and** every gating throughout-assertion held. NOT JUDGED and UNBOUNDED
never count as PASS. **Encoder placement is reported, never gated; a run fails
only on measured loss** (#935): an ISO on the software encoder keeps its row's
PASS/FAIL from `iso-pixel-verdict.py` alone, its summary row gets
` encoder=software`, and a note gives its measured cost ("ISO-n <source> on
software encoder: mean X ms of Y ms per frame, peak interval Z ms, dropped
frames a -> b, core CPU mean m % / peak p %", with "not measured" for anything
absent). Program on the software encoder fails through
`programEncoderHardwareThroughout`. A required flag missing from
`measurement.json` (`programEncoderHardwareThroughout`, `remotes1080Throughout`,
`sourceProgressThroughout`, `programSourcesAdmittedThroughout`) fails as
"(not recorded)". The verdict schema is `outputs-drill-verdict-v3`; evidence
judged as v2 failed on `hardwareEncodersThroughout` and lacks the Program flag,
so never compare the two. With `-SkipVirtualCamera`, Program and stream can only be
UNBOUNDED, so such a run reports counts but can never PASS. The reference
harness refused to judge Program without the camera bound.

| Output | Judge (unchanged) | Expected identities |
|---|---|---|
| Program recording | `recording-pixel-verdict.py`, gated on `program-source-admission-capture.mjs` | Program counter range seen by the OS camera inside the interval |
| each ISO | `iso-pixel-verdict.py` | source arrivals offered in the trace (stage 11) inside the interval |
| OS virtual camera | `camera-pixel-receiver.mjs` | receiver samples bracketing the interval |
| Stream | `recording-pixel-verdict.py` on `stream-received.ts` | same range as Program |

Program GPU deadlines (`delivery-trace.py --require-program-deadlines`) are
printed as supplementary evidence only, outside the overall verdict.
`iso-pixel-verdict.py` gained additive `missing`/`repeated` counts for the
summary (#443), and #1030 extended its pass rule as follows.
**Held frames (#1030):** a repeat is excused only when it repeats the immediately preceding picture at least 1 s (minus one frame period, the median packet interval clamped to 1/frameRate) after it AND the excused count equals that ISO's `heldFrames` in the finalized recording snapshot; the close-time tail hold is excused only as the file's last frame repeating the one before it when that ISO's `tailFrames` is 1 (a stall that runs through Stop); any other repeat fails, and an excused stall is reported on the row as `held=N, source stalled` with the longest arrival gap. The summary's `repeated=` column excludes excused repeats by design. Accepted narrow hole: a stale-stamped duplicate from upstream that lands in a hold's slot is pixel-identical to the hold, so it passes as that hold. A source stall by itself never counted as missing: the ISO judge expects only arrivals the trace OFFERED, so a stall (no arrivals) passed before held frames existed and still does (pinned by `test_iso_pixels.test_a_source_stall_without_holds_loses_no_arrival`); the stall shows in `coverage.maximumSourceArrivalGapMs`.

## `-GraphicsFtb`: a graphic on air and Fade to black

Graphics 1.3.0 Task 6.5. The owner ruled on 2026-11-30 that "the fade to black needs to be over everything".
`-GraphicsFtb` adds a graphic and Fade to black (FTB) to the normal drill and judges them per frame on every output.
The judges are `scripts/qa/ndi-receive.py` and `scripts/qa/graphics-ftb-verdict.py` from Task 6.4, and the
intervals format is defined in the verdict script's header.

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\qa\outputs-drill.ps1 -Seconds 300 -GraphicsFtb
```

**Before launch.** The drill refuses to start without three things:
- the installed `packs\news-signal\templates\lower-third.json`;
- the NDI runtime (`NDI_RUNTIME_DIR_V6` or `_V5`);
- numpy for the receiver.

It also needs `-Seconds 120` or more.

It then writes `<Out>\graphics\drill-show.json` (schema 3) with two rows:
- `drill-title`: a Title row on `news-signal-lower-third`, pinned to the installed template version, with the text
  "Outputs drill";
- `drill-tile-names`: a Tile names row with no scene tie.

`COREVIDEO_GRAPHICS_DOCUMENT_PATH` and `COREVIDEO_GRAPHICS_ASSET_ROOT` point at `<Out>\graphics` for the launch only
(without `-GraphicsFtb` they point into the isolated profile).
`Get-DrillLaunchEnvironment` builds the launch variables. `Invoke-DrillWithEnvironment` clears them, sets them,
starts the app and puts every one back as soon as the app is found, also when the launch throws. So the owner's
graphics document is never read or written.

The timeline toggles only the title. The Tile names row stays hidden. While the lower third is on air it would be
suspended ("Lower third hides tile names"), and a toggle on a suspended group shows it instead of hiding it. Every
drill instance (`playlist-drill-*`) still counts for the Hide check, so a plate that appeared by itself would show on
the key and fail it.

The usual safety rules are unchanged:
- the drill refuses to start while the app runs;
- it launches detached through `StartCoreVideo.cmd`;
- it runs on the isolated profile, so `transport.ndi.set` persists into the drill's preferences, never the owner's;
- it never passes a `Get-Content` line to `ConvertTo-Json`. The JSON files are written from values the drill built
  (`Write-DrillJsonFile`, UTF-8 without a BOM).

**Outputs.** After the Take and before Record, the drill turns on `transport.ndi.set true` and
`transport.ndi.graphicsKey.set true`. The NDI senders then share `outputSenderSession` with the stream:
- the stream checks run on the other senders (`Get-DrillStreamProblems -ExcludeDestinations ndi,ndi-graphics`), and
  exactly one of them must be `live` (never looser than the session's `activeSenderCount`). Without `-GraphicsFtb`
  the check is unchanged.
- readiness and the gating `ndiHealthyThroughout` flag require both NDI senders `live` with frames sent;
- the Program sender's `runtimeDetail` must carry `video=program-` (never the preview thumbnail);
- the key sender's `runtimeDetail` must carry `video=graphics-key-bgra`.

At shutdown the drill sends FTB off, then the key off, then NDI off, before the close-guard wait.

**Captures.** After "Outputs ready", and **before** the OS camera receiver starts, the drill finds the two NDI sources
and starts one capture for each. That way a slow NDI setup cannot eat into the camera receiver's fixed duration
(review I1).
- **Names.** The program names come from each sender's `runtimeDetail program="..."`. `ndi-find.py` then finds
  `<COMPUTERNAME> (<name>)`, or the one source whose machine part starts with this host's name.
- **Captures.** Each `ndi-receive.py` runs for `Get-DrillNdiCaptureSeconds` = 45 + `Seconds` + 20 + 125 s: the settle,
  the whole measured interval (which holds the timeline, since `Seconds` >= 120), a 20 s tail and the setup allowance.
  That is 310 s at the minimum and scales with `-Seconds`, so NDI Program is judged over the same run as the other
  outputs. The captures write per-frame summaries, never raw frames. Capture never waits for a summary (#1689): the
  capture loop copies the packed pixels, frees the NDI frame and hands the frame to a pool of summary threads
  (`--workers`, default up to 6); lines are written in capture order, with at most 16 frames waiting. Summarising a
  3840x2160 key frame on the capture thread took about 38 ms, so the key capture dropped 2,704 frames in the 4K part
  of a forced-stall drill, and the CPU it took cost the Program capture frames too. The 125 s allowance covers the
  setup that follows the captures:
  - their own first-frame waits (2 x 20 s);
  - the camera's device discovery (20 s);
  - the camera's first frame and serving proof (35 s);
  - 30 s for each receiver's own start.

  Each capture must deliver a first frame within 20 s, or the run stops before any graphic goes on air.
- **Coverage check.** Just before the collection loop, and so before any graphics action on Program, the drill checks
  every receiver (`Get-DrillReceiverCoverageProblems`, written to `receiver-coverage.json`):
  - each NDI capture and the camera receiver must end at least 10 s after the latest possible end of the graphics
    timeline: settle + Hide + its 0.5 s transition + the 5 s step poll;
  - the camera must also end at least 10 s after the measured interval;
  - the planned end is the receiver's start (taken before `Start-Process`) plus its duration, which is a lower bound.

  If any receiver falls short, the run aborts with each receiver's shortfall named. The collection loop waits for
  every receiver and gives up only 60 s after the latest planned end of any of them (`Get-DrillCollectionDeadlineUtc`),
  never earlier than the original 45 + `Seconds` + 55 + 60 s. So a run that finished cleanly is never thrown away while
  its last NDI capture is still running.
- **The title's box.** The key receiver gets `--bounds <Out>\graphics\key-bounds.json`. `intervals.json` is written
  after the timeline, so the receiver cannot read it.
- **Where the box comes from.** It is the installed template's `bounds` and `defaultPlacement`, placed by the core's
  own rule (`GraphicsInstances::revisionRect`) at the Program size read from `programFrame.width/height`. That gives
  `{x 96, y 920, width 1080, height 96}` at 1920x1080.
- **Evidence.** The paths and pids go to `graphics\captures.json`, and the exit codes to
  `graphics\ndi-receivers.json`.
- **NDI Program identities.** The NDI Program capture now records `qaIdentity` per frame. That is the Program QA
  counter read at rows 16 and height-16, by the same rule as `recording-pixel-verdict.py`.

**Timeline.** It is counted from the start of the measured interval, after the 45 s settle:
- +10 s: `graphics.row.toggle [drill-title]`;
- +40 s: `transport.ftb.set true`, which the shell always sends with `durationMs` 300;
- +70 s: `transport.ftb.set false`;
- +100 s: the title is hidden with the same toggle, refused if the title is not on Program.

For each action the drill reads `programFrame.frameNumber` just before sending it. It then polls the snapshot every
20 ms, for 5 s at most, for:
- Show: the title's `firstDrawSubmittedFrame`;
- FTB on: the first snapshot with the fade under way, and the first reading `programBlackoutOpacity` 1;
- FTB off: the first snapshot with the fade back under way;
- FTB on and off also record `changeFrame`, the core's `programBlackoutChangeFrame` (the first Program frame
  rendered after the change). When present the edge sits exactly there and the fade is placed from it with the fixed
  300 ms ramp: `frameBefore` comes from a published snapshot up to about 260 ms old (#1703 drill), so an edge there
  sat up to 0.3 s early and FTB off read as black past its transition;
- Hide: the first snapshot with no `playlist-drill-*` instance on Program. `exiting` counts as on Program, so this
  is the end of the exit. It also records the last snapshot with the title on air and not yet `exiting`
  (`lastOnAirFrame`, #1689): the exit starts after that frame. Before sending the Hide it records the title's
  published exit (`exitMs`, from `programExitMs`), and while the exit runs the Program frame the core first drew it on
  (`exitStartFrame`, from `programExitStartFrame`): the Hide edge sits exactly on that frame, so the request's own
  round trip (about 0.4 s in the #1703 drill) is not part of the window and no slack is added for it.

Each step blocks the 1 Hz collection loop for up to 5 s, so `samples.ndjson` thins at those four moments. Progress ages
use elapsed time, so this never causes a false failure.

Each action's wall time and frame numbers go to `graphics\intervals.json` under `actions`.

**intervals.json** (`New-DrillFtbIntervals`). Times are on the compositor's frame clock: second = frame number / fps,
the clock of `programFrame.timestampMs`. Window edges sit on half frames. A snapshot frame can trail the rendered frame
by up to the Program buffer plus one tick, so every bound read from a snapshot is widened by 4 frames on the unsafe side.
- `edges`: one each for Show, FTB on, FTB off and Hide.
- `transitions`: one transition starting at each edge, over a judged span of about 90 s. Show, FTB on and FTB off use
  the verdict's fixed 0.5 s cap. Hide uses the title's own exit when the core publishes it (`programExitMs`, read
  from the snapshot just before the Hide; `docs/reference/volt-native-instances.md`): that exit plus 0.25 s
  (`EXIT_MARGIN_SECONDS`: the snapshot trails the render by up to 4 frames each side, plus the request's latency),
  never under 0.5 s, carried as `publishedExitMs`. A published exit over 2 s is never clamped and never passed on: it
  is a plan problem on the Hide alone ("published exit 3000 ms exceeds the 2 s drill cap"), so only the key row is
  NOT JUDGED and every other row is still judged. The verdict allows that transition exactly
  that length and no more. A layered lower third exits in about 0.75 s, layer by layer; the fixed 0.5 s cap read
  the tail of that exit as alpha with no graphic on air, so the key could not be judged. Alpha after the published
  exit plus its margin is still a failure, and an exit seen gone later than that is a plan problem (NOT JUDGED).
- `graphicOn`: [Show, FTB on) and [FTB off, Hide), each with the title's box. The Show edge is the title's first composed
  frame. The Hide edge is `lastOnAirFrame` when it is later than the frame read before the request (#1689): the
  request's round trip through the shell took about 0.5 s in the forced-stall drill, so an edge at the request put
  the whole 200 ms exit past its 0.5 s transition and the key could not be judged.
- `ftbSteady`: from 300 ms after the frame where the opacity read 1 (plus the margin) to the last frame rendered before
  FTB off was sent.
- `outputs[].fps`: `<programFrame.fps>/1`. The core's output rate is an integer, and the NDI senders declare `fps*1000/1000`.
- `offsets`: left empty here. The judge fills them in from each output's own pixels (below).
- `planProblems`: filled when a fade or exit cannot be proven to fit its 0.5 s transition, or an observation is missing.
  The judge then holds the key NOT JUDGED, unless the key failed inside an FTB-steady window, which no transition
  touches. A window that cannot be built leaves the verdict nothing to judge, which is NOT JUDGED too.

**Judging** (`outputs-drill-judge.py`, offline).
- **NDI Program** is an output row judged by its QA counter with zero tolerance, like the stream. Any invalid, repeated,
  missing or reordered identity FAILs. It is NOT JUDGED when:
  - the capture dropped a frame or did not complete;
  - the capture does not span the whole graphics timeline.

  This row reads only the counters (`qaIdentity`) of the full-run capture. It never uses a clock fit, so a sender stall
  or clock drift cannot touch it. The judge loads every capture row into memory: about 120 k rows per capture for a
  30-minute run.
- **Placing each output on the frame clock.** The offset comes from the output's own counter:
  - NDI Program: the median of identity / fps - NDI **timecode**, **over the graphics timeline span only**
    (`fit_span`, fix round 3): from the first edge minus 5 s to the last window end plus 5 s. Since #1688 the core
    stamps each NDI frame's timecode with the frame's own media-clock time in UTC (`NdiOutputSenderAdapter.cpp`).
    libNDI's receive-side `timestamp` is the moment the frame was sent, so frames sent late after a stall sat 66-70 ms
    off the frame clock and the FTB NDI rows could not be judged (#1689); it is never used to place a frame. A fit over
    the whole run would also carry the media clock's rate drift against UTC, so it is never used;
  - the key: the same offset, once every key timecode is shown to be one of NDI Program's frame timecodes
    (`key_on_program_frames`; the key carries its fill frame's timecode). A key stamped otherwise is NOT JUDGED,
    with the count named;
  - the Program recording and the stream: the first 120 frames' identity / fps - presentation time.

  If any fitted frame deviates by more than half a frame (8.33 ms at 60 fps; never widened), that output is NOT JUDGED,
  and the reason names the frame. For NDI that means the FTB NDI Program and FTB NDI key rows. A stall inside the span
  therefore holds both rows; a stall outside it does not matter.
- **The verdict.** `graphics-ftb-verdict.py` then judges, from `judges\ftb-intervals.json`, the recording, the stream,
  NDI Program and the key. Each gets an `FTB <output>` row.
- **The virtual camera: SAMPLED, not full-frame** (coordinator ruling, fix round 0). No full-frame capture of the
  virtual camera exists. Instead the drill starts `corevideo-shared-camera-receiver` with its existing
  `--picture-points <Out>\os-camera\picture-points.txt` option, which records the delivered NV12 luma at those points
  of every frame. The receiver takes at most 256 points.
  - **The points** (`New-DrillVcamSamplePoints`): a 24 x 4 grid (96 points) inside the title's box at the vcam's
    1920x1080, the same box the key is judged in. Then a 16 x 10 grid across the frame outside the 32 px counter rows,
    256 in all. `graphics\vcam-sampling.json` keeps the box and the points.
  - **Placement.** Each frame is placed on the frame clock by its own QA counter (identity / fps), so no offset is
    needed.
  - **Rules** (`vcam_sampled_verdict`):
    - every sampled point in every FTB-steady frame must be Y <= 18, or the row FAILs;
    - the same coverage rules as the other outputs apply (the expected rate, no gap), or the row is NOT JUDGED;
    - in every graphic-on frame outside FTB-steady and the transitions, at least one in-box sample must be brighter
      than black, so a sampler that cannot see the graphic is NOT JUDGED, never PASS;
    - fewer than 64 samples in the box, or points other than the declared ones, are NOT JUDGED.
  - **The limit.** A leak that falls between the sampled points is not seen. That is why the row and the summary read
    `vcam: SAMPLED (N points, M in graphic box), not full-frame`.
  - **It counts.** A SAMPLED PASS counts toward the overall PASS.
- **Overall.** The overall PASS needs every FTB row and NDI Program to PASS.
- **Summary.** `summary.txt` prints each capture's `maxStepMs` and `minStepMs`. It also prints each output's frame
  clock: the span or frames it was fitted over, the frame count, the worst residual (`maxDeviationMs`) and, for NDI, the
  frame where that residual occurs. Read them on the first real capture for timestamp jitter.

**Not yet proven.** Task 7.2 runs `-GraphicsFtb` live, on the owner's go; it has not run. In particular these are
unverified:
- the NDI source names on the owner's network;
- the snapshot cadence, which decides whether the fades and the exit can be proven inside their 0.5 s transitions
  (`planProblems`);
- the sender timestamp jitter;
- the 125 s setup allowance (the coverage check refuses a run that exceeds it before any graphics action).

## Render-size mismatch configurations (#1612)

Every output scales from Program to its own render size (`docs/reference/canvas-and-output-sizes.md`). Run the
mismatches the incident needed:

```powershell
# The incident: a 1080p Program, a 4K stream, a 720p recording.
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\qa\outputs-drill.ps1 -Seconds 300 -NoWebcam -MediaClip <clip> -CanvasResolution 1920x1080 -StreamRenderResolution 3840x2160 -RecordingRenderResolution 1280x720
# The reverse: a 4K Program, a 1080p stream.
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\qa\outputs-drill.ps1 -Seconds 300 -NoWebcam -MediaClip <clip> -CanvasResolution 3840x2160 -StreamRenderResolution 1920x1080
```

- `drill.json` carries `renderSizes`; the judge decodes the Program recording and the stream at their render sizes with
  the counter scaled from the canvas width (`recording-pixel-verdict.py --program-width`).
- Every snapshot in the measured interval is checked (`Get-DrillRenderSizeProblems`): Program composed at the canvas, each
  stream sender encoding at the stream render size (`videoPicture.encodeWidth/Height`), no sender `videoPicture.state`
  `blank` and no `operatorAlerts.outputsWithoutPicture`. The first sighting of each problem goes to `render-sizes.json`
  and the drill log; any problem fails the **Render sizes** row.
- `-StreamCodec h264|hevc` and `-StreamMbps` set the stream's codec and target for these runs (the incident streamed
  HEVC GPU-direct). The drill's stream is the loopback SRT sink, so HEVC rides SRT/MPEG-TS, not E-RTMP: the GPU encoder
  and its Program-texture input are the same code; the FLV/E-RTMP muxer is not exercised here.
- `-LiveCanvasChange` (needs `-Seconds 180` or more) changes the canvas live through the control API (`output.canvas.set`)
  while every output runs: from the run's canvas to the other of 1080p/4K at +60 s of the measured interval and back at
  +120 s. Each switch's counters (Program frame and size, `programBuffer` incl. `liveResizes` / `retiringFramesTaken`,
  recording frames and held frames, each sender's frames and packets, the virtual camera's published/dropped frames)
  just before and every 50 ms for 3 s after go to `canvas-switches.json`; the recording and stream are decoded per frame
  under every canvas width the run used (`MultiCanvasDecoder`), so a held, dropped or black frame at a switch shows in
  their repeated / missing / invalid counts.
  Owner ruling #1038 (held frames pass when counted): the stream's judged-missing frames are excused only when each run
  of them lies inside a switch window (Program frame numbers just before the switch to 3 s after) and the misses in each
  window equal exactly the holds the sender counted there (`videoPicture.heldFrames`, before/after in
  `canvas-switches.json`); the row then reports `held=N` (`judges/stream-counted-holds.json`). #1684: the GPU
  encoder now encodes each held slot as an explicit repeat of the previous picture (a continuous frame grid), so a
  counted hold reads as N repeats followed by a jump of N identities; those repeats are excused with their misses when,
  in every window, repeats == misses == the sender's count (`heldRepeatsExcused`). #538 grid moves (coordinator decision
  2026-12-28): a move forward is a repeat with no missing identity after it and its move back a missing identity with no
  repeat before it (an absorbed picture); per window every repeat must equal the sender's counted holds and every such
  miss its counted absorbed pictures (`videoPicture.absorbedFrames`, `encoderAbsorbedFrames` in `canvas-switches.json`;
  `absorbedExcused`). A repeat run must stand in for exactly its missed identities or for none (the
  `apply_counted_repeats` run shape), so a stray duplicate and a separate drop are never excused together. Any other
  miss, any other repeat and any invalid frame still fails.
  #1674: a slot the Program buffer missed reaches every buffered output as a counted held repeat
  (`programBuffer.heldDeliveries`, in `canvas-switches.json`). For the Program recording, NDI Program and the OS virtual
  camera, a judged repeat is excused only when all of these hold:
  - it repeats the immediately preceding picture;
  - it lies inside a switch window;
  - it stands in for its slot's own counter identity, which never reached any output: a run of r repeats of p is
    followed by p + r + 1, and the r identities between are the missing ones it replaces;
  - the repeats in each window equal exactly the held deliveries counted there (`judges/program-counted-holds.json`).

  The missing identities a counted run replaced are excused with it (`heldReplacedMissing`). Any other repeat, any
  missing identity no counted repeat replaced (a hole), and any invalid frame still fails. Builds without the counter
  are never excused.

  **A refused excuse names its blocker.** Both excuses are all-or-nothing. When one is tried and refused, the
  verdict keeps its counts and gains `holdExcuseRefused {reason, frame, identity, window, ...}`. The row's reason ends
  `hold excuse refused: <reason> (frame=..., identity=...)`, where `frame` is the index of the decoded picture. Examples:
  - `invalid=1: only counted repeats and misses are excused (frame=24816)`: the stream's last picture was cut short.
  - `a repeat outside every live canvas switch window (frame=101, identity=200)`.
  - `window repeats 2 vs counted held deliveries 1 (window=190..250)`.
  - `excused 9 repeated / 9 missing, the output has 9 / 11`: two holes no counted hold replaced.
- **Format change (owner ruling 2026-12-29 23:05: "We can accept loss while we change formats that would be
  normal.")** After the counted-hold excuses, loss inside a live canvas-change window is accepted. The window runs from
  the change request to the snapshot after Program reached the new size (`canvas-switches.json` before/after Program
  frame, about 3 s). The row does not fail, and reads `format change: N lost (accepted)` (`, M held` when there were
  repeats).
  - The judge records `formatChangeLost` / `formatChangeRepeats` / `formatChangeWindows`. A refused hold excuse is kept
    as `formatChangeExcuseRefused`.
  - It applies to the Program recording, the stream and NDI Program.
  - Only loss is accepted: repeats and missing identities, every one inside a window. A black (invalid) frame, a
    reorder, a range violation, a layout flip, a decoder error, or any repeat or miss outside every window still fails.
  - It exists because a render hold past the 3-frame catch-up at a change skips Program slots
    ([#1729](https://github.com/iamfatness/CoreVideoPro/issues/1729), v1.6.1).

  **NDI duplicate deliveries, at connect only.** The NDI receiver can be handed the frame it connected on a second
  time (`20261229-170033-1718-repro1`, capture rows 0 and 1). Only in that connect window, the rows right after row 0
  and before the first distinct frame, at most 2 of them, a row whose `qaIdentity` AND `timecode` both equal row 0's
  is dropped. The drop applies before judging and before the counted-repeat excuse, and the dropped rows are listed in
  `judges/ndi-program.json` `duplicateDeliveriesDropped` (`row`, `qaIdentity`, `timecode`). The NDI Program row's
  reason always says so: `dropped N duplicate delivery at connect (rows ...)`. Anywhere later in the capture the same
  pair is judged as sent: a repeat, under the zero-tolerance gate. A held repeat is a different frame anyway: since
  #1688 the timecode is the frame's slot, so a held repeat carries a new timecode (excused only as above).
- `-ForceSwitchStallMs <1-500>` (with `-LiveCanvasChange`) sets `COREVIDEO_QA_SWITCH_STALL_MS` for the launch, so the render
  thread stalls once at each switch. Missed slots then really happen inside the switch windows, and the run proves the counted
  held-repeat path on every output, not only that no slot was missed. The shell never sets it.
- **NDI Program (sender)** judges NDI at the sender: one send per Program delivery, every held repeat counted. It reads
  the NDI sender and the Program buffer from the same snapshots (`samples.ndjson`), as two gaps:
  - `programBuffer.deliveredTotal - framesSent` (deliveries not sent; `deliveredTotal` spans live resizes);
  - `programBuffer.heldDeliveries - programHeldFrames` (held repeats not counted).

  The NDI worker keeps up to 3 pending frames (#1688), so at any snapshot a delivery can still be in flight and the
  first gap jitters by a frame or two with nothing lost; a lost frame raises it for good. So each gap is read as its
  floor (its smallest value, nothing in flight) over 10 snapshots outside the measured interval: the lead-in just
  before its start and the sampling tail just after its end. The drill samples both: the settle before the measured
  interval and the NDI captures' tail after it. Every loss inside the interval lies between the two floors wherever it
  falls, so the sender passes only when neither floor moved (`missing` and `uncountedHeld` 0). The row also reports
  `inFlightMax`, the most deliveries in flight at a snapshot inside the interval. A loss within the lead-in or the tail
  reads as missing too: loud, never a silent pass. With no lead-in or no tail the row is NOT JUDGED. A floor is taken
  only from quiescent snapshots, where the sender had sent exactly the delivered Program frame
  (`senders[].lastFrameNumber` == `snapshot.programFrame.frameNumber`, both sampled from the same snapshot): nothing
  was in flight, so that gap is the true floor. A sender read a frame after `programFrame` (its `lastFrameNumber`
  ahead) has counted that frame too and its gap reads one low, so it is not quiescent (#1703 drill: 138 against 139). A window that never reached quiescence would read its floor too high and
  could hide a loss, so an edge window without a quiescent snapshot is NOT JUDGED.
- The virtual camera receiver reads a larger canvas's counter scaled down (`decodeScaledDeliveryCounter`, for
  3840x2160 and 2560x1440 Programs). The native decode alone read a 4K Program's counter in the 1080p camera as torn.
- Results of the runs: [`canvas-mismatch-drills-2026-12-26.md`](canvas-mismatch-drills-2026-12-26.md).

## `-PlatformOutage`: the platform goes away while the show runs (platform phase 2, Task 12)

```powershell
# A 3-minute drill on a staged licence build, signed in once with -SignInCoreVideo, with the platform black-holed from minute 2:
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\qa\outputs-drill.ps1 -InstallRoot <staged licence build> `
  -NoWebcam -MediaClip <clip> -SkipVirtualCamera -Seconds 180 -PlatformOutage hang
```

`-PlatformOutage none|hang|reset|503` (default `none`; needs a licence build and `-Seconds 180` or more) starts
`scripts/qa/platform-outage-proxy.mjs` before the launch and sets `COREVIDEO_PLATFORM_HTTP_PROXY=http://127.0.0.1:<port>`.
The proxy is an HTTP CONNECT proxy with no dependencies. It tunnels **only** to `manage.corevideo.io:443` (any other
target gets 403 and is never dialled), so TLS stays end to end and it never sees a token, proof or lease. It listens on
127.0.0.1 only, and its only log (`platform-outage\proxy.ndjson`) is the mode, the connection count and each
connection's outcome (`tunnelled`, `hung`, `reset`, `503`, `refused-target`, `upstream-error`, `upstream-timeout`, `client-gone`),
never a byte of a tunnel or a refused target's name. Modes, switched with `POST http://127.0.0.1:<port>/__mode`
(`{"mode":"<m>"}`; `/__mode` and `/__status` answer only a request whose `Host` is exactly `127.0.0.1:<port>` and that
carries no `Origin`, so no web page can switch it):
- `pass`: tunnels; an upstream that does not connect within 10 s gets the CONNECT answered 502 (`upstream-timeout`); a client that leaves first is `client-gone` and the wait is cancelled.
  Switching back to pass resets the tunnels hang left silent, so the app connects afresh;
- `hang`: a CONNECT is accepted and never answered, and an open tunnel (the app's pooled connection) goes silent but
  stays open: the black-holed network the 15 s bounds are for;
- `reset`: a CONNECT, and every open tunnel, is reset;
- `503`: a CONNECT is answered `503 Service Unavailable`; open tunnels are reset.

The timeline, from the measured interval's start: one `account.renew` in pass mode at once (the **control**: it must
end `renewed`, which proves the tunnel and the drill's account work); at +120 s the proxy switches to the mode; then
`account.renew` at +120 s and every 60 s to the end of the interval. While the app's own renewal is running
(`account.renew` answers `in-progress`) the drill asks again each second, for up to 20 s, so the outcome it records is
its own request's (`Test-DrillRenewalWait`). Each renewal's answer and its outcome (`account.lastRenewal`, taken once
the object (`at` and `outcome`) differs from the one read just before the request and its `at` is not before the
request's second, so an older tick of the app's is never attributed to it (`Test-DrillRenewalResolved`); at most 45 s;
collection waits for the last one), with the node's `signedIn`, `tier`, `runningTier`, `watermark`,
`leaseExpires` and `renewAfter`, goes to `platform-outage\renewals.ndjson`. `platform-outage\verdict.json`
(`Get-DrillOutageVerdict`) passes when the control renewed, every outage renewal started and ended without renewing
(`unreachable`, `failed`, `quarantined` or `busy`; `signed-out`, `refused`, `not-signed-in` or `account-locked`
fails), at least two ended, the PC stayed signed in, and `runningTier` and the core's `watermark` never changed (spec
8.2: an outage changes no output). A failed outage verdict fails the run even when every output passed. The outputs are
judged exactly as in any drill, plus the watermark read above. The proxy goes back to pass before the outputs stop, and
is stopped after the app exits. The example above skips the virtual camera and NDI, so its watermark section is NOT JUDGED
for those outputs and the run exits 1 even when the outage verdict passes: read `platform-outage\verdict.json` for the
outage, or add `-CameraReceiver` and `-GraphicsFtb` for a full licence pass.

## `-TileNamesOwnerCopy`: the owner's Tile names steps on a copy of the owner's show

Owner requirement 2026-12-03. The 1.3.0 beta passed every headless case on fake shows and failed the owner's first
try: cut to the Tiles scene "CoreVideo Tiles 2", press Tile names, nothing appeared. Before any installer, this mode
runs a separate copy of the new build on a copy of the owner's show in a real meeting, with screenshots.

```powershell
# Setup only: copy, patch, hashes, isolation guard. No launch, no meeting.
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\qa\outputs-drill.ps1 -TileNamesOwnerCopy -DryRun
# Live: a worktree build's staged app folder (scripts\package-alpha.ps1), never the installed app.
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\qa\outputs-drill.ps1 -TileNamesOwnerCopy -InstallRoot <worktree>\artifacts\releases\<id>\CoreVideoPro-Beta
```

`outputs-drill-tilenames.ps1` runs the mode; its helpers are in `outputs-drill-tilenames-lib.ps1`.

**The copy.** Every source is read, never written:
- the pre-upgrade graphics document `graphics\default.json.pre-solo-names-20261202210308.bak`, copied as the profile's
  `default.json` so that the upgrade runs live;
- `palette-default.json` and `graphics\assets\*`;
- the production preferences, which hold the scenes (`CustomScenes`, `SceneNames`, `SceneBackgroundAssetIds`) and the
  Sources names;
- `show-input-roster.json`, `sources-workspace.json` and `studio-layout.json`;
- the Tiles scene's background from the media bin. It is found by its asset id and keeps its relative path, so the id
  still resolves.

Each source is hashed before and after the run, together with sentinels: the live `graphics\default.json`,
`zoom-oauth.json`, `recent-meetings.json` and `launch.log`. Any difference fails the run.

The preferences are patched in memory and written into the profile:
- RTMP, SRT and HLS off; the stream key and the SRT passphrase are blanked, so no stream credential reaches the
  evidence;
- virtual camera off (its registered DLL belongs to the installed app);
- NDI off, named `CoreVideo Tile names drill`; the run turns it on;
- ISO off.

The app's own serializer loads the patched copy.

**The launch.** The drill's isolated profile and owner-data guard apply, the drill's own Zoom sign-in is used, and the
mode refuses to start while CoreVideo Pro is running. The QA counter and delivery trace are off, so the screenshots
show what the owner sees. The graphics asset root is the profile's graphics folder, the shell's own layout. The mode
refuses an `-InstallRoot` inside `%LOCALAPPDATA%\Programs\CoreVideoPro` or the owner's data folder. It also refuses a
staged folder without FFmpeg: the launcher would run `Install-MediaRuntime.ps1` and pause, hidden.

**The steps.** The run goes through these in order:
1. Upgrade decision: the upgrade's `launch.log` lines, and the upgraded document must tie Tile names to the scene.
2. Join the meeting and turn the engine on.
3. Wait up to `-ParticipantWaitSeconds` (180) for camera-on participants.
4. Cut: `scene.select`, then `transport.take`. Names must be drawn: they follow the cut.
5. Press Tile names (`graphics.row.toggle`, the rail button's own action): names must be gone. Press again: names
   must be drawn again. Tile names is a toggle (coordinator ruling 2026-12-03). The plates' state before each press
   is written into that step's detail.
6. Names off, then on: `scene.tiles.names.set false` / `true`.
7. FTB on, then FTB off.

Each step saves `screenshots\NN-step.png` (NDI Program, `ndi-snapshot.py`), a `tile-plates.ndjson` line (each plate's
`state`, `variant`, `scale` and `drawn`, plus the people) and `steps\NN-step.graphics.json`. The run writes
`summary.md` and `tilenames-result.json`.

A shown step passes only when plates are drawn and no plate on Program is `too-small` or shown but not drawn. A
hidden step passes only when no plate is drawn. FTB passes only when
the blackout is at full opacity, the screenshot's maximum luma is 18 or less, and plates were drawn just before.

**Who can be named.** The Tiles wall fills from people with video on who are in an in-show Show Input slot (routed
mode). In a meeting, auto-assign fills those slots. The drill's own participant never gets a plate (`is_me`). With
nobody else on camera, a step that expects names is NOT JUDGED, never PASS. Someone must join the test meeting with a
camera on: three or more people for narrow tiles.

Media clips cannot fill the wall. `TilesLocalSourcePolicy.LocalVideoSources` skips `Media` slots: the core opens a
clip only for a scene route, so a clip tile would never get a frame. Media is also not a person kind for Tile names
(`StudioViewModel.GraphicsPlayout.cs`: Zoom, UVC, Blackmagic, AJA, NDI, SRT, RTMP). NDI, SRT and RTMP inputs are both
wall members and named people.

**`-FillWallWithTestPatterns N`** (coordinator ruling 2026-12-03; default 0, at most 8) fills the wall from those
inputs, so the wall reaches its 8 tiles at the owner's real 9:16 geometry with only one or two people in the meeting.
It adds "Tile Test 1".."N" to the copied profile only:
- in-show RTMP ingest slots in the copied roster's free slots;
- their Sources names in the copied preferences;
- `rtmp-ingest-sources.json` in the isolated app folder, with `rtmp://127.0.0.1:19351/drill/tile1` and so on.

Each pattern listens on loopback with no passphrase: the core's listener is `ffmpeg -listen 1 -i <url>`, which binds
the URL's host. The run starts one ffmpeg per pattern (moving `testsrc2`, H.264 in FLV) and restarts a publisher that
found no listener yet. It waits up to 90 s for each pattern's `signalPresent`; that is the "test patterns online" step.
It stops exactly the PIDs it started, in `finally`, before the app closes.

The transport is RTMP, not SRT. SRT ingest sources are not persisted: the shell starts with one, `srt-source-01` on
`0.0.0.0:10000`, and the control API cannot add or configure them. So N loopback SRT inputs would need input
injection.

Zoom and local slots are never taken. The owner's roster has 7 free slots (9-15), so `-FillWallWithTestPatterns 8`
plans 7 and says so; one camera-on person then makes 8 tiles. The wall seats Zoom people before local inputs.

Every plate is marked `[Zoom person]` or `[test pattern]`, and `summary.md` lists the test-pattern tiles as not
people. A names step is judged on every drawn tile; its detail counts the Zoom-person tiles separately.

With test patterns, Zoom people on camera are optional (ruling 2026-12-03: only bots may join the test meeting). The
people wait is 60 s instead of 180 s. A camera-on participant who is already there, such as a bot, still takes a slot
first and is labelled a Zoom participant. With none, there is no participants step: the names steps are judged on the
test-pattern tiles, PASS or FAIL as before, and `summary.md` says "no Zoom participant was on camera; the Zoom-person
naming path was not exercised live".

The snapshot's `participants[]` carry `userId` (or `sdkUserId`), `displayName`, `videoOn` and `isMe`. The core reads
`isMe` from the engine's `is_me`.

**Not yet proven.** The mode has not run live. Phase 1 (2026-12-03) ran the tests and dry runs on the owner's real
show, with and without `-FillWallWithTestPatterns 8`. In both, 12 files were copied, the owner's files were unchanged,
and the app's serializer loaded the patched preferences. The test patterns' listener bind, the publishers and their
signal are unverified until the live run.

## Tests

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\qa\outputs-drill.test.ps1
python scripts\qa\test_outputs_drill.py
```

Task 12: `node --test scripts/tests/platform-outage-proxy.test.mjs` covers the proxy against a local echo server standing
in for the platform: only `manage.corevideo.io:443` is tunnelled, every other target is 403 and never dialled, a plain
proxy request is 403, hang / reset / 503 on new and pooled tunnels, back to pass, and the log holds no tunnel byte and
no target; the control endpoints refuse a foreign `Host` and any `Origin`; an upstream that never connects ends in 502
(`upstream-timeout`). Through Windows PowerShell 5.1 (skipped off Windows) it also covers `Test-DrillAccountFolder` refusing
the owner's folder (exact, trailing slash, other case, inside, `..`, a parent, `\\?\`, `\\.\`, `\\localhost\C$`, its 8.3
name, a junction on the folder and on an ancestor, an owner given through a junction; temp junctions to a temp
stand-in only) and the evidence folder, the renewal matching and the in-progress wait, the sign-in kind in place of
`signed_in_by`,
`Test-DrillOwnerDataIsolation` refusing `COREVIDEO_ACCOUNT_DIR` in the owner's folder, `Get-DrillCoreVideoSignInNeeded`
naming `-SignInCoreVideo` for no account, a signed-out one and another origin, and the outage schedule and verdict.
`python -m unittest discover -s scripts/qa -p test_watermark_verdict.py` covers `watermark-verdict.py` (see
[`cvp-licence.md`](../reference/cvp-licence.md) "QA tools").

The tile names tests are in `outputs-drill-tilenames.test.ps1`. `outputs-drill.test.ps1` dot-sources them; they also
run standalone. They use fake owner trees with fake secrets and end with a real dry run of the script, with
`LOCALAPPDATA` pointed at a fake owner. `test_ndi_snapshot.py` covers the PNG writer and the luma measure.

The PowerShell test covers:
- Parameters and the workload plan.
- The preferences patch on a v14-shaped profile. The raw JSON must contain
  `"StreamSrtPort": "50999"`, every value must keep its JSON kind, and the
  original numeric-port bug must be caught.
- The applied-check, including the `.bak` recovery case.
- The isolated profile: seeded from the template inside the evidence folder, the template patches cleanly with every
  JSON kind kept, every launch path is inside the evidence folder, the owner-data guard catches a leaked or missing
  variable and an evidence folder inside the owner's folder, an install whose shell lacks an override is refused, and
  neither drill script names a file in the owner's `CoreVideoPro` folder or backs anything up. Fix round 2:
  `COREVIDEO_APP_DATA_DIR` is set into the profile and a leaked, missing, blank or relative one is refused; fix round 3:
  a meeting run names only the drill's own token file, and the owner's `zoom-oauth.json` (or any token in the owner's
  folder, or a relative path) is refused; the drill's sign-in is judged from its file (missing, `{}` or damaged means
  "run -SignInZoom"); the owner's crashes listing is compared by metadata and a change is reported, never deleted; a
  shell without the app-folder override (or, for a meeting run, the token override) is refused. .NET:
  `CoreVideoAppDataTests` (every app-folder store follows the override; the crash scan lists only the run's folder; the
  token store writes a rotated token to its own file; a blank or relative override refuses startup and is never used),
  and the activation rule that an isolated primary gets no pending-callback file.
- Readiness, invariants and throughout flags on sample snapshots: a frozen
  webcam, a 720p remote, a software Program encoder and a slow stream each fail;
  a software ISO is recorded as a fact and in `encoderPlacement` without failing
  any gating flag; an encoder-path change is reported; `Get-DrillEncoderCost`
  and the cost record give null, not 0, for anything unmeasured.
- The close-guard predicate.
- `-GraphicsFtb`: the graphics variables are set for the launch only and restored (also after a failed launch); the
  show document; the title's box from the template; `intervals.json` from sample observations, parsed by
  `graphics-ftb-verdict.py` itself; the plan problems for a slow fade or exit or a missing observation; the NDI
  source-name choice; readiness with the NDI senders, including that a plain run's stream check is unchanged; the vcam
  sample points (a 96-point grid in the box, 256 in all, outside the counter rows, an ASCII points file).
- When dotnet and an installed app are present, the installed app's own
  `ProductionOutputPreferencesSerializer`, loaded by reflection through
  `scripts/qa/outputs-drill-prefs-probe`. It must load the patched profile and
  reject the numeric-port variant.

It then runs the Python tests: verdict aggregation, plus the offline
orchestration on synthetic 1080p60 videos, a synthetic trace, synthetic OS
camera NDJSON and admission samples, decoded by the real judges. For
`-GraphicsFtb` they cover the NDI Program identity row, the frame-clock offsets,
the FTB rows (an FTB FAIL fails the drill), the SAMPLED vcam row (a leak in the
box FAILs, a blind sampler or a gap is NOT JUDGED, a SAMPLED PASS gives an overall
PASS end to end), and an
end-to-end run with lossless synthetic recordings and NDI captures through the
real `graphics-ftb-verdict.py`. `scripts/qa/test_graphics_ftb_verdict.py` covers
the receiver's `qaIdentity`.

## Not yet proven

The live part has not been run end to end from this script. That covers the
launch, the API driving, the preferences applied-check against the running
app, the sink, the receiver and the stop and close sequence. The isolated
profile (final review I6) has not been run live either: that an installed
1.3.0 shell loads `<Out>\profile` and that every output starts on a fresh
profile is still to be shown by the owner-gated run. It is a transcription of the 2026-10-22 harness
(`D:\CoreVideo-QA\beta-20261021-build\artifacts\qualification-1008-25`),
which passed a 30-minute soak. Tested on Windows PowerShell 5.1 only.

**Task 12 live drill: not run yet.** The proxy's four modes were run against the real `manage.corevideo.io:443`
(2026-12-23: a keep-alive TLS client fetching the public JWKS through it), but `-SignInCoreVideo` (it needs the
owner's approval at `/activate`) and the 3-minute `-PlatformOutage hang` drill on a staged licence build have not been
run.

**#935 software-ISO run: not run yet.** The 30-minute drill with one ISO forced
onto the software encoder (`-ProbeMaxSessions 8`) is the measurement #935 Task 8
reports: per-output identity, the software ISO's mean and peak ms/frame, its
dropped frames, core CPU mean and peak, Program `programMissingFrames`,
`programBuffer.underruns` and the GPU deadlines line, with hardware, workload and
duration. Its numbers go here when it has run. A software-ISO identity FAIL there
is a finding (the software budget admitted a stream this machine cannot carry at
1080p60), not something to waive.
