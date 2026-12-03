// MediaAudition — audible audition of a bin asset on the MONITOR output device
// (C16a IO-7; Windows plays the preview on the default output, a defect we do
// not copy). Owner decisions: on by default, plays even when Monitor is off,
// plays on the monitor device only, and never reaches Program.
//
// Audition is local AVPlayer sound, outside the core's mix, so it can only reach
// Program if something captures the device it plays on. OWNER RULE: audition is
// silent only when the monitor device is a LOOPBACK device, or is itself captured
// as a source by the app and cannot be confirmed to be separate output hardware.
// One hardware interface used for both microphone input and headphone output
// stays audible: a microphone does not capture the headphone output.

import AVFoundation
import CoreAudio
import Foundation

// C16b NOTE: when system-audio capture (ScreenCaptureKit) lands, it MUST exclude this
// process's own audio (excludesCurrentProcessAudio), or an audition would be captured
// into Program no matter which device it plays on. Nothing here detects that capture.

// KNOWN CLASSIFICATION GAPS: Dante Virtual Soundcard and AVB/Milan virtual devices report
// the virtual transport and so read as loopback (false positive: silent although they
// are real network outputs) or, if a driver reports another transport, as hardware.

// ── what kind of device the audition would play on ──────────────────────────

/// Read from Core Audio's `kAudioDevicePropertyTransportType`.
///
/// DETECTED: virtual devices (BlackHole, Loopback, Soundflower and any driver that
/// declares the virtual transport), and aggregate / multi-output devices that contain one.
/// NOT DETECTABLE from device properties: a hardware interface with a built-in loopback
/// mixer (MOTU/Focusrite loopback channels report USB), a virtual driver that declares a
/// hardware transport, another app capturing the output, and system-audio capture
/// (ScreenCaptureKit, C16b). Those stay audible; the operator picks the monitor device.
enum AuditionDeviceKind: Equatable {
    case hardware, loopback, unknown

    static func classify(transportType: UInt32?, subDevices: [AuditionDeviceKind] = []) -> AuditionDeviceKind {
        guard let transportType else { return .unknown }
        switch transportType {
        case kAudioDeviceTransportTypeVirtual:
            return .loopback
        case kAudioDeviceTransportTypeBuiltIn, kAudioDeviceTransportTypeUSB,
             kAudioDeviceTransportTypeFireWire, kAudioDeviceTransportTypePCI,
             kAudioDeviceTransportTypeBluetooth, kAudioDeviceTransportTypeBluetoothLE,
             kAudioDeviceTransportTypeHDMI, kAudioDeviceTransportTypeDisplayPort,
             kAudioDeviceTransportTypeAirPlay, kAudioDeviceTransportTypeThunderbolt:
            return .hardware
        case kAudioDeviceTransportTypeAggregate, kAudioDeviceTransportTypeAutoAggregate:
            if subDevices.contains(.loopback) { return .loopback }
            return !subDevices.isEmpty && subDevices.allSatisfy({ $0 == .hardware }) ? .hardware : .unknown
        default:
            return .unknown
        }
    }
}

// ── the policy ───────────────────────────────────────────────────────────────

struct AuditionAudibility: Equatable {
    let audible: Bool
    let deviceUID: String?      // nil = system default output
    let volume: Float
    let reason: String?
    let routeLabel: String
}

enum AuditionPolicy {
    /// `monitorEnabled` is deliberately not a parameter: audition plays when Monitor is off.
    /// `monitorDeviceKind` is the kind of the EFFECTIVE device (the monitor device, or the
    /// system default output when the monitor device id is empty).
    static func resolve(soundOn: Bool, assetName: String, assetOnProgram: Bool,
                        monitor: MonitorDevicePolicy.Resolution, defaultOutputUID: String?,
                        monitorDeviceKind: AuditionDeviceKind,
                        monitorVolume: Double, monitorFeedbackRisk: Bool,
                        programInputDeviceUIDs: Set<String>) -> AuditionAudibility {
        let label = "on \(monitor.deviceName) (monitor)"
        func silent(_ reason: String?) -> AuditionAudibility {
            AuditionAudibility(audible: false, deviceUID: nil, volume: 0, reason: reason, routeLabel: label)
        }
        guard soundOn else { return silent(nil) }
        if assetOnProgram { return silent("\(assetName) is on Program; the monitor already carries it.") }
        if monitorFeedbackRisk {
            return silent("Audition is silent: the monitor output is being captured into Program.")
        }
        let effective = monitor.deviceId.isEmpty ? defaultOutputUID : monitor.deviceId
        if monitorDeviceKind == .loopback {
            return silent("Audition is silent: \(monitor.deviceName) is a loopback device, so the sound could be captured into Program.")
        }
        if monitorDeviceKind == .unknown, !programInputDeviceUIDs.isEmpty {
            if let effective {
                if programInputDeviceUIDs.contains(effective) {
                    return silent("Audition is silent: \(monitor.deviceName) is also the local audio source and could not be confirmed as separate output hardware.")
                }
            } else {
                return silent("Audition is silent: the output device could not be confirmed while a local audio source is on.")
            }
        }
        return AuditionAudibility(audible: true,
                                  // Pinned to the RESOLVED uid even for "system default": an unpinned player
                                  // would follow a default change by itself before the policy could re-run.
                                  deviceUID: effective,
                                  volume: Float(min(max(monitorVolume, 0), 1)),
                                  reason: nil, routeLabel: label)
    }
}

