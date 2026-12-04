// The shell launches its media core (and the camera probe runs it) only when the core's code signature is
// valid and from the SAME Team ID as this running shell (review round 7). The team comes from the running
// process's own signature: no hard-coded team. An ad-hoc or unsigned running shell (a developer build), or
// any build without COREVIDEO_RELEASE, skips the check. The core does the same for every helper it starts
// (native/src/modules/HelperSignature.h), so no hop runs code nobody checked.
//
// Verified once per path per process, cached by file identity (device, inode, mtime, size) and verified
// again when that changes. Never on the main thread: the bridge launches on its state queue; the camera
// probe's main-thread quick read uses only a cached verdict and verifies in the background on a miss.
//
// Boundary, honestly: root, or the same user replacing the WHOLE app (this shell included) with a copy
// signed by someone else, is not stopped: the check compares against whoever signed the running shell.

import Foundation
import Security

enum HelperSignature {
    enum Verdict: Equatable { case valid, wrongTeam, unsigned, invalid }

    struct Identity: Equatable {
        var device = 0, inode = 0, mtimeSec = 0, mtimeNsec = 0, ctimeSec = 0, ctimeNsec = 0, size = 0
        init() {}
        init(_ info: stat) {
            device = Int(info.st_dev); inode = Int(info.st_ino); size = Int(info.st_size)
            mtimeSec = Int(info.st_mtimespec.tv_sec); mtimeNsec = Int(info.st_mtimespec.tv_nsec)
            ctimeSec = Int(info.st_ctimespec.tv_sec); ctimeNsec = Int(info.st_ctimespec.tv_nsec)
        }
    }

    /// A verified helper: its resolved path (what to spawn) and the descriptor that holds the verified inode
    /// open until the spawn has happened (the caller closes it). macOS has no fexecve, so the spawn is by
    /// path; the window left is a rename inside the helper's folder between the last stat and the exec,
    /// which only a writer of the app bundle can do (the stated boundary).
    struct Verified {
        let resolvedPath: String
        let descriptor: Int32
        func close() { if descriptor >= 0 { Darwin.close(descriptor) } }
    }

    // Seams (tests); production values below.
    nonisolated(unsafe) static var shippedForTesting: Bool? = nil
    nonisolated(unsafe) static var ownTeam: () -> String? = { runningTeamIdentifier }
    nonisolated(unsafe) static var check: (_ path: String, _ team: String) -> Verdict = realCheck

    private static let lock = NSLock()
    nonisolated(unsafe) private static var cache: [String: (Identity, Verdict)] = [:]

    static var shipped: Bool { shippedForTesting ?? RepositoryHarness.isReleaseBuild }

    static func refusalSentence(_ helperName: String) -> String {
        "CoreVideo Pro will not start \(helperName): its signature does not match this copy of CoreVideo Pro; reinstall CoreVideo Pro."
    }

    static func identity(_ path: String) -> Identity? {
        var info = stat()
        guard stat(path, &info) == 0 else { return nil }
        return Identity(info)
    }

    private static func identity(descriptor: Int32) -> Identity? {
        var info = stat()
        guard fstat(descriptor, &info) == 0 else { return nil }
        return Identity(info)
    }

    private static func resolved(_ path: String) -> String? {
        var buffer = [CChar](repeating: 0, count: Int(PATH_MAX))
        return realpath(path, &buffer) != nil ? String(cString: buffer) : nil
    }

