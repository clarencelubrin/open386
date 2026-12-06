/********************************************* Executor *********************************************
 * @file exec.c
 * @author Lubrin, Clarence, U.
 * @details Executor entry and operand helpers.
 *
 * @cite [i386 §17.2.2 p.246-255 how to read the instruction pages].
 */
#include "cpu/cpu.h"
#include "cpu/exec.h"
#include "util/log.h"

void exec_instruction(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void exec_precheck(CPU *cpu, const X86Insn *insn) {
    O386_STUB_TODO(M1);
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
