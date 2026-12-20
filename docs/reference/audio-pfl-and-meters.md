# Pre-fader listen, the remote monitor bus and the fast meters channel (remote A1)

Engine support for the CVP Remote A1 page:

- a **pre-fader listen (PFL)** that changes only a monitor, never a program bus;
- a **separate remote monitor bus, `rmon`**, driven only by remote clients (owner ruling
  2026-12-19); the local operator's monitor is never changed by a remote action;
- **per-strip loudness meters** published by the core at about 26 Hz on their own channel.

The remote protocol side (`audio.monitor.source.set`, `state.audioMonitor`, `state.remoteMonitor`,
`/ws/meters`) is in `remote-control-api.md`.

Code: `native/src/modules/AudioStripMeter.h` (the meter DSP), `native/src/core/AudioMeterFrame.h`
(frame types, `kRemoteMonitorBusId`), `native/src/core/AudioMeterBoard.h` (per-tick accumulation
and the frame the pump takes), `MediaCore::runAudioOutputWork` (the taps, PFL feeds, `rmon`,
metering), `modules::mixRoutedBuses` (`outPostFaderStrips`), `rpc/JsonRpcServer.cpp`
(`audioMeterFrameJson`, the meter pump thread); shell `CoreProtocolParser.TryParseAudioMetersEvent`,
`Services/AudioMeterFeed.cs`, `IControlClientAwareSurface`, `StudioControlSurface`,
`StudioViewModel.RemoteControl.cs`. Tests: `native/tests/AudioPflMeterTest.cpp`,
`AudioMeterFeedTests`, `RemoteControlRulesTests`, `MediaCoreCommandBuilderTests`,
`RemoteProtocolTests.ClientAwareSurfaceReceivesTheRequestingClient`.

## PFL tap point: PRE-processing (owner ruling 2026-12-19)

PFL plays each routed source's **pre-strip PCM**, and the strip meters' `input*` fields read the
same signal:

