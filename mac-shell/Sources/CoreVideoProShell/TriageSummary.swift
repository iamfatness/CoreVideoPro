// C19 Lane E (OPS-46): the triage summary at the top of Diagnose and the support bundle.
//
// A port of SupportBundleBuilder.BuildTriageLines (native-shell/CoreVideoPro.MediaCore/Services/
// SupportBundleBuilder.cs), held to contracts/triage.fixtures.json. TEXT ONLY: every line is a
// count, an id the core published, or a fixed sentence. No guest name, meeting id or join
// payload is ever read, so the summary adds nothing personal to a bundle.
//
// Every input is a key the Mac core really publishes (native/src/core/CoreStateCapture.cpp, the
// emitter the Mac wire comes from; sender rows are the captured rows of
// ShellTestsC15StatusFixtures.swift): sceneId, programFrame.{renderPlanId,warnings},
// compositor.renderPlanId, captureAudioSources.*, audioMixSession.*, outputSenderSession.*,
// recording.{active,status,lifecycle,proof,streams[]}.
//
// NOT produced on the Mac, because the Windows shell merges the input and the core does not publish it:
//   Video source:      sourceSnapshot.*           (ZoomMediaSpineSnapshotMerger.cs; it would always read unknown)
//   Output warnings:   top-level warnings         (the Mac says "Program frame warnings: n" instead, labelled
//                      as what it is: programFrame.warnings; a different, narrower thing)
//   Monitor isolation, Monitor inputs, Program monitor reader, SHM capture preparation: Windows-only.
// Differences from Windows by design: the Mac never prints a guest display name (recording queue and
// ISO lines use stream kind / canonical source id / participant id, never DisplayName); free text
// (destination, errors, writer warnings) goes through Redactor.scrub.

import Foundation

struct TriageShellFacts: Equatable {
    var runtimeLabel: String
    var runtimeStatus: String
    var coreRestarts: Int
    var pendingCrashReports: Int
    var system: SystemSample?
    /// The latest core process exit this session ("Latest crash:"), if any.
    var latestCrashExit: Int? = nil
    var latestCrashAt: String? = nil
}

enum TriageSummary {
    private static let unknown = "unknown"

    private static func renderPlanId(_ snap: Snap) -> String? {
        for path in ["programFrame.renderPlanId", "compositor.renderPlanId"] {
            if let id = snap.string(path) { return id }
        }
        let declared = snap.string("renderPlan.renderPlanId")
        return declared == nil || declared == "idle" ? nil : declared
    }

    /// C# bool formatting, as the Windows lines print it.
    private static func cs(_ b: Bool) -> String { b ? "True" : "False" }
    private static func n(_ v: Double) -> String { String(Int(v)) }
    private static func scrub(_ text: String) -> String { Redactor.scrub(text) }

    private static func lifecycleSuffix(_ lifecycle: Snap) -> String {
        guard let error = lifecycle.string("error"), !error.trimmingCharacters(in: .whitespaces).isEmpty else { return "" }
        return ": \(scrub(error))"
    }

    static func commonLines(snapshot: Snap, shell: TriageShellFacts) -> [String] {
        var lines = ["Runtime: \(shell.runtimeLabel) (\(shell.runtimeStatus))"]
        if shell.coreRestarts > 0 { lines.append("Media core restarts: \(shell.coreRestarts)") }
        if snapshot.isEmpty {
            lines.append("Media core snapshot: unavailable (engine off).")
        } else {
            lines.append("Program scene: \(snapshot.string("sceneId") ?? "none"); render plan: \(renderPlanId(snapshot) ?? "none")")
            if snapshot.has("audioMixSession") { lines += audioLines(snapshot) }
            lines += outputLines(snapshot)
        }
        if let at = shell.latestCrashAt {
            lines.append("Latest crash: exit \(shell.latestCrashExit.map(String.init) ?? "unknown") at \(at)")
        }
        return lines
    }

