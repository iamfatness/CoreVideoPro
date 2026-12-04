// PreUpgradeBackup — a rollback copy of the show files before the first launch of
// a different version (upgrade, downgrade or re-upgrade).
// `<name>.pre-<version>-<yyyyMMddHHmmss>.n<seq>.bak` beside each tracked file. A copy
// is never replaced. A failed copy blocks (the version is not recorded, so the next
// launch retries and completes the same set). A build with no X.Y.Z version (swift run)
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

    /// Whether `data` is a usable copy of the tracked file `original` (restore checks every
    /// file with this before it swaps anything). Settings and grades use their loaders' own
    /// rules; the graphics document needs a JSON object with a numeric schemaVersion.
    static func isUsable(original: String, data: Data) -> Bool {
        switch (original as NSString).lastPathComponent {
        case (ShellPrefs.path as NSString).lastPathComponent: return ShellPrefs.isUsable(data)
        case (SourceGradeFile.path as NSString).lastPathComponent: return SourceGradeFile.isUsable(data)
        default:
            guard let root = (try? JSONSerialization.jsonObject(with: data)) as? JSONObject else { return false }
            if (original as NSString).lastPathComponent == (graphicsDocument as NSString).lastPathComponent {
                return root["schemaVersion"] is NSNumber
            }
            return true
        }
    }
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

    static func backupName(for path: String, version: String, at date: Date, sequence: Int) -> String {
        "\(path).pre-\(version)-\(SafeJSONFile.stamp(date)).n\(sequence).bak"
    }

    private struct State { var lastRunVersion: String?; var pendingVersion: String?; var pendingSequence: Int? }

    private static func readState(_ statePath: String) -> State {
        guard let data = FileManager.default.contents(atPath: statePath),
              let obj = (try? JSONSerialization.jsonObject(with: data)) as? JSONObject else { return State() }
        let last = (obj["lastRunVersion"] as? String).flatMap { isValidVersion($0) ? $0 : nil }
        let pending = (obj["pendingCopyVersion"] as? String).flatMap { isValidVersion($0) ? $0 : nil }
        return State(lastRunVersion: last, pendingVersion: pending, pendingSequence: obj["pendingCopySequence"] as? Int)
    }

    @discardableResult
    private static func writeState(_ state: State, _ statePath: String) -> Bool {
        try? FileManager.default.createDirectory(atPath: (statePath as NSString).deletingLastPathComponent,
                                                 withIntermediateDirectories: true)
        var obj: JSONObject = [:]
        if let v = state.lastRunVersion { obj["lastRunVersion"] = v }
        if let v = state.pendingVersion, let n = state.pendingSequence {
            obj["pendingCopyVersion"] = v; obj["pendingCopySequence"] = n
        }
        guard let data = try? JSONSerialization.data(withJSONObject: obj, options: [.sortedKeys]) else { return false }
        return (try? data.write(to: URL(fileURLWithPath: statePath), options: .atomic)) != nil
    }

    /// True when some complete pre-upgrade set covers every existing file byte for byte.
    private static func alreadyCopied(_ existing: [String]) -> Bool {
        let fm = FileManager.default
        let current = Dictionary(uniqueKeysWithValues: existing.map { ($0, fm.contents(atPath: $0)) })
        return BackupSets.list(tracked: existing).contains { set in
            set.kind == .preUpgrade && set.files.count == existing.count && set.files.allSatisfy { file in
                guard let now = current[file.original] ?? nil else { return false }
                return fm.contents(atPath: file.backup) == now
            }
        }
    }

    private static func hasCopy(for path: String, version: String, sequence: Int) -> Bool {
        let dir = (path as NSString).deletingLastPathComponent
        let prefix = (path as NSString).lastPathComponent + ".pre-\(version)-"
        let suffix = ".n\(sequence).bak"
        let names = (try? FileManager.default.contentsOfDirectory(atPath: dir)) ?? []
        return names.contains { $0.hasPrefix(prefix) && $0.hasSuffix(suffix) }
    }

    /// Any change of version (upgrade, downgrade, re-upgrade) copies the show files before
    /// this version can rewrite them. The copy is keyed by a sequence number recorded as
    /// pending in the state file, so a retry after a failed copy completes the SAME set and
    /// a later version change always makes a NEW one (a re-upgrade copies the work done in
    /// between). Each copy is written to a temp name, verified against its file, then renamed.
    static func run(runningVersion: String?, files: [String], statePath: String, now: Date = Date(),
                    copy: (String, String) throws -> Void = { try FileManager.default.copyItem(atPath: $0, toPath: $1) }) -> PreUpgradeOutcome {
        guard let running = runningVersion, isValidVersion(running) else { return .skippedNoVersion }
        var state = readState(statePath)
        if state.lastRunVersion == running { return .notNeeded }
        let existing = files.filter { FileManager.default.fileExists(atPath: $0) }
        if existing.isEmpty {
            state = State(lastRunVersion: running)
            writeState(state, statePath)
            return .notNeeded
        }
        // An existing pre-upgrade set already holding exactly these bytes makes a new copy
        // redundant: switching versions with no work in between stores nothing new (and so
        // pushes no older copy out).
        if state.pendingVersion != running, alreadyCopied(existing) {
            writeState(State(lastRunVersion: running), statePath)
            return .notNeeded
        }
        let sequence: Int
        if state.pendingVersion == running, let n = state.pendingSequence {
            sequence = n
        } else {
            sequence = BackupSets.nextSequence(files: files)
            state.pendingVersion = running; state.pendingSequence = sequence
            guard writeState(state, statePath) else { return .blocked(blockedNotice) }
        }
        var copied = 0
        for file in existing where !hasCopy(for: file, version: running, sequence: sequence) {
            do {
                try BackupSets.copyVerified(file, to: backupName(for: file, version: running, at: now, sequence: sequence), copy: copy)
                copied += 1
            } catch {
                return .blocked(blockedNotice)
            }
        }
        writeState(State(lastRunVersion: running), statePath)
        return copied > 0 ? .copied(version: running, files: copied) : .notNeeded
    }
}
