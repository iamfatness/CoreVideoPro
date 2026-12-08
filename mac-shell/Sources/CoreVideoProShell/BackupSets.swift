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

enum RestoreError: Error {
    /// Some files were swapped and could not be put back. `undo` holds the files as they
    /// were before the restore began.
    case halfRestored(undo: BackupSet)
}

/// A restore that began swapping files and has not been seen to finish: the "Before
/// restore" set that holds the files as they were.
struct HalfDoneRestore: Equatable {
    var setId: String
    var date: Date
    /// Files the restore put where none existed. They are in no "Before restore" copy, so
    /// undoing the restore means removing them.
    var added: [String] = []
    /// The process that began the restore (0 = unknown).
    var ownerPid: Int32 = 0
}

/// The durable record of a restore in progress. Written (and fsynced) after the "Before
/// restore" copy exists and BEFORE the first file is swapped; removed when every file is
/// swapped, or every swapped file is put back. If it is still there at launch, the last
/// restore stopped part way (a failed rollback, a crash, a power cut) and the files may be
/// a mix. It is not a show file: it is written while saving is paused.
enum RestoreJournal {
    static var path: String { ShowFilePaths.supportDirectory + "/show-files-restore.json" }

    static func read(_ path: String = RestoreJournal.path) -> HalfDoneRestore? {
        guard let data = FileManager.default.contents(atPath: path),
              let obj = (try? JSONSerialization.jsonObject(with: data)) as? JSONObject,
              let id = obj["beforeRestoreId"] as? String, !id.isEmpty,
              let date = obj["date"] as? Double else { return nil }
        return HalfDoneRestore(setId: id, date: Date(timeIntervalSince1970: date),
                               added: (obj["added"] as? [Any])?.compactMap { $0 as? String } ?? [],
                               ownerPid: (obj["pid"] as? NSNumber)?.int32Value ?? 0)
    }

