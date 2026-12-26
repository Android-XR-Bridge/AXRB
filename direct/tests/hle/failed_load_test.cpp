// What a dlopen that fails leaves behind: nothing, as on Android, where the linker
// unloads again what it had loaded for it (find_library and soinfo_unload in bionic's
// linker.cpp). An arm64 library the runtime loads and runs. It writes groups of
// libraries that need each other as small ELF files, breaks one of them (missing, cut
// off, a relocation no linker knows) and opens the group again and again:
//
// - every attempt fails, with the same message, and no constructor has run,
// - no library that came along stays: not for RTLD_NOLOAD, dl_iterate_phdr, dlsym or
//   /proc/self/maps, and its file can be written again,
// - libraries from before stay and work, and other threads can open them meanwhile,
// - once the broken library is repaired the group loads, with each constructor run once.
//
// With a main() that calls axrb_failed_load_test and a directory that can be written it
// also runs as a program of Android's own linker, which passes it (Android 16's, under
// qemu). Android also refuses a file of which only the section headers at the end are
// cut off, and a library with a strong import that nobody has; AXRB loads both.

#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

int failures = 0, checks = 0;
#define CHECK(x) (++checks, (x) ? (void)0 : (void)(++failures, printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x)))

const std::string kDirectory = "/data/local/tmp/failed-load";
constexpr uint64_t kData = 0x4000;  // where the writable part begins, in the file and in memory
constexpr int kMost = 8;            // libraries in a group
constexpr int kResolved = 0x100;    // the resolver of library i returns this + i

enum class Fault { None, Missing, Cut, Relocation };

struct Lib {
    std::string path;  // also its soname
    std::vector<int> needed;
    bool resolver = false;  // has an IFUNC, whose resolver runs while the library is linked
    uint64_t tls_size = 4;
    void* handle = nullptr;  // opened before
    bool loaded = false;
};
using Group = std::vector<Lib>;

int g_constructed[kMost], g_resolved;

