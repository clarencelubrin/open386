// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Decompiler *********************************************
 * @file decomp.h
 * @author Lubrin, Clarence, U.
 * @details Decompile instructions and operands
 */
#ifndef open386_CPU_DECOMP_H
#define open386_CPU_DECOMP_H

#include "cpu/cpu.h"
#include "cpu/decode.h"
#include "cpu/exec.h"

/* Decompile and get the asm instruction for the whole operands */
void decompile_instruction(X86Insn *insn, const OpcodeEntry *e, char *out, size_t n);
#endif