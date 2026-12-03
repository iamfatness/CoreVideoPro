// C19 Lane A: the one registry of log files, and the bounded writer behind them.
//
// Every log path in the shell is spelled here and nowhere else (the test
// `c19-logs/log-paths-only-in-registry` fails if another source file opens one).
// A new log is added by adding a LogSource; exporters read through LogExport.
//
// Writes never run on the caller: CoreLog and ShellLog queue each line to one serial
// utility queue, so the main thread and the on-air path never wait on the disk.

import Foundation

/// A port of native-shell/CoreVideoPro.MediaCore/Services/BoundedLogFile.cs.
enum BoundedLog {
    static let defaultMaxBytes = 8 * 1024 * 1024
    static let maxEntryBytes = 1024 * 1024

    /// Appends `text` as-is (callers include their own newline). Creates the file if
    /// missing. An entry over `maxEntryBytes` keeps its last `maxEntryBytes`. When the
    /// file would pass `maxBytes`, the newest `maxBytes / 2` bytes are kept from the
    /// first line boundary, behind a marker line. Never throws.
    static func append(path: String, text: String, maxBytes: Int = defaultMaxBytes) {
        var entry = Data(text.utf8)
        if entry.isEmpty { return }
        // Never write a byte-truncated fragment of a record: an oversized entry is
        // dropped whole and a marker says so (no content, so no secret fragment).
        if entry.count > maxEntryBytes {
            entry = Data("[log-oversized] entry of \(entry.count) bytes dropped at \(stamp())\n".utf8)
        }
        let fm = FileManager.default
        if !fm.fileExists(atPath: path) { fm.createFile(atPath: path, contents: nil) }
        guard let handle = FileHandle(forUpdatingAtPath: path) else { return }
        defer { try? handle.close() }
        guard let end = try? handle.seekToEnd() else { return }
        let size = Int(end)
        if size + entry.count <= maxBytes {
            try? handle.write(contentsOf: entry)
            return
        }
        // Roll over: keep the newest half, from a whole line.
        let keep = min(size, maxBytes / 2)
        try? handle.seek(toOffset: UInt64(size - keep))
        var kept = (try? handle.readToEnd()) ?? Data()
        if keep < size {
            // Was the byte before the slice a newline? Then the slice already starts a line.
            var startsLine = false
            if size - keep > 0, (try? handle.seek(toOffset: UInt64(size - keep - 1))) != nil,
               let prev = try? handle.read(upToCount: 1), prev.first == 0x0A { startsLine = true }
            if !startsLine {
                if let nl = kept.firstIndex(of: 0x0A) { kept = kept.suffix(from: kept.index(after: nl)) } else { kept = Data() }
            }
        }
        // Counts and a time only: no log content in the marker.
        let marker = "[log-rollover] older entries removed; retained newest \(kept.count) bytes at \(stamp())\n"
        var out = Data(marker.utf8)
        out.append(kept)
        out.append(entry)
        try? handle.truncate(atOffset: 0)
        try? handle.seek(toOffset: 0)
        try? handle.write(contentsOf: out)
    }

    private static func stamp() -> String {
        ISO8601DateFormatter().string(from: Date())
    }

    /// Replaces `previousPath` with the file at `path` when it exists and is non-empty.
    /// An empty or missing current file leaves the previous one alone.
    static func rotate(path: String, previousPath: String) -> Bool {
        let fm = FileManager.default
        guard let size = (try? fm.attributesOfItem(atPath: path))?[.size] as? NSNumber, size.intValue > 0 else { return false }
        try? fm.removeItem(atPath: previousPath)
        do { try fm.moveItem(atPath: path, toPath: previousPath); return true } catch { return false }
    }
}

/// What a redactor can know about a log. The current session's held secrets are in the
/// literal list; a previous session's are not, so its log can only be pattern-redacted.
enum LogRedactionScope: Equatable {
    case currentSessionLiterals
    case patternsOnly
}

struct LogSource: Equatable {
    let id: String
    let path: String
    let bundleEntry: String
    let previousSession: Bool
    let redactionScope: LogRedactionScope

