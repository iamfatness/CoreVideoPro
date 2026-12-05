// C19 Lane D (OPS-49): system readouts. Display only; the system calls sit behind
// SystemProbe, and these tests use a fake. Nothing here reads the real machine.

import Foundation

extension ShellTests {
    static var c19SystemCases: [(String, () -> Void)] {
        [
            ("c19-system/cpu-from-ticks", testSystemCpuFromTicks),
            ("c19-system/lines", testSystemLines),
            ("c19-system/amber", testSystemAmber),
            ("c19-system/sampler-publishes-through-the-seam", testSystemSamplerPublishesThroughTheSeam),
            ("c19-system/diagnose-rows", testSystemDiagnoseRows),
            ("c19-system/unknown-is-never-zero", testSystemUnknownIsNeverZero),
            ("c19-system/default-interval-and-harness", testSystemDefaultIntervalAndHarness),
            ("c19-system/disk-target-is-where-recordings-go", testSystemDiskTarget),
            ("c19-system/unchanged-samples-are-not-republished", testSystemUnchangedSamplesAreNotRepublished),
        ]
    }

    private static var c19Sample: SystemSample {
        SystemSample(cpuPercent: 41, pressure: .ok, diskFreeBytes: 212_400_000_000,
                     diskVolumeName: "Macintosh HD", thermal: .nominal)
    }

    private static func testSystemCpuFromTicks() {
        expectEqual(SystemReadout.cpuPercent(previous: (1000, 4000), current: (1410, 5000)), 41, "410 of 1000 ticks is 41%")
        expectEqual(SystemReadout.cpuPercent(previous: (1000, 4000), current: (1410, 4000)), nil, "equal totals is unknown")
        expectEqual(SystemReadout.cpuPercent(previous: (1000, 4000), current: (900, 5000)), nil, "a busy counter that went backwards is unknown")
        expectEqual(SystemReadout.cpuPercent(previous: (1000, 4000), current: (1100, 3000)), nil, "a total that went backwards is unknown")
    }

    private static func testSystemLines() {
        expectEqual(SystemReadout.line1(c19Sample), "CPU 41% \u{00B7} Mem OK", "line 1")
        expectEqual(SystemReadout.line2(c19Sample), "Disk 212 GB free", "line 2")
        var s = c19Sample; s.thermal = .serious
        expectEqual(SystemReadout.line2(s), "Thermal: serious", "thermal replaces disk when not nominal")
        s = c19Sample; s.diskFreeBytes = 9_400_000_000
        expectEqual(SystemReadout.line2(s), "Disk 9.4 GB free", "under 10 GB shows one decimal")
        s = c19Sample; s.pressure = .warning
        expectEqual(SystemReadout.line1(s), "CPU 41% \u{00B7} Mem Warning", "warning")
        s.pressure = .critical
        expectEqual(SystemReadout.line1(s), "CPU 41% \u{00B7} Mem Critical", "critical")
        let none = SystemSample()
        expectEqual(SystemReadout.line1(none), "CPU \u{2014} \u{00B7} Mem \u{2014}", "all unknown, line 1")
        expectEqual(SystemReadout.line2(none), "Disk \u{2014}", "all unknown, line 2")
        s = c19Sample
        expectEqual(SystemReadout.hover(s), "CPU 41% of this Mac. Memory pressure is normal. 212 GB free on Macintosh HD.", "hover text")
    }

    private static func testSystemAmber() {
        var s = c19Sample
        s.diskFreeBytes = 3_700_000_000
        expectEqual(SystemReadout.minutesLeft(freeBytes: 3_700_000_000, megabitsPerSecond: 50), 592.0 / 60.0, "minutes left at 50 Mbps")
        expect(SystemReadout.isAmber(s, recording: true, megabitsPerSecond: 50), "9.87 minutes while recording is amber")
        s.diskFreeBytes = 3_800_000_000
        expect(!SystemReadout.isAmber(s, recording: true, megabitsPerSecond: 50), "10.13 minutes is not amber")
        s.diskFreeBytes = 3_700_000_000
        expect(!SystemReadout.isAmber(s, recording: false, megabitsPerSecond: 50), "not recording is not amber for disk")
        s.diskFreeBytes = 4_900_000_000
        expect(SystemReadout.isAmber(s, recording: true, megabitsPerSecond: nil), "unknown bitrate falls back to 5 GB")
        s.diskFreeBytes = 5_100_000_000
        expect(!SystemReadout.isAmber(s, recording: true, megabitsPerSecond: nil), "above the fallback is not amber")
        s = c19Sample; s.pressure = .warning
        expect(SystemReadout.isAmber(s, recording: false, megabitsPerSecond: nil), "memory warning is amber")
        s = c19Sample; s.thermal = .fair
        expect(SystemReadout.isAmber(s, recording: false, megabitsPerSecond: nil), "thermal fair is amber")
        expect(!SystemReadout.isAmber(c19Sample, recording: true, megabitsPerSecond: 8), "a healthy sample is not amber")
        expect(!SystemReadout.isAmber(SystemSample(), recording: true, megabitsPerSecond: 8), "nothing measured is not amber")
    }

