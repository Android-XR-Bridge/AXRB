// mcl's lift_sequence.hpp (Copyright (c) 2022 merryhime, SPDX-License-Identifier:
// MIT) for Clang 19 and later, which no longer match std::integer_sequence with
// the template template parameter of the original. cmake/unix.cmake puts this
// directory in front of Dynarmic's own.

#pragma once

#include <type_traits>
#include <utility>

#include "mcl/mp/typelist/list.hpp"

namespace mcl::mp {

namespace detail {

template<class VL>
struct lift_sequence_impl;

template<class T, T... values>
struct lift_sequence_impl<std::integer_sequence<T, values...>> {
    using type = list<std::integral_constant<T, values>...>;
};

}  // namespace detail

/// Lifts values in value list VL to create a type list.
template<class VL>
using lift_sequence = typename detail::lift_sequence_impl<VL>::type;

}  // namespace mcl::mp