    /// The default for a new source is the conservative scope, and a previous-session
    /// source can never be registered as covered by current-session literals.
    init(id: String, path: String, bundleEntry: String, previousSession: Bool = false,
         redactionScope: LogRedactionScope = .patternsOnly) {
        self.id = id
        self.path = path
        self.bundleEntry = bundleEntry
        self.previousSession = previousSession
        self.redactionScope = previousSession ? .patternsOnly : redactionScope
    }
}

enum LogSources {
    static let defaultDirectory: String = NSHomeDirectory() + "/Library/Logs"

    static func all(directory: String = defaultDirectory) -> [LogSource] {
        [
            LogSource(id: "shell", path: directory + "/CoreVideoPro-shell.log", bundleEntry: "shell-log-tail.txt",
                      redactionScope: .currentSessionLiterals),
            LogSource(id: "core", path: directory + "/CoreVideoPro-core.log", bundleEntry: "core-log-tail.txt",
                      redactionScope: .currentSessionLiterals),
            LogSource(id: "core-previous", path: directory + "/CoreVideoPro-core.previous.log",
                      bundleEntry: "core-previous-log-tail.txt", previousSession: true),
        ]
    }

    static func source(_ id: String, directory: String = defaultDirectory) -> LogSource {
        all(directory: directory).first { $0.id == id }!
    }
}

enum LogExport {
    /// The only function in the shell that opens a log for export.
    static func tail(_ source: LogSource, maxBytes: Int) -> LogTail.Tail? {
        LogTail.read(path: source.path, maxBytes: maxBytes)
    }
}

/// Core stderr mirror. One serial queue keeps lines ordered and off the caller.
enum CoreLog {
    private static let queue = DispatchQueue(label: "us.iamfatness.corevideopro.corelog", qos: .utility)
    private static let lock = NSLock()
    private static var directory: String?   // nil until startSession; the harness never sets the default
    private static var started = false

    static var path: String { LogSources.source("core").path }

    /// Rotates the current core log to `core-previous` once per process, when it is
    /// non-empty. Under the harness the default directory is refused (false, no file access).
    @discardableResult
    static func startSession(directory dir: String = LogSources.defaultDirectory) -> Bool {
        if ShellHarness.isActive && dir == LogSources.defaultDirectory { return false }
        lock.lock()
        if started && directory == dir { lock.unlock(); return false }
        started = true
        directory = dir
        lock.unlock()
        let core = LogSources.source("core", directory: dir), previous = LogSources.source("core-previous", directory: dir)
        queue.async { _ = BoundedLog.rotate(path: core.path, previousPath: previous.path) }
        return true
    }

    static func write(_ line: String) {
        lock.lock()
        let dir = directory ?? (ShellHarness.isActive ? nil : LogSources.defaultDirectory)
        lock.unlock()
        guard let dir else { return }
        let target = LogSources.source("core", directory: dir).path
        queue.async { BoundedLog.append(path: target, text: line + "\n") }
    }

    /// Waits for queued writes (tests).
    static func flush() { queue.sync {} }

    static func endSessionForTests() {
        flush()
        lock.lock(); directory = nil; started = false; lock.unlock()
    }
}

// Always-on file log: LaunchServices launches have no attached stdout, which made
// GUI sessions undiagnosable. Continuous (not rotated) and capped.
enum ShellLog {
    private static let queue = DispatchQueue(label: "us.iamfatness.corevideopro.shelllog", qos: .utility)
    /// Harness runs only: the lines written this process (bounded), so tests can assert them.
    nonisolated(unsafe) static var harnessLines: [String] = []

    static var path: String { LogSources.source("shell").path }

    static func write(_ message: String) {
        let line = "\(Date()) \(message)\n"
        print("shell: \(message)")
        // The in-binary harness must never touch the operator's real log.
        // Cached harness predicate (tests AND selfcheck), not an env read per line.
        if ShellHarness.isActive {
            harnessLines.append(message)
            if harnessLines.count > 2000 { harnessLines.removeFirst(harnessLines.count - 2000) }
            return
        }
        let target = path
        queue.async { BoundedLog.append(path: target, text: line) }
    }
}
