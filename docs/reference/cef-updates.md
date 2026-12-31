# CEF updates (the Windows browser host's Chromium)

The Windows browser host (`corevideo-browser-host.exe`, [browser-sources.md](browser-sources.md)) is
Chromium through CEF's binary distribution, pinned in `native/cmake/CoreVideoCef.cmake`. This page is
how that pin moves. Spec: `docs/superpowers/specs/2026-12-24-ograf-cef-design.md` §8.8.

## Rule

- **Chromium security fixes ship within 14 days.** When Chrome stable ships a fix for a Critical or High
  security bug, a CVP patch release with the matching CEF build ships within 14 days (owner 2026-12-24).
- Follow CEF's stable channel, on the branch that is pinned. CEF maintains several stable branches at
  once (on 2026-12-25 the index listed 150, 156 and 158 as stable). Take each new build on the pinned
  branch. Move to a newer branch on purpose, as its own change with the full gate below, and before CEF
  stops publishing the pinned one.
- en-US locale only (owner 2026-12-25). `--disable-component-update` stays (the spike measured a 45–90 ms
  UI-thread stall without it); never `--disable-frame-rate-limit`.

Where to look: the CEF builds index (`https://cef-builds.spotifycdn.com/index.html`, Windows 64-bit,
**Standard Distribution**) and the Chrome Releases blog for the security severity of each Chrome
stable update.

## Pinned now

| | |
|---|---|
| Version | `158.0.7+g8900448+chromium-158.0.8127.108` (stable, 2026-12-03; newest stable branch on 2026-12-30, 160 was beta) |
| Archive | `cef_binary_<version>_windows64.tar.bz2` (from 158 the Standard Distribution is `.tar.bz2`), SHA-256 `8053a019ecee15f7c0bb45bdd5d9a9b2176409fec18b47ce5679181f0ef92e53`, SHA-1 `b6d85537648a55226a158301d9f9668d3fd027fc` |
| Was | `150.0.26+g3457369+chromium-150.0.7871.323`, measured by `docs/qa/2026-12-cef-osr-spike.md` (Program-clock gate passed, owner 2026-12-25); moved to 158 for v1.6.1 (owner ruling 2026-12-30) |

## Bumping the pin

