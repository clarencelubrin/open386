/********************************************* Data Movement Operations *********************************************
 * @file exec_data.c
 * @author Lubrin, Clarence, U.
 * @details Data movement handlers.
 */
#include "cpu/cpu.h"
#include "cpu/exec.h"

void op_mov(CPU *cpu, X86Insn *insn) {
    u32 value = exec_read_operand(cpu, insn, &insn->ops[1]);    // get value from source
    exec_write_operand(cpu, insn, &insn->ops[0], value);        // write to dest
}
void op_mov_sreg(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_mov_moffs(CPU *cpu, X86Insn *insn) {
    op_mov(cpu, insn);
}
void op_xchg(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_push(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_push_imm(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_push_sreg(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_pop(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_pop_sreg(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_pusha(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_popa(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_movsx(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_movzx(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_cbw_cwde(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_cwd_cdq(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_lea(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_xlat(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
