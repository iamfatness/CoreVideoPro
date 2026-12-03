// BackupSets — list, create, prune and restore the rollback copies that sit beside
// the tracked show files. Plain file copies; the name grammar is the only index:
//   <name>.pre-<version>-<stamp>.n<seq>.bak   a pre-upgrade set (grouped by seq)
//   <name>.before-import-<stamp>.n<seq>.bak   a before-import set
//   <name>.before-restore-<stamp>.n<seq>.bak  a before-restore set (the undo of a restore)
// <seq> is a monotonic sequence (max found + 1): sets are ordered by it, never by the
// wall clock. Names without `.n<seq>` (written before it existed) still parse.
//   <name>.bak                             the last good save (never removed here)
// Damaged files (<stem>.damaged-<stamp>.<ext>) are not in this grammar: they are
// never listed for removal and never deleted by the app.

import Foundation

struct BackupFile: Equatable { var original: String; var backup: String }

struct BackupSet: Equatable, Identifiable {
    enum Kind: String { case preUpgrade, beforeImport, beforeRestore, lastGood }
    var id: String
    var kind: Kind
    var label: String
    var date: Date
    var files: [BackupFile]
    /// Monotonic order of creation, stored in the file names (`.n<seq>`); nil = written before it existed.
    var sequence: Int? = nil
}

/// A backup set whose bytes were copied aside the moment the operator picked it.
struct StagedRestore: Equatable {
    var picked: BackupSet
    /// Same set, every `backup` pointing at the staged copy.
    var staged: BackupSet
    var directory: String
}

enum BackupSets {
    /// Copies the picked set's bytes into a private temp folder NOW, before any flush or
    /// autosave can rotate `.bak` (or prune the set) while the confirm dialog is open. The
    /// restore then swaps from these copies, never from the paths read at swap time.
    static func stage(_ set: BackupSet) throws -> StagedRestore {
        let fm = FileManager.default
        let dir = (NSTemporaryDirectory() as NSString)
            .appendingPathComponent("corevideo-restore-" + UUID().uuidString.lowercased())
        try fm.createDirectory(atPath: dir, withIntermediateDirectories: true)
        var staged = set
        do {
            for (i, file) in set.files.enumerated() {
                guard isRegularFile(file.backup) else { throw CocoaError(.fileReadNoSuchFile) }
                let target = dir + "/\(i)-" + (file.backup as NSString).lastPathComponent
                try fm.copyItem(atPath: file.backup, toPath: target)
                guard let data = fm.contents(atPath: target), ShowFilePaths.isUsable(original: file.original, data: data)
                else { throw CocoaError(.fileReadCorruptFile) }
                staged.files[i].backup = target
            }
        } catch {
            try? fm.removeItem(atPath: dir)
            throw error
        }
        return StagedRestore(picked: set, staged: staged, directory: dir)
    }

    static func discard(_ staged: StagedRestore) {
        guard !staged.directory.isEmpty else { return }
        try? FileManager.default.removeItem(atPath: staged.directory)
    }

    /// A plain file, not a symlink (a symlinked backup is never followed).
    static func isRegularFile(_ path: String) -> Bool {
        let type = (try? FileManager.default.attributesOfItem(atPath: path))?[.type] as? FileAttributeType
        return type == .typeRegular
    }

    /// Kept-aside damaged files (`<stem>.damaged-<stamp>[-n].<ext>`) beside each tracked
    /// file, oldest first. Listed on the Show files card; never removed by the app.
    static func damagedFiles(tracked: [String]) -> [String] {
        var found: [String] = []
        for original in tracked {
            let dir = (original as NSString).deletingLastPathComponent
            let stem = ((original as NSString).lastPathComponent as NSString).deletingPathExtension
            for name in (try? FileManager.default.contentsOfDirectory(atPath: dir)) ?? []
            where name.hasPrefix(stem + ".damaged-") {
                found.append(dir + "/" + name)
            }
        }
        return Array(Set(found)).sorted { ($0 as NSString).lastPathComponent < ($1 as NSString).lastPathComponent }
    }

