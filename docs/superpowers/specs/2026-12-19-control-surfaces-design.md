# Hardware control surfaces: audio, switching and box PTZ

Status: design, written 2026-12-19 after a research pass. Owner rulings 2026-12-19 are in §13. Code starts only after #1475 (PFL/meters) merges, because both edit `ControlActionRegistry.cs`, `RemoteControlRules.cs` and `contracts/control.manifest.json`.

## 1. Intent

TDs and A1s bring their own hardware, and it varies from one person to the next. An A1 wants motorised faders (Behringer X-Touch, Waves FIT). A TD wants a switcher panel with a T-bar (ATEM, TriCaster, SKAARHOJ, Stream Deck), plus a PTZ joystick to reframe people inside multibox scenes. CoreVideo Pro should take that hardware as it is. This applies both at the CVP machine and for operators working remotely through remote.corevideo.io.

The approach is to **speak the protocols these surfaces already use, not write a driver for each model**. A small set of adapters (Mackie Control, VISCA over IP, Companion, SKAARHOJ Raw Panel, Blackmagic USB, generic MIDI) translates hardware into CVP's existing control actions. Every press goes through the same identity, role and lease rules as a click in the app or on the remote pages.

## 2. Rulings this builds on

- **LAN surfaces are local.** Companion, a Stream Deck or a SKAARHOJ panel on another PC on the LAN counts as the local operator and outranks the remote lease (2026-12-19, `docs/reference/remote-control-api.md` §Identity).
- **Remote monitoring.** A remote caller can never change the CVP machine's local monitor (`mon`); remote PFL drives the remote monitor bus `rmon` (#1475).
- **Roles.** One role per account: `td`, `gfx`, `a1`, `a2`, `producer` (`services/remote-gateway/src/roles.ts`).
- **Framing.**
  - The control is a joystick: smooth, eased, with a predictable landing marker.
  - Framing applies to **this scene only** by default.
  - **Program safety:** a reframe is live on Preview or off air; on Program it waits for "Apply on air", a 1 s glide.
- **Hold the line on robustness.** No brittle paths, loud failures (`corevideopro-no-brittle-paths`). That rules out shipping reverse-engineered protocols without pinned firmware and clear errors (§8).
- **Platforms.** Windows and macOS only.

## 3. What exists today

Origin/main is e447f406.

- **Control transports:**
  - HTTP `127.0.0.1:8011` (`/manifest`, `/state`, `/invoke`, `/ws`, `/ws/v2`, `/ws/meters`). LAN access needs `COREVIDEO_HTTP_LAN=1` and a token.
  - OSC UDP `:8010`. It has no authentication; LAN access needs two environment opt-ins.
  - The outbound gateway client (`Gateway/GatewayClient.cs`).
  - All of them share `ControlSession`, which holds the lease and `seq`.
- **Action set:** `contracts/control.manifest.json`, 165 actions. Mac availability per action is in `contracts/control.platforms.json`; Mac blocks cut, auto, `input.*`, `qa.*` and the lease (workstream RMT).
- **Switching:**
  - `transport.take`, `transport.cut`, `transport.auto`, `transport.transition.set`, `transport.ftb.*`.
  - `scene.select` (to Preview), `input.preview` / `input.program {slot 1-16}`.
  - `graphics.*`, `qa.*`.
  - **There is no T-bar position command.** The core runs transitions on elapsed time only, and the browser T-bar fires `transport.cut` past 95 %.
- **Framing:**
  - `scene.route.framing.set {sceneId, routeIndex|routeId, scale 1..4, offsetX/Y -1..1, glideMs 0..3000, scope}`.
  - The core glide is critically damped (`native/src/compositor/FramingGlide.h`), so a held joystick tracks evenly.
  - Boxes are addressed by `sceneId` and `routeIndex`; `state.scenes[].routes[]` gives geometry and current framing.
