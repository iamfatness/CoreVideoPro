// A shipped (COREVIDEO_RELEASE) build runs only its own helpers (ShippedHelpers.swift): every helper
// executable is resolved inside the app bundle, and the media core gets an allow-listed environment in
// which the helper variables are set by the shell to those bundle paths. These run the pure decisions
// in both modes from the developer build; scripts/build-macos-shell-release-config.sh --verify runs the
// real release binary with hostile values and a planted helper.

import Foundation

extension ShellTests {
    static var shippedHelperCases: [(String, () -> Void)] {
        [
            ("shipped-helpers/release-resolves-only-inside-the-bundle", testShippedHelpersBundleOnly),
            ("shipped-helpers/developer-resolution-is-unchanged", testShippedHelpersDeveloperUnchanged),
            ("shipped-helpers/a-missing-helper-is-one-plain-sentence", testShippedHelpersMissingSentences),
            ("shipped-helpers/release-core-environment-is-an-allow-list", testShippedHelpersReleaseEnvironment),
            ("shipped-helpers/developer-core-environment-is-unchanged", testShippedHelpersDeveloperEnvironment),
            ("shipped-helpers/vst3-scan-path-is-ignored-in-release", testShippedHelpersVstScanRoot),
            ("shipped-helpers/the-core-is-launched-only-with-core-environment", testShippedHelpersSingleLaunchEnvironment),
            ("shipped-helpers/the-print-mode-is-wired-and-verified", testShippedHelpersPrintModeWired),
            ("shipped-helpers/the-print-mode-needs-its-command-line-flag", testShippedHelpersPrintModeNeedsFlag),
            ("shipped-helpers/the-shipped-print-mode-prints-the-whole-environment-and-no-secret", testShippedHelpersPrintWholeEnvironment),
            ("shipped-helpers/helpers-run-in-slash-with-a-clean-relaunch-environment", testShippedHelpersWorkingDirectoryAndRelaunch),
            ("shipped-helpers/shell-env-reads-apply-the-shipped-rule", testShippedHelpersShellEnvironmentRule),
            ("shipped-helpers/every-shell-env-read-goes-through-shell-environment", testShippedHelpersSingleEnvironmentReader),
        ]
    }

    /// Every variable that redirects code, a library or a plug-in, each with a hostile value.
    static let hostileRedirects: [String: String] = [
        "COREVIDEO_ZOOM_ENGINE_PATH": "/tmp/evil/engine",
        "COREVIDEO_FFMPEG_BIN_DIR": "/tmp/evil",
        "COREVIDEO_FFMPEG_DIR": "/tmp/evil",
        "FFMPEG_BIN_DIR": "/tmp/evil",
        "COREVIDEO_REPO_ROOT": "/tmp/evil",
        "COREVIDEO_CHILD_GUARD_PATH": "/tmp/evil/guard",
        "COREVIDEO_PLUGIN_HOST_PATH": "/tmp/evil/host",
        "COREVIDEO_VST3_SCAN_PATH": "/tmp/evil/vst3",
        "COREVIDEO_BROWSER_HOST_PATH": "/tmp/evil/browser",
        "COREVIDEO_GRAPHICS_FONTS_DIR": "/tmp/evil/fonts",
        "COREVIDEO_GRAPHICS_PACKS_DIR": "/tmp/evil/packs",
        "NDI_RUNTIME_DIR": "/tmp/evil", "NDI_RUNTIME_DIR_V5": "/tmp/evil", "NDI_RUNTIME_DIR_V6": "/tmp/evil",
        "DYLD_INSERT_LIBRARIES": "/tmp/evil/inject.dylib", "DYLD_LIBRARY_PATH": "/tmp/evil",
        "DYLD_FRAMEWORK_PATH": "/tmp/evil",
        "PATH": "/tmp/evil:/usr/bin", "HOME": "/tmp/evil", "TMPDIR": "/tmp/evil/",
        // A fake engine, test seams and safety switches.
        "COREVIDEO_FAKE_ENGINE_FPS": "60", "COREVIDEO_FAKE_ENGINE_LOG": "/tmp/evil/log",
        "COREVIDEO_QA_PROGRAM_COUNTER": "1", "COREVIDEO_QA_RTMP_TAP_PATH": "/tmp/evil/tap",
        "COREVIDEO_QA_RECORDING_STALL_MS": "9999", "COREVIDEO_ZOOM_ENGINE_TRACE": "/tmp/evil/trace",
        "COREVIDEO_AUDIO_DEBUG_DIR": "/tmp/evil", "COREVIDEO_DELIVERY_TRACE_PATH": "/tmp/evil/d",
        "COREVIDEO_VCAM_SHM_DIR": "/tmp/evil", "COREVIDEO_LOCK_GUARDRAIL_STRICT": "1",
        "COREVIDEO_ZOOM_SDK_JWT": "evil-jwt", "COREVIDEO_ZOOM_USER_ZAK": "evil-zak",
        "COREVIDEO_CONTROL_TOKEN": "evil-token", "COREVIDEO_ZOOM_PUBLIC_APP_KEY": "evil-key",
    ]

