// dlopen, dlsym, dlvsym, dlclose and dlerror (src/hle/dl_api.h) over a fake
// loader. dlopen(NULL) once returned 0 without a dlerror message; Rust's
// libloading (Library::this(), in Meta's Haptics SDK) then panics with
// "this should never fail: DlOpenUnknown", which killed the SDK's background
// thread and with it every haptic clip of the game.
//
// Then the order in which libraries are searched (src/hle/library_scope.h), on
// generated graphs of libraries against the walk over every path.
//
//   cl /std:c++20 /EHsc /O2 /I direct/src direct/tests/hle/dl_api_test.cpp
#include "hle/dl_api.h"
#include "hle/library_scope.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace {

int failures = 0;
void check(bool ok, const char* what) {
    if (ok) return;
    std::printf("FAIL: %s\n", what);
    ++failures;
}

constexpr int kNoLoad = 4, kGlobal = 0x100;

// Libraries by name with their exports; the first two are the global group.
struct FakeLoader {
    struct Lib {
        std::string name;
        bool global;
        std::map<std::string, uint64_t> exports;
        bool loaded;
        int refs = 0;
    };
    std::vector<Lib> libs{
        {"libc.so", true, {{"malloc", 0x1000}, {"free", 0x1008}}, true},
        {"libnativehelper.so", true, {{"JNI_GetCreatedJavaVMs", 0x2000}}, true},
        // An application library (RTLD_LOCAL) that overrides malloc for itself.
        {"libgame.so", false, {{"game_main", 0x3000}, {"malloc", 0x3008}}, true},
        {"libplugin.so", false, {{"plugin_init", 0x4000}, {"game_main", 0x4008}}, false},
    };
    uint64_t caller = 0;  // the library RTLD_NEXT is asked from (a handle)
    int loads = 0, closes = 0;

    uint64_t handle_of(size_t index) const { return 0x7000'0000'0000ull + index * 0x100; }
    Lib* lib_of(uint64_t handle) {
        for (size_t i = 0; i < libs.size(); ++i)
            if (handle_of(i) == handle && libs[i].loaded) return &libs[i];
        return nullptr;
    }

    // --- the backend of dl_api.h ---
    uint64_t global_handle() const { return 0x5555'0000'0010ull; }
    uint64_t load(const char* name, int flags, std::string& error) {
        ++loads;
        for (size_t i = 0; i < libs.size(); ++i) {
            if (libs[i].name != name) continue;
            if (!libs[i].loaded && (flags & kNoLoad)) return 0;  // no message, as the loader
            libs[i].loaded = true;
            if (flags & kGlobal) libs[i].global = true;
            ++libs[i].refs;
            return handle_of(i);
        }
        if (flags & kNoLoad) return 0;
        error = std::string("dlopen failed: library \"") + name + "\" not found";
        return 0;
    }
    bool is_library(uint64_t handle) { return lib_of(handle) != nullptr; }
    uint64_t find_default(const char* name) {
        for (const Lib& lib : libs)
            if (lib.loaded && lib.exports.count(name)) return lib.exports.at(name);
        return 0;
    }
    uint64_t find_next(const char* name) {
        bool after = false;
        for (size_t i = 0; i < libs.size(); ++i) {
            if (after && libs[i].loaded && libs[i].exports.count(name)) return libs[i].exports.at(name);
            if (handle_of(i) == caller) after = true;
        }
        return 0;
    }
    uint64_t find_global(const char* name) {
        for (const Lib& lib : libs)
            if (lib.loaded && lib.global && lib.exports.count(name)) return lib.exports.at(name);
        return 0;
    }
    uint64_t find_in(uint64_t handle, const char* name) {
        Lib* lib = lib_of(handle);
        return lib && lib->exports.count(name) ? lib->exports.at(name) : 0;
    }
    int close(uint64_t handle) {
        ++closes;
        --lib_of(handle)->refs;
        return 0;
    }
};

