%include "harness.inc"
; Scratch memory for memory operands lives at 0x0500..0x05FF.
; Flags are observed through CHECK_CF (ADC-based) until PUSHF/LAHF exist.
SCRATCH equ 0x0500
; ======== ADD TEST CASE =========
    MOV AX, 0x1234
    ADD AX, 0x1111              ; 05 iw
    CHECK(AX, 0x2345)
    CHECK_CF(0)
    MOV AX, 0x12FF
    ADD AL, 1                   ; 04 ib, byte wraps, AH untouched
    CHECK(AX, 0x1200)
    CHECK_CF(1)
    MOV BX, 0x0010
    ADD BX, -1                  ; 83 /0 ib, sign-extended to 0xFFFF
    CHECK(BX, 0x000F)
    CHECK_CF(1)
    MOV WORD [SCRATCH], 0x1000
    MOV CX, 0x0234
    ADD [SCRATCH], CX           ; 01 /r mem, reg
    MOV AX, [SCRATCH]
    CHECK(AX, 0x1234)
    ADD CX, [SCRATCH]           ; 03 /r reg, mem
    CHECK(CX, 0x1468)
    MOV EAX, 0xFFFFFFFF
    ADD EAX, 1                  ; 66 prefix, dword wraps
    CHECK32(EAX, 0x00000000)
    CHECK_CF(1)
; ======== ADC TEST CASE =========
    MOV AX, 0xFFFF
    ADD AX, 1                   ; CF = 1
    MOV BX, 0x0010
    ADC BX, 0x0020              ; 0x10 + 0x20 + 1
    CHECK(BX, 0x0031)
    CHECK_CF(0)
    ADC BX, 0x0020              ; CF = 0 now, plain add
    CHECK(BX, 0x0051)
    MOV AX, 0xFFFF              ; 32-bit add from 16-bit halves:
    MOV DX, 0x0001              ; 0x0001FFFF + 0x00020001 = 0x00040000
    ADD AX, 0x0001
    ADC DX, 0x0002
    CHECK(AX, 0x0000)
    CHECK(DX, 0x0004)
    MOV CX, 0xFFFF
    ADD CX, 1                   ; CF = 1
    MOV AX, 0xFFFF
    ADC AX, 0                   ; carry-in alone carries out
    CHECK(AX, 0x0000)
    CHECK_CF(1)
; ======== SUB TEST CASE =========
    MOV AX, 0x5000
    SUB AX, 0x1234              ; 2D iw
    CHECK(AX, 0x3DCC)
    CHECK_CF(0)
    MOV AX, 0x1200
    SUB AL, 1                   ; 2C ib, byte borrows, AH untouched
    CHECK(AX, 0x12FF)
    CHECK_CF(1)
    MOV WORD [SCRATCH], 0x1234
    MOV BX, 0x0034
    SUB [SCRATCH], BX           ; 29 /r mem, reg
    MOV AX, [SCRATCH]
    CHECK(AX, 0x1200)
    MOV EAX, 0
    SUB EAX, 1                  ; 66 prefix, dword borrows
    CHECK32(EAX, 0xFFFFFFFF)
    CHECK_CF(1)
; ======== SBB TEST CASE =========
    MOV AX, 0
    SUB AX, 1                   ; CF = 1
    MOV BX, 0x0010
    SBB BX, 5                   ; 0x10 - 5 - 1
    CHECK(BX, 0x000A)
    CHECK_CF(0)
    SBB BX, 5                   ; CF = 0 now, plain subtract
    CHECK(BX, 0x0005)
    MOV AX, 0x0000              ; 32-bit subtract from 16-bit halves:
    MOV DX, 0x0002              ; 0x00020000 - 0x00000001 = 0x0001FFFF
    SUB AX, 1
    SBB DX, 0
    CHECK(AX, 0xFFFF)
    CHECK(DX, 0x0001)
    MOV CX, 0
    SUB CX, 1                   ; CF = 1
    MOV AX, 0xFFFF
    SBB AX, 0xFFFF              ; b + borrow-in overflows: 0xFFFF - 0xFFFF - 1
    CHECK(AX, 0xFFFF)
    CHECK_CF(1)
