#!/bin/sh
# Builds Filo for this computer's system (Linux or macOS) with the DIL checkout
# beside this folder, or the one DIL_ROOT names:
#
#     ./build.sh                      for the system this runs on
#     ./build.sh --platform linux     ...or any of DIL's own build.sh options
#
# On macOS the app is then signed with this Mac's own identity (sign.sh), the
# same at every build, so what macOS was told to allow Filo -- Full Disk
# Access, your folders -- holds from one build to the next; DIL's own ad hoc
# signature is another one each time. Not with --sign ID (a Developer ID's
# build), --debug, or --adhoc (DIL's signature left as it is).
here=$(cd "$(dirname "$0")" && pwd)
# The DIL checkout: DIL_ROOT, else the one dil-root.txt names (the nearest at or above this folder),
# else one at or above this folder, or a dil/ beside one of those (as find-dil.cmake looks).
find_dil() {
    if [ -n "${DIL_ROOT:-}" ]; then echo "$DIL_ROOT"; return; fi
    d=$here
    while :; do
        if [ -f "$d/dil-root.txt" ]; then
            line=$(sed -e 's/\r$//' -e 's/^[[:space:]]*//' -e 's/[[:space:]]*$//' "$d/dil-root.txt" | grep -v -e '^#' -e '^$' | head -n 1)
            case "$line" in "") ;; /*) echo "$line"; return ;; *) echo "$d/$line"; return ;; esac
        fi
        [ "$d" = / ] && break
        d=$(dirname "$d")
    done
    d=$here
    while :; do
        if [ -f "$d/dil-use.cmake" ]; then echo "$d"; return; fi
        if [ -f "$d/dil/dil-use.cmake" ]; then echo "$d/dil"; return; fi
        [ "$d" = / ] && break
        d=$(dirname "$d")
    done
    echo "$here/../dil"
}
dil=$(find_dil)
if [ ! -x "$dil/build.sh" ]; then
    echo "build.sh: no DIL checkout at $dil (set DIL_ROOT, or name it in dil-root.txt)" >&2
    exit 1
fi
# No --platform among the arguments: this system's, whatever else was given.
# (It was added only when there were no arguments at all: "./build.sh --dmg"
# and "./build.sh --run" went to DIL's build with no platform -- its default,
# Android -- and a Mac's was neither signed nor made into a disk image.)
given=0
for a in "$@"; do
    [ "$a" = --platform ] && given=1
done
if [ "$given" = 0 ]; then
    case "$(uname -s)" in
        Darwin) set -- --platform macos "$@" ;;
        *) set -- --platform linux "$@" ;;
    esac
fi

# What was asked, and the arguments again without the ones that are this
# script's to do after the signing (--run, the zip) or its own (--adhoc).
platform='' own=1 run=0 zip=1 dmg=0 prev='' n=$#
for a in "$@"; do
    [ "$prev" = --platform ] && platform=$a
    keep=1
    case "$a" in
        --sign | --debug) own=0 ;;
        --adhoc) own=0; keep=0 ;;
        --dmg) dmg=1; keep=0 ;;   # macOS: the disk image too (package.sh)
    esac
    [ "$keep" = 1 ] && set -- "$@" "$a"
    prev=$a
done
shift "$n"
if [ "$platform" != macos ] || [ "$own" = 0 ]; then
    if [ "$platform" = macos ] && [ "$dmg" = 1 ]; then
        "$dil/build.sh" --project "$here" "$@" || exit $?
        DIL_ROOT="$dil" exec "$here/package.sh"
    fi
    exec "$dil/build.sh" --project "$here" "$@"
fi
n=$#
for a in "$@"; do
    case "$a" in
        --run) run=1 ;;
        --no-zip) zip=0 ;;
        *) set -- "$@" "$a" ;;
    esac
done
shift "$n"
"$dil/build.sh" --project "$here" "$@" --no-zip || exit $?
app="$dil/out/filo-macos/Filo.app"
"$here/sign.sh" "$app" || exit $?
if [ "$zip" = 1 ]; then
    rm -f "$dil/out/filo-macos.zip"
    ditto -c -k --keepParent "$app" "$dil/out/filo-macos.zip" || exit $?
    echo "-> $dil/out/filo-macos.zip"
fi
if [ "$dmg" = 1 ]; then
    DIL_ROOT="$dil" "$here/package.sh" || exit $?
fi
[ "$run" = 0 ] || open "$app"