bool contains(const char* text, const char* part) { return text && std::strstr(text, part); }

// Libraries that need each other, as the loader keeps them.
struct Node {
    std::vector<Node*> needed;
    bool global = false, symbolic = false, interposes = false;
    uint64_t walk = 0;
};
using Graph = std::vector<std::unique_ptr<Node>>;

void add(std::vector<Node*>& list, Node* node) {
    for (Node* n : list)
        if (n == node) return;
    list.push_back(node);
}
std::vector<Node*> each_once(const std::vector<Node*>& scope) {
    std::vector<Node*> once;
    for (Node* n : scope) add(once, n);
    return once;
}

// What "breadth first" means, also where libraries need each other in a circle:
// all paths from `library`, shorter ones first, up to a length that reaches every
// library.
std::vector<Node*> tree_by_definition(const Graph& graph, Node* library) {
    std::vector<Node*> found;
    std::vector<Node*> ends;  // of all paths of one length
    if (library) ends.push_back(library);
    for (size_t length = 0; length <= graph.size(); ++length) {
        std::vector<Node*> longer;
        for (Node* end : ends) {
            add(found, end);
            longer.insert(longer.end(), end->needed.begin(), end->needed.end());
        }
        ends = std::move(longer);
    }
    return found;
}

// Android's order for an import of `library`, which was loaded with `group`.
std::vector<Node*> import_scope_by_definition(const Graph& graph, Node* library, Node* group) {
    std::vector<Node*> scope;
    if (library->symbolic) add(scope, library);
    for (auto& node : graph)
        if (node->interposes) add(scope, node.get());
    for (Node* n : tree_by_definition(graph, group)) add(scope, n);
    for (auto& node : graph)
        if (node->global) add(scope, node.get());
    return scope;
}

// And for dlsym(RTLD_DEFAULT) or RTLD_NEXT from `caller`.
std::vector<Node*> caller_scope_by_definition(const Graph& graph, Node* caller, Node* group, bool next) {
    std::vector<Node*> scope, all;
    const std::vector<Node*> tree = tree_by_definition(graph, group);
    for (auto& node : graph) all.push_back(node.get());
    auto add_after = [&](const std::vector<Node*>& list, bool only_global) {
        size_t i = 0;
        if (next)
            while (i < list.size() && list[i++] != caller) {}
        for (; i < list.size(); ++i)
            if (!only_global || list[i]->global) add(scope, list[i]);
    };
    add_after(all, true);
    add_after(tree, false);
    add_after(all, false);
    return scope;
}

// The order before that: the global group is searched before what the paths find.
std::vector<Node*> scope_by_definition(const Graph& graph, Node* library, bool tree_only) {
    std::vector<Node*> scope;
    const std::vector<Node*> found = tree_by_definition(graph, library);
    if (library && library->symbolic) add(scope, library);
    for (auto& node : graph) {
        bool in_tree = false;
        for (Node* n : found) in_tree |= n == node.get();
        if (node->global && (in_tree || !tree_only)) add(scope, node.get());
    }
    for (Node* n : found) add(scope, n);
    return scope;
}

