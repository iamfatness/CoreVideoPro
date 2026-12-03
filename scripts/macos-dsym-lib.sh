# Sourced by release-macos.sh and scripts/tests/test-release-macos-dsyms.sh.
# dSYM archiving for a release. Reads the unstripped build products it is given and
# writes only dSYMs and a zip; it never touches, re-signs or replaces a shipped binary.
#
#   make_dsyms    <dir>                       dsymutil every Mach-O executable in <dir> -> <dir>/<name>.dSYM
#   archive_dsyms <dir> <out.zip> [name...]   check each binary's dSYM exists and has the same
#                                             UUID, zip the dSYMs, print "uuid <name> <UUID>" lines.
#                                             With names, exactly those are required.
# Failure prints "error: ..." on stderr and returns non-zero; nothing is zipped.

_dsym_uuid() {  # _dsym_uuid <mach-o or dSYM bundle> -> UUID of the arm64 slice
    dwarfdump --uuid "$1" 2>/dev/null | awk '/arm64|x86_64/ {print $2; exit}'
}

_dsym_is_macho() {
    local magic
    magic="$(head -c 4 "$1" | od -An -tx1 | tr -d ' \n')"
    case "$magic" in feedfacf|cffaedfe|cafebabe|bebafeca) return 0 ;; *) return 1 ;; esac
}

_dsym_names() {  # names of the Mach-O files directly inside <dir>
    local f
    for f in "$1"/*; do
        [ -f "$f" ] && _dsym_is_macho "$f" && basename "$f"
    done
    return 0
}

make_dsyms() {
    local dir="$1" name
    while IFS= read -r name; do
        [ -n "$name" ] || continue
        rm -rf "$dir/$name.dSYM"
        dsymutil "$dir/$name" -o "$dir/$name.dSYM" >&2 || { echo "error: dsymutil failed for $name" >&2; return 1; }
    done < <(_dsym_names "$dir")
}

archive_dsyms() {
    local dir="$1" zip="$2"; shift 2
    local names=("$@") name
    if [ ${#names[@]} -eq 0 ]; then
        while IFS= read -r name; do [ -n "$name" ] && names+=("$name"); done < <(_dsym_names "$dir")
    fi
    [ ${#names[@]} -gt 0 ] || { echo "error: no binaries found in $dir" >&2; return 1; }
    local stage map="" bin_uuid dsym_uuid
    stage="$(mktemp -d "${TMPDIR:-/tmp}/cvp-dsym-stage.XXXXXX")" || return 1
    for name in "${names[@]}"; do
        [ -d "$dir/$name.dSYM" ] || { echo "error: missing dSYM for $name" >&2; rm -rf "$stage"; return 1; }
        bin_uuid="$(_dsym_uuid "$dir/$name")"
        dsym_uuid="$(_dsym_uuid "$dir/$name.dSYM/Contents/Resources/DWARF/$name")"
        [ -n "$bin_uuid" ] && [ -n "$dsym_uuid" ] || { echo "error: no UUID for $name" >&2; rm -rf "$stage"; return 1; }
        [ "$bin_uuid" = "$dsym_uuid" ] || {
            echo "error: UUID mismatch for $name (binary $bin_uuid, dSYM $dsym_uuid)" >&2; rm -rf "$stage"; return 1; }
        ditto "$dir/$name.dSYM" "$stage/$name.dSYM" || { rm -rf "$stage"; return 1; }
        map="$map"$'\n'"uuid $name $bin_uuid"
    done
    mkdir -p "$(dirname "$zip")"
    rm -f "$zip"
    ditto -c -k --norsrc "$stage" "$zip" || { echo "error: could not write $zip" >&2; rm -rf "$stage"; return 1; }
    rm -rf "$stage"
    printf '%s\n' "${map#$'\n'}"
}

# dsym_expect_uuid <shipped binary> <name> <map file from archive_dsyms>
# The binary that ships must be the build the dSYM describes (code signing keeps LC_UUID).
dsym_expect_uuid() {
    local bin="$1" name="$2" map="$3" want got
    want="$(awk -v n="$name" '$1=="uuid" && $2==n {print $3}' "$map")"
    got="$(_dsym_uuid "$bin")"
    [ -n "$want" ] || { echo "error: no archived dSYM UUID for $name" >&2; return 1; }
    [ "$want" = "$got" ] || { echo "error: shipped $name has UUID ${got:-none}, its dSYM is $want" >&2; return 1; }
}

# strip_debug <binary>: remove debug symbols and the debug map (strip -S) so no build-machine path
# ships. Keeps the symbol table the dynamic linker and crash reporter use. Run only AFTER make_dsyms
# on a copy and BEFORE signing: it invalidates any existing signature. Never run on a third-party
# binary that is already signed.
strip_debug() {
    [ -f "$1" ] || { echo "error: cannot strip $1: no such file" >&2; return 1; }
    strip -S "$1" || { echo "error: strip -S failed for $1" >&2; return 1; }
}

# path_remap_pairs <repo-root> <home>: the `prefix=replacement` pairs the RELEASE build passes so no
# absolute build path is embedded (swiftc -file-prefix-map/-debug-prefix-map, clang -ffile-prefix-map).
# Home first, then the (more specific) repo root. Developer and CI builds do not use these: absolute
# paths help there, and the in-binary test harness finds repository files through #filePath.
path_remap_pairs() {
    printf '%s=~\n' "$2"
    printf '%s=.\n' "$1"
}

# swift_release_flags <repo-root> <home>: swiftc flags (one per line) of the RELEASE build so the shipped
# binary embeds no build path. Prefix maps cover debug info; `#filePath` cannot be remapped, so the
# code has none under -DCOREVIDEO_RELEASE (CheckoutSource.swift); ConciseMagicFile makes `#file`
# the module-relative form it is in Swift 6 (the package builds in the Swift 5 language mode).
swift_release_flags() {
    local pair
    while IFS= read -r pair; do
        printf '%s\n' -file-prefix-map "$pair" -debug-prefix-map "$pair"
    done < <(path_remap_pairs "$1" "$2")
    printf '%s\n' -enable-upcoming-feature ConciseMagicFile -DCOREVIDEO_RELEASE
}