    private final class TickFeed: @unchecked Sendable {
        private let lock = NSLock()
        private var calls = 0
        func next() -> (busy: UInt64, total: UInt64)? {
            lock.lock(); defer { lock.unlock() }
            calls += 1
            return calls == 1 ? (1000, 4000) : (1410, 5000)
        }
    }

    private final class Published: @unchecked Sendable {
        private let lock = NSLock()
        private var items: [SystemSample] = []
        func add(_ s: SystemSample) { lock.lock(); items.append(s); lock.unlock() }
        var all: [SystemSample] { lock.lock(); defer { lock.unlock() }; return items }
    }

    private static func testSystemSamplerPublishesThroughTheSeam() {
        let feed = TickFeed(), out = Published()
        let probe = SystemProbe(cpuTicks: { feed.next() }, pressure: { .ok },
                                volume: { _ in (212_400_000_000, "Macintosh HD") }, thermal: { .nominal })
        let sampler = SystemResourceSampler(interval: 0.02, probe: probe, recordingFolder: { SystemDiskFolder(path: "/fake/folder", isFallback: false) }, publish: { out.add($0) })
        sampler.start()
        spin(until: { out.all.contains { $0.cpuPercent == 41 } }, limit: 3)
        sampler.stop()
        let hit = out.all.first { $0.cpuPercent == 41 }
        expect(hit != nil, "a sample with cpu 41 was published through the seam")
        expectEqual(hit?.diskVolumeName, "Macintosh HD", "volume name comes through the seam")
        expectEqual(out.all.first?.cpuPercent, nil, "the first sample has no previous ticks, so cpu is unknown")
        let count = out.all.count
        spin(until: { false }, limit: 0.2)
        expectEqual(out.all.count, count, "nothing is published after stop()")
    }

    private static func testSystemDiagnoseRows() {
        let empty = SystemReadout.diagnoseItems(nil)
        expectEqual(empty.count, 4, "four rows without a sample")
        expect(empty.allSatisfy { $0.value == nil }, "every row is unknown without a sample")
        let rows = SystemReadout.diagnoseItems(c19Sample)
        expectEqual(rows.map { $0.value ?? "nil" }, ["41%", "OK", "212 GB free on Macintosh HD", "nominal"], "row values")
    }

    private static func testSystemUnknownIsNeverZero() {
        let probe = SystemProbe(cpuTicks: { nil }, pressure: { nil }, volume: { _ in nil }, thermal: { nil })
        let out = Published()
        let sampler = SystemResourceSampler(interval: 0.02, probe: probe, recordingFolder: { nil }, publish: { out.add($0) })
        sampler.start()
        spin(until: { out.all.count >= 2 }, limit: 3)
        sampler.stop()
        expect(out.all.count >= 2, "failed reads still publish")
        expect(out.all.allSatisfy { $0.cpuPercent == nil && $0.pressure == nil && $0.diskFreeBytes == nil && $0.thermal == nil },
               "a failed read is nil, never 0")
        expectEqual(SystemReadout.line1(out.all[0]), "CPU \u{2014} \u{00B7} Mem \u{2014}", "and renders unknown")
        expect(SystemReadout.diagnoseItems(out.all[0]).allSatisfy { $0.value == nil }, "Diagnose renders unknown")
    }

    private static func testSystemDefaultIntervalAndHarness() {
        expectEqual(SystemResourceSampler.defaultInterval, 2, "the default sample interval is 2 s")
        let sampler = SystemResourceSampler(recordingFolder: { nil }, publish: { _ in })
        expectEqual(sampler.interval, 2, "init default is the plan's 2 s")
        expect(!AppModel.shouldStartSystemSampler(harness: true), "never under the harness")
        expect(AppModel.shouldStartSystemSampler(harness: false), "otherwise yes")
    }

