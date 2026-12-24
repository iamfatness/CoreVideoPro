# Audio return buses (`ret-1..ret-4`, #1538)

Spec: `docs/superpowers/specs/2026-12-23-audio-return-zoom-feed-design.md` §6.1 (phase 1). Plan:
`docs/superpowers/plans/2026-12-23-audio-return-phase1.md`.

A return is a mix-minus send back to another room: Program minus the strips the far side must not hear
again. Four exist (owner ruling 2026-12-23), always `ret-1`, `ret-2`, `ret-3`, `ret-4`.

## Model (`native/src/modules/AudioReturnBus.h`)

- **Program-minus** (default). Each strip's send into the return mirrors that strip's live `master` send,
  except the strips in the return's exclude list. The mirrored crosspoints are added to the same
  `mixRoutedBuses` call that builds `master`, so a return is summed from the same post-strip PCM (fader,
  pan, mute, solo, inserts) in the same tick: never a tick behind Program. Exclusion keys on the strip a
  source is mixed through (`stripIdFor`: exact strip, else its alias), so excluding `media` removes every
  aliased clip. Explicit sends into a Program-minus return are dropped (they would double a source).
- **Manual.** The return takes exactly the crosspoints the operator routes to it, as an aux does. The
  exclude list does not apply.
- A return never sends into another bus and never receives from one. The bus-send filter in
  `syncAudioRoutingMatrix` rejects `ret-*` on both ends (warning in `audioRoutingMatrix.warnings`), so the
  graph stays acyclic without a new cycle check. A return may be listened to (`monitorBusId`,
  `remoteMonitorBusId`), like any routing bus.

## Order in `runAudioOutputWork` (per tick)