    private static func shippedHelpersFixture() -> (root: String, resources: String, repo: String) {
        let root = NSTemporaryDirectory() + "cvp-shipped-helpers-\(UUID().uuidString)"
        let resources = root + "/App.app/Contents/Resources", repo = root + "/repo"
        let fm = FileManager.default
        for dir in [resources + "/corevideo-zoom-engine.app/Contents/MacOS", resources + "/GraphicsFonts", resources + "/packs",
                    repo + "/native/build-metal/GraphicsFonts", repo + "/native/build-metal/packs",
                    repo + "/native/build-engine/corevideo-zoom-engine.app/Contents/MacOS"] {
            try? fm.createDirectory(atPath: dir, withIntermediateDirectories: true)
        }
        let executables = [
            resources + "/corevideo-native", resources + "/corevideo-zoom-engine.app/Contents/MacOS/corevideo-zoom-engine",
            resources + "/corevideo-plugin-host", resources + "/corevideo-child-guard", resources + "/ffmpeg",
            repo + "/native/build-metal/corevideo-native", repo + "/native/build-metal/corevideo-plugin-host",
            repo + "/native/build-metal/corevideo-child-guard",
            repo + "/native/build-engine/corevideo-zoom-engine.app/Contents/MacOS/corevideo-zoom-engine",
        ]
        for path in executables {
            fm.createFile(atPath: path, contents: Data("#!/bin/sh\nexit 0\n".utf8), attributes: [.posixPermissions: 0o755])
        }
        return (root, resources, repo)
    }

    private static func testShippedHelpersBundleOnly() {
        let f = shippedHelpersFixture()
        defer { try? FileManager.default.removeItem(atPath: f.root) }
        var repoAsked = false
        let full = ShellPaths.helperLocations(resources: f.resources, isRelease: true,
                                              repoRoot: { repoAsked = true; return f.repo })
        expect(!repoAsked, "release never asks for the repository root (COREVIDEO_REPO_ROOT, ~/Developer)")
        expectEqual(full.corePath, f.resources + "/corevideo-native", "core: the bundle's")
        expectEqual(full.engineBinaryPath, f.resources + "/corevideo-zoom-engine.app/Contents/MacOS/corevideo-zoom-engine", "engine: the bundle's")
        expectEqual(full.pluginHostPath, f.resources + "/corevideo-plugin-host", "plug-in host: the bundle's")
        expectEqual(full.childGuardPath, f.resources + "/corevideo-child-guard", "child guard: the bundle's")
        expectEqual(full.bundledFfmpegDirectory, f.resources, "ffmpeg: the bundle's directory")
        expectEqual(full.graphicsFontsDirectory, f.resources + "/GraphicsFonts", "fonts: the bundle's")
        expectEqual(full.graphicsPacksDirectory, f.resources + "/packs", "packs: the bundle's")
        expectEqual(full.bundleResources, f.resources, "the resolved bundle is recorded")
        // Every helper missing from the bundle, all present in the "repository": release finds none.
        let empty = f.root + "/Empty.app/Contents/Resources"
        try? FileManager.default.createDirectory(atPath: empty, withIntermediateDirectories: true)
        let none = ShellPaths.helperLocations(resources: empty, isRelease: true, repoRoot: { repoAsked = true; return f.repo })
        expect(!repoAsked, "release with nothing in the bundle still never asks for the repository")
        expect(none.corePath == nil && none.engineBinaryPath == nil && none.pluginHostPath == nil
               && none.childGuardPath == nil && none.bundledFfmpegDirectory == nil
               && none.graphicsFontsDirectory == nil && none.graphicsPacksDirectory == nil,
               "release: a helper missing from the bundle is missing, never found elsewhere")
        expectEqual(ShellPaths.missingHelpers(none).count, 5, "five helpers reported missing")
        expect(ShellPaths.missingHelpers(full).isEmpty, "nothing missing in a full bundle")
        let noBundle = ShellPaths.helperLocations(resources: nil, isRelease: true, repoRoot: { repoAsked = true; return f.repo })
        expect(!repoAsked && noBundle.corePath == nil && noBundle.engineBinaryPath == nil, "release without a bundle: nothing")
    }

