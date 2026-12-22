// Force-included in Dynarmic's sources: its x64 backend is only ever built with
// MSVC, whose headers include these on their own.
#pragma once
#if __has_include(<dynarmic/ir/basic_block.h>) && __has_include(<mcl/container/intrusive_list.hpp>) && __has_include(<boost/variant.hpp>)
#include <dynarmic/ir/basic_block.h>
#include <dynarmic/ir/acc_type.h>
#endif