void check_scopes() {
    using namespace axrb::hle;
    std::mt19937 random(20261225);
    auto pick = [&](int below) { return static_cast<int>(random() % static_cast<unsigned>(below)); };
    int compared = 0, circles = 0;
    for (int round = 0; round < 6000; ++round) {
        const bool circular = round % 2;
        const int count = 1 + pick(circular ? 6 : 12), most = circular ? 2 : 4;
        Graph graph;
        uint64_t walks = 0;
        // Loaded one after the other, and all handles asked again after each.
        for (int i = 0; i < count; ++i) {
            graph.push_back(std::make_unique<Node>());
            Node* node = graph.back().get();
            node->global = pick(5) == 0;
            node->interposes = node->global && pick(3) == 0;
            node->symbolic = pick(6) == 0;
            // Those before it, some twice; in a circular graph itself and later ones too.
            for (int d = i ? pick(most + 1) : 0; d > 0; --d) node->needed.push_back(graph[pick(i)].get());
            if (circular && pick(2)) {
                graph[pick(i + 1)]->needed.push_back(node);
                ++circles;
            }
            if (pick(8) == 0) graph[pick(i + 1)]->global = true;  // dlopen again, with RTLD_GLOBAL
            for (int root = 0; root <= i; ++root) {
                Node* group = graph[root].get();
                const auto tree = tree_by_definition(graph, group);
                if (library_tree(group, walks) != tree) return check(false, "what a library of a generated graph needs");
                Node* library = tree[pick(static_cast<int>(tree.size()))];
                if (each_once(import_scope(graph, library, group, walks)) != import_scope_by_definition(graph, library, group))
                    return check(false, "Android's scope of an import");
                for (bool next : {false, true})
                    for (const Node* stop : {static_cast<const Node*>(nullptr), static_cast<const Node*>(library)}) {
                        std::vector<Node*> scope, expected = caller_scope_by_definition(graph, library, group, next);
                        const bool found = search_from(graph, library, group, next, walks, [&](Node* n) {
                            scope.push_back(n);
                            return n == stop;
                        });
                        const auto end = std::find(expected.begin(), expected.end(), stop);
                        const bool there = end != expected.end();
                        if (there) expected.erase(end + 1, expected.end());
                        if (found != there || each_once(scope) != expected)
                            return check(false, next ? "Android's scope of RTLD_NEXT" : "Android's scope of RTLD_DEFAULT");
                    }
                compared += 6;
            }
            for (int handle = -1; handle <= i; ++handle)
                for (bool tree_only : {false, true}) {
                    Node* library = handle < 0 ? nullptr : graph[handle].get();
                    if (!library && tree_only) continue;
                    const auto scope = library_scope(graph, library, tree_only, walks);
                    if (scope != scope_by_definition(graph, library, tree_only)) return check(false, "scope of a generated graph");
                    if (!circular && scope != library_scope_by_paths(graph, library, tree_only))
                        return check(false, "scope of a generated graph, against the walk over every path");
                    ++compared;
                }
        }
    }
    check(compared > 100000 && circles > 1000, "enough graphs compared");

    // 60 libraries that need the 8 before them: 10^17 paths.
    Graph dense;
    for (int i = 0; i < 60; ++i) {
        dense.push_back(std::make_unique<Node>());
        for (int d = 1; d <= 8 && d <= i; ++d) dense[i]->needed.push_back(dense[i - d].get());
    }
    uint64_t walks = 0;
    const auto scope = library_scope(dense, dense[59].get(), true, walks);
    bool ordered = scope.size() == 60;
    for (size_t i = 0; ordered && i < 60; ++i) ordered = scope[i] == dense[59 - i].get();
    check(ordered, "scope of 60 libraries that need 8 others each");
}

}  // namespace

