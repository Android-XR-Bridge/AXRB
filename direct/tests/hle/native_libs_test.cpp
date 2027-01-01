// The cache of an APK's extracted arm64 libraries (src/hle/native_libs.h),
// against APKs made here: an update whose library kept its size, a library an
// update removed, interrupted extractions, and what a start reads when the
// cache is complete.
#include "hle/native_libs.h"
#include "jit_warm.h"
#include "platform/host_fs.h"
#include "platform/os.h"

#include "arun/zip_reader.h"

#ifndef _WIN32
#include <unistd.h>
#endif

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

using namespace axrb;
using namespace axrb::hle;
namespace fs = std::filesystem;

namespace {

uint32_t crc32_of(const std::string& data) {
    uint32_t crc = 0xffffffffu;
    for (unsigned char byte : data) {
        crc ^= byte;
        for (int bit = 0; bit < 8; ++bit) crc = (crc & 1) ? 0xedb88320u ^ (crc >> 1) : crc >> 1;
    }
    return crc ^ 0xffffffffu;
}

void put16(std::string& out, uint32_t v) { out.append({static_cast<char>(v), static_cast<char>(v >> 8)}); }
void put32(std::string& out, uint32_t v) { put16(out, v & 0xffff), put16(out, v >> 16); }

// A ZIP of stored entries.
using Entries = std::vector<std::pair<std::string, std::string>>;
void write_apk(const fs::path& path, const Entries& entries) {
    std::string out, directory;
    for (const auto& [name, data] : entries) {
        const uint32_t offset = static_cast<uint32_t>(out.size()), crc = crc32_of(data), size = static_cast<uint32_t>(data.size());
        put32(out, 0x04034b50), put16(out, 20), put16(out, 0), put16(out, 0), put16(out, 0), put16(out, 0x21);
        put32(out, crc), put32(out, size), put32(out, size), put16(out, static_cast<uint32_t>(name.size())), put16(out, 0);
        out += name + data;
        put32(directory, 0x02014b50), put16(directory, 20), put16(directory, 20), put16(directory, 0), put16(directory, 0);
        put16(directory, 0), put16(directory, 0x21), put32(directory, crc), put32(directory, size), put32(directory, size);
        put16(directory, static_cast<uint32_t>(name.size())), put16(directory, 0), put16(directory, 0), put16(directory, 0);
        put16(directory, 0), put32(directory, 0), put32(directory, offset);
        directory += name;
    }
    const uint32_t at = static_cast<uint32_t>(out.size());
    out += directory;
    put32(out, 0x06054b50), put16(out, 0), put16(out, 0), put16(out, static_cast<uint32_t>(entries.size()));
    put16(out, static_cast<uint32_t>(entries.size())), put32(out, static_cast<uint32_t>(directory.size())), put32(out, at), put16(out, 0);
    std::ofstream(path, std::ios::binary).write(out.data(), static_cast<std::streamsize>(out.size()));
}

std::string read(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}
void write(const fs::path& path, const std::string& data) {
    std::ofstream(path, std::ios::binary).write(data.data(), static_cast<std::streamsize>(data.size()));
}
size_t count(const fs::path& dir) {
    return static_cast<size_t>(std::distance(fs::directory_iterator(dir), fs::directory_iterator()));
}

// The cache's folders, which come back as the runtime's wide paths.
fs::path P(const std::wstring& dir) { return os::fs_path(dir); }

// While this lives the file cannot be opened at all (`all`), or not be
// replaced: on Windows because it is open, elsewhere for want of the rights
// (which root always has: not a test to run as root).
class Locked {
public:
    Locked(const fs::path& file, [[maybe_unused]] bool all) {
#ifdef _WIN32
        handle_ = CreateFileW(file.c_str(), GENERIC_READ, all ? 0 : FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        ok_ = handle_ != INVALID_HANDLE_VALUE;
#else
        // A folder without the right to write keeps its files as they are.
        path_ = all ? file : file.parent_path();
        before_ = fs::status(path_).permissions();
        fs::permissions(path_, all ? fs::perms::none : fs::perms::owner_read | fs::perms::owner_exec);
        ok_ = geteuid() != 0;
#endif
    }
    ~Locked() {
#ifdef _WIN32
        CloseHandle(handle_);
#else
        fs::permissions(path_, before_);
#endif
    }
    bool ok() const { return ok_; }

private:
    bool ok_ = false;
#ifdef _WIN32
    HANDLE handle_ = nullptr;
#else
    fs::path path_;
    fs::perms before_{};
#endif
};

int failures = 0;
#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            std::printf("line %d: %s\n", __LINE__, #condition);                 \
            ++failures;                                                         \
        }                                                                       \
    } while (0)

}  // namespace

