%include "harness.inc"
; Shifts and rotates (SHL/SAL, SHR, SAR, ROL, ROR, RCL, RCR, SHLD, SHRD).
; Scratch memory for memory operands lives at 0x0500..0x05FF.
; Only CF is checked (CHECK_CF); OF is defined only for count 1 and
; needs PUSHF/LAHF to observe.
; 386 rules exercised here (i386 manual, instruction set: SAL/SAR/SHL/SHR, RCL/RCR/ROL/ROR, SHLD, SHRD):
;   - the count is masked to 5 bits (0..31) for every operand size
;   - a masked count of 0 changes neither the operand nor the flags
;   - RCL/RCR rotate through CF: 9 bits for a byte, 17 for a word
;   - CF after SHL/SHR/SAR with count >= operand size is undefined, so
;     those cases check the result only
SCRATCH equ 0x0500
; ======== SHL TEST CASE =========
    MOV AX, 0x8001
    SHL AX, 1                   ; D1 /4, MSB goes to CF
    CHECK(AX, 0x0002)
    CHECK_CF(1)
    MOV AX, 0x1234
    SHL AX, 4                   ; C1 /4 ib, CF = bit 12 of the source
    CHECK(AX, 0x2340)
    CHECK_CF(1)
    MOV AX, 0x12C3
    SHL AL, 1                   ; D0 /4, AH untouched
    CHECK(AX, 0x1286)
    CHECK_CF(1)
    MOV BX, 0x00FF
    MOV CL, 8
    SHL BX, CL                  ; D3 /4, CF = bit 8 of the source
    CHECK(BX, 0xFF00)
    CHECK_CF(0)
    MOV AX, 0x4000
    SAL AX, 1                   ; SAL is the same opcode as SHL
    CHECK(AX, 0x8000)
    CHECK_CF(0)
    MOV AX, 0x1235
    MOV CL, 16
    SHL AX, CL                  ; count == size: every bit shifted out
    CHECK(AX, 0x0000)
    MOV AX, 0x12FF
    MOV CL, 10
    SHL AL, CL                  ; byte count 10 is not reduced mod 8
    CHECK(AX, 0x1200)
    MOV AX, 0x0001
    MOV CL, 33
    SHL AX, CL                  ; 33 & 0x1F = 1 (an 8086 would give 0)
    CHECK(AX, 0x0002)
    CHECK_CF(0)
    SET_CF
    MOV AX, 0x1234
    MOV CL, 0
    SHL AX, CL                  ; count 0: no change, CF survives
    CHECK(AX, 0x1234)
    CHECK_CF(1)
    MOV CL, 32
    SHL AX, CL                  ; 32 & 0x1F = 0: same as count 0
    CHECK(AX, 0x1234)
    CHECK_CF(1)
    MOV WORD [SCRATCH], 0x4001
    SHL WORD [SCRATCH], 1       ; D1 /4 mem
    MOV AX, [SCRATCH]
    CHECK(AX, 0x8002)
    CHECK_CF(0)
    MOV EAX, 0x80000001
    SHL EAX, 1                  ; 66 D1 /4
    CHECK32(EAX, 0x00000002)
    CHECK_CF(1)
    MOV EAX, 0x00000001
    SHL EAX, 31                 ; largest legal count
    CHECK32(EAX, 0x80000000)
    CHECK_CF(0)
; ======== SHR TEST CASE =========
    MOV AX, 0x8001
    SHR AX, 1                   ; D1 /5, LSB goes to CF, zero fills
    CHECK(AX, 0x4000)
    CHECK_CF(1)
    MOV AX, 0x1234
    SHR AX, 4                   ; C1 /5 ib, CF = bit 3 of the source
    CHECK(AX, 0x0123)
    CHECK_CF(0)
    MOV AX, 0x1238
    SHR AX, 4                   ; CF = bit 3 (1), not bit 0 (0)
    CHECK(AX, 0x0123)
    CHECK_CF(1)
    MOV AX, 0x1281
    SHR AL, 1                   ; D0 /5, AH untouched
    CHECK(AX, 0x1240)
    CHECK_CF(1)
    MOV AX, 0xFFFF
    MOV CL, 16
    SHR AX, CL                  ; count == size
    CHECK(AX, 0x0000)
    MOV AX, 0x8000
    MOV CL, 0x21
    SHR AX, CL                  ; 0x21 & 0x1F = 1
    CHECK(AX, 0x4000)
    CHECK_CF(0)
    SET_CF
    MOV CL, 0
    SHR AX, CL                  ; count 0: no change, CF survives
    CHECK(AX, 0x4000)
    CHECK_CF(1)
    MOV WORD [SCRATCH], 0x0003
    SHR WORD [SCRATCH], 1       ; D1 /5 mem
    MOV AX, [SCRATCH]
    CHECK(AX, 0x0001)
    CHECK_CF(1)
    MOV EAX, 0x80000000
    SHR EAX, 31                 ; 66 C1 /5 ib
    CHECK32(EAX, 0x00000001)
    CHECK_CF(0)
