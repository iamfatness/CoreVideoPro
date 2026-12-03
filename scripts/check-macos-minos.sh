#!/bin/bash
# The minimum-OS gate: every Mach-O we ship must say it runs on exactly the
# minimum macOS we promise (scripts/macos-min-version.sh), read back out of the
# binary itself, not out of a build file.
#
#   scripts/check-macos-minos.sh <path>... [--expect X.Y]
#
# Each <path> is a Mach-O file or a directory searched recursively. For every
# Mach-O (by magic number, as scripts/macos-sign-lib.sh is_macho), the minos of
# its arm64 slice is read with `vtool -show-build` (LC_BUILD_VERSION, or the
# older LC_VERSION_MIN_MACOSX). One line per file:
#   ok <minos> <path>       equals the expectation
#   FAIL <minos> <path>     anything else: NEWER means it can crash on a Mac we
#                           claim to support; OLDER means the number we state is
#                           not the number it was built for. Both are refused.
#   vendor <minos> <path>   under */corevideo-zoom-engine.app/Contents/Frameworks/*:
#                           Zoom's binaries, reported and never gated
# Exit 1 on any FAIL, on a missing path, or when no gated Mach-O was checked
# ("checked 0 Mach-O files": a run that looked at nothing proves nothing).
# Exit 2 when vtool is missing or on a usage error.
set -uo pipefail
cd "$(dirname "$0")/.."

EXPECT=""
PATHS=()
while [ $# -gt 0 ]; do
    case "$1" in
        --expect) EXPECT="${2:-}"; [ -n "$EXPECT" ] || { echo "usage: --expect needs X.Y" >&2; exit 2; }; shift 2 ;;
        -h|--help) sed -n '2,21p' "$0"; exit 0 ;;
        *) PATHS+=("$1"); shift ;;
    esac
done
[ "${#PATHS[@]}" -gt 0 ] || { echo "usage: scripts/check-macos-minos.sh <path>... [--expect X.Y]" >&2; exit 2; }
command -v vtool >/dev/null 2>&1 || { echo "error: vtool not found (Xcode command line tools); cannot read any minos" >&2; exit 2; }
[ -n "$EXPECT" ] || EXPECT="$(scripts/macos-min-version.sh)"

is_macho() {
    local magic
    magic="$(head -c 4 "$1" 2>/dev/null | od -An -tx1 | tr -d ' \n')"
    case "$magic" in feedface|feedfacf|cefaedfe|cffaedfe|cafebabe|bebafeca) return 0 ;; esac
    return 1
}

# The arm64 slice's minimum macOS, or "no-arm64" / "unreadable".
minos_of() {
    local out
    if ! out="$(vtool -arch arm64 -show-build "$1" 2>/dev/null)"; then
        if vtool -show-build "$1" >/dev/null 2>&1; then echo "no-arm64"; else echo "unreadable"; fi
        return
    fi
    awk '
        /cmd LC_BUILD_VERSION/      { inb = 1; inv = 0; next }
        /cmd LC_VERSION_MIN_MACOSX/ { inv = 1; inb = 0; next }
        /cmd /                      { inb = 0; inv = 0 }
        inb && $1 == "platform"     { mac = ($2 == "MACOS" || $2 == "1") }
        inb && $1 == "minos" && mac { print $2; found = 1; exit }
        inv && $1 == "version"      { print $2; found = 1; exit }
        END { if (!found) print "none" }
    ' <<<"$out"
}

checked=0
failed=0
check_file() {
    local f="$1" v
    is_macho "$f" || return 0
    v="$(minos_of "$f")"
    case "$f" in
        */corevideo-zoom-engine.app/Contents/Frameworks/*)
            echo "vendor $v $f"; return 0 ;;
    esac
    checked=$((checked + 1))
    if [ "$v" = "$EXPECT" ]; then
        echo "ok $v $f"
    else
        echo "FAIL $v $f"
        failed=$((failed + 1))
    fi
}

for p in "${PATHS[@]}"; do
    if [ -d "$p" ]; then
        while IFS= read -r f; do check_file "$f"; done < <(find "$p" -type f | LC_ALL=C sort)
    elif [ -f "$p" ]; then
        check_file "$p"
    else
        echo "FAIL no such file or directory: $p"
        failed=$((failed + 1))
    fi
done

if [ "$checked" -eq 0 ]; then
    echo "checked 0 Mach-O files (expected minos $EXPECT); nothing was gated"
    exit 1
fi
if [ "$failed" -gt 0 ]; then
    echo "minimum-OS gate: $failed of $checked Mach-O files do not say macOS $EXPECT"
    exit 1
fi
echo "minimum-OS gate: all $checked Mach-O files say macOS $EXPECT"
