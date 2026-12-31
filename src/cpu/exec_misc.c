// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Miscellaneous Operations *********************************************
 * @file exec_misc.c
 * @author Lubrin, Clarence, U.
 * @details NOP, WAIT and undefined-opcode handlers.
 */
#include "cpu/cpu.h"
#include "cpu/exec.h"

void op_nop(CPU *cpu, X86Insn *insn) {
    // do nothing...
}
void op_wait(CPU *cpu, X86Insn *insn) {
    fpu_check_availability(cpu, true);
}
void op_undefined(CPU *cpu, X86Insn *insn) {
    cpu_raise_exception(cpu, EXC_UD, 0);
}