- **Audio:**
  - `audio.strip.set {sourceId, faderDb -24..+24, mute, pan}`. Strips are dynamic and keyed by `sourceId`.
  - Meters come from `/ws/meters`. On main they move at about 4 Hz; #1475 brings 25 Hz and PFL.
  - The web A1 fader shows -60..+10 dB, but the API clamps to ±24.
- **State for feedback:** `/ws` sends `inputs[].tally`, `tally {Program[], Preview[]}`, `transition`, `lease`, `audioStrips`, `scenes`, `programBlackout` and `graphics*`. Pushes are debounced to 150 ms, each a full snapshot. OSC feedback has no faders, mutes or meters.
- **Companion module** (`companion-module-corevideopro/`):
  - Uses HTTP, with actions built from `/manifest` and feedback from `/ws`.
  - It has no tally, lease, strip or fader feedback; #1445 tracks per-PIN tally.
  - Companion counts as local.
- **Browser pages:**
  - Gamepad joystick framing works (`services/remote-gateway/public/joystick.js`).
  - The A1 page's Web MIDI code is a stub that only counts devices.
- **Not present:** MIDI, HID, VISCA, Mackie protocol and SKAARHOJ code. The old `ptz{}` route block was removed in #764.

## 4. What the research found

Sources are listed in §14.

| Hardware | How it connects | Verdict |
|---|---|---|
| Behringer X-Touch, X-Touch Extender, X-Touch One | Mackie Control (MCU) over USB MIDI | **Build.** Public spec (Logic Control manual, App. B). |
| Waves FIT controller | Mackie Control or HUI mode (firmware ≥ 1.1.3) | **Build.** The same MCU adapter. Meters in MCU mode are unconfirmed. |
| PreSonus FaderPort 8/16 | MCU / HUI modes | **Build.** The same adapter. |
| X-Touch Compact, Korg nanoKONTROL, Switchblade VMC8 | Plain MIDI (CC and notes) | **Build** with a generic MIDI learn mode. |
| PTZ joysticks: PTZOptics SuperJoy, BirdDog Keyboard, Sony RM-IP500, SKAARHOJ PTZ | VISCA over IP (Sony framing, UDP 52381) | **Build.** CVP pretends to be one VISCA camera per box (§7). Open spec. |
| Panasonic AW-RP150 / RP60 | Panasonic AW HTTP (`/cgi-bin/aw_ptz`) | **Later.** Second PTZ dialect, same virtual cameras. |
| Stream Deck, Loupedeck, X-keys, Contour Shuttle | Bitfocus Companion | **Build.** Upgrade our Companion module (§9). |
| ATEM Micro Panel | USB / Bluetooth HID; Companion already drives it via MIT `node-blackmagic-controller` | **Build.** It works today through Companion. A native HID adapter comes later (§8.1). |
| ATEM 1/2/4 M/E Advanced Panels, Broadcast Panels | Ethernet. The panel is a client looking for a switcher on UDP 9910 | **Spike only.** CVP would have to act as an ATEM switcher. MIT emulators exist (Swift-Atem, pyAtemSim), but there is no Blackmagic support and the protocol has broken across firmware before (§8.2). |
| SKAARHOJ panels | Raw Panel protocol, open, TCP 9923; CVP connects as the client | **Build.** Their panels also cover the "ATEM-style 1 M/E panel" need, with official support. |
| TriCaster TC1SP (and probably the 460-era USB panels) | FTDI USB serial, 9600 8N1, 4-hex-character messages (community reverse-engineered, MIT script drives vMix) | **Spike only**, "community" tier (§8.3). |
| TriCaster Mini CS, 2-Stripe, 4-Stripe, Flex | Undocumented Vizrt network protocol, NDI Bridge | **Not supported** unless Vizrt grants partner access; owner ruled not to approach them for now (§13). |

What this means:

- **vMix supports neither TriCaster panels nor ATEM network panels natively.** Its official list is MIDI, X-keys, Contour, Stream Deck and its TCP API.
- **The ATEM Micro Panel works with non-ATEM software today, through Companion.** Supporting it and the MCU adapter, VISCA cameras and SKAARHOJ puts CVP ahead of vMix on hardware support without depending on any closed protocol.

