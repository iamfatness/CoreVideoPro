// C19 Lane E: the audio proof checklist, a port of
// native-shell/CoreVideoPro.MediaCore/Services/AudioValidationChecklistBuilder.cs, and the audio
// warning categories from SupportBundleBuilder.CategorizeAudioWarnings. Inputs are read from the
// core's own snapshot keys (native/src/core/CoreStateCapture.cpp): captureAudioSources.*,
// audioMixSession.*, outputSenderSession.senders[], recording.{active,proof}. Text only: counts
// and fixed sentences; no names.

import Foundation

struct AudioChainInputs {
    // captureAudioSources
    var sourceCount = 0, streamingCount = 0
    var captureFramesReceived = 0.0, routedMasterFrames = 0.0, routedStreamFrames = 0.0, routedMonitorFrames = 0.0
    struct CaptureSource { var streaming = false, framesReceived = 0.0, lastFrameAgeMs = 0.0, signalPresent = false }
    var sources: [CaptureSource] = []
    // audioMixSession
    var mixedFrameCount = 0.0, masterLevel = 0.0, monitorFramesPlayed = 0.0
    var monitorEnabled = false
    var monitorStatus: String?
    struct Participant { var muted = false, inputLevel = 0.0, outputLevel = 0.0, peakDbfs = -60.0 }
    var participants: [Participant] = []
    // outputSenderSession
    var activeSenderCount = 0
    struct Sender { var status = "", audioFramesSent = 0.0 }
    var senders: [Sender] = []
    // recording
    var recordingActive = false
    struct Proof { var audioPresent = false, audioSampleCount = 0.0, audioPacketsObserved = 0.0 }
    var proof: Proof?

    init(_ snap: Snap) {
        sourceCount = snap.int("captureAudioSources.sourceCount") ?? 0
        streamingCount = snap.int("captureAudioSources.streamingCount") ?? 0
        captureFramesReceived = snap.number("captureAudioSources.captureFramesReceived") ?? 0
        routedMasterFrames = snap.number("captureAudioSources.routedMasterFrames") ?? 0
        routedStreamFrames = snap.number("captureAudioSources.routedStreamFrames") ?? 0
        routedMonitorFrames = snap.number("captureAudioSources.routedMonitorFrames") ?? 0
        sources = snap.objects("captureAudioSources.sources").map {
            let s = Snap($0)
            return CaptureSource(streaming: s.bool("captureStreaming") ?? false,
                                 framesReceived: s.number("captureFramesReceived") ?? 0,
                                 lastFrameAgeMs: s.number("captureLastFrameAgeMs") ?? 0,
                                 signalPresent: s.bool("signalPresent") ?? false)
        }
        mixedFrameCount = snap.number("audioMixSession.mixedFrameCount") ?? 0
        masterLevel = snap.number("audioMixSession.masterLevel") ?? 0
        monitorFramesPlayed = snap.number("audioMixSession.monitorFramesPlayed") ?? 0
        monitorEnabled = snap.bool("audioMixSession.monitorEnabled") ?? false
        monitorStatus = snap.string("audioMixSession.monitorStatus")
        participants = snap.objects("audioMixSession.participants").map {
            let p = Snap($0)
            return Participant(muted: p.bool("muted") ?? false, inputLevel: p.number("inputLevel") ?? 0,
                               outputLevel: p.number("outputLevel") ?? 0, peakDbfs: p.number("peakDbfs") ?? -60)
        }
        activeSenderCount = snap.int("outputSenderSession.activeSenderCount") ?? 0
        senders = snap.objects("outputSenderSession.senders").map {
            let s = Snap($0)
            return Sender(status: s.string("status") ?? "", audioFramesSent: s.number("audioFramesSent") ?? 0)
        }
        recordingActive = snap.bool("recording.active") ?? false
        if let proofObject = snap.object("recording.proof") {
            let p = Snap(proofObject)
            proof = Proof(audioPresent: p.bool("audioPresent") ?? false, audioSampleCount: p.number("audioSampleCount") ?? 0,
                          audioPacketsObserved: p.number("audioPacketsObserved") ?? 0)
        }
    }
}

enum AudioChain {
    private static let staleCaptureAgeMs = 1000.0
    private static func n(_ v: Double) -> String { String(Int(v)) }
    private static func hasPrefix(_ s: String, _ p: String) -> Bool { s.lowercased().hasPrefix(p.lowercased()) }

