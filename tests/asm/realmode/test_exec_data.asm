%include "harness.inc"
; Scratch memory for memory operands lives at 0x0500..0x05FF
; (below RESULTS at 0x0600, above the 0x0400 exception stubs).
SCRATCH equ 0x0500
; ======== MOV TEST CASE =========
    MOV AX, 0x1234              ; B8 iw
    CHECK(AX, 0x1234)
    MOV BL, 0x56                ; B3 ib (low byte)
    MOV BH, 0x78                ; B7 ib (high byte)
    CHECK(BX, 0x7856)
    MOV CX, AX                  ; 89 /r reg, reg
    CHECK(CX, 0x1234)
    MOV WORD [SCRATCH], 0xCAFE  ; C7 /0 mem, imm
    MOV DX, [SCRATCH]           ; 8B /r reg, mem
    CHECK(DX, 0xCAFE)
    MOV SI, SCRATCH
    MOV [SI+2], BX              ; 89 /r mem, reg with disp8
    MOV DI, [SI+2]
    CHECK(DI, 0x7856)
    MOV BYTE [SCRATCH+4], 0x9A  ; C6 /0 byte mem, imm
    MOV AX, 0x1111
    MOV AH, [SCRATCH+4]         ; 8A /r byte into high half
    CHECK(AX, 0x9A11)
; ======== MOV MOFFS TEST CASE ===
    MOV AX, [SCRATCH]           ; A1 moffs16
    CHECK(AX, 0xCAFE)
    MOV AX, 0x4321
    MOV [SCRATCH+6], AX         ; A3 moffs16
    MOV BX, [SCRATCH+6]
    CHECK(BX, 0x4321)
    MOV AX, 0x0000
    MOV AL, [SCRATCH+4]         ; A0 moffs8
    CHECK(AX, 0x009A)
; ======== PUSH TEST CASE ========
    MOV AX, 0xBEEF
    PUSH AX
    MOV AH, 0x12
    MOV BP, sp
    MOV BX, [BP]
    CHECK(BX, 0xBEEF)
    CHECK(AX, 0x12EF)
; ======== POP TEST CASE =========
    pop cx
    CHECK(CX, 0xBEEF)
    CHECK(SP, 0x7C00)           ; balanced push/pop restores SP
; ======== PUSH IMM TEST CASE ====
    PUSH WORD 0x1234            ; 68 iw
    PUSH BYTE -2                ; 6A ib, sign-extended to 0xFFFE
    CHECK(SP, 0x7BFC)
    POP AX
    CHECK(AX, 0xFFFE)
    POP AX
    CHECK(AX, 0x1234)
; ======== PUSH/POP MEM TEST =====
    MOV WORD [SCRATCH], 0x5A5A
    PUSH WORD [SCRATCH]         ; FF /6
    POP WORD [SCRATCH+2]        ; 8F /0
    MOV AX, [SCRATCH+2]
    CHECK(AX, 0x5A5A)
    CHECK(SP, 0x7C00)
; ======== PUSH SREG TEST CASE ===
    MOV AX, 0xFFFF
    PUSH DS                     ; 1E, DS = 0 in the fixture
    POP AX
    CHECK(AX, 0x0000)
    PUSH CS                     ; 0E, CS = 0 in the fixture
    POP AX
    CHECK(AX, 0x0000)
; ======== XCHG TEST CASE ========
    MOV AX, 0x1111
    MOV BX, 0x2222
    XCHG AX, BX                 ; 93 short form
    CHECK(AX, 0x2222)
    CHECK(BX, 0x1111)
    MOV CX, 0xAABB
    XCHG CL, CH                 ; 86 /r byte form
    CHECK(CX, 0xBBAA)
    MOV WORD [SCRATCH], 0x3333
    MOV DX, 0x4444
    XCHG [SCRATCH], DX          ; 87 /r mem, reg
    CHECK(DX, 0x3333)
    MOV AX, [SCRATCH]
    CHECK(AX, 0x4444)
; ======== PUSHA TEST CASE =======
    MOV AX, 1
    MOV CX, 2
    MOV DX, 3
    MOV BX, 4
    MOV BP, 5
    MOV SI, 6
    MOV DI, 7
    PUSHA                       ; pushes AX CX DX BX SP(original) BP SI DI
    CHECK(SP, 0x7BF0)           ; 8 words below 0x7C00
    MOV BP, SP
    MOV AX, [BP+14]             ; AX is pushed first, so it is highest
    CHECK(AX, 1)
    MOV AX, [BP+6]              ; saved SP is the value before PUSHA
    CHECK(AX, 0x7C00)
    MOV AX, [BP+0]              ; DI is pushed last
    CHECK(AX, 7)
