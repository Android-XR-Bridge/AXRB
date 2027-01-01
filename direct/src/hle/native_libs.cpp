// The extracted copies of an APK's arm64 libraries: see native_libs.h.

#include "native_libs.h"

#include "../jit_warm.h"
#include "../linux.h"
#include "../platform/host_fs.h"
#include "../platform/os.h"
#include "../platform/text.h"

#include "arun/zip_reader.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <set>
#include <system_error>
#include <thread>

namespace axrb::hle {

namespace {

const std::string kPrefix = "lib/arm64-v8a/";

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

std::string folded(std::string name) {
    for (char& c : name) c = lower(c);
    return name;
}

// Safe names are ASCII.
std::wstring wide(const std::string& name) { return std::wstring(name.begin(), name.end()); }

// The entries below lib/arm64-v8a/ by name, each with the entry it is in the
// archive (null when it is not extracted).
struct Listing {
    NativeLibraries info;
    std::vector<const arun::pkg::ZipEntry*> entries;
};

Listing list(const arun::pkg::ZipReader& zip) {
    std::vector<const arun::pkg::ZipEntry*> found;
    std::vector<WarmLibrary> identity;
    for (const auto& entry : zip.entries()) {
        if (entry.is_directory || entry.name.rfind(kPrefix, 0) != 0) continue;
        found.push_back(&entry);
        identity.push_back({entry.name, entry.uncompressed_size, entry.crc32});
    }
    std::stable_sort(found.begin(), found.end(),
                     [](const arun::pkg::ZipEntry* a, const arun::pkg::ZipEntry* b) { return a->name < b->name; });
    Listing listing;
    listing.info.fingerprint = warm_library_fingerprint(std::move(identity));
    std::set<std::string> files;
    for (const arun::pkg::ZipEntry* entry : found) {
        NativeLibrary library{entry->name, {}, entry->uncompressed_size, entry->crc32};
        const std::string file = entry->name.substr(kPrefix.size());
        // Of entries with one name the first in the archive, which is the one the
        // reader finds; of names Windows does not tell apart, the first by name.
        const bool extract = safe_library_file_name(file) && files.insert(folded(file)).second;
        if (extract) library.file = file;
        listing.info.libraries.push_back(std::move(library));
        listing.entries.push_back(extract ? entry : nullptr);
    }
    return listing;
}

// What the .complete file of a folder with these libraries says.
std::string manifest(const NativeLibraries& libraries) {
    std::string text = "axrb native libraries 1\n";
    for (const NativeLibrary& library : libraries.libraries) {
        if (library.file.empty()) continue;
        char line[64];
        std::snprintf(line, sizeof line, "\t%llu\t%08x\n", static_cast<unsigned long long>(library.size), library.crc32);
        text += library.file + line;
    }
    return text;
}

bool file_size(const std::wstring& path, uint64_t& size) {
    os::FileInfo info;
    if (os::path_info(path, info) != 0 || info.directory) return false;
    size = info.size;
    return true;
}

uint32_t crc32_of(const std::string& data) {
    static const auto table = [] {
        std::vector<uint32_t> t(256);
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int bit = 0; bit < 8; ++bit) c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    uint32_t crc = 0xffffffffu;
    for (unsigned char byte : data) crc = table[(crc ^ byte) & 0xff] ^ (crc >> 8);
    return crc ^ 0xffffffffu;
}

bool complete(const std::wstring& dir, const std::wstring& marker, const NativeLibraries& libraries, const std::string& expected) {
    std::string text;
    if (!os::read_file(marker, 16u << 20, text) || text != expected) return false;
    for (const NativeLibrary& library : libraries.libraries) {
        uint64_t size = 0;
        if (!library.file.empty() && (!file_size(dir + L"\\" + wide(library.file), size) || size != library.size)) return false;
    }
    return true;
}

// Calls extract(i) for each i of `order` on up to four threads, starting them in
// that order. False, without starting further ones, once a call returned false
// or ran out of memory.
template <typename Extract>
bool extract_all(const std::vector<size_t>& order, const Extract& extract) {
    std::atomic<size_t> next{0};
    std::atomic<bool> ok{true};
    const auto work = [&] {
        try {
            for (size_t at; ok && (at = next++) < order.size();)
                if (!extract(order[at])) ok = false;
        } catch (const std::exception&) {
            ok = false;
        }
    };
    std::vector<std::thread> threads;
    threads.reserve(3);
    try {
        while (threads.size() < 3 && threads.size() + 1 < order.size()) threads.emplace_back(work);
    } catch (const std::system_error&) {
        // No more threads to be had: those there are do it.
    }
    work();
    for (std::thread& thread : threads) thread.join();
    return ok;
}

// Files of the folder that are not libraries of this version (a folder is only
// ever this version's, so: leftovers of something that went wrong), and what
// interrupted runs left beside it. Files in use stay.
void remove_leftovers(const std::wstring& dir, const std::wstring& temp_prefix, const NativeLibraries& libraries) {
    std::set<std::string> keep;
    for (const NativeLibrary& library : libraries.libraries)
        if (!library.file.empty()) keep.insert(folded(library.file));
    std::vector<std::wstring> gone;
    os::list_directory(dir, [&](const std::wstring& name, bool directory) {
        if (directory) return;
        std::string narrow_name;
        bool ascii = true;
        for (wchar_t c : name) {
            ascii = ascii && c < 0x80;
            narrow_name += static_cast<char>(c);
        }
        if (!ascii || !keep.count(folded(narrow_name))) gone.push_back(dir + L"\\" + name);
    });
    const size_t slash = temp_prefix.find_last_of(L"\\/");
    const std::wstring parent = temp_prefix.substr(0, slash + 1), start = temp_prefix.substr(slash + 1);
    os::list_directory(temp_prefix.substr(0, slash), [&](const std::wstring& name, bool directory) {
        if (!directory && name.compare(0, start.size(), start) == 0) gone.push_back(parent + name);
    });
    for (const std::wstring& path : gone) os::remove_file(path);
}

}  // namespace

bool safe_library_file_name(const std::string& name) {
    if (name.empty() || name.size() > 128 || name.front() == ' ' || name.back() == ' ' || name.back() == '.') return false;
    for (unsigned char c : name)
        if (c < 0x20 || c >= 0x7f || std::strchr("<>:\"/\\|?*", c)) return false;
    // Device names, with any extension: NUL, nul.so, COM1.so, ...
    std::string stem = folded(name.substr(0, name.find('.')));
    while (!stem.empty() && stem.back() == ' ') stem.pop_back();
    for (const char* device : {"con", "prn", "aux", "nul", "conin$", "conout$"})
        if (stem == device) return false;
    if (stem.size() == 4 && (stem.compare(0, 3, "com") == 0 || stem.compare(0, 3, "lpt") == 0) && stem[3] >= '0' && stem[3] <= '9')
        return false;
    return true;
}

bool apk_native_libraries(const std::wstring& apk, NativeLibraries& libraries) {
    auto zip = arun::pkg::ZipReader::Open(apk);
    if (!zip.ok()) return false;
    libraries = list(*zip).info;
    return true;
}

std::wstring native_library_dir_name(uint64_t fingerprint) {
    wchar_t name[32];
    std::swprintf(name, std::size(name), L"lib-%016llx", static_cast<unsigned long long>(fingerprint));
    return name;
}

NativeLibraryCache prepare_native_libraries(const std::wstring& apk, const std::wstring& cache, std::wstring& dir,
                                            std::vector<std::string>* skipped) {
    auto zip = arun::pkg::ZipReader::Open(apk);
    if (!zip.ok()) return NativeLibraryCache::kFailed;
    const Listing listing = list(*zip);
    if (skipped)
        for (const NativeLibrary& library : listing.info.libraries)
            if (library.file.empty()) skipped->push_back(library.entry);

    // Absolute: the rename by handle takes no relative name.
    const std::wstring base = os::full_path(cache) + L"\\" + native_library_dir_name(listing.info.fingerprint);
    dir = base;
    const std::wstring marker = base + L".complete";
    const std::string expected = manifest(listing.info);
    if (complete(dir, marker, listing.info, expected)) return NativeLibraryCache::kHit;

    os::make_directories(dir);
    // Incomplete from here on, whatever it was.
    if (const int64_t e = os::remove_file(marker); e != 0 && e != -linux_abi::ENOENT_) return NativeLibraryCache::kFailed;
    const std::wstring temp_prefix = base + L".tmp-";
    const std::wstring temp = temp_prefix + std::to_wstring(os::process_id()) + L"-";
    // The largest first: often one library is most of the work.
    std::vector<size_t> order;
    for (size_t i = 0; i < listing.entries.size(); ++i)
        if (listing.entries[i]) order.push_back(i);
    std::stable_sort(order.begin(), order.end(),
                     [&](size_t a, size_t b) { return listing.info.libraries[a].size > listing.info.libraries[b].size; });
    const bool extracted = extract_all(order, [&](size_t i) {
        const NativeLibrary& library = listing.info.libraries[i];
        auto bytes = zip->Extract(*listing.entries[i]);  // checks the CRC-32
        if (!bytes.ok()) return false;
        const std::wstring target = dir + L"\\" + wide(library.file);
        if (os::write_file_atomically(temp + std::to_wstring(i), target, bytes->data(), bytes->size())) return true;
        // Not replaceable: mapped by another instance of the game, which then
        // extracted it. Good if it is the library, byte for byte.
        std::string existing;
        return os::read_file(target, library.size, existing) && existing.size() == library.size && crc32_of(existing) == library.crc32;
    });
    if (!extracted) return NativeLibraryCache::kFailed;
    remove_leftovers(dir, temp_prefix, listing.info);
    if (!os::write_file_atomically(temp + L"complete", marker, expected.data(), expected.size())) return NativeLibraryCache::kFailed;
    return NativeLibraryCache::kExtracted;
}

}  // namespace axrb::hle
