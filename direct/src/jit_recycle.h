#pragma once

#include <dynarmic/interface/A64/a64.h>

namespace axrb {

// Before another guest thread goes on with a translator and the code in it:
// nothing of the thread before stays, neither registers, flags, FPCR and FPSR
// nor an exclusive reservation, predicted returns or a halt. The translator is
// not running. Tested by `jitfuzz recycle`.
inline void recycle_jit(Dynarmic::A64::Jit& jit) {
    jit.Reset();
    jit.ClearHalt(static_cast<Dynarmic::HaltReason>(~0u));  // on arm64 Reset leaves them
    // InvalidateCacheRange only asks for it, with a halt. What the thread
    // before had asked for and never ran to see done is still due.
    jit.HaltExecution(Dynarmic::HaltReason::CacheInvalidation);
}

}  // namespace axrb