; ======== POPA TEST CASE ========
    MOV AX, 0xFFFF
    MOV CX, 0xFFFF
    MOV DX, 0xFFFF
    MOV BX, 0xFFFF
    MOV BP, 0xFFFF
    MOV SI, 0xFFFF
    MOV DI, 0xFFFF
    POPA
    CHECK(AX, 1)
    CHECK(CX, 2)
    CHECK(DX, 3)
    CHECK(BX, 4)
    CHECK(BP, 5)
    CHECK(SI, 6)
    CHECK(DI, 7)
    CHECK(SP, 0x7C00)           ; saved SP slot is skipped, not loaded
; ======== MOVSX TEST CASE =======
    MOV BL, 0x80
    MOVSX AX, BL                ; 0F BE, negative byte
    CHECK(AX, 0xFF80)
    MOV BL, 0x7F
    MOVSX AX, BL                ; positive byte
    CHECK(AX, 0x007F)
    MOV BYTE [SCRATCH], 0xF0
    MOVSX CX, BYTE [SCRATCH]    ; 0F BE from memory
    CHECK(CX, 0xFFF0)
    MOV BX, 0x8001
    MOVSX EAX, BX               ; 66 0F BF, word to dword
    CHECK32(EAX, 0xFFFF8001)
; ======== MOVZX TEST CASE =======
    MOV CX, 0xFFFF
    MOV BL, 0x80
    MOVZX CX, BL                ; 0F B6, upper byte must be cleared
    CHECK(CX, 0x0080)
    MOV BYTE [SCRATCH], 0xF0
    MOVZX DX, BYTE [SCRATCH]    ; 0F B6 from memory
    CHECK(DX, 0x00F0)
    MOV EDX, 0xFFFFFFFF
    MOV BX, 0x8001
    MOVZX EDX, BX               ; 66 0F B7, word to dword
    CHECK32(EDX, 0x00008001)
; ======== CBW/CWDE TEST CASE ====
    MOV AX, 0x1280
    CBW                         ; AL = 0x80 is negative
    CHECK(AX, 0xFF80)
    MOV AX, 0x127F
    CBW                         ; AL = 0x7F is positive
    CHECK(AX, 0x007F)
    MOV EAX, 0x12348000
    CWDE                        ; 66 98, AX = 0x8000 is negative
    CHECK32(EAX, 0xFFFF8000)
    MOV EAX, 0x12347FFF
    CWDE
    CHECK32(EAX, 0x00007FFF)
; ======== CWD/CDQ TEST CASE =====
    MOV AX, 0x8000
    MOV DX, 0x1234
    CWD                         ; negative AX fills DX with ones
    CHECK(DX, 0xFFFF)
    CHECK(AX, 0x8000)           ; AX is untouched
    MOV AX, 0x7FFF
    MOV DX, 0x1234
    CWD                         ; positive AX clears DX
    CHECK(DX, 0x0000)
    MOV EAX, 0x80000000
    MOV EDX, 0
    CDQ                         ; 66 99
    CHECK32(EDX, 0xFFFFFFFF)
    MOV EAX, 0x7FFFFFFF
    MOV EDX, 0xFFFFFFFF
    CDQ
    CHECK32(EDX, 0x00000000)
; ======== LEA TEST CASE =========
    MOV BX, 0x0100
    MOV SI, 0x0020
    LEA AX, [BX+SI+5]           ; base + index + disp8
    CHECK(AX, 0x0125)
    LEA CX, [BX-1]              ; negative disp8
    CHECK(CX, 0x00FF)
    LEA DX, [BX+0xFFF0]         ; 16-bit address wraps: 0x100 + 0xFFF0 = 0x00F0
    CHECK(DX, 0x00F0)
    LEA DI, [SCRATCH]           ; direct address, no memory access
    CHECK(DI, SCRATCH)
; ======== XLAT TEST CASE ========
    MOV BYTE [SCRATCH+0x25], 0x42
    MOV BX, SCRATCH+0x20
    MOV AX, 0x1105
    XLATB                       ; AL = [DS:BX + AL]
    CHECK(AX, 0x1142)           ; AH is untouched
    MOV BYTE [SCRATCH+0x20], 0x99
    MOV AL, 0
    XLATB                       ; index 0 reads the table base
    CHECK(AX, 0x1199)
    TEST_END