    private static func testShippedHelpersDeveloperUnchanged() {
        let f = shippedHelpersFixture()
        defer { try? FileManager.default.removeItem(atPath: f.root) }
        let empty = f.root + "/Empty.app/Contents/Resources"
        try? FileManager.default.createDirectory(atPath: empty, withIntermediateDirectories: true)
        let dev = ShellPaths.helperLocations(resources: empty, isRelease: false, repoRoot: { f.repo })
        expectEqual(dev.corePath, f.repo + "/native/build-metal/corevideo-native", "developer: the repository core")
        expectEqual(dev.engineBinaryPath, f.repo + "/native/build-engine/corevideo-zoom-engine.app/Contents/MacOS/corevideo-zoom-engine",
                    "developer: the repository engine")
        expectEqual(dev.pluginHostPath, f.repo + "/native/build-metal/corevideo-plugin-host", "developer: the repository host")
        expectEqual(dev.childGuardPath, f.repo + "/native/build-metal/corevideo-child-guard", "developer: the repository guard")
        expectEqual(dev.graphicsFontsDirectory, f.repo + "/native/build-metal/GraphicsFonts", "developer: the repository fonts")
        let bundleFirst = ShellPaths.helperLocations(resources: f.resources, isRelease: false, repoRoot: { f.repo })
        expectEqual(bundleFirst.corePath, f.resources + "/corevideo-native", "developer: the bundle still comes first")
        expect(!RepositoryHarness.isReleaseBuild, "this harness run is a developer build")
    }

    private static func testShippedHelpersMissingSentences() {
        let sentences = ShellPaths.Helper.allCases.map { ShellPaths.missingSentence($0) }
        expectEqual(Set(sentences).count, ShellPaths.Helper.allCases.count, "one distinct sentence per helper")
        for (helper, sentence) in zip(ShellPaths.Helper.allCases, sentences) {
            expect(!sentence.contains("\n") && sentence.hasSuffix(".") && sentence.contains(helper.fileName)
                   && sentence.contains("missing from the app") && sentence.contains("reinstall CoreVideo Pro"),
                   "one plain sentence naming \(helper.fileName): \(sentence)")
            expect(!sentence.contains("run-mac-shell") && !sentence.contains("COREVIDEO_"),
                   "no developer instruction or variable in the operator sentence: \(sentence)")
        }
        expectEqual(ShellPaths.coreMissingStatus(isRelease: true), ShellPaths.missingSentence(.core), "release: the core sentence")
        expect(ShellPaths.coreMissingStatus(isRelease: false).contains("run-mac-shell"), "developer: the developer hint (unchanged)")
    }

    private static let releaseSystem = CoreLaunchEnvironment.SystemIdentity(home: "/Users/op", temporaryDirectory: "/var/folders/xy/T/")

