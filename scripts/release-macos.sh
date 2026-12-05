#!/bin/bash
# Build, sign, notarize and staple a CoreVideo Pro macOS release .pkg.
#
#   scripts/release-macos.sh [--skip-notarize]
#
# Output: dist/macos/<version>/
#   CoreVideoPro-<version>-arm64.pkg         guided installer (/Applications,
#                                            plus the core copy the virtual
#                                            camera verifies, in /Library),
#                                            signed Developer ID Installer,
#                                            notarized, stapled
#   CoreVideoPro-<version>-arm64.pkg.sha256
#   manifest.json                            version, build, git sha, identity,
#                                            notarization ids, helper inventory,
#                                            dSYM archive + per-binary UUIDs
#   ../private-symbols/<version>/CoreVideoPro-<version>-arm64-dSYMs.zip
#                                            dSYMs of the four binaries we build, for
#                                            symbolicating crash reports. A sibling of this
#                                            folder, NOT in it: symbols are not for public
#                                            release. Never inside the .pkg, never uploaded here.
#
# Steps: clean Release build of the media core (CI's mac Metal config plus the
# adapters the shipped app uses: AVF capture, ScreenCaptureKit, RTMP output),
# then the FULL native ctest on that exact build -- including the `realtime`
# label (AVF encoder/capture timing tests) that shared CI runners exclude, so
# this script is the gate that runs them; any failure stops the release. Then
# the Zoom engine (real SDK) and the SwiftUI shell, each in a dedicated
# release build dir so dev trees are never touched; assemble + Developer ID
# sign the .app (make-macos-shell-bundle.sh) inside the temp work dir, so the
# dev bundle at mac-shell/.build/CoreVideo Pro.app is never touched; notarize the app (zip) and
# staple; build the .pkg (scripts/make-macos-pkg.sh), notarize and staple it;
# verify; write dist/. The .pkg is the ONLY macOS installer (owner, 2026-11-15):
# the virtual camera needs the core copy only the pkg installs, so a DMG
# drag-install would ship a camera that refuses every frame.
#
# Environment:
#   COREVIDEO_SIGN_IDENTITY   default "Developer ID Application: John Wallace (42394L3353)"
#   COREVIDEO_PKG_SIGN_IDENTITY  default "Developer ID Installer: John Wallace (42394L3353)"
#                             (the .pkg needs this, NOT the Application certificate)
#   COREVIDEO_NOTARY_PROFILE  notarytool keychain profile, default "CoreVideo Pro"
#   COREVIDEO_APP_PROFILE     Developer ID provisioning profile for the app
#   COREVIDEO_CAMERA_PROFILE  ... for the camera extension (defaults under
#                             ~/Library/Developer/CoreVideoPro/profiles/). Both
#                             are verified BEFORE the build; the release FAILS if
#                             the signing certificate expires within 14 days and
#                             warns within 60.
#                             (one-time: xcrun notarytool store-credentials "CoreVideo Pro"
#                             --team-id 42394L3353; "CoreVideo Plugin" is the OBS plugin's)
#   ZOOM_SDK_DIR              Zoom macOS SDK dir holding ZoomSDK.framework
#                             (default ~/Downloads/zoom-sdk-macos-7.1.5.84750/ZoomSDK)
#   COREVIDEO_RELEASE_VERSION X.Y.Z of this Mac release (default: package.json
#                             "version", which follows the Windows line)
#   COREVIDEO_BUILD_NUMBER    CFBundleVersion (default: git commit count)
#   COREVIDEO_ALLOW_DIRTY=1   build from a dirty tree (recorded in the manifest)
#
# --skip-notarize builds and signs everything but submits nothing to Apple
# (rehearsal). Its output can never be mistaken for, or overwrite, a release:
#   dist/macos/<version>-UNNOTARIZED/CoreVideoPro-<version>-arm64-UNNOTARIZED.pkg
#
# Everything is built in a temp dir and moved into dist/ only after every
# verification passed, so a failed run never leaves a plausible .pkg behind
# (and never removes the previous good output).
#
# Runtime note (mac streaming Phase 2, owner decision 2026-11-18): the release
# BUNDLES an LGPL ffmpeg it builds from pinned sources
# (scripts/build-macos-ffmpeg.sh + scripts/macos-ffmpeg.lock; cached by hash, so
# only a pin or script change rebuilds, about 80 s) at Contents/Resources/ffmpeg,
# with its licences and provenance in Contents/Resources/notices/ffmpeg/, and
# corevideo-child-guard beside it so no ffmpeg outlives a killed core. The core
# resolves ffmpeg from its own directory before PATH and Homebrew
# (native/src/modules/PosixExecutableLocator.h, resolveFfmpeg), so streaming
# (RTMP/RTMPS, SRT, HLS: one sender, three profiles, all in
# COREVIDEO_WITH_RTMP_OUTPUT) needs no Homebrew. The bundled copy is re-audited
# inside the signed app (LGPL, no gpl/nonfree, system libraries only).
set -euo pipefail
cd "$(dirname "$0")/.."
ROOT="$(pwd)"

NOTARIZE=1
while [ $# -gt 0 ]; do
    case "$1" in
        --skip-notarize) NOTARIZE=0; shift ;;
        # --skip-dmg: accepted and ignored; there is no DMG any more.
        --skip-dmg) shift ;;
        -h|--help) sed -n '2,52p' "$0"; exit 0 ;;
        *) echo "error: unknown argument '$1'" >&2; exit 2 ;;
    esac
done

