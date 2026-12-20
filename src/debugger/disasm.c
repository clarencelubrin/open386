// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Disassembler *********************************************
 * @file disasm.c
 * @author Lubrin, Clarence, U.
 * @details Disassembler. Shares tables with cpu/decode.c: the mnemonic and the operand specs come from the
 *          opcode entry the decoder picked, the operand values from the Operand the decoder filled.
 *          Text is built in uppercase without printf. The lowercase option is applied once, over the finished line.
 */
#include "debugger/disasm.h"
#include "cpu/exec.h"

/* Used when the caller passes opts == NULL */
static const DisasmOptions default_options = { .uppercase = true, .resolved_ea = true };

static const char *const rm_16bit_base_decoding[8]  = {"BX", "BX", "BP", "BP", "SI", "DI", "BP", "BX"};
static const char *const rm_16bit_index_decoding[8] = {"SI", "DI", "SI", "DI", NULL, NULL, NULL, NULL};

static const char *gpr_name(u8 size, u8 r) {
    r &= 7;
    if(size == SIZE_BYTE) return x86_reg8_names[r];
    if(size == SIZE_WORD) return x86_gpr_names16[r];
    return x86_gpr_names32[r];
}
static const char *sreg_name(u8 r) {
    return r < SEG_COUNT ? x86_sreg_names[r] : "??";    // reg fields 6 and 7 name no segment register
}
/* Size keyword of a memory operand, with its trailing space. Empty for the M forms that have no single size
 * (LEA, BOUND, far pointers, LGDT/LIDT) */
static const char *size_ptr(u8 size) {
    switch(size) {
        case SIZE_BYTE:  return "BYTE ";
        case SIZE_WORD:  return "WORD ";
        case SIZE_DWORD: return "DWORD ";
        default:         return "";
    }
}
static u32 size_mask(u8 size) {
    return size == SIZE_BYTE ? 0xFFu : size == SIZE_WORD ? 0xFFFFu : 0xFFFFFFFFu;
}
/* Text is written straight into the caller's buffer, no printf. The buffer always ends in a NUL and text
 * that does not fit is cut, the same as snprintf does. */
typedef struct text_out {
    char  *buf;
    size_t size;    // > 0
    size_t len;     // characters written, always < size
} TextOut;

static inline void put_char(TextOut *o, char c) {
    if(o->len + 1 < o->size) o->buf[o->len++] = c;
}
static inline void put_str(TextOut *o, const char *s) {
    while(*s) put_char(o, *s++);
}
/* %X: uppercase hex without leading zeros */
static void put_hex(TextOut *o, u32 v) {
    static const char digits[] = "0123456789ABCDEF";
    int shift = 28;
    while(shift > 0 && (v >> shift) == 0) shift -= 4;
    for(; shift >= 0; shift -= 4) put_char(o, digits[(v >> shift) & 0xF]);
}
/* %02X */
static inline void put_hex_byte(TextOut *o, u8 v) {
    static const char digits[] = "0123456789ABCDEF";
    put_char(o, digits[v >> 4]);
    put_char(o, digits[v & 0xF]);
}
/* Mnemonic from the opcode table. The table marks undefined group members "<bad>", printed uppercase here */
static inline void put_upper(TextOut *o, const char *s) {
    for(; *s; s++) put_char(o, (*s >= 'a' && *s <= 'z') ? (char) (*s - ('a' - 'A')) : *s);
}
static inline void put_end(TextOut *o) {
    o->buf[o->len] = '\0';
}
/* The text is built in uppercase, so only the lowercase option has work to do. The x of "0x" is lowercase
 * in both. */
