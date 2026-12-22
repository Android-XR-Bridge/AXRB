// The copy routine whose faults faults_posix.cpp contains: it finds the
// program counter between axrb_guarded_begin and _end and goes on at _fault,
// which returns 0. So nothing here may use the stack.
//
//   int axrb_guarded_copy(void* to, const void* from, size_t bytes);
//   int axrb_guarded_strnlen(const char* text, size_t max, size_t* length);

#ifdef __APPLE__
#define NAME(x) _##x
#else
#define NAME(x) x
#endif

#ifdef __APPLE__
    .section __TEXT,__text,regular,pure_instructions
#else
    .text
    .section .note.GNU-stack,"",%progbits
    .text
#endif

    .globl NAME(axrb_guarded_begin)
    .globl NAME(axrb_guarded_end)
    .globl NAME(axrb_guarded_fault)
    .globl NAME(axrb_guarded_copy)
    .globl NAME(axrb_guarded_strnlen)

#if defined(__aarch64__)

    .p2align 4
NAME(axrb_guarded_begin):
NAME(axrb_guarded_copy):
    cmp x2, #16
    b.lo 2f
    cmp x2, #64
    b.lo 1f
0:  // 64 at a time
    ldp q0, q1, [x1]
    ldp q2, q3, [x1, #32]
    stp q0, q1, [x0]
    stp q2, q3, [x0, #32]
    add x1, x1, #64
    add x0, x0, #64
    sub x2, x2, #64
    cmp x2, #64
    b.hs 0b
    cmp x2, #16
    b.lo 2f
1:  // 16 at a time
    ldr q0, [x1], #16
    str q0, [x0], #16
    sub x2, x2, #16
    cmp x2, #16
    b.hs 1b
2:  tbz x2, #3, 3f
    ldr x3, [x1], #8
    str x3, [x0], #8
3:  tbz x2, #2, 4f
    ldr w3, [x1], #4
    str w3, [x0], #4
4:  tbz x2, #1, 5f
    ldrh w3, [x1], #2
    strh w3, [x0], #2
5:  tbz x2, #0, 6f
    ldrb w3, [x1]
    strb w3, [x0]
6:  mov w0, #1
    ret

    .p2align 4
NAME(axrb_guarded_strnlen):
    mov x3, #0
7:  cmp x3, x1
    b.hs 8f
    ldrb w4, [x0, x3]
    cbz w4, 8f
    add x3, x3, #1
    b 7b
8:  str x3, [x2]
    mov w0, #1
    ret
NAME(axrb_guarded_end):

NAME(axrb_guarded_fault):
    mov w0, #0
    ret

#elif defined(__x86_64__)

    .p2align 4
NAME(axrb_guarded_begin):
NAME(axrb_guarded_copy):
    cmpq $16, %rdx
    jb 2f
    cmpq $64, %rdx
    jb 1f
0:  // 64 at a time
    movups (%rsi), %xmm0
    movups 16(%rsi), %xmm1
    movups 32(%rsi), %xmm2
    movups 48(%rsi), %xmm3
    movups %xmm0, (%rdi)
    movups %xmm1, 16(%rdi)
    movups %xmm2, 32(%rdi)
    movups %xmm3, 48(%rdi)
    addq $64, %rsi
    addq $64, %rdi
    subq $64, %rdx
    cmpq $64, %rdx
    jae 0b
    cmpq $16, %rdx
    jb 2f
1:  // 16 at a time
    movups (%rsi), %xmm0
    movups %xmm0, (%rdi)
    addq $16, %rsi
    addq $16, %rdi
    subq $16, %rdx
    cmpq $16, %rdx
    jae 1b
2:  testb $8, %dl
    jz 3f
    movq (%rsi), %rax
    movq %rax, (%rdi)
    addq $8, %rsi
    addq $8, %rdi
3:  testb $4, %dl
    jz 4f
    movl (%rsi), %eax
    movl %eax, (%rdi)
    addq $4, %rsi
    addq $4, %rdi
4:  testb $2, %dl
    jz 5f
    movzwl (%rsi), %eax
    movw %ax, (%rdi)
    addq $2, %rsi
    addq $2, %rdi
5:  testb $1, %dl
    jz 6f
    movzbl (%rsi), %eax
    movb %al, (%rdi)
6:  movl $1, %eax
    ret

    .p2align 4
NAME(axrb_guarded_strnlen):
    xorl %ecx, %ecx
7:  cmpq %rsi, %rcx
    jae 8f
    cmpb $0, (%rdi,%rcx)
    je 8f
    incq %rcx
    jmp 7b
8:  movq %rcx, (%rdx)
    movl $1, %eax
    ret
NAME(axrb_guarded_end):

NAME(axrb_guarded_fault):
    xorl %eax, %eax
    ret

#else
#error "no guarded copy for this processor"
#endif