    static func checklist(_ a: AudioChainInputs) -> [String] {
        let capture = captureState(a)
        let programSignal = hasCurrentProgramSignal(a)
        return [capture, programState(a, capture), monitorState(a, capture, programSignal),
                streamState(a, capture, programSignal), recordingState(a, capture)]
    }

    private static func captureState(_ a: AudioChainInputs) -> String {
        if a.sourceCount <= 0 { return "CAPTURE idle" }
        if !a.sources.isEmpty {
            let streaming = a.sources.filter { $0.streaming }
            let stale = streaming.filter { $0.framesReceived > 0 && $0.lastFrameAgeMs > staleCaptureAgeMs }.reduce(0) { $0 + $1.framesReceived }
            if stale > 0 { return "CAPTURE stale \(n(stale))f age>\(Int(staleCaptureAgeMs))ms" }
            let signaled = streaming.filter { $0.framesReceived > 0 && $0.signalPresent }.reduce(0) { $0 + $1.framesReceived }
            if signaled > 0 { return "CAPTURE ok \(n(signaled))f" }
            let silent = streaming.filter { $0.framesReceived > 0 }.reduce(0) { $0 + $1.framesReceived }
            if silent > 0 { return "CAPTURE silent \(n(silent))f" }
            if !streaming.isEmpty { return "CAPTURE wait no PCM" }
            return a.captureFramesReceived > 0 ? "CAPTURE stale \(n(a.captureFramesReceived))f" : "CAPTURE wait source"
        }
        if a.streamingCount > 0 {
            return a.captureFramesReceived > 0 ? "CAPTURE unverified \(n(a.captureFramesReceived))f" : "CAPTURE wait no PCM"
        }
        return a.captureFramesReceived > 0 ? "CAPTURE stale \(n(a.captureFramesReceived))f" : "CAPTURE wait source"
    }

    private static func hasCurrentProgramSignal(_ a: AudioChainInputs) -> Bool {
        a.mixedFrameCount > 0 && (a.masterLevel > 0 || a.participants.contains {
            !$0.muted && ($0.inputLevel > 0 || $0.outputLevel > 0 || $0.peakDbfs > -90)
        })
    }

    private static func isCaptureOk(_ s: String) -> Bool { hasPrefix(s, "CAPTURE ok") }

    private static func programState(_ a: AudioChainInputs, _ capture: String) -> String {
        if hasCurrentProgramSignal(a) { return "PGM ok \(n(a.mixedFrameCount))f" }
        if isCaptureOk(capture) { return a.routedMasterFrames > 0 ? "PGM ok \(n(a.routedMasterFrames))f" : "PGM wait route" }
        for (word, label) in [("silent", "silent source"), ("stale", "stale source"), ("unverified", "unverified source")]
        where hasPrefix(capture, "CAPTURE \(word)") {
            return a.routedMasterFrames > 0 ? "PGM \(label) \(n(a.routedMasterFrames))f" : "PGM wait source"
        }
        return a.captureFramesReceived > 0 ? "PGM wait source" : "PGM wait PCM"
    }

    private static func monitorState(_ a: AudioChainInputs, _ capture: String, _ programSignal: Bool) -> String {
        let captureOk = isCaptureOk(capture)
        if !a.monitorEnabled {
            return captureOk && a.routedMonitorFrames > 0 ? "MON off \(n(a.routedMonitorFrames))f ready" : "MON off"
        }
        if !captureOk && !programSignal {
            return a.captureFramesReceived > 0 || a.routedMonitorFrames > 0 || a.monitorFramesPlayed > 0 ? "MON wait source" : "MON wait route"
        }
        let playing = a.monitorStatus.map { $0.lowercased() == "playing" || $0.lowercased() == "stub-monitor" } ?? false
        if (a.routedMonitorFrames > 0 || programSignal) && a.monitorFramesPlayed > 0 && playing {
            return "MON ok \(n(a.monitorFramesPlayed))f"
        }
        if a.routedMonitorFrames > 0 || programSignal {
            return "MON wait output \(n(a.routedMonitorFrames > 0 ? a.routedMonitorFrames : a.mixedFrameCount))f"
        }
        return "MON wait route"
    }

