%include "harness.inc"
; Segment register loads in real mode: MOV r/m16,Sreg, MOV Sreg,r/m16 and
; LDS/LES/LFS/LGS/LSS.
; A load is only correct if the cached base changes too, so most tests read
; or write memory through the new segment, not just the selector.
; CHECK stores through DS: any test that changes DS sets it back to 0 first.
; Scratch memory lives at 0x0500..0x05FF, which is segment SEG50 offset 0.
SCRATCH equ 0x0500
SEG50   equ 0x0050
SEG51   equ 0x0051
STK_SEG equ 0x0700              ; scratch stack: linear 0x7000..0x7FFF
; ======== MOV r/m16, Sreg TEST CASE =========
    MOV AX, 0xFFFF
    MOV AX, CS                  ; 8C /1
    CHECK(AX, 0)
    MOV AX, SS
    CHECK(AX, 0)
    MOV WORD [SCRATCH], 0xFFFF
    MOV [SCRATCH], DS           ; 8C to memory: one 16-bit store
    MOV AX, [SCRATCH]
    CHECK(AX, 0)
; ======== MOV Sreg, r/m16 TEST CASE =========
    MOV WORD [SCRATCH+0x10], 0x1234
    MOV WORD [SCRATCH+0x12], 0x5678
    MOV AX, SEG50
    MOV ES, AX                  ; 8E /0
    MOV BX, ES
    CHECK(BX, SEG50)
    MOV AX, [ES:0x10]           ; base 0x500: linear 0x510
    CHECK(AX, 0x1234)
    MOV WORD [ES:0x14], 0x9ABC  ; writes go through the new base too
    MOV AX, [SCRATCH+0x14]
    CHECK(AX, 0x9ABC)
    MOV WORD [SCRATCH+0x20], SEG51
    MOV FS, [SCRATCH+0x20]      ; 8E /4 from memory
    MOV BX, FS
    CHECK(BX, SEG51)
    MOV AX, [FS:0x02]           ; base 0x510: linear 0x512
    CHECK(AX, 0x5678)
    MOV AX, SEG50
    MOV GS, AX                  ; 8E /5
    MOV AX, [GS:0x12]
    CHECK(AX, 0x5678)
    MOV AX, SEG50
    MOV DS, AX                  ; 8E /3
    MOV BX, [0x10]              ; default segment is now 0x50
    XOR AX, AX
    MOV DS, AX
    CHECK(BX, 0x1234)
    MOV AX, STK_SEG
    MOV SS, AX                  ; 8E /2
    MOV SP, 0x0100
    PUSH WORD 0xBEEF            ; SS:00FE = linear 0x70FE
    MOV CX, SP
    XOR AX, AX
    MOV SS, AX
    MOV SP, 0x7C00
    CHECK(CX, 0x00FE)
    MOV AX, [0x70FE]
    CHECK(AX, 0xBEEF)
; ======== LES/LDS TEST CASE =========
    MOV WORD [SCRATCH+0x30], 0x1234     ; m16:16 = 0050:1234
    MOV WORD [SCRATCH+0x32], SEG50
    XOR AX, AX
    MOV ES, AX
    LES DI, [SCRATCH+0x30]      ; C4
    CHECK(DI, 0x1234)
    MOV AX, ES
    CHECK(AX, SEG50)
    MOV AX, DS                  ; LES must not touch DS
    CHECK(AX, 0)
    MOV AX, [ES:0x12]
    CHECK(AX, 0x5678)
    MOV SI, 0
    LDS SI, [SCRATCH+0x30]      ; C5
    MOV BX, DS
    MOV CX, [0x10]              ; through the new DS: linear 0x510
    XOR AX, AX
    MOV DS, AX
    CHECK(SI, 0x1234)
    CHECK(BX, SEG50)
    CHECK(CX, 0x1234)
    MOV BX, SCRATCH+0x30
    LES BX, [BX]                ; destination is also the address register
    CHECK(BX, 0x1234)
    MOV AX, ES
    CHECK(AX, SEG50)
    XOR AX, AX
    MOV FS, AX
    LFS DX, [ES:0x30]           ; ES override on the pointer: linear 0x530
    CHECK(DX, 0x1234)
    MOV AX, FS
    CHECK(AX, SEG50)
; ======== LFS/LGS TEST CASE =========
    MOV DWORD [SCRATCH+0x40], 0x89ABCDEF   ; m16:32 = 0051:89ABCDEF
    MOV WORD [SCRATCH+0x44], SEG51
    XOR EAX, EAX
    LFS EAX, [SCRATCH+0x40]     ; 66 0F B4: selector at +4, not +2
    CHECK32(EAX, 0x89ABCDEF)
    MOV AX, FS
    CHECK(AX, SEG51)
    MOV ESI, 0xAAAA0000
    LGS SI, [SCRATCH+0x30]      ; 0F B5, 16-bit: upper half of ESI kept
    CHECK32(ESI, 0xAAAA1234)
    MOV AX, GS
    CHECK(AX, SEG50)
    MOV AX, [GS:0x14]
    CHECK(AX, 0x9ABC)
; ======== LSS TEST CASE =========
    MOV WORD [SCRATCH+0x50], 0x0200     ; STK_SEG:0200
    MOV WORD [SCRATCH+0x52], STK_SEG
    MOV WORD [SCRATCH+0x54], 0x7C00     ; 0000:7C00, the fixture stack
    MOV WORD [SCRATCH+0x56], 0x0000
    LSS SP, [SCRATCH+0x50]      ; 0F B2
    MOV BX, SS
    MOV CX, SP
    PUSH WORD 0xCAFE            ; SS:01FE = linear 0x71FE
    LSS SP, [SCRATCH+0x54]
    CHECK(BX, STK_SEG)
    CHECK(CX, 0x0200)
    MOV AX, [0x71FE]
    CHECK(AX, 0xCAFE)
    MOV AX, SS
    CHECK(AX, 0)
    CHECK(SP, 0x7C00)
    TEST_END
