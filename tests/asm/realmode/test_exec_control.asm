%include "harness.inc"
; Control transfer: JMP/CALL/RET near and far (real mode), Jcc, JCXZ/JECXZ,
; LOOP/LOOPE/LOOPNE, INT n/INT3/INTO and IRET.
; Scratch memory for memory operands lives at 0x0500..0x05FF.
; The fixture starts with CS = DS = SS = 0 and SP = 0x7C00, so code labels
; are plain offsets in CS = 0. Far tests also enter the same bytes through
; CS = ALT_CS, where a label's offset is label - ALT_BASE.
; Subroutines sit behind a JMP so they are only reached through CALL/INT.
SCRATCH  equ 0x0500
ALT_CS   equ 0x0700
ALT_BASE equ ALT_CS * 16
; ======== JMP TEST CASE =========
    MOV AX, 0
    JMP SHORT jmp_fwd           ; EB, forward rel8
    MOV AX, 0xBAD
jmp_fwd:
    CHECK(AX, 0)
    MOV AX, 0
    JMP jmp_mid                 ; jump forward, then come back with a negative rel
jmp_back:
    INC AX
    JMP SHORT jmp_done
jmp_mid:
    INC AX
    JMP jmp_back                ; backward rel8
jmp_done:
    CHECK(AX, 2)
    MOV AX, 0
    JMP NEAR jmp_far_fwd        ; E9, rel16 over more than 127 bytes
    TIMES 130 HLT               ; poison: falling in here halts the test early
jmp_far_fwd:
    CHECK(AX, 0)
    MOV BX, jmp_reg_target
    MOV AX, 0
    JMP BX                      ; FF /4, register
    MOV AX, 0xBAD
jmp_reg_target:
    CHECK(AX, 0)
    MOV WORD [SCRATCH], jmp_mem_target
    JMP [SCRATCH]               ; FF /4, memory
    MOV AX, 0xBAD
jmp_mem_target:
    CHECK(AX, 0)
; ======== JCC TEST CASE =========
    MOV AX, 0x7FFF
    ADD AX, 1                   ; OF = 1
    CHECK_BRANCH(JO, 1)         ; 70
    CHECK_BRANCH(JNO, 0)        ; 71
    MOV AX, 1
    ADD AX, 1                   ; OF = 0
    CHECK_BRANCH(JO, 0)
    CHECK_BRANCH(JNO, 1)
    MOV AX, 1
    CMP AX, 2                   ; CF = 1
    CHECK_BRANCH(JB, 1)         ; 72
    CHECK_BRANCH(JAE, 0)        ; 73
    MOV AX, 2
    CMP AX, 1                   ; CF = 0
    CHECK_BRANCH(JB, 0)
    CHECK_BRANCH(JAE, 1)
    MOV AX, 5
    CMP AX, 5                   ; ZF = 1
    CHECK_BRANCH(JE, 1)         ; 74
    CHECK_BRANCH(JNE, 0)        ; 75
    CHECK_BRANCH(JBE, 1)        ; 76, through ZF
    CHECK_BRANCH(JA, 0)         ; 77
    CMP AX, 6                   ; ZF = 0, CF = 1
    CHECK_BRANCH(JE, 0)
    CHECK_BRANCH(JNE, 1)
    CHECK_BRANCH(JBE, 1)        ; through CF
    CMP AX, 4                   ; ZF = 0, CF = 0
    CHECK_BRANCH(JBE, 0)
    CHECK_BRANCH(JA, 1)
    MOV AX, 0
    SUB AX, 1                   ; SF = 1
    CHECK_BRANCH(JS, 1)         ; 78
    CHECK_BRANCH(JNS, 0)        ; 79
    MOV AX, 1
    ADD AX, 1                   ; SF = 0
    CHECK_BRANCH(JS, 0)
    CHECK_BRANCH(JNS, 1)
    MOV AX, 3
    CMP AX, 0                   ; result 0x03 has two 1 bits: PF = 1
    CHECK_BRANCH(JP, 1)         ; 7A
    CHECK_BRANCH(JNP, 0)        ; 7B
    MOV AX, 1
    CMP AX, 0                   ; result 0x01 has one 1 bit: PF = 0
    CHECK_BRANCH(JP, 0)
    CHECK_BRANCH(JNP, 1)
    MOV AX, 0xFFFF
    CMP AX, 1                   ; -1 vs 1: signed less, unsigned above
    CHECK_BRANCH(JL, 1)         ; 7C
    CHECK_BRANCH(JGE, 0)        ; 7D
    CHECK_BRANCH(JLE, 1)        ; 7E
    CHECK_BRANCH(JG, 0)         ; 7F
    CHECK_BRANCH(JA, 1)         ; unsigned view disagrees with the signed one
    MOV AX, 1
    CMP AX, 0xFFFF              ; 1 vs -1: signed greater
    CHECK_BRANCH(JL, 0)
    CHECK_BRANCH(JGE, 1)
    CHECK_BRANCH(JLE, 0)
    CHECK_BRANCH(JG, 1)
    MOV AX, 0x8000
    CMP AX, 1                   ; -32768 - 1 overflows: SF = 0, OF = 1
    CHECK_BRANCH(JL, 1)         ; L must use SF != OF, not SF alone
    CHECK_BRANCH(JLE, 1)
    CHECK_BRANCH(JG, 0)
    MOV AX, 5
    CMP AX, 5
    CHECK_BRANCH(JLE, 1)        ; LE through ZF
    CHECK_BRANCH(JGE, 1)
    CHECK_BRANCH(JE NEAR, 1)    ; 0F 84, rel16 form uses the same condition nibble
    CHECK_BRANCH(JNE NEAR, 0)   ; 0F 85
    MOV CX, 5
    MOV AX, 0
