// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Disassembler *********************************************
 * @file disasm.c
 * @author Lubrin, Clarence, U.
 * @details Disassembler. Shares tables with cpu/decode.c: the mnemonic and the operand specs come from the
 *          opcode entry the decoder picked, the operand values from the Operand the decoder filled.
 *          Text is built in uppercase and the case option is applied once, over the finished line.
 */
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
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
static void str_append(char *buf, size_t size, size_t *len, const char *fmt, ...) {
    if(size == 0 || *len >= size - 1) return;
    // list of variable arguments for printing formatted strings
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + *len, size - *len, fmt, ap);
    va_end(ap);

    // Update the length of the string
    if(n > 0) *len += (size_t) n;
    if(*len >= size) *len = size - 1;   // truncate if the length exceeds the size
}
/* Uppercase or lowercase the whole line. The x of a "0x" prefix stays lowercase in both. */
static void apply_case(char *s, bool uppercase) {
    for(char *p = s; *p; p++) {
        unsigned char c = (unsigned char) *p;
        if(!uppercase) {
            *p = (char) tolower(c);
        } else if(c == 'x' && p > s && p[-1] == '0' && isxdigit((unsigned char) p[1])) {
            continue;
        } else {
            *p = (char) toupper(c);
        }
    }
}
/* Addressing form of the ModR/M memory operand, without the brackets: "BX+SI+0x10", "EAX+ECX*4", "0x1234" */
static void format_effective_address(const X86Insn *insn, char *buf, size_t size) {
    const char *base = NULL, *index = NULL;
    u32 scale = 1;
    size_t len = 0;
    if(size == 0) return;
    buf[0] = '\0';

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
    if(base) str_append(buf, size, &len, "%s", base);
    if(index) {
        str_append(buf, size, &len, "%s%s", len ? "+" : "", index);
        if(scale > 1) str_append(buf, size, &len, "*%u", scale);
    }

    // Displacement
    s32 disp = insn->disp;
    if(insn->addrsize == SIZE_WORD) disp = (s16) disp;

    if(len == 0) {              // displacement alone is an absolute offset
        str_append(buf, size, &len, "0x%X", (u32) disp & size_mask(insn->addrsize));
    } else if(disp < 0) {
        str_append(buf, size, &len, "-0x%X", 0u - (u32) disp);
    } else if(disp > 0) {
        str_append(buf, size, &len, "+0x%X", (u32) disp);
    }
}
/* Memory operand named by ModR/M */
static void format_modrm_memory(const X86Insn *insn, const Operand *op, const DisasmOptions *opts,
                                char *out, size_t n) {
    if(opts->resolved_ea) {
        // The address the decoder computed. The base register is gone from the text, so the segment is always shown
        snprintf(out, n, "%s%s:[0x%X]", size_ptr(op->size), sreg_name(op->seg), op->ea);
        return;
    }
    char ea[40];        // longest is "EAX+EAX*8-0x80000000"
    format_effective_address(insn, ea, sizeof(ea));
    if(insn->seg_override != SEG_NONE)
        snprintf(out, n, "%s%s:[%s]", size_ptr(op->size), sreg_name(insn->seg_override), ea);
    else
        snprintf(out, n, "%s[%s]", size_ptr(op->size), ea);
}