; ======== CMP TEST CASE =========
    MOV AX, 5
    CMP AX, 9                   ; 5 < 9 borrows
    CHECK(AX, 5)                ; CMP never writes the destination
    CHECK_CF(1)
    CMP AX, 5
    CHECK_CF(0)
    CMP AX, 3
    CHECK_CF(0)
    MOV BYTE [SCRATCH], 0x7F
    CMP BYTE [SCRATCH], 0x80    ; 80 /7 ib, unsigned 0x7F < 0x80
    CHECK_CF(1)
    MOV AL, [SCRATCH]
    MOV AH, 0
    CHECK(AX, 0x007F)
; ======== INC TEST CASE =========
    MOV AX, 0xFFFF
    INC AX                      ; 40 short form, wraps to 0
    CHECK(AX, 0x0000)
    MOV AX, 0x00FF
    INC AL                      ; FE /0, no carry into AH
    CHECK(AX, 0x0000)
    MOV CX, 0xFFFF
    ADD CX, 1                   ; CF = 1
    MOV BX, 0x0010
    INC BX                      ; INC must leave CF alone
    CHECK(BX, 0x0011)
    CHECK_CF(1)
    ADD CX, 0                   ; CF = 0
    INC BX
    CHECK(BX, 0x0012)
    CHECK_CF(0)
    MOV WORD [SCRATCH], 0x12FF
    INC BYTE [SCRATCH]          ; FE /0 mem, neighbour byte untouched
    MOV AX, [SCRATCH]
    CHECK(AX, 0x1200)
; ======== DEC TEST CASE =========
    MOV AX, 0
    DEC AX                      ; 48 short form, wraps to 0xFFFF
    CHECK(AX, 0xFFFF)
    MOV CX, 0
    SUB CX, 1                   ; CF = 1
    MOV BX, 0x0012
    DEC BX                      ; DEC must leave CF alone
    CHECK(BX, 0x0011)
    CHECK_CF(1)
    MOV WORD [SCRATCH], 0x1000
    DEC WORD [SCRATCH]          ; FF /1 mem
    MOV AX, [SCRATCH]
    CHECK(AX, 0x0FFF)
    MOV ECX, 0
    DEC ECX                     ; 66 49
    CHECK32(ECX, 0xFFFFFFFF)
; ======== NEG TEST CASE =========
    MOV AX, 5
    NEG AX                      ; F7 /3
    CHECK(AX, 0xFFFB)
    CHECK_CF(1)                 ; CF = 1 for any non-zero operand
    MOV AX, 0
    NEG AX
    CHECK(AX, 0x0000)
    CHECK_CF(0)                 ; CF = 0 only for zero
    MOV AX, 0x8000
    NEG AX                      ; most negative value negates to itself
    CHECK(AX, 0x8000)
    CHECK_CF(1)
    MOV AX, 0x1201
    NEG AL                      ; F6 /3, AH untouched
    CHECK(AX, 0x12FF)
    MOV WORD [SCRATCH], 1
    NEG WORD [SCRATCH]
    MOV AX, [SCRATCH]
    CHECK(AX, 0xFFFF)
; ======== MUL TEST CASE =========
    MOV AX, 0x0010
    MOV BL, 0x20
    MUL BL                      ; F6 /4, AX = AL * BL
    CHECK(AX, 0x0200)
    CHECK_CF(1)                 ; AH != 0
    MOV AX, 0x0002
    MOV BL, 0x03
    MUL BL
    CHECK(AX, 0x0006)
    CHECK_CF(0)                 ; AH == 0
    MOV AX, 0x1234
    MOV BX, 0x0100
    MOV DX, 0xFFFF
    MUL BX                      ; F7 /4, DX:AX = AX * BX
    CHECK(AX, 0x3400)
    CHECK(DX, 0x0012)
    CHECK_CF(1)
    MOV WORD [SCRATCH], 3
    MOV AX, 0x8000
    MUL WORD [SCRATCH]          ; 0x8000 * 3 = 0x18000
    CHECK(AX, 0x8000)
    CHECK(DX, 0x0001)
    MOV EAX, 0x00010000
    MOV EBX, 0x00010000
    MUL EBX                     ; 2^16 * 2^16 = 2^32
    CHECK32(EAX, 0x00000000)
    CHECK32(EDX, 0x00000001)
