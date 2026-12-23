# Audio return: mix-minus sends, the Zoom feed and a CVP virtual microphone (#1538)

Status: design, approved by the owner 2026-12-23 (all §8 recommendations accepted). Owner request 2026-12-23. Recon on origin/main `2d36fcbc2`.

## 1. Intent

Send CVP's show (picture and sound) into another meeting, and bring that meeting's sound back into
the show, without the far side hearing itself. The usual case is a second Zoom meeting, for example
a sponsor room or a partner show taking CVP's Program.

## 2. Owner rulings (2026-12-23)

- **Quality standard decides the route.** Pick what CVP controls end to end over a third-party
  virtual cable. A virtual audio cable adds a second clock, unmeasured buffering and silent failures.
  Those are against the low-latency and no-brittle-paths rules.
- **Order:** mix-minus sends first, because every route needs them. Then the Zoom feed (CVP joins the
  second meeting itself). A signed CVP virtual microphone comes last, for apps that are not Zoom.

## 3. What exists today

- **Routing matrix.** Each strip sends post-strip into named stereo buses at its own gain
  (`native/src/modules/AudioDsp.h:609-622`, `syncAudioRoutingMatrix` at `MediaCore.cpp:3771`). The
  allowed buses are `master, pgm-l, pgm-r, iso-1..8, mon, stream, aux-1, aux-2, bus-*`
  (`isAudioRoutingBus`, `MediaCore.cpp:3759-3767`).
- **Bus-to-bus sends.** Only `aux-*`/`bus-*` buses can feed another bus, and only into
  `master/pgm-l/pgm-r/stream/mon`. This keeps the graph acyclic (`MediaCore.cpp:3890-3918`).
- **No mix-minus.** No N-1 bus exists, and `aux-1`/`aux-2` reach no output.
- **Device inputs.** A Windows device can be an input with its own A1 strip
  (`WasapiAudioCaptureSourceAdapter.cpp`, kinds `wasapi-input` and `loopback`).
- **Sending into a meeting.** The only real PCM CVP sends is the operator's mic over talkback
  (`TalkbackSdkWin::SendAudio`, 48 kHz mono, paced 20 ms, `comms/tx_pacer.h`). The private-comms mic is
  installed and never fed (`engine-comms.cpp:61-79`). No raw video is sent into a meeting
  (`setExternalVideoSource` is unused).
- **One engine per core.** `MediaCore` holds one `ZoomEngineRuntime`, "created once, never reset"
  (`MediaCore.h:240`, `:1469`). The SDK is one participant per process (`comms-talkback.md:12-17`).
  Joining with an account that is already in a meeting fails with `account-busy-elsewhere`
  (`end-other-meeting.h`).
- **The virtual camera carries no audio.** It is 1080p60 NV12 paced by the DLL
  (`docs/reference/virtual-camera.md`). The audio return was listed as a later epic in
  `audio-overhaul-spec.md` §8, and "V5 virtual microphone" is OUT for beta (`beta-plan.md:156`).
- **The SDK can send what we need.** `IZoomSDKAudioRawDataSender::send` takes 16-bit stereo at
  48 kHz. `IZoomSDKVideoSource` / `IZoomSDKVideoSender::sendVideoFrame` takes I420 frames
  (`native-core/zoom-runtime/windows/x64/h/rawdata/`).

## 4. Goals

1. **Return sends.** Up to 4 return buses (`ret-1..ret-4`). Each one is Program minus the strips
   the operator excludes. The return input of a feed is excluded automatically.
2. **Audio device output.** Any return bus can go to a Windows audio device (a hardware interface or
   a codec line). CVP paces it and corrects drift, and the counters can be seen.
3. **The Zoom feed.** A second CVP engine joins meeting B. It sends Program video and a return bus as
   its camera and mic, and brings B's sound back as a Show Input with its own A1 strip.
4. **Later, a CVP virtual microphone** ("CoreVideo Pro Program"), paired with the virtual camera
   for any app. It gets its own spec.

## 5. Non-goals

- Taking meeting B's guests' video into the show (it could be a later Show Input kind).
- More than one Zoom feed at once (the design allows it; phase 2 ships one).
- Mac in phases 1 and 2. The Mac lane follows the parity programme.
- Changing the talkback files, which must stay byte-identical with CoreVideo Edge.
- A VB-Cable or other third-party virtual cable as a supported route. A user may still pick one as
  an audio device output, but it is not quality-assured and acceptance never uses one.

## 6. Design

### 6.1 Return buses (phase 1)

- **New buses** `ret-1..ret-4` in the routing matrix. A return bus never sends into another bus and
  never receives from one, so the graph stays acyclic and needs no new cycle check.
- **Program-minus mode (the default).** Each strip's send into `ret-N` mirrors that strip's live
  `master` send (gain, mute, fader), except the strips in the return's exclude list. Built in
  `runAudioOutputWork` in the same tick as `master`, from the same post-strip PCM, so a return is
  never a tick behind Program.
- **Manual mode.** The operator sets each crosspoint, as on an aux.
- **Master processing.** The return's sum goes through a copy of the Program master chain settings
  (the same limiter and loudness target), so the far side hears Program's level. Builder decision:
  share the settings, run its own state.
- **A1.** Returns appear as a Returns group with a meter, a mute, a level and the exclude list. A1
  shows LUFS and dBTP on each return like Program.
- **State and remote.** `state.audioRoutingMatrix` lists the returns, and the remote A1 page
  meters them. Remote editing of returns is a later step under the existing `audio.*` lease rules.

