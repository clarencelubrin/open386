// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Opcode Table *********************************************
 * @file opcode_table.c
 * @author Lubrin, Clarence, U.
 * @details Opcode tables.
 *          To be generated from a line-by-line transcription of the 80386 manual's opcode map, cross-checked
 *          against the SDM opcode maps.
 */
#include "cpu/exec.h"

OpcodeEntry opcode_table_1byte[256];
OpcodeEntry opcode_table_2byte[256];
OpcodeEntry opcode_groups[OPCODE_GROUP_COUNT][8];

static const OpcodeEntry INVALID_OPCODE_ENTRY = {
    .mnemonic = "<BAD>",
    .handler = op_undefined,
    .flags = OPF_INVALID,
    .operands = {OPS_NONE, OPS_NONE, OPS_NONE},
    .required_feature = CPUF_NONE
};
/* Fills one entry. Unused operand slots are OPS_NONE. */
static void set_opcode_entry(OpcodeEntry *table, u32 index, const char *mnemonic, insn_handler handler,
                             u16 flags, u8 op0, u8 op1, u8 op2) {
    table[index] = (OpcodeEntry) {
        .mnemonic = mnemonic,
        .handler = handler,
        .flags = flags,
        .operands = {op0, op1, op2},
        .clocks = 0,
        .required_feature = CPUF_NONE
    };
}
/* Fills a group parent ModR/M.reg picks the real entry from opcode_groups[group][]. */
static void set_group_parent(OpcodeEntry *table, u32 index, const char *mnemonic, u8 group) {
    set_opcode_entry(table, index, mnemonic, NULL, OPF_MODRM | OPF_GROUP, OPS_NONE, OPS_NONE, OPS_NONE);
    table[index].group = group;
}
static const char *const alu_name[8] = {"ADD", "OR", "ADC", "SBB", "AND", "SUB", "XOR", "CMP"};
static const insn_handler alu_handler[8] = {op_add, op_or, op_adc, op_sbb, op_and, op_sub, op_xor, op_cmp};

static const char *const jcc_name[16] = {
    "JO", "JNO", "JB", "JNB", "JZ", "JNZ", "JBE", "JNBE",
    "JS", "JNS", "JP", "JNP", "JL", "JNL", "JLE", "JNLE"
};
/* Shorthands for the one-byte map. */
#define SET1(index, mnemonic, handler, flags, op0, op1, op2) \
    set_opcode_entry(opcode_table_1byte, (index), (mnemonic), (handler), (flags), (op0), (op1), (op2))

