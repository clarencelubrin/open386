bits 16
org 0x7C00

RESULTS equ 0x0600
%assign CHECK_N 0

section .text   start=0x7C00
section .hdr    start=0x7D00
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