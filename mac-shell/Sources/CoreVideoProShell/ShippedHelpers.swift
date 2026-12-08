// A shipped build runs only its own helpers.
//
// The shell launches the media core, which launches the Zoom engine, ffmpeg, the VST3 plug-in host and
// the child guard. None of them disclaims responsibility, so macOS charges their camera, microphone and
// screen-recording use to this app. Any local process can set an environment variable for the next launch
// (`launchctl setenv`, `open --env`), so in a shipped build (-DCOREVIDEO_RELEASE,
// scripts/build-macos-shell-release-config.sh):
//
//   1. every helper is resolved ONLY inside this app's Contents/Resources (helperLocations): no
//      environment variable, no ~/Developer or COREVIDEO_REPO_ROOT checkout. A missing helper is not
//      launched and is named in one plain sentence (missingSentence); nothing searches elsewhere.
//   2. the core's environment is an ALLOW-LIST (CoreLaunchEnvironment.coreEnvironment), never the shell's
//      inherited environment: a fixed system PATH, HOME and TMPDIR from the system (not the inherited
//      values: HOME decides the per-user VST3 folder), USER/LOGNAME/LANG/LC_*/__CF_USER_TEXT_ENCODING,
//      the documented operator switches in `forwardedSwitches`, and the helper variables the native code
//      reads, set by the shell to the bundle paths (pinned even when the helper is missing, so the core
//      fails to start it rather than looking elsewhere). Everything else is dropped: a fake engine, QA and
//      test seams, trace files at a given path, credentials, DYLD_*, other plug-in and library paths.
//   3. COREVIDEO_VST3_SCAN_PATH is ignored: the scan root is /Library/Audio/Plug-Ins/VST3, or the user's
//      own ~/Library/Audio/Plug-Ins/VST3 (home from the user database) when only that one exists.
//
// Developer and CI builds are unchanged: helpers fall back to the checkout and the core inherits the
// shell's environment plus the shell's variables, exactly as before. scripts/build-macos-shell-release-config.sh
// --verify runs the release binary's print mode (COREVIDEO_SHELL_PRINT_HELPERS) with every redirect variable
// pointed at a planted helper and requires that it ran nothing and printed only bundle paths.

import Foundation

extension ShellPaths {
    /// The helper executables the app carries in Contents/Resources (the camera extension is separate).
    enum Helper: String, CaseIterable {
        case core, zoomEngine = "zoom-engine", pluginHost = "plugin-host", childGuard = "child-guard", ffmpeg

        var relativePath: String {
            switch self {
            case .core: return "corevideo-native"
            case .zoomEngine: return "corevideo-zoom-engine.app/Contents/MacOS/corevideo-zoom-engine"
            case .pluginHost: return "corevideo-plugin-host"
            case .childGuard: return "corevideo-child-guard"
            case .ffmpeg: return "ffmpeg"
            }
        }
        var fileName: String { (relativePath as NSString).lastPathComponent }
        func path(in resources: String) -> String { resources + "/" + relativePath }
    }

    /// The one plain sentence for a helper missing from a shipped app.
    static func missingSentence(_ helper: Helper) -> String {
        switch helper {
        case .core:
            return "CoreVideo Pro cannot start because its media core (corevideo-native) is missing from the app; reinstall CoreVideo Pro."
        case .zoomEngine:
            return "CoreVideo Pro will not run the Zoom engine because corevideo-zoom-engine is missing from the app; reinstall CoreVideo Pro."
        case .pluginHost:
            return "CoreVideo Pro will not load VST3 plug-ins because corevideo-plugin-host is missing from the app; reinstall CoreVideo Pro."
        case .childGuard:
            return "CoreVideo Pro runs its streaming helpers unguarded because corevideo-child-guard is missing from the app; reinstall CoreVideo Pro."
        case .ffmpeg:
            return "CoreVideo Pro cannot stream with its own encoder because ffmpeg is missing from the app; reinstall CoreVideo Pro."
        }
    }

    /// The status shown when there is no core to launch.
    static func coreMissingStatus(isRelease: Bool = RepositoryHarness.isReleaseBuild) -> String {
        isRelease ? missingSentence(.core) : "corevideo-native not found — run scripts/run-mac-shell.sh"
    }