    private static func audioLines(_ snap: Snap) -> [String] {
        var lines: [String] = []
        let a = AudioChainInputs(snap)
        let warnings = snap.strings("audioMixSession.warnings")
        let participants = snap.objects("audioMixSession.participants").map { Snap($0) }
        let limiter = snap.bool("audioMixSession.limiterActive") ?? false
        let status = snap.string("audioMixSession.status") ?? "idle"
        let list = AudioChain.checklist(a)
        let full = AudioChain.fullChain(list)
        let includeValidation = !full.trimmingCharacters(in: .whitespaces).isEmpty && !full.lowercased().hasPrefix("full audio chain validated")
        if status == "warning" || !warnings.isEmpty || limiter || includeValidation {
            let categories = AudioChain.categories(
                warnings: warnings,
                participants: participants.map { ($0.bool("noiseSuppression") ?? false, $0.number("inputLevel") ?? 0) },
                limiterActive: limiter)
            lines.append("Audio diagnostics: \(status); categories: \(categories.isEmpty ? "none" : categories.joined(separator: ", ")); warnings: \(warnings.count)")
            let acceptance = AudioChain.acceptance(list)
            if !acceptance.trimmingCharacters(in: .whitespaces).isEmpty { lines.append(acceptance) }
            if !list.isEmpty { lines.append("Audio validation checklist: \(list.joined(separator: " | "))") }
            let first = AudioChain.firstBlockingStage(list)
            if !first.trimmingCharacters(in: .whitespaces).isEmpty { lines.append(first) }
            lines.append(full)
        }
        if a.sourceCount > 0 {
            lines.append("Audio capture: \(a.streamingCount)/\(a.sourceCount) streaming; PCM \(n(a.captureFramesReceived)); master \(n(a.routedMasterFrames));"
                         + " stream \(n(a.routedStreamFrames)); MON \(n(a.routedMonitorFrames));"
                         + " monitor played \(n(snap.number("captureAudioSources.monitorFramesPlayed") ?? 0))")
            if a.captureFramesReceived > 0 && a.routedMasterFrames <= 0 {
                lines.append("Audio capture fault: source PCM is present but not reaching the master bus.")
            }
            if a.captureFramesReceived > 0 && a.routedStreamFrames <= 0 {
                lines.append("Audio stream fault: source PCM is present but not reaching the stream bus.")
            }
            let fallback = snap.number("captureAudioSources.fallbackMonitorFrames") ?? 0
            if a.routedMasterFrames > 0 && a.routedMonitorFrames <= 0 && fallback <= 0 {
                lines.append("Audio monitor fault: program/master PCM is present but the MON bus has no routed PCM.")
            }
            if a.monitorEnabled && a.routedMonitorFrames > 0 && a.monitorFramesPlayed <= 0 {
                lines.append("Audio monitor fault: MON bus has PCM but the monitor output reported no playback frames.")
            }
        }
        return lines
    }

