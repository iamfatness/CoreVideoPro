// C16a PR C: audible audition (IO-7). Policy, engine order, model wiring, keys.
// Every output here is a FakeAuditionOutput: no test ever plays sound.

import CoreAudio
import Foundation

final class FakeAuditionOutput: AuditionOutput {
    private(set) var log: [String] = []
    private var _muted = false, _volume: Float = 1, _device: String?
    var isMuted: Bool { get { _muted } set { _muted = newValue; log.append("mute:\(newValue)") } }
    var volume: Float { get { _volume } set { _volume = newValue; log.append("volume:\(newValue)") } }
    var audioOutputDeviceUniqueID: String? {
        get { _device }
        set { _device = newValue; log.append("device:\(newValue ?? "default")") }
    }
    func play() { log.append("play") }
    func pause() { log.append("pause") }
    func seekToStart() { log.append("seekToStart") }
    var positionSeconds: Double { 0 }
    var durationSeconds: Double? { nil }
    func clearLog() { log = [] }
}

extension ShellTests {

    @MainActor
    static var c16aAuditionCases: [(String, () -> Void)] {
        [
            ("c16a-audition/policy-audible-on-monitor-device", testAuditionPolicyAudibleOnMonitorDevice),
            ("c16a-audition/policy-system-default", testAuditionPolicySystemDefault),
            ("c16a-audition/policy-sound-off", testAuditionPolicySoundOff),
            ("c16a-audition/policy-on-program", testAuditionPolicyOnProgram),
            ("c16a-audition/policy-feedback-risk", testAuditionPolicyFeedbackRisk),
            ("c16a-audition/policy-loopback-device-is-silent", testAuditionPolicyLoopbackSilent),
            ("c16a-audition/policy-hardware-interface-both-ways-audible", testAuditionPolicyOneInterfaceBothWaysAudible),
            ("c16a-audition/policy-captured-unconfirmed-device-is-silent", testAuditionPolicyCapturedUnconfirmedSilent),
            ("c16a-audition/policy-fallback-onto-loopback-default", testAuditionPolicyFallbackOntoLoopbackDefault),
            ("c16a-audition/policy-unknown-default-fails-closed", testAuditionPolicyUnknownDefaultFailsClosed),
            ("c16a-audition/policy-volume-clamped", testAuditionPolicyVolumeClamped),
            ("c16a-audition/device-kind-from-transport-type", testAuditionDeviceKindFromTransportType),
            ("c16a-audition/engine-audible-order", testAuditionEngineAudibleOrder),
            ("c16a-audition/engine-silent-mutes-before-play", testAuditionEngineSilentMutesBeforePlay),
            ("c16a-audition/engine-idempotent", testAuditionEngineIdempotent),
            ("c16a-audition/default-on-and-monitor-off", testAuditionDefaultOnAndMonitorOff),
            ("c16a-audition/take-to-program-mutes-first", testAuditionTakeToProgramMutesFirst),
            ("c16a-audition/device-change-reroutes", testAuditionDeviceChangeReroutes),
            ("c16a-audition/feedback-risk-snapshot-mutes", testAuditionFeedbackRiskSnapshotMutes),
            ("c16a-audition/leaving-tab-and-end-stop", testAuditionLeavingTabAndEndStop),
            ("c16a-audition/copy", testAuditionCopy),
            ("c16a-audition/space-key", testAuditionSpaceKey),
            ("c16a-audition/space-monitor-lifecycle", testAuditionSpaceMonitorLifecycle),
            ("c16a-audition/space-on-air-clip-sends-nothing", testAuditionSpaceOnAirClipSendsNothing),
            ("c16a-audition/background-on-program-counts", testAuditionProgramBackgroundCountsAsOnProgram),
            ("c16a-audition/pins-resolved-default-and-follows-change", testAuditionPinsDefaultAndFollowsChange),
            ("c16a-audition/capture-audio-sources-count-as-inputs", testAuditionCaptureAudioSourcesCountAsInputs),
            ("c16a-audition/device-reads-are-cached", testAuditionDeviceReadsAreCached),
            ("c16a-audition/sends-no-transport-and-no-route", testAuditionSendsNoTransportAndNoRoute),
        ]
    }

    // ── Task 7: policy ──────────────────────────────────────────────────────

    private static let motu = MonitorDevicePolicy.Resolution(deviceId: "motu-uid", deviceName: "MOTU M2", fallbackWarning: nil)
    private static let systemDefault = MonitorDevicePolicy.Resolution(deviceId: "", deviceName: "System default output", fallbackWarning: nil)

    private static func policy(soundOn: Bool = true, onProgram: Bool = false,
                               monitor: MonitorDevicePolicy.Resolution = motu, defaultUID: String? = "builtin-uid",
                               kind: AuditionDeviceKind = .hardware, volume: Double = 0.7, risk: Bool = false,
                               inputs: Set<String> = []) -> AuditionAudibility {
        AuditionPolicy.resolve(soundOn: soundOn, assetName: "Sting", assetOnProgram: onProgram, monitor: monitor,
                               defaultOutputUID: defaultUID, monitorDeviceKind: kind, monitorVolume: volume,
                               monitorFeedbackRisk: risk, programInputDeviceUIDs: inputs)
    }

