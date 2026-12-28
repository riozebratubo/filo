#!/bin/sh
# Builds Filo for this computer's system (Linux or macOS) with the DIL checkout
# beside this folder, or the one DIL_ROOT names:
#
#     ./build.sh                      for the system this runs on
#     ./build.sh --platform linux     ...or any of DIL's own build.sh options
#
here=$(cd "$(dirname "$0")" && pwd)
dil=${DIL_ROOT:-$here/../dil}
if [ ! -x "$dil/build.sh" ]; then
    echo "build.sh: no DIL checkout at $dil (set DIL_ROOT)" >&2
    exit 1
fi
if [ $# -eq 0 ]; then
    case "$(uname -s)" in
        Darwin) set -- --platform macos ;;
        *) set -- --platform linux ;;
    esac
fi
exec "$dil/build.sh" --project "$here" "$@"
