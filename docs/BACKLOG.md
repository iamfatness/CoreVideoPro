# CoreVideo Pro — ranked backlog

**Owner release-scope decision, November 9:** defer the legacy scene director
tracked under [#668](https://github.com/iamfatness/CoreVideoPro/issues/668).
Exclude Set & Forget and old Magic Scene from the first release, including
background and remote activation. Preserve CoreVideo Tiles and manual Take.
Implementation contract: [first-release scene control](reference/first-release-scene-control.md).
This is a release exclusion, not completion of the deferred director's acceptance.

## Now

The owner ranks work. Use only this section for dispatch. Confirm acceptance in the linked issue, current code and release tag. A merged PR can still need a rehearsal. Historical schedules below have expired.

**v1.6.0** (owner approved 2026-12-24, goals and acceptance: [release goals](release-goals/v1.6.0.md)). Order within the release is Claude's proposal; the owner can re-rank.

| Order | Issue | Scope and acceptance |
|---|---|---|
| 1 | [#1573](https://github.com/iamfatness/CoreVideoPro/issues/1573) | **Done (#1576).** Licence launch gate ships off: one release setting (`native-shell/LicenceGate.props`), tests for no-sign-in start and Settings → Account sign-in. Licensing is dormant: nothing is watermarked, and a sign-in while running changes nothing on air. |
| 2 | [#1521](https://github.com/iamfatness/CoreVideoPro/issues/1521) | **Done (#1582).** Buffered 4K Program recording records 4K frames from a Program-size tap. 4K outputs drill owed before the release. |
| 2b | [#1577](https://github.com/iamfatness/CoreVideoPro/issues/1577) | **Blocker (owner 2026-12-25):** every media clip plays silent; clip audio never reaches the audio engine. Root cause, a failing-then-passing core test, live check with sound on Program, meters and the recording in sync. **Partly addressed (#1583):** clips whose audio Media Foundation refuses play through a cached FFmpeg conversion (fixes #1407) and the A1 media strip shows the clip's audio status. That every clip has sound is not proven; the owner's live check is owed. |
| 2c | [#1590](https://github.com/iamfatness/CoreVideoPro/issues/1590) | **Done (#1601, #1635); #1590 and #1602 closed. Owner check on beta-2026-12-29-6270f1e: the AV1 clip at its native rate on Program.** Was a blocker (owner 2026-12-25): media clips decoded on the CPU on Windows; an AV1 1080p29.97 clip presented 17.7 of 29.97 fps on Program. Fix: hardware (DXVA) decode through Media Foundation into GPU frames for the compositor, CPU path only when no GPU decoder exists (one `[media-decoder] ... software decode (reason)` line per open, `mediaSources[].videoDecode`). Acceptance: the owner's AV1 clip and a 4K H.264/HEVC clip present at their native rate on Program over 60 s (presented/s = decoded/s = clip fps), CPU use drops, media tests pass, a hardware-path test. Merged as #1601. [#1602](https://github.com/iamfatness/CoreVideoPro/issues/1602) (the AV1 clip plus two 4K60 loops at once held the 4K pictures at each loop point): root cause, each clip reader left every stream selected and Media Foundation queued the unread one without bound (the AV1 clip's float PCM audio, +34 MB/s); fix, each reader selects only its own stream (#1635). |
| 2d | [#1610](https://github.com/iamfatness/CoreVideoPro/issues/1610) | **Done (#1624), #1610 closed.** In v1.6.0 (owner ruling 2026-12-26): scenes reorder in the Studio rail and the Sources scene list (drag, Move up / Move down, Alt+Up/Down); the order persists (prefs v21) and is the order of `scene.list` and Remote TD; Remote TD scene keys stay with the scene. |
| 2e | [#1612](https://github.com/iamfatness/CoreVideoPro/issues/1612) | **Done (#1615), #1612 closed. Owner check on beta-2026-12-29-6270f1e: a canvas change mid-stream.** Was a blocker (owner 2026-12-26): YouTube got black with canvas 4K + stream 4K HEVC GPU-direct over E-RTMP. Root causes: the stream profile overwrote the canvas in the core, and the GPU encoder's private copy was its encoded size, so the copy from a Program texture of another size never happened (black, 84 bytes a frame, health `ok`). Fix: canvas applies live and only from Settings' canvas; every output scales from Program to its own size; `EncodedPictureWatch` raises "No picture" (STREAM cell, `operatorAlerts.outputsWithoutPicture`). Owner live check (4K canvas, 4K and 1080p HEVC stream to YouTube) owed. |
| 2f | [#898](https://github.com/iamfatness/CoreVideoPro/issues/898), [#1628](https://github.com/iamfatness/CoreVideoPro/issues/1628), [#1629](https://github.com/iamfatness/CoreVideoPro/issues/1629), [#1636](https://github.com/iamfatness/CoreVideoPro/issues/1636) | **Done (#1637, #1652); all four closed.** Flaky native tests blocked the cut (owner 2026-12-26). #1628: test race on the two-tick cold release (product order correct); the cold-hold cap clock is now injectable so cold-cut tests never race the 750 ms cap. #1629: product fix, the GPU encode thread is now an MMCSS video worker (it dropped frames when parked under load); the probe's producer runs with the render thread's scheduling, and the bitrate and no-destination legs judge missing frames by the encoder's own count (`skippedProgramFrames()`, #1612) instead of a chunks/s proxy. #1636: no ISO media lost (every frame and the audio written); under a concurrent suite other processes held the hardware encode sessions, so Media Foundation served hardware-planned ISOs with the software MFT, which the stream already reports (`fallbackReason` hardware-requested-software-used, #935). The test now judges planned placement exactly and the measured path as hardware or a reported fallback. #898: see its row below. Proof: 100 runs each under a concurrent full suite, then a green full suite. |
| 2h | [#1674](https://github.com/iamfatness/CoreVideoPro/issues/1674) | **Done (#1681, follow-up #1686 for #1685), #1674 closed. Owner check on beta-2026-12-29-6270f1e: the outputs drill including the virtual camera.** Was a blocker (outputs zero tolerance): a live canvas change lost 2-6 Program frames per switch on every output. The live drill (2026-12-27) showed the stream counting its losses, the recording counting them as a timestamp gap, and NDI and the raw FFmpeg path not counting them. Coordinator call: every output keeps a continuous frame grid and counts holds. The fix does three things. (1) A missed slot is delivered as a counted held repeat on every buffered output. (2) The drill judges repeats against `heldDeliveries`, NDI at the sender, and the virtual camera with a scaled counter decode. (3) Each buffer build's slowest steps are logged. The live drill with the fix (2026-12-28, on #1674) had no missed slots at the switches, the switch frame fell from 71-84 ms to about 12 ms, and the Program recording, stream and NDI sender passed; the virtual camera was not run live. |
| 2g | [#1669](https://github.com/iamfatness/CoreVideoPro/issues/1669) | **Done (#1671), #1669 closed. Owner check on beta-2026-12-29-6270f1e: live 4K render time.** Was a blocker (owner 2026-12-27): at a 4K canvas, RENDER read 8-15 ms of 16.7. Root cause: Program waited under coreMutex for a 59.94 capture card's next frame, up to (depth − 1) × 16.7 − 8.33 ms, about 25 ms at depth 3 (every canvas above 1080p, #1640). It is not GPU cost: the 4K composite never took 8 ms. Fix: capture-clock sources (the card) waited for at most 1.5 ms whatever the depth, while CPU-prepared sources (Zoom, clips, browser) keep the depth-derived budget; a late capture shows its previous arrival as a counted hold (`capture-arrival-late`, #1038) and the capture clock steps back; a `program-ready-wait` phase; `[program-buffer-prepare]` as p50/p95/max. Acceptance: isolated-profile 4K run with the HD60 S+ solo on Program and vcam on. Holds over 8 ms stay rare, RENDER p95 is under 4 ms, and repeats are counted. A true 60 fps source shows no repeats. Separate follow-ups: the ProRes background `OH2_EarthBG_03-HQ.mov` decodes in software FFmpeg at a fixed 1920x1080 BGRA (about 2.8 cores), and zoom-engine uses about 1 core per feed. |
| 2h | [#1679](https://github.com/iamfatness/CoreVideoPro/issues/1679) | **Done (#1682), #1679 closed.** Was a blocker (the #1674 drill, 2026-12-27): a graphics fade to black raised "no Program picture in srt" (a black Program encodes tiny). Fix: the verdict is whether Program pictures reach the encoder (the GPU encoder's count of pictures it copied in, else the sender's submitted textures), never encoded size; tests: sustained black and a fade never alert, encoding with no Program pictures still does. The drill re-run with a fade to black is owed (#1682). |
| 2i | [#1670](https://github.com/iamfatness/CoreVideoPro/issues/1670) | **Done (#1676), #1670 closed. Owner check on beta-2026-12-29-6270f1e: the convert-on-import prompt.** Was a blocker (found in #1669, owner ruling 2026-12-27): ProRes clips (the OH2 Earth background on 15 scenes) decoded in software at a fixed 1080p (soft at 4K, about 3 cores). Fix: the import asks Convert / Keep original for clips the GPU cannot decode and the clip's menu offers Convert; an HEVC GPU copy (Main 10 from 10-bit, hardware encoder first) beside the library, the original untouched, played once ready (held while on Program); the row shows Software / Converting / Convert failed; the software path decodes at the clip's own size capped at the canvas. Alpha clips stay on the software path (no GPU decode with alpha exists). Owner check with the Earth background owed. |
| 2j | [#1684](https://github.com/iamfatness/CoreVideoPro/issues/1684) | **Done (#1690, follow-up #1697), #1684 closed.** Was a blocker (found proving #1674): the GPU-direct stream left a 3-frame timestamp gap (6 under a stall) at every live canvas change: the encode thread rebuilt its input stage. Fix: the stage for a new size is built off the encode thread when submit() sees it, kept per size; every missed slot is an explicit, counted repeat on the grid. Drills (on #1690): FTB Stream PASS with and without `-ForceSwitchStallMs 50`. |
| 2k | [#1707](https://github.com/iamfatness/CoreVideoPro/issues/1707) | **Done (#1711, then #1724), #1707 closed.** Was a blocker (the #1703 drill, 2026-12-29): a stream stop truncated the end of the stream. Root causes: the stop cancelled the bitstream writer mid-write and cleared its queue; FFmpeg got 500 ms before TerminateProcess; SRT `transtype=live` closes with linger 0 (231-232 of 240 frames received); and a libsrt receiver drops what is still in its latency buffer at the caller's close, while FFmpeg flushes its last pictures only at EOF (1-6 frames lost per stop). Fix: the stop drains the queue (whole units, 400 ms bound); FFmpeg gets 1 s to flush (SRT 2.5 s, `linger=1`); an SRT stop keeps audio flowing past the last picture for the receiver latency + 150 ms before the close; each video PES up to 64 KiB declares its length (FFmpeg's own delay per picture 33.8 -> 17.0 ms at 60 fps, every stream) and a stop ends an open-ended last picture with a padding PES; each stop publishes `lastStop`. Test: eight mid-stream stops (shared AAC, PCM, pictures over 64 KiB) against a local SRT listener, five passes, every file decodes and holds exactly the pictures written; RTMP and HLS carry every picture. **Reopened 2026-12-29:** the real Stream-button stop skipped the hold (`holdMs=0`): the async writer interrupted every deselected destination first. Fix (#1724): interrupt only a worker stuck 1 s in another call; tested through the production output stack. |
| 2l | [#1708](https://github.com/iamfatness/CoreVideoPro/issues/1708) | **Done (#1715), #1708 closed.** Was a blocker (found in #1707): a silent stream (no Program audio) never flushed at a stop: its `anullsrc` input never ends, so FFmpeg was always ended at the deadline. Fix: the sender's own silence on a PCM input it paces and closes (`silent-pcm`); the stop then runs the separate-audio-input path (video EOF, silence over the SRT hold, close). Test: silent SRT stops in the stop test (every picture received, FFmpeg flushed) and silent RTMP and HLS legs. |
| 2m | [#1718](https://github.com/iamfatness/CoreVideoPro/issues/1718) | **Fixes merged (#1721, #1726); issue open for the stall's cause.** Was a blocker (the #1716 drill, 2026-12-29): the SRT destination's writer thread stalled for about 10 s while the transport kept delivering every picture; the frozen snapshot read as a dead destination, the supervisor restarted a working stream, the single-caller SRT listener refused the reconnect, and the drill aborted. Fix 1 (#1721): the supervisor reads live transport progress and reports a stuck writer (`writer-stalled`) instead of restarting it. Fix 2 (#1726): a worker call over 1 s is logged with its stage, and the drill samples each destination's worker. |
| 2n | [#1720](https://github.com/iamfatness/CoreVideoPro/issues/1720) | **Done (#1723), #1720 closed.** Was a blocker (found in the #1718 drills, 2026-12-29): the first time NDI and its graphics key turned on, the key tap built a reader D3D11 device on the render thread (a 46.7 ms tick, 2 held deliveries). Fix: the build runs on a builder thread; the key starts a few frames later and the Program tick never waits. GPU test `D3D11Compositor.EnablingTheGraphicsKeyMidRunNeverWaitsForItsBuild`. |
| 2o | [#1716](https://github.com/iamfatness/CoreVideoPro/issues/1716) | **Done (#1728), #1716 closed.** In scope by owner ruling 2026-12-29 19:00: a rail Show of a changed graphic waited for the next 250 ms poll before its take. Fix: while the cue is pending the shell reads the core's state now, at most once a frame. Click to first delivered frame 409.5 -> 195.1 ms median (forced-stall drill, 12 presses). What remains is #1719 and #1705 (v1.6.1). |
| 3 | [#1571](https://github.com/iamfatness/CoreVideoPro/issues/1571) lane 1 | Program-clocked CEF browser host replaces WebView2 ([plan](superpowers/plans/2026-12-24-cef-browser-host-lane1.md), subagent-driven). The spike (Task 0) passed by owner ruling 2026-12-25 ([results](qa/2026-12-cef-osr-spike.md), #1585). Tasks 1–7 merged (#1587, #1588, #1589, #1591, #1603, #1605, #1604; #1604 ships CEF and removes the WebView2 SDK); Task 8 rig acceptance merged (#1639) with its fixes (#1614, #1630, #1641, #1642, #1645, #1653); #1607 and #1608 closed. **Open: [#1609](https://github.com/iamfatness/CoreVideoPro/issues/1609)**, browser acceptance B3 at Program buffer 3; owner ruling 2026-12-26 accepts counted holds under PC stalls, and the rerun on an idle box is owed. |
| 4 | [#1572](https://github.com/iamfatness/CoreVideoPro/issues/1572) | Zoom glass-to-glass latency harness; published p50/p95 per path. **Harness merged (#1584)**, verified on the fake engine. Owner check on beta-2026-12-29-6270f1e: the live run in the owner's test meeting. |
| Owner | [#1534](https://github.com/iamfatness/CoreVideoPro/issues/1534), [#1538](https://github.com/iamfatness/CoreVideoPro/issues/1538), Remote TD rehearsal | Live checks the owner agreed to run before v1.6.0: owner check on beta-2026-12-29-6270f1e ([release goals §6.3](release-goals/v1.6.0.md)). |

**After v1.6.0:** [#1571](https://github.com/iamfatness/CoreVideoPro/issues/1571) lanes 2–4 (OGraf renderer, rail rows + OGraf Server API, packaging; [spec](superpowers/specs/2026-12-24-ograf-cef-design.md)), and licence clean-machine acceptance (Task 15), which turns the launch gate on.

## Verified by owner — multicam workflow

[#1358](https://github.com/iamfatness/CoreVideoPro/issues/1358) shipped via [#1362](https://github.com/iamfatness/CoreVideoPro/pull/1362). The owner confirmed the multicam timeline works in DaVinci Resolve and Final Cut Pro. Closed on owner confirmation. Keep missing ISOs, relinking and fractional rates in regression coverage.

## Done — ISO sizing

[#1203](https://github.com/iamfatness/CoreVideoPro/issues/1203) closed as completed. Keep the 360p → 1080p → 360p sequence for regression testing.

## Preview graphics — December 25 (unranked)

| Order | Issue | Scope and acceptance |
|---|---|---|
| — | [#1580](https://github.com/iamfatness/CoreVideoPro/issues/1580) | Owner show 2026-12-25 (beta 6755e98): the tied Q&A blinked off the multiview Preview tile for 1-2 frames every 2 s while the host's camera stalled. Headless tests rule out the Preview projection (planCut). Suspect: the isolated monitor device's own raster cache, evicted by the process-wide pressure trim. Diagnostics `[graphics-preview-tie]` and `[graphics-undrawn]` are in. Next: read them live, then fix the monitor raster or the trim. Acceptance: Preview draws every tied graphic on every frame Program would. |

## Program render failures — December 24 (unranked)

| Order | Issue | Scope and acceptance |
|---|---|---|
| — | [#1562](https://github.com/iamfatness/CoreVideoPro/issues/1562) | Owner report 2026-12-24 16:20 (beta-2026-12-24-6755e98): a Tiles Take showed dark empty boxes and no background on Program while Preview showed the scene, at low then critical commit memory. Owner ruling 2026-12-24 20:36: "Nothing should be able to show in preview and not show in program. That is the rule, we don't need placeholders. We need a memory warning or something that tells us there is a problem." **Built here:** the core's `operatorAlerts` node (commit level and free MB; Program sources drawn without a picture for 30+ frames), the Studio footer MEMORY cell beside DROPPED (amber low, red critical) and the PROGRAM cell's health line "N not drawing" (red), `state.alerts` for remote pages; each clears with its condition. Acceptance: forced low/critical reading and forced preparation failure raise them in core state, the view model and control state; recovery clears them. |
| — | (same issue, decision) | **Preview/Program parity rule:** Preview may show only what Program can render. The design (Program's preparation built and checked when a scene goes to Preview, Preview reading Program's readiness) and the take-time behaviour are owner decisions from the December 24 incident report; not implemented. |

## Platform phase 2 intake — December 21 (unranked)

| Order | Issue | Scope and acceptance |
|---|---|---|
| — | [#1521](https://github.com/iamfatness/CoreVideoPro/issues/1521) | **Done (#1582).** A buffered 4K Program recording (3840x2160, Program buffer on, the default) recorded nothing: it was refused at start (raw frame retention over 512 MiB) and the buffered packet had no CPU picture. Found in phase 2 L2. Acceptance: a buffered 4K Program clip records 4K frames (end-to-end test), plus an outputs drill at 4K. |

## Zoom feeds to 10 — December 22 (unranked)

| Order | Issue | Scope and acceptance |
|---|---|---|
| — | [#1534](https://github.com/iamfatness/CoreVideoPro/issues/1534) | Owner ruling 2026-12-22: Pro's own Zoom video goes from 8 back to 10 feeds (8 at 1080P, the 9th and 10th at 720P, stepping down a tier when Zoom refuses); ISO stays at 8, Show Inputs at 16 (`docs/reference/show-input-capacity.md`). Code and unit tests merged. Acceptance: a live meeting with 10 camera-on guests delivers all 10 on the wall with no `video_subscribe_failed_all`; record which tiers Zoom granted and `fullResolutionDemoted`; cue churn past 8 holds the last frame; 30-minute engine CPU / SDK subprocess window with Program, stream and 8 ISOs; outputs drill with zero lost frames. |

## Audio return and Zoom feed — December 23 (unranked)

| Order | Issue | Scope and acceptance |
|---|---|---|
| — | [#1538](https://github.com/iamfatness/CoreVideoPro/issues/1538) | Send Program into another meeting and bring its sound back without the far side hearing itself. Spec `docs/superpowers/specs/2026-12-23-audio-return-zoom-feed-design.md` (approved by the owner 2026-12-23): phase 1 mix-minus return buses + audio device output; phase 2 Zoom feed (second engine joins meeting B, Program video + return audio via SDK raw data, B's sound back as a Show Input); phase 3 signed CVP virtual mic (own spec). Acceptance in the spec §7. |

## CoreVideo Connect phase 1 — December 23 (unranked)

| Order | Issue | Scope and acceptance |
|---|---|---|
| — | [#1544](https://github.com/iamfatness/CoreVideoPro/issues/1544) | Connect phase 1 in this repo: P1 tally internal stream (`services/tally` `TallyInternal`, binding-only `/<show>/watch-all` and `/<show>/snapshot`, 16 internal sockets per show), P2 Manage `connect` product + `CONNECT` binding + crew sync, P3 Manage show Intercom page and Servers page. Acceptance: tests prove the stream contract and that the public tally handler 404s the internal paths; P2/P3 per the Connect phase 1 plan; deploys on the owner's yes. |

## Platform phase 3 slice 1: Connect sign-in — December 24 (unranked)

| Order | Issue | Scope and acceptance |
|---|---|---|
| — | [#1555](https://github.com/iamfatness/CoreVideoPro/issues/1555) | SSO for `connect.corevideo.io` (platform addendum `docs/superpowers/specs/2026-12-24-platform-sso-connect-addendum.md`): R67 `/sso/authorize` with PKCE codes, the `PlatformSso` binding (redeem, access, revoke; per-org person tokens narrowed to `connect`), sign-in limited per person with a 300/min per-IP guard on R4, R5 and R67. Acceptance: a founding-org crew member signs in at `connect.corevideo.io` with Google and with Microsoft, sees the live show first and joins it with one click; a person in a second organisation sees none of the first's shows; signing out of Connect or of `manage` never drops a connected member. Deploys on the owner's yes. |

## CoreVideo Connect Add crew — December 24 (unranked)

| Order | Issue | Scope and acceptance |
|---|---|---|
| — | [#1568](https://github.com/iamfatness/CoreVideoPro/issues/1568) | Add crew on a show's Intercom (platform addendum `docs/superpowers/specs/2026-12-24-platform-add-crew-addendum.md`; Connect side merged CoreVideo-Connect #34): P1 the crew list carries open `connect` invites and `from_invite`, sync after accept, R19 one open invite per email, R68 Add crew (member or preset invite); P2 the Crew tab UI. Acceptance: the owner adds a new Google address on the test show, sets role, channel, IFB and talk on its Invited row, the person accepts and keeps exactly those settings and joins at connect.corevideo.io; adding an existing member makes no invite; revoking removes the row; the isolation suite covers R68. Deploys on the owner's yes. |

## CVP Remote framing — December 21 (unranked)

| Order | Issue | Scope and acceptance |
|---|---|---|
| — | [#1528](https://github.com/iamfatness/CoreVideoPro/issues/1528) | Tiles members: real move/zoom (core member scale + offset) for framing. Owner ruling 2026-12-21: "Left/right now, zoom later"; today a member frames left/right only (crop). Acceptance: a member on Preview pans and zooms live from the remote page, on Program waits for Apply on air and glides, and persists like a local edit. Design: [spec](superpowers/specs/2026-12-22-tiles-member-framing-1528-design.md), [plan](superpowers/plans/2026-12-22-tiles-member-framing-1528.md) (awaiting owner approval). |

## Suite gap review — December 26 (unranked intake)

Gaps found across the CoreVideo suite on 2026-12-26 (Pro backlog, platform and Connect phase plans, recent activity in the sibling repos). The owner ranks them. Items that already had issues are listed so the gap list is complete in one place. Checked and not gaps: chroma key (compositor keyer), per-channel audio processing (`native/src/modules/AudioDsp.h`) and more than one stream destination (`StreamDestinations`) all exist.

| Unranked intake | Gap and acceptance |
|---|---|
| [#1592](https://github.com/iamfatness/CoreVideoPro/issues/1592) | **New.** Instant replay: rolling buffer, mark in/out, playback (incl. slow motion) as a source, export to Media. Brainstorm with the owner before a spec. |
| [#1633](https://github.com/iamfatness/CoreVideoPro/issues/1633) | **New (owner idea).** CoreVideo Call: a guest taps a link on their phone and contributes camera and mic straight into Pro over Cloudflare Realtime, no Zoom; mix-minus return; each caller is a Show Input. Owner ruled option A (contributor, not a conferencing product). Open: invited guests only vs an open call-in line with a screener. Brainstorm in progress. |
| [#536](https://github.com/iamfatness/CoreVideoPro/issues/536), [#538](https://github.com/iamfatness/CoreVideoPro/issues/538) | Existing. SRT, NDI, RTMP and HLS in as real source-bus pictures and sound (today adapters only). Pairs with [#1227](https://github.com/iamfatness/CoreVideoPro/issues/1227) (Edge in Pro Sources). |
| [#537](https://github.com/iamfatness/CoreVideoPro/issues/537) | Existing. DeckLink/AJA live frames on the source bus (probe-only today). |
| [#1484](https://github.com/iamfatness/CoreVideoPro/issues/1484) | Existing. Hardware control surfaces: Mackie audio, VISCA PTZ, switcher panels (spec only). |
| [#588](https://github.com/iamfatness/CoreVideoPro/issues/588) | Existing. Local screen/window capture as a first-class Program source. |
| [#1593](https://github.com/iamfatness/CoreVideoPro/issues/1593) | **New.** Platform phase 4: Stripe billing (plan `superpowers/plans/2026-12-23-platform-phase4-stripe.md`). No paid launch without it. |
| [#1594](https://github.com/iamfatness/CoreVideoPro/issues/1594) | **New.** Platform phase 5: independent security review and paid launch. |
| [#1595](https://github.com/iamfatness/CoreVideoPro/issues/1595) | **New.** Platform phase 6: Edge on the platform (sign-in, show attach, auto-config into Pro). |
| [#1596](https://github.com/iamfatness/CoreVideoPro/issues/1596) | **New.** Platform phase 7: Volt on the platform. Volt Graphics [#926](https://github.com/iamfatness/CoreVideoPro/issues/926)–[#929](https://github.com/iamfatness/CoreVideoPro/issues/929) also open. |
| [#1597](https://github.com/iamfatness/CoreVideoPro/issues/1597) | **New.** Licence Task 15 clean-machine acceptance on the Azure VM, then the launch gate turns on (release after v1.6.0). |
| [#1598](https://github.com/iamfatness/CoreVideoPro/issues/1598) | **New.** Mac client on hold (owner 2026-12-23): decide when and how the Mac lane restarts. Tracks #1214–#1217 and the C03–C20 specs. |
| [Connect #42](https://github.com/iamfatness/CoreVideo-Connect/issues/42)–[#46](https://github.com/iamfatness/CoreVideo-Connect/issues/46) | **New.** Connect phases 3 (Mac client), 4 (Windows client), 4a (customer AWS accounts), 5 (local box, Dante/4-wire, failover), 6 (seats, event pass, first customer release). |
| [Edge #9](https://github.com/iamfatness/CoreVideoEdge/issues/9) | **New.** Edge Comms never tested live; decide with the owner whether it continues or folds into Connect. |
| [#539](https://github.com/iamfatness/CoreVideoPro/issues/539) | Existing, parked. Hosted cloud production (ZoomISO Cloud / MXL). |

## Stream latency follow-ups — December 29 (unranked intake, from #1707)

| Issue | Scope |
|---|---|
| [#1729](https://github.com/iamfatness/CoreVideoPro/issues/1729) | **Fixed (v1.6.1).** A live canvas change whose render hold passed the 3-frame catch-up skipped Program slots (accepted for v1.6.0 by owner ruling 2026-12-29 23:05). Root cause: when the adoption tick was late, the outputs drained the replaced Program buffer first and the render thread's cancelled composition held its last reference, so freeing it (four worker joins, the textures: 21-31 ms measured) ran under the render hold. Fix: a replaced buffer the render thread lets go of is freed on a worker. The adoption tick is now the forced 50 ms stall + under 1 ms. The judge's format-change acceptance (#1730) is retired: counted holds only. |
| [#1732](https://github.com/iamfatness/CoreVideoPro/issues/1732) | **Fixed (v1.6.1).** The v1.6.0 RC drill's stream ended on a damaged last picture (77 of 93 TS packets, `error while decoding MB 98 58`). Root cause: FFmpeg's H.264/HEVC parser completes a picture only when the next one starts, so the last picture left FFmpeg at EOF, after the SRT hold, and went out with the close; the receiver dropped what was still in its latency buffer. The #1707 padding PES never reached the parser. Fix: a stop ends the video with a delimiter-only PES that releases the last picture at the start of the hold; the SRT sender drops that delimiter unit (`filter_units`). Also the cause of #1713's remaining frame. |
| [#1719](https://github.com/iamfatness/CoreVideoPro/issues/1719) | **New (v1.6.1, owner scope freeze 2026-12-29 19:00).** A Show's first drawn frame lands 3-4 render ticks after the core applies it (a Hide lands on the next tick): about 85-100 ms in the core after #1728. |
| [#1713](https://github.com/iamfatness/CoreVideoPro/issues/1713) | **New (next release).** FFmpeg still holds each picture about 17 ms after the TS demuxer on a stream copy (#1711 removed the demuxer's frame: 33.8 -> 17.0 ms). Find the stage and remove or document it; every stream gains a frame. |
| [#1712](https://github.com/iamfatness/CoreVideoPro/issues/1712) | **New.** `MultiviewSrtSpike.ShippingSenderAudPlacementLatency` delivers ~8 fps at ~6 s on the dev box (before and after #1711); the harness cannot measure. Fix it so release latency figures (#1572) can cite it. |

## Owner ideas — December 12 (unranked intake)

Owner ideas, not designed yet. Each needs a brainstorm with the owner before any plan. The owner ranks them.

| Unranked intake | Idea and open questions |
|---|---|
| [#1420](https://github.com/iamfatness/CoreVideoPro/issues/1420) | Pack motion shipped in 1.5.0 via #1458 and #1466. Closed after the pack motion and follow-up checks. |
| [#1421](https://github.com/iamfatness/CoreVideoPro/issues/1421) | Smart transitions: items that are in both shots move and resize to their new place instead of only fading. Open: shots, graphics or both; how items are matched; interaction with the cold-cut hold (#1418) and audio. |
| [#1423](https://github.com/iamfatness/CoreVideoPro/issues/1423) | QR code design and display: a QR element in the Designer (link or fed text, palette colours, centre logo, caption), shown like any graphic, with scannability checks. Open: what the codes link to, fixed or changing links, where they sit on screen. |
| [#450](https://github.com/iamfatness/CoreVideoPro/issues/450) | Superseded by the 2026-12-12 gap analysis and owner ruling: retire OHG (#1424) and rebuild clean names natively (#1425). |
| [#1424](https://github.com/iamfatness/CoreVideoPro/issues/1424) | **Ruled 2026-12-12: retire OHG now.** It runs in shadow mode and drives nothing, but switches off the typed Q&A queue and re-adds its rail rows. Keep the native Mukana question source, the `ohg.question`/`ohg.headline` row ids and the Q&A/Headline in/out actions. Back up the owner's OHG files, then delete them. |
| [#1425](https://github.com/iamfatness/CoreVideoPro/issues/1425) | **Ruled 2026-12-12: clean names, automatic on PIN match.** Fill the Sources name and location from the MukanaAPI panelist list; on air it waits for Update. Follows #1424. |
| [#1426](https://github.com/iamfatness/CoreVideoPro/issues/1426) | Panelist tally page at tally.iamfatness.us (Cloudflare): full screen red = Program, yellow = Preview, green = neither, from the app's real scene routes. Open: panelist identity, how the app publishes state, offline display. |
| [#1427](https://github.com/iamfatness/CoreVideoPro/issues/1427) | Settings button: the production settings window opens only from two "More" buttons and the OHG tab. Wanted: an always-visible Settings button in the top bar. |
| [#1428](https://github.com/iamfatness/CoreVideoPro/issues/1428) | Video aux (wall on one output, show on another). Kept by owner 2026-12-12. |
| [#1429](https://github.com/iamfatness/CoreVideoPro/issues/1429) | Colour bars source. Kept by owner 2026-12-12. **Built 2026-12-14** (branch `feat/colour-bars`): Bars & tone (RP 219 bars + 1 kHz tone, `capture:builtin.bars`) per the approved short design; reference `docs/reference/source-bus.md` "Bars & tone". Mac shell entry open (`docs/mac-parity-plan.md` §4 item 5). |
| [#1452](https://github.com/iamfatness/CoreVideoPro/issues/1452) | Found by Bars & tone: the Program NV12 tap (recording, NDI, webcam) converts with BT.601 math while the recording is tagged BT.709 full range; coloured bars decode to BT.601 values. **Ruled 2026-12-14: fix all outputs to BT.709 now. Fixed on `fix/1452-bt709-outputs`** (stacked on #1429): one BT.709 limited conversion and one labelling rule for every output; also the H.264 GPU stream (was BT.709 full range, untagged) and the FFmpeg raw stream. Measured: Program recording, SRT (GPU and raw) and NDI all read RP 219 within ±1 and are labelled `bt709/tv`. Open: webcam consumers (Zoom/Teams) not measured; `docs/reference/output-colour.md`. |
| [#1456](https://github.com/iamfatness/CoreVideoPro/issues/1456) | Found by the #1452 audit: a resized Zoom ISO's letterbox bars are Y 16 inside a full-range (`pc`) file, so they show dark grey, not black. Acceptance: bar value follows the writer's range, CPU and GPU conformers agree. Low impact. |

## Screen share input and audio — December 16

| Item | Scope and acceptance |
|---|---|
| [#1460](https://github.com/iamfatness/CoreVideoPro/issues/1460) | **Done (#1462, 2026-12-22); owner live check in the 10-feed session.** **Owner report and rulings 2026-12-16.** Share audio never reached Program: the engine's `onShareAudioRawDataReceived` is an empty stub (Windows and Mac) and nothing subscribes to share audio. A share is reachable only as the Automatic – Screen Share layer mode. Ruled: a new Show Input kind "Zoom screen share" that follows whoever is sharing, with its own A1 strip; share audio is always in the mix while someone shares, and the A1 fader and mute apply. Accept: guest share sound heard in Program, recording, virtual camera and NDI, and metered on its own strip; covered by a fake-engine end-to-end test. |
| [#1461](https://github.com/iamfatness/CoreVideoPro/issues/1461) | Found by #1460: the A1 default-send seeders for participant, media and capture sources re-add any default bus the operator removed on every sync, and the routing matrix persists no row state, so an unroute (e.g. a guest off `stream`) never sticks. #1460 fixed only the `zoom-share-audio` row. Accept: every source's unroute survives syncs and a restart; first appearance still seeds defaults; Mac matches. |

## Lossless cold cut follow-ups — December 12 (unranked intake)

Found while building the owner's lossless cold cut (plan `docs/superpowers/plans/2026-12-11-lossless-cold-cut.md`; real-app evidence `D:\CoreVideo-QA\cold-cut-20261212\`). The owner ranks them.

| Unranked intake | Finding and acceptance |
|---|---|
| [#1409](https://github.com/iamfatness/CoreVideoPro/issues/1409) | **Fix in PR (branch `fix/1409-recording-av-sync`), 2026-12-14.** Cause: Media Foundation's MP4/MOV source ignores the container edit list, so a clip's AAC priming (21-48 ms) played as audio delay and a B-frame track's composition shift (up to 67 ms) as picture delay. The Windows clip decoder now applies each track's edit (`Mp4EditList`). Measured through the decoder: `flash-beep.mp4` +21.354 ms before, +0.021 ms after; a B-frame clip -45.250 ms before, +0.083 ms after. The recording writers add no offset (Program and ISO both read back 0.000 ms). Open: the installed-app Program recording was not re-measured (the owner's app was running). |
| [#1410](https://github.com/iamfatness/CoreVideoPro/issues/1410) | A fade away from a clip drops the outgoing clip's transport mid-fade; an ended clip fading back to Preview turns into the warming slate. No warming-slate frame in a recorded fade. Merged in #1454. [Recorded fades](qa/lossless-cold-cut-measurements-2026-12-12.md) passed for ended and rolling clips. Check dip and wipe coverage before closing. |
| [#1411](https://github.com/iamfatness/CoreVideoPro/issues/1411) | Transitions have no audio crossfade; the incoming clip starts at full level. Needs an owner decision first. |
| [#1412](https://github.com/iamfatness/CoreVideoPro/issues/1412) | The screen-share hold reads the incoming scene during a cold-cut hold. Use the on-air routes. |
| [#1413](https://github.com/iamfatness/CoreVideoPro/issues/1413) | A stale held frame from an earlier decoder can count as picture-ready on a re-Take. Take A, away, A again: the first frame is the clip's frame 0. **Fix on branch `fix/cold-cut-followups` (2026-12-14):** the earlier decoder's held frame is marked stale and never counts as ready. |
| [#1414](https://github.com/iamfatness/CoreVideoPro/issues/1414) | Duplicate media ids with divergent paths: refuse loudly instead of last-write-wins. |
| [#1415](https://github.com/iamfatness/CoreVideoPro/issues/1415) | "Taking…" and the Program tally can lag the real cut by up to ~250 ms; publish a snapshot when the hold releases. **Fix on branch `fix/cold-cut-followups` (2026-12-14):** the bridge polls the snapshot as soon as a program-tally-fact shows a new Program scene (the fact itself already moves at the release). **#1616 (2026-12-26):** the requested poll is no longer lost when it lands while the poll slot is being released or while another sync is in flight; it waits for the slot (5 s cap) so the state it reads is from after the cut. |
| [#1416](https://github.com/iamfatness/CoreVideoPro/issues/1416) | Lossless cold cut test-coverage follow-ups (cap branches, dip, missing-file bed, re-Take, rail tally) and Finding A: frame 0 held one extra output frame on a cold cut. **Branch `fix/cold-cut-followups` (2026-12-14):** the listed tests added; Finding A fixed (two-tick release: Resume, then cut, like a warm Take). |
| [#1417](https://github.com/iamfatness/CoreVideoPro/issues/1417) | A cold Shot Layout Take waits but shows no "Taking…" (only the layout receipt warms). **Fix on branch `fix/cold-cut-followups` (2026-12-14):** the snapshot's `takeTransition` reports the warming layout. |

## Panelist tally page — December 12 (#1426)

Spec `docs/superpowers/specs/2026-12-12-tally-page-design.md` (owner approved 2026-12-12); reference
[`panelist-tally.md`](reference/panelist-tally.md). The owner ranks the follow-ups.

| Item | Scope and acceptance |
|---|---|
| [#1426](https://github.com/iamfatness/CoreVideoPro/issues/1426) | Panelist tally page at `tally.iamfatness.us/<show>/`: Worker + page (`services/tally/`), core `program-tally-fact`, shell input, PIN directory, publisher, Settings > Tally, Studio warning, `tally.enabled.set`. Deploy waits for the owner's yes. Accept: a PIN in a Zoom name turns that panelist's page red on Take within 250 ms p95, yellow on Preview, green otherwise; a wrong key or an unreachable Worker shows the Studio warning after 10 s. |
| #1444: Mac panelist tally publisher | Swift `URLSession` publisher with the same wire contract, a PIN directory using the Mac hands matcher, and a Settings field. The core fact is already shared; the Worker and page need no change. Control action `tally.enabled.set` is blocked on Mac (workstream TLY) until then. |
| #1446: shell cannot find the core from `bin\x64\Release` | Found in #1426 Task 8: run from `native-shell/CoreVideoPro.WinUI/bin/x64/Release/net9.0-windows10.0.19041.0/win-x64/`, the shell reports "No native media core binary found" although `native/build-dev/corevideo-native.exe` exists. `MediaCorePaths.RepoRoot` walks up from `AppContext.BaseDirectory`, which ends in a separator, and `Directory.GetParent` of that returns the same folder, so the eight-level walk stops one level short of the repo root. The publish folder with the core staged beside it works. Accept: a dev build run from `bin\x64\Release` finds `native/build-dev/corevideo-native.exe`, with a unit test on the walk. |
| #1447: Worker: `resume()` second socket | The page's `resume()` can open a second socket while one is still connecting. Accept: at most one socket per page at any time, with a page-logic test. |
| #1447: Worker: stale state after an eviction | After a Durable Object eviction a page can read up to 2 s of stale or older-`seq` state before the next heartbeat. Document it in `services/tally/README.md`, or persist and replay the last accepted state on wake. |
| #1447: Worker: 600/min/IP rate limit | About 10 or more polling phones behind one NAT exceed 600 requests/min and go to NO SIGNAL. Accept: polling pages stay under the limit, or the limit is keyed so a venue NAT is not throttled; measured with 15 simulated pollers. |
| #1448: Core: fact drop under a stdout stall | A `program-tally-fact` can drop when stdout stalls (the snapshot backstop covers it); the render thread also takes `tallyFactMutex_` briefly. Accept: measured render-thread hold time, and a stall test showing the backstop converges. |
| #1448: ProgramTallyInput tests and Dispose | Missing unit tests; `Dispose` does not block later `Offer` calls. Accept: tests for the epoch, revision and stale-fact paths, and an `Offer` after `Dispose` that is ignored. |
| #1448: TallyPublisher: status and Configure timing | `StatusChanged` is raised while the configuration gate is held, and `Configure` can wait up to 8 s. Accept: raise outside the gate; `Configure` never waits on an in-flight send. |
| #1448: PanelistTallyService lifecycle | An app exit during `Configure` sends no `off`; the service and publisher are never disposed; the tally key cannot be cleared from the UI; a show rename sends no `off` to the old show. Accept: each case has a test, and the old show reads TALLY OFF after a rename. |
| #1448: PendingTakeTally bounds | The pending list is unbounded when the delivered scene id stalls, and the prior-Preview fallback can be stale. Accept: a cap with a loud log line, and a test for a stalled delivery. |
| #1449: probe-tally strength | It passes without `--drive` without judging sequences; Worker-timing states are unjudged; the preview/clear span starts at the core stage; log flush ordering across concurrent flushers is not guaranteed; `requireSyntheticEngine` is not re-armed once already initialized. Accept: each gap closed or recorded in the verdict. |
| #1445: Companion per-PIN tally feedback | Companion feedbacks or presets for the panelist tally state (on/off toggle and the `tally` state node). |

## OHG retirement follow-ups — December 12 (unranked intake)

Found while retiring the OHG show engine (spec `docs/superpowers/specs/2026-12-12-ohg-retire-settings-design.md`). The owner ranks them.

| Unranked intake | Finding and acceptance |
|---|---|
| [#1430](https://github.com/iamfatness/CoreVideoPro/issues/1430) | Mac: Cmd+, opens Settings (`CommandGroup(replacing: .appSettings)` sets `selectedTab = .settings`; spec 5.8). |
| [#1431](https://github.com/iamfatness/CoreVideoPro/issues/1431) | Port `daktronics-scoreboard.mjs` to PowerShell and drop the bundled Node from the release package (spec 4.3 B). |
| [#1432](https://github.com/iamfatness/CoreVideoPro/issues/1432) | Remove the unused control action provider seam (spec 7 call 7). |

## Graphics 1.3.0 final QA intake

| Unranked intake | Finding and acceptance |
|---|---|
| [#1347](https://github.com/iamfatness/CoreVideoPro/issues/1347) | Verify live Zoom speaker holds, release and host exclusion through the installed Windows shell. Preserve speaker and share observations across roster refreshes. |
| [#1350](https://github.com/iamfatness/CoreVideoPro/issues/1350) | Reshape a question look, save to its original playlist row and verify the named Studio playout path. |
| [#1354](https://github.com/iamfatness/CoreVideoPro/issues/1354) | Build a graphic, publish its operator fields, rehearse it against the scene and test the question queue before taking the intended row. |
| Crowd-shot graphics composition | In the Studio Hour rehearsal, the crawl covered the bottom-row Tile names and Q&A covered two camera tiles. Check combined graphics in Studio Preview and provide a clear safe placement or overlap cue. Confirm the full crawl tag and long names at the wall size. |
| Compact Manage identity and Studio fold | At a narrow Manage width, keep the row name readable alongside its tie, stacking and slot settings. Compare a 1,360 × 768 Studio viewport with three people against the current Show-tile fold. |
| Q&A Only in tie with no text | Keep a blank local Q&A off Program when entering a tied scene. Cover initial arming, saved instances, clearing a previously armed draft, and already-aired or cued content. |
| Q&A paste corrections | Retain rejected lines after a partial paste, highlight spreadsheet tabs or invalid control characters, and return line numbers as data rather than depending on display copy. |
| Layout Q&A pointer | Validate all layout inputs before loading a queued question; on refusal, preserve the current pointer and waiting order. Measure the extra library lookup on Cue before optimizing OHG wrappers. |
| Pack reinstall and count checks | After a failed pack reinstall, converge native and shell pack readiness. Prove an empty pack fixture fails the native pack count tests. |
| Large-text font fallback | Compare cached and uncached large mixed-script text at scale 1 and 4K. Profile the outline decision before memoizing it. |
| Graphics QA lifecycle | Make crawl import window-scoped if a second import surface is added, and verify persistent fields when testing old show files. |

## Graphics 1.3.0 carry-overs — December 2 (PR #1285, unranked intake)

The 1.3.0 final review (`feat/graphics-operate`, `.superpowers/sdd/2026-11-30-graphics-130-completion/final-review.md`) triaged
these to BACKLOG; the final fix wave fixed every must-fix row. No GitHub issue is filed yet: the owner ranks them and an issue
follows. Mac rows are parity work ruled out of scope for 1.3.0 (Mac UI is a non-goal of the 1.3.0 spec).

| Unranked intake | Finding |
|---|---|
| Mac parity: picture rail | The Mac shell has no Studio graphics rail (W4 Direction A: ON AIR key preview, FOR THIS SHOT, SHOW picture tiles, BRANDING, DATA, SHOT LAYOUTS, EDIT). |
| Mac parity: designed tile names | Design tile names… (the linked full/compact pair, Save to Tile names, the plate budget) and solo-shot names are Windows-only. |
| Mac parity: key preview | The Metal core reports the key preview `unsupported`; the leased graphics-only key picture is D3D11 only. |
| Mac parity: FTB second press and respawn | Swift `AppModel.performProgramBlackout` pre-reads with an empty `media-core-sync` and refuses a second press while one is in flight (`blackoutInFlight`); it has neither the coalesced admission, the toggle-against-confirmed-state rule (R2-1) nor the respawn re-assert (final review I5). |
| Mac parity: `ndi-graphics-output` | Confirm the Metal core reports `ndi-graphics-output` in its capability list (Windows fixed in 6.6, bdf68e07). |
| Mac parity: crawl budget check (I5 on Metal) | `CoreTextOverlayRaster` has no crawl-beyond-budget refusal and no on-air retain (final review I3); a crawl that cannot fit can wait "preparing" forever on Metal. |
| Designer preview of an oversize crawl | The Designer's private preview shows no picture and no reason for a crawl over the 256 MiB preparation space; it has no channel for a preparation reason. Not Program. |
| 4K crawl limit | About 64 long items on a 4K canvas exceed the 256 MiB preparation space and are refused loudly (on air the picture is kept). Tiling the strip would remove the limit. |
| FTB log noise (6.6 R1-3) | Every waiter in a failed FTB batch writes its own `ftb: refused:` line: 30 presses sharing one failure give 30 identical `launch.log` lines. Cosmetic. |
| Acceptance probe in CI | The Windows CI job builds only the stub core, so `graphics-acceptance` writes MISSING_EVIDENCE with a warning. Needs one Windows job building shell + real core + fake engine. |
| Crawl probe strength (6.1) | The 25 s hold is not proven against the loop; the entrance count is watched about 1 s; reasons are shown generically. Probe strength only. |
| Key preview respawn edges (4.5 parked) | A clear depends on a rail refresh; the host `CacheHostedResource` lacks a process gate; the duplicate filter resets on a host epoch. Preview only, never Program. |
| Remove… on a tie-preview-only row (4.9) | Enabled although nothing can be removed; refused with a message when clicked. Cosmetic. |
| Rail switch label at 300 px (4.9) | Truncates; the tooltip and automation name carry it (accepted by the 4.10 truncation rule). |
| Branding decode retry (4.10, final review M8) | A PNG that fails to decode is decoded again on every 1 Hz refresh on the UI thread. Remember failed byte arrays by reference. |
| Rail polish (4.10) | Pill focus restore not exercised; floating Q&A notice; the ✎ always visible; plain-text F-keys in DATA and SHOT LAYOUTS. |
| Re-pin right after Hide (6.2) | A re-pin less than 100 ms after Hide reads "Show again". Wording only; Program correct. |
| Group hold outlives a Take (final review M5) | A Tile names row riding a Take presents plates while `sceneTies.groupHolds` still lists the group; after a respawn the hold is re-asserted for a group the operator last showed. Clear the hold when a Take rider presents a member; needs a native test. |
| Rail fit at 16 rows (final review M6) | `rail-tiles-fit-*` seeds 4 tiles; Review Focus 4 asks for 16 rows with long names plus a live refresh at 300 px. |
| Trimmed paste in the tile edit (final review M9) | A paste longer than `MaxLength` is cut with no message; show "Trimmed to N characters". |
| Save to Tile names asks for a retry (final review M10) | "Try Save again in a moment" while the plate is unmeasured; await the measurement for a bounded time instead. |
| Key tap join on the render thread (final review M11) | Pre-existing: `releaseGraphicsKey` joins the key tap's reader thread on the render thread (`D3D11CompositorAdapter.cpp`). |
| Full-frame vcam FTB judgement (6.5) | The OS virtual camera's FTB row is SAMPLED (256 points per frame), not full-frame. |
| Outputs drill measurement items (6.4/6.5) | Key/Program skew, receiver CPU, snapshot cadence, maxStepMs and NDI names are measured in the owner-gated drill, not gated. |
| FTB toggle during the respawn re-assert (fix round 2 re-review, minor 2) | A toggle queued behind an in-flight respawn re-assert is computed against the re-assert's target (black), not the confirmed state the button shows (clear): the operator's "go black" becomes black then fade up. Narrow window (the re-assert's own flight, after the new core reported). Count toggles from the pre-re-assert confirmed state. |
| Snapshots carry no core generation (fix round 2 re-review, minor 4) | `ProgramBlackoutAdmission.ObserveCore` reads the generation at call time; an old core's queued snapshot reporting black, applied after the bump and before the handshake, would clear the owed re-assert. Needs the UI thread stalled across crash-to-respawn. Stamp snapshots with the core generation. |
| Template remove/install refused as busy (thumbnail flake, 2026-12-02) | `GraphicsTemplateRegistry::remove()` and `admit()` (install) try-lock the registry mutex and refuse with `template-library-busy` / `template-import-busy` whenever the package worker publishes (each pack load, each thumbnail render). The shell retries (3 tries, 300 + 700 ms) and tests use the same bounded retry (`native/tests/GraphicsRegistryBusyRetry.h`), but busy is routine during the cold-start pack load. Give them the mailbox admission `requestThumbnails` and row thumbnails use (a461a169), so they are never refused while the worker is publishing. |
| Wasted render after a mid-pass recolour (a461a169 review, minor 1) | `GraphicsTemplateRegistry::run`: a palette applied in a compatibility preset's locked section skips the drop check (`definition` is null), so the next declarative thumbnail still renders in the old palette before it is dropped. One wasted render; correctness is fine. Break on the revision change regardless of `definition`, or check it before each declarative render. |
| requestThumbnails wording after stop (a461a169 review, minor 2) | The header and graphics-playout.md say false happens only for a contended first request; it is also false for a first call after stop, and once the worker runs a call after `stopping_` returns true and is never applied. Destruction-time only; fix the wording. |
| Thumbnail mailbox: mid-render drop untested (a461a169 review, minor 3) | No test covers the mid-render drop of a render overtaken by a newer palette. (The hard-coded pack count is fixed: the test counts the shipped `pack.json` folders, Task 8.2.) |
| Cue restore resets the library thumbnail palette (a461a169 review, minor 4; pre-existing) | `GraphicsWorkspaceLibrary.cs:188` polls `RefreshCatalogAsync` with no palette while restoring a cue whose template had to be imported. Each poll resets the library thumbnails to the reference appearance, so an open Builder shows "Recolouring in your show palette…" until something re-lists. The restore needs only the catalog: send the list without `includeThumbnails`, or with the resolved show palette. |
| OAuth callback dedup on raw text (fix round 4 re-review, nit 4) | `OAuthCallbackDedup` compares the URL text, so the pending-file copy and the Launch-arguments copy dedupe only when byte-identical; a differently quoted or encoded copy would be handled twice ("no sign-in is in progress" on the second). Normalize (parse code and state) before comparing. |

## Completed — owner-reported Tiles scene shortcut, November 6

The owner requested a quick Tiles scene option immediately after the scene naming fix. The fix merged in #1200. No subagents are authorized.

| Order | Issue | Scope and acceptance |
|---|---|---|
| 1 | [#1199](https://github.com/iamfatness/CoreVideoPro/issues/1199) | Add a named CoreVideo Tiles starter to the New scene chooser, using real Tiles settings, Preview-only creation and persistence. Specification and execution plan are in the issue. |

Scene naming #1196 is complete through merged #1198; its 1,999 managed tests, 101 compiled UI checks and 17 hosted checks passed. It is on main and is not yet in the published beta.

The prior window is complete: beta `beta-2026-11-06-74495ad` is public; #867 and #941 are closed with merged fixes. #1178 remains open after merged diagnostic coverage, and #1180 remains held. Unranked intake: [#1195](https://github.com/iamfatness/CoreVideoPro/issues/1195), Metal GPU admission timeout handling; it does not displace #1199.

| Unranked intake | Finding |
|---|---|
| [#1197](https://github.com/iamfatness/CoreVideoPro/issues/1197) | A new Solo scene becomes unsaved during queued editor initialization before any rename. Reproduced separately; does not displace #1199. |
| [#1201](https://github.com/iamfatness/CoreVideoPro/issues/1201) | Stage Volt rundown clips in the Windows media bin, cue them on Preview, and take the confirmed clip to Program. |
| [#1227](https://github.com/iamfatness/CoreVideoPro/issues/1227) | Show Edge NDI nodes, guests and feed health in Pro Sources. [Spec](superpowers/specs/2026-11-22-edge-operator-view-design.md) and [implementation plan](superpowers/plans/2026-11-22-edge-operator-view.md). |
| [#1310](https://github.com/iamfatness/CoreVideoPro/issues/1310) | Windows 50 fps canvas/stream is 60 fps with one picture in six dropped (fixed 60 Hz render loop). Mac leaves 50 fps off by owner decision, December 3. |
| [#1311](https://github.com/iamfatness/CoreVideoPro/issues/1311) | Either Zoom engine can drop a static slide's only screen-share frame while subscribing. Not reproduced live. |
| [#1312](https://github.com/iamfatness/CoreVideoPro/issues/1312) | Nothing prevents two copies of the Mac app running against the same settings files. |
| [#1313](https://github.com/iamfatness/CoreVideoPro/issues/1313) | Intermittent macOS CI failures still block merges after #1304: a Metal vcam test, the show drill, one new media audio test. |
| [#1316](https://github.com/iamfatness/CoreVideoPro/issues/1316) | A stream destination that fails the same way on every retry never gives up. |
| [#1317](https://github.com/iamfatness/CoreVideoPro/issues/1317) | A stream destination reads Failed while the adapter is still retrying, with no retry hint. |
| [#1321](https://github.com/iamfatness/CoreVideoPro/issues/1321) | Windows: a clip can end early and lose the rest of its audio when the audio reader is late at the tail. |
| [#1322](https://github.com/iamfatness/CoreVideoPro/issues/1322) | The start of a media clip's audio is lost on a cold open and on go-live from a cue. |
| [#1323](https://github.com/iamfatness/CoreVideoPro/issues/1323) | A media clip's audio tail is cut when it runs more than 500 ms past the end of its video. |
| [#1329](https://github.com/iamfatness/CoreVideoPro/issues/1329) | Windows: HLS over https does not verify the server certificate. The Mac verifies since #1333. |
| [#1330](https://github.com/iamfatness/CoreVideoPro/issues/1330) | Mac: plain-http HLS output decodes with silent audio in the validator. |
| [#1331](https://github.com/iamfatness/CoreVideoPro/issues/1331) | Windows: the support bundle's triage summary prints guest names and file paths. |
| [#1334](https://github.com/iamfatness/CoreVideoPro/issues/1334) | Mac: the local control API accepts any local process without a token. Owner decision. |
| [#1335](https://github.com/iamfatness/CoreVideoPro/issues/1335) | A media cue or a remote cue can change Program without a Take. Mac fix in #1341; Windows edits a draft of the live scene instead, owner decision on matching. |
| [#1339](https://github.com/iamfatness/CoreVideoPro/issues/1339) | Windows: a shipped build lets environment variables choose which helper programs and libraries it runs. Read from the code, not tried on Windows. |
| [#1340](https://github.com/iamfatness/CoreVideoPro/issues/1340) | Mac: editing a scene while a Take is in flight can reach air through the Take's rollback. Fix in #1341. |
| [#1352](https://github.com/iamfatness/CoreVideoPro/issues/1352) | Metal graphics raster parity fails on the expanded broadcast catalog on main and #1344. Preserve the alpha tolerance while identifying the renderer or fixture difference. |
| [#1353](https://github.com/iamfatness/CoreVideoPro/issues/1353) | Hosted Metal CI observed a Program Buffer Monitor lease remaining after an older Monitor read ended. Determine whether delivery ordering in the test or a retained lease caused it. |
| [#1356](https://github.com/iamfatness/CoreVideoPro/issues/1356) | Qualify eight 1080p60 sources with one local recording on Mac. The source selector intermittently drops accepted feeds while Program holds 60 fps. Preserve the existing 95% source-delivery and 100 ms command gates. |
| [#1357](https://github.com/iamfatness/CoreVideoPro/issues/1357) | A synchronous Preview stall starves Program production at both Mac buffer depths. Qualification holds Preview on its worker and verifies Program keeps its cadence. |
| [#1363](https://github.com/iamfatness/CoreVideoPro/issues/1363) | The matching-macOS release golden for 14 px text exceeds its existing 8% alpha tolerance on main. Verify the intended text-alpha baseline before release. |
| [#1367](https://github.com/iamfatness/CoreVideoPro/issues/1367) | Mac source context menus pause picture and meter refresh until dismissal. Keep observations advancing during AppKit menu tracking. |
| [#1408](https://github.com/iamfatness/CoreVideoPro/issues/1408) | Mac: the AVFoundation decoder does not report first-audio readiness (`IMediaVideoPrefetch::mediaAudioReady()`), so a Mac cold cut holds for the first picture only and can lose the clip's first sound. Acceptance: a Mac cold cut is heard from media 0 ms, within the existing 750 ms hold cap. Lossless cold cut follow-up. |

## Historical schedule — replenishing eight-hour window — November 6, 07:36–15:36 Eastern

The owner explicitly resumed work, ranked Auto first, and authorized replenishing the next batch whenever work finishes early. This supersedes the completed batches below. A completed batch is not the stopping condition. Continue useful authorized work until 15:36 Eastern, unless the owner stops it or every remaining path is concretely blocked. Keep at most three Now items in flight; no subagents are authorized.

Specifications and acceptance: [resumed reliability work](reference/resumed-reliability-2026-11-06.md). Record estimates versus actual active effort, validation time, hosted waiting and external dependencies separately. Reforecast after every item and at least hourly. Hosted CI runs while independent next-item work progresses; local builds/probes never overlap measured media workloads. If the reserve runs out, review current open issues and replenish this queue under the owner's explicit instruction; do not declare completion early.

| Rank | State | Issue | Scope | Active effort estimate | Hosted/external time |
|---|---|---|---|---|---|
| 1 | Done | #1146 | Stale shell recommendation reproduced, fixed and live-verified warm/cold; #1173 merged. Broader host/share acceptance remains in the open issue. | About 25 min active versus 120 allocated | Hosted checks overlapped next work |
| 2 | Await reproduction | #1171 | Bounded SDK response evidence and live comparisons complete; #1174 merged after all 17 checks. Original downward transition remains unreproduced; later startup ramp is retained separately. | Diagnostic slice complete within allocation | Requires recurrence or controlled sender/account changes for causal closure |
| 3 | Done | #1172 | Single multiview placeholder; 1981 shell tests, negative/fixed compiled captures and all 17 hosted checks passed; #1175 merged. | Within the 45 min allocation | CI completed alongside live geometry work |
| 4 | Done | #919 | #1176 merged after 1991 shell tests, ten failing old-workspace assertions, passing compiled lifecycle checks and all 17 hosted checks. | Within 75 min active upper range including clean-publish recovery | Hosted runner shortage retried with retained evidence; prior Mac performance failure remains #1178 |
| 5 | Done slice / qualification pending | #1177 | Ownership repair #1179 merged. Negative control, 2082 native cases, four CTest suites and all 17 hosted checks passed. The corrected 1800.86-second synthetic Program/eight ISO/SRT identity comparison passes after #1186/#1188/#1189. [Spec](reference/program-iso-deadline-1177.md). | Attribution/repair slice complete | Real SDK, registered camera and bounded end-to-end latency remain unverified; earlier failures retained |
| 6 | Await gate | #1074 | Actual D3D11 picture fixture and 39 Tiles regressions pass; disabling black painting fails the pixel assertion. #1180 merge held on the actual Mac command p99 failure tracked in #1178. | About 15 min active qualification work | No retry-until-green; remote interruption/owner policy acceptance remain separate |
| 7 | Done | #903 | #1181 merged after real endpoint evidence, 2090 native cases and 17 hosted checks. | Within allocation | Original unexplained audible event remains separate |
| 8 | Conditional | #443 / #989 / #1056 | Matched camera/readiness preflight then full output test if prerequisites are met. Preserve failures and NOT JUDGED dependencies. | 60 min, range 45–90 | 30 min measured run plus decode; camera identity/elevation prerequisite |
| 9 | Now | #1178 | Recurrent Mac command p99 failure blocks #1180. Bounded command/reader timing is in #1182 for one instrumented hosted sample. [Spec](reference/mac-command-attribution-1178.md). | Additional native phase attribution: 30 min, range 20–45 | Keep 100 ms gate and all repeat outcomes; local controlled transport checks follow the recording |
| 10 | Done | #1183 | #1184 merged: all eight ISO counters stopped after departure while Program advanced 1200 pictures; files readable. | Within allocation | Overall rehearsal failed separately on #1186/#1188 and dual source epochs |
| 11 | Done slice / qualification pending | #882 | Compiled Sources lifecycle passes, wrong-pixel publication fails, restored fixture passes. PR #1185 merged after all 17 checks. | Within 90 min upper range | Sampled evidence does not prove every transitional frame |
| 12 | Done | #1186 | #1187 merged; whole packaged Program file passes 110536 identities with zero duplicate final picture in the 30-minute rehearsal. [Spec](reference/program-recording-tail-1186.md). | Within allocation | All 17 exact-head hosted checks passed; issue closed with retained negative and final-file evidence |
| 13 | Done | #1188 | #1190 merged; original session survives stream-first stop after departure; nine files finalize in one take in short and 30-minute runs. [Spec](reference/recording-source-loss-1188.md). | About 25 min investigation/implementation plus shared packaged validation | All 17 exact-head checks passed; issue closed with exact-session evidence |
| 14 | Done | #1189 | #1191 merged; old consumer fails, 2095 native cases pass, and all eight ISO identity judgments pass across 1800.86 seconds with auto-subscribe enabled. [Spec](reference/iso-reader-owner-1189.md). | About 15 min implementation plus 10 min native suite and shared packaged validation | All 17 exact-head checks passed; issue closed with single-epoch arrival/file evidence |
| 15 | Await #867 | #941 | Stop scheduled Program delivery at explicit teardown without hiding active-output failures. [Spec](reference/program-shutdown-941.md). | 45 min, range 30–75 | Prior head passed all 17 checks; integration hit the existing background-decoder readiness assertion on Metal. Preserve the failure and qualify the repair; excluded from frozen beta |
| 16 | Now | #867 | Prove the background transport can be logically Live before its asynchronous decoder is constructed; wait for actual first-picture readiness before the existing strict single-decoder assertion. [Spec](reference/background-decoder-readiness-867.md). | 20 min, range 15–35 | Controlled delayed-worker proof, old-precondition negative control, focused native tests and exact-head hosted gates; keep beta files frozen |
| Unranked | Intake | #1194 | Two-frame internal Program startup records one Unavailable slot at sequence 2 before the measurement baseline; the whole-trace failure is retained. | Not allocated | No causal old-code comparison; distinct from #941 shutdown and outside the frozen beta |

12:55 reforecast: 2h41 remain. Local test beta 8c8e15b1qa has been handed to the owner after a 60.1005536-second eight-source Program/ISO/SRT regression and exact-session finalization. All eleven decoded judgments pass; this is not the 30-minute RC gate. The public beta still needs merges, exact main identity and hosted installer qualification. Keep its contents fixed. Use independent capacity for #941 while preserving the owner's local test session; replenish again when that slice finishes.

12:22 reforecast: 3h14 remain. Monitor and departure repairs merged. Use freed capacity for the observed empty-take failure, finish Sources/final-picture acceptance, and preserve time for corrected integrated checks. The Mac diagnostic sample passed but did not explain the earlier failure; #1074 remains held. Replenish again if these slices finish early.

13:55 reforecast: 1h41 remain in the window. #1186 and #1189 repairs are merged after exact-head gates; #1188 is validating their integration. The immutable 30-minute Program/eight ISO/SRT comparison ends about 14:04, then finalize, restore settings and decode every output. Reserve 60–90 minutes for clean public-beta building, final main checks and installer qualification, overlapping independent hosted work. #941 passed 2099 native cases and isolated close traces; its Mac job had a zero-step runner-acquisition cancellation, retained and retried. #1178 adds native phase evidence with unchanged latency limits; its controlled timing tests now pass in hosted CI, while native/hosted causal evidence remains pending. No builds or probes overlap collection; no camera/real-SDK/receiver-latency qualification is inferred. Replenish validation work as capacity frees, keeping the testing beta frozen.

14:23 reforecast: approximately 73 minutes remain. All three recording repairs are merged and closed with the complete 1800.86-second synthetic comparison; all eleven decoded judgments pass. Public beta source is frozen at 74495ade, with a clean self-contained shell publish/runtime probe passed and the production native suite running. Reserve the next 35–55 minutes for packaging, exact-main CI and hosted install/probe/uninstall of immutable draft assets. The public beta is not yet published. Keep #941/#1178 out; reconcile their branches locally while release gates run, then replenish follow-up validation without changing the frozen release. Superseded CI runs are retained and cancelled to free runner capacity; no failing performance result is discarded or retried until green.

Allocation baseline: 20 min baseline/planning, 120 Auto, 90 resolution, 45 empty-state, 45 teardown, 60 Tiles, 60 conditional output work, 40 validation/report/replenishment reserve = 480 min. These are adjustable allocations, not permission to stop after one fixed list. Use blocked conditional time for the next actionable issue. Owner-deferred #513, business/credential acquisition, public-provider posting and speculative feature expansion are not silently resumed.

09:03 reforecast: roughly 6h33 remain. The new recorded output failure #1177 takes the freed #1172 slot under the owner's replenishment instruction. Allocate up to 150 minutes to attribution/fix/validation before reforecast, with #919 hosted work overlapping; reuse remaining capacity for the next unblocked reserve. No full-output pass is claimed from stable input geometry or successful writer startup.

09:40 reforecast: 5h56 remain. Auto and empty-state fixes are merged; resolution evidence and participant lifetime fixes await final hosted gates. The second #1177 recording comparison is running at eight actual 1080p feeds after a documented 720p startup ramp. Narrowed timing places repeated multi-millisecond stalls inside admission, with negligible arrival transfer and leaf-lock wait. Reserve up to 100 further minutes for causal attribution/repair and native validation, then reforecast; preserve 90 minutes for matched packaging/output evidence and use freed capacity for #1074/#903. Record a diagnostic result as such, not as a repaired output deadline.

10:15 reforecast: 5h21 remain. #919 merged and frees the #903 slot. #1177 now has live attribution, a failing old-ownership control and passing corrected focused tests; full native checks are running. Target the next 60–90 minutes for an integrated packaged recording comparison and decoded Program/ISO evidence, while #903 source work progresses without overlapping local builds with measurement. #1074 took less active work than allocated because existing production fixtures were reusable; its freed allocation remains available for #903 and fresh intake after the next milestone. No completed batch ends this window.


## Historical schedule — four-hour follow-on — November 5 23:48 to November 6 03:48 Eastern

The owner-authorized conditional batch is triggered: the initial bounded work finished before 06:00 with four merged fixes, passing regression/package gates, and two failed output warmups. Output acceptance remains failed; the next batch addresses the observed causes. This section is the sole current queue and supersedes the completed investigation order below.

| Order | Issue | Work and acceptance | Budget |
|---|---|---|---|
| 1 | [#1168](https://github.com/iamfatness/CoreVideoPro/issues/1168) | Reproduce stale missing-source eligibility after same-kind reassignment; repair the focused assignment path and prove eight actual ISO writers. [Spec](reference/drill-source-warmup-1168.md). Warmup alone failed and is not the fix. | 45 min |
| 2 | [#1166](https://github.com/iamfatness/CoreVideoPro/issues/1166) | **Fixed in code on `feat/graphics-operate` (P1, legacy keyer retired, instances are the only lower-third authority); pending owner pixel verification on an installed build, not closed.** Fix Hide/toggle routing for the active lower-third authority with Guest playlist rows present; retain manual suppression and verify actual packaged output. [Spec](reference/lower-third-authority-1166.md). | 45 min |
| Done | [#1165](https://github.com/iamfatness/CoreVideoPro/issues/1165) | Credential-safe harness prerequisite #1167 merged after hosted checks passed. | Within baseline/handoff |

Remaining allocation: baseline/spec reconciliation 15 min; matched package/regression 45 min; real rehearsal plus 30-minute output collection/judgment 60 min; evidence/issue reconciliation and exact configuration restoration 30 min (240 min total). No local build overlaps live output collection. The full gate remains #989/#1056/#517/#823; source geometry, physical webcam and registered-camera identity limits must be explicit. Do not waive missing frames or substitute counters for decoded output evidence.

[First-batch evidence and limitations](qa/overnight-execution-2026-11-05.md). Fresh triage enumerated 131 open issues at 23:34 (uncapped result); #970 and #551 then closed against merged/current evidence, #1168 added. #618 remains dependent on private SDK hosted provisioning. Other issues were title-screened rather than exhaustively audited. No provider feature work, new designer or broad architecture changes in this batch.

Unranked follow-on intake: [#1171](https://github.com/iamfatness/CoreVideoPro/issues/1171), all eight ISO writers now start, but actual received Zoom video drops to 1280x720 while the subscription still requests 1080p. Preserve the failed full-workload warmup; no quality downgrade or cause claim. Existing [#919](https://github.com/iamfatness/CoreVideoPro/issues/919) also reproduced its caught participant-list teardown callback during the compiled probe. Neither finding displaces the current batch.
## Historical schedule — eight-hour session — November 5 into November 6, 2026

Owner authorized specifications/plans followed by execution, including local app/device rehearsals, at **21:54 Eastern November 5**. The eight-hour endpoint is **05:54 Eastern November 6**. This section supersedes older dated queues for the active session. Use the supplied test meeting if populated; otherwise perform labeled local tests. Before 06:00 completion triggers a fresh four-hour issue-triage/spec/plan exercise. One primary issue per implementation PR; at most three active items; GPU/device workloads run serially.

Specifications and per-item execution/acceptance plans: [overnight reliability runbook](qa/overnight-reliability-2026-11-05.md).

**Outcome:** reduce demonstrated recording/Graphics risk, establish an honest Auto/device/output verdict on one integrated candidate, and leave a reproducible handoff. No new provider, presenter-clock, designer or architecture feature work in this window. Time allocations are investigation limits, not promises to fix unknown causes.

### Historical schedule — three bounded work items

| Order | Primary issue | Scope and done evidence | Limit / stop rule |
|---|---|---|---|
| 1 | [#1143](https://github.com/iamfatness/CoreVideoPro/issues/1143) ISO late-frame loss | Preserve the failed recording and diagnostics; reproduce queue admission at the late-frame/held-frame boundary with controlled scheduling. Distinguish suite interference from a production defect. A fix requires a failing-before/passing-after case, decoded identity/count evidence and zero unexplained dropped frames. | 105 min. If the cause is still unknown after 60 min, spend the remainder capturing a minimal reproducer and exact admission/queue evidence. Do not grow queues, relax held-frame accounting, or call an isolated passing retry a fix. |
| 2 | [#1158](https://github.com/iamfatness/CoreVideoPro/issues/1158) Graphics preparation, with separately tracked [#1157](https://github.com/iamfatness/CoreVideoPro/issues/1157) preview rejection | First record admission/eviction/producer state for the second asset and the complete RPC response for the rejected valid preview. Try controlled interleavings and the recorded suite context. Retain bounded residency, charged live leases, explicit-null validation, private Preview isolation and changing-pixel checks. | 75 min total: 45 min cache, 30 min preview response/reproduction. They are related investigation topics, **not an assumed shared cause**. Separate fixes/PRs if both require code. Unresolved evidence is an acceptable bounded outcome; a green isolated rerun is not closure. |
| 3 | [#1137](https://github.com/iamfatness/CoreVideoPro/issues/1137) monitor retirement fixture | Force the transition between the fixture's two `gpuDone` reads; show whether it produces inconsistent completed/pending evidence. If confirmed, sample once and prove immutable reader evidence plus eventual idle sleep. Preserve the original TSAN failure and run the sanitizer check on the proposed commit. | 45 min. No blanket timeout increases or production worker changes without a reproduced runtime defect. First item to drop if build/reproduction costs exceed budget. |

### Rehearsal prerequisite and new intake

The four bounded fixes above are merged (#1161–#1164). Continue the authorized rehearsal/output work. [#1165](https://github.com/iamfatness/CoreVideoPro/issues/1165) is its required credential-safe harness prerequisite; specification: [drill error evidence](reference/drill-error-evidence-1165.md). No app binary change is included.

Additional output-rehearsal prerequisite: [#1168](https://github.com/iamfatness/CoreVideoPro/issues/1168), establish all requested remote source readiness before Record freezes eligible ISO selection; [specification and plan](reference/drill-source-warmup-1168.md). Preserve the initial seven-writer failure and verify every writer after start. This does not relax source geometry or delivery acceptance.

Unranked intake: [#1166](https://github.com/iamfatness/CoreVideoPro/issues/1166), live rehearsal reproduces accepted lower-third Hide leaving the legacy graphic on Program when a Guest playlist row exists. Preserve this failed acceptance for the conditional next-batch triage. Update: fixed in code on the graphics-operate integration branch (P1); verify on an installed build before closing.

### Eight-hour allocation

| Elapsed window | Minutes | Deliverable |
|---|---:|---|
| 00:00–00:30 | 30 | Baseline: pin current main and CI state; record installed build/profile/devices and active outputs; retain previous installer and restore path. Reconcile the highest-confidence stale issue, #1133, against merged #1132 and its exact-head checks. Confirm remote test guests and source availability before promising the full soak. |
| 00:30–02:15 | 105 | #1143 bounded diagnosis/fix above. |
| 02:15–03:30 | 75 | #1158/#1157 bounded Graphics work above. |
| 03:30–04:15 | 45 | #1137 fixture work, or overrun reserve for the first two items. |
| 04:15–05:15 | 60 | Code freeze. Select only reviewed, passing changes; build the matched native/shell candidate, run the full production suite and relevant managed/compiled probes, and start exact-commit hosted checks. Keep failed candidates isolated. Save commit and executable hashes. |
| 05:15–06:30 | 75 | Installed/local rehearsal: Auto 30 min (#1146); capture disconnect/reconnect and brief Tiles stalls 25 min (#758/#993/#1074); Graphics Cue/Show/Hide and four everyday operator tasks 20 min (#1076, #1157/#1158). Record actual Program/webcam identity and action timings. |
| 06:30–07:30 | 60 | 15 min warm/setup, **30 min full-output workload**, 15 min finalize/judge: #517/#823/#1056/#989. No builds or unrelated GPU probes during the run. Use existing pixel-identity judges, not only counters or average FPS. |
| 07:30–08:00 | 30 | Publish evidence and issue dispositions, list exact unresolved failures and next actions, restore the agreed installed state, and prepare the reviewed handoff. Publish a beta only if it was requested and every exact-commit/package gate actually completes within the remaining window. Otherwise leave a candidate with a precise pending-check list. |

**Total: 480 minutes, sequential.** The integration block includes build/CI latency; hosted checks may continue during rehearsal, but local compilation must stop before measurement. If code work slips, remove #1137 first, then reduce the second Graphics investigation; protect the final rehearsal and output-test windows. Do not replace a failed test with repeated attempts until green. One causal change or new diagnostic may justify another bounded trial, with the original retained.

### Rehearsal acceptance and dependencies

- **Auto (#1146):** host plus three guests; sustained turns, backchannels, silence, solo/interview/panel, share start/stop, preference changes, disconnect/rejoin, rejected Take, manual override. Capture intended versus actual people on Preview, Program and webcam; no invented captions, duplicate person, host takeover of guest slots or stale-session cut. Measure time from native eligibility separately from speech onset. #668 is already closed; do not reopen it merely to count tonight's work.
- **Devices/Tiles:** record a real capture unplug/replug with responsive commands and the configured dropout behavior; no fake fresh timestamps on stale pictures. For Tiles, current main already holds brief Zoom stalls for four seconds: verify stable slots during 1–3 s gaps, explicit held status, long-stall removal, immediate video-off/departure and recovery. Four seconds remains a working assumption under #427; do not silently retune it or claim network congestion as a proven root cause.
- **Graphics:** Cue must stay private; explicit Show/Hide must act on the intended item; a failed preview must expose a useful reason. Time the four #1076 tasks and matching Hide/Clear from the same screen. Only call owner-usability acceptance passed when the owner performs the tasks; an agent rehearsal is technical evidence only.
- **Full output gate:** the prescribed eight remote feeds plus webcam/screen workload needs actual available source content and confirmed received geometry. Observe Program recording, every selected ISO, registered OS camera and the configured stream simultaneously. Apply the current source-stall/tail-hold exception exactly as recorded in CLAUDE.md; no pipeline loss, unexplained repeats or reordering. Judge desktop UX separately with its established tolerance. A 30-minute run does not close the separate hour-scale idle-crash issue #513.
- **Unavailable guests/devices:** after the first 30 min, use a labeled local generated-source/device preflight if the required meeting workload cannot be populated. Preserve the same time budget and leave real Zoom/full-load acceptance unverified. Never substitute generated or duplicated guests and call the remote workload passed.
- Local rehearsals are authorized. Before changing the running app, establish that recording/streaming is not active and retain settings/registration. Do not broadcast publicly or send provider chat without the existing controlled-channel authorization and account access.

### Historical schedule — for this eight-hour session

| Bucket | Issues | Treatment |
|---|---|---|
| Evidence/closure reconciliation | #1133; review #618 and #551 | #1133's supporting PR #1132 is merged and its issue comments already record passing exact-head checks. Verify the acceptance link before closing. #618 and #551 are candidates for source/evidence review, **not declared fixed by this audit**. Cap bookkeeping at the baseline block. |
| Implemented, awaiting real behavior | #1146, #1074, #1076, #608, #989, #758/#993 | Reuse the rehearsal/soak above; verify current implementation before proposing more code. #608's superseding root-cause comment and merged #656 matter more than its original hypothesis. #989's merged #990 does not prove the full workload. |
| Credentials or controlled provider access | #1136, #1117, #1118 | Hosted SDK build needs an approved private download source/secret; a local SDK is already a workable release path. YouTube/Twitch need controlled accounts/channel and live moderation events. No dependency on them for tonight's core reliability outcome. |
| Public-release/business dependencies | #423, #424, #425, #426, #435, #437; #427 decisions | Certificate, redistribution answer, reference hardware, feedback/licensing choices and explicit policy decisions are not eight-hour coding promises. Track the actual external dependency. |
| Feature expansion | #1139, #1119, #1120, #1041, #539 | Presenter/authoring expansion, X/LinkedIn, expanded multiview and MXL stay outside tonight's scope. |
| Other open work | Remaining entries in the unranked inventory | Revalidate current code/evidence before ranking. A recent recurrence of source loss, a crash or output corruption discovered during baseline/rehearsal displaces lower-priority work; do not automatically restart an old investigation from its title. |

Inventory and evidence coverage: [November 5 issue triage](qa/open-issue-triage-2026-11-05.md). That file is an unranked snapshot; this backlog remains the only work-order source. No issue is closed by a plan alone. Execution is owner-authorized; measured acceptance and release gates remain required.


**Beta release blocker, November 5 — [#1154](https://github.com/iamfatness/CoreVideoPro/issues/1154):** migrate the two retired macos-14 CI jobs to macos-15 without changing tests or thresholds; required to complete the owner-authorized beta.

**Owner-directed Auto timing completion, November 5 — [#1150](https://github.com/iamfatness/CoreVideoPro/issues/1150):** run continuous person/scene holds concurrently while Preview warms; retain readiness, confidence and manual-control gates. Installed conversation acceptance remains #668.

**Owner-directed Auto completion, November 5 — [#1148](https://github.com/iamfatness/CoreVideoPro/issues/1148):** preserve Take failures for same-scene person changes. Follow with [#1149](https://github.com/iamfatness/CoreVideoPro/issues/1149) lifecycle recovery and the timing/rehearsal acceptance in #668. Owner requested completion of these remaining repairs.

**Owner-directed Auto repair, November 5 — [#1146](https://github.com/iamfatness/CoreVideoPro/issues/1146):** keep native shot selection and bindings together, apply operator preferences inside the director, reset interrupted holds, and qualify actual Preview/Take outcomes. Preserve #668 guest identity/manual-control rules. Evidence and installed scenarios: [Auto director qualification](qa/auto-director-policy-2026-11-05.md). Caption defect #1144 remains separately scoped.

**Owner-reported Auto defect, November 5 — [#1144](https://github.com/iamfatness/CoreVideoPro/issues/1144):** Auto creates an enabled caption strip without a transcription source. Remove unsupported enablement, reject legacy enable requests and preserve separately supplied caption cues. Broader Auto scene-choice quality remains a separate acceptance concern.

**RC blocker, October 23 — [#1030](https://github.com/iamfatness/CoreVideoPro/issues/1030):** on the live show with beta-2026-10-23-1072a50 a Zoom ISO participant left mid-recording, Media Foundation throttling blocked his ISO's silence write forever, and the unbounded `closeWriters` join wedged the recording file-control lane for the rest of the show (second Record press failed; the core missed the shell's close grace). Fix PR [#1035](https://github.com/iamfatness/CoreVideoPro/pull/1035): sink-writer throttling disabled for Program and every ISO with held video frames replacing its back-pressure, no silence-fill for a departed participant (roster read outside coreMutex), bounded joins that abandon a stuck writer, and honest loss text. Detail in [iso-recording](reference/iso-recording.md). Acceptance still needs a live departure during a recording: the departed ISO finalizes at its real duration, the re-formed take starts, and Record works again without a restart.

**Owner direction, October 23 — first release candidate:** the credibility PRs, the engine host (#965) and dependabot were merged and beta-2026-10-23-1072a50 was published WITHOUT a rerun of the 30-minute outputs soak (the test meeting had no remote feeds). The owner then asked for the open-issue inventory before a first RC and chose to start on the code-only items. Merged the same morning: [#1026](https://github.com/iamfatness/CoreVideoPro/pull/1026) (#863/#888 short installer staging root), [#1027](https://github.com/iamfatness/CoreVideoPro/pull/1027) (#551 regression test; the defect was already fixed by #833), [#1024](https://github.com/iamfatness/CoreVideoPro/pull/1024) (#443 `scripts/qa/outputs-drill.ps1`, never run live yet), [#1025](https://github.com/iamfatness/CoreVideoPro/pull/1025) (#1009 local recording without a meeting; changes the #732 crash-resume rule to resume unless the Zoom rejoin failed; owner confirmed the same afternoon). Still code-only and unstarted: #439 GPU-tier defaults (needs the tier policy), #445 teardown audit, #434/#436 production endpoints (need the URL and domain), #433 crash-dump key (owner said yes to HKLM; PR #1033 open, installed acceptance pending). #781 Frame Server refresh on upgrade: implemented on `codex/rc-781` (PR open; Setup stops a FrameServer instance still serving another CoreVideo camera DLL, exit 3 + warning if it cannot, real 64-bit `Inspect`); the live Stop probe and the installed upgrade acceptance are owner-run and pending.

**Owner direction, October 22 — credibility before the closed beta:** after the 30-minute outputs soak passed and beta-2026-10-22-f96a136 was published, the owner asked how far a public release is and chose to start on the credibility defects first: every panel, control or value is wired to something real or removed, never invented (rule in [honest-reporting](reference/honest-reporting.md)). Three lanes: shell [#1021](https://github.com/iamfatness/CoreVideoPro/pull/1021) (#767 #761 #766 #764), core [#1023](https://github.com/iamfatness/CoreVideoPro/pull/1023) (#765 #519 #763 #766 #764), services [#1020](https://github.com/iamfatness/CoreVideoPro/pull/1020) (#743). Merge #1021 before #1023. The public-release critical path stays tier 0 (#423 signing certificate, #424 Zoom SDK redistribution, #425 reference machines, #426 feedback channel, #427 rulings) and tier 2 plumbing (#433-#437); none of those are engineering-blocked.

**Owner gate ruling, October 22 — release gate is outputs only:** Program recording, every ISO, the registered OS camera and any stream must deliver every source frame exactly once over the 30-minute workload (zero tolerance). The on-screen Studio cells are a UX metric judged by `scripts/qa/desktop-picture-cadence.py` v2 against a tolerance (no hold over 100 ms, omission ratio under 1 %), because Windows composes windowed surfaces at the beat between mixed-refresh monitors for every application; the app-less control reproduced the omission with the media core stopped. Qualify on the real mixed-refresh desk; never ask customers to match refresh rates. Retired: elevated PresentMon/ETW scanout proof, DXGI frame-statistics reconciliation, VBlank phase fitting, NVIDIA profile audits, and buffer/credit/alpha/Present(0) presenter experiments. Sequence: install a1e79e1 (Present(1) restored) → #1013 probe to twelve sessions reserving Program and stream → add a local SRT/RTMP stream to the workload harness → 30-minute soak judged on outputs → merge #1018/#1008, publish, desktop-shortcut acceptance. Detail in CLAUDE.md "What the release gate is, and is not".

**Owner Graphics follow-up, October 21 — [#1012](https://github.com/iamfatness/CoreVideoPro/issues/1012):** finish local logo upload for the declarative logo templates as a dependency of #1007; verify private Preview, explicit Cue/Show and installed camera pixels before acceptance.

**Graphics installed dependency — [#1011](https://github.com/iamfatness/CoreVideoPro/issues/1011):** fast Take/LT in chose a valid outgoing camera from mixed fade attribution. Prefer actual incoming `take-in:` layers and refuse outgoing-only transition attribution; preserve the failed installed trial and verify immediate camera/screen handoff without sleeping through the failure.

**Owner priority, October 21 — [#1007](https://github.com/iamfatness/CoreVideoPro/issues/1007):** audit Graphics for Zoom-only assumptions and incomplete workflows. Generalize source-bound lower thirds to webcams and screen capture, qualify transparent PNG import/composition and verify the installed desktop-shortcut app before completion. Preserve source lifetime fences, private Cue/Program isolation and independent full-workload performance gates.

**Owner beta release direction, October 21 — [#974](https://github.com/iamfatness/CoreVideoPro/issues/974), PR #1008:** the latest owner instruction replaces the earlier one-release exception: finish full-workload qualification with local recording and registered virtual camera, fix failures, then merge, build, publish and install. Eight actual live remote feeds, webcam, moving screen capture, Multiview and Preview remain required. Preserve failed and missing evidence; no merge or beta publication until all required checks pass.

**Qualification dependency — [#1013](https://github.com/iamfatness/CoreVideoPro/issues/1013):** the encoder probe stops at eight sessions, below Program plus eight ISOs, forcing the last ISO to software. Measure the full supported encoder inventory without assuming driver capacity, preserve lower-capacity fallback, and verify actual installed hardware placement and unchanged full-workload delivery gates.

**Qualification dependency — [#1014](https://github.com/iamfatness/CoreVideoPro/issues/1014):** remove the measured WGC CPU round trip and investigate remaining exact webcam-selection delays under recording load. Preserve source identities, bounded ownership and independent CPU/ISO consumers. Require per-frame source and mapped display evidence; advancing Program counters cannot qualify stale source pictures. This remains within the owner's #974/#1007 full-workload request.

**Qualification test dependency — [#1015](https://github.com/iamfatness/CoreVideoPro/issues/1015):** scope browser mock environment and keep the native test runner's COM apartment alive across successive real capture fixtures, matching production lifetime. Retain the interrupted capture-enabled run; require actual WGC/browser pixels and the complete suite before accepting #1014.

**Source deadline dependency — [#1016](https://github.com/iamfatness/CoreVideoPro/issues/1016):** integrate source preparation and composition into the existing Program deadline budget. Retain exact selected identities, original deadlines, total buffering and bounded capacity; require causal late-preparation tests and installed full-workload evidence. Scheduling alone did not remove holds. This blocks #1008 merge/publication under the owner's root-cause instruction.

**Qualification CI dependency — [#1017](https://github.com/iamfatness/CoreVideoPro/issues/1017):** synchronize completed observation-reader leases before bounded snapshot slots are reused. Retain the 37-warning ThreadSanitizer failure, fixed capacity and nonblocking publisher refusal; require concurrent reuse coverage and a clean sanitizer job before #1008 merge/publication. This is not yet established as a video-stuttering cause.

**Source cadence dependency — [#1019](https://github.com/iamfatness/CoreVideoPro/issues/1019):** stop latest-arrival sampling from repeating and skipping already prepared webcam pictures. Resolve explicit source cadence within the existing preparation/deadline budget; preserve exact identities, bounded ownership, ISO fidelity and actual-picture gates. The installed short run passed output identities but failed source pictures, so #1008 remains blocked.

**Beta CI dependency — [#1006](https://github.com/iamfatness/CoreVideoPro/issues/1006):** initialize clock publication storage before launching its worker. Keep strict revision/visibility checks while distinguishing bounded controller-busy admission from configuration errors; validate the retained macOS failure and thread-sanitized clock lifetime before releasing #974.

**Full-workload gray-source dependency — [#1003](https://github.com/iamfatness/CoreVideoPro/issues/1003):** Program can stamp consecutive output counters while Zoom/screen GPU preparation is refused and the actual source image is gray. Preserve the live `preparation-retiring-generation-capacity` failure, reproduce bounded generation ownership and require actual source admissions/pixels in qualification. Fix retirement without raising memory/lease limits; the display move is not established as its cause. No beta publication.

**Full-workload screen-capture dependency — [#1002](https://github.com/iamfatness/CoreVideoPro/issues/1002):** the owner confirms video moves on DISPLAY3 while its CoreVideo input freezes. Retain the engineering run's 41-second source-progress stall and distinguish it from the older installed core's stale API/control stall. Measure capture callback, bounded worker, GPU readiness and publication ownership; require actual moving-screen progress with recording/virtual camera before qualification. No static-desktop waiver or beta publication.

**Full-workload UI delivery dependency — [#997](https://github.com/iamfatness/CoreVideoPro/issues/997):** native Program deadlines and actual recording/OS-camera/ISO pixels passed the retained 30-minute component run, while UI Present commits remained below 60 per second. Measure readiness between periodic polls, preserve existing deadlines and bounded ownership, and require real UI delivery evidence before publication. This is part of the owner's ongoing root-cause and full-workload qualification request; the replacement eighth remote is now available, but the new eight-remote run failed OS-camera continuity and remains unqualified.

**Full-workload camera dependency — [#1000](https://github.com/iamfatness/CoreVideoPro/issues/1000):** the eight-live-1080p run skipped one Program identity inside the Windows camera source, while its matched recording retained it. Reproduce the consumer/publication phase crossing and preserve bounded ownership and original request deadlines before rerunning the owner-requested full workload. No beta publication.

**Unranked finding — [#998](https://github.com/iamfatness/CoreVideoPro/issues/998):** investigate slow redaction of one long diagnostic string. Retain the aborted synthetic regression separately from the actual workload allocation evidence; this is not established as the live failure's cause. **2026-10-25 (CI sweep A):** root cause found and fixed in the sweep-A PR: the secret-assignment regex began with a greedy `\w*`, quadratic on a long word run; now linear (tests: 7 long-input shapes redact in well under a second, they took minutes before).

**Full-workload camera repeat dependency — [#991](https://github.com/iamfatness/CoreVideoPro/issues/991):** registered OS camera pixels exposed one held identity after 27 minutes while native Program counters stayed clean. Preserve that failed run, establish cadence from the first actual fresh emission without extending issued read deadlines, serialize request ownership and test restart fences. Require fresh installed recording/OS-pixel and full-workload evidence before publication.

**Full-workload Zoom fidelity dependency — [#989](https://github.com/iamfatness/CoreVideoPro/issues/989):** unchanged source epochs exposed hundreds of Zoom frames omitted before ISO recording despite zero writer drops. Preserve selected ISO ingest arrivals before latest-picture playout, reject fallback to older render frames during empty batches, and separately repair/account shared-memory reader loss. Actual source/reader/recorded identities and fresh installed workload evidence are required; the current qualification run cannot pass overall.

**Full-workload readout dependency — [#987](https://github.com/iamfatness/CoreVideoPro/issues/987):** explicit ISO re-arm after Unassign must refresh the armed count even when persisted intent is unchanged. Preserve engine-reported raw-media facts through the spine/read model so recording preflight follows confirmed capture start/stop instead of a stale join-time warning. Validate the installed controls before publication; do not infer capture from toggle intent.

**Full-workload qualification dependency — [#984](https://github.com/iamfatness/CoreVideoPro/issues/984):** the owner's requested full-workload checks exposed 1,668 camera arrivals skipped before ISO admission while recording drop counters stayed zero. Preserve actual selected camera arrivals through a bounded ref-only CPU branch, account for pre-ingest loss and rerun the installed workload. Passing Program counter bands cannot substitute for camera source fidelity. This is part of the authorized keep-fixing-failures qualification work; publication remains blocked.
**Owner-approved UIUX batch, October 20 — [#978](https://github.com/iamfatness/CoreVideoPro/issues/978):** audit shipped Graphics/starter/source-text behavior, then finish template-to-Studio guidance, default/custom/hidden guest text and guarded automation editing under #927/#593/#929. Preserve the installed app, GPU, profile and camera registration while the other chat validates #975. Source work, CPU-only tests and hosted CI only; installed/native output acceptance stays separate. #955 owns footer status/alignment.

**Owner follow-up, October 21 — #968 within #960:** diagnose and fix the decoded audio gaps, then rerun full Studio crash-survival validation for PR #965. This is a blocker in the active #960 lane, not an additional WIP item. Retain failed evidence and require decoded recording and received-stream continuity.

**Owner implementation direction, October 19 — #960:** merge #964 and start the
reconnectable EngineHost vertical slice. #960 is the active stability item;
#961–#963 remain dependent. Keep the installed app and live show untouched and
use isolated candidate validation. Planning-only language below is superseded
for #960, not for default enablement or production rollout.

**Owner priority, October 20 — [#974](https://github.com/iamfatness/CoreVideoPro/issues/974):** fix camera ISO re-arm synchronization after Unassign, then complete the eight-Zoom/webcam/screen workload with Multiview, Preview, local recording and virtual camera. Retain failed runs and require per-frame delivery evidence before calling qualification passed. Only then build, publish and install the corrected beta using the established local process.

**Qualification dependency — [#976](https://github.com/iamfatness/CoreVideoPro/issues/976):** recording retry reaches a new requested/preparing session then is cancelled before any frame is written after an earlier failed take. Scope terminal observations to the explicit request's native session; preserve real new-session failure reporting and verify actual Program/ISO progress before resuming #974 combined qualification.

**Current beta installation dependency — [#971](https://github.com/iamfatness/CoreVideoPro/issues/971):** the owner ended the show and authorized local build, installation and desktop-shortcut camera/Unassign acceptance. Retain the failed exact-asset installer trials, enforce one worker reply, preserve setup errors through rollback and remove owned retry artifacts. Normal installer and actual desktop camera/Unassign checks must succeed before acceptance; per-frame workload qualification remains separate and unverified.

**Release preparation dependency — [#966](https://github.com/iamfatness/CoreVideoPro/issues/966):** two main CI runs lost a Graphics heading edit before its callback committed. Reproduce through compiled controls, preserve pending edits across model refresh and retire stale bindings; keep the real edit assertion. This blocks the #857/#956 candidate's green-source gate and remains source/hosted-CI work during the owner's show.

**Owner release order, October 19 — #956/#857:** include #957 and the desktop-user camera registration repair in the next beta. Preserve the running show: no local install, shortcut/profile/registry change, app launch/restart or live camera/input test until the owner ends the show. Prepare source, remote CI and candidate packaging meanwhile. Release acceptance remains pending until the installed app launched from the owner's regular desktop shortcut delivers camera frames and reuses an Unassigned input through its real controls. Source/fixture/clean-runner checks alone do not satisfy that gate.

**Owner Sources regression, October 19 — [#956](https://github.com/iamfatness/CoreVideoPro/issues/956):** Unassign leaves the input row dead. Keep the empty row's unified source picker reachable and verify repeated same-row source reuse through compiled controls without restarting or changing other inputs/Program.

**Owner planning direction, October 19 — engine survival:** turn the architecture
review into an executable plan, starting with production surviving a WinUI crash.
Track the outcome under [#959](https://github.com/iamfatness/CoreVideoPro/issues/959)
and the [implementation contract](reference/engine-ui-crash-survival-plan.md).
The scoped dependency sequence is recorded in Next below. This authorizes the
plan/backlog intake; it does not start four development items, supersede unrelated
Now work, enable the feature, or change the installed app. Maximum three active
development items remains. #930/#517 delivery acceptance is not waived.
**Owner Studio review follow-up, October 19 — [#954](https://github.com/iamfatness/CoreVideoPro/issues/954):** correct stale output status text, distinguish observed output progress from configuration, remove redundant footer summary text and align production/telemetry baselines. Validate state transitions and compiled bindings as well as fit; preserve the running review app.

**Owner review follow-up, October 19 — #951/#927:** Studio's bottom controls do
not fit at 1080p and the template workflow is still unclear. Restore complete
Studio control fit with full-workspace compiled geometry and renders; preserve
Studio behavior. Clarify the template-to-Studio workflow against the owner's
review feedback. Use API/offscreen checks and preserve the installed review app.

**Owner direction, October 19 — #927:** fix the rejected Graphics private-preview
request and replace the editor-first entry with populated, coordinated show
starters. Let operators choose, experiment privately, customize and explicitly
add a show look without changing Program or Studio's layout. Validate actual
native preview pixels as well as the bounded 1080p controls. Preserve the running
installed app and use API/offscreen candidate tests.

**Owner direction, October 18:** identify and fix the causal #857 webcam ownership
failure before publication. Then merge #945 and install the complete Graphics
redesign for review. Use the API/background diagnostics. Keep failed trials and
the later passing trial distinct; no publication based only on recovery.

**Owner approval, October 17 — #942:** implement the approved 1080p/100%
Graphics workspace and explicit Use in Studio assignment. In Studio, add only
the assigned-look label beside the existing lower-third toggle; preserve all
other Studio layout and controls. Use isolated API/offscreen validation and
leave the installed app, camera registration and production profile alone.
This is the current UI implementation priority; existing output acceptance
gates and the separate release-blocking #943 remain open.

**Owner direction, October 17 — merge and cut beta:** integrate the seven open
PRs and qualify the immutable Windows assets. Release blocker
[#940](https://github.com/iamfatness/CoreVideoPro/issues/940): camera setup must
hash its payload without optional PowerShell command discovery; require actual
clean-runner install/probe/uninstall before publication. Full-workload frame
acceptance remains governed by #930.
Post-merge release gate [#943](https://github.com/iamfatness/CoreVideoPro/issues/943):
eliminate RPC writer shutdown lost wakes; retain the 900-second failed native
run and require a forced-race regression plus fresh beta qualification.

**Owner approval, October 16 — first Volt milestone:** execute the approved
graphics specification through [#926](https://github.com/iamfatness/CoreVideoPro/issues/926)
(native first consumer), [#927](https://github.com/iamfatness/CoreVideoPro/issues/927)
(complete workspace/migration), [#928](https://github.com/iamfatness/CoreVideoPro/issues/928)
(title/bug/clock consumers), then [#929](https://github.com/iamfatness/CoreVideoPro/issues/929)
(qualified graphics automation, dependent on #761). Work sequentially through
the dependency gates, with at most three active issues. This implementation
priority supersedes earlier documentation-only restrictions. Preserve the
installed app, camera registration and production profile until the complete
feature is ready for review; use isolated API/offscreen tests. Data graphics
remains outside this first milestone. Parent/spec: #924.

**Owner direction, October 16 — graphics review:** reconcile the supplied Volt
proposal with #847/#764/#761/#592/#593 and deliver the complete specification and
implementation plan under [#924](https://github.com/iamfatness/CoreVideoPro/issues/924).
This authorizes documentation for review, not graphics implementation or an app
restart. See [specification](reference/volt-graphics-spec.md),
[reconciliation](reference/volt-graphics-reconciliation.md), and
[implementation dependencies](reference/volt-graphics-implementation-plan.md).

**Owner direction, October 16, live stutter incident:** audit and fix hidden UI
dependencies under [#930](https://github.com/iamfatness/CoreVideoPro/issues/930).
Validate eight remote feeds, webcam, screen capture, multiview/Preview, local
recording and virtual camera. Restarts and administrator tracing are authorized
for this incident. Functional success cannot close frame-performance acceptance.

**Owner direction, October 16:** implement [#922](https://github.com/iamfatness/CoreVideoPro/issues/922)
validated RTMP/SRT destination control actions using isolated API tests. Preserve
the installed app, meeting and production preferences; no restart or installation.

**Owner direction, October 15:** diagnose and fix #916 source video delay in
Inspect using API/offscreen validation; preserve the running installed app.
**Owner direction, October 15:** implement #920 alongside the #916 source-preview
investigation; validate repeated active Join through API/isolated tests without desktop input.

**Owner direction, October 15, approved Sources design:** implement #590 as the
table-first workspace with inline quick source patching, an optional inspector and connected existing grade
editor. Preserve every existing source, MV, ISO, audio, adapter and grading
capability; the web mockup is not permission to remove controls. Build an isolated
review candidate on the submitted UI/UX batch; leave the installed app and
production settings untouched. See reference/sources-table-workspace-spec.md.

**Owner direction, October 15:** finish the full operator UI/UX review batch while
the owner is away: starter scenes, Sources identity/clarity, shared adjustments,
lower thirds, grading/ROI and Settings/navigation. Work sequentially within the
three-item limit. Use API/offscreen dev processes and isolated profiles; leave the
installed app, production settings, camera registration and desktop alone. Deliver
one coherent review candidate with focused PRs and honest acceptance evidence.
This development priority supersedes October 14; media acceptance remains open.
**Owner priority, October 14:** investigate [#904](https://github.com/iamfatness/CoreVideoPro/issues/904)
and build the [Program display zero-miss repair plan](reference/program-display-zero-miss-plan.md).
Use API-only control while the owner uses the PC. Preserve the original three
copy skips and distinguish a confirmed loss boundary from an unproven refusal
reason. This owner-directed investigation takes the active delivery lane;
the other merged-code acceptance gates remain open.

**Owner-ranked continuation, October 14:** after the implemented #904 copy
repairs, address the camera reader under #517 first, then source-generation
continuity under #908. These are the next two items in the active delivery lane;
API-only control and the existing zero-miss acceptance criteria still apply.

**Owner-approved bundle, October 14:** work three parallel development tracks:
[#872](https://github.com/iamfatness/CoreVideoPro/issues/872) audio monitor lifecycle,
[#882](https://github.com/iamfatness/CoreVideoPro/issues/882) source thumbnail identity,
and [#869](https://github.com/iamfatness/CoreVideoPro/issues/869) GPU fixture modes.
The #872 stale-start fence, #882 source thumbnail isolation and #869 GPU fixture
modes are merged through #896, #899 and #895. The #873 bounded staging/off-lock
annotation follow-through is staged in #901; installed full-load acceptance remains.
The coordinator reconciles shipped versus accepted work, including #857 installed
beta/recovery validation. Maximum three development issues in flight.
The owner accepted administrator consent: October 14 beta is installed, both camera
ownership entries and shortcuts are verified, and the October 13 install was removed.
The first OS receiver trial had 28 repeats/missing identities in an old serving DLL.
After Frame Server refresh, a serving-identity-qualified 45-second measured trial
passed with 2,701 samples and zero identity losses. Both trials remain under #517;
the short reference does not close sustained, mixed-load or real-meeting acceptance.
Installation is complete; real-meeting and zero-miss output acceptance remain open.

**This is the only ordered list of work.** Status and detailed evidence live on
linked GitHub issues. Rules: [AGENTS.md](../AGENTS.md).

**Owner UI/UX direction on 2026-10-09:** while the grading/framer build awaits
the weekend bake, execute the quick setup bundle sequentially: #587 first-click
Join, #594 Health inside Settings, then #595 opt-in OHG navigation. Each gets a
focused PR and short installed acceptance; sustained media qualification remains
separate. Sources/lower-third/starter-scene work follows this bundle.

**Owner lower-third direction on 2026-10-09:** include appearance and
customization [#847](https://github.com/iamfatness/CoreVideoPro/issues/847) in
the lower-third batch alongside #592/#593, before starter scenes #591. Deliver
polished presets and a shared appearance editor with actual native output effects;
source text remains in Sources. Keep short output acceptance and weekend bake distinct.

**Owner control-usability direction on 2026-10-09:** extend the operator batch
with [#848](https://github.com/iamfatness/CoreVideoPro/issues/848): scene, audio,
grading and lower-third controls need direct manipulation, meaningful units/ranges,
clear defaults/reset and visible feedback. Implement the shared interaction standard
through the existing #847/#835/#591 consumers. Owner clarified that sliders with
synchronized exact number entry are preferred for continuous adjustments; follow
the [operator adjustment control specification](reference/operator-adjustment-controls-spec.md).
This broadens the accepted UI scope without displacing media acceptance or inventing
a separate work order.

**Owner bundled design request on 2026-10-09:** scopes in the grade workspace
must optionally analyze only a selected ROI (#835). Bundle that with #847/#848,
lower-third text/stability and starter-scene usability under the
[operator editing specification](reference/operator-editing-bundle-spec.md) and
[implementation plan](reference/operator-editing-bundle-plan.md). ROI changes
analysis only, with an editor-only guide; full-source grading/output remains intact.

**Owner top priority on 2026-10-08:** advanced per-source grading
[#835](https://github.com/iamfatness/CoreVideoPro/issues/835), with an optional expanded
workspace, editable curves, histogram, waveform and vectorscope. Its first slice
includes the grading preview/output consistency repair from #764. This supersedes
the earlier code-work order; installed recording acceptance can continue alongside it.

**Earlier owner focus on 2026-10-04:** accurate output/health reporting,
then dropped settings and automation behavior, then operator usability. The review
found 90 open issues against `main` `92e6b1ea`. Installed acceptance continues alongside
this sequence; the owner's two-hour bake reports positive render and virtual-camera
behavior, without closing the remaining measured delivery and lifecycle requirements.
The Unranked tables retain issue detail; Now and Next are the work order.

**October 10 UI/UX delivery reconciliation:** #837, #840, #842–#846, #849 and
#855 are merged and included in installed `beta-2026-10-10-abb97fb`. Remaining
issue acceptance is consolidated in the
[installed UI/UX acceptance protocol](qa/operator-uiux-installed-acceptance.md).
Existing order is unchanged; implemented items awaiting acceptance are not Done.

Owner-requested order review 2026-09-27 against `main` `0ff22af4` and linked
issues: #659, #661, #663 and the #674 implementation slices are merged. The
Now/Next tables below replace the exhausted 2026-09-26 Now queue.
Earlier #616, #601, #617, #622, #530, #621, and #540 are closed.
The owner paused the remaining private-SDK CI work in #618 pending research.
Owner promoted and completed source-bus ingest extraction (#540). On 2026-09-26 the
owner approved executing the #657 control-state plan before SRT/NDI edge I/O (#538);
its three implementation slices are now merged, while parent qualification remains.
Owner accepted live lip sync (#579) and first Takes (#555) on beta `db9e703`.
#513 validation remains deferred; #582 range correction is in live validation.
#668 speaker-floor director implementation is merged, with installed acceptance open.

Architecture review pin: commit `6f4f025` (2026-09-24). Issues #616–#622 are that
review. Live incidents (#615, #608, #624) stay unranked and may
preempt this list on a show night.

## How to use this file

1. Work the first unblocked **Now** item. Maximum 3 in flight.
2. New findings get a GitHub issue and an unranked row; the owner ranks them.
3. Close only after a merged fix meets acceptance, or an explicit owner disposition.
4. A fix awaiting live acceptance is not Done. A non-reproducing report is not a confirmed current defect.
5. Build/run guidance lives in `CLAUDE.md`; design documents are not work queues.

Priority remains show survival, diagnosability, real-show usability, then external
installation. Build one source bus before adding more ingest paths. MXL stays parked.

Owner-approved on 2026-10-11: execute #802 production source preparation and
expired-ready Program queue recovery, then require zero missed delivery slots
while repeatedly loading the 1080p background in the designated test meeting.
Preserve the existing session while building; restart/rejoin for candidate validation.

## Historical schedule — owner-accepted order (2026-10-08)

Owner-ranked work on November 5 (status remains in the linked issues).

| Issue | Work |
|---|---|
| [#1118](https://github.com/iamfatness/CoreVideoPro/issues/1118) | Twitch adapter merged in #1138. Use a controlled channel for deletion, clear, revocation and deliberate Show checks. |
| [#1131](https://github.com/iamfatness/CoreVideoPro/issues/1131) | Make virtual-camera fixture permissions and no-file cleanup self-contained, preserve private slot isolation and report cleanup failures explicitly. |
| [#1135](https://github.com/iamfatness/CoreVideoPro/issues/1135) | Reproduce and correct unreadable Graphics builder review captures; preserve geometry evidence separately and inspect 1360×768 and 1600×900 images. |


Owner-directed active stability work: [#960](https://github.com/iamfatness/CoreVideoPro/issues/960),
reconnectable EngineHost with real opt-in WinUI/native consumer. This is one active
item; dependent #961–#963 do not start concurrently.

| Issue | Owner-ranked work |
|---|---|
| [#1141](https://github.com/iamfatness/CoreVideoPro/issues/1141) | Seed the compiled camera test's inactive history file before the reader opens, preserve sample and pixel checks, and verify pacing with fixed clock ticks. |

Owner approved the [cross-subsystem isolation plan](reference/realtime-isolation-audit.md)
on October 12. Start its first real status/observation consumer under #870,
then the focused #872/#873 crossings. Keep the existing #517/#823 installed
delivery qualification and initiating-cause attribution gates; approval does
not close them or displace the remaining issue-specific acceptance.

Owner-approved follow-up on 2026-10-10: implement [#853](https://github.com/iamfatness/CoreVideoPro/issues/853), draw-first rectangle/circle scope ROI and collapsed precision controls, before further UI/UX slices. Preserve the running meeting. Zero missed delivery slots remains paramount; the owner is researching the #825/#517 misses separately.

Three lanes, at most one item in flight per lane and three total. Start with #835;
the earlier operator-focus rows follow it sequentially. Owner UI/UX focus
(October 5): pair #507 transport-layout safety with #759/#610 reporting for the first
visible beta milestone; keep the rest of usability after settings/automation. Lane C acceptance
can continue alongside that code work; new live failures can still preempt it.

Implementation and acceptance for these three areas are described in the
[operator reporting and behavior plan](reference/operator-reporting-behavior-plan.md).
That document explains how; this table remains the only ranked work list.

Owner direction 2026-10-03 after the show: start #517 under the
[render isolation and delivery specification](reference/render-delivery-spec.md).
It was the active Lane A item ahead of #538. The owner subsequently approved
desktop validation after the meeting and the [completion plan](reference/render-delivery-completion-plan.md).
Camera attribution/repair and the #781 prerequisite shipped in merged #783;
#780 and the capture reconnect fix #785 also shipped. The approved completion
plan remains the qualification reference for #517, with installed rollback and
failed evidence preserved. The October 4 owner focus below supersedes its code-work
priority while the remaining acceptance stays open.

Owner approved prioritizing [#804](https://github.com/iamfatness/CoreVideoPro/issues/804)
on October 7 ahead of the remaining #802 admission/health work: isolate optional
shell/multiview export API stalls from scheduled Program publication. PR #809 and
PR #808 are merged; the failed intermediate cadence/source evidence remains
retained. Remaining #802 producer and lifecycle work resumes. Installed validation
may resume now that the owner reports the app closed; defaults remain gated by #517.

Owner prioritized [#814](https://github.com/iamfatness/CoreVideoPro/issues/814) on
October 8: implement the recording write-queue specification next. Implementation
merged in #833 and shipped in installed beta `beta-2026-10-08-51d6281`; the owner's
real-meeting bake is pending. Remaining #802/#823 delivery qualification and the
separate #832 thumbnail mutex finding remain open.

Owner ranked [#835](https://github.com/iamfatness/CoreVideoPro/issues/835) first on
October 8: "It is my top rank." Deliver Basic/Advanced expansion, a shared native
grade path, editable master/R/G/B curves and all three truthful scopes as the first
usable slice. The grading portion of #764 is integrated into this work; its other
settings findings keep their existing rank. Qualified primary controls, real LUT
import/stack and reusable presets extend that same implementation. The
[source grading specification](reference/source-grading-spec.md) defines the design
and acceptance contract linked from #835. New live incidents may still preempt the queue.

| Order | Lane | Issue | Remaining work |
|---|---|---|---|
| RC blocker — October 23 live show | A | [#1030](https://github.com/iamfatness/CoreVideoPro/issues/1030) | ISO participant leaving mid-recording wedged the recording lane. Fix PR (throttling off, no departed silence-fill, bounded track joins, honest loss text) built and tested on Windows; live acceptance: a participant leaves during a take, the file finalizes at its real duration, the next Record works without a restart. |
| RC — October 23 gate | A | [#935](https://github.com/iamfatness/CoreVideoPro/issues/935) | Software-encoder ISO admission notice failed the headless gate and was invisible to the operator. PR [#1045](https://github.com/iamfatness/CoreVideoPro/pull/1045): structured `recording.isoAdmission`, MEASURED encoder path (read back from the instantiated MFT) for Program and every ISO, operator InfoBar, validator/drill judge placement as a note and Program-on-software as a FAIL (owner D8/D9). Owner acceptance (plan Task 8): validator runs, stall run, 30-minute drill with `-ProbeMaxSessions 8`. |
| RC follow-up — October 23 live show | A | [#1037](https://github.com/iamfatness/CoreVideoPro/issues/1037) | Render tick reads the Zoom roster and speaker before coreMutex; engine-mutex guardrail on the render gather (CI). Measured on the churn harness: render hold p99 8.9–17.7 ms to 2.8–3.4 ms. Live acceptance: no `render.display-tick` / `cmd.handle` worst attributable to the engine mutex in a show log. |
| #1037 follow-up — command lane | A | [#1048](https://github.com/iamfatness/CoreVideoPro/issues/1048) | #1062 moved spine sync and Zoom snapshot engine work outside coreMutex and fenced the D17 trim prune. The follow-up reuses one roster per session or health response, resolves ISO names from the latest accepted roster, and exposes the guardrail total. Live acceptance: check the next soak's command hold attribution and guardrail delta. |
| #1037 follow-up — frame group | A | [#1049](https://github.com/iamfatness/CoreVideoPro/issues/1049) | Draft PR on `codex/rc-1049`: the frame group is fetched before coreMutex, now the default, with `COREVIDEO_RENDER_FRAME_FETCH=under-lock` as the rollback. Stub-core A/B: median frame-age delta within ±0.14 ms. Under engine-mutex contention, hold p99 fell from 6-8 ms to 1.6-3.7 ms. Remaining: a live soak, then delete the under-lock path (the last `AllowEngineMutexScope`). |
| #1049 live evidence — October 25 soak | A | [#1056](https://github.com/iamfatness/CoreVideoPro/issues/1056) | `beta-2026-10-25-1f697ca`, 30-minute clean-picture soak, 10 participants: one Program frame missed inside a 15,127 µs `coreMutex` hold at `render.display-tick`; over-budget ticks about once a minute, only the two longest cost a frame. Stream, ISO writers and camera publisher clean. Fails the outputs-only rule on one frame; write-up in `docs/qa/rc-beta-acceptance-2026-10-25.md`. The `codex/rc-1049` draft PR adds `[lock-hold-attribution]`, a per-phase breakdown of every over-budget tick, so no stack is needed. Acceptance: a 30-minute 10-participant soak on that build with zero `program-buffer-miss` lines. The procedure is in the #1037 design doc's #1049 addendum. 2026-10-30 drill on the #1062 build: three over-budget render-tick holds (worst 11.6 ms), all attributed to the `program` composite phase with zero engine-mutex wait, no frame lost (one media source, no Zoom feeds); the 10-participant acceptance soak is still owed. |
| Owner current — October 20 UIUX | B | [#978](https://github.com/iamfatness/CoreVideoPro/issues/978) | Graphics workflow clarity and preserved automation drafts; source/CPU-only and hosted checks during #975's quiet GPU window. Companion acceptance under #927/#593/#929 remains independent. |
| Owner review regression — October 19 | B | [#951](https://github.com/iamfatness/CoreVideoPro/issues/951) | Reproduce full Studio footer clipping at 1080p; restore visible, non-overlapping production actions with compiled full-workspace geometry and renders. |
| Owner Sources regression — October 19 | B | [#956](https://github.com/iamfatness/CoreVideoPro/issues/956) | Keep an unassigned input's unified picker enabled; prove repeated source reassignment restores its controls on the retained row without restart or unintended routing/output changes. |
| Owner review follow-up — October 19 | B | [#954](https://github.com/iamfatness/CoreVideoPro/issues/954) | Correct stuck output status text and misleading configured readouts; remove redundant summary and align action/telemetry rows. Prove observed recording/local-stream progress reaches compiled controls. |
| Owner current — October 19 Graphics feedback | B | [#927](https://github.com/iamfatness/CoreVideoPro/issues/927) | Preview/starters merged in #950; review follow-up makes personalization live and joins saved starter adoption to explicit Studio assignment and navigation without putting graphics on air. |
| Owner current — Volt implementation | A | [#926](https://github.com/iamfatness/CoreVideoPro/issues/926) | Native template/instance consumer and bounded preparation with compatibility lower-third pixels. |
| Volt dependent — after #926 | B | [#927](https://github.com/iamfatness/CoreVideoPro/issues/927), [#928](https://github.com/iamfatness/CoreVideoPro/issues/928) | Complete workspace/migration and actual title/bug/clock consumers; activate only as dependency gates pass. |
| Volt dependent — after consumers/#761 | B | [#929](https://github.com/iamfatness/CoreVideoPro/issues/929) | Scoped participant automation, rehearsal and manual override with native outcome evidence. |
| Specification merged; implementation ranked above | B | [#924](https://github.com/iamfatness/CoreVideoPro/issues/924) | Approved graphics specification merged through #925; implementation follows #926–#929 and their individual acceptance gates. |

| Owner first — October 18 release blocker | B | [#857](https://github.com/iamfatness/CoreVideoPro/issues/857) | Capture the failing worker read, fix its cause, validate installed activation and same-process recovery before publication; then integrate #945. |
| Owner current — October 16 incident | B | [#930](https://github.com/iamfatness/CoreVideoPro/issues/930) | Remove UI-paced media dependencies and reject false performance passes; validate all requested live inputs with recording and virtual camera. |
| Owner current — October 16 | B | [#922](https://github.com/iamfatness/CoreVideoPro/issues/922) | Add validated, persisted RTMP/SRT control actions with no restart, secret echo, automatic stream start or change to an active output. |
| Owner current — October 15 | B | [#916](https://github.com/iamfatness/CoreVideoPro/issues/916) | Diagnose select-to-first-present latency, reproduce the exact cause and fix it with API/offscreen evidence; keep the installed app/session untouched. |
| Owner current — October 15 | B | [#920](https://github.com/iamfatness/CoreVideoPro/issues/920) | Fix repeated active Join retaining retired SDK subscriptions and held frames; test lifetime fences and fresh re-subscription without desktop input. |
| 1 — October 15 UI/UX | B | [#591](https://github.com/iamfatness/CoreVideoPro/issues/591) | Finish stable-input scene creation and layout fallbacks, quick solo/two-person/share starters, preserved custom routes and fresh/upgraded profile evidence. |
| 2 — October 15 UI/UX | B | [#590](https://github.com/iamfatness/CoreVideoPro/issues/590), [#882](https://github.com/iamfatness/CoreVideoPro/issues/882) | Sources assignment/offline clarity and identity-safe thumbnail removal/reassignment acceptance. Count one primary development issue per focused PR. |
| 3 — October 15 UI/UX | B | [#848](https://github.com/iamfatness/CoreVideoPro/issues/848) | Finish shared adjustment consistency and actual effect/persistence checks, followed by the approved existing lower-third, grading/ROI and navigation consumers. |
| 1 — October 14 owner priority | A | [#904](https://github.com/iamfatness/CoreVideoPro/issues/904) | Attribute the real-meeting Program-to-Multiview copy refusals, repair the demonstrated GPU admission/progress path, and qualify per-frame identity/deadline continuity. [Cause analysis and repair gates](reference/program-display-zero-miss-plan.md). API-only control; no buffer/quality tradeoff or unsupported zero-miss claim. |
| Acceptance | A | [#872](https://github.com/iamfatness/CoreVideoPro/issues/872) | Stale device-start fence merged in #896 with green exact-head CI and deterministic stalled-stop tests. Physical device continuity and installed zero-miss acceptance remain open. |
| 2 — October 14 | B | [#882](https://github.com/iamfatness/CoreVideoPro/issues/882) | Per-source GPU publication, incarnation fencing and visible-page bounded export demand merged in #899. Native and managed regression coverage passed; actual packaged Sources-page removal, reorder, reassignment and reconnect acceptance remains open. |
| Follow-through — October 14 | C | [#873](https://github.com/iamfatness/CoreVideoPro/issues/873) | Bounded pre-drain resource staging and off-lock grade annotation are staged in #901, including admitted barrier ordering, explicit exhaustion, stalled-pump and shutdown coverage. Merge/CI and installed full-load delivery acceptance remain open. |
| Acceptance | B | [#889](https://github.com/iamfatness/CoreVideoPro/issues/889) | Color-binding guard and deferred inspector reconciliation shipped through #890/#892 in October 13 beta. Preserve crash evidence and finish issue-specific installed interaction acceptance; no new implementation is implied by the open issue. |
| Acceptance | B | [#883](https://github.com/iamfatness/CoreVideoPro/issues/883) | Root cause REPRODUCED 2026-10-24: a 5.1 helper inheriting a PowerShell 7 `PSModulePath` cannot resolve `Get-FileHash`. PR `codex/rc-883` pins the helper's module environment (ruling D5) with a diagnostics log, adds the residual version-folder sweep that the registered pass cannot see (one shared metadata list; operator files such as `Recordings\` MOVED to a dated backup with a manifest, ruling D4) and a folder-count report. Tests pass on both PowerShell hosts. OPEN: installed acceptance on a real upgrade (plan Task 7, owner): one version folder, one entry, camera and shortcuts on the new install, settings unchanged, `summary.retained = 0`, backup manifest covering the 12 recording files. Registered entry count alone is insufficient. |
| Owner follow-up | B | [#879](https://github.com/iamfatness/CoreVideoPro/issues/879) | Owner approved the [Scene Builder workspace and Tiles controls](reference/scene-builder-workspace-spec.md) on October 12. Implement the reviewed workspace, mixed-wall layering and controls together; preserve the bake and defer installation until the meeting ends. |
| Owner follow-up | B | [#884](https://github.com/iamfatness/CoreVideoPro/issues/884) | October 13 installed review: apply framing and Tiles opacity/background changes immediately to Preview without changing the source; qualify the visual controls through the native compositor and preserve explicit Take to Program. |
| Owner follow-up | A | [#802](https://github.com/iamfatness/CoreVideoPro/issues/802) | Owner approved October 11: enable completed source preparation in Windows production, isolate optional exports, repair expired-ready queue retirement, and validate repeated cold 1080p background loads with zero missed delivery slots in the test meeting. |
| Owner follow-up | A | [#853](https://github.com/iamfatness/CoreVideoPro/issues/853) | Draw-first rectangle/circle scope ROI, move/resize, cancellation, Clear and collapsed precision settings. [Interaction contract](reference/roi-drawing-tools.md). Owner approved this code slice on October 10; preserve live sessions and keep zero-miss delivery acceptance separate. |
| Owner top | A | [#835](https://github.com/iamfatness/CoreVideoPro/issues/835) | Advanced source grading: optional expanded workspace, truthful native preview/output path (grading portion of #764), master/R/G/B curves, histogram, waveform and vectorscope. Preserve existing grades, source identity, production cadence and quality; scope analysis must be bounded and asynchronous. Then qualify advanced primaries, real LUT import/stack and presets against the same native transform. |
| Owner next | A | [#839](https://github.com/iamfatness/CoreVideoPro/issues/839) | Owner requested a built-in OH Framer on webcam output only after the #835 review rendering, adding a live Program LUFS-S overlay on October 9. [Specification](reference/webcam-framer.md). Preserve the supplied PNG alpha and clean Program/Preview/recording/stream pixels; persist an off-by-default camera toggle and qualify camera publication cadence. #835 implementation merged in #837; combined installed acceptance remains open. |
| Acceptance | C | [#814](https://github.com/iamfatness/CoreVideoPro/issues/814) | [Recording write queues](reference/recording-write-queue-spec.md) merged in #833; beta `beta-2026-10-08-51d6281` is published and installed. Independent Program/ISO queues and Preparing-to-Recording behavior passed local and hosted checks. Owner's real-meeting bake remains open; record actual continuity and final-file evidence without claiming synthetic tests prove live delivery. |
| Acceptance | C | [#790](https://github.com/iamfatness/CoreVideoPro/issues/790) | Screen-share teardown callback reentrancy repair shipped; owner reports the installed screen-share test looks good. Longer live meeting acceptance remains. The historical incident priority does not displace #835 unless a new failure is reported. |
| 0 | B | [#507](https://github.com/iamfatness/CoreVideoPro/issues/507), [#759](https://github.com/iamfatness/CoreVideoPro/issues/759), [#610](https://github.com/iamfatness/CoreVideoPro/issues/610), [#519](https://github.com/iamfatness/CoreVideoPro/issues/519), [#765](https://github.com/iamfatness/CoreVideoPro/issues/765), [#766](https://github.com/iamfatness/CoreVideoPro/issues/766), [#551](https://github.com/iamfatness/CoreVideoPro/issues/551), [#562](https://github.com/iamfatness/CoreVideoPro/issues/562), [#758](https://github.com/iamfatness/CoreVideoPro/issues/758) | Accurate output/health reporting: distinguish connecting, sending and verified receiver playback; show measured counters and explicit unknown/unavailable states. Finish capture liveness, dropout and diagnostic evidence. Start with #759 and #507 transport stability; then #610 degraded status. |
| 1 | B | [#764](https://github.com/iamfatness/CoreVideoPro/issues/764), [#763](https://github.com/iamfatness/CoreVideoPro/issues/763), [#761](https://github.com/iamfatness/CoreVideoPro/issues/761) | Dropped settings and automation behavior: trace each operator setting to its core consumer and observable result. Address discarded settings, NDI group behavior, and Set & Forget / Magic Scene execution; distinguish the merged director slices from unbound automation. |
| 2 | B | [#587](https://github.com/iamfatness/CoreVideoPro/issues/587), [#592](https://github.com/iamfatness/CoreVideoPro/issues/592), [#593](https://github.com/iamfatness/CoreVideoPro/issues/593), [#847](https://github.com/iamfatness/CoreVideoPro/issues/847), [#591](https://github.com/iamfatness/CoreVideoPro/issues/591), [#590](https://github.com/iamfatness/CoreVideoPro/issues/590), [#594](https://github.com/iamfatness/CoreVideoPro/issues/594), [#595](https://github.com/iamfatness/CoreVideoPro/issues/595) | Operator usability: stale Join URL, lower-third consistency, text persistence and appearance customization, useful starter scenes, Sources pruning, Health/OHG placement. #507 transport layout accompanies reporting above. Follow reporting and behavior work above, with the owner's October 9 quick-bundle and lower-third direction recorded above. |
| 3 | C | Acceptance session | Beta `beta-2026-10-04-92e6b1e` is published. Continue running [`docs/qa/installed-acceptance-checklist.md`](qa/installed-acceptance-checklist.md) once. Covers [#732](https://github.com/iamfatness/CoreVideoPro/issues/732), [#725](https://github.com/iamfatness/CoreVideoPro/issues/725), [#724](https://github.com/iamfatness/CoreVideoPro/issues/724), [#735](https://github.com/iamfatness/CoreVideoPro/issues/735), [#668](https://github.com/iamfatness/CoreVideoPro/issues/668), [#674](https://github.com/iamfatness/CoreVideoPro/issues/674), [#608](https://github.com/iamfatness/CoreVideoPro/issues/608), [#582](https://github.com/iamfatness/CoreVideoPro/issues/582), [#568](https://github.com/iamfatness/CoreVideoPro/issues/568), [#569](https://github.com/iamfatness/CoreVideoPro/issues/569), [#581](https://github.com/iamfatness/CoreVideoPro/issues/581), [#473](https://github.com/iamfatness/CoreVideoPro/issues/473) and the first live run of the 2026-10-01/02 fixes ([#740](https://github.com/iamfatness/CoreVideoPro/issues/740), [#739](https://github.com/iamfatness/CoreVideoPro/issues/739), [#757](https://github.com/iamfatness/CoreVideoPro/issues/757), [#758](https://github.com/iamfatness/CoreVideoPro/issues/758), [#759](https://github.com/iamfatness/CoreVideoPro/issues/759), [#760](https://github.com/iamfatness/CoreVideoPro/issues/760)). Record PASS, FAIL or `MISSING_EVIDENCE` per row on its issue. |
| 4 | A | [#517](https://github.com/iamfatness/CoreVideoPro/issues/517), [#781](https://github.com/iamfatness/CoreVideoPro/issues/781), [#784](https://github.com/iamfatness/CoreVideoPro/issues/784) | Render/camera and capture fixes shipped in #780, #783 and #785. October 6: new live underruns and monitor shedding with isolation disabled; matched synthetic recording A/B corroborates the source-export bottleneck and shows benefit from isolation, without full qualification. Owner requested the updated [spec](reference/render-delivery-spec.md) and [completion plan](reference/render-delivery-completion-plan.md). Remaining: complete/qualify isolation before its default change, measured combined delivery, installation/fleet lifecycle and real capture/receiver acceptance. #781 (October 24): the installer Frame Server refresh is implemented (PR for #781, unit/fake-seam tests green); its installed upgrade acceptance (new serving DLL from a new FrameServer PID, plan Task 7) is owner-run and not yet done. Earlier favorable two-hour bake observations remain recorded, not a waiver of the new failures. |
| 5 | B | [#762](https://github.com/iamfatness/CoreVideoPro/issues/762), [#741](https://github.com/iamfatness/CoreVideoPro/issues/741) | Merged: the shell refuses Engine on, Record or Join from the core profile with a named reason, and the core refuses Record on a failed encoder and Join with no engine (`docs/reference/core-on-air-policy.md`). Remaining: first installed run. |
| 6 | B | [#754](https://github.com/iamfatness/CoreVideoPro/issues/754) | Request-only handshake and recovery fixtures hardened in merged #902: actual handshake request bounds, readiness-driven startup and per-outcome status/health evidence. Focused 12/12 and full 2,395/2,395 MediaCore tests passed; retained hosted failures do not establish the original intermittent cause. Preserve exact one-outcome/new-roster assertions and recurrence evidence. |
| 7 | A | [#538](https://github.com/iamfatness/CoreVideoPro/issues/538) | Previously prioritized September 29; resumes after the operator-focus sequence: one shared hardware Program encode for RTMP/SRT/HLS, compositor-clock video, sample-counted audio, bounded mux queues, decoded sync evidence. #703 (YouTube audio lag) closed as resolved by the owner 2026-10-02; #605, #606, #602 and #612 are done. Remaining is the parent: shared hardware encode evidence and decoded sync across destinations. |
| 8 | B | [#701](https://github.com/iamfatness/CoreVideoPro/issues/701), [#624](https://github.com/iamfatness/CoreVideoPro/issues/624), [#750](https://github.com/iamfatness/CoreVideoPro/issues/750) | Live-show media defects. #705 closed 2026-10-03 (media audio reaches Program on current main; the headless harness proves it). #701 now has a per-source frame-delivery trace in `mediaSources[]` and `scripts/qa/media-delivery-trace.py`; the reproduction with the owner's clip in a live meeting with a recording running is the next step, with #624 in the same session. #750 needs an owner ruling (latest run: audio lags video by 26 ms median). |
| 9 | C | [#657](https://github.com/iamfatness/CoreVideoPro/issues/657) | Qualify the merged control-state slices in an installed live meeting; folded into the acceptance session. If real guest transitions are unavailable, record `MISSING_EVIDENCE`. |
| 10 | A | [#536](https://github.com/iamfatness/CoreVideoPro/issues/536) | Finish honest RTT and codec/packet decode-error health, then validate failure and recovery. Ingest status now reaches the UI ([#760](https://github.com/iamfatness/CoreVideoPro/issues/760)). |

## Deferred by owner

| Issue | Status |
|---|---|
| [#513](https://github.com/iamfatness/CoreVideoPro/issues/513) | Owner reports an overnight run with no recurrence and will validate later. Pooling/teardown fixes and the earlier 151-minute soak remain evidence of reduced exposure, not root-cause closure. Not a blocker for #535. |
| [#618](https://github.com/iamfatness/CoreVideoPro/issues/618) | Owner paused private Zoom SDK CI provisioning pending research. The non-stub Windows adapter compile lane passed in #643; real Zoom CI compile still reports `MISSING_EVIDENCE`. Keep open. **2026-10-25 (CI sweep A):** the Windows production lane exists and is green on main (`native-production-windows`, `COREVIDEO_STUB=OFF` plus the shipped adapter flags, run 40256869553); hardware tests that self-skip print `MISSING_EVIDENCE`. Only the real-Zoom compile remains, blocked on the unset `ZOOM_SDK_URL` secret (the run prints `MISSING_EVIDENCE`). Keep open for that and for companion/worker coverage. |

## Historical schedule — in this order

Owner-selected first outcome within the stability initiative: **UI-crash survival**.
Run its slices sequentially once that development lane is activated; existing Now
work and the previously ranked Next rows below retain their relative order.

| Stability dependency | Issue | Remaining work |
|---|---|---|
| Outcome / acceptance parent | [#959](https://github.com/iamfatness/CoreVideoPro/issues/959) | Keep the committed show running across UI failure; close only after all child gates, not on a plan or a process staying alive. |
| Active in Now by October 19 owner direction | [#960](https://github.com/iamfatness/CoreVideoPro/issues/960) | On-demand EngineHost, bounded reconnectable control and real opt-in WinUI/native consumer; preserve epochs and output sessions across UI termination. |
| Depends on #960 | [#961](https://github.com/iamfatness/CoreVideoPro/issues/961) | Move live synchronization, committed state, control ingress and recovery authority outside WinUI; reuse #657 contracts. |
| Blocks #961 shipping and L3 wiring the trial watermark, whichever comes first | Platform phase 2, Task 8 ruling 2 (#1520) | EngineHost carries the trial output watermark. Today a trial launch skips the opt-in host (logged once) because the host's own supervisor adopts the core's bootstrap line and is never asked for the watermark. Carry it through the host protocol: a launch argument into the host's supervisor options, the core's `compositor.outputWatermark` state in the attach reply, and a licensed shell that attaches to a still-marked retained core sending the clear. Acceptance: a trial through the host marks every output and survives UI death marked; a licensed reattach clears it. See [`output-watermark.md`](reference/output-watermark.md). |
| Depends on #960/#961 | [#962](https://github.com/iamfatness/CoreVideoPro/issues/962) | Move compatibility camera capture into a host-owned helper and prove actual fallback media survives UI death. |
| Depends on #960–#962 | [#963](https://github.com/iamfatness/CoreVideoPro/issues/963) | Matched packaging, safe stop/update/rollback and receiver-verified full-workload crash qualification; cross-gate #930/#517/#904/#908/#857. |

Live issue reconciliation for this plan: #873, #870 and #947 are closed and are
retained groundwork, not new implementation dependencies. Older historical rows
remain historical evidence; GitHub carries authoritative issue status.

October 14 follow-through: [#873](https://github.com/iamfatness/CoreVideoPro/issues/873). The bounded pre-drain staging and off-lock grade annotation follow-through is staged in #901. Complete merge/CI and installed full-load acceptance, then return to the remaining order below.

| Order | Theme | Issues | Remaining work |
|---|---|---|---|
| 0 | External install | [#423](https://github.com/iamfatness/CoreVideoPro/issues/423), [#424](https://github.com/iamfatness/CoreVideoPro/issues/424), then [#433](https://github.com/iamfatness/CoreVideoPro/issues/433), [#434](https://github.com/iamfatness/CoreVideoPro/issues/434), [#435](https://github.com/iamfatness/CoreVideoPro/issues/435), [#436](https://github.com/iamfatness/CoreVideoPro/issues/436), [#437](https://github.com/iamfatness/CoreVideoPro/issues/437), [#441](https://github.com/iamfatness/CoreVideoPro/issues/441) | Certificate and the Zoom redistribution answer have lead time and are the owner's to start now. Current beta is still unsigned. |
| 1 | Cold media Take | [#449](https://github.com/iamfatness/CoreVideoPro/issues/449) | A never-cued clip cut to Program still cold-starts into the warming slate. `scripts/qa/media-take-ab.py --skip-cue` is the falsification control. |
| 2 | Cleanup, opportunistic | [#768](https://github.com/iamfatness/CoreVideoPro/issues/768), [#611](https://github.com/iamfatness/CoreVideoPro/issues/611), [#505](https://github.com/iamfatness/CoreVideoPro/issues/505), [#512](https://github.com/iamfatness/CoreVideoPro/issues/512), [#649](https://github.com/iamfatness/CoreVideoPro/issues/649) | Only when already touching the seam. [#768](https://github.com/iamfatness/CoreVideoPro/issues/768) also carries the two #738 follow-ups: move the Zoom config JSONs out of `src/`, and remove `studio/` once `scripts/app.ps1` no longer builds the core through `build-studio.ps1`. |

Owner rulings outstanding: [#743](https://github.com/iamfatness/CoreVideoPro/issues/743) with [#767](https://github.com/iamfatness/CoreVideoPro/issues/767) (owner direction 2026-10-02: remove the mock licensing and caption panels and the stub services for beta; deployed workers are deleted only on explicit confirmation), [#750](https://github.com/iamfatness/CoreVideoPro/issues/750), [#427](https://github.com/iamfatness/CoreVideoPro/issues/427), [#425](https://github.com/iamfatness/CoreVideoPro/issues/425), [#426](https://github.com/iamfatness/CoreVideoPro/issues/426).

## Unranked — show survival and operator findings

- [#1506](https://github.com/iamfatness/CoreVideoPro/issues/1506) Remote video disable then re-enable crashed the core in `nvEncMFTH264x` on an RTWorkQ thread (rehearsal 2026-12-20; #570's signature). A queued driver item entered a critical section in freed MFT state while two threads could destroy NVIDIA MFTs at once. **Fix: draft PR #1508** (`modules/AsyncMftLifecycle`). One reaper thread retires every hardware MFT: the probe's, the GPU encoder's, and the recording sink writer's final Release. Callers only hand off, so no live frame path waits. Hub encoder starts and stops run on per-lane threads, and the pooled stream start happens outside the pool lock. A restart refused at the session cap waits, with the grace intact, for a retired MFT to release its session. Acceptance: `AsyncMftLifecycle.*` hardware churn, lane and pool latency tests, and a rehearsal re-enable cycle with no crash.
- [#1469](https://github.com/iamfatness/CoreVideoPro/issues/1469) Control API `audioSources[].rmsDbfs` was filled from `ParticipantAudioMix.Lufs` (which holds the core's RMS, misnamed) and `peakDbfs` from `TruePeakDb` (a sample peak). **Fix on branch `feat/remote-control-api` (CVP Remote lane 1):** both now come from the native channel's measured RMS / peak (`MeasuredRmsDbfs` / `MeasuredPeakDbfs`), null when unmeasured; `/ws/meters` sends null for per-strip LUFS and true peak. Acceptance: `/state` and `/ws/meters` values match the core snapshot's `rmsDbfs` / `peakDbfs` for a live guest. Open: the Audio page still labels the same values LUFS / dBTP. `docs/reference/remote-control-api.md`.
- [#1370](https://github.com/iamfatness/CoreVideoPro/issues/1370) Implemented by #1375. Closed after checking the 504, disconnect and fresh-join regression.
- [#1371](https://github.com/iamfatness/CoreVideoPro/issues/1371) Merged via #1375. Confirm admission beyond 60 seconds and cancellation on both platforms.
- [#1368](https://github.com/iamfatness/CoreVideoPro/issues/1368) Mac Studio Tiles parity. Preserve tile bounds, wipe clipping, and Preview grading when composing Studio's monitor cells. Visual acceptance remains open pending a comparison of Scene Builder, the dedicated bus monitors, and Studio at matching scene revisions and display scales.
- [#1383](https://github.com/iamfatness/CoreVideoPro/issues/1383): A 9:16 phone clip on a 16:9 box showed forehead-to-nose only (every route defaulted to Fill). Owner rulings 2026-12-07: media / image layers whose aspect differs from the box default to **Fit + blur** (`fit-blur`: whole clip sharp over a blurred, darkened Fill copy, the P9 glass blur confined to the box); Fill / Fit / Fit + blur / Stretch from the Studio Preview monitor's layer menu (Take carries it); explicit choices kept. Branch `fix/1383-fit-blur` (PR). Windows D3D11 and the CPU preview tested; Metal compiled only in Mac CI; not run in the app. Mac Studio menu entry and Mac default rule are parity rows (`docs/mac-parity-plan.md` §4). `docs/reference/source-fit-modes.md`.

- (not filed): Program snapshot. The Program monitor menu (P6) omits Snapshot because no still-capture path exists in the shell or core; add the capture path, then the menu item. Owner decides whether to file.

- [#1114](https://github.com/iamfatness/CoreVideoPro/issues/1114): Owner-reported Graphics drag feedback. Keep private artwork visible and show completed native revisions while moving or resizing it.

- [#1117](https://github.com/iamfatness/CoreVideoPro/issues/1117): Owner-run controlled YouTube chat acceptance. [Operator check](reference/graphics-youtube-live-check.md).
- [#1119](https://github.com/iamfatness/CoreVideoPro/issues/1119): Moderated X posts. Confirm project access, budget and deletion evidence before live use.
- [#1120](https://github.com/iamfatness/CoreVideoPro/issues/1120): Moderated LinkedIn organization comments. Confirm Community Management access and selected post permissions.
- [#1121](https://github.com/iamfatness/CoreVideoPro/issues/1121): Deterministic social moderation races, replay and source replacement.
- [#1113](https://github.com/iamfatness/CoreVideoPro/issues/1113): YouTube moderation fixtures passed in #1116. Track the controlled provider run separately under #1117.

- [#1125](https://github.com/iamfatness/CoreVideoPro/issues/1125): Windows CI intermittently exhausts telemetry consent file replacement retries under synthetic reader contention.
- [#968](https://github.com/iamfatness/CoreVideoPro/issues/968): intermittent decoded PCM gaps found during #960 full Studio crash qualification; blocks its audio-continuity evidence. Owner-authorized October 21 within active #960; retain failed trials.
- [#1108](https://github.com/iamfatness/CoreVideoPro/issues/1108): Windows monitor presenter tests can miss fixed timing thresholds despite delivering real pixels.
- [#1106](https://github.com/iamfatness/CoreVideoPro/issues/1106): Implemented in #1109. Typed per-row values and exact data revisions for Shot Layouts, with preflight and one guarded Take. [Spec](superpowers/specs/2026-11-04-graphics-phase3-slice4-shot-layouts.md) and [implementation plan](superpowers/plans/2026-11-04-graphics-phase3-slice4-shot-layouts.md).
- [#1110](https://github.com/iamfatness/CoreVideoPro/issues/1110): Graphics Phase 3 Slice 5. Custom API push and pull, reconnect and safe publication. Social adapters and per-item approval continue in #1113. [Spec](superpowers/specs/2026-11-04-graphics-phase3-slice5-push-feeds.md) and [implementation plan](superpowers/plans/2026-11-04-graphics-phase3-slice5-push-feeds.md).

| [#1070](https://github.com/iamfatness/CoreVideoPro/issues/1070) | Catalog scenes (Intro through Closing) had no delete option (owner, 2026-10-31 live-show prep). `codex/scene-delete-1070`: any scene that is not on air and not the last scene is removable, catalog or custom; removals persist (`RemovedCatalogSceneIds`, prefs v15); New scene gains Panel grid + Closing starters and a Restore starter scenes action (`scene.restoreStarters`); Magic Scene presets fall back to the first scene; the outputs drill verifies its scene via `scene.list` before cueing. Not live-verified; `docs/reference/scenes.md`. |
| [#1076](https://github.com/iamfatness/CoreVideoPro/issues/1076) | Graphics tab not usable (owner, 2026-10-31). Owner approved the playout-model mockups the same day ("lets try this"); `codex/graphics-playout-1076` builds the spec's Phase 0 + playlist half of Phase 1 (`docs/titler-service-spec.md`): playlist with Play In / To Preview / Play Out and hotkeys, Guest name multi-entry from Sources, On Air strip as one truth with the buses, Playout vs Design toggle, compact playlist in the Studio console, control-API `graphics.*` actions, Shot Layouts first cut. Owner review with test sources next; `docs/reference/graphics-playout.md`. |
| Graphics Designer (titler spec Phase 2, 2026-11-01) | Spec: [2026-11-01-graphics-designer-phase2-design.md](superpowers/specs/2026-11-01-graphics-designer-phase2-design.md); one PR per slice, in order. **Slice 1 Designs** (`codex/graphics-designer-slice1`): designs in the show document (schema 3), four blank seeds, start from a look, save as a new version, duplicate, delete (refused while the playlist uses it), install on demand + reinstall on core restart, native `graphics-template-remove`, Variables panel, Save to playlist; not live-verified. **Slice 2 Designer** (`codex/graphics-designer-slice2`): the Designer (layers panel with hide/lock/rename/drag/group/ungroup/add, canvas with safe-area and centre snapping (Ctrl places freely) and Typical / Longest name / Empty title samples, per-layer inspector, Undo / Save / Save to playlist) replaces the old workspace's layer pane; the builder gets Open in Designer and Cues & automation (the old workspace minus layers and design actions); a design's playlist row opens in the Designer; #1087 N1-N5 and (c) fixed, (b) moves to Slice 4; not live-verified (drag/drop, rename, snapping and the preview lease never run against a core). **Slice 3 Motion** (`codex/graphics-designer-slice3`): per-layer In/Out, presets, motion strip, private Play preview, and versioned motion from Operate. Covered by automated checks; installed show workflow not live-verified. **Slice 4 Content** (`codex/graphics-designer-slice4`): ellipse, line, strokes, text outline and shadow, content widths, PNG/JPEG/SVG import and revision-pinned assets. Encoded asset eviction preserves leases (#1087b). Installed Program workflow awaits live verification. **Slice 5 Sources columns** (`codex/graphics-designer-slice5`): show-scoped slot values, row mappings and names-list CSV extra variables. Installed Program workflow awaits live verification. `docs/reference/graphics-playout.md` (Designs). |
| Graphics Phase 3 Slice 1 · [#1096](https://github.com/iamfatness/CoreVideoPro/issues/1096) | Implemented in #1097. Local CSV/JSON tables, leaderboard and publication tests passed. [Spec](superpowers/specs/2026-11-03-graphics-phase3-data-production.md) and [implementation plan](superpowers/plans/2026-11-03-graphics-phase3-data-production.md). Installed acceptance remains open. |
| Graphics Phase 3 Slice 2 · [#1098](https://github.com/iamfatness/CoreVideoPro/issues/1098) | #1102 passed the native 1080p fixture. Verify fill and key on a live NDI receiver. [Spec](superpowers/specs/2026-11-03-graphics-phase3-slice2-crawl.md) and [implementation plan](superpowers/plans/2026-11-03-graphics-phase3-slice2-crawl.md). |
| Graphics Phase 3 Slice 3 · [#1103](https://github.com/iamfatness/CoreVideoPro/issues/1103) | Remote HTTPS feeds for graphics, freshness and last-good Program behavior. [Spec](superpowers/specs/2026-11-04-graphics-phase3-slice3-remote-feeds.md) and [implementation plan](superpowers/plans/2026-11-04-graphics-phase3-slice3-remote-feeds.md). |
| [#1071](https://github.com/iamfatness/CoreVideoPro/issues/1071) | Tiles admits local sources (owner, 2026-10-31: "add local sources to Tiles"). PR #1081 (`codex/tiles-local-sources-1071`): eligible = video-on Zoom + every IN-SHOW slot bound to a local capture source (`TilesLocalSourcePolicy`); routed mode unchanged; manual slots/never-show take canonical local ids without roster resolution and go stale when the source leaves the show; Members picker lists them under Camera/Screen/...; core admits a local member on `hasFrame` alone (`tilesMemberAgesOut`: only Zoom ages out on a frozen frameId), to be folded into #1074's hold logic. **Media members deferred**: the core opens media only for scene routes (needs the asset path on the tiles wire). `docs/reference/tiles-composed-source.md`. Not verified live. |
| NDI output independent of streaming (2026-11-01) | `codex/ndi-independent-output`: NDI has its own persisted on/off, footer tile and `transport.ndi.*` actions, and runs without Stream/Record; stream edits never restart it (native pin `AsyncOutputSender.RemovingTheStreamDestinationNeverInterruptsNdi`). Spec: [2026-11-01-ndi-independent-output-design.md](superpowers/specs/2026-11-01-ndi-independent-output-design.md). Open question: a separate NDI format (today it uses the stream output profile). Not yet verified on a live NDI receiver. |
| [#1072](https://github.com/iamfatness/CoreVideoPro/issues/1072) | Lower third on Preview did not follow the Take: two pipelines (legacy Program-only `key:lower-third` overlay vs native graphics instances per bus; the Take copied routes/overlays/captions, never graphics). Fixed on the #1076 branch at the bus: `GraphicsInstances::promoteCuedForTake()` from `beginTakeTransition` (cued, ready, `rideTake` instances show from cue and leave Preview), show-from-cue clears the cue, `uncue` for Remove; Studio LT button routes into the playlist Guest row. Live acceptance owed in the owner review. |
| [#1074](https://github.com/iamfatness/CoreVideoPro/issues/1074) | Tiles dropped participants during 1-2 s network stalls that also back-pressured the stream (owner, live show 2026-10-31). Not core render, not subscription churn: Zoom video and the RTMP pipe stopped together, pointing at the uplink. Draft PR #1082 on `codex/tiles-hold-1074`: a stale `zoom:` member is HELD (slot kept, `held` + `showing: picture|black` in `tiles.members[]`, counted in `heldCount`/`blackCount`) until `kTilesHoldWindowMs` = 4 s instead of dropped at `kTilesStaleFrameMs` = 1.5 s; dropped on video-off/departure at once; local members never age (same predicate as #1071/#1081); footer FEEDS line `Stream ... behind and N Zoom feeds stalled` from snapshot fields only; streaming page recommends a lower bitrate / wired uplink. **Owner decisions open:** the 4 s window itself (#427 still owns the tile-staleness ruling). Already true, not a question: a `zoom:` source with the `black` dropout policy goes black on air at 1.5 s inside the hold (the slot stays held until 4 s and the snapshot says `showing: black`); if the owner wants a held slot to keep its picture regardless of policy, that is a compositor change. Not watched on a real stall. |
| [#908](https://github.com/iamfatness/CoreVideoPro/issues/908) | Owner-ranked October 14: follows the #517 camera-reader repair in the active delivery lane. Retained Program frames report unavailable/preparation-stopped source pixels during real SDK epoch transitions; preserve pixels through replacement readiness without retaining removed/reassigned guests. |

| [#906](https://github.com/iamfatness/CoreVideoPro/issues/906) | Attribute the Windows GradePreviewCoordinator disposal-test timeout; preserve the failed gate and verify the initiating condition. Owner rank pending. Sweep B (draft PR, branch codex/ci-flakes-b): no repro in 88/88 local runs (single and 4-way parallel); test wait widened 3 s to 30 s for the thread-pool timer (no assertion relaxed). Initiating condition on the CI runner remains unproven; the owner closes. |
| [#907](https://github.com/iamfatness/CoreVideoPro/issues/907) | Identify the native stub TSan gate hang with bounded per-test progress; timeout is not a reported race. Owner rank pending. Sweep B: the missing per-test marker is already on main (RUN markers, 900 s CTest timeout, 28bdf471); no hang since in recent main CI. The three latch waits in the JsonRpcServer response-assembly tests are now bounded so a never-reached latch fails by name. Exact original hang still unproven. |

These can preempt Next on a show night. They do not jump the ranked Now item until the owner says so.

| Issue | Remaining work |
|---|---|
| [#1042](https://github.com/iamfatness/CoreVideoPro/issues/1042) | Found in #935 Task 1 (2026-10-24): an 8-ISO 1080p60 take armed while the 1080p60 capacity prewarm was still `pending`, so placement used the unprobed 8-session fallback (7 hardware + 1 software spill) on an RTX 4090 that probes `sessions<=9`; the late probe result was discarded as overlapping live encoding. Not fixed by #935 (probe semantics out of scope). **Superseded by #1656 / PR #1680 (2026-12-27):** Record no longer waits for the probe. It preempts an in-flight probe (placement uses the cached or fallback count, `armWaitOutcome` = `preempted`/`cached`/`not-started`) and the probe re-runs after 5 s with no take running. The `codex/rc-1039` wait (`awaitProbe`, `armWaitMs`) was never merged and is removed. |
| [#1039](https://github.com/iamfatness/CoreVideoPro/issues/1039) | Found writing the #856 spec: the crash-offer scanner and the support bundle only looked in `%LOCALAPPDATA%\CrashDumps`, but the installer (#433/#1033) points WER LocalDumps at `%LOCALAPPDATA%\CoreVideoPro\crashes`, so installed-machine dumps were never offered or listed. **Implemented on `codex/rc-1039` (draft PR, unmerged):** `CrashDumpScanner.ResolveDumpDirectories` reads `DumpFolder` from the 64-bit HKLM view (per exe, then the global key), expands it, falls back to the installer default, keeps the per-user folder, de-duplicates; the support bundle `dumps.txt` lists every folder. Unit-tested against temp folders only; **owner step:** one real dump on an installed machine must produce the crash offer (needs the #433 installed acceptance). |
| [#915](https://github.com/iamfatness/CoreVideoPro/issues/915) | Node package fixture uses filenames rejected by the production validator. Repair the fixture contract without weakening validation; the actual October 15 beta archive passed. |
| [#920](https://github.com/iamfatness/CoreVideoPro/issues/920) | Repeated active Zoom Join can retain stale subscription bookkeeping and held video; explicit Leave/Join/Engine On restored eight inputs in API reproduction. Needs owner rank and causal ordering regression. |
| [#919](https://github.com/iamfatness/CoreVideoPro/issues/919) | Deferred participant-list clear/rebind can access XAML after its window closes; caught during isolated #916 teardown, unrelated to proven live-video cause. Needs owner rank. |
| [#903](https://github.com/iamfatness/CoreVideoPro/issues/903) | Preserve truthful monitor underrun totals across mute/disable/reenable and distinguish intentional suppression from starvation. Packaged and installed control trials retained; physical continuity remains unverified. Owner rank pending. |
| [#947](https://github.com/iamfatness/CoreVideoPro/issues/947) | October 18 release-validation follow-up under #930: strict absolute-boundary phase test missed the next monitor result; two deadline-bearing monitor workers lack scoped video scheduling. Preserve failure and thresholds; validate role-specific correction with grade previews left background. Related historical timing intake #898 remains distinct. |
| [#898](https://github.com/iamfatness/CoreVideoPro/issues/898) | **Fixed (PR, 2026-12-26).** The fixed-phase GPU fixture judged OS/GPU scheduling of a shared box as a per-tick hard bound. It now waits on the monitor's completion signal, keeps per-tick picture identity at zero tolerance (a repeat passes only as a product-labelled hold), and judges timing as the Studio-cell tolerance (omissions <= 1 %, hold <= 100 ms). See [trustworthy gates](reference/trustworthy-gates.md). |
| [#876](https://github.com/iamfatness/CoreVideoPro/issues/876) | The #870 development meeting interval had zero measured Program-buffer losses, but the Program clock continued emitting source-stage misses during owner teardown after production stopped. Audit the explicit output terminal/drain boundary; retain on-air failures and separate cleanup evidence. Unranked intake. |
| [#877](https://github.com/iamfatness/CoreVideoPro/issues/877) | Native QA's Python JSON-line driver selected Windows cp1252 and failed on valid UTF-8 output. Make protocol decoding explicitly UTF-8 and preserve bounded reads/cleanup. Harness defect; not evidence of an SDK crash. Unranked intake. Sweep B: fixed. Core pins encoding=utf-8 (errors=replace); a UTF-8 response with bytes undefined in cp1252 now reaches its request (test fails before the fix on cp1252). |
| [#878](https://github.com/iamfatness/CoreVideoPro/issues/878) | WGC window discovery returned Windows ANSI title bytes inside UTF-8 status JSON. Unicode title conversion and an actual-window regression test are included in #875 under the approved #870 response contract work; installed verification pending. Separate from #877 and not an SDK crash. Sweep B: already fixed on main by #875 (GetWindowTextW + UTF-8); WgcScreenCapture.WindowTitlesAreUtf8RegardlessOfWindowsAnsiCodePage passes here. Installed status-polling verification still pending. |
| [#864](https://github.com/iamfatness/CoreVideoPro/issues/864) | Owner requested root cause and repair plan for the low-rate multiview Program cell. A/B/A diagnostics confirm keyed-mutex timeout starvation. Implement the [completed-snapshot handoff specification](reference/program-monitor-handoff-spec.md) and validate Program-cell pixels independently; exact first bad release remains unqualified. |
| [#865](https://github.com/iamfatness/CoreVideoPro/issues/865) | Owner requested installer upgrade retirement and cleanup of accumulated betas. Commit the new installation before retiring verified older payloads/Apps & Features entries; preserve running versions, user files and new webcam ownership. |
| [#856](https://github.com/iamfatness/CoreVideoPro/issues/856) | Installed October 10 beta lost the local Zoom helper at 09:06:24 EDT while shell/core stayed alive. No matching new WER event/dump; exit/IPC cause remains unproven. Capture child exit status and identify the causal path; no network-only or #790 attribution established. Unranked intake. |
| [#857](https://github.com/iamfatness/CoreVideoPro/issues/857) | Recovery retry and fresh user-hive reads merged in #894 and are installed in beta-2026-10-14-e1d355a. Installed ownership/startup checks passed; controlled same-process recovery delivered 300 OS-receiver samples. Original false ownership trigger remains unproven. Independent installed continuity failure remains under #517; keep attribution open. |
| [#834](https://github.com/iamfatness/CoreVideoPro/issues/834) | Windows CI app-exit trace reader can hit a sharing violation while the child appends to trace.txt. Initial main CI failed; unchanged-head retry passed. Make the bounded trace wait tolerate concurrent writes while preserving cleanup assertions. Unranked; not a confirmed production regression. **2026-10-25 (CI sweep A):** fixed in the sweep-A PR: trace reads share read/write/delete and retry conflicts within the existing bounded deadline; two new tests fail with the original IOException on the old reader. |
| [#825](https://github.com/iamfatness/CoreVideoPro/issues/825) | Disabled-preparation/inline qualification lost six packets in three pairs: a late Preparing head became expired Ready and remained at the following deadline. Suspected wait-predicate amplification needs deterministic real-GPU reproduction; does not establish why the first preparation was late. Unranked; current #802/#823 work continues. |
| [#823](https://github.com/iamfatness/CoreVideoPro/issues/823) | Remaining owner-approved #517 delivery diagnostics: bounded per-frame trace, native/C#/Swift observations, source/output identity and latency attribution. Continues the parent qualification scope after #802; no independent rank or default change. |
| [#832](https://github.com/iamfatness/CoreVideoPro/issues/832) | Optional Zoom thumbnail event packaging holds the Program frame-fetch mutex for 12–13 ms. Measured overlap and source evidence support moving complete event packaging off-lock with stale-generation validation. Unranked; separate from recording backpressure. |
| [#798](https://github.com/iamfatness/CoreVideoPro/issues/798) | Hosted fake-core initial zoom-snapshot request timed out before polling assertions in #792 CI. Exact PR full suite and targeted hosted rerun passed; failed job retained. Attribution unknown, distinct from #754; needs owner rank. **2026-10-25 (CI sweep A):** no repro. The poll class passed 30 of 30 reruns (6 cases each) beside CPU load and the full 2,672-test MediaCore suite passes; no production timeout changed. Left open as unattributed (hosted-load, one occurrence); next failure should capture the fake peer trace. |
| [#802](https://github.com/iamfatness/CoreVideoPro/issues/802) | Approved #517 CPU fallback boundary after merged #797/#801. Merged #805/#806/#808 implement format coexistence, SHM BGRA, decoded I420, strict ready-only admission and sampled source-health evidence. Native UVC arrival/query progress merged in #810; media/still preparation in #812; WGC CPU fallback in #813; same-adapter consumer recovery in #815; browser in #816; NDI/SRT/RTMP decoder arrivals in #818. Capacity reasons and drained-owner recovery merged in #819: 1,503 native tests and 17 final-head CI checks pass, including real 512 MiB refusal/recovery and retained-read tests. Network stalled-held refresh merged in #820; bounded cleanup of expired pending tokens merged in #821. Real local SRT/RTMP before/after recovery tests, 1,506 native tests and 17 final-head CI checks pass. Physical device/adapter recovery, actual latency and installed/receiver/display/A/V qualification remain; WGC sampled age is unqualified. Preserve source playout/guest trim, CPU/ISO and identity. No independent rank change. |
| [#804](https://github.com/iamfatness/CoreVideoPro/issues/804) | #517 measured follow-on: GPU-ready Program packets expired during scheduled shell/multiview export calls (16.6–19.4 ms); retained losses fail release qualification. Owner-promoted repair merged in [#809](https://github.com/iamfatness/CoreVideoPro/pull/809); six matched trials and full native/CI pass. Receiver/display, installed/fleet and lifecycle qualification remain. Remaining #802 work resumes. |
| [#811](https://github.com/iamfatness/CoreVideoPro/issues/811) | Physical native MF HD60 S+ reconnect negotiated 1080p60, then failed before new frames with 0x8007001F during #802 qualification. The same failure reproduces with preparation off in both the candidate and installed October 5 beta. Initial capture passed; failures are retained. Attribution remains open. Unranked; does not independently preempt #802. |
| [#807](https://github.com/iamfatness/CoreVideoPro/issues/807) | macOS Metal full native CI suite segfaulted on #806 after focused checks passed. Attribution unconfirmed; retain the failed trial, identify the test/stack and verify exact-head CI. Unranked; does not replace approved #802 work. |
| [#782](https://github.com/iamfatness/CoreVideoPro/issues/782) | Windows supervisor disposal queried an already-disposed Process in the crash lock-order CI test. Captured stack and run; attribution and focused fix need owner rank. **2026-10-25 (CI sweep A):** the exception that failed the run is fixed in the sweep-A PR: `DisposeChild` called `Process.HasExited` on a Process that never associated (a failed `Process.Start` leaves it in `_process`; a disposed one behaves the same), which threw out of `Stop`/`DisposeAsync`. That exception was the mask, not the cause: it hid an earlier failure of the lock-order test, presumed to be its 10 s `concurrentSync` wait timing out under thread-pool starvation on the hosted runner (unproven). The test's two workers now run on dedicated threads; three regression tests cover the disposal path. 2026-11-06: closed after inspecting all five actual crash-lock/disposal results in the Windows TRX from run 42262314135; every case passed. The presumed masked-timeout cause remains unproven. |
| [#784](https://github.com/iamfatness/CoreVideoPro/issues/784) | Screen/window capture flashes after asynchronous WGC lifecycle change: the shell rejects connecting and auto-retries, repeatedly restarting sessions. Fixed in merged #785 and beta `beta-2026-10-04-92e6b1e`: accepted pending requests are preserved and repeated connect is idempotent. Owner visual check was positive; installed capture alongside streaming acceptance remains. |
| [#735](https://github.com/iamfatness/CoreVideoPro/issues/735) | Fixed: the CPU-fallback stream path delivered nothing from 2026-09-30 because shared-AAC routing withheld PCM from a sender that was not on the GPU path. Remaining: RTMP was not tested separately from SRT; owner acceptance on a machine without a hardware encoder. |
| [#701](https://github.com/iamfatness/CoreVideoPro/issues/701) | Media playout video can stutter or freeze during a live show; identify decoder versus presentation. Had no row until the 2026-10-02 review. |
| [#732](https://github.com/iamfatness/CoreVideoPro/issues/732) | Recording resumes in a new folder and the stream reconnects after the media core restarts (owner rulings 2026-10-01 and 2026-10-02; PR #746). Remaining: owner acceptance on an installed beta; the stream reconnect was proven against a local SRT sink only, not RTMP or a real platform. |
| [#728](https://github.com/iamfatness/CoreVideoPro/issues/728) | Frame-sized allocations drop a frame instead of terminating the core, proven under a real per-process commit cap at 600 and 300 MB. At 400 to 500 MB the core still dies in Windows thread start-up, which nothing in the core can catch. The core now publishes `systemMemory` and logs when the machine runs low. Remaining: show that warning to the operator; what exhausted memory on 2026-10-01 is unknown. Owner has not assigned a rank. |
| [#724](https://github.com/iamfatness/CoreVideoPro/issues/724) | Program lost two slots whenever a source, stream or recording was first exported: the render thread created a D3D device (13 to 21 ms). Every export (participant, encoder, multiview, preview) is now created off that thread, and the recorded harness fails on any missed Program slot. Remaining: owner acceptance on an installed beta with a real media Take; the 4-6 slot stall first reported did not reproduce on any build (0 of 42 sessions). |
| [#750](https://github.com/iamfatness/CoreVideoPro/issues/750) | Recorded A/V harness: media audio lands 13 to 18 ms after video, straddling its one-frame limit, so its A/V verdict fails about one run in four. Two sessions in 14 read 34.5 ms. Needs a ruling on whether the steady offset is expected. Owner has not assigned a rank. |
| [#725](https://github.com/iamfatness/CoreVideoPro/issues/725) | Root cause fixed in #727: the shell rejected a respawned core's roster. Owner acceptance on an installed beta remains. |
| [#668](https://github.com/iamfatness/CoreVideoPro/issues/668) | Slices A–D merged (#670–#673): unique guest bindings, host exclusion, talk ledger and Set & Forget holds. Installed host-plus-three-guests, interview, solo and share-priority acceptance remains. |
| [#674](https://github.com/iamfatness/CoreVideoPro/issues/674) | Slices A–F merged (#675–#680), including direct negotiated-format facts and existing Multiview texture crop. Installed no-click video-off, ISO arm, Engine-off transitions and ten-row GPU load remain acceptance; reopened after an early close. |
| [#473](https://github.com/iamfatness/CoreVideoPro/issues/473) | Installed beta ProRes media decoder shows a placeholder while the same code works in a dev launch; reproduce and fix the installed path. |
| [#652](https://github.com/iamfatness/CoreVideoPro/issues/652) | Matched A/B found GoXLR live skew near −240 ms on both accepted beta and prior main, while recorded Program stayed near −20 ms. #655 reduced live skew to −46.2 ms with zero underruns/lost samples over 24 s; real-human and long-show drift acceptance remain. |
| [#649](https://github.com/iamfatness/CoreVideoPro/issues/649) | RTMP demuxer test compares `const char*` literal addresses; use content comparison so Debug native gate is deterministic. **2026-10-25 (CI sweep A):** fixed in the sweep-A PR: all four assertions compare `std::string_view` content; mutating the `av1` demuxer name turns the test red. |
| [#615](https://github.com/iamfatness/CoreVideoPro/issues/615) | RTMP packet amplification is measured and coalesced. Encoder frames that never reached the shed counter are retained (main `61e83ed1`). The original PC-wide outage and full-show continuity still need fleet acceptance. |
| [#627](https://github.com/iamfatness/CoreVideoPro/issues/627) | Guest sync controls shipped in the Windows Audio page with #698. Select a live guest with per-guest ISO audio and verify independent offsets after reconnect. |
| [#608](https://github.com/iamfatness/CoreVideoPro/issues/608) | Root cause isolated: Zoom source mute was copied into durable core mixer mute; #656 fixed that copy. Installed recurrence and natural guest mute/unmute convergence remain unverified; track with #657. |
| [#624](https://github.com/iamfatness/CoreVideoPro/issues/624) | Recover a subscribed Zoom video feed that stops advancing in Tiles. |
| [#599](https://github.com/iamfatness/CoreVideoPro/issues/599) | After the #597 stream stall, Zoom Meeting panel stayed hidden on display 2. Targeted restore worked; need a reliable operator path. Causality with #597 unproven. |
| [#610](https://github.com/iamfatness/CoreVideoPro/issues/610) | Operator-facing degraded-stream readout. Consume the generated observation model; do not hand-write a fourth snapshot. |
| [#590](https://github.com/iamfatness/CoreVideoPro/issues/590) | Simplify and prune Sources for live operation. Coordinate with #505 and #588. |
| [#681](https://github.com/iamfatness/CoreVideoPro/issues/681) | Global Zoom camera resolution request and selectable local maximum frame rate (15/24/25/30/60 fps); preserve actual input Format and verify both choices, churn, and persistence in a real meeting. |
| [#682](https://github.com/iamfatness/CoreVideoPro/issues/682) | Local Windows `test:gate` App integration worker intermittently stalls; PR #683 CI integration passed, so reproduce and bound before calling this a CI blocker. **2026-10-25 (CI sweep A):** obsolete. `vitest.integration.config.ts` and `src/App.test.tsx` were deleted with the React prototype (#745); `npm run test:unit` now finishes in under a second and no integration step remains. |
| [#591](https://github.com/iamfatness/CoreVideoPro/issues/591) | Rework starter Scenes and scene creation; owner sees the same source repeated in defaults. |
| [#592](https://github.com/iamfatness/CoreVideoPro/issues/592) | Lower-third second line refreshes as “Guest” / brief lowercase “g”. |
| [#593](https://github.com/iamfatness/CoreVideoPro/issues/593) | Persist per-source lower-third name and editable secondary line. |
| [#594](https://github.com/iamfatness/CoreVideoPro/issues/594) | Move Health into Settings; replace Diagnose label. |
| [#595](https://github.com/iamfatness/CoreVideoPro/issues/595) | OHG was retired in #1434. The owner retired the opt-in workflow. The request is closed as superseded. |
| [#565](https://github.com/iamfatness/CoreVideoPro/issues/565) | AV1 streaming explicitly refused until a playable packaged receiver-side stream exists. |
| [#588](https://github.com/iamfatness/CoreVideoPro/issues/588) | Local display/window capture as a first-class Program source. |
| [#582](https://github.com/iamfatness/CoreVideoPro/issues/582) | Speaker-change brightness flashes. Content-aware range correction in live validation; CI and shipping remain. |
| [#587](https://github.com/iamfatness/CoreVideoPro/issues/587) | First Join after editing the meeting URL used the stale placeholder number. |
| [#568](https://github.com/iamfatness/CoreVideoPro/issues/568) | Installed operator sequence: AV1 refusal → explicit HEVC retry without app restart. |
| [#581](https://github.com/iamfatness/CoreVideoPro/issues/581) | Zoom window appears slower than Program; owner validation pending. |
| [#569](https://github.com/iamfatness/CoreVideoPro/issues/569) | H.265 streaming needs repeatable installed receiver acceptance. |
| [#575](https://github.com/iamfatness/CoreVideoPro/issues/575) | Scheduled staging smoke blocked on missing Actions secrets. Not #618. **2026-10-25 (CI sweep A):** owner action, not code. Repo Actions secrets hold only CLAUDE_CODE_OAUTH_TOKEN and CLOUDFLARE_API_TOKEN; `smoke-staging.yml` fails at its first step ("Missing required staging secret COREVIDEO_TELEMETRY_API_KEY", run 40214122167 and every daily run since 2026-10-20). Also note the telemetry/ops hostnames do not resolve yet (owner checklist steps 1 and 5), so adding the key alone may not turn it green. **2026-12-18: FIXED.** Secret added; staging workers `corevideo-telemetry-ingest-staging` + `corevideo-ops-monitor-staging` deployed with their own KV/R2 (ids committed in each `wrangler.jsonc` `env.staging`); smoke run 50211773488 passed. Production telemetry (`telemetry.corevideo.io`, prod KV id) is still the open owner step. |

## Unranked — half-wired features (2026-10-02 audit)

Found by reading code on main; none reproduced in the running app unless its issue says so. Order is a suggestion (most likely to hit a normal show first); the owner ranks.

| Issue | Remaining work |
|---|---|
| [#758](https://github.com/iamfatness/CoreVideoPro/issues/758) | A disconnected bridged capture device stays on Program as a frozen frame: the shell never sends `unregister-capture-shm` and the adapter re-emits its last frame. Blackmagic-named UVC devices are forced onto this path. |
| [#759](https://github.com/iamfatness/CoreVideoPro/issues/759) | Output status reads "Live" while the sender is still `starting`. Stream-only sessions on a current core run the shell's "legacy core" branches because the core omits `recording.lifecycle`. |
| [#762](https://github.com/iamfatness/CoreVideoPro/issues/762) | The shell accepts any core. A stub encoder (Record shows live, no file written) or no-op compositor in a real build is silent; `NativeMediaCoreProfileValidator` has no caller. Pair with #741. |
| [#763](https://github.com/iamfatness/CoreVideoPro/issues/763) | PR #1023: `ndiGroup` reaches `p_groups`, sender recreated on change. Not verified on a receiver with a group filter. |
| [#761](https://github.com/iamfatness/CoreVideoPro/issues/761) | PR #1021: `autoProduction.slotBindings` bound and mapped; unit-tested to the coordinator, not live-run. |
| [#764](https://github.com/iamfatness/CoreVideoPro/issues/764) | PRs #1021/#1023: echo-only brand-kit fields, route `audioRole`, strip `inputLevel`, `ptz` removed from both ends. LUT presets were a stale claim; the GPU grade shaders apply them and they stay. |
| [#765](https://github.com/iamfatness/CoreVideoPro/issues/765) | LIVE clock fixed in #792; PRs #1023/#1021: network quality from the SDK (absent until reported), roster `audioLevel` and caption latency/confidence removed, fallback meters from DSP. |
| [#766](https://github.com/iamfatness/CoreVideoPro/issues/766) | PRs #1021/#1023: first-frame evidence from frame events/spine counters only; empty bundle sections dropped; roster epoch/revision bound; media-mix warning only when true. |
| [#767](https://github.com/iamfatness/CoreVideoPro/issues/767) | PR #1021: License & Plan panel, caption style controls and the no-op OHG title removed; caption cues stay. |
| [#768](https://github.com/iamfatness/CoreVideoPro/issues/768) | Dead code: test-only fail/recover/simulate commands in the production protocol, breakout detection wired only to its simulator, an unused 935-line Zoom SDK adapter, unreferenced C# types. **2026-10-25 (CI sweep A):** deferred, not attempted. Gating the test-only commands behind a fault-injection flag and deleting the Zoom adapter touch the protocol, WinUI and the core link line; too large for a hygiene sweep and needs an owner call on breakout detection (feed from SDK or remove). |

## Unranked — mock code in the shipping path and repo cleanup (2026-10-01 audit)

- [#1127](https://github.com/iamfatness/CoreVideoPro/issues/1127): The bundled native runner executes fixtures when asked to list test names.

Found by the 2026-10-01 cleanup audit. Order within this table is a suggestion; the owner ranks.

| Issue | Remaining work |
|---|---|
| [#743](https://github.com/iamfatness/CoreVideoPro/issues/743) | PR #1020 removes both stub services and their smoke/deploy references. Owner still has to delete the deployed `corevideo-licensing-api` and `corevideo-caption-broker` workers, the `LICENSE_KV` namespace and the two Actions secrets. |

## Unranked — open issue inventory restored in this audit

These linked issues already existed with the `backlog` label but had no row in
the sole work list. Their order in this table is not a priority assignment.

| Issue | Remaining work |
|---|---|
| [#607](https://github.com/iamfatness/CoreVideoPro/issues/607) | Encoder/sender correctness: the bitstream queue caps are memory bounds used as a latency bound; give it a measured latency bound. |
| [#611](https://github.com/iamfatness/CoreVideoPro/issues/611) | Move test-only virtual methods out of `IOutputSender` when touching that seam. **2026-10-25 (CI sweep A):** done in the sweep-A PR: five seams moved to `IBitstreamQueueTestAccess` (`BitstreamQueueTestAccess.h`), reached through `createRtmpOutputSenderForTest()`; `IOutputSender` carries none. |
| [#524](https://github.com/iamfatness/CoreVideoPro/issues/524), [#525](https://github.com/iamfatness/CoreVideoPro/issues/525) | GPU encode writer isolation and later recording/ISO/macOS adapter slices; separate from current edge I/O. |
| [#505](https://github.com/iamfatness/CoreVideoPro/issues/505), [#512](https://github.com/iamfatness/CoreVideoPro/issues/512) | Vestigial Sources border controls and residual Tiles-wall polish. |
| [#457](https://github.com/iamfatness/CoreVideoPro/issues/457), [#444](https://github.com/iamfatness/CoreVideoPro/issues/444), [#446](https://github.com/iamfatness/CoreVideoPro/issues/446) | #457 **closed 2026-10-23** (owner ruling D12): the post-Exit dispatcher drain fixed by #462; 7 long in-meeting closes, 0 recurrences, dump not retained. Standing gate `scripts/qa/graceful-close-check.ps1` added; its live 30-minute in-meeting run is not done yet (owner). #444 churn/resize soak and #446 live Take soak evidence remain. |
| [#443](https://github.com/iamfatness/CoreVideoPro/issues/443), [#445](https://github.com/iamfatness/CoreVideoPro/issues/445) | #443: first live shakeouts 2026-10-25 (local sources, 90 s) found four harness defects, fixed in the drill-fix PR: `transport.engine.set` refused outside a meeting, refused-action reason dropped, one-ISO list unrolled to a string (judge printed one row per character), no early refusal for an unplugged webcam; the run itself was blocked by the HD60 S+ being a phantom PnP devnode (`CM_PROB_PHANTOM`, status Unknown: not enumerated at all, so no harness change can ingest from it; re-seat or replug). `scripts/qa/outputs-drill.ps1` merged in PR #1024 (unit-tested only; the live run and the preferences restore against a running app are unverified). 2026-10-26: the owner's camera rig is off the bench, so the drill gained `-NoWebcam` (`Webcam source  NOT EXERCISED` in the summary, no local ISO) so the stamps-on run can go ahead without it; 2026-10-30 owner ruling: its Program source is a staged 1080p60 motion clip from the media bin (`-MediaClip`, `scripts/qa/outputs-drill-clip.ps1`), never a screen capture, after the first complete 30-min run (outputs 108034/108034 x3 PASS) failed only its progress rule on a dark, static display. #445: written audit `docs/qa/engine-off-teardown-audit-2026-10-30.md` (2026-10-30, code at 157add46): rules 2, 3, 5 hold; rule 1 partial (kill paths skip the ordered engine exit; graceful app exit attempts it with a 1 s cap); rule 4 partial (leave-meeting/respawn no longer stop the core; one UI-thread `Stop()` from the bridge health change); the stdin-EOF teardown finalizes encoder sinks after the engine inside the 2 s grace; reference doc corrected. 2026-10-30 21:10 EDT: first stamps-on verdict on a shipped beta, **PASS** (beta-2026-10-26-f969935, media-clip source, 30 min, 108,036 frames per output, zero defects; `docs/qa/rc-beta-acceptance-2026-10-26.md`). Remote-feed/ISO/webcam rows still to run. |
| [#447](https://github.com/iamfatness/CoreVideoPro/issues/447) | Persistent-source migration reconciliation. |
| [#450](https://github.com/iamfatness/CoreVideoPro/issues/450), [#451](https://github.com/iamfatness/CoreVideoPro/issues/451) | OHG retired via #1434. The live scene-canvas editor is independent. |
| [#439](https://github.com/iamfatness/CoreVideoPro/issues/439), [#442](https://github.com/iamfatness/CoreVideoPro/issues/442) | #439: GPU-tier defaults implemented (PR for `codex/rc-439`, owner ruling 2026-10-23): `GpuTierPolicy` maps the `GpuTierProbe` band to canvas default/ceiling (under 8 GB: 1080p; 8-16 GB: 1080p default, 4K selectable; 16 GB+: 4K default) and tile ceiling 9/16/25, capped at the product's Show Input slots: 10 until #1041 raised them to 16 (owner ruling 2026-11-13, `docs/reference/show-input-capacity.md`), so the 16 ceiling is now reachable and 25 is still capped at 16. Defaults apply only to never-saved profiles; saved values are kept and logged as `gpu-tier-defaults tier=... override=...` in launch.log; Settings has an "Allow settings above this GPU's recommended limits" switch; unknown VRAM = under-8 GB plus a visible notice. Settings shows the measured tier, ceilings and the 10-slot cap; 1440p counts as above the 1080p ceiling. Unit-tested only (the view-model wiring is not covered by a headless test); not run on real 4/8/16 GB hardware, and the telemetry payload itself is unchanged (it already carries the tier band; the override flag is log-only). #442 reference-hardware sweeps remain open. |
| [#433](https://github.com/iamfatness/CoreVideoPro/issues/433) | **PR #1033 open; installed acceptance pending** (2026-10-23): installer registers the camera, writes HKLM WER LocalDumps (full, 5, `%LOCALAPPDATA%\CoreVideoPro\crashes`; owner-approved, non-fatal if refused) and creates the recording folder. Acceptance = one real elevated install showing the keys, the folder, and a dump landing; see [installer](reference/installer.md). |
| [#434](https://github.com/iamfatness/CoreVideoPro/issues/434), [#435](https://github.com/iamfatness/CoreVideoPro/issues/435), [#436](https://github.com/iamfatness/CoreVideoPro/issues/436), [#437](https://github.com/iamfatness/CoreVideoPro/issues/437) | Production telemetry endpoint, beta access, OAuth broker, and signing integration gates. #434: code done in the production-endpoints PR (baked `telemetry.corevideo.io`, env override kept, Worker custom-domain routes added). #436: the broker stays on `corevideo.iamfatness.us` (owner ruling 2026-10-25: it is the Zoom app's registered redirect); the shell default was moved back after beta-2026-10-25-ebc974d shipped a dead `auth.corevideo.io` host. Owner-side still: Cloudflare custom domains, Zoom redirect allow-list, telemetry API-key delivery, one verified real upload. See `docs/reference/production-endpoints.md`. |
| [#424](https://github.com/iamfatness/CoreVideoPro/issues/424), [#425](https://github.com/iamfatness/CoreVideoPro/issues/425), [#426](https://github.com/iamfatness/CoreVideoPro/issues/426), [#427](https://github.com/iamfatness/CoreVideoPro/issues/427) | Zoom SDK redistribution answer, reference machines, tester feedback channel, and handoff decisions. |
| [#441](https://github.com/iamfatness/CoreVideoPro/issues/441) | First-run wizard design after external-install path is known. |

## Papercuts and deferred workload gates — existing order

| Issue | Remaining work |
|---|---|
| [#562](https://github.com/iamfatness/CoreVideoPro/issues/562) | Capture dropout policy needs adapter liveness via `signalPresent`. |
| [#551](https://github.com/iamfatness/CoreVideoPro/issues/551) | Already fixed on main by the #833 write-queue work (`publishIsoTrack` on every async write); PR #1027 adds the missing async-path regression test. Close after one live recording shows advancing counts. |
| [#456](https://github.com/iamfatness/CoreVideoPro/issues/456) | Media In/Out points; UI design still needed. |
| [#521](https://github.com/iamfatness/CoreVideoPro/issues/521) | GPU-direct HEVC shipped in #566. AV1 refused pending #565. Raw fallback and recording/ISO on the encoder seam remain. |
| [#519](https://github.com/iamfatness/CoreVideoPro/issues/519) | PR #1023: `bytesSent` measured at the FFmpeg stdin pipe; `latencyMs` removed from the wire. |
| [#509](https://github.com/iamfatness/CoreVideoPro/issues/509) | 197 ms participant-rebuild stutter. Command-drop on the same apply graph is #622. |
| [#537](https://github.com/iamfatness/CoreVideoPro/issues/537) | DeckLink/AJA: live frames on the source bus (not probe-only). Parked for beta. |
| [#508](https://github.com/iamfatness/CoreVideoPro/issues/508) | Watch item: multiview label/click mismatch after unassign has not recurred. |
| [#507](https://github.com/iamfatness/CoreVideoPro/issues/507) | Debug text on operator surfaces shifts transport buttons. |

## Unranked — mac-parity-batch live acceptance (2026-10-09)

The 1080P kind flip (`mac-parity-batch` commit deb2689e) shipped the capability
grant but not its required live-acceptance soak (plan Task 3 Step 6). No GitHub
issue exists yet for this row; one will be filed, labeled `backlog`, when the
`mac-parity-batch` PR goes up, and this row will carry its number.

| Issue | Remaining work |
|---|---|
| (pending — file on PR) | 1080P flip live acceptance (mac): owner-meeting soak per [`docs/mac-parity-plan.md`](mac-parity-plan.md) §7 Task 3 Step 6 — (a) subscriptions at 1920-wide delivery for camera-on sources, (b) `zoomSubscriptionChurn.fullResolutionDemoted == 0` at ≤8 cameras, (c) camera off→on re-subscribe within one spine sync, (d) sustained render holds frame rate; fallback = revert the one-line kind flip in `spineSubscriptionPayloads` (restores the 720P fence; budget machinery stays). Evidence source: the core snapshot export (`AppModel.swift` dumps `lastSnapshot`/`lastZoomSnapshot` carrying `zoomSubscriptionChurn`) — NOT the Diagnostics pane, which doesn't render subscriptions; the stub reports 1280×720 for `participant-video`, so this is verifiable against the REAL engine only. |

**Graphics qualification dependency — [#1010](https://github.com/iamfatness/CoreVideoPro/issues/1010):** local automatic introductions must read accepted native source labels after video reincarnation while refusing stale instance text. This is within the owner-requested #1007 local-source Graphics audit and fix; qualify the actual reconnect, not only a manual Show.

## Later — parked

| Issue | Unranked finding |
|---|---|
| [#1143](https://github.com/iamfatness/CoreVideoPro/issues/1143) | Investigate the full-suite ISO late-frame drop and held-frame count mismatch; isolated current/prior-build reruns pass but do not explain the retained failed recording. Preserve strict output acceptance. |
| [#1157](https://github.com/iamfatness/CoreVideoPro/issues/1157) | Investigate a valid private Graphics preview request rejected during the full native run. Capture the RPC response and preserve explicit-null validation and pixel assertions. |
| [#1158](https://github.com/iamfatness/CoreVideoPro/issues/1158) | Investigate the full-suite graphics cache failure after a lease is released. The isolated case passed. Preserve charged leases and bounded residency. |

| Issue | Item |
|---|---|
| [#1009](https://github.com/iamfatness/CoreVideoPro/issues/1009) | PR #1025: Record no longer requires a Zoom meeting; the core starts and the encoder is checked before the intent is armed. Leave/rejoin verified by reading the real paths; tests cover the coordinator, the snapshot merge and the stub core. Remaining: installed Studio start/stop with Zoom offline, a finalized playable offline file, (crash-resume rule confirmed by the owner 2026-10-23: resume unless the Zoom rejoin failed). |
| [#539](https://github.com/iamfatness/CoreVideoPro/issues/539) | MXL / ZoomISO Cloud / Kubernetes; parked until the source bus and plant I/O exist. |
| [#1392](https://github.com/iamfatness/CoreVideoPro/issues/1392) | OH2 poll results (Plan 3: Mukana poll source + `oh2-poll-results`). Parked by the owner 2026-12-08: OH shows do not use polls right now. Also blocked on the Firebase path of Mukana polls. Spec §6.4. |
| [#1518](https://github.com/iamfatness/CoreVideoPro/issues/1518) | Windows: core snapshots carry the full graphics template catalog (309 KB, 1.15 MB once library thumbnails render), because the catalog opt-in never switches on. Remote frames no longer carry it since #1515; the fix needs its own soak. |

Parked from the 2026-09-24 architecture review (do not start from that document):
MediaCore/StudioViewModel extraction beyond #540, Program/Preview/Multiview thread
split, atomic native Take, NDI out of process,
enabling DeckLink/AJA before #537 has pixels.

## Done — reconciled merged fixes

These rows record specific fixes, not blanket production or fleet reliability.

| Issue | Merged fix / acceptance |
|---|---|
| [#949](https://github.com/iamfatness/CoreVideoPro/issues/949) | Merged #950 adds the required animation defaults to imported static logos; actual PNG native import/create/save/restore qualified. |
| [#942](https://github.com/iamfatness/CoreVideoPro/issues/942) | Graphics workspace and explicit Studio assignment merged. Complete Studio footer fit is a separate owner-reported review regression under #951; Graphics-only bounds did not qualify the whole page. |
| [#869](https://github.com/iamfatness/CoreVideoPro/issues/869) | Explicit, scoped GPU fixture modes and independent isolated pixel/label coverage merged in #895; exact-head CI/CodeQL green. Retained timing failures remain under #898/#517; closure is limited to mode-assumption hardening. |
| [#870](https://github.com/iamfatness/CoreVideoPro/issues/870) | GitHub issue closed after merged immutable owner observations and off-lock response assembly. Broader initiating-stall attribution and per-output installed delivery qualification remain under #517/#823; closure is not a blanket zero-miss claim. |
| [#891](https://github.com/iamfatness/CoreVideoPro/issues/891) | Closed by merged #892: inspector selection index tracks tab membership/movement before page reentry. Compiled/installed review probes and page entry passed in the October 13 beta. |
| [#859](https://github.com/iamfatness/CoreVideoPro/issues/859) | Closed by merged #860: idle Stop no longer invents recording finalization or reserves the encoder generation. Repeated Stops and real decoded recording finalization passed; sustained zero-drop recording remains separate. |
| [#854](https://github.com/iamfatness/CoreVideoPro/issues/854) | Closed by merged #855: scope-result coordinate rounding tolerance and pending-preview gesture geometry retention. #853 installed interaction and #517 delivery acceptance remain separate. |
| [#838](https://github.com/iamfatness/CoreVideoPro/issues/838) | Closed by merged #837: mixed-source QA initial/final sampling no longer manufactures a stall before preparation advances. This harness repair does not qualify production delivery. |
| [#794](https://github.com/iamfatness/CoreVideoPro/issues/794) | Maintained mixed-source monitor A/B harness, bounded IPC and failed-trial retention merged in #795. Harness implementation is complete; #517 delivery qualification remains open. |
| [#796](https://github.com/iamfatness/CoreVideoPro/issues/796) | Requested/effective monitor mode, selection, initialization/readiness and bounded failure reporting merged in #799. Default rollout remains gated by #517. |
| [#817](https://github.com/iamfatness/CoreVideoPro/issues/817) | RTMP publisher-restart harness factory repaired in #818; real local reconnect, fresh prepared epochs and source-pattern/audio recording checks pass. Closed October 7. |
| [#797](https://github.com/iamfatness/CoreVideoPro/issues/797) | Bounded SHM CPU preparation, immutable handoff, generation fencing and owner retirement merged in #800. Compositor upload work continues in #802; installed qualification remains under #517. |
| [#801](https://github.com/iamfatness/CoreVideoPro/issues/801) | Source-scoped monitor admission, explicit holds, bounded owner cache/retirement and epoch-aware exports merged in #803. Pixel/fault tests and CI passed. Two isolated delivery trials still failed publication acceptance, retained in #804/#517. |
| [#705](https://github.com/iamfatness/CoreVideoPro/issues/705) | Closed 2026-10-03: the headless media harness on main 88eae0d2 records the media audio (−6.1 dBFS peak, all beeps). |
| [#754](https://github.com/iamfatness/CoreVideoPro/issues/754) | Deadline-based tests became bounded condition waits; meter probe waits for Unloaded-and-timer-stopped. |
| [#612](https://github.com/iamfatness/CoreVideoPro/issues/612) | The supervisor stand-off for an adapter's own retry backoff is fresh and bounded (one tallest rung plus start grace); a stale code escalates with a named reason. |
| [#703](https://github.com/iamfatness/CoreVideoPro/issues/703) | Closed by owner disposition 2026-10-02: the YouTube audio lag is resolved. |
| [#602](https://github.com/iamfatness/CoreVideoPro/issues/602) | A supervisor creates records only for the destinations its own sender serves; restart log lines name the supervisor. |
| [#606](https://github.com/iamfatness/CoreVideoPro/issues/606), [#605](https://github.com/iamfatness/CoreVideoPro/issues/605) | RTMP destinations keep their own codec/fps/bitrate; the stream profile only fills unset fields. #605 (hardware GOP + IDR on demand) had landed in #707. |
| [#762](https://github.com/iamfatness/CoreVideoPro/issues/762), [#741](https://github.com/iamfatness/CoreVideoPro/issues/741) | Core profile gates Engine/Record/Join in the shell; the core refuses Record on a failed encoder and Join with no engine; breakout simulator stub-only. Not yet run installed. |
| [#757](https://github.com/iamfatness/CoreVideoPro/issues/757) | Graphics no longer switch themselves off with capture on: the snapshot write-back of `Enabled` is removed (#769). Reproduced by test; installed acceptance is on the checklist. |
| [#760](https://github.com/iamfatness/CoreVideoPro/issues/760) | The core's capture-device list is bound on the real-core path, so SRT and RTMP ingest status reaches the UI (#770). Not yet seen against a live feed. |
| [#740](https://github.com/iamfatness/CoreVideoPro/issues/740) | The snapshot mapper starts from a neutral base; `SyntheticMediaCore` is deleted (#752). |
| [#739](https://github.com/iamfatness/CoreVideoPro/issues/739) | Real cores list real capture devices only; verified against the built core (#755). |
| [#747](https://github.com/iamfatness/CoreVideoPro/issues/747) | Protocol manifests are checked against the core and the C#/Swift shells (#753). |
| [#742](https://github.com/iamfatness/CoreVideoPro/issues/742) | Production module composition split out of `StubModules.cpp` (#756). |
| [#738](https://github.com/iamfatness/CoreVideoPro/issues/738) | React prototype and Node core simulator removed (#745). |
| [#737](https://github.com/iamfatness/CoreVideoPro/issues/737) | `CLAUDE.md` is an index; topics live in `docs/reference/` (#744). |
| [#453](https://github.com/iamfatness/CoreVideoPro/issues/453) | Worktrees and merged branches pruned 2026-10-01; unmerged tips kept under `origin/archive/*`. |
| [#665](https://github.com/iamfatness/CoreVideoPro/issues/665) | Live monitor control snapshot fix merged in #666 and shipped in beta `975076b8`; installed Off/On applied on GoXLR Game, native monitor muted/playing, and the owner confirmed the button works. |
| [#659](https://github.com/iamfatness/CoreVideoPro/issues/659), [#661](https://github.com/iamfatness/CoreVideoPro/issues/661), [#663](https://github.com/iamfatness/CoreVideoPro/issues/663) | Versioned roster facts, revisioned audio crosspoint edits, and bounded recovery merged in #683/#684/#685; child issues closed. Parent #657 retains combined installed qualification. |
| [#632](https://github.com/iamfatness/CoreVideoPro/issues/632), [#634](https://github.com/iamfatness/CoreVideoPro/issues/634), [#637](https://github.com/iamfatness/CoreVideoPro/issues/637), [#640](https://github.com/iamfatness/CoreVideoPro/issues/640) | Native slate assertion, Zoom passcode parsing, live raw-capture validator, and JSONL handshake test fixes merged; issues closed. |
| [#597](https://github.com/iamfatness/CoreVideoPro/issues/597) | Backpressure issue closed by owner on 2026-09-24. Remaining sender defects (#602/#604–#607/#612), degraded-stream readout (#610), and full-show outage acceptance (#615) have separate open issues. |
| [#540](https://github.com/iamfatness/CoreVideoPro/issues/540) | Source video merge and per-source health projection extracted from MediaCore.cpp into SourceVideoIngress; frame order, Zoom roster, capture end, and still behavior covered by native tests. |
| [#621](https://github.com/iamfatness/CoreVideoPro/issues/621) | Generated observation model and per-view field policies in #648; typed, qualification, and ControlState views covered by contract and shell tests. |
| [#622](https://github.com/iamfatness/CoreVideoPro/issues/622) | Command syncs queue behind one bridge slot while empty polls coalesce; overlap/cancellation tests and live meeting Control API check passed in #645. |
| [#530](https://github.com/iamfatness/CoreVideoPro/issues/530) | Canonical and legacy dual-view modes now select ProgramPreview; invalid values are rejected. Live meeting Control API check passed in #646. |
| [#616](https://github.com/iamfatness/CoreVideoPro/issues/616) | Live dispatcher command admission, protocol failure handling, parity coverage, Program event drain, and bounded response lane merged in #631 and #639. |
| [#601](https://github.com/iamfatness/CoreVideoPro/issues/601) | Live meeting Program 1080p60 recording and local SRT receiver bitrate acceptance merged in #641. |
| [#617](https://github.com/iamfatness/CoreVideoPro/issues/617) | Constructed adapter capability reporting merged in #635. |
| [#579](https://github.com/iamfatness/CoreVideoPro/issues/579), [#578](https://github.com/iamfatness/CoreVideoPro/issues/578) | Clap harness and source-video timing fixes shipped in #577; 32 recorded paired events within 41 ms. Owner reports good live lip sync in their overnight test (2026-09-22). |
| [#555](https://github.com/iamfatness/CoreVideoPro/issues/555) | #554 fix, first-Take checks, and resolution-ramp coverage in #577; owner reports no first-Take oddness in their test (2026-09-22). |
| [#570](https://github.com/iamfatness/CoreVideoPro/issues/570) | Async MFT drain/shutdown in #566. Hardware cycles, installed restarts, sustained run and normal drain/stop passed. |
| [#571](https://github.com/iamfatness/CoreVideoPro/issues/571) | COM lifetime through WIC/module teardown in #566. Reproducing regression and installed orderly shutdown checks passed. |
| [#572](https://github.com/iamfatness/CoreVideoPro/issues/572) | Unobserved startup remains `starting` in #566. Lifecycle regressions and repeated installed starts passed. |
| [#573](https://github.com/iamfatness/CoreVideoPro/issues/573) | Phase-stable two-clip summing fixture in #566; assertion retained. Repeated local runs and merged-main TSan passed. |
| [#574](https://github.com/iamfatness/CoreVideoPro/issues/574) | GPU readiness moved before publication in #566. Hardware pixel tests and 30m16s installed candidate soak passed with zero new CVP delivery failures. Workload limits remain under #517/#569. |
| [#529](https://github.com/iamfatness/CoreVideoPro/issues/529), [#533](https://github.com/iamfatness/CoreVideoPro/issues/533) | ISO drops/timeline fixes merged and validated in the earlier 24-minute six-ISO recording; shipped September 18. |
| [#516](https://github.com/iamfatness/CoreVideoPro/issues/516), [#526](https://github.com/iamfatness/CoreVideoPro/issues/526), [#518](https://github.com/iamfatness/CoreVideoPro/issues/518) | Earlier render-stall, Program-buffer startup/busy-loop, and audio-log fixes merged and validated; shipped September 18. Later distinct defects retain their own issues. |

## CI hygiene sweep C — [#1403](https://github.com/iamfatness/CoreVideoPro/issues/1403) (branch chore/ci-flakes-and-duplicates)

`main` CI failed 8 of 9 runs, December 8-11; each run had one different failure. Owner scope (2026-12-11):
fix each flake, remove duplicate CI work, document Linux as build hosts only.

| Test | Cause | Change |
|---|---|---|
| `BackgroundCallbackFaultTests.AThrowingSurfacesSubscriber...` | Test timing: the 16 ms throttle window ran on the wall clock, so a slow runner applied frame 2 directly instead of through the guarded timer flush. The product frame path catches subscriber exceptions (MediaCoreSupervisor dispatch pump). | Coordinator takes an internal ms clock; the test drives it. |
| `MukanaQuestionSourceTests.DisconnectRetries...BrieflyLocked` | Test timing: a 150 ms Task.Delay release raced the 3 x 100 ms retry budget; the cleanup error then hid the real failure. | Internal `SaveRetrying` seam; the test releases its lock on the first retry and asserts exactly one retry. |
| `MediaTransports.AColdCutLosesOnlyTheAudioReadersOpenTime` | **Product race, not a test bug.** The test catches it: on a cold cut of a new source, the decoder can start the clip clock before the audio pacer's first tick has given the entry a demand grid, so #1322's "first roll on the audio grid" does not engage and up to one extra 20 ms window of the clip's start is lost (81 ms heard vs 80 allowed). Forcing the decoder to sync first raised the local failure rate from 0/50 to 10/50. | Test unchanged. Product race filed as [#1404](https://github.com/iamfatness/CoreVideoPro/issues/1404). |
| `AsyncVirtualCameraPublisher.FramerFork...` | Readiness wait of 2 s for framer preparation (PNG decode, shader compile) on the paravirtual Metal device. | Bounded wait widened to 30 s; accepted states unchanged. |
| `AvfMediaDecoder.AClipEndsOnItsLastFrameAndALoop...` | Real-clock cost claim on a shared VM (85 ms seam vs 67 allowed). | Split: `AClipEndsOnItsLastFrame` stays in CI; `ALoopSeamCostsAtMostOneExtraFramePeriodOnTheRealClock` moves to the `realtime` label (owner-Mac release ctest). |

CI: Linux `native-stub` job removed (duplicate of `native-stub-macos`; Windows stub gate covers MSVC). Windows stub
gate compiles with `/MP` (`scripts/test-native.ps1`). Follow-up noted, not changed: the frame dispatch pump in
`MediaCoreSupervisor` swallows subscriber exceptions silently (`catch { }`); it should report them like
`CallbackFaultBarrier`.

## CI hygiene sweep B (draft PR, branch codex/ci-flakes-b)

Owner closes each issue. Outcome per issue: fixed, no-repro (with hardening), mac-unverified, deferred.

| Issue | Outcome | Evidence |
|---|---|---|
| [#850](https://github.com/iamfatness/CoreVideoPro/issues/850) | mac-unverified, hardened | macOS-only failure; test now judges healthy phases against a 60 s window and shortens it to 60 ms only for the decay phase. 25/25 Windows runs before and after. |
| [#867](https://github.com/iamfatness/CoreVideoPro/issues/867) | Active window, readiness repair | November 6 Metal recurrence retained. #1193 adds controlled delayed-construction evidence, actual-picture readiness and the observed count; historical trials still omit the count. |
| [#877](https://github.com/iamfatness/CoreVideoPro/issues/877) | fixed | utf-8 pinned in monitor_evidence.Core; new test fails before, passes after. |
| [#878](https://github.com/iamfatness/CoreVideoPro/issues/878) | no-repro (fixed on main by #875) | WgcScreenCapture UTF-8 title test passes. |
| [#881](https://github.com/iamfatness/CoreVideoPro/issues/881) | fixed | Reproduced with a held reader (the concurrent-reader test is a stress guard); store now serialises, retries, replaces atomically and never persists a fabricated Enabled=false. |
| [#906](https://github.com/iamfatness/CoreVideoPro/issues/906) | no-repro, hardened | 88/88 local runs; wait widened to 30 s. |
| [#907](https://github.com/iamfatness/CoreVideoPro/issues/907) | no-repro, hardened | Per-test RUN markers and 900 s timeout already on main; latch waits bounded. |
| [#933](https://github.com/iamfatness/CoreVideoPro/issues/933) | mac-unverified, diagnostics added | 40/40 later runs of native-metal-macos pass the AVFoundation step; CI now retains DiagnosticReports on failure. |
| [#969](https://github.com/iamfatness/CoreVideoPro/issues/969) | fixed (residual) | #1006 already retried first admission; the remaining unconditional conflict check now rides out try_lock backpressure. |
| [#970](https://github.com/iamfatness/CoreVideoPro/issues/970) | hardened, probe not run locally | Fixed 50 ms delays replaced by bounded waits on real control state with actual count and selected id in the failure text. |
