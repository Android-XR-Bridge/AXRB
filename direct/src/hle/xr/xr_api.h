#pragma once
// The OpenXR commands as an app of this runtime gets them (libopenxr.cpp),
// for other host libraries that are built on them: XR_APP(xrEndFrame)(session, &info).

#include <openxr/openxr.h>

#include <cstdint>
#include <cstring>
#include <type_traits>

namespace axrb::hle::xr {

// Runs a command with its arguments as 64-bit slots, floats as their bits.
uint64_t run_command(uint32_t id, const uint64_t* slots);
uint32_t find_command(const char* name);  // must exist

template <class F>
struct AppCommand;
template <class... A>
struct AppCommand<XrResult(XRAPI_PTR*)(A...)> {
    uint32_t id;
    template <class T>
    static uint64_t slot(T v) {
        if constexpr (std::is_pointer_v<T>) return reinterpret_cast<uint64_t>(v);
        else if constexpr (std::is_same_v<T, float>) {
            uint32_t bits;
            std::memcpy(&bits, &v, 4);
            return bits;
        } else return static_cast<uint64_t>(v);
    }
    XrResult operator()(A... a) const {
        const uint64_t slots[16] = {slot(a)...};
        return static_cast<XrResult>(static_cast<int32_t>(run_command(id, slots)));
    }
};

}  // namespace axrb::hle::xr

#define XR_APP(command)                                                                       \
    ([]() -> const ::axrb::hle::xr::AppCommand<PFN_##command>& {                              \
        static const ::axrb::hle::xr::AppCommand<PFN_##command> c{::axrb::hle::xr::find_command(#command)}; \
        return c;                                                                             \
    }())