    /// Removes temp files a crash mid-save, mid-copy or mid-restore left beside the tracked
    /// files (`<name>.restore.tmp`, `.bak.tmp`, `.save.tmp`, `<name>.<backup>.bak.tmp`).
    /// Each is a partial copy of a file that still exists whole. Called at launch, before any
    /// save. Never touches a live file, a backup, or a damaged file.
    static func cleanLeftovers(tracked: [String]) {
        let fm = FileManager.default
        for original in tracked {
            let dir = (original as NSString).deletingLastPathComponent
            let base = (original as NSString).lastPathComponent
            for name in (try? fm.contentsOfDirectory(atPath: dir)) ?? []
            where name.hasPrefix(base + ".") && name.hasSuffix(".tmp") {
                try? fm.removeItem(atPath: dir + "/" + name)
            }
        }
    }

    static let keepPreUpgrade = 3, keepBeforeImport = 10, keepBeforeRestore = 3

    private static func parseStamp(_ s: String) -> Date? {
        guard s.count == 14, s.allSatisfy({ $0.isASCII && $0.isNumber }) else { return nil }
        let f = DateFormatter()
        f.locale = Locale(identifier: "en_US_POSIX")
        f.timeZone = TimeZone(identifier: "UTC")
        f.dateFormat = "yyyyMMddHHmmss"
        return f.date(from: s)
    }

    /// "pre-1.1.0-19700101000000.n3" -> ("pre-1.1.0-19700101000000", 3).
    static func splitSequence(_ middle: String) -> (String, Int?) {
        guard let dot = middle.lastIndex(of: "."), middle[middle.index(after: dot)...].first == "n" else { return (middle, nil) }
        let digits = middle[middle.index(dot, offsetBy: 2)...]
        guard !digits.isEmpty, digits.allSatisfy({ $0.isASCII && $0.isNumber }), let n = Int(digits) else { return (middle, nil) }
        return (String(middle[..<dot]), n)
    }

    /// One more than the highest sequence in any backup name beside `files` (and the
    /// tracked show files), so a new set always sorts newest whatever the clock says.
    static func nextSequence(files: [String]) -> Int {
        let dirs = Set((files + ShowFilePaths.tracked).map { ($0 as NSString).deletingLastPathComponent })
        var highest = 0
        for dir in dirs {
            for name in (try? FileManager.default.contentsOfDirectory(atPath: dir)) ?? [] where name.hasSuffix(".bak") {
                if let n = splitSequence(String(name.dropLast(4))).1 { highest = max(highest, n) }
            }
        }
        return highest + 1
    }

    static func list(tracked: [String]) -> [BackupSet] {
        let fm = FileManager.default
        var pre: [String: BackupSet] = [:]
        var single: [String: BackupSet] = [:]
        var lastGood: [BackupFile] = []
        var lastGoodDate = Date.distantPast
        for original in tracked {
            let dir = (original as NSString).deletingLastPathComponent
            let base = (original as NSString).lastPathComponent
            let names = (try? fm.contentsOfDirectory(atPath: dir)) ?? []
            for name in names where name.hasPrefix(base + ".") && name.hasSuffix(".bak") {
                let backup = dir + "/" + name
                guard isRegularFile(backup) else { continue }
                let (middle, seq) = splitSequence(String(name.dropFirst(base.count + 1).dropLast(4)))
                let file = BackupFile(original: original, backup: backup)
                if middle.isEmpty { continue }
                let seqTag = seq.map { "-n\($0)" } ?? ""
                if middle.hasPrefix("pre-") {
                    // pre-<version>-<stamp>
                    let rest = middle.dropFirst(4)
                    guard let dash = rest.lastIndex(of: "-") else { continue }
                    let version = String(rest[rest.startIndex..<dash])
                    guard let date = parseStamp(String(rest[rest.index(after: dash)...])),
                          PreUpgradeBackup.isValidVersion(version) else { continue }
                    let id = "pre-" + version + seqTag
                    if var set = pre[id] {
                        set.files.append(file); set.date = min(set.date, date); pre[id] = set
                    } else {
                        pre[id] = BackupSet(id: id, kind: .preUpgrade, label: "Before \(version)", date: date,
                                            files: [file], sequence: seq)
                    }
                } else if middle.hasPrefix("before-import-") || middle.hasPrefix("before-restore-") {
                    let isImport = middle.hasPrefix("before-import-")
                    let prefix = isImport ? "before-import-" : "before-restore-"
                    let stamp = String(middle.dropFirst(prefix.count))
                    guard let date = parseStamp(stamp) else { continue }
                    let id = prefix + stamp + seqTag
                    if var set = single[id] {
                        set.files.append(file); single[id] = set
                    } else {
                        single[id] = BackupSet(id: id, kind: isImport ? .beforeImport : .beforeRestore,
                                               label: isImport ? "Before import" : "Before restore", date: date,
                                               files: [file], sequence: seq)
                    }
                }
            }
            if isRegularFile(original + ".bak") {
                lastGood.append(BackupFile(original: original, backup: original + ".bak"))
                let m = (try? fm.attributesOfItem(atPath: original + ".bak"))?[.modificationDate] as? Date
                if let m, m > lastGoodDate { lastGoodDate = m }
            }
        }
        var sets = Array(pre.values) + Array(single.values)
        if !lastGood.isEmpty {
            sets.append(BackupSet(id: "last-good", kind: .lastGood, label: "Last good save (.bak)",
                                  date: lastGoodDate, files: lastGood))
        }
        for i in sets.indices { sets[i].files.sort { $0.original < $1.original } }
        return sets.sorted { $0.date != $1.date ? $0.date > $1.date : $0.id > $1.id }
    }

