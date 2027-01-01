// The profiler's units, cadence, translated-block cache and guest address
// mapping (src/profiler_support.h).
#include "profiler_support.h"

#include <cstdio>
#include <map>
#include <string>

using namespace axrb::profiler;

namespace {

int failures = 0;
#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            std::printf("FAILED line %d: %s\n", __LINE__, #condition); \
            ++failures; \
        } \
    } while (0)

bool near(double a, double b) { return a > b - 1e-9 && a < b + 1e-9; }

void put(std::vector<uint8_t>& image, size_t at, uint64_t value, size_t bytes) {
    if (image.size() < at + bytes) image.resize(at + bytes);
    std::memcpy(image.data() + at, &value, bytes);
}

// An ELF64 header with these PT_LOAD segments (and a PT_DYNAMIC between them).
std::vector<uint8_t> elf(const std::vector<ElfLoad>& loads) {
    std::vector<uint8_t> image(64);
    std::memcpy(image.data(), "\x7f" "ELF\x02\x01\x01", 7);
    put(image, 0x20, 64, 8);   // e_phoff
    put(image, 0x36, 56, 2);   // e_phentsize
    put(image, 0x38, loads.size() + 1, 2);
    size_t at = 64;
    auto header = [&](uint32_t type, const ElfLoad& load) {
        put(image, at, type, 4);
        put(image, at + 8, load.offset, 8);
        put(image, at + 16, load.vaddr, 8);
        put(image, at + 24, load.vaddr, 8);
        put(image, at + 32, load.file_size, 8);
        put(image, at + 40, load.memory_size, 8);
        put(image, at + 48, 0x4000, 8);
        at += 56;
    };
    for (size_t i = 0; i < loads.size(); ++i) {
        if (i == 1) header(2, {0x12f0000, 0x12f8000, 0x200, 0x200});
        header(1, loads[i]);
    }
    return image;
}

// libunity.so of Unity 2022.3.62f3 (arm64): each segment's virtual address is
// 0x4000 further from its file offset than the one before.
const std::vector<ElfLoad> kUnity = {
    {0x0, 0x0, 0x3e6af4, 0x3e6af4},
    {0x3e6b00, 0x3eab00, 0xef1c80, 0xef1c80},
    {0x12d8780, 0x12e0780, 0x4a288, 0x4a288},
    {0x1322a10, 0x132ea10, 0x19fe0, 0x104e90},
};

void units() {
    // A report in which total was divided by 1000 and the parts were not
    // showed functions at 1882.6%; and 1500 addresses of 0.9 ms each, divided
    // one by one, showed a function with 1350 ms as 0.
    const uint64_t total_us = 45817000, function_us = 862554;
    CHECK(near(to_ms(function_us), 862.554));
    CHECK(percent(function_us, total_us) > 1.88 && percent(function_us, total_us) < 1.89);
    std::map<std::string, uint64_t> functions;
    uint64_t sum = 0;
    for (int address = 0; address < 1500; ++address) {
        functions["module!function"] += 900;
        sum += 900;
    }
    CHECK(near(to_ms(functions["module!function"]), 1350.0));
    CHECK(near(percent(functions["module!function"], sum), 100.0));
    CHECK(percent(5, 0) == 0.0);
    CHECK(percent(0, 7) == 0.0);
    CHECK(near(percent(7, 7), 100.0));
}

void cadence() {
    CHECK(sampling_hz(nullptr) == kDefaultHz);
    CHECK(sampling_hz("") == kDefaultHz);
    CHECK(sampling_hz("1000") == 1000);
    CHECK(sampling_hz("100") == 100);
    CHECK(sampling_hz("1") == 1);
    CHECK(sampling_hz("62.5") == 63);
    CHECK(sampling_hz("0") == kDefaultHz);
    CHECK(sampling_hz("-5") == kDefaultHz);
    CHECK(sampling_hz("5000") == kDefaultHz);
    CHECK(sampling_hz("fast") == kDefaultHz);
    CHECK(sampling_hz("100x") == kDefaultHz);
    CHECK(sampling_hz("nan") == kDefaultHz);
    for (int hz : {1, 60, 250, 1000}) {
        const uint64_t interval = 1000000ull / hz;
        uint64_t sum = 0, least = ~0ull, most = 0;
        uint32_t random = 12345;
        const int n = 100000;
        for (int i = 0; i < n; ++i) {
            random ^= random << 13;
            random ^= random >> 17;
            random ^= random << 5;
            const uint64_t next = next_interval_us(hz, random);
            sum += next;
            least = std::min(least, next);
            most = std::max(most, next);
        }
        CHECK(least >= interval - interval / 4 - 1 && least > 0);
        CHECK(most <= interval + interval / 4 + 1);
        CHECK(most > least);  // does not stay in step with anything
        const double mean = static_cast<double>(sum) / n;
        CHECK(mean > interval * 0.98 && mean < interval * 1.02);
    }
}