// Library `i` of the group: "<path>_own" returns i, "<path>_tls" is the TLS descriptor of
// its thread-local variable, which begins as i, and its constructor counts in
// g_constructed[i]. Behind the descriptor is the IFUNC's address, at 8-byte word 3.
bool write_library(const Group& group, int i, Fault fault = Fault::None, std::mt19937* random = nullptr) {
    const Lib& lib = group[i];
    std::string strings(1, '\0');
    auto string = [&](const std::string& s) {
        const auto at = static_cast<uint32_t>(strings.size());
        strings += s + '\0';
        return at;
    };
    std::vector<uint8_t> file(kData);
    uint64_t end = sizeof(Elf64_Ehdr) + 4 * sizeof(Elf64_Phdr);  // of the read-only part
    auto put = [&](const void* data, size_t bytes) {
        const uint64_t at = end;
        memcpy(file.data() + at, data, bytes);
        end = (at + bytes + 7) & ~7ull;
        return at;
    };
    const uint32_t own[] = {0x52800000u | static_cast<uint32_t>(i) << 5 /* mov w0, #i */, 0xd65f03c0u /* ret */};
    const uint64_t function = put(own, sizeof own);
    auto counting = [&](int* counter) {  // and returns kResolved + i
        uint32_t code[] = {0x580000c0u /* ldr x0, 1f */, 0xb9400001u /* ldr w1, [x0] */, 0x11000421u /* add w1, w1, #1 */,
                           0xb9000001u /* str w1, [x0] */, 0xd2800000u | static_cast<uint32_t>(kResolved + i) << 5 /* mov x0, # */,
                           0xd65f03c0u /* ret */, 0, 0 /* 1: counter */};
        memcpy(code + 6, &counter, sizeof counter);
        return put(code, sizeof code);
    };
    const uint64_t constructor = counting(&g_constructed[i]), resolver = counting(&g_resolved);
    // The writable part: the TLS descriptor, constructor, IFUNC, the variable's image.
    const uint64_t words[] = {0, 0, 0, 0, static_cast<uint64_t>(i)};
    const Elf64_Sym symbols[] = {{},
                                 {string(lib.path + "_own"), ELF64_ST_INFO(STB_GLOBAL, STT_FUNC), 0, 1, function, sizeof own},
                                 {string(lib.path + "_tls"), ELF64_ST_INFO(STB_GLOBAL, STT_OBJECT), 0, 1, kData, 16}};
    std::vector<Elf64_Rela> relocations = {{kData, R_AARCH64_TLSDESC, 0},
                                           {kData + 16, R_AARCH64_RELATIVE, static_cast<int64_t>(constructor)}};
    if (lib.resolver) relocations.push_back({kData + 24, R_AARCH64_IRELATIVE, static_cast<int64_t>(resolver)});
    if (fault == Fault::Relocation) relocations.push_back({kData + 24, ELF64_R_INFO(1, 0x4ff), 0});
    const uint32_t hash[] = {1, 3, 1, 0, 2, 0};  // one bucket: symbol 1, then 2
    std::vector<Elf64_Dyn> dynamic;
    auto entry = [&](int64_t tag, uint64_t value) { dynamic.push_back({tag, {value}}); };
    for (int needed : lib.needed) entry(DT_NEEDED, string(group[needed].path));
    entry(DT_SONAME, string(lib.path));
    entry(DT_HASH, put(hash, sizeof hash));
    entry(DT_SYMTAB, put(symbols, sizeof symbols));
    entry(DT_SYMENT, sizeof(Elf64_Sym));
    entry(DT_RELA, put(relocations.data(), sizeof(Elf64_Rela) * relocations.size()));
    entry(DT_RELASZ, sizeof(Elf64_Rela) * relocations.size());
    entry(DT_RELAENT, sizeof(Elf64_Rela));
    entry(DT_INIT_ARRAY, kData + 16);
    entry(DT_INIT_ARRAYSZ, 8);
    const uint64_t text = put(strings.data(), strings.size());
    entry(DT_STRTAB, text);
    entry(DT_STRSZ, strings.size());
    entry(DT_NULL, 0);
    const uint64_t table = kData + sizeof words, table_size = sizeof(Elf64_Dyn) * dynamic.size(), writable = sizeof words + table_size;
    file.resize(kData + writable);
    memcpy(file.data() + kData, words, sizeof words);
    memcpy(file.data() + table, dynamic.data(), table_size);

    Elf64_Ehdr header{};
    memcpy(header.e_ident, ELFMAG, SELFMAG);
    header.e_ident[EI_CLASS] = ELFCLASS64;
    header.e_ident[EI_DATA] = ELFDATA2LSB;
    header.e_ident[EI_VERSION] = EV_CURRENT;
    header.e_type = ET_DYN;
    header.e_machine = EM_AARCH64;
    header.e_version = EV_CURRENT;
    header.e_phoff = sizeof header;
    header.e_ehsize = sizeof header;
    header.e_phentsize = sizeof(Elf64_Phdr);
    header.e_phnum = 4;
    // bionic wants to see these two sections.
    Elf64_Shdr sections[3]{};
    sections[1].sh_type = SHT_DYNAMIC;
    sections[1].sh_addr = sections[1].sh_offset = table;
    sections[1].sh_size = table_size;
    sections[1].sh_link = 2;
    sections[2].sh_type = SHT_STRTAB;
    sections[2].sh_addr = sections[2].sh_offset = text;
    sections[2].sh_size = strings.size();
    header.e_shoff = file.size();
    header.e_shentsize = sizeof(Elf64_Shdr);
    header.e_shnum = 3;
    header.e_shstrndx = 2;
    memcpy(file.data(), &header, sizeof header);
    const Elf64_Phdr parts[] = {{PT_LOAD, PF_R | PF_X, 0, 0, 0, end, end, kData},
                                {PT_LOAD, PF_R | PF_W, kData, kData, kData, writable, writable, kData},
                                {PT_TLS, PF_R, kData + 32, kData + 32, kData + 32, 4, lib.tls_size, 8},
                                {PT_DYNAMIC, PF_R | PF_W, table, table, table, table_size, table_size, 8}};
    memcpy(file.data() + sizeof header, parts, sizeof parts);
    size_t length = file.size();
    file.resize(length + sizeof sections);
    memcpy(file.data() + length, sections, sizeof sections);
    length = fault == Fault::Cut ? (*random)() % length : file.size();

    FILE* out = fopen(lib.path.c_str(), "wb");
    const bool written = out && fwrite(file.data(), 1, length, out) == length;
    return out && fclose(out) == 0 && written;
}

