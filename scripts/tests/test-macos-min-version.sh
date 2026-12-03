#!/bin/bash
# One minimum macOS (owner decision: 14.2, Apple Silicon only) stated the same
# way in every place a build reads it. scripts/macos-min-version.sh is the one
# source; this test names each place that must agree with it.
#
#   bash scripts/tests/test-macos-min-version.sh
#
# Prints PASS, or one "FAIL: <file>: expected <min>, found <x>" line per
# mismatch and exits 1. grep and sed only, so it runs on Linux CI too.
set -uo pipefail
cd "$(dirname "$0")/../.."

fails=0
fail() { echo "FAIL: $1: expected $2, found $3"; fails=$((fails + 1)); }

EXPECT="14.2"
MIN="$(bash scripts/macos-min-version.sh 2>/dev/null)"
[ "$MIN" = "$EXPECT" ] || fail scripts/macos-min-version.sh "$EXPECT" "'${MIN:-<nothing>}'"
# Everything below is compared to the decided number, not to the script's
# output, so a wrong script cannot make every other place agree with it.

# SwiftPM: the shell, the camera extension and every other target.
if ! grep -qF 'platforms: [.macOS("14.2")]' mac-shell/Package.swift \
   || grep -qF '.macOS(.v13)' mac-shell/Package.swift; then
    fail mac-shell/Package.swift 'platforms: [.macOS("14.2")]' \
        "'$(grep -o 'platforms: \[[^]]*\]' mac-shell/Package.swift | head -1)'"
fi

# The bundled ffmpeg's deployment target (KEY=VALUE data; cannot call the script).
LOCK_MIN="$(sed -n 's/^MACOS_MIN=//p' scripts/macos-ffmpeg.lock)"
[ "$LOCK_MIN" = "$EXPECT" ] || fail scripts/macos-ffmpeg.lock "MACOS_MIN=$EXPECT" "'MACOS_MIN=$LOCK_MIN'"

# The bundle scripts must read the source, never carry a literal, outside the
# camera extension's hashed block.
outside_block() {  # print <file> without the camera-extension-hashed block
    awk '/>>> camera-extension-hashed/{on=1} !on{print} /<<< camera-extension-hashed/{on=0}' "$1"
}
for f in scripts/make-macos-shell-bundle.sh scripts/make-macos-engine-bundle.sh; do
    lit="$(outside_block "$f" | grep -Eo 'LSMinimumSystemVersion</key><string>1[0-9]\.[0-9]+' | head -1)"
    [ -z "$lit" ] || fail "$f" 'LSMinimumSystemVersion read from scripts/macos-min-version.sh' "the literal '${lit##*<string>}'"
done

# Inside the hashed block the literal stays a literal on purpose (a variable
# would let the extension change under the same extensionVersion).
BLOCK_MIN="$(awk '/>>> camera-extension-hashed/{on=1} on{print} /<<< camera-extension-hashed/{on=0}' \
    scripts/make-macos-shell-bundle.sh \
    | sed -n 's/.*<key>LSMinimumSystemVersion<\/key><string>\([^<]*\)<\/string>.*/\1/p' | head -1)"
[ "$BLOCK_MIN" = "$EXPECT" ] \
    || fail "scripts/make-macos-shell-bundle.sh (camera extension hashed block)" "$EXPECT" "'$BLOCK_MIN'"

# The extension check must want the same value it is built with.
CHECK_MIN="$(sed -n 's/^want LSMinimumSystemVersion \(.*\)$/\1/p' scripts/check-macos-camera-extension.sh | head -1)"
[ "$CHECK_MIN" = "$EXPECT" ] \
    || fail scripts/check-macos-camera-extension.sh "want LSMinimumSystemVersion $EXPECT" "'want LSMinimumSystemVersion $CHECK_MIN'"

