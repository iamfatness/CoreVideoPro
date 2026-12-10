#!/bin/bash
# Wrap the SwiftUI shell as CoreVideo Pro.app (LaunchServices launch = proper
# key-window/keyboard routing + TCC usage strings). Ad-hoc signed by default.
#
# COREVIDEO_SIGN_IDENTITY="Developer ID Application: ..." (opt-in) signs with
# that identity instead: hardened runtime + timestamp + per-binary entitlements,
# nested code deepest-first. A stable identity stops TCC/Keychain re-prompting
# after every rebuild. Unset = ad-hoc, exactly as before (CI relies on this).
# Notarization: --notarize <keychain-profile> (needs the env var set), e.g.
# --notarize "CoreVideo Pro" (CoreVideo Pro's own profile; "CoreVideo Plugin" is the OBS plugin's).
# Release builds use scripts/release-macos.sh, which drives this script.
#
# Inputs (env, all optional; defaults are the dev build trees):
#   COREVIDEO_SHELL_BIN        shell executable   (mac-shell/.build/release/CoreVideoProShell)
#   COREVIDEO_CAMERA_EXT_BIN   camera extension executable (mac-shell/.build/release/CoreVideoProCamera)
#   COREVIDEO_APP_PROFILE      Developer ID profile for the app
#                              (~/Library/Developer/CoreVideoPro/profiles/CoreVideo_Pro_macOS_Developer_ID.provisionprofile)
#   COREVIDEO_CAMERA_PROFILE   Developer ID profile for the camera extension
#                              (~/Library/Developer/CoreVideoPro/profiles/CoreVideo_Pro_Camera_Extension_Developer_ID.provisionprofile)
#                              Both profiles are REQUIRED for a Developer ID build and are
#                              never committed. Ad-hoc builds use neither.
#   COREVIDEO_CORE_BUILD_DIR   holds corevideo-native + corevideo-plugin-host (native/build-metal)
#   COREVIDEO_ENGINE_APP       corevideo-zoom-engine.app (native/build-engine/...)
#   COREVIDEO_BUILD_NUMBER     CFBundleVersion (default: git commit count)
#   COREVIDEO_APP_OUT          where to assemble the .app (mac-shell/.build/CoreVideo Pro.app);
#                              release-macos.sh points this into its own work dir so a
#                              release never overwrites the developer's dev bundle
#   COREVIDEO_FFMPEG_BUILT_DIR output dir of scripts/build-macos-ffmpeg.sh (holds bin/ffmpeg
#                              and notices/ffmpeg/); its ffmpeg ships at Contents/Resources/ffmpeg,
#                              where the core finds it first (PosixExecutableLocator.h)
#   COREVIDEO_REQUIRE_HELPERS=1  a missing core/engine/plugin-host/child-guard/ffmpeg is fatal
#                              (release); unset = skip it, as dev runs always did.
#
# Camera extension (roadmap M9.2): the CoreMediaIO system extension rides at
# Contents/Library/SystemExtensions/us.iamfatness.corevideopro.shell.camera.systemextension
# with CFBundleVersion = CFBundleShortVersionString = CameraConstants.extensionVersion
# (its OWN version, never the app's build number: macOS replaces the installed
# extension whenever it changes, and a replacement can need a restart; see
# scripts/camera-extension-version.sh). scripts/check-macos-camera-extension.sh
# checks the result. Ad-hoc: macos-camera-extension-adhoc.entitlements and the
# shell on macos-shell.entitlements (no restricted entitlement anywhere: AMFI
# kills a binary signed with one and no profile). Developer ID: both profiles
# embedded, the extension on macos-camera-extension.entitlements and the shell
# on macos-shell-sysext.entitlements.
#
# Versioning: CFBundleShortVersionString = scripts/macos-version.sh
# (COREVIDEO_RELEASE_VERSION, else package.json "version"); CFBundleVersion =
# monotonically increasing build number.
set -euo pipefail
cd "$(dirname "$0")/.."
NOTARIZE_PROFILE=""
while [ $# -gt 0 ]; do
    case "$1" in
        --notarize) NOTARIZE_PROFILE="${2:?--notarize needs a keychain profile}"; shift 2 ;;
        *) echo "error: unknown argument '$1'" >&2; exit 2 ;;
    esac