    /// The helpers a resolution did not find.
    static func missingHelpers(_ paths: Paths) -> [Helper] {
        Helper.allCases.filter { helper in
            switch helper {
            case .core: return paths.corePath == nil
            case .zoomEngine: return paths.engineBinaryPath == nil
            case .pluginHost: return paths.pluginHostPath == nil
            case .childGuard: return paths.childGuardPath == nil
            case .ffmpeg: return paths.bundledFfmpegDirectory == nil
            }
        }
    }

    /// Where each helper is, from the app bundle. Pure over the file system: a shipped build looks ONLY in
    /// `resources` and never calls `repoRoot`; a developer build tries the bundle, then the checkout.
    static func helperLocations(resources: String?, isRelease: Bool,
                                repoRoot: () -> String = ShellPaths.repoRoot,
                                isExecutable: (String) -> Bool = { FileManager.default.isExecutableFile(atPath: $0) },
                                isDirectory: (String) -> Bool = {
                                    var directory: ObjCBool = false
                                    return FileManager.default.fileExists(atPath: $0, isDirectory: &directory) && directory.boolValue
                                }) -> Paths {
        var paths = Paths()
        let bundle = resources.flatMap { $0.isEmpty ? nil : $0 }
        paths.bundleResources = bundle
        if isRelease {
            guard let bundle else { return paths }
            func found(_ helper: Helper) -> String? { isExecutable(helper.path(in: bundle)) ? helper.path(in: bundle) : nil }
            paths.corePath = found(.core)
            paths.engineBinaryPath = found(.zoomEngine)
            paths.pluginHostPath = found(.pluginHost)
            paths.childGuardPath = found(.childGuard)
            paths.bundledFfmpegDirectory = found(.ffmpeg) == nil ? nil : bundle
            paths.graphicsFontsDirectory = isDirectory(bundle + "/GraphicsFonts") ? bundle + "/GraphicsFonts" : nil
            paths.graphicsPacksDirectory = isDirectory(bundle + "/packs") ? bundle + "/packs" : nil
            return paths
        }
        // Developer and CI builds: unchanged (the bundle, then the checkout's build trees).
        let res = bundle ?? "", root = repoRoot()
        func first(_ candidates: [String]) -> String? { candidates.first(where: isExecutable) }
        paths.corePath = first([res + "/corevideo-native", root + "/native/build-metal/corevideo-native"])
        paths.engineBinaryPath = first([res + "/" + Helper.zoomEngine.relativePath,
                                        root + "/native/build-engine/" + Helper.zoomEngine.relativePath])
        paths.pluginHostPath = first([res + "/corevideo-plugin-host", root + "/native/build-metal/corevideo-plugin-host"])
        paths.graphicsFontsDirectory = [res + "/GraphicsFonts", root + "/native/build-metal/GraphicsFonts"].first(where: isDirectory)
        paths.graphicsPacksDirectory = [res + "/packs", root + "/native/build-metal/packs"].first(where: isDirectory)
        let streaming = streamingHelpers(resources: res, exists: isExecutable)
        // Dev runs: the guard is built beside the dev core.
        paths.childGuardPath = streaming.childGuardPath ?? first([root + "/native/build-metal/corevideo-child-guard"])
        paths.bundledFfmpegDirectory = streaming.bundledFfmpegDirectory
        return paths
    }

    /// This app's helpers (Bundle.main).
    static func helperLocations(bundle: Bundle = .main, isRelease: Bool = RepositoryHarness.isReleaseBuild) -> Paths {
        helperLocations(resources: bundle.resourcePath, isRelease: isRelease)
    }
}