void disasm_format_operand(const X86Insn *insn, const Operand *op, const DisasmOptions *opts,
                           char *out, size_t out_len) {
    if(out == NULL || out_len == 0) return;
    out[0] = '\0';
    if(insn == NULL || insn->entry == NULL || op == NULL) return;
    if(opts == NULL) opts = &default_options;
    // The operand spec sits at the same index as the operand
    if(op < insn->ops || op >= insn->ops + 3) return;
    u8 spec = insn->entry->operands[op - insn->ops];
    size_t n = out_len;

    switch(spec_addr(spec)) {
        case OPG_A:     // ptr16:16 / ptr16:32, selector first
            snprintf(out, n, "0x%X:0x%X", op->far_sel, op->imm & size_mask(op->size));
            break;
        case OPG_E: case OPG_M:
            if(insn->modrm.mod == 3) snprintf(out, n, "%s", gpr_name(op->size, insn->modrm.rm));
            else                     format_modrm_memory(insn, op, opts, out, n);
            break;
        case OPG_R:     // general register in r/m, mod is ignored
            snprintf(out, n, "%s", gpr_name(op->size, insn->modrm.rm));
            break;
        case OPG_G:
            snprintf(out, n, "%s", gpr_name(op->size, insn->modrm.reg));
            break;
        case OPG_I:     // each immediate has its own value, ENTER has two
            snprintf(out, n, "0x%X", op->imm & size_mask(op->size));
            break;
        case OPG_J: {   // op->imm is the sign-extended displacement, relative to the next instruction
            u32 target = insn->start_eip + insn->len + op->imm;
            if(insn->opsize == SIZE_WORD) target &= 0xFFFF;
            snprintf(out, n, "0x%X", target);
            break;
        }
        case OPG_O:     // moffs, the offset is in op->ea
            if(opts->resolved_ea || insn->seg_override != SEG_NONE)
                snprintf(out, n, "%s%s:[0x%X]", size_ptr(op->size), sreg_name(op->seg), op->ea);
            else
                snprintf(out, n, "%s[0x%X]", size_ptr(op->size), op->ea);
            break;
        case OPG_S:     // segment register in the reg field
            snprintf(out, n, "%s", sreg_name(insn->modrm.reg));
            break;
        case OPG_SEG:   // fixed segment register, no ModR/M byte
            snprintf(out, n, "%s", sreg_name(op->reg));
            break;
        case OPG_C: snprintf(out, n, "%s", x86_creg_names[insn->modrm.reg & 7]); break;
        case OPG_D: snprintf(out, n, "%s", x86_dreg_names[insn->modrm.reg & 7]); break;
        case OPG_T: snprintf(out, n, "TR%u", insn->modrm.reg & 7u); break;
        case OPG_X: case OPG_Y:     // string operands: seg:(E)SI with override, ES:(E)DI
            snprintf(out, n, "%s%s:[%s]", size_ptr(op->size), sreg_name(op->seg),
                     gpr_name(insn->addrsize, op->reg));
            break;
        case OPG_Z:
            snprintf(out, n, "%s", gpr_name(op->size, insn->opcode & 7));
            break;
        case OPG_REG:   // fixed operands: AL, CL, eAX, DX and the constant 1
            if(spec == OPS_1) snprintf(out, n, "1");
            else              snprintf(out, n, "%s", gpr_name(op->size, op->reg));
            break;
        default:
            break;
    }
    apply_case(out, opts->uppercase);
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
static void append_prefixes(const X86Insn *insn, char *out, size_t n, size_t *len) {
    if(insn->prefixes & PFX_LOCK) str_append(out, n, len, "LOCK ");
    if(insn->rep == PREFIX_REPNE) {
        str_append(out, n, len, "REPNE ");
    } else if(insn->rep == PREFIX_REP) {
        // F3 is REPE in front of CMPS (A6/A7) and SCAS (AE/AF), plain REP elsewhere
        bool compares = !insn->two_byte && (insn->opcode == 0xA6 || insn->opcode == 0xA7 ||
                                            insn->opcode == 0xAE || insn->opcode == 0xAF);
        str_append(out, n, len, compares ? "REPE " : "REP ");
    }
}

int disasm_insn(const X86Insn *insn, const DisasmOptions *opts, char *out, size_t out_len) {
    if(out == NULL || out_len == 0) return -1;
    out[0] = '\0';
    if(insn == NULL || insn->entry == NULL) return -1;
    if(opts == NULL) opts = &default_options;
    size_t len = 0;

    if(opts->show_bytes) {
        // Bytes column, padded to 8 bytes so the mnemonics line up. Longer instructions push the text right
        for(u8 i = 0; i < insn->len && i < X86_MAX_INSN_LEN; i++)
            str_append(out, out_len, &len, "%02X ", insn->bytes[i]);
        for(u8 i = insn->len; i < 8; i++)
            str_append(out, out_len, &len, "   ");
        str_append(out, out_len, &len, " ");
    }

    append_prefixes(insn, out, out_len, &len);
    const char *mnemonic = size_dependent_mnemonic(insn);
    str_append(out, out_len, &len, "%s", mnemonic ? mnemonic : "???");

    for(u8 idx = 0; idx < insn->op_count && idx < 3; idx++) {
        char text[48];      // longest is "DWORD ES:[EAX+EAX*8-0x80000000]"
        disasm_format_operand(insn, &insn->ops[idx], opts, text, sizeof(text));
        str_append(out, out_len, &len, "%s%s", idx ? ", " : " ", text);
    }
    apply_case(out, opts->uppercase);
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
            snprintf(out, out_len, "DB 0x%02X", code[0]);
            apply_case(out, local.uppercase);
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
