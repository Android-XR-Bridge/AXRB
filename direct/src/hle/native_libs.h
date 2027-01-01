#pragma once

#include <cstdint>
#include <string>
#include <vector>

// The arm64 libraries of an APK and their extracted copies, which the HLE
// loader maps (Android installs them the same way when extractNativeLibs is
// set). The copies are kept per version of the libraries:
//
//   <cache>\lib-<fingerprint>\<library>   the libraries, complete files only
//   <cache>\lib-<fingerprint>.complete    written last: what the folder holds
//
// <fingerprint> is warm_library_fingerprint (jit_warm.h) of the libraries as
// the APK's directory has them, the same value the translation profile is
// named after. An update of the app therefore never meets the files of another
// version: neither a library that kept its size nor one the update removed.
// A library is written beside the folder and renamed into it, so a run that
// was interrupted leaves no partial library behind; without the .complete file
// everything is extracted again. With it, a start reads no library: only the
// .complete file and the sizes of the files.
//
// Folders of other versions (and the unversioned <cache>\lib of earlier
// builds) are left alone.

namespace axrb::hle {

struct NativeLibrary {
    std::string entry;  // the name in the APK: lib/arm64-v8a/libgame.so
    std::string file;   // the file name in the cache; empty when not extracted
    uint64_t size = 0;
    uint32_t crc32 = 0;
};

struct NativeLibraries {
    uint64_t fingerprint = 0;
    std::vector<NativeLibrary> libraries;  // by entry name
};

// Whether an entry's last component can be a file of the cache folder: plain
// ASCII without anything Windows gives a meaning to (separators, streams,
// wildcards, device names, trailing dots or spaces).
bool safe_library_file_name(const std::string& name);

// The APK's arm64 libraries. False when the APK cannot be read.
bool apk_native_libraries(const std::wstring& apk, NativeLibraries& libraries);

// The folder's name for a fingerprint: lib-0123456789abcdef.
std::wstring native_library_dir_name(uint64_t fingerprint);

enum class NativeLibraryCache {
    kFailed,
    kHit,        // the folder was complete: nothing was extracted
    kExtracted,
};

// Makes `dir` (below `cache`) hold the APK's libraries. `skipped`: entries
// that are not extracted (in a subfolder, an unsafe name, a second entry of
// the same file name).
NativeLibraryCache prepare_native_libraries(const std::wstring& apk, const std::wstring& cache, std::wstring& dir,
                                            std::vector<std::string>* skipped = nullptr);

}  // namespace axrb::hle