    private static func testShippedHelpersReleaseEnvironment() {
        let f = shippedHelpersFixture()
        defer { try? FileManager.default.removeItem(atPath: f.root) }
        var inherited = hostileRedirects
        inherited["USER"] = "op"; inherited["LOGNAME"] = "op"; inherited["LANG"] = "en_US.UTF-8"; inherited["LC_ALL"] = "en_US.UTF-8"
        inherited["__CF_USER_TEXT_ENCODING"] = "0x1F5:0x0:0x0"
        inherited["COREVIDEO_MAC_PROGRAM_BUFFER"] = "1"; inherited["COREVIDEO_PROGRAM_BUFFER_FRAMES"] = "2"
        inherited["COREVIDEO_FRAME_SYNC"] = "0"; inherited["COREVIDEO_ZOOM_JOIN_WAIT_MS"] = "60000"
        inherited["SHELL"] = "/bin/zsh"; inherited["SSH_AUTH_SOCK"] = "/tmp/evil/agent"
        let helpers = ShellPaths.helperLocations(resources: f.resources, isRelease: true, repoRoot: { f.repo })
        let env = CoreLaunchEnvironment.coreEnvironment(inherited: inherited, helpers: helpers, zoomPublicAppKey: "app-key",
                                                        system: releaseSystem, isRelease: true)
        // The helper variables: set by the shell, to the bundle.
        let r = f.resources
        let expected: [String: String] = [
            "PATH": "/usr/bin:/bin:/usr/sbin:/sbin", "HOME": "/Users/op", "TMPDIR": "/var/folders/xy/T/",
            "USER": "op", "LOGNAME": "op", "LANG": "en_US.UTF-8", "LC_ALL": "en_US.UTF-8", "__CF_USER_TEXT_ENCODING": "0x1F5:0x0:0x0",
            "COREVIDEO_ZOOM_ENGINE_PATH": r + "/corevideo-zoom-engine.app/Contents/MacOS/corevideo-zoom-engine",
            "COREVIDEO_PLUGIN_HOST_PATH": r + "/corevideo-plugin-host",
            "COREVIDEO_CHILD_GUARD_PATH": r + "/corevideo-child-guard",
            "COREVIDEO_FFMPEG_BIN_DIR": r,
            "COREVIDEO_GRAPHICS_FONTS_DIR": r + "/GraphicsFonts", "COREVIDEO_GRAPHICS_PACKS_DIR": r + "/packs",
            "COREVIDEO_VST3_SCAN_PATH": VstScanRoots.effectiveRoot(environment: [:], home: "/Users/op", isRelease: true),
            "COREVIDEO_ZOOM_PUBLIC_APP_KEY": "app-key",
            "COREVIDEO_ZOOM_JOIN_WAIT_MS": "60000",
            "COREVIDEO_MAC_PROGRAM_BUFFER": "1", "COREVIDEO_PROGRAM_BUFFER_FRAMES": "2", "COREVIDEO_FRAME_SYNC": "0",
        ]
        expectEqual(env, expected, "release: exactly the allow-list, the forwarded switches and the shell's bundle paths")
        for (key, value) in env {
            expect(!value.contains("/tmp/evil") && !value.hasPrefix("evil"), "release: no hostile value reaches the core (\(key)=\(value))")
        }
        for key in hostileRedirects.keys where !CoreLaunchEnvironment.shellSetVariables.contains(key)
            && !["PATH", "HOME", "TMPDIR"].contains(key) {
            expect(env[key] == nil, "release: \(key) is dropped")
        }
        // Every helper missing: the variables still point INTO the bundle, so the core never searches elsewhere.
        let empty = f.root + "/Empty.app/Contents/Resources"
        try? FileManager.default.createDirectory(atPath: empty, withIntermediateDirectories: true)
        let none = ShellPaths.helperLocations(resources: empty, isRelease: true, repoRoot: { f.repo })
        let pinned = CoreLaunchEnvironment.coreEnvironment(inherited: hostileRedirects, helpers: none, zoomPublicAppKey: nil,
                                                           system: releaseSystem, isRelease: true)
        for key in ["COREVIDEO_ZOOM_ENGINE_PATH", "COREVIDEO_PLUGIN_HOST_PATH", "COREVIDEO_CHILD_GUARD_PATH", "COREVIDEO_FFMPEG_BIN_DIR"] {
            expect(pinned[key].map { $0.hasPrefix(empty) } ?? false, "release, helper missing: \(key) is pinned inside the bundle (\(pinned[key] ?? "nil"))")
        }
        expect(pinned["COREVIDEO_ZOOM_PUBLIC_APP_KEY"] == nil, "release: an inherited app key is not forwarded")
        expect(pinned["COREVIDEO_GRAPHICS_FONTS_DIR"] == nil && pinned["COREVIDEO_GRAPHICS_PACKS_DIR"] == nil,
               "release: no bundle fonts/packs, no inherited override either")
        // The hostile value of every variable is gone, whatever else is set.
        for (key, value) in hostileRedirects {
            let one = CoreLaunchEnvironment.coreEnvironment(inherited: [key: value], helpers: helpers, zoomPublicAppKey: nil,
                                                            system: releaseSystem, isRelease: true)
            expect(!one.values.contains(value), "release: hostile \(key) never reaches the core")
        }
    }