    private static func streamState(_ a: AudioChainInputs, _ capture: String, _ programSignal: Bool) -> String {
        guard a.activeSenderCount > 0 else { return "STREAM idle" }
        let live = a.senders.filter { $0.status.lowercased() == "live" }
        if live.isEmpty { return "STREAM wait sender" }
        let frames = live.reduce(0) { $0 + $1.audioFramesSent }
        if programSignal {
            if frames > 0 { return "STREAM ok \(n(frames))f" }
            return isCaptureOk(capture) && a.routedStreamFrames <= 0 ? "STREAM wait route" : "STREAM wait sender"
        }
        for (word, label) in [("silent", "silent source"), ("stale", "stale source"), ("unverified", "unverified source")]
        where hasPrefix(capture, "CAPTURE \(word)") {
            return frames > 0 ? "STREAM \(label) \(n(frames))f" : "STREAM wait source"
        }
        if !isCaptureOk(capture) { return frames > 0 ? "STREAM wait source \(n(frames))f" : "STREAM wait source" }
        if a.routedStreamFrames <= 0 { return "STREAM wait route" }
        return frames > 0 ? "STREAM ok \(n(frames))f" : "STREAM wait sender"
    }

    private static func recordingState(_ a: AudioChainInputs, _ capture: String) -> String {
        guard a.recordingActive else { return "RECORD idle" }
        guard let proof = a.proof else {
            return isCaptureOk(capture) && a.routedMasterFrames <= 0 ? "RECORD wait route" : "RECORD wait proof"
        }
        let samples = proof.audioSampleCount, packets = proof.audioPacketsObserved
        if proof.audioPresent && samples > 0 { return "RECORD ok \(n(samples)) samples" }
        if isCaptureOk(capture) && a.routedMasterFrames <= 0 { return "RECORD wait route" }
        for (word, label) in [("silent", "silent source"), ("stale", "stale source"), ("unverified", "unverified source")]
        where hasPrefix(capture, "CAPTURE \(word)") {
            return samples > 0 ? "RECORD \(label) \(n(samples)) samples" : "RECORD wait source"
        }
        if !isCaptureOk(capture) {
            if samples > 0 { return "RECORD wait source \(n(samples)) samples" }
            return packets > 0 ? "RECORD wait source \(n(packets))pkt" : "RECORD wait source"
        }
        return packets > 0 ? "RECORD unverified \(n(packets))pkt" : "RECORD wait writer"
    }

    // ── summaries ────────────────────────────────────────────────────────────

    private static func find(_ list: [String], _ prefix: String) -> String { list.first { hasPrefix($0, prefix) } ?? "" }
    private static func okCapture(_ s: String) -> Bool { hasPrefix(s, "CAPTURE ok") }
    private static func okProgram(_ s: String) -> Bool { hasPrefix(s, "PGM ok") }
    private static func okMonitor(_ s: String) -> Bool { hasPrefix(s, "MON ok") || s.lowercased() == "mon off" || hasPrefix(s, "MON off ") }
    private static func okStream(_ s: String) -> Bool { hasPrefix(s, "STREAM ok") || s.lowercased() == "stream idle" }
    private static func okRecord(_ s: String) -> Bool { hasPrefix(s, "RECORD ok") || s.lowercased() == "record idle" }

    static func fullChain(_ list: [String]) -> String {
        var missing: [String] = []
        if !hasPrefix(find(list, "CAPTURE"), "CAPTURE ok") { missing.append("capture") }
        if !hasPrefix(find(list, "PGM"), "PGM ok") { missing.append("PGM") }
        if !hasPrefix(find(list, "MON"), "MON ok") { missing.append("MON") }
        if !hasPrefix(find(list, "STREAM"), "STREAM ok") { missing.append("stream") }
        if !hasPrefix(find(list, "RECORD"), "RECORD ok") { missing.append("recording") }
        return missing.isEmpty
            ? "Full audio chain validated: capture, PGM, MON, stream, and recording all have current proof."
            : "Full audio chain incomplete: \(missing.joined(separator: ", ")) not yet proven."
    }

    static func firstBlockingStage(_ list: [String]) -> String {
        func fmt(_ stage: String, _ item: String) -> String {
            item.trimmingCharacters(in: .whitespaces).isEmpty ? "First audio block: \(stage) has no telemetry." : "First audio block: \(item)."
        }
        let capture = find(list, "CAPTURE"), program = find(list, "PGM")
        if !okProgram(program) { return okCapture(capture) ? fmt("PGM", program) : fmt("CAPTURE", capture) }
        let monitor = find(list, "MON")
        if !okMonitor(monitor) { return fmt("MON", monitor) }
        let stream = find(list, "STREAM")
        if !okStream(stream) { return fmt("STREAM", stream) }
        let record = find(list, "RECORD")
        if !okRecord(record) { return fmt("RECORD", record) }
        return "No blocking audio stage detected."
    }