1. **Pin.** In `native/cmake/CoreVideoCef.cmake` change `COREVIDEO_CEF_VERSION`, `COREVIDEO_CEF_SHA256`
   (the CDN's `.sha256` beside the archive; check it against the archive you downloaded) and
   `COREVIDEO_CEF_URL` (`+` is `%2B` in the URL). CMake refuses an archive whose `cef_version.h` is not
   the pinned version.
2. **CI cache.** Nothing to edit: `.github/workflows/ci.yml` reads the three values from that file, names
   the cached archive by the URL's extension (`.tar.xz` or `.tar.bz2`) and keys the cache on
   `cef-windows64-<version>-<sha256>`. A new pin downloads once, then hits the cache.
3. **Notices.** From the new archive, copy `LICENSE.txt` to `docs/alpha-third-party-inputs/cef-LICENSE.txt`
   and `CREDITS.html` to `docs/alpha-third-party-inputs/chromium-credits.html`, verbatim. Update the
   version and SHA-256 in the CEF row of `docs/alpha-third-party-inventory.md` and the table above.
4. **Runtime set.** The packaged runtime is whatever the build stages in `native/build-dev/cef-runtime`
   (CEF's own `CEF_BINARY_FILES` and `CEF_RESOURCE_FILES`, en-US only), so a new or renamed runtime file
   needs no edit in `scripts/package-alpha.ps1`. If CEF drops one of the files `Test-AlphaPackage.ps1`
   requires, change that list in the same PR and say why.
5. **Build.** `npm run build:native-dev` (offline: put `COREVIDEO_CEF_ARCHIVE:FILEPATH=<archive>` in
   `native/build-dev/CMakeCache.txt` before the first configure, or pass `-DCOREVIDEO_CEF_ARCHIVE=` to
   CMake). Then `native\build-dev\corevideo-browser-host.exe --version` prints `cef <new version>`.
6. **Host self-test** with the sandbox on, every mode:
   `scripts/qa/browser-host-selftest.ps1` (default), `-StaticPage`, `-LatePaint`, `-DeviceRemoved`,
   `-QuitAtStartup`. Each must print `SELFTEST PASS`.
7. **Sandbox and folder permission.** While a host runs, list its subprocesses' `--type` and
   `--service-sandbox-type`. With CEF 150 and 158 (checked 2026-12-30) none runs in a less-privileged AppContainer (LPAC): the network
   service is `none`, storage is `service`, renderer and GPU use restricted tokens, so the per-user
   install folder (`%LOCALAPPDATA%\Programs\CoreVideoPro\<release>`, which grants no application
   packages) works without CEF's `SET_LPAC_ACLS` grant. The installer grants it anyway
   (`icacls <install dir> /grant *S-1-15-2-2:(OI)(CI)(RX)`, `scripts/alpha/installer.nsi`). If a new
   build starts an LPAC process (for example the network service sandbox), run the self-test from a folder
   that has the grant and from one that has not, and record which works. A dev build folder needs the
   same grant then.
8. **60 fps gate.** Rerun the HTML 60 fps delivery gate (spec §9.1; plan
   `docs/superpowers/plans/2026-12-24-cef-browser-host-lane1.md` Task 8 rig runs A and C) and, once the
   OGraf renderer ships, the OGraf conformance set (§9.2). Both pass before release.
9. **Package.** Cut a test package (`scripts/package-alpha.ps1`, `scripts/package-alpha-installer.ps1`,
   `scripts/alpha/Test-AlphaPackage.ps1`). `package-alpha.ps1` runs the packaged host's `--version`
   against the pin. Run the self-test against the unpacked package's `corevideo-browser-host.exe`
   (`-HostPath`). Record the installer and installed sizes in `docs/release-evidence.md`.
10. Ship it in a patch release; the release notes name the Chrome version and the security fixes.

## In the package

- `scripts/package-alpha.ps1` copies `corevideo-browser-host.exe` (CEF's `bootstrapc.exe`),
  `corevideo-browser-host.dll` and every file of the build's `cef-runtime` folder into the app root
  (`locales/en-US.pak` keeps its folder), runs the packaged host's `--version`, and writes
  `corevideo-cef-runtime.json` (version, archive SHA-256, file list).
- `scripts/alpha/Test-AlphaPackage.ps1` checks that file against the pin, checks every listed file is in
  the archive, requires CEF's core files (`libcef.dll`, `chrome_elf.dll`, `icudtl.dat`,
  `v8_context_snapshot.bin`, the `.pak` files, `d3dcompiler_47.dll`; from 158 ANGLE is inside `libcef.dll`,
  so `libEGL.dll` and `libGLESv2.dll` are gone) and the CEF and Chromium
  notices, and refuses any locale but en-US.
- The installer installs and uninstalls whatever the archive holds (`install-files.nsh` /
  `uninstall-files.nsh` are generated from it), then grants the sandbox folder permission (step 7 above).
  `scripts/alpha/Test-AlphaInstaller.ps1` asserts that grant on the installed folder
  (`SandboxFolderAcl.psm1`, unit-tested by `Test-SandboxFolderAcl.ps1` in CI).
- **WebView2 files that remain** are vendor runtime pieces CVP never calls: the Windows App SDK WinUI
  dependency (`Microsoft.Web.WebView2.Core.dll`, `Microsoft.Web.WebView2.Core.Projection.dll`,
  `WebView2Loader.dll`, with their notices) and the Zoom SDK's own `WebView2Loader.dll` and
  `zWebview2Agent.exe` under `zoom-runtime/windows/x64/bin/`. `Test-AlphaPackage.ps1` allows exactly
  those paths and fails on any other WebView2 file, inside `zoom-runtime/` too. The source-side guard is the WinUI test `NoWebView2OnWindows`.

## Code signing

CVP ships the **Standard Distribution** (unsigned CEF binaries). The `_signed` distribution on the
index is for CEF's separately downloaded shared installation: it carries CEF's distribution
certificate and catalog. CEF's code-signing guide says an app that uses the bootstrap layout signs the
bootstrap executable (`corevideo-browser-host.exe`), its adjacent `chrome_elf.dll` and the client DLL
(`corevideo-browser-host.dll`) with **its own** identity, all with the same certificate. CVP releases
are unsigned today (`build-manifest.json` `signed: false`). When CVP gets a Windows signing identity,
the release pipeline signs those three, and the other CEF DLLs, with it (signtool `/fd SHA256` with an
RFC 3161 timestamp). Do not switch to `_signed` for that (decision 2026-12-26, OGraf lane 1 Task 7).

## Crash reports

CEF's crash reporter (crashpad) runs only when a `crash_reporter.cfg` sits beside the executable. CVP
ships none, so CEF writes no crashpad dumps. A host that dies reports its exit code through the core
(`src/modules/BrowserHostExitMessage.h`) and is restarted by its supervision. `CrashDumpScanner` still
lists `corevideo-browser-host.exe` for any WER LocalDumps the machine has. The installer's LocalDumps
keys cover the shell, the core and the Zoom engine only: a full dump of every CEF subprocess (they share
the executable's name) would be hundreds of MB each.
