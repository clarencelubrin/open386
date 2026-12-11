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
            bp = bp - opsize;
            cpu_push(cpu, bp, opsize);
        }
        cpu_push(cpu, frame_ptr, opsize);
    }
    bp = frame_ptr;
    u32 sp = cpu_get_reg(cpu, REG_ESP, opsize) - insn->imm;
    cpu_set_reg(cpu, REG_ESP, opsize, sp);
}
/* High level procedure exit */
void op_leave(CPU *cpu, X86Insn *insn) {
    u8 stack_addr_size = insn->addrsize;
    // Update the sp based on the bp
    u32 sp = cpu_get_reg(cpu, REG_EBP, stack_addr_size);
    cpu_set_reg(cpu, REG_ESP, stack_addr_size, sp);
    // Pop and restore the bp
    u32 bp = cpu_pop(cpu, stack_addr_size);
    cpu_set_reg(cpu, REG_EBP, stack_addr_size, bp);
}