    private static func outputLines(_ snap: Snap) -> [String] {
        var lines: [String] = []
        let senders = snap.objects("outputSenderSession.senders").map { Snap($0) }
        let master = snap.number("captureAudioSources.routedMasterFrames") ?? 0
        for sender in senders {
            guard let lifecycle = sender.object("lifecycle").map({ Snap($0) }) else { continue }
            let destination = scrub(sender.string("destination") ?? "")
            let state = lifecycle.string("state") ?? "", frames = n(sender.number("framesSent") ?? 0)
            if state == "failed" || state == "interrupted" {
                lines.append("Output destination fault: \(destination) lifecycle \(state) (health \(lifecycle.string("health") ?? ""),"
                             + " finalized \(cs(lifecycle.bool("finalized") ?? false)), frames \(frames))\(lifecycleSuffix(lifecycle))")
            } else if state == "completed" && lifecycle.bool("finalized") != true {
                lines.append("Output destination ended without sending media: \(destination) (frames \(frames)).")
            }
        }
        let recording = snap.object("recording").map { Snap($0) }
        if let recording, let lifecycle = recording.object("lifecycle").map({ Snap($0) }) {
            let state = lifecycle.string("state") ?? ""
            lines.append("Recording lifecycle: \(state) (health \(lifecycle.string("health") ?? ""),"
                         + " finalized \(cs(lifecycle.bool("finalized") ?? false)), session \(lifecycle.string("sessionId") ?? ""))\(lifecycleSuffix(lifecycle))")
            if state == "stopping" || state == "finalizing" {
                lines.append("Recording fault: the bundle was exported while the writer was still finalizing — the file on disk is not yet complete.")
            } else if state == "interrupted" {
                lines.append("Recording fault: the writer stopped making progress without being asked to stop.")
            }
        }
        if (snap.int("outputSenderSession.activeSenderCount") ?? 0) > 0 {
            lines.append("Output senders: \(snap.string("outputSenderSession.status") ?? ""); active \(snap.int("outputSenderSession.activeSenderCount") ?? 0)")
            if master > 0 {
                for sender in senders {
                    let state = sender.object("lifecycle").flatMap { Snap($0).string("state") } ?? sender.string("status") ?? ""
                    if (state == "producing" || state == "live") && (sender.number("audioFramesSent") ?? 0) <= 0 {
                        lines.append("Output audio fault: \(scrub(sender.string("destination") ?? "")) is live but has accepted no program-audio frames.")
                    }
                }
            }
        }
        if let recording, let status = recording.string("status"), status == "recording" || status == "warning" {
            let streams = recording.objects("streams").map { Snap($0) }
            for stream in streams {
                guard let q = stream.object("writeQueue").map({ Snap($0) }) else { continue }
                let queued = q.number("queued") ?? 0, depth = q.number("depth") ?? 0
                lines.append("Recording queue \(stream.string("kind") ?? ""): \(n(queued))/\(n(depth)) frames; high-water \(n(q.number("highWater") ?? 0));"
                             + " full=\(queued >= depth ? "yes" : "no"); drops=\(n(q.number("dropped") ?? 0)) video/\(n(q.number("droppedAudio") ?? 0)) audio;"
                             + " startup drops=\(n(q.number("startupDropped") ?? 0)); oldest=\(n(q.number("oldestQueuedAgeMs") ?? 0))ms;"
                             + " high-water bytes=\(n(q.number("highWaterBytes") ?? 0))")
            }
            let iso = streams.filter { $0.string("kind") != "program" }
            if !iso.isEmpty {
                let withAudio = iso.filter { $0.bool("hasAudio") ?? false }.count
                let withWarning = iso.filter { !($0.string("warning") ?? "").trimmingCharacters(in: .whitespaces).isEmpty }.count
                lines.append("ISO recordings: \(iso.count) stream(s); \(withAudio) with audio; \(withWarning) with warnings")
                for stream in iso {
                    let name = stream.string("sourceId") ?? stream.string("participantId") ?? "?"
                    let warn = (stream.string("warning")).map { $0.trimmingCharacters(in: .whitespaces).isEmpty ? "" : "; WARNING: \(scrub($0))" } ?? ""
                    let audio = (stream.bool("hasAudio") ?? false) ? "\(n(stream.number("audioSamples") ?? 0)) audio samples" : "video-only"
                    lines.append("ISO \(name): \(stream.string("status") ?? ""); \(n(stream.number("framesWritten") ?? 0)) frames; \(audio);"
                                 + " \(stream.string("path") ?? "(no path)")\(warn)")
                }
            }
            let proof = recording.object("proof").map { Snap($0) }
            if let proof {
                lines.append("Recording audio proof: packets \(n(proof.number("audioPacketsObserved") ?? 0)); samples \(n(proof.number("audioSampleCount") ?? 0));"
                             + " \(proof.int("audioChannels") ?? 0) ch @ \(proof.int("audioSampleRate") ?? 0) Hz")
            }
            if master > 0 && proof == nil {
                lines.append("Recording audio fault: active recording has no audio proof telemetry from the native writer.")
            } else if master > 0 && (proof?.number("audioSampleCount") ?? 0) <= 0 && (proof?.number("audioPacketsObserved") ?? 0) <= 0 {
                lines.append("Recording audio fault: program/master PCM is present but the active recording has no audio samples.")
            }
        }
        return lines
    }

    static func macLines(snapshot: Snap = Snap([:]), shell: TriageShellFacts) -> [String] {
        var lines: [String] = []
        // Labelled as what it is: the program frame's own warnings, not the Windows "Output warnings".
        if snapshot.has("programFrame.warnings") { lines.append("Program frame warnings: \(snapshot.strings("programFrame.warnings").count)") }
        if shell.pendingCrashReports > 0 { lines.append("Crash reports waiting: \(shell.pendingCrashReports)") }
        if let system = shell.system {
            lines.append("System: \(SystemReadout.line1(system)); \(SystemReadout.line2(system))")
        }
        return lines
    }

    static func lines(snapshot: Snap, shell: TriageShellFacts) -> [String] {
        commonLines(snapshot: snapshot, shell: shell) + macLines(snapshot: snapshot, shell: shell)
    }
}