# The package refuses a missing key instead of guessing an older OS.
! grep -qF 'echo 13.0' scripts/make-macos-pkg.sh \
    || fail scripts/make-macos-pkg.sh 'no fallback minimum' "'|| echo 13.0'"

# The release manifest states what the app states.
! grep -qF 'macOS 13+' scripts/release-macos.sh \
    || fail scripts/release-macos.sh "runtimeRequirements from the app's LSMinimumSystemVersion" "'macOS 13+'"

# The native half (media core, plugin host, child guard, Zoom engine).
CMAKE_MIN="$(sed -n 's/.*set(CMAKE_OSX_DEPLOYMENT_TARGET "\([^"]*\)".*/\1/p' native/CMakeLists.txt | head -1)"
[ "$CMAKE_MIN" = "$EXPECT" ] \
    || fail native/CMakeLists.txt "CMAKE_OSX_DEPLOYMENT_TARGET $EXPECT" "'${CMAKE_MIN:-not set}'"

# make-macos-pkg.sh refuses an app whose minimum is missing or not the source
# (macOS only: it reads the plist with PlistBuddy). Stub security and codesign
# (and pkgbuild/productbuild) so nothing touches the keychain, signs or packages.
if [ "$(uname -s)" = Darwin ] && [ -x /usr/libexec/PlistBuddy ]; then
    T="$(mktemp -d "${TMPDIR:-/tmp}/cvp-minos-pkg.XXXXXX")"
    mkdir -p "$T/bin" "$T/app/CoreVideo Pro.app/Contents"
    printf '#!/bin/sh\necho "  1) 0000 \\"Developer ID Installer: Test (TEST)\\""\n' >"$T/bin/security"
    printf '#!/bin/sh\nexit 0\n' >"$T/bin/codesign"
    # A script that got past the check must still never build or sign anything here.
    for tool in pkgbuild productbuild pkgutil; do
        printf '#!/bin/sh\necho "stub %s: not run by this test" >&2\nexit 1\n' "$tool" >"$T/bin/$tool"
    done
    chmod +x "$T/bin/"*
    PLIST="$T/app/CoreVideo Pro.app/Contents/Info.plist"
    pkg_case() {  # pkg_case <LSMinimumSystemVersion or ""> -> stderr of make-macos-pkg.sh
        rm -f "$PLIST"
        /usr/libexec/PlistBuddy -c 'Add :CFBundleShortVersionString string 9.9.9' "$PLIST" >/dev/null
        [ -z "$1" ] || /usr/libexec/PlistBuddy -c "Add :LSMinimumSystemVersion string $1" "$PLIST" >/dev/null
        PATH="$T/bin:$PATH" scripts/make-macos-pkg.sh --app "$T/app/CoreVideo Pro.app" --version 9.9.9 \
            --out "$T/out.pkg" --sign "Developer ID Installer: Test (TEST)" 2>&1 >/dev/null || true
    }
    out="$(pkg_case "")"
    grep -qF 'app has no LSMinimumSystemVersion' <<<"$out" \
        || fail "scripts/make-macos-pkg.sh (no LSMinimumSystemVersion)" "a refusal" "'$out'"
    out="$(pkg_case 13.0)"
    grep -qF "the app's LSMinimumSystemVersion is 13.0, but scripts/macos-min-version.sh says $EXPECT" <<<"$out" \
        || fail "scripts/make-macos-pkg.sh (LSMinimumSystemVersion 13.0)" "a refusal" "'$out'"
    out="$(pkg_case "$EXPECT")"
    ! grep -qF 'LSMinimumSystemVersion' <<<"$out" \
        || fail "scripts/make-macos-pkg.sh (LSMinimumSystemVersion $EXPECT)" "accepted" "'$out'"
    [ ! -e "$T/out.pkg" ] || fail "scripts/make-macos-pkg.sh" "no package from a refused app" "$T/out.pkg"
    rm -rf "$T"
fi

if [ "$fails" -eq 0 ]; then
    echo PASS
else
    exit 1
fi
