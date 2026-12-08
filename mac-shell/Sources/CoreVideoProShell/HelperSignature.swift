// The shell launches its media core (and the camera probe runs it) only when the core's code signature is
// valid, from the SAME Team ID as this running shell, under a Developer ID requirement. The team comes from
// this process's own signature after a DYNAMIC validity check of itself; a shipped shell that is not validly
// signed, has no team, or hits any Security.framework error refuses (fail closed). Only a developer build
// (no COREVIDEO_RELEASE) skips the check. The core checks every helper it starts the same way
// (native/src/modules/HelperSignature.h).
//
// Every check passes kSecCSNoNetworkAccess (an offline show Mac or a stalled OCSP host never blocks a
// launch) and runs under a 5 s deadline on a worker (a timeout refuses with code H-timeout-5000; the self check
// too, and only a COMPLETED self check is cached). At most 4 workers may be live, including those abandoned
// at a deadline. A check that cannot reserve a slot refuses at once (code H-busy-4). Verdicts are cached by
// file identity (device, inode, size, mtime, ctime), with one verification per path at a time. A caller waiting behind
// another's check keeps its own single deadline. Never on the main thread: the bridge launches on its state
// queue; the camera probe's main-thread quick read uses only a cached verdict and an already-completed team.
//
// What this check gives, exactly: it defeats a core replaced ON DISK by something not signed by this app's
// team. It does NOT defeat a same-user process racing the launch: the shell's launch of the core and the
// camera probe are FILE checks only (no pid check), so a writer of the core's folder can swap the file
// between the check and the exec; nor root, nor the same user replacing the whole app with a copy signed by
// someone else. Every refusal writes ONE log line (stage, OSStatus number and text, bundle-relative name)
// and the operator sentence ends with "(code H-<stage>-<status>)".

import Foundation
import Security

enum HelperSignature {
    enum Verdict: Equatable { case valid, wrongTeam, unsigned, invalid }

    /// A verdict with the OSStatus that produced it (0 when not from Security.framework).
    struct Outcome: Equatable {
        var verdict: Verdict
        var status: Int32 = 0
        static let valid = Outcome(verdict: .valid)
        static let wrongTeam = Outcome(verdict: .wrongTeam, status: Int32(errSecCSReqFailed))
        static let unsigned = Outcome(verdict: .unsigned, status: Int32(errSecCSUnsigned))
        static let invalid = Outcome(verdict: .invalid)
    }

    struct Identity: Equatable {
        var device = 0, inode = 0, mtimeSec = 0, mtimeNsec = 0, ctimeSec = 0, ctimeNsec = 0, size = 0
        init() {}
        init(_ info: stat) {
            device = Int(info.st_dev); inode = Int(info.st_ino); size = Int(info.st_size)
            mtimeSec = Int(info.st_mtimespec.tv_sec); mtimeNsec = Int(info.st_mtimespec.tv_nsec)
            ctimeSec = Int(info.st_ctimespec.tv_sec); ctimeNsec = Int(info.st_ctimespec.tv_nsec)
        }
    }

    /// A verified helper: its resolved path (what to spawn) and the descriptor holding the verified inode
    /// open until the spawn has happened (the caller closes it). macOS has no fexecve: the spawn is by path.
    struct Verified {
        let resolvedPath: String
        let descriptor: Int32
        func close() { if descriptor >= 0 { Darwin.close(descriptor) } }
    }

    struct RefusalError: Error, Equatable { let sentence: String; init(_ sentence: String) { self.sentence = sentence } }

    // Seams (tests); production values below. The seam can only make a developer build stricter: a shipped
    // build is always shipped.
    nonisolated(unsafe) static var shippedForTesting: Bool? = nil
    nonisolated(unsafe) static var selfCheck: () -> (team: String?, status: Int32) = computeRunningTeam
    nonisolated(unsafe) static var check: (_ path: String, _ team: String) -> Outcome = realCheck
    nonisolated(unsafe) static var deadline: TimeInterval = 5

