#pragma once
// Which libraries the loader searches for a symbol, and in which order: the
// walk over what the libraries need (DT_NEEDED). It works on any library type
// with these members, so that tests/hle/dl_api_test.cpp can check it on
// generated graphs:
//
//   std::vector<Library*> needed;  // in the order of DT_NEEDED, cycles allowed
//   bool global, symbolic;
//   bool interposes;               // libsigchain.so; it is also global
//   uint64_t walk = 0;             // the last walk that came by, for this file
//
// `libraries` are all loaded libraries in load order, held by pointers of any
// kind. `walks` counts the walks. The caller holds the loader's lock.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <set>
#include <vector>

namespace axrb::hle {

// `library` and everything it needs, breadth first (bionic's order), each once.
// Afterwards `walk == walks` holds for exactly these.
template <class Library>
std::vector<Library*> library_tree(Library* library, uint64_t& walks) {
    ++walks;
    library->walk = walks;
    std::vector<Library*> tree{library};
    for (size_t i = 0; i < tree.size(); ++i)
        for (Library* dependency : tree[i]->needed)
            if (dependency->walk != walks) {
                dependency->walk = walks;
                tree.push_back(dependency);
            }
    return tree;
}

// The libraries searched for an import of `library`, in bionic's order
// (find_libraries in linker.cpp, SymbolLookupList in linker_soinfo.cpp): the
// library itself if it is DT_SYMBOLIC, then what was linked with -z global (of
// Android's libraries that is libsigchain.so; of an app's it is not looked at,
// since those are for a linker namespace of their own, which there is not here),
// then the local group, which is `group`, the library whose dlopen loaded this one,
// and everything that needs. Beyond bionic, for what nobody there defines: the
// libraries opened with RTLD_GLOBAL.
template <class Library, class Libraries>
std::vector<Library*> import_scope(const Libraries& libraries, Library* library, Library* group, uint64_t& walks) {
    const std::vector<Library*> tree = library_tree(group, walks);
    std::vector<Library*> scope;
    if (library->symbolic) scope.push_back(library);
    for (auto& candidate : libraries)
        if (candidate->interposes) scope.push_back(&*candidate);
    scope.insert(scope.end(), tree.begin(), tree.end());
    for (auto& candidate : libraries)
        if (candidate->global && !candidate->interposes && candidate->walk != walks) scope.push_back(&*candidate);
    return scope;
}

// Calls `found(library)` in the order of dlsym(RTLD_DEFAULT) or, with `next`,
// dlsym(RTLD_NEXT) called from `caller` (dlsym_linear_lookup in linker.cpp), until
// one returns true: the libraries opened with RTLD_GLOBAL in load order, then the
// caller's local group; for RTLD_NEXT only what follows the caller in either list.
// Beyond bionic, which asks nobody else for apps with a target SDK of 23 or more:
// all others in load order. Some come twice.
template <class Library, class Libraries, class Found>
bool search_from(const Libraries& libraries, Library* caller, Library* group, bool next, uint64_t& walks, Found found) {
    auto search = [&](const auto& list, auto skip) {
        bool after = !next;
        for (auto& candidate : list) {
            if (after && !skip(&*candidate) && found(&*candidate)) return true;
            if (&*candidate == caller) after = true;
        }
        return false;
    };
    return search(libraries, [](Library* l) { return !l->global; }) ||
           search(library_tree(group, walks), [&](Library* l) { return !next && l->global; }) ||
           search(libraries, [&](Library* l) { return l->global || (!next && l->walk == walks); });
}

// The order before that, for AXRB_DIRECT_LIBRARY_ORDER=0: the global group (libc
// is in it), then `library` and what it needs, not what needs it. `library` null:
// the global group alone. `tree_only`: dlsym on the library's handle, which leaves
// out what is not in the tree.
template <class Library, class Libraries>
std::vector<Library*> library_scope(const Libraries& libraries, Library* library, bool tree_only, uint64_t& walks) {
    std::vector<Library*> scope, tree;
    if (library) tree = library_tree(library, walks);
    Library* first = library && library->symbolic ? library : nullptr;
    if (first) scope.push_back(first);
    for (auto& candidate : libraries)
        if (candidate->global && &*candidate != first && (!tree_only || candidate->walk == walks)) scope.push_back(&*candidate);
    for (Library* candidate : tree)
        if (!candidate->global && candidate != first) scope.push_back(candidate);
    return scope;
}

// The same list made the old way, for AXRB_DIRECT_QUICK_LIBRARIES=0 and as the
// test's reference. It follows every path from library to library, so it does
// not end with 50 libraries that need 8 others each, nor where two need each other.
template <class Library, class Libraries>
std::vector<Library*> library_scope_by_paths(const Libraries& libraries, Library* library, bool tree_only) {
    std::vector<Library*> scope;
    std::set<Library*> seen;
    if (library && library->symbolic) {
        scope.push_back(library);
        seen.insert(library);
    }
    for (auto& candidate : libraries)
        if (candidate->global && seen.insert(&*candidate).second) scope.push_back(&*candidate);
    if (library) {
        std::deque<Library*> queue{library};
        while (!queue.empty()) {
            Library* next = queue.front();
            queue.pop_front();
            if (seen.insert(next).second) scope.push_back(next);
            for (Library* dependency : next->needed) queue.push_back(dependency);
        }
    }
    if (tree_only)
        scope.erase(std::remove_if(scope.begin(), scope.end(), [&](Library* candidate) {
            std::deque<Library*> queue{library};
            std::set<Library*> visited;
            while (!queue.empty()) {
                Library* next = queue.front();
                queue.pop_front();
                if (next == candidate) return false;
                if (visited.insert(next).second)
                    for (Library* dependency : next->needed) queue.push_back(dependency);
            }
            return true;
        }), scope.end());
    return scope;
}

}  // namespace axrb::hle
