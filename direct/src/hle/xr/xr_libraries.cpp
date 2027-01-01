#include "xr_libraries.h"

namespace axrb::hle::xr {

void register_libraries() {
    register_libopenxr();
    register_libovrplatform();
    register_libvrapi();
}

}  // namespace axrb::hle::xr
