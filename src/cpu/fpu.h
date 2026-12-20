// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* FPU *********************************************
 * @file fpu.h
 * @author Lubrin, Clarence, U.
 * @details 80387 numeric coprocessor: CPU interface, state images and (later) arithmetic.
 *
 * ICS-OS: fninit at boot, fnsave/frstor per context switch (kernel/process/process.c:1283-1302, 1598-1600).
 */
#ifndef open386_CPU_FPU_H
#define open386_CPU_FPU_H

#include "types.h"

/* 80-bit double extended precision value. */
typedef struct fp80 {
    u64 mantissa;   // explicit integer bit 63
    u16 sign_exp;   // bit 15 sign, bits 14:0 biased exponent (bias 16383)
} FP80;

/* Control word. */
#define FPU_CW_IM        (1u << 0)
#define FPU_CW_DM        (1u << 1)
#define FPU_CW_ZM        (1u << 2)
#define FPU_CW_OM        (1u << 3)
#define FPU_CW_UM        (1u << 4)
#define FPU_CW_PM        (1u << 5)
#define FPU_CW_PC_SHIFT  8
#define FPU_CW_PC_MASK   (3u << FPU_CW_PC_SHIFT)
#define FPU_CW_RC_SHIFT  10
#define FPU_CW_RC_MASK   (3u << FPU_CW_RC_SHIFT)
#define FPU_CW_IC        (1u << 12) /* infinity control: ignored by the 387 */
#define FPU_CW_FINIT     0x037Fu

enum fpu_precision { FPU_PC_SINGLE = 0, FPU_PC_RESERVED = 1, FPU_PC_DOUBLE = 2, FPU_PC_EXTENDED = 3 };
enum fpu_rounding  { FPU_RC_NEAREST = 0, FPU_RC_DOWN = 1, FPU_RC_UP = 2, FPU_RC_ZERO = 3 };

/* Status word. */
#define FPU_SW_IE        (1u << 0)
#define FPU_SW_DE        (1u << 1)
#define FPU_SW_ZE        (1u << 2)
#define FPU_SW_OE        (1u << 3)
#define FPU_SW_UE        (1u << 4)
#define FPU_SW_PE        (1u << 5)
#define FPU_SW_SF        (1u << 6)
#define FPU_SW_ES        (1u << 7)
#define FPU_SW_C0        (1u << 8)
#define FPU_SW_C1        (1u << 9)
#define FPU_SW_C2        (1u << 10)
#define FPU_SW_TOP_SHIFT 11
#define FPU_SW_TOP_MASK  (7u << FPU_SW_TOP_SHIFT)
#define FPU_SW_C3        (1u << 14)
#define FPU_SW_B         (1u << 15)

/* Tag word values, two bits per register. */
enum fpu_tag { FPU_TAG_VALID = 0, FPU_TAG_ZERO = 1, FPU_TAG_SPECIAL = 2, FPU_TAG_EMPTY = 3 };
#define FPU_TW_ALL_EMPTY 0xFFFFu
#define FPU_TW_RESET     0x5555u /* power-up value (all zero) */

typedef struct x87_state {
    FP80 st[8];      // physical registers R0-R7; ST(i) = R[(TOP + i) & 7]
    u16 control;
    u16 status;
    u16 tag;
    u32 fip;                // last instruction pointer (offset)
    u16 fcs;                // last instruction CS selector
    u32 fdp;                // last data operand offset
    u16 fds;                // last data operand selector
    u16 last_opcode;        // 11 bits
    bool error_pending;     // unmasked exception awaiting the next ESC/WAIT -> #MF
} X87State;

/* Memory image formats for FSTENV/FLDENV/FNSAVE/FRSTOR. */
enum fpu_env_format {
    FPU_ENV_REAL16 = 0,   // 14-byte env
    FPU_ENV_REAL32,       // 28-byte env
    FPU_ENV_PROT16,       // 14-byte env
    FPU_ENV_PROT32        // 28-byte env; + 80 bytes of registers = 108-byte FNSAVE image used by ICS-OS
};
#define FPU_ENV16_SIZE   14
#define FPU_ENV32_SIZE   28
#define FPU_SAVE16_SIZE  94
#define FPU_SAVE32_SIZE  108

typedef struct cpu CPU;
typedef struct x86_insn X86Insn;

void fpu_reset(X87State *fpu);          /* power-up values */
void fpu_finit(X87State *fpu);          /* FNINIT: CW=037Fh SW=0 TW=FFFFh pointers=0 */
/* EM/TS/MP arbitration before an ESC or WAIT; raises #NM when required. */
void fpu_check_availability(CPU *cpu, bool is_wait);
/* Report a pending unmasked numeric error as #MF (or via the 387 ERROR# path) before executing the next ESC/WAIT. */
void fpu_check_pending_error(CPU *cpu);
/* Dispatch an ESC opcode D8-DF with its ModR/M byte. */
void fpu_exec_esc(CPU *cpu, X86Insn *insn);
enum fpu_env_format fpu_env_format_for(const CPU *cpu, u8 opsize);
void fpu_store_env(CPU *cpu, u8 seg, u32 offset, enum fpu_env_format fmt);
void fpu_load_env(CPU *cpu, u8 seg, u32 offset, enum fpu_env_format fmt);
void fpu_save_state(CPU *cpu, u8 seg, u32 offset, enum fpu_env_format fmt);    /* FNSAVE then FNINIT */
void fpu_restore_state(CPU *cpu, u8 seg, u32 offset, enum fpu_env_format fmt); /* FRSTOR */
u8 fpu_top(const X87State *fpu);
void fpu_set_top(X87State *fpu, u8 top);
enum fpu_tag fpu_tag_of(const FP80 *value);
void fpu_set_tag(X87State *fpu, u8 phys_reg, enum fpu_tag tag);
/* Conversions between memory operand formats and fp80. */
FP80 fpu_from_f32(u32 bits);
FP80 fpu_from_f64(u64 bits);
FP80 fpu_from_i16(s16 v);
FP80 fpu_from_i32(s32 v);
FP80 fpu_from_i64(s64 v);
FP80 fpu_from_bcd80(const u8 bcd[10]);
u32 fpu_to_f32(CPU *cpu, FP80 v);
u64 fpu_to_f64(CPU *cpu, FP80 v);

#endif /* open386_CPU_FPU_H */
