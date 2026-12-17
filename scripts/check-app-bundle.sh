#!/usr/bin/env bash
# Checks that a macOS app bundle holds everything it loads: the check that a
# packed Marquee.app runs on a Mac without Homebrew or the build (the macOS
# Package step in .github/workflows/v3-desktop.yml).
#
#   scripts/check-app-bundle.sh <App.app>
#
# It reads each Mach-O file's load commands with `otool -l` (the OTOOL
# environment variable names another otool) and fails on
#   - a symbolic link that dangles or leads out of the bundle;
#   - a library loaded by absolute path from outside the system's own
#     /usr/lib and /System (Homebrew's /opt/homebrew, /usr/local, a build tree);
#   - a run path (LC_RPATH) that leads out of the bundle: dyld would search it
#     for every @rpath library, and on a Mac that has something there it would
#     load that instead of the bundle's copy;
#   - an @executable_path, @loader_path or @rpath library that is not in the
#     bundle, or that the path leads out of it to;
#   - a dyld environment variable set in a binary (LC_DYLD_ENVIRONMENT), such
#     as a DYLD_LIBRARY_PATH.
# A dylib's own install name (LC_ID_DYLIB) is a name, not a load, and is not
# checked: macdeployqt leaves the Homebrew name on a library it reached through
# an @rpath reference (libbrotlicommon), and `otool -L` lists that name first.
set -euo pipefail

