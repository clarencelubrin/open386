// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Segment Register Operations *********************************************
 * @file exec_segment.c
 * @author Lubrin, Clarence, U.
 * @details Segment register instruction handlers.
 */
#include "cpu/cpu.h"
#include "cpu/exec.h"
#include "cpu/memaccess.h"

void op_lxs(CPU *cpu, X86Insn *insn) {
    u8 seg = 0;
    Operand  *m = &insn->ops[1];
    switch(insn->opcode) {
        case 0xC5:  // LDS
            seg = SEG_DS; break;
        case 0xB2:  // LSS
            seg = SEG_SS; break;
        case 0xC4:  // LES
            seg = SEG_ES; break;
        case 0xB4:  // LFS
            seg = SEG_FS; break;
        case 0xB5:  // LGS
            seg = SEG_GS; break;
        default: {
            LOG(LOG_ERROR, LOGC_CPU, "op_lxs opcode unknown %d", insn->opcode);
            abort();
        }
    }
    // Read both parts before writing anything
    u32 off = cpu_read(cpu, m->seg, m->ea, insn->opsize);
    u32 sel = cpu_read(cpu, m->seg, m->ea + insn->opsize, SIZE_WORD);

    switch(cpu_current_mode(cpu)){
        case CPU_MODE_REAL: 
            segment_load_real_mode(cpu, seg, sel);
            break;
        case CPU_MODE_PROTECTED:
            segment_load(cpu, seg, sel);
            break;
        case CPU_MODE_V8086:
            O386_STUB_TODO(M5);
            break;
        default:
            LOG(LOG_ERROR, LOGC_CPU, "op_lxs cpu mode unknown, currently set to %d", cpu_current_mode(cpu));
            abort();
    }

    // Writeback the register last
    exec_write_operand(cpu, insn, &insn->ops[0], off);
}