- after the bus-rate resample, the guest A/V sync trim and the `media` pre-sum (clips without their
  own strip are summed into the `media` strip's source first);
- **before** the channel strip: before the fader, pan, mute, solo, noise suppression and the insert
  chain (gate / EQ / compressor / limiter / VST).

So PFL is pre-fader **and pre-processing**: the A1 hears the source as it arrives, not as the
channel's EQ / dynamics / plugins shape it. Broadcast consoles usually tap PFL after the input
processing; this engine runs the fader before its stateful inserts, and moving the inserts ahead of
the fader would change the Program sound, so the owner kept the pre-processing tap. **Remote A1 UI
note:** label the PFL control "pre-fader, before processing" (or "source PFL") so nobody expects to
hear the channel's EQ or compression in it. There is no trim stage (`trimDb` is refused).

The feed is stereo as the source sits on a bus at centre pan: mono duplicated to both sides, wider
sources' first two channels (the `mixRoutedBuses` rule), unity gain. A PFL source with no PCM this
tick (absent, or a Zoom stream gated between talk bursts) is **silence**, never a fallback to
Program (flipping the listener between two signals tick by tick would be worse than honest silence).

## Two monitors

| | local monitor | remote monitor bus `rmon` |
|---|---|---|
| Who drives it | the local operator: the Audio page's Listen, local Solo, and `audio.monitor.source.set` **without** a remote `client` | only `audio.monitor.source.set` **with** a remote `client` (the gateway, a remote page) |
| Routing sync fields | `monitorBusId`, `monitorPflSourceId` | `remoteMonitorBusId`, `remoteMonitorPflSourceId` |
| `pgm` | the `mon` bus | the `master` (program) bus |
| A bus id | that bus | that bus (silence on rmon while it carries nothing) |
| `pfl:<id>` | the source pre-fader, on the local monitor output only | the source pre-fader, as rmon |
| Where it goes | the CVP machine's monitor device | the read-only tap `audioBusTapPcm("rmon")` (`kRemoteMonitorBusId`): the WebRTC monitor-audio Opus track reads it, 48 kHz interleaved stereo float, one 20 ms block per audio tick, exactly like `mon` |
| State | `state.audioMonitor {source, volumeDb}` | `state.remoteMonitor {busId: "rmon", source, pflSourceId, pflLive}` |

- `rmon` is built after every program bus is final, and only while it is used (a remote client
  picked a monitor source, or the WHIP monitor-audio track is enabled), and is written **only** into
  its own slot of the bus map. `isAudioRoutingBus` excludes it, so no send can target it. It is not
  a routed bus: it never appears in `routedAudioBusIds()` or the snapshot's bus taps. It is metered.
- One PFL per monitor by construction (one field each); a new id replaces the old one. A PFL keeps
  that monitor's bus selection, so `pgm` or a bus id later replaces both.
- A local PFL (set by OSC / Companion, LAN Companion included) shows on the Audio page as an amber
  `PFL: <source>` banner with **Clear** (`IsLocalPflActive`, `ClearLocalPfl`), in a row shared by the
  SHOW, ROUTING and SETUP modes. Picking a Listen
  bus on the page also ends it (`AudioRoutingMatrix.ListeningChanged`).
- A PFL (local or remote) whose strip has left the mixer for 2 s (`PflPresenceGuard`; rows churn
  during rebuilds) is cleared, so that monitor falls back to its selected bus, with a `WARNING`
  line in launch.log. Checked on every meter frame.
- `state.remoteMonitor.pflLive` pushes state when it changes and has held for 250 ms
  (`PflLiveDebouncer`), never once per Zoom talk-burst flap; losing the PFL is reported at once.
  It is keyed by the PFL source (after a move from A to B, A's value is withdrawn and B is null
  until its own value settles), and it is null while no meter frame flows and after a new core
  (`AudioMeterFeed.Cleared`, `RemotePflLiveRule`). Frames that stop WITHOUT a restart (a hung core)
  are noticed by a 250 ms timer (`AudioMeterFeed.CheckStale`, `WentStale`, 500 ms): pflLive goes
  null with a state push, and the meter revision moves so `/ws/meters` sends the fallback frame.
  One lock guards the pflLive state (`RemotePflLiveTracker`): frames, resets and reads come from
  three threads.
- The monitor selections are applied before the routing sync's hold-last guard, so a transient
  empty matrix never drops a listen / PFL / rmon change. PFL and strip meters resolve a source to
  its strip exactly as the mix does (a media clip with its own send is the `media` strip).
- Local Solo is unchanged (solo-in-place: it restricts the whole mix, Program included). The remote
  path never uses it.
- Proof: `AudioPfl.PflChangesOnlyTheMonitorOutputEveryBusIsByteIdentical` (local PFL: every bus
  byte-identical) and `AudioRemoteMonitor.RemotePflChangesOnlyRmonMonAndTheLocalMonitorAreUntouched`
  (remote PFL: every program bus, `mon` and the local monitor output byte-identical; only rmon
  changes).

## Meters

`AudioStripMeter` per metered strip (only strips with a fader when a console is synced) and per bus:

- Strips are **POST-fader** (owner ruling 2026-12-19: what each channel contributes), exactly the
  stereo that fed the crosspoint sends (after fader, pan, mute, solo, inserts), moved out of
  `mixRoutedBuses` after the sends were summed. A muted or solo-excluded strip contributed silence
  and meters the floor. The snapshot fallback is post-fader too, so the meaning never flips.
- `inputPeakDbfs`, `inputRmsDbfs` (strips only): the **pre-fader** input, the signal PFL plays.
  Peak and RMS only (cheap); null on the snapshot fallback.
- `peakDbfs`, `rmsDbfs`: sample peak and RMS over exactly the audio since the previous frame.
- `lufsM` (400 ms) and `lufsS` (3 s), ITU-R BS.1770-4 / EBU Tech 3341: continuous K-weighting,
  energy summed in 10 ms sub-blocks, windows slide in 10 ms steps. Null until the window has been
  filled once. Digital silence is the floor (-120), a measurement.
- `truePeakDbfs`: 4x oversampled with the master meter's 32-tap Hann windowed-sinc polyphase
  kernel (`AudioMastering.h`), streaming across blocks. Max over the window.
- Buses: every bus has peak and RMS (`rmon` included); `master` also has M, S, true peak and `lufsI`
  (the program integrated meter, null before its first 400 ms block); an all-muted routed console's
  master is digital silence and is measured: the program meter is fed that silence, so peak, RMS
  and LUFS M/S fall to the floor like a muted strip's (never null, never the last loud value). Other buses' LUFS and true peak are null.
- A strip that stops delivering PCM is metered as silence and dropped after 5 s.
- Values on the wire are quantized to 1/64 dB. Ballistics and peak hold are a UI concern.

## Memory

- A full strip meter (`AudioStripMeter`: BS.1770 M/S rings at sample resolution, about 1.3 MB) is
  used only by strips. Level-only buses, pre-fader inputs and the master (whose loudness the
  program meter supplies) use `AudioLevelMeter`, which allocates nothing. Strip meters keep no
  integrated-loudness block history (`Bs1770IntegratedMeter(rate, trackIntegrated=false)`).
- Full meters come from a pool. `sync-participant-audio-mix` reserves, on the command thread,
  `max(strips, meters in use) + 2` (`AudioMeterBoard::reserveStripMeters`): meters held by strips
  awaiting their 5 s prune count, so a strip replaced within that window still finds one, and the
  20 ms audio worker allocates none;
  a strip pruned after 5 s of absence returns its meter to the pool and a returning strip reuses it
  (reset, no reallocation). The worker allocates only when it meters more strips than the console
  declared (a headless caller), counted in `workerAllocations()`.
- 16 strips: about 21 MB of loudness rings, allocated once.

## Transport

- The audio worker (50 Hz) folds each tick into the board's pending frame under the board's own
  mutex (a merge, no DSP). A dedicated pump thread in `JsonRpcServer::run` takes it every
  `kAudioMeterFrameInterval` (38 ms, about 26 Hz) and writes
  `{type: "audio-meters", seq, ticks, windowMs, strips[], buses[], remoteMonitor: {busId, source, pflSourceId, pflLive}}`.
  It never takes `coreMutex` or `audioOutputMutex_`, and it never rides the snapshot.
- The event uses the resource lane under one fixed key: latest wins for a slow reader; a full lane
  drops the frame rather than waiting. A worker that has not ticked yields no frame.
- Shell: `MediaCoreSupervisor` parses it first on every stdout line (cheap string reject); the
  bridge's `AudioMeterFeed` keeps the last 16 frames. `/ws/meters` readers (25 Hz, not phase-locked
  to the core) merge every frame that arrived in the last 60 ms (peak and true peak max, RMS energy
  mean, LUFS and monitor state newest), so no frame's peak is skipped. Frames older than 500 ms read
  as nothing and the readers fall back to the snapshot (a hosted `EngineHost` core does not relay
  meter frames).