## 5. Goals and non-goals

**Goals**

1. An A1 can mix a CVP show on an X-Touch, Waves FIT or FaderPort. Faders move, mute and PFL lights follow, scribble strips show strip names, and meters move where the hardware has them. This works at the CVP machine and remotely from the A1 page.
2. A TD can drive digital PTZ on any box with an off-the-shelf PTZ joystick. Moves glide smoothly and obey the Program safety rule.
3. A TD can cut, preview, take, auto, run a **real T-bar** and fire graphics and Q&A from a switcher-style panel, with tally lights that follow CVP.
4. Stream Deck and other Companion surfaces get full feedback: tally per input, lease, transition, FTB and strip mute.
5. One place in Settings shows every surface with its state. Unknown or broken hardware is reported loudly and never ignored silently.
6. Remote operators can use hardware too. Browser-capable hardware (MIDI, gamepad) works on the remote pages. Network and serial hardware runs through a small **Remote Bridge** app.

**Non-goals**

- Writing per-model drivers where a standard protocol exists.
- Controlling physical PTZ cameras. That is a different feature; CVP may drive real cameras later, but this spec only covers digital framing.
- Being a TriCaster or ATEM replacement for those vendors' own software.

**Anti-goals**

- Faking keystrokes or mouse input to make hardware work (`cvp-no-input-injection`).
- Shipping a reverse-engineered protocol without pinned firmware, a fixture test suite and a loud "panel not recognised" state.

## 6. Architecture

### 6.1 One action set, many adapters

```
 hardware ──► adapter ──► Surface Hub ──► ControlSession(identity) ──► existing action handlers
   ▲                          │
   └── feedback (LEDs, motor faders, scribble, tally) ◄── state + meters subscription
```

- **Surface Hub** lives in the shell: `native-shell/CoreVideoPro.Control/Surfaces/` on Windows and `mac-shell/.../Surfaces/` on Mac.
  - It owns the device list, each device's mapping profile, its health, and one `ControlSession` per device.
  - Adapters translate protocol bytes into **surface intents**. The hub maps intents onto the **existing manifest actions**, so there is no new privileged path.
- **Surface intents** are a small vocabulary that sits between protocol and action:
  - Switching: `cut`, `auto`, `take`, `preview(slot)`, `program(slot)`, `tbar(position 0..1)`, `ftb`, `transitionType(n)`.
  - Scenes and graphics: `scene(n)`, `graphicsRow(n)`, `qa(next|in|out)`.
  - Audio: `fader(strip, 0..1)`, `faderTouch(strip, bool)`, `mute(strip)`, `pfl(strip)`, `pan(strip, delta)`, `bank(±1)`.
  - Framing: `ptzDrive(camera, panSpeed, tiltSpeed)`, `ptzZoom(camera, speed)`, `ptzPreset(camera, n, recall|store)`, `ptzApply(camera)`.
- **Mapping profiles** are JSON files in the user data folder, one per device model. Each lists intents per control, with defaults shipped for every Build-tier device.
  - A profile is editable through a learn mode (§10).
  - Profiles live with the machine, not the show, because hardware belongs to the room.
- **Feedback.** The hub subscribes once to the state and meters streams in-process and fans them out to the adapters:
  - Tally LEDs come from `inputs[].tally`.
  - Fader positions come from `audioStrips[].faderDb`.
  - Lease lights come from `lease`.
  - Meters come from `/ws/meters`.
- **Hot plug and health.** Each device is in one of these states: `connected`, `not-recognised`, `wrong-mode` (for example a FIT left in its native mode), `firmware-unsupported`, `held-by-other-app` (for example ATEM Software Control has the Micro Panel), `blocked-by-lease`, or `disconnected`. The state shows in Settings → Control surfaces and as a status strip notice.

### 6.2 Identity: who a surface is