; ======== IMUL TEST CASE ========
    MOV AX, 0x00FE              ; AL = -2
    MOV BL, 3
    IMUL BL                     ; F6 /5, AX = -6
    CHECK(AX, 0xFFFA)
    CHECK_CF(0)                 ; -6 fits in a byte
    MOV AX, 0x0040              ; AL = 64
    MOV BL, 4
    IMUL BL                     ; 256 does not fit in a byte
    CHECK(AX, 0x0100)
    CHECK_CF(1)
    MOV AX, 0xFFFE              ; AX = -2
    MOV BX, 3
    IMUL BX                     ; F7 /5, DX:AX = -6
    CHECK(AX, 0xFFFA)
    CHECK(DX, 0xFFFF)
    CHECK_CF(0)
    MOV CX, 7
    MOV DX, -3
    IMUL CX, DX                 ; 0F AF, two-operand form
    CHECK(CX, 0xFFEB)           ; -21
    MOV WORD [SCRATCH], 0x0100
    MOV CX, 2
    IMUL CX, [SCRATCH]          ; 0F AF with memory source
    CHECK(CX, 0x0200)
    MOV BX, 10
    IMUL AX, BX, -5             ; 6B, three-operand imm8
    CHECK(AX, 0xFFCE)           ; -50
    CHECK(BX, 10)               ; source is not written
    MOV BX, 300
    IMUL AX, BX, 300            ; 69, three-operand imm16: 90000 = 0x15F90
    CHECK(AX, 0x5F90)           ; truncated to 16 bits
    CHECK_CF(1)
    MOV EAX, -2
    MOV EBX, 3
    IMUL EBX                    ; 66 F7 /5, EDX:EAX = -6
    CHECK32(EAX, 0xFFFFFFFA)
    CHECK32(EDX, 0xFFFFFFFF)
; ======== DIV TEST CASE =========
    MOV AX, 100
    MOV BL, 7
    DIV BL                      ; F6 /6, AL = 14, AH = 2
    CHECK(AX, 0x020E)
    MOV DX, 0x0001
    MOV AX, 0x0000
    MOV BX, 0x0100
    DIV BX                      ; F7 /6, 0x10000 / 0x100
    CHECK(AX, 0x0100)
    CHECK(DX, 0x0000)
    MOV DX, 0
    MOV AX, 1000
    MOV CX, 33
    DIV CX                      ; 1000 = 30*33 + 10
    CHECK(AX, 30)
    CHECK(DX, 10)
    MOV BYTE [SCRATCH], 10
    MOV AX, 255
    DIV BYTE [SCRATCH]          ; 255 = 25*10 + 5
    CHECK(AX, 0x0519)
    MOV EDX, 1
    MOV EAX, 0
    MOV ECX, 0x00010000
    DIV ECX                     ; 66 F7 /6, 2^32 / 2^16
    CHECK32(EAX, 0x00010000)
    CHECK32(EDX, 0x00000000)
; ======== IDIV TEST CASE ========
    MOV AX, -100
    MOV BL, 7
    IDIV BL                     ; F6 /7, -100 = -14*7 + -2
    CHECK(AX, 0xFEF2)           ; AH = -2, AL = -14
    MOV AX, 100
    MOV BL, -7
    IDIV BL                     ; 100 = -14*-7 + 2, remainder takes dividend sign
    CHECK(AX, 0x02F2)
    MOV AX, -128
    MOV BL, 1
    IDIV BL                     ; quotient exactly at the byte minimum
    CHECK(AX, 0x0080)
    MOV AX, -100
    CWD
    MOV BX, 7
    IDIV BX                     ; F7 /7
    CHECK(AX, 0xFFF2)
    CHECK(DX, 0xFFFE)
    MOV EAX, -100
    CDQ
    MOV ECX, 7
    IDIV ECX                    ; 66 F7 /7
    CHECK32(EAX, 0xFFFFFFF2)
    CHECK32(EDX, 0xFFFFFFFE)
    TEST_END
