%include "harness.inc"
; Scratch memory for memory operands lives at 0x0500..0x05FF.
; AND/OR/XOR/TEST always clear CF; CHECK_CF reads it via ADC.
; Each "CF = 1" setup below forces CF on first so the clear is visible.
SCRATCH equ 0x0500
; ======== AND TEST CASE =========
    MOV AX, 0xF0F0
    AND AX, 0x0FF0              ; 25 iw
    CHECK(AX, 0x00F0)
    MOV AX, 0x12FF
    AND AL, 0x0F                ; 24 ib, AH untouched
    CHECK(AX, 0x120F)
    MOV DX, 0x1234
    AND DX, -16                 ; 83 /4 ib, sign-extended to 0xFFF0
    CHECK(DX, 0x1230)
    MOV WORD [SCRATCH], 0xFF00
    MOV BX, 0x0FF0
    AND [SCRATCH], BX           ; 21 /r mem, reg
    MOV AX, [SCRATCH]
    CHECK(AX, 0x0F00)
    MOV EAX, 0x12345678
    AND EAX, 0xFFFF0000         ; 66 25 id
    CHECK32(EAX, 0x12340000)
    MOV CX, 0xFFFF
    ADD CX, 1                   ; CF = 1
    MOV AX, 0xFFFF
    AND AX, 0xFFFF
    CHECK(AX, 0xFFFF)
    CHECK_CF(0)
; ======== OR TEST CASE ==========
    MOV AX, 0x0F00
    OR AX, 0x00F0               ; 0D iw
    CHECK(AX, 0x0FF0)
    OR AL, 0x01                 ; 0C ib
    CHECK(AX, 0x0FF1)
    MOV WORD [SCRATCH], 0x1000
    MOV CX, 0x0234
    OR [SCRATCH], CX            ; 09 /r mem, reg
    MOV AX, [SCRATCH]
    CHECK(AX, 0x1234)
    MOV BX, 0x0001
    OR BX, [SCRATCH]            ; 0B /r reg, mem
    CHECK(BX, 0x1235)
    MOV CX, 0xFFFF
    ADD CX, 1                   ; CF = 1
    OR AX, 0
    CHECK_CF(0)
; ======== XOR TEST CASE =========
    MOV AX, 0x1234
    XOR AX, AX                  ; 31 /r, classic zeroing idiom
    CHECK(AX, 0x0000)
    MOV AX, 0xFF00
    XOR AX, 0xFFFF              ; 35 iw
    CHECK(AX, 0x00FF)
    MOV CX, 0x12F0
    XOR CL, 0xFF                ; 80 /6 ib, CH untouched
    CHECK(CX, 0x120F)
    MOV WORD [SCRATCH], 0xAAAA
    MOV DX, 0xFFFF
    XOR [SCRATCH], DX           ; 31 /r mem, reg
    MOV AX, [SCRATCH]
    CHECK(AX, 0x5555)
    MOV CX, 0xFFFF
    ADD CX, 1                   ; CF = 1
    XOR AX, 0x0F0F
    CHECK(AX, 0x5A5A)
    CHECK_CF(0)
; ======== TEST TEST CASE ========
    MOV AX, 0x1234
    TEST AX, 0xFFFF             ; A9 iw
    CHECK(AX, 0x1234)           ; TEST never writes the destination
    TEST AL, 0x0F               ; A8 ib
    CHECK(AX, 0x1234)
    MOV WORD [SCRATCH], 0x00FF
    MOV BX, 0xFF00
    TEST [SCRATCH], BX          ; 85 /r mem, reg
    MOV AX, [SCRATCH]
    CHECK(AX, 0x00FF)
    CHECK(BX, 0xFF00)
    MOV CX, 0xFFFF
    ADD CX, 1                   ; CF = 1
    TEST AX, AX
    CHECK_CF(0)
; ======== NOT TEST CASE =========
    MOV AX, 0x00FF
    NOT AX                      ; F7 /2
    CHECK(AX, 0xFF00)
    MOV AX, 0x1234
    NOT AL                      ; F6 /2, AH untouched
    CHECK(AX, 0x12CB)
    MOV WORD [SCRATCH], 0x0F0F
    NOT WORD [SCRATCH]          ; F7 /2 mem
    MOV AX, [SCRATCH]
    CHECK(AX, 0xF0F0)
    MOV EAX, 0
    NOT EAX                     ; 66 F7 /2
    CHECK32(EAX, 0xFFFFFFFF)
    MOV CX, 0xFFFF
    ADD CX, 1                   ; CF = 1
    NOT AX                      ; NOT affects no flags, CF must survive
    CHECK_CF(1)
    MOV CX, 0
    ADD CX, 0                   ; CF = 0
    NOT AX
    CHECK_CF(0)
    TEST_END
