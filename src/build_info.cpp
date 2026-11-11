#include "build_info.h"

namespace casambi {

// This translation unit exists to be recompiled. See include/build_info.h.
const char *build_stamp() { return __DATE__ " " __TIME__; }

}  // namespace casambi
