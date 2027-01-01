# CoreVideo Pro

**The control room for live shows with remote guests.** CoreVideo Pro is a native production
switcher, graphics system, audio console, recorder, encoder and intercom in one desktop app,
and the hub of the CoreVideo system: the director, A1, graphics operator, producer and talent
each get a CoreVideo tool, all working on the same show. Account integration varies by tool.

It is built for the shows where the guests are the content: panels, town halls, office hours,
interviews, call-in and remote-contribution programmes. The hard part of those shows is not
getting a guest into the meeting. It is what happens next: who is on screen when the seventh
guest joins, whose name is on the lower third, which mic is hot, and whether every
recording is still frame-exact two hours in. That is what Pro is engineered for.

**Current release:** Windows **v1.5.0** (19 December 2026). The **v1.6.0 beta** is the
[`beta-2026-12-25-260543d`](https://github.com/iamfatness/CoreVideoPro/releases/tag/beta-2026-12-25-260543d)
pre-release (live-check build); features marked "v1.6.0 beta" below are merged to `main` and in that
build, not yet in a stable release. macOS 1.0 (Apple Silicon) is on hold (owner, 2026-12-23). The [Windows 1.5.0 release notes](https://github.com/iamfatness/CoreVideoPro/releases/tag/v1.5.0) report passing packaging and runtime checks. The hosted clean-machine install check and outputs soak were skipped for this release. See also [`CHANGELOG.md`](CHANGELOG.md).

---

## The CoreVideo system

Pro is the hub. The table distinguishes the Windows release from development builds and separate tools.

| Seat | Tool | What it does | Status |
|---|---|---|---|
| Director / TD | **CoreVideo Pro** | Switches, composes, plays graphics, mixes, records and streams the show | Shipping (Windows) |
| Remote TD, A1, framing, producer | **CoreVideo Remote** (`remote.corevideo.io`) | Run Pro from a browser: touch multiview, Cut/Auto, framing, A1 faders with pre-fader listen, live video back over WebRTC. The venue opens no ports. | Development builds, crew rehearsal pending |
| Panelists and talent | **CoreVideo Tally** (`tally.iamfatness.us`) | A phone turns red on Program, yellow on Preview, green off air, based on the Program tally | Shipping |
| Producer to talent | **ZComms** | Push-to-talk talkback to anyone in the Zoom meeting, inside Pro's Comms page or standalone | Beta |
| Remote guest / field | **CoreVideo Edge** | Additional Zoom feeds and recordings on a separate Windows machine over NDI or SRT | Beta |
| Graphics | **CoreVideo Volt** | Rundown, media library and distribution | Source install |
| Whole crew | **CoreVideo Connect** (`connect.corevideo.io`) | Crew intercom for the whole production, not only the people in the Zoom meeting. Today: the crew matrix (channels, feeds and IFB) in Manage, SSO from the CoreVideo account, crew invites | Beta |
| OBS users | **CoreVideo OBS plugin** | Zoom participants as OBS sources, the free entry point | Shipping |
| Owner / admin | **CoreVideo account** ([`manage.corevideo.io`](https://manage.corevideo.io/)) | One account across the tools: organise people, shows, licences and seats | Web live; Pro sign-in (Settings → Account) in the v1.6.0 beta |

### Integration status

The system is growing from one app into a platform. These pieces are designed, and most are
already on `main`:

- **Account rollout at `manage.corevideo.io`.** Sign in once to create an
  organisation, invite people, set up shows, and assign licences and seats. A machine signs in
  with a device code and holds a time-limited licence lease.
  Self-serve checkout, invoices for larger customers, and an **unlimited watermarked trial** are planned.
  The web sign-in page is live, and Pro signs in from Settings → Account in the v1.6.0 beta. v1.6.0 ships
  with licensing dormant: no sign-in at launch and nothing watermarked. Checkout and automatic connections
  across tools are separate rollout steps.
- **CoreVideo Remote, the full remote control room.** A touch multiview for the TD, joystick
  framing on any shot (live on Preview, a glide on Program after "Apply on air"), an A1 page with
  faders, pre-fader listen and loudness meters, and low-latency WebRTC video and audio from the
  venue over Cloudflare. Role gating, the switcher lease, the gateway and the video path are merged.
- **CoreVideo Connect** (beta): crew intercom for the whole production, not only the people in the
  Zoom meeting. The crew matrix, SSO and crew invites are live in Manage.
- **Volt** graphics authoring feeding Pro's playout. **macOS** parity is on hold (owner, 2026-12-23).

---

## What Pro does

### Guest-first production

- **16 show inputs** and a 16-source multiview. Up to **10 Zoom participants** (8 at 1080p when supplied by Zoom), the rest
  from cameras, capture cards, screens, clips, NDI, SRT or browser pages.
- **Guests seat themselves.** A guest who turns on their camera is assigned a free input
  automatically, keeps it across camera toggles, and can be pinned, swapped or removed.
- **CoreVideo Tiles walls** reflow as guests join and leave, with designed name plates on every
  tile placed by the core each frame, so a name follows its person when tiles move.
- **Active speaker that never goes empty.** The follow-speaker spot holds the last guest who
  spoke through mute and camera-off, and can exclude the host.
- **Clean names.** `Bill Davis | 1685 | Austin` in Zoom airs as **Bill Davis**, with the location
  from the guest's registration. A name typed by the operator always wins.
- **Audience Q&A and raised hands** from Mukana: the question card, the asker's location and
  flag, and a raised-hands wall that keeps answerers seated until the question changes.
- **Screen share is a Show Input** (v1.6.0 beta). It follows whoever is sharing, has its own A1
  strip, and its sound is in Program and every output. In 1.5.0 a share is a scene layer only.
- **Zoom feed** (v1.6.0 beta): Pro joins a second meeting and sends Program and a return bus as its
  camera and mic; that meeting's sound comes back as a Show Input with its own A1 strip.

### Switching

- Program / Preview with **Cut, Fade, Dip, Wipe and Smart move** (people in both shots glide to
  their new boxes; graphics leave first and arrive last). Fade to Black over everything.
- **Lossless cold Takes.** Taking a clip that is not cued holds the previous shot until the clip's
  first picture and first sound are ready, then cuts on its first frame, typically 30 to 80 ms
  after the press. Tally and graphics follow the real cut, not the button.
- Scenes, Shot Layouts (scene plus graphics in one Take), multiview and Program/Preview
  pop-outs to any display, and per-source framing, Fit / Fit + blur / Fill, grading, curves and
  scopes.

### Broadcast graphics

- **Nine built-in style packs** (Corporate Clarity, Esports Neon, Studio Hour, Talk Studio,
  Office Hours and more) with lower thirds, name plates, headlines, bugs, clocks, sponsor cards,
  Q&A cards, crawls and segment openers, each with **its own motion style** per layer role.
- A **show colour palette** set once and applied everywhere, and a full **Designer** for your own
  templates, with a canvas that redraws live at 55 to 62 fps.
- **The graphics rail in Studio:** ON AIR with time on air, F1 to F12 hotkeys, Cue / Show / Hide /
  **Update on air** (fix a typo on Program without replaying the entrance), slots so a second lower
  third replaces the first, and graphics tied to scenes so a cut brings them and takes them away.
- **Data graphics:** tables and crawls from data files and feeds, sports scoreboards and
  countdown clocks, and YouTube and Twitch chat with operator review before anything airs.
- Export a show's whole graphics set as one `.cvpgraphics` file and import it with a per-item
  review. NDI fill + key output for an external keyer.

### Audio

- A routing matrix with Program, ISO and monitor taps, per-strip gate, EQ, compressor and
  limiter, bus dynamics, **VST3 plug-ins hosted in isolated processes**, and a BS.1770 loudness
  meter.
- **Pre-fader listen** and two aux buses, with a separate remote monitor bus so a remote A1 hears
  what they solo without touching the local monitor.
- **Return buses (mix-minus)** ret-1 to ret-4 (v1.6.0 beta): each defaults to Program minus the
  sources you exclude, appears in a Returns group on A1, and can be sent to an audio device.
- Clip audio honours MP4/MOV edit lists, so clips play in sync. Clip audio Media Foundation cannot
  open (for example float-PCM MP4) plays through a cached FFmpeg conversion, and the A1 strip shows
  its audio status (v1.6.0 beta). A built-in SMPTE bars and 1 kHz tone source for line-up.

### Outputs

- **Program recording plus one ISO per guest** (up to 8), each muxed with its own audio on the
  Program clock, on hardware encoders with isolated write queues. Buffered 4K Program recording
  (v1.6.0 beta).
- On Stop, ISO recordings write **Final Cut / DaVinci Resolve multicam XML** with the live cut
  already in it. The multicam workflow has been verified in both editors ([#1358](https://github.com/iamfatness/CoreVideoPro/issues/1358)).
- **Streaming** over SRT, RTMP/RTMPS and HLS with GPU-direct H.264/HEVC encoding.
- **NDI** Program out (independent of streaming) and NDI graphics key.
- **Virtual camera** ("CoreVideo Pro Camera") at 1080p60 for Zoom, Teams or OBS.
- Every output is **BT.709 limited range and labelled as such**, so colours match across the
  recording, the stream, NDI and the camera.

### Talkback inside the meeting

The **Comms** page puts a producer intercom in the Zoom meeting itself: a grid of person cells
where each cell is a talk key, 16 channels, ALL CALL, latch, and lamps for link, meeting mic and
transmit. Rehearse with a receiver on Program and an independent Zoom listener to confirm private cues stay off air.

### Control from anywhere

- **Control API** over HTTP, WebSocket and OSC with **167 actions**, loopback-only unless LAN
  access is enabled with a token.
- **Bitfocus Companion module** with feedback, so a Stream Deck shows red for on air, green for
  cued and amber for an update waiting.
- Full keyboard operation, right-click menus on everything, and jump-to-edit with Back.
- **Studio status** (v1.6.0 beta): a footer performance strip (RENDER, CPU, GPU, MEMORY), a REMOTE
  chip with connected crew, the switcher lease, Release and Revoke, and warnings when commit memory
  runs low or a Program source is not drawing.
- **CoreVideo Remote** for a crew that is not in the room (above): a single switcher lease, the
  local operator always outranks a remote one, and every role sees only the controls it owns.

---

## Engineered for sync, quality and survival

The north star is low latency with broadcast-grade picture and sound: **A/V sync first, clean
audio second, latency in service of both.**

- **One clock.** Program, every ISO, the stream, NDI and the virtual camera share one
  presentation clock, so recordings line up in the edit without slating.
- **GPU end to end.** Zoom video arrives zero-copy as I420 in shared memory, the D3D11 compositor
  renders at 60 fps, and the encoders read GPU textures directly.
- **A per-frame release gate.** Every output is stamped and checked frame by frame over the full
  workload. A separate reference run used eight 1080p Zoom feeds, a webcam, moving screen capture, Program plus
  eight ISO recordings, the virtual camera at 1080p60 and an SRT stream, **30 minutes with zero
  missing frames on every output** and a minimum render slack of 3.6 ms.
- **Survival.** A media-core crash restarts the core, rejoins Zoom and resumes recording; a Zoom
  helper crash is absorbed. Both are exercised by scripted drills
  (`scripts/qa/outputs-drill.ps1`, [core restart drill](docs/reference/core-restart-drill.md)).
- **Honest reporting.** Every value an operator sees is measured or absent; a placeholder is never
  shown ([doctrine](docs/reference/honest-reporting.md)).

---

## Architecture

```text
WinUI 3 shell (.NET 9)       native-shell/      Windows operator UI
SwiftUI shell                mac-shell/         macOS operator UI
  │  typed command / snapshot protocol (JSON lines over child stdin/stdout)
  │  + DXGI shared textures for Program, Preview and multiview
  ▼
C++20 media core             native/            real-time pixels, PCM and transport
  ├─ Zoom engine subprocess  native/zoom-engine/   Zoom SDK → I420 shared memory, talkback
  ├─ Zoom feed engine        same exe, --feed      a second, isolated engine: Program into another meeting
  ├─ browser-source hosts    native/browser-host/  one CEF (Windows) or WKWebView (Mac) process per source
  ├─ VST3 hosts              isolated per plug-in
  ├─ D3D11 / Metal compositor · audio mixer and DSP · graphics renderer
  ├─ Media Foundation / AVFoundation recorder · SRT/RTMP/HLS/NDI/WHIP outputs
  └─ virtual-camera publisher · diagnostics and support bundles

Virtual camera DLL           native/virtualcam-dll/   loaded by the Windows Frame Server
Cloudflare services          services/          remote-gateway, tally, platform,
                                                telemetry-ingest, ops-monitor
Shared lifecycle models      contracts/         schema + cross-language wire fixtures
```

The native core owns real-time media; the shells send production intent and render snapshots.
Anything that could crash or stall (Zoom, web pages, third-party plug-ins) runs in its own process
and talks to the core over shared memory. Ownership boundaries:
[`docs/architecture-ownership.md`](docs/architecture-ownership.md). Command semantics:
[`docs/control-command-lifecycle.md`](docs/control-command-lifecycle.md).

## Repository layout

| Path | Role |
|---|---|
| `native-shell/` | WinUI 3 (.NET 9) desktop shell, control API and packaging: the primary product |
| `mac-shell/` | SwiftUI desktop shell for macOS |
| `native/` | C++20 media core, Zoom engine, browser host, virtual camera, graphics packs |
| `services/` | Cloudflare Workers: remote gateway, tally, platform accounts, telemetry, uptime |
| `companion-module-corevideopro/` | Bitfocus Companion module |
| `contracts/` | Lifecycle schema and golden wire fixtures for C++, C# and Swift |
| `studio/` | Lightweight Win32 test shell for fast desktop validation |
| `scripts/` | Build, package, sign, release and QA scripts (outputs drill, soaks, probes) |
| `src/config/` | Zoom Meeting SDK and OAuth public-client manifests |
| `docs/` | Ranked backlog, specs, reference topics and QA evidence |

## Build and run

**Windows, one command:**

```powershell
npm install
npm run app        # builds the best native core this machine can, then builds and launches the app
```

`npm run app` picks the core tier it can build: **full** (Zoom, D3D11, encoders and audio; needs the
Zoom SDK), **audio** (real Windows audio, synthetic video) or **stub** (all synthetic). It rebuilds
only when stale and prints the tier you got. Force a rebuild with `npm run app -- -Rebuild`.

```powershell
npm run test:gate           # full Windows gate: contracts, native and shell suites
npm run test:unit           # services and Companion module tests
npm run test:scripts        # node:test suites under scripts/
npm run build:studio        # media core + Win32 test shell
npm run pack:native         # stage the WinUI shell and core for distribution
```

**macOS:** `cd mac-shell && swift build -c release`; the
[launch script](scripts/run-mac-shell.sh) documents the native core and SDK setup.

The default container build is stub-first (`-DCOREVIDEO_STUB=ON`): every capability has a
deterministic synthetic implementation, so contracts and tests run with no hardware. Real Zoom,
GPU, encoder and transport adapters sit behind `COREVIDEO_ENABLE_DEV_ADAPTERS` and per-feature
`COREVIDEO_WITH_*` flags. Every Windows release is built with the production adapters on.

Release process: [`docs/reference/beta-release-runbook.md`](docs/reference/beta-release-runbook.md).

## Known limits

What is not done yet, stated plainly. The ordered work list is [`docs/BACKLOG.md`](docs/BACKLOG.md).

- **Releases are not code-signed** yet: the certificate is still to be bought
  ([#423](https://github.com/iamfatness/CoreVideoPro/issues/423)).
- **CI does not compile the real Zoom SDK or the production Windows adapters**; they are proven on
  local and packaged builds ([#618](https://github.com/iamfatness/CoreVideoPro/issues/618)).
- **Not yet proven on a live show:** Comms talkback against a real meeting, CoreVideo Remote with a
  real remote crew, and NDI receivers that filter by group. The v1.6.0 live checks are owed: 10 Zoom
  feeds, screen share, return buses and the Zoom feed ([#1534](https://github.com/iamfatness/CoreVideoPro/issues/1534),
  [#1538](https://github.com/iamfatness/CoreVideoPro/issues/1538)), and clip audio through the FFmpeg
  fallback ([#1577](https://github.com/iamfatness/CoreVideoPro/issues/1577)).
- **Licensing is dormant in v1.6.0:** the launch gate is off, so there is no sign-in at launch and
  no output is watermarked.
- An idle WinUI crash was reported and mitigated. Monitor for recurrence
  ([#513](https://github.com/iamfatness/CoreVideoPro/issues/513)); the Zoom helper has exited once in a
  real meeting with no recorded cause ([#856](https://github.com/iamfatness/CoreVideoPro/issues/856)).
- A disconnected bridged capture device freezes on Program instead of dropping
  ([#758](https://github.com/iamfatness/CoreVideoPro/issues/758)); guest audio sync adjustment requires a selected live Zoom guest and per-guest ISO audio
  ([#627](https://github.com/iamfatness/CoreVideoPro/issues/627)); DeckLink and AJA are probe-only
  ([#537](https://github.com/iamfatness/CoreVideoPro/issues/537)); AV1 streaming is refused until a receiver
  plays it back.
- **macOS 1.0** is on hold (owner, 2026-12-23). It has no Program buffer, ten inputs rather than sixteen, no Designer and no Comms yet;
  its last qualification run lost frames. Details in the macOS section of the [changelog](CHANGELOG.md).

## Further reading

- **Work order:** [`docs/BACKLOG.md`](docs/BACKLOG.md) · **Release notes:** [`CHANGELOG.md`](CHANGELOG.md)
- **Working guide for contributors and agents:** [`CLAUDE.md`](CLAUDE.md), which indexes one
  reference file per topic under [`docs/reference/`](docs/reference/)
- Product spec: [`COREVIDEO_PRO_PRODUCT_SPEC.md`](COREVIDEO_PRO_PRODUCT_SPEC.md) · Release evidence:
  [`docs/release-evidence.md`](docs/release-evidence.md) · Outputs drill: [`docs/qa/outputs-drill.md`](docs/qa/outputs-drill.md)
- Remote crew: [`docs/reference/remote-gateway.md`](docs/reference/remote-gateway.md),
  [`docs/reference/remote-protocol.md`](docs/reference/remote-protocol.md) · Tally:
  [`docs/reference/panelist-tally.md`](docs/reference/panelist-tally.md) · Comms:
  [`docs/reference/comms-talkback.md`](docs/reference/comms-talkback.md)
- Shell setup: [`native-shell/README.md`](native-shell/README.md) · [`studio/README.md`](studio/README.md)

## Licence

Copyright 2026-2027 John Wallace.

The source is published under the [Elastic License 2.0](LICENSE). You may use, copy, change and
share it, with three limits: you may not offer it to others as a hosted or managed service; you may
not move, change, disable or get around its licence keys or licence checks; and you may not remove
or hide licensing, copyright or other notices. Third-party components keep their own licences ([`docs/alpha-third-party-inventory.md`](docs/alpha-third-party-inventory.md)).
