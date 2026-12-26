#include "file_watch.h"

#include "log.h"
#include "memory.h"
#include "platform/dir_watch.h"

#include <algorithm>
#include <cstring>
#include <deque>
#include <map>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace axrb {
using namespace linux_abi;

namespace {

std::atomic<bool> g_enabled{false};

}  // namespace

void use_file_watches() { g_enabled = os::DirectoryWatch::supported(); }

namespace watch {
namespace {

// Linux's limits (/proc/sys/fs/inotify).
constexpr size_t kMostEvents = 16384, kMostWatches = 8192;

// The directory of the host around those that the guest can write to (/data and
// the shared storage), and what the host tells of it.
struct Root {
    std::wstring key;
    std::unique_ptr<os::DirectoryWatch> host;
    size_t watches = 0;
    // Changes not told yet: a removed file may turn out to be a moved one.
    struct Pending : os::DirectoryChange {
        int64_t time;
    };
    std::deque<Pending> changes;
    int64_t looked = 0;  // when the host was last asked for them
    // Files that others wrote to or made, until they are closed and a little longer.
    struct Written {
        std::wstring path;
        int64_t next;  // look then, or if it is closed, forget it
        int64_t delay;
        uint64_t turn;  // which writing it was
        uint64_t content;
        bool closed;  // or nobody wants to know
    };
    std::map<std::wstring, Written> written;
};

class InotifyFile;

struct Watch {
    InotifyFile* file;
    int number;
    uint32_t mask;
    std::wstring path, key;
    std::shared_ptr<Root> root;  // null: only the guest's own system calls are told
};

// Guards all of these and every Watch. Taken before an InotifyFile's own lock.
std::mutex g_lock;
std::unordered_multimap<std::wstring, Watch*> g_watches;  // by key
std::vector<std::shared_ptr<Root>> g_roots;
uint64_t g_generations = 0;
uint32_t g_cookie = 0;
uint64_t g_turn = 0;
// Files that the guest wrote to, which was told, while the host has no record
// of it yet. That comes when any descriptor of the file is closed, no matter whose.
std::unordered_set<std::wstring> g_own;

int64_t now_ms() { return monotonic_ns() / 1000000; }

std::wstring parent_key(const std::wstring& key) {
    const size_t at = key.find_last_of(os::kSeparator);
    return at == std::wstring::npos ? std::wstring() : key.substr(0, at);
}

std::string name_of(const std::wstring& path) { return unescape_component(path.substr(path.find_last_of(os::kSeparator) + 1)); }

bool below(const std::wstring& key, const std::wstring& directory) {
    return key.size() > directory.size() && key[directory.size()] == os::kSeparator && key.compare(0, directory.size(), directory) == 0;
}

class InotifyFile : public OpenFile {
public:
    ~InotifyFile() override {
        std::lock_guard<std::mutex> held(g_lock);
        while (!watches_.empty()) drop(watches_.begin()->first);
    }

    int64_t read(GuestThread& t, uint64_t buf, uint64_t len) override {
        for (;;) {
            {
                std::lock_guard<std::mutex> held(lock_);
                if (!events_.empty()) return take(buf, len);
            }
            if (nonblocking()) return -EAGAIN_;
            waiters_.add(&t);
            const int64_t r = block_until(t, [&] { return poll_mask() != 0; }, 0, "inotify read");
            waiters_.remove(&t);
            if (r < 0) return r;
        }
    }
    int64_t write(GuestThread&, uint64_t, uint64_t) override { return -EBADF_; }
    int64_t ioctl(GuestThread&, uint64_t request, uint64_t arg) override {
        if (request != FIONREAD_) return -ENOTTY_;
        std::lock_guard<std::mutex> held(lock_);
        int bytes = 0;
        for (const Event& e : events_) bytes += static_cast<int>(size(e));
        return guest_write(arg, &bytes, sizeof bytes) ? 0 : -EFAULT_;
    }
    uint32_t poll_mask() override {
        std::lock_guard<std::mutex> held(lock_);
        return events_.empty() ? 0 : POLLIN_ | POLLRDNORM_;
    }
    WaitQueue* wait_queue() override { return &waiters_; }