SIGN_ID="${COREVIDEO_SIGN_IDENTITY:-Developer ID Application: John Wallace (42394L3353)}"
PROFILE="${COREVIDEO_NOTARY_PROFILE:-CoreVideo Pro}"
# The .pkg is signed with the Developer ID INSTALLER certificate, a different
# certificate from the Application one above.
PKG_SIGN_ID="${COREVIDEO_PKG_SIGN_IDENTITY:-Developer ID Installer: John Wallace (42394L3353)}"
ZOOM_SDK="${ZOOM_SDK_DIR:-$HOME/Downloads/zoom-sdk-macos-7.1.5.84750/ZoomSDK}"
export PATH="$HOME/Library/Python/3.9/bin:$PATH"   # pip-installed cmake/ninja

log() { printf '\n==> %s\n' "$*"; }
die() { echo "error: $*" >&2; exit 1; }

# ── Apple tools, by absolute path: the one table ────────────────────────────
# Every signing, packaging and verification tool this release runs, its own
# checks included (spctl's "is it really notarized" above all), comes from
# here, never from whatever is first on PATH. The same paths are put first on
# PATH (a private directory of links) so the scripts this one drives use them
# too. Name|absolute path; XCRUN is how notarytool and stapler are reached.
TOOL_TABLE="codesign|/usr/bin/codesign
spctl|/usr/sbin/spctl
pkgutil|/usr/sbin/pkgutil
pkgbuild|/usr/bin/pkgbuild
productbuild|/usr/bin/productbuild
security|/usr/bin/security
ditto|/usr/bin/ditto
lipo|/usr/bin/lipo
lsbom|/usr/bin/lsbom
vtool|/usr/bin/vtool
hdiutil|/usr/bin/hdiutil
stapler|/usr/bin/stapler
xcrun|/usr/bin/xcrun"
# The release script's own test (scripts/tests/test-macos-notarize-lib.sh)
# may swap in fake tools, and only together with a test output directory: a
# test run writes there and NEVER to dist/, and its manifest says testRun.
TEST_TOOLS="${COREVIDEO_RELEASE_TEST_TOOLS_DIR:-}"
TEST_OUTPUT="${COREVIDEO_RELEASE_TEST_OUTPUT_DIR:-}"
TEST_RUN=0
if [ -n "$TEST_TOOLS" ] || [ -n "$TEST_OUTPUT" ]; then
    [ -n "$TEST_TOOLS" ] && [ -n "$TEST_OUTPUT" ] \
        || die "COREVIDEO_RELEASE_TEST_TOOLS_DIR and COREVIDEO_RELEASE_TEST_OUTPUT_DIR are only for scripts/tests/test-macos-notarize-lib.sh, and only together; unset them for a real release"
    case "$TEST_OUTPUT" in /*) ;; *) die "COREVIDEO_RELEASE_TEST_OUTPUT_DIR must be an absolute path" ;; esac
    case "$TEST_OUTPUT/" in "$ROOT/dist/"*) die "COREVIDEO_RELEASE_TEST_OUTPUT_DIR must not be inside dist/" ;; esac
    TEST_RUN=1
fi
TOOL_SHIM="$(mktemp -d "${TMPDIR:-/tmp}/cvp-release-tools.XXXXXX")"
trap 'rm -rf "$TOOL_SHIM"' EXIT
while IFS='|' read -r tname tpath; do
    [ -n "$tname" ] || continue
    if [ "$TEST_RUN" = 1 ] && [ -e "$TEST_TOOLS/$tname" ]; then tpath="$TEST_TOOLS/$tname"; fi
    [ -x "$tpath" ] || die "missing tool: $tname (expected at $tpath)"
    ln -s "$tpath" "$TOOL_SHIM/$tname"
    case "$tname" in
        codesign) CODESIGN="$tpath" ;;   spctl) SPCTL="$tpath" ;;
        pkgutil) PKGUTIL="$tpath" ;;     security) SECURITY="$tpath" ;;
        ditto) DITTO="$tpath" ;;         lipo) LIPO="$tpath" ;;
        hdiutil) HDIUTIL="$tpath" ;;     xcrun) XCRUN="$tpath" ;;
    esac
done <<<"$TOOL_TABLE"
export PATH="$TOOL_SHIM:$PATH"
if [ "$TEST_RUN" = 1 ]; then
    echo "==== TEST RUN: fake Apple tools from $TEST_TOOLS; output goes to $TEST_OUTPUT, never dist/; nothing this run makes is signed or notarized ====" >&2
fi

# ── Preflight: everything knowable before a 20-minute build ─────────────────
[ "$(uname -m)" = "arm64" ] || die "Apple Silicon only (policy); this host is $(uname -m)"
for tool in cmake ninja swift node shasum perl curl make; do
    command -v "$tool" >/dev/null || die "missing tool: $tool"
done
# Never `cmd | grep -q` under pipefail: grep -q exits on the first match and
# the producer's SIGPIPE turns a hit into a failure. Capture, then match.
IDENTITIES="$("$SECURITY" find-identity -v -p codesigning)"
grep -qF "\"$SIGN_ID\"" <<<"$IDENTITIES" || die "signing identity not in keychain: $SIGN_ID"
case "$PKG_SIGN_ID" in *"Developer ID Installer"*) ;; *) die "COREVIDEO_PKG_SIGN_IDENTITY must be a \"Developer ID Installer\" identity, got: $PKG_SIGN_ID" ;; esac
# -p basic: installer certs are not code-signing identities, so the
# `-p codesigning` list above never shows them.
PKG_IDENTITIES="$("$SECURITY" find-identity -v)"
grep -qF "\"$PKG_SIGN_ID\"" <<<"$PKG_IDENTITIES" \
    || die "installer signing identity not in keychain: $PKG_SIGN_ID (the .pkg needs the Developer ID Installer certificate, not the Application one)"
# The Apple tools are pinned in TOOL_TABLE above; the dSYM tools come from the toolchain.
for tool in dsymutil dwarfdump; do
    command -v "$tool" >/dev/null || die "missing tool: $tool"
done
# Provisioning profiles + certificate lifetime, before a 20-minute build (a
# mismatched profile does not fail codesign; it fails activation silently).
# verify_profile checks the profile's app id, team, expiry, the signing
# certificate's expiry and that certificate's membership in the profile.
. scripts/macos-sign-lib.sh
. scripts/macos-dsym-lib.sh
# The release build embeds no absolute build path: -ffile-prefix-map for C/C++/ObjC here; the shell's
# Swift flags live in ONE place, scripts/build-macos-shell-release-config.sh, which builds it below.
case "$ROOT$HOME" in *" "*) die "a space in the repository or home path breaks the prefix-map flags" ;; esac
CC_REMAP=""
while IFS= read -r pair; do CC_REMAP="$CC_REMAP -ffile-prefix-map=$pair"; done < <(path_remap_pairs "$ROOT" "$HOME")
APP_PROFILE="${COREVIDEO_APP_PROFILE:-$HOME/Library/Developer/CoreVideoPro/profiles/CoreVideo_Pro_macOS_Developer_ID.provisionprofile}"
CAMERA_PROFILE="${COREVIDEO_CAMERA_PROFILE:-$HOME/Library/Developer/CoreVideoPro/profiles/CoreVideo_Pro_Camera_Extension_Developer_ID.provisionprofile}"
for pair in "COREVIDEO_APP_PROFILE|$APP_PROFILE|42394L3353.us.iamfatness.corevideopro.shell" \
            "COREVIDEO_CAMERA_PROFILE|$CAMERA_PROFILE|42394L3353.us.iamfatness.corevideopro.shell.camera"; do
    IFS='|' read -r pvar ppath pid <<<"$pair"
    [ -f "$ppath" ] || die "$pvar: provisioning profile not found at $ppath"
    verify_profile "$ppath" "$pid" 14 \
        || die "$pvar: $ppath failed verification (see above; the release fails with under 14 days of profile or signing-certificate life)"
    verify_profile "$ppath" "$pid" 60 >/dev/null 2>&1 \
        || echo "WARNING: $pvar: profile or signing certificate expires within 60 days; renew before the next release" >&2
done
[ -d "$ZOOM_SDK/ZoomSDK.framework" ] || die "no ZoomSDK.framework under ZOOM_SDK_DIR=$ZOOM_SDK"
# Notarization: a submission counts only when the notary's answer is exactly
# Accepted with a submission id; everything else stops the release with a
# sentence saying what to do (scripts/macos-notarize-lib.sh, tested by
# scripts/tests/test-macos-notarize-lib.sh with a fake xcrun).
# XCRUN (notarytool, stapler) comes from the tool table above, never from the
# environment: a fake could otherwise answer "Accepted" for anything.
. scripts/macos-notarize-lib.sh
if [ "$NOTARIZE" = "1" ]; then
    # Cheap auth probe before a 20-minute build: a missing profile, a locked
    # keychain, an unaccepted Apple agreement or no network all stop here.
    notary_preflight \
        || die "the notary check failed (see above); nothing was built. The keychain profile is created once with: xcrun notarytool store-credentials \"$PROFILE\" --team-id 42394L3353"
fi
# The camera extension's own version must move with its sources: an
# unbumped change would ship a different extension under the installed
# version (never replaced), a needless bump forces every user through a swap.
# --profile: a renewed camera provisioning profile is a new extension bundle
# too, so it needs a bump like any source change.
scripts/camera-extension-version.sh check --profile "$CAMERA_PROFILE" \
    || die "camera extension version gate failed (see above)"
DIRTY=false
if [ -n "$(git status --porcelain --untracked-files=no)" ]; then
    DIRTY=true
    [ "${COREVIDEO_ALLOW_DIRTY:-0}" = "1" ] \
        || die "working tree has uncommitted changes (COREVIDEO_ALLOW_DIRTY=1 to override)"
fi
VERSION="$(scripts/macos-version.sh)"
BUILD_NUMBER="${COREVIDEO_BUILD_NUMBER:-$(git rev-list --count HEAD)}"
GIT_SHA="$(git rev-parse HEAD)"
export COREVIDEO_BUILD_NUMBER="$BUILD_NUMBER"
echo "CoreVideo Pro $VERSION (build $BUILD_NUMBER, $GIT_SHA, dirty=$DIRTY)"

CORE_BUILD="native/build-release-core"
ENGINE_BUILD="native/build-release-engine"
SHELL_SCRATCH="mac-shell/.build-release"
# A test run never writes to dist/: everything goes under its own directory.
DIST="dist"
[ "$TEST_RUN" = 0 ] || DIST="$TEST_OUTPUT"
if [ "$NOTARIZE" = "1" ]; then
    OUT="$DIST/macos/$VERSION"
    PKG_NAME="CoreVideoPro-$VERSION-arm64.pkg"
else
    OUT="$DIST/macos/$VERSION-UNNOTARIZED"
    PKG_NAME="CoreVideoPro-$VERSION-arm64-UNNOTARIZED.pkg"
fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/cvp-release.XXXXXX")"
# Assembled in the work dir, never at mac-shell/.build/CoreVideo Pro.app (the
# developer's dev bundle, which a release must leave untouched).
APP="$WORK/app/CoreVideo Pro.app"
MOUNT=""
cleanup() {
    [ -z "$MOUNT" ] || "$HDIUTIL" detach "$MOUNT" -quiet -force 2>/dev/null || true
    rm -rf "$WORK" "$TOOL_SHIM"
    # A leftover moved-aside previous release is removed only once the new one is
    # in place; if the publish failed and the restore did too, it is the only copy.
    [ -z "${OUT:-}" ] || [ ! -e "$OUT" ] || rm -rf "$OUT.previous.$$"
}
trap cleanup EXIT

# ── Clean builds ────────────────────────────────────────────────────────────
# COREVIDEO_SHIPPED_BUILD: the core runs helpers only from its own bundle and loads libndi only from a
# root-locked install (native/src/modules/ShippedBuildPolicy.h). Set here and nowhere else.
log "core (clean Release, shipped: Metal + AVF encoder/capture + SCK + CoreAudio + RTMP + NDI output)"
rm -rf "$CORE_BUILD"
cmake -S native -B "$CORE_BUILD" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCOREVIDEO_STUB=OFF -DCOREVIDEO_ENABLE_DEV_ADAPTERS=ON \
    -DCOREVIDEO_WITH_METAL=ON \
    -DCOREVIDEO_WITH_AVF_ENCODER=ON \
    -DCOREVIDEO_WITH_AVF_MEDIA_DECODER=ON \
    -DCOREVIDEO_WITH_COREAUDIO=ON \
    -DCOREVIDEO_WITH_AVF_CAPTURE=ON -DCOREVIDEO_WITH_SCK=ON \
    -DCOREVIDEO_WITH_RTMP_OUTPUT=ON \
    -DCOREVIDEO_WITH_MAC_VIRTUALCAM=ON \
    -DCOREVIDEO_WITH_NDI_OUTPUT=ON \
    -DCOREVIDEO_SHIPPED_BUILD=ON -DCOREVIDEO_PRODUCT_VERSION="$VERSION" \
    "-DCMAKE_C_FLAGS=-g$CC_REMAP" "-DCMAKE_CXX_FLAGS=-g$CC_REMAP" "-DCMAKE_OBJC_FLAGS=-g$CC_REMAP" "-DCMAKE_OBJCXX_FLAGS=-g$CC_REMAP"
cmake --build "$CORE_BUILD" --target corevideo-native corevideo-plugin-host corevideo-child-guard

# The LGPL ffmpeg the app ships (cached by SHA-256 of the lock + build script).
log "ffmpeg (LGPL, pinned sources; cached)"
FFMPEG_BUILT="$(scripts/build-macos-ffmpeg.sh | tail -1)"
[ -x "$FFMPEG_BUILT/bin/ffmpeg" ] || die "scripts/build-macos-ffmpeg.sh produced no ffmpeg"

# The release gate for the core: the FULL native suite on this exact build,
# INCLUDING the `realtime` label. CI excludes `realtime` (shared runners cannot
# hold AVF encoder/capture timing), so nothing else runs those tests; a release
# that skipped them would ship that path unverified. Run on a quiet machine.
log "core tests (full ctest, realtime label included)"
cmake --build "$CORE_BUILD"   # every test target ctest lists
CTEST_LOG="$WORK/ctest-core.log"
if ! ctest --test-dir "$CORE_BUILD" -j 6 --output-on-failure 2>&1 | tee "$CTEST_LOG"; then
    die "native ctest failed on the release core build (see output above); release stopped"
fi
# ctest prints "100% tests passed out of N" (all green) or "NN% tests passed,
# M tests failed out of N"; both contain "% tests passed".
CTEST_SUMMARY="$(grep -E '% tests passed' "$CTEST_LOG" | tail -1 || true)"
[ -n "$CTEST_SUMMARY" ] || die "could not read the ctest summary from $CTEST_LOG"
REALTIME_SUMMARY="$(ctest --test-dir "$CORE_BUILD" -N -L realtime | grep -E '^Total Tests' || true)"
# A gate that silently ran zero realtime tests is no gate.
case "$REALTIME_SUMMARY" in
    "Total Tests: 0"|"") die "the release core lists no 'realtime' ctest; the AVF timing gate did not run" ;;
esac
echo "core ctest: $CTEST_SUMMARY (realtime label: ${REALTIME_SUMMARY:-none listed})"

log "Zoom engine (clean Release, SDK $ZOOM_SDK)"
rm -rf "$ENGINE_BUILD"
cmake -S native -B "$ENGINE_BUILD" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCOREVIDEO_ENABLE_DEV_ADAPTERS=ON -DCOREVIDEO_STUB=OFF \
    -DCOREVIDEO_BUILD_ZOOM_ENGINE=ON -DZOOM_SDK_DIR="$ZOOM_SDK" \
    "-DCMAKE_C_FLAGS=-g$CC_REMAP" "-DCMAKE_CXX_FLAGS=-g$CC_REMAP" "-DCMAKE_OBJC_FLAGS=-g$CC_REMAP" "-DCMAKE_OBJCXX_FLAGS=-g$CC_REMAP"
cmake --build "$ENGINE_BUILD" --target corevideo-zoom-engine
# Ad-hoc here on purpose: make-macos-shell-bundle.sh re-signs the whole engine
# (SDK deepest-first) with the Developer ID once it sits inside the app, so a
# Developer ID pass now would only double the ~75 timestamp round-trips.
scripts/make-macos-engine-bundle.sh --build-dir "$ENGINE_BUILD" \
    --zoom-sdk "$ZOOM_SDK" --sign -

log "shell (clean swift build -c release, shipped flags)"
rm -rf "$SHELL_SCRATCH"
scripts/build-macos-shell-release-config.sh --scratch-path "$SHELL_SCRATCH" || die "shell build failed"
SHELL_BIN="$SHELL_SCRATCH/release/CoreVideoProShell"
# The shipped shell, BEFORE anything is stripped, bundled or signed: the repository-free self-check
# passes, every repository harness refuses with exit 2, and a stripped copy embeds no build path.
log "self-check the shell this release built"
scripts/build-macos-shell-release-config.sh --verify-only "$SHELL_BIN" --extra-root "$SHELL_SCRATCH" \
    --core "$CORE_BUILD/corevideo-native" --guard "$CORE_BUILD/corevideo-child-guard" \
    || die "the release shell failed its self-check or harness refusal (see above); release stopped"

# dSYMs come from the unstripped build products, before anything is bundled or signed.
# Copies are staged so the build outputs the bundle script reads are never touched.
log "dSYMs (dsymutil on the four binaries we build)"
DSYM_IN="$WORK/dsym-in"
mkdir -p "$DSYM_IN"
cp "$SHELL_BIN" "$DSYM_IN/CoreVideoProShell"
cp "$CORE_BUILD/corevideo-native" "$DSYM_IN/corevideo-native"
cp "$ENGINE_BUILD/corevideo-zoom-engine" "$DSYM_IN/corevideo-zoom-engine"
cp "$SHELL_SCRATCH/release/CoreVideoProCamera" "$DSYM_IN/CoreVideoProCamera"
# Stripped helpers need dSYMs too, or their crashes cannot be symbolicated.
cp "$CORE_BUILD/corevideo-plugin-host" "$DSYM_IN/corevideo-plugin-host"
cp "$CORE_BUILD/corevideo-child-guard" "$DSYM_IN/corevideo-child-guard"
make_dsyms "$DSYM_IN" || die "dsymutil failed (see above); release stopped"

# Debug symbols and the debug map carry absolute build paths (the build machine's user name), so
# they must not ship. The dSYMs above came from the copies; now strip -S what goes into the bundle,
# BEFORE signing (no signing step changes). Skipped on purpose: the Zoom SDK (vendor binaries, already
# signed, not ours) and the bundled ffmpeg (a pinned-source build with its own audit and recorded
# sha256; the bundle audit re-checks it).
log "strip debug symbols from the binaries we build (before signing)"
strip_debug "$SHELL_BIN" CoreVideoProShell || die "strip failed: CoreVideoProShell"
strip_debug "$SHELL_SCRATCH/release/CoreVideoProCamera" CoreVideoProCamera || die "strip failed: CoreVideoProCamera"
strip_debug "$CORE_BUILD/corevideo-native" corevideo-native || die "strip failed: corevideo-native"
strip_debug "$CORE_BUILD/corevideo-plugin-host" corevideo-plugin-host || die "strip failed: corevideo-plugin-host"
strip_debug "$CORE_BUILD/corevideo-child-guard" corevideo-child-guard || die "strip failed: corevideo-child-guard"
strip_debug "$ENGINE_BUILD/corevideo-zoom-engine.app/Contents/MacOS/corevideo-zoom-engine" corevideo-zoom-engine || die "strip failed: corevideo-zoom-engine"

# ── Bundle + sign ───────────────────────────────────────────────────────────
log "assemble + sign $APP"
COREVIDEO_SIGN_IDENTITY="$SIGN_ID" \
COREVIDEO_SHELL_BIN="$SHELL_BIN" \
COREVIDEO_CAMERA_EXT_BIN="$SHELL_SCRATCH/release/CoreVideoProCamera" \
COREVIDEO_CORE_BUILD_DIR="$CORE_BUILD" \
COREVIDEO_ENGINE_APP="$ENGINE_BUILD/corevideo-zoom-engine.app" \
COREVIDEO_FFMPEG_BUILT_DIR="$FFMPEG_BUILT" \
COREVIDEO_REQUIRE_HELPERS=1 \
COREVIDEO_APP_OUT="$APP" \
    scripts/make-macos-shell-bundle.sh
[ -d "$APP/Contents/MacOS" ] || die "bundle was not assembled at $APP"

# Every Mach-O in the app must be arm64-capable and carry a Developer ID
# signature with the hardened runtime. Catch it here, not in Apple's log.
log "audit every Mach-O in the app"
MACHO_COUNT=0
X86_VENDOR=0
while IFS= read -r f; do
    magic="$(head -c 4 "$f" | od -An -tx1 | tr -d ' \n')"
    case "$magic" in feedfacf|cffaedfe|cafebabe|bebafeca|feedface|cefaedfe) ;; *) continue ;; esac
    MACHO_COUNT=$((MACHO_COUNT + 1))
    archs="$("$LIPO" -archs "$f" 2>/dev/null || true)"
    if ! grep -qw arm64 <<<"$archs"; then
        # Zoom ships a few Intel-only libraries (e.g. libmkldnn, MKL-DNN) that
        # it loads only on x86_64. Vendor SDK files are not ours to strip;
        # anything we build must run on Apple Silicon.
        case "$f" in
            */corevideo-zoom-engine.app/Contents/Frameworks/*)
                X86_VENDOR=$((X86_VENDOR + 1))
                echo "note: vendor SDK file has no arm64 slice (signed anyway): ${f#"$APP"/}" ;;
            *) die "not arm64: $f" ;;
        esac
    fi
    info="$("$CODESIGN" -dvv "$f" 2>&1)" || die "unsigned: $f"
    grep -qF "Authority=$SIGN_ID" <<<"$info" || die "not signed by $SIGN_ID: $f"
    grep -q "flags=.*runtime" <<<"$info" || die "no hardened runtime: $f"
    grep -q "^Timestamp=" <<<"$info" || die "no secure timestamp: $f"
done < <(find "$APP" -type f)
# The find above runs in a process substitution, whose failure set -e cannot see:
# an audit that looked at nothing must not pass.
[ "$MACHO_COUNT" -gt 0 ] || die "audited 0 Mach-O files under $APP; nothing was checked"
echo "audited $MACHO_COUNT Mach-O files: Developer ID + runtime + timestamp; arm64 except $X86_VENDOR Intel-only vendor SDK file(s)"

# Every Mach-O we build says it runs on exactly the minimum macOS we promise
# (scripts/macos-min-version.sh), read back out of the binary: a newer minos
# crashes on a supported Mac, an older one means the stated number is wrong.
# Zoom's SDK files are listed but not gated (they are not ours to rebuild).
log "minimum-OS gate (every Mach-O in the app)"
scripts/check-macos-minos.sh "$APP" || die "minimum-OS gate failed"

# The ffmpeg the app actually ships: the SIGNED copy, re-audited (signing must
# not have swapped or broken it), with its own identifiers and no entitlements.
log "audit the bundled ffmpeg + child guard"
scripts/build-macos-ffmpeg.sh --audit "$APP/Contents/Resources/ffmpeg" || die "bundled ffmpeg failed the LGPL/capability audit"
for pair in "ffmpeg|us.iamfatness.corevideopro.ffmpeg" "corevideo-child-guard|us.iamfatness.corevideopro.child-guard"; do
    IFS='|' read -r helper ident <<<"$pair"
    info="$("$CODESIGN" -dvv "$APP/Contents/Resources/$helper" 2>&1)" || die "unsigned: $helper"
    grep -qF "Identifier=$ident" <<<"$info" || die "$helper is not signed as $ident"
    ents="$("$CODESIGN" -d --entitlements - --xml "$APP/Contents/Resources/$helper" 2>/dev/null || true)"
    if grep -q "<key>" <<<"$ents"; then die "$helper carries entitlements; it must carry none"; fi
done
[ -s "$APP/Contents/Resources/notices/ffmpeg/PROVENANCE.txt" ] || die "ffmpeg notices missing from the app"
for notice in SOURCE.txt FFMPEG-COPYING.LGPLv3 FFMPEG-COPYING.GPLv3 "$(sed -n "s|^FFMPEG_PATCH=.*/||p" scripts/macos-ffmpeg.lock)"; do
    [ -s "$APP/Contents/Resources/notices/ffmpeg/$notice" ] || die "ffmpeg notice $notice missing from the app"
