// Libraries that need each other in every shape (diamonds, circles, twice the
// same one, 60 that need 8 others each), as an arm64 library the runtime loads
// and runs: which definition an import and dlsym get when several libraries
// have the name. The test writes the libraries itself, as small ELF files. What
// it expects is what bionic and glibc do alike: first the library, then what it
// needs (DT_NEEDED) breadth first, each once; for imports, the libraries opened
// with RTLD_GLOBAL before all that.

#include <dlfcn.h>
#include <elf.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <random>
#include <string>
#include <vector>

namespace {

int failures = 0, checks = 0;
#define CHECK(x) (++checks, (x) ? (void)0 : (void)(++failures, printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x)))

constexpr int kNames = 6;  // the names several libraries define
constexpr uint64_t kData = 0x4000;  // where the writable part begins, in the file and in memory

struct Lib {
    std::vector<int> needed;
    unsigned defines = 0;  // a bit per name
    bool global = false;
    void* handle = nullptr;
};
using Graph = std::vector<Lib>;

std::string g_directory, g_prefix;  // the names of one graph begin with the prefix
std::string path_of(int i) { return g_directory + "/lib" + g_prefix + "_" + std::to_string(i) + ".so"; }
std::string name_of(int k) { return g_prefix + "_name" + std::to_string(k); }

// Library `i`: a function that returns i under each name it defines and as
// "<prefix>_own<i>", and a table "<prefix>_table<i>" of the addresses its imports got.
bool write_library(const Graph& graph, int i) {
    std::string strings(1, '\0');
    auto string = [&](const std::string& s) {
        const auto at = static_cast<uint32_t>(strings.size());
        strings += s + '\0';
        return at;
    };
    std::vector<uint8_t> file(kData);
    uint64_t end = sizeof(Elf64_Ehdr) + 3 * sizeof(Elf64_Phdr);  // of the read-only part
    auto put = [&](const void* data, size_t bytes) {
        const uint64_t at = end;
        memcpy(file.data() + at, data, bytes);
        end = (at + bytes + 7) & ~7ull;
        return at;
    };
    const uint32_t code[] = {0x52800000u | static_cast<uint32_t>(i) << 5 /* mov w0, #i */, 0xd65f03c0u /* ret */};
    const uint64_t function = put(code, sizeof code);
    std::vector<Elf64_Sym> symbols(1);
    auto symbol = [&](const std::string& name, int binding, int type, int section, uint64_t value) {
        Elf64_Sym s{};
        s.st_name = string(name);
        s.st_info = static_cast<unsigned char>(ELF64_ST_INFO(binding, type));
        s.st_shndx = static_cast<Elf64_Half>(section);
        s.st_value = value;
        symbols.push_back(s);
        return symbols.size() - 1;
    };
    std::vector<Elf64_Dyn> dynamic;
    auto entry = [&](int64_t tag, uint64_t value) {
        Elf64_Dyn d{};
        d.d_tag = tag;
        d.d_un.d_val = value;
        dynamic.push_back(d);
    };
    std::vector<Elf64_Rela> imports;
    for (int k = 0; k < kNames; ++k) {
        const bool defined = graph[i].defines >> k & 1;
        const size_t index = symbol(name_of(k), k % 2 ? STB_WEAK : defined ? STB_GLOBAL : STB_WEAK, defined ? STT_FUNC : STT_NOTYPE,
                                    defined ? 1 : SHN_UNDEF, defined ? function : 0);
        imports.push_back({kData + 8u * static_cast<unsigned>(k), ELF64_R_INFO(index, R_AARCH64_GLOB_DAT), 0});
    }
    symbol(g_prefix + "_own" + std::to_string(i), STB_GLOBAL, STT_FUNC, 1, function);
    symbol(g_prefix + "_table" + std::to_string(i), STB_GLOBAL, STT_OBJECT, 1, kData);
    for (int needed : graph[i].needed) entry(DT_NEEDED, string(path_of(needed)));
    entry(DT_SONAME, string(path_of(i)));
    std::vector<uint32_t> hash{1, static_cast<uint32_t>(symbols.size()), 1};  // one bucket with all symbols
    for (uint32_t s = 0; s < symbols.size(); ++s) hash.push_back(s && s + 1 < symbols.size() ? s + 1 : 0);
    entry(DT_HASH, put(hash.data(), 4 * hash.size()));
    entry(DT_SYMTAB, put(symbols.data(), sizeof(Elf64_Sym) * symbols.size()));
    entry(DT_SYMENT, sizeof(Elf64_Sym));
    entry(DT_RELA, put(imports.data(), sizeof(Elf64_Rela) * imports.size()));
    entry(DT_RELASZ, sizeof(Elf64_Rela) * imports.size());
    entry(DT_RELAENT, sizeof(Elf64_Rela));
    entry(DT_STRTAB, put(strings.data(), strings.size()));
    entry(DT_STRSZ, strings.size());
    entry(DT_NULL, 0);
    const uint64_t table = 8 * kNames, writable = table + sizeof(Elf64_Dyn) * dynamic.size();
    file.resize(kData + writable);
    memcpy(file.data() + kData + table, dynamic.data(), sizeof(Elf64_Dyn) * dynamic.size());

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
    header.e_phnum = 3;
    memcpy(file.data(), &header, sizeof header);
    const Elf64_Phdr parts[] = {{PT_LOAD, PF_R | PF_X, 0, 0, 0, end, end, kData},
                                {PT_LOAD, PF_R | PF_W, kData, kData, kData, writable, writable, kData},
                                {PT_DYNAMIC, PF_R | PF_W, kData + table, kData + table, kData + table, writable - table, writable - table, 8}};
    memcpy(file.data() + sizeof header, parts, sizeof parts);

    FILE* out = fopen(path_of(i).c_str(), "wb");
    const bool written = out && fwrite(file.data(), 1, file.size(), out) == file.size();
    return out && fclose(out) == 0 && written;
}

std::vector<int> tree_of(const Graph& graph, int library) {
    std::vector<int> tree{library};
    for (size_t i = 0; i < tree.size(); ++i)
        for (int needed : graph[tree[i]].needed)
            if (std::find(tree.begin(), tree.end(), needed) == tree.end()) tree.push_back(needed);
    return tree;
}

// The library whose definition of a name comes first, -1: none has one.
int first_with(const Graph& graph, const std::vector<int>& scope, int k) {
    for (int i : scope)
        if (graph[i].defines >> k & 1) return i;
    return -1;
}
int answer(void* function) { return function ? reinterpret_cast<int (*)()>(function)() : -1; }

void check_handle(const Graph& graph, int i) {
    const std::vector<int> tree = tree_of(graph, i);
    for (int k = 0; k < kNames; ++k) CHECK(answer(dlsym(graph[i].handle, name_of(k).c_str())) == first_with(graph, tree, k));
    // Every library of the tree is searched, and no other.
    for (int other = 0; other < static_cast<int>(graph.size()); ++other) {
        const bool in_tree = std::find(tree.begin(), tree.end(), other) != tree.end();
        CHECK(answer(dlsym(graph[i].handle, (g_prefix + "_own" + std::to_string(other)).c_str())) == (in_tree ? other : -1));
    }
}

// Opens the libraries of a graph in the given order and compares every answer.
void check_graph(Graph& graph, const std::string& prefix, const std::vector<int>& order) {
    g_prefix = prefix;
    for (int i = 0; i < static_cast<int>(graph.size()); ++i) CHECK(write_library(graph, i));
    std::vector<int> global;  // opened with RTLD_GLOBAL, and what those need
    std::vector<bool> loaded(graph.size());
    for (int i : order) {
        const std::vector<int> tree = tree_of(graph, i);
        const bool fresh = !loaded[i];
        for (int t : tree) loaded[t] = true;
        graph[i].handle = dlopen(path_of(i).c_str(), RTLD_NOW | (graph[i].global ? RTLD_GLOBAL : RTLD_LOCAL));
        CHECK(graph[i].handle != nullptr);
        if (!graph[i].handle) {
            printf("%s\n", dlerror());
            return;
        }
        if (fresh) {
            std::vector<int> scope = global;
            scope.insert(scope.end(), tree.begin(), tree.end());
            void** table = static_cast<void**>(dlsym(graph[i].handle, (g_prefix + "_table" + std::to_string(i)).c_str()));
            CHECK(table != nullptr);
            for (int k = 0; table && k < kNames; ++k) CHECK(answer(table[k]) == first_with(graph, scope, k));
        }
        if (graph[i].global) global.push_back(i);
        if (global.empty())
            for (int opened : order)
                if (graph[opened].handle) check_handle(graph, opened);
    }
}

void test_generated_graphs() {
    std::mt19937 random(20261225);
    auto pick = [&](size_t below) { return static_cast<int>(random() % below); };
    for (int round = 0; round < 60; ++round) {
        Graph graph(static_cast<size_t>(1 + pick(9)));
        const bool circular = round % 2, with_global = round % 5 == 4;
        for (int i = 0; i < static_cast<int>(graph.size()); ++i) {
            graph[i].defines = random() & random() & ((1u << kNames) - 1);
            for (int d = pick(4); d > 0; --d)
                if (circular || i) graph[i].needed.push_back(pick(circular ? graph.size() : static_cast<size_t>(i)));
        }
        std::vector<int> order;
        for (int i = 0; i < static_cast<int>(graph.size()); ++i) order.push_back(i);
        std::shuffle(order.begin(), order.end(), random);
        // One library alone in the global group, so that its order there is no question.
        if (with_global) {
            graph[order[0]].global = true;
            graph[order[0]].needed.clear();
        }
        check_graph(graph, "g" + std::to_string(round), order);
        for (Lib& lib : graph) CHECK(lib.handle && dlclose(lib.handle) == 0);
        for (int i = 0; i < static_cast<int>(graph.size()); ++i) unlink(path_of(i).c_str());
    }
}

// 60 libraries that need the 8 before them, while other threads search them and
// while more libraries are loaded.
void test_dense_graph() {
    Graph graph(60);
    for (int i = 0; i < 60; ++i) {
        for (int d = 1; d <= 8 && d <= i; ++d) graph[i].needed.push_back(i - d);
        graph[i].defines = i % 11 == 3 ? 1 << (i / 11) : 0;
    }
    check_graph(graph, "dense", {59, 30, 0});

    static std::atomic<bool> stop;
    static std::atomic<int> wrong, searches;
    static void* handle;
    handle = graph[59].handle;
    pthread_t threads[3];
    for (pthread_t& thread : threads)
        CHECK(pthread_create(&thread, nullptr, [](void*) -> void* {
            while (!stop) {
                if (answer(dlsym(handle, "dense_own0")) != 0 || answer(dlsym(handle, "dense_name0")) != 3 || dlsym(handle, "late_own0")) ++wrong;
                ++searches;
            }
            return nullptr;
        }, nullptr) == 0);
    Graph late(20);
    for (int i = 0; i < 20; ++i) {
        for (int d = 1; d <= 3; ++d) late[i].needed.push_back((i + d) % 20);
        late[i].defines = 1u << (i % kNames);
    }
    check_graph(late, "late", {7, 19, 2});
    stop = true;
    for (pthread_t thread : threads) pthread_join(thread, nullptr);
    CHECK(wrong == 0 && searches > 0);
    for (int i = 0; i < 20; ++i) unlink(path_of(i).c_str());
    g_prefix = "dense";
    for (int i = 0; i < 60; ++i) unlink(path_of(i).c_str());
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_library_graph_test() {
    g_directory = "/data/local/tmp/library-graph";
    mkdir(g_directory.c_str(), 0700);
    test_generated_graphs();
    test_dense_graph();
    rmdir(g_directory.c_str());
    printf("library graph test: %d failure(s) in %d checks\n", failures, checks);
    fflush(stdout);
    return failures ? 1 : 0;
}
