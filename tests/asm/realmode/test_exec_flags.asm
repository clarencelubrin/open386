%include "harness.inc"
; Flag control: CLC/STC/CMC, CLD/STD, CLI/STI, LAHF/SAHF, PUSHF/POPF and
; PUSHFD/POPFD.
; The fixture starts with EFLAGS = 0x0002 (IF = 0, DF = 0, IOPL = 0).
; PUSHF results are compared exactly, so IF/DF are put in a known state first
; and only ADD/CMP/INC (whose AF is defined) set the status flags.
; CHECK_CF changes every status flag except CF, so it always goes last.
; ======== CLC/STC/CMC TEST CASE =========
    STC
    CHECK_CF(1)
    CLC
    CHECK_CF(0)
    CMC
    CHECK_CF(1)
    CMC
    CHECK_CF(0)
    MOV AX, 0
    ADD AX, 0                   ; ZF = 1, CF = 0, still lazy
    STC                         ; must keep ZF while forcing CF
    CHECK_BRANCH(JZ, 1)
    CHECK_CF(1)
    MOV AX, 1
    SUB AX, 2                   ; CF = 1 (borrow), lazy
    CMC
    CHECK_CF(0)
; ======== PUSHF TEST CASE =========
    CLI
    CLD
    MOV AX, 1
    CMP AX, 2                   ; 0xFFFF: CF SF AF PF = 1, ZF OF = 0
    PUSHF                       ; must materialize the lazy flags first
    MOV CX, SP
    POP BX
    CHECK(BX, 0x0097)
    CHECK(CX, 0x7BFE)
    MOV AL, 0x7F
    ADD AL, 1                   ; 0x80: OF SF AF = 1, PF ZF CF = 0
    PUSHF
    POP BX
    CHECK(BX, 0x0892)
    STD
    STI
    MOV AX, 0
    ADD AX, 0                   ; ZF PF = 1
    PUSHF
    POP BX
    CHECK(BX, 0x0646)           ; DF | IF | ZF | PF | bit 1
    STI                         ; IF already 1: stays 1
    CLD
    PUSHF
    POP BX
    CHECK(BX, 0x0246)
    CLI
    PUSHF
    POP BX
    CHECK(BX, 0x0046)
    MOV AX, 0
    ADD AX, 0
    PUSHFD                      ; 66 9C: 4-byte slot, VM/RF clear
    MOV CX, SP
    POP EAX
    CHECK32(EAX, 0x00000046)
    CHECK(CX, 0x7BFC)
; ======== LAHF TEST CASE =========
    MOV AL, 0x80
    ADD AL, 0x80                ; 0x00: CF ZF PF = 1
    LAHF
    CHECK(AX, 0x4700)           ; AH = ZF|PF|bit1|CF, AL untouched
    MOV AL, 0x0F
    ADD AL, 0x71                ; 0x80: SF AF OF = 1, PF = 0; OF is not in AH
    LAHF
    CHECK(AX, 0x9280)
    STC
    MOV AL, 0xFF
    INC AL                      ; 0x00: ZF AF PF = 1, CF kept from STC
    LAHF
    CHECK(AX, 0x5700)
; ======== SAHF TEST CASE =========
    MOV AX, 0xFFFF
    SAHF                        ; bits 3, 5 and 1 of AH are not flags
    LAHF
    CHECK(AX, 0xD7FF)
    MOV AH, 0xD5                ; SF ZF AF PF CF
    SAHF
    CHECK_BRANCH(JS, 1)
    CHECK_BRANCH(JZ, 1)
    CHECK_BRANCH(JP, 1)
    CHECK_BRANCH(JC, 1)
    MOV AH, 0
    SAHF
    CHECK_BRANCH(JS, 0)
    CHECK_BRANCH(JZ, 0)
    CHECK_BRANCH(JP, 0)
    CHECK_BRANCH(JC, 0)
    MOV AL, 0x7F
    ADD AL, 1                   ; lazy: OF SF = 1
    MOV AH, 0
    SAHF                        ; SF from AH wins over the lazy result
    CHECK_BRANCH(JO, 1)         ; OF is not touched by SAHF
    CHECK_BRANCH(JS, 0)
    MOV AL, 0
    ADD AL, 0                   ; OF = 0
    MOV AH, 0xFF
    SAHF
    CHECK_BRANCH(JO, 0)
    CHECK_BRANCH(JS, 1)
; ======== POPF TEST CASE =========
    PUSH WORD 0x0ED5            ; OF DF IF SF ZF AF PF CF
    POPF
    CHECK_BRANCH(JO, 1)
    CHECK_BRANCH(JS, 1)
    CHECK_BRANCH(JZ, 1)
    CHECK_BRANCH(JP, 1)
    CHECK_BRANCH(JC, 1)
    PUSHF
    POP BX
    CHECK(BX, 0x0ED7)
    PUSH WORD 0x8028            ; only reserved bits 15, 5 and 3
    POPF
    PUSHF
    POP BX
    CHECK(BX, 0x0002)
    PUSH WORD 0x7000            ; NT and IOPL = 3 are writable at CPL 0
    POPF
    PUSHF
    POP BX
    CHECK(BX, 0x7002)
    MOV AX, 1
    CMP AX, 2                   ; lazy flags pending...
    PUSH WORD 0x0002
    POPF                        ; ...must be dropped, not merged
    PUSHF
    POP BX
    CHECK(BX, 0x0002)
    CHECK(SP, 0x7C00)
; ======== POPFD TEST CASE =========
    PUSH DWORD 0x00040ED5       ; AC (bit 18) does not exist on the 386
    POPFD
    MOV CX, SP
    PUSHFD
    POP EAX
    CHECK32(EAX, 0x00000ED7)
    CHECK(CX, 0x7C00)
    PUSH DWORD 0x00000002
    POPFD
    PUSHF
    POP BX
    CHECK(BX, 0x0002)
    TEST_END
