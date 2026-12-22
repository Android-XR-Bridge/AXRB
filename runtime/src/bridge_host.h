#pragma once
#if defined(__ANDROID__)
#include <sys/system_properties.h>
#include <cstring>

namespace axrb::runtime {

// The host bridge's IPv4 address when poses and frames go to it directly over
// TCP: debug.axrb.bridge_host (Waydroid: the container's gateway, set by the
// Linux setup), else 10.0.2.2 on the Android emulator (also AXRB Direct, which
// reports ro.hardware=ranchu). nullptr elsewhere (a device with the local proxy).
inline const char* direct_bridge_host()
{
    static const char* const host = [] {
        static char configured[PROP_VALUE_MAX]{};
        __system_property_get("debug.axrb.bridge_host", configured);
        if (configured[0]) return static_cast<const char*>(configured);
        char hardware[PROP_VALUE_MAX]{};
        __system_property_get("ro.hardware", hardware);
        if (std::strcmp(hardware, "ranchu") == 0 || std::strcmp(hardware, "goldfish") == 0) return "10.0.2.2";
        return static_cast<const char*>(nullptr);
    }();
    return host;
}

}  // namespace axrb::runtime
#endif