done
SIGN_ID="${COREVIDEO_SIGN_IDENTITY:--}"
REQUIRE_HELPERS="${COREVIDEO_REQUIRE_HELPERS:-0}"
if [ -n "$NOTARIZE_PROFILE" ] && [ "$SIGN_ID" = "-" ]; then
    echo "error: --notarize needs COREVIDEO_SIGN_IDENTITY (Apple rejects ad-hoc)" >&2
    exit 2
fi
. scripts/macos-sign-lib.sh
# notarytool and stapler: pinned, never taken from the environment (see the
# tool table in release-macos.sh). Only the release scripts' own test may
# swap in a fake, with the same pair of variables release-macos.sh accepts.
XCRUN=/usr/bin/xcrun
if [ -n "${COREVIDEO_RELEASE_TEST_TOOLS_DIR:-}" ] || [ -n "${COREVIDEO_RELEASE_TEST_OUTPUT_DIR:-}" ]; then
    [ -n "${COREVIDEO_RELEASE_TEST_TOOLS_DIR:-}" ] && [ -n "${COREVIDEO_RELEASE_TEST_OUTPUT_DIR:-}" ] || {
        echo "error: COREVIDEO_RELEASE_TEST_TOOLS_DIR and COREVIDEO_RELEASE_TEST_OUTPUT_DIR are only for scripts/tests/test-macos-notarize-lib.sh, and only together; unset them" >&2
        exit 2; }
    [ ! -e "$COREVIDEO_RELEASE_TEST_TOOLS_DIR/xcrun" ] || XCRUN="$COREVIDEO_RELEASE_TEST_TOOLS_DIR/xcrun"
    echo "==== TEST RUN: notarytool and stapler are the fake at $XCRUN; nothing this run makes is notarized ====" >&2
fi
. scripts/macos-notarize-lib.sh
APP="${COREVIDEO_APP_OUT:-mac-shell/.build/CoreVideo Pro.app}"
mkdir -p "$(dirname "$APP")"
BIN="${COREVIDEO_SHELL_BIN:-mac-shell/.build/release/CoreVideoProShell}"
CORE_DIR="${COREVIDEO_CORE_BUILD_DIR:-native/build-metal}"
ENGINE_SRC="${COREVIDEO_ENGINE_APP:-native/build-engine/corevideo-zoom-engine.app}"
CAMERA_BIN="${COREVIDEO_CAMERA_EXT_BIN:-mac-shell/.build/release/CoreVideoProCamera}"
APP_PROFILE="${COREVIDEO_APP_PROFILE:-$HOME/Library/Developer/CoreVideoPro/profiles/CoreVideo_Pro_macOS_Developer_ID.provisionprofile}"
CAMERA_PROFILE="${COREVIDEO_CAMERA_PROFILE:-$HOME/Library/Developer/CoreVideoPro/profiles/CoreVideo_Pro_Camera_Extension_Developer_ID.provisionprofile}"
EXT_ID="us.iamfatness.corevideopro.shell.camera"
[ -x "$BIN" ] || { echo "build the shell first (swift build -c release)"; exit 2; }
[ -x "$CAMERA_BIN" ] || { echo "error: no camera extension at $CAMERA_BIN (swift build -c release builds it)" >&2; exit 2; }
# Release-grade signing (a real identity, or notarization) signs ONLY a shell built in the shipped
# configuration: one code path, scripts/build-macos-shell-release-config.sh (release-macos.sh builds with
# it). A developer build has the repository harness live and build paths embedded, so it is refused here,
# before any profile check or signature. Its assembled bundle then always goes through the build-path
# gate before signing. Ad-hoc bundles stay a developer convenience and say so.
# The gate is FIXED (scripts/check-macos-no-build-paths.sh): no environment variable can replace it or turn
# it off. COREVIDEO_PRE_SIGN_GATE used to, so it is refused outright rather than silently ignored. Tests
# only: for ad-hoc builds without notarization, COREVIDEO_TEST_PRE_SIGN_GATE names a stand-in gate.
# COREVIDEO_SCRIPT_TEST_MARKER
# names a file whose whole content is "corevideo-script-test"; set without that marker it is refused.
if [ -n "${COREVIDEO_PRE_SIGN_GATE:-}" ]; then
    echo "error: COREVIDEO_PRE_SIGN_GATE is no longer read: the pre-sign gate is always scripts/check-macos-no-build-paths.sh; unset it" >&2
    exit 2
