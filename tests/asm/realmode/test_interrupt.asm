%include "harness.inc"
; Hardware interrupts in real mode: INTR gated by IF, the one-instruction
; shadow after STI / MOV SS / POP SS, waking from HLT, NMI (ignores IF,
; masked until IRET) and NMI-before-INTR priority.
; The fixture's test PIC (asm_fixture.h):
;   OUT 0xD0, AL  raise INTR with vector AL (lowered when acknowledged)
;   IN  AL, 0xD1  number of acknowledge cycles
;   OUT 0xD2, AL  raise NMI
;   OUT 0xD3, AL  raise NMI and INTR (vector AL) together
; Handlers append 'I' or 'N' to a log and record what they saw on entry.
PIC_INTR  equ 0xD0
PIC_ACKS  equ 0xD1
PIC_NMI   equ 0xD2
PIC_BOTH  equ 0xD3
IRQ_VEC   equ 0x41
LOGP      equ 0x05B0                    ; next free log byte
LOG       equ 0x05C0
SEEN_BX   equ 0x05A0
SEEN_IP   equ 0x05A2
SEEN_FL   equ 0x05A4
N_IP      equ 0x05A6
NMI_N     equ 0x05A8
NMI_INNER equ 0x05AA

%macro RAISE 0                          ; raise INTR IRQ_VEC (clobbers AL)
    MOV AL, IRQ_VEC
    OUT PIC_INTR, AL
%endmacro

    JMP start
intr_handler:
    PUSH BP
    MOV BP, SP
    MOV [SEEN_BX], BX
    PUSH AX
    MOV AX, [BP+2]
    MOV [SEEN_IP], AX           ; return address = where the interrupt hit
    PUSHF
    POP AX
    MOV [SEEN_FL], AX           ; IF must be 0 inside the handler
    MOV AL, 'I'
    CALL log_al
    POP AX
    POP BP
    IRET
nmi_handler:
    PUSH BP
    MOV BP, SP
    PUSH AX
    MOV AX, [BP+2]
    MOV [N_IP], AX
    MOV AL, 'N'
    CALL log_al
    INC WORD [NMI_N]
    CMP WORD [NMI_N], 1
    JNE .done
    OUT PIC_NMI, AL             ; a second NMI while this one runs...
    NOP
    MOV AX, [NMI_N]
    MOV [NMI_INNER], AX         ; ...must wait for IRET
.done:
    POP AX
    POP BP
    IRET
log_al:
    PUSH BX
    MOV BX, [LOGP]
    MOV [BX], AL
    INC WORD [LOGP]
    POP BX
    RET
start:
    MOV WORD [IRQ_VEC*4], intr_handler
    MOV WORD [IRQ_VEC*4+2], 0
    MOV WORD [2*4], nmi_handler
    MOV WORD [2*4+2], 0
    MOV WORD [LOGP], LOG
    MOV DWORD [LOG], 0
    MOV DWORD [LOG+4], 0
    MOV WORD [NMI_N], 0
; ======== IF GATES INTR TEST CASE =========
    CLI
    RAISE                       ; pending, but IF = 0
    NOP
    NOP
    MOV AX, 0
    IN AL, PIC_ACKS
    CHECK(AX, 0)                ; never acknowledged
    MOV AL, [LOG]
    CHECK(AX, 0)
; ======== STI SHADOW TEST CASE =========
    MOV BX, 0
    STI                         ; IF 0 -> 1: shadow over the next instruction
    INC BX                      ; must run before the handler
sti_hit:
    NOP                         ; interrupt is taken before this one
    MOV AX, [SEEN_BX]
    CHECK(AX, 1)
    MOV AX, [SEEN_IP]
    CHECK(AX, sti_hit)
    MOV AX, [SEEN_FL]
    AND AX, 0x0200
    CHECK(AX, 0)                ; IF cleared on entry
    PUSHF
    POP AX
    AND AX, 0x0200
    CHECK(AX, 0x0200)           ; IRET restored IF = 1
    MOV AX, 0
    IN AL, PIC_ACKS
    CHECK(AX, 1)
    NOP
    NOP
    IN AL, PIC_ACKS
    CHECK(AX, 1)                ; acknowledged once: the line went down
    MOV AL, [LOG]
    CHECK(AX, 'I')
; ======== IF=1 TAKES INTR AT NEXT BOUNDARY TEST CASE =========
    RAISE
imm_hit:                        ; taken right after the OUT
    MOV AX, [SEEN_IP]
    CHECK(AX, imm_hit)
    MOV AX, 0
    IN AL, PIC_ACKS
    CHECK(AX, 2)
; ======== STI WITH IF=1 HAS NO SHADOW TEST CASE =========
    MOV BX, 0
    CLI
    RAISE
    STI                         ; IF 0 -> 1: shadow
    STI                         ; IF already 1: no new shadow, taken after this
sti2_hit:
    INC BX
    MOV AX, [SEEN_IP]
    CHECK(AX, sti2_hit)
    MOV AX, [SEEN_BX]
    CHECK(AX, 0)
; ======== MOV SS / POP SS SHADOW TEST CASE =========
    MOV BX, 0
    MOV AX, SS
    CLI
    RAISE
    MOV AX, SS
    STI                         ; shadow covers MOV SS
    MOV SS, AX                  ; ...which shadows INC BX
    INC BX
mss_hit:
    NOP
    MOV AX, [SEEN_BX]
    CHECK(AX, 1)
    MOV AX, [SEEN_IP]
    CHECK(AX, mss_hit)
    MOV BX, 0
    CLI
    RAISE
    PUSH SS
    STI                         ; shadow covers POP SS
    POP SS                      ; ...which shadows INC BX
    INC BX
pss_hit:
    NOP
    MOV AX, [SEEN_BX]
    CHECK(AX, 1)
    MOV AX, [SEEN_IP]
    CHECK(AX, pss_hit)
    CHECK(SP, 0x7C00)
; ======== HLT WAKE TEST CASE =========
    CLI
    RAISE
    STI
    HLT                         ; STI; HLT: the interrupt must wake HLT, not precede it
hlt_hit:
    MOV AX, [SEEN_IP]
    CHECK(AX, hlt_hit)          ; returns to the instruction after HLT
    MOV AX, 0
    IN AL, PIC_ACKS
    CHECK(AX, 6)
; ======== NMI TEST CASE =========
    MOV WORD [LOGP], LOG
    MOV DWORD [LOG], 0
    CLI
    OUT PIC_NMI, AL             ; NMI ignores IF
nmi_hit:
    MOV AX, [N_IP]
    CHECK(AX, nmi_hit)          ; second NMI returns here too
    MOV AX, [NMI_INNER]
    CHECK(AX, 1)                ; nested NMI held off until IRET
    MOV AX, [NMI_N]
    CHECK(AX, 2)                ; then delivered right after IRET
    MOV AX, [LOG]
    CHECK(AX, 0x4E4E)           ; "NN"
    MOV AX, 0
    IN AL, PIC_ACKS
    CHECK(AX, 6)                ; NMI does not run an INTR acknowledge
; ======== NMI BEFORE INTR TEST CASE =========
    MOV WORD [LOGP], LOG
    MOV DWORD [LOG], 0
    MOV WORD [NMI_N], 10        ; no re-raise in the NMI handler
    STI
    NOP
    MOV AL, IRQ_VEC
    OUT PIC_BOTH, AL            ; both pending at the same boundary
    NOP
    MOV AX, [LOG]
    CHECK(AX, 0x494E)           ; "NI": NMI first, INTR after its IRET
    CLI
    TEST_END