    private static func testAuditionPolicyAudibleOnMonitorDevice() {
        let result = policy()
        expect(result.audible, "audible"); expectEqual(result.deviceUID, "motu-uid", "device")
        expectEqual(result.volume, 0.7, "volume"); expect(result.reason == nil, "no reason")
        expectEqual(result.routeLabel, "on MOTU M2 (monitor)", "label")
    }
    private static func testAuditionPolicySystemDefault() {
        let result = policy(monitor: systemDefault)
        expect(result.audible, "audible")
        expectEqual(result.deviceUID, "builtin-uid", "pinned to the resolved default, never left to follow it")
        expect(policy(monitor: systemDefault, defaultUID: nil).deviceUID == nil, "nil only when the default is unknown")
    }
    private static func testAuditionPolicySoundOff() {
        let result = policy(soundOn: false)
        expect(!result.audible, "silent"); expect(result.reason == nil, "no reason: the operator chose it")
    }
    private static func testAuditionPolicyOnProgram() {
        let result = policy(onProgram: true)
        expect(!result.audible, "silent")
        expectEqual(result.reason, "Sting is on Program; the monitor already carries it.", "reason")
    }
    private static func testAuditionPolicyFeedbackRisk() {
        let result = policy(risk: true)
        expect(!result.audible, "silent")
        expectEqual(result.reason, "Audition is silent: the monitor output is being captured into Program.", "reason")
    }
    /// Owner rule, case 1: a loopback monitor device is silent, whether or not anything is captured.
    private static func testAuditionPolicyLoopbackSilent() {
        for inputs: Set<String> in [[], ["motu-uid"]] {
            let result = policy(kind: .loopback, inputs: inputs)
            expect(!result.audible, "loopback silent (inputs \(inputs))")
            expectEqual(result.reason, "Audition is silent: MOTU M2 is a loopback device, so the sound could be captured into Program.", "reason")
        }
    }
    /// Owner rule, case 2: one hardware interface for microphone in and headphones out stays audible.
    private static func testAuditionPolicyOneInterfaceBothWaysAudible() {
        let result = policy(kind: .hardware, inputs: ["motu-uid"])
        expect(result.audible, "the same hardware interface as the local source stays audible")
        expectEqual(result.deviceUID, "motu-uid", "still on the monitor device")
        let onDefault = policy(monitor: systemDefault, kind: .hardware, inputs: ["builtin-uid"])
        expect(onDefault.audible, "built-in output + built-in microphone stays audible")
    }
    /// Owner rule, case 3: the device is captured by the app and nothing says it is separate hardware.
    private static func testAuditionPolicyCapturedUnconfirmedSilent() {
        let result = policy(kind: .unknown, inputs: ["motu-uid"])
        expect(!result.audible, "captured and unconfirmed: silent")
        expectEqual(result.reason, "Audition is silent: MOTU M2 is also the local audio source and could not be confirmed as separate output hardware.", "reason")
        expect(policy(kind: .unknown, inputs: ["other-uid"]).audible, "an unrelated source does not silence it")
        expect(policy(kind: .unknown).audible, "unconfirmed but nothing captured: audible")
    }
    /// Review focus 4: the monitor device unplugged, the fallback (system default) is a loopback device.
    private static func testAuditionPolicyFallbackOntoLoopbackDefault() {
        let result = policy(monitor: systemDefault, defaultUID: "bh-uid", kind: .loopback)
        expect(!result.audible, "the fallback output is loopback: silent")
        expect(result.reason?.contains("System default output") == true, "names the fallback")
        expect(policy(monitor: systemDefault, defaultUID: "builtin-uid", kind: .hardware, inputs: ["builtin-uid"]).audible,
               "fallback onto the shared hardware interface stays audible")
    }
    private static func testAuditionPolicyUnknownDefaultFailsClosed() {
        let closed = policy(monitor: systemDefault, defaultUID: nil, kind: .unknown, inputs: ["x"])
        expect(!closed.audible, "silent")
        expectEqual(closed.reason, "Audition is silent: the output device could not be confirmed while a local audio source is on.", "reason")
        expect(policy(monitor: systemDefault, defaultUID: nil, kind: .unknown).audible, "no inputs: audible")
    }
    private static func testAuditionPolicyVolumeClamped() {
        expectEqual(policy(volume: 1.4).volume, 1.0, "clamped high")
        expectEqual(policy(volume: -1).volume, 0, "clamped low")
    }

    /// What can be read from Core Audio, case by case (and what cannot is in AuditionDeviceKind's comment).
    private static func testAuditionDeviceKindFromTransportType() {
        typealias K = AuditionDeviceKind
        expectEqual(K.classify(transportType: kAudioDeviceTransportTypeVirtual), .loopback, "virtual (BlackHole-class)")
        for (name, type) in [("built-in", kAudioDeviceTransportTypeBuiltIn), ("usb", kAudioDeviceTransportTypeUSB),
                             ("bluetooth", kAudioDeviceTransportTypeBluetooth), ("hdmi", kAudioDeviceTransportTypeHDMI),
                             ("thunderbolt", kAudioDeviceTransportTypeThunderbolt), ("airplay", kAudioDeviceTransportTypeAirPlay)] {
            expectEqual(K.classify(transportType: type), .hardware, name)
        }
        expectEqual(K.classify(transportType: kAudioDeviceTransportTypeAggregate, subDevices: [.hardware, .loopback]), .loopback,
                    "aggregate containing a loopback device")
        expectEqual(K.classify(transportType: kAudioDeviceTransportTypeAggregate, subDevices: [.hardware, .hardware]), .hardware,
                    "aggregate of hardware")
        expectEqual(K.classify(transportType: kAudioDeviceTransportTypeAggregate, subDevices: [.hardware, .unknown]), .unknown,
                    "aggregate with an unreadable member")
        expectEqual(K.classify(transportType: kAudioDeviceTransportTypeAggregate, subDevices: []), .unknown, "aggregate with no list")
        expectEqual(K.classify(transportType: nil), .unknown, "property unreadable")
        expectEqual(K.classify(transportType: kAudioDeviceTransportTypeUnknown), .unknown, "unknown transport")
        expectEqual(MonitorOutputDevices.auditionDeviceKind(uid: "no-such-device-uid"), .unknown, "a UID Core Audio does not know")
    }

