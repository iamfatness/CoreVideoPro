// SafeJSONFile — last-good backup and damaged-file retention for the JSON
// stores (shell-preferences.json, source-grades.json). One small routine:
//   load: primary, else `<path>.bak`, with a status the shell can tell the operator.
//   save: the primary is rotated into `.bak` only while it is still usable; a
//         damaged primary is moved aside (never overwritten, never deleted).
// Under the harness callers pass temp paths; this type never chooses a path.

import Foundation

enum SafeFileLoadStatus: String { case loaded, missing, recovered, damaged, unreadable }

struct SafeFileLoad {
    var status: SafeFileLoadStatus
    var data: Data?
    var primaryFailure: SafeFileLoadStatus?
}

enum SafeJSONFile {
    /// Set while a restore swaps files: every save is refused until relaunch.
    static var writesSuspended = false

    static func load(path: String, isUsable: (Data) -> Bool) -> SafeFileLoad {
        let fm = FileManager.default
        let primaryExists = fm.fileExists(atPath: path)
        var primaryFailure: SafeFileLoadStatus?
        if primaryExists {
            if let data = fm.contents(atPath: path) {
                if isUsable(data) { return SafeFileLoad(status: .loaded, data: data, primaryFailure: nil) }
                primaryFailure = .damaged
            } else {
                primaryFailure = .unreadable
            }
        } else {
            primaryFailure = .missing
        }
        let backupPath = path + ".bak"
        let backupExists = fm.fileExists(atPath: backupPath) || isSymlink(backupPath)
        if BackupSets.isRegularFile(backupPath), let backup = fm.contents(atPath: backupPath), isUsable(backup) {
            return SafeFileLoad(status: .recovered, data: backup, primaryFailure: primaryFailure)
        }
        if !primaryExists && !backupExists {
            return SafeFileLoad(status: .missing, data: nil, primaryFailure: nil)
        }
        if primaryFailure == .unreadable {
            return SafeFileLoad(status: .unreadable, data: nil, primaryFailure: .unreadable)
        }
        // A missing primary with a damaged backup is damage too.
        return SafeFileLoad(status: .damaged, data: nil, primaryFailure: primaryFailure)
    }

    @discardableResult
    static func save(_ data: Data, path: String, isUsable: (Data) -> Bool, now: Date = Date()) -> Bool {
        if writesSuspended { return false }
        let fm = FileManager.default
        do {
            try fm.createDirectory(atPath: (path as NSString).deletingLastPathComponent,
                                   withIntermediateDirectories: true)
            let backup = path + ".bak"
            // A .bak that is not a usable plain file (damaged, or a symlink that must never
            // be followed) is evidence: move it aside before anything would replace it.
            if fm.fileExists(atPath: backup) || isSymlink(backup) {
                let usable = BackupSets.isRegularFile(backup) && (fm.contents(atPath: backup).map(isUsable) ?? false)
                if !usable { try moveAside(backup, besides: path, now: now) }
            }
            if fm.fileExists(atPath: path) {
                if BackupSets.isRegularFile(path), let current = fm.contents(atPath: path), isUsable(current) {
                    let tmp = path + ".bak.tmp"
                    try? fm.removeItem(atPath: tmp)
                    try writeSynced(current, to: tmp)
                    try rename(tmp, backup)
                } else {
                    // Damaged or unreadable: keep it aside, leave the good .bak alone.
                    try moveAside(path, besides: path, now: now)
                }
            }
            let tmp = path + ".save.tmp"
            try? fm.removeItem(atPath: tmp)
            try writeSynced(data, to: tmp)
            try rename(tmp, path)
            return true
        } catch {
            return false
        }
    }

    /// Write + fsync (F_FULLFSYNC via FileHandle.synchronize), like GraphicsDocumentStore.
    static func writeSynced(_ data: Data, to path: String) throws {
        guard FileManager.default.createFile(atPath: path, contents: nil) else { throw CocoaError(.fileWriteUnknown) }
        let handle = try FileHandle(forWritingTo: URL(fileURLWithPath: path))
        do {
            try handle.write(contentsOf: data)
            try handle.synchronize()
            try handle.close()
        } catch {
            try? handle.close()
            try? FileManager.default.removeItem(atPath: path)
            throw error
        }
    }

    static func rename(_ from: String, _ to: String) throws {
        guard Darwin.rename(from, to) == 0 else { throw CocoaError(.fileWriteUnknown) }
    }

    static func isSymlink(_ path: String) -> Bool {
        ((try? FileManager.default.attributesOfItem(atPath: path))?[.type] as? FileAttributeType) == .typeSymbolicLink
    }

    /// Moves `file` to a free `<stem>.damaged-<stamp>[-n].<ext>` name derived from `path`.
    /// Never replaces an earlier kept-aside file; the app never deletes one.
    @discardableResult
    static func moveAside(_ file: String, besides path: String, now: Date) throws -> String {
        let fm = FileManager.default
        let base = damagedPath(for: path, at: now)
        let ext = (path as NSString).pathExtension
        let stem = ext.isEmpty ? base : String(base.dropLast(ext.count + 1))
        var target = base
        var n = 2
        while fm.fileExists(atPath: target) || isSymlink(target) {
            target = stem + "-\(n)" + (ext.isEmpty ? "" : "." + ext)
            n += 1
        }
        try fm.moveItem(atPath: file, toPath: target)
        return target
    }

    static func stamp(_ date: Date) -> String {
        let f = DateFormatter()
        f.locale = Locale(identifier: "en_US_POSIX")
        f.timeZone = TimeZone(identifier: "UTC")
        f.dateFormat = "yyyyMMddHHmmss"
        return f.string(from: date)
    }

    static func damagedPath(for path: String, at date: Date) -> String {
        let dir = (path as NSString).deletingLastPathComponent
        let name = (path as NSString).lastPathComponent as NSString
        let ext = name.pathExtension
        let stem = name.deletingPathExtension
        let file = "\(stem).damaged-\(stamp(date))" + (ext.isEmpty ? "" : "." + ext)
        return dir.isEmpty ? file : dir + "/" + file
    }
}