void modules() {
    ModuleRanges ranges;
    CHECK(!ranges.contains(0x1000));
    ranges.assign({{0x7ff600000000, 0x7ff600c00000}, {0x1000, 0x2000}, {0x7ffa00000000, 0x7ffa00010000}});
    CHECK(ranges.size() == 3);
    CHECK(ranges.contains(0x1000) && ranges.contains(0x1fff));
    CHECK(!ranges.contains(0xfff) && !ranges.contains(0x2000));
    CHECK(ranges.contains(0x7ff600000000) && ranges.contains(0x7ff600bfffff));
    CHECK(!ranges.contains(0x7ff600c00000));
    CHECK(!ranges.contains(0x1f660c2bed4));  // translated code
    CHECK(ranges.contains(0x7ffa0000ffff) && !ranges.contains(0x7ffa00010000));
}

void blocks() {
    BlockIndex index;
    CHECK(!index.find(0x1000));
    CHECK(index.insert({0x1000, 0x1040, 0xa000, 11, 0}));
    CHECK(index.insert({0x3000, 0x3100, 0xc000, 33, 2}));
    CHECK(index.insert({0x2000, 0x2010, 0xb000, 22, 1}));
    CHECK(index.size() == 3);
    CHECK(!index.find(0xfff));
    CHECK(index.find(0x1000) && index.find(0x1000)->guest_pc == 0xa000);
    CHECK(index.find(0x103f) && index.find(0x103f)->hash == 11);
    CHECK(!index.find(0x1040));   // the gap after a block
    CHECK(!index.find(0x1fff));
    CHECK(index.find(0x200f) && index.find(0x200f)->tier == 1);
    CHECK(!index.find(0x2010));
    CHECK(index.find(0x30ff) && index.find(0x30ff)->guest_pc == 0xc000);
    CHECK(!index.find(0x3100) && !index.find(~0ull));
    // An empty block has no address to find it by.
    CHECK(!index.insert({0x5000, 0x5000, 1, 1, 0}));
    CHECK(!index.insert({0x5000, 0x4000, 1, 1, 0}));
    CHECK(index.size() == 3);
    // The translator emptied its cache: a new block over the end of one and
    // the start of the next replaces both, and the same block again itself.
    CHECK(index.insert({0x1020, 0x2008, 0xd000, 44, 0}));
    CHECK(index.size() == 2);
    CHECK(!index.find(0x1000) && !index.find(0x200f));
    CHECK(index.find(0x1020) && index.find(0x2007) && index.find(0x2007)->guest_pc == 0xd000);
    CHECK(index.insert({0x1020, 0x2008, 0xe000, 55, 0}));
    CHECK(index.size() == 2 && index.find(0x1500)->guest_pc == 0xe000 && index.find(0x1500)->hash == 55);
    // Blocks that touch do not overlap.
    CHECK(index.insert({0x2008, 0x2010, 0xf000, 66, 0}));
    CHECK(index.size() == 3 && index.find(0x2007)->guest_pc == 0xe000 && index.find(0x2008)->guest_pc == 0xf000);
    // Many, in no order, all found; none where there is none.
    BlockIndex many;
    for (uint64_t i = 0; i < 5000; ++i) {
        const uint64_t slot = (i * 7919) % 5000;
        CHECK(many.insert({0x100000 + slot * 64, 0x100000 + slot * 64 + 48, slot, slot + 1, 0}));
    }
    CHECK(many.size() == 5000);
    bool all = true;
    for (uint64_t slot = 0; slot < 5000; ++slot) {
        const TranslatedBlock* block = many.find(0x100000 + slot * 64 + 47);
        all = all && block && block->guest_pc == slot && !many.find(0x100000 + slot * 64 + 48);
    }
    CHECK(all);

    // The hash tells a block's code from what is at its address later.
    const uint8_t code[] = {0x49, 0x8b, 0x47, 0x10, 0x48, 0x83, 0xc0, 0x04};
    uint8_t patched[sizeof code];
    std::memcpy(patched, code, sizeof code);
    patched[7] = 0x08;
    CHECK(code_hash(code, sizeof code) == code_hash(code, sizeof code));
    CHECK(code_hash(code, sizeof code) != code_hash(patched, sizeof code));
    CHECK(code_hash(code, sizeof code) != code_hash(code, sizeof code - 1));
    CHECK(code_hash(code, 0) != 0);  // 0 is "could not read"
}