static void init_opcode_table_1byte(void) {
    // 00-3D eight ALU ops, six operand forms each
    static const u8 alu_base[8] = {0x00, 0x08, 0x10, 0x18, 0x20, 0x28, 0x30, 0x38};
    static const u8 alu_ops[6][2] = {
        {OPS_Eb,  OPS_Gb},
        {OPS_Ev,  OPS_Gv},
        {OPS_Gb,  OPS_Eb},
        {OPS_Gv,  OPS_Ev},
        {OPS_AL,  OPS_Ib},
        {OPS_eAX, OPS_Iv},
    };
    for(int i = 0; i < 8; i++) {
        for(int j = 0; j < 6; j++) {
            u16 flags = 0;
            // The first four forms have a ModR/M byte.
            if(j < 4) flags |= OPF_MODRM;
            // LOCK is legal when the destination is r/m (Eb,Gb and Ev,Gv), except for CMP which does not write.
            if(j < 2 && alu_handler[i] != op_cmp) flags |= OPF_LOCKABLE;
            SET1(alu_base[i] + j, alu_name[i], alu_handler[i], flags, alu_ops[j][0], alu_ops[j][1], OPS_NONE);
        }
    }

    // 06 0E 16 1E PUSH ES/CS/SS/DS
    // 07 -- 17 1F POP  ES/--/SS/DS 
    // (0F is the two-byte escape, not POP CS)
    SET1(0x06, "PUSH", op_push_sreg, 0, OPS_ES, OPS_NONE, OPS_NONE);
    SET1(0x0E, "PUSH", op_push_sreg, 0, OPS_CS, OPS_NONE, OPS_NONE);
    SET1(0x16, "PUSH", op_push_sreg, 0, OPS_SS, OPS_NONE, OPS_NONE);
    SET1(0x1E, "PUSH", op_push_sreg, 0, OPS_DS, OPS_NONE, OPS_NONE);
    SET1(0x07, "POP",  op_pop_sreg,  0, OPS_ES, OPS_NONE, OPS_NONE);
    SET1(0x17, "POP",  op_pop_sreg,  0, OPS_SS, OPS_NONE, OPS_NONE);
    SET1(0x1F, "POP",  op_pop_sreg,  0, OPS_DS, OPS_NONE, OPS_NONE);

    // Prefix bytes consumed by decode_instruction before the lookup
    // listed for the disassembler
    SET1(0x26, "ES:",    NULL, OPF_PREFIX, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0x2E, "CS:",    NULL, OPF_PREFIX, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0x36, "SS:",    NULL, OPF_PREFIX, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0x3E, "DS:",    NULL, OPF_PREFIX, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0x64, "FS:",    NULL, OPF_PREFIX, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0x65, "GS:",    NULL, OPF_PREFIX, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0x66, "OPSIZE", NULL, OPF_PREFIX, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0x67, "ADSIZE", NULL, OPF_PREFIX, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0xF0, "LOCK",   NULL, OPF_PREFIX, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0xF2, "REPNE",  NULL, OPF_PREFIX, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0xF3, "REP",    NULL, OPF_PREFIX, OPS_NONE, OPS_NONE, OPS_NONE);

    // 27 2F 37 3F DAA DAS AAA AAS
    SET1(0x27, "DAA", op_daa, 0, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0x2F, "DAS", op_das, 0, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0x37, "AAA", op_aaa, 0, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0x3F, "AAS", op_aas, 0, OPS_NONE, OPS_NONE, OPS_NONE);

    // 40-5F INC / DEC / PUSH / POP with the register in opcode bits 2:0
    for(int r = 0; r < 8; r++) {
        SET1(0x40 + r, "INC",  op_inc,  0, OPS_Zv, OPS_NONE, OPS_NONE);
        SET1(0x48 + r, "DEC",  op_dec,  0, OPS_Zv, OPS_NONE, OPS_NONE);
        SET1(0x50 + r, "PUSH", op_push, 0, OPS_Zv, OPS_NONE, OPS_NONE);
        SET1(0x58 + r, "POP",  op_pop,  0, OPS_Zv, OPS_NONE, OPS_NONE);
    }

    // 60-6F
    SET1(0x60, "PUSHA", op_pusha, 0, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0x61, "POPA",  op_popa,  0, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0x62, "BOUND", op_bound, OPF_MODRM | OPF_MEM_ONLY, OPS_Gv, OPS_Ma, OPS_NONE);
    SET1(0x63, "ARPL",  op_arpl,  OPF_MODRM | OPF_REAL_UD,  OPS_Ew, OPS_Gw, OPS_NONE);
    SET1(0x68, "PUSH",  op_push_imm, 0, OPS_Iv,  OPS_NONE, OPS_NONE);
    SET1(0x69, "IMUL",  op_imul, OPF_MODRM, OPS_Gv, OPS_Ev, OPS_Iv);
    SET1(0x6A, "PUSH",  op_push_imm, 0, OPS_Ibs, OPS_NONE, OPS_NONE);
    SET1(0x6B, "IMUL",  op_imul, OPF_MODRM, OPS_Gv, OPS_Ev, OPS_Ibs);
    SET1(0x6C, "INS",   op_ins,  OPF_STRING | OPF_IOPL_SENSITIVE, OPS_Yb, OPS_DX, OPS_NONE);
    SET1(0x6D, "INS",   op_ins,  OPF_STRING | OPF_IOPL_SENSITIVE, OPS_Yv, OPS_DX, OPS_NONE);
    SET1(0x6E, "OUTS",  op_outs, OPF_STRING | OPF_IOPL_SENSITIVE, OPS_DX, OPS_Xb, OPS_NONE);
    SET1(0x6F, "OUTS",  op_outs, OPF_STRING | OPF_IOPL_SENSITIVE, OPS_DX, OPS_Xv, OPS_NONE);

    // 70-7F Jcc rel8
    // the condition is opcode bits 3:0
    for(int cc = 0; cc < 16; cc++)
        SET1(0x70 + cc, jcc_name[cc], op_jcc, 0, OPS_Jb, OPS_NONE, OPS_NONE);

    // 80-83 group 1 (82 is the reserved alias of 80)
    set_group_parent(opcode_table_1byte, 0x80, "GRP1", GRP1_80);
    set_group_parent(opcode_table_1byte, 0x81, "GRP1", GRP1_81);
    set_group_parent(opcode_table_1byte, 0x82, "GRP1", GRP1_82);
    opcode_table_1byte[0x82].flags |= OPF_ALIAS;
    set_group_parent(opcode_table_1byte, 0x83, "GRP1", GRP1_83);

    // 84-8F
    SET1(0x84, "TEST", op_test, OPF_MODRM, OPS_Eb, OPS_Gb, OPS_NONE);
    SET1(0x85, "TEST", op_test, OPF_MODRM, OPS_Ev, OPS_Gv, OPS_NONE);
    SET1(0x86, "XCHG", op_xchg, OPF_MODRM | OPF_LOCKABLE, OPS_Eb, OPS_Gb, OPS_NONE);
    SET1(0x87, "XCHG", op_xchg, OPF_MODRM | OPF_LOCKABLE, OPS_Ev, OPS_Gv, OPS_NONE);
    SET1(0x88, "MOV",  op_mov,  OPF_MODRM, OPS_Eb, OPS_Gb, OPS_NONE);
    SET1(0x89, "MOV",  op_mov,  OPF_MODRM, OPS_Ev, OPS_Gv, OPS_NONE);
    SET1(0x8A, "MOV",  op_mov,  OPF_MODRM, OPS_Gb, OPS_Eb, OPS_NONE);
    SET1(0x8B, "MOV",  op_mov,  OPF_MODRM, OPS_Gv, OPS_Ev, OPS_NONE);
    SET1(0x8C, "MOV",  op_mov_sreg, OPF_MODRM, OPS_Ew, OPS_Sw, OPS_NONE);
    SET1(0x8D, "LEA",  op_lea,  OPF_MODRM | OPF_MEM_ONLY, OPS_Gv, OPS_M, OPS_NONE);
    SET1(0x8E, "MOV",  op_mov_sreg, OPF_MODRM, OPS_Sw, OPS_Ew, OPS_NONE);
    SET1(0x8F, "POP",  op_pop,  OPF_MODRM, OPS_Ev, OPS_NONE, OPS_NONE);

    // 90-97 NOP, then XCHG reg, eAX
    SET1(0x90, "NOP", op_nop, 0, OPS_NONE, OPS_NONE, OPS_NONE);
    for(int r = 1; r < 8; r++)
        SET1(0x90 + r, "XCHG", op_xchg, 0, OPS_Zv, OPS_eAX, OPS_NONE);

    // 98-9F
    SET1(0x98, "CBW",   op_cbw_cwde, 0, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0x99, "CWD",   op_cwd_cdq,  0, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0x9A, "CALL",  op_call_far, 0, OPS_Ap, OPS_NONE, OPS_NONE);
    SET1(0x9B, "WAIT",  op_wait,     0, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0x9C, "PUSHF", op_pushf, OPF_V86_SENSITIVE, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0x9D, "POPF",  op_popf,  OPF_V86_SENSITIVE, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0x9E, "SAHF",  op_sahf,     0, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0x9F, "LAHF",  op_lahf,     0, OPS_NONE, OPS_NONE, OPS_NONE);

    // A0-A3 MOV between AL/eAX and a direct memory offset
    SET1(0xA0, "MOV", op_mov_moffs, 0, OPS_AL,  OPS_Ob,  OPS_NONE);
    SET1(0xA1, "MOV", op_mov_moffs, 0, OPS_eAX, OPS_Ov,  OPS_NONE);
    SET1(0xA2, "MOV", op_mov_moffs, 0, OPS_Ob,  OPS_AL,  OPS_NONE);
    SET1(0xA3, "MOV", op_mov_moffs, 0, OPS_Ov,  OPS_eAX, OPS_NONE);

    // A4-AF string operations and TEST accumulator,imm
    SET1(0xA4, "MOVS", op_movs, OPF_STRING, OPS_Yb,  OPS_Xb,  OPS_NONE);
    SET1(0xA5, "MOVS", op_movs, OPF_STRING, OPS_Yv,  OPS_Xv,  OPS_NONE);
    SET1(0xA6, "CMPS", op_cmps, OPF_STRING, OPS_Xb,  OPS_Yb,  OPS_NONE);
    SET1(0xA7, "CMPS", op_cmps, OPF_STRING, OPS_Xv,  OPS_Yv,  OPS_NONE);
    SET1(0xA8, "TEST", op_test, 0,          OPS_AL,  OPS_Ib,  OPS_NONE);
    SET1(0xA9, "TEST", op_test, 0,          OPS_eAX, OPS_Iv,  OPS_NONE);
    SET1(0xAA, "STOS", op_stos, OPF_STRING, OPS_Yb,  OPS_AL,  OPS_NONE);
    SET1(0xAB, "STOS", op_stos, OPF_STRING, OPS_Yv,  OPS_eAX, OPS_NONE);
    SET1(0xAC, "LODS", op_lods, OPF_STRING, OPS_AL,  OPS_Xb,  OPS_NONE);
    SET1(0xAD, "LODS", op_lods, OPF_STRING, OPS_eAX, OPS_Xv,  OPS_NONE);
    SET1(0xAE, "SCAS", op_scas, OPF_STRING, OPS_AL,  OPS_Yb,  OPS_NONE);
    SET1(0xAF, "SCAS", op_scas, OPF_STRING, OPS_eAX, OPS_Yv,  OPS_NONE);

    // B0-BF MOV reg,imm with the register in opcode bits 2:0
    for(int r = 0; r < 8; r++) {
        SET1(0xB0 + r, "MOV", op_mov, 0, OPS_Zb, OPS_Ib, OPS_NONE);
        SET1(0xB8 + r, "MOV", op_mov, 0, OPS_Zv, OPS_Iv, OPS_NONE);
    }

    // C0-CF
    set_group_parent(opcode_table_1byte, 0xC0, "GRP2", GRP2_C0);
    set_group_parent(opcode_table_1byte, 0xC1, "GRP2", GRP2_C1);
    SET1(0xC2, "RET",   op_ret_near, 0, OPS_Iw, OPS_NONE, OPS_NONE);
    SET1(0xC3, "RET",   op_ret_near, 0, OPS_NONE,   OPS_NONE, OPS_NONE);
    SET1(0xC4, "LES",   op_lxs, OPF_MODRM | OPF_MEM_ONLY, OPS_Gv, OPS_Mp, OPS_NONE);
    SET1(0xC5, "LDS",   op_lxs, OPF_MODRM | OPF_MEM_ONLY, OPS_Gv, OPS_Mp, OPS_NONE);
    SET1(0xC6, "MOV",   op_mov, OPF_MODRM, OPS_Eb, OPS_Ib, OPS_NONE);
    SET1(0xC7, "MOV",   op_mov, OPF_MODRM, OPS_Ev, OPS_Iv, OPS_NONE);
    SET1(0xC8, "ENTER", op_enter, 0, OPS_Iw, OPS_Ib, OPS_NONE);
    SET1(0xC9, "LEAVE", op_leave, 0, OPS_NONE,   OPS_NONE,   OPS_NONE);
    SET1(0xCA, "RETF",  op_ret_far, 0, OPS_Iw, OPS_NONE, OPS_NONE);
    SET1(0xCB, "RETF",  op_ret_far, 0, OPS_NONE,   OPS_NONE, OPS_NONE);
    SET1(0xCC, "INT3",  op_int3,  0, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0xCD, "INT",   op_int_n, OPF_V86_SENSITIVE, OPS_Ib, OPS_NONE, OPS_NONE);
    SET1(0xCE, "INTO",  op_into,  0, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0xCF, "IRET",  op_iret,  OPF_V86_SENSITIVE, OPS_NONE, OPS_NONE, OPS_NONE);

    // D0-DF
    set_group_parent(opcode_table_1byte, 0xD0, "GRP2", GRP2_D0);
    set_group_parent(opcode_table_1byte, 0xD1, "GRP2", GRP2_D1);
    set_group_parent(opcode_table_1byte, 0xD2, "GRP2", GRP2_D2);
    set_group_parent(opcode_table_1byte, 0xD3, "GRP2", GRP2_D3);
    SET1(0xD4, "AAM",  op_aam,  0, OPS_Ib, OPS_NONE, OPS_NONE);
    SET1(0xD5, "AAD",  op_aad,  0, OPS_Ib, OPS_NONE, OPS_NONE);
    // D6 is undefined on the 386 stays invalid.
    SET1(0xD7, "XLAT", op_xlat, 0, OPS_NONE, OPS_NONE, OPS_NONE);
    for(int i = 0; i < 8; i++)
        SET1(0xD8 + i, "ESC", op_esc, OPF_MODRM | OPF_FPU_ESC, OPS_NONE, OPS_NONE, OPS_NONE);

    // E0-EF
    SET1(0xE0, "LOOPNE", op_loop, 0, OPS_Jb, OPS_NONE, OPS_NONE);
    SET1(0xE1, "LOOPE",  op_loop, 0, OPS_Jb, OPS_NONE, OPS_NONE);
    SET1(0xE2, "LOOP",   op_loop, 0, OPS_Jb, OPS_NONE, OPS_NONE);
    SET1(0xE3, "JCXZ",   op_jcc,  0, OPS_Jb, OPS_NONE, OPS_NONE);   // op_jcc covers JCXZ/JECXZ (see exec.h)
    SET1(0xE4, "IN",     op_in,   OPF_IOPL_SENSITIVE, OPS_AL,  OPS_Ib,  OPS_NONE);
    SET1(0xE5, "IN",     op_in,   OPF_IOPL_SENSITIVE, OPS_eAX, OPS_Ib,  OPS_NONE);
    SET1(0xE6, "OUT",    op_out,  OPF_IOPL_SENSITIVE, OPS_Ib,  OPS_AL,  OPS_NONE);
    SET1(0xE7, "OUT",    op_out,  OPF_IOPL_SENSITIVE, OPS_Ib,  OPS_eAX, OPS_NONE);
    SET1(0xE8, "CALL",   op_call_rel, 0, OPS_Jv, OPS_NONE, OPS_NONE);
    SET1(0xE9, "JMP",    op_jmp_rel,  0, OPS_Jv, OPS_NONE, OPS_NONE);
    SET1(0xEA, "JMP",    op_jmp_far,  0, OPS_Ap, OPS_NONE, OPS_NONE);
    SET1(0xEB, "JMP",    op_jmp_rel,  0, OPS_Jb, OPS_NONE, OPS_NONE);
    SET1(0xEC, "IN",     op_in,   OPF_IOPL_SENSITIVE, OPS_AL,  OPS_DX,  OPS_NONE);
    SET1(0xED, "IN",     op_in,   OPF_IOPL_SENSITIVE, OPS_eAX, OPS_DX,  OPS_NONE);
    SET1(0xEE, "OUT",    op_out,  OPF_IOPL_SENSITIVE, OPS_DX,  OPS_AL,  OPS_NONE);
    SET1(0xEF, "OUT",    op_out,  OPF_IOPL_SENSITIVE, OPS_DX,  OPS_eAX, OPS_NONE);

    // F0-FF (F0 F2 F3 are prefixes, set above; F1 is undefined and stays invalid)
    SET1(0xF4, "HLT", op_hlt, OPF_PRIVILEGED, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0xF5, "CMC", op_cmc, 0, OPS_NONE, OPS_NONE, OPS_NONE);
    set_group_parent(opcode_table_1byte, 0xF6, "GRP3", GRP3_F6);
    set_group_parent(opcode_table_1byte, 0xF7, "GRP3", GRP3_F7);
    SET1(0xF8, "CLC", op_clc, 0, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0xF9, "STC", op_stc, 0, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0xFA, "CLI", op_cli, OPF_IOPL_SENSITIVE | OPF_V86_SENSITIVE, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0xFB, "STI", op_sti, OPF_IOPL_SENSITIVE | OPF_V86_SENSITIVE, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0xFC, "CLD", op_cld, 0, OPS_NONE, OPS_NONE, OPS_NONE);
    SET1(0xFD, "STD", op_std, 0, OPS_NONE, OPS_NONE, OPS_NONE);
    set_group_parent(opcode_table_1byte, 0xFE, "GRP4", GRP4_FE);
    set_group_parent(opcode_table_1byte, 0xFF, "GRP5", GRP5_FF);
}
#undef SET1
/* Shorthands for the two-byte map. */
#define SET2(index, mnemonic, handler, flags, op0, op1, op2) \
    set_opcode_entry(opcode_table_2byte, (index), (mnemonic), (handler), (flags), (op0), (op1), (op2))