| Where the surface is | Identity | Lease |
|---|---|---|
| Plugged into the CVP machine (USB MIDI, HID, serial) | Local operator | Never blocked; outranks the remote lease (existing ruling) |
| On the CVP LAN and authenticated by the transport (VISCA, Raw Panel, Companion with token) | Local operator | Same |
| In a remote browser page (Web MIDI, Gamepad) | That signed-in person: `client {id, name, role}` | Normal remote rules: role-gated, lease for TD actions |
| Through the Remote Bridge at an operator's home | That signed-in person (the bridge signs in through the gateway) | Same as the browser |

**VISCA has no authentication.** A VISCA listener is off by default. When turned on, it binds either to loopback or to a chosen LAN interface plus an **allow-list of controller IPs**, the same model as the OSC trusted-network opt-in. Traffic from an address not on the list is dropped and counted, and the count shows in Settings.

### 6.3 Program safety for hardware

Hardware has no "are you sure" dialog, so the rules are explicit:

- **Framing.**
  - A box that is not on Program moves live (`glideMs` 0 for joystick drive, which tracks through the core glide).
  - A box that is on Program **stages** the move. The multiview shows a landing marker, and nothing changes on air until **Apply**. Apply is a mappable intent `ptzApply`, and the default VISCA profile maps it to a configurable preset button. Apply sends a 1000 ms glide.
  - An owner setting, "Joystick moves Program boxes live", lets a TD who wants direct control turn staging off for their machine. It is off by default.
- **T-bar.**
  - The hardware position is the truth. If the bar is mid-travel when a surface connects, nothing happens until it crosses 0 or 1 first; this is pickup.
  - A `transport.cut` or `auto` from elsewhere while the bar is mid-travel snaps the transition to complete. The bar must return to an end before it drives again, and an LED shows "pull back".
- **Faders.**
  - Motor faders follow CVP. While a fader is **touched** (MCU touch notes), incoming feedback for that strip is held so the motor doesn't fight the hand.
  - Non-motor faders use **pickup**: a move takes effect only after the physical position crosses the current level. Jump mode is an option per profile.