    /// The self check's result: `stage` is "self", or "timeout"/"busy" when it did not complete.
    struct TeamResult: Equatable { var team: String?; var status: Int32; var stage = "self" }

    static let maxVerificationWorkers = 4

    private static let lock = NSLock()
    nonisolated(unsafe) private static var pathLocks: [String: NSLock] = [:]
    nonisolated(unsafe) private static var cache: [String: (Identity, Outcome)] = [:]
    nonisolated(unsafe) private static var completedTeam: TeamResult?
    nonisolated(unsafe) private static var activeWorkers = 0
    nonisolated(unsafe) private static var abandoned = 0

    static var shipped: Bool { RepositoryHarness.isReleaseBuild || (shippedForTesting ?? false) }

    // ── sentences and codes ───────────────────────────────────────────────────

    static func code(_ stage: String, _ status: Int64) -> String { " (code H-\(stage)-\(status))" }

    static let selfRefusalBase =
        "This copy of CoreVideo Pro is not signed by its developer and will not start its helpers; reinstall CoreVideo Pro."

    static func selfRefusalSentence(status: Int32, stage: String = "self") -> String {
        if stage == "timeout" || stage == "busy" {
            return "CoreVideo Pro could not finish checking its own signature in time and will not start its helpers yet; "
                + "try again in a moment." + code(stage, Int64(status))
        }
        return selfRefusalBase + code("self", Int64(status))
    }

    static func refusalSentence(_ helperName: String, stage: String = "file", status: Int64 = 0) -> String {
        if stage == "timeout" || stage == "busy" {  // no verdict was reached: never "does not match"
            return "CoreVideo Pro could not finish checking \(helperName) in time and has not started it; try again in a moment."
                + code(stage, status)
        }
        return "CoreVideo Pro will not start \(helperName): its signature does not match this copy of CoreVideo Pro; reinstall CoreVideo Pro."
            + code(stage, status)
    }

    /// The bundle-relative name a log line uses (never an absolute path with a home folder).
    static func displayName(_ path: String) -> String {
        if let app = path.range(of: ".app/") {
            let prefix = path[..<app.lowerBound]
            let start = prefix.lastIndex(of: "/").map { path.index(after: $0) } ?? path.startIndex
            return String(path[start...])
        }
        return (path as NSString).lastPathComponent
    }

    static func securityMessage(_ status: Int32) -> String {
        guard status != 0, let text = SecCopyErrorMessageString(OSStatus(status), nil) else { return "-" }
        return text as String
    }

    static func logLine(stage: String, status: Int64, path: String) -> String {
        let text = stage == "timeout" || stage == "busy" ? "-" : securityMessage(Int32(truncatingIfNeeded: status))
        return "helper-signature: refused stage=\(stage) status=\(status) (\(text)) helper=\(displayName(path))"
    }

    private static func refuse(_ helperName: String, stage: String, status: Int64, path: String) -> RefusalError {
        ShellLog.write(logLine(stage: stage, status: status, path: path))
        return RefusalError(refusalSentence(helperName, stage: stage, status: status))
    }

    // ── team ──────────────────────────────────────────────────────────────────

    /// A Team ID is exactly ten upper-case letters or digits; nothing else reaches a requirement string.
    static func plausibleTeam(_ team: String) -> Bool {
        team.count == 10 && team.unicodeScalars.allSatisfy { ("A"..."Z").contains($0) || ("0"..."9").contains($0) }
    }

    static func requirement(for team: String) -> String? {
        guard plausibleTeam(team) else { return nil }
        return "anchor apple generic and certificate 1[field.1.2.840.113635.100.6.2.6] exists and "
            + "certificate leaf[field.1.2.840.113635.100.6.1.13] exists and certificate leaf[subject.OU] = \"\(team)\""
    }

