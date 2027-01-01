// faults.h on Windows.

#include "faults.h"

#include <cstring>

namespace axrb::faults {

bool copy(void* to, const void* from, size_t bytes) {
    __try {
        std::memcpy(to, from, bytes);
        return true;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

bool touch(uint64_t start, uint64_t end, uint64_t step) {
    __try {
        for (uint64_t at = start; at < end; at += step) (void)*reinterpret_cast<const volatile uint8_t*>(at);
        return true;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

bool string_length(const char* text, size_t max, size_t* length) {
    __try {
        size_t n = 0;
        while (n < max && text[n]) ++n;
        *length = n;
        return true;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

}  // namespace axrb::faults
