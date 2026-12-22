// Digitalis makes x86-64 code for Windows only (digitalis/). Hosts without it
// have Dynarmic, and AXRB_DIRECT_TRANSLATOR=digitalis is an error.

#include "../digitalis/digitalis.h"

#include <stdexcept>

namespace axrb::digitalis {

Engine* create(Callbacks) { throw std::runtime_error("Digitalis is not part of this build; unset AXRB_DIRECT_TRANSLATOR"); }
void destroy(Engine*) {}
Result run(Engine*, Registers*, uint32_t) { return {Stop::Yield}; }
void clear_cache(Engine*) {}
void invalidate_cache(Engine*, uint64_t, uint64_t) {}
void interrupt(Engine*) {}
void clear_interrupt(Engine*) {}
uint64_t translated_blocks(const Engine*) { return 0; }
uint64_t interpreted_instructions(const Engine*) { return 0; }
uint64_t optimized_blocks(const Engine*) { return 0; }
uint64_t guest_pc_for_host_code(Engine*, const void*, bool*, uint64_t*, uint32_t*) { return ~uint64_t{0}; }
Ahead precompile(Engine*, uint64_t) { return Ahead::Failed; }
size_t code_bytes(const Engine*) { return 0; }

}  // namespace axrb::digitalis