extension CoreLaunchEnvironment {
    /// The fixed PATH a shipped core gets: system directories only (no Homebrew, no inherited entries).
    static let systemPath = "/usr/bin:/bin:/usr/sbin:/sbin"
    /// Inherited variables a shipped core keeps (locale and identity; `LC_` is a prefix).
    static let forwardedSystemNames: Set<String> = ["USER", "LOGNAME", "LANG", "__CF_USER_TEXT_ENCODING"]
    /// Documented operator and diagnostic switches that change only how our own code behaves. Anything that
    /// selects code, a library or plug-in, a fake engine, a test seam, a file path or a credential is NOT here.
    static let forwardedSwitches: Set<String> = [
        "COREVIDEO_MAC_PROGRAM_BUFFER",              // the macOS Program buffer gate (=1)
        "COREVIDEO_PROGRAM_BUFFER_FRAMES",           // 2 or 3 frames (owner rule: selectable, default 3)
        "COREVIDEO_FRAME_SYNC",                      // =0 is the documented A/B control for the Zoom frame synchronizer
        "COREVIDEO_ZOOM_ENGINE_CONNECT_TIMEOUT_MS",  // engine connect timeout
        "COREVIDEO_ZOOM_JOIN_WAIT_MS",               // join wait (the shell sets its default when unset)
        "COREVIDEO_AV_SYNC_TRACE",                   // =1 adds A/V sync lines to the core's own log
        "COREVIDEO_ZOOM_RANGE_DIAGNOSTICS",          // =1 adds range-probe lines to the engine's own log
    ]

    /// The parts of the core's environment a shipped build takes from the system, not from inheritance.
    struct SystemIdentity: Equatable {
        var home: String
        var temporaryDirectory: String

        /// The user database's home (not $HOME) and the per-user temporary folder (not $TMPDIR).
        static var current: SystemIdentity {
            let home = getpwuid(getuid()).flatMap { $0.pointee.pw_dir.map { String(cString: $0) } } ?? NSHomeDirectory()
            var buffer = [CChar](repeating: 0, count: Int(PATH_MAX))
            let length = confstr(_CS_DARWIN_USER_TEMP_DIR, &buffer, buffer.count)
            let temp = length > 0 && length <= buffer.count ? String(cString: buffer) : "/tmp/"
            return SystemIdentity(home: home, temporaryDirectory: temp)
        }
    }

    /// The media core's WHOLE environment. A shipped build: the allow-list plus the shell's own variables
    /// (bundle paths), nothing inherited beyond the allow-list. A developer build: the shell's environment
    /// plus the shell's variables, as before.
    static func coreEnvironment(inherited: [String: String], helpers: ShellPaths.Paths, zoomPublicAppKey: String?,
                                system: @autoclosure () -> SystemIdentity = .current,
                                isRelease: Bool = RepositoryHarness.isReleaseBuild) -> [String: String] {
        guard isRelease else {
            var env = inherited
            env.merge(extras(paths: helpers, processEnvironment: inherited, zoomPublicAppKey: zoomPublicAppKey,
                             isRelease: false)) { $1 }
            return env
        }
        let identity = system()
        var env = minimalSystemEnvironment(inherited: inherited, system: identity)
        for (key, value) in inherited where forwardedSwitches.contains(key) {
            env[key] = value
        }
        // extras reads only COREVIDEO_ZOOM_JOIN_WAIT_MS from the inherited set in a shipped build.
        env.merge(extras(paths: helpers, processEnvironment: inherited, zoomPublicAppKey: zoomPublicAppKey,
                         home: identity.home, isRelease: true)) { $1 }
        return env
    }

    /// A clean system environment: the fixed PATH, HOME and TMPDIR from the system, and the inherited
    /// locale/identity names only. The core's base in a shipped build, and the whole environment of the
    /// restore relaunch (/bin/sh + open) in every build.
    static func minimalSystemEnvironment(inherited: [String: String], system: SystemIdentity) -> [String: String] {
        var env = ["PATH": systemPath, "HOME": system.home, "TMPDIR": system.temporaryDirectory]
        for (key, value) in inherited where (forwardedSystemNames.contains(key) || key.hasPrefix("LC_")) && isPlainLocaleValue(value) {
            env[key] = value
        }
        return env
    }

    /// A forwarded identity/locale value: a conservative character set and length (review round 7), so an
    /// inherited value can carry nothing but a name ("en_US.UTF-8", "de_DE@euro", "0x1F5:0x0:0x0", a user).
    static func isPlainLocaleValue(_ value: String) -> Bool {
        !value.isEmpty && value.count <= 64 && value.unicodeScalars.allSatisfy {
            CharacterSet.alphanumerics.contains($0) && $0.isASCII || "_.@:+-".unicodeScalars.contains($0)
        }
    }

    /// The working directory of every helper the shell launches (core, camera probe, restore relaunch):
    /// "/", never the folder the app happened to be started in.
    static let helperWorkingDirectory = "/"

