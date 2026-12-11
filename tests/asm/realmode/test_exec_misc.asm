%include "harness.inc"
; SETcc, POP Sreg, BOUND, SGDT/SIDT/SMSW, and faults (#DE, #BR, #UD).
; Faults are caught by our own IVT entries: the handler records the vector
; and the pushed IP (a fault pushes the address of the faulting instruction),
; then resumes at [RESUME]. The runner only fails if a fault reaches its own
; HLT stubs, so this lets fault behaviour be checked in asm.
SCRATCH   equ 0x0500
FAULT_VEC equ 0x05F0
FAULT_IP  equ 0x05F2
RESUME    equ 0x05F4
SEG50     equ 0x0050
STK_SEG   equ 0x0700

%macro EXPECT_FAULT 1          ; arm the handler to resume at %1
    MOV BYTE [FAULT_VEC], 0xFF
    MOV WORD [RESUME], %1
%endmacro

    JMP start
de_handler:
    MOV BYTE [FAULT_VEC], 0
    JMP fault_common
br_handler:
    MOV BYTE [FAULT_VEC], 5
    JMP fault_common
ud_handler:
    MOV BYTE [FAULT_VEC], 6
fault_common:
    PUSH BP
    MOV BP, SP
    PUSH AX
    MOV AX, [BP+2]              ; pushed IP
    MOV [FAULT_IP], AX
    MOV AX, [RESUME]
    MOV [BP+2], AX              ; return past the faulting instruction
    POP AX
    POP BP
    IRET
start:
    MOV WORD [0*4], de_handler
    MOV WORD [0*4+2], 0
    MOV WORD [5*4], br_handler
    MOV WORD [5*4+2], 0
    MOV WORD [6*4], ud_handler
    MOV WORD [6*4+2], 0
; ======== SETcc TEST CASE =========
    MOV BX, 0xFFFF
    MOV AX, 1
    CMP AX, 2                   ; 1 - 2: CF SF = 1, ZF OF = 0
    SETB BL                     ; 0F 92: writes only BL
    CHECK(BX, 0xFF01)
    SETAE BL
    CHECK(BX, 0xFF00)
    SETL BL                     ; signed 1 < 2
    CHECK(BX, 0xFF01)
    SETZ BL
    CHECK(BX, 0xFF00)
    SETNZ BL
    CHECK(BX, 0xFF01)
    SETBE BL
    CHECK(BX, 0xFF01)
    SETA BL
    CHECK(BX, 0xFF00)
    SETS BL
    CHECK(BX, 0xFF01)
    SETNS BL
    CHECK(BX, 0xFF00)
    CHECK_BRANCH(JB, 1)         ; SETcc does not change flags
    MOV AX, 0xFFFF
    CMP AX, 1                   ; -1 vs 1: signed less, unsigned above
    SETL BL
    CHECK(BX, 0xFF01)
    SETB BL
    CHECK(BX, 0xFF00)
    SETG BL
    CHECK(BX, 0xFF00)
    SETGE BL
    CHECK(BX, 0xFF00)
    SETLE BL
    CHECK(BX, 0xFF01)
    MOV AL, 0x7F
    ADD AL, 1                   ; OF = 1, PF = 0 (0x80 has one bit set)
    SETO BL
    CHECK(BX, 0xFF01)
    SETNO BL
    CHECK(BX, 0xFF00)
    SETP BL
    CHECK(BX, 0xFF00)
    SETNP BL
    CHECK(BX, 0xFF01)
    MOV AX, 5
    CMP AX, 5
    SETE AH                     ; high-byte register
    CHECK(AX, 0x0105)
    MOV WORD [SCRATCH], 0xFFFF
    SETNE BYTE [SCRATCH]        ; memory form: one byte
    MOV AX, [SCRATCH]
    CHECK(AX, 0xFF00)
; ======== POP Sreg TEST CASE =========
    MOV WORD [SCRATCH+0x10], 0x1234
    PUSH WORD SEG50
    POP ES                      ; 07
    MOV AX, ES
    CHECK(AX, SEG50)
    MOV AX, [ES:0x10]           ; base updated: linear 0x0510
    CHECK(AX, 0x1234)
    CHECK(SP, 0x7C00)
    PUSH WORD SEG50
    POP FS                      ; 0F A1
    MOV AX, [FS:0x10]
    CHECK(AX, 0x1234)
    PUSH WORD SEG50
    POP GS                      ; 0F A9
    MOV AX, [GS:0x10]
    CHECK(AX, 0x1234)
    PUSH WORD SEG50
    POP DS                      ; 1F
    MOV BX, [0x10]
    PUSH WORD 0
    POP DS
    CHECK(BX, 0x1234)
    PUSH DWORD 0xABCD0050
    o32 POP ES                  ; 66 07: pops 4 bytes, keeps the low 16
    MOV AX, ES
    CHECK(AX, SEG50)
    CHECK(SP, 0x7C00)
    PUSH WORD STK_SEG
    POP SS                      ; 17: SS:SP = 0700:7C00 = linear 0xEC00
    PUSH WORD 0xBEEF            ; linear 0xEBFE
    PUSH WORD 0
    POP SS
    CHECK(SP, 0x7BFE)
    MOV AX, [0xEBFE]
    CHECK(AX, 0xBEEF)
    MOV SP, 0x7C00
; ======== BOUND TEST CASE =========
    MOV WORD [SCRATCH], -5      ; lower
    MOV WORD [SCRATCH+2], 10    ; upper
    EXPECT_FAULT 0
    MOV AX, 3
    BOUND AX, [SCRATCH]         ; 62: inside
    MOV AX, -5
    BOUND AX, [SCRATCH]         ; lower bound is inclusive
    MOV AX, 10
    BOUND AX, [SCRATCH]         ; upper bound is inclusive
    MOV AX, -2
    BOUND AX, [SCRATCH]         ; signed compare: 0xFFFE is -2, not 65534
    MOV AL, [FAULT_VEC]
    MOV AH, 0
    CHECK(AX, 0x00FF)           ; no fault so far
    EXPECT_FAULT br_resume1
    MOV AX, 11
br_insn1:
    BOUND AX, [SCRATCH]
br_resume1:
    MOV AL, [FAULT_VEC]
    MOV AH, 0
    CHECK(AX, 5)                ; #BR
    MOV AX, [FAULT_IP]
    CHECK(AX, br_insn1)         ; a fault points at BOUND itself
    EXPECT_FAULT br_resume2
    MOV AX, -6
br_insn2:
    BOUND AX, [SCRATCH]
br_resume2:
    MOV AX, [FAULT_IP]
    CHECK(AX, br_insn2)
    MOV DWORD [SCRATCH], 0x80000000     ; m32&32: lower = most negative
    MOV DWORD [SCRATCH+4], 0x7FFFFFFF
    EXPECT_FAULT 0
    MOV EAX, 0x80000000
    o32 BOUND EAX, [SCRATCH]    ; 66 62
    MOV EAX, 0x7FFFFFFF
    o32 BOUND EAX, [SCRATCH]
    MOV AL, [FAULT_VEC]
    MOV AH, 0
    CHECK(AX, 0x00FF)
    MOV DWORD [SCRATCH], 0
    MOV DWORD [SCRATCH+4], 99
    EXPECT_FAULT br_resume3
    MOV EAX, 100
br_insn3:
    o32 BOUND EAX, [SCRATCH]
br_resume3:
    MOV AL, [FAULT_VEC]
    MOV AH, 0
    CHECK(AX, 5)
    MOV AX, [FAULT_IP]
    CHECK(AX, br_insn3)
; ======== #DE / #UD TEST CASE =========
    EXPECT_FAULT de_resume
    MOV AX, 0x1234
de_insn:
    db 0xD4, 0x00               ; AAM 0
de_resume:
    CHECK(AX, 0x1234)           ; fault before any write
    MOV AL, [FAULT_VEC]
    MOV AH, 0
    CHECK(AX, 0)
    MOV AX, [FAULT_IP]
    CHECK(AX, de_insn)
    EXPECT_FAULT ud_resume1
    MOV AX, 0x0700
ud_insn1:
    db 0x8E, 0xC8               ; MOV CS, AX
ud_resume1:
    MOV AL, [FAULT_VEC]
    MOV AH, 0
    CHECK(AX, 6)
    MOV AX, CS
    CHECK(AX, 0)                ; CS unchanged
    MOV AX, [FAULT_IP]
    CHECK(AX, ud_insn1)
    EXPECT_FAULT ud_resume2
ud_insn2:
    db 0x0F, 0x20, 0xC8         ; MOV EAX, CR1
ud_resume2:
    MOV AL, [FAULT_VEC]
    MOV AH, 0
    CHECK(AX, 6)
    MOV AX, [FAULT_IP]
    CHECK(AX, ud_insn2)
; ======== SGDT / SIDT / SMSW TEST CASE =========
    SIDT [SCRATCH]              ; 0F 01 /1: the fixture IVT
    MOV AX, [SCRATCH]
    CHECK(AX, 0x03FF)
    MOV EAX, [SCRATCH+2]
    CHECK32(EAX, 0)
    MOV WORD [SCRATCH], 0x1234
    MOV DWORD [SCRATCH+2], 0x12ABCDEF
    o32 LGDT [SCRATCH]
    MOV DWORD [SCRATCH+0x10], 0xFFFFFFFF
    MOV DWORD [SCRATCH+0x14], 0xFFFFFFFF
    o32 SGDT [SCRATCH+0x10]     ; 66 0F 01 /0: full 32-bit base
    MOV AX, [SCRATCH+0x10]
    CHECK(AX, 0x1234)
    MOV EAX, [SCRATCH+0x12]
    CHECK32(EAX, 0x12ABCDEF)
    SGDT [SCRATCH+0x20]         ; 16-bit form: low 24 bits of base are defined
    MOV AX, [SCRATCH+0x22]
    CHECK(AX, 0xCDEF)
    MOV AL, [SCRATCH+0x24]
    MOV AH, 0
    CHECK(AX, 0x00AB)
    MOV AX, 0xFFFF
    SMSW AX                     ; 0F 01 /4
    CHECK(AX, 0)
    MOV EAX, 0x8                ; TS
    MOV CR0, EAX
    SMSW AX
    CHECK(AX, 0x0008)
    MOV WORD [SCRATCH], 0xFFFF
    SMSW [SCRATCH]
    MOV AX, [SCRATCH]
    CHECK(AX, 0x0008)
    MOV EAX, 0
    MOV CR0, EAX
    TEST_END