void addresses() {
    const std::vector<uint8_t> image = elf(kUnity);
    const std::vector<ElfLoad> loads = elf_loads(image.data(), image.size());
    CHECK(loads.size() == 4);  // the PT_DYNAMIC header is not one
    if (loads.size() == 4) {
        CHECK(loads[1].offset == 0x3e6b00 && loads[1].vaddr == 0x3eab00 && loads[1].file_size == 0xef1c80);
        CHECK(loads[3].memory_size == 0x104e90);
    }
    // The executable segment as the runtime maps it: whole pages from 0x3e6000.
    uint64_t delta = 0;
    CHECK(elf_vaddr_delta(loads, 0x3e6000, 0xef3000, &delta) && delta == 0x4000);
    // libunity.so+0x484108 (a crash's pc in the log) is at file offset 0x480108.
    CHECK(0x480108 + delta == 0x484108);
    // The same mapping at a load address: an address minus the load address is the virtual address.
    const uint64_t mapping = 0x55d274e000, load_address = mapping - (0x3e6000 + delta);
    CHECK(load_address == 0x55d2364000);
    CHECK(mapping + (0x480108 - 0x3e6000) - load_address == 0x484108);
    // The first segment, and a part of the executable one (after an mprotect split).
    CHECK(elf_vaddr_delta(loads, 0, 0x3e7000, &delta) && delta == 0);
    CHECK(elf_vaddr_delta(loads, 0x480000, 0x1000, &delta) && delta == 0x4000);
    // The page both segments have bytes in belongs to the one with more of it.
    CHECK(elf_vaddr_delta(loads, 0x3e6000, 0x1000, &delta) && delta == 0);
    CHECK(elf_vaddr_delta(loads, 0x12d8000, 0x4b000, &delta) && delta == 0x8000);
    CHECK(elf_vaddr_delta(loads, 0x1322000, 0x1b000, &delta) && delta == 0xc000);
    // Past the file's segments, and an empty mapping.
    CHECK(!elf_vaddr_delta(loads, 0x2000000, 0x1000, &delta));
    CHECK(!elf_vaddr_delta(loads, 0x480000, 0, &delta));
    CHECK(!elf_vaddr_delta({}, 0x480000, 0x1000, &delta));

    // Not an ELF64 little-endian image, or one whose headers are cut off.
    std::vector<uint8_t> other = image;
    other[0] = 'M';
    CHECK(elf_loads(other.data(), other.size()).empty());
    other = image;
    other[4] = 1;  // ELFCLASS32
    CHECK(elf_loads(other.data(), other.size()).empty());
    other = image;
    other[5] = 2;  // big-endian
    CHECK(elf_loads(other.data(), other.size()).empty());
    CHECK(elf_loads(image.data(), 63).empty());
    CHECK(elf_loads(image.data(), image.size() - 1).empty());
    CHECK(elf_loads(image.data(), 64 + 56).empty());
    other = image;
    put(other, 0x20, 1 << 20, 8);  // program headers past what was read
    CHECK(elf_loads(other.data(), other.size()).empty());
    other = image;
    put(other, 0x36, 8, 2);  // entries too small to be program headers
    CHECK(elf_loads(other.data(), other.size()).empty());
}

}  // namespace

int main() {
    units();
    cadence();
    modules();
    blocks();
    addresses();
    if (failures) return 1;
    std::puts("PROFILER_SUPPORT_PASS");
}
