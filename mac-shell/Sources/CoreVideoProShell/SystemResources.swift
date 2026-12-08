// C19 Lane D (OPS-49): system readouts for the footer and Diagnose.
//
// DISPLAY ONLY. Nothing here changes what the core does; a failed read is nil and
// renders as an em dash, never as 0 (house law 1, Diagnostics.swift header).
// The four system calls sit behind SystemProbe so tests use a fake.

import Foundation
import Darwin

struct SystemSample: Equatable {
    enum Pressure: String { case ok, warning, critical }
    enum Thermal: String { case nominal, fair, serious, critical }
    var cpuPercent: Int?
    var pressure: Pressure?
    var diskFreeBytes: Int64?
    var diskVolumeName: String?
    var thermal: Thermal?
    /// True when the disk figure is for the default recording folder because the chosen one is unavailable.
    var diskFolderIsFallback = false
}

/// Where recordings will actually be written, and whether that is a fallback.
struct SystemDiskFolder: Equatable {
    var path: String
    var isFallback: Bool
}

enum SystemDiskTarget {
    /// While recording: the core's own target folder (fallback included). Idle: the chosen folder if it
    /// exists, else the default folder the next Record falls back to. Pure; `folderExists` is the seam.
    static func resolve(recording: Bool, coreTargetFolder: String?, chosen: String, defaultFolder: String,
                        folderExists: (String) -> Bool) -> SystemDiskFolder {
        if recording, let core = coreTargetFolder, !core.isEmpty {
            // Compare the standardised, symlink-resolved forms, so a trailing slash or a symlinked
            // volume is not mistaken for a fallback.
            func canonical(_ p: String) -> String { URL(fileURLWithPath: p).resolvingSymlinksInPath().standardizedFileURL.path }
            return SystemDiskFolder(path: core, isFallback: !chosen.isEmpty && canonical(chosen) != canonical(core))
        }
        guard !chosen.isEmpty else { return SystemDiskFolder(path: defaultFolder, isFallback: false) }
        return folderExists(chosen) ? SystemDiskFolder(path: chosen, isFallback: false)
                                    : SystemDiskFolder(path: defaultFolder, isFallback: true)
    }
}

enum SystemReadout {
    static let lowDiskMinutes = 10.0
    static let lowDiskFallbackBytes: Int64 = 5_000_000_000
    private static let dash = "\u{2014}"

    /// Busy share of the ticks between two reads. nil when nothing elapsed or a counter went backwards.
    static func cpuPercent(previous: (busy: UInt64, total: UInt64), current: (busy: UInt64, total: UInt64)) -> Int? {
        guard current.total > previous.total, current.busy >= previous.busy else { return nil }
        let busy = Double(current.busy - previous.busy), total = Double(current.total - previous.total)
        guard busy <= total else { return nil }
        return Int((busy / total * 100).rounded())
    }

    private static func pressureWord(_ p: SystemSample.Pressure?) -> String {
        switch p { case .ok: return "OK"; case .warning: return "Warning"; case .critical: return "Critical"; case nil: return dash }
    }

    static func line1(_ s: SystemSample) -> String {
        "CPU \(s.cpuPercent.map { "\($0)%" } ?? dash) \u{00B7} Mem \(pressureWord(s.pressure))"
    }

    static func line2(_ s: SystemSample) -> String {
        if let t = s.thermal, t != .nominal { return "Thermal: \(t.rawValue)" }
        return "Disk \(s.diskFreeBytes.map { gb($0) + " free" } ?? dash)"
    }

    /// 1 GB = 1 000 000 000 bytes; whole GB, one decimal under 10 GB.
    static func gb(_ bytes: Int64) -> String {
        let g = Double(bytes) / 1_000_000_000
        return g < 10 ? String(format: "%.1f GB", g) : "\(Int(g.rounded())) GB"
    }

    static func minutesLeft(freeBytes: Int64, megabitsPerSecond: Double) -> Double {
        guard megabitsPerSecond > 0 else { return .infinity }
        return Double(freeBytes) * 8 / (megabitsPerSecond * 1_000_000) / 60
    }

