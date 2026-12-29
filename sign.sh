#!/usr/bin/env bash
# sign.sh APP -- signs a Filo.app with a local, self-signed identity ("Filo
# Local Signing"), the same on every build. (Maczee's sign.sh, for Filo.)
#
# Why: macOS keeps what a program was allowed (Full Disk Access, the Documents,
# Desktop and Downloads folders, removable and network volumes) by the app's
# signature. An ad hoc signature (DIL's default) is another one at every
# build, so a rebuilt Filo lost them all -- while System Settings still showed
# Full Disk Access switched on. Signed by one certificate, what was allowed
# once holds for every build after.
#
# The identity lives in a keychain of its own, made at the first run:
# ~/Library/Keychains/filo-dev.keychain-db. Its password is this Mac's own,
# made at random and kept beside it in filo-dev.pass (yours alone to read):
# whatever signs with this certificate is, to macOS, Filo, Full Disk Access
# included. The keychain is unlocked and on the keychain search list only
# while codesign runs, and locked again after; the login keychain is never
# touched. Not for distribution: that is Developer ID (DIL's build.sh
# --sign ID, after which this script is not run).
#
# Keep a copy of that keychain if builds signed with it are given to anyone:
# what they allowed Filo is tied to its certificate, and a build signed by
# another (a new Mac, the keychain lost) starts over on every Mac.
set -euo pipefail
app="$1"
kc="$HOME/Library/Keychains/filo-dev.keychain-db"
passfile="$HOME/Library/Keychains/filo-dev.pass"
name="Filo Local Signing"

new_pass() { /usr/bin/openssl rand -hex 24; }
# Written whole or not at all, and never readable by anyone else.
keep_pass() { (umask 077; printf '%s\n' "$1" > "$passfile.tmp") && mv -f "$passfile.tmp" "$passfile"; }

if [ -f "$kc" ] && [ ! -f "$passfile" ]; then
    echo "sign.sh: $kc is there without its password ($passfile). Delete the keychain to have a new identity made (what Filo was allowed starts over), or put the password back." >&2
    exit 1
elif [ -f "$passfile" ]; then
    pass="$(head -n 1 "$passfile")"
else
    pass="$(new_pass)"
fi

if [ ! -f "$kc" ]; then
    echo "sign.sh: making the local signing identity ($kc)"
    tmp="$(mktemp -d)"
    # A step that fails takes the half-made keychain with it: left behind (the
    # file there, no identity in it), every later run would skip this block
    # and fail at codesign until it was deleted by hand.
    trap 'rm -rf "$tmp"; security delete-keychain "$kc" 2>/dev/null || rm -f "$kc"; rm -f "$passfile"' EXIT
    cat > "$tmp/cfg" <<CFG
[req]
distinguished_name=dn
x509_extensions=ext
prompt=no
[dn]
CN=$name
[ext]
basicConstraints=critical,CA:false
keyUsage=critical,digitalSignature
extendedKeyUsage=critical,codeSigning
CFG
    # macOS' own openssl (LibreSSL), by its path: another one first on PATH
    # (OpenSSL 3 from Homebrew, conda, MacPorts) writes a PKCS#12 that
    # `security import` refuses.
    /usr/bin/openssl req -x509 -newkey rsa:2048 -nodes -keyout "$tmp/key.pem" -out "$tmp/cert.pem" -days 7300 \
        -config "$tmp/cfg"
    /usr/bin/openssl pkcs12 -export -inkey "$tmp/key.pem" -in "$tmp/cert.pem" -out "$tmp/id.p12" -passout pass:fx
    keep_pass "$pass"
    security create-keychain -p "$pass" "$kc"
    security set-keychain-settings "$kc"   # no timed lock: locked below, as each run ends
    security unlock-keychain -p "$pass" "$kc"
    security import "$tmp/id.p12" -k "$kc" -P fx -T /usr/bin/codesign >/dev/null
    security set-key-partition-list -S apple-tool:,apple: -s -k "$pass" "$kc" >/dev/null
    rm -rf "$tmp"   # the key is in the keychain now: no copy left in a file
    trap - EXIT
fi

security unlock-keychain -p "$pass" "$kc"
before=()
while IFS= read -r k; do
    k="${k//\"/}"; k="${k#"${k%%[![:space:]]*}"}"
    [ -n "$k" ] && before+=("$k")
done < <(security list-keychains -d user)
# ${before[@]+...}: macOS' bash 3.2 calls an empty array unbound under set -u.
restore() {
    security list-keychains -d user -s ${before[@]+"${before[@]}"}
    security lock-keychain "$kc" 2>/dev/null || true   # its key usable only while this runs
}
trap restore EXIT
security list-keychains -d user -s ${before[@]+"${before[@]}"} "$kc"
codesign --force --deep --sign "$name" "$app"
echo "signed: $(codesign -dr - "$app" 2>&1 | sed -n 's/^designated => //p')"
