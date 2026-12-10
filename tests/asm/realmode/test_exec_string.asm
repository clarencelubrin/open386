%include "harness.inc"
; String operations: MOVS, CMPS, SCAS, LODS, STOS with byte/word/dword
; elements, REP/REPE/REPNE, DF = 1, CX = 0, segment overrides, 16-bit
; index wrap and 32-bit addressing (67h: ECX/ESI/EDI).
; Every REP iteration is one cpu_step, so counts stay small.
; Data lives in 0x0500..0x05FF (DS = ES = 0). FS = SEG50 maps FS:0 to 0x0500.
SRC     equ 0x0500
DST     equ 0x0540
BUF     equ 0x0580
SEG50   equ 0x0050
    CLD
    MOV DWORD [SRC],    0x44434241      ; "ABCD"
    MOV DWORD [SRC+4],  0x48474645      ; "EFGH"
    MOV DWORD [SRC+0x10], 0x5A584241    ; "ABXZ"
    MOV DWORD [DST],    0
    MOV DWORD [DST+4],  0
    MOV DWORD [DST+8],  0
; ======== MOVS TEST CASE =========
    MOV SI, SRC
    MOV DI, DST
    MOVSB                       ; A4: one byte, no REP
    CHECK(SI, SRC+1)
    CHECK(DI, DST+1)
    MOV AX, [DST]
    CHECK(AX, 0x0041)           ; neighbour byte untouched
    MOVSW                       ; A5: "BC"
    CHECK(SI, SRC+3)
    MOV AX, [DST+1]
    CHECK(AX, 0x4342)
    MOVSD                       ; 66 A5: "DEFG"
    CHECK(SI, SRC+7)
    CHECK(DI, DST+7)
    MOV EAX, [DST+3]
    CHECK32(EAX, 0x47464544)
    MOV DWORD [DST], 0
    MOV DWORD [DST+4], 0
    MOV SI, SRC
    MOV DI, DST
    MOV CX, 5
    REP MOVSB                   ; F3 A4: 5 bytes, then stop
    CHECK(CX, 0)
    CHECK(SI, SRC+5)
    CHECK(DI, DST+5)
    MOV EAX, [DST]
    CHECK32(EAX, 0x44434241)
    MOV AX, [DST+4]
    CHECK(AX, 0x0045)           ; 6th byte not written
    MOV SI, SRC
    MOV DI, DST
    MOV CX, 3
    REP MOVSW
    CHECK(CX, 0)
    CHECK(DI, DST+6)
    MOV AX, [DST+4]
    CHECK(AX, 0x4645)
    MOV SI, SRC
    MOV DI, SRC+1
    MOV CX, 4
    REP MOVSB                   ; overlapping: each step reads what the last wrote
    MOV EAX, [SRC+1]
    CHECK32(EAX, 0x41414141)
    MOV DWORD [SRC], 0x44434241 ; restore "ABCDEFGH"
    MOV DWORD [SRC+4], 0x48474645
; ======== MOVS DF=1 / CX=0 / OVERRIDE TEST CASE =========
    MOV DWORD [DST], 0
    MOV DWORD [DST+4], 0
    STD
    MOV SI, SRC+3
    MOV DI, DST+3
    MOV CX, 4
    REP MOVSB                   ; backwards, high byte first
    CLD
    CHECK(SI, SRC-1)
    CHECK(DI, DST-1)
    MOV EAX, [DST]
    CHECK32(EAX, 0x44434241)
    STD
    MOV SI, SRC+4
    MOV DI, DST+4
    MOVSW
    CLD
    CHECK(SI, SRC+2)            ; DF = 1 steps by the element size
    MOV SI, SRC
    MOV DI, DST
    MOV CX, 0
    REP MOVSB                   ; zero iterations
    CHECK(SI, SRC)
    CHECK(DI, DST)
    CHECK(CX, 0)
    MOV AX, SEG50
    MOV FS, AX
    MOV SI, 0x10                ; FS:0010 = linear 0x0510 = "ABXZ"
    MOV DI, DST
    MOV CX, 4
    REP FS MOVSB                ; override applies to the source only
    MOV EAX, [DST]
    CHECK32(EAX, 0x5A584241)
