#pragma once
// Code an app generates while it runs.
//
// A JavaScript engine, LuaJIT or Mono keeps its functions in an area that is
// writable or executable, never both: before every new function it makes the
// area writable (mprotect), behind it executable again. Every translation of
// the area was discarded at both changes, in every thread, so one new function
// cost as much as translating all the others the app goes on to call.
//
// For such areas this keeps the instruction words that translations were made
// from. When an area becomes executable again they are compared with the
// memory, and only translations of words that changed are discarded. How the
// memory changed does not matter (stores, read(), host code), nor whether the
// app flushed the instruction cache.
//
// The rule, for every word of an area: a translation in use was made from the
// word kept here, or it is queued to be discarded. Therefore
//  - an area is taken in when it becomes executable, and all translations of it
//    are discarded then: no read before that needs to be known;
//  - reading a word and keeping it are one step under the lock, as are the
//    change of the protection and the comparison: a translator reads the memory
//    before both, and its word is compared, or behind them;
//  - a word read with two values (a translator looks ahead into an area that is
//    being written) leaves translations a comparison cannot find: everything
//    translated from that page is discarded at the next change.
// While an area is not executable, its translations stay. Android does not run
// code there (SIGSEGV), so nothing may use them.
//
// Areas that are writable and executable at once, mappings of files and shared
// memory are not kept here: a change of their protection discards all
// translations, as before.

#include <cstdint>

namespace axrb {

// Whether areas are kept at all; off unless the HLE runtime turns it on
// (configure_hle_cpu), before the first guest thread.
void keep_code_areas(bool keep);
bool code_areas_kept();

// Whether there are any, so that translators have to read with read_area_code.
bool code_areas_in_use();
// Reads an instruction word for a translator, like guest_read.
bool read_area_code(uint64_t address, uint32_t& word);

// mprotect for the guest; discards the translations that this makes invalid.
int64_t mprotect_code(uint64_t address, uint64_t length, uint32_t prot);
// The guest is about to unmap the range or to map something else there.
void forget_code_area(uint64_t address, uint64_t length);

}  // namespace axrb
