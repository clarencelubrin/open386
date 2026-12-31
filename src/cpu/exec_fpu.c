// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* FPU Dispatch *********************************************
 * @file exec_fpu.c
 * @author Lubrin, Clarence, U.
 * @details ESC opcode dispatch to the 80387 model.
 */
#include "cpu/cpu.h"
#include "cpu/exec.h"

void op_esc(CPU *cpu, X86Insn *insn) {
    // Arbritation first, for every model
    fpu_check_availability(cpu, false);

    // no coprocessor on this model
    // instruction has no effect
    if(!cpu_has_feature(cpu, CPUF_FPU_387)) return;

    // coprocessor present
    fpu_exec_esc(cpu, insn);
}