    static func isAmber(_ s: SystemSample, recording: Bool, megabitsPerSecond: Double?) -> Bool {
        if let p = s.pressure, p != .ok { return true }
        if let t = s.thermal, t != .nominal { return true }
        if recording, let free = s.diskFreeBytes {
            if let rate = megabitsPerSecond { return minutesLeft(freeBytes: free, megabitsPerSecond: rate) < lowDiskMinutes }
            return free < lowDiskFallbackBytes
        }
        return false
    }

    /// Exact numbers for the footer hover.
    static func hover(_ s: SystemSample) -> String {
        let cpu = s.cpuPercent.map { "CPU \($0)% of this Mac." } ?? "CPU not measured."
        let mem: String
        switch s.pressure {
        case .ok: mem = "Memory pressure is normal."
        case .warning: mem = "Memory pressure is high."
        case .critical: mem = "Memory pressure is critical."
        case nil: mem = "Memory pressure not measured."
        }
        var disk = "Free space not measured."
        if let free = s.diskFreeBytes {
            disk = gb(free) + " free" + (s.diskVolumeName.map { " on \($0)" } ?? "")
                + (s.diskFolderIsFallback ? " (the default recording folder; the chosen folder is unavailable)." : ".")
        }
        var parts = [cpu, mem, disk]
        if let t = s.thermal, t != .nominal { parts.append("Thermal state is \(t.rawValue).") }
        return parts.joined(separator: " ")
    }

    static func diagnoseItems(_ s: SystemSample?) -> [DiagItem] {
        let pressureTone: DiagTone = { switch s?.pressure { case .ok: return .good; case .warning: return .warn; case .critical: return .bad; case nil: return .neutral } }()
        let thermalTone: DiagTone = { switch s?.thermal { case .nominal: return .good; case .fair: return .warn; case .serious, .critical: return .bad; case nil: return .neutral } }()
        return [
            DiagItem(label: "CPU", value: s?.cpuPercent.map { "\($0)%" }),
            DiagItem(label: "Memory pressure", value: s?.pressure.map { pressureWord($0) }, tone: pressureTone),
            DiagItem(label: "Recording disk",
                     value: s?.diskFreeBytes.map {
                         gb($0) + " free" + (s?.diskVolumeName.map { " on \($0)" } ?? "")
                             + (s?.diskFolderIsFallback == true ? " (the default recording folder; the chosen folder is unavailable)" : "")
                     }, wrap: true),
            DiagItem(label: "Thermal state", value: s?.thermal?.rawValue, tone: thermalTone),
        ]
    }
}

struct SystemProbe {
    var cpuTicks: () -> (busy: UInt64, total: UInt64)?
    var pressure: () -> SystemSample.Pressure?
    var volume: (String) -> (free: Int64, name: String)?
    var thermal: () -> SystemSample.Thermal?

    static let real = SystemProbe(
        cpuTicks: {
            var info = host_cpu_load_info()
            var count = mach_msg_type_number_t(MemoryLayout<host_cpu_load_info_data_t>.size / MemoryLayout<integer_t>.size)
            let result = withUnsafeMutablePointer(to: &info) {
                $0.withMemoryRebound(to: integer_t.self, capacity: Int(count)) {
                    host_statistics(mach_host_self(), HOST_CPU_LOAD_INFO, $0, &count)
                }
            }
            guard result == KERN_SUCCESS else { return nil }
            let user = UInt64(info.cpu_ticks.0), system = UInt64(info.cpu_ticks.1)
            let idle = UInt64(info.cpu_ticks.2), nice = UInt64(info.cpu_ticks.3)
            return (user + system + nice, user + system + idle + nice)
        },
        pressure: {
            // The kernel's own current level (1 normal, 2 warning, 4 critical). Unlike a
            // DispatchSource latch it has a value before the first pressure event.
            var level: Int32 = 0
            var size = MemoryLayout<Int32>.size
            guard sysctlbyname("kern.memorystatus_vm_pressure_level", &level, &size, nil, 0) == 0 else { return nil }
            switch level { case 1: return .ok; case 2: return .warning; case 4: return .critical; default: return nil }
        },
        volume: { path in
            let url = URL(fileURLWithPath: path)
            let keys: Set<URLResourceKey> = [.volumeAvailableCapacityForImportantUsageKey, .volumeNameKey]
            guard let values = try? url.resourceValues(forKeys: keys),
                  let free = values.volumeAvailableCapacityForImportantUsage else { return nil }
            return (free, values.volumeName ?? "")
        },
        thermal: {
            switch ProcessInfo.processInfo.thermalState {
            case .nominal: return .nominal
            case .fair: return .fair
            case .serious: return .serious
            case .critical: return .critical
            @unknown default: return nil
            }
        })
}

