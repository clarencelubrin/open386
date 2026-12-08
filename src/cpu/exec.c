/********************************************* Executor *********************************************
 * @file exec.c
 * @author Lubrin, Clarence, U.
 * @details Executor entry and operand helpers.
 */
#include "cpu/cpu.h"
#include "cpu/exec.h"
#include "util/log.h"

void exec_instruction(CPU *cpu, X86Insn *insn) {
    exec_precheck(cpu, insn);
    if(insn->entry->handler == NULL) {
        LOG(LOG_ERROR, LOGC_CPU, "exec_instruction instruction entry handler is NULL for %s opcode %d", insn->entry->mnemonic, insn->opcode); 
        abort();
    }
    insn->entry->handler(cpu, insn);
    // Debug instruction that ran
    // To be removed later when handler execute something!
    LOG(LOG_DEBUG, LOGC_CPU, "%s | %d", insn->entry->mnemonic, insn->opcode);
}
void exec_precheck(CPU *cpu, const X86Insn *insn) {
    u8 f = insn->entry->required_feature;
    if(f != CPUF_NONE && !cpu_has_feature(cpu, f))  
        cpu_raise_exception(cpu, EXC_UD, 0);
    if(insn->entry->flags & OPF_REAL_UD && cpu_current_mode(cpu) == CPU_MODE_REAL)
        cpu_raise_exception(cpu, EXC_UD, 0);
    // TODO: OPF_PRIVILEGED, OPF_IOPL_SENSITIVE, OPF_V86_SENSITIVE: protected-mode work, later
}
u32 exec_read_operand(CPU *cpu, const X86Insn *insn, const Operand *op) {
    O386_STUB_TODO(M1);
    return 0;
}
void exec_write_operand(CPU *cpu, const X86Insn *insn, const Operand *op, u32 value) {
    O386_STUB_TODO(M1);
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
