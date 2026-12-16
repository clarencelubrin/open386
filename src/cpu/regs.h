// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Registers *********************************************
 * @file regs.h
 * @author Lubrin, Clarence, U.
 * @details Register identifiers in *encoding* order so that ModR/M fields index them directly.
 */
#ifndef open386_CPU_REGS_H
#define open386_CPU_REGS_H

#include "types.h"

enum x86_gpr {
    REG_EAX = 0,
    REG_ECX,
    REG_EDX,
    REG_EBX,
    REG_ESP,
    REG_EBP,
    REG_ESI,
    REG_EDI,
    REG_GPR_COUNT,
    REG_NONE
};

/* Byte-register encoding: 0-3 select the low byte of EAX..EBX, 4-7 select the high byte. */
enum x86_reg8 {
    REG_AL = 0,
    REG_CL,
    REG_DL,
    REG_BL,
    REG_AH,
    REG_CH,
    REG_DH,
    REG_BH
};

enum x86_sreg {
    SEG_ES = 0,
    SEG_CS,
    SEG_SS,
    SEG_DS,
    SEG_FS,
    SEG_GS,
    SEG_COUNT,
    SEG_NONE = 0xFF // "no override" marker in the decoder
};

enum x86_creg {
    CREG_CR0 = 0,
    CREG_CR1, // reserved on the 386
    CREG_CR2,
    CREG_CR3,
    CREG_CR4, // Pentium+
    CREG_COUNT = 8
};

enum x86_dreg {
    DREG_DR0 = 0,
    DREG_DR1,
    DREG_DR2,
    DREG_DR3,
    DREG_DR4, // aliases DR6 on the 386
    DREG_DR5, // aliases DR7 on the 386
    DREG_DR6,
    DREG_DR7,
    DREG_COUNT
};

enum x86_treg {
    TREG_TR6 = 6,
    TREG_TR7 = 7
};

extern const char *const x86_gpr_names32[REG_GPR_COUNT];
extern const char *const x86_gpr_names16[REG_GPR_COUNT];
extern const char *const x86_reg8_names[8];
extern const char *const x86_sreg_names[SEG_COUNT];
extern const char *const x86_creg_names[CREG_COUNT];
extern const char *const x86_dreg_names[DREG_COUNT];

#endif /* open386_CPU_REGS_H */
