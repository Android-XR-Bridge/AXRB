// setjmp/longjmp for the HLE runtime's libc. They save and restore guest
// registers, so they must be guest code.
//
// jmp_buf (bionic: 32 longs; sigjmp_buf 33):
//   [0] save-mask flag  [8] signal mask  [16..111] x19-x30  [112] sp
//   [120..183] d8-d15

    .text
    .balign 4

    .globl setjmp
    .type setjmp, %function
setjmp:
    mov w1, #1
    b sigsetjmp
    .size setjmp, . - setjmp

    .globl _setjmp
    .type _setjmp, %function
_setjmp:
    mov w1, #0
    b sigsetjmp
    .size _setjmp, . - _setjmp

    .globl sigsetjmp
    .type sigsetjmp, %function
sigsetjmp:
    stp x19, x20, [x0, #16]
    stp x21, x22, [x0, #32]
    stp x23, x24, [x0, #48]
    stp x25, x26, [x0, #64]
    stp x27, x28, [x0, #80]
    stp x29, x30, [x0, #96]
    mov x2, sp
    str x2, [x0, #112]
    stp d8, d9, [x0, #120]
    stp d10, d11, [x0, #136]
    stp d12, d13, [x0, #152]
    stp d14, d15, [x0, #168]
    mov w1, w1
    str x1, [x0]
    cbz w1, 1f
    mov x19, x0
    bl __axrb_sigmask_save          // writes the mask to [x0 + 8]
    mov x0, x19
    ldr x19, [x0, #16]
    ldr x30, [x0, #104]
1:  mov w0, #0
    ret
    .size sigsetjmp, . - sigsetjmp

    .globl siglongjmp
    .type siglongjmp, %function
siglongjmp:
    ldr x2, [x0]
    cbz x2, 1f
    mov x19, x0
    mov w20, w1
    bl __axrb_sigmask_restore       // restores the mask from [x0 + 8]
    mov x0, x19
    mov w1, w20
1:  ldp x19, x20, [x0, #16]
    ldp x21, x22, [x0, #32]
    ldp x23, x24, [x0, #48]
    ldp x25, x26, [x0, #64]
    ldp x27, x28, [x0, #80]
    ldp x29, x30, [x0, #96]
    ldr x2, [x0, #112]
    mov sp, x2
    ldp d8, d9, [x0, #120]
    ldp d10, d11, [x0, #136]
    ldp d12, d13, [x0, #152]
    ldp d14, d15, [x0, #168]
    cmp w1, #0
    csinc w0, w1, wzr, ne
    ret
    .size siglongjmp, . - siglongjmp

    .globl longjmp
    .type longjmp, %function
longjmp:
    b siglongjmp
    .size longjmp, . - longjmp

    .globl _longjmp
    .type _longjmp, %function
_longjmp:
    b siglongjmp
    .size _longjmp, . - _longjmp

    .section .note.GNU-stack, "", %progbits
