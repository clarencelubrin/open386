// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Executor *********************************************
 * @file exec.h
 * @author Lubrin, Clarence, U.
 * @details Opcode tables and instruction handler declarations.
 *
 * Handlers are grouped by instruction class (one exec_*.c file each). Operand-form codes use the
 * manual's own abbreviations.
 */
#ifndef open386_CPU_EXEC_H
#define open386_CPU_EXEC_H

#include "types.h"
#include "cpu/decode.h"
#include "cpu/features.h"

typedef struct cpu CPU;

typedef void (*insn_handler)(CPU *cpu, X86Insn *insn);

enum opcode_flags {
    OPF_MODRM          = 1u << 0,  // a ModR/M byte follows
    OPF_GROUP          = 1u << 1,  // ModR/M.reg selects the entry in opcode_groups[]
    OPF_PRIVILEGED     = 1u << 2,  // CPL must be 0
    OPF_IOPL_SENSITIVE = 1u << 3,  // CLI/STI: requires cpl <= iopl, port I/O goes through prot_check_io
    OPF_LOCKABLE       = 1u << 4,  // LOCK prefix legal with a memory destination
    OPF_STRING         = 1u << 5,  // REP prefixes apply
    OPF_FPU_ESC        = 1u << 6,  // D8-DF escape: route to fpu_exec_esc()
    OPF_INVALID        = 1u << 7,  // #UD
    OPF_MEM_ONLY       = 1u << 8,  // ModR/M must address memory (M, Mp, Ma forms) else #UD
    OPF_REAL_UD        = 1u << 9,  // #UD in real mode: VERR VERW LAR LSL LTR STR LLDT SLDT
    OPF_V86_SENSITIVE  = 1u << 10, // sensitive in V86 mode
    OPF_ALIAS          = 1u << 11, // reserved encoding that aliases another instruction
    OPF_PREFIX         = 1u << 12  // byte is a prefix, consumed by the decoder
};

/* Operand specifiers: addressing-method letter + operand-type letter. */
enum operand_spec {
    OPS_NONE = 0,
    OPS_Eb, OPS_Ev, OPS_Ew, OPS_Ed,         // ModR/M r/m: reg or mem
    OPS_Gb, OPS_Gv, OPS_Gw,                 // ModR/M reg field
    OPS_Ib, OPS_Iv, OPS_Iw, OPS_Ibs,        // immediates (Ibs = sign-extended byte)
    OPS_Jb, OPS_Jv,                         // relative offsets
    OPS_Ap,                                 // far pointer immediate
    OPS_Ob, OPS_Ov,                         // moffs
    OPS_M,  OPS_Ma, OPS_Mp, OPS_Ms, OPS_Mq, // memory-only forms (LEA, BOUND, LxS, LGDT/LIDT, x87)
    OPS_Sw,                                 // segment register in reg field
    OPS_Cd, OPS_Dd, OPS_Td,                 // control/debug/test register in reg field
    OPS_Rd,                                 // general register in r/m (mod must be 11)
    OPS_Xb, OPS_Xv,                         // DS:[E]SI string source
    OPS_Yb, OPS_Yv,                         // ES:[E]DI string destination
    OPS_Zb, OPS_Zv,                         // register encoded in opcode bits 2:0
    OPS_AL, OPS_eAX, OPS_DX, OPS_CL, OPS_1, // fixed operands
    OPS_ES, OPS_CS, OPS_SS, OPS_DS, OPS_FS, OPS_GS,
    OPS_COUNT
};
enum operand_addr {
    OPG_A,  // direct address
    OPG_C,  // reg field of modr/m byte selects control register
    OPG_D,  // reg field of mod/rm byte selects a debug register
    OPG_E,  // modr/m follows the opcode and specifies the operand
    OPG_F,  // flags register
    OPG_G,  // reg field of the modr/m byte selects a general register
    OPG_I,  // immediate data
    OPG_J,  // instruction contains relative offset to be added to the instruction pointer
    OPG_M,  // modr/m may refer only to memory
    OPG_O,  // instruction has no modr/m byte. offset of the operand is coded as word or dword
    OPG_R,  // mod filed of modr/m byte may refer only to general register
    OPG_S,  // reg field of modr/m byte selects a segment register
    OPG_T,  // reg field of modr/m byte selects a test register
    OPG_X,  // memory addressed by DS:SI
    OPG_Y,  // memory addressed by ES:DI
    OPG_Z,
    OPG_REG,    // register literal
    OPG_SEG,    // segment 
    OPG_NONE
};
enum opcode_group {
    GRP1_80 = 0, GRP1_81, GRP1_82, GRP1_83,              // ADD OR ADC SBB AND SUB XOR CMP
    GRP2_C0, GRP2_C1, GRP2_D0, GRP2_D1, GRP2_D2, GRP2_D3, // ROL ROR RCL RCR SHL SHR (SAL alias) SAR
    GRP3_F6, GRP3_F7,                                     // TEST (/1 alias) NOT NEG MUL IMUL DIV IDIV
    GRP4_FE,                                              // INC DEC
    GRP5_FF,                                              // INC DEC CALL CALLF JMP JMPF PUSH
    GRP6_0F00,                                            // SLDT STR LLDT LTR VERR VERW
    GRP7_0F01,                                            // SGDT SIDT LGDT LIDT SMSW LMSW (INVLPG gated)
    GRP8_0FBA,                                            // BT BTS BTR BTC with imm8
    OPCODE_GROUP_COUNT
};