    // ── Task 8: engine and model ────────────────────────────────────────────

    private static func audible(_ uid: String? = "motu-uid", _ volume: Float = 0.7) -> AuditionAudibility {
        AuditionAudibility(audible: true, deviceUID: uid, volume: volume, reason: nil, routeLabel: "")
    }
    private static let silentResult = AuditionAudibility(audible: false, deviceUID: nil, volume: 0, reason: nil, routeLabel: "")
    private static let clipURL = URL(fileURLWithPath: "/b/stinger/s.mp4")

    @MainActor private static func testAuditionEngineAudibleOrder() {
        let fake = FakeAuditionOutput()
        let engine = MediaAuditionEngine(makeOutput: { _ in fake })
        engine.update(url: clipURL, playing: true, audibility: audible())
        expectEqual(fake.log, ["mute:true", "device:motu-uid", "volume:0.7", "mute:false", "play"], "order")
    }
    @MainActor private static func testAuditionEngineSilentMutesBeforePlay() {
        let fake = FakeAuditionOutput()
        let engine = MediaAuditionEngine(makeOutput: { _ in fake })
        engine.update(url: clipURL, playing: true, audibility: silentResult)
        expectEqual(fake.log, ["mute:true", "play"], "muted first, then the picture plays")
        expect(fake.isMuted, "muted throughout")
    }
    @MainActor private static func testAuditionEngineIdempotent() {
        let fake = FakeAuditionOutput()
        let engine = MediaAuditionEngine(makeOutput: { _ in fake })
        engine.update(url: clipURL, playing: true, audibility: audible())
        let before = fake.log
        engine.update(url: clipURL, playing: true, audibility: audible())
        expectEqual(fake.log, before, "nothing changed, nothing called")
    }

    /// A model whose local output is a fake and whose Core Audio reads are pinned.
    @MainActor private static func auditionModel(_ base: AppModel? = nil) -> (AppModel, FakeAuditionOutput) {
        let model = base ?? cueModel()
        let fake = FakeAuditionOutput()
        model.audition.makeOutput = { _ in fake }
        model.defaultOutputUIDForTesting = { "builtin-uid" }
        model.deviceKindForTesting = { _ in .hardware }
        return (model, fake)
    }

    @MainActor private static func testAuditionDefaultOnAndMonitorOff() {
        let (model, fake) = auditionModel()
        expect(!model.monitorEnabled, "Monitor is off")
        model.playMediaAsset("clip")
        expect(model.auditionAudibility.audible, "audible with Monitor off")
        expect(!fake.isMuted, "unmuted"); expectEqual(model.mediaStatus, "Auditioning Sting", "status")
        expectEqual(fake.audioOutputDeviceUniqueID, "builtin-uid", "pinned to the resolved system default")
        fake.clearLog()
        model.setAuditionSound(false)
        expect(fake.isMuted, "sound off mutes"); expect(!fake.log.contains("pause"), "the picture keeps playing")
        expect(model.selectedMediaPlaying, "still playing")
    }

    @MainActor private static func testAuditionTakeToProgramMutesFirst() {
        let core = FakeTakeCore()
        let (model, fake) = auditionModel(takeModel(core))
        model.mediaAssets = cueModel().mediaAssets
        model.playMediaAsset("clip")
        expect(!fake.isMuted, "audible before the Take")
        model.scenes[0].layers.append(SceneLayer(id: "s1-layer-9", slotId: nil, mediaAssetId: "clip"))
        fake.clearLog()
        mediaRunTake(model)
        expectEqual(fake.log.first, "mute:true", "the first thing after the Take is the mute")
        expect(fake.isMuted, "muted")
        expectEqual(model.auditionAudibility.reason, "Sting is on Program; the monitor already carries it.", "reason")
    }

    @MainActor private static func testAuditionDeviceChangeReroutes() {
        let (model, fake) = auditionModel()
        model.monitorDeviceChoice = "motu-uid"
        model.monitorDeviceChoiceName = "MOTU M2"
        model.monitorOutputDevices = [MonitorOutputDevice(id: "motu-uid", name: "MOTU M2")]
        model.playMediaAsset("clip")
        expectEqual(fake.audioOutputDeviceUniqueID, "motu-uid", "on the monitor device")
        model.applyMonitorOutputDevices([])                                  // unplugged: system default
        expectEqual(fake.audioOutputDeviceUniqueID, "builtin-uid", "follows the fallback, pinned to the default's UID")
        expect(!fake.isMuted, "still audible on a hardware default")
        // The fallback is a loopback device: silent, with the reason.
        model.deviceKindForTesting = { $0 == "builtin-uid" ? .loopback : .hardware }
        model.refreshAudition()
        expect(fake.isMuted, "fallback onto a loopback device is silent")
        expect(model.auditionAudibility.reason?.contains("loopback device") == true, "reason")
        // The fallback is the local source's device and cannot be confirmed: silent. Confirmed hardware: audible.
        model.deviceKindForTesting = { _ in .unknown }
        model.setLocalAudio(enabled: true, device: AudioInputDevice(id: "builtin-uid", name: "Built-in"))
        expect(fake.isMuted, "captured and unconfirmed: silent")
        expectEqual(model.auditionAudibility.reason,
                    "Audition is silent: System default output is also the local audio source and could not be confirmed as separate output hardware.", "reason")
        model.deviceKindForTesting = { _ in .hardware }
        model.refreshAudition()
        expect(!fake.isMuted, "one hardware interface for both: audible again")
    }