static void lowercase(char *s) {
    for(; *s; s++)
        if(*s >= 'A' && *s <= 'Z') *s = (char) (*s + ('a' - 'A'));
}
/* Addressing form of the ModR/M memory operand, without the brackets: "BX+SI+0x10", "EAX+ECX*4", "0x1234" */
static void put_effective_address(TextOut *o, const X86Insn *insn) {
    const char *base = NULL, *index = NULL;
    u32 scale = 1;

    if(insn->addrsize == SIZE_WORD) {
        // mod=0 rm=6 is disp16 alone, there is no BP in this form even when the displacement is zero
        if(!(insn->modrm.mod == 0 && insn->modrm.rm == 6)) {
            base  = rm_16bit_base_decoding[insn->modrm.rm & 7];
            index = rm_16bit_index_decoding[insn->modrm.rm & 7];
        }
    } else if(insn->sib.present) {
        base = (insn->sib.base == 5 && insn->modrm.mod == 0) ? NULL : x86_gpr_names32[insn->sib.base & 7];
        if(insn->sib.index != 4) {              // index 4 means no index
            index = x86_gpr_names32[insn->sib.index & 7];
            scale = 1u << insn->sib.scale;      // sib.scale is the 2-bit ss field
        }
    } else {
        base = (insn->modrm.mod == 0 && insn->modrm.rm == 5) ? NULL : x86_gpr_names32[insn->modrm.rm & 7];
    }

    // Build base and index
    if(base) put_str(o, base);
    if(index) {
        if(base) put_char(o, '+');
        put_str(o, index);
        if(scale > 1) { put_char(o, '*'); put_char(o, (char) ('0' + scale)); }  // 2, 4 or 8
    }

    // Displacement
    s32 disp = insn->disp;
    if(insn->addrsize == SIZE_WORD) disp = (s16) disp;

    if(!base && !index) {       // displacement alone is an absolute offset
        put_str(o, "0x");  put_hex(o, (u32) disp & size_mask(insn->addrsize));
    } else if(disp < 0) {
        put_str(o, "-0x"); put_hex(o, 0u - (u32) disp);
    } else if(disp > 0) {
        put_str(o, "+0x"); put_hex(o, (u32) disp);
    }
}
/* "SIZE SEG:[0x1234]" */
static void put_seg_offset(TextOut *o, u8 size, u8 seg, u32 offset) {
    put_str(o, size_ptr(size));
    put_str(o, sreg_name(seg));
    put_str(o, ":[0x");
    put_hex(o, offset);
    put_char(o, ']');
}
/* Memory operand named by ModR/M */
static void put_modrm_memory(TextOut *o, const X86Insn *insn, const Operand *op, const DisasmOptions *opts) {
    if(opts->resolved_ea) {
        // The address the decoder computed. The base register is gone from the text, so the segment is always shown
        put_seg_offset(o, op->size, op->seg, op->ea);
        return;
    }
    put_str(o, size_ptr(op->size));
    if(insn->seg_override != SEG_NONE) {
        put_str(o, sreg_name(insn->seg_override));
        put_char(o, ':');
    }
    put_char(o, '[');
    put_effective_address(o, insn);
    put_char(o, ']');
}
/* One operand, uppercase */
static void put_operand(TextOut *o, const X86Insn *insn, const Operand *op, const DisasmOptions *opts) {
    // The operand spec sits at the same index as the operand
    u8 spec = insn->entry->operands[op - insn->ops];

    switch(spec_addr(spec)) {
        case OPG_A:     // ptr16:16 / ptr16:32, selector first
            put_str(o, "0x"); put_hex(o, op->far_sel);
            put_str(o, ":0x"); put_hex(o, op->imm & size_mask(op->size));
            break;
        case OPG_E: case OPG_M:
            if(insn->modrm.mod == 3) put_str(o, gpr_name(op->size, insn->modrm.rm));
            else                     put_modrm_memory(o, insn, op, opts);
            break;
        case OPG_R:     // general register in r/m, mod is ignored
            put_str(o, gpr_name(op->size, insn->modrm.rm));
            break;
        case OPG_G:
            put_str(o, gpr_name(op->size, insn->modrm.reg));
            break;
        case OPG_I:     // each immediate has its own value, ENTER has two
            put_str(o, "0x"); put_hex(o, op->imm & size_mask(op->size));
            break;
        case OPG_J: {   // op->imm is the sign-extended displacement, relative to the next instruction
            u32 target = insn->start_eip + insn->len + op->imm;
            if(insn->opsize == SIZE_WORD) target &= 0xFFFF;
            put_str(o, "0x"); put_hex(o, target);
            break;
        }
        case OPG_O:     // moffs, the offset is in op->ea
            if(opts->resolved_ea || insn->seg_override != SEG_NONE) {
                put_seg_offset(o, op->size, op->seg, op->ea);
            } else {
                put_str(o, size_ptr(op->size));
                put_str(o, "[0x"); put_hex(o, op->ea); put_char(o, ']');
            }
            break;
        case OPG_S:     // segment register in the reg field
            put_str(o, sreg_name(insn->modrm.reg));
            break;
        case OPG_SEG:   // fixed segment register, no ModR/M byte
            put_str(o, sreg_name(op->reg));
            break;
        case OPG_C: put_str(o, x86_creg_names[insn->modrm.reg & 7]); break;
        case OPG_D: put_str(o, x86_dreg_names[insn->modrm.reg & 7]); break;
        case OPG_T: put_str(o, "TR"); put_char(o, (char) ('0' + (insn->modrm.reg & 7))); break;
        case OPG_X: case OPG_Y:     // string operands: seg:(E)SI with override, ES:(E)DI
            put_str(o, size_ptr(op->size));
            put_str(o, sreg_name(op->seg));
            put_str(o, ":[");
            put_str(o, gpr_name(insn->addrsize, op->reg));
            put_char(o, ']');
            break;
        case OPG_Z:
            put_str(o, gpr_name(op->size, insn->opcode & 7));
            break;
        case OPG_REG:   // fixed operands: AL, CL, eAX, DX and the constant 1
            if(spec == OPS_1) put_char(o, '1');
            else              put_str(o, gpr_name(op->size, op->reg));
            break;
        default:
            break;
    }
}

