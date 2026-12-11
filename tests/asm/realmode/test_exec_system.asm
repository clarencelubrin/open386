%include "harness.inc"
; Real-mode system instructions: IN/OUT, LIDT/LGDT, MOV CRn, LMSW.
; The fixture's FIFO device (asm_fixture.h) is on port 0xE0 (data) and
; 0xE4 (read = bytes queued, write = empty). Unclaimed ports read all ones.
; The fixture CPU is the i386dx model: CR0 = 0 at reset (ET = 0, no 387).
; CR0.PE and CR0.PG stay 0 here: protected mode is M2 work.
SCRATCH equ 0x0500
NEW_IVT equ 0x7000              ; a second IVT, only vector 0x40 is filled in
FIFO    equ 0xE0
COUNT   equ 0xE4
NOPORT  equ 0xF0
    JMP start
int_handler:                    ; reached only through the IVT at NEW_IVT
    INC AX
    IRET
start:
; ======== IN/OUT TEST CASE =========
    MOV AX, 0
    MOV AL, 0x5A
    OUT FIFO, AL                ; E6 ib
    MOV AX, 0
    IN AL, COUNT                ; E4 ib
    CHECK(AX, 0x0001)
    IN AL, FIFO
    CHECK(AX, 0x005A)
    MOV DX, FIFO
    MOV AX, 0x1234
    OUT DX, AX                  ; EF: one word access
    MOV AX, 0
    IN AL, COUNT
    CHECK(AX, 0x0002)
    IN AL, DX                   ; EC: low byte first
    CHECK(AX, 0x0034)
    IN AL, DX
    CHECK(AX, 0x0012)
    MOV EAX, 0x89ABCDEF
    OUT DX, EAX                 ; 66 EF
    MOV EAX, 0
    IN EAX, DX                  ; 66 ED
    CHECK32(EAX, 0x89ABCDEF)
    MOV AX, 0xBEEF
    OUT DX, AX
    MOV EAX, 0x11110000
    IN AX, DX                   ; ED: upper half of EAX kept
    CHECK32(EAX, 0x1111BEEF)
    MOV EAX, 0
    MOV DX, NOPORT
    IN AL, DX                   ; unclaimed: all ones, AH kept
    CHECK32(EAX, 0x000000FF)
    IN AX, NOPORT               ; E5 ib
    CHECK32(EAX, 0x0000FFFF)
    MOV DX, 0x01E0              ; DX is a 16-bit port number
    MOV AL, 0x77
    OUT DX, AL                  ; unclaimed: dropped, FIFO stays empty
    MOV AX, 0
    IN AL, COUNT
    CHECK(AX, 0x0000)
    MOV AL, 0x01
    OUT FIFO, AL
    OUT COUNT, AL               ; write to 0xE4 empties the FIFO
    MOV AX, 0
    IN AL, COUNT
    CHECK(AX, 0x0000)
; ======== LIDT TEST CASE =========
    MOV WORD [NEW_IVT + 0x40*4], int_handler
    MOV WORD [NEW_IVT + 0x40*4 + 2], 0
    MOV WORD [SCRATCH], 0x03FF          ; limit
    MOV DWORD [SCRATCH+2], NEW_IVT      ; base
    LIDT [SCRATCH]              ; 0F 01 /3
    MOV AX, 0
    INT 0x40                    ; the old IVT entry points at a HLT stub
    CHECK(AX, 1)
    CHECK(SP, 0x7C00)
    MOV DWORD [SCRATCH+2], 0xAB000000 | NEW_IVT
    LIDT [SCRATCH]              ; 16-bit form: only 24 bits of base load
    INT 0x40
    CHECK(AX, 2)
    MOV WORD [SCRATCH+6], 0x001F        ; a GDTR image with base 0
    MOV DWORD [SCRATCH+8], 0
    LGDT [SCRATCH+6]            ; 0F 01 /2: must not touch IDTR
    INT 0x40
    CHECK(AX, 3)
    MOV DWORD [SCRATCH+2], 0
    o32 LIDT [SCRATCH]          ; 66 0F 01 /3: back to the IVT at 0
    MOV AX, [3*4]
    MOV BX, [3*4+2]
    MOV WORD [3*4], int_handler
    MOV WORD [3*4+2], 0
    MOV CX, AX
    MOV AX, 0
    INT3                        ; uses the IVT at 0 again
    CHECK(AX, 1)
    MOV [3*4], CX
    MOV [3*4+2], BX
; ======== MOV CRn TEST CASE =========
    MOV EAX, 0xFFFFFFFF
    MOV EAX, CR0                ; 0F 20 /0
    CHECK32(EAX, 0x00000000)
    MOV EAX, 0x7FFFFFFE         ; everything except PE and PG
    MOV CR0, EAX                ; 0F 22 /0
    MOV EBX, CR0
    CHECK32(EBX, 0x0000000E)    ; MP EM TS kept; ET and reserved bits dropped
    MOV EAX, 0
    MOV CR0, EAX
    MOV EBX, CR0
    CHECK32(EBX, 0x00000000)
    MOV EAX, 0x12345678
    MOV CR2, EAX                ; 0F 22 /2
    MOV EBX, 0
    MOV EBX, CR2                ; 0F 20 /2
    CHECK32(EBX, 0x12345678)
    MOV EAX, 0
    MOV CR2, EAX
; ======== LMSW TEST CASE =========
    MOV AX, 0xFFFE              ; all bits except PE
    LMSW AX                     ; 0F 01 /6, register: only bits 0-3 load
    MOV EBX, CR0
    CHECK32(EBX, 0x0000000E)
    MOV WORD [SCRATCH], 0x0002  ; MP only
    LMSW [SCRATCH]              ; memory form
    MOV EBX, CR0
    CHECK32(EBX, 0x00000002)
    MOV AX, 0
    LMSW AX
    MOV EBX, CR0
    CHECK32(EBX, 0x00000000)
    TEST_END
