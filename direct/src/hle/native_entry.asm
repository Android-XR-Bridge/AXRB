; Entry from HotSpot into a guest JNI native method (Windows x64 ABI).
;
; Each registered native gets a small stub: mov r10, <descriptor>;
; mov r11, axrb_native_entry; jmp r11. Here the four register arguments go
; to their home slots in the caller's shadow space, which makes all integer
; argument slots one contiguous array (slot 4 onwards is already on the
; stack); xmm0-3 are saved separately. axrb_native_dispatch(descriptor,
; slots, xmm) translates the call and returns the result bits, which are
; placed in both rax and xmm0.

EXTERN axrb_native_dispatch:PROC

.code

axrb_native_entry PROC FRAME
    mov [rsp + 8], rcx
    mov [rsp + 16], rdx
    mov [rsp + 24], r8
    mov [rsp + 32], r9
    sub rsp, 72
    .allocstack 72
    .endprolog
    movsd qword ptr [rsp + 32], xmm0
    movsd qword ptr [rsp + 40], xmm1
    movsd qword ptr [rsp + 48], xmm2
    movsd qword ptr [rsp + 56], xmm3
    mov rcx, r10
    lea rdx, [rsp + 80]
    lea r8, [rsp + 32]
    call axrb_native_dispatch
    movq xmm0, rax
    add rsp, 72
    ret
axrb_native_entry ENDP

END