void disasm_format_operand(const X86Insn *insn, const Operand *op, const DisasmOptions *opts,
                           char *out, size_t out_len) {
    if(out == NULL || out_len == 0) return;
    out[0] = '\0';
    if(insn == NULL || insn->entry == NULL || op == NULL) return;
    if(opts == NULL) opts = &default_options;
    if(op < insn->ops || op >= insn->ops + 3) return;
    TextOut o = { out, out_len, 0 };
    put_operand(&o, insn, op, opts);
    put_end(&o);
    if(!opts->uppercase) lowercase(out);
}

/* Mnemonics that change with the operand or address size. The opcode table holds the 16-bit name. */
static const char *size_dependent_mnemonic(const X86Insn *insn) {
    if(insn->two_byte) return insn->entry->mnemonic;
    if(insn->opcode == 0xE3)    // JCXZ tests CX or ECX by the address size
        return insn->addrsize == SIZE_DWORD ? "JECXZ" : insn->entry->mnemonic;
    if(insn->opsize != SIZE_DWORD) return insn->entry->mnemonic;
    switch(insn->opcode) {
        case 0x60: return "PUSHAD";
        case 0x61: return "POPAD";
        case 0x98: return "CWDE";
        case 0x99: return "CDQ";
        case 0x9C: return "PUSHFD";
        case 0x9D: return "POPFD";
        case 0xCF: return "IRETD";
        default:   return insn->entry->mnemonic;
    }
}
/* LOCK and REP prefixes. Segment overrides are printed with the memory operand they apply to. */
static void put_prefixes(TextOut *o, const X86Insn *insn) {
    if(insn->prefixes & PFX_LOCK) put_str(o, "LOCK ");
    if(insn->rep == PREFIX_REPNE) {
        put_str(o, "REPNE ");
    } else if(insn->rep == PREFIX_REP) {
        // F3 is REPE in front of CMPS (A6/A7) and SCAS (AE/AF), plain REP elsewhere
        bool compares = !insn->two_byte && (insn->opcode == 0xA6 || insn->opcode == 0xA7 ||
                                            insn->opcode == 0xAE || insn->opcode == 0xAF);
        put_str(o, compares ? "REPE " : "REP ");
    }
}

