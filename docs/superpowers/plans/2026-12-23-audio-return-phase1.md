# Audio return phase 1 (return buses + device output) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Four mix-minus return buses (`ret-1..ret-4`) built in the same audio tick as Program, metered and controlled on the A1, and playable into any Windows audio device with CVP's clock as master.

**Architecture:** The core adds return crosspoints to the existing routed-bus mix (`mixRoutedBuses`), so a return is summed from the same post-strip PCM as `master` in the same tick. Each return then runs a copy of the master chain (shared `MasteringParams`, own `MasteringState`), its level and mute. A new device output module (`AudioReturnDeviceOutput`) takes each tick's return PCM through a lock-free ring into its own render thread, which resamples adaptively against the device clock. The shell gets a Returns group on the A1 ROUTING surface, a Returns section on the Output settings page and the remote A1 meters them read-only.

**Tech Stack:** C++20 core (`native/`), gtest (`corevideo-native-tests`), WASAPI; .NET 9 WinUI shell, xUnit (`CoreVideoPro.WinUI.Tests`, `CoreVideoPro.Control.Tests`); remote pages (`services/remote-gateway/public`, node test runner).

**Spec:** `docs/superpowers/specs/2026-12-23-audio-return-zoom-feed-design.md` §6.1, §6.2, §7 phase 1 (issue #1538).

## Global Constraints

- Return bus ids are exactly `ret-1`, `ret-2`, `ret-3`, `ret-4` (owner ruling: 4 returns).
- Default mode is Program-minus; manual mode is per return.
- A return never sends into another bus and never receives from one (bus sends to/from `ret-*` are rejected).
- Program-minus: a strip's send into `ret-N` mirrors its live `master` send (gain, mute, fader), minus the excluded strips, built in `runAudioOutputWork` in the same tick as `master`.
- Return master processing shares the Program `MasteringParams` and limiter setting; each return has its own state.
- Device output: WASAPI render, event-driven, 48 kHz float, exclusive when the device allows it, else shared; own thread; ring fed once per audio tick; never on the render thread or under `coreMutex`; never blocks the audio worker.
- CVP's clock is master; an adaptive resampler holds the ring at its target fill.
- Counters: underruns, overruns, drift (ppm), resample correction, in `perf.log` and state; a lost device turns the output red and retries.
- Tests never open a real WASAPI device (injectable device interface + fakes); no NVENC, no outputs drill, no C# MediaCore/EngineHost tests.
- UI: labels, values, actions and status only; no explanatory prose (CLAUDE.md UI rules).
- Comms/talkback files are not touched. Mac is out of scope (note in `docs/mac-parity-plan.md`).
- Each lane is one PR merged to main before the next starts (no stacked PRs).

## Review Focus

- A strip with no channel strip (headless) or the `media` alias: excluding `media` must remove every aliased clip from the return. Test in Task 1 (`AliasedMediaExcludedByMediaStrip`).
- An aux bus fed into `master` that carries an excluded strip must not leak that strip into the return. Test in Task 2 (`AuxCarryingExcludedStripIsNotMirrored`).
- A return with nothing routed (all muted, all excluded) still produces a full tick of silence so meters read the floor and the device output does not underrun. Test in Task 2 (`EmptyReturnIsATickOfSilence`).
- An explicit `ret-N` send from the shell while that return is Program-minus must not double the signal. Test in Task 2 (`ProgramMinusIgnoresExplicitSends`).
- The device disappears mid-show: the worker keeps ticking, the output reports `error`, retries, and resumes. Test in Task 6 (`DeviceLossTurnsRedAndRetries`).

---

## Lane L1: core return buses (PR 1, carries this plan)

### Task 1: Pure return-bus model

**Files:**
- Create: `native/src/modules/AudioReturnBus.h`
- Test: `native/tests/AudioReturnBusTest.cpp` (add to `corevideo-native-tests` in `native/CMakeLists.txt`)

**Interfaces:**
- Produces (namespace `corevideo::modules`):
  - `inline constexpr std::array<std::string_view, 4> kAudioReturnBusIds`
  - `bool isAudioReturnBusId(std::string_view)`
  - `enum class AudioReturnMode { ProgramMinus, Manual }`; `std::string_view audioReturnModeName(AudioReturnMode)` ("program-minus" | "manual"); `std::optional<AudioReturnMode> parseAudioReturnMode(std::string_view)`
  - `struct AudioReturnConfig { std::string busId; AudioReturnMode mode = AudioReturnMode::ProgramMinus; std::vector<std::string> excludeStripIds; double levelDb = 0.0; bool muted = false; }`
  - `std::vector<RoutedAudioCrosspoint> programMinusCrosspoints(const std::vector<RoutedAudioCrosspoint>& crosspoints, const AudioReturnConfig& ret, const std::function<std::string(const std::string& sourceId)>& stripOf)`: one `(sourceId, ret.busId, gain)` per `master` crosspoint whose strip is not excluded.
  - `bool busCarriesExcludedStrip(const std::vector<RoutedAudioCrosspoint>& crosspoints, const std::string& busId, const AudioReturnConfig& ret, const std::function<std::string(const std::string&)>& stripOf)`
  - `void applyReturnLevel(float* stereo, size_t frames, double targetLinear, double& appliedLinear)`: linear ramp across the block from `appliedLinear` to the target (first call with `appliedLinear < 0` starts at the target), then `appliedLinear = targetLinear`.

- [ ] Step 1: tests `ProgramMinusMirrorsEveryMasterSendExceptExcluded` (3 master crosspoints at 0, -6, -3 dB; exclude B; result has A and C on `ret-1` at the same linear gains), `NonMasterCrosspointsAreNotMirrored`, `AliasedMediaExcludedByMediaStrip` (clip `media:clip-1` maps to strip `media`; exclude `media` drops it), `ModeNamesRoundTrip`, `LevelRampReachesTargetAtBlockEnd` (first sample = previous gain, last = target within 1e-6), `MutedLevelIsSilenceAfterOneBlock`.
- [ ] Step 2: build `corevideo-native-tests` and run `--gtest_filter=AudioReturnBus*`; expect compile failure.
- [ ] Step 3: implement the header.
- [ ] Step 4: run, expect PASS.
- [ ] Step 5: commit.

### Task 2: Returns in the routing sync and the audio worker

**Files:**
- Modify: `native/src/core/MediaCore.h` (members `audioReturns_` (coreMutex), `AudioOutputWorkItem::returns`, worker-domain `std::array<AudioReturnWorkerState, 4> returnWorkerStates_` holding `MasteringState`, `appliedLevelLinear`, `Bs1770IntegratedMeter`, true-peak states)
- Modify: `native/src/core/MediaCore.cpp` `isAudioRoutingBus` (:3759) accepts `ret-1..4`; `syncAudioRoutingMatrix` (:3771) parses `returns` (array of `{busId, mode, exclude[], levelDb, muted}`; unknown ids warned and skipped; level clamped to [-60, 10]); the bus-send filter (:3903) keeps rejecting `ret-*` both ways; `gatherAudioOutputWork` (:7703) copies `audioReturns_`; `runAudioOutputWork` (:8115-8256): drop crosspoints into Program-minus returns, append `programMinusCrosspoints`; after the master mastering block, per return: mirror pre-master aux sends whose aux does not carry an excluded strip, apply built-in (non-host) master inserts, `processMasteringChain` with the return's own state when enabled, `applyReturnLevel`, zero-fill to the tick when absent; meter each return with `observeBus(id, ..., loudness=true, integrated)`; `reserveStripMeters` (:3584) counts configured returns.
- Modify: `native/src/core/CoreStateCapture.cpp` `audioRoutingMatrixState` (:1797): `ret-1..4` in the bus list; new `returns` array `[{busId, mode, exclude, levelDb, muted, sourceCount}]` in both branches.
- No contract change: `contracts/observation.schema.json` lists top-level nodes only, and `audioRoutingMatrix` is already included.
- Test: `native/tests/AudioReturnToneTest.cpp`

- [ ] Step 1: tests with the `AudioPflMeterTest` harness pattern (sine guests via `useZoomSourcesForTest`, `renderAudioOutputTick`):
  - `ToneProof_ExcludedStripIsAbsentAndProgramHasBoth`: A = 1 kHz at -20 dBFS, B = 440 Hz at -20 dBFS, both to master; `ret-1` excludes B; after 50 ticks (1 s), Goertzel on the last 0.5 s: `ret-1` 1 kHz level within 0.1 dB of master's 1 kHz level; `ret-1` 440 Hz ≤ -90 dBFS; master has both at -20 ± 0.5 dBFS. Mastering off.
  - `MasteringCopyMatchesProgramWhenNothingExcluded`: mastering on, empty exclude list; `ret-1` is byte-identical to `master` every tick.
  - `ProgramMinusIgnoresExplicitSends`, `ManualModeUsesItsOwnCrosspoints`, `AuxCarryingExcludedStripIsNotMirrored`, `CleanAuxIsMirrored`, `EmptyReturnIsATickOfSilence`, `MutedReturnIsSilence`, `ReturnBusSendsAreRejected`, `StateListsReturns` (snapshot `audioRoutingMatrix.returns` has the config), `ReturnsAreMeteredWithLoudness` (meter frame `ret-1` has `lufsM` and `truePeakDbfs` after 0.5 s), `ExistingBusesUnchangedByReturns` (master/mon/stream byte-identical with and without returns configured).
- [ ] Step 2: run `--gtest_filter=AudioReturn*`; expect FAIL.
- [ ] Step 3: implement.
- [ ] Step 4: run the new tests plus `AudioPfl*:AudioRemoteMonitor*:AudioMeterBoard*:AudioDsp*:MediaCoreCommand*Audio*`; expect PASS.
- [ ] Step 5: docs: new `docs/reference/audio-returns.md` (model, order of processing, aux rule, state shape), CLAUDE.md table row, `docs/mac-parity-plan.md` follow-up line; commit, PR, merge.

## Lane L2: shell A1 Returns and state (PR 2)

### Task 3: Returns view model, sync and persistence

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/ViewModels/AudioReturnViewModel.cs` (`BusId`, `Label` "RET 1".., `IsProgramMinus`, `LevelDb`, `Muted`, `ExcludedStripIds`, meter values `PeakDbfs`, `LufsS`, `LufsI`, `TruePeakDbfs` (null = "—"))
- Modify: `AudioRoutingMatrixViewModel.cs`: `Returns` collection of four; `SetReturnMode` adds/removes a `ret-N` matrix column in manual mode (same as `AddBus`, not removable by the bus chip); `SetReturnExcluded(busId, stripId, bool)`; `BuildReturns()`; event `ReturnsChanged`.
- Modify: `MediaCoreCommandBuilder.cs` `BuildAudioRoutingMatrixCommand` (:580) adds `returns`; the context record gains `AudioReturns`.
- Modify: `StudioViewModel.cs` (:9603) passes `AudioRoutingMatrix.BuildReturns()`; meter feed updates the return meters from `AudioMeterFeed` bus readings `ret-*`.
- Modify: `ProductionOutputPreferencesStore.cs`: additive `AudioReturns` (mode, exclude, level, mute per return), no version bump (like the Remote fields); a file without it keeps four Program-minus returns, nothing excluded.
- Modify: `native-shell/CoreVideoPro.Control/ControlState.cs`: `ControlAudioReturnState(BusId, Mode, LevelDb, Muted, Exclude)` list `AudioReturns`; filled by the WinUI control adapter.
- Test: `native-shell/CoreVideoPro.WinUI.Tests/AudioReturnsViewModelTests.cs`, `CoreVideoPro.Control.Tests` state serialization test.

- [ ] Step 1: tests `FourProgramMinusReturnsByDefault`, `ExcludeTogglesReachTheSyncCommand`, `ManualModeAddsAMatrixColumnAndProgramMinusRemovesIt`, `ReturnColumnIsNotRemovableAsAnAux`, `LevelIsClampedToMinus60Plus10`, `AnOlderPreferencesFileKeepsTheDefaults`, `ReturnsRoundTripThroughPreferences`, `ControlStateCarriesAudioReturns`.
- [ ] Step 2-4: fail, implement, pass (`dotnet test native-shell\CoreVideoPro.WinUI.Tests -c Release -p:Platform=x64`, `dotnet test native-shell\CoreVideoPro.Control.Tests -c Release`).

### Task 4: A1 Returns group and remote metering

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/Views/AudioPage.xaml` ROUTING surface (:821-931): a RETURNS row of four cards: name, mode toggle (Program − / Manual), meter, LUFS-S / LUFS-I / dBTP values, level slider with dB value, Mute, Exclude flyout (a check per strip).
- Modify: `AudioPage.xaml.cs` handlers.
- Modify: `services/remote-gateway/public/a1.js` + `a1.html`: a read-only Returns block metering `ret-*` from `fresh.buses` (peak bar, LUFS-S, dBTP; "—" when missing).
- Test: `services/remote-gateway/test/pages/` a1 returns test; `docs/reference/remote-protocol.md` meters note.

- [ ] Steps: test that the remote Returns block lists only `ret-*` buses and shows "—" for null LUFS; implement; run `npm test` in `services/remote-gateway`; build WinUI (`dotnet build ... -p:Platform=x64`); commit, PR, merge.

## Lane L3: device output of a return (PR 3)

### Task 5: Ring, adaptive resampler and counters

**Files:**
- Create: `native/src/modules/AudioReturnClocking.h`: `AudioReturnRing` (SPSC stereo float ring, `write` never blocks; when full it drops the incoming frames and counts them as `overrunFrames`), `AdaptiveResampler` (cubic Hermite, ratio = 1 + correction; PI controller on ring fill vs target, correction clamped to ±1000 ppm, smoothed drift estimate in ppm).
- Test: `native/tests/AudioReturnClockingTest.cpp`

- [ ] Tests: `RingWriteNeverBlocksAndCountsOverrun`, `RingReadShortCountsUnderrunAndPadsSilence`, `ResamplerAtUnityIsTransparent` (ratio 1: output equals input after latency), `ControllerHoldsFillAgainstFastDevice` (fake device consumes at +200 ppm for 120 s simulated: fill stays within ±2 ms of target, drift estimate 200 ± 20 ppm, 0 underruns), `ControllerHoldsFillAgainstSlowDevice` (-300 ppm), `ToneSurvivesResampling` (1 kHz through ±200 ppm, THD+N ≤ -60 dB).

### Task 6: Device output module, worker push, state and perf.log

**Files:**
- Create: `native/src/modules/AudioReturnDeviceOutput.h/.cpp`: `IAudioRenderEndpoint` (open(deviceId) -> {sampleRate, bufferFrames, exclusive} or error; `waitForSpace(timeoutMs)`; `writableFrames()`; `write(const float*, frames)`; `close()`), `IAudioRenderEndpointFactory`; `AudioReturnDeviceOutput` (own thread, `push(const float*, frames)` lock-free from the worker, state machine off/starting/running/error, retry every 2 s, counters snapshot `{state, deviceName, exclusive, latencyMs, underruns, overruns, driftPpm, correctionPpm, error}`).
- Create: `native/src/modules/WasapiReturnEndpoint.cpp` (exclusive 48 kHz float event mode first, shared + autoconvert fallback; `AUDCLNT_E_DEVICE_INVALIDATED` -> error).
- Modify: `MediaCore.cpp`: command `set-audio-return-output {busId, deviceId, deviceName, enabled}`; worker pushes each output's return PCM after the return block; `perf.log` line `[audio-return-out]` every 10 s; state `audioRoutingMatrix.returns[].output`.
- Test: `native/tests/AudioReturnDeviceOutputTest.cpp` with a fake endpoint.

- [ ] Tests: `PushIsWaitFreeWhileTheDeviceStalls` (fake blocks 500 ms; 25 pushes each < 1 ms), `DeviceLossTurnsRedAndRetries`, `RunningOutputReportsLatency`, `StatePublishesCounters` (via MediaCore command + snapshot), `DisabledOutputOpensNothing`.

### Task 7: Outputs page row

**Files:**
- Modify: `ProductionSettingsWindow.xaml` Output panel: "Audio returns" section, one row per output: return bus picker, device picker (`AudioRenderDevices`), On/Off, status (Off / Starting / Live / Error · reason), latency ms.
- Create: `native-shell/CoreVideoPro.WinUI/ViewModels/AudioReturnOutputViewModel.cs`; command builder `set-audio-return-output`; preferences keep bus + device, additive (On is not restored at launch).
- Test: `AudioReturnOutputViewModelTests.cs` (status text from core state, latency rounding, toggle sends the command).

- [ ] Steps: fail, implement, pass; docs (`audio-returns.md` device output section, counters, live checks still owed); commit, PR, merge.

## Owed live checks (owner, spec §7)

- 60 minutes into a hardware interface with 0 underruns, drift corrected and logged, latency measured.
- Outputs drill with a return device output running: zero lost frames.
