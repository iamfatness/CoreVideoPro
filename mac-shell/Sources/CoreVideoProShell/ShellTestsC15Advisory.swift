// C15 stream options, Lane E (docs plan 2026-12-03-mac-c15-stream-options.md, Tasks 16-17).
// Own file so parallel lanes do not collide in ShellTests.swift.

import Foundation

extension ShellTests {

    @MainActor
    static var c15AdvisoryCases: [(String, () -> Void)] {
        [
            ("c15-advisory/constrained", testC15AdvisoryConstrained),
            ("c15-advisory/sentences", testC15AdvisorySentences),
            ("c15-advisory/order", testC15AdvisoryOrder),
            ("c15-advisory/untrustworthy-probe", testC15AdvisoryUntrusted),
            ("c15-advisory/model", testC15AdvisoryModel),
            ("c15-advisory/stream-rows-live-in-the-stream-card", testC15StreamRowsPlacement),
        ]
    }

    private static func advisoryMachine(_ chip: String, _ tier: String?, _ gb: Int) -> MachineForAdvisory {
        MachineForAdvisory(chipName: chip, gpuTier: tier, ramGigabytes: gb)
    }

    private static func testC15AdvisoryConstrained() {
        typealias P = StreamAdvisoryPolicy
        for n in 1...4 {
            expect(P.isConstrained(advisoryMachine("Apple M\(n)", "apple-m\(n)", 16)), "apple-m\(n) at 16 GB is constrained")
        }
        expect(!P.isConstrained(advisoryMachine("Apple M2 Pro", "apple-m2-pro", 16)), "M2 Pro at 16 GB is not")
        expect(P.isConstrained(advisoryMachine("Apple M3 Max", "apple-m3-max", 8)), "8 GB is constrained whatever the chip")
        expect(!P.isConstrained(advisoryMachine("Unknown", nil, 36)), "an unknown chip with 36 GB gets no guess")
        expect(!P.isConstrained(advisoryMachine("Unknown", nil, 8)), "an unrecognised chip name is not trusted, even with 8 GB")
        expect(!P.isConstrained(advisoryMachine("Apple M5", "apple-m5", 16)), "M5 is outside the provisional band")
        expect(!P.isConstrained(advisoryMachine("Apple M6", "apple-m6", 16)), "later base chips get no advisory")
    }

    private static func testC15AdvisorySentences() {
        typealias P = StreamAdvisoryPolicy
        let m2 = advisoryMachine("Apple M2", "apple-m2", 8)
        func w(_ h: Int, _ fps: Int, streaming: Bool = false, isos: Bool = false) -> StreamWorkload {
            StreamWorkload(canvasHeight: h, streamFps: fps, streaming: streaming, recordingIsos: isos)
        }
        expectEqual(P.advisory(m2, w(2160, 30)), "This Mac (Apple M2, 8 GB): a 4K canvas may drop frames.", "4K")
        expectEqual(P.advisory(m2, w(1440, 60)),
                    "This Mac (Apple M2, 8 GB): a 1440p canvas with a 60 fps stream may drop frames.", "1440p60")
        expectEqual(P.advisory(m2, w(1080, 30, streaming: true, isos: true)),
                    "This Mac (Apple M2, 8 GB): streaming while recording ISOs may drop frames.", "ISOs")
        expectEqual(P.advisory(m2, w(1080, 60)), nil, "1080p60 with no ISOs")
        expectEqual(P.advisory(m2, w(1440, 30)), nil, "1440p30")
        expectEqual(P.advisory(m2, w(1080, 30, streaming: false, isos: true)), nil, "ISOs without streaming")
        expectEqual(P.advisory(advisoryMachine("Apple M3 Pro", "apple-m3-pro", 36), w(2160, 30)), nil, "M3 Pro 36 GB")
        expectEqual(P.advisory(advisoryMachine("Apple M5", "apple-m5", 16), w(2160, 60, streaming: true, isos: true)), nil,
                    "a newer base chip with 16 GB gets no advisory rather than a guess")
    }

    private static func testC15AdvisoryUntrusted() {
        typealias P = StreamAdvisoryPolicy
        let heavy = StreamWorkload(canvasHeight: 2160, streamFps: 60, streaming: true, recordingIsos: true)
        expectEqual(P.advisory(advisoryMachine("Apple M2", "apple-m2", 0), heavy), nil, "RAM 0 (failed reading) gives none")
        expectEqual(P.advisory(advisoryMachine("Unknown chip", nil, 8), heavy), nil, "a missing brand string gives none")
        expectEqual(P.advisory(advisoryMachine("VirtualApple @ 2.50GHz Processor", nil, 8), heavy), nil, "Rosetta gives none")
        expectEqual(P.advisory(advisoryMachine("", nil, 8), heavy), nil, "an empty name gives none")
        expectEqual(P.advisory(advisoryMachine("Apple M5", "apple-m5", 8), heavy),
                    "This Mac (Apple M5, 8 GB): a 4K canvas may drop frames.", "M5 with 8 GB is warned by the memory rule")
        let missing = MachineForAdvisory.make(brand: nil, memoryBytes: 8 << 30)
        expectEqual(P.advisory(missing, heavy), nil, "probe with no brand gives none")
        let noRam = MachineForAdvisory.make(brand: "Apple M2", memoryBytes: 0)
        expectEqual(P.advisory(noRam, heavy), nil, "probe with no memory reading gives none")
    }