int disasm_insn(const X86Insn *insn, const DisasmOptions *opts, char *out, size_t out_len) {
    if(out == NULL || out_len == 0) return -1;
    out[0] = '\0';
    if(insn == NULL || insn->entry == NULL) return -1;
    if(opts == NULL) opts = &default_options;
    TextOut o = { out, out_len, 0 };

    if(opts->show_bytes) {
        // Bytes column, padded to 8 bytes so the mnemonics line up. Longer instructions push the text right
        for(u8 i = 0; i < insn->len && i < X86_MAX_INSN_LEN; i++) {
            put_hex_byte(&o, insn->bytes[i]);
            put_char(&o, ' ');
        }
        for(u8 i = insn->len; i < 8; i++) put_str(&o, "   ");
        put_char(&o, ' ');
    }

    put_prefixes(&o, insn);
    const char *mnemonic = size_dependent_mnemonic(insn);
    put_upper(&o, mnemonic ? mnemonic : "???");

    for(u8 idx = 0; idx < insn->op_count && idx < 3; idx++) {
        put_str(&o, idx ? ", " : " ");
        put_operand(&o, insn, &insn->ops[idx], opts);
    }
    put_end(&o);
    if(!opts->uppercase) lowercase(out);
    return insn->len;
}

int disasm_one(const u8 *code, size_t len, const DisasmOptions *opts, char *out, size_t out_len) {
    if(out == NULL || out_len == 0) return -1;
    out[0] = '\0';
    if(code == NULL) return -1;
    DisasmOptions local = opts ? *opts : default_options;
    local.resolved_ea = false;      // no CPU here, so no register values to compute an address from

    X86Insn insn = {0};
    if(decode_from_bytes(code, len, local.eip, local.opsize32, local.addrsize32, &insn) < 0) {
        if(len > 0) {
            TextOut o = { out, out_len, 0 };
            put_str(&o, "DB 0x");
            put_hex_byte(&o, code[0]);
            put_end(&o);
            if(!local.uppercase) lowercase(out);
        }
        return -1;
    }
    return disasm_insn(&insn, &local, out, out_len);
}

const char *disasm_operand_spec_name(u8 spec) {
    static const char *const names[OPS_COUNT] = {
        [OPS_NONE] = "",
        [OPS_Eb] = "Eb", [OPS_Ev] = "Ev", [OPS_Ew] = "Ew", [OPS_Ed] = "Ed",
        [OPS_Gb] = "Gb", [OPS_Gv] = "Gv", [OPS_Gw] = "Gw",
        [OPS_Ib] = "Ib", [OPS_Iv] = "Iv", [OPS_Iw] = "Iw", [OPS_Ibs] = "Ibs",
        [OPS_Jb] = "Jb", [OPS_Jv] = "Jv",
        [OPS_Ap] = "Ap",
        [OPS_Ob] = "Ob", [OPS_Ov] = "Ov",
        [OPS_M]  = "M",  [OPS_Ma] = "Ma", [OPS_Mp] = "Mp", [OPS_Ms] = "Ms", [OPS_Mq] = "Mq",
        [OPS_Sw] = "Sw",
        [OPS_Cd] = "Cd", [OPS_Dd] = "Dd", [OPS_Td] = "Td",
        [OPS_Rd] = "Rd",
        [OPS_Xb] = "Xb", [OPS_Xv] = "Xv",
        [OPS_Yb] = "Yb", [OPS_Yv] = "Yv",
        [OPS_Zb] = "Zb", [OPS_Zv] = "Zv",
        [OPS_AL] = "AL", [OPS_eAX] = "eAX", [OPS_DX] = "DX", [OPS_CL] = "CL", [OPS_1] = "1",
        [OPS_ES] = "ES", [OPS_CS] = "CS", [OPS_SS] = "SS", [OPS_DS] = "DS", [OPS_FS] = "FS", [OPS_GS] = "GS",
    };
    return (spec < OPS_COUNT && names[spec]) ? names[spec] : "";
}