int main() {
    using namespace axrb::hle;

    // --- dlopen(NULL): the main program's handle ---------------------------------
    {
        FakeLoader loader;
        DlError error;
        const uint64_t program = dl_open(loader, error, nullptr, 1 /* RTLD_LAZY */);
        check(program != 0, "dlopen(NULL) is not null");
        check(program != kRtldDefaultHandle && program != kRtldNextHandle, "dlopen(NULL) is no pseudo handle");
        check(!loader.is_library(program), "dlopen(NULL) is no library's handle");
        check(error.take() == nullptr, "dlopen(NULL) leaves no error");
        check(loader.loads == 0, "dlopen(NULL) loads nothing");
        // libloading opens it with RTLD_LAZY | RTLD_LOCAL; any flags give the same handle.
        check(dl_open(loader, error, nullptr, 2) == program && dl_open(loader, error, nullptr, 2 | kNoLoad) == program &&
                  dl_open(loader, error, nullptr, 0) == program,
              "dlopen(NULL) is the same handle for all flags");
        std::set<uint64_t> handles{program};
        for (const char* name : {"libc.so", "libnativehelper.so", "libgame.so", "libplugin.so"})
            handles.insert(dl_open(loader, error, name, 2));
        check(handles.size() == 5 && !handles.count(0), "dlopen(NULL) differs from every library's handle");

        // --- dlsym on it: the global group --------------------------------------
        check(dl_sym(loader, error, program, "JNI_GetCreatedJavaVMs") == 0x2000, "global handle: libnativehelper's symbol");
        check(dl_sym(loader, error, program, "malloc") == 0x1000, "global handle: libc's malloc, not a local library's");
        check(!error.pending(), "found symbols leave no error");
        check(dl_sym(loader, error, program, "game_main") == 0, "global handle: RTLD_LOCAL libraries are not searched");
        check(contains(error.take(), "undefined symbol: game_main"), "global handle: an undefined symbol is reported");
        check(error.take() == nullptr, "dlerror reports an error once");
        // A library opened with RTLD_GLOBAL joins the group.
        dl_open(loader, error, "libplugin.so", 2 | kGlobal);
        check(dl_sym(loader, error, program, "plugin_init") == 0x4000 && dl_sym(loader, error, program, "game_main") == 0x4008,
              "global handle: sees a library opened with RTLD_GLOBAL");
        // dlvsym is dlsym with a version nobody checks: the same entry point.
        check(dl_sym(loader, error, program, "free") == 0x1008, "global handle: second lookup");

        // --- dlclose on it -------------------------------------------------------
        check(dl_close(loader, error, program) == 0 && loader.closes == 0, "dlclose(dlopen(NULL)) succeeds, unloads nothing");
        check(!error.pending(), "dlclose(dlopen(NULL)) leaves no error");
        check(dl_sym(loader, error, program, "malloc") == 0x1000, "the global handle stays valid after dlclose");
        check(dl_open(loader, error, nullptr, 1) == program, "dlopen(NULL) after dlclose is the same handle");
    }

    // --- RTLD_DEFAULT and RTLD_NEXT stay what they were --------------------------
    {
        FakeLoader loader;
        DlError error;
        check(dl_sym(loader, error, kRtldDefaultHandle, "game_main") == 0x3000, "RTLD_DEFAULT sees every loaded library");
        check(dl_sym(loader, error, kRtldDefaultHandle, "malloc") == 0x1000, "RTLD_DEFAULT: load order");
        check(dl_sym(loader, error, kRtldDefaultHandle, "plugin_init") == 0, "RTLD_DEFAULT: not a library that is not loaded");
        check(contains(error.take(), "undefined symbol: plugin_init"), "RTLD_DEFAULT: undefined symbol");
        loader.caller = loader.handle_of(0);  // asked from libc.so
        check(dl_sym(loader, error, kRtldNextHandle, "malloc") == 0x3008, "RTLD_NEXT: the next definition after the caller");
        loader.caller = loader.handle_of(2);  // asked from libgame.so
        check(dl_sym(loader, error, kRtldNextHandle, "malloc") == 0, "RTLD_NEXT: nothing after the last definition");
        check(contains(error.take(), "undefined symbol: malloc"), "RTLD_NEXT: undefined symbol");
        // The pseudo handles are not handles of dlclose.
        check(dl_close(loader, error, kRtldDefaultHandle) == -1 && contains(error.take(), "invalid handle"),
              "dlclose(RTLD_DEFAULT) fails");
        check(dl_close(loader, error, kRtldNextHandle) == -1 && contains(error.take(), "invalid handle"),
              "dlclose(RTLD_NEXT) fails");
        check(loader.closes == 0, "no pseudo handle reaches the loader's close");
        // A backend whose global handle were a pseudo handle must not make them closable.
        struct Broken : FakeLoader {
            uint64_t global_handle() const { return 0; }
        } broken;
        check(dl_close(broken, error, 0) == -1 && error.take() != nullptr, "dlclose(0) fails whatever the backend says");
    }

    // --- named opens that fail, and dlerror --------------------------------------
    {
        FakeLoader loader;
        DlError error;
        check(error.take() == nullptr, "dlerror is null before any failure");
        check(dl_open(loader, error, "libmissing.so", 2) == 0, "dlopen of a missing library is null");
        const char* text = error.take();
        check(contains(text, "dlopen failed") && contains(text, "\"libmissing.so\"") && contains(text, "not found"),
              "dlopen of a missing library: the loader's message");
        check(error.take() == nullptr, "the message is reported once");
        check(dl_open(loader, error, "", 2) == 0 && contains(error.take(), "dlopen failed"),
              "dlopen(\"\") fails with a message (it is not dlopen(NULL))");
        // RTLD_NOLOAD of a library that is not loaded: null, and a message even
        // though the loader gave none (a null result without one is DlOpenUnknown).
        check(dl_open(loader, error, "libplugin.so", 2 | kNoLoad) == 0, "RTLD_NOLOAD of an unloaded library is null");
        text = error.take();
        check(contains(text, "libplugin.so") && contains(text, "RTLD_NOLOAD"), "RTLD_NOLOAD: a message");
        check(dl_open(loader, error, "libmissing.so", 2 | kNoLoad) == 0 && contains(error.take(), "libmissing.so"),
              "RTLD_NOLOAD of a missing library: a message");
        // RTLD_NOLOAD of a loaded one works and reports nothing.
        const uint64_t game = dl_open(loader, error, "libgame.so", 2 | kNoLoad);
        check(game == loader.handle_of(2) && !error.pending(), "RTLD_NOLOAD of a loaded library");

        // A later success does not clear a pending message; a later failure replaces it.
        dl_open(loader, error, "libfirst.so", 2);
        check(dl_open(loader, error, "libc.so", 2) != 0 && dl_sym(loader, error, game, "game_main") == 0x3000 &&
                  dl_open(loader, error, nullptr, 2) != 0,
              "successes after a failure");
        check(contains(error.take(), "libfirst.so"), "a success keeps the pending message");
        dl_open(loader, error, "libfirst.so", 2);
        dl_open(loader, error, "libsecond.so", 2);
        check(contains(error.take(), "libsecond.so") && error.take() == nullptr, "the last failure is the one reported");

        // Library handles: the library's own symbols only.
        check(dl_sym(loader, error, game, "malloc") == 0x3008, "library handle: its own definition");
        check(dl_sym(loader, error, game, "JNI_GetCreatedJavaVMs") == 0 && contains(error.take(), "undefined symbol"),
              "library handle: not the global group");
        check(dl_sym(loader, error, game, nullptr) == 0 && contains(error.take(), "symbol name is null"),
              "dlsym with a null name");
        check(dl_sym(loader, error, loader.global_handle(), nullptr) == 0 && contains(error.take(), "symbol name is null"),
              "dlsym(dlopen(NULL), NULL)");

        // Invalid handles: neither a library, nor the main program, nor a pseudo handle.
        for (uint64_t bad : {uint64_t{1}, uint64_t{0xdeadbeef}, loader.global_handle() + 8, loader.handle_of(3),
                             loader.handle_of(9)}) {
            check(dl_sym(loader, error, bad, "malloc") == 0 && contains(error.take(), "dlsym failed: invalid handle"),
                  "dlsym on an invalid handle");
            check(dl_close(loader, error, bad) == -1 && contains(error.take(), "dlclose failed: invalid handle"),
                  "dlclose on an invalid handle");
        }
        check(loader.closes == 0, "no invalid handle reaches the loader's close");
        const int refs = loader.libs[2].refs;
        check(dl_close(loader, error, game) == 0 && loader.closes == 1 && loader.libs[2].refs == refs - 1 && !error.pending(),
              "dlclose of a library handle");
    }

    check_scopes();

    if (failures) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("dl_api: ok\n");
    return 0;
}