    /// The self check under the deadline. ONLY a completed result is cached: a timed-out or busy attempt is
    /// tried again at the next helper start (bounded by the worker cap).
    static func ownTeamResult() -> TeamResult {
        lock.lock()
        if let done = completedTeam { lock.unlock(); return done }
        lock.unlock()
        let body = selfCheck
        switch runWithDeadline(deadline, { body() }) {
        case .busy(let count): return TeamResult(team: nil, status: Int32(count), stage: "busy")
        case .timedOut: return TeamResult(team: nil, status: Int32(deadline * 1000), stage: "timeout")
        case .done(let result):
            let team = TeamResult(team: result.team, status: result.status)
            lock.lock(); completedTeam = team; lock.unlock()
            return team
        }
    }

    /// nil when the team is plausible; else the refusal (stage, status) for it.
    private static func teamRefusal(_ team: TeamResult) -> (stage: String, status: Int32)? {
        if let value = team.team, plausibleTeam(value) { return nil }
        return (team.stage, team.status)
    }

    /// The print mode's line: nil when this shell may start helpers (or is a developer build).
    static var selfRefusal: String? {
        guard shipped, let failed = teamRefusal(ownTeamResult()) else { return nil }
        return selfRefusalSentence(status: failed.status, stage: failed.stage)
    }

    /// Runs the self check off the main thread at launch, so the main-thread quick read can use its result.
    static func warmTeamInBackground() {
        DispatchQueue.global(qos: .utility).async { _ = ownTeamResult() }
    }

    // ── files ─────────────────────────────────────────────────────────────────

    static func identity(_ path: String) -> Identity? {
        var info = stat()
        guard stat(path, &info) == 0, (info.st_mode & S_IFMT) == S_IFREG else { return nil }
        return Identity(info)
    }

    private static func identity(descriptor: Int32) -> Identity? {
        var info = stat()
        guard fstat(descriptor, &info) == 0 else { return nil }
        guard (info.st_mode & S_IFMT) == S_IFREG else {
            errno = EINVAL
            return nil
        }
        return Identity(info)
    }

    private static func resolved(_ path: String) -> String? {
        var buffer = [CChar](repeating: 0, count: Int(PATH_MAX))
        return realpath(path, &buffer) != nil ? String(cString: buffer) : nil
    }

    enum DeadlineResult<T> { case done(T), timedOut, busy(Int) }

    /// Reserves a slot before dispatch. A worker that outlives its caller keeps that slot until it finishes.
    static func runWithDeadline<T>(_ seconds: TimeInterval, _ body: @escaping () -> T) -> DeadlineResult<T> {
        lock.lock()
        guard activeWorkers < maxVerificationWorkers else {
            let count = activeWorkers
            lock.unlock()
            return .busy(count)
        }
        activeWorkers += 1
        lock.unlock()

        let done = DispatchSemaphore(value: 0)
        let box = Box<T>()
        let end = DispatchTime.now() + max(0.001, seconds)
        DispatchQueue.global(qos: .userInitiated).async {
            let value = body()
            lock.lock()
            box.value = value
            if box.abandoned { abandoned -= 1 }
            activeWorkers -= 1
            lock.unlock()
            done.signal()
        }
        _ = done.wait(timeout: end)

        lock.lock()
        defer { lock.unlock() }
        if let value = box.value { return .done(value) }
        box.abandoned = true
        abandoned += 1
        return .timedOut
    }

    static var abandonedWorkerCount: Int { lock.lock(); defer { lock.unlock() }; return abandoned }

    /// Waits (bounded) until no abandoned worker is left; true when none is (tests).
    static func waitForAbandonedWorkers(_ seconds: TimeInterval) -> Bool {
        let end = Date().addingTimeInterval(seconds)
        while abandonedWorkerCount > 0 { if Date() >= end { return false }; usleep(20_000) }
        return true
    }

    // Both fields are accessed under HelperSignature.lock.
    private final class Box<T>: @unchecked Sendable {
        var value: T?
        var abandoned = false
    }