done
FFMPEG_SHIPPED_SHA256="$(shasum -a 256 "$APP/Contents/Resources/ffmpeg" | cut -d' ' -f1)"
FFMPEG_VERSION_LINE="$("$APP/Contents/Resources/ffmpeg" -hide_banner -version | head -1)"
FFMPEG_LICENCE_LINE="$(grep -m1 '^  Licence:' "$APP/Contents/Resources/notices/ffmpeg/PROVENANCE.txt" | sed 's/^ *//')"
echo "bundled: $FFMPEG_VERSION_LINE ($FFMPEG_LICENCE_LINE), sha256 $FFMPEG_SHIPPED_SHA256"

# The camera extension's structure, signature, profiles and entitlements.
log "check the camera extension"
scripts/check-macos-camera-extension.sh --release "$APP" || die "camera extension check failed"
EXT_DIR="$APP/Contents/Library/SystemExtensions/us.iamfatness.corevideopro.shell.camera.systemextension"
EXT_BUNDLE_VERSION="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleVersion' "$EXT_DIR/Contents/Info.plist")"
[ "$EXT_BUNDLE_VERSION" = "$(scripts/camera-extension-version.sh version)" ] \
    || die "camera extension CFBundleVersion $EXT_BUNDLE_VERSION is not CameraConstants.extensionVersion"
