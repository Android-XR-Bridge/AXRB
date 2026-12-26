#pragma once
// What changes below a directory of the host, whoever changes it: the source of
// the inotify events (file_watch.cpp) that no system call of the guest made.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace axrb::os {

struct DirectoryChange {
    enum Kind { kAdded, kRemoved, kModified, kRenamedFrom, kRenamedTo } kind;
    std::wstring path;     // of the host
    bool directory;
    bool moved_here;       // kAdded: it was a file before, elsewhere
    bool attributes_only;  // kModified: not the content
    uint64_t file;         // the same number for one file under all its names; 0: not known
    uint64_t content;      // another number when the time or the size of the content is another
};

class DirectoryWatch {
public:
    // Whether this host can do it.
    static bool supported();
    // Null if it cannot for this directory. All in it can be renamed and
    // deleted as before. Itself it gets a hidden file for as long as this lives.
    static std::unique_ptr<DirectoryWatch> open(const std::wstring& directory);
    virtual ~DirectoryWatch() = default;
    // Appends the changes since the last call; false if some were lost. With
    // `all`, what a call that has returned did is among them; without, it may
    // come a little later. One thread at a time.
    virtual bool take(std::vector<DirectoryChange>& changes, bool all) = 0;
    // Sleeps until there are changes, wake() was called, or the time is over
    // (-1: never). Beside take().
    virtual void wait(int milliseconds) = 0;
    virtual void wake() = 0;
};

// Whether two host paths with this in common are one file.
std::wstring path_key(const std::wstring& path);
// Whether somebody has the file open. Does not keep anybody from opening it.
bool file_in_use(const std::wstring& path);

}  // namespace axrb::os
