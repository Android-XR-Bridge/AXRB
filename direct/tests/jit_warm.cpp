// The stateless parts of translation ahead of execution (src/jit_warm.h):
// which mappings it may read code from, and how a profile is keyed.
#include "jit_warm.h"

#include <cstdio>

int main() {
    using namespace axrb;
    using namespace axrb::linux_abi;
    const std::string lib = "/data/app/com.example/lib/arm64/libgame.so";

    // The usual rule (ART): executable file mappings with a path.
    if (!warm_mapping_eligible(PROT_READ_ | PROT_EXEC_, true, lib, false)) return 1;
    if (!warm_mapping_eligible(PROT_READ_ | PROT_WRITE_ | PROT_EXEC_, true, lib, false)) return 2;
    if (warm_mapping_eligible(PROT_READ_, true, lib, false)) return 3;
    if (warm_mapping_eligible(PROT_READ_ | PROT_EXEC_, false, lib, false)) return 4;        // a copy, not the file
    if (warm_mapping_eligible(PROT_READ_ | PROT_EXEC_, true, "[anon:jit]", false)) return 5;
    if (warm_mapping_eligible(PROT_READ_ | PROT_EXEC_, true, "", false)) return 6;

    // Settled code only (HLE): a segment the loader still relocates is
    // writable, and is left alone until it has its final protection.
    if (warm_mapping_eligible(PROT_READ_ | PROT_WRITE_ | PROT_EXEC_, true, lib, true)) return 10;
    if (!warm_mapping_eligible(PROT_READ_ | PROT_EXEC_, true, lib, true)) return 11;
    if (!warm_mapping_eligible(PROT_EXEC_, true, lib, true)) return 12;                     // execute-only code
    if (warm_mapping_eligible(PROT_READ_ | PROT_EXEC_, false, lib, true)) return 13;
    if (warm_mapping_eligible(PROT_READ_ | PROT_WRITE_, true, lib, true)) return 14;
    if (warm_mapping_eligible(PROT_NONE_, true, lib, true)) return 15;

    // Profile offsets are instruction addresses within 4 GiB of a file.
    if (!warm_offset_valid(0) || !warm_offset_valid(0x1234) || !warm_offset_valid(0xfffffffcull)) return 20;
    if (warm_offset_valid(1) || warm_offset_valid(0x1236) || warm_offset_valid(0x100000000ull)) return 21;

    // The fingerprint: FNV-1a (known values), every field counts, and fields
    // do not run together.
    if (warm_fingerprint(kWarmFingerprintSeed, "", 0) != 0xcbf29ce484222325ull) return 30;
    if (warm_fingerprint(kWarmFingerprintSeed, "a", 1) != 0xaf63dc4c8601ec8cull) return 31;
    if (warm_fingerprint(kWarmFingerprintSeed, "foobar", 6) != 0x85944171f73967e8ull) return 32;
    auto library = [](uint64_t hash, const std::string& name, uint64_t size, uint64_t crc) {
        return warm_fingerprint(warm_fingerprint(warm_fingerprint(hash, name), size), crc);
    };
    const uint64_t v1 = library(kWarmFingerprintSeed, "lib/arm64-v8a/libgame.so", 1000, 0x11111111);
    if (v1 != library(kWarmFingerprintSeed, "lib/arm64-v8a/libgame.so", 1000, 0x11111111)) return 33;
    if (v1 == library(kWarmFingerprintSeed, "lib/arm64-v8a/libgame.so", 1000, 0x11111112)) return 34;  // same size, new code
    if (v1 == library(kWarmFingerprintSeed, "lib/arm64-v8a/libgame.so", 1001, 0x11111111)) return 35;
    if (v1 == library(kWarmFingerprintSeed, "lib/arm64-v8a/libgame2.so", 1000, 0x11111111)) return 36;
    if (warm_fingerprint(warm_fingerprint(kWarmFingerprintSeed, std::string("ab")), std::string("c")) ==
        warm_fingerprint(warm_fingerprint(kWarmFingerprintSeed, std::string("a")), std::string("bc")))
        return 37;
    // A library more changes the key as well.
    if (library(v1, "lib/arm64-v8a/libmain.so", 10, 1) == v1) return 38;

    // File names: the app, then the fingerprint; nothing a path could contain.
    if (warm_profile_name("com.example.game", 0x1234) != "com.example.game-0000000000001234") return 40;
    if (warm_profile_name("a/b\\c:d e", 0xffffffffffffffffull) != "a_b_c_d_e-ffffffffffffffff") return 41;
    if (warm_profile_name("", 1) != "program-0000000000000001") return 42;
    if (warm_profile_name("..", 1) != "..-0000000000000001") return 43;  // never alone: no directory
    if (warm_profile_name(std::string(500, 'x'), 1).size() != 96 + 17) return 44;
    if (warm_profile_name("com.example.game", v1) == warm_profile_name("com.example.game", v1 + 1)) return 45;

    std::puts("JIT_WARM_PASS");
}