typedef struct opcode_entry {
    const char  *mnemonic;
    insn_handler handler;
    u16  flags;               // enum opcode_flags
    u8   operands[3];         // enum operand_spec
    u8   clocks;              // base clock count, "Clocks" column; 0 = n/a
    u8   required_feature;    // enum cpu_feature, CPUF_NONE if part of the 386 base
    u8   group;               // enum opcode_group when OPF_GROUP
} OpcodeEntry;

/* Populated by exec_tables_init() from the opcode-map transcription (see tools/README.md). */
extern OpcodeEntry opcode_table_1byte[256];
extern OpcodeEntry opcode_table_2byte[256];
extern OpcodeEntry opcode_groups[OPCODE_GROUP_COUNT][8];

void exec_tables_init(void);
void exec_instruction(CPU *cpu, X86Insn *insn);
/* Common checks performed before a handler runs: feature gate, privilege, IOPL, LOCK legality, mode. */
void exec_precheck(CPU *cpu, const X86Insn *insn);

/* Operand access helpers shared by all handlers. */
u32 exec_read_operand(CPU *cpu, const X86Insn *insn, const Operand *op);
void exec_write_operand(CPU *cpu, const X86Insn *insn, const Operand *op, u32 value);
u32 exec_sign_extend(u32 value, u8 from_size, u8 to_size);
u32 exec_size_mask(u8 size);

/* ---- exec_data.c — data movement ---- */
void op_mov(CPU *, X86Insn *);
void op_mov_sreg(CPU *, X86Insn *);   /* MOV Sreg,r/m16 / MOV r/m16,Sreg */
void op_mov_moffs(CPU *, X86Insn *);  /* A0-A3 */
void op_xchg(CPU *, X86Insn *);
void op_push(CPU *, X86Insn *);
void op_push_imm(CPU *, X86Insn *);
void op_push_sreg(CPU *, X86Insn *);
void op_pop(CPU *, X86Insn *);
void op_pop_sreg(CPU *, X86Insn *);
void op_pusha(CPU *, X86Insn *);
void op_popa(CPU *, X86Insn *);
void op_movsx(CPU *, X86Insn *);
void op_movzx(CPU *, X86Insn *);
void op_cbw_cwde(CPU *, X86Insn *);
void op_cwd_cdq(CPU *, X86Insn *);
void op_lea(CPU *, X86Insn *);
void op_xlat(CPU *, X86Insn *);

/* ---- exec_arith.c — binary arithmetic ---- */
void op_add(CPU *, X86Insn *);
void op_adc(CPU *, X86Insn *);
void op_sub(CPU *, X86Insn *);
void op_sbb(CPU *, X86Insn *);
void op_cmp(CPU *, X86Insn *);
void op_inc(CPU *, X86Insn *);
void op_dec(CPU *, X86Insn *);
void op_neg(CPU *, X86Insn *);
void op_mul(CPU *, X86Insn *);
void op_imul(CPU *, X86Insn *);       /* one-, two- and three-operand forms */
void op_div(CPU *, X86Insn *);        /* #DE on /0 or overflow */
void op_idiv(CPU *, X86Insn *);       /* 80h/8000h quotient OK on 386 */

/* ---- exec_decimal.c — BCD ---- */
void op_daa(CPU *, X86Insn *);
void op_das(CPU *, X86Insn *);
void op_aaa(CPU *, X86Insn *);
void op_aas(CPU *, X86Insn *);
void op_aam(CPU *, X86Insn *);        /* imm8 base, #DE when 0 */
void op_aad(CPU *, X86Insn *);

/* ---- exec_logic.c — logical, bit, shift, rotate, SETcc, TEST ---- */
void op_and(CPU *, X86Insn *);
void op_or(CPU *, X86Insn *);
void op_xor(CPU *, X86Insn *);
void op_not(CPU *, X86Insn *);
void op_test(CPU *, X86Insn *);
void op_bt(CPU *, X86Insn *);
void op_bts(CPU *, X86Insn *);
void op_btr(CPU *, X86Insn *);
void op_btc(CPU *, X86Insn *);
void op_bsf(CPU *, X86Insn *);
void op_bsr(CPU *, X86Insn *);
void op_shl(CPU *, X86Insn *);        /* SAL/SHL; count masked to 5 bits */
void op_shr(CPU *, X86Insn *);
void op_sar(CPU *, X86Insn *);
void op_rol(CPU *, X86Insn *);
void op_ror(CPU *, X86Insn *);
void op_rcl(CPU *, X86Insn *);
void op_rcr(CPU *, X86Insn *);
void op_shld(CPU *, X86Insn *);
void op_shrd(CPU *, X86Insn *);
void op_setcc(CPU *, X86Insn *);