; ======== CMPS TEST CASE =========
    MOV SI, SRC
    MOV DI, SRC+0x10
    CMPSB                       ; 'A' - 'A'
    CHECK_BRANCH(JZ, 1)
    CHECK(SI, SRC+1)
    CHECK(DI, SRC+0x11)
    MOV BYTE [BUF], 1
    MOV BYTE [BUF+1], 2
    MOV SI, BUF
    MOV DI, BUF+1
    CMPSB                       ; [SI] - [DI] = 1 - 2: borrow
    CHECK_BRANCH(JB, 1)
    MOV SI, BUF+1
    MOV DI, BUF
    CMPSB                       ; 2 - 1
    CHECK_BRANCH(JA, 1)
    MOV SI, SRC
    MOV DI, SRC+0x10
    MOV CX, 4
    REPE CMPSB                  ; "ABCD" vs "ABXZ": stops after 'C' vs 'X'
    CHECK_BRANCH(JNZ, 1)
    CHECK_BRANCH(JB, 1)         ; flags are from the last compare: 'C' < 'X'
    CHECK(CX, 1)
    CHECK(SI, SRC+3)
    CHECK(DI, SRC+0x13)
    MOV SI, SRC
    MOV DI, SRC+0x10
    MOV CX, 2
    REPE CMPSB                  ; "AB" vs "AB": runs out with ZF = 1
    CHECK_BRANCH(JZ, 1)
    CHECK(CX, 0)
    MOV DWORD [BUF], 0x44330000 ; 00 00 33 44
    MOV DWORD [BUF+4], 0x44331111 ; 11 11 33 44
    MOV SI, BUF
    MOV DI, BUF+4
    MOV CX, 4
    REPNE CMPSB                 ; stops at the first equal pair (index 2)
    CHECK_BRANCH(JZ, 1)
    CHECK(CX, 1)
    CHECK(SI, BUF+3)
    MOV SI, SRC
    MOV DI, SRC+0x10
    CMPSW                       ; "AB" vs "AB" as a word
    CHECK_BRANCH(JZ, 1)
    CHECK(SI, SRC+2)
    MOV AX, 1
    ADD AX, 1                   ; ZF = 0
    MOV CX, 0
    REPE CMPSB                  ; CX = 0: no compare, flags untouched
    CHECK_BRANCH(JNZ, 1)
; ======== SCAS TEST CASE =========
    MOV DI, SRC
    MOV SI, 0x1234
    MOV AL, 'A'
    SCASB                       ; AL - [DI]
    CHECK_BRANCH(JZ, 1)
    CHECK(DI, SRC+1)
    CHECK(SI, 0x1234)           ; SCAS never moves SI
    MOV BYTE [BUF+8], 2
    MOV DI, BUF+8
    MOV AL, 1
    SCASB                       ; 1 - 2: borrow (CMPS order would give 2 - 1)
    CHECK_BRANCH(JB, 1)
    MOV DI, SRC
    MOV AL, 'C'
    MOV CX, 8
    REPNE SCASB                 ; find 'C' in "ABCDEFGH"
    CHECK_BRANCH(JZ, 1)
    CHECK(DI, SRC+3)            ; one past the match
    CHECK(CX, 5)
    MOV DI, SRC
    MOV AL, 'Q'
    MOV CX, 4
    REPNE SCASB                 ; not found
    CHECK_BRANCH(JNZ, 1)
    CHECK(CX, 0)
    CHECK(DI, SRC+4)
    MOV DWORD [BUF], 0x20202020 ; "    "
    MOV WORD [BUF+4], 0x5858    ; "XX"
    MOV DI, BUF
    MOV AX, 0x2020
    MOV CX, 3
    REPE SCASW                  ; skip leading spaces, stop at "XX"
    CHECK_BRANCH(JNZ, 1)
    CHECK(DI, BUF+6)
    CHECK(CX, 0)
    MOV DI, SRC
    MOV EAX, 0x44434241
    SCASD                       ; 66 AF
    CHECK_BRANCH(JZ, 1)
    CHECK(DI, SRC+4)
