#include "vfs.h"

#include "linux.h"
#include "log.h"
#include "platform/host_fs.h"


#include <algorithm>
#include <cctype>
#include <filesystem>
#include <set>

namespace axrb {
using namespace linux_abi;

Vfs& vfs() {
    static Vfs instance;
    return instance;
}

// Characters Windows refuses in a name go to U+F000 + c, the convention
// Cygwin and WSL use, so they show up recognisably in Explorer.
std::wstring escape_component(const std::string& name) {
    std::wstring wide = widen(name);
    std::wstring out;
    out.reserve(wide.size());
    for (size_t i = 0; i < wide.size(); ++i) {
        wchar_t c = wide[i];
        bool trailing = (i + 1 == wide.size()) && (c == L'.' || c == L' ') && name != "." && name != "..";
        if (c < 0x20 || c == L':' || c == L'*' || c == L'?' || c == L'"' || c == L'<' || c == L'>' || c == L'|' ||
            c == L'\\' || trailing)
            out.push_back(static_cast<wchar_t>(0xf000 + c));
        else
            out.push_back(c);
    }
    return out;
}

std::string unescape_component(const std::wstring& name) {
    std::wstring out = name;
    for (auto& c : out)
        if (c >= 0xf000 && c < 0xf080) c = static_cast<wchar_t>(c - 0xf000);
    return narrow(out);
}

static std::vector<std::string> split_path(const std::string& path) {
    std::vector<std::string> parts;
    size_t at = 0;
    while (at < path.size()) {
        size_t slash = path.find('/', at);
        if (slash == std::string::npos) slash = path.size();
        if (slash > at) parts.push_back(path.substr(at, slash - at));
        at = slash + 1;
    }
    return parts;
}

// The spelling of host paths in mounts_: the host's separator only.
static void use_host_separator(std::wstring& path) {
    std::replace(path.begin(), path.end(), os::kOtherSeparator, os::kSeparator);
}

// A host path inside a mount, as the desktop JVM hands out (the framework
// gives Java host paths for the app's directories): its guest path.
bool Vfs::guest_for_host(const std::string& host_path, std::string& guest) const {
    std::wstring wide = widen(host_path);
    use_host_separator(wide);
    std::shared_lock<std::shared_mutex> held(lock_);
    const Mount* best = nullptr;
    for (const Mount& m : mounts_) {
        const size_t n = m.host.size();
#ifdef _WIN32
        if (wide.size() < n || _wcsnicmp(wide.c_str(), m.host.c_str(), n) != 0) continue;
#else
        if (wide.compare(0, n, m.host) != 0) continue;
#endif
        if (wide.size() > n && wide[n] != os::kSeparator) continue;
        if (!best || n > best->host.size()) best = &m;
    }
    if (!best) return false;
    std::string rest = narrow(wide.substr(best->host.size()));
    for (char& c : rest)
        if (c == '\\') c = '/';
    guest = (best->guest.empty() ? "" : best->guest) + rest;
    if (guest.empty()) guest = "/";
    return true;
}

bool Vfs::reaches(const std::wstring& host_directory) const {
    std::vector<std::wstring> roots;
    {
        std::shared_lock<std::shared_mutex> held(lock_);
        for (const Mount& m : mounts_)
            if (!m.is_file) roots.push_back(m.host);
    }
    std::error_code error;
    const std::filesystem::path directory = std::filesystem::canonical(os::fs_path(host_directory), error);
    if (error) return true;  // nothing is known about it
    for (const std::wstring& root : roots) {
        const std::filesystem::path mounted = std::filesystem::canonical(os::fs_path(root), error);
        if (error) continue;  // not there
        for (std::filesystem::path above = directory;; above = above.parent_path()) {
            if (above == mounted) return true;
            if (above == above.parent_path()) break;
        }
    }
    return false;
}

#ifdef _WIN32
void Vfs::add_host_root(const std::wstring&) {}
bool Vfs::is_host_path(const std::string& p) {
    return p.size() >= 3 && std::isalpha(static_cast<unsigned char>(p[0])) && p[1] == ':' && (p[2] == '\\' || p[2] == '/');
}
#else
// Host paths look like the guest's here. One is a host path when it lies in a
// host directory that was mounted and does not begin like a directory Android
// has. The list has its own lock: normalize() runs with and without the Vfs's.
static std::shared_mutex g_host_roots_lock;
static std::set<std::string> g_host_roots;

void Vfs::add_host_root(const std::wstring& host) {
    static const std::set<std::string> android = {"data", "system", "vendor", "proc", "dev", "sys", "sdcard", "storage", "apex", "mnt", "odm", "product", "system_ext"};
    std::string root = os::native_path(host);
    std::error_code error;
    // Java's canonical paths have no symbolic links (/var is one on macOS).
    for (std::string path : {root, std::filesystem::weakly_canonical(root, error).string()}) {
        while (path.size() > 1 && path.back() == '/') path.pop_back();
        const size_t end = path.find('/', 1);
        if (path.size() < 2 || path[0] != '/' || android.count(path.substr(1, end - 1))) continue;
        std::unique_lock<std::shared_mutex> held(g_host_roots_lock);
        g_host_roots.insert(path);
    }
}

bool Vfs::is_host_path(const std::string& p) {
    if (p.size() < 2 || p[0] != '/') return false;
    std::shared_lock<std::shared_mutex> held(g_host_roots_lock);
    for (const std::string& root : g_host_roots)
        if (p.compare(0, root.size(), root) == 0 && (p.size() == root.size() || p[root.size()] == '/')) return true;
    return false;
}
#endif

std::string Vfs::normalize(const std::string& base, const std::string& input) {
    std::string mapped;
    const std::string& path = is_host_path(input) && vfs().guest_for_host(input, mapped) ? mapped : input;
    std::string joined = (!path.empty() && path[0] == '/') ? path : (base + "/" + path);
    std::vector<std::string> out;
    for (auto& part : split_path(joined)) {
        if (part == ".") continue;
        if (part == "..") {
            if (!out.empty()) out.pop_back();
            continue;
        }
        out.push_back(part);
    }
    std::string result;
    for (auto& part : out) result += "/" + part;
    return result.empty() ? "/" : result;
}

void Vfs::add_mount(const std::string& guest, const std::wstring& host, bool read_only, bool is_file) {
    // Mount ancestors in writable storage must also exist on the host. A
    // purely virtual Android/obb ancestor otherwise makes File.mkdirs stop
    // early, and creating its Android/data sibling fails with ENOENT.
    const std::string normalized = normalize("/", guest);
    const size_t slash = normalized.rfind('/');
    if (slash != std::string::npos && slash > 0) {
        Resolved parent;
        if (!resolve(normalized.substr(0, slash), true, parent) && parent.mount &&
            !parent.mount->read_only && !parent.host.empty()) {
            std::error_code error;
            std::filesystem::create_directories(os::fs_path(parent.host), error);
            if (error) LOGW("vfs", "cannot create mount parent for %s: %s", guest.c_str(), error.message().c_str());
        }
    }
    std::unique_lock<std::shared_mutex> held(lock_);
    std::string prefix = guest == "/" ? "" : normalize("/", guest);
    mounts_.erase(std::remove_if(mounts_.begin(), mounts_.end(), [&](const Mount& m) { return m.guest == prefix; }),
                  mounts_.end());
    // One spelling of the host path (one separator, none at the end), so
    // host paths handed back by Java map to their mount (guest_for_host).
    std::wstring canonical = host;
    use_host_separator(canonical);
    while (canonical.size() > 3 && canonical.back() == os::kSeparator) canonical.pop_back();
    add_host_root(canonical);
    mounts_.push_back({prefix, canonical, read_only, is_file});
    std::sort(mounts_.begin(), mounts_.end(), [](const Mount& a, const Mount& b) { return a.guest.size() > b.guest.size(); });
}

void Vfs::add_symlink(const std::string& guest, const std::string& target) {
    std::unique_lock<std::shared_mutex> held(lock_);
    symlinks_[normalize("/", guest)] = target;
}

void Vfs::add_synthetic(const std::string& guest, SyntheticReader reader) {
    std::unique_lock<std::shared_mutex> held(lock_);
    synthetic_[normalize("/", guest)] = std::move(reader);
}

void Vfs::add_synthetic_dir(const std::string& guest, std::vector<std::string> children) {
    std::unique_lock<std::shared_mutex> held(lock_);
    synthetic_dirs_[normalize("/", guest)] = std::move(children);
}

void Vfs::add_device(const std::string& guest, const std::string& device) {
    std::unique_lock<std::shared_mutex> held(lock_);
    devices_[normalize("/", guest)] = device;
}

void Vfs::set_dynamic_dir(const std::string& prefix, std::function<bool(const std::string&, Resolved&)> resolver) {
    std::unique_lock<std::shared_mutex> held(lock_);
    dynamic_.push_back({normalize("/", prefix), std::move(resolver)});
}

std::wstring Vfs::host_path_for(const Mount& mount, const std::string& guest) const {
    std::wstring host = mount.host;
    if (mount.is_file) return host;
    std::string rest = guest.substr(mount.guest.size());
    for (auto& part : split_path(rest)) {
        if (!host.empty() && host.back() != os::kSeparator) host.push_back(os::kSeparator);
        host += escape_component(part);
    }
    return host;
}

int64_t Vfs::host_info(const std::wstring& host, os::FileInfo& out) const {
    return quick() ? os::quick_path_info(host, out) : os::path_info(host, out);
}

bool Vfs::host_exists(const std::wstring& host, bool* directory) const {
    return quick() ? os::quick_path_exists(host, directory) : os::path_exists(host, directory);
}

int Vfs::resolve_once(const std::string& path, Resolved& out) const {
    out = Resolved{};
    out.guest = path;
    if (auto it = devices_.find(path); it != devices_.end()) {
        out.kind = Resolved::Device;
        out.device = it->second;
        return 0;
    }
    if (auto it = synthetic_.find(path); it != synthetic_.end()) {
        out.kind = Resolved::Synthetic;
        out.reader = it->second;
        out.read_only = true;
        return 0;
    }
    if (auto it = synthetic_dirs_.find(path); it != synthetic_dirs_.end()) {
        out.kind = Resolved::SyntheticDir;
        out.children = it->second;
        out.read_only = true;
        return 0;
    }
    for (const auto& [prefix, resolver] : dynamic_) {
        if (path == prefix || (path.size() > prefix.size() && path.compare(0, prefix.size(), prefix) == 0 &&
                               path[prefix.size()] == '/')) {
            std::string rest = path.substr(prefix.size());
            if (resolver(rest, out)) {
                out.guest = path;
                return out.kind == Resolved::None ? -ENOENT_ : 0;
            }
        }
    }
    for (const Mount& mount : mounts_) {
        bool match = mount.guest.empty() || path == mount.guest ||
                     (path.size() > mount.guest.size() && path.compare(0, mount.guest.size(), mount.guest) == 0 &&
                      path[mount.guest.size()] == '/');
        if (!match) continue;
        if (mount.is_file && path != mount.guest) return -ENOTDIR_;
        out.kind = Resolved::Host;
        out.mount = &mount;
        out.read_only = mount.read_only;
        out.host = host_path_for(mount, path);
        // Quick: the host is asked last, about the few paths it matters for.
        const bool ask_last = quick();
        if (ask_last || !os::path_exists(out.host)) {
            // A directory that exists only because something is mounted or
            // synthesized beneath it (/data, /proc, /sys/devices...).
            std::string below = path == "/" ? "/" : path + "/";
            bool parent_of_something = false;
            for (const Mount& other : mounts_)
                if (!other.guest.empty() && other.guest.compare(0, below.size(), below) == 0) parent_of_something = true;
            for (const auto& [name, reader] : synthetic_)
                if (name.compare(0, below.size(), below) == 0) parent_of_something = true;
            for (const auto& [name, children] : synthetic_dirs_)
                if (name.compare(0, below.size(), below) == 0) parent_of_something = true;
            for (const auto& [name, target] : symlinks_)
                if (name.compare(0, below.size(), below) == 0) parent_of_something = true;
            for (const auto& [name, device] : devices_)
                if (name.compare(0, below.size(), below) == 0) parent_of_something = true;
            for (const auto& [name, resolver] : dynamic_)
                if (name.compare(0, below.size(), below) == 0) parent_of_something = true;
            if (parent_of_something && !(ask_last && host_exists(out.host))) {
                out.kind = Resolved::SyntheticDir;
                out.read_only = true;
            }
        }
        return 0;
    }
    return -ENOENT_;
}

bool Vfs::dynamic_link(const std::string& path, std::string& target) const {
    for (const auto& [prefix, resolver] : dynamic_) {
        if (path.size() > prefix.size() && path.compare(0, prefix.size(), prefix) == 0 && path[prefix.size()] == '/') {
            Resolved r;
            if (resolver(path.substr(prefix.size()), r) && r.kind == Resolved::None && !r.guest.empty()) {
                target = r.guest;  // dynamic symlink: resolver reports the target in `guest`
                return true;
            }
        }
    }
    return false;
}

int Vfs::resolve(const std::string& absolute, bool follow, Resolved& out) const {
    std::shared_lock<std::shared_mutex> held(lock_);
    std::string path = normalize("/", absolute);
    for (int hops = 0; hops < 40; ++hops) {
        auto parts = split_path(path);
        std::string current;
        bool restarted = false;
        for (size_t i = 0; i < parts.size(); ++i) {
            std::string candidate = current + "/" + parts[i];
            bool last = i + 1 == parts.size();
            std::string target;
            bool is_link = false;
            if (!last || follow) {
                auto link = symlinks_.find(candidate);
                if (link != symlinks_.end()) {
                    target = link->second;
                    is_link = true;
                } else {
                    is_link = dynamic_link(candidate, target);
                }
            }
            if (is_link) {
                std::string base = current.empty() ? "/" : current;
                std::string next = normalize(base, target);
                for (size_t k = i + 1; k < parts.size(); ++k) next += "/" + parts[k];
                path = normalize("/", next);
                restarted = true;
                break;
            }
            current = candidate;
        }
        if (!restarted) return resolve_once(current.empty() ? "/" : current, out);
    }
    return -ELOOP_;
}

bool Vfs::readlink(const std::string& absolute, std::string& target) const {
    // Links in the parent directories are followed (/proc/self/fd/3).
    std::string path = normalize("/", absolute);
    size_t slash = path.rfind('/');
    if (slash != 0 && slash != std::string::npos) {
        Resolved parent;
        if (resolve(path.substr(0, slash), true, parent) == 0) path = (parent.guest == "/" ? "" : parent.guest) + path.substr(slash);
    }
    std::shared_lock<std::shared_mutex> held(lock_);
    auto it = symlinks_.find(path);
    if (it != symlinks_.end()) {
        target = it->second;
        return true;
    }
    return dynamic_link(path, target);
}

std::vector<std::pair<std::string, uint8_t>> Vfs::virtual_children(const std::string& dir) const {
    std::shared_lock<std::shared_mutex> held(lock_);
    std::string below = dir == "/" ? "/" : dir + "/";
    std::map<std::string, uint8_t> names;
    auto consider = [&](const std::string& full, uint8_t type) {
        if (full.size() <= below.size() || full.compare(0, below.size(), below) != 0) return;
        std::string rest = full.substr(below.size());
        size_t slash = rest.find('/');
        if (slash == std::string::npos) names.emplace(rest, type);
        else names.emplace(rest.substr(0, slash), DT_DIR_);
    };
    for (const Mount& m : mounts_)
        if (!m.guest.empty()) consider(m.guest, m.is_file ? DT_REG_ : DT_DIR_);
    for (const auto& [name, reader] : synthetic_) consider(name, DT_REG_);
    for (const auto& [name, children] : synthetic_dirs_) consider(name, DT_DIR_);
    for (const auto& [name, target] : symlinks_) consider(name, DT_LNK_);
    for (const auto& [name, device] : devices_) consider(name, DT_CHR_);
    for (const auto& [name, resolver] : dynamic_) consider(name, DT_DIR_);
    if (auto it = synthetic_dirs_.find(dir == "/" ? "/" : dir); it != synthetic_dirs_.end())
        for (auto& child : it->second) names.emplace(child, DT_UNKNOWN_);
    return {names.begin(), names.end()};
}

}  // namespace axrb
