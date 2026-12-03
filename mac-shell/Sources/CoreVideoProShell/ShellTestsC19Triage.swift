// C19 Lane E (OPS-46): the triage summary. A port of the Windows BuildTriageLines, held to
// contracts/triage.fixtures.json, which TriageFixtureExportTests.cs writes from the real
// SupportBundleBuilder. The raw snapshot paths read are listed in TriageSummary.swift.

import Foundation

extension ShellTests {
    static var c19TriageCases: [(String, () -> Void)] {
        [
            ("c19-triage/shared-vectors", testTriageSharedVectors),
            ("c19-triage/windows-only-lines-are-absent", testTriageWindowsOnlyLinesAreAbsent),
            ("c19-triage/mac-lines", testTriageMacLines),
            ("c19-triage/unknown-when-no-raw-path", testTriageUnknownWhenNoRawPath),
            ("c19-triage/adds-no-names-or-secrets", testTriageAddsNoNamesOrSecrets),
            ("c19-triage/bundle-carries-summary", testTriageBundleCarriesSummary),
        ]
    }

    private static let triageStreamKey = "live_c19triage_9f3a2b77c1"

    private static func triageFacts(label: String = "Native media core", status: String = "running", restarts: Int = 0,
                                    crashes: Int = 0, system: SystemSample? = nil) -> TriageShellFacts {
        TriageShellFacts(runtimeLabel: label, runtimeStatus: status, coreRestarts: restarts,
                         pendingCrashReports: crashes, system: system)
    }

    private static func triageSnap(_ json: String?) -> Snap {
        guard let json, let object = (try? JSONSerialization.jsonObject(with: Data(json.utf8))) as? JSONObject else { return Snap([:]) }
        return Snap(object)
    }

    private static func testTriageSharedVectors() {
        guard let fixture = repoJSON("contracts/triage.fixtures.json"),
              let vectors = fixture["vectors"] as? [[String: Any]] else {
            expect(false, "contracts/triage.fixtures.json is readable from the checkout"); return
        }
        expectEqual(vectors.count, 3, "three vectors")
        for vector in vectors {
            let name = vector["name"] as? String ?? "?"
            let runtime = vector["runtime"] as? [String: Any] ?? [:]
            let facts = triageFacts(label: runtime["label"] as? String ?? "", status: runtime["status"] as? String ?? "",
                                    restarts: runtime["restartCount"] as? Int ?? 0)
            let lines = TriageSummary.commonLines(snapshot: triageSnap(vector["snapshotJson"] as? String), shell: facts)
            expectEqual(lines, vector["commonLines"] as? [String] ?? [], "vector \(name)")
        }
    }

    private static func testTriageWindowsOnlyLinesAreAbsent() {
        guard let vectors = repoJSON("contracts/triage.fixtures.json")?["vectors"] as? [[String: Any]] else {
            expect(false, "fixtures readable"); return
        }
        let sample = SystemSample(cpuPercent: 41, pressure: .ok, diskFreeBytes: 212_400_000_000, diskVolumeName: "Macintosh HD", thermal: .nominal)
        for vector in vectors {
            let lines = TriageSummary.lines(snapshot: triageSnap(vector["snapshotJson"] as? String),
                                            shell: triageFacts(crashes: 1, system: sample))
            for banned in ["Monitor isolation", "Monitor inputs", "Program monitor reader", "SHM capture preparation"] {
                expect(!lines.contains { $0.hasPrefix(banned) }, "no \(banned) line in \(vector["name"] as? String ?? "?")")
            }
        }
    }

    private static func testTriageMacLines() {
        let sample = SystemSample(cpuPercent: 41, pressure: .ok, diskFreeBytes: 212_400_000_000, diskVolumeName: "Macintosh HD", thermal: .nominal)
        expect(TriageSummary.macLines(shell: triageFacts(crashes: 2)).contains("Crash reports waiting: 2"), "two crash reports")
        expect(!TriageSummary.macLines(shell: triageFacts(crashes: 0)).contains { $0.hasPrefix("Crash reports waiting") }, "none, no line")
        expect(TriageSummary.macLines(shell: triageFacts(system: sample)).contains("System: CPU 41% \u{00B7} Mem OK; Disk 212 GB free"),
               "system line")
        expect(!TriageSummary.macLines(shell: triageFacts()).contains { $0.hasPrefix("System:") }, "no sample, no system line")
        let all = TriageSummary.lines(snapshot: triageSnap(nil), shell: triageFacts(crashes: 2, system: sample))
        expectEqual(all, ["Runtime: Native media core (running)", "Crash reports waiting: 2",
                          "System: CPU 41% \u{00B7} Mem OK; Disk 212 GB free"], "common lines then Mac lines")
    }

