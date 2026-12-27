# CoreVideo Pro for Mac parity restart implementation plan

**Goal:** Run the same live show on Apple Silicon and Windows, with equivalent operator controls, recorded pictures, sound and receiver results.

**Architecture:** Keep SwiftUI and AppKit for the Mac operator experience. Reuse the shared C++ core, isolate Zoom in the engine and keep video on Metal. Compare what an operator can do and what the audience receives across platforms.

**Tech stack:** macOS 14.2+, Apple Silicon, Swift, C++/Objective-C++, Metal, AVFoundation, VideoToolbox and Core Audio.

**Spec:** [Restart decision #1598](https://github.com/iamfatness/CoreVideoPro/issues/1598), [Windows release goals](../../release-goals/v1.6.0.md), [Mac decisions](../parity-2026-12/DECISIONS.md) and [Mac acceptance](../../qa/macos-1.0-owner-acceptance.md).

## Owner decision, December 27

Mac development resumes with Phase 1 in Now. Restore a passing shell baseline on current main before qualifying one 1080p60 show. Keep Windows v1.6.0 independent. Use the same eight-source show as a regression fixture for every subsequent feature. Defer a public Mac release date until that show passes and the remaining gaps have measured scope.

This describes dependencies for #1598. Only the owner ranks work in [BACKLOG](../../BACKLOG.md). Keep Mac CI advisory upstream. Require passing Mac evidence for a Mac candidate. Use one issue per PR and at most three active items. Attach evidence to the relevant issue.

## Comparison baseline, December 27, 2026

Use [main at b3927021](https://github.com/iamfatness/CoreVideoPro/commit/b39270212777901c40d799f97a307ba943b0f444) as the engineering target. Windows v1.5.0 (03da9b81) is its last stable version tag and an ancestor, 214 commits back. The latest beta tag points to bd375897. v1.6.0 is a target with outstanding live checks. Record both platforms' failures when Windows itself lacks acceptance.

The [December 2 inventory](../parity-2026-12/INVENTORY.md) covered 240 capabilities. Its counts predate several merges. Start with those rows, [later Mac notes §4](../../mac-parity-plan.md), the [changelog](../../../CHANGELOG.md) and the following spot checks. For each row record the Windows operation, Mac entry point, core command, measured result, build SHA, evidence and issue. Classify as verified, implemented awaiting proof, partial, missing or intentional platform difference. Count only verified workflows as complete.

| Area | Evidence on main | How to resolve uncertainty |
|---|---|---|
| Clips, Sources, grading and local control #1214–1217 | PR #1220 landed Phase 1. Swift includes MediaPlayback, SourcesWorkspace, GradeEditorModel and ControlApi. | Replay clip end, source restore, grade persistence and live Companion commands. Check the actual output of each. |
| Cue safety #1335, menus #1367 and Tiles #1368 | PRs #1341, #1374 and #1377 merged. | Rehearse under load. Retain fixes and add regression coverage where a failure remains. |
| Zoom share and ten-feed budget | ZoomScreenShareInput.swift and ZoomSourceBudget.swift changed in #1462 and #1535. | Verify live share audio, tiers, late permission and capture restart. |
| Return mixes and second meeting | Shared modules exist. Mac UI, device output and feed-engine integration gaps are documented in §4 items 7–8. | Prove device output and two-engine coexistence separately. |
| Operator controls | Windows has SceneReorderInput.cs, performance and remote status. Mac manifest updates alone do not demonstrate these controls. | Compare drag, keyboard, alerts, control ownership and relaunch with the same show. |
| Outputs and browser | Windows gained Program-clocked CEF and canvas fixes. Mac uses WKWebView in native/browser-host/main-macos.mm. | Measure browser frame delivery, output dimensions, audio and recovery on Metal. |

## Local baseline and verification

On b3927021 the Mac Release shell built successfully. **28,146 embedded checks ran and 7 failed.** The independent support-export and preferences self-check passed. Both used isolated settings. No native live rehearsal or signed-package qualification was performed in this audit.

| Failures | Evidence in mac-shell/Sources/CoreVideoProShell | Reproduction and fix |
|---|---|---|
| 5 control contract checks | ControlApiTests.swift, ControlApiTestsPhase2.swift and ControlApiTestsRC7.swift | The shared registry grew to 168 actions. The Mac exposes 52, refuses 116 and runs 111 shared cases including the account snapshot. Generate and serve Switcher and ReadOnly, refresh the Companion fixture from the Mac server and include the empty key for scenes without a Remote TD shortcut. |
| 2 Zoom assignment checks | ShellTestsSixteenSlots.swift | The old test chose p9, already assigned to slot 10, and placed it in slot 16 too. Use p10, the eleventh guest, and verify that a roster update preserves the manual assignment and the first ten slots without placing a late arrival. |

**Phase 1 result, December 27.** All 28,150 Release shell checks and the isolated self-check passed locally. The compiled Companion module passed against the loopback test server. This run covers shell behavior only. The eight-source show and signed-package checks are still outstanding.

The focused event-tracking test also failed in isolation on the original build. A timer keeps the headless run loop active in tracking mode while the test measures real state pushes. The minimum remains three pushes in 0.6 seconds.

## Establish a trustworthy baseline

Reproduce the Mac jobs in [.github/workflows/ci.yml](../../../.github/workflows/ci.yml) on a quiet machine. [CI for this commit](https://github.com/iamfatness/CoreVideoPro/actions/runs/52124439586) passed design lint and the advisory show drill. Shell, stub and Metal jobs were cancelled. The Windows production stdio smoke failed. Preserve that distinction when comparing results.

Use the release executable's embedded tests with isolated preferences. SwiftPM has no test target.

```sh
swift build --package-path mac-shell -c release
fixture=$(mktemp -d)
mkdir -p "$fixture/home" "$fixture/state"
for mode in COREVIDEO_SHELL_TESTS COREVIDEO_SHELL_SELFCHECK; do
  env HOME="$fixture/home" CFFIXED_USER_HOME="$fixture/home" \
    COREVIDEO_STATE_ROOT="$fixture/state" "$mode=1" \
    mac-shell/.build/release/CoreVideoProShell || break
done
```

Require both modes to exit 0. Build the Release Metal core and fake engine using the mac-show-drill job, then run `python3 scripts/mac-show-drill.py --load 8 --seconds 25 --evidence /tmp/cvp-mac-baseline.json`. Keep the local recording-rate gate enabled. Save the first failure and machine configuration before changing code. Repeat with the shipping adapters and bundled FFmpeg for output qualification.

## Recover the live show

[Draft #1397](https://github.com/iamfatness/CoreVideoPro/pull/1397) diverged at 482a6f10. Its tip f5a27491 has 23 unique commits and lacks 441 main commits. A trial merge reported seven conflicts across BACKLOG, MetalCompositorAdapter.mm, CoreStateCapture.cpp, MediaCore.cpp, Interfaces.h and two native tests. Its reported rehearsal used the earlier 94742e2d. Keep the draft parked. Start each confirmed fix from current main, port its failing test first and retain newer shared contracts.

| Reproduction | Recovery reference | Pass condition |
|---|---|---|
| Record twice to the same destination, stop immediately, then start again (#1366) | c2326848 and a429f8c7, native/tests/EncoderRecordingSessionTest.cpp | First take unchanged, unique next file, current take status, one writer, recorded frames match delivered Program. Preserve #1638 and #1644. |
| Grant capture late, stop, restart and change sharer (#1372, #1396) | c3008e38 and 94742e2d, native/tests/ZoomEngineClientTest.cpp | Camera and share frames advance again without rejoining. Refused virtual camera producers stop retrying (#1373, 2780862e). |
| Open menus, adjust faders and change Tiles while recording (#1369, #1378) | 62dfb48e, f62e096f and d2b6161d, native/src/compositor/MetalCompositorAdapter.mm | Meters track the stimulus within the drill budget, monitors maintain framing, no duplicated source uploads or lost Program frames. |
| Cold-start streaming while recording (#1376) | c5713c25 and the draft changes to scripts/mac-show-drill.py | Decode independent SRT and MP4 captures. Check first frame, cadence, audible PCM and timestamps at 30 and 60 fps. Verify cleanup cannot kill the runner (#1394). |

**First milestone.** Run eight active 1080p60 sources for 30 minutes with Program recording, an independent SRT receiver and operator activity. Repeat for buffer depths 2 and 3. Compare frame identities across Program, decoded recording and receiver with zero missing or repeated test frames. Align by source frame ID to allow transport latency. Check audio continuity, failed Take recovery and that cueing never touches Program. The existing SRT rate check alone cannot prove this. Save frame traces, decoded samples and the operator timeline. Rerun shared changes on Windows and under the applicable sanitizer jobs.

## Close feature gaps against the same fixture

These are independent areas of comparison. Only the second meeting requires the return bus first. The two-engine join test can run before the audio UI is ready. Swift paths below are relative to `mac-shell/Sources/CoreVideoProShell/`. Capture each discrepancy as a failing shell fixture or native test before implementing it. Run the corresponding Windows fixture on shared changes.

### Studio and show exchange

Use `StudioSceneEditing.swift`, `MonitorMenu.swift` and `SourceMenu.swift` to compare scene reordering (#1610), Fit + blur defaults (#1383) and bars and tone (#1429). Reorder scenes by dragging and keyboard, reopen the show and confirm Program, Preview and graphics ties still follow stable IDs. Respect an explicit fit choice. Route `capture:builtin.bars` and measure both −20 and −18 dBFS settings. Test the Settings shortcut (#1430) and the remote tally path (#1444).

Exercise C06–C13 and C18 against a Windows show with named Tiles, media, a missing font, a picture pack and a data-driven graphic. Start in `GraphicsOperatePane.swift`, `GraphicsModel+Playlist.swift` and `PreUpgradeBackup.swift`. Prove import review, backup and restore, Cue, Take, Update, Hide, Q&A and remote operation before extending authoring. Check symlinked pack paths (#1459). Verify .cvpgraphics and whole-show portability separately. Preserve the original when conversion fails. Keep legacy keyer and automatic director exclusions.

### Audio and Zoom

Follow [audio returns](../../reference/audio-returns.md). In `AudioConsole.swift` and `ShellPrefs.swift`, expose and save ret-1 through ret-4 via the returns field of `sync-audio-routing-matrix`. Connect a Core Audio IAudioRenderEndpoint to `native/src/modules/AudioReturnDeviceOutput.cpp`. With distinct tones on two inputs, prove exclusion, manual routing, mute, level, meter response, unplug recovery and monitor-only PFL. Check clip audio at the first cut (#1408), audition isolation and live talkback using [the comms runbook](../../qa/mac-comms-live-runbook.md).

**Zoom representative guidance relayed by the owner, December 27.** On macOS, default app policies allow multiple Meeting SDK apps without changing the SDK path postfix. Use the default Mac initialization for both processes. Windows uses a unique `sdkPathPostfix` per instance. The representative described that Windows mode as technically unsupported even though it works in practice. This resolves the configuration question in the earlier Mac notes. It does not establish formal support or prove the packaged Mac build.

Follow [Zoom feed](../../reference/zoom-feed.md). Connect `native/zoom-engine/engine/main-macos.mm` to the existing `--feed` role and `feed_state` events. Launch two engine processes from the same Mac bundle with the default SDK paths. Join separate meetings, restart only the feed and then reverse the join order. Check that neither session changes the other’s identity, audio settings or capture state. Save the SDK version, process IDs and sanitized join results. Escalate a reproducible collision with that evidence. Expose Output, Show Input and A1 controls using zoom-feed-join and zoom-feed-leave. Confirm the second room hears no self-return, sync stays within −60 to +40 ms and leaving it leaves the first room intact.

Repeat with ten live camera guests, eight requesting 1080p and two requesting 720p, eight ISOs maximum, a changing sharer and share audio. Log actual tiers, waiting-room recovery (#1371) and glass-to-glass latency per path. Keep this separate from the synthetic eight-source test.

### Remote control and visibility

Trace `ControlApi.swift`, `RemoteControlStatus.swift` and [the gateway protocol](../../reference/remote-gateway.md). Validate local authorization (#1334) before enabling broader control. Rehearse TD, Framing, A1, EIC and watch-only clients. Verify Preview crop, lease handoff, immediate local takeover, invite revocation, action history, disconnect and ten video reconnections. Test actual audio and multiview.

Use [Studio status](../../reference/studio-status-strip.md) for REMOTE ownership, dropped-frame changes, performance and Program warnings. Induce a stalled source and a black output. Compare warnings with receiver evidence. Show unavailable metrics as unavailable when Metal cannot supply a Windows-equivalent counter.

### Media, browser and outputs

Exercise C04, C05, C14 and C15. Compare SRT, RTMP and NDI receive together. Check NDI Program and key, virtual camera approval and recovery, ISO files, HLS audio (#1330) and enhanced RTMP. In `OutputProfiles.swift`, `StreamOptions.swift` and `native/src/compositor/MetalProgramBuffer.mm`, verify independent canvas, recording and stream sizes. Test 4K to 1080p and 4K to 4K, resize live, inspect actual decoded dimensions and detect black video. Test the three-frame minimum above 1080p against current Windows behavior.

Compare [browser sources](../../reference/browser-sources.md) on a moving frame counter, transparent graphics, reload and host loss. Measure four sources alongside eight Zoom feeds at 1080p60. Record late, repeated and missing frames. Choose a replacement host only if measured WKWebView behavior requires it. Keep future OGraf work outside this baseline.

## Release and prevent drift

Use C19–C20 and [Mac acceptance](../../qa/macos-1.0-owner-acceptance.md) to verify single-instance behavior (#1312), permissions, diagnostics, upgrade, uninstall and rollback on a clean Mac and an upgraded one. Resolve the text golden (#1363) without relaxing tolerance to force a pass. Compare Account behavior with the dormant Windows launch gate. Track platform L4 separately from the Phase 1 shell baseline.

Run the full Release native suite including realtime tests before signing. Repeat the show with the signed, notarized package. Retain machine model, OS, build SHA, output settings, frame traces, audio captures and logs with the verdict. Publish a support matrix limited to tested combinations. A passing 1080p show does not qualify 4K.

At every Windows release tag, compare changes in native-shell, native/src, contracts and mac-shell against the last qualified pair. Add a Mac impact field to feature reviews and replay shared fixtures on both platforms. Link every remaining difference to evidence, an owner-approved exception or an issue in the existing backlog. Revisit required Mac CI only after the owner lifts the hold and the jobs are reliable.