/* ---- exec_control.c — control transfer ---- */
void op_jmp_rel(CPU *, X86Insn *);
void op_jmp_rm(CPU *, X86Insn *);     /* JMP r/m (near indirect) */
void op_jmp_far(CPU *, X86Insn *);    /* ptr16:32 / m16:32; may enter a gate or task */
void op_jcc(CPU *, X86Insn *);        /* incl. JCXZ/JECXZ */
void op_call_rel(CPU *, X86Insn *);
void op_call_rm(CPU *, X86Insn *);
void op_call_far(CPU *, X86Insn *);
void op_ret_near(CPU *, X86Insn *);
void op_ret_far(CPU *, X86Insn *);
void op_loop(CPU *, X86Insn *);       /* LOOP/LOOPE/LOOPNE */
void op_int_n(CPU *, X86Insn *);
void op_int3(CPU *, X86Insn *);       /* one-byte CCh */
void op_into(CPU *, X86Insn *);
void op_iret(CPU *, X86Insn *);
void op_bound(CPU *, X86Insn *);      /* -> #BR */

/* ---- exec_string.c — string operations ---- */
void op_movs(CPU *, X86Insn *);
void op_cmps(CPU *, X86Insn *);
void op_scas(CPU *, X86Insn *);
void op_lods(CPU *, X86Insn *);
void op_stos(CPU *, X86Insn *);
void op_ins(CPU *, X86Insn *);
void op_outs(CPU *, X86Insn *);

/* ---- exec_hll.c — block-structured language support ---- */
void op_enter(CPU *, X86Insn *);
void op_leave(CPU *, X86Insn *);

/* ---- exec_flags.c — flag control ---- */
void op_clc(CPU *, X86Insn *);
void op_stc(CPU *, X86Insn *);
void op_cmc(CPU *, X86Insn *);
void op_cld(CPU *, X86Insn *);
void op_std(CPU *, X86Insn *);
void op_cli(CPU *, X86Insn *);        /* IOPL-sensitive */
void op_sti(CPU *, X86Insn *);        /* one-instruction shadow */
void op_lahf(CPU *, X86Insn *);
void op_sahf(CPU *, X86Insn *);
void op_pushf(CPU *, X86Insn *);
void op_popf(CPU *, X86Insn *);

/* ---- exec_segment.c — segment register instructions ---- */
void op_lxs(CPU *, X86Insn *);        /* LDS/LES/LFS/LGS/LSS */

/* ---- exec_system.c — system instructions ---- */
void op_lgdt(CPU *, X86Insn *);
void op_lidt(CPU *, X86Insn *);
void op_sgdt(CPU *, X86Insn *);
void op_sidt(CPU *, X86Insn *);
void op_lldt(CPU *, X86Insn *);
void op_sldt(CPU *, X86Insn *);
void op_ltr(CPU *, X86Insn *);
void op_str(CPU *, X86Insn *);
void op_lmsw(CPU *, X86Insn *);
void op_smsw(CPU *, X86Insn *);
void op_clts(CPU *, X86Insn *);
void op_mov_cr(CPU *, X86Insn *);
void op_mov_dr(CPU *, X86Insn *);
void op_mov_tr(CPU *, X86Insn *);     /* gated CPUF_TEST_REGS */
void op_lar(CPU *, X86Insn *);
void op_lsl(CPU *, X86Insn *);
void op_verr(CPU *, X86Insn *);
void op_verw(CPU *, X86Insn *);
void op_arpl(CPU *, X86Insn *);
void op_hlt(CPU *, X86Insn *);
void op_in(CPU *, X86Insn *);
void op_out(CPU *, X86Insn *);

/* ---- exec_misc.c ---- */
void op_nop(CPU *, X86Insn *);
void op_wait(CPU *, X86Insn *);
void op_undefined(CPU *, X86Insn *);  /* #UD */

/* ---- exec_fpu.c — ESC dispatch ---- */
void op_esc(CPU *, X86Insn *);

/* ---- IA-32 extensions (gated) ---- */
void op_cpuid(CPU *, X86Insn *);      /* CPUF_CPUID */
void op_invlpg(CPU *, X86Insn *);     /* CPUF_486_INSNS */
void op_wbinvd(CPU *, X86Insn *);     /* CPUF_486_INSNS */
void op_invd(CPU *, X86Insn *);       /* CPUF_486_INSNS */
void op_bswap(CPU *, X86Insn *);      /* CPUF_486_INSNS */
void op_cmpxchg(CPU *, X86Insn *);    /* CPUF_486_INSNS */
void op_xadd(CPU *, X86Insn *);       /* CPUF_486_INSNS */
void op_rdtsc(CPU *, X86Insn *);      /* CPUF_TSC */
void op_rdmsr(CPU *, X86Insn *);      /* CPUF_MSR */
void op_wrmsr(CPU *, X86Insn *);      /* CPUF_MSR */
void op_cmpxchg8b(CPU *, X86Insn *);  /* CPUF_CX8 */
void op_cmovcc(CPU *, X86Insn *);     /* CPUF_CMOV */

#endif /* open386_CPU_EXEC_H */
