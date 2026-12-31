// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Executor *********************************************
 * @file exec.c
 * @author Lubrin, Clarence, U.
 * @details Executor entry and operand helpers.
 */
#include "cpu/cpu.h"
#include "cpu/memaccess.h"
#include "cpu/exec.h"
#include "util/log.h"
#include "cpu/protection.h"

void exec_instruction(CPU *cpu, X86Insn *insn) {
    exec_precheck(cpu, insn);
    if(insn->entry->handler == NULL) {
        LOG(LOG_ERROR, LOGC_CPU, "exec_instruction instruction entry handler is NULL for %s opcode %d", insn->entry->mnemonic, insn->opcode); 
        abort();
    }
    insn->entry->handler(cpu, insn);
}
void exec_precheck(CPU *cpu, const X86Insn *insn) {
    u8 f = insn->entry->required_feature;
    // Nearly every instruction runs on every model in every mode, and has nothing to check
    if(f == CPUF_NONE && !(insn->entry->flags & (OPF_REAL_UD | OPF_PRIVILEGED | OPF_IOPL_SENSITIVE | OPF_V86_SENSITIVE)))
        return;
    // IOPL is never one of the lazy flags, so it is read in place. Going through cpu_get_eflags here
    // would work the status flags out before every instruction, used or not.
    u32 iopl = IOPL(cpu->eflags);
    if(f != CPUF_NONE && !cpu_has_feature(cpu, f))  
        cpu_raise_exception(cpu, EXC_UD, 0);
    if(insn->entry->flags & OPF_REAL_UD && cpu_get_mode(cpu) == CPU_MODE_REAL)
        cpu_raise_exception(cpu, EXC_UD, 0);
    // Privileged instruction in protected mode requires cpl=0
    if(insn->entry->flags & OPF_PRIVILEGED)
        prot_require_cpl0(cpu);
    // IOPL sensitive insn in protected mode checks cpl <= iopl
    if(insn->entry->flags & OPF_IOPL_SENSITIVE  && 
        cpu_get_mode(cpu) == CPU_MODE_PROTECTED && 
        !prot_iopl_permits(cpu))
        cpu_raise_exception(cpu, EXC_GP, 0);
    // V8086 iopl sensitive requires iopl=3
    if(insn->entry->flags & OPF_V86_SENSITIVE  && 
        cpu_get_mode(cpu) == CPU_MODE_V8086    && 
        iopl < 3)
        cpu_raise_exception(cpu, EXC_GP, 0);
}
u32 exec_read_operand(CPU *cpu, const X86Insn *insn, const Operand *op) {
    if(op->size != 1 && op->size != 2 && op->size != 4) {
        LOG(LOG_ERROR, LOGC_CPU, "invalid exec size operand size %d for %s opcode %d", op->size, insn->entry->mnemonic, insn->opcode); 
        abort();
    }
    switch(op->kind) {
        case OPK_REG:
            return cpu_get_reg(cpu, op->reg, op->size);
        case OPK_REG8:
            return cpu_get_reg(cpu, op->reg, SIZE_BYTE);
        case OPK_MEM:
        case OPK_MOFFS:
            return cpu_read(cpu, op->seg, op->ea, op->size);
        case OPK_IMM:
        case OPK_REL:
            return op->imm;
        case OPK_SREG:
            return cpu->seg[op->reg].selector;
        case OPK_STRING: {
            u32 idx = cpu_get_reg(cpu, op->reg, insn->addrsize);
            return cpu_read(cpu, op->seg, idx, op->size);
        }
        case OPK_CREG:
        case OPK_DREG:
        case OPK_TREG:
        case OPK_FAR_PTR:
        default: {
            LOG(LOG_ERROR, LOGC_CPU, "unknown exec read operand %d for %s opcode %d", op->kind, insn->entry->mnemonic, insn->opcode); 
            abort();
        }
    }
}
void exec_write_operand(CPU *cpu, const X86Insn *insn, const Operand *op, u32 value) {
    if(op->size != 1 && op->size != 2 && op->size != 4) {
        LOG(LOG_ERROR, LOGC_CPU, "invalid exec write operand size %d for %s opcode %d", op->size, insn->entry->mnemonic, insn->opcode); 
        abort();
    }
    switch(op->kind) {
        case OPK_REG:
            cpu_set_reg(cpu, op->reg, op->size, value & exec_size_mask(op->size)); break;
        case OPK_REG8:
            cpu_set_reg(cpu, op->reg, SIZE_BYTE, value & exec_size_mask(op->size)); break;
        case OPK_MEM:
        case OPK_MOFFS:
            cpu_write(cpu, op->seg, op->ea, op->size, value & exec_size_mask(op->size)); break;
        case OPK_STRING: {
            u32 idx = cpu_get_reg(cpu, op->reg, insn->addrsize);
            cpu_write(cpu, op->seg, idx, op->size, value & exec_size_mask(op->size));
            break;
        }
        case OPK_IMM:
        case OPK_REL:
        case OPK_SREG:
        case OPK_CREG:
        case OPK_DREG:
        case OPK_TREG:
        case OPK_FAR_PTR:
        default: {
            LOG(LOG_ERROR, LOGC_CPU, "unknown exec read operand %d for %s opcode %d", op->kind, insn->entry->mnemonic, insn->opcode); 
            abort();
        }
    }
}
u32 exec_sign_extend(u32 value, u8 from_size, u8 to_size) {
    s32 result = 0;
    switch(from_size) {
        case SIZE_BYTE:     result = (s8) value; break;
        case SIZE_WORD:     result = (s16) value; break;
        case SIZE_DWORD:    result = (s32) value; break;
        default:    LOG(LOG_ERROR, LOGC_CPU, "exec_sign_extend bad from_size value %d", from_size); abort();
    }
    return result & exec_size_mask(to_size);
}
u32 exec_size_mask(u8 size) {
    switch(size) {
        case SIZE_BYTE:     return 0xFF; 
        case SIZE_WORD:     return 0xFFFF; 
        case SIZE_DWORD:    return 0xFFFFFFFF;
        default:    LOG(LOG_ERROR, LOGC_CPU, "exec_size_mask bad size value %d", size); abort();
    }
    return 0;
}
