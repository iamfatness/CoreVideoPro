// C15 Task 16 (IO-45): a warning, never a refusal, when the stream settings are heavy for this
// Mac. Pure policy. It disables nothing and never lowers quality; the bands are PROVISIONAL until
// measured on base M-series hardware (plan Task 17 step 5). A chip the table has no evidence for
// (an M5 or later base chip, an unknown chip with more than 8 GB) gets no advisory, not a guess.

import Foundation

struct MachineForAdvisory: Equatable {
    let chipName: String          // "Apple M2"
    let gpuTier: String?          // "apple-m2", "apple-m3-pro", or nil
    let ramGigabytes: Int

    static func probe() -> MachineForAdvisory {
        make(brand: sysctlBrand(), memoryBytes: ProcessInfo.processInfo.physicalMemory)
    }

    /// A missing brand or memory reading stays missing (empty name, 0 GB); the policy treats that
    /// as untrustworthy and gives no advisory.
    static func make(brand: String?, memoryBytes: UInt64) -> MachineForAdvisory {
        MachineForAdvisory(chipName: brand ?? "Unknown chip",
                           gpuTier: MachineClassProbe.gpuTier(brandString: brand),
                           ramGigabytes: memoryBytes > 0 ? MachineClassProbe.ramGigabytes(memoryBytes) : 0)
    }

    /// A real memory reading and a name that is an Apple M-series chip ("Apple M2", "Apple M3 Pro").
    /// Rosetta ("VirtualApple..."), a missing brand or a failed memory read are not trusted.
    var isTrustworthy: Bool {
        guard ramGigabytes > 0 else { return false }
        let words = chipName.split(separator: " ")
        guard words.count >= 2, words[0] == "Apple", words[1].count >= 2, words[1].first == "M",
              words[1].dropFirst().allSatisfy(\.isNumber) else { return false }
        return true
    }

    private static func sysctlBrand() -> String? {
        var size = 0
        guard sysctlbyname("machdep.cpu.brand_string", nil, &size, nil, 0) == 0, size > 0 else { return nil }
        var buffer = [CChar](repeating: 0, count: size)
        guard sysctlbyname("machdep.cpu.brand_string", &buffer, &size, nil, 0) == 0 else { return nil }
        return String(cString: buffer)
    }
}

struct StreamWorkload: Equatable {
    let canvasHeight: Int
    let streamFps: Int
    let streaming: Bool
    let recordingIsos: Bool
}

enum StreamAdvisoryPolicy {
    /// Provisional band (spec section 9, decision 4): the base M1 to M4 chips, or 8 GB or less.
    static func isConstrained(_ m: MachineForAdvisory) -> Bool {
        guard m.isTrustworthy else { return false }
        if ["apple-m1", "apple-m2", "apple-m3", "apple-m4"].contains(m.gpuTier ?? "") { return true }
        return m.ramGigabytes <= 8
    }

    /// First match wins. nil means no warning.
    static func advisory(_ m: MachineForAdvisory, _ w: StreamWorkload) -> String? {
        guard isConstrained(m) else { return nil }
        let prefix = "This Mac (\(m.chipName), \(m.ramGigabytes) GB): "
        if w.canvasHeight >= 2160 { return prefix + "a 4K canvas may drop frames." }
        if w.canvasHeight >= 1440 && w.streamFps >= 60 {
            return prefix + "a 1440p canvas with a 60 fps stream may drop frames."
        }
        if w.streaming && w.recordingIsos { return prefix + "streaming while recording ISOs may drop frames." }
        return nil
    }
}