/* Initialize opcode_table_2byte */
static void init_opcode_table_2byte(void) {
    set_group_parent(opcode_table_2byte, 0x00, "GRP6", GRP6_0F00);
    set_group_parent(opcode_table_2byte, 0x01, "GRP7", GRP7_0F01);

    SET2(0x02, "LAR", op_lar, OPF_MODRM | OPF_REAL_UD, OPS_Gv, OPS_Ew, OPS_NONE);
    SET2(0x03, "LSL", op_lsl, OPF_MODRM | OPF_REAL_UD, OPS_Gv, OPS_Ew, OPS_NONE);

    SET2(0x06, "CLTS", op_clts, OPF_PRIVILEGED, OPS_NONE, OPS_NONE, OPS_NONE);

    SET2(0x20, "MOV", op_mov_cr, OPF_MODRM | OPF_PRIVILEGED, OPS_Rd, OPS_Cd, OPS_NONE);
    SET2(0x21, "MOV", op_mov_dr, OPF_MODRM | OPF_PRIVILEGED, OPS_Rd, OPS_Dd, OPS_NONE);
    SET2(0x22, "MOV", op_mov_cr, OPF_MODRM | OPF_PRIVILEGED, OPS_Cd, OPS_Rd, OPS_NONE);
    SET2(0x23, "MOV", op_mov_dr, OPF_MODRM | OPF_PRIVILEGED, OPS_Dd, OPS_Rd, OPS_NONE);

    SET2(0x24, "MOV", op_mov_tr, OPF_MODRM | OPF_PRIVILEGED, OPS_Rd, OPS_Td, OPS_NONE);
    opcode_table_2byte[0x24].required_feature = CPUF_TEST_REGS;
    SET2(0x26, "MOV", op_mov_tr, OPF_MODRM | OPF_PRIVILEGED, OPS_Td, OPS_Rd, OPS_NONE);
    opcode_table_2byte[0x26].required_feature = CPUF_TEST_REGS;

    // 80-8F Jcc
    for(int r = 0; r < 16; r++)
        SET2(0x80 + r, jcc_name[r], op_jcc, 0, OPS_Jv, OPS_NONE, OPS_NONE);

    // 90-9F Byte set on condition (Eb)
    static const char *const scc_name[16] = {
        "SETO", "SETNO", "SETB", "SETNB", "SETZ", "SETNZ", "SETBE", "SETNBE",
        "SETS", "SETNS", "SETP", "SETNP", "SETL", "SETNL", "SETLE", "SETNLE"
    };
    for(int r = 0; r < 16; r++)
        SET2(0x90 + r, scc_name[r], op_setcc, OPF_MODRM, OPS_Eb, OPS_NONE, OPS_NONE);

    // A0 A1 PUSH/POP
    SET2(0xA0, "PUSH", op_push_sreg, 0, OPS_FS, OPS_NONE, OPS_NONE);
    SET2(0xA1, "POP", op_pop_sreg, 0, OPS_FS, OPS_NONE, OPS_NONE);

    // A8 A9 PUSH/POP
    SET2(0xA8, "PUSH", op_push_sreg, 0, OPS_GS, OPS_NONE, OPS_NONE);
    SET2(0xA9, "POP", op_pop_sreg, 0, OPS_GS, OPS_NONE, OPS_NONE);

    SET2(0xA3, "BT", op_bt, OPF_MODRM, OPS_Ev, OPS_Gv, OPS_NONE);
    SET2(0xAB, "BTS", op_bts, OPF_MODRM | OPF_LOCKABLE, OPS_Ev, OPS_Gv, OPS_NONE);
    SET2(0xB3, "BTR", op_btr, OPF_MODRM | OPF_LOCKABLE, OPS_Ev, OPS_Gv, OPS_NONE);
    SET2(0xBB, "BTC", op_btc, OPF_MODRM | OPF_LOCKABLE, OPS_Ev, OPS_Gv, OPS_NONE);

    // A4 A5 SHLD
    SET2(0xA4, "SHLD", op_shld, OPF_MODRM, OPS_Ev, OPS_Gv, OPS_Ib);
    SET2(0xA5, "SHLD", op_shld, OPF_MODRM, OPS_Ev, OPS_Gv, OPS_CL);

    // AC AD SHRD
    SET2(0xAC, "SHRD", op_shrd, OPF_MODRM, OPS_Ev, OPS_Gv, OPS_Ib);
    SET2(0xAD, "SHRD", op_shrd, OPF_MODRM, OPS_Ev, OPS_Gv, OPS_CL);

    // AF
    SET2(0xAF, "IMUL", op_imul, OPF_MODRM, OPS_Gv, OPS_Ev, OPS_NONE);

    // B2 B4 B5 LSS/LFS/LGS
    SET2(0xB2, "LSS", op_lxs, OPF_MODRM | OPF_MEM_ONLY, OPS_Gv, OPS_Mp, OPS_NONE);
    SET2(0xB4, "LFS", op_lxs, OPF_MODRM | OPF_MEM_ONLY, OPS_Gv, OPS_Mp, OPS_NONE);
    SET2(0xB5, "LGS", op_lxs, OPF_MODRM | OPF_MEM_ONLY, OPS_Gv, OPS_Mp, OPS_NONE);

    // B6 B7 MOVZX
    SET2(0xB6, "MOVZX", op_movzx, OPF_MODRM, OPS_Gv, OPS_Eb, OPS_NONE);
    SET2(0xB7, "MOVZX", op_movzx, OPF_MODRM, OPS_Gv, OPS_Ew, OPS_NONE);

    // BE BF MOVSX
    SET2(0xBE, "MOVSX", op_movsx, OPF_MODRM, OPS_Gv, OPS_Eb, OPS_NONE);
    SET2(0xBF, "MOVSX", op_movsx, OPF_MODRM, OPS_Gv, OPS_Ew, OPS_NONE);

    // BA
    set_group_parent(opcode_table_2byte, 0xBA, "GRP8", GRP8_0FBA);

    // BC BD BSF/BSR
    SET2(0xBC, "BSF", op_bsf, OPF_MODRM, OPS_Gv, OPS_Ev, OPS_NONE);
    SET2(0xBD, "BSR", op_bsr, OPF_MODRM, OPS_Gv, OPS_Ev, OPS_NONE);

}
#undef SET2
static void init_opcode_groups(void) {
    // Group 1 (80-83)
    // Rows /0–/7: ADD OR ADC SBB AND SUB XOR CMP
    for(int reg=0; reg<8; reg++) {
        u16 flags = OPF_MODRM;
        if(reg != 7) flags |= OPF_LOCKABLE; // Lockable unless CMP
        set_opcode_entry(opcode_groups[GRP1_80], reg, alu_name[reg], alu_handler[reg], flags, OPS_Eb, OPS_Ib, OPS_NONE);
        set_opcode_entry(opcode_groups[GRP1_81], reg, alu_name[reg], alu_handler[reg], flags, OPS_Ev, OPS_Iv, OPS_NONE);
        set_opcode_entry(opcode_groups[GRP1_83], reg, alu_name[reg], alu_handler[reg], flags, OPS_Ev, OPS_Ibs, OPS_NONE);
        flags |= OPF_ALIAS;
        set_opcode_entry(opcode_groups[GRP1_82], reg, alu_name[reg], alu_handler[reg], flags, OPS_Eb, OPS_Ib, OPS_NONE);
    }
    // Group 2 (C0 C1 D0 D1 D2 D3)
    // Rows /0–/7: ROL ROR RCL RCR SHL SHR SHL SAR
    // Row /6 is undocumented SAL alias
    static const char *const sal_name[8] = {"ROL", "ROR", "RCL", "RCR", "SHL", "SHR", "SHL", "SAR"};
    static const insn_handler sal_handler[8] = {op_rol, op_ror, op_rcl, op_rcr, op_shl, op_shr, op_shl, op_sar};
    static const enum opcode_group sal_opc_group[6] = {GRP2_C0, GRP2_C1, GRP2_D0, GRP2_D1, GRP2_D2, GRP2_D3};
    static const enum operand_spec sal_op_spec[6][2] = {
        {OPS_Eb, OPS_Ib},
        {OPS_Ev, OPS_Ib},
        {OPS_Eb, OPS_1},
        {OPS_Ev, OPS_1},
        {OPS_Eb, OPS_CL},
        {OPS_Ev, OPS_CL},
    };
    for(int row=0; row<8; row++) {
        u16 flag = OPF_MODRM;
        if(row==6) flag |= OPF_ALIAS;
        for(int op_grp=0; op_grp<6; op_grp++)
            set_opcode_entry(opcode_groups[sal_opc_group[op_grp]], row, sal_name[row], sal_handler[row], flag, sal_op_spec[op_grp][0], sal_op_spec[op_grp][1], OPS_NONE);
    }
    // Group 3 (F6 F7)
    static const char *const grp3_name[8] = {"TEST", "TEST", "NOT", "NEG", "MUL", "IMUL", "DIV", "IDIV"};
    static const insn_handler grp3_handler[8] = {op_test, op_test, op_not, op_neg, op_mul, op_imul, op_div, op_idiv};
    static const enum opcode_flags grp3_flag[8] = {0, OPF_ALIAS, OPF_LOCKABLE, OPF_LOCKABLE, 0, 0, 0, 0};
    static const enum operand_spec grp3_f6_spec[8][3] = {
        {OPS_Eb, OPS_Ib, OPS_NONE},
        {OPS_Eb, OPS_Ib, OPS_NONE},
        {OPS_Eb, OPS_NONE, OPS_NONE},
        {OPS_Eb, OPS_NONE, OPS_NONE},
        {OPS_Eb, OPS_NONE, OPS_NONE},
        {OPS_Eb, OPS_NONE, OPS_NONE},
        {OPS_Eb, OPS_NONE, OPS_NONE},
        {OPS_Eb, OPS_NONE, OPS_NONE},
    };
    static const enum operand_spec grp3_f7_spec[8][3] = {
        {OPS_Ev, OPS_Iv, OPS_NONE},
        {OPS_Ev, OPS_Iv, OPS_NONE},
        {OPS_Ev, OPS_NONE, OPS_NONE},
        {OPS_Ev, OPS_NONE, OPS_NONE},
        {OPS_Ev, OPS_NONE, OPS_NONE},
        {OPS_Ev, OPS_NONE, OPS_NONE},
        {OPS_Ev, OPS_NONE, OPS_NONE},
        {OPS_Ev, OPS_NONE, OPS_NONE},
    };
    for(int row=0; row<8; row++) {
        set_opcode_entry(opcode_groups[GRP3_F6], row, grp3_name[row], grp3_handler[row], OPF_MODRM | grp3_flag[row], grp3_f6_spec[row][0], grp3_f6_spec[row][1], grp3_f6_spec[row][2]);
        set_opcode_entry(opcode_groups[GRP3_F7], row, grp3_name[row], grp3_handler[row], OPF_MODRM | grp3_flag[row], grp3_f7_spec[row][0], grp3_f7_spec[row][1], grp3_f7_spec[row][2]);
    }
    // Group 4 and 5 (FE FF)
    static const char *const grp4_name[8] = {"INC", "DEC", "<bad>", "<bad>", "<bad>", "<bad>", "<bad>", "<bad>"};
    static const insn_handler grp4_handler[8] = {op_inc, op_dec, NULL, NULL, NULL, NULL, NULL, NULL};
    static const char *const grp5_name[8] = {"INC", "DEC", "CALL", "CALL", "JMP", "JMP", "PUSH", "<bad>"};
    static const insn_handler grp5_handler[8] = {op_inc, op_dec, op_call_rm, op_call_far, op_jmp_rm, op_jmp_far, op_push, NULL};
    static const enum opcode_flags grp4_grp5_flag[8] = {OPF_MODRM | OPF_LOCKABLE, OPF_MODRM | OPF_LOCKABLE, OPF_MODRM, OPF_MODRM | OPF_MEM_ONLY, OPF_MODRM, OPF_MODRM | OPF_MEM_ONLY, OPF_MODRM, OPF_MODRM};
    static const enum operand_spec grp4_fe_spec[8] = {OPS_Eb, OPS_Eb, OPS_NONE, OPS_NONE, OPS_NONE, OPS_NONE, OPS_NONE, OPS_NONE};
    static const enum operand_spec grp5_ff_spec[8] = {OPS_Ev, OPS_Ev, OPS_Ev, OPS_Mp, OPS_Ev, OPS_Mp, OPS_Ev, OPS_NONE};

    for(int row=0; row<8; row++) {
        if(grp4_handler[row] != NULL) 
            set_opcode_entry(opcode_groups[GRP4_FE], row, grp4_name[row], grp4_handler[row], grp4_grp5_flag[row], grp4_fe_spec[row], OPS_NONE, OPS_NONE);
        if(grp5_handler[row] != NULL) 
            set_opcode_entry(opcode_groups[GRP5_FF], row, grp5_name[row], grp5_handler[row], grp4_grp5_flag[row], grp5_ff_spec[row], OPS_NONE, OPS_NONE);
    }
    // Group 6, 7, 8 (0F 00, 0F 01, 0F BA)
    static const char *const grp6_name[8] = {"SLDT", "STR", "LLDT", "LTR", "VERR", "VERW", "<bad>", "<bad>"};
    static const insn_handler grp6_handler[8] = {op_sldt, op_str, op_lldt, op_ltr, op_verr, op_verw, NULL, NULL};
    static const enum opcode_flags grp6_flag[8] = {0, 0, OPF_PRIVILEGED, OPF_PRIVILEGED, 0, 0, 0, 0};

    static const char *const grp7_name[8] = {"SGDT", "SIDT", "LGDT", "LIDT", "SMSW", "<bad>", "LMSW", "<bad>"};
    static const insn_handler grp7_handler[8] = {op_sgdt, op_sidt, op_lgdt, op_lidt, op_smsw, NULL, op_lmsw, NULL};
    static const enum opcode_flags grp7_flag[8] = {OPF_MEM_ONLY, OPF_MEM_ONLY, OPF_MEM_ONLY | OPF_PRIVILEGED, OPF_MEM_ONLY | OPF_PRIVILEGED, 0, 0, OPF_PRIVILEGED, 0};
    static const enum operand_spec grp7_spec[8] = {OPS_Ms, OPS_Ms, OPS_Ms, OPS_Ms, OPS_Ew, OPS_NONE, OPS_Ew, OPS_NONE};

    static const char *const grp8_name[8] = {"<bad>", "<bad>", "<bad>", "<bad>", "BT", "BTS", "BTR", "BTC"};
    static const insn_handler grp8_handler[8] = {NULL, NULL, NULL, NULL, op_bt, op_bts, op_btr, op_btc};
    static const enum opcode_flags grp8_flag[8] = {0, 0, 0, 0, 0, OPF_LOCKABLE, OPF_LOCKABLE, OPF_LOCKABLE};

    for(int row=0; row<8; row++) { 
        if(grp6_handler[row] != NULL) 
            set_opcode_entry(opcode_groups[GRP6_0F00], row, grp6_name[row], grp6_handler[row], OPF_MODRM | grp6_flag[row] | OPF_REAL_UD, OPS_Ew, OPS_NONE, OPS_NONE);
        if(grp7_handler[row] != NULL) 
            set_opcode_entry(opcode_groups[GRP7_0F01], row, grp7_name[row], grp7_handler[row], OPF_MODRM | grp7_flag[row], grp7_spec[row], OPS_NONE, OPS_NONE);
        if(grp8_handler[row] != NULL) 
            set_opcode_entry(opcode_groups[GRP8_0FBA], row, grp8_name[row], grp8_handler[row], OPF_MODRM | grp8_flag[row], OPS_Ev, OPS_Ib, OPS_NONE);
    }
}
void exec_tables_init(void) {
    // Write INVALID entries into every slot of all the three tables
    // Later in the initialization process, INVALID entries will be overrwritten
    for(int i=0; i<256; i++) {
        opcode_table_1byte[i] = INVALID_OPCODE_ENTRY;
        opcode_table_2byte[i] = INVALID_OPCODE_ENTRY;
    }
    for(int i=0; i<OPCODE_GROUP_COUNT; i++)
        for(int j=0; j<8; j++)
            opcode_groups[i][j] = INVALID_OPCODE_ENTRY;
    
    // Initialize the tables
    init_opcode_table_1byte();
    init_opcode_table_2byte();
    init_opcode_groups();
}
