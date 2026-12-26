#pragma once
#include "jit_recycle.h"
#include "kernel.h"
#include "../digitalis/digitalis.h"
#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/interface/A64/config.h>

namespace axrb {
// Common execution interface; Android services and host bridges do not depend
// on the selected instruction translator.
class CpuEngine {
public:
    CpuEngine(const Dynarmic::A64::UserConfig& config, GuestThread& thread);
    ~CpuEngine();
    Dynarmic::HaltReason Run();
    void HaltExecution(Dynarmic::HaltReason reason);
    void InvalidateCacheRange(uint64_t address, size_t length);
    // Translation ahead of execution, on another thread (see jit_warm.h).
    using PrecompileResult = Dynarmic::A64::Jit::PrecompileResult;
    PrecompileResult Precompile(uint64_t pc, uint32_t fpcr, size_t min_free) {
        if (dynarmic_) return dynarmic_->Precompile(pc, fpcr, min_free);
        switch (digitalis::precompile(digitalis_, pc)) {  // keyed by pc alone
            case digitalis::Ahead::Compiled: return PrecompileResult::Compiled;
            case digitalis::Ahead::Present: return PrecompileResult::Present;
            default: return PrecompileResult::Full;
        }
    }
    // Whether another thread can go on with the code it holds, and that thread's start (jit_recycle.h).
    bool Recyclable() const { return dynarmic_ && !dynarmic_->IsExecuting(); }
    void Recycle() { recycle_jit(*dynarmic_); }
    size_t CodeCacheUsed() const { return dynarmic_ ? dynarmic_->CodeCacheUsed() : digitalis::code_bytes(digitalis_); }
    // Dynarmic: the block containing host code (profilers; the thread is stopped).
    bool HostCodeBlock(const void* code, uint64_t& guest_pc, uint64_t& start, uint32_t& bytes) const {
        const void* begin = nullptr;
        size_t size = 0;
        if (!dynarmic_ || !dynarmic_->HostCodeBlock(code, guest_pc, begin, size)) return false;
        start = reinterpret_cast<uint64_t>(begin);
        bytes = static_cast<uint32_t>(size);
        return true;
    }
    uint64_t GuestPCForHostCode(const void* code) const;
    uint64_t GuestPCForHostCodeResumed(const void* code, bool* optimized, uint64_t* start = nullptr, uint32_t* bytes = nullptr) const;
    uint64_t GetRegister(size_t i) const { return dynarmic_ ? dynarmic_->GetRegister(i) : registers_.x[i]; }
    void SetRegister(size_t i, uint64_t v) { if (dynarmic_) dynarmic_->SetRegister(i, v); else registers_.x[i] = v; }
    // The registers themselves, at addresses that never change: X0 to X30, SP,
    // and V0 to V31 as pairs of halves. For host functions (HostCall).
    uint64_t* register_file() { return dynarmic_ ? dynarmic_->RegisterFile() : registers_.x; }
    uint64_t* stack_pointer() { return dynarmic_ ? dynarmic_->RegisterFile() + 31 : &registers_.sp; }
    uint64_t* vector_file() { return dynarmic_ ? dynarmic_->VectorFile() : &registers_.v[0][0]; }
    std::array<uint64_t, 31> GetRegisters() const;
    void SetRegisters(const std::array<uint64_t, 31>& values);
    Vec128 GetVector(size_t i) const;
    void SetVector(size_t i, Vec128 value);
    std::array<Vec128, 32> GetVectors() const;
    void SetVectors(const std::array<Vec128, 32>& values);
#define AXRB_CPU_FIELD(Name, Field, Type) \
    Type Get##Name() const { return dynarmic_ ? dynarmic_->Get##Name() : registers_.Field; } \
    void Set##Name(Type value) { if (dynarmic_) dynarmic_->Set##Name(value); else registers_.Field = value; }
    AXRB_CPU_FIELD(PC, pc, uint64_t)
    AXRB_CPU_FIELD(SP, sp, uint64_t)
    AXRB_CPU_FIELD(Pstate, pstate, uint32_t)
    AXRB_CPU_FIELD(Fpcr, fpcr, uint32_t)
    AXRB_CPU_FIELD(Fpsr, fpsr, uint32_t)
#undef AXRB_CPU_FIELD
private:
    GuestThread& thread_;
    Dynarmic::A64::UserCallbacks* callbacks_;
    std::unique_ptr<Dynarmic::A64::Jit> dynarmic_;
    digitalis::Engine* digitalis_{};
    digitalis::Registers registers_{};
    std::atomic<uint32_t> halt_{};
};
}