    private static func testTriageUnknownWhenNoRawPath() {
        let lines = TriageSummary.commonLines(snapshot: triageSnap(#"{"sceneId":"scene-main"}"#), shell: triageFacts())
        expectEqual(lines, ["Runtime: Native media core (running)",
                            "Program scene: scene-main; render plan: none",
                            "Video source: unknown; subscribed unknown; live frames unknown; stale unknown",
                            "Output warnings: unknown"], "absent fields read unknown, never a number")
    }

    private static func testTriageAddsNoNamesOrSecrets() {
        let json = """
        {"sceneId":"scene-main","programFrame":{"renderPlanId":"plan-1","health":"good","warnings":["Alice Q. Attendee left"]},
         "participants":[{"userId":"pid-1","displayName":"Alice Q. Attendee"}],
         "zoomJoin":{"meetingId":"88812345678","passcode":"hunter2hunter2","userZak":"zak-secret-value"},
         "warnings":["Alice Q. Attendee left"]}
        """
        let lines = TriageSummary.lines(snapshot: triageSnap(json), shell: triageFacts(crashes: 1)).joined(separator: "\n")
        for forbidden in ["Alice", "Attendee", "88812345678", "hunter2", "zak-secret"] {
            expect(!lines.contains(forbidden), "the summary never carries \(forbidden)")
        }
        expect(lines.contains("Output warnings: 1"), "warnings are counted, not quoted")
    }

    private static func testTriageBundleCarriesSummary() {
        let fm = FileManager.default
        let d = fm.temporaryDirectory.appendingPathComponent("cvp-c19-triage-\(UUID().uuidString)")
        try? fm.createDirectory(at: d, withIntermediateDirectories: true)
        defer { try? fm.removeItem(at: d) }
        let lines = ["Runtime: Native media core (running)",
                     "Output warnings: 0",
                     "stream rtmp://a.rtmp.youtube.com/live2/\(triageStreamKey)"]
        var input = SupportBundleInput()
        input.logSources = []
        input.crashReportDirectory = d.path
        input.destinationRoot = d.appendingPathComponent("out")
        input.shellStateJson = Data(#"{"selectedTab":"studio"}"#.utf8)
        input.knownSecretLiterals = [triageStreamKey]
        input.triageLines = lines
        guard let result = try? SupportBundle.write(input) else { expect(false, "bundle written"); return }
        expect(result.includedFiles.contains("summary.txt"), "summary.txt is in the bundle")
        let summary = (try? String(contentsOf: result.folder.appendingPathComponent("summary.txt"), encoding: .utf8)) ?? ""
        let expectedLines = [lines[0], lines[1], "stream rtmp://a.rtmp.youtube.com/[redacted]"]
        expectEqual(summary, expectedLines.joined(separator: "\n"), "summary.txt is the lines joined by newlines, redacted")
        expect(!summary.contains(triageStreamKey), "the stream key is gone from summary.txt")
        let stateData = (try? Data(contentsOf: result.folder.appendingPathComponent("shell-state.json"))) ?? Data()
        let state = (try? JSONSerialization.jsonObject(with: stateData)) as? [String: Any] ?? [:]
        expectEqual(state["triageLines"] as? [String] ?? [], expectedLines, "shell-state.json carries the same lines")
        expectEqual(state["selectedTab"] as? String, "studio", "the rest of shell-state.json is untouched")
        // No triage lines: no summary file, and shell-state.json gets no empty array.
        input.triageLines = []
        input.destinationRoot = d.appendingPathComponent("out2")
        if let bare = try? SupportBundle.write(input) {
            expect(!bare.includedFiles.contains("summary.txt"), "no lines, no summary.txt")
        }
    }
}