    /// Durable before it returns: the bytes are flushed to the disk itself (F_FULLFSYNC;
    /// plain fsync where the volume does not support it), renamed into place, and the
    /// folder entry is synced. The first swap happens only after this.
    static func write(_ entry: HalfDoneRestore, _ path: String = RestoreJournal.path) throws {
        let obj: JSONObject = ["beforeRestoreId": entry.setId, "date": entry.date.timeIntervalSince1970,
                               "added": entry.added, "pid": Int(entry.ownerPid)]
        let data = try JSONSerialization.data(withJSONObject: obj, options: [.sortedKeys])
        let dir = (path as NSString).deletingLastPathComponent
        try FileManager.default.createDirectory(atPath: dir, withIntermediateDirectories: true)
        let tmp = path + ".tmp"
        try? FileManager.default.removeItem(atPath: tmp)
        let fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0o644)
        guard fd >= 0 else { throw CocoaError(.fileWriteUnknown) }
        let written = data.withUnsafeBytes { Darwin.write(fd, $0.baseAddress, $0.count) }
        let synced = written == data.count && (fcntl(fd, F_FULLFSYNC) == 0 || fsync(fd) == 0)
        close(fd)
        guard synced, Darwin.rename(tmp, path) == 0 else {
            try? FileManager.default.removeItem(atPath: tmp)
            throw CocoaError(.fileWriteUnknown)
        }
        syncDirectory(dir)
    }

    static func clear(_ path: String = RestoreJournal.path) {
        guard FileManager.default.fileExists(atPath: path) else { return }
        try? FileManager.default.removeItem(atPath: path)
        syncDirectory((path as NSString).deletingLastPathComponent)
    }

    /// Makes a rename or removal in `dir` durable.
    static func syncDirectory(_ dir: String) {
        let fd = open(dir, O_RDONLY)
        guard fd >= 0 else { return }
        if fcntl(fd, F_FULLFSYNC) != 0 { fsync(fd) }
        close(fd)
    }

    /// The record decides what an undo deletes, so a path from it is removed only when it
    /// is EXACTLY one of the known show-file paths (the tracked files plus the originals of
    /// the set being restored). A file with a show file's name in another folder, a relative
    /// path or a `..` detour never matches.
    static func removable(_ path: String, among showFiles: [String]) -> Bool {
        showFiles.contains(path)
    }

    /// False when every file of the named "Before restore" set is byte-identical to the
    /// live file it was copied from and no file the restore added is present: the restore
    /// stopped before it changed anything (or was undone), so there is nothing to tell
    /// the operator. A set that is gone cannot
    /// prove that, so it counts as still mixed.
    static func stillMixed(_ entry: HalfDoneRestore, tracked: [String]) -> Bool {
        let fm = FileManager.default
        // A file the restore added is in no copy: its presence alone is a change.
        if entry.added.contains(where: { fm.fileExists(atPath: $0) }) { return true }
        guard let set = BackupSets.list(tracked: tracked).first(where: { $0.id == entry.setId }) else { return true }
        return !set.files.allSatisfy { file in
            guard let saved = fm.contents(atPath: file.backup), let live = fm.contents(atPath: file.original) else { return false }
            return saved == live
        }
    }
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
            .appendingPathComponent(stagingPrefix + "p\(getpid())-" + UUID().uuidString.lowercased())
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

    /// `corevideo-restore-p<pid>-<uuid>`: the pid says which process owns the folder.
    static let stagingPrefix = "corevideo-restore-"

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
        // The first copy made before a version ever ran is the pristine pre-upgrade state;
        // switching back and forth must not push it out (review round 2, M-4).
        var firstOfRepeatedVersion: Set<String> = []
        for (_, group) in Dictionary(grouping: sets.filter { $0.kind == .preUpgrade }, by: \.label) where group.count > 1 {
            if let first = group.sorted(by: newestFirst).last { firstOfRepeatedVersion.insert(first.id) }
        }
        return (beyond(.preUpgrade, keepPreUpgrade) + beyond(.beforeImport, keepBeforeImport)
                + beyond(.beforeRestore, keepBeforeRestore))
            .filter { !($0.kind == .beforeRestore && madeThisSession.contains($0.id)) }
            .filter { !firstOfRepeatedVersion.contains($0.id) }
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

    /// Puts `source`'s bytes at `original` (temp copy, then an atomic replace or a move).
    static func place(_ source: String, at original: String) throws {
        let fm = FileManager.default
        try fm.createDirectory(atPath: (original as NSString).deletingLastPathComponent,
                               withIntermediateDirectories: true)
        let tmp = original + ".restore.tmp"
        try? fm.removeItem(atPath: tmp)
        try fm.copyItem(atPath: source, toPath: tmp)
        if fm.fileExists(atPath: original) {
            _ = try fm.replaceItemAt(URL(fileURLWithPath: original), withItemAt: URL(fileURLWithPath: tmp))
        } else {
            try fm.moveItem(atPath: tmp, toPath: original)
        }
    }

    /// Removes `corevideo-restore-*` staging folders a crash left in the temp folder. Called
    /// at launch. A folder is removed only when nothing can still be using it: it is this
    /// process's own (nothing is staged yet at launch, so the pid was reused), its owner
    /// has exited, or it is older than a week. A folder with no owner in its name (written
    /// before the pid was) goes once it is an hour old. A second copy of the app starting
    /// while the first has a restore dialog open therefore leaves the first one's copy alone.
    static func sweepStagingFolders(root: String = NSTemporaryDirectory(), ownPid: Int32 = getpid(),
                                    isAlive: (Int32) -> Bool = BackupSets.processIsAlive, now: Date = Date()) {
        let fm = FileManager.default
        for name in (try? fm.contentsOfDirectory(atPath: root)) ?? [] where name.hasPrefix(stagingPrefix) {
            let path = (root as NSString).appendingPathComponent(name)
            let modified = (try? fm.attributesOfItem(atPath: path))?[.modificationDate] as? Date
            let age = modified.map { now.timeIntervalSince($0) } ?? 0
            let rest = name.dropFirst(stagingPrefix.count)
            let remove: Bool
            if rest.first == "p", let pid = Int32(rest.dropFirst().prefix { $0.isASCII && $0.isNumber }) {
                remove = pid == ownPid || !isAlive(pid) || age > 7 * 24 * 3600
            } else {
                remove = age > 3600
            }
            if remove { try? fm.removeItem(atPath: path) }
        }
    }

    /// Whether `pid` is another running copy of this app (tests replace it). Nothing
    /// enforces one process: LaunchServices reuses a running .app, but `open -n`, a second
    /// copy of the bundle or `swift run` start another. The executable is compared so a pid
    /// reused by an unrelated process (after a restart) never counts.
    static var liveInstanceProbe: (Int32) -> Bool = BackupSets.isLiveInstance

    static func isLiveInstance(_ pid: Int32) -> Bool {
        guard pid > 0, pid != getpid(), processIsAlive(pid) else { return false }
        func executable(_ p: Int32) -> String? {
            var buffer = [CChar](repeating: 0, count: 4096)
            return proc_pidpath(p, &buffer, UInt32(buffer.count)) > 0 ? String(cString: buffer) : nil
        }
        guard let theirs = executable(pid), let ours = executable(getpid()) else { return false }
        return theirs == ours
    }

    /// True while another running copy of the app owns the restore record: it may be in
    /// the middle of swapping files, so a launching copy must not clean up after it.
    static func restoreRunningElsewhere(journalPath: String = RestoreJournal.path) -> Bool {
        guard let entry = RestoreJournal.read(journalPath) else { return false }
        return liveInstanceProbe(entry.ownerPid)
    }

    static func processIsAlive(_ pid: Int32) -> Bool {
        guard pid > 0 else { return false }
        return kill(pid, 0) == 0 || errno == EPERM
    }

    /// The date as the Show files card and the notices print it.
    static func displayDate(_ date: Date) -> String {
        let f = DateFormatter()
        f.dateFormat = "d MMM yyyy HH:mm"
        return f.string(from: date)
    }

    /// Checks every file, pauses saving, copies the current files to a "Before restore"
    /// set, records the restore in `journalPath`, then swaps. Returns the set it made.
    /// - Success: saving stays paused (the pending autosave and grade save must not
    ///   overwrite the restored files); the journal is removed; the caller relaunches.
    /// - A failure before any file is swapped, or a swap failure that was fully put back:
    ///   saving goes back to what it was BEFORE this call (still paused if an earlier
    ///   restore left it paused) and the error is rethrown.
    /// - A swap failure that could not be put back: saving stays paused, the journal stays,
    ///   `RestoreError.halfRestored` is thrown.
    static func restore(_ set: BackupSet, now: Date = Date(), journalPath: String? = nil,
                        showFiles: [String] = ShowFilePaths.tracked,
                        place: (String, String) throws -> Void = BackupSets.place,
                        remove: (String) throws -> Void = { try FileManager.default.removeItem(atPath: $0) }) throws -> BackupSet {
        // Every file is checked before any is swapped: an unusable backup changes nothing.
        for file in set.files {
            guard isRegularFile(file.backup), let data = FileManager.default.contents(atPath: file.backup),
                  ShowFilePaths.isUsable(original: file.original, data: data)
            else { throw CocoaError(.fileReadCorruptFile) }
        }
        // An earlier restore may have left saving paused (half done, or done and not yet
        // reopened). A failure here must never resume it: what is in memory then does not
        // match the files on disk.
        let wasSuspended = SafeJSONFile.writesSuspended
        SafeJSONFile.writesSuspended = true
        var wroteJournal = false, extendedJournal = false
        // Nothing was swapped (or all of it was put back): the record goes back to what it was.
        func settleRecordUnchanged() {
            guard let journalPath else { return }
            if wroteJournal { RestoreJournal.clear(journalPath) }
            if extendedJournal, let prior { try? RestoreJournal.write(prior, journalPath) }
        }
        // The record of an earlier restore that stopped half way, if any.
        let prior = journalPath.flatMap { RestoreJournal.read($0) }
        // Files this restore puts where none exists: no copy can hold "no file", so the
        // record names them and undoing the restore removes them.
        let added = set.files.map(\.original).filter { !FileManager.default.fileExists(atPath: $0) }
        do {
            let undo = try create(.beforeRestore, files: set.files.map(\.original), now: now)
            // An earlier half-done restore's record is kept: its set holds the files from
            // before anything went wrong; this call's set would hold the mix.
            if let journalPath {
                if var record = prior {
                    // The set it names stays; the files THIS restore adds are recorded too, so
                    // an undo can remove them and the launch check sees them.
                    let more = added.filter { !record.added.contains($0) }
                    if !more.isEmpty {
                        record.added += more
                        try RestoreJournal.write(record, journalPath)
                        extendedJournal = true
                    }
                } else {
                    try RestoreJournal.write(HalfDoneRestore(setId: undo.id, date: undo.date, added: added,
                                                             ownerPid: getpid()), journalPath)
                    wroteJournal = true
                }
            }
            var swapped: [BackupFile] = []
            do {
                for file in set.files {
                    try place(file.backup, file.original)
                    swapped.append(file)
                }
            } catch {
                // Put back every file already swapped (from the undo set, or remove one that
                // did not exist before). Only a clean rollback lets saving go back to what it
                // was; otherwise writes stay held so the autosave cannot complete a half-restore.
                var rolledBack = true
                for file in swapped {
                    if let saved = undo.files.first(where: { $0.original == file.original }) {
                        do { try place(saved.backup, file.original) } catch { rolledBack = false }
                    } else {
                        do { try remove(file.original) } catch { rolledBack = false }
                    }
                }
                if rolledBack {
                    SafeJSONFile.writesSuspended = wasSuspended
                    settleRecordUnchanged()
                    throw error
                }
                throw RestoreError.halfRestored(undo: undo)
            }
            // Undoing a half-done restore (this is the set its record names): the files that
            // restore added go too (each was copied from the backup set that restore was bringing
            // back, which still holds it). A path the record should not name is skipped; a
            // removal that fails leaves the record.
            if let prior, prior.setId == set.id {
                let restored = Set(set.files.map(\.original))
                let known = set.files.map(\.original) + showFiles
                for path in prior.added where !restored.contains(path) && RestoreJournal.removable(path, among: known)
                    && FileManager.default.fileExists(atPath: path) {
                    do { try remove(path) } catch { throw RestoreError.halfRestored(undo: undo) }
                }
            }
            // Every file is the restored one: whatever an earlier restore left half done is over.
            if let journalPath { RestoreJournal.clear(journalPath) }
            return undo
        } catch let error as RestoreError {
            throw error
        } catch {
            SafeJSONFile.writesSuspended = wasSuspended
            settleRecordUnchanged()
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
