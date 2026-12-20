%include "harness.inc"
; Decimal adjust: DAA, DAS (packed BCD) and AAA, AAS, AAM, AAD (unpacked BCD).
; Inputs are valid BCD/ASCII digits, where the 386 rules and later CPUs agree.
; Each adjust reads AF/CF left by the ADD/SUB before it, so those flags
; must come from the (lazy) result of that ADD/SUB.
; CHECK_BRANCH only reads flags; CHECK_CF changes the other flags, so it goes last.
; ======== DAA TEST CASE =========
    MOV AL, 0x15
    ADD AL, 0x27                ; 0x3C: low digit > 9
    DAA
    CHECK(AX, 0x0042)           ; 15 + 27 = 42
    CHECK_BRANCH(JC, 0)
    MOV AL, 0x09
    ADD AL, 0x08                ; 0x11 with AF = 1: low digit looks valid
    DAA
    CHECK(AX, 0x0017)           ; 9 + 8 = 17, only AF says so
    MOV AL, 0x79
    ADD AL, 0x35                ; 0xAE: both digits > 9
    DAA
    CHECK(AX, 0x0014)           ; 79 + 35 = 114
    CHECK_CF(1)
    MOV AL, 0x90
    ADD AL, 0x90                ; 0x20 with CF = 1 from the ADD
    DAA
    CHECK(AX, 0x0080)           ; 90 + 90 = 180
    CHECK_BRANCH(JS, 1)         ; SF from the adjusted AL
    CHECK_CF(1)
    MOV AL, 0x99
    ADD AL, 0x01                ; 0x9A
    DAA
    CHECK(AX, 0x0000)           ; 99 + 1 = 100
    CHECK_BRANCH(JZ, 1)
    CHECK_BRANCH(JP, 1)
    CHECK_CF(1)
    MOV AX, 0x5500
    MOV AL, 0x12
    ADD AL, 0x34                ; 0x46: nothing to adjust
    DAA
    CHECK(AX, 0x5546)           ; AH untouched
    CHECK_BRANCH(JZ, 0)
    CHECK_CF(0)
; ======== DAS TEST CASE =========
    MOV AX, 0
    MOV AL, 0x42
    SUB AL, 0x15                ; 0x2D, AF = 1
    DAS
    CHECK(AX, 0x0027)           ; 42 - 15 = 27
    CHECK_CF(0)
    MOV AL, 0x30
    SUB AL, 0x01                ; 0x2F
    DAS
    CHECK(AX, 0x0029)           ; 30 - 1 = 29
    MOV AL, 0x15
    SUB AL, 0x27                ; 0xEE, CF = 1 (borrow)
    DAS
    CHECK(AX, 0x0088)           ; 15 - 27 = -12 -> 88 with borrow
    CHECK_BRANCH(JS, 1)
    CHECK_CF(1)
    MOV AL, 0x50
    SUB AL, 0x50
    DAS
    CHECK(AX, 0x0000)
    CHECK_BRANCH(JZ, 1)
    CHECK_CF(0)
; ======== AAA TEST CASE =========
    MOV AX, 0x0008
    ADD AL, 0x09                ; 0x11, AF = 1
    AAA
    CHECK(AX, 0x0107)           ; 8 + 9 = 17: carry into AH
    CHECK_CF(1)
    MOV AX, 0x0036              ; '6'
    ADD AL, 0x35                ; + '5' = 0x6B
    AAA
    CHECK(AX, 0x0101)           ; 6 + 5 = 11
    CHECK_CF(1)
    MOV AX, 0x0035              ; '5'
    ADD AL, 0x34                ; + '4' = 0x69
    AAA
    CHECK(AX, 0x0009)           ; no carry: high nibble of AL cleared
    CHECK_CF(0)
; ======== AAS TEST CASE =========
    MOV AX, 0x0103              ; unpacked 13
    SUB AL, 0x05                ; 0xFE, AF = 1
    AAS
    CHECK(AX, 0x0008)           ; 13 - 5 = 8: borrow from AH
    CHECK_CF(1)
    MOV AX, 0x0038              ; '8'
    SUB AL, 0x33                ; - '3' = 0x05
    AAS
    CHECK(AX, 0x0005)
    CHECK_CF(0)
    MOV AX, 0x0035              ; '5'
    SUB AL, 0x37                ; - '7' = 0xFE
    AAS
    CHECK(AX, 0xFF08)           ; 5 - 7 = -2 -> 8 with borrow, AH = 0xFF
    CHECK_CF(1)
; ======== AAM TEST CASE =========
    MOV AX, 0x003F              ; 63
    AAM                         ; D4 0A
    CHECK(AX, 0x0603)
    CHECK_BRANCH(JZ, 0)
    MOV AX, 0xFF14              ; 20, AH is overwritten
    AAM
    CHECK(AX, 0x0200)
    CHECK_BRANCH(JZ, 1)         ; ZF/SF/PF from AL
    CHECK_BRANCH(JP, 1)
    MOV AX, 0x003F
    AAM 16                      ; D4 10: any base
    CHECK(AX, 0x030F)
    MOV AX, 0x0009              ; less than the base
    AAM
    CHECK(AX, 0x0009)
; ======== AAD TEST CASE =========
    MOV AX, 0x0607              ; unpacked 67
    AAD                         ; D5 0A
    CHECK(AX, 0x0043)           ; 67 = 0x43
    CHECK_BRANCH(JS, 0)
    MOV AX, 0x0D00              ; 13 * 10 = 130
    AAD
    CHECK(AX, 0x0082)
    CHECK_BRANCH(JS, 1)
    MOV AX, 0x0304
    AAD 16                      ; D5 10
    CHECK(AX, 0x0034)
    MOV AX, 0x1A05              ; 26 * 10 + 5 = 265: only the low byte is kept
    AAD
    CHECK(AX, 0x0009)
    MOV AX, 0x0000
    AAD
    CHECK_BRANCH(JZ, 1)
    TEST_END
