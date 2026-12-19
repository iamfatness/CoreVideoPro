# Pre-fader listen and the fast meters channel (remote A1)

Engine support for the CVP Remote A1 page: a pre-fader listen (PFL) that changes only what the
monitor output plays, and per-strip loudness meters published by the core at about 26 Hz on their
own channel. The remote protocol side (`audio.monitor.source.set`, `state.audioMonitor`,
`/ws/meters`) is in `remote-control-api.md`.

Code: `native/src/modules/AudioStripMeter.h` (the meter DSP), `native/src/core/AudioMeterBoard.h`
(per-tick accumulation and the frame the pump takes), `MediaCore::runAudioOutputWork` (the tap, the
PFL feed, metering), `rpc/JsonRpcServer.cpp` (`audioMeterFrameJson`, the meter pump thread), shell
`CoreProtocolParser.TryParseAudioMetersEvent`, `Services/AudioMeterFeed.cs`,
`StudioViewModel.RemoteControl.cs`. Tests: `native/tests/AudioPflMeterTest.cpp`,
`AudioMeterFeedTests`, `RemoteControlRulesTests`, `MediaCoreCommandBuilderTests`.

## Tap point

PFL and the strip meters read the same signal, each routed source's **pre-strip PCM**:

- after the bus-rate resample, the guest A/V sync trim and the `media` pre-sum (clips without
  their own strip are summed into the `media` strip's source first);
- before the channel strip: before the fader, pan, mute, solo, noise suppression and insert chain
  (gate / EQ / compressor / limiter / VST).

This is pre-fader **and pre-processing**. Broadcast PFL is usually post-input-processing. This
engine runs the fader before the strip's inserts (`mixRoutedBuses`: gain and pan, then the
chain), and the inserts carry state (envelopes, filters), so a post-processing pre-fader tap would
need a second copy of every stateful insert or a fader-after-inserts reorder. The reorder would
change the Program sound (gain into the compressor). Owner ruling pending (see below). There is no
trim stage (`trimDb` is refused).

The tap is stereo as the source sits on a bus at centre pan: mono is duplicated to both sides,
wider sources use their first two channels (the `mixRoutedBuses` rule). Unity gain.

## PFL behaviour

- One field, `monitorPflSourceId` on `sync-audio-routing-matrix` (beside `monitorBusId`), so
  **exactly one PFL at a time** by construction; a new id replaces the old one. Empty = none.
- While set, the monitor output renders `monitorPflFeedPcm_` instead of the listened bus or `mon`.
  Nothing else changes: no bus, send, strip, mute or solo. The feed is built after every bus is
  final and is never written into `routedBusPcm`, so Program, `pgm-l/r`, `stream`, `mon`, `aux-*`,
  `iso-*` (and therefore record, stream, ISO and every other consumer of those taps) are
  byte-identical with PFL on or off (`AudioPfl.PflChangesOnlyTheMonitorOutputEveryBusIsByteIdentical`).
- PFL works on a muted, faded or solo-excluded strip (that is the point: listen before opening it).
- A PFL source with no PCM this tick (absent, or a Zoom stream gated between talk bursts) plays
  **silence**, never a fallback to Program: flipping the headphones between two signals tick by tick
  would be worse than an honest silence. The meters frame says `pflLive: false`.
- Clearing PFL returns the monitor to its selection: the listened bus if one is set, else `mon`.
- Local Solo is unchanged (solo-in-place: it restricts the whole mix, Program included). The remote
  path never uses it: `audio.monitor.source.set pfl:<id>` sets the shell's
  `AudioMonitorPflSourceId` and syncs; `pgm` / a bus clears PFL and sets the listen bus.

## Meters

`AudioStripMeter` per metered strip (only strips with a fader when a console is synced) and per bus:

- `peakDbfs`, `rmsDbfs`: sample peak and RMS over exactly the audio since the previous frame.
- `lufsM` (400 ms) and `lufsS` (3 s), ITU-R BS.1770-4 / EBU Tech 3341: continuous K-weighting,
  energy summed in 10 ms sub-blocks, windows slide in 10 ms steps. Null until the window has been
  filled once (no partial-window values). Digital silence is the floor (-120), a measurement.
- `truePeakDbfs`: 4x oversampled, the same 32-tap Hann windowed-sinc polyphase kernel as the
  master meter and limiter (`AudioMastering.h`), streaming across blocks. Max over the window.
- Buses: every bus has peak and RMS; `master` (the same program signal the BS.1770 master meter
  reads) also has M, S, true peak and `lufsI` (the program integrated meter, null before its first
  400 ms block). Other buses' LUFS and true peak are null (not measured).
- A strip that stops delivering PCM is metered as silence (its windows keep sliding in real time)
  and dropped after 5 s.
- Values on the wire are quantized to 1/64 dB (exact in binary, short JSON). Ballistics and peak
  hold are a UI concern; nothing is held or decayed in the core or the shell.

Strip meters are **pre-fader** (what PFL plays, what the A1 gain-stages). The snapshot fallback
(below) is the older post-fader value.

## Transport

- The audio worker (50 Hz) folds each tick into the board's pending frame under the board's own
  mutex (a merge, no DSP). A dedicated pump thread in `JsonRpcServer::run` takes it every
  `kAudioMeterFrameInterval` (38 ms, about 26 Hz) and writes
  `{type: "audio-meters", seq, ticks, windowMs, strips[], buses[], monitor: {source, pflSourceId, pflLive}}`.
  It never takes `coreMutex` or `audioOutputMutex_`, so snapshots, command bursts and DSP spans
  cannot delay it, and it never rides the snapshot.
- The event uses the resource lane under one fixed key: a slow stdout reader coalesces meter
  frames (latest wins) instead of queueing them; a full lane drops the frame rather than waiting.
  A worker that has not ticked yields no frame (never a repeat).
- Shell: `MediaCoreSupervisor` parses it first on every stdout line (cheap string reject), the
  bridge's `AudioMeterFeed` keeps the last 16 frames. `/ws/meters` readers (25 Hz, not phase-locked
  to the core) read with a 60 ms window: every frame that arrived in it is merged (peak and true
  peak max, RMS energy mean, LUFS and monitor state newest), so no frame's peak is skipped. Frames
  older than 500 ms read as nothing, and the readers fall back to the snapshot values (a hosted
  `EngineHost` core does not relay meter frames).
- `state.audioMonitor` = `{source: "pgm" | "pfl:<id>" | <bus>, volumeDb, pflSourceId, pflLive}`;
  `pflLive` is the engine's report from the newest meter frame (null while none flows).

## Cost

`AudioMeterCost.SixteenStripsFitComfortablyInTheAudioTick` meters 16 stereo strips, the master
(full loudness) and 15 level-only buses for 500 ticks and prints the cost per 20 ms tick.
Measured 2026-12-19 (Release, this dev box, other builds running): **1.30 ms per 20 ms tick, 6.5 %
of one core**, almost all of it the 4x true-peak interpolation (3 x 32 MACs per sample per
channel); K-weighting and the level-only buses are small. The test fails above 4 ms per tick.
Re-run it after changing the kernel. A cheaper true peak (BS.1770 Annex 2's 12-tap-per-phase FIR)
would cut this roughly 2.5x if it is ever needed.

## Owner rulings wanted

1. Tap point: pre-processing (built) vs post-processing PFL (needs inserts before the fader, which
   changes the Program sound).
2. Strip meters pre-fader (built, matches PFL) vs post-fader.
3. One monitor output: a remote A1's PFL changes the CVP machine's own monitor output too (there
   is one monitor bus). A separate remote-A1 monitor feed would need its own output.