    @MainActor private static func testAuditionFeedbackRiskSnapshotMutes() {
        let (model, fake) = auditionModel()
        model.playMediaAsset("clip")
        expect(!fake.isMuted, "audible")
        model.applySnapshotForTesting(["audioMixSession": ["monitorFeedbackRisk": true]])
        expect(fake.isMuted, "the core says the monitor is captured: muted")
    }

    @MainActor private static func testAuditionLeavingTabAndEndStop() {
        let (model, fake) = auditionModel()
        model.selectedTab = .media
        model.playMediaAsset("clip")
        fake.clearLog()
        model.selectedTab = .audio
        expect(!model.selectedMediaPlaying, "stopped"); expect(fake.log.contains("pause"), "paused")
        expectEqual(model.mediaStatus, "Sting audition paused", "status")
        model.selectedTab = .media
        model.playMediaAsset("clip")
        fake.clearLog()
        model.audition.onEnded?()
        expect(!model.selectedMediaPlaying, "ended"); expect(fake.log.contains("seekToStart"), "rewound")
        expectEqual(model.mediaStatus, "Sting audition ended", "status")
    }

    // ── Task 9: copy and keys ───────────────────────────────────────────────

    private static func testAuditionCopy() {
        expectEqual(AuditionCopy.position(7, duration: 92), "0:07 / 1:32", "with duration")
        expectEqual(AuditionCopy.position(7, duration: nil), "0:07", "unknown duration")
        expectEqual(AuditionCopy.soundToggleLabel(on: true), "Audition sound on", "on")
        expectEqual(AuditionCopy.soundToggleLabel(on: false), "Audition sound off", "off")
        expect(AuditionCopy.help.contains("monitor output") && !AuditionCopy.help.contains("muted"), "help")
    }

    private static func testAuditionSpaceKey() {
        func key(_ kind: TransportKeyEvent.Kind = .space, mods: TransportKeyEvent.Modifiers = [],
                 repeats: Bool = false, text: Bool = false) -> TransportKeyEvent {
            TransportKeyEvent(kind: kind, modifiers: mods, isRepeat: repeats, isStudioTab: false, isTextEntryFocus: text)
        }
        expectEqual(MediaKeys.decide(key(), isMediaTab: true, hasSelection: true), .toggleAudition, "plain Space")
        expectEqual(MediaKeys.decide(key(repeats: true), isMediaTab: true, hasSelection: true), .swallow, "repeat")
        expectEqual(MediaKeys.decide(key(text: true), isMediaTab: true, hasSelection: true), .ignore, "text entry")
        expectEqual(MediaKeys.decide(key(mods: [.command]), isMediaTab: true, hasSelection: true), .ignore, "Cmd+Space")
        expectEqual(MediaKeys.decide(key(), isMediaTab: false, hasSelection: true), .ignore, "not the Media tab")
        expectEqual(MediaKeys.decide(key(), isMediaTab: true, hasSelection: false), .ignore, "no selection")
        expectEqual(MediaKeys.decide(key(.returnKey), isMediaTab: true, hasSelection: true), .ignore, "Return")
    }

    @MainActor private static func testAuditionSpaceMonitorLifecycle() {
        let model = AppModel()
        model.selectedTab = .zoom
        model.syncMediaKeys()
        expect(!model.mediaKeys.isInstalled, "not installed off Media")
        model.selectedTab = .media
        model.syncMediaKeys()
        expect(model.mediaKeys.isInstalled, "installed on Media")
        model.syncMediaKeys()
        expect(model.mediaKeys.isInstalled, "second sync keeps one monitor")
        model.selectedTab = .audio
        model.syncMediaKeys()
        expect(!model.mediaKeys.isInstalled, "removed when leaving Media")
        model.mediaKeys.remove()
    }

    // ── Task 10: audition never reaches Program (shell side) ────────────────

    private static func spaceKey() -> TransportKeyEvent {
        TransportKeyEvent(kind: .space, modifiers: [], isRepeat: false, isStudioTab: false, isTextEntryFocus: false)
    }

    /// A clip rolling on Program: Space must never send the on-air pause.
    @MainActor private static func testAuditionSpaceOnAirClipSendsNothing() {
        let (model, fake) = auditionModel()
        model.applySnapshotForTesting(["profile": ["capabilityStates": ["media-clip-playback": ["state": "available"]]]])
        model.ensureLayers(for: "s2")
        model.scenes[1].layers.append(SceneLayer(id: "s2-layer-9", slotId: nil, mediaAssetId: "clip"))
        model.applySnapshotForTesting(["mediaSources": [["sourceId": "media:clip", "mediaAssetId": "clip",
                                                         "state": "live", "onProgram": true]]])
        var sends = 0
        model.mediaTransportSendForTesting = { _ in sends += 1; return [:] }
        model.selectedTab = .media
        model.selectMediaAsset("clip")
        let before = model.selectedMediaPlaying
        expect(before, "the on-air clip reads playing")
        expect(model.handleMediaKey(spaceKey()), "Space is consumed")
        RunLoop.main.run(until: Date().addingTimeInterval(0.2))
        expectEqual(sends, 0, "no set-media-transport reaches the on-air clip")
        expectEqual(model.selectedMediaPlaying, before, "state untouched")
        expect(fake.isMuted, "and the local copy stays muted")
        // Off Program, Space does toggle the audition.
        model.selectedTab = .media
        model.selectMediaAsset("logo")   // a still: no playback, Space ignored
        model.mediaAssets[0] = model.mediaAssets[0]
        model.scenes[1].layers.removeAll()
        model.applySnapshotForTesting(["mediaSources": [] as [JSONObject]])
        model.selectMediaAsset("clip")
        expect(model.handleMediaKey(spaceKey()), "consumed off Program")
        expect(model.selectedMediaPlaying, "off-Program Space starts the audition")
        expectEqual(sends, 0, "still no transport command")
    }

