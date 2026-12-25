#pragma once
// Which libraries the loader searches for a symbol, and in which order: the
// walk over what the libraries need (DT_NEEDED). It works on any library type
// with these members, so that tests/hle/dl_api_test.cpp can check it on
// generated graphs:
//
//   std::vector<Library*> needed;  // in the order of DT_NEEDED, cycles allowed
//   bool global, symbolic;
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

// The libraries searched for an import of `library` (null: the global group
// alone): the global group, then the library's tree. `tree_only`: dlsym on the
// library's handle, which leaves out what is not in the tree.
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
