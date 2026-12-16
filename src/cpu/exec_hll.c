// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Block-Structured Language Operations *********************************************
 * @file exec_hll.c
 * @author Lubrin, Clarence, U.
 * @details Block-structured language handlers.
 */
#include "cpu/cpu.h"
#include "cpu/exec.h"
#include "cpu/memaccess.h"

/* Make stack frame for procedure parameters */
void op_enter(CPU *cpu, X86Insn *insn) {
    u8 level = insn->imm2 % 32;
    u8 opsize = insn->opsize;
    // Push (E)BP to stack to save the stack pointer
    u32 bp = cpu_get_reg(cpu, REG_EBP, opsize); 
    cpu_push(cpu, bp, opsize);

    u32 frame_ptr = cpu_get_reg(cpu, REG_ESP, opsize);
    if(level > 0) { // Level is rightmost parameter
        for(u8 i=1; i < level; i++) {
            bp -= opsize;
            cpu_push(cpu, cpu_read(cpu, SEG_SS, bp, opsize), opsize);
        }
        cpu_push(cpu, frame_ptr, opsize);
    }
    bp = frame_ptr;
    u32 sp = cpu_get_reg(cpu, REG_ESP, opsize) - insn->imm;
    cpu_set_reg(cpu, REG_ESP, opsize, sp);
    cpu_set_reg(cpu, REG_EBP, opsize, bp);
}
/* High level procedure exit */
void op_leave(CPU *cpu, X86Insn *insn) {
    // Update the sp based on the bp
    u32 sp = cpu_get_reg(cpu, REG_EBP, insn->addrsize);
    cpu_set_reg(cpu, REG_ESP, insn->addrsize, sp);
    // Pop and restore the bp
    u32 bp = cpu_pop(cpu, insn->opsize);
    cpu_set_reg(cpu, REG_EBP, insn->opsize, bp);
}