    @MainActor private static func testAuditionProgramBackgroundCountsAsOnProgram() {
        let (model, fake) = auditionModel()
        model.scenes[1].backgroundAssetId = "clip"      // Program is s2
        model.playMediaAsset("clip")
        expect(!model.auditionAudibility.audible, "a Program background is on Program")
        expectEqual(model.auditionAudibility.reason, "Sting is on Program; the monitor already carries it.", "reason")
        expect(fake.isMuted, "muted")
    }

    @MainActor private static func testAuditionPinsDefaultAndFollowsChange() {
        let (model, fake) = auditionModel()
        model.defaultOutputUIDForTesting = { "builtin-uid" }
        model.playMediaAsset("clip")
        expectEqual(fake.audioOutputDeviceUniqueID, "builtin-uid", "pinned")
        model.defaultOutputUIDForTesting = { "usb-uid" }
        model.defaultOutputDeviceChanged()
        expectEqual(fake.audioOutputDeviceUniqueID, "usb-uid", "re-routed the moment the default changes")
        model.defaultOutputUIDForTesting = { "bh-uid" }
        model.deviceKindForTesting = { $0 == "bh-uid" ? .loopback : .hardware }
        model.defaultOutputDeviceChanged()
        expect(fake.isMuted, "the new default is loopback: silent immediately")
    }

    @MainActor private static func testAuditionCaptureAudioSourcesCountAsInputs() {
        let (model, fake) = auditionModel()
        model.deviceKindForTesting = { _ in .unknown }
        model.playMediaAsset("clip")
        expect(!fake.isMuted, "audible with nothing captured")
        model.applySnapshotForTesting(["captureAudioSources": ["sources": [
            ["captureDeviceId": "cam-1", "audioDeviceId": "builtin-uid"] as JSONObject]]])
        expect(fake.isMuted, "a capture source's audio device is a Program input")
    }

    @MainActor private static func testAuditionDeviceReadsAreCached() {
        let (model, _) = auditionModel()
        var reads = 0
        model.defaultOutputUIDForTesting = { reads += 1; return "builtin-uid" }
        model.playMediaAsset("clip")
        let afterFirst = reads
        for _ in 0..<5 { model.refreshAudition() }
        model.applySnapshotForTesting(["audioMixSession": ["monitorEnabled": false]])
        expectEqual(reads, afterFirst, "snapshots and refreshes do not re-read Core Audio")
        model.defaultOutputDeviceChanged()
        expect(reads > afterFirst, "a device change invalidates the cache")
    }

    @MainActor private static func testAuditionSendsNoTransportAndNoRoute() {
        func run(_ act: (AppModel) -> Void) -> [JSONObject] {
            let core = FakeTakeCore()
            let model = takeModel(core)
            model.mediaAssets = cueModel().mediaAssets + [
                MediaAsset(id: "bed", name: "Bed", kind: "audio-bed", relativePath: "audio-bed/b.wav",
                           filePath: "/b/audio-bed/b.wav", naturalWidth: 0, naturalHeight: 0)]
            model.audition.makeOutput = { _ in FakeAuditionOutput() }
            model.defaultOutputUIDForTesting = { "builtin-uid" }
            model.deviceKindForTesting = { _ in .hardware }
            act(model)
            RunLoop.main.run(until: Date().addingTimeInterval(0.3))
            return core.bodies.flatMap { $0["commands"] as? [JSONObject] ?? [] }
        }
        let audition = run { model in
            model.playMediaAsset("bed"); model.playMediaAsset("bed"); model.playMediaAsset("clip")
            model.setAuditionSound(false); model.setAuditionSound(true)
        }
        let baseline = run { $0.selectMediaAsset("clip") }
        expect(!audition.contains { $0["type"] as? String == "set-media-transport" }, "no transport command")
        for command in audition where ["load-scene-graph", "set-preview-scene"].contains(command["type"] as? String ?? "") {
            let routes = command["routes"] as? [JSONObject] ?? []
            let ids = routes.compactMap { $0["mediaAssetId"] as? String } + [(command["background"] as? JSONObject)?["mediaAssetId"] as? String].compactMap { $0 }
            expect(!ids.contains("bed") && !ids.contains("clip"), "no route or background carries the audition asset")
        }
        let types = Set(audition.compactMap { $0["type"] as? String })
        let baseTypes = Set(baseline.compactMap { $0["type"] as? String })
        expectEqual(types, baseTypes, "the same command types as a plain selection")
        expect(!types.isEmpty, "the batches were actually sent (the checks above saw something)")
    }
}


extension ShellTests {

    /// Appended to the main case list by runAndExit().
    @MainActor
    static var c16aCases: [(String, () -> Void)] {
        [
            ("c16a-bed/layer-kind", testSceneLayerKind),
            ("c16a-bed/bus-badge", testMediaBusBadge),
        ]
    }