    private static func selfRefusalError(_ failed: (stage: String, status: Int32), path: String) -> RefusalError {
        ShellLog.write(logLine(stage: failed.stage, status: Int64(failed.status), path: path))
        return RefusalError(selfRefusalSentence(status: failed.status, stage: failed.stage))
    }

    private static func openHelper(path: String, helperName: String) -> Result<(Verified, Identity), RefusalError> {
        guard let real = resolved(path) else {
            return .failure(refuse(helperName, stage: "file", status: Int64(errno), path: path))
        }
        let fd = open(real, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK)
        guard fd >= 0, let before = identity(descriptor: fd) else {
            let error = errno
            if fd >= 0 { Darwin.close(fd) }
            return .failure(refuse(helperName, stage: "file", status: Int64(error), path: path))
        }
        return .success((Verified(resolvedPath: real, descriptor: fd), before))
    }

    private static func cachedOutcome(for file: Verified, matching before: Identity) -> Outcome? {
        lock.lock()
        let cached = cache[file.resolvedPath]
        lock.unlock()
        guard let cached, cached.0 == before,
              identity(descriptor: file.descriptor) == before, identity(file.resolvedPath) == before else { return nil }
        return cached.1
    }

    private static func acquisitionResult(_ file: Verified, _ outcome: Outcome,
                                          path: String, helperName: String) -> Result<Verified, RefusalError> {
        guard outcome.verdict == .valid else {
            file.close()
            return .failure(refuse(helperName, stage: "file", status: Int64(outcome.status), path: path))
        }
        return .success(file)
    }

    /// Opens the helper (resolved path, O_NOFOLLOW), verifies that file and accepts it only when the
    /// descriptor's identity before and after the check and the path's identity after it are all equal.
    /// Call off the main thread. A success with descriptor -1 means verification is disabled for developer builds.
    static func acquire(path: String, helperName: String) -> Result<Verified, RefusalError> {
        guard shipped else { return .success(Verified(resolvedPath: path, descriptor: -1)) }
        let teamResult = ownTeamResult()
        if let failed = teamRefusal(teamResult) { return .failure(selfRefusalError(failed, path: path)) }
        let team = teamResult.team ?? ""
        let file: Verified
        let before: Identity
        switch openHelper(path: path, helperName: helperName) {
        case .success(let opened): (file, before) = opened
        case .failure(let refusal): return .failure(refusal)
        }
        let real = file.resolvedPath
        // One verification per path at a time; the wait behind another caller and our own check share ONE
        // deadline (a waiter behind a stalled check is refused at its own deadline, not after the stall).
        let end = Date().addingTimeInterval(deadline)
        lock.lock()
        let pathLock = pathLocks[real] ?? NSLock()
        pathLocks[real] = pathLock
        lock.unlock()
        guard pathLock.lock(before: end) else {
            file.close()
            return .failure(refuse(helperName, stage: "timeout", status: Int64(deadline * 1000), path: path))
        }
        defer { pathLock.unlock() }
        if let outcome = cachedOutcome(for: file, matching: before) {
            return acquisitionResult(file, outcome, path: path, helperName: helperName)
        }
        let checker = check
        let outcome: Outcome
        switch runWithDeadline(end.timeIntervalSinceNow, { checker(real, team) }) {
        case .done(let value): outcome = value
        case .busy(let count):
            file.close()
            return .failure(refuse(helperName, stage: "busy", status: Int64(count), path: path))
        case .timedOut:
            file.close()
            return .failure(refuse(helperName, stage: "timeout", status: Int64(deadline * 1000), path: path))
        }
        let after = identity(descriptor: file.descriptor), pathNow = identity(real)
        guard after == before, pathNow == before else {
            file.close()  // swapped or changed while it was checked: refuse, cache nothing
            return .failure(refuse(helperName, stage: "file", status: Int64(errSecCSStaticCodeChanged), path: path))
        }
        lock.lock(); cache[real] = (before, outcome); lock.unlock()
        return acquisitionResult(file, outcome, path: path, helperName: helperName)
    }

