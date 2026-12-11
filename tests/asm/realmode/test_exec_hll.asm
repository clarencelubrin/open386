%include "harness.inc"
; High-level procedure support: ENTER and LEAVE.
; ENTER imm16, imm8 pushes BP, copies level-1 frame pointers from the old
; frame (read from memory at SS:[BP-2], [BP-4], ...), pushes the new frame
; pointer, sets BP to it, then reserves imm16 bytes.
; The fixture stack starts at SS:SP = 0000:7C00 and SS = DS = 0, so stack
; slots are read back as plain memory.
; ======== ENTER LEVEL 0 TEST CASE =========
    MOV BP, 0x1111
    ENTER 8, 0                  ; C8 0800 00
    CHECK(BP, 0x7BFE)           ; points at the saved BP
    CHECK(SP, 0x7BF6)           ; 8 bytes of locals below it
    MOV AX, [0x7BFE]
    CHECK(AX, 0x1111)
    LEAVE                       ; C9
    CHECK(SP, 0x7C00)
    CHECK(BP, 0x1111)
    MOV BP, 0x2222
    ENTER 0x100, 0              ; imm16 larger than 0xFF
    CHECK(SP, 0x7AFE)
    LEAVE
    CHECK(BP, 0x2222)
    CHECK(SP, 0x7C00)
; ======== ENTER LEVEL 1 TEST CASE =========
    MOV BP, 0x1111
    ENTER 4, 1                  ; level 1: also pushes the new frame pointer
    CHECK(BP, 0x7BFE)
    CHECK(SP, 0x7BF8)           ; 2 pushes + 4 bytes
    MOV AX, [0x7BFC]
    CHECK(AX, 0x7BFE)           ; display entry = this frame
    LEAVE
    CHECK(SP, 0x7C00)
    CHECK(BP, 0x1111)
    MOV BP, 0x1111
    ENTER 4, 33                 ; level is taken mod 32: same as level 1
    CHECK(BP, 0x7BFE)
    CHECK(SP, 0x7BF8)
    LEAVE
; ======== NESTED ENTER TEST CASE =========
    MOV BP, 0x1111
    ENTER 0, 1                  ; outer: [7BFE] = 1111, [7BFC] = 7BFE, BP = 7BFE
    CHECK(SP, 0x7BFC)
    ENTER 2, 2                  ; inner: push BP, copy outer display, push frame
    CHECK(BP, 0x7BFA)
    CHECK(SP, 0x7BF4)
    MOV AX, [0x7BFA]
    CHECK(AX, 0x7BFE)           ; saved outer BP
    MOV AX, [0x7BF8]
    CHECK(AX, 0x7BFE)           ; copied from memory at old BP - 2, not BP - 2 itself
    MOV AX, [0x7BF6]
    CHECK(AX, 0x7BFA)           ; this frame
    LEAVE
    CHECK(BP, 0x7BFE)
    CHECK(SP, 0x7BFC)
    LEAVE
    CHECK(BP, 0x1111)
    CHECK(SP, 0x7C00)
; ======== LEAVE TEST CASE =========
    MOV BP, SP
    PUSH WORD 0x3333
    MOV BP, SP                  ; BP -> saved 0x3333
    SUB SP, 0x40                ; locals
    LEAVE                       ; SP = BP, then POP BP
    CHECK(BP, 0x3333)
    CHECK(SP, 0x7C00)
    MOV EBP, 0x99990000
    PUSH DWORD 0xAABBCCDD
    MOV BP, SP
    SUB SP, 0x10
    db 0x66, 0xC9               ; o32 LEAVE: pops EBP as a dword (NASM drops o32 here)
    CHECK32(EBP, 0xAABBCCDD)
    CHECK(SP, 0x7C00)
    MOV EBP, 0x55550000
    PUSH WORD 0x4444
    MOV BP, SP
    LEAVE                       ; 16-bit pop keeps the upper half of EBP
    CHECK32(EBP, 0x55554444)
    CHECK(SP, 0x7C00)
    TEST_END