    /// Opens the helper (its resolved path, O_NOFOLLOW on the final component), verifies THAT file, and
    /// accepts it only when the descriptor's identity before and after the check and the path's identity
    /// after it are all the same (device, inode, size, mtime, ctime): a file swapped during the check is
    /// refused and nothing is cached. A cached verdict is reused only while the path still has the cached
    /// identity. Call off the main thread (a cache miss verifies). `.success` with descriptor -1 = the check
    /// does not apply (developer or ad-hoc build).
    static func acquire(path: String, helperName: String) -> Result<Verified, RefusalError> {
        guard shipped, let team = ownTeam(), !team.isEmpty else { return .success(Verified(resolvedPath: path, descriptor: -1)) }
        guard let real = resolved(path) else { return .failure(RefusalError(refusalSentence(helperName))) }
        let fd = open(real, O_RDONLY | O_NOFOLLOW | O_CLOEXEC)
        guard fd >= 0, let before = identity(descriptor: fd) else {
            if fd >= 0 { Darwin.close(fd) }
            return .failure(RefusalError(refusalSentence(helperName)))
        }
        lock.lock()
        let cached = cache[real]
        lock.unlock()
        if let cached, cached.0 == before, identity(real) == before {
            if cached.1 == .valid { return .success(Verified(resolvedPath: real, descriptor: fd)) }
            Darwin.close(fd)
            return .failure(RefusalError(refusalSentence(helperName)))
        }
        let verdict = check(real, team)
        let after = identity(descriptor: fd), pathNow = identity(real)
        guard after == before, pathNow == before else {
            Darwin.close(fd)  // swapped or changed while it was checked: refuse, cache nothing
            return .failure(RefusalError(refusalSentence(helperName)))
        }
        lock.lock(); cache[real] = (before, verdict); lock.unlock()
        guard verdict == .valid else {
            Darwin.close(fd)
            return .failure(RefusalError(refusalSentence(helperName)))
        }
        return .success(Verified(resolvedPath: real, descriptor: fd))
    }

    struct RefusalError: Error, Equatable { let sentence: String; init(_ sentence: String) { self.sentence = sentence } }

    /// nil = may launch (or the check does not apply); else the operator sentence.
    static func refusal(path: String, helperName: String) -> String? {
        switch acquire(path: path, helperName: helperName) {
        case .success(let verified): verified.close(); return nil
        case .failure(let error): return error.sentence
        }
    }

    /// The main-thread form: the cached verdict for the file as it is now, or nil when none (the caller
    /// then verifies in the background). `.some(nil)` = may launch.
    static func cachedVerdictOnly(path: String) -> String?? {
        guard shipped, let team = ownTeam(), !team.isEmpty else { return .some(nil) }
        _ = team
        guard let real = resolved(path), let id = identity(real) else { return nil }
        lock.lock(); defer { lock.unlock() }
        guard let cached = cache[real], cached.0 == id else { return nil }
        return .some(cached.1 == .valid ? nil : refusalSentence("its media core"))
    }

    static func resetForTesting() {
        lock.lock(); cache = [:]; lock.unlock()
        shippedForTesting = nil
        ownTeam = { runningTeamIdentifier }
        check = realCheck
    }

    // ── Security.framework ────────────────────────────────────────────────────

    static let runningTeamIdentifier: String? = {
        var code: SecCode?
        guard SecCodeCopySelf([], &code) == errSecSuccess, let code else { return nil }
        var staticCode: SecStaticCode?
        guard SecCodeCopyStaticCode(code, [], &staticCode) == errSecSuccess, let staticCode else { return nil }
        var info: CFDictionary?
        guard SecCodeCopySigningInformation(staticCode, SecCSFlags(rawValue: kSecCSSigningInformation), &info) == errSecSuccess,
              let dict = info as? [String: Any] else { return nil }
        let team = dict[kSecCodeInfoTeamIdentifier as String] as? String
        return (team?.isEmpty ?? true) ? nil : team
    }()

    static func realCheck(_ path: String, _ team: String) -> Verdict {
        var code: SecStaticCode?
        guard SecStaticCodeCreateWithPath(URL(fileURLWithPath: path) as CFURL, [], &code) == errSecSuccess, let code else { return .invalid }
        var requirement: SecRequirement?
        let text = "anchor apple generic and certificate leaf[subject.OU] = \"\(team)\""
        guard SecRequirementCreateWithString(text as CFString, [], &requirement) == errSecSuccess, let requirement else { return .invalid }
        let flags = SecCSFlags(rawValue: kSecCSCheckAllArchitectures | kSecCSStrictValidate)
        switch SecStaticCodeCheckValidity(code, flags, requirement) {
        case errSecSuccess: return .valid
        case errSecCSUnsigned: return .unsigned
        case errSecCSReqFailed: return .wrongTeam
        default: return .invalid
        }
    }
}