fi
TEST_GATE=""
if [ -n "${COREVIDEO_TEST_PRE_SIGN_GATE:-}" ]; then
    if [ "$SIGN_ID" != "-" ] || [ -n "$NOTARIZE_PROFILE" ]; then
        echo "error: the pre-sign test-only override is only available for ad-hoc builds without notarization" >&2
        exit 2
    fi
    marker="${COREVIDEO_SCRIPT_TEST_MARKER:-}"
    if [ -z "$marker" ] || [ ! -f "$marker" ] || [ "$(cat "$marker")" != "corevideo-script-test" ]; then
        echo "error: COREVIDEO_TEST_PRE_SIGN_GATE is a test-only override and its test marker is not set; refusing" >&2
        exit 2
    fi
    TEST_GATE="$COREVIDEO_TEST_PRE_SIGN_GATE"
fi
PRE_SIGN_GATE="$TEST_GATE"
if [ "$SIGN_ID" != "-" ] || [ -n "$NOTARIZE_PROFILE" ]; then
    # The shell AND the media core must be shipped builds: a shipped shell around a developer core is
    # refused here, before any profile check, network call or signature.
    GUARD_ARG=()
    [ -f "$CORE_DIR/corevideo-child-guard" ] && GUARD_ARG=(--guard "$CORE_DIR/corevideo-child-guard")
    scripts/build-macos-shell-release-config.sh --verify-only "$BIN" --core "$CORE_DIR/corevideo-native" ${GUARD_ARG[@]+"${GUARD_ARG[@]}"} || {
        echo "error: refusing to sign: the shell ($BIN) and the media core ($CORE_DIR/corevideo-native) must both be shipped builds (see above)." >&2
        echo "       Build the shell with scripts/build-macos-shell-release-config.sh and the core in the shipped configuration (scripts/release-macos.sh sets COREVIDEO_SHIPPED_BUILD), or use scripts/release-macos.sh" >&2
        exit 2
    }
    PRE_SIGN_GATE="scripts/check-macos-no-build-paths.sh"
else
    echo "note: ad-hoc developer bundle of $BIN; not a release build (scripts/release-macos.sh makes releases)"
fi
# After the shipped-configuration guard (a developer build is refused before any network call):
if [ -n "$NOTARIZE_PROFILE" ]; then
    # Before anything is assembled or signed: a missing profile, a locked
    # keychain, an unaccepted Apple agreement or no network stop here.
    PROFILE="$NOTARIZE_PROFILE"
    notary_preflight || { echo "error: the notary check failed (see above); nothing was built" >&2; exit 1; }
fi
if [ "$SIGN_ID" != "-" ]; then
    # A Developer ID build without its profiles would sign restricted
    # entitlements nothing authorizes: AMFI kills the app at launch.
    for p in "COREVIDEO_APP_PROFILE|$APP_PROFILE" "COREVIDEO_CAMERA_PROFILE|$CAMERA_PROFILE"; do
        [ -f "${p#*|}" ] || {
            echo "error: Developer ID signing needs both provisioning profiles (COREVIDEO_APP_PROFILE, COREVIDEO_CAMERA_PROFILE); ${p%%|*} -> ${p#*|} does not exist" >&2
            exit 2
        }
    done
    verify_profile "$APP_PROFILE" "42394L3353.us.iamfatness.corevideopro.shell" 0 || exit 2
    verify_profile "$CAMERA_PROFILE" "42394L3353.$EXT_ID" 0 || exit 2
fi
VERSION="$(scripts/macos-version.sh)"
# The app's minimum macOS: the one source (the camera extension's hashed block
# below keeps its own literal on purpose; scripts/tests/test-macos-min-version.sh
# pins the two equal).
MIN_OS="$(scripts/macos-min-version.sh)"
BUILD_NUMBER="${COREVIDEO_BUILD_NUMBER:-$(git rev-list --count HEAD 2>/dev/null || echo 0)}"
case "$BUILD_NUMBER" in ''|*[!0-9]*) echo "error: build number '$BUILD_NUMBER' is not an integer" >&2; exit 2 ;; esac
EXT_VERSION="$(scripts/camera-extension-version.sh version)" \
    || { echo "error: no CameraConstants.extensionVersion" >&2; exit 2; }

