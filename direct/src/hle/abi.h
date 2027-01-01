#pragma once
// AAPCS64 argument passing for host functions called from guest code.
//
// A host implementation is an ordinary C++ function; `bind<fn>()` makes the
// HostFunction that reads its parameters from x0-x7, v0-v7 and the stack in
// AAPCS64 order and writes its result to x0 or v0. Pointers cross unchanged
// (guest memory is identity mapped), after their top byte is cleared.
//
// Variadic functions take `VarArgs&` as their last parameter: it continues the
// same register/stack allocation, as AArch64 Linux passes variadic arguments
// like named ones. A `va_list` parameter is the guest's 32-byte AAPCS64 va_list
// structure; `GuestVaList` walks it.

#include "../cpu.h"
#include "../memory.h"

#include <cstdint>
#include <cstring>
#include <tuple>
#include <type_traits>

namespace axrb::hle {

// IEEE binary128, AArch64's long double, as two 64-bit halves.
struct Quad {
    uint64_t lo = 0, hi = 0;
};
double quad_to_double(Quad q);
Quad double_to_quad(double d);

// A source of variadic arguments: the rest of a call's arguments, or a va_list.
class ArgSource {
public:
    virtual ~ArgSource() = default;
    virtual uint64_t next_int() = 0;
    virtual double next_double() = 0;
    virtual Quad next_quad() = 0;
};

// The next arguments of a call in progress.
class Args final : public ArgSource {
public:
    // The stack pointer is fetched on the first stack argument only: nearly
    // every call passes all its arguments in registers, and reading SP from
    // the translator costs more than the rest of such a call's marshalling.
    explicit Args(HostCall& call) : call_(call) {}
    uint64_t next_int() override {
        if (ngrn_ < 8) return call_.x(ngrn_++);
        return stack_word();
    }
    double next_double() override {
        if (nsrn_ < 8) return call_.d(nsrn_++);
        uint64_t bits = stack_word();
        double d;
        std::memcpy(&d, &bits, 8);
        return d;
    }
    float next_float() {
        if (nsrn_ < 8) return call_.s(nsrn_++);
        uint64_t bits = stack_word();
        float f;
        uint32_t low = static_cast<uint32_t>(bits);
        std::memcpy(&f, &low, 4);
        return f;
    }
    Quad next_quad() override {
        if (nsrn_ < 8) {
            Vec128 v = call_.v(nsrn_++);
            return {v[0], v[1]};
        }
        const uint64_t at = (stack_cursor() + 15) & ~15ull;
        Quad q;
        guest_read(at, &q, 16);
        nsaa_ = at + 16;
        return q;
    }
    HostCall& call() { return call_; }
    // Fixes the stack-argument cursor at the call's SP now. A variadic
    // function reads its arguments while it runs, possibly after it changed
    // the thread's registers (a nested guest call); the cursor must be the SP
    // of the call itself.
    void capture_stack() { stack_cursor(); }

private:
    uint64_t stack_cursor() {
        if (!have_nsaa_) {
            nsaa_ = call_.sp();
            have_nsaa_ = true;
        }
        return nsaa_;
    }
    uint64_t stack_word() {
        const uint64_t at = stack_cursor();
        uint64_t value = 0;
        guest_read(at, &value, 8);
        nsaa_ = at + 8;
        return value;
    }
    HostCall& call_;
    int ngrn_ = 0, nsrn_ = 0;
    bool have_nsaa_ = false;
    uint64_t nsaa_ = 0;
};

using VarArgs = Args;

// struct va_list { void* stack; void* gr_top; void* vr_top; int gr_offs; int vr_offs; }
struct GuestVaListData {
    uint64_t stack;
    uint64_t gr_top;
    uint64_t vr_top;
    int32_t gr_offs;
    int32_t vr_offs;
};
static_assert(sizeof(GuestVaListData) == 32);

// Reads arguments from a guest va_list, advancing it as va_arg would (the
// guest may pass the same va_list on after the call, as vfprintf callers do).
class GuestVaList final : public ArgSource {
public:
    explicit GuestVaList(uint64_t address) : list_(reinterpret_cast<GuestVaListData*>(untag(address))) {}
    uint64_t next_int() override {
        if (list_->gr_offs < 0) {
            uint64_t value = *reinterpret_cast<uint64_t*>(list_->gr_top + list_->gr_offs);
            list_->gr_offs += 8;
            return value;
        }
        uint64_t value = *reinterpret_cast<uint64_t*>(list_->stack);
        list_->stack += 8;
        return value;
    }
    double next_double() override {
        if (list_->vr_offs < 0) {
            double value;
            std::memcpy(&value, reinterpret_cast<void*>(list_->vr_top + list_->vr_offs), 8);
            list_->vr_offs += 16;
            return value;
        }
        double value;
        std::memcpy(&value, reinterpret_cast<void*>(list_->stack), 8);
        list_->stack += 8;
        return value;
    }
    Quad next_quad() override {
        Quad q;
        if (list_->vr_offs < 0) {
            std::memcpy(&q, reinterpret_cast<void*>(list_->vr_top + list_->vr_offs), 16);
            list_->vr_offs += 16;
            return q;
        }
        list_->stack = (list_->stack + 15) & ~15ull;
        std::memcpy(&q, reinterpret_cast<void*>(list_->stack), 16);
        list_->stack += 16;
        return q;
    }

private:
    GuestVaListData* list_;
};

// A va_list parameter (the guest passes its address).
struct va_list_arg {
    uint64_t address;
};

// Gives the bound function access to the call (registers, the thread).
struct CallArg {
    HostCall* call;
    HostCall* operator->() const { return call; }
};

namespace detail {

template <class T>
T read_arg(Args& args) {
    if constexpr (std::is_same_v<T, CallArg>) {
        return CallArg{&args.call()};
    } else if constexpr (std::is_same_v<T, va_list_arg>) {
        return va_list_arg{untag(args.next_int())};
    } else if constexpr (std::is_same_v<T, Quad>) {
        return args.next_quad();
    } else if constexpr (std::is_same_v<T, float>) {
        return args.next_float();
    } else if constexpr (std::is_same_v<T, double>) {
        return args.next_double();
    } else if constexpr (std::is_pointer_v<T>) {
        return reinterpret_cast<T>(untag(args.next_int()));
    } else if constexpr (std::is_integral_v<T> || std::is_enum_v<T>) {
        // Narrow arguments arrive in the low bits; the callee extends them.
        return static_cast<T>(args.next_int());
    } else {
        static_assert(sizeof(T) == 0, "unsupported host-call parameter type");
    }
}

template <class R>
void write_result(HostCall& call, R value) {
    if constexpr (std::is_same_v<R, float>) {
        call.ret_float(value);
    } else if constexpr (std::is_same_v<R, double>) {
        call.ret_double(value);
    } else if constexpr (std::is_same_v<R, Quad>) {
        call.set_v(0, {value.lo, value.hi});
    } else if constexpr (std::is_pointer_v<R>) {
        call.ret(reinterpret_cast<uint64_t>(value));
    } else if constexpr (std::is_same_v<R, bool>) {
        call.ret(value ? 1 : 0);
    } else if constexpr (std::is_integral_v<R> || std::is_enum_v<R>) {
        // Sign- or zero-extend to 64 bits, as the guest compiler may rely on
        // the full register only for 64-bit types.
        if constexpr (std::is_signed_v<R>) call.ret(static_cast<uint64_t>(static_cast<int64_t>(value)));
        else call.ret(static_cast<uint64_t>(value));
    } else if constexpr (std::is_trivially_copyable_v<R> && sizeof(R) <= 16) {
        // Small composite results (div_t, lldiv_t) come back in x0/x1.
        uint64_t words[2] = {};
        std::memcpy(words, &value, sizeof(R));
        call.ret(words[0]);
        call.set_x(1, words[1]);
    } else if constexpr (std::is_trivially_copyable_v<R>) {
        // Larger composites go to the memory x8 points at (AAPCS64 indirect result).
        std::memcpy(reinterpret_cast<void*>(untag(call.x(8))), &value, sizeof(R));
    } else {
        static_assert(sizeof(R) == 0, "unsupported host-call result type");
    }
}

template <class F>
struct signature;
template <class R, class... A>
struct signature<R (*)(A...)> {
    using result = R;
    using params = std::tuple<A...>;
};

template <class... A>
struct last_is_varargs : std::false_type {};
template <class A0, class... A>
struct last_is_varargs<A0, A...>
    : std::bool_constant<std::is_same_v<std::tuple_element_t<sizeof...(A), std::tuple<A0, A...>>, VarArgs&>> {};

template <auto F, class R, class Tuple, size_t... I>
void invoke_variadic(HostCall& call, Args& args, std::index_sequence<I...>) {
    // Named parameters first, then the cursor itself for the variadic part.
    std::tuple<std::tuple_element_t<I, Tuple>...> named{read_arg<std::tuple_element_t<I, Tuple>>(args)...};
    args.capture_stack();
    if constexpr (std::is_void_v<R>) F(std::get<I>(named)..., args);
    else write_result(call, F(std::get<I>(named)..., args));
}

template <auto F, class R, class... A>
void invoke(HostCall& call, R (*)(A...)) {
    Args args(call);
    if constexpr (last_is_varargs<A...>::value) {
        invoke_variadic<F, R, std::tuple<A...>>(call, args, std::make_index_sequence<sizeof...(A) - 1>{});
    } else {
        // Braced initialisation evaluates the reads left to right.
        std::tuple<A...> values{read_arg<A>(args)...};
        if constexpr (std::is_void_v<R>) std::apply(F, values);
        else write_result(call, std::apply(F, values));
    }
}

}  // namespace detail

template <auto F>
void bound(HostCall& call) {
    detail::invoke<F>(call, F);
}
// (A plain function pointer: cpu.cpp calls it without going through std::function.)
template <auto F>
HostFunction bind() {
    return HostFunction(&bound<F>);
}

}  // namespace axrb::hle