if [[ $# -ne 1 ]]; then
    echo "usage: $0 <App.app>" >&2
    exit 2
fi
otool=${OTOOL:-otool}
app=$(cd "$1" && pwd -P)
executable="$app/Contents/MacOS/$(basename "$app" .app)"
if [[ ! -f $executable ]]; then
    echo "::error::$executable, the bundle's executable, is missing"
    exit 1
fi

failed=0
fail() {
    echo "::error::$*"
    failed=1
}

# Whether `path` exists and its real path is inside the bundle.
inside() {
    local real
    [[ -e $1 ]] || return 1
    real=$(realpath "$1") || return 1
    [[ $real == "$app"/* ]]
}

# Whether a path exists and leads out of the bundle.
outside() {
    local real
    [[ -e $1 ]] || return 1
    real=$(realpath "$1") || return 1
    [[ $real != "$app"/* && $real != "$app" ]]
}

# `path` with its "." and ".." parts resolved by name, for a path that is not
# there to ask realpath about (macOS's realpath has no -m).
normalize() {
    local part result=""
    local IFS=/
    set -f
    for part in $1; do
        case $part in
            "" | .) ;;
            ..) result=${result%/*} ;;
            *) result="$result/$part" ;;
        esac
    done
    set +f
    echo "${result:-/}"
}

# Whether an absolute path is the system's: /usr/lib or /System, which every
# Mac has (most of it only in dyld's shared cache, not on disk).
system_path() {
    local path
    path=$(normalize "$1")
    [[ $path == /usr/lib || $path == /usr/lib/* || $path == /System/* ]]
}

# The load commands that matter, one per line: "load <name>", "rpath <path>"
# or "environment <variable>=<value>" (LC_DYLD_ENVIRONMENT, which sets dyld's
# search variables from inside the executable).
# A dylib's LC_ID_DYLIB is left out. A universal binary lists each
# architecture's commands; duplicates are dropped.
load_commands() {
    "$otool" -l "$1" | awk '
        $1 == "cmd" { cmd = $2; next }
        ($1 == "name" || $1 == "path") && cmd != "" {
            value = $0
            sub(/^ *(name|path) /, "", value)
            sub(/ \(offset [0-9]+\)$/, "", value)
            if (cmd == "LC_RPATH") {
                print "rpath " value
            } else if (cmd == "LC_DYLD_ENVIRONMENT") {
                print "environment " value
            } else if (cmd ~ /^LC_(LOAD|LOAD_WEAK|REEXPORT|LAZY_LOAD|LOAD_UPWARD)_DYLIB$/) {
                print "load " value
            }
            cmd = ""
        }' | awk '!seen[$0]++'
}

# What dyld makes of an @executable_path or @loader_path prefix.
expand() {
    local path=$1 loader_dir=$2
    case $path in
        @executable_path | @executable_path/*) echo "$(dirname "$executable")${path#@executable_path}" ;;
        @loader_path | @loader_path/*) echo "$loader_dir${path#@loader_path}" ;;
        *) echo "$path" ;;
    esac
}

is_macho() {
    local magic
    magic=$(LC_ALL=C od -An -tx1 -N4 "$1" 2>/dev/null | tr -d ' \n')
    case $magic in
        cffaedfe | cefaedfe | feedfacf | feedface | cafebabe | bebafeca) return 0 ;;
        *) return 1 ;;
    esac
}

# Links first: a link that leads out also lets a loader climb out through it.
while IFS= read -r -d '' link; do
    if ! inside "$link"; then
        fail "$link -> $(readlink "$link") dangles or leads out of the bundle"
    fi
done < <(find "$app" -type l -print0)

binaries=()
while IFS= read -r -d '' file; do
    if is_macho "$file"; then
        binaries+=("$file")
    fi
done < <(find "$app" -type f -print0)
if [[ ${#binaries[@]} -eq 0 ]]; then
    fail "$app holds no Mach-O file"
    exit 1
fi

# Every run path in the bundle that leads to a folder inside it: where an
# @rpath library may be found. Which run paths dyld searches for one load
# depends on the chain of images that loaded it; the start check
# (scripts/check-app-starts.sh) sees the real chain, and this check only asks
# that the library be somewhere a run path of the bundle leads.
# Bash 3.2 (macOS's) has no associative arrays: each binary's commands are
# kept in a file named by its index.
commands=$(mktemp -d)
trap 'rm -rf "$commands"' EXIT
inside_rpaths=()
for i in "${!binaries[@]}"; do
    binary=${binaries[$i]}
    load_commands "$binary" >"$commands/$i"
    while read -r kind value; do
        if [[ $kind == environment ]]; then
            fail "$binary sets dyld's $value"
            continue
        fi
        [[ $kind == rpath ]] || continue
        dir=$(expand "$value" "$(dirname "$binary")")
        if [[ $dir != /* ]]; then
            fail "$binary has the run path $value, which dyld cannot expand in a bundle"
        elif [[ $value == /* ]]; then
            system_path "$value" || fail "$binary searches $value for libraries, outside the bundle"
        elif outside "$dir"; then
            fail "$binary has the run path $value, which leads out of the bundle to $(realpath "$dir")"
        elif inside "$dir"; then
            inside_rpaths+=("$dir")
        elif [[ $(normalize "$dir") != "$app"/* ]]; then
            # Nothing there here, but the folder is outside the bundle:
            # beside the app wherever it is copied to.
            fail "$binary has the run path $value, which leads out of the bundle"
        fi
    done <"$commands/$i"
done

for i in "${!binaries[@]}"; do
    binary=${binaries[$i]}
    loader_dir=$(dirname "$binary")
    while read -r kind value; do
        [[ $kind == load ]] || continue
        case $value in
            @rpath/*)
                found=""
                for dir in ${inside_rpaths[@]+"${inside_rpaths[@]}"}; do
                    if inside "$dir/${value#@rpath/}"; then
                        found=yes
                        break
                    fi
                done
                [[ -n $found ]] || fail "$binary loads $value, which no run path in the bundle leads to"
                ;;
            @executable_path/* | @loader_path/*)
                target=$(expand "$value" "$loader_dir")
                if outside "$target"; then
                    fail "$binary loads $value, which leads out of the bundle to $(realpath "$target")"
                elif ! inside "$target"; then
                    fail "$binary loads $value, which is not in the bundle"
                fi
                ;;
            /*)
                system_path "$value" || fail "$binary loads $value, from outside the bundle"
                ;;
            *)
                fail "$binary loads $value, a path dyld resolves against the working directory"
                ;;
        esac
    done <"$commands/$i"
done

if [[ $failed -ne 0 ]]; then
    echo "FAIL: $app reaches outside itself" >&2
    exit 1
fi
echo "PASS: ${#binaries[@]} Mach-O files in $app load only from the bundle and the system"