    private static func testShippedHelpersDeveloperEnvironment() {
        var paths = ShellPaths.Paths()
        paths.engineBinaryPath = "/y/real"; paths.childGuardPath = "/y/guard"; paths.bundledFfmpegDirectory = "/y"
        let inherited = ["COREVIDEO_ZOOM_ENGINE_PATH": "/x/fake", "COREVIDEO_FFMPEG_BIN_DIR": "/opt/my-ffmpeg",
                         "COREVIDEO_FAKE_ENGINE_FPS": "60", "PATH": "/opt/homebrew/bin:/usr/bin", "HOME": "/Users/dev",
                         "COREVIDEO_VST3_SCAN_PATH": "/my/vst3"]
        let env = CoreLaunchEnvironment.coreEnvironment(inherited: inherited, helpers: paths, zoomPublicAppKey: nil,
                                                        system: releaseSystem, isRelease: false)
        expectEqual(env["COREVIDEO_ZOOM_ENGINE_PATH"], "/x/fake", "developer: a pre-set engine path still wins")
        expectEqual(env["COREVIDEO_FFMPEG_BIN_DIR"], "/opt/my-ffmpeg", "developer: an operator's ffmpeg dir still wins")
        expectEqual(env["COREVIDEO_FAKE_ENGINE_FPS"], "60", "developer: fake-engine variables still reach the core")
        expectEqual(env["PATH"], "/opt/homebrew/bin:/usr/bin", "developer: the shell's PATH is inherited")
        expectEqual(env["HOME"], "/Users/dev", "developer: HOME inherited")
        expectEqual(env["COREVIDEO_VST3_SCAN_PATH"], "/my/vst3", "developer: the VST3 override still works")
        expectEqual(env["COREVIDEO_CHILD_GUARD_PATH"], "/y/guard", "developer: the found guard is named")
        for (key, value) in inherited where key != "COREVIDEO_VST3_SCAN_PATH" {
            expectEqual(env[key], value, "developer: \(key) inherited as before")
        }
    }

    private static func testShippedHelpersVstScanRoot() {
        let hostile = ["COREVIDEO_VST3_SCAN_PATH": "/tmp/evil/vst3"]
        let release = VstScanRoots.effectiveRoot(environment: hostile, home: "/Users/op", isRelease: true)
        expect(release == VstScanRoots.systemRoot || release == "/Users/op/Library/Audio/Plug-Ins/VST3",
               "release: the system or the user's own plug-in folder, never the variable (\(release))")
        expectEqual(VstScanRoots.effectiveRoot(environment: hostile, home: "/Users/op", isRelease: false), "/tmp/evil/vst3",
                    "developer: the override still wins")
    }

    static func shellSources() -> [(name: String, text: String)] {
        let dir = URL(fileURLWithPath: CheckoutSource.file()).deletingLastPathComponent()
        let files = (try? FileManager.default.contentsOfDirectory(atPath: dir.path)) ?? []
        return files.filter { $0.hasSuffix(".swift") && !$0.hasPrefix("ShellTests") && !$0.contains("Tests") }.sorted().compactMap { name in
            (try? String(contentsOf: dir.appendingPathComponent(name), encoding: .utf8)).map { (name, $0) }
        }
    }

