%include "harness.inc"
; String I/O: INS and OUTS with byte/word/dword elements, REP, DF = 1, CX = 0,
; segment overrides, 32-bit addressing and the DX port number.
; The fixture has a FIFO device (asm_fixture.h):
;   port 0xE0  OUTS pushes bytes, INS pops them in the same order
;   port 0xE4  read = bytes queued, write = empty the FIFO
; IN/OUT are not used, so the count is read with INSB into memory.
; Unclaimed ports read all ones.
FIFO    equ 0x00E0
COUNT   equ 0x00E4
NOPORT  equ 0x00F0
SRC     equ 0x0500
DST     equ 0x0540
CNT     equ 0x0580                      ; INSB from COUNT lands here
SEG50   equ 0x0050

; Read the FIFO byte count into AX (clobbers DX, DI)
%macro READ_COUNT 0
    MOV DX, COUNT
    MOV DI, CNT
    INSB
    MOVZX AX, BYTE [CNT]
%endmacro
; Empty the FIFO (clobbers DX, SI)
%macro RESET_FIFO 0
    MOV DX, COUNT
    MOV SI, CNT
    OUTSB
%endmacro

    CLD
    MOV DWORD [SRC],    0x44434241      ; "ABCD"
    MOV DWORD [SRC+4],  0x48474645      ; "EFGH"
    MOV DWORD [SRC+0x10], 0x5A584241    ; "ABXZ"
    MOV DWORD [DST],    0
    MOV DWORD [DST+4],  0
    MOV DWORD [DST+8],  0
; ======== INS FROM AN UNCLAIMED PORT =========
    MOV DX, NOPORT
    MOV DI, DST
    MOV SI, 0x1234
    INSB                        ; 6C
    CHECK(DI, DST+1)
    CHECK(SI, 0x1234)           ; INS never moves SI
    MOV AX, [DST]
    CHECK(AX, 0x00FF)           ; one byte only
    INSW                        ; 6D
    CHECK(DI, DST+3)
    MOV AX, [DST+1]
    CHECK(AX, 0xFFFF)
    INSD                        ; 66 6D
    CHECK(DI, DST+7)
    MOV EAX, [DST+3]
    CHECK32(EAX, 0xFFFFFFFF)
    MOV AL, [DST+7]
    CHECK(AX, 0xFF00)           ; byte after the dword untouched
; ======== OUTS / INS ROUND TRIP =========
    MOV DWORD [DST], 0
    MOV DWORD [DST+4], 0
    MOV DX, FIFO
    MOV SI, SRC
    MOV DI, 0x1234
    OUTSB                       ; 6E: push 'A'
    CHECK(SI, SRC+1)
    CHECK(DI, 0x1234)           ; OUTS never moves DI
    READ_COUNT
    CHECK(AX, 0x0001)
    MOV DX, FIFO
    MOV DI, DST
    INSB                        ; pop 'A'
    MOV AX, [DST]
    CHECK(AX, 0x0041)
    READ_COUNT
    CHECK(AX, 0x0000)
    MOV DX, FIFO
    MOV SI, SRC
    MOV CX, 4
    REP OUTSB                   ; F3 6E: push "ABCD"
    CHECK(CX, 0)
    CHECK(SI, SRC+4)
    READ_COUNT
    CHECK(AX, 0x0004)
    MOV DX, FIFO
    MOV DI, DST
    MOV CX, 4
    REP INSB                    ; F3 6C: pop in the same order
    CHECK(CX, 0)
    CHECK(DI, DST+4)
    MOV EAX, [DST]
    CHECK32(EAX, 0x44434241)
    MOV AX, [DST+4]
    CHECK(AX, 0)                ; 5th byte not written