    /// nil = may launch (or the check does not apply); else the operator sentence.
    static func refusal(path: String, helperName: String) -> String? {
        switch acquire(path: path, helperName: helperName) {
        case .success(let verified): verified.close(); return nil
        case .failure(let error): return error.sentence
        }
    }

    /// The main-thread form uses only a cached team and verdict. A miss returns nil for the caller
    /// to verify in the background. A hit returns the same open file checked against the cached identity.
    static func acquireCached(path: String, helperName: String) -> Result<Verified, RefusalError>? {
        guard shipped else { return .success(Verified(resolvedPath: path, descriptor: -1)) }
        lock.lock()
        let team = completedTeam
        lock.unlock()
        guard let team else { return nil }
        if let failed = teamRefusal(team) { return .failure(selfRefusalError(failed, path: path)) }
        switch openHelper(path: path, helperName: helperName) {
        case .failure(let refusal): return .failure(refusal)
        case .success(let (file, before)):
            guard let outcome = cachedOutcome(for: file, matching: before) else {
                file.close()
                return nil
            }
            return acquisitionResult(file, outcome, path: path, helperName: helperName)
        }
    }

    static func resetForTesting() {
        lock.lock(); cache = [:]; completedTeam = nil; pathLocks = [:]; lock.unlock()
        shippedForTesting = nil
        selfCheck = computeRunningTeam
        check = realCheck
        deadline = 5
    }

    // ── Security.framework ────────────────────────────────────────────────────

    /// kSecCSNoNetworkAccess (CSCommon.h: 1 << 29), which the Swift overlay does not export by name.
    static let noNetworkAccess: UInt32 = 1 << 29
    private static let noNetwork = SecCSFlags(rawValue: noNetworkAccess)

    /// This shell's team after a DYNAMIC validity check of itself (no network), with the OSStatus.
    static func computeRunningTeam() -> (team: String?, status: Int32) {
        var code: SecCode?
        let copied = SecCodeCopySelf([], &code)
        guard copied == errSecSuccess, let code else { return (nil, copied) }
        let valid = SecCodeCheckValidity(code, noNetwork, nil)
        guard valid == errSecSuccess else { return (nil, valid) }
        var info: CFDictionary?
        let got = SecCodeCopySigningInformation(unsafeBitCast(code, to: SecStaticCode.self),
                                                SecCSFlags(rawValue: kSecCSSigningInformation), &info)
        guard got == errSecSuccess, let dict = info as? [String: Any] else { return (nil, got) }
        guard let team = dict[kSecCodeInfoTeamIdentifier as String] as? String, plausibleTeam(team) else {
            return (nil, errSecCSReqFailed)
        }
        return (team, 0)
    }

    static func realCheck(_ path: String, _ team: String) -> Outcome {
        var code: SecStaticCode?
        let created = SecStaticCodeCreateWithPath(URL(fileURLWithPath: path) as CFURL, [], &code)
        guard created == errSecSuccess, let code else { return Outcome(verdict: .invalid, status: created) }
        var requirement: SecRequirement?
        guard let text = Self.requirement(for: team),
              SecRequirementCreateWithString(text as CFString, [], &requirement) == errSecSuccess, let requirement else {
            return Outcome(verdict: .invalid, status: errSecCSReqInvalid)
        }
        let flags = SecCSFlags(rawValue: kSecCSCheckAllArchitectures | kSecCSStrictValidate | noNetworkAccess)
        let status = SecStaticCodeCheckValidity(code, flags, requirement)
        switch status {
        case errSecSuccess: return .valid
        case errSecCSUnsigned: return Outcome(verdict: .unsigned, status: status)
        case errSecCSReqFailed: return Outcome(verdict: .wrongTeam, status: status)
        default: return Outcome(verdict: .invalid, status: status)
        }
    }
}
