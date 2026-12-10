bits 16
org 0x7C00

RESULTS equ 0x0600
%assign CHECK_N 0

section .text   start=0x7C00
section .hdr    start=0x8800   ; .text gets 0x7C00..0x87FF (3 KiB); must match HDR_ADDR in run_asm.c
section .expect follows=.hdr align=1
section .text

; CHECK reg16, expected
; store a register for the runner to compare
%macro CHECK_AT 3
    mov [RESULTS + CHECK_N*2], %1
  section .expect
    dw %2, %3
  section .text
  %assign CHECK_N CHECK_N+1
%endmacro

%define CHECK(reg, value) CHECK_AT reg, value, __LINE__

%macro TEST_END 0
    hlt
  section .hdr
    dw CHECK_N
  section .text
%endmacro

; CHECK32 reg32, expected
; store a 32-bit register into two result slots (low word, then high word)
%macro CHECK32_AT 3
    mov [RESULTS + CHECK_N*2], %1
  section .expect
    dw (%2) & 0xFFFF, %3
    dw ((%2) >> 16) & 0xFFFF, %3
  section .text
  %assign CHECK_N CHECK_N+2
%endmacro

%define CHECK32(reg, value) CHECK32_AT reg, value, __LINE__

; CHECK_CF expected (0 or 1)
; read CF through ADC, since PUSHF/LAHF are not implemented yet.
; AX = old CF after the ADC; ADD AX, 0xFFFF then carries exactly when
; AX = 1, which puts CF back. AX and CF survive; ZF/SF/PF/OF/AF do not.
%macro CHECK_CF_AT 2
    push ax
    mov ax, 0
    adc ax, 0
    CHECK_AT ax, %1, %2
    add ax, 0xFFFF
    pop ax
%endmacro

%define CHECK_CF(value) CHECK_CF_AT value, __LINE__


; SET_CF / CLR_CF
; force CF through ADD, since STC/CLC are not implemented yet.
; Only flags change: AX is saved and restored.
%macro SET_CF 0
    push ax
    mov ax, 0xFFFF
    add ax, 1
    pop ax
%endmacro

%macro CLR_CF 0
    push ax
    mov ax, 0
    add ax, 0
    pop ax
%endmacro


; CHECK_BRANCH jcc, expected (1 = taken, 0 = not taken)
; run a conditional jump and record whether it was taken. MOV leaves
; flags alone, so the jump sees the flags of the instruction before it.
; Clobbers DX. Pass "JE NEAR" to force the 0F 8x rel16 form.
%macro CHECK_BRANCH_AT 3
    mov dx, 1
    %1 %%taken
    mov dx, 0
%%taken:
    CHECK_AT dx, %2, %3
%endmacro

%define CHECK_BRANCH(jcc, value) CHECK_BRANCH_AT jcc, value, __LINE__