# Every helper the app resolves from Contents/Resources (ShellPaths.resolve in
# AppModel.swift). Missing one in a release silently degrades a feature
# (no core = no app; no engine = no Zoom; no plugin host = VST "absent").
need_helper() {  # need_helper <path> <what>
    if [ ! -e "$1" ]; then
        if [ "$REQUIRE_HELPERS" = "1" ]; then
            echo "error: missing $2 at $1 (COREVIDEO_REQUIRE_HELPERS=1)" >&2; exit 2
        fi
        echo "warning: no $2 at $1; the bundle will not include it" >&2
        return 1
    fi
}
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS"
cp "$BIN" "$APP/Contents/MacOS/CoreVideoProShell"
cat > "$APP/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleExecutable</key><string>CoreVideoProShell</string>
    <key>CFBundleIdentifier</key><string>us.iamfatness.corevideopro.shell</string>
    <key>CFBundleName</key><string>CoreVideo Pro</string>
    <key>CFBundlePackageType</key><string>APPL</string>
    <key>CFBundleShortVersionString</key><string>$VERSION</string>
    <key>CFBundleVersion</key><string>$BUILD_NUMBER</string>
    <key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
    <key>CFBundleDevelopmentRegion</key><string>en</string>
    <key>ATSApplicationFontsPath</key><string>Fonts</string>
    <key>CFBundleIconFile</key><string>AppIcon</string>
    <key>CFBundleURLTypes</key>
    <array><dict>
      <key>CFBundleURLName</key><string>us.iamfatness.corevideopro.oauth</string>
      <key>CFBundleURLSchemes</key><array><string>corevideo</string><string>corevideopro</string></array>
    </dict></array>
    <key>LSMinimumSystemVersion</key><string>$MIN_OS</string>
    <key>NSHighResolutionCapable</key><true/>
    <key>NSCameraUsageDescription</key><string>CoreVideo Pro captures cameras as production sources.</string>
    <key>NSMicrophoneUsageDescription</key><string>CoreVideo Pro captures audio inputs for the production mix.</string>
    <key>NSLocalNetworkUsageDescription</key><string>CoreVideo Pro connects to local production sources and services you configure.</string>
    <key>NSAppTransportSecurity</key>
    <dict><key>NSAllowsLocalNetworking</key><true/></dict>
    <key>NSRemovableVolumesUsageDescription</key><string>CoreVideo Pro saves recordings to the folder you choose, including external drives.</string>
