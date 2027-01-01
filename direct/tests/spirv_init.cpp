// spirv_init.h on hand-built modules; with file arguments (in.spv out.spv) it
// also writes the patched module so spirv-val can check it.
#include "spirv_init.h"

#include <cstdio>
#include <vector>

using namespace axrb::spirv;

namespace {

constexpr uint32_t word(uint32_t count, uint32_t opcode) { return count << 16 | opcode; }

// int and a {int, float[2]} struct, with Private and Function variables of them
// and OpUndefs of int, float and sampler; the sampler ones must stay as they are.
std::vector<uint32_t> sample_module() {
    return {
        kMagic, 0x00010000, 0, 40, 0,
        word(4, op::TypeInt), 1, 32, 1,
        word(3, op::TypeFloat), 2, 32,
        word(4, 43 /* OpConstant */), 1, 3, 2,
        word(4, op::TypeArray), 4, 2, 3,
        word(4, op::TypeStruct), 5, 1, 4,
        word(4, op::TypePointer), 6, kStorageFunction, 1,
        word(4, op::TypePointer), 7, kStoragePrivate, 5,
        word(4, op::TypePointer), 8, kStorageFunction, 5,
        word(2, 26 /* OpTypeSampler */), 9,
        word(4, op::TypePointer), 10, kStorageFunction, 9,
        word(4, op::Variable), 7, 11, kStoragePrivate,
        word(3, op::Undef), 1, 19,
        word(5, 54 /* OpFunction */), 12, 13, 0, 14,
        word(4, op::Variable), 6, 15, kStorageFunction,
        word(4, op::Variable), 8, 16, kStorageFunction,
        word(5, op::Variable), 6, 17, kStorageFunction, 3,
        word(4, op::Variable), 10, 18, kStorageFunction,
        word(3, op::Undef), 2, 20,
        word(3, op::Undef), 9, 21,
        word(1, 56 /* OpFunctionEnd */),
    };
}

// The instruction at its word index, by result id (word 2 for OpVariable and OpConstantNull).
const uint32_t* find(const std::vector<uint32_t>& m, uint32_t opcode, uint32_t id, size_t* index = nullptr) {
    for (size_t i = 5; i < m.size(); i += m[i] >> 16) {
        if ((m[i] & 0xffff) == opcode && m[i + 2] == id) {
            if (index) *index = i;
            return &m[i];
        }
    }
    return nullptr;
}

int check_sample() {
    const auto in = sample_module();
    const auto out = zero_initialize(in.data(), in.size());
    if (out.empty()) return 1;
    if (out[3] != 42) return 2;  // two new ids: null int, null struct
    size_t private_at = 0, null_struct_at = 0;
    const uint32_t* priv = find(out, op::Variable, 11, &private_at);
    if (!priv || priv[0] != word(5, op::Variable)) return 3;
    const uint32_t* null_struct = find(out, op::ConstantNull, priv[4], &null_struct_at);
    if (!null_struct || null_struct[1] != 5 || null_struct_at > private_at) return 4;
    const uint32_t* local = find(out, op::Variable, 15);
    const uint32_t* null_int = local ? find(out, op::ConstantNull, local[4]) : nullptr;
    if (!null_int || null_int[1] != 1) return 5;
    const uint32_t* local_struct = find(out, op::Variable, 16);
    if (!local_struct || local_struct[4] != priv[4]) return 6;  // one null per type
    const uint32_t* initialized = find(out, op::Variable, 17);
    if (!initialized || initialized[0] != word(5, op::Variable) || initialized[4] != 3) return 7;
    const uint32_t* sampler = find(out, op::Variable, 18);
    if (!sampler || sampler[0] != word(4, op::Variable)) return 8;
    if (out.size() != in.size() + 2 * 3 + 3) return 9;
    size_t function_at = 0;
    for (size_t i = 5; i < out.size(); i += out[i] >> 16)
        if ((out[i] & 0xffff) == 54 && !function_at) function_at = i;
    size_t undef_at = 0;
    for (uint32_t id : {19u, 20u}) {
        if (find(out, op::Undef, id)) return 14;
        if (!find(out, op::ConstantNull, id, &undef_at) || undef_at > function_at) return 15;
    }
    if (!find(out, op::Undef, 21)) return 16;
    return 0;
}

int check_rejects() {
    auto bad = sample_module();
    bad[0] = 0x12345678;
    if (!zero_initialize(bad.data(), bad.size()).empty()) return 10;
    bad = sample_module();
    bad[5] = word(40, op::TypeInt);  // runs past the end
    if (!zero_initialize(bad.data(), bad.size()).empty()) return 11;
    bad = sample_module();
    bad[5] = word(0, op::TypeInt);
    if (!zero_initialize(bad.data(), bad.size()).empty()) return 12;
    const std::vector<uint32_t> nothing = {kMagic, 0x00010000, 0, 2, 0, word(3, op::TypeFloat), 1, 32};
    if (!zero_initialize(nothing.data(), nothing.size()).empty()) return 13;
    return 0;
}

int patch_file(const char* in_path, const char* out_path) {
    FILE* f = std::fopen(in_path, "rb");
    if (!f) return 20;
    std::vector<uint32_t> in;
    uint32_t w;
    while (std::fread(&w, 4, 1, f) == 1) in.push_back(w);
    std::fclose(f);
    auto out = zero_initialize(in.data(), in.size());
    std::printf("%s: %s\n", in_path, out.empty() ? "unchanged" : "zero-initialized");
    if (out.empty()) out = in;
    f = std::fopen(out_path, "wb");
    if (!f) return 21;
    std::fwrite(out.data(), 4, out.size(), f);
    std::fclose(f);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 3) return patch_file(argv[1], argv[2]);
    if (int r = check_sample()) return r;
    if (int r = check_rejects()) return r;
    std::puts("SPIRV_INIT_PASS");
}
