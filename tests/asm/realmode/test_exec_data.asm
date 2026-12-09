%include "harness.inc"
; PUSH
    MOV AX, 0xBEEF
    PUSH AX
    MOV AH, 0x12
    MOV BP, sp
    MOV BX, [BP]
    CHECK(BX, 0xBEEF)
    CHECK(AX, 0x12EF)
; POP
    pop cx
    CHECK(BX, 0xBEEF)
; XCHG
    MOV AX, 0x1111
    MOV BX, 0x2222
    XCHG AX, BX
    CHECK(AX, 0x2222)
    CHECK(BX, 0x1111)
    TEST_END