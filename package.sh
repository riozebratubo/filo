#!/usr/bin/env bash
# package.sh -- the Mac's download: <DIL>/out/Filo-<version>.dmg. (Maczee's
# package.sh, for Filo.)
#
# The disk image holds Filo.app and a link to /Applications to drag it onto.
# There is nothing else to install. Run after a build (./build.sh), or by
# ./build.sh --dmg.
#
#   ./package.sh [--sign ID [--notarize PROFILE]]
#
# --sign ID: the image itself signed with that Developer ID, and with
# --notarize PROFILE (a notarytool keychain profile) notarized and stapled
# too. The app in it has its own signature (DIL's build, or sign.sh's); the
# image is the file that is downloaded.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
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
dil="$(find_dil)"
sign_id="" notary=""
while [ $# -gt 0 ]; do
    case "$1" in
        --sign) sign_id="$2"; shift 2 ;;
        --notarize) notary="$2"; shift 2 ;;
        *) echo "package.sh: unknown option $1" >&2; exit 1 ;;
    esac
done
app="$dil/out/filo-macos/Filo.app"
[ -d "$app" ] || { echo "package.sh: no $app: build first (./build.sh)" >&2; exit 1; }
version="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$app/Contents/Info.plist")"
dmg="$dil/out/Filo-$version.dmg"

stage="$(mktemp -d)"
trap 'rm -rf "$stage"' EXIT
ditto "$app" "$stage/Filo.app"
ln -s /Applications "$stage/Applications"
rm -f "$dmg"
hdiutil create -volname "Filo $version" -srcfolder "$stage" -fs HFS+ -format UDZO -ov "$dmg" >/dev/null
if [ -n "$sign_id" ]; then
    codesign --force --timestamp --sign "$sign_id" "$dmg"
    if [ -n "$notary" ]; then
        xcrun notarytool submit "$dmg" --keychain-profile "$notary" --wait
        xcrun stapler staple "$dmg"
    fi
elif [ -n "$notary" ]; then
    echo "package.sh: --notarize needs --sign" >&2
    exit 1
fi
echo "-> $dmg"
