# Changelog

All notable changes to CoreVideo Pro are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and versions follow
[Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Security

- **Stream keys and SRT passphrases are masked.** The RTMP stream key and the SRT passphrase in
  Settings, and the SRT input passphrase on Sources, show as dots; hold the eye button to check
  one. A screen share or a capture of Settings no longer shows them.

### Streaming

- **Fixed: a stream that fails the same way every time now stops retrying** (#1316). After
  five failed attempts in a row (about a minute and a half) the destination stops and says
  why, with "Stopped retrying after 5 failed attempts in a row." Stop and start the stream to
  try again, or change its settings. Before, a destination YouTube refused was retried every
  10 to 60 seconds for as long as the stream was on.
- **A refused connection now reads as one** (#1316). When the destination turns the
  connection away (a stream key it rejects, nothing listening), the stream status starts with
  "The RTMP destination refused the connection." instead of "FFmpeg stdin write failed".
- **Fixed: an https HLS stream on Windows now checks the server's certificate** (#1329).
  Before, Windows uploaded the playlist and segments to a server with any certificate. A
  server whose certificate is untrusted, for another name or expired now gets nothing, and
  the stream fails with "The HLS server's certificate could not be verified, so nothing was
  uploaded." Certificates trusted by Windows, including your company's, are accepted.
- **Fixed: a stream read Live while it was still connecting** (#759). An RTMP, SRT or HLS
  destination now reads Starting until it has actually connected, then Live.

### Output

- **50 fps is no longer offered on Windows** (#1310). Program runs at 60 frames a second, so a
  50 fps canvas, stream or recording showed five of every six pictures with uneven motion.
  The choices are 24, 30 and 60 fps, as on the Mac. A show saved at 50 fps opens at 60, the
  rate its outputs actually ran at.

## [1.6.1] - 2026-12-31

### Security

- **Browser sources now run Chromium 158.0.8127.108** (CEF 158.0.7; was 150.0.7871.323).
  Browser sources load the URLs operators give them, so they get the newer Chromium's security
  fixes.
- **`ws` 8.23.4** (GHSA-25qv-j4h4-x525, GHSA-w7p6-25gg-jppr, GHSA-8862-65x6-997w,
  GHSA-rx28-c24h-x234). The Companion module uses `ws` at runtime and now requires 8.23.4.
  The Remote gateway and platform services use it only through their dev tooling (wrangler);
  an npm override pins it there too. The Windows app does not ship `ws`.

### Streaming

- **Fixed: an SRT stream could end on a damaged last picture** (#1732). After you press Stop,
  the last picture now leaves while the connection is still held open, so the receiver gets
  it whole.

### Output

- **Fixed: a canvas change could skip Program frames** (#1729). Changing the canvas size live
  (for example 4K to 1080p) now holds the old picture for the frames the change takes. Before,
  if the render was already a little late, it could skip frames instead of holding them.

### Graphics

- **Faster Show** (#1719). A graphic you show now starts on the next Program frame, the same as
  a Hide. Before, it started 3 to 4 frames late. In the outputs drill (20 Shows at 60 fps), the
  time from the core receiving a Show to its first frame leaving Program fell from a median of
  90 ms (p95 98 ms) to 58 ms (p95 65 ms). Graphics tied to a person's video still wait until
  that video is drawn.

## [1.6.0] - 2026-12-30

### Zoom

- **10 Zoom video feeds (owner ruling 2026-12-22, #1534, #1535).** Pro pulls up to 10 Zoom
  camera feeds again (was 8 since 1.1.0). The first 8 in budget order ask for 1080p and the
  9th and 10th for 720p; a feed Zoom refuses at its tier steps down a tier instead of
  dropping. Roster auto-assign fills up to 10 Zoom slots, and a camera-on guest past the
  budget shows "no video: subscription limit (10)". ISO stays at 8; Show Inputs and the wall
  stay at 16. Checked live with 10 camera-on guests.
- **Screen share is a Show Input** (#1462, #1460). It follows whoever is sharing and has its
  own A1 strip. Share audio is in Program, the recordings, NDI and the virtual camera (it was
  dropped before).
- **Zoom feed** (#1546, #1547, #1548, #1549, #1551). Pro joins a second meeting and sends
  Program and a return bus as its camera and mic. That meeting's sound comes back as the
  "Zoom feed" Show Input with its own A1 strip, and is left out of the return it feeds. It
  joins as a guest or with a second Zoom account, never the operator's. Set it up in
  Settings → Output → Zoom feed. Checked live (#1538).

### Audio

- **Return buses (mix-minus)** ret-1 to ret-4 (#1541, #1542, #1543, #1557, #1559). Each
  defaults to Program minus the sources you exclude, or a manual mix. They appear in a
  Returns group on A1 with meters, and each can be sent to an audio device:
  Settings → Output → Audio returns.
- **Pre-fader listen** on the monitor output, and per-strip loudness meters about 26 times
  a second (#1475).

### Recording

- **Fixed: a recording with ISOs lost about its first second** (#1656). Program and every ISO
  now start at the first frame after you press Record. Pressing Record while the encoder
  capacity check is still running right after launch no longer waits for it: the take places
  its ISOs on the default capacity and says so, and the check runs again once no take has
  run for 5 seconds.
- **Fixed: the first take after turning on an output could miss its first 2-3 frames** (#1655).
- **Fixed: the first moments after Record were missing from the file** (#1649). A Program
  recording now starts at the first frame after you press Record. Before, it started only
  once the writer had opened, 60–870 ms later, and the frames in between were dropped. A
  take's drop counts now cover that take only.
- **Fixed: right after Record, status could show the previous take's failure** (#1638). A
  client that stopped on it got an empty MP4. Status now always shows the take just started.
  A take stopped before its first frame reads "no media was written before Stop". A take
  stopped early with only audio or only an ISO track now completes instead of reading "no
  media".
- **Fixed: Record opened a second, throwaway writer** (#1644). Record now opens one writer, so
  it starts faster and drops fewer opening frames. An output armed for recording without a
  recording session no longer opens a file or grows memory.
- **Fixed: a buffered 4K Program recording recorded nothing** (#1582, #1521). It now
  records from a Program-size tap. Checked live at 4K.
- **Fixed: Stop on a busy PC could cut off recordings that were still writing their last
  frames** (#1652, #1636). Stop now waits for each file while it is still making progress, up
  to 60 seconds, and gives a file up only after 4 seconds with no progress. When Windows refuses
  an ISO's first audio, the writer retries instead of dropping the ISO's sound, and an ISO that
  still loses its audio is named in the take's error.
- **Fixed: an ISO could drop frames when a disk write stalled under load** (#1702, #1658). Each
  ISO now holds up to a second of video while a write is blocked, in a buffer sized to the PC's
  memory. A PC with too little memory for a full second gets the deepest buffer it can afford,
  and the recording warning says so. A slow file write is logged as `[recording-io]`.

### Outputs

- **Fixed: NDI Program dropped to about 3 fps for the rest of the show after one slow frame** (#1688, #1683).
  NDI Program now recovers within a frame or two and keeps its audio in sync. An output whose
  sender falls behind now reads "Behind" with its frame rate instead of "live".
- **Fixed: after a slow frame the NDI graphics key could drift up to 3 frames against NDI Program**
  (#1694). The key now carries the same frame timecode as the fill.
- **Fixed: the NDI graphics key went out at the canvas size (4K) while NDI Program is 1080p** (#1694).
  The key is now published at NDI Program's size, scaled the same way, so a downstream keyer lines
  key and fill up.
- **Fixed: a live canvas change left a gap in the stream** (#1690, #1697, #1684). The GPU stream
  sent no picture for 3 Program frames at every canvas change, more after a slow frame, so the
  stream's timing jumped. Each missed frame is now sent as a repeat of the previous picture and
  counted as a held frame, and the encoder prepares the new size in the background, so the stream
  stays on a continuous frame grid. A stream stopped and started again starts its timing afresh.
- **Fixed: two canvas changes in quick succession could lose frames** (#1686, #1685). A second
  change before the outputs had finished the first now keeps both; a frame due exactly at the
  switch always reaches every output.
- **Fixed: stopping a stream cut off its last frames** (#1711, #1707). This affected SRT, RTMP
  and HLS. Stop now sends everything already encoded and gives the stream time to finish, and an
  SRT stop keeps the connection open long enough for the receiver to take its last pictures. Every
  SRT, RTMP and HLS stream also reaches the destination about one frame sooner. Each stop's result
  is published as `lastStop`.
- **Fixed: a stream with no Program audio never ended cleanly at Stop** (#1715, #1708). It was
  always cut off at the deadline, so the end of the stream was lost. A silent stream now carries
  silence that ends when the stream does.
- **Fixed: the Stream button's Stop skipped the SRT hold** (#1724, #1707). The stop fix above ran
  only when the sender was stopped directly. The operator's Stop ended FFmpeg at once, so an SRT
  receiver could still lose the last pictures. Stop now runs the full drain and hold from the
  Stream button and the control API.
- **Fixed: a working stream could be restarted when its writer stalled** (#1721, #1718). The
  stream kept delivering, but its status froze, so it read as dead and was restarted; an SRT
  listener that takes one caller then refused the reconnect. A stalled writer on a stream that
  is still delivering is now reported (`writer-stalled`, with a warning) and not restarted. A
  stream that stops delivering is still restarted.
- **Fixed: turning on NDI with its graphics key could hold Program frames** (#1723, #1720). The
  key's resources were built on the render thread, which stalled it for up to 46 ms. They are
  now built in the background; the key starts a few frames later and Program never waits.
- **Fixed: a 4K stream with a 4K canvas went out black** (#1612). Every output now scales from
  Program to its own render size, up or down, and a canvas change applies live with no restart.
- **Changed: the canvas is the size Program renders, with or without outputs on** (#1612).
  Before, the stream render size replaced the canvas while an output ran. A saved show with
  canvas 4K and stream 1080p composited at 1080p on air; it now composites at 4K and the stream
  and recordings scale from it. Check GPU load on such a show; launch.log names it on load
  (`WARNING canvas-upgrade`).
- **"No picture" on the STREAM cell** when a stream's encoded video carries no Program picture
  while Program moves (#1612).
- **Fixed: a fade to black raised a false "no Program picture" alert on the stream** (#1682,
  #1679). The alert now checks that Program pictures reach the encoder, not how small the
  encoded picture is, so a black Program is no longer mistaken for a missing one.
- **Changed: above 1080p, the Program buffer holds at least 3 frames** (#1653, #1640). At 2
  frames, a 4K canvas lost one frame in 30 minutes when a single GPU readback ran long. At 1080p
  and below, the Settings choice of 2 or 3 still applies. Above 1080p this adds one frame of
  delay.
- **Fixed: a Program frame that missed its slot left a hole in some outputs** (#1674). It
  happened most at a live canvas change. The recording wrote a timestamp gap, and NDI and the
  raw stream path did not count the loss. Now every output gets the previous picture again for
  that slot and counts it as a held frame. The recording stays constant frame rate. This
  includes the slot at the seam between the old and new canvas size, and a render stall at the
  switch.
- **Fixed: at a 4K canvas, RENDER read 8-15 ms of the 16.7 ms frame with a 59.94 capture
  card on Program** (#1669). The render thread was waiting for the card's next frame, for up
  to a whole frame. For capture cards that wait is now capped at 1.5 ms at every canvas
  size. Zoom feeds, clips and browser sources keep their wait. A frame that arrives later
  shows the card's previous frame once, counted as a held frame and logged as
  `[program-capture-hold]`. A card that stops sending is held for about 5 s, then goes black.
  `[lock-hold-attribution]` gives the wait as its own
  `program-ready-wait` phase, and `[program-buffer-prepare]` logs p50/p95/max every 10 s.

### Media

- **Clips decode on the GPU on Windows** (#1601, #1590). A clip the graphics card can decode
  (for example H.264, HEVC or AV1) goes straight to Program as GPU frames, with no CPU copy, so
  it plays at its own frame rate. Before, every clip decoded on the CPU, and a 1080p AV1 clip
  played at 17.7 of 29.97 frames a second. A clip without a GPU decoder keeps the CPU path, and
  the log says why. Checked live with an AV1 clip.
- **Fixed: playing a clip could grow memory by up to 34 MB a second and slow every other
  clip** (#1635, #1602). Each clip's video and audio readers queued the other's data without
  limit.
- **Clips the GPU cannot decode get a GPU copy (#1670).** Importing a ProRes clip (or any clip
  the GPU cannot decode) asks Convert or Keep original; the clip's menu on the Media page offers
  Convert for clips already in shows. The copy is HEVC at the clip's own size and frame rate
  (10-bit from a 10-bit source), made with the hardware encoder in the background; the original
  is untouched, and the clip plays the copy once it is ready (after it leaves Program if it is on
  air). The clip row shows Software, Converting and Convert failed. Clips with alpha stay on the
  software path, which keeps their alpha.
- **The software decode path keeps the clip's size (#1670).** A clip Media Foundation cannot
  decode was decoded at a fixed 1920x1080, so a 4K background on a 4K canvas was upscaled and
  soft. It now decodes at its own size, capped at the canvas.
- **Clip audio Media Foundation cannot open** (for example OBS float-PCM MP4) now plays
  through a cached FFmpeg conversion, and the A1 media strip shows No audio, Converting audio
  or Audio unavailable (#1583, fixes #1407). Checked live (#1577).

### Browser sources

- **Browser sources and Web page rows run on a built-in Chromium (CEF) instead of Microsoft
  WebView2** (#1571: #1587, #1588, #1589, #1591, #1603, #1604, #1605). Pages render on
  Program's own clock at 60 frames a second and reach Program on the GPU with no CPU copy.
  Each browser source shows its health in its status. The installer is about 112 MB larger;
  #1626 trimmed 9.9 MB of that.
- **Browser sources up to 3840x2160** (#1642). Sizes 3840x2160, 2560x1440, 1920x1080, 1280x720
  and 960x540, following the GPU tier: under 8 GB of video memory, up to 1080p unless the
  limits are lifted in Settings.
- **Fixed: a browser source could freeze while still showing as live** when Chromium's GPU
  process was lost (#1614, #1607). The source now notices and restarts its page. A page that is
  slow to start no longer reads as a problem once it has settled (#1608).
- **Honest frame counts for browser sources** (#1630, #1641, #1645, #1609). A frame an
  animating page missed counts as late, not as a harmless held frame. Browser acceptance with 4
  sources and 8 Zoom feeds at Program buffer 3 passed (#1609).

### CoreVideo Remote

- **Connect Pro to `remote.corevideo.io`** from Settings → Remote (#1470, #1474, #1480).
- **Remote TD, Framing and A1 pages** (#1471, #1472, #1500, #1502, #1517, #1524, #1525,
  #1526, #1529, #1530, #1531, #1533):
  - the TD page is Pro's Studio switcher;
  - roles, including EIC (engineer in charge); producer is watch-only (#1486, #1524);
  - graphics and Q&A work outside the switcher lease (#1500);
  - frame people from the Preview tile, and set a Tiles member's left/right crop;
  - anyone on TD or Framing can listen to Program audio (#1526);
  - rehearsal fixes (#1493, #1498, #1512, #1514, #1522).
- **Crew video and audio** over WebRTC: the multiview at 1080p30, 4 Mbps, with Program and
  A1 monitor audio (#1473, #1476, #1487, #1490, #1494, #1499, #1504, #1505).
- **Invite links lock to the first device** that opens them, with an admin Release
  (#1540). One presence entry per person (#1527).
- **Fixed:** turning remote video off, or off and quickly on again, could leave the old session
  open at the ingest, so the next publish could be refused (#1696, #1700, #1675, #1698).
- **Fixed:** re-enabling remote video crashed (#1508). Oversized state frames are trimmed
  instead of skipped (#1515). Security: an open redirect after sign-in (#1483).

### Studio

- **REMOTE chip** in the top bar: connected crew, the switcher lease, Release, Revoke and
  the last remote actions (#1565).
- **Performance strip** in the footer: RENDER, CPU, GPU and MEMORY (#1567).
- **Warnings** when commit memory runs low and when a Program source is not drawing.
  Program never silently drops a source it cannot draw (#1561, #1564).
- **Reorder scenes** (#1610). Drag a scene onto another in the Studio Scenes rail or the
  Sources scene list, or use Move up / Move down in the scene's menu (Alt+Up / Alt+Down).
  Starter scenes move like any other. The order is saved with the show and is the order
  Remote TD and `scene.list` show. A scene's Remote TD key stays with the scene when it
  moves; shows saved before this keep their order and keys.
- **Faster graphics Show** (#1728, #1716). A Show of a changed graphic went out at the next
  state poll, up to 250 ms late. It now goes out as soon as the core has the graphic ready.
  Click to the first frame on Program: 409 ms median before, 195 ms after.

### Account and licence

- **Sign in to your CoreVideo account** (`manage.corevideo.io`) from Settings → Account
  (#1516).
- The trial watermark and the launch gate are built (#1523, #1536) but **switched off in
  this release** (#1576): licensing is dormant, there is no sign-in at launch and nothing is
  watermarked. Signing in from Settings → Account still works.

### Platform and CoreVideo Connect (web services, shipped separately)

- The CoreVideo account at `manage.corevideo.io`: sign-in, organisations, licences, seats,
  device sign-in and a 30-day offline venue lease (#1481, #1488, #1497, #1507, #1510).
- CoreVideo Connect (beta) settings in Manage: the crew matrix with IFB, Servers, SSO for
  `connect.corevideo.io` and crew invites (#1550, #1552, #1553, #1556, #1569, #1570).
- CoreVideo Tally: a show-wide stream for Connect (#1545).

### QA tooling

- Glass-to-glass latency harness, `scripts/qa/latency-harness.ps1` (#1584).
- Graphics diagnostics count Preview tie changes and graphics that were not drawn (#1581, #1580).
- Each graphic's exit length (`programExitMs`) and a Hide's timing from request to the first
  exiting frame out of Program (`programExitTiming`) are published in the graphics snapshot
  (#1703, #1710, #1705). Measurement only.
- A Show's timing from request to the first Program frame (`programEntryTiming`, #1728), and a
  `latency:` line in `launch.log` for each graphics press (#1714, #1705). Measurement only.
- A stream destination call that runs over 1 s is logged with its stage
  (`[asyncOutput] SLOW worker call`), and the outputs drill samples each destination's worker
  (#1726, #1718).
- `COREVIDEO_QA_FORCE_COMMIT_FREE_MB` forces the free system memory the core reads, to test the
  low-memory warning (#1717). QA only; nothing sets it.
- The outputs drill's NDI captures keep up at 4K, and its fade-to-black NDI check places frames
  by timecode (#1693, #1689).
- Tests never touch the owner's CoreVideo Pro data (#1503).

## [macOS 1.0.0] - unreleased

First Apple Silicon release of the native macOS app. This is its own version line,
independent of the Windows 1.0.0 below (macOS 14.2 or later, arm64 only; no Intel
build). It is not yet qualified or released. The Mac lane is on hold (owner, 2026-12-23);
owner acceptance is pending: see `docs/qa/macos-1.0-owner-acceptance.md`.

**The Mac has no Program buffer.** Windows holds a few finished Program frames to absorb
a late render. The Mac does not, so nothing absorbs one, and a buffer underrun count of
zero on a Mac says nothing about frame delivery.

**Known issue: frames are sometimes lost.** In the last qualification run (26 November
2026, `docs/qa/2026-11-26-mac-1.0.0-release-qualification.md`), some automated show tests
delivered fewer video frames than required, some missed render deadlines, and some stream
tests at 60 fps lost frames. That every frame is delivered on time is unverified. The run
also found broken video timing in 30 fps streams; that was fixed afterwards and has not
been qualified again.

### Added

- **Live production.** Take with Cut, Fade, Dip or Wipe; Fade to Black. On the Studio tab,
  Space or Cmd+Return Takes and Cmd+Shift+B toggles Fade to Black (typing in a text field
  does not Take).
- **10 show inputs** from Zoom guests, cameras and capture devices, screens and windows,
  stills and media clips, with a multiview that can pop out to a second display.
- **Native media core.** Metal compositor, CoreAudio, AVFoundation camera capture,
  ScreenCaptureKit screen and window capture, and Zoom through a separately signed Zoom
  engine.
- **Recording** in H.264 or H.265, with ISO recordings of up to 8 inputs.
- **Streaming** to RTMP/RTMPS, SRT and HLS, in H.264 at 30 fps. FFmpeg is included in
  the app, so nothing needs to be installed.
- **NDI output** of Program. Needs the NDI runtime installed on your Mac (NDI Tools); it
  is not included in the app. There is no NDI graphics key.
- **Virtual camera** ("CoreVideo Pro Camera") that offers Program to other apps, with
  framer and mirror options. macOS asks you to approve it, and the app must be in
  Applications.
- **CoreVideo Tiles** walls, edited in Scenes.
- **Colour grading** per source, and a Program Look for sources without their own grade.
- **Graphics playout.** Playlist with Cue, Show and Hide, an On Air strip, Shot Layouts,
  F-key hotkeys, and tables and crawls made from a data file.
- **Social review** of YouTube and Twitch chat before it goes on air, using your own
  YouTube API key or Twitch app Client ID.
- **Local control** over HTTP, WebSocket and OSC, open only to this Mac unless you enable
  LAN access (HTTP and WebSocket are on port 8011; their LAN access needs
  `COREVIDEO_HTTP_LAN=1` and `COREVIDEO_CONTROL_TOKEN`). Works with the Companion module.
  Only 52 of the 167 control actions are available on the Mac so far.
- **Quit protection.** Cmd+Q while recording or streaming asks first, even if the main
  window is closed, then waits for the files to finish. It waits at most 15 seconds and
  then quits anyway.
- **Installer.** A signed, notarized `.pkg` (there is no DMG).

### Not yet on the Mac

- Program buffer (see above).
- Graphics Builder and Designer.
- The newer Windows graphics controls (1.2 and later), including the show palette editor,
  the colour picker with eyedropper and a style pack picker.
- More than 10 show inputs (Windows has 16).
- Comms (Zoom talkback). The tab is hidden until it has passed a live test.
- Browser sources and browser overlays.
- VST3 plug-ins: they can be listed, but not loaded or used to process audio.
- On a CoreVideo Tiles wall: the logo bug, a name on each tile, and other layers over the
  wall.
- WebM playback: the Media bin accepts `.webm` files, but they do not play.
- SRT and RTMP ingest.
- NDI receive.
- System audio capture. A loopback device such as BlackHole can be chosen as an input.
- Crash report upload.
- Stream codec and frame rate choices.
- Live captions: there is no transcription source.
- The input inspector beside the multiview (the Sources page shows each input's details).
- Scene automation.

## [1.5.0] - 2026-12-19

- **Pack motion.** Each graphics pack now animates in its own style, by layer role: plates, names, accents and text each move the way the pack's look calls for (#1420).
  - New moves: **Push**, **Focus pull** (the graphic arrives from soft focus) and **Overshoot** (a small settle past the end point).
  - Designer has a role picker for each layer.
  - On first launch, existing shows move to pack motion. A motion you set by hand on a row is kept, and the show file is backed up first.
  - **Office Hours keeps its 1.4.0 look.** The Q&A question, Tile names and compact Tile names play exactly as they did in 1.4.0 (#1466).
  - **Talk Studio pills fit their text.** Pills hug the text with even insets, text sits on the pill's centre line, an empty role or handle line leaves no pill, and lower thirds clear the Tile names band (#1466).
- **Bars & tone source.** A built-in SMPTE HD colour bars source with a 1 kHz tone, in the "Built in" group of the source picker (#1429). The tone is −20 dBFS, or −18 dBFS (EBU) from the Sources toolbar, and plays only while the source is on Program.
- **Every output is BT.709 limited range, and says so** (#1452). Program recording, the stream, NDI, the virtual camera and capture ISOs now use the HD colour standard and label it. Before, most outputs used the SD colour matrix, so colours were slightly off (yellows and greens most visibly), and the default GPU stream sent full-range levels with no colour label. Zoom ISOs are unchanged.
- **Clips play in sync on Windows** (#1409). MP4 and MOV clips now honour the file's edit list. Before, Windows played the encoder's lead-in, so sound ran about 21–48 ms late on AAC clips and up to 45 ms early on clips with B-frames.
- **Cold Take follow-ups** (#1410, #1413, #1415, #1416, #1417).
  - A fade away from a clip keeps the clip on Program until the fade ends.
  - Taking a clip again starts it from its first frame, not the last frame of the earlier run.
  - "Taking…" and the Program tally follow the real cut sooner (under 60 ms median, was up to 250 ms).
  - A cold Shot Layout Take shows "Taking…" and the clip it is waiting for.
  - A cold cut's first frame now lines up with its sound as closely as a warm Take.
- **NDI attribution.** Settings → Health and support has an About card with the NDI® trademark line, and every NDI control links to ndi.video. The "NDI runtime missing" warning now says what to install.
- **Security.** Dev-only `vite` updated; CI workflows use least-privilege tokens (#1463).
- **Mac.** Pack motion and the NDI attribution reach the Mac shell. Bars & tone is Windows only for now.

## [1.4.0] - 2026-12-13

- **Settings button.** A gear **Settings** button now sits at the top right of Studio, and Ctrl+, opens the same window at the section you used last. Health and support moved into the settings window (#1427).
- **OHG retired.** The OHG show engine and its tab are gone; it ran in the background and drove nothing (#1424). The typed and pasted Q&A queue works again without Mukana. Mukana questions, `ohg.gfx.*` Companion actions and saved shows are unchanged. On first launch the old OHG files move to a `retired-ohg` folder in the app data folder; nothing is deleted.
- **Clean names from Mukana.** A guest named `Bill Davis | 1685 | Austin` in Zoom shows on air as **Bill Davis**, with **Austin** as the location line on Tile names, taken from their Mukana registration (#1425).
  - A guest without a matching registration shows the Zoom name with `| PIN | Town` removed.
  - A name you type in Sources always wins. Mukana and cleaned names are never saved as typed text.
  - Sources shows where each name came from and has a Mukana PIN field. Turn it off with "Use Mukana names on screen" in the Mukana dialog.
- **Smart move transition.** A fifth Take transition: people in both looks glide to their new boxes, people in only one slide in or out, and graphics leave first and arrive last (#1421).
  - Its own time setting: 300, 500, 750 or 1000 ms (default 500). Cut, Fade, Dip and Wipe keep 300 ms.
  - A Q&A row with no question loaded is no longer put on air; "No question loaded" shows only to the operator.
- **Panelist tally page.** Panelists open tally.iamfatness.us/<show>, type their PIN once, and their phone shows red when they are on Program, yellow on Preview and green otherwise (#1426).
  - Turn it on in Settings → Tally, with the show name and the tally key.
  - Panelists are matched by the PIN in their Zoom name or by a hands-wall link.
  - An incoming panelist stays yellow until Program really shows them, including while a clip loads.
  - Measured locally: the phone changes 20 ms after the cut on Program (35 ms for 95% of changes).
  - A Studio warning shows when tally hasn't sent for 10 seconds.
- **Mac.** These changes reach Windows builds only, except the Smart move picker (#1430, #1444).

## [1.3.8] - 2026-12-12

- **Cold Takes are lossless.** Taking a clip you didn't cue in Preview now keeps the previous shot on Program until the clip's first picture and first sound are ready. Then it cuts with the clip at its first frame and its sound from the very start.
  - Applies to cuts, fades, dips, wipes, Shot Layout Takes, audio beds, and looping clips and backgrounds.
  - Typical clips land 30-80 ms after you press Take. 4K ProRes lands in about 110 ms, and AV1 in up to about 210 ms. A Take whose clips are already cued doesn't wait at all.
  - While it waits, the Take button reads "Taking…" and the status line names the clips it is waiting for.
  - Tally, the scene reported to Companion, the speaker floor and graphics change when the cut actually happens, not when you press Take.
  - Known: on a cold cut the clip's first frame is shown for one extra frame (16.7 ms). "Taking…" and tally can trail the real cut by up to a quarter second (#1415).
- **Clip audio on a cold cut** no longer loses the first 0-28 ms of the clip's sound (#1404).
- **Mac.** These changes reach Windows builds only. The Mac version gets only the picture half of the hold for now (#1408).

## [1.3.7] - 2026-12-11

- **Raised-hands Tiles wall.** People answering the current Mukana question stay on the wall as the host works through them.
  - A panelist whose hand comes up stays seated after the host makes them active, marks them answered or clears the hand, until the live question changes.
  - Pin the host and the question reader so they are always on the wall. Pins are saved with the show and matched by Zoom name each meeting.
  - Add anyone in the meeting by hand. They stay until you remove them.
  - Order: pinned people, then added people, then answerers in the order their hands came up, up to the tile limit.
  - Program stays frozen at Take. Changes made while the wall is on air apply after the cut.
  - Companion and automation can use `tiles.hands.pin`, `unpin`, `add`, `remove`, `move` and `state`.
- **Studio.** A clip or image whose shape doesn't match its box now shows whole, with a blurred fill behind it, instead of being cropped. Switch between Fill, Fit, Fit + blur and Stretch from the Studio layer menu. Layers you already set keep their mode.
- **Active speaker.** The follow-speaker spot holds the last guest who spoke and no longer goes empty when their video pauses. The host, and anyone marked "Exclude from speaker director", never takes the spot.
  - Camera off: the spot freezes on their last frame.
  - Guest leaves the meeting: the spot switches straight away.
  - A held guest stays held through mute or camera-off until you release them.
- **Mac.** These changes reach Windows builds only.

## [1.3.6] - 2026-12-08

- **Office Hours graphics.** There is a new Office Hours look with the OH2 question lower third and OH2 name plates on Tiles walls.
  - The question card shows the asker, their location, a country flag and the Mukana topic.
  - Tile name plates show only the name from "Name | PIN | Place" Zoom names.
  - Set the show palette to OH2 Teal for the OH2 colours.
- **Mukana.** CoreVideo connects to MukanaAPI.
  - Questions carry their location and topic through to the Q&A card.
  - A raised-hands Tiles view is available.
  - A full Mukana link is accepted.
  - Disconnect retries when the settings file is briefly locked.
- **Studio.** Media previews start muted, so a clip previewed on the Media page no longer plays on the PC's speakers.
- **Fixes.** Windows media audio is fixed, along with crash hardening in the monitor presenter and the shell's core output reader.
- **Mac.** These changes reach Windows builds only.

## [1.3.5] - 2026-12-05

- Windows ISO recordings now save `Program multicam.fcpxml` on Stop. Import it into DaVinci Resolve to switch any recorded camera angle on an existing live cut. The as-aired Program is also available as an angle, and the continuous Program mix stays on its own track.

## [1.3.4] - 2026-12-05

- Keep the full Participant names label readable in the 300-pixel Studio rail. Includes the recorder and graphics updates listed under 1.3.3.

## [1.3.3] - 2026-12-05

- Stopping a Windows ISO recording saves Program cuts.fcpxml beside the media. Full-screen shots link to their camera ISOs, composites keep the Program picture, and the Program mix spans the edit.
- Connect Mukana questions directly in Studio graphics and open the selected question row in Design with its saved placement.
- Build sports scoreboards with operator fields, start and stop a countdown, and drive a sports clock from the local API.

- Resize an audience question card independently of its type size and check the current and waiting questions for clipping.
- Publish operator fields, rehearse copy and motion over the Preview scene, and save the graphic to its originating playlist row.

## [1.3.2] - 2026-12-04

Windows.

- The installed app reads live Zoom speaker status so operators can hold a guest, release the hold, and exclude a fixed host from active-speaker scenes.

## [1.3.1] - 2026-12-04

Windows.

- All eight built-in graphics packs include coordinated segment openers, audience questions and bulletin sidebars.
- Graphic creation and layer editing keep the operator in the current draft. Scene menus stay attached to the selected row.
- Scenes can use Zoom screen share and follow the active speaker. A fixed host can be excluded from the speaker selection.
- Show Inputs wait for confirmed camera video before automatically assigning a guest. A guest who turns video on later becomes eligible for a free input. Screen sharing works independently of the presenter's camera.
- An assigned guest keeps their slot across camera toggles. Removing a guest prevents their camera from automatically reclaiming an input.

## [1.3.0] - 2026-11-30

Windows. The macOS app has its own version line above.

### Added

- **Studio Hour, an eighth built-in look.** The look of the approved graphics rail mockup (owner ruling 2026-12-03), pickable like the
  other seven packs: lower thirds (name on a paper bar with a blue edge, title in sky caps on ink), a name with tag, a headline, a centered
  title, a logo, a LIVE bug, a sponsor card, a countdown, a Q&A question card, a crawl with a gold tag, and Tile names plates. Its compact
  Tile names plate is 240 px wide, so on a narrow eight-person wall (273.8 px tiles) names draw at full size (34 px) instead of shrunk.
  Three palettes (Blue, Gold, Red). Fonts: Barlow Condensed and Barlow (SIL Open Font License). A show whose lower thirds use Studio
  Hour gets Studio Hour tile names.

### Changed

- **Large text draws the same from the graphics cache as without it.** Text DirectWrite draws as outlines (about 100 px and up) is no
  longer kept in the per-draw raster cache, where its edges could come out one step off. Core replies carry a smaller template catalog summary.
- **Local Q&A waits for the new question to reach Program.** When a question repeats, the queue keeps the new entry waiting until its own
  airing, even if the two submissions use the same words.
- **Tile names never draw as bare text.** A Tile names row with no look of its own now follows the show's look (the style pack most of
  the show's guest and lower third rows use), then its own customised colours, and only last Minimal Line in the show palette. Every
  plate draws a band behind the name that is never less than 25 % opaque, whatever the palette. Tile names rows the app creates follow
  the show's look instead of being pinned to one pack. Plates already on air keep their look until Hide, then Show.
- **Minimal Line 1.1.0.** Its tile name plates (now version 2) sit on a band (60 % black, or 60 % white in the Paper palette), so names
  stay legible over any picture. Its lower thirds are unchanged.

### Added

- **Q&A without the show engine.** Manage → **＋ Q&A question** adds the Q&A row to any show. Without the OHG show engine, you type or paste the questions in the row's DATA card on the Studio rail (asker optional; the question counter counts what fits on air, 256 bytes, and a longer question is refused or, when pasted, named and left out rather than cut; paste one per line, "Name: question" names the asker), reorder or delete them, and the card shows how many are waiting. Show or Cue puts the current question up (Manage's Show and Cue included; with no question to show they are refused, never an empty plate); Next moves to the next question in the list (on air it waits for Update, with no replay of the entrance); a question passed over stays waiting in its place, and at the end of the list Next stops and the card says how many were skipped. Questions are saved in the show file, a question that has been on Program does not come back after a restart, and they travel in a show graphics export. With the show engine on, Q&A works exactly as before. Manage also gets **＋ Data crawl…**.
- **Show graphics export and import.** Manage has Export… and Import…, and the row menu has Export…: a show's graphics (rows, hotkeys, slots, scene ties, palette, layouts, designs with their images, data bindings) travel in one `.cvpgraphics` file. Import is a per-item review (New, Same name, Same content; Add, Replace, Skip), scenes are matched by name with Drop tie for the rest, the current graphics are backed up first (`backups\before-import-*.cvpgraphics` plus a `.bak`), and Program never changes (a replaced on-air graphic turns amber). Sign-ins, feed tokens, font files and the built-in packs are never included. The checksums detect damage, not who made the file. Adds `graphics.show.export` and `graphics.show.import`, which only touch the graphics folder's `exports` folder. The Tie to scene menu access key moved from E to I.
- **Scene-tied graphics.** Tie a graphic to scenes (Tie to scene in the row menu or Manage Scenes: Only in, or All except) and a cut
  between scenes brings it and takes it away. One core decision covers a Take, Auto, a multiview solo and a layout Take. Preview shows
  "with <scene>" before the Take, an operator Hide holds until the next entry, and the Take's own graphics win. Purple scene badges
  mark tied rows; shot layouts can be converted to ties through an offer that is never silent. Adds `graphics.playlist.ties.set` and
  `graphics.cut.ties`.
- **Graphics slots.** A graphic now claims a place on screen: showing a second Lower third replaces the first, a bug and a clock coexist, and a full-screen card (the Sponsor row) hides the Lower third and restores it when it leaves. Each row has a default slot by kind (override in Manage or the row menu, or Stack instead), the rail says "will replace ..." before every Show, and hidden graphics show as held chips. Two show settings choose overlap or wait when replacing and whether a Lower third hides Tile names. Held rows are reported to Companion and OSC.
- **Row thumbnails.** Rail and Manage rows show a small picture rendered by the core from the row's template and text. The pictures travel in their own request, fetched only when one changes, so no operator command or status update carries them.
- **Graphics template catalog off the reply path.** On Windows the template library (about 184 KB) no longer rides every graphics command reply and status update; the shell fetches only the templates that changed, in the background, so operator presses are not slowed by it. The Mac shell is unchanged.
- **Smart tile names.** A Tile names row puts a designed name plate on each named person in a multi-up scene, placed by the core every frame so plates follow swapped tiles and screen shares get none. Plates use the pack's own tile-name style (all eight packs), switch to a compact plate when the tile is under 180 px or the full plate does not fit (a 16-up is compact), and disappear under 90 px. Names come from Sources, then Zoom; junk names (device names, emoji, e-mail) are flagged with Fix name, and Hide tile name removes one person. On a one-up scene the row stays armed and appears on the next multi-up cut. A rename of a plate on air waits for Update on air. Names leave with the picture on any scene change; the 200 ms fade is for joins and leaves inside a scene. Show and Hide are one group command; layouts, scene ties, Companion and OSC (armed) work with the row, and the rail has a People list and one grouped ON AIR chip. "Name each tile" becomes a one-time tie of this row to those scenes (backup `pre-name-each-tile`). The core now holds up to 32 graphics (on air, cued, held or armed), up from 8.
- **Shot layouts refuse graphics that would hide each other.** A layout whose rows cannot both be on air after one Take (a
  Full screen with a Lower third or Tile names, or a Lower third with Tile names while "Lower third hides tile names" is on) is
  disabled with the reason and refused before its scene is staged, instead of claiming both ride the Take.
- **Studio graphics rail.** Graphics now run from a rail on the right of Studio: ON AIR (what is live and cued, with time on
  air and "hides in Ns"), SHOW GRAPHICS, SHOT LAYOUTS and a quick EDIT. It opens expanded at 380 px, resizes from its left edge
  (300 to 560 px) and collapses to a 44 px column that still shows what is on air (red) and cued (green). The Graphics tab is now
  Design | Manage; Manage edits the playlist and has no Show or Hide.
- **Keyboard.** F1 to F12 toggle a graphic on air and off; Ctrl+F1 to F12 cue it; Shift+F1 to F11 cue a shot layout;
  Ctrl+Shift+F12 clears everything (asking first). The Menu key opens a row's menu, and right-click does too.
- **Update on air.** Fix a typo in a graphic that is already on Program and press Update: only the edited text changes, with no
  replay of the entrance. Edits stay in Preview until you do.
- **Web page and Caption rows**, and **Q&A and Headline rows** when the show engine is on, sit in the same list with the same
  buttons. Nothing is shown automatically; a new question waits for Approve, and on air it asks for Update.
- **A full show never stops on the graphics limit.** Hidden graphics stay loaded in the core, so a busy show can reach its 32. A Cue or
  Show that would go past it first releases one hidden graphic nothing is using (least recently used first; never one on air, cued,
  held, automated, tied to the Program or Preview scene, or a Tile names plate in use) and tries again; Hide releases an ordinary
  graphic after its exit when the core is nearly full. If nothing can be released the refusal says "The show already has 32 graphics
  loaded. Hide or remove one, then try again." everywhere (rail, Companion, OSC, control API), never the core's code.
- **Companion** gets a toggle, Cue and Update preset per graphic with red (on Program), green (cued) and amber (update waiting)
  feedback, plus `graphics.row.toggle`, `graphics.row.update`, `graphics.palette.updateOnAir`, `graphics.layout.cancel` and
  `graphics.data.publish` actions.

### Changed

- One vocabulary everywhere: Cue, Show, Hide, Remove cue, Update, Clear all. Red means on Program, green cued, amber an update
  waiting.
- Graphics no longer grey out together while one is busy, refusals show on the row that was refused, and Remove asks first.
- `graphics.graphic.toggle` now toggles a playlist row by its id.
- Hiding a Caption row takes the caption off Program (the core now accepts an explicit caption clear), and the row reads on air
  only while the core shows its text. Duplicate is not offered on Web page and Caption rows: one row drives one graphic.
- A second F-key, Companion or API press while a graphic is still coming up hides it once it lands, instead of replaying the
  entrance. Keyboard focus stays on the rail button you pressed while the rail updates.
- Arming scene-tied graphics (after a core restart, a palette edit or a roster change) no longer makes F-key presses wait for it: a press
  runs between two arm steps.
- A style-pack graphic cued while the template library is still loading (just after a start or a core restart) plays its pack's own
  entrance, not the default fade.
- **Right-click and jump to edit.** Right-click (or the Menu key) a source row, multiview tile, scene button, graphic row or chip, shot layout, Program or Preview monitor, or audio strip for a menu of what you can do with it, and Edit… takes you to where it is edited. Back (or Alt+Left) returns to Studio as it was, including the scene on Preview. Anything that changes Program says so in its label, such as Hide <name> from Program and Mute (Program audio). Disabled items say why. New `ui.edit.open` and `ui.edit.back` control actions (Windows only). Shift+F10 is still shot layout 10. There is no Snapshot item yet.

### Upgrade notes

- **The first launch of 1.3.0 keeps a copy of your 1.2 files.** Before any 1.3 upgrade step or any new kind of graphics row is
  written, it copies, once (the production settings file is first re-saved by its loader with only additive fields that v1.2.0 ignores, so
  that copy is the same settings with those fields added):
  - the graphics document `%LOCALAPPDATA%\CoreVideoPro\graphics\default.json` to `default.json.pre-1.3.0-<yyyyMMddHHmmss>.bak`;
  - the production settings `production-output-preferences.json` (in the app's local data folder:
    `%LOCALAPPDATA%\Packages\<CoreVideo Pro package>\LocalState` for the installed app, else `%LOCALAPPDATA%\CoreVideoPro`) to
    `production-output-preferences.json.pre-1.3.0-<yyyyMMddHHmmss>.bak`.

  Each copy sits beside its original. launch.log lists both paths (`upgrade: pre-1.3.0 backup: ...`), and the first upgrade notice in
  Manage names them. If a copy cannot be written, the upgrade steps wait and the next launch tries again.
- **Why you need it to go back.** v1.2.0 cannot read Web page, Caption or Tile names rows. 1.3 creates them by hand, from
  `graphics.caption.set` (Companion or a script), from a browser overlay, and in the Tile names and Name each tile upgrade steps. With
  any of them in the document, v1.2.0 opens graphics read-only and empty. 1.3 also removes the converted legacy overlays and the
  per-scene "Name each tile" option from the production settings.
- **Rolling back to v1.2.0.** Quit CoreVideo Pro. In each folder above, rename the current file aside (for example to
  `default.json.1.3`), then rename the `.pre-1.3.0-<yyyyMMddHHmmss>.bak` copy to the original name (`default.json`,
  `production-output-preferences.json`). Delete `graphics\pre-1.3.0-backup.json` (the flag that says the copies exist; if it stays, a later upgrade takes no fresh copy). Then install and start v1.2.0. Anything you changed in graphics or settings after the
  upgrade is lost, including every Web page, Caption and Tile names row. The older per-step copies (`default.json.pre-tile-names-*.bak`,
  `default.json.pre-name-each-tile-*.bak`) were taken later, so use the `pre-1.3.0` copies.

### Removed

- The legacy lower-third keyer, the "Use in Studio" look assignment and the "Existing overlay controls" drawer. Old overlays are
  converted to playlist rows once. `graphics.studio.assign` and `graphics.authority.set legacy` are refused with a retired
  message.

### Fixed

- Windows Program recovers automatically when its frame buffer can allocate again. Studio and Diagnostics show the failure while the app retries.
- Hiding the lower third could leave the legacy graphic on Program when a Guest row existed (#1166). Fixed in code; pending
  verification on an installed build.

## [1.2.0] - 2026-11-28

Windows. The macOS app has its own version line above.

### Added

- **Show colour palette (graphics styles slice 1, #1271).** Brand colours are set once per
  show and recolour every graphic that uses `brand.*`. The old brand kit migrates into the
  palette. Graphics already on air can be recoloured in place with Update on air.
- **One colour control everywhere (#1274, #1276).** Every colour setting uses the same picker,
  with recent colours and contrast checks. You can freeze the preview and pick a colour from it
  with the eyedropper.
- **Richer graphics looks (#1269, #1272, #1275, #1270).** Text tracking, italic and caps;
  angled, multi-stop and radial gradients; polygon and skewed plates with shape shadow and
  glow; and true backdrop blur ("glass") plates, on D3D11 and Metal.
- **Motion polish (#1273).** Feathered reveals, word and line builds, a shine sweep and pulse
  loops.
- **Seven built-in style packs (#1278, #1277, #1279).** Corporate Clarity, Esports Neon,
  Minimal Line, News Signal, Sports Kinetic, Talk Studio and Worship Grace: 50 templates,
  21 palettes and bundled OFL fonts. Packs load at startup and do not count toward the library
  limits. The Graphics Builder is reshaped around packs.

### Changed

- **The Graphics Designer canvas redraws live (#1280, #1281, #1282).** While you drag,
  resize or type, the preview redraws up to the display rate instead of every 100 ms. In a
  measured drag this went from 2 to 55-62 frames per second, with about 17-29 ms from edit to
  frame; typed text appears in about 13-15 ms. The preview is still drawn by the same renderer
  as Program. The selection outline stays where you drop it. A drag, a burst of arrow-key
  nudges, or a typed word is one Undo step. Text and shadow rasters are cached, so moving a
  layer redraws only that layer; output is byte-identical to before.

### Fixed

- **Barlow weights drew as SemiBold on Windows.** Pack fonts now register under the family,
  weight and style each pack declares.

## [1.1.0] - 2026-11-27

Windows. The macOS app has its own version line above.

### Added

- **16 sources (#1041, owner ruling 2026-11-13).** Show Inputs and the multiview wall hold
  16 sources (was 10). Pro pulls at most 8 Zoom video feeds, all inside the 1080P grant; the
  other slots take NDI, SRT (CoreVideo Edge), RTMP, webcams, screens or clips. Roster
  auto-assign fills at most 8 Zoom slots; a Zoom guest placed by hand counts toward the 8, and
  a camera-on guest past the budget shows "no video: subscription limit (8)" instead of a
  frozen tile. SRT and RTMP ingest take 16 sources each (SRT ports 10000-10015). The wall
  keeps its layout through 12 sources and uses three rows at 13-16. A saved multiview count
  of 10 (the old maximum) moves to 16 (preferences v18). GPU tiers are unchanged (9 tiles
  under 8 GB). ISO stays at 8. See `docs/reference/show-input-capacity.md`. The 16-source
  render budget (#517) has not been measured on a live show.

### Fixed

- **Long crawls play.** A crawl longer than about two screen widths failed with "Graphics
  preparation exceeded its admitted budget." It is now admitted at its real size.
- **Graphics text weight no longer depends on the PC's ClearType tuning.** Overlay text is
  drawn with fixed grayscale settings, so a template looks the same on every machine and
  matches the Mac.
- **A corrupt PNG in a graphics template fails clearly.** A PNG whose pixel data is damaged
  used to air as an empty image with no warning. It now fails with "Graphics image could not
  be decoded: <id>".
- **An audio bed that stalls can recover.** An audio-only clip that stopped for 6 seconds
  could stay silent until the operator pressed Play, which restarted it from the beginning.
- **SRT destination hosts.** A host can no longer add `srt://` options through an IPv6 zone
  id, and a bare IPv6 address is no longer misread as host plus port.

## [1.0.0] - 2026-11-11

### Added

- **NDI output independent of streaming.** NDI has its own on/off (`NdiOutputEnabled`, preferences
  v16; the old stream NDI tick does not carry over), a Studio footer tile and a Settings switch,
  and runs without Stream or Record. Stream validation, start proof, readout and the close guard
  ignore NDI. Control actions `transport.ndi.set`, `transport.ndi.toggle`,
  `transport.ndi.graphicsKey.set` (replaces `transport.stream.ndi.graphicsKey.set`); state
  `ndiOutputOn`, `ndiOutputStatus`; OSC `/cvp/state/ndi`. See
  `docs/reference/stream-destination-control.md`.
- **Catalog scenes are deletable and restorable (#1070).** Intro, Interview, Speaker + Slides,
  Panel and Closing can be removed like custom scenes; only the on-air scene and the last
  scene are protected, and a removal survives relaunch (`RemovedCatalogSceneIds`, preferences
  v15). New scene gains Panel grid and Closing starters plus "Restore starter scenes"; the
  control API gains `scene.list` (read) and `scene.restoreStarters`. Magic Scene presets fall
  back to the first scene when their catalog scene is gone, holding instead of cutting, and the outputs drill verifies
  its scene exists before cueing it. See `docs/reference/scenes.md`.
- **NDI graphics key (fill+key) output (titler spec Phase 1).** A second NDI source,
  `<NDI program name> Graphics`, carries only the native graphics on Program over
  transparency as BGRA with straight alpha, so a downstream switcher, vMix or OBS can
  key CoreVideo's graphics over its own picture. Toggle in Production settings, NDI;
  control action `transport.ndi.graphicsKey.set` (renamed); persisted with the output
  preferences. The key is matched to the delayed Program frame when a Program buffer is on,
  turns transparent and reports `key-stale` when no fresh graphics readback arrives for
  250 ms, and a key that cannot be sent is dropped on its own without stopping the stream.
  Program output is unchanged. Not yet verified on a live receiver. See
  `docs/reference/ndi-graphics-key.md`.
- **Control API `scene.cueWithRoutes` / `scene.route.set` (#861).** A controller can cue a
  scene to Preview and point named routes at Show Input slots over `POST /invoke` (JSON
  `{routeId: slot|null}`, or one `sceneId, routeId, slot` triple). Unknown scene, route or
  slot is `422` and changes nothing. A successful invoke reports `previewSceneId` of the
  Preview scene actually queued. `input.assign` still only fills a slot; `transport.take`
  still swaps Preview to Program. GET `/snapshot` `programFrame.videoSources[]` remains
  the Program proof.

- **One version, stamped everywhere (beta D1).** `scripts/stamp-version.mjs` makes
  `package.json` the single version source of truth: it rewrites the appxmanifest
  `Identity Version` (x.y.z.0) and the csproj `ApplicationDisplayVersion` /
  `ApplicationVersion`, idempotently and without reformatting the files. Both
  packagers stamp before staging, `npm run bump:version` stamps after bumping, and
  a new CI `version-sync` job (`node scripts/stamp-version.mjs --check`) fails the
  build with a diff-style report when any source drifts. npm scripts:
  `stamp:version` / `stamp:version:check`.

- **Unified Studio multiviewer + Program/Preview and Multiviewer pop-outs.** The Studio center
  is now ONE unified multiviewer (ATEM/Riedel-style, `pgmPvwTop`) that ALWAYS shows the
  PROGRAM + PREVIEW cells (top, red/green tally) over the enabled Show-Input source tiles
  (below), core-composited into a single shared texture — no separate monitors + duplicate
  strip, and no view toggle (an earlier opacity toggle was dropped because overlapping
  `SwapChainPanel`s bleed through XAML opacity). Two pop-outs to drag onto a second display:
  **Multiviewer** (`MultiviewPopoutWindow` — the main view unbinds the single-consumer
  keyed-mutex texture and shows a "Pop in" placeholder so only one window presents it) and a
  dedicated **Program/Preview** (`ProgramPreviewPopoutWindow` — presents the separate
  program/preview shared textures, so it can run alongside the multiviewer). Default multiview
  layout is now `pgmPvwTop`, with the broadcast-standard geometry: **PREVIEW on the left,
  PROGRAM on the right** (core `CompositorLayout` swap, locked by a new native test), and the
  source wall now holds **up to 10 tiles** (matching the 10 Show Input slots; wraps to two
  rows above 5 so a full wall stays readable). Rig-validated: PVW-left/PGM-right cells
  composite the real bus content, source tiles render live, both pop-outs work, zero
  `CoreMessagingXP` crashes. **Drag-drop tile reordering**: dragging one source tile onto
  another swaps the two Show Input slot assignments (the wall order IS the slot order) —
  with a floating label ghost + drop-target highlight during the drag; a small press-release
  still cues the source to preview. Works in the main multiviewer and the pop-out. The drag
  steals the pointer capture from the tile button on activation so the gesture is reliable
  and a drag never fires a stray cue click. Rig-validated end-to-end (tiles visibly reorder,
  swap logged, zero crashes); swap logic unit-tested (cross-kind, assigned↔unassigned, no-op).

- **Remote control HTTP + WebSocket transport (Phase 2a).** Alongside OSC, an
  `HttpControlServer` (HttpListener) exposes the same control surface over HTTP:
  `GET /manifest` (the action/feedback contract), `GET /state` (current state,
  camelCase JSON), `POST /invoke` (`{ "action": "...", "args": [...] }`), and a
  `/ws` WebSocket that pushes a fresh state snapshot on connect and on every change.
  Optional bearer-token auth. Wired into `MainWindow` (127.0.0.1:8011 by default;
  `COREVIDEO_HTTP_PORT` / `COREVIDEO_CONTROL_TOKEN` / `COREVIDEO_OSC_LAN=1`). OSC and
  HTTP feedback field names are now identical (both the camelCased `ControlState`
  property names), so a client sees one consistent feedback contract. Fixed a WS
  close-handshake bug (the server now acks a client-initiated close) and serialized
  WS sends (concurrent broadcasts can't reset a connection). Unit-tested (router
  manifest/state/invoke/errors, HttpListener loopback GET/POST, WS initial + push,
  bearer auth).
- **Bitfocus Companion module (Phase 2b).** New `companion-module-corevideopro/`
  (Node/TS) that remote-controls CoreVideo Pro over its HTTP/WebSocket control API.
  Actions are generated **live from `GET /manifest`** (so the button set always
  matches the running app); feedbacks (recording/streaming/engine/lower-third/
  automation flags) and variables (program/preview scene, statuses, multiview layout,
  …) stream over the `/ws` WebSocket; ready-made presets for Take, Record, Stream,
  Engine, Lower-third, and Auto-assign are included. Configurable host/port/bearer
  token; typechecks against `@companion-module/base`. See its README for build +
  sideload steps. (Needs an `npm install && npm run build` + a Companion sideload to
  validate end-to-end.)

- **Remote control foundation + OSC (Phase 1a).** New transport-agnostic
  `CoreVideoPro.Control` library that defines the whole remote-control contract:
  a stable, dot-namespaced **action registry** (`transport.take`,
  `transport.record.set`, `scene.select`, `input.assign`, `input.name`,
  `graphics.lowerThird.toggle`, `audio.monitor.set`, `multiview.layout.set`,
  `automation.autoAssignInputs.set`, …) with typed param schemas; a flat
  `ControlState` feedback model; a dependency-free **OSC 1.0 codec** and a UDP
  `OscControlServer` that routes `/cvp/<action>` datagrams onto an
  `IControlSurface` and pushes `/cvp/state/*` feedback on change; and a
  machine-readable `ControlManifest` (the contract a Bitfocus Companion module is
  generated from). Fully unit-tested (codec round-trip incl. bundles, registry
  binding/coercion, routing, feedback, UDP loopback).
- **Remote control WinUI adapter + OSC lifecycle (Phase 1b).** `StudioControlSurface`
  maps every registered action onto the operator `StudioViewModel`
  (commands + bound properties), marshaling each invocation onto the UI thread to
  avoid the CoreMessagingXP fail-fast, and pushes debounced feedback on state change.
  `MainWindow` starts an `OscControlServer` on launch (localhost:8010 by default;
  `COREVIDEO_OSC_PORT` / `COREVIDEO_OSC_LAN=1` to change) and disposes it on shutdown,
  so control surfaces / a Companion module can now drive Take, record/stream/engine,
  scene select, input assign/name/in-show, lower-thirds/captions, audio monitor/limiter,
  multiview, and automation. A coverage test asserts the adapter handles every
  registry action. (Live OSC→UI validation is a rig step.) An HTTP/WebSocket transport
  and the `companion-module-corevideopro` package are the next increments.

- **Nameable sources + auto-assigned Show Inputs.** Each Show Input now has an
  editable display name (the new NAME column in the Inputs tab) that defaults to
  the Zoom participant / UVC device / media asset name but can be overridden; the
  override feeds the **auto lower-thirds** and the multiview labels, and persists in
  `production-output-preferences.json` keyed by canonical source id
  (`zoom:`/`capture:`/`media:`). Separately, an **Auto-assign inputs** automation
  toggle (default on) fills FREE Show Input slots with newly-joined Zoom
  participants without disturbing operator- or capture-assigned slots, keeping each
  participant in a stable slot and freeing slots when participants leave.

- **Overlay / lower-third / caption rasterization (Item 9)**: overlays now render
  real content instead of colored rects. A shared layout resolver
  (`OverlayTileRaster::computeOverlayTileLayout`) defines the band, accent bar,
  image slot, and text-line geometry once; the portable CPU preview rasters it
  with a full-ASCII 5x7 bitmap-font tile, and the Windows D3D11 compositor
  rasters the same geometry with DirectWrite/D2D antialiased text (brand font
  family) plus a real WIC `imageUri` decode, rendered zero-copy into a GPU
  texture via a D2D DXGI-surface render target. Rasters are cached by content
  signature and re-run only when content changes — keyPhase animation stays a
  composite-time transform. Caption speaker attribution now uses the secondary
  brand accent so it reads distinctly from the accent bar.

- **GPU core-composited multiview**: the C++ core composites the whole multiview grid
  into ONE keyed-mutex DXGI shared texture (replacing per-tile swap chains and CPU
  tiles), presented by a single WinUI surface with overlay labels, red/green tally,
  audio meters, and a clock; four operator-selectable layout modes (grid,
  pgm/pvw top, pgm/pvw large, pgm/pvw side) with aspect-correct 16:9 tiles.
- True multi-layer **PREVIEW composite bus** (core + WinUI + multiviewer).
- **Phase 2 threading decouple**: audio mix/route, monitor render, BS.1770 loudness,
  encoder submit, and output-sender sync moved off the render/command threads onto a
  dedicated ~50Hz worker with a two-lock (`coreMutex`/`audioOutputMutex_`) discipline;
  empty `media-core-sync` polls no longer run a heavy tick. Render thread is
  video-only, targeting locked 60fps.
- **Phase 2 increments 3 + 6 (threading leftovers)**: Zoom engine stdin writes moved
  off `coreMutex` onto `ZoomEngineRuntime`'s outbound FIFO queue + dedicated sender
  thread (ordering preserved; subscription dedup keyed at enqueue; engine
  restart/shutdown drop queued lines for the dead process and log — a wedged engine
  pipe can no longer stall the command/spine path), plus a `coreMutex` hold-duration
  guardrail (`core/LockHoldGuardrail`) enforcing the sub-ms hold contract with
  per-site telemetry and rate-capped warnings (opt-in strict abort via
  `COREVIDEO_LOCK_GUARDRAIL_STRICT=1`); sanctioned long-hold sites carry their own
  budgets. Lock order is now `coreMutex → audioOutputMutex_` and
  `coreMutex → ZoomEngineRuntime::mutex_ → ::sendMutex_`.
- **60fps pipeline**: zero-copy Zoom I420 ingest and a precise render-loop pacer.
- Preview/program parity fixes: per-participant color grade applied to source exports
  (brightness parity) and preview-freeze fixes when a source is in both preview and
  program.
- Native Studio **Routing tab** with an audio crosspoint gain matrix: assigned
  Inputs (1–10) plus the Zoom program mix and media as rows, program/ISO/monitor/
  stream buses as columns, and per-crosspoint on/off + gain (dB) editing, wired to
  the native core via `sync-audio-routing-matrix`.
- Real program-audio pipeline in the C++ media core: PCM routing matrix with
  program/ISO taps, WASAPI monitor output (dev-gated), a BS.1770 master loudness
  meter on the program tap, and per-bus insert dynamics (compressor + limiter).
- Recording now muxes the real composed program frame plus real program audio and
  honors the requested resolution/fps from the recording command.
- RTMP sender feeds the real program-audio tap (falling back to silence only when
  no PCM is available that tick) and resolves an H.264/AAC codec-compatibility
  matrix before encoding.

### Fixed

- **Multiview PGM/PVW: the Preview cell no longer shows an arbitrary roster
  source.** In the Program/Preview multiviewer layouts, when nothing was cued in
  preview the PVW cell fell back to `multiviewSources_.front()` — a fixed first
  roster source that never reflected the preview bus and never followed a Take.
  The PVW cell now renders only the live preview composite (`previewSceneRoutes_`,
  which swaps on Take) or stays empty when nothing is cued, mirroring an ATEM PVW
  bus; its tile carries no pinned `sourceId`, so a click is a no-op rather than
  cueing an unrelated source. (The broader "content doesn't swap after Take with a
  scene cued" report is a separate production-sync round-trip question that needs a
  rig `media-core.log` check — the composite path itself is correct.)
- **Recording/encoder overload resilience: the audio worker no longer collapses
  and stop-recording can't be starved under load.** Under a worst-case soak the
  audio/output worker fell from 47 to 0.6 ticks/s and the operator couldn't stop
  recording for minutes. Root cause: the worker called `encoder->submit`/
  `submitAudio` synchronously while holding `audioOutputMutex_`, so a blocking
  Media Foundation `WriteSample` (disk stall) wedged the worker — and stop-recording
  needs that same lock to finalize the container. The new `AsyncEncoderSink`
  decorator (wired in for the live server only, via `createLiveServerModules`)
  drains the encoder onto a dedicated writer thread: `submit`/`submitAudio` are
  non-blocking enqueues with a **drop-to-latest** backlog cap (recording degrades to
  a lower fps instead of collapsing), `stopRecording` returns instantly (finalize
  runs async), and teardown finalizes within a **bounded grace** (then detaches so
  shutdown never hangs). Separately, the `JsonRpcServer` command loop now
  **coalesces stale `media-core-sync` batches** — a sync that already has a newer one
  queued behind it is answered from the current snapshot without the expensive
  apply/render pass, so a command backlog can't delay the level-triggered
  stop-recording (in the newest sync) by minutes. Every request still gets a
  response.
- **Zoom engine IPC no longer collides with the OBS zoom plugin.** The engine's
  named pipes, unix sockets, and shared-memory regions previously used fixed
  names on the shared `ZoomObsPlugin_` base, so whenever OBS (with
  `obs-zoom-plugin`) was running, every join failed with "Timed out connecting to
  Zoom engine IPC." The parent (`ZoomEngineProcessClient`) now generates a
  per-instance token (`<pid>-<spawn#>`), passes it to the engine via
  `--ipc-token`, and both sides splice it into every IPC name
  (`ipc_pipe_p2e`/`ipc_sock_p2e`/`ipc_shm_prefix` in `engine-ipc.h`). This also
  lets two CoreVideo Pro instances run side by side without corrupting each
  other's video. Real and fake engines both honor the token.

### Known gaps

- SRT **output** is not yet implemented; live UVC/DeckLink/AJA frames
  do not yet reach the core. See `docs/native-production-completion-plan.md`.
  (Overlay / lower-third / caption **text rasterization** shipped 2026-07-02: the
  D3D11 compositor rasters real DirectWrite text + WIC images via a D2D
  DXGI-surface render target, cached by content signature; validated on-GPU by
  pixel tests and live in the app at 60fps. The portable CPU/preview path
  rasters the same `computeOverlayTileLayout` geometry with the full-ASCII
  bitmap-font tile, so preview and program agree by construction.)
- The **alpha validation pass** (`docs/alpha-plan.md` Tracks A–F) has not been
  executed: no live-Zoom proof, record/stream soak, or clean-machine packaging
  evidence yet — including the ≥10-minute audio-glitch-freedom soak for the Phase 2
  threading decouple.
- No production code signing / notarization or auto-update channel yet.

## [0.1.0] - 2026-06-15

### Added

- Native desktop architecture: **WinUI 3 (.NET 9)** shell embedding the React/Vite
  operator UI, talking to a **C++ media core** over a typed JSON-line
  command/snapshot protocol, with a Node.js mirror for in-container parity.
- CI gates: segmented vitest (unit + integration), Node media-core tests, C++
  media-core stub build with a contract-parity gate, and a Windows WinUI publish
  gate.
- Windows packaging via the WinUI shell (`npm run pack:native`,
  `npm run pack:native:msix`) with optional local dev signing.