    private static func testSceneLayerKind() {
        let assets = [bedAsset(), MediaAsset(id: "logo", name: "Logo", kind: "lower-third", relativePath: "lower-third/l.png",
                                             filePath: "/b/lower-third/l.png", naturalWidth: 0, naturalHeight: 0)]
        func kind(_ id: String?) -> SceneLayerKind {
            SceneLayerPresentation.kind(SceneLayer(id: "x", slotId: nil, mediaAssetId: id), assets: assets)
        }
        expectEqual(kind(nil), .source, "a slot or speaker layer")
        expectEqual(kind("logo"), .media(name: "Logo"), "a picture asset")
        expectEqual(kind("bed"), .audioBed(name: "Bed"), "an audio-only asset")
        expectEqual(kind("gone"), .missingMedia, "an asset no longer in the bin")
        expect(SceneLayerPresentation.drawsCanvasBox(.source) && SceneLayerPresentation.drawsCanvasBox(.media(name: "Logo")), "boxes")
        expect(!SceneLayerPresentation.drawsCanvasBox(.audioBed(name: "Bed")) && !SceneLayerPresentation.drawsCanvasBox(.missingMedia), "no box")
    }

    private static func testMediaBusBadge() {
        let on: [JSONObject] = [["mode": "fixed", "mediaAssetId": "bed"]]
        expectEqual(MediaBusBadge.badge(assetId: "bed", programRoutes: on, previewRoutes: on), "PGM", "Program wins")
        expectEqual(MediaBusBadge.badge(assetId: "bed", programRoutes: [], previewRoutes: on), "PVW", "cued")
        expectEqual(MediaBusBadge.badge(assetId: "bed", programRoutes: [], previewRoutes: []), nil, "neither")
    }

    /// Appended to the main case list by runAndExit().
    @MainActor
    static var c16aSyncCases: [(String, () -> Void)] {
        [
            ("c16a-sync/isolated-clamped-reset", testSyncIsolatedClampedReset),
            ("c16a-sync/program-mix-and-snapshot-repair", testSyncProgramMixAndRepair),
            ("c16a-sync/drag-coalesces-to-last", testSyncDragCoalesces),
            ("c16a-sync/two-nudges-before-ack", testSyncTwoNudgesBeforeAck),
            ("c16a-sync/new-core-clears-and-never-resends", testSyncNewCore),
            ("c16a-sync/only-live-zoom-guests", testSyncOnlyGuests),
            ("c16a-sync/wire-and-model-hooks", testSyncWireAndHooks),
            ("c16a-sync/popover-copy-and-slider-direction", testLipSyncCopy),
            ("c16a-sync/buttons-agree-with-slider", testLipSyncButtonsAgreeWithSlider),
            ("c16a-sync/stale-old-core-snapshot-ignored", testSyncStaleSnapshotAfterNewCore),
            ("c16a-sync/popover-closes-when-ineligible", testLipSyncPopoverClosesWhenIneligible),
            ("c16a-sync/popover-closes-on-model-changes", testLipSyncPopoverClosesOnModelChanges),
        ]
    }

    /// A controller over a fake send. The fake echoes the requested offset with
    /// a revision incremented per call; `holdFirst` suspends the first call
    /// until `release()`.
    @MainActor
    private final class SyncFixture {
        var sends: [(String, Int)] = []
        var selected: String? = "101"
        var perGuestIso = true
        var live = true
        var guests: Set<String> = ["101", "202"]
        var holdFirst = false
        var revision: Int64 = 0
        private var held: CheckedContinuation<Void, Never>?
        private(set) var heldWaiting = false
        lazy var controller = GuestAvSyncController(
            send: { [unowned self] id, ms in
                self.sends.append((id, ms))
                self.revision += 1
                let rev = self.revision
                if self.holdFirst {
                    self.holdFirst = false
                    self.heldWaiting = true
                    await withCheckedContinuation { self.held = $0 }
                }
                return GuestAvSyncAck(offsetMs: ms, revision: rev)
            },
            selectedId: { [unowned self] in self.selected },
            perGuestIso: { [unowned self] in self.perGuestIso },
            zoomLive: { [unowned self] in self.live },
            isZoomGuest: { [unowned self] in self.guests.contains($0) })

        func release() { heldWaiting = false; held?.resume(); held = nil }
        var wire: [String] { sends.map { "\($0.0):\($0.1)" } }
    }

    @MainActor
    private static func settle(_ f: SyncFixture, _ what: String) {
        spin(until: { f.controller.isIdle }, limit: 3)
        expect(f.controller.isIdle, "\(what): the controller went idle")
    }

    @MainActor
    private static func testSyncIsolatedClampedReset() {
        let f = SyncFixture(), c = f.controller
        c.nudge(-10); settle(f, "nudge")
        expectEqual(c.offsetMs, -10, "-10 applied")
        expect(c.label.contains("Video 10 ms"), "label names the video delay")
        f.selected = "202"
        expectEqual(c.offsetMs, 0, "another guest is untouched")
        c.set(250); settle(f, "clamp")
        expectEqual(c.offsetMs, 200, "clamped to +200")
        expect(c.label.contains("Audio +200 ms"), "label names the audio delay")
        f.selected = "101"
        expectEqual(c.offsetMs, -10, "101 kept its own trim")
        c.reset(); settle(f, "reset")
        expectEqual(c.offsetMs, 0, "reset")
        expectEqual(f.wire, ["101:-10", "202:200", "101:0"], "the wire")
    }

