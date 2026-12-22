// Entry from HotSpot into a guest JNI native method, for macOS and Linux
// (native_entry.asm is Windows'). A registered native's stub (native_stub in
// jni_guest.cpp) comes here with its descriptor in r10 or x17. The argument
// registers go to the stack, where axrb_native_dispatch(descriptor, integers,
// floating point, stack arguments) reads them. It returns the result's bits,
// which are placed in the integer and the floating-point result register.

#ifdef __APPLE__
#define NAME(symbol) _##symbol
#define HIDDEN(symbol) .private_extern _##symbol
#define TYPE(symbol)
#else
#define NAME(symbol) symbol
#define HIDDEN(symbol) .hidden symbol
#define TYPE(symbol) .type symbol, %function
#endif

    .text
    .p2align 4
    .globl NAME(axrb_native_entry)
    HIDDEN(axrb_native_entry)
    TYPE(axrb_native_entry)
NAME(axrb_native_entry):
    .cfi_startproc
#if defined(__aarch64__)
    stp x29, x30, [sp, #-144]!
    .cfi_def_cfa_offset 144
    .cfi_offset w30, -136
    .cfi_offset w29, -144
    mov x29, sp
    .cfi_def_cfa_register w29
    stp x0, x1, [sp, #16]
    stp x2, x3, [sp, #32]
    stp x4, x5, [sp, #48]
    stp x6, x7, [sp, #64]
    stp d0, d1, [sp, #80]
    stp d2, d3, [sp, #96]
    stp d4, d5, [sp, #112]
    stp d6, d7, [sp, #128]
    mov x0, x17
    add x1, sp, #16
    add x2, sp, #80
    add x3, sp, #144
    bl NAME(axrb_native_dispatch)
    fmov d0, x0
    .cfi_def_cfa wsp, 144
    ldp x29, x30, [sp], #144
    .cfi_def_cfa_offset 0
    .cfi_restore w30
    .cfi_restore w29
    ret
#elif defined(__x86_64__)
    pushq %rbp
    .cfi_def_cfa_offset 16
    .cfi_offset %rbp, -16
    movq %rsp, %rbp
    .cfi_def_cfa_register %rbp
    subq $112, %rsp
    movq %rdi, 0(%rsp)
    movq %rsi, 8(%rsp)
    movq %rdx, 16(%rsp)
    movq %rcx, 24(%rsp)
    movq %r8, 32(%rsp)
    movq %r9, 40(%rsp)
    movsd %xmm0, 48(%rsp)
    movsd %xmm1, 56(%rsp)
    movsd %xmm2, 64(%rsp)
    movsd %xmm3, 72(%rsp)
    movsd %xmm4, 80(%rsp)
    movsd %xmm5, 88(%rsp)
    movsd %xmm6, 96(%rsp)
    movsd %xmm7, 104(%rsp)
    movq %r10, %rdi
    movq %rsp, %rsi
    leaq 48(%rsp), %rdx
    leaq 16(%rbp), %rcx
    call NAME(axrb_native_dispatch)
    movq %rax, %xmm0
    leave
    .cfi_def_cfa %rsp, 8
    ret
#else
#error "no JNI entry for this processor"
#endif
    .cfi_endproc

#ifndef __APPLE__
    .section .note.GNU-stack, "", %progbits
#endif