## Cost

`AudioStripMeter` is a thin window over the engine's own meters (review 2026-12-19: one
implementation): `Bs1770IntegratedMeter` for M/S, `StreamingTruePeakMeterState` for true peak.
The master is not metered twice: its loudness and true peak are the program meter's
(`programLufsMomentary_` / `ShortTerm_` / `Integrated_`, `programTruePeakTickLinear_`), only its
peak and RMS are measured here. Muted, solo-excluded and absent strips take a silence fast path
(`processSilence`: no filtering, the windows and the true-peak stream advance).

Measured 2026-12-19 (Release, this dev box, other agents' builds running):

- `AudioMeterCost.SixteenStripsFitComfortablyInTheAudioTick` (16 live stereo strips with full
  loudness, plus one more full meter standing in for a master, plus 15 level-only buses):
  **1.19 ms per 20 ms tick, 6.0 % of one core**. Almost all of it is the shared 4x true-peak
  detector (double precision, masked ring); the earlier private float kernel measured 0.95 ms. In
  the engine the master costs only its peak/RMS, so a real show is a little cheaper.
- `AudioMeterCost.SixteenMutedStripsAreCheap`: 16 muted strips (silence path + pre-fader input
  levels): **0.12 ms per tick**.

The tests fail above 4 ms and 0.5 ms per tick. A cheaper true peak, used by all meters at once,
would be the BS.1770 Annex 2 12-tap-per-phase FIR or a float/SIMD form of the shared detector.
