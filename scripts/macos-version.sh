#!/bin/bash
# Print the version of a macOS build, on one line.
#
#   scripts/macos-version.sh
#
# COREVIDEO_RELEASE_VERSION (X.Y.Z) if set, else package.json "version". The Mac
# release numbers itself apart from the Windows line, which package.json follows.
# A set but malformed override is an error (exit 2), never a fallback.
set -euo pipefail

if [ -n "${COREVIDEO_RELEASE_VERSION+set}" ]; then
    pattern='^[0-9]+\.[0-9]+\.[0-9]+$'
    [[ "$COREVIDEO_RELEASE_VERSION" =~ $pattern ]] || {
        echo "error: COREVIDEO_RELEASE_VERSION must be X.Y.Z" >&2; exit 2; }
    printf '%s\n' "$COREVIDEO_RELEASE_VERSION"
    exit 0
fi

cd "$(dirname "$0")/.."
# The sed fallback covers a machine without node.
VERSION="$(node -p "require('./package.json').version" 2>/dev/null || true)"
[ -n "$VERSION" ] || VERSION="$(sed -n 's/^  "version": "\([^"]*\)".*/\1/p' package.json | head -1)"
[ -n "$VERSION" ] || { echo "error: no version in package.json" >&2; exit 2; }
printf '%s\n' "$VERSION"