1. Crosspoints: drop explicit sends into Program-minus returns, append the mirrored master crosspoints.
2. `mixRoutedBuses` (the per-bus -1 dBFS limiter runs per return with its own state).
3. Program's pre-master aux sends, master inserts and mastering chain run on `master` as before.
4. Per return: mirror each aux that feeds `master`, unless the aux carries an excluded strip (the aux
   holds that strip's signal; mirroring it would leak); pad to a full tick of silence when nothing reached
   it; the built-in master inserts (isolated-host VST inserts are one instance and stay on Program); the
   mastering chain with Program's `MasteringParams` and the return's own `MasteringState`; the return's
   level and mute, ramped across the block (`applyReturnLevel`).
5. Meters: every return is metered with loudness (`AudioMeterBoard::observeBus(..., loudness=true)`: peak,
   RMS, LUFS-M, LUFS-S, true peak) plus its own integrated BS.1770 meter (`lufsI`). The full meters are
   reserved on the command thread (`reserveStripMeters(strips + returns)`), never on the worker.

The existing buses (master, pgm-l/r, stream, mon, aux, ISO) are byte-identical with and without returns
configured (`AudioReturnTone.ExistingBusesUnchangedByReturns`).

## Wire

`sync-audio-routing-matrix` carries `returns: [{busId, mode: "program-minus"|"manual", exclude: [stripId],
levelDb (clamped -60..+10), muted}]`. Absent = no returns. Unknown ids, duplicates and unknown modes are
warned. The list is applied before the routing hold-last guard, so a transient blank sync never drops it.

State: `audioRoutingMatrix.returns[] = {busId, mode, exclude, levelDb, muted, sourceCount}` and
`ret-1..ret-4` in `busSourceCounts` / `busProcessing`. Meters: `audio-meters` `buses[]` entries with
`busId` `ret-N`.

## Proof (native tests)

- `AudioReturnBusTest.cpp`: the pure model.
- `AudioReturnToneTest.cpp`: the spec §7 tone proof (1 kHz on A, 440 Hz on B excluded: `ret-1` carries A
  within 0.1 dB of Program's A and B at or below -90 dBFS; Program has both), the mastering copy is
  byte-identical to Program when nothing is excluded, the aux rule, silence padding, level and mute,
  rejected bus sends, state, meters.

## A1 (WinUI, lane L2)

- **ROUTING surface, RETURNS row** (`AudioPage.xaml`): one card per return: name, mode toggle
  (`Program −` / `Manual`), `Exclude (n)` (a check per matrix strip; Program-minus only), `MUTE`, `LISTEN`
  (the local monitor auditions the return, exclusive with every bus listen), a peak bar, LUFS-S, LUFS-I and
  dBTP (from the core's `audio-meters` bus readings, `—` until measured), and a level slider (-60..+10 dB). Each card has a fixed width, fixed cells and mono numbers, so meter updates never move it or its neighbours; the bar is the strips' `AudioLevelMeter` (same ballistics). A return missing from a meter frame keeps its last reading for 1 s (`AudioReturnViewModel.MeterHoldMs`) before showing `—`; a core stop clears at once.
- **Model**: `AudioReturnViewModel` x4 in `AudioRoutingMatrixViewModel.Returns`; edits go through
  `SetReturnManual` / `SetReturnExcluded` / `SetReturnLevelDb` / `SetReturnMuted` / `SetReturnListening` and raise
  `ReturnsChanged` (sync + save + control state push). Manual mode adds a `ret-N` matrix column (not removable,
  not renamable); back to Program-minus removes it and its routes.
- **Ids**: the matrix and the saved file keep row ids (`input:N`, so an exclusion follows its Show Input slot);
  the sync and `state.audioReturns` carry the id the core mixes by (`ResolveAudioRoutingMatrixSourceId`).
- **Saved** in the output preferences as `AudioReturns` (additive, no version bump; absent = four
  Program-minus returns, nothing excluded).
- **Zoom feed** (#1538 phase 2): while the Zoom feed sends a return to meeting B, that card's Exclude list shows
  "Zoom feed" checked and disabled and `Exclude (n)` counts it; the core enforces it, the shell never syncs or saves it
  ([zoom-feed.md](zoom-feed.md)).
- **Remote**: `state.audioReturns[] = {busId, mode, levelDb, muted, exclude}`; the remote A1 page
  (`services/remote-gateway/public/a1.js`, `returnMeters` in `map.js`) meters each return read-only from the
  meters channel's `buses[]` (peak, LUFS-S, dBTP). Editing returns remotely is a later step under the
  `audio.*` lease rules.

## Device output (spec §6.2, lane L3)

A return bus played into a Windows audio device (a hardware interface, a codec line).

- **Command**: `set-audio-return-output {busId: ret-N, deviceId, deviceName, enabled}` (the shell sends one per
  Output page row on every sync; a matching running output is kept). One output per return bus and one per
  device (a device given to another return moves). Anything but `ret-1..ret-4` is rejected.
- **Threads**: the audio worker only pushes the tick's return PCM into the output's ring
  (`AudioReturnRing::write`, wait-free; a full ring drops the incoming frames and counts them). The output's own
  thread (`AudioReturnDeviceOutput`) opens the device, waits on its event, pulls the ring through the
  resampler and writes the device. Never the render thread, never under `coreMutex`; a retired output is
  joined on a detached thread, never under the lock.
- **Clock** (`AudioReturnClocking.h`): CVP's clock is master. A PI controller (`AudioReturnDriftController`,
  critically damped, settles in ~30 s, correction clamped to +/-1000 ppm) holds the ring at its target fill
  (one 20 ms worker tick + one device period + 10 ms, at least 30 ms) by steering a cubic Hermite
  `AdaptiveResampler`. The fill is measured as if the producer wrote continuously
  (`continuousFillFrames`: fill + the audio made since the last write): the raw 20 ms sawtooth beats against
  the device period for minutes at a few hundred ppm, which no filter removes. The integral term, averaged
  over 10 s, is the drift reading. A stall that piles up more than target + 200 ms is trimmed to the target
  and counted as overrun.
- **Start and recovery**: the output plays silence until the ring reaches its target (not an underrun). A ring
  that runs dry while playing counts one underrun (and its frames) and primes again.
- **WASAPI** (`WasapiReturnEndpoint.cpp`): event-driven; exclusive mode first at 48 kHz stereo (float32, then
  32-bit, 24-in-32, 16-bit PCM), else shared mode with the engine's converter (`AUTOCONVERTPCM`). MMCSS
  "Pro Audio". The device is found by endpoint id or exact name, never a fall back to another device. A
  device that disappears (`AUDCLNT_E_DEVICE_INVALIDATED`), stops signalling for 1 s or will not open turns the
  output to `error` with the reason and is retried every 2 s; the worker never waits. Right after start a held
  device (an output just retired from it is still closing it) is retried 5 times at 100 ms before it is an error.
- **State**: `audioRoutingMatrix.returnOutputs[] = {busId, enabled, state: off|starting|running|error,
  deviceId, deviceName, exclusive, deviceSampleRate, latencyMs, underruns, underrunFrames, overrunFrames,
  driftPpm, correctionPpm, retries, error}`. `latencyMs` = ring and resampler fill + the device's queued
  frames, measured only while playing.
- **Logs**: `[audio-return-out]` lines in `media-core.log` on every start, stop and state change; the shell
  writes every output's counters to `perf.log` every 10 s (`audio return output ret-N state=... latencyMs=...
  underruns=... overrunFrames=... driftPpm=... correctionPpm=...`).
- **Output page** (Settings > Output > Audio returns, `AudioReturnOutputViewModel`): one row per return:
  `RET N`, device (real endpoints only, never the system-default entry), On/Off, status (`Off`, `Starting`,
  `Live`, `Error · reason`, red on error), `Exclusive`/`Shared`, latency in ms. The device is saved by id
  (`AudioReturnOutputs` in the output preferences, additive); On is never restored at launch. A device that
  disappears stays the target (the row shows the core's error until it is back).
- **Proof** (no test opens a real device): `AudioReturnClockingTest.cpp` (ring, resampler at unity and at
  +200 ppm (THD+N -91.8 dB), the controller against fake device clocks at +200, -300, +150 ppm with a 3 ms
  period and +250 ppm with +/-4 ms worker jitter: fill held at 40 ms, drift read within 10 %, 0 underruns; the
  output thread: wait-free push while the device stalls, latency and counters, device loss -> error -> retry
  -> running, a device that stops signalling, a held device at start), `AudioReturnOutputCoreTest.cpp` (the device plays ret-1; state publishes the counters; only
  return buses, one device per return), `AudioReturnOutputViewModelTests.cs`.
- **Owed live checks (owner, spec §7)**: 60 minutes into a hardware interface with 0 underruns, drift
  corrected and logged, latency measured and recorded; the outputs drill with a return device output running
  (zero lost frames).

## Not yet

The Mac shell has no return UI and no Core Audio device output yet (`docs/mac-parity-plan.md` §4).