/// Samples on one utility queue; never touches the main thread or the render path.
final class SystemResourceSampler {
    static let defaultInterval: TimeInterval = 2

    let interval: TimeInterval
    private let probe: SystemProbe
    private let recordingFolder: () -> SystemDiskFolder?
    private let publish: (SystemSample) -> Void
    private let queue = DispatchQueue(label: "us.iamfatness.corevideopro.system-sampler", qos: .utility)
    private let lock = NSLock()
    private var timer: DispatchSourceTimer?
    private var stopped = true
    private var previous: (busy: UInt64, total: UInt64)?

    init(interval: TimeInterval = SystemResourceSampler.defaultInterval, probe: SystemProbe = .real,
         recordingFolder: @escaping () -> SystemDiskFolder?, publish: @escaping (SystemSample) -> Void) {
        self.interval = interval
        self.probe = probe
        self.recordingFolder = recordingFolder
        self.publish = publish
    }

    func start() {
        lock.lock(); defer { lock.unlock() }
        guard timer == nil else { return }
        stopped = false
        let t = DispatchSource.makeTimerSource(queue: queue)
        t.schedule(deadline: .now(), repeating: interval, leeway: .milliseconds(Int(min(interval, 2) * 100)))
        t.setEventHandler { [weak self] in self?.tick() }
        timer = t
        t.resume()
    }

    func stop() {
        lock.lock()
        stopped = true
        timer?.cancel()
        timer = nil
        lock.unlock()
        queue.sync {}   // an in-flight tick has finished and will not publish
    }

    private func tick() {
        var sample = SystemSample()
        if let now = probe.cpuTicks() {
            if let before = previous { sample.cpuPercent = SystemReadout.cpuPercent(previous: before, current: now) }
            previous = now
        } else {
            previous = nil
        }
        sample.pressure = probe.pressure()
        let folder = recordingFolder()
        if let vol = probe.volume(folder?.path ?? NSHomeDirectory()) {
            sample.diskFreeBytes = vol.free
            sample.diskVolumeName = vol.name.isEmpty ? nil : vol.name
            sample.diskFolderIsFallback = folder?.isFallback ?? false
        }
        sample.thermal = probe.thermal()
        lock.lock(); let live = !stopped; lock.unlock()
        if live { publish(sample) }
    }
}

/// What the sampler queue needs to decide the disk folder, written by the model (main actor) and read
/// on the sampler queue, where the existence check (a stat that may hang on a dropped drive) runs.
final class SystemSamplerFolderBox: @unchecked Sendable {
    struct Inputs { var recording = false; var coreTargetFolder: String?; var chosen = ""; var defaultFolder = "" }
    private let lock = NSLock()
    private var inputs = Inputs()
    func set(_ value: Inputs) { lock.lock(); inputs = value; lock.unlock() }
    func resolve() -> SystemDiskFolder? {
        lock.lock(); let i = inputs; lock.unlock()
        guard !i.defaultFolder.isEmpty else { return nil }
        return SystemDiskTarget.resolve(recording: i.recording, coreTargetFolder: i.coreTargetFolder, chosen: i.chosen,
                                        defaultFolder: i.defaultFolder, folderExists: { FileManager.default.fileExists(atPath: $0) })
    }
}
