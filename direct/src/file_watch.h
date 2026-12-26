#pragma once
// inotify: what changes in the guest's files, for apps that watch them. Off
// unless the runtime turns it on (use_file_watches).
//
// Two sources: the guest's own system calls (files.cpp) are told here with the
// events Linux has for each, at once. What others change (Java's file classes
// and SQLite, which work on the host's files, another process, the user) comes
// from the host (platform/dir_watch.h), which tells less: nothing of a file
// that is opened or read, and written data once the file is closed.
//
// Without a watch none of this runs: there is no thread, and a file operation
// asks watch::generation() and nothing else.

#include "files.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace axrb {

enum : uint32_t {
    IN_ACCESS_ = 0x1, IN_MODIFY_ = 0x2, IN_ATTRIB_ = 0x4, IN_CLOSE_WRITE_ = 0x8, IN_CLOSE_NOWRITE_ = 0x10, IN_OPEN_ = 0x20,
    IN_MOVED_FROM_ = 0x40, IN_MOVED_TO_ = 0x80, IN_CREATE_ = 0x100, IN_DELETE_ = 0x200, IN_DELETE_SELF_ = 0x400, IN_MOVE_SELF_ = 0x800,
    IN_ALL_EVENTS_ = 0xfff, IN_UNMOUNT_ = 0x2000, IN_Q_OVERFLOW_ = 0x4000, IN_IGNORED_ = 0x8000, IN_ONLYDIR_ = 0x1000000,
    IN_DONT_FOLLOW_ = 0x2000000, IN_EXCL_UNLINK_ = 0x4000000, IN_MASK_CREATE_ = 0x10000000, IN_MASK_ADD_ = 0x20000000,
    IN_ISDIR_ = 0x40000000, IN_ONESHOT_ = 0x80000000,
};

// Lets inotify report, where the host can tell of changes. Before the guest runs.
void use_file_watches();

namespace watch {

bool enabled();
// A new inotify descriptor's file.
std::shared_ptr<OpenFile> make_inotify();
// inotify_add_watch and inotify_rm_watch with the file of the descriptor.
int64_t add(const std::shared_ptr<OpenFile>& inotify, const std::string& path, uint32_t mask);
int64_t remove(const std::shared_ptr<OpenFile>& inotify, int number);

// 0 while nothing is watched; another number whenever a path may have become watched.
inline std::atomic<uint64_t> g_generation{0};
inline uint64_t generation() { return g_generation.load(std::memory_order_acquire); }

// Something the host has no record of (a file read, opened or written to)
// happened to `path` of the host. False if nobody watches there.
bool tell(const std::wstring& path, bool directory, uint32_t event);

// A change by a system call that the host records as well: lives as long as the
// call works on `path` (and `other`), so that it is told once. Nothing else
// changes a watched file through a system call meanwhile.
class Change {
public:
    explicit Change(const std::wstring& path, const std::wstring* other = nullptr) {
        if (generation()) begin(path, other);
    }
    ~Change() {
        if (held_) end();
    }
    Change(const Change&) = delete;
    Change& operator=(const Change&) = delete;

    // What has happened, once it has. Told in this order at the end.
    void add(uint32_t event, bool directory) {
        if (held_) events_.push_back({event, directory});
    }

private:
    void begin(const std::wstring& path, const std::wstring* other);
    void end();
    bool held_ = false;
    std::wstring path_, other_;
    struct Event {
        uint32_t event;  // IN_MOVED_FROM_: from path to other
        bool directory;
    };
    std::vector<Event> events_;
};

}  // namespace watch
}  // namespace axrb