    private static func testSystemDiskTarget() {
        let exists: (String) -> Bool = { $0 == "/Volumes/Show" || $0 == "/Users/o/Movies/CoreVideoPro" }
        // Recording: the core's own target folder, fallback included.
        var t = SystemDiskTarget.resolve(recording: true, coreTargetFolder: "/Users/o/Movies/CoreVideoPro", chosen: "/Volumes/Show",
                                         defaultFolder: "/Users/o/Movies/CoreVideoPro", folderExists: exists)
        expectEqual(t, SystemDiskFolder(path: "/Users/o/Movies/CoreVideoPro", isFallback: true), "while recording, where the core really writes (a fallback is flagged)")
        t = SystemDiskTarget.resolve(recording: true, coreTargetFolder: "/Volumes/Show", chosen: "/Volumes/Show",
                                     defaultFolder: "/Users/o/Movies/CoreVideoPro", folderExists: exists)
        expectEqual(t, SystemDiskFolder(path: "/Volumes/Show", isFallback: false), "the chosen folder when the core uses it")
        t = SystemDiskTarget.resolve(recording: true, coreTargetFolder: "/Volumes/Show", chosen: "/Volumes/Show/",
                                     defaultFolder: "/Users/o/Movies/CoreVideoPro", folderExists: exists)
        expectEqual(t.isFallback, false, "a trailing slash on the chosen folder is not a fallback")
        t = SystemDiskTarget.resolve(recording: true, coreTargetFolder: "/Volumes/Show", chosen: "/Volumes/./Show",
                                     defaultFolder: "/Users/o/Movies/CoreVideoPro", folderExists: exists)
        expectEqual(t.isFallback, false, "nor is a dot component")
        // Idle: the chosen folder if it is there, else the default, flagged.
        t = SystemDiskTarget.resolve(recording: false, coreTargetFolder: nil, chosen: "/Volumes/Show",
                                     defaultFolder: "/Users/o/Movies/CoreVideoPro", folderExists: exists)
        expectEqual(t, SystemDiskFolder(path: "/Volumes/Show", isFallback: false), "idle with the chosen folder present")
        t = SystemDiskTarget.resolve(recording: false, coreTargetFolder: nil, chosen: "/Volumes/Gone",
                                     defaultFolder: "/Users/o/Movies/CoreVideoPro", folderExists: exists)
        expectEqual(t, SystemDiskFolder(path: "/Users/o/Movies/CoreVideoPro", isFallback: true), "idle with the chosen drive missing: the default, flagged")
        t = SystemDiskTarget.resolve(recording: false, coreTargetFolder: nil, chosen: "", defaultFolder: "/Users/o/Movies/CoreVideoPro", folderExists: exists)
        expectEqual(t, SystemDiskFolder(path: "/Users/o/Movies/CoreVideoPro", isFallback: false), "no choice is not a fallback")
        var s = c19Sample; s.diskFolderIsFallback = true
        expect(SystemReadout.diagnoseItems(s)[2].value?.contains("default recording folder") == true, "Diagnose says it is the default folder")
        expect(SystemReadout.hover(s).contains("default recording folder"), "and so does the hover")
        expect(SystemReadout.diagnoseItems(c19Sample)[2].value == "212 GB free on Macintosh HD", "no note when it is the chosen folder")
        let out = Published()
        let probe = SystemProbe(cpuTicks: { nil }, pressure: { nil }, volume: { _ in (1_000_000_000, "V") }, thermal: { nil })
        let sampler = SystemResourceSampler(interval: 0.02, probe: probe,
                                            recordingFolder: { SystemDiskFolder(path: "/x", isFallback: true) }, publish: { out.add($0) })
        sampler.start(); spin(until: { !out.all.isEmpty }, limit: 3); sampler.stop()
        expect(out.all.first?.diskFolderIsFallback == true, "the sampler passes the fallback flag through")
    }

    private static func testSystemUnchangedSamplesAreNotRepublished() {
        let a = c19Sample
        var b = c19Sample; b.cpuPercent = 42
        expect(!AppModel.shouldPublishSystemSample(previous: a, new: a), "an identical sample does not refresh the views")
        expect(AppModel.shouldPublishSystemSample(previous: a, new: b), "a changed sample does")
        expect(AppModel.shouldPublishSystemSample(previous: nil, new: a), "the first sample does")
    }
}