    /// beforeImport / beforeRestore only. A copy is never replaced: when a name is
    /// taken (two sets in one second) the stamp moves forward until every name is free.
    static func create(_ kind: BackupSet.Kind, files: [String], now: Date = Date()) throws -> BackupSet {
        let word: String
        switch kind {
        case .beforeImport: word = "before-import"
        case .beforeRestore: word = "before-restore"
        default: throw CocoaError(.fileWriteUnknown)
        }
        let fm = FileManager.default
        let existing = files.filter { fm.fileExists(atPath: $0) }
        var date = now
        let seq = nextSequence(files: files)
        func target(_ f: String) -> String { "\(f).\(word)-\(SafeJSONFile.stamp(date)).n\(seq).bak" }
        while existing.contains(where: { fm.fileExists(atPath: target($0)) }) {
            date = date.addingTimeInterval(1)
        }
        var made: [BackupFile] = []
        for f in existing {
            let t = target(f)
            try copyVerified(f, to: t)
            made.append(BackupFile(original: f, backup: t))
        }
        let set = BackupSet(id: "\(word)-\(SafeJSONFile.stamp(date))-n\(seq)", kind: kind,
                            label: kind == .beforeImport ? "Before import" : "Before restore", date: date,
                            files: made, sequence: seq)
        if kind == .beforeRestore { madeThisSession.insert(set.id) }
        return set
    }

    /// Before-restore sets made by this process: never pruned automatically (they may hold
    /// the only copy of the work a restore replaced).
    static var madeThisSession: Set<String> = []

    /// Copies to `<target>.tmp`, checks the bytes match the source, fsyncs, then renames into
    /// place. A copy that died half way never appears under a backup name.
    static func copyVerified(_ source: String, to target: String,
                             copy: (String, String) throws -> Void = { try FileManager.default.copyItem(atPath: $0, toPath: $1) }) throws {
        let fm = FileManager.default
        let tmp = target + ".tmp"
        try? fm.removeItem(atPath: tmp)
        do {
            try copy(source, tmp)
            guard let original = fm.contents(atPath: source), let copied = fm.contents(atPath: tmp), original == copied
            else { throw CocoaError(.fileWriteUnknown) }
            if let handle = FileHandle(forUpdatingAtPath: tmp) { try? handle.synchronize(); try? handle.close() }
            try SafeJSONFile.rename(tmp, target)
        } catch {
            try? fm.removeItem(atPath: tmp)
            throw error
        }
    }