int main() {
    arun::pkg::UseFastZipReading(true);  // as hle::launch() does
    const fs::path root = fs::temp_directory_path() / ("axrb-native-libs-test-" + std::to_string(os::process_id()));
    fs::remove_all(root);
    fs::create_directories(root);
    const fs::path cache = root / "hle-cache" / "com.example.game";
    const std::string game1(5000, 'A'), game2(5000, 'B'), engine = "engine code", old = "library of version 1 only";

    // --- file names -------------------------------------------------------------
    for (const char* name : {"libgame.so", "libc++_shared.so", "wrap.sh", "lib a.so", "gdbserver"}) CHECK(safe_library_file_name(name));
    for (const char* name : {"", ".", "..", "a/b.so", "a\\b.so", "..\\x.so", "c:x.so", "lib.so:stream", "lib*.so", "lib?.so",
                             "lib\"x.so", "lib<x.so", "lib|x.so", "lib.so.", "lib.so ", " lib.so", "NUL", "nul.so", "COM1.so",
                             "con", "Aux.tar.gz", "lpt9", "lib\x01.so", "lib\xc3\xa4.so"})
        CHECK(!safe_library_file_name(name));
    CHECK(!safe_library_file_name(std::string(200, 'x')));

    // --- the fingerprint ----------------------------------------------------------
    // What translation profiles have been named after (hle_profile_name): the
    // entries by name, each name, size and CRC-32.
    const fs::path apk1 = root / "v1.apk";
    write_apk(apk1, {{"lib/arm64-v8a/libgame.so", game1}, {"AndroidManifest.xml", "x"}, {"lib/arm64-v8a/libold.so", old},
                     {"lib/arm64-v8a/libengine.so", engine}, {"lib/armeabi-v7a/libgame.so", "arm32"}, {"lib/arm64-v8a/", ""}});
    NativeLibraries v1;
    CHECK(apk_native_libraries(apk1.wstring(), v1));
    CHECK(v1.libraries.size() == 3);
    uint64_t expected = kWarmFingerprintSeed;
    for (const auto& [name, data] : Entries{{"libengine.so", engine}, {"libgame.so", game1}, {"libold.so", old}}) {
        expected = warm_fingerprint(expected, "lib/arm64-v8a/" + name);
        expected = warm_fingerprint(expected, static_cast<uint64_t>(data.size()));
        expected = warm_fingerprint(expected, static_cast<uint64_t>(crc32_of(data)));
    }
    CHECK(v1.fingerprint == expected);
    CHECK(v1.libraries.size() == 3 && v1.libraries[0].file == "libengine.so" && v1.libraries[1].entry == "lib/arm64-v8a/libgame.so" &&
          v1.libraries[1].size == game1.size() && v1.libraries[1].crc32 == crc32_of(game1));
    // The order of the entries and the rest of the APK do not matter.
    const fs::path repacked = root / "v1-repacked.apk";
    write_apk(repacked, {{"lib/arm64-v8a/libold.so", old}, {"lib/arm64-v8a/libengine.so", engine}, {"classes.dex", "other"},
                         {"lib/arm64-v8a/libgame.so", game1}});
    NativeLibraries again;
    CHECK(apk_native_libraries(repacked.wstring(), again) && again.fingerprint == v1.fingerprint);
    CHECK(warm_library_fingerprint({{"b", 1, 2}, {"a", 3, 4}}) == warm_library_fingerprint({{"a", 3, 4}, {"b", 1, 2}}));
    CHECK(warm_library_fingerprint({}) == kWarmFingerprintSeed);
    CHECK(!apk_native_libraries((root / "missing.apk").wstring(), again));

    // --- the first start ----------------------------------------------------------
    // What an earlier build extracted (unversioned) stays as it is.
    fs::create_directories(cache / "lib");
    write(cache / "lib" / "libgame.so", "earlier build");
    std::wstring dir1;
    std::vector<std::string> skipped;
    CHECK(prepare_native_libraries(apk1.wstring(), cache.wstring(), dir1, &skipped) == NativeLibraryCache::kExtracted);
    CHECK(skipped.empty());
    CHECK(P(dir1) == cache / native_library_dir_name(v1.fingerprint));
    CHECK(read(P(dir1) / "libgame.so") == game1 && read(P(dir1) / "libengine.so") == engine &&
          read(P(dir1) / "libold.so") == old);
    CHECK(count(P(dir1)) == 3);
    CHECK(count(cache) == 3);  // lib, lib-<v1>, lib-<v1>.complete: no temporary file
    CHECK(read(cache / "lib" / "libgame.so") == "earlier build");

    // --- a complete cache: nothing is extracted, no library is read -----------------
    // (libgame.so cannot even be opened here.)
    {
        const auto before = fs::last_write_time(P(dir1) / "libengine.so");
        const Locked locked(P(dir1) / "libgame.so", true);
        CHECK(locked.ok());
        std::wstring dir;
        CHECK(prepare_native_libraries(apk1.wstring(), cache.wstring(), dir) == NativeLibraryCache::kHit && dir == dir1);
        CHECK(prepare_native_libraries(repacked.wstring(), cache.wstring(), dir) == NativeLibraryCache::kHit && dir == dir1);
        CHECK(fs::last_write_time(P(dir1) / "libengine.so") == before);
    }

    // --- an update whose library has the size it had ---------------------------------
    const fs::path apk2 = root / "v2.apk";
    write_apk(apk2, {{"lib/arm64-v8a/libgame.so", game2}, {"lib/arm64-v8a/libengine.so", engine}, {"lib/arm64-v8a/libold.so", old}});
    NativeLibraries v2;
    CHECK(apk_native_libraries(apk2.wstring(), v2) && v2.fingerprint != v1.fingerprint);
    CHECK(warm_profile_name("com.example.game", v2.fingerprint) != warm_profile_name("com.example.game", v1.fingerprint));
    std::wstring dir2;
    CHECK(prepare_native_libraries(apk2.wstring(), cache.wstring(), dir2) == NativeLibraryCache::kExtracted);
    CHECK(dir2 != dir1 && read(P(dir2) / "libgame.so") == game2);
    // Version 1 is still whole (and still a hit, when the game is put back).
    CHECK(read(P(dir1) / "libgame.so") == game1);
    std::wstring dir;
    CHECK(prepare_native_libraries(apk1.wstring(), cache.wstring(), dir) == NativeLibraryCache::kHit && dir == dir1);

    // --- an update without a library ---------------------------------------------------
    const fs::path apk3 = root / "v3.apk";
    write_apk(apk3, {{"lib/arm64-v8a/libgame.so", game2}, {"lib/arm64-v8a/libengine.so", engine}});
    std::wstring dir3;
    CHECK(prepare_native_libraries(apk3.wstring(), cache.wstring(), dir3) == NativeLibraryCache::kExtracted);
    CHECK(dir3 != dir2 && dir3 != dir1 && count(P(dir3)) == 2 && !fs::exists(P(dir3) / "libold.so"));
    CHECK(read(P(dir3) / "libgame.so") == game2 && fs::exists(P(dir2) / "libold.so"));

    // --- interrupted extractions ---------------------------------------------------------
    // Stopped between libraries: one complete, one missing, a temporary file,
    // a file that is not this version's, and no .complete.
    const fs::path marker3 = P(dir3 + L".complete");
    CHECK(fs::exists(marker3));
    const std::string manifest3 = read(marker3);
    fs::remove(marker3);
    fs::remove(P(dir3) / "libengine.so");
    write(P(dir3) / "libold.so", "stale");
    write(P(dir3 + L".tmp-1234-0"), "half a libr");
    CHECK(prepare_native_libraries(apk3.wstring(), cache.wstring(), dir) == NativeLibraryCache::kExtracted && dir == dir3);
    CHECK(read(P(dir3) / "libgame.so") == game2 && read(P(dir3) / "libengine.so") == engine && count(P(dir3)) == 2);
    CHECK(!fs::exists(P(dir3 + L".tmp-1234-0")) && read(marker3) == manifest3);
    CHECK(prepare_native_libraries(apk3.wstring(), cache.wstring(), dir) == NativeLibraryCache::kHit);
    // A library of the size it should have, but without .complete (the former
    // check took this for extracted): its content is not trusted.
    fs::remove(marker3);
    write(P(dir3) / "libgame.so", std::string(game2.size(), 'Z'));
    CHECK(prepare_native_libraries(apk3.wstring(), cache.wstring(), dir) == NativeLibraryCache::kExtracted);
    CHECK(read(P(dir3) / "libgame.so") == game2);
    // .complete, but a library is short or gone: extracted again.
    write(P(dir3) / "libgame.so", game2.substr(0, 100));
    CHECK(prepare_native_libraries(apk3.wstring(), cache.wstring(), dir) == NativeLibraryCache::kExtracted);
    CHECK(read(P(dir3) / "libgame.so") == game2);
    fs::remove(P(dir3) / "libengine.so");
    CHECK(prepare_native_libraries(apk3.wstring(), cache.wstring(), dir) == NativeLibraryCache::kExtracted);
    CHECK(read(P(dir3) / "libengine.so") == engine);
    // A .complete that says something else (cut short).
    write(marker3, manifest3.substr(0, manifest3.size() / 2));
    CHECK(prepare_native_libraries(apk3.wstring(), cache.wstring(), dir) == NativeLibraryCache::kExtracted && read(marker3) == manifest3);
    CHECK(prepare_native_libraries(apk3.wstring(), cache.wstring(), dir) == NativeLibraryCache::kHit);

    // A library another instance has mapped cannot be replaced: it is good as
    // it is when it is the library, and a failure when it is not.
    {
        fs::remove(marker3);
        {
            const Locked mapped(P(dir3) / "libgame.so", false);
            CHECK(mapped.ok());
            CHECK(prepare_native_libraries(apk3.wstring(), cache.wstring(), dir) == NativeLibraryCache::kExtracted);
        }
        CHECK(read(P(dir3) / "libgame.so") == game2 && count(cache) == 7);  // lib, 3 folders, 3 .complete
        fs::remove(marker3);
        write(P(dir3) / "libgame.so", std::string(game2.size(), 'Z'));
        {
            const Locked mapped(P(dir3) / "libgame.so", false);
            CHECK(prepare_native_libraries(apk3.wstring(), cache.wstring(), dir) == NativeLibraryCache::kFailed);
        }
        CHECK(!fs::exists(marker3) && count(cache) == 6);  // not complete, and no temporary file left
        CHECK(prepare_native_libraries(apk3.wstring(), cache.wstring(), dir) == NativeLibraryCache::kExtracted);
        CHECK(read(P(dir3) / "libgame.so") == game2);
    }

    // An entry whose data is not what the directory says: nothing is installed.
    {
        const fs::path broken = root / "broken.apk";
        write_apk(broken, {{"lib/arm64-v8a/libgame.so", std::string(300, 'Q')}});
        std::string bytes = read(broken);
        bytes[30 + 24 + 150] = 'R';  // within the entry's data
        write(broken, bytes);
        std::wstring broken_dir;
        CHECK(prepare_native_libraries(broken.wstring(), cache.wstring(), broken_dir) == NativeLibraryCache::kFailed);
        CHECK(!broken_dir.empty() && !fs::exists(P(broken_dir) / "libgame.so") && !fs::exists(P(broken_dir + L".complete")));
    }

    // --- more libraries than threads -------------------------------------------------------
    {
        Entries entries;
        for (int i = 0; i < 25; ++i) {
            const std::string data(static_cast<size_t>(i * 7919 % 40000), static_cast<char>('a' + i));
            entries.push_back({"lib/arm64-v8a/lib" + std::to_string(i) + ".so", data});
        }
        entries.push_back({"lib/arm64-v8a/lib3.so", "a second entry of that name"});
        const fs::path apk = root / "many.apk", many_cache = root / "hle-cache" / "many";
        write_apk(apk, entries);
        std::wstring many_dir;
        std::vector<std::string> many_skipped;
        CHECK(prepare_native_libraries(apk.wstring(), many_cache.wstring(), many_dir, &many_skipped) == NativeLibraryCache::kExtracted);
        CHECK(many_skipped == std::vector<std::string>{"lib/arm64-v8a/lib3.so"});
        CHECK(count(P(many_dir)) == 25 && count(many_cache) == 2);
        for (int i = 0; i < 25; ++i) CHECK(read(P(many_dir) / ("lib" + std::to_string(i) + ".so")) == entries[static_cast<size_t>(i)].second);
        CHECK(prepare_native_libraries(apk.wstring(), many_cache.wstring(), many_dir) == NativeLibraryCache::kHit);

        // One of them cannot be read, by its data or by its local header: the
        // cache does not become complete, and nothing half written stays.
        const std::string good = read(apk);
        for (const bool header : {false, true}) {
            std::string bytes = good;
            const size_t at = good.find("lib/arm64-v8a/lib7.so");  // in its local header
            bytes[header ? at - 30 : at + 21 + 1000] ^= 1;
            write(apk, bytes);
            fs::remove_all(many_cache);
            CHECK(prepare_native_libraries(apk.wstring(), many_cache.wstring(), many_dir) == NativeLibraryCache::kFailed);
            CHECK(count(many_cache) == 1 && !fs::exists(P(many_dir) / "lib7.so"));  // the folder alone
            write(apk, good);
            CHECK(prepare_native_libraries(apk.wstring(), many_cache.wstring(), many_dir) == NativeLibraryCache::kExtracted);
            CHECK(count(P(many_dir)) == 25);
        }
    }

    // --- names that are not files of the folder ----------------------------------------------
    {
        const fs::path apk = root / "names.apk";
        write_apk(apk, {{"lib/arm64-v8a/libgame.so", game1}, {"lib/arm64-v8a/../../../escaped.so", "x"}, {"lib/arm64-v8a/..", "x"},
                        {"lib/arm64-v8a/sub/libnested.so", "x"}, {"lib/arm64-v8a/lib.so:stream", "x"}, {"lib/arm64-v8a/nul.so", "x"},
                        {"lib/arm64-v8a/LIBGAME.so", "other case"}, {"lib/arm64-v8a/..\\escaped.so", "x"}});
        const fs::path names_cache = root / "hle-cache" / "names";
        std::wstring names_dir;
        std::vector<std::string> names_skipped;
        const NativeLibraryCache result = prepare_native_libraries(apk.wstring(), names_cache.wstring(), names_dir, &names_skipped);
        if (result != NativeLibraryCache::kFailed) {  // (the reader may refuse such an archive altogether)
            CHECK(result == NativeLibraryCache::kExtracted && names_skipped.size() == 7);
            CHECK(count(P(names_dir)) == 1 && count(names_cache) == 2);
            // By entry name "LIBGAME.so" comes first: it is the one of the two.
            CHECK(read(fs::directory_iterator(P(names_dir))->path()) == "other case");
            CHECK(prepare_native_libraries(apk.wstring(), names_cache.wstring(), names_dir) == NativeLibraryCache::kHit);
        } else {
            std::puts("(archive with unsafe names refused by the reader)");
        }
        CHECK(!fs::exists(root / "escaped.so") && !fs::exists(root / "hle-cache" / "escaped.so") && !fs::exists(names_cache / "escaped.so"));
    }

    // An APK without arm64 libraries: an empty folder, and a hit afterwards.
    {
        const fs::path apk = root / "java.apk";
        write_apk(apk, {{"classes.dex", "dex"}});
        const fs::path java_cache = root / "hle-cache" / "java";
        std::wstring java_dir;
        CHECK(prepare_native_libraries(apk.wstring(), java_cache.wstring(), java_dir) == NativeLibraryCache::kExtracted);
        CHECK(fs::is_directory(P(java_dir)) && count(P(java_dir)) == 0);
        CHECK(prepare_native_libraries(apk.wstring(), java_cache.wstring(), java_dir) == NativeLibraryCache::kHit);
    }

    std::error_code ec;
    fs::remove_all(root, ec);
    if (failures) return 1;
    std::puts("NATIVE_LIBS_PASS");
    return 0;
}
