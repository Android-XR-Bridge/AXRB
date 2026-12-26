#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace Dynarmic::A64 {
class BlockStore;
struct UserConfig;
}

// Translated code kept on disk between starts of the same app (HLE runtime,
// Dynarmic on x64 Windows). Experimental, and off unless it is asked for
// (--code-cache on). A game translates the same several hundred thousand blocks
// at every start; with the file they are copied instead.
//
// What a thread translates for the first time is handed to a writer thread,
// which checks it and appends it to the app's file. At the next start a reader
// thread goes through the file while the app starts, and a thread that needs a
// block takes it from there: its code is copied and its addresses are filled in
// (UserConfig::block_store of our Dynarmic). A block is taken only if
//   - the file was written by this very build of AXRB, on a processor with the
//     same features, with the same translator options, for the same libraries;
//   - every instruction the translation relied on is in memory now, in a file
//     mapping that is executable and no longer writable;
//   - its part of the file has the checksum it was written with.
// Everything else is translated as before. Libraries are mapped at addresses
// that depend on their path alone (code_store_library_address), because blocks
// contain guest addresses.
//
// The file holds code that runs natively, outside of the guest's translator, so
// the guest must not be able to write it: there is no store when its folder is in
// one that is mounted for the guest.
//
// AXRB_DIRECT_CODE_CACHE (for tests) wins over the setting: 0 is off, 1 is on, and
// check is on with every block taken from the file translated as well and
// compared; the first difference ends the process.

namespace axrb {

// Whether this run is to have a store; `asked`: by its setting. Without one
// nothing below is ever called for, and what is called does nothing.
bool code_store_wanted(bool asked);

// Called before guest threads exist. The file is <directory>/<app>/<version>.axrbcode,
// `version` being the libraries' fingerprint; those of other versions are deleted.
void code_store_start(const std::wstring& directory, const std::string& app, const std::string& version);

// Whether there is a store in this run.
bool code_store_started();

// For the translator of one guest thread; null when there is no store. Sets
// the configuration's block_store too, which must be complete otherwise.
std::unique_ptr<Dynarmic::A64::BlockStore> code_store_attach(Dynarmic::A64::UserConfig& config);

// Where the loader is to map a library, over whatever is there, or 0: anywhere.
uint64_t code_store_library_address(const std::string& path, uint64_t size);
// The library did not stay (its dlopen failed): the place is free for it again.
// The caller keeps other mappings out of it as before. False: it is no such place.
bool code_store_library_gone(uint64_t start);

// Executable mappings changed.
void code_store_code_changed();

// A block was taken from the store, in this time.
void code_store_count_loaded(uint64_t nanoseconds);

// Logs what the store did in this run.
void code_store_report();

// The process ends in order. A run that does not within its first minutes, or
// that crashes later (on_crash in log.h), makes the next one start another file;
// after two in a row the next one goes without.
void code_store_ended();

}  // namespace axrb