    private static func testC15AdvisoryOrder() {
        let m2 = advisoryMachine("Apple M2", "apple-m2", 8)
        expectEqual(StreamAdvisoryPolicy.advisory(m2, StreamWorkload(canvasHeight: 2160, streamFps: 60, streaming: true, recordingIsos: true)),
                    "This Mac (Apple M2, 8 GB): a 4K canvas may drop frames.", "first match wins")
    }

    @MainActor private static func testC15AdvisoryModel() {
        let model = AppModel()
        model.applySnapshotForTesting(["profile": ["capabilityStates": ["gpu-direct-stream-encode": ["state": "available", "detail": "videotoolbox"]]]])
        var probes = 0
        let base = advisoryMachine("Apple M2", "apple-m2", 8)
        model.machineForAdvisoryProvider = { probes += 1; return base }
        let fpsBefore = StreamOptionsPolicy.fpsChoices(canvasFps: model.canvasFps, gpuDirect: model.coreHasGpuDirectStreamEncode)
        model.canvasHeight = 2160
        expectEqual(model.streamAdvisory, "This Mac (Apple M2, 8 GB): a 4K canvas may drop frames.", "4K canvas")
        model.canvasHeight = 1080; model.streamOptions.fps = 60
        expectEqual(model.streamAdvisory, nil, "1080p60 is not warned")
        model.streamingDesired = true; model.recordingDesired = true; model.isoRecordingEnabled = true
        expectEqual(model.streamAdvisory, "This Mac (Apple M2, 8 GB): streaming while recording ISOs may drop frames.", "ISOs")
        model.recordingDesired = false
        expectEqual(model.streamAdvisory, nil, "ISO tracks without a recording are not a workload")
        expectEqual(probes, 1, "the machine is probed once and cached")
        model.machineForAdvisoryProvider = { advisoryMachine("Apple M3 Pro", "apple-m3-pro", 36) }
        model.recordingDesired = true; model.canvasHeight = 2160
        expectEqual(model.streamAdvisory, nil, "an M3 Pro with 36 GB is not warned")
        model.machineForAdvisoryProvider = { base }
        expectEqual(StreamOptionsPolicy.fpsChoices(canvasFps: model.canvasFps, gpuDirect: model.coreHasGpuDirectStreamEncode).map(\.available),
                    fpsBefore.map(\.available), "the pickers stay as they were")
        model.streamingDesired = false
    }

    /// Layout fix: "Stream URL" and "Stream key" are the RTMP destination's values (the
    /// Streaming destinations card has no RTMP URL or key field; AppModel.streamConfig takes
    /// rtmpUrl from streamUrl), so they belong in the Stream card, not under the recording folder.
    @MainActor private static func testC15StreamRowsPlacement() {
        let model = AppModel()
        model.streamUrl = "rtmp://example.test/live"
        model.streamKey = "key-sentinel"
        expectEqual(model.streamConfig.rtmpUrl, "rtmp://example.test/live", "streamUrl is the RTMP destination URL")
        expectEqual(model.streamSecrets.rtmpKey, "key-sentinel", "streamKey is the RTMP destination key")
        guard let source = try? String(contentsOf: URL(fileURLWithPath: CheckoutSource.file())
            .deletingLastPathComponent().appendingPathComponent("SettingsPane.swift"), encoding: .utf8) else {
            expect(false, "SettingsPane.swift is readable"); return
        }
        func at(_ needle: String) -> Int? { source.range(of: needle).map { source.distance(from: source.startIndex, to: $0.lowerBound) } }
        guard let stream = at("card(\"Stream\") {"), let recording = at("card(\"Recording\") {"),
              let url = at("labeled(\"Stream URL\")"), let key = at("labeled(\"Stream key\")"),
              let destinations = at("card(\"Streaming destinations\")") else {
            expect(false, "the cards and rows are all present"); return
        }
        expect(stream < url && url < key && key < recording, "Stream URL and Stream key sit inside the Stream card")
        expect(recording < destinations, "the Recording card is followed by Streaming destinations")
        expect(source.contains("accessibilityLabel(\"Performance advisory\")"), "advisory keeps its accessibility name")
        expect(source.components(separatedBy: "$model.streamUrl").count == 2, "one Stream URL control")
        expect(source.components(separatedBy: "$model.streamKey").count == 2, "one Stream key control")
    }
}