; ======== SAR TEST CASE =========
    MOV AX, 0x8000
    SAR AX, 1                   ; D1 /7, sign bit is copied in
    CHECK(AX, 0xC000)
    CHECK_CF(0)
    MOV AX, 0x800F
    SAR AX, 4                   ; C1 /7 ib, CF = bit 3 of the source
    CHECK(AX, 0xF800)
    CHECK_CF(1)
    MOV AX, 0x8008
    SAR AX, 4                   ; CF = bit 3 (1), not bit 0 (0)
    CHECK(AX, 0xF800)
    CHECK_CF(1)
    MOV AX, 0x7FF0
    SAR AX, 4                   ; positive value fills with zeros
    CHECK(AX, 0x07FF)
    CHECK_CF(0)
    MOV AX, 0x1280
    SAR AL, 2                   ; C0 /7 ib, byte sign is bit 7, AH untouched
    CHECK(AX, 0x12E0)
    CHECK_CF(0)
    MOV AX, 0x8000
    MOV CL, 20
    SAR AX, CL                  ; count > size: all sign bits
    CHECK(AX, 0xFFFF)
    MOV AX, 0x7FFF
    SAR AX, CL
    CHECK(AX, 0x0000)
    MOV AX, 0x0080
    MOV CL, 9
    SAR AL, CL                  ; byte count 9: all sign bits
    CHECK(AX, 0x00FF)
    MOV WORD [SCRATCH], 0xFFFE
    SAR WORD [SCRATCH], 1       ; -2 >> 1 = -1
    MOV AX, [SCRATCH]
    CHECK(AX, 0xFFFF)
    CHECK_CF(0)
    MOV EAX, 0x80000000
    SAR EAX, 31                 ; 66 C1 /7 ib
    CHECK32(EAX, 0xFFFFFFFF)
    CHECK_CF(0)
; ======== ROL TEST CASE =========
    MOV AX, 0x8001
    ROL AX, 1                   ; D1 /0, MSB wraps to bit 0 and to CF
    CHECK(AX, 0x0003)
    CHECK_CF(1)
    MOV AX, 0x1234
    ROL AX, 4                   ; C1 /0 ib, CF = LSB of the result
    CHECK(AX, 0x2341)
    CHECK_CF(1)
    MOV AX, 0x1281
    ROL AL, 1                   ; D0 /0, AH untouched
    CHECK(AX, 0x1203)
    CHECK_CF(1)
    MOV AX, 0x0081
    MOV CL, 9
    ROL AL, CL                  ; 9 on a byte rotates like 1
    CHECK(AX, 0x0003)
    CHECK_CF(1)
    CLR_CF
    MOV AX, 0x1235
    MOV CL, 16
    ROL AX, CL                  ; full turn: value unchanged, CF = LSB
    CHECK(AX, 0x1235)
    CHECK_CF(1)
    SET_CF
    MOV AX, 0x1234
    MOV CL, 0
    ROL AX, CL                  ; count 0: no change, CF survives
    CHECK(AX, 0x1234)
    CHECK_CF(1)
    MOV WORD [SCRATCH], 0xC000
    ROL WORD [SCRATCH], 2       ; C1 /0 mem
    MOV AX, [SCRATCH]
    CHECK(AX, 0x0003)
    CHECK_CF(1)
    MOV EAX, 0x80000001
    ROL EAX, 4                  ; 66 C1 /0 ib
    CHECK32(EAX, 0x00000018)
    CHECK_CF(0)
; ======== ROR TEST CASE =========
    MOV AX, 0x8001
    ROR AX, 1                   ; D1 /1, LSB wraps to bit 15 and to CF
    CHECK(AX, 0xC000)
    CHECK_CF(1)
    MOV AX, 0x1234
    ROR AX, 4                   ; C1 /1 ib, CF = MSB of the result
    CHECK(AX, 0x4123)
    CHECK_CF(0)
    MOV AX, 0x1281
    ROR AL, 1                   ; D0 /1, AH untouched
    CHECK(AX, 0x12C0)
    CHECK_CF(1)
    MOV AX, 0x0001
    MOV CL, 17
    ROR AX, CL                  ; 17 on a word rotates like 1
    CHECK(AX, 0x8000)
    CHECK_CF(1)
    SET_CF
    MOV AX, 0x007E
    MOV CL, 8
    ROR AL, CL                  ; full turn: value unchanged, CF = MSB = 0
    CHECK(AX, 0x007E)
    CHECK_CF(0)
    MOV WORD [SCRATCH], 0x0003
    ROR WORD [SCRATCH], 2       ; C1 /1 mem
    MOV AX, [SCRATCH]
    CHECK(AX, 0xC000)
    CHECK_CF(1)
    MOV EAX, 0x00000001
    ROR EAX, 1                  ; 66 D1 /1
    CHECK32(EAX, 0x80000000)
    CHECK_CF(1)