### 6.2 Audio device output (phase 1)

- **Path.** WASAPI render, event-driven, 48 kHz float, exclusive mode when the device allows it,
  otherwise shared. It runs on its own thread, fed from a ring the audio worker writes once per
  tick. It never runs on the render thread or under `coreMutex`.
- **Clocking.** CVP's audio clock is the master. An adaptive resampler holds the ring at its target
  fill against the device clock.
- **Counters.** Underruns, overruns, drift (ppm) and resample correction, in `perf.log` and state.
  A device that disappears turns the output red and retries, and never blocks the audio worker.
- **UI.** An Outputs page row: return bus, device, on/off, status, latency in ms.

### 6.3 The Zoom feed (phase 2)

- **A second engine instance.** `MediaCore` gets a second `ZoomEngineRuntime` slot, the feed engine.
  It is a separate `corevideo-zoom-engine` process with its own `--ipc-token`, SHM and socket names.
  The main meeting's engine is untouched, and a feed engine crash never touches it.
- **Identity.** The feed must not use the operator's Zoom account, or the join hits
  `account-busy-elsewhere` (owner question 1).
- **Video out.** The Program tap converts to I420 off the render thread (the same rule as the
  virtual camera readback). The SDK takes the frames through `setExternalVideoSource` /
  `sendVideoFrame`. The target is 1080p30, falling to whatever `onInitialize` suggests, with the
  resolution Zoom accepts shown in state.
- **Audio out.** A return bus (default: a new Program-minus return) is sent as 48 kHz stereo through
  an `IZoomSDKVirtualAudioMicEvent` on the feed engine. It is paced by a new 20 ms absolute pacer in
  `feed/`, copied from the talkback pacer pattern without editing the comms files. Zoom's audio
  processing is turned down for this mic: original sound, stereo and high fidelity where the SDK
  allows. The builder confirms the calls.
- **Audio back.** The feed engine subscribes to meeting B's mixed audio, which excludes its own
  send. That arrives as a new Show Input kind "Zoom feed" with its own A1 strip, and is added
  automatically to the exclude list of the return that feeds B.
- **Lip-sync.** Video and audio both come from the same Program tick timestamps. Acceptance measures
  sync in meeting B.
- **UI.** An Outputs page row "Zoom feed": meeting link, display name, return bus, Join / Leave,
  status, sending resolution and the A1 strip for the return input.
- **Remote.** `state.zoomFeed` (status, resolution, counters). Join and Leave stay local only in
  phase 2.

### 6.4 CVP virtual microphone (phase 3, own spec)

- **Purpose.** "CoreVideo Pro Program" as a mic for any app, paired with the virtual camera and fed
  from a return bus, paced by CVP like the camera.
- **Windows.** As far as recon shows, Windows has no user-mode virtual audio endpoint like
  `MFCreateVirtualCamera`. That means a kernel audio driver, Microsoft attestation signing, an EV
  certificate and installer work. To be confirmed in that spec.
- **Mac.** A Core Audio AudioServerPlugIn, user space, signed and notarized.

## 7. Acceptance

**Phase 1**
- **Test-tone proof.** A 1 kHz tone on strip A and 440 Hz on strip B, with B excluded from `ret-1`.
  `ret-1` has A at Program's level and no B (at or below -90 dBFS). Program has both. Runs as a
  unit test plus the integration tone chain.
- **Live device output.** 60 minutes into a hardware interface with 0 underruns. Drift is
  corrected and logged. The latency is measured and recorded.
- **Outputs drill.** Zero lost frames with a return device output running.

**Phase 2 (live)**
- **The feed in meeting B.** CVP is in meeting A with bots, and the feed joins meeting B. A guest in
  B sees Program and hears Program.
- **Mix-minus.** A guest speaking in B is heard on CVP's Zoom feed strip and in Program. B's
  recording has no delayed copy of that guest.
- **Lip-sync.** A flash-beep clip played on Program measures between -60 and +40 ms in meeting B's
  recording (EBU R37).
- **Soak.** 60 minutes with no audio send gaps (pacer counters) and no change to the main meeting's
  wall. Main-engine CPU is recorded with and without the feed.
- **Main-meeting outputs drill.** Zero lost frames while the feed runs.
- **Isolation.** Killing the feed engine process mid-show leaves the main meeting and Program
  running. The feed row goes red.

## 8. Owner rulings (2026-12-23, recommendations accepted)

1. **Feed identity.** (a) Join meeting B as a guest with a display name (no login, needs meetings
   that allow it), or (b) sign the feed in to a second Zoom account. Ruled: (a) as the default,
   with (b) offered for meetings that require sign-in.
2. **How many returns.** Ruled: 4.
3. **Default feed video.** Ruled: 1080p30 with a fall back to what Zoom accepts, rather than
   720p30 every time.
4. **Default return mode.** Ruled: Program-minus.

## 9. Left to the builder

- Ring sizes, resampler choice and exclusive versus shared fallback order.
- The exact SDK calls for original sound and stereo on the feed mic.
- Whether the I420 conversion shares the NDI or virtual camera readback.

## 10. Approaches considered

- **Device picker plus a third-party virtual cable.** Cheapest, but it fails the quality standard
  (§2). The device output stays for hardware.
- **Virtual microphone first.** Works in any app, but driver signing is the longest path, and the
  Zoom case is better served by the SDK.
- **Zoom feed through the SDK (chosen for Zoom).** CVP owns the clock and the mix-minus end to end.
  It needs a second engine process and works only for Zoom.