    /// The same environment as a NUL-terminated `envp` for posix_spawn (caller frees with `freeEnvp`).
    static func envp(_ environment: [String: String]) -> [UnsafeMutablePointer<CChar>?] {
        environment.sorted { $0.key < $1.key }.map { strdup("\($0.key)=\($0.value)") } + [nil]
    }

    static func freeEnvp(_ envp: [UnsafeMutablePointer<CChar>?]) {
        for pointer in envp { free(pointer) }
    }
}

/// Headless "resolve the helpers and print them" mode: COREVIDEO_SHELL_PRINT_HELPERS=1 AND the command-line
/// flag --corevideo-print-helpers (the variable alone is ignored, so it cannot make a user-launched app
/// exit silently). Needs no GUI, reads no preferences, launches nothing, exits 0. Available in a shipped
/// build: scripts/build-macos-shell-release-config.sh --verify runs it with hostile values.
enum ShippedHelpers {
    static let printVariable = "COREVIDEO_SHELL_PRINT_HELPERS"
    static let printFlag = "--corevideo-print-helpers"
    /// Developer builds print these values only (the inherited environment may hold secrets there); a
    /// shipped build prints the core's WHOLE environment, which holds none by construction (the allow-list
    /// plus bundle paths; the print mode passes no Zoom app key).
    static let printedValues: Set<String> = [
        "PATH", "COREVIDEO_ZOOM_ENGINE_PATH", "COREVIDEO_PLUGIN_HOST_PATH", "COREVIDEO_CHILD_GUARD_PATH",
        "COREVIDEO_FFMPEG_BIN_DIR", "COREVIDEO_VST3_SCAN_PATH", "COREVIDEO_GRAPHICS_FONTS_DIR", "COREVIDEO_GRAPHICS_PACKS_DIR",
    ]

    /// Both the variable and the flag. Pure, for the tests.
    static func requested(environment: [String: String], arguments: [String]) -> Bool {
        environment[printVariable] != nil && arguments.dropFirst().contains(printFlag)
    }

    static func report(helpers: ShellPaths.Paths, environment: [String: String],
                       isRelease: Bool = RepositoryHarness.isReleaseBuild) -> [String] {
        var lines = ["bundle resources: " + (helpers.bundleResources ?? "none")]
        let missing = Set(ShellPaths.missingHelpers(helpers))
        for helper in ShellPaths.Helper.allCases {
            let location: String?
            switch helper {
            case .core: location = helpers.corePath
            case .zoomEngine: location = helpers.engineBinaryPath
            case .pluginHost: location = helpers.pluginHostPath
            case .childGuard: location = helpers.childGuardPath
            case .ffmpeg: location = helpers.bundledFfmpegDirectory.map { $0 + "/ffmpeg" }
            }
            if missing.contains(helper) || location == nil {
                lines.append("helper \(helper.rawValue): missing: " + ShellPaths.missingSentence(helper))
            } else if let location {
                lines.append("helper \(helper.rawValue): \(location)")
            }
        }
        for key in environment.keys.sorted() {
            lines.append(isRelease || printedValues.contains(key) ? "core-env \(key)=\(environment[key] ?? "")" : "core-env \(key)")
        }
        lines.append("core-cwd \(CoreLaunchEnvironment.helperWorkingDirectory)")
        // The fail-closed self check (HelperSignature): the verify step requires the refusal on an unsigned build.
        lines.append("signature: " + (isRelease ? (HelperSignature.selfRefusal ?? "this shell is signed by its developer")
                                                 : "developer build (not checked)"))
        return lines
    }

    /// The bundle's helpers (never the pkg-installed core copy: this mode reads only the bundle).
    static func printAndExit(environment: [String: String] = ShellEnvironment.current,
                             arguments: [String] = CommandLine.arguments) {
        guard requested(environment: environment, arguments: arguments) else { return }
        let helpers = ShellPaths.helperLocations()
        let core = CoreLaunchEnvironment.coreEnvironment(inherited: environment, helpers: helpers, zoomPublicAppKey: nil)
        for line in report(helpers: helpers, environment: core) { print(line) }
        print("print-helpers: " + (RepositoryHarness.isReleaseBuild ? "shipped build" : "developer build"))
        fflush(stdout)
        exit(0)
    }
}