# The profile actually sealed into the extension, not just the one we meant to use.
scripts/camera-extension-version.sh check --profile "$EXT_DIR/Contents/embedded.provisionprofile" \
    || die "the camera extension's embedded profile does not match scripts/camera-extension-version.record"
EXT_SOURCE_HASH="$(sed -n 's/^sourceHash=//p' scripts/camera-extension-version.record)"
EXT_PROFILE_UUID="$(sed -n 's/^cameraProfileUUID=//p' scripts/camera-extension-version.record)"
CAM_PROFILE_PLIST="$WORK/camera-profile.plist"
"$SECURITY" cms -D -i "$CAMERA_PROFILE" >"$CAM_PROFILE_PLIST" 2>/dev/null || die "cannot decode $CAMERA_PROFILE"
CAM_PROFILE_EXPIRES="$(plutil -extract ExpirationDate raw -o - "$CAM_PROFILE_PLIST")"
( cd "$WORK" && "$CODESIGN" -d --extract-certificates=leaf "$EXT_DIR" >/dev/null 2>&1 ) \
    && openssl x509 -inform DER -in "$WORK/leaf0" -noout -enddate >"$WORK/cert-end.txt" 2>/dev/null \
    || die "cannot read the camera extension's signing certificate"
CERT_END="$(sed 's/^notAfter=//' "$WORK/cert-end.txt")"
CERT_EXPIRES="$(date -j -u -f '%b %e %T %Y %Z' "$CERT_END" '+%Y-%m-%dT%H:%M:%SZ' 2>/dev/null)" \
    || die "cannot parse the signing certificate expiry '$CERT_END'"
