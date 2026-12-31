; lzdecoder.asm - ASM version of the stage 1 decompressor.
;
; Must match lzformat.h/lzdecoder.h bit-for-bit: same constants, same update rule.
; A mismatch is silent stream corruption, not a build error!
;
; GOTCHA: x86-64 has no addressing mode combining RIP-relative with an index register, so
; lea rcx, literalProb[rbp*2] assembles without error but MASM silently emits an absolute
; 32-bit address instead of RIP-relative, which segfaults at runtime. Fixed by loading the
; table base into r14 once via a plain lea r14, literalProb, then indexing off that.
;
; Part of fenris, an experimental exe file compressor.
; Copyright (c) 2026 Alex Schumacher
;
; Licensed under the MIT License; see the LICENSE file for details.
; https://opensource.org/licenses/MIT

kProbScale      EQU 4096
kProbOne        EQU 4095
kProbInit       EQU 0700h
kRangeTop       EQU 01000000h
kAdaptShiftFast EQU 2
kAdaptShiftSlow EQU 5
kMinMatch       EQU 2
kWindowSize     EQU 4096
kLitCtxShift    EQU 5
kLitCtxStride   EQU 1024
kProbTableWords EQU 12322

offLiteralProb  EQU 0
offOffsetProb   EQU 8192
offLengthProb   EQU 24576
offPFlagLiteral EQU 24640

.DATA?
ALIGN 8
literalProb     DD 2048 DUP (?)
offsetProb      DD 4096 DUP (?)
lengthProb      DD 16   DUP (?)
pFlagLiteral    DD 1    DUP (?)

LZT SEGMENT ALIGN(1) 'CODE'

PUBLIC lzDecompressAsm

decodeBit PROC
    movzx   edx, word ptr [rcx]
    movzx   r8d, word ptr [rcx+2]
    lea     eax, [rdx + r8]
    shr     eax, 1
    mov     r9d, kProbScale
    sub     r9d, eax
    mov     eax, r11d
    shr     eax, 12
    imul    eax, r9d
    cmp     ebx, eax
    jb      DecodeBit_zero
    sub     ebx, eax
    sub     r11d, eax
    mov     eax, kProbOne
    sub     eax, edx
    shr     eax, kAdaptShiftFast
    add     edx, eax
    mov     eax, kProbOne
    sub     eax, r8d
    shr     eax, kAdaptShiftSlow
    add     r8d, eax
    mov     eax, 1
    jmp     DecodeBit_store
DecodeBit_zero:
    mov     r11d, eax
    mov     eax, edx
    shr     eax, kAdaptShiftFast
    sub     edx, eax
    mov     eax, r8d
    shr     eax, kAdaptShiftSlow
    sub     r8d, eax
    xor     eax, eax
DecodeBit_store:
    mov     word ptr [rcx], dx
    mov     word ptr [rcx+2], r8w
DecodeBit_norm:
    cmp     r11d, kRangeTop
    jae     DecodeBit_done
    shl     ebx, 8
    mov     bl, byte ptr [rsi]
    inc     rsi
    shl     r11d, 8
    jmp     DecodeBit_norm
DecodeBit_done:
    ret
decodeBit ENDP

; extern "C" void lzDecompressAsm(const uint8_t* src, size_t srcSize, uint8_t* dst, size_t dstSize);
; Win64 ABI: rcx=src, rdx=srcSize (unused: RangeDecoder<false> never bounds-checks), r8=dst, r9=dstSize.
lzDecompressAsm PROC
    mov     r10, rcx
    lea     r12, [r8+r9]
    mov     r11, r8
    lea     r14, literalProb
    mov     r15, r14
    mov     rdi, r14
    mov     ecx, kProbTableWords
    mov     ax, kProbInit
    rep     stosw
    mov     rsi, r10
    mov     rdi, r11
    mov     r11d, 0FFFFFFFFh
    mov     ebx, dword ptr [rsi]
    bswap   ebx
    add     rsi, 4
LzDecompressAsm_main:
    cmp     rdi, r12
    jae     LzDecompressAsm_done
    lea     rcx, [r14 + offPFlagLiteral]
    call    decodeBit
    test    eax, eax
    jz      LzDecompressAsm_match
    push    1
    pop     rbp
LzDecompressAsm_litLoop:
    lea     rcx, [r15 + rbp*4]
    call    decodeBit
    lea     ebp, [rax + rbp*2]
    cmp     ebp, 256
    jb      LzDecompressAsm_litLoop
    mov     byte ptr [rdi], bpl
    inc     rdi
    mov     eax, ebp
    jmp     LzDecompressAsm_updCtx
LzDecompressAsm_match:
    push    1
    pop     rbp
LzDecompressAsm_lenLoop:
    lea     rcx, [r14 + offLengthProb + rbp*4]
    call    decodeBit
    lea     ebp, [rax + rbp*2]
    cmp     ebp, 16
    jb      LzDecompressAsm_lenLoop
    and     ebp, 0Fh
    lea     r13d, [rbp + kMinMatch]
    push    1
    pop     rbp
LzDecompressAsm_offLoop:
    lea     rcx, [r14 + offOffsetProb + rbp*4]
    call    decodeBit
    lea     ebp, [rax + rbp*2]
    cmp     ebp, kWindowSize
    jb      LzDecompressAsm_offLoop
    and     ebp, (kWindowSize - 1)
    lea     r8, [rbp + 1]
    neg     r8
    mov     r9d, r13d
LzDecompressAsm_copyLoop:
    mov     al, byte ptr [rdi + r8]
    mov     byte ptr [rdi], al
    inc     rdi
    dec     r9d
    jnz     LzDecompressAsm_copyLoop
LzDecompressAsm_updCtx:
    movzx   eax, al
    and     al, 0E0h
    shl     eax, 5
    lea     r15, [r14 + rax]
    jmp     LzDecompressAsm_main
LzDecompressAsm_done:
    ret
lzDecompressAsm ENDP

LZT ENDS

END