/// What the harness plays through: nothing.
final class NullAuditionOutput: AuditionOutput {
    var isMuted = false
    var volume: Float = 1
    var audioOutputDeviceUniqueID: String?
    func play() {}
    func pause() {}
    func seekToStart() {}
    var positionSeconds: Double { 0 }
    var durationSeconds: Double? { nil }
}

// ── the engine ───────────────────────────────────────────────────────────────

protocol AuditionOutput: AnyObject {
    var isMuted: Bool { get set }
    var volume: Float { get set }
    var audioOutputDeviceUniqueID: String? { get set }
    func play()
    func pause()
    func seekToStart()
    var positionSeconds: Double { get }
    var durationSeconds: Double? { get }
}

extension AVPlayer: AuditionOutput {
    func seekToStart() { seek(to: .zero) }
    var positionSeconds: Double {
        let seconds = currentTime().seconds
        return seconds.isFinite ? max(0, seconds) : 0
    }
    var durationSeconds: Double? {
        guard let seconds = currentItem?.duration.seconds, seconds.isFinite, seconds > 0 else { return nil }
        return seconds
    }
}

/// One local player for the selected asset. ORDER MATTERS: the player is created muted,
/// and whenever the result is not audible it is muted BEFORE anything else (a clip that
/// just went to Program must not be heard in the room for even one more buffer).
@MainActor
final class MediaAuditionEngine: ObservableObject {
    var makeOutput: (URL) -> AuditionOutput
    private(set) var output: AuditionOutput?
    var avPlayer: AVPlayer? { output as? AVPlayer }
    @Published private(set) var positionSeconds: Double = 0
    @Published private(set) var durationSeconds: Double?
    var onEnded: (() -> Void)?

    private var currentURL: URL?
    private var appliedPlaying = false
    private var timer: Timer?
    private var endObserver: NSObjectProtocol?

    nonisolated static func avPlayerOutput(_ url: URL) -> AuditionOutput {
        let player = AVPlayer(url: url)
        player.actionAtItemEnd = .pause
        return player
    }

    init(makeOutput: @escaping (URL) -> AuditionOutput = MediaAuditionEngine.avPlayerOutput) {
        self.makeOutput = makeOutput
    }

    deinit {
        timer?.invalidate()
        if let endObserver { NotificationCenter.default.removeObserver(endObserver) }
    }

    func update(url: URL?, playing: Bool, audibility: AuditionAudibility) {
        guard let url else { teardown(); return }
        if url != currentURL {
            teardown()
            let fresh = makeOutput(url)
            fresh.isMuted = true
            output = fresh
            currentURL = url
            appliedPlaying = false
            if let item = (fresh as? AVPlayer)?.currentItem {
                endObserver = NotificationCenter.default.addObserver(
                    forName: .AVPlayerItemDidPlayToEndTime, object: item, queue: .main) { [weak self] _ in
                    Task { @MainActor in self?.onEnded?() }
                }
            }
        }
        guard let output else { return }
        if audibility.audible {
            if output.audioOutputDeviceUniqueID != audibility.deviceUID {
                output.audioOutputDeviceUniqueID = audibility.deviceUID
            }
            if output.volume != audibility.volume { output.volume = audibility.volume }
            if output.isMuted { output.isMuted = false }
        } else if !output.isMuted {
            output.isMuted = true
        }
        if playing != appliedPlaying {
            appliedPlaying = playing
            if playing { output.play() } else { output.pause() }
        }
        syncTimer()
    }

    private func teardown() {
        if let output {
            if !output.isMuted { output.isMuted = true }
            output.pause()
        }
        output = nil
        currentURL = nil
        appliedPlaying = false
        if let endObserver { NotificationCenter.default.removeObserver(endObserver) }
        endObserver = nil
        timer?.invalidate(); timer = nil
        if positionSeconds != 0 { positionSeconds = 0 }
        if durationSeconds != nil { durationSeconds = nil }
    }

    private func syncTimer() {
        guard let output else { return }
        if appliedPlaying {
            if timer == nil {
                timer = Timer.scheduledTimer(withTimeInterval: 0.25, repeats: true) { [weak self] _ in
                    Task { @MainActor in self?.poll() }
                }
            }
        } else {
            timer?.invalidate(); timer = nil
        }
        poll(output)
    }

    private func poll() { if let output { poll(output) } }

    private func poll(_ output: AuditionOutput) {
        let position = output.positionSeconds
        if abs(position - positionSeconds) > 0.01 { positionSeconds = position }
        let duration = output.durationSeconds
        if duration != durationSeconds { durationSeconds = duration }
    }
}

// ── copy and keys (Task 9) ───────────────────────────────────────────────────

enum AuditionCopy {
    /// "0:07 / 1:32", or "0:07" when the length is unknown.
    static func position(_ seconds: Double, duration: Double?) -> String {
        func clock(_ value: Double) -> String {
            let total = Int(max(0, value).rounded(.down))
            return "\(total / 60):" + String(format: "%02d", total % 60)
        }
        guard let duration else { return clock(seconds) }
        return "\(clock(seconds)) / \(clock(duration))"
    }

    static func soundToggleLabel(on: Bool) -> String { on ? "Audition sound on" : "Audition sound off" }

    static let help = "Pause or resume the clip on Program; off Program, audition it on the monitor output"
}

enum MediaKeyDecision: Equatable { case ignore, swallow, toggleAudition }

enum MediaKeys {
    static func decide(_ event: TransportKeyEvent, isMediaTab: Bool, hasSelection: Bool) -> MediaKeyDecision {
        guard isMediaTab, hasSelection, !event.isTextEntryFocus,
              event.kind == .space, event.modifiers.isEmpty else { return .ignore }
        return event.isRepeat ? .swallow : .toggleAudition
    }
}