- **Remote callers** never reach `mon`: a remote PFL press drives `rmon` (#1475 rules).

## 7. Box PTZ: CVP as virtual VISCA cameras

### 7.1 Model

- CVP exposes up to **16 virtual cameras**, matching the 16 Show Inputs.
- **Virtual camera N is bound to a target.** The default target is **source slot N in the scene the TD is working on**:
  - The scene on **Preview** if the source is in it.
  - Otherwise the scene on **Program**, in which case staging rules apply (§6.3).
  - If the source isn't in either, the camera replies but does nothing, and the controller's tally or status shows the camera as idle.
- The default `scope` is `scene`, per the ruling. An owner toggle switches it to "all scenes" (`scope: source`).
- A camera can instead be **pinned** to a specific `sceneId + routeIndex` in Settings, for shows with fixed multibox layouts.

### 7.2 Mapping VISCA to framing

- **Pan/tilt drive** (`81 01 06 01 VV WW 0p 0q FF`):
  - Speed 1–24 maps through an ease curve to a velocity in offset units per second. The default top speed crosses the full range in about 1.5 s.
  - The hub integrates velocity at 60 Hz and sends `scene.route.framing.set` with `glideMs: 0` in-process. The core glide smooths it.
  - Stop (`03`) ends the drive. The core's critically damped glide gives the ease-out, so a release never stops dead.
- **Zoom** (`81 01 04 07 2p/3p FF`): speed 0–7 maps to a scale rate, clamped to 1..4. Zoom is centred on the current framing centre, not the box centre, so a tight shot stays on the face.
- **Presets** (`81 01 04 3F 0p qq FF`):
  - Store saves `{scale, offsetX, offsetY}` per camera and target into the show file.
  - Recall glides to it over 600 ms, or stages it if the box is on Program.
  - Presets 0–15 are user presets. Preset button **Apply** is configurable; the default is the controller's preset 99 if it has one, otherwise a mapped button.
- **Inquiries:**
  - Power replies "on".
  - Zoom position comes from the scale, mapped to 0x0000–0x4000.
  - Pan/tilt position comes from the offsets, mapped to the Sony ranges.
  - Version replies with a fixed CVP model ID.
  - ACK and completion follow Sony framing; completion for a preset recall is sent when the glide lands.
  - Sequence numbers and `RESET` are honoured. Bad sequence and bad type return the documented error replies.

### 7.3 Addressing: ports and IPs

- **Default:** one IP, many ports. Camera N listens on UDP `52380 + N`, so camera 1 is 52381. This works with controllers that have a per-camera port field (PTZOptics SuperJoy, BirdDog Keyboard).
- **Sony RM-IP500 and SKAARHOJ** assume port 52381. For those, Settings can bind each camera to its **own IP**: the operator adds extra IPv4 addresses to the network adapter, and CVP binds camera N to address N on 52381. CVP checks the addresses exist and shows "address not on this machine" if not. CVP never changes OS network settings itself.
- Replies always go out **from the port the camera listens on**. SKAARHOJ breaks on random source ports.
- **Later:** PTZOptics raw VISCA (UDP 1259 / TCP 5678) and the Panasonic AW HTTP protocol, using the same virtual cameras with a second listener per dialect.

### 7.4 Tally to the controller

VISCA has no tally. Controllers that show tally get it from their own camera tally settings. CVP adds what it can:

- The multiview draws a framing marker on any box whose camera is being driven.
- The Settings page shows which controller IP last drove each camera.

## 8. Switcher panels

### 8.1 ATEM Micro Panel: Build

- **Phase A:** works through Companion today (Companion ≥ 3.4 drives it as a surface). We ship a **CVP page layout preset** in our Companion module that maps it to CVP: 1–8 preview and program rows, cut and auto, T-bar, FTB, and transition types. The T-bar goes through Companion as a variable to `transport.tbar.set` (§11).
- **Phase B:** a native HID adapter in the hub, ported from the MIT `node-blackmagic-controller` button and LED map, so it works without Companion.
  - If ATEM Software Control is running, the device shows `held-by-other-app` and CVP does nothing, because both would act on each press.

### 8.2 ATEM Advanced / Broadcast panels: spike, gated

- A spike proves whether a real 1 M/E Advanced Panel will connect to a CVP-side ATEM switcher emulator on UDP 9910. It is built from public open-source protocol work (§8.5), not the Blackmagic SDK.
- **Exit criteria for shipping:**
  1. It is tested on real panels at two firmware versions.
  2. Supported firmware versions are pinned, and anything else shows `firmware-unsupported`.
  3. Fixture tests replay recorded panel sessions.
- If any of these fails, the answer to customers is "use a SKAARHOJ panel", which has official support.

### 8.3 TriCaster panels

- **TC1SP (USB serial):** a spike in the "community" tier, behind an advanced setting. It is based on the MIT `tricaster-surface-to-vmix` message map, with learn mode filling gaps such as AUTO and the last button groups.
  - It ships once a real panel is in hand and has passed.
  - It is labelled "not affiliated with Vizrt".
- **Mini CS, 2-Stripe, 4-Stripe, Flex:** not supported. No public open-source protocol work exists for them, and the owner ruled not to approach Vizrt for now (§13). They move to a spike when either a public implementation appears or the owner borrows a panel and we capture its traffic ourselves (§8.6).

### 8.5 Using public reverse-engineering work (owner ruling 2026-12-20)

We build from public open-source protocol work, not vendor SDKs. No Blackmagic or Vizrt SDK is downloaded or accepted, so their SDK terms never bind us. The rules:

- **Permissive licences (MIT, BSD, Apache 2.0):** code may be ported, with the copyright notice kept in the source file and listed in the third-party notices. Examples: Swift-Atem, pyAtemSim, `node-blackmagic-controller`, `atem-connection`, `tricaster-surface-to-vmix`.
- **Copyleft (GPL, LGPL):** protocol facts from their docs may be used, but their code is never copied into CVP. Examples: openswitcher/pyatem docs (LGPLv3), LibAtem (LGPLv3).
- Each adapter's header lists which public sources it was built from.
- Product names are used only to say what hardware works ("works with ATEM Micro Panel"), never in CVP's own names or logos, and with the "not affiliated" line.

### 8.6 Capturing a borrowed panel (owner plan, 2026-12-20)

The owner plans to borrow panels and have us reverse-engineer them. Each borrowed panel gets one capture session, so the recordings must be complete:

- **Record the basics:** panel model, firmware version, and the host software version it was paired with.
- **USB panels (ATEM Micro Panel, TC1SP, Mini CS):** USBPcap with Wireshark on Windows, while every button, the T-bar end to end, and each LED state are exercised from the vendor software.
- **Network panels (ATEM Advanced, 2-Stripe, 4-Stripe, Flex):** Wireshark on the panel's link while it pairs with the real switcher or vendor app. If no real switcher is available, record the panel's discovery and handshake against our emulator.
- Captures are saved under `contracts/surfaces/captures/<vendor>-<model>-<firmware>/` and replayed as fixture tests, so the panel can go back and the adapter stays testable.

### 8.4 SKAARHOJ: Build

- CVP connects as a **Raw Panel client** to the panel's TCP 9923, the same way KAIROS and Softron do.
- Panels are found with mDNS or entered by hand.
- CVP uses the v2 JSON encoding. Button LEDs, OLED labels and the T-bar are driven from the state stream.
- This is the recommended answer for "a real 1 M/E-style panel".

## 9. Companion upgrade

The existing module stays; it is the widest door to hardware.

- Move feedback to `/ws/v2`.
- Add feedbacks:
  - Input tally per slot (closes #1445).
  - Lease held by me, by someone else, or free.
  - Transition type.
  - Strip mute and PFL per strip.
  - Box on Program per framing camera.
- Add variables: strip fader dB, strip names, tally lists, transition progress and T-bar position.
- Ship presets for Stream Deck XL / MK.2 (a TD page and an A1 mute page) and the ATEM Micro Panel layout (§8.1).
- Companion stays **local** under the existing ruling.
- Companion Satellite is LAN/VPN-only and has no authentication, so it is not used for remote operators. Remote operators use the Remote Bridge (§12).

## 10. Audio: Mackie Control adapter

- **Transport:** OS MIDI.
  - Windows: Windows MIDI Services when present, otherwise WinMM.
  - Mac: CoreMIDI.
  - Remote: the A1 page through Web MIDI, on Chrome or Edge; there's a separate SysEx permission prompt since Chrome 124.
  - The protocol code is shared: TypeScript for the browser and C#/Swift ports for the shell. All three are checked against the **same byte-vector fixtures** in `contracts/surfaces/mcu.vectors.json`.
- **Handshake and identity:** device IDs `14` (MCU) and `15` (extender). The hub detects HUI (`05`) and reports `wrong-mode` with "switch the controller to Mackie Control". HUI support can follow if an owner's device needs it.
- **Faders:**
  - 14-bit pitch bend maps to dB on a console law: unity at 75 % travel, +10 dB at the top, -60 dB at the bottom, -∞ below the last 2 %.
  - **The API range must widen** from ±24 to -∞..+10 to match the web A1 page and the hardware (§11).
  - Touch notes `68`–`70` hold feedback while touched (§6.3).
  - Channel 8 is the master (Program bus) fader.
- **Buttons:** MUTE → `mute`, SOLO → **PFL** (to `mon` if local, `rmon` if remote), SELECT → focus the strip on the A1 page or in the app.
  - REC is unassigned by default and mappable.
- **V-pots:** pan by default. Pushing a V-pot resets pan to centre.
- **Scribble strips:** strip name on the top line and fader dB on the bottom. On the X-Touch, the colour shows strip state (muted red, PFL yellow, locked share audio grey).
- **Meters:** channel pressure per strip from `/ws/meters` peak, sent at 25 Hz once #1475 lands and at 4 Hz until then. Devices without meters ignore it.
- **Banking:**
  - Strips page in banks of 8 (more with extenders: each extender is its own MIDI port with ID `15`, and banks cover all connected units).
  - Bank and channel buttons move the bank.
  - Order follows the A1 page strip order.
  - Locked strips (share audio) show but cannot be moved.
- **Generic MIDI learn** covers plain-MIDI devices (X-Touch Compact standard mode, nanoKONTROL, Switchblade VMC8):
  - Click a control in Settings, move the hardware, and the binding is saved.
  - Faders get pickup.
  - LED feedback only works on notes and CCs that the device echoes.

## 11. Core and API changes this needs

1. **`transport.tbar.set {position 0..1}`** with an engine manual-transition mode.
   - It drives the current transition type by position instead of time.
   - Completing at 1 swaps Preview and Program, the same as `take`. Returning to 0 aborts.
   - Smart move uses the position as its progress.
   - State gets `transition.position`.
   - Pickup and "pull back" rules are in §6.3.
   - This is the largest piece of new engine work here and needs its own plan with output-identity tests under the release gate.
2. **`audio.strip.set` fader range** widens to -∞..+10 dB (with -∞ meaning off), matching the A1 page and console law.
3. **Framing presets** gain storage in the show file, plus `scene.route.framing.preset.store` and `.recall`.
4. **In-process control session for the hub:** the same `ControlSession` used by HTTP and OSC, with a `surface` tag on each command for the audit log. No new authority.
5. **Mac parity:** the Mac adapters land when the actions they drive stop being blocked under RMT (cut, auto, `input.*`, lease). Until then, Mac shows the devices as `connected` with "switching not yet on Mac" for those controls. `control.platforms.json` gains entries for the new actions.

## 12. Remote Bridge

- **Who it's for:** a remote TD or A1 with hardware that a browser cannot reach: VISCA joysticks, SKAARHOJ panels and serial panels. Web MIDI and the Gamepad API already cover MIDI controllers and USB joysticks in Chrome and Edge.
- **What it is:**
  - A small signed app for Windows and Mac. It signs in to remote.corevideo.io with the operator's own account, using the same Google sign-in and role.
  - It runs the **same Surface Hub adapters** and sends intents to CVP through the gateway as that person.
  - It is subject to role and lease rules like the browser pages.
- **Latency:** joystick drive sends at 30 Hz over the gateway WebSocket, and the core glide hides the round trip.
- **When:** last, after the local adapters are proven. It reuses their code, so the work is packaging, sign-in and the gateway route.

## 13. Phases

Each phase merges to main before the next starts. PRs are not stacked.

| Phase | Delivers | Depends on |
|---|---|---|
| **1** | Surface Hub, Settings → Control surfaces page, MCU adapter (local USB MIDI), fader-range API change, Companion feedback upgrade (closes #1445) | #1475 for 25 Hz meters and PFL (works at 4 Hz without it) |
| **2** | Virtual VISCA cameras, framing presets, staging and Apply on the multiview | — |
| **3** | A1 page Web MIDI MCU (remote), generic MIDI learn, TD page Web MIDI learn | 1 |
| **4** | `transport.tbar.set` engine manual transition; ATEM Micro Panel via the Companion preset, then the native HID adapter | — |
| **5** | SKAARHOJ Raw Panel client | 4 for the T-bar |
| **6** | Remote Bridge app | 1–5 |
| **Spike S1** | ATEM Advanced Panel emulator feasibility on a real panel | A panel bought or borrowed (not yet) |
| **Spike S2** | TriCaster TC1SP serial | A panel bought or borrowed (not yet) |
| **Later** | Panasonic AW HTTP and PTZOptics raw VISCA dialects; HUI mode | Demand |

**Testing**

- Every adapter has byte-vector fixtures (recorded or spec-derived) replayed in unit tests on Windows, Mac and the browser.
- A virtual MIDI loopback test drives the MCU adapter end to end against a running shell.
- A VISCA test client in `tools/` drives a camera through every command and inquiry.
- **Owner ruling: emulators only.** No real devices are on hand, so acceptance is fixtures plus emulators: virtual MIDI ports for MCU, the VISCA test client, and Companion's emulator surface. Release notes and the Settings page label hardware support "tested with emulators, not yet with real devices" until a real device has passed.

**Owner rulings (2026-12-19)**

1. **Start timing.** Spec only until #1475 merges; then code starts on fresh branches from main, one phase at a time. Other agents are working on CoreVideo Pro, so each phase checks open PRs for overlapping files before branching.
2. **First phase.** Audio first (phase 1 as listed).
3. **Program PTZ.** Stage until Apply, as in §6.3.
4. **Hardware.** None on hand; acceptance uses emulators only (see Testing).
5. **Spikes S1 and S2.** Kept; they run when a panel is bought or borrowed. Not scheduled until then.
6. **Vizrt.** Not now. Networked TriCaster panels stay unsupported; revisit if customers ask.

7. **No vendor SDKs (2026-12-20).** Panel support is built from public open-source reverse-engineering work under the licence rules in §8.5; no separate legal read is needed.

## 14. Sources

**Mackie Control and MIDI**
- Logic Control MIDI implementation (Mackie Control spec): https://www.fullcompass.com/common/files/4705-LogicControlManual.pdf
- MCU protocol notes: https://github.com/NicoG60/TouchMCU/blob/main/doc/mackie_control_protocol.md
- X-Touch modes: https://www.sweetwater.com/sweetcare/articles/x-touch-getting-started/
- Waves FIT Mackie/HUI: https://www.sounddevices.com/guides/waves-fit/, https://www.production-expert.com/production-expert-1/waves-fit-emotion-controller-now-supports-hui-for-pro-tools-logic-pro-and-more
- FaderPort modes: https://support.presonus.com/hc/en-us/articles/217070166
- Browser support: Web MIDI permission prompt https://developer.chrome.com/blog/web-midi-permission-prompt; caniuse https://caniuse.com/midi and https://caniuse.com/webhid

**VISCA and PTZ controllers**
- VISCA over IP: https://birddog.tv/x1-series-visca-over-ip-commands/, https://codeblog.jonskeet.uk/2023/11/25/variations-in-the-visca-protocol/
- PTZOptics SuperJoy networking: https://docs.ptzoptics.com/docs/controllers/superjoy/networking
- SKAARHOJ PTZ (source-port note): https://www.adorama.com/col/productManuals/SKPTZPROJV1.pdf
- Sony RM-IP500: https://pro.sony/ue_US/pdf/products/network-camera-accessories/rm-ip500
- Panasonic AW interface: https://eww.pass.panasonic.co.jp/pro-av/support/content/guide/DEF/UE150/AW-UE150HE145_InterfaceSpecification_E.pdf
- VISCA camera emulator precedent: https://github.com/quartzo/webcam-visca-ip

**ATEM panels**
- Micro Panel in Companion: https://companion.free/user-guide/v4.2/surfaces/blackmagic-controllers
- `node-blackmagic-controller`: https://github.com/Julusian/node-blackmagic-controller
- ATEM UDP protocol: https://docs.openswitcher.org/udptransport.html
- Switcher-side emulators: https://github.com/Dev1an/Swift-Atem, https://github.com/jonknoll/pyAtemSim
- ATEM SDK scope: https://www.blackmagicdesign.com/developer/products/atem/sdk-and-software

**TriCaster panels and vMix**
- TC1SP to vMix: https://github.com/Tillihusky/tricaster-surface-to-vmix
- Vizrt panel utility: https://www.vizrt.com/wp-content/uploads/2024/01/VizRemoteControlSurfaceApp-UserGuide.pdf
- vMix and TriCaster panels: https://forums.vmix.com/posts/m57786-vMix-and-TriCaster-hardware-control-panel
- vMix controller options: https://m.vmix.com/help29/ControllerOptions.html

**SKAARHOJ and Companion**
- SKAARHOJ Raw Panel: https://www.skaarhoj.com/raw-panel, https://docs.skaarhoj.com/4_system-management/remote-panels.html
- Companion Satellite: https://companion.free/for-developers/Satellite-API