; ======== LODS TEST CASE =========
    MOV SI, SRC+1
    MOV DI, 0x1234
    MOV AX, 0xFF00
    LODSB                       ; AL only, AH kept
    CHECK(AX, 0xFF42)
    CHECK(SI, SRC+2)
    CHECK(DI, 0x1234)           ; LODS never moves DI
    LODSW
    CHECK(AX, 0x4443)
    CHECK(SI, SRC+4)
    MOV SI, SRC
    LODSD
    CHECK32(EAX, 0x44434241)
    STD
    MOV SI, SRC+3
    LODSB
    CLD
    CHECK(AX, 0x4244)           ; AH = 0x42 left over from LODSD
    CHECK(SI, SRC+2)
    MOV SI, 0x12                ; FS:0012 = linear 0x0512 = 'X'
    FS LODSB
    CHECK(AX, 0x4258)
    MOV SI, SRC
    MOV CX, 3
    REP LODSB                   ; legal, keeps only the last element
    CHECK(AX, 0x4243)
    CHECK(CX, 0)
; ======== STOS TEST CASE =========
    MOV DWORD [BUF], 0
    MOV DWORD [BUF+4], 0
    MOV DI, BUF
    MOV SI, 0x1234
    MOV AL, 0x77
    STOSB
    CHECK(DI, BUF+1)
    CHECK(SI, 0x1234)           ; STOS never moves SI
    MOV AX, [BUF]
    CHECK(AX, 0x0077)
    MOV DI, BUF
    MOV AX, 0xABCD
    MOV CX, 3
    REP STOSW
    CHECK(DI, BUF+6)
    CHECK(CX, 0)
    MOV EAX, [BUF+2]
    CHECK32(EAX, 0xABCDABCD)
    MOV AX, [BUF+6]
    CHECK(AX, 0)                ; 4th word not written
    MOV DI, BUF
    MOV EAX, 0x11223344
    STOSD
    MOV EAX, [BUF]
    CHECK32(EAX, 0x11223344)
    STD
    MOV DI, BUF+6
    MOV AX, 0x5555
    STOSW
    CLD
    CHECK(DI, BUF+4)
    MOV AX, [BUF+6]
    CHECK(AX, 0x5555)
    MOV BYTE [BUF], 0           ; FS:BUF would be linear 0x0A80
    MOV DI, BUF
    MOV AL, 0x99
    FS STOSB                    ; destination is always ES: override ignored
    MOV AL, [BUF]
    CHECK(AX, 0x5599)
; ======== ADDRESS SIZE TEST CASE =========
    MOV BYTE [0xFFFF], 0x5A
    MOV ESI, 0x0003FFFF         ; 16-bit addressing uses SI = 0xFFFF only
    LODSB
    CHECK(AX, 0x555A)
    CHECK32(ESI, 0x00030000)    ; SI wrapped, upper half kept
    MOV DWORD [BUF], 0
    MOV ECX, 0x00010002         ; 16-bit REP counts CX = 2 only
    MOV DI, BUF
    MOV AL, 0x66
    REP STOSB
    CHECK32(ECX, 0x00010000)
    CHECK(DI, BUF+2)
    MOV EAX, [BUF]
    CHECK32(EAX, 0x00006666)
    MOV DWORD [BUF], 0
    MOV ECX, 2
    MOV EDI, BUF
    MOV AL, 0x44
    a32 REP STOSB               ; 67 F3 AA: ECX and EDI
    CHECK32(ECX, 0)
    CHECK32(EDI, BUF+2)
    MOV EAX, [BUF]
    CHECK32(EAX, 0x00004444)
    TEST_END