jcc_back:
    ADD AX, CX
    DEC CX
    JNZ jcc_back                ; backward Jcc: 5+4+3+2+1
    CHECK(AX, 15)
    MOV AX, 0
    CMP AX, 0
    JE NEAR jcc_far_fwd         ; 0F 84 over more than 127 bytes
    TIMES 130 HLT
jcc_far_fwd:
    CHECK(AX, 0)
; ======== JCXZ TEST CASE ========
    MOV AX, 1
    CMP AX, 0                   ; CF = 0: a JCXZ decoded as JNC would be taken too
    MOV CX, 0
    CHECK_BRANCH(JCXZ, 1)       ; E3
    CHECK(CX, 0)                ; JCXZ does not decrement
    MOV CX, 1
    CHECK_BRANCH(JCXZ, 0)
    CHECK(CX, 1)
    MOV ECX, 0x00010000         ; CX = 0 but ECX != 0
    CHECK_BRANCH(JCXZ, 1)       ; 16-bit address size tests CX only
    CHECK_BRANCH(JECXZ, 0)      ; 67 E3 tests all of ECX
    MOV ECX, 0
    CHECK_BRANCH(JECXZ, 1)
; ======== LOOP TEST CASE ========
    MOV CX, 5
    MOV AX, 0
loop_sum:
    ADD AX, CX
    LOOP loop_sum               ; E2, decrement then branch while CX != 0
    CHECK(AX, 15)
    CHECK(CX, 0)
    MOV CX, 1
    MOV AX, 0
loop_once:
    INC AX
    LOOP loop_once              ; CX = 1: body runs once, no branch back
    CHECK(AX, 1)
    CHECK(CX, 0)
    MOV ECX, 0x00010002
loop_cx_only:
    LOOP loop_cx_only           ; 16-bit address size: only CX counts down
    CHECK32(ECX, 0x00010000)    ; high half of ECX untouched
    MOV ECX, 3
loop_ecx:
    LOOP loop_ecx, ECX          ; 67 E2, counts with ECX
    CHECK32(ECX, 0)
    SET_CF                      ; CF = 1
    MOV CX, 1
loop_flags:
    LOOP loop_flags             ; CX reaches 0, but LOOP changes no flags
    CHECK_CF(1)
    MOV AX, 1
    CMP AX, 0                   ; ZF = 0
    MOV CX, 1
loop_flags_zf:
    LOOP loop_flags_zf          ; a DEC-style decrement to 0 would set ZF
    CHECK_BRANCH(JNZ, 1)        ; ZF must still be 0
; ======== LOOPE/LOOPNE TEST CASE
    MOV BYTE [SCRATCH+0], 1     ; table: 1, 1, 1, 2, 1
    MOV BYTE [SCRATCH+1], 1
    MOV BYTE [SCRATCH+2], 1
    MOV BYTE [SCRATCH+3], 2
    MOV BYTE [SCRATCH+4], 1
    MOV SI, SCRATCH
    MOV CX, 5
loope_scan:
    MOV AL, [SI]
    INC SI
    CMP AL, 1
    LOOPE loope_scan            ; E1, continue while equal and CX != 0
    CHECK(SI, SCRATCH+4)        ; stopped after the 4th element (the 2)
    CHECK(CX, 1)                ; still decremented on the exit pass
    MOV SI, SCRATCH
    MOV CX, 3