; ======== RCL TEST CASE =========
    CLR_CF
    MOV AX, 0x8001
    RCL AX, 1                   ; D1 /2, MSB to CF, old CF (0) to bit 0
    CHECK(AX, 0x0002)
    CHECK_CF(1)
    SET_CF
    MOV AX, 0x0000
    RCL AX, 1                   ; old CF (1) enters bit 0
    CHECK(AX, 0x0001)
    CHECK_CF(0)
    SET_CF
    MOV AX, 0x1234
    RCL AX, 4                   ; C1 /2 ib, CF enters at bit 3
    CHECK(AX, 0x2348)
    CHECK_CF(1)                 ; CF = bit 12 of the source
    CLR_CF
    MOV AX, 0x1280
    RCL AL, 1                   ; D0 /2, AH untouched
    CHECK(AX, 0x1200)
    CHECK_CF(1)
    SET_CF
    MOV AX, 0x1255
    MOV CL, 9
    RCL AL, CL                  ; 9 = full 9-bit turn: no change
    CHECK(AX, 0x1255)
    CHECK_CF(1)
    CLR_CF
    MOV AX, 0xABCD
    MOV CL, 17
    RCL AX, CL                  ; 17 = full 17-bit turn: no change
    CHECK(AX, 0xABCD)
    CHECK_CF(0)
    SET_CF
    MOV EAX, 0x80000000
    RCL EAX, 1                  ; 66 D1 /2
    CHECK32(EAX, 0x00000001)
    CHECK_CF(1)
; ======== RCR TEST CASE =========
    CLR_CF
    MOV AX, 0x8001
    RCR AX, 1                   ; D1 /3, LSB to CF, old CF (0) to bit 15
    CHECK(AX, 0x4000)
    CHECK_CF(1)
    SET_CF
    MOV AX, 0x0000
    RCR AX, 1                   ; old CF (1) enters bit 15
    CHECK(AX, 0x8000)
    CHECK_CF(0)
    SET_CF
    MOV AX, 0x1234
    RCR AX, 4                   ; C1 /3 ib, CF enters at bit 12
    CHECK(AX, 0x9123)
    CHECK_CF(0)                 ; CF = bit 3 of the source
    SET_CF
    MOV AX, 0x1201
    RCR AL, 1                   ; D0 /3, CF enters at bit 7, AH untouched
    CHECK(AX, 0x1280)
    CHECK_CF(1)
    CLR_CF
    MOV AX, 0x12AA
    MOV CL, 9
    RCR AL, CL                  ; full 9-bit turn: no change
    CHECK(AX, 0x12AA)
    CHECK_CF(0)
    CLR_CF
    MOV EAX, 0x00000001
    RCR EAX, 1                  ; 66 D1 /3
    CHECK32(EAX, 0x00000000)
    CHECK_CF(1)
; ======== SHLD TEST CASE ========
    MOV AX, 0x1234
    MOV BX, 0xABCD
    SHLD AX, BX, 4              ; 0F A4 ib, top bits of BX fill from the right
    CHECK(AX, 0x234A)
    CHECK(BX, 0xABCD)           ; source is not written
    CHECK_CF(1)                 ; CF = bit 12 of the destination
    MOV AX, 0x8000
    MOV DX, 0xFFFF
    MOV CL, 1
    SHLD AX, DX, CL             ; 0F A5, count in CL
    CHECK(AX, 0x0001)
    CHECK_CF(1)
    SET_CF
    MOV AX, 0x1234
    MOV CL, 32
    SHLD AX, BX, CL             ; 32 & 0x1F = 0: no change, CF survives
    CHECK(AX, 0x1234)
    CHECK_CF(1)
    MOV WORD [SCRATCH], 0x00FF
    MOV BX, 0xF000
    SHLD [SCRATCH], BX, 4       ; memory destination
    MOV AX, [SCRATCH]
    CHECK(AX, 0x0FFF)
    CHECK_CF(0)
    MOV EAX, 0x12345678
    MOV EBX, 0x9ABCDEF0
    SHLD EAX, EBX, 8            ; 66 0F A4 ib
    CHECK32(EAX, 0x3456789A)
    CHECK_CF(0)
; ======== SHRD TEST CASE ========
    MOV AX, 0x1234
    MOV BX, 0xABCD
    SHRD AX, BX, 4              ; 0F AC ib, low bits of BX fill from the left
    CHECK(AX, 0xD123)
    CHECK(BX, 0xABCD)
    CHECK_CF(0)                 ; CF = bit 3 of the destination
    MOV AX, 0x0001
    MOV DX, 0x0000
    MOV CL, 1
    SHRD AX, DX, CL             ; 0F AD, count in CL
    CHECK(AX, 0x0000)
    CHECK_CF(1)
    MOV WORD [SCRATCH], 0xFF00
    MOV BX, 0x000F
    SHRD [SCRATCH], BX, 4       ; memory destination
    MOV AX, [SCRATCH]
    CHECK(AX, 0xFFF0)
    CHECK_CF(0)
    MOV EAX, 0x12345678
    MOV EBX, 0x9ABCDEF0
    SHRD EAX, EBX, 8            ; 66 0F AC ib
    CHECK32(EAX, 0xF0123456)
    CHECK_CF(0)
    TEST_END
