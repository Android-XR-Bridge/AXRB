// The decoder's lookup table (Dynarmic's A64::GetDecodeTable) is the same with
// the loop that copies every matcher and with the one that does not, which
// A64::PrepareDecoder uses for the HLE runtime: every one of the 4096 entries
// has the same matchers in the same order. Prints JIT_DECODER_PASS.
//
// Uses Dynarmic's internal headers, as jit_block_jumps.cpp does.

#include <dynarmic/frontend/A64/decoder/a64.h>
#include <dynarmic/frontend/A64/translate/impl/impl.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <set>
#include <string>
#include <tuple>

int main() {
    using Visitor = Dynarmic::A64::TranslatorVisitor;
    const auto timed = [](bool by_reference) {
        const auto start = std::chrono::steady_clock::now();
        auto table = Dynarmic::A64::GetDecodeTable<Visitor>(by_reference);
        const std::chrono::duration<double, std::milli> taken = std::chrono::steady_clock::now() - start;
        std::printf("%s: %.1f ms\n", by_reference ? "by reference" : "with copies", taken.count());
        return table;
    };
    const auto copies = timed(false), references = timed(true);
    // Mask, expected value and name are one instruction's, and with it the
    // function that translates it: no entry has the same three twice.
    using Instruction = std::tuple<uint32_t, uint32_t, std::string>;
    const auto instruction = [](const auto& matcher) { return Instruction{matcher.GetMask(), matcher.GetExpected(), matcher.GetName()}; };
    std::set<Instruction> instructions;
    size_t matchers = 0, failures = 0;
    for (size_t i = 0; i < copies.size(); ++i) {
        std::set<Instruction> entry;
        bool same = copies[i].size() == references[i].size();
        for (size_t j = 0; same && j < copies[i].size(); ++j) {
            same = instruction(copies[i][j]) == instruction(references[i][j]) && entry.insert(instruction(copies[i][j])).second;
            ++matchers;
        }
        instructions.merge(entry);
        if (!same && ++failures <= 20) std::printf("FAIL entry %zu\n", i);
    }
    if (failures || matchers < copies.size()) return std::printf("%zu entries differ, %zu matchers\n", failures, matchers), 1;
    std::printf("%zu matchers, %zu instructions\nJIT_DECODER_PASS\n", matchers, instructions.size());
    return 0;
}
