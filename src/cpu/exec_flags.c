// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Flag Control Operations *********************************************
 * @file exec_flags.c
 * @author Lubrin, Clarence, U.
 * @details Flag control handlers.
 */
#include "cpu/cpu.h"
#include "cpu/exec.h"
#include "cpu/memaccess.h"
/* Clear carry flag */
void op_clc(CPU *cpu, X86Insn *insn) {
    flags_set(cpu, EFLAGS_CF, false);
}
/* Set carry flag */
void op_stc(CPU *cpu, X86Insn *insn) {
    flags_set(cpu, EFLAGS_CF, true);
}
/* Complement carry flag */
void op_cmc(CPU *cpu, X86Insn *insn) {
    flags_set(cpu, EFLAGS_CF, !flags_get(cpu, EFLAGS_CF));
}
/* Clear direction flag */
void op_cld(CPU *cpu, X86Insn *insn) {
    flags_set(cpu, EFLAGS_DF, false);
}
/* Set direction flag */
void op_std(CPU *cpu, X86Insn *insn) {
    flags_set(cpu, EFLAGS_DF, true);
}
/* Clear interrupt flag  */
void op_cli(CPU *cpu, X86Insn *insn) {
    exec_precheck(cpu, insn);
    // Clear interrupt flag if the CPL <= IOPL
    if(cpu_get_cpl(cpu) <= IOPL(cpu->eflags))
        flags_set(cpu, EFLAGS_IF, false);
    else
        cpu_raise_exception(cpu, EXC_GP, 0);
}
/* Set interrupt flag */
void op_sti(CPU *cpu, X86Insn *insn) {
    exec_precheck(cpu, insn);
    // Set interrupt flag if the CPL <= IOPL
    if(cpu_get_cpl(cpu) <= IOPL(cpu->eflags)) {
        if(!flags_get(cpu, EFLAGS_IF)) {
            flags_set(cpu, EFLAGS_IF, true);
            cpu->inhibit_interrupts = 1;
        }
        flags_set(cpu, EFLAGS_IF, true);
    }
    else
        cpu_raise_exception(cpu, EXC_GP, 0);
}
/* Load flags to AH register */
void op_lahf(CPU *cpu, X86Insn *insn) {
    // Load AH <- SF:ZF:--:AF:--:PF:--:CF
    u8 ah = cpu_get_eflags(cpu) & 0xFF;    
    cpu_set_reg(cpu, REG_AH, SIZE_BYTE, ah);
}
/* Store AH into flags */
void op_sahf(CPU *cpu, X86Insn *insn) {
    // Store SF:ZF:--:AF:--:PF:--:CF <- AH
    u8 ah = cpu_get_reg(cpu, REG_AH, SIZE_BYTE);
    u8 sf = (ah >> 7) & 1u;
    u8 zf = (ah >> 6) & 1u;
    u8 af = (ah >> 4) & 1u;
    u8 pf = (ah >> 2) & 1u;
    u8 cf = (ah) & 1u;

    flags_set(cpu, EFLAGS_SF, sf);
    flags_set(cpu, EFLAGS_ZF, zf);
    flags_set(cpu, EFLAGS_AF, af);
    flags_set(cpu, EFLAGS_PF, pf);
    flags_set(cpu, EFLAGS_CF, cf);
}
/* Push flags register onto the stack */
void op_pushf(CPU *cpu, X86Insn *insn) {
    // PUSHF decrements the stack pointer by 2 and copies the FLAGS register to the TOS
    // PUSHFD decrements the stack pointer by 4,
    // 80836 EFLAGS register is copied to the new TOS which is pointed to by SS:eSP
    if(insn->opsize == SIZE_WORD) {
        cpu_push(cpu, cpu_get_eflags(cpu), SIZE_WORD);
    } else {
        cpu_push(cpu, cpu_get_eflags(cpu) & ~(EFLAGS_VM | EFLAGS_RF), SIZE_DWORD);
    }
}
/* Pop stack into flags register */
void op_popf(CPU *cpu, X86Insn *insn) {
    u32 new_flags = cpu_pop(cpu, insn->opsize);
    // Update only the flags POPF may change in the current mode
    cpu_set_eflags(cpu, new_flags, flags_popf_writable_mask(cpu, insn->opsize));
}