    void queue(int number, uint32_t mask, uint32_t cookie, std::string name) {
        std::lock_guard<std::mutex> held(lock_);
        if (events_.size() >= kMostEvents) {
            if (events_.back().mask == IN_Q_OVERFLOW_) return;
            number = -1, mask = IN_Q_OVERFLOW_, cookie = 0;
            name.clear();
        } else if (!events_.empty()) {
            const Event& last = events_.back();
            if (last.mask == mask && last.number == number && last.name == name && !(mask & IN_IGNORED_)) return;
        }
        events_.push_back({number, mask, cookie, std::move(name)});
        waiters_.wake_all();
    }

    // With g_lock.
    void drop(int number);
    std::map<int, Watch> watches_;
    int last_number_ = 0;

private:
    struct Event {
        int number;
        uint32_t mask, cookie;
        std::string name;
    };
    static constexpr size_t kHeader = 16;
    // The name ends with a zero at least and fills up to the next header.
    static size_t name_size(const Event& e) { return e.name.empty() ? 0 : (e.name.size() + kHeader) & ~(kHeader - 1); }
    static size_t size(const Event& e) { return kHeader + name_size(e); }

    int64_t take(uint64_t buf, uint64_t len) {
        std::vector<uint8_t> out;
        while (!events_.empty() && out.size() + size(events_.front()) <= len) {
            const Event& e = events_.front();
            const uint32_t header[4] = {static_cast<uint32_t>(e.number), e.mask, e.cookie, static_cast<uint32_t>(name_size(e))};
            const size_t at = out.size();
            out.resize(at + size(e), 0);
            std::memcpy(&out[at], header, kHeader);
            std::memcpy(&out[at] + kHeader, e.name.data(), e.name.size());
            events_.pop_front();
        }
        if (out.empty()) return -EINVAL_;
        return guest_write(buf, out.data(), out.size()) ? static_cast<int64_t>(out.size()) : -EFAULT_;
    }