    static func acceptance(_ list: [String]) -> String {
        let capture = find(list, "CAPTURE"), program = find(list, "PGM"), monitor = find(list, "MON")
        let stream = find(list, "STREAM"), record = find(list, "RECORD")
        if okProgram(program) && okMonitor(monitor) && okStream(stream) && okRecord(record) {
            let captureValidated = okCapture(capture)
            var validated: [String] = captureValidated ? ["capture"] : []
            validated.append("PGM")
            var idle: [String] = []
            if hasPrefix(monitor, "MON ok") { validated.append("MON") } else { idle.append("monitor") }
            if hasPrefix(stream, "STREAM ok") { validated.append("stream") } else { idle.append("stream") }
            if hasPrefix(record, "RECORD ok") { validated.append("recording") } else { idle.append("record") }
            let note = captureValidated ? "" : " Local capture is optional and remains unvalidated (\(capture))."
            if idle.isEmpty { return "Audio validated: \(validated.joined(separator: ", ")) all have current proof.\(note)" }
            return "Audio validated: \(validated.joined(separator: ", ")). \(idle.joined(separator: ", ")) idle.\(note)"
        }
        let p = "Audio validation incomplete: "
        if hasPrefix(capture, "CAPTURE silent") { return p + "fix source audio first; play signal through the selected source or choose another input/loopback/process." }
        if hasPrefix(capture, "CAPTURE stale") { return p + "source audio is stale; restart or reselect the capture source." }
        if hasPrefix(capture, "CAPTURE unverified") { return p + "capture has PCM counters but no current per-source signal proof." }
        if hasPrefix(capture, "CAPTURE wait no PCM") || hasPrefix(capture, "CAPTURE wait source") || capture.lowercased() == "capture idle" {
            return p + "add or enable a local/capture audio source, then play signal through it."
        }
        if hasPrefix(program, "PGM wait route") { return p + "route source audio to master/PGM." }
        if hasPrefix(program, "PGM wait") { return p + "fix capture source audio before checking program routing." }
        if hasPrefix(monitor, "MON wait route") { return p + "route source audio to MON or turn monitor off." }
        if hasPrefix(monitor, "MON wait output") { return p + "MON has PCM; check monitor output device and volume." }
        if hasPrefix(stream, "STREAM wait sender") { return p + "stream has bus audio but the sender has not accepted audio frames yet." }
        if ["STREAM wait route", "STREAM wait audio", "STREAM fallback", "STREAM unverified", "STREAM stale"].contains(where: { hasPrefix(stream, $0) }) {
            return p + "route verified source audio to stream or master before streaming."
        }
        if hasPrefix(record, "RECORD wait writer") { return p + "master bus has PCM but the recording writer has not accepted audio yet." }
        if hasPrefix(record, "RECORD wait proof") { return p + "active recording has not reported native audio proof telemetry yet." }
        if ["RECORD wait route", "RECORD wait audio", "RECORD fallback", "RECORD unverified", "RECORD stale"].contains(where: { hasPrefix(record, $0) }) {
            return p + "route verified source audio to master before recording."
        }
        return p + "review the audio proof checklist for the first waiting or unverified stage."
    }

    /// SupportBundleBuilder.CategorizeAudioWarnings.
    static func categories(warnings: [String], participants: [(noiseSuppression: Bool, inputLevel: Double)], limiterActive: Bool) -> [String] {
        let text = warnings.joined(separator: " ").lowercased()
        var out: [String] = []
        func add(_ c: String) { if !out.contains(c) { out.append(c) } }
        if text.contains("underrun") || text.contains("timing gap") { add("underrun") }
        if text.contains("clipping") || text.contains("clip") { add("clipping") }
        if text.contains("a/v") || text.contains("av sync") || text.contains("sync offset") || text.contains("drift") { add("av-sync") }
        if limiterActive || text.contains("limiter") { add("limiter") }
        if participants.contains(where: { $0.noiseSuppression && $0.inputLevel < 35 }) { add("low-level") }
        if text.contains("noise suppression") { add("noise-suppression") }
        return out
    }
}