    @MainActor
    private static func testSyncProgramMixAndRepair() {
        let f = SyncFixture(), c = f.controller
        f.perGuestIso = false
        c.set(80); settle(f, "program mix")
        expectEqual(f.sends.count, 0, "program mix sends nothing")
        expect(c.explanation.contains("program mix"), "explains why")
        f.perGuestIso = true
        c.applySnapshot(revision: 1, settings: [("101", -70)])
        expectEqual(c.offsetMs, -70, "snapshot repairs")
        f.revision = 1                        // the next reply is revision 2
        c.nudge(10); settle(f, "nudge")
        expectEqual(c.offsetMs, -60, "nudge from the snapshot value")
        c.applySnapshot(revision: 1, settings: [("101", -70)])
        expectEqual(c.offsetMs, -60, "an older snapshot is ignored")
        c.applySnapshot(revision: 3, settings: [])
        expectEqual(c.offsetMs, 0, "a rejoin clears the trim")
        c.clearSession()
        expectEqual(c.offsetMs, 0, "clearSession")
        expectEqual(c.status, "", "status cleared")
    }

    @MainActor
    private static func testSyncDragCoalesces() {
        let f = SyncFixture(), c = f.controller
        f.holdFirst = true
        c.set(10)
        spin(until: { f.heldWaiting }, limit: 3)
        expect(f.heldWaiting, "the first request is in flight")
        c.set(20); c.set(30); c.set(40)
        expectEqual(c.targetMs, 40, "the slider shows the last value at once")
        f.release()
        settle(f, "drag")
        expectEqual(f.wire, ["101:10", "101:40"], "one request in flight; the guest ends on the last value")
        expectEqual(c.offsetMs, 40, "applied")
        // A burst that lands before the first request even starts collapses to one.
        let g = SyncFixture(), d = g.controller
        d.set(10); d.set(20); d.set(30)
        settle(g, "burst")
        expectEqual(g.wire, ["101:30"], "an unstarted burst sends only its last value")
    }

    @MainActor
    private static func testSyncTwoNudgesBeforeAck() {
        let f = SyncFixture(), c = f.controller
        f.holdFirst = true
        c.nudge(10)
        spin(until: { f.heldWaiting }, limit: 3)
        c.nudge(10)
        expectEqual(c.targetMs, 20, "the second nudge stacks on the pending target")
        f.release()
        settle(f, "nudges")
        expectEqual(f.wire, ["101:10", "101:20"], "both steps reach the core in order")
        expectEqual(c.offsetMs, 20, "applied")
    }

    @MainActor
    private static func testSyncNewCore() {
        let f = SyncFixture(), c = f.controller
        c.set(30); settle(f, "set")
        expectEqual(c.offsetMs, 30, "applied")
        let before = f.sends.count
        c.coreGenerationChanged()
        expectEqual(c.offsetMs, 0, "a new core clears the trim")
        expectEqual(f.sends.count, before, "and never re-sends it")
        c.applySnapshot(revision: 0, settings: [("101", 50)])
        expectEqual(c.offsetMs, 50, "the new core's revision 0 is adopted")
        // A held call that lands after the core changed is dropped.
        let g = SyncFixture(), d = g.controller
        g.holdFirst = true
        d.set(30)
        spin(until: { g.heldWaiting }, limit: 3)
        d.coreGenerationChanged()
        g.release()
        settle(g, "held")
        expectEqual(d.offsetMs, 0, "a late ack from the old core is ignored")
    }

    @MainActor
    private static func testSyncOnlyGuests() {
        for id in ["local-machine-audio", "media", "zoom-mix", "capture:cam", "303"] {
            let f = SyncFixture(), c = f.controller
            f.selected = id
            expect(!c.canAdjust, "\(id): cannot adjust")
            expectEqual(c.label, "Guest sync unavailable", "\(id): label")
            c.nudge(10); settle(f, id)
            expectEqual(f.sends.count, 0, "\(id): nothing sent")
        }
        let f = SyncFixture()
        f.live = false
        expectEqual(f.controller.explanation, "Join a Zoom meeting before adjusting a source.", "not in a meeting")
    }

    @MainActor
    private static func testSyncWireAndHooks() {
        let wire = CoreCommands.setZoomGuestAvSyncOffset(participantId: "101", offsetMs: 10)
        expectEqual(wire["type"] as? String, "set-zoom-guest-av-sync-offset", "type")
        let payload = wire["payload"] as? JSONObject
        expectEqual(payload?["participantId"] as? String, "101", "participantId")
        expectEqual(payload?["offsetMs"] as? Int, 10, "offsetMs")
        expect(!CoreCommands.payloadWrappedTypes.contains("set-zoom-guest-av-sync-offset"),
               "not in payloadWrappedTypes: the core's guard text is a bare-participant one")
        let ack = GuestAvSyncAck.decode(["setting": ["participantId": "101", "offsetMs": 10,
                                                      "revision": 3, "speakerEpoch": 1] as JSONObject])
        expectEqual(ack, GuestAvSyncAck(offsetMs: 10, revision: 3), "ack decode")

        let model = AppModel()
        var called = 0
        model.guestAvSyncSendForTesting = { _, ms in called += 1; return GuestAvSyncAck(offsetMs: ms, revision: 99) }
        model.meetingState = "in_meeting"
        model.zoomAudioSourceIds = ["101"]
        model.refreshStrips()
        model.selectAudioStrip("101")
        model.applySnapshotForTesting(["zoomGuestAvSyncRevision": 4,
                                       "zoomGuestAvSync": [["participantId": "101", "offsetMs": 30] as JSONObject]])
        expectEqual(model.guestAvSync.offsetMs, 30, "the snapshot feeds the controller")
        model.applyZoomForTesting(["meetingState": "ended"])
        expectEqual(model.guestAvSync.offsetMs, 0, "meeting end clears")
        model.meetingState = "in_meeting"
        model.zoomAudioSourceIds = ["101"]
        model.refreshStrips()
        model.selectAudioStrip("101")
        model.applySnapshotForTesting(["zoomGuestAvSyncRevision": 5,
                                       "zoomGuestAvSync": [["participantId": "101", "offsetMs": 30] as JSONObject]])
        expectEqual(model.guestAvSync.offsetMs, 30, "set again by a later snapshot")
        model.onConnected()
        expectEqual(model.guestAvSync.offsetMs, 0, "a new core clears")
        RunLoop.main.run(until: Date().addingTimeInterval(0.1))
        expectEqual(called, 0, "and nothing was sent")
    }