std::vector<int> tree_of(const Group& group, int library) {
    std::vector<int> tree{library};
    for (size_t i = 0; i < tree.size(); ++i)
        for (int needed : group[tree[i]].needed)
            if (std::find(tree.begin(), tree.end(), needed) == tree.end()) tree.push_back(needed);
    return tree;
}
bool contains(const std::vector<int>& list, int i) { return std::find(list.begin(), list.end(), i) != list.end(); }

std::string maps() {  // the lines about files of this test
    FILE* file = fopen("/proc/self/maps", "r");
    char line[1024];
    std::string text;
    while (file && fgets(line, sizeof line, file))
        if (strstr(line, kDirectory.c_str())) text += line;
    if (file) fclose(file);
    return text;
}
bool in_phdrs(const std::string& path) {
    return dl_iterate_phdr([](dl_phdr_info* info, size_t, void* wanted) {
        return info->dlpi_name && *static_cast<const std::string*>(wanted) == info->dlpi_name ? 1 : 0;
    }, const_cast<std::string*>(&path)) != 0;
}

// What compiled code does with a TLS descriptor.
int* thread_local_at(const uint64_t* descriptor) {
    register const uint64_t* x0 asm("x0") = descriptor;
    register uint64_t x1 asm("x1") = descriptor[0];
    asm volatile("blr x1" : "+r"(x0), "+r"(x1) : : "x30", "cc", "memory");
    return reinterpret_cast<int*>(reinterpret_cast<uint64_t>(__builtin_thread_pointer()) + reinterpret_cast<uint64_t>(x0));
}

// A loaded library's function and thread-local variable, from this thread.
void check_works(const Group& group, int i, void* handle) {
    auto own = reinterpret_cast<int (*)()>(dlsym(handle, (group[i].path + "_own").c_str()));
    auto descriptor = static_cast<const uint64_t*>(dlsym(handle, (group[i].path + "_tls").c_str()));
    CHECK(own && own() == i);
    CHECK(descriptor && *thread_local_at(descriptor) == i);
    CHECK(descriptor && descriptor[3] == (group[i].resolver ? static_cast<uint64_t>(kResolved + i) : 0));
}

// Each library is there or not, as it should be.
void check_state(const Group& group) {
    const std::string mapped = maps();
    for (int i = 0; i < static_cast<int>(group.size()); ++i) {
        const Lib& lib = group[i];
        void* handle = dlopen(lib.path.c_str(), RTLD_NOW | RTLD_NOLOAD);
        CHECK((handle != nullptr) == lib.loaded);
        CHECK(in_phdrs(lib.path) == lib.loaded);
        CHECK((mapped.find(lib.path) != std::string::npos) == lib.loaded);
        CHECK(g_constructed[i] == (lib.loaded ? 1 : 0));
        if (lib.loaded && handle) check_works(group, i, handle);
        if (!lib.loaded) CHECK(!dlsym(RTLD_DEFAULT, (lib.path + "_own").c_str()));
        if (handle) dlclose(handle);
        if (lib.handle) CHECK(handle == lib.handle);
    }
    while (dlerror()) {}
}

void open_before(Group& group, int library) {
    group[library].handle = dlopen(group[library].path.c_str(), RTLD_NOW);
    CHECK(group[library].handle != nullptr);
    for (int i : tree_of(group, library)) group[i].loaded = true;
}

std::string failing_open(const Group& group, int root) {
    void* handle = dlopen(group[root].path.c_str(), RTLD_NOW);
    CHECK(!handle);
    const char* text = dlerror();
    CHECK(text != nullptr);
    const std::string message = text ? text : "";
    CHECK(!dlerror());
    return message;
}

