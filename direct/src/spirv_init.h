// Zero-initializes the uninitialized values of a SPIR-V module.
//
// Reading a variable before writing it is undefined, and shaders that do it work
// by luck on the Quest's Adreno driver, which starts locals at zero. Desktop
// drivers leave whatever was in the register: Resident Evil 4's 8-sample blur
// fragment shader loops on a counter it never initializes, which on Windows ran
// long enough for the driver to reset the GPU. Here every Function and Private
// variable gets an OpConstantNull initializer, and every OpUndef (what an
// optimizer leaves of such a read) becomes an OpConstantNull. Zero is one of the
// values an undefined read may produce, so correct shaders are unaffected, and
// drivers drop the stores where a variable is written before it is read.

#pragma once

#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace axrb::spirv {

namespace op {
constexpr uint32_t Undef = 1, TypeBool = 20, TypeInt = 21, TypeFloat = 22, TypeVector = 23, TypeMatrix = 24;
constexpr uint32_t TypeArray = 28, TypeStruct = 30, TypePointer = 32, ConstantNull = 46, Variable = 59;
}  // namespace op

constexpr uint32_t kMagic = 0x07230203;
constexpr uint32_t kStoragePrivate = 6, kStorageFunction = 7;

// Returns the patched module, or an empty vector when it has nothing to
// initialize or is not SPIR-V this pass understands (it is then used as it is).
inline std::vector<uint32_t> zero_initialize(const uint32_t* code, size_t words) {
    if (words < 5 || code[0] != kMagic) return {};
    std::unordered_map<uint32_t, size_t> types;      // type id -> word index of its declaration
    std::unordered_map<uint32_t, uint32_t> pointee;  // pointer type -> pointed-to type
    std::vector<size_t> variables;                   // uninitialized Function/Private OpVariables
    std::vector<size_t> undefs;
    for (size_t i = 5; i < words;) {
        const uint32_t count = code[i] >> 16, opcode = code[i] & 0xffff;
        if (count == 0 || i + count > words) return {};
        if (opcode >= op::TypeBool && opcode <= op::TypePointer && count >= 2) types[code[i + 1]] = i;
        if (opcode == op::TypePointer && count == 4) pointee[code[i + 1]] = code[i + 3];
        if (opcode == op::Variable && count == 4 && (code[i + 3] == kStorageFunction || code[i + 3] == kStoragePrivate))
            variables.push_back(i);
        if (opcode == op::Undef && count == 3) undefs.push_back(i);
        i += count;
    }
    if (variables.empty() && undefs.empty()) return {};

    // OpConstantNull needs a concrete type: no images, samplers, pointers or
    // runtime arrays, also not inside an array or a struct.
    std::unordered_map<uint32_t, bool> nullable;
    auto can_be_null = [&](auto& self, uint32_t id, int depth) -> bool {
        if (depth > 64) return false;
        if (auto known = nullable.find(id); known != nullable.end()) return known->second;
        const auto type = types.find(id);
        bool ok = false;
        if (type != types.end()) {
            const size_t at = type->second;
            const uint32_t count = code[at] >> 16;
            switch (code[at] & 0xffff) {
            case op::TypeBool: case op::TypeInt: case op::TypeFloat: ok = true; break;
            case op::TypeVector: case op::TypeMatrix: case op::TypeArray:
                ok = count >= 3 && self(self, code[at + 2], depth + 1);
                break;
            case op::TypeStruct:
                ok = true;
                for (uint32_t m = 2; m < count && ok; ++m) ok = self(self, code[at + m], depth + 1);
                break;
            default: break;
            }
        }
        nullable[id] = ok;
        return ok;
    };

    // OpConstantNulls are declared right after their type, so they come before
    // any global that uses them.
    std::unordered_map<size_t, std::vector<uint32_t>> declare_after;  // type declaration -> ids
    uint32_t bound = code[3];
    std::unordered_map<uint32_t, uint32_t> nulls;      // type -> its OpConstantNull for variables
    std::unordered_map<size_t, uint32_t> initializer;  // OpVariable -> OpConstantNull id
    for (size_t at : variables) {
        const auto target = pointee.find(code[at + 1]);
        if (target == pointee.end() || !can_be_null(can_be_null, target->second, 0)) continue;
        auto& null = nulls[target->second];
        if (null == 0) {
            null = bound++;
            declare_after[types[target->second]].push_back(null);
        }
        initializer[at] = null;
    }
    // An OpUndef keeps its id and becomes a module-level OpConstantNull, also when
    // it was inside a function (a constant defined there dominates every use).
    std::unordered_set<size_t> replaced;
    for (size_t at : undefs) {
        if (!can_be_null(can_be_null, code[at + 1], 0)) continue;
        declare_after[types[code[at + 1]]].push_back(code[at + 2]);
        replaced.insert(at);
    }
    if (initializer.empty() && replaced.empty()) return {};

    std::vector<uint32_t> out;
    out.reserve(words + 3 * nulls.size() + initializer.size());
    out.insert(out.end(), code, code + 5);
    out[3] = bound;
    for (size_t i = 5; i < words;) {
        const uint32_t count = code[i] >> 16;
        if (const auto init = initializer.find(i); init != initializer.end()) {
            out.insert(out.end(), {(5u << 16) | op::Variable, code[i + 1], code[i + 2], code[i + 3], init->second});
        } else if (!replaced.count(i)) {
            out.insert(out.end(), code + i, code + i + count);
        }
        if (const auto nulls_here = declare_after.find(i); nulls_here != declare_after.end()) {
            for (uint32_t id : nulls_here->second) out.insert(out.end(), {(3u << 16) | op::ConstantNull, code[i + 1], id});
        }
        i += count;
    }
    return out;
}

}  // namespace axrb::spirv