loope_all:
    MOV AL, [SI]
    INC SI
    CMP AL, 1
    LOOPE loope_all             ; all equal: stops on CX = 0
    CHECK(CX, 0)
    CHECK(SI, SCRATCH+3)
    MOV AX, 1
    CMP AX, 0                   ; ZF = 0, so LOOPE cannot branch
    MOV CX, 0
    MOV AX, 0
    LOOPE loope_zero_bad        ; CX = 0 is decremented first: wraps to 0xFFFF
    JMP loope_zero_ok           ; (plain LOOP would now run 65536 times,
loope_zero_bad:                 ;  past the runner's step budget)
    MOV AX, 0xBAD
loope_zero_ok:
    CHECK(CX, 0xFFFF)           ; a test-before-decrement LOOP leaves 0
    CHECK(AX, 0)
    MOV BX, 0
    MOV CX, 5
loopne_find:
    INC BX
    CMP BX, 3
    LOOPNE loopne_find          ; E0, continue while not equal and CX != 0
    CHECK(BX, 3)
    CHECK(CX, 2)
; ======== CALL/RET TEST CASE ====
    JMP call_tests
sub_inc:                        ; AX += 1, BX = return address on the stack
    INC AX
    MOV BP, SP
    MOV BX, [BP]
    RET                         ; C3
sub_ret4:                       ; caller pushed two words of arguments
    MOV BP, SP
    MOV CX, [BP+2]              ; first argument above the return address
    RET 4                       ; C2 iw: pop IP, then release 4 bytes
sub_outer:
    CALL sub_inc                ; nested calls
    CALL sub_inc
    RET
sub_o32:                        ; called with a 32-bit operand size
    MOV DX, SP                  ; 4-byte return address on the stack
    MOV BP, SP
    MOV DI, [BP+2]              ; high word of the return EIP
    RETD                        ; 66 C3: pops 4 bytes
call_tests:
    MOV AX, 0
    CALL sub_inc                ; E8 rel16
call_ret1:
    CHECK(AX, 1)
    CHECK(BX, call_ret1)        ; pushed address is the next instruction
    CHECK(SP, 0x7C00)
    MOV SI, sub_inc
    CALL SI                     ; FF /2, register
    CHECK(AX, 2)
    MOV WORD [SCRATCH], sub_inc
    CALL [SCRATCH]              ; FF /2, memory
    CHECK(AX, 3)
    MOV BP, SP
    SUB BP, 2                   ; [BP] is exactly where CALL pushes its return address
    MOV WORD [BP], sub_inc
    CALL [BP]                   ; target must be read before the push overwrites it
    CHECK(AX, 4)
    CHECK(SP, 0x7C00)
    PUSH WORD 0x2222
    PUSH WORD 0x1111
    CALL sub_ret4
    CHECK(CX, 0x1111)
    CHECK(SP, 0x7C00)           ; arguments released by RET 4
    MOV AX, 0
    CALL sub_outer
    CHECK(AX, 2)
    CHECK(SP, 0x7C00)
    CALL DWORD sub_o32          ; 66 E8 rel32 (o32 CALL would emit a rel16): pushes a 4-byte EIP
    CHECK(DX, 0x7BFC)
    CHECK(DI, 0x0000)
    CHECK(SP, 0x7C00)
; ======== FAR JMP TEST CASE =====
    JMP ALT_CS:(far_jmp_in - ALT_BASE)  ; EA ptr16:16, same bytes through CS = 0x0700
far_jmp_in:
    PUSH CS
    POP AX
    CHECK(AX, ALT_CS)
    JMP 0x0000:far_jmp_home     ; EA back to CS = 0
far_jmp_home:
    PUSH CS
    POP AX
    CHECK(AX, 0)
    MOV WORD [SCRATCH], far_jmp_mem - ALT_BASE
    MOV WORD [SCRATCH+2], ALT_CS
    JMP FAR [SCRATCH]           ; FF /5 m16:16, offset first, then selector
far_jmp_mem:
    PUSH CS
    POP AX
    CHECK(AX, ALT_CS)
    JMP 0x0000:far_jmp_mem_home
far_jmp_mem_home:
; ======== FAR CALL/RET TEST CASE
    JMP far_call_tests
far_sub:                        ; entered through CS = ALT_CS
    MOV BP, SP
    MOV DX, [BP]                ; return IP
    MOV DI, [BP+2]              ; return CS, pushed before IP
    PUSH CS
    POP SI                      ; CS inside the procedure
    RETF                        ; CB
far_sub_ret4:
    MOV BP, SP
    MOV CX, [BP+4]              ; first argument above IP and CS
    RETF 4                      ; CA iw
far_sub_o32:
    MOV DX, SP
    MOV BP, SP
    MOV DI, [BP+4]              ; CS slot is a dword: low word = CS
    MOV BX, [BP+6]              ; high word of the CS slot = 0
    RETFD                       ; 66 CB: pops 8 bytes
far_call_tests:
    CALL ALT_CS:(far_sub - ALT_BASE)    ; 9A ptr16:16
far_ret1:
    CHECK(DX, far_ret1)
    CHECK(DI, 0)
    CHECK(SI, ALT_CS)
    CHECK(SP, 0x7C00)
    PUSH CS
    POP AX
    CHECK(AX, 0)                ; RETF restored CS
    MOV WORD [SCRATCH], far_sub - ALT_BASE
    MOV WORD [SCRATCH+2], ALT_CS
    MOV SI, 0
    CALL FAR [SCRATCH]          ; FF /3 m16:16
far_ret2:
    CHECK(DX, far_ret2)
    CHECK(SI, ALT_CS)
    CHECK(SP, 0x7C00)
    PUSH WORD 0x2222
    PUSH WORD 0x1111
    CALL ALT_CS:(far_sub_ret4 - ALT_BASE)
    CHECK(CX, 0x1111)
    CHECK(SP, 0x7C00)
    CALL DWORD ALT_CS:(far_sub_o32 - ALT_BASE)  ; 66 9A ptr16:32
    CHECK(DX, 0x7BF8)           ; 4-byte CS slot + 4-byte EIP
    CHECK(DI, 0)
    CHECK(BX, 0)
    CHECK(SP, 0x7C00)
; ======== IP WRAP TEST CASE =====
; A 16-bit near jump wraps IP inside the segment. Run from CS = ALT_CS and
; plant two instructions through CS overrides (MOV to DS/ES is not in yet):
;   ALT_CS:FFFD  JMP SHORT +3   -> IP = 0xFFFF + 3 = 0x10002, masked to 0x0002
;   ALT_CS:0002  JMP FAR 0000:ip_wrap_done
; An unmasked EIP of 0x10002 is past the CS limit and raises #GP.
    JMP ALT_CS:(ip_wrap_in - ALT_BASE)
ip_wrap_in:
    MOV BYTE [CS:0xFFFD], 0xEB
    MOV BYTE [CS:0xFFFE], 0x03
    MOV BYTE [CS:0x0002], 0xEA
    MOV WORD [CS:0x0003], ip_wrap_done
    MOV WORD [CS:0x0005], 0x0000
    MOV AX, 0
    MOV BX, 0xFFFD
    JMP BX
    MOV AX, 0xBAD
ip_wrap_done:
    CHECK(AX, 0)
    PUSH CS
    POP AX
    CHECK(AX, 0)
; ======== INT/IRET TEST CASE =====
    JMP int_tests
int_handler:                    ; frame: IP, CS, FLAGS
    MOV BP, SP
    MOV DX, [BP]                ; return IP
    MOV DI, [BP+2]              ; return CS
    INC AX
    CLR_CF                      ; IRET must bring the caller's CF back
    IRET                        ; CF
int_tests:
    MOV WORD [0x40*4], int_handler      ; install vector 0x40 at 0000:int_handler
    MOV WORD [0x40*4+2], 0
    MOV AX, 0
    SET_CF
    INT 0x40                    ; CD ib
int_ret1:
    CHECK_CF(1)                 ; FLAGS restored by IRET
    CHECK(AX, 1)
    CHECK(DX, int_ret1)         ; software interrupt pushes the next IP
    CHECK(DI, 0)
    CHECK(SP, 0x7C00)
    MOV WORD [3*4], int_handler
    MOV WORD [3*4+2], 0
    INT3                        ; CC, vector 3
int_ret2:
    CHECK(AX, 2)
    CHECK(DX, int_ret2)
    MOV WORD [4*4], int_handler
    MOV WORD [4*4+2], 0
    MOV BX, 1
    ADD BX, 1                   ; OF = 0
    INTO                        ; CE: no interrupt
    CHECK(AX, 2)
    MOV BX, 0x7FFF
    ADD BX, 1                   ; OF = 1
    INTO                        ; vector 4
int_ret3:
    CHECK(AX, 3)
    CHECK(DX, int_ret3)
    CHECK(SP, 0x7C00)
    TEST_END
