/********************************************* System Operations *********************************************
 * @file exec_system.c
 * @author Lubrin, Clarence, U.
 * @details System instruction handlers.
 */
#include "cpu/cpu.h"
#include "cpu/exec.h"

void op_lgdt(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_lidt(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_sgdt(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_sidt(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_lldt(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_sldt(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_ltr(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_str(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_lmsw(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_smsw(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_clts(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_mov_cr(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_mov_dr(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_mov_tr(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_lar(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_lsl(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_verr(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_verw(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_arpl(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_hlt(CPU *cpu, X86Insn *insn) {
    // Set halted state to true
    // call halt hook function if present
    cpu->halted = true;
    if(cpu->hooks.halt != NULL) cpu->hooks.halt(cpu->hooks.ctx);
}
void op_in(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_out(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
