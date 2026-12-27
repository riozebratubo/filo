#!/usr/bin/env bash
# Filo's Mac backends tried by themselves, without the app:
#
#   listing_check   the folder read (getattrlistbulk) against readdir + lstat
#   fileops_check   one item's calls: a copy told, stopped and carried on; a
#                   file never copied onto itself; a full volume; the helper
#
#   tools/mac-test/run.sh [<a folder on another volume> [<a folder on a volume with under 8 MB free>]]
#
# Both are built into a folder of their own under $TMPDIR and work in it;
# nothing outside it and the folders named is written. Other volumes to try
# with are made by `hdiutil create -size 96m -fs APFS -volname FiloTest x.dmg`
# and `hdiutil attach x.dmg`.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
filo="$(cd "$here/../.." && pwd)"
work="$(mktemp -d "${TMPDIR:-/tmp}/filo-mac-test.XXXXXX")"
cxx=(clang++ -std=c++20 -O1 -I "$filo")

"${cxx[@]}" "$here/listing_check.cpp" "$filo/src/posix/listing_posix.cpp" "$filo/src/posix/os_posix.cpp" -o "$work/listing_check"
"${cxx[@]}" "$here/fileops_check.cpp" "$filo/src/posix/fileops_posix.cpp" "$filo/src/posix/os_posix.cpp" "$filo/src/mac/disks_mac.cpp" \
    -framework CoreFoundation -framework DiskArbitration -framework IOKit -o "$work/fileops_check"

# A folder of what a read has to tell apart.
t="$work/tree"
mkdir -p "$t/dir" "$t/My App.app/Contents" "$t/.hiddendir" "$t/many"
( cd "$t"
  echo hello > file.txt; echo x > .dotfile; ln -s dir linkdir; ln -s file.txt linkfile; ln -s nowhere broken; mkfifo pipe
  echo ro > readonly.txt; chmod 444 readonly.txt; echo h > flagged.txt; chflags hidden flagged.txt
  echo n > noext; mkdir "dir.with.dots"; touch -t 199901021504.05 old.txt; : > .DS_Store
  for i in $(seq 1 3000); do : > "many/f$i.dat"; done )

bad=0
"$work/listing_check" "$t" "$t/many" / /Applications /usr/bin "$HOME" /Volumes /Library /private || bad=1
mkdir -p "$work/ops"
"$work/fileops_check" "$work/ops" "$@" || bad=1
echo "(left in $work)"
exit $bad