    /// Newest first by the sequence stored in the set's names, never by the wall clock (a
    /// clock that was wrong would make the set just made look oldest). Sets written before
    /// the sequence existed sort below every sequenced set, by date among themselves.
    static func newestFirst(_ a: BackupSet, _ b: BackupSet) -> Bool {
        let x = a.sequence ?? -1, y = b.sequence ?? -1
        if x != y { return x > y }
        return a.date != b.date ? a.date > b.date : a.id > b.id
    }

    /// Sets beyond the keep counts (3 pre-upgrade, 10 before-import, 3 before-restore), by
    /// sequence. Never the newest set of a kind, and never a before-restore set made in this
    /// session (it may hold the only copy of the work a restore replaced).
    static func surplus(_ sets: [BackupSet]) -> [BackupSet] {
        func beyond(_ kind: BackupSet.Kind, _ keep: Int) -> [BackupSet] {
            let ofKind = sets.filter { $0.kind == kind }.sorted(by: newestFirst)
            return Array(ofKind.dropFirst(max(keep, 1)))
        }
        return (beyond(.preUpgrade, keepPreUpgrade) + beyond(.beforeImport, keepBeforeImport)
                + beyond(.beforeRestore, keepBeforeRestore))
            .filter { !($0.kind == .beforeRestore && madeThisSession.contains($0.id)) }
            .sorted { newestFirst($1, $0) }
    }

    /// Never removes the last good save.
    static func remove(_ sets: [BackupSet]) {
        for set in sets where set.kind != .lastGood {
            for file in set.files { try? FileManager.default.removeItem(atPath: file.backup) }
        }
    }

    /// Owner decision: older sets go automatically, so only the last 3 pre-upgrade and
    /// the last 10 before-import (and 3 before-restore) sets stay. Called after a
    /// pre-upgrade copy, after an import's backup, and after a restore. Removes backup
    /// copies only: damaged files and the live files are never touched.
    static func pruneAutomatically(tracked: [String]) {
        remove(surplus(list(tracked: tracked)))
    }

    /// Returns the before-restore set it made. Writes stay suspended afterwards (the
    /// pending autosave and grade save must not overwrite the restored files); the
    /// caller relaunches. On a thrown error writes resume and the error is rethrown;
    /// files already swapped stay swapped and the before-restore set names them.
    static func restore(_ set: BackupSet, now: Date = Date()) throws -> BackupSet {
        // Every file is checked before any is swapped: an unusable backup changes nothing.
        for file in set.files {
            guard isRegularFile(file.backup), let data = FileManager.default.contents(atPath: file.backup),
                  ShowFilePaths.isUsable(original: file.original, data: data)
            else { throw CocoaError(.fileReadCorruptFile) }
        }
        SafeJSONFile.writesSuspended = true
        do {
            let undo = try create(.beforeRestore, files: set.files.map(\.original), now: now)
            let fm = FileManager.default
            for file in set.files {
                try fm.createDirectory(atPath: (file.original as NSString).deletingLastPathComponent,
                                       withIntermediateDirectories: true)
                let tmp = file.original + ".restore.tmp"
                try? fm.removeItem(atPath: tmp)
                try fm.copyItem(atPath: file.backup, toPath: tmp)
                if fm.fileExists(atPath: file.original) {
                    _ = try fm.replaceItemAt(URL(fileURLWithPath: file.original), withItemAt: URL(fileURLWithPath: tmp))
                } else {
                    try fm.moveItem(atPath: tmp, toPath: file.original)
                }
            }
            return undo
        } catch {
            SafeJSONFile.writesSuspended = false
            throw error
        }
    }
}

/// Reopens the app after a restore once the old process has EXITED (not after a fixed
/// sleep: a slow quit would let the new copy start while the old one still runs). Paths
/// are passed as arguments, never spliced into the script. If the quit never happens the
/// waiter keeps waiting and reopens the app whenever the operator does quit.
enum RestoreRelaunch {
    static func arguments(bundlePath: String, pid: Int32, opener: String = "/usr/bin/open") -> [String] {
        ["-c", "while /bin/kill -0 \"$1\" 2>/dev/null; do /bin/sleep 0.2; done; exec \"$2\" \"$0\"",
         bundlePath, String(pid), opener]
    }
}
