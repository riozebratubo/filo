// The script that works a build (src/posix/drive_posix.cpp): started by the
// bridge's listen(), once the first window can be asked for.
#pragma once

namespace fx {
namespace bridge {
namespace sys {

// FILO_SHOT / FILO_DRIVE, when the environment has them: their steps, from a
// thread of its own, each on the frame thread. Nothing without them.
void start_drive();

} // namespace sys
} // namespace bridge
} // namespace fx