</dict>
</plist>
PLIST
# Self-contained: core + engine ride in Resources so the .app runs anywhere
# on this machine without the repo checkout (ShellPaths prefers Resources).
mkdir -p "$APP/Contents/Resources"
# Brand fonts (design handoff non-negotiable: Space Grotesk + IBM Plex Mono)
mkdir -p "$APP/Contents/Resources/Fonts"
cp mac-shell/Resources/Fonts/*.ttf "$APP/Contents/Resources/Fonts/"
# Graphics fonts the CORE registers at runtime (process scope) for template
# graphics: Selawik for Segoe UI (owner decision 2026-11-21), shipped with its
# SIL OFL 1.1 text. They sit beside corevideo-native (GraphicsFonts/ next to the
# executable is the core's lookup), NOT in Fonts/, which ATSApplicationFontsPath
# registers for the shell's own UI. Resources only: sealed by the app signature
# below, no code to sign. Provenance: native/resources/graphics-fonts/SOURCE.md.
mkdir -p "$APP/Contents/Resources/GraphicsFonts"
cp native/resources/graphics-fonts/*.ttf native/resources/graphics-fonts/OFL.txt \
   "$APP/Contents/Resources/GraphicsFonts/"
# Built-in graphics style packs (packs/<id>/: templates, palettes, OFL fonts with
# OFL.txt, PNG assets). Data only, sealed by the app signature. The shell names
# this folder in COREVIDEO_GRAPHICS_PACKS_DIR for the pkg-installed core.
rm -rf "$APP/Contents/Resources/packs"
cp -R native/resources/graphics-packs "$APP/Contents/Resources/packs"
# App icon (regenerate with scripts/make-app-icon.swift + iconutil)
cp mac-shell/Resources/AppIcon.icns "$APP/Contents/Resources/" 2>/dev/null || true
if need_helper "$CORE_DIR/corevideo-native" "media core"; then
  cp "$CORE_DIR/corevideo-native" "$APP/Contents/Resources/"
fi
# VST3 scan host: the core finds it ONLY via COREVIDEO_PLUGIN_HOST_PATH, which
# the shell sets from Resources (AppModel.swift, ShellPaths.pluginHostPath).
if need_helper "$CORE_DIR/corevideo-plugin-host" "VST3 plugin host"; then
  cp "$CORE_DIR/corevideo-plugin-host" "$APP/Contents/Resources/"
fi
# Streaming (mac streaming Phase 2, F1 + P1): the core runs ffmpeg under
# corevideo-child-guard, both resolved beside the core in Resources. Without
# the guard a killed core leaves ffmpeg running; without ffmpeg nothing streams
# on a Mac that has no Homebrew.
if need_helper "$CORE_DIR/corevideo-child-guard" "ffmpeg child guard"; then
  # Never the TEST guard (its --require-requirement seam), ad-hoc or not.
  scripts/build-macos-shell-release-config.sh --check-guard "$CORE_DIR/corevideo-child-guard" || exit 2
  cp "$CORE_DIR/corevideo-child-guard" "$APP/Contents/Resources/"
fi
FFMPEG_BUILT="${COREVIDEO_FFMPEG_BUILT_DIR:-}"
if need_helper "${FFMPEG_BUILT:-<COREVIDEO_FFMPEG_BUILT_DIR unset>}/bin/ffmpeg" "bundled LGPL ffmpeg (scripts/build-macos-ffmpeg.sh)"; then
  cp "$FFMPEG_BUILT/bin/ffmpeg" "$APP/Contents/Resources/ffmpeg"
  # Licence texts + provenance travel with the binary (LGPL notice obligation).
  mkdir -p "$APP/Contents/Resources/notices"
  cp -R "$FFMPEG_BUILT/notices/ffmpeg" "$APP/Contents/Resources/notices/"
fi
# corevideo-browser-host is deliberately NOT bundled: the shell never resolves
# it and never sets COREVIDEO_BROWSER_HOST_PATH (the core's only lookup on
# macOS), and the UI states browser sources are unavailable on macOS.
if need_helper "$ENGINE_SRC" "Zoom engine app"; then
  # ditto, not cp -R: keeps the SDK frameworks' Versions/Current symlinks.
  ditto "$ENGINE_SRC" "$APP/Contents/Resources/corevideo-zoom-engine.app"
fi
# The camera extension. Its Info.plist keys are checked one by one by
# scripts/check-macos-camera-extension.sh (b); keep the two in step.
EXT="$APP/Contents/Library/SystemExtensions/$EXT_ID.systemextension"
mkdir -p "$EXT/Contents/MacOS"
cp "$CAMERA_BIN" "$EXT/Contents/MacOS/CoreVideoProCamera"
# >>> camera-extension-hashed: scripts/camera-extension-version.sh hashes the
# lines between these markers; changing them needs an extensionVersion bump.
cat > "$EXT/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleExecutable</key><string>CoreVideoProCamera</string>
    <key>CFBundleIdentifier</key><string>$EXT_ID</string>
    <key>CFBundleName</key><string>CoreVideo Pro Camera</string>
    <key>CFBundlePackageType</key><string>SYSX</string>
    <key>CFBundleShortVersionString</key><string>$EXT_VERSION</string>
    <key>CFBundleVersion</key><string>$EXT_VERSION</string>
    <key>LSMinimumSystemVersion</key><string>14.2</string>
    <key>CMIOExtension</key>
    <dict>
        <key>CMIOExtensionMachServiceName</key><string>42394L3353.$EXT_ID</string>
    </dict>
    <key>NSSystemExtensionUsageDescription</key><string>Lets CoreVideo Pro offer its Program output as a camera in Zoom, Teams, FaceTime and other apps.</string>
</dict>
</plist>
PLIST
# <<< camera-extension-hashed
# Release gate (always for a real identity or notarization; fixed, see PRE_SIGN_GATE above): the
# assembled bundle, BEFORE any signature, must embed no build-machine path. A failure stops here.
if [ -n "$PRE_SIGN_GATE" ]; then
    "$PRE_SIGN_GATE" "$APP" || { echo "error: pre-sign gate failed: $PRE_SIGN_GATE" >&2; exit 1; }
fi
if [ "$SIGN_ID" = "-" ]; then
    # Extension first: signing the app seals it, and a nested signature made
    # afterwards would break that seal.
    codesign --force --sign - \
        --entitlements scripts/macos-camera-extension-adhoc.entitlements "$EXT"
    for helper in corevideo-child-guard ffmpeg; do
        if [ -f "$APP/Contents/Resources/$helper" ]; then
            codesign --force --sign - "$APP/Contents/Resources/$helper"
        fi
    done
    codesign --force --sign - --entitlements scripts/macos-shell.entitlements "$APP"
else
    # Profiles go in before any signature: each is sealed into its bundle.
    cp "$CAMERA_PROFILE" "$EXT/Contents/embedded.provisionprofile"
    cp "$APP_PROFILE" "$APP/Contents/embedded.provisionprofile"
    # The extension first (it is nested inside the app's seal), then the
    # helpers, then the app.
    sign_one "$EXT" --entitlements scripts/macos-camera-extension.entitlements
    # Deepest first: engine SDK, engine app, core, shell main exe, then the app.
    ENG="$APP/Contents/Resources/corevideo-zoom-engine.app"
    if [ -d "$ENG" ]; then
        [ -L "$ENG/Contents/Frameworks" ] || [ ! -d "$ENG/Contents/Frameworks" ] || \
            sign_nested "$ENG/Contents/Frameworks"
        sign_one "$ENG" --entitlements scripts/macos-engine.entitlements
    fi
    # Bare executables get explicit identifiers (codesign would otherwise
    # use the file name) so TCC and notarization logs name them clearly.
    if [ -f "$APP/Contents/Resources/corevideo-native" ]; then
        sign_one "$APP/Contents/Resources/corevideo-native" \
            --identifier us.iamfatness.corevideopro.core \
            --entitlements scripts/macos-core.entitlements
    fi
    # The plugin host only walks the filesystem (no camera/mic, no foreign
    # code loaded in P1), so it gets no entitlements at all.
    if [ -f "$APP/Contents/Resources/corevideo-plugin-host" ]; then
        sign_one "$APP/Contents/Resources/corevideo-plugin-host" \
            --identifier us.iamfatness.corevideopro.plugin-host
    fi
    # ffmpeg and its guard: hardened runtime, timestamp, NO entitlements (no
    # JIT, no unsigned memory, no foreign libraries: ffmpeg is one static
    # executable linking only the OS). Signed before the app seals them.
    if [ -f "$APP/Contents/Resources/corevideo-child-guard" ]; then
        sign_one "$APP/Contents/Resources/corevideo-child-guard" \
            --identifier us.iamfatness.corevideopro.child-guard
    fi
    if [ -f "$APP/Contents/Resources/ffmpeg" ]; then
        sign_one "$APP/Contents/Resources/ffmpeg" \
            --identifier us.iamfatness.corevideopro.ffmpeg
    fi
    sign_one "$APP" --entitlements scripts/macos-shell-sysext.entitlements
    codesign --verify --deep --strict "$APP"
fi

if [ -n "$NOTARIZE_PROFILE" ]; then
    # Counted as notarized only when the notary's answer is exactly Accepted
    # (scripts/macos-notarize-lib.sh). It used to run `notarytool submit
    # --wait` and never read the status, so an Invalid answer went on to
    # staple and exit 0 whenever stapler did.
    NOTARY_WORK="$(mktemp -d "${TMPDIR:-/tmp}/cvp-notarize.XXXXXX")"
    NOTARY_LOG_DIR="$NOTARY_WORK/logs"
    SUBMIT_ZIP="$NOTARY_WORK/CoreVideoPro.zip"
    ditto -c -k --keepParent "$APP" "$SUBMIT_ZIP"
    if ! SUBMISSION="$(notarize_submit "$SUBMIT_ZIP" app)"; then
        echo "error: notarization failed; $APP is signed but NOT notarized. Do not distribute it. Notary output: $NOTARY_LOG_DIR" >&2
        exit 1
    fi
    if ! notarize_staple "$APP"; then
        echo "error: stapling failed; $APP is signed but NOT notarized on disk (submission $SUBMISSION). Do not distribute it." >&2
        exit 1
    fi
    echo "notarized: submission $SUBMISSION, stapled and validated" >&2
    rm -f "$SUBMIT_ZIP"
fi
echo "$APP"
