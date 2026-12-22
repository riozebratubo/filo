// Which physical disks a path lives on, for the operation queue (src/jobs.h):
// two jobs that share a disk run one after the other, as TeraCopy does.
//
// A local volume is the disks under it (IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS:
// C: and D: on one SSD share "disk:0"; a volume spanning two disks has both).
// A network path -- a UNC path or a mapped drive -- is one "disk" per server.
// What cannot be told is its volume's own name. Answers are kept per volume.
#pragma once

#include <string>
#include <vector>

namespace fx {
namespace disks {

// The keys of the disks under `path` ("disk:0", "net:server", "vol:..."); empty
// for a place the shell shows (not a file-system path).
std::vector<std::wstring> keys_of(const std::wstring& path);

// Volumes came or went: every path's disks are asked again (a stick in a
// letter another stick had is another disk).
void forget_all();

// Whether two file-system paths are on one volume (a move between them is a rename).
bool same_volume(const std::wstring& a, const std::wstring& b);

} // namespace disks
} // namespace fx
