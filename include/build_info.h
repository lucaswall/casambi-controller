#pragma once
// Which image is actually on the board.
//
// The stamp lives alone in build_info.cpp and `make` deletes that object before every build:
// an incremental build would otherwise report when that file was last edited rather than when
// the image was built. Touching it is not enough — SCons decides by content hash, not mtime.

namespace casambi {

const char *build_stamp();

}  // namespace casambi