void test_generated_groups() {
    std::mt19937 random(20261226);
    auto pick = [&](size_t below) { return static_cast<int>(random() % below); };
    for (int round = 0; round < 150; ++round) {
        Group group(static_cast<size_t>(1 + pick(kMost)));
        const int size = static_cast<int>(group.size());
        for (int i = 0; i < size; ++i) {
            g_constructed[i] = 0;
            group[i].path = kDirectory + "/lib" + std::to_string(round) + "_" + std::to_string(i) + ".so";
            group[i].resolver = pick(2);
            for (int d = pick(4); d > 0 && i + 1 < size; --d)  // libraries after it
                group[i].needed.push_back(i + 1 + pick(static_cast<size_t>(size - i - 1)));
        }
        const int root = pick(group.size());
        const std::vector<int> tree = tree_of(group, root);
        const int broken = tree[static_cast<size_t>(pick(tree.size()))];
        const Fault fault = static_cast<Fault>(1 + round % 3);
        for (int i = 0; i < size; ++i)
            if (i != broken) CHECK(write_library(group, i));
        if (fault != Fault::Missing) CHECK(write_library(group, broken, fault, &random));
        // Some that do not need the broken one are there before.
        for (int i = 0; i < size; ++i)
            if (!contains(tree_of(group, i), broken) && pick(2)) open_before(group, i);

        const std::string message = failing_open(group, root);
        check_state(group);
        if (fault != Fault::Relocation) {  // there Android names an address, not the library
            CHECK(message.find(group[broken].path) != std::string::npos);
            CHECK(failing_open(group, root) == message);
        } else {
            failing_open(group, root);
        }
        for (int i = 0; i < size; ++i)  // others that need the broken one
            if (i != root && contains(tree_of(group, i), broken) && pick(2)) failing_open(group, i);
        check_state(group);

        CHECK(write_library(group, broken));
        open_before(group, root);
        check_state(group);
        for (Lib& lib : group) {
            if (lib.handle) dlclose(lib.handle);
            unlink(lib.path.c_str());
        }
    }
    CHECK(g_resolved > 0);
}

// Another thread opens a library of the group while opening the group fails.
void test_two_threads() {
    for (int round = 0; round < 40; ++round) {
        Group group(3);  // 0 needs 1 and 2, 2 is missing
        for (int i = 0; i < 3; ++i) {
            g_constructed[i] = 0;
            group[i].path = kDirectory + "/libthreads" + std::to_string(round) + "_" + std::to_string(i) + ".so";
        }
        group[0].needed = {1, 2};
        CHECK(write_library(group, 0) && write_library(group, 1));
        int opened = 0, refused = 0;
        std::thread failing([&] {
            for (int i = 0; i < 20; ++i) refused += !dlopen(group[0].path.c_str(), RTLD_NOW);
        });
        void* handles[5]{};
        for (void*& handle : handles) {
            handle = dlopen(group[1].path.c_str(), RTLD_NOW);
            auto own = handle ? reinterpret_cast<int (*)()>(dlsym(handle, (group[1].path + "_own").c_str())) : nullptr;
            opened += own && own() == 1;
        }
        failing.join();
        CHECK(opened == 5 && refused == 20);
        group[1].handle = handles[0];
        group[1].loaded = true;
        check_state(group);
        for (void* handle : handles)
            if (handle) dlclose(handle);
        for (const Lib& lib : group) unlink(lib.path.c_str());
    }
}

// Attempt after attempt uses up nothing: thread-local storage and memory come back.
void test_many_attempts() {
    Group group(3);
    for (int i = 0; i < 3; ++i) {
        g_constructed[i] = 0;
        group[i].path = kDirectory + "/libmany_" + std::to_string(i) + ".so";
        group[i].tls_size = 4096;
    }
    group[0].needed = {1, 2};
    CHECK(write_library(group, 0) && write_library(group, 1));
    int refused = 0;
    for (int i = 0; i < 500; ++i) refused += !dlopen(group[0].path.c_str(), RTLD_NOW);
    CHECK(refused == 500);
    CHECK(write_library(group, 2));
    open_before(group, 0);
    check_state(group);
    if (group[0].handle) dlclose(group[0].handle);
    for (const Lib& lib : group) unlink(lib.path.c_str());
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_failed_load_test() {
    mkdir(kDirectory.c_str(), 0700);
    test_generated_groups();
    test_two_threads();
    test_many_attempts();
    rmdir(kDirectory.c_str());
    printf("failed load test: %d failure(s) in %d checks\n", failures, checks);
    fflush(stdout);
    return failures ? 1 : 0;
}