    std::mutex lock_;
    std::deque<Event> events_;
    WaitQueue waiters_;
};

std::shared_ptr<Root> root_of(const std::wstring& key) {
    for (const auto& root : g_roots)
        if (key == root->key || below(key, root->key)) return root;
    return nullptr;
}

void InotifyFile::drop(int number) {
    const auto it = watches_.find(number);
    if (it == watches_.end()) return;
    const auto range = g_watches.equal_range(it->second.key);
    g_watches.erase(std::find_if(range.first, range.second, [&](const auto& w) { return w.second == &it->second; }));
    if (Root* root = it->second.root.get(); root && --root->watches == 0) root->host->wake();  // its thread ends
    watches_.erase(it);
    if (!g_watches.empty()) return;
    g_own.clear();
    g_generation.store(0, std::memory_order_release);
}

// The watches on a path itself, by file and number: telling one can remove it.
std::vector<std::pair<InotifyFile*, int>> watches_on(const std::wstring& key) {
    std::vector<std::pair<InotifyFile*, int>> out;
    const auto range = g_watches.equal_range(key);
    for (auto it = range.first; it != range.second; ++it) out.push_back({it->second->file, it->second->number});
    std::sort(out.begin(), out.end());
    return out;
}

void tell_watch(InotifyFile* file, int number, uint32_t event, uint32_t cookie = 0, const std::string& name = {}) {
    const auto it = file->watches_.find(number);
    if (it == file->watches_.end() || !(it->second.mask & event & IN_ALL_EVENTS_)) return;
    file->queue(number, event, cookie, name);
    if (!(it->second.mask & IN_ONESHOT_)) return;
    file->queue(number, IN_IGNORED_, 0, {});
    file->drop(number);
}

// To the watches of the directory it is in, and to its own unless it is about the name.
void tell_all(const std::wstring& path, const std::wstring& key, bool directory, uint32_t event, uint32_t cookie = 0) {
    const uint32_t mask = directory ? event | IN_ISDIR_ : event;
    if (const auto watches = watches_on(parent_key(key)); !watches.empty()) {
        const std::string name = name_of(path);
        for (const auto& [file, number] : watches) tell_watch(file, number, mask, cookie, name);
    }
    if (!(event & (IN_CREATE_ | IN_DELETE_ | IN_MOVED_FROM_ | IN_MOVED_TO_)))
        for (const auto& [file, number] : watches_on(key)) tell_watch(file, number, mask, cookie);
}

// The file of these watches is gone.
void end_watches(const std::vector<std::pair<InotifyFile*, int>>& watches) {
    for (const auto& [file, number] : watches) {
        tell_watch(file, number, IN_DELETE_SELF_);
        if (!file->watches_.count(number)) continue;
        file->queue(number, IN_IGNORED_, 0, {});
        file->drop(number);
    }
}

void tell_removed(const std::wstring& path, const std::wstring& key, bool directory) {
    const auto own = watches_on(key);
    if (!directory)
        for (const auto& [file, number] : own) tell_watch(file, number, IN_ATTRIB_);  // one name less
    tell_all(path, key, directory, IN_DELETE_);
    end_watches(own);
}

void tell_moved(const std::wstring& from, const std::wstring& from_key, const std::wstring& to, const std::wstring& to_key, bool directory) {
    const auto replaced = from_key == to_key ? std::vector<std::pair<InotifyFile*, int>>() : watches_on(to_key);
    if (!++g_cookie) ++g_cookie;
    tell_all(from, from_key, directory, IN_MOVED_FROM_, g_cookie);
    tell_all(to, to_key, directory, IN_MOVED_TO_, g_cookie);
    for (const auto& [file, number] : replaced) tell_watch(file, number, IN_ATTRIB_);
    end_watches(replaced);
    // The watches on it and below go with it.
    std::vector<Watch*> moved;
    for (const auto& [key, watch] : g_watches)
        if (key == from_key || below(key, from_key)) moved.push_back(watch);
    for (Watch* w : moved) {
        const auto range = g_watches.equal_range(w->key);
        g_watches.erase(std::find_if(range.first, range.second, [&](const auto& it) { return it.second == w; }));
        w->path = to + w->path.substr(from.size());
        w->key = to_key + w->key.substr(from_key.size());
        g_watches.emplace(w->key, w);
    }
    if (!moved.empty()) g_generation.store(++g_generations, std::memory_order_release);
    for (const auto& [file, number] : watches_on(to_key)) tell_watch(file, number, IN_MOVE_SELF_);
}

// --- what the host tells --------------------------------------------------------

// How long the rest of a move or a deletion may take. Its records are written one after the other.
constexpr int64_t kMoveTime = 20;
constexpr int64_t kRemembered = 1000;

// A file that somebody wrote to has to be closed before it is moved or removed.
void tell_closed(Root& root, const std::wstring& key) {
    const auto it = root.written.find(key);
    if (it == root.written.end() || it->second.closed) return;
    it->second.closed = true;
    it->second.next = now_ms() + kRemembered;
    tell_all(it->second.path, key, false, IN_CLOSE_WRITE_);
}

void tell_closed_before_move(Root& root, const std::wstring& key, const std::wstring& to, const std::wstring& to_key) {
    tell_closed(root, key);
    auto entry = root.written.extract(key);
    root.written.erase(to_key);
    if (entry.empty()) return;
    entry.key() = to_key;
    entry.mapped().path = to;
    root.written.insert(std::move(entry));
}

void written(Root& root, const os::DirectoryChange& change, const std::wstring& key) {
    bool wanted = false;
    for (const std::wstring& watched : {key, parent_key(key)}) {
        const auto range = g_watches.equal_range(watched);
        wanted = wanted || std::any_of(range.first, range.second, [](const auto& w) { return w.second->mask & IN_CLOSE_WRITE_; });
    }
    const int64_t now = now_ms();
    root.written[key] = {change.path, wanted ? now : now + kRemembered, 5, ++g_turn, change.content, !wanted};
}

void collect(Root& root, bool all, const std::wstring* path = nullptr, const std::wstring* other = nullptr);

// Tells the changes that are complete, or with `all` as they are.
void tell_changes(Root& root, bool all) {
    using Kind = os::DirectoryChange;
    auto& changes = root.changes;
    int64_t looks = 0;  // at the first change
    while (!changes.empty()) {
        const Root::Pending change = changes.front();
        // Whether to look at it again because the rest is not there yet. The two
        // records of a rename are written at once, but not in one step.
        const bool young = root.looked - change.time < kMoveTime;
        const auto incomplete = [&](int64_t tries) {
            if (!young || (all && looks >= tries)) return false;
            ++looks;
            if (all) collect(root, true);
            return true;
        };
        const auto rest = changes.begin() + 1;
        const std::wstring key = os::path_key(change.path);
        const auto moved = [&](std::deque<Root::Pending>::iterator to) {
            const std::wstring to_path = to->path, to_key = os::path_key(to_path);
            changes.erase(to);
            changes.pop_front();
            looks = 0;
            tell_closed_before_move(root, key, to_path, to_key);
            tell_moved(change.path, key, to_path, to_key, change.directory);
        };
        switch (change.kind) {
            case Kind::kRenamedFrom: {
                const auto to = std::find_if(rest, changes.end(), [&](const Kind& c) { return c.kind == Kind::kRenamedTo && c.file == change.file; });
                if (to != changes.end()) {
                    moved(to);
                    continue;
                }
                if (incomplete(INT64_MAX)) {
                    if (!all) return;
                    continue;
                }
                tell_closed(root, key);
                tell_all(change.path, key, change.directory, IN_MOVED_FROM_, ++g_cookie);
                break;
            }
            case Kind::kRemoved: {
                // Into another directory: removed here, added there.
                const auto to = std::find_if(rest, changes.end(), [&](const Kind& c) { return c.kind == Kind::kAdded && c.file && c.file == change.file; });
                if (to != changes.end()) {
                    moved(to);
                    continue;
                }
                // Another file takes its name: that move tells it all.
                const auto next = std::find_if(rest, changes.end(), [&](const Kind& c) {
                    return (c.kind == Kind::kRenamedTo || c.kind == Kind::kAdded) && os::path_key(c.path) == key;
                });
                if (next != changes.end() && (next->kind == Kind::kRenamedTo || std::any_of(rest, next, [&](const Kind& c) {
                                                  return c.kind == Kind::kRemoved && c.file && c.file == next->file;
                                              }))) {
                    tell_closed(root, key);
                    break;
                }
                if (next == changes.end() && incomplete(1)) {
                    if (!all) return;
                    continue;
                }
                tell_closed(root, key);
                tell_removed(change.path, key, change.directory);
                // Whole trees go with one record when they leave for elsewhere.
                std::vector<std::pair<InotifyFile*, int>> lost;
                for (const auto& [other, watch] : g_watches)
                    if (below(other, key)) lost.push_back({watch->file, watch->number});
                end_watches(lost);
                break;
            }
            case Kind::kAdded:
                tell_all(change.path, key, change.directory, change.moved_here ? IN_MOVED_TO_ : IN_CREATE_, change.moved_here ? ++g_cookie : 0);
                if (!change.directory && !change.moved_here) written(root, change, key);
                break;
            case Kind::kRenamedTo: tell_all(change.path, key, change.directory, IN_MOVED_TO_, ++g_cookie); break;
            case Kind::kModified: {
                const auto last = root.written.find(key);
                const bool known = last != root.written.end() && last->second.content == change.content;
                if (known && !last->second.closed) break;  // told, and that it is closed comes yet
                // Java changes the attributes of a file before it deletes it. If
                // it was written to in the same moment, only what follows shows
                // that this is no new content.
                if (change.attributes_only || known) {
                    const auto next = std::find_if(rest, changes.end(), [&](const Kind& c) { return os::path_key(c.path) == key; });
                    if (next == changes.end() && incomplete(1)) {
                        if (!all) return;
                        continue;
                    }
                    if (next != changes.end() && next->kind == Kind::kRemoved) break;
                }
                tell_all(change.path, key, false, change.attributes_only ? IN_ATTRIB_ : IN_MODIFY_);
                if (!change.attributes_only) written(root, change, key);
                break;
            }
        }
        changes.pop_front();
        looks = 0;
    }
}

// Reads what the host has, without its records of what the guest did itself: to
// `path` and `other` in this system call, and to the files in g_own before.
void collect(Root& root, bool all, const std::wstring* path, const std::wstring* other) {
    std::vector<os::DirectoryChange> changes;
    root.looked = now_ms();
    if (!root.host->take(changes, all)) {
        LOGW("files", "more changes in %s than there is room for", narrow(root.key).c_str());
        std::vector<InotifyFile*> files;
        for (const auto& [key, w] : g_watches)
            if (std::find(files.begin(), files.end(), w->file) == files.end()) files.push_back(w->file);
        for (InotifyFile* file : files) file->queue(-1, IN_Q_OVERFLOW_, 0, {});
    }
    for (os::DirectoryChange& change : changes) {
        const std::wstring key = os::path_key(change.path);
        if (change.kind == os::DirectoryChange::kModified && !g_watches.count(key) && !g_watches.count(parent_key(key))) continue;
        const bool written = change.kind == os::DirectoryChange::kModified && !change.attributes_only && g_own.count(key);
        if (written || (path && (key == *path || key == *other))) {
            g_own.erase(key);
            continue;
        }
        root.changes.push_back({std::move(change), now_ms()});
    }
}

// Tells the changes in one root until nobody watches there.
void run(std::shared_ptr<Root> root) {
    std::unique_lock<std::mutex> held(g_lock);
    for (;;) {
        collect(*root, false);
        tell_changes(*root, false);
        if (!root->watches) break;
        // Which of the written files have been closed?
        std::vector<Root::Written> due;
        int64_t next = root->changes.empty() ? INT64_MAX : root->changes.front().time + kMoveTime;
        const int64_t now = now_ms();
        std::erase_if(root->written, [&](const auto& w) { return w.second.closed && w.second.next <= now; });
        for (auto& [key, w] : root->written) {
            if (w.closed) continue;
            if (w.next <= now) {
                due.push_back(w);
                w.next = now + w.delay;
                w.delay = std::min<int64_t>(w.delay * 2, 500);
            }
            next = std::min(next, w.next);
        }
        held.unlock();
        if (due.empty()) root->host->wait(next == INT64_MAX ? -1 : static_cast<int>(std::max<int64_t>(next - now, 0)));
        std::erase_if(due, [](const Root::Written& w) { return os::file_in_use(w.path); });
        held.lock();
        if (due.empty()) continue;
        // The host has recorded by now what was written last, and that comes first.
        collect(*root, true);
        tell_changes(*root, false);
        if (!root->changes.empty()) continue;
        for (const Root::Written& w : due) {
            const std::wstring key = os::path_key(w.path);
            const auto it = root->written.find(key);
            if (it != root->written.end() && it->second.turn == w.turn) tell_closed(*root, key);
        }
    }
    g_roots.erase(std::find(g_roots.begin(), g_roots.end(), root));
}

}  // namespace

bool enabled() { return g_enabled; }

std::shared_ptr<OpenFile> make_inotify() { return std::make_shared<InotifyFile>(); }

int64_t add(const std::shared_ptr<OpenFile>& inotify, const std::string& path, uint32_t mask) {
    const auto file = std::dynamic_pointer_cast<InotifyFile>(inotify);
    if (!file) return -EINVAL_;
    constexpr uint32_t kKnown = IN_ALL_EVENTS_ | IN_UNMOUNT_ | IN_Q_OVERFLOW_ | IN_IGNORED_ | IN_ONLYDIR_ | IN_DONT_FOLLOW_ | IN_EXCL_UNLINK_ |
                                IN_MASK_CREATE_ | IN_MASK_ADD_ | IN_ISDIR_ | IN_ONESHOT_;
    if (!(mask & kKnown) || ((mask & IN_MASK_ADD_) && (mask & IN_MASK_CREATE_))) return -EINVAL_;
    kstat st;
    const bool follow = !(mask & IN_DONT_FOLLOW_);
    if (const int64_t e = stat_path(path, follow, st)) return e;
    if ((mask & IN_ONLYDIR_) && (st.st_mode & S_IFMT_) != S_IFDIR_) return -ENOTDIR_;
    Resolved r;
    if (const int e = vfs().resolve(path, follow, r)) return e;
    // What has no file on the host (/proc, /dev) can be watched, and never changes.
    const std::wstring host = r.kind == Resolved::Host ? r.host : widen("\1" + r.guest), key = os::path_key(host);

    std::lock_guard<std::mutex> held(g_lock);
    const uint32_t kinds = mask & (IN_ALL_EVENTS_ | IN_ONESHOT_ | IN_EXCL_UNLINK_);
    for (const auto& [owner, number] : watches_on(key)) {
        if (owner != file.get()) continue;
        if (mask & IN_MASK_CREATE_) return -EEXIST_;
        uint32_t& old = file->watches_[number].mask;
        old = mask & IN_MASK_ADD_ ? old | kinds : kinds;
        return number;
    }
    if (g_watches.size() >= kMostWatches) return -ENOSPC_;
    std::shared_ptr<Root> root;
    if (r.kind == Resolved::Host && !r.read_only) {
        root = root_of(key);
        if (root) {
            // What happened before this is not its concern.
            collect(*root, true);
            tell_changes(*root, true);
        } else if (auto host_watch = os::DirectoryWatch::open(parent_key(r.mount->host))) {
            root = std::make_shared<Root>();
            root->key = parent_key(os::path_key(r.mount->host));
            root->host = std::move(host_watch);
            g_roots.push_back(root);
            std::thread(run, root).detach();
        } else {
            LOGW("files", "%s is watched for the app's own changes only", path.c_str());
        }
        if (root) ++root->watches;
    }
    const int number = ++file->last_number_;
    Watch& w = file->watches_[number];
    w = {file.get(), number, kinds, host, key, root};
    g_watches.emplace(key, &w);
    g_generation.store(++g_generations, std::memory_order_release);
    return number;
}

int64_t remove(const std::shared_ptr<OpenFile>& inotify, int number) {
    const auto file = std::dynamic_pointer_cast<InotifyFile>(inotify);
    if (!file) return -EINVAL_;
    std::lock_guard<std::mutex> held(g_lock);
    if (!file->watches_.count(number)) return -EINVAL_;
    file->queue(number, IN_IGNORED_, 0, {});
    file->drop(number);
    return 0;
}

bool tell(const std::wstring& path, bool directory, uint32_t event) {
    const std::wstring key = os::path_key(path);
    std::lock_guard<std::mutex> held(g_lock);
    if (!g_watches.count(key) && !g_watches.count(parent_key(key))) return false;
    if (const auto root = root_of(key)) {
        // What others did before comes first. To be sure of that costs a
        // moment, and does not matter while a file is read or written.
        collect(*root, event == IN_OPEN_);
        tell_changes(*root, true);
        if (event == IN_MODIFY_) g_own.insert(key);
    }
    tell_all(path, key, directory, event);
    return true;
}

void Change::begin(const std::wstring& path, const std::wstring* other) {
    const std::wstring key = os::path_key(path), other_key = other ? os::path_key(*other) : key;
    g_lock.lock();
    bool watched = false;
    for (const std::wstring* k : {&key, &other_key}) watched = watched || g_watches.count(*k) || g_watches.count(parent_key(*k));
    // Those below a directory that moves go with it.
    if (!watched && other)
        for (const auto& [k, w] : g_watches) watched = watched || below(k, key);
    if (!watched) {
        g_lock.unlock();
        return;
    }
    held_ = true;
    path_ = path;
    other_ = other ? *other : path;
    if (const auto root = root_of(key)) {
        collect(*root, true);
        tell_changes(*root, true);
    }
}

void Change::end() {
    const std::wstring key = os::path_key(path_), other_key = os::path_key(other_);
    const auto root = root_of(key);
    if (root) {
        collect(*root, true, &key, &other_key);
        tell_changes(*root, false);
    }
    for (const Event& e : events_) {
        if (root && e.event == IN_DELETE_) tell_closed(*root, key);
        if (root && e.event == IN_MOVED_FROM_) tell_closed_before_move(*root, key, other_, other_key);
        if (e.event == IN_MOVED_FROM_) tell_moved(path_, key, other_, other_key, e.directory);
        else if (e.event == IN_DELETE_) tell_removed(path_, key, e.directory);
        else tell_all(path_, key, e.directory, e.event);
        if (e.event == IN_CLOSE_WRITE_) g_own.erase(key);
    }
    g_lock.unlock();
}

}  // namespace watch
}  // namespace axrb
