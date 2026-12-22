#pragma once

#include "linux.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace axrb {

struct GuestThread;

// Translation ahead of execution, so that a game does not stall on the
// translation of code it is about to run. Translator threads compile blocks
// into the translators of guest threads, on other cores, while those run:
//  - threads of the same name (an engine's job workers) run the same code: a
//    block two of them executed is compiled for the others;
//  - the blocks a game executes are recorded by library and offset in
//    `profile`; in the next runs they are compiled for the threads of the
//    same name in the order they were first needed, ahead of the threads.
// Speculative translation never fills the code cache. Both translators: for
// Digitalis, first-tier regions wait to be installed until the thread reaches
// them, with a profile of their own. AXRB_DIRECT_JIT_WARM=0 disables it; an
// empty `profile` disables only the recording.
struct WarmOptions {
    // For runtimes whose own loader maps and relocates libraries (the HLE
    // runtime: its loader keeps code segments writable until a library is
    // relocated, and changes their protection without invalidating
    // translations). Only code in file-backed mappings that are executable and
    // no longer writable is recorded or compiled ahead; a block is checked
    // again when it is compiled.
    bool settled_code_only = false;
};
void warm_start(const std::wstring& profile, const WarmOptions& options = {});
// Called by a thread's translator when it compiled a block during execution,
// and when a block compiled ahead of execution runs for the first time.
void warm_block_compiled(GuestThread& thread, uint64_t pc, uint32_t fpcr, uint64_t nanoseconds);
void warm_block_used(GuestThread& thread, uint64_t pc, uint32_t fpcr);

// --- without state (tests/jit_warm.cpp) -----------------------------------------

// Whether blocks of a mapping are recorded in the profile and compiled ahead.
inline bool warm_mapping_eligible(uint32_t prot, bool file_backed, const std::string& name, bool settled_code_only) {
    if (!(prot & linux_abi::PROT_EXEC_) || !file_backed || name.empty() || name[0] != '/') return false;
    return !settled_code_only || !(prot & linux_abi::PROT_WRITE_);
}

// A profile's file offset can be a block's: A64 instructions are words. (A
// profile of another build of a library is harmless: the code mapped now is
// what gets translated, at worst blocks that never run.)
inline bool warm_offset_valid(uint64_t offset) { return offset <= UINT32_MAX && (offset & 3) == 0; }

// FNV-1a over what identifies an app's native code; begin with kWarmFingerprintSeed.
constexpr uint64_t kWarmFingerprintSeed = 0xcbf29ce484222325ull;
inline uint64_t warm_fingerprint(uint64_t hash, const void* data, size_t size) {
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (size_t i = 0; i < size; ++i) hash = (hash ^ bytes[i]) * 0x100000001b3ull;
    return hash;
}
// Strings and integers with their length, so that fields cannot run together.
inline uint64_t warm_fingerprint(uint64_t hash, const std::string& text) {
    const uint64_t length = text.size();
    return warm_fingerprint(warm_fingerprint(hash, &length, sizeof length), text.data(), text.size());
}
inline uint64_t warm_fingerprint(uint64_t hash, uint64_t value) { return warm_fingerprint(hash, &value, sizeof value); }

// The fingerprint of an app's native libraries as its APK's directory has them
// (names, sizes, CRC-32s), in any order: what both the translation profile and
// the extracted copies of the libraries (hle/native_libs.h) are keyed by, so
// that neither outlives the code it was made for. (A repackaged APK with the
// same libraries keeps both.)
struct WarmLibrary {
    std::string name;  // the entry's full name: lib/arm64-v8a/libgame.so
    uint64_t size = 0;
    uint32_t crc32 = 0;
};
inline uint64_t warm_library_fingerprint(std::vector<WarmLibrary> libraries) {
    std::sort(libraries.begin(), libraries.end(), [](const WarmLibrary& a, const WarmLibrary& b) {
        if (a.name != b.name) return a.name < b.name;
        return a.size != b.size ? a.size < b.size : a.crc32 < b.crc32;
    });
    uint64_t hash = kWarmFingerprintSeed;
    for (const WarmLibrary& library : libraries) {
        hash = warm_fingerprint(hash, library.name);
        hash = warm_fingerprint(hash, library.size);
        hash = warm_fingerprint(hash, static_cast<uint64_t>(library.crc32));
    }
    return hash;
}

// The profile's file name (without extension) for an app and the fingerprint
// of its native code: another version of the app gets another profile.
inline std::string warm_profile_name(std::string app, uint64_t fingerprint) {
    for (char& c : app)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == '_' || c == '-')) c = '_';
    if (app.empty()) app = "program";
    if (app.size() > 96) app.resize(96);
    char hex[20];
    std::snprintf(hex, sizeof hex, "-%016llx", static_cast<unsigned long long>(fingerprint));
    return app + hex;
}

}  // namespace axrb
