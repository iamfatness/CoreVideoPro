#!/bin/bash
# Release gate: every Mach-O we build must be free of build-machine paths. `strings -a` of each must
# contain neither the repository root, the build user's home directory, nor the user name as a path
# component. Run after the bundle is assembled and BEFORE signing (the bundle script always calls it for a
# real identity or notarization; no variable can swap it out). Fails with the file and the first offending strings.
#
#   scripts/check-macos-no-build-paths.sh [--root DIR]... [--home DIR] [--user NAME] <file-or-dir>...
#
# A directory is searched for Mach-O files, except the ones that are not ours and are listed as skipped:
#   */corevideo-zoom-engine.app/Contents/Frameworks/*   Zoom SDK (vendor binaries, already signed)
#   */Contents/Resources/ffmpeg                         the pinned-source ffmpeg (own audit and sha256)
set -uo pipefail
# Absolute tool paths, like a release gate should call them: a tool earlier on PATH cannot answer
# (macos-dsym-lib.sh pins head/od/tr/strip the same way).
STRINGS=/usr/bin/strings GREP=/usr/bin/grep SED=/usr/bin/sed SORT=/usr/bin/sort WC=/usr/bin/wc CUT=/usr/bin/cut
HEAD=/usr/bin/head FIND=/usr/bin/find TR=/usr/bin/tr MKTEMP=/usr/bin/mktemp
CALLER_DIR="$(pwd)"
cd "$(/usr/bin/dirname "$0")/.."
. scripts/macos-dsym-lib.sh
ROOTS=(); HOME_DIR="$HOME"; USER_NAME="$(/usr/bin/id -un)"; TARGETS=()
while [ $# -gt 0 ]; do
    case "$1" in
        --root) ROOTS+=("$2"); shift 2 ;;
        --home) HOME_DIR="$2"; shift 2 ;;
        --user) USER_NAME="$2"; shift 2 ;;
        # Relative targets are the caller's, not the repository's (the script cd's to the repo root).
        /*) TARGETS+=("$1"); shift ;;
        *) TARGETS+=("$CALLER_DIR/$1"); shift ;;
    esac
done
[ ${#ROOTS[@]} -gt 0 ] || ROOTS=("$(git rev-parse --show-toplevel 2>/dev/null || pwd)")
[ ${#TARGETS[@]} -gt 0 ] || { echo "usage: $0 [--root DIR] [--home DIR] [--user NAME] <file-or-dir>..." >&2; exit 2; }

# The compiler records physical paths: check the physical spelling of every root and the home as well.
for r in "${ROOTS[@]}"; do [ -d "$r" ] && ROOTS+=("$(cd "$r" && pwd -P)"); done
[ -d "$HOME_DIR" ] && HOME_PHYS="$(cd "$HOME_DIR" && pwd -P)" || HOME_PHYS="$HOME_DIR"
ROOTS+=("$HOME_PHYS")

FILES=()
for t in "${TARGETS[@]}"; do
    if [ -d "$t" ]; then
        while IFS= read -r f; do
            _dsym_is_macho "$f" || continue
            case "$f" in
                */corevideo-zoom-engine.app/Contents/Frameworks/*) echo "skipped $f: Zoom SDK vendor binary, not built here"; continue ;;
                */Contents/Resources/ffmpeg) echo "skipped $f: pinned-source ffmpeg, audited separately"; continue ;;
            esac
            FILES+=("$f")
        done < <("$FIND" "$t" -type f)
    else
        FILES+=("$t")
    fi
done
[ ${#FILES[@]} -gt 0 ] || { echo "error: no Mach-O files to check" >&2; exit 1; }

bad=0
ERRF="$("$MKTEMP" "${TMPDIR:-/tmp}/cvp-gate-err.XXXXXX")"; trap 'rm -f "$ERRF"' EXIT
for f in "${FILES[@]}"; do
    # A tool error FAILS the file: a binary `strings` cannot read is a binary nobody checked.
    # (stderr apart: a tool message names the file, and the file's own path is not an embedded string)
    if ! out="$("$STRINGS" -a "$f" 2>"$ERRF")"; then
        bad=1
        echo "error: $f could not read: $STRINGS -a failed ($("$HEAD" -1 "$ERRF" | "$CUT" -c1-160))" >&2
        continue
    fi
    hits="$(printf '%s\n' "$out" | "$GREP" -F -e "$HOME_DIR" $(for r in "${ROOTS[@]}"; do printf -- '-e %s ' "$r"; done) || true)"
    hits="$hits"$'\n'"$(printf '%s\n' "$out" | "$GREP" -E "/$USER_NAME(/|\$)" || true)"
    hits="$(printf '%s\n' "$hits" | "$SED" '/^$/d' | "$SORT" -u)"
    if [ -n "$hits" ]; then
        bad=1
        echo "error: $f embeds a build-machine path ($(printf '%s\n' "$hits" | "$WC" -l | "$TR" -d ' ') strings); first:" >&2
        printf '%s\n' "$hits" | "$HEAD" -3 | "$CUT" -c1-160 | "$SED" 's/^/    /' >&2
    else
        echo "ok   $f"
    fi
done
exit "$bad"
