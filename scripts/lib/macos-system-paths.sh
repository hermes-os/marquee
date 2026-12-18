# What the macOS bundle checks (scripts/check-app-bundle.sh and
# scripts/check-app-starts.sh) count as the system's: a path every Mac has, so
# the bundle need not carry what is there. Sourced; bash 3.2 (macOS's) safe.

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

# Whether an absolute path, its ".." resolved, is on the sealed system volume,
# which only a macOS update writes: /System, /usr, /bin and /sbin. Most of the
# libraries there are only in dyld's shared cache, not on disk. Two places
# under them are not the system's: /usr/local, where Homebrew lives on Intel
# Macs and anyone may install, and /System/Volumes/Data, the firmlink to the
# writable volume that holds /opt/homebrew, /Users and the build.
system_path() {
    local path
    path=$(normalize "$1")
    case $path in
        /usr/local | /usr/local/* | /System/Volumes/Data | /System/Volumes/Data/*) return 1 ;;
        /System/* | /usr/* | /bin/* | /sbin/*) return 0 ;;
    esac
    return 1
}