; ======== WORD / DWORD ELEMENTS =========
    MOV DX, FIFO
    MOV SI, SRC
    OUTSW                       ; 6F: one access, 2 bytes, low byte first
    CHECK(SI, SRC+2)
    READ_COUNT
    CHECK(AX, 0x0002)
    MOV DX, FIFO
    MOV DI, DST
    MOV CX, 2
    REP INSB                    ; read back byte by byte: 'A' then 'B'
    MOV AX, [DST]
    CHECK(AX, 0x4241)
    MOV DX, FIFO
    MOV SI, SRC
    MOV CX, 2
    REP OUTSD                   ; 66 F3 6F: 8 bytes
    CHECK(SI, SRC+8)
    READ_COUNT
    CHECK(AX, 0x0008)
    MOV DWORD [DST], 0
    MOV DWORD [DST+4], 0
    MOV DX, FIFO
    MOV DI, DST
    MOV CX, 4
    REP INSW                    ; F3 6D: 4 words
    CHECK(DI, DST+8)
    MOV EAX, [DST]
    CHECK32(EAX, 0x44434241)
    MOV EAX, [DST+4]
    CHECK32(EAX, 0x48474645)
; ======== DF = 1 =========
    MOV DWORD [DST], 0
    MOV DX, FIFO
    STD
    MOV SI, SRC+3
    MOV CX, 4
    REP OUTSB                   ; push "DCBA"
    CLD
    CHECK(SI, SRC-1)
    MOV DX, FIFO
    MOV DI, DST
    MOV CX, 4
    REP INSB
    MOV EAX, [DST]
    CHECK32(EAX, 0x41424344)    ; "DCBA"
    MOV DWORD [DST], 0
    MOV SI, SRC
    MOV DX, FIFO
    MOV CX, 2
    REP OUTSW                   ; push "ABCD"
    MOV DX, FIFO
    STD
    MOV DI, DST+2
    MOV CX, 2
    REP INSW                    ; "AB" to DST+2, then "CD" to DST
    CLD
    CHECK(DI, DST-2)            ; steps of 2
    MOV EAX, [DST]
    CHECK32(EAX, 0x42414443)
; ======== CX = 0 / OVERRIDES =========
    MOV DX, FIFO
    MOV SI, SRC
    MOV CX, 0
    REP OUTSB                   ; zero iterations: nothing sent
    CHECK(SI, SRC)
    READ_COUNT
    CHECK(AX, 0x0000)
    MOV AX, SEG50
    MOV FS, AX
    MOV DX, FIFO
    MOV SI, 0x10                ; FS:0010 = linear 0x0510 = "ABXZ"
    MOV CX, 4
    REP FS OUTSB                ; override applies to the source
    MOV DWORD [DST], 0
    MOV DX, FIFO
    MOV DI, DST
    MOV CX, 4
    REP FS INSB                 ; destination is always ES: override ignored
    MOV EAX, [DST]
    CHECK32(EAX, 0x5A584241)
    MOV EAX, [0x500+DST]        ; FS:DST would have been linear 0x0A40
    CHECK32(EAX, 0xCCCCCCCC)
; ======== PORT NUMBER AND ADDRESS SIZE =========
    MOV DX, 0x01E0              ; all 16 bits of DX select the port
    MOV DI, DST
    MOV BYTE [DST], 0
    INSB
    MOV AL, [DST]
    MOV AH, 0
    CHECK(AX, 0x00FF)           ; 0x01E0 is unclaimed, not the FIFO
    MOV DX, FIFO
    MOV SI, SRC
    OUTSB                       ; push 'A'
    MOV EDX, 0x000100E4         ; upper half of EDX is ignored: port 0xE4
    MOV DI, CNT
    INSB
    MOV AL, [CNT]
    CHECK(AX, 0x0001)
    RESET_FIFO
    READ_COUNT
    CHECK(AX, 0x0000)
    MOV DX, FIFO
    MOV ECX, 0x00010002         ; 16-bit REP counts CX = 2 only
    MOV SI, SRC
    REP OUTSB
    CHECK32(ECX, 0x00010000)
    MOV DWORD [DST], 0
    MOV DX, FIFO
    MOV ECX, 2
    MOV EDI, DST
    a32 REP INSB                ; 67 F3 6C: ECX and EDI
    CHECK32(ECX, 0)
    CHECK32(EDI, DST+2)
    MOV EAX, [DST]
    CHECK32(EAX, 0x00004241)
    READ_COUNT
    CHECK(AX, 0x0000)
    TEST_END