    @MainActor
    private static func testLipSyncCopy() {
        expectEqual(GuestLipSyncCopy.title(guestName: "Dana R."), "GUEST LIP SYNC · Dana R.", "title")
        expectEqual(GuestLipSyncCopy.sliderValue(targetMs: 40), -40, "audio later sits on the left")
        expectEqual(GuestLipSyncCopy.targetMs(sliderValue: -43), 40, "snaps to the 10 ms step")
        expectEqual(GuestLipSyncCopy.targetMs(sliderValue: 999), -200, "clamped")
        expectEqual(GuestLipSyncCopy.footnote, "Cleared when the guest rejoins.", "footnote")
    }

    @MainActor
    private static func testLipSyncButtonsAgreeWithSlider() {
        // Left button: the thumb goes left (audio later). Right: right (video later).
        let left = GuestLipSyncCopy.buttonDeltaMs(.left), right = GuestLipSyncCopy.buttonDeltaMs(.right)
        expect(GuestLipSyncCopy.sliderValue(targetMs: left) < 0, "the left button moves the thumb left")
        expect(GuestLipSyncCopy.sliderValue(targetMs: right) > 0, "the right button moves the thumb right")
        expectEqual(GuestLipSyncCopy.buttonAccessibilityLabel(.left), "Audio later 10 ms", "left label")
        expectEqual(GuestLipSyncCopy.buttonAccessibilityLabel(.right), "Video later 10 ms", "right label")
        let f = SyncFixture(), c = f.controller
        c.nudge(left); settle(f, "left")
        expectEqual(c.offsetMs, 10, "left delays the audio")
        expect(c.label.contains("Audio +10 ms"), "label agrees")
        c.nudge(right); c.nudge(right); settle(f, "right")
        expectEqual(c.offsetMs, -10, "right delays the video")
        expect(GuestLipSyncCopy.sliderValue(targetMs: c.targetMs) > 0, "and the thumb sits right of centre")
    }

    @MainActor
    private static func testSyncStaleSnapshotAfterNewCore() {
        let model = AppModel()
        var revision: Int64 = 0
        model.guestAvSyncSendForTesting = { _, ms in revision += 1; return GuestAvSyncAck(offsetMs: ms, revision: revision) }
        model.meetingState = "in_meeting"
        model.zoomAudioSourceIds = ["101"]
        model.refreshStrips()
        model.selectAudioStrip("101")
        let oldSeq = model.issueSnapshotRequest()      // a poll sent to the OLD core
        model.onConnected()                            // the core respawned
        model.applySnapshotForTesting(["zoomGuestAvSyncRevision": 9,
            "zoomGuestAvSync": [["participantId": "101", "offsetMs": 60] as JSONObject]], requestSeq: oldSeq)
        expectEqual(model.guestAvSync.offsetMs, 0, "the old core's late snapshot is ignored")
        let newSeq = model.issueSnapshotRequest()
        model.applySnapshotForTesting(["zoomGuestAvSyncRevision": 0,
            "zoomGuestAvSync": [["participantId": "101", "offsetMs": 20] as JSONObject]], requestSeq: newSeq)
        expectEqual(model.guestAvSync.offsetMs, 20, "the new core's revision 0 is adopted, not masked")
    }

    @MainActor
    private static func testLipSyncPopoverClosesWhenIneligible() {
        let model = AppModel()
        model.meetingState = "in_meeting"
        model.zoomAudioSourceIds = ["101"]
        model.refreshStrips()
        model.selectAudioStrip("101")
        model.guestLipSyncPopoverOpen = true
        model.setZoomAudioMode(.programMix)
        expect(!model.guestLipSyncPopoverOpen, "program mix closes the popover")
        model.setZoomAudioMode(.perGuestIso)
        expect(!model.guestLipSyncPopoverOpen, "and it does not reopen by itself")
        model.guestLipSyncPopoverOpen = true
        model.applyZoomForTesting(["meetingState": "ended"])
        expect(!model.guestLipSyncPopoverOpen, "the meeting ending closes it")
    }

    @MainActor
    private static func openedPopoverModel() -> AppModel {
        let model = AppModel()
        model.meetingState = "in_meeting"
        model.zoomAudioSourceIds = ["101"]
        model.refreshStrips()
        model.selectAudioStrip("101")
        model.guestLipSyncPopoverOpen = true
        expect(model.guestAvSync.canAdjust, "precondition: the guest is adjustable")
        return model
    }

    @MainActor
    private static func testLipSyncPopoverClosesOnModelChanges() {
        let a = openedPopoverModel()
        a.zoomAudioSourceIds = []
        expect(!a.guestLipSyncPopoverOpen, "the guest leaving the audio source set closes it")
        let b = openedPopoverModel()
        b.meetingState = "joining"
        expect(!b.guestLipSyncPopoverOpen, "a meeting state change that is not ended closes it")
        let c = openedPopoverModel()
        c.strips = []
        expect(!c.guestLipSyncPopoverOpen, "the selected strip disappearing closes it")
        // A bare AppModel's onConnected returns (no bridge to wait on).
        AppModel().onConnected()
    }
}
