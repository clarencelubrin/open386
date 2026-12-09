%include "harness.inc"
; PUSH
    mov ax, 0xBEEF
    push ax
    mov ah, 0x12
    mov bp, sp
    mov bx, [bp]
    CHECK(bx, 0xBEEF)
    CHECK(ax, 0x12EF)
; POP
    pop cx
    CHECK(bx, 0xBEEF)
; XCHG
    mov ax, 0x1111
    mov bx, 0x2222
    xchg ax, bx
    CHECK(ax, 0x2222)
    CHECK(bx, 0x1111)

    TEST_END