echo "camera extension: version $EXT_BUNDLE_VERSION, profile expires $CAM_PROFILE_EXPIRES, certificate expires $CERT_EXPIRES"

# Apple's per-submission logs land here and are copied to dist/ on success.
# $WORK is deleted on exit, so a refused submission's log (that one file, no
# credentials in it) is kept in dist/macos/notary-logs/<version>/ instead.
NOTARY_LOG_DIR="$WORK"
NOTARY_KEEP_DIR="$DIST/macos/notary-logs/$VERSION"
case "$NOTARY_KEEP_DIR" in /*) ;; *) NOTARY_KEEP_DIR="$ROOT/$NOTARY_KEEP_DIR" ;; esac

APP_SUBMISSION="skipped"
if [ "$NOTARIZE" = "1" ]; then
    log "notarize app"
    # ditto --keepParent, never plain zip: keeps framework symlinks intact.
    "$DITTO" -c -k --keepParent "$APP" "$WORK/CoreVideoPro.zip"
    APP_SUBMISSION="$(notarize_submit "$WORK/CoreVideoPro.zip" app)" \
        || die "app notarization failed; no package was written to dist/"
    notarize_staple "$APP" || die "stapling the app failed; no package was written to dist/"
fi

# Assembled in $WORK; published to $OUT only after verification.
PUB="$WORK/out"
mkdir -p "$PUB"
# dSYM archive: beside the pkg, never inside it. Fails the release on a missing dSYM or a UUID gap.
DSYM_NAME="${PKG_NAME%.pkg}-dSYMs.zip"
# Private: a sibling of the folder of files to publish, never inside it.
PRIVATE_SYMBOLS="$(dirname "$OUT")/private-symbols/$(basename "$OUT")"
DSYM_ZIP="$WORK/private-symbols/$DSYM_NAME"
mkdir -p "$WORK/private-symbols"
DSYM_MAP_FILE="$WORK/dsym-uuids.txt"
archive_dsyms "$DSYM_IN" "$DSYM_ZIP" CoreVideoProShell corevideo-native corevideo-zoom-engine CoreVideoProCamera corevideo-plugin-host corevideo-child-guard \
    >"$DSYM_MAP_FILE" || die "dSYM archive failed (see above); release stopped"
EXT_BIN_DIR="$APP/Contents/Library/SystemExtensions/us.iamfatness.corevideopro.shell.camera.systemextension/Contents/MacOS"
dsym_expect_uuid "$APP/Contents/MacOS/CoreVideoProShell" CoreVideoProShell "$DSYM_MAP_FILE" || die "dSYM does not match the shipped shell"
dsym_expect_uuid "$APP/Contents/Resources/corevideo-native" corevideo-native "$DSYM_MAP_FILE" || die "dSYM does not match the shipped core"
dsym_expect_uuid "$APP/Contents/Resources/corevideo-zoom-engine.app/Contents/MacOS/corevideo-zoom-engine" corevideo-zoom-engine "$DSYM_MAP_FILE" || die "dSYM does not match the shipped engine"
dsym_expect_uuid "$APP/Contents/Resources/corevideo-plugin-host" corevideo-plugin-host "$DSYM_MAP_FILE" || die "dSYM does not match the shipped plugin host"
dsym_expect_uuid "$APP/Contents/Resources/corevideo-child-guard" corevideo-child-guard "$DSYM_MAP_FILE" || die "dSYM does not match the shipped child guard"
dsym_expect_uuid "$EXT_BIN_DIR/CoreVideoProCamera" CoreVideoProCamera "$DSYM_MAP_FILE" || die "dSYM does not match the shipped camera extension"
DSYM_SHA256="$(shasum -a 256 "$DSYM_ZIP" | cut -d' ' -f1)"
DSYM_UUIDS_JSON="$(awk '$1=="uuid" {printf "%s\"%s\": \"%s\"", (n++ ? ", " : ""), $2, $3}' "$DSYM_MAP_FILE")"
echo "dSYMs: $DSYM_NAME ($(cat "$DSYM_MAP_FILE" | wc -l | tr -d ' ') binaries, UUIDs verified against the shipped app)"
# The corresponding source the ffmpeg notice (SOURCE.txt) promises, published
# with the pkg (owner decision 2026-11-21: assets on every Mac GitHub release).
log "stage the ffmpeg corresponding source (release assets)"
scripts/build-macos-ffmpeg.sh --source-bundle "$PUB/ffmpeg-source" >/dev/null || die "could not stage the ffmpeg source"

# ── PKG (guided installer; built from the stapled app) ──────────────────────
log "build + sign .pkg"
PKG="$PUB/$PKG_NAME"
scripts/make-macos-pkg.sh --app "$APP" --version "$VERSION" --out "$PKG" --sign "$PKG_SIGN_ID"
PKG_SUBMISSION="skipped"
if [ "$NOTARIZE" = "1" ]; then
    log "notarize .pkg"
    PKG_SUBMISSION="$(notarize_submit "$PKG" pkg)" \
        || die "pkg notarization failed; no package was written to dist/"
    notarize_staple "$PKG" || die "stapling the pkg failed; no package was written to dist/"
    # Apple's two logs by exact name (not the raw submit answers beside them).
    for f in notary-app.json notary-pkg.json; do
        [ ! -f "$WORK/$f" ] || cp "$WORK/$f" "$PUB/$f"
    done
fi

# ── Verify (the questions a user's Mac asks) ────────────────────────────────
log "verify"
"$CODESIGN" --verify --deep --strict --verbose=2 "$APP"
if [ "$NOTARIZE" = "1" ]; then
    assess="$("$SPCTL" --assess --type execute -vv "$APP" 2>&1 || true)"
    echo "$assess"
    grep -q "source=Notarized Developer ID" <<<"$assess" \
        || die "app is not assessed as Notarized Developer ID"
fi

# Capture first: `cmd | grep -q` under pipefail can fail on SIGPIPE.
pkgsig="$("$PKGUTIL" --check-signature "$PKG" 2>&1 || true)"
grep -q "Developer ID Installer" <<<"$pkgsig" \
    || die "pkg is not signed by a Developer ID Installer identity"
if [ "$NOTARIZE" = "1" ]; then
    assess="$("$SPCTL" -a -vv -t install "$PKG" 2>&1 || true)"
    echo "$assess"
    grep -q "source=Notarized Developer ID" <<<"$assess" \
        || die "pkg is not assessed as Notarized Developer ID"
fi

# A notarized release with a submission that was never made is a bug in this
# script, not a release: stop before anything reaches dist/.
[ "$NOTARIZE" != 1 ] || { [ "$APP_SUBMISSION" != skipped ] && [ -n "$APP_SUBMISSION" ] \
    && [ "$PKG_SUBMISSION" != skipped ] && [ -n "$PKG_SUBMISSION" ]; } \
    || die "internal: a notarized release has a skipped submission (app '$APP_SUBMISSION', pkg '$PKG_SUBMISSION'); no package was written to dist/"

# ── Artifacts ───────────────────────────────────────────────────────────────
log "write $OUT"
( cd "$PUB" && shasum -a 256 "$PKG_NAME" > "$PKG_NAME.sha256" )
PKG_SHA256="$(cut -d' ' -f1 "$PUB/$PKG_NAME.sha256")"
HELPERS="$(cd "$APP/Contents/Resources" && ls -d corevideo-* ffmpeg | paste -sd, -)"
# The minimum macOS the shipped app states (make-macos-pkg.sh already refused
# one that differs from scripts/macos-min-version.sh).
MIN_OS="$(/usr/libexec/PlistBuddy -c 'Print :LSMinimumSystemVersion' "$APP/Contents/Info.plist")" \
    || die "the app has no LSMinimumSystemVersion"
[ "$MIN_OS" = "$(scripts/macos-min-version.sh)" ] \
    || die "the app's LSMinimumSystemVersion $MIN_OS is not scripts/macos-min-version.sh"
python3 -I - "$PUB/manifest.json" <<PY
import json, sys
manifest = {
    "product": "CoreVideo Pro",
    "platform": "macOS",
    "arch": "arm64",
    "version": "$VERSION",
    "build": int("$BUILD_NUMBER"),
    "bundleId": "us.iamfatness.corevideopro.shell",
    "gitSha": "$GIT_SHA",
    "gitDirty": $( [ "$DIRTY" = true ] && echo True || echo False ),
    "signingIdentity": "$SIGN_ID",
    "testRun": $( [ "$TEST_RUN" = 1 ] && echo True || echo False ),
    "notarized": $( [ "$NOTARIZE" = 1 ] && [ "$TEST_RUN" = 0 ] && echo True || echo False ),
    "notarization": {
        "keychainProfile": "$PROFILE",
        "appSubmissionId": "$APP_SUBMISSION",
        "pkgSubmissionId": "$PKG_SUBMISSION",
        "stapled": $( [ "$NOTARIZE" = 1 ] && [ "$TEST_RUN" = 0 ] && echo True || echo False ),
    },
    "pkg": {"file": "$PKG_NAME", "sha256": "$PKG_SHA256",
            "identifier": "us.iamfatness.corevideopro.pkg",
            "signingIdentity": "$PKG_SIGN_ID",
            "submissionId": "$PKG_SUBMISSION",
            "notarized": $( [ "$NOTARIZE" = 1 ] && [ "$TEST_RUN" = 0 ] && echo True || echo False ),
            "stapled": $( [ "$NOTARIZE" = 1 ] && [ "$TEST_RUN" = 0 ] && echo True || echo False )},
    "dsyms": {"file": "../private-symbols/$(basename "$OUT")/$DSYM_NAME", "fileIsRelativeToThisManifest": True, "sha256": "$DSYM_SHA256",
              "uuids": {$DSYM_UUIDS_JSON}},
    "cameraExtension": {"bundleVersion": "$EXT_BUNDLE_VERSION",
                        "sourceHash": "$EXT_SOURCE_HASH",
                        "profileUUID": "$EXT_PROFILE_UUID",
                        "profileExpires": "$CAM_PROFILE_EXPIRES",
                        "certificateExpires": "$CERT_EXPIRES"},
    "bundledHelpers": "$HELPERS".split(","),
    "zoomSdk": "$(basename "$(dirname "$ZOOM_SDK")")",
    "runtimeRequirements": [
        "macOS $MIN_OS or later on Apple Silicon",
    ],
    "minimumMacOS": "$MIN_OS",
    "ffmpeg": {"bundled": True, "path": "Contents/Resources/ffmpeg",
               "version": "$FFMPEG_VERSION_LINE", "licence": "$FFMPEG_LICENCE_LINE",
               "sha256": "$FFMPEG_SHIPPED_SHA256",
               "notices": "Contents/Resources/notices/ffmpeg/ (PROVENANCE.txt holds the pins and configure lines)",
               "childGuard": "Contents/Resources/corevideo-child-guard"},
    "coreTests": {"ctest": "$CTEST_SUMMARY", "realtimeIncluded": True,
                  "realtime": "$REALTIME_SUMMARY"},
}
with open(sys.argv[1], "w") as f:
    json.dump(manifest, f, indent=2)
    f.write("\n")
PY
# Publish: only now does anything replace the previous output in dist/.
mkdir -p "$(dirname "$OUT")"
# Never delete the previous release before the new one is in place: move it
# aside, publish, then discard it. A failed mv restores the old directory.
OLD="$OUT.previous.$$"
[ -e "$OUT" ] && mv "$OUT" "$OLD"
if ! mv "$PUB" "$OUT"; then
    [ -e "$OLD" ] && mv "$OLD" "$OUT"
    echo "ERROR: could not publish $PUB to $OUT" >&2
    exit 1
fi
rm -rf "$OLD"
# The private symbols go beside, not inside, the folder of files to publish.
mkdir -p "$PRIVATE_SYMBOLS"
mv -f "$DSYM_ZIP" "$PRIVATE_SYMBOLS/$DSYM_NAME" || die "could not store the dSYM archive in $PRIVATE_SYMBOLS"
cat "$OUT/manifest.json"
[ "$NOTARIZE" = "1" ] || echo "NOTE: --skip-notarize build; NOT distributable"
[ "$TEST_RUN" = 0 ] || echo "==== TEST RUN: fake Apple tools; written to $OUT (not dist/); NOT signed, NOT notarized, NOT a release ===="
echo "release: $OUT/$PKG_NAME"
echo "dSYMs stored in $PRIVATE_SYMBOLS/$DSYM_NAME: symbols are NOT for public release; do not upload them with the release assets"
echo "ffmpeg source assets (upload every file to the same GitHub release): $OUT/ffmpeg-source/"
