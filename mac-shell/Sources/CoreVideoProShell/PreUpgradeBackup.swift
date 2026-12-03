// PreUpgradeBackup — a rollback copy of the show files before the first launch of
// a newer version. `<name>.pre-<version>-<yyyyMMddHHmmss>.bak` beside each tracked
// file. A copy is never replaced. A failed copy blocks (the version is not
// recorded, so the next launch retries). A build with no X.Y.Z version (swift run)
// skips it. The last-run version lives in its own file so a damaged settings file
// cannot hide an upgrade.

import Foundation

enum ShowFilePaths {
    /// Directory of ShellPrefs.path (the harness temp dir under the harness).
    static var supportDirectory: String { (ShellPrefs.path as NSString).deletingLastPathComponent }
    static var statePath: String { supportDirectory + "/show-files-state.json" }
    static var graphicsDocument: String {
        ShellHarness.isActive ? supportDirectory + "/graphics/default.json" : GraphicsDocumentStore.defaultPath
    }
    static var tracked: [String] { [ShellPrefs.path, SourceGradeFile.path, graphicsDocument] }

    /// Why a harness run must not proceed: any tracked file or the state file that
    /// resolves into the operator's real Application Support folder. Nil when isolated.
    static func isolationFailure(paths: [String], realDirectory: String) -> String? {
        paths.contains { ($0 as NSString).standardizingPath.hasPrefix(realDirectory) }
            ? "shell harness ABORTED: show-file paths resolve into the operator's real folder (\(realDirectory)); "
                + "refusing to run any test that could read or replace them."
            : nil
    }

    static let realDirectory = NSHomeDirectory() + "/Library/Application Support/CoreVideoPro"
}

enum PreUpgradeOutcome: Equatable {
    case notNeeded, copied(version: String, files: Int), blocked(String), skippedNoVersion
}

enum PreUpgradeBackup {
    static let blockedNotice = "The copy of your show files that is made before an update could not be saved. Settings updates are waiting. Free some disk space or check file access, then restart CoreVideo Pro."

    private static func parts(_ v: String) -> [Int]? {
        let p = v.split(separator: ".", omittingEmptySubsequences: false)
        guard p.count == 3 else { return nil }
        let n = p.compactMap { s -> Int? in
            s.isEmpty || !s.allSatisfy({ $0.isASCII && $0.isNumber }) ? nil : Int(s)
        }
        return n.count == 3 ? n : nil
    }

    static func isValidVersion(_ v: String) -> Bool { parts(v) != nil }

    static func isNewer(_ a: String, than b: String) -> Bool {
        guard let x = parts(a), let y = parts(b) else { return false }
        return x.lexicographicallyPrecedes(y) ? false : x != y
    }

    static func backupName(for path: String, version: String, at date: Date) -> String {
        "\(path).pre-\(version)-\(SafeJSONFile.stamp(date)).bak"
    }

    private static func readState(_ statePath: String) -> String? {
        guard let data = FileManager.default.contents(atPath: statePath),
              let obj = (try? JSONSerialization.jsonObject(with: data)) as? JSONObject,
              let v = obj["lastRunVersion"] as? String, isValidVersion(v) else { return nil }
        return v
    }

    private static func writeState(_ version: String, _ statePath: String) {
        try? FileManager.default.createDirectory(atPath: (statePath as NSString).deletingLastPathComponent,
                                                 withIntermediateDirectories: true)
        let data = (try? JSONSerialization.data(withJSONObject: ["lastRunVersion": version],
                                                options: [.sortedKeys])) ?? Data()
        try? data.write(to: URL(fileURLWithPath: statePath), options: .atomic)
    }

    private static func hasCopy(for path: String, version: String) -> Bool {
        let dir = (path as NSString).deletingLastPathComponent
        let prefix = (path as NSString).lastPathComponent + ".pre-\(version)-"
        let names = (try? FileManager.default.contentsOfDirectory(atPath: dir)) ?? []
        return names.contains { $0.hasPrefix(prefix) && $0.hasSuffix(".bak") }
    }

    static func run(runningVersion: String?, files: [String], statePath: String, now: Date = Date(),
                    copy: (String, String) throws -> Void = { try FileManager.default.copyItem(atPath: $0, toPath: $1) }) -> PreUpgradeOutcome {
        guard let running = runningVersion, isValidVersion(running) else { return .skippedNoVersion }
        let recorded = readState(statePath)
        if let recorded, !isNewer(running, than: recorded) {
            if recorded != running { writeState(running, statePath) }
            return .notNeeded
        }
        var copied = 0
        for file in files where FileManager.default.fileExists(atPath: file) && !hasCopy(for: file, version: running) {
            do {
                try copy(file, backupName(for: file, version: running, at: now))
                copied += 1
            } catch {
                return .blocked(blockedNotice)
            }
        }
        writeState(running, statePath)
        return copied > 0 ? .copied(version: running, files: copied) : .notNeeded
    }
}