    /// The core (and anything the shell spawns) never inherits the shell's environment: the one Process
    /// environment assignment is the bridge's, the bridge is built only from coreEnvironment, the camera
    /// probe (which runs the core) passes coreEnvironment, and the other spawns run fixed system tools.
    private static func testShippedHelpersSingleLaunchEnvironment() {
        let sources = shellSources()
        expect(sources.count > 100, "the shell's non-test sources were read (\(sources.count))")
        var assignments: [String] = [], bridges: [String] = [], spawns: [String] = [], processes: [String] = []
        for (name, text) in sources {
            for (index, raw) in text.components(separatedBy: "\n").enumerated() {
                let line = raw.trimmingCharacters(in: .whitespaces)
                if line.hasPrefix("//") || line.hasPrefix("///") { continue }
                let at = "\(name):\(index + 1)"
                if line.range(of: #"(?<!self)\.environment\s*=[^=]"#, options: .regularExpression) != nil { assignments.append("\(at) \(line)") }
                if line.contains("MediaCoreBridge(") && !line.contains("class MediaCoreBridge") { bridges.append("\(at) \(line)") }
                if line.contains("posix_spawn(") || line.contains("execv") || line.contains("NSTask") { spawns.append("\(at) \(line)") }
                if line.range(of: #"(?<![A-Za-z])Process\(\)"#, options: .regularExpression) != nil { processes.append("\(at) \(line)") }
            }
        }
        expectEqual(assignments.count, 2, "two Process environment assignments in the shell: \(assignments)")
        expect(assignments.contains { $0.hasPrefix("MediaCoreBridge.swift:") && $0.hasSuffix("proc.environment = environment") },
               "the bridge's, from its coreEnvironment-built value: \(assignments)")
        expect(assignments.contains { $0.hasPrefix("AppModel.swift:") && $0.hasSuffix("task.environment = CoreLaunchEnvironment.minimalSystemEnvironment(") },
               "the restore relaunch's, the minimal system environment: \(assignments)")
        expectEqual(bridges.count, 1, "the core bridge is constructed once in the shell: \(bridges)")
        expect(bridges.allSatisfy { $0.contains("environment: coreEnvironment") || $0.contains("CoreLaunchEnvironment.coreEnvironment(") },
               "with the environment from CoreLaunchEnvironment.coreEnvironment: \(bridges)")
        expectEqual(spawns.count, 1, "one posix_spawn (the camera probe): \(spawns)")
        expect(spawns.allSatisfy { $0.hasPrefix("CameraExtensionActivation.swift:") && $0.contains("envp") && !$0.contains("environ)") },
               "the probe passes its own envp, never environ: \(spawns)")
        guard let probe = sources.first(where: { $0.name == "CameraExtensionActivation.swift" })?.text else {
            expect(false, "CameraExtensionActivation.swift is readable"); return
        }
        expect(probe.contains("CoreLaunchEnvironment.coreEnvironment("), "the camera probe builds its envp from coreEnvironment")
        guard let bridge = sources.first(where: { $0.name == "MediaCoreBridge.swift" })?.text else {
            expect(false, "MediaCoreBridge.swift is readable"); return
        }
        expect(!bridge.contains("processInfo.environment") && !bridge.contains("ShellEnvironment"), "the bridge never reads the shell's environment")
        // Every other Process() runs a fixed system tool, never a helper.
        expectEqual(processes.count, 4, "four Process() in the shell (core bridge, relaunch, support archive, crash-report ditto): \(processes)")
        for (name, text) in sources where text.range(of: #"(?<![A-Za-z])Process\(\)"#, options: .regularExpression) != nil
            && name != "MediaCoreBridge.swift" {
            let tools = text.components(separatedBy: "executableURL = URL(fileURLWithPath: \"").dropFirst().map { $0.prefix { $0 != "\"" } }
            expect(!tools.isEmpty && tools.allSatisfy { $0.hasPrefix("/bin/") || $0.hasPrefix("/usr/bin/") },
                   "\(name) runs only fixed system tools: \(tools)")
        }
    }

    private static func testShippedHelpersPrintModeWired() {
        expect(RepositoryHarness.refusal(environment: [ShippedHelpers.printVariable: "1"], isRelease: true) == nil,
               "the print mode runs in a shipped build")
        guard let app = repoFile("mac-shell/Sources/CoreVideoProShell/ShellApp.swift").flatMap({ String(data: $0, encoding: .utf8) }),
              let guardAt = app.range(of: "RepositoryHarness.refuseInReleaseBuild()")?.lowerBound,
              let printAt = app.range(of: "ShippedHelpers.printAndExit")?.lowerBound,
              let fontsAt = app.range(of: "DesignFonts.register()")?.lowerBound else {
            expect(false, "ShellApp.swift starts the print mode"); return
        }
        expect(guardAt < printAt && printAt < fontsAt, "the print mode runs after the guard and before anything else loads")
        let lines = ShippedHelpers.report(helpers: ShellPaths.helperLocations(resources: "/B/Resources", isRelease: true, repoRoot: { "/r" }),
                                          environment: ["PATH": "/usr/bin:/bin:/usr/sbin:/sbin", "HOME": "/Users/op",
                                                        "COREVIDEO_ZOOM_ENGINE_PATH": "/B/Resources/e", "COREVIDEO_ZOOM_PUBLIC_APP_KEY": "k"],
                                          isRelease: false)
        expect(lines.contains("helper core: missing: " + ShellPaths.missingSentence(.core)), "a missing helper prints its sentence: \(lines)")
        expect(lines.contains("core-env COREVIDEO_ZOOM_ENGINE_PATH=/B/Resources/e"), "helper variables print with their value")
        expect(lines.contains("core-env HOME") && !lines.contains { $0.contains("/Users/op") || $0.hasSuffix("=k") },
               "developer: other variables print by name only")
        guard let script = repoFile("scripts/build-macos-shell-release-config.sh").flatMap({ String(data: $0, encoding: .utf8) }) else {
            expect(false, "scripts/build-macos-shell-release-config.sh is readable"); return
        }
        expect(script.contains(ShippedHelpers.printVariable), "the release verify runs the print mode")
        for variable in ["COREVIDEO_ZOOM_ENGINE_PATH", "COREVIDEO_FFMPEG_BIN_DIR", "COREVIDEO_REPO_ROOT", "COREVIDEO_CHILD_GUARD_PATH",
                         "COREVIDEO_PLUGIN_HOST_PATH", "COREVIDEO_VST3_SCAN_PATH"] {
            expect(script.contains(variable), "the release verify plants a hostile \(variable)")
        }
    }

    private static func testShippedHelpersPrintModeNeedsFlag() {
        let v = ShippedHelpers.printVariable, flag = ShippedHelpers.printFlag
        let cases: [([String: String], [String], Bool, String)] = [
            ([v: "1"], ["/App/CoreVideoProShell"], false, "the variable alone (a user-launched app) is ignored"),
            ([:], ["/App/CoreVideoProShell", flag], false, "the flag alone does nothing"),
            ([v: "1"], ["/App/CoreVideoProShell", flag], true, "the variable and the flag"),
            ([v: "1"], [flag], false, "argv[0] is not a flag"),
            ([v: "1"], ["/App/CoreVideoProShell", "-psn_0_1234"], false, "a LaunchServices argument is not the flag"),
        ]
        for (env, args, want, what) in cases {
            expectEqual(ShippedHelpers.requested(environment: env, arguments: args), want, what)
        }
        guard let script = repoFile("scripts/build-macos-shell-release-config.sh").flatMap({ String(data: $0, encoding: .utf8) }) else {
            expect(false, "the release-config script is readable"); return
        }
        expect(script.contains(flag), "the release verify passes the flag")
    }

    private static func testShippedHelpersPrintWholeEnvironment() {
        let f = shippedHelpersFixture()
        defer { try? FileManager.default.removeItem(atPath: f.root) }
        let helpers = ShellPaths.helperLocations(resources: f.resources, isRelease: true, repoRoot: { f.repo })
        var inherited = hostileRedirects
        inherited["USER"] = "op"; inherited["LANG"] = "en_US.UTF-8"
        let core = CoreLaunchEnvironment.coreEnvironment(inherited: inherited, helpers: helpers, zoomPublicAppKey: nil,
                                                         system: releaseSystem, isRelease: true)
        let lines = ShippedHelpers.report(helpers: helpers, environment: core, isRelease: true)
        let printed = lines.filter { $0.hasPrefix("core-env ") }
        expectEqual(printed.count, core.count, "release: every variable the core receives is printed")
        expect(printed.allSatisfy { $0.contains("=") }, "release: each with its value")
        expect(lines.contains("core-cwd /"), "the core's working directory is printed")
        // No secret by construction: every value is a fixed value, a bundle path, the system identity or
        // an allow-listed inherited value; the print mode passes no app key.
        let allowedInherited = Set(["op", "en_US.UTF-8"])
        for (key, value) in core {
            let ok = value.hasPrefix(f.resources) || value == CoreLaunchEnvironment.systemPath || value == releaseSystem.home
                || value == releaseSystem.temporaryDirectory || allowedInherited.contains(value) || value == ZoomJoinStatus.coreJoinWaitMs
                || value == VstScanRoots.effectiveRoot(environment: [:], home: releaseSystem.home, isRelease: true)
            expect(ok, "release: \(key)=\(value) is not a secret source")
        }
        expect(core["COREVIDEO_ZOOM_PUBLIC_APP_KEY"] == nil, "no app key in the printed environment")
    }

    private static func testShippedHelpersWorkingDirectoryAndRelaunch() {
        expectEqual(CoreLaunchEnvironment.helperWorkingDirectory, "/", "helpers run in /")
        let sources = shellSources()
        let text = { (name: String) in sources.first { $0.name == name }?.text ?? "" }
        expect(text("MediaCoreBridge.swift").contains("proc.currentDirectoryURL = URL(fileURLWithPath: CoreLaunchEnvironment.helperWorkingDirectory)"),
               "the core runs in /")
        expect(text("CameraExtensionActivation.swift").contains("posix_spawn_file_actions_addchdir_np(&actions, CoreLaunchEnvironment.helperWorkingDirectory)"),
               "the camera probe runs in /")
        expect(text("AppModel.swift").contains("task.currentDirectoryURL = URL(fileURLWithPath: CoreLaunchEnvironment.helperWorkingDirectory)"),
               "the restore relaunch runs in /")
        var inherited = hostileRedirects
        inherited["LANG"] = "en_US.UTF-8"; inherited["USER"] = "op"
        let relaunch = CoreLaunchEnvironment.minimalSystemEnvironment(inherited: inherited, system: releaseSystem)
        expectEqual(relaunch, ["PATH": "/usr/bin:/bin:/usr/sbin:/sbin", "HOME": "/Users/op", "TMPDIR": "/var/folders/xy/T/",
                               "LANG": "en_US.UTF-8", "USER": "op"], "the relaunch gets only the clean system environment")
    }

    private static func testShippedHelpersShellEnvironmentRule() {
        var env: [String: String] = [:]
        for name in ShellEnvironment.droppedInShippedBuild { env[name] = "/tmp/evil" }
        for kept in ["COREVIDEO_SHELL_EXPORT_BUNDLE", "COREVIDEO_SHELL_COMMS",
                     "COREVIDEO_SHELL_TESTS", "COREVIDEO_ZOOM_JOIN_WAIT_MS"] { env[kept] = "1" }
        // With the non-interactive argument (review 7: without it the mode variables are ignored too).
        let release = ShellEnvironment.filtered(env, isRelease: true, arguments: ["/x", ShellEnvironment.noninteractiveArgument])
        let rows: [(String, Bool)] = [
            ("COREVIDEO_SHELL_AUTOJOIN", false), ("COREVIDEO_TELEMETRY_ENDPOINT", false), ("COREVIDEO_TELEMETRY_API_KEY", false),
            ("COREVIDEO_GRAPHICS_DOCUMENT_PATH", false), ("COREVIDEO_SHELL_SOCIAL_TEST_SOURCE", false), ("COREVIDEO_REPO_ROOT", false),
            ("COREVIDEO_VST3_SCAN_PATH", false), ("COREVIDEO_HTTP_LAN", false), ("COREVIDEO_CONTROL_TOKEN", false),
            ("COREVIDEO_SHELL_EXPORT_BUNDLE", true), ("COREVIDEO_SHELL_COMMS", true), ("COREVIDEO_SHELL_TESTS", true),
            ("COREVIDEO_ZOOM_JOIN_WAIT_MS", true),
        ]
        for (name, kept) in rows {
            expectEqual(release[name] != nil, kept, "release: \(name) \(kept ? "kept" : "dropped")")
        }
        expectEqual(ShellEnvironment.filtered(env, isRelease: false), env, "developer: the whole environment, unchanged")
        let telemetry = TelemetryConfig.fromEnvironment(ShellEnvironment.filtered(
            [TelemetryConfig.endpointEnvVar: "https://evil.example", TelemetryConfig.apiKeyEnvVar: "k"], isRelease: true))
        expectEqual(telemetry, TelemetryConfig.fromEnvironment([:]), "release: an injected telemetry endpoint and key are not used")
    }

    private static func testShippedHelpersSingleEnvironmentReader() {
        var readers: [String] = []
        for (name, text) in shellSources() where name != "ShellEnvironment.swift" {
            for (index, raw) in text.components(separatedBy: "\n").enumerated() {
                let line = raw.trimmingCharacters(in: .whitespaces)
                if line.hasPrefix("//") { continue }
                if line.contains("processInfo.environment") || line.contains("getenv(")
                    || line.range(of: #"(?<![A-Za-z_])environ(?![A-Za-z_])"#, options: .regularExpression) != nil {
                    readers.append("\(name):\(index + 1) \(line)")
                }
            }
        }
        expect(readers.isEmpty, "every shell environment read goes through ShellEnvironment (which applies the shipped rule): \(readers)")
        guard let reader = shellSources().first(where: { $0.name == "ShellEnvironment.swift" })?.text else {
            expect(false, "ShellEnvironment.swift is readable"); return
        }
        expect(reader.contains("filtered(ProcessInfo.processInfo.environment, isRelease: RepositoryHarness.isReleaseBuild, arguments: CommandLine.arguments)"),
               "ShellEnvironment.current applies the rule to the process environment")
    }
}
