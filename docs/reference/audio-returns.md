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
  dBTP (from the core's `audio-meters` bus readings, `—` until measured), and a level slider (-60..+10 dB).
- **Model**: `AudioReturnViewModel` x4 in `AudioRoutingMatrixViewModel.Returns`; edits go through
  `SetReturnManual` / `SetReturnExcluded` / `SetReturnLevelDb` / `SetReturnMuted` / `SetReturnListening` and raise
  `ReturnsChanged` (sync + save + control state push). Manual mode adds a `ret-N` matrix column (not removable,
  not renamable); back to Program-minus removes it and its routes.
- **Ids**: the matrix and the saved file keep row ids (`input:N`, so an exclusion follows its Show Input slot);
  the sync and `state.audioReturns` carry the id the core mixes by (`ResolveAudioRoutingMatrixSourceId`).
- **Saved** in the output preferences as `AudioReturns` (additive, no version bump; absent = four
  Program-minus returns, nothing excluded).
- **Remote**: `state.audioReturns[] = {busId, mode, levelDb, muted, exclude}`; the remote A1 page
  (`services/remote-gateway/public/a1.js`, `returnMeters` in `map.js`) meters each return read-only from the
  meters channel's `buses[]` (peak, LUFS-S, dBTP). Editing returns remotely is a later step under the
  `audio.*` lease rules.

## Not yet

Device output of a return (§6.2) lands in its own lane of the plan. The Mac shell has no return UI yet
(`docs/mac-parity-plan.md` §4).
