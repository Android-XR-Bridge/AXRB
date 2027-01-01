// The libraries of the modules in this build (module.h), by module name.

#include "hle.h"
#include "module.h"

#include "../log.h"

#if AXRB_HLE_XR
#include "xr/xr_libraries.h"
#endif

namespace axrb::hle {

void register_module_libraries(const Module& module) {
#if AXRB_HLE_XR
    if (module.name == "xr") return xr::register_libraries();
#endif
    LOGE("hle", "module %s has no libraries", module.name.c_str());
}

}  // namespace axrb::hle
