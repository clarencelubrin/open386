// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Decompiler *********************************************
 * @file decomp.c
 * @author Lubrin, Clarence, U.
 * @details Decompile instructions and operands
 */
#include "decomp.h"
#include <stdarg.h>

static const char* rm_16bit_base_decoding[REG_GPR_COUNT]  = {"BX", "BX", "BP", "BP", "SI", "DI", "BP", "BX"};
static const char* rm_16bit_index_decoding[REG_GPR_COUNT] = {"SI", "DI", "SI", "DI", NULL, NULL, NULL, NULL};

static const char* gpr_name(u8 size, u8 r) {
    r &= 7;
    if(size == SIZE_BYTE) return x86_reg8_names[r];
    if(size == SIZE_WORD) return x86_gpr_names16[r];
    return x86_gpr_names32[r];
}
static const char *size_ptr(int size) {
    return size == SIZE_BYTE ? "BYTE" : size == SIZE_WORD ? "WORD" : "DWORD";
}
static void str_append(char *buf, size_t size, size_t *len, const char *fmt, ...) {
    if(*len >= size) return;
    // list of variable arguments for printing formatted strings
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + *len, size - *len, fmt, ap);
    va_end(ap);

    // Update the length of the string
    if(n > 0) *len += (size_t) n;
    if(*len >= size) *len = size - 1;   // truncate if the length exceeds the size
}
/* Decompile and get the asm instruction for the operands */
static void decompile_effective_address(X86Insn *insn, char *ea_str, size_t n) {
    const char *base = NULL, *index = NULL;
    u8 scale = 1;
    ea_str[0] = '\0';
    if(insn->addrsize == SIZE_WORD) {
        if(insn->modrm.rm == 6 && insn->modrm.mod == 0) {
            if(insn->disp != 0) {
                snprintf(ea_str, n, "0x%X", insn->disp & 0xFFFF);
                return;
            }
        }
        base = rm_16bit_base_decoding[insn->modrm.rm];
        index = rm_16bit_index_decoding[insn->modrm.rm];
    } else if(insn->addrsize == SIZE_DWORD) {
        if(insn->sib.present) {
            base = (insn->sib.base == 5 && insn->modrm.mod == 0) ? NULL : x86_gpr_names32[insn->sib.base];
            if(insn->sib.index != 4) {                                         
                index = x86_gpr_names32[insn->sib.index];
                scale = insn->sib.scale;
            }
        } else {
            base = (insn->modrm.mod == 0 && insn->modrm.rm == 5) ? NULL : x86_gpr_names32[insn->modrm.rm];
        }
    }
    // Build string
    size_t size = n;                // size of ea_str buffer (sizeof(ea_str) would be the pointer size)
    size_t len = 0;                 // current length of string
    
    // Build base and index
    if(base) str_append(ea_str, size, &len, "%s", base);
    if(index) {
        str_append(ea_str, size, &len, "%s%s", len ? "+" : "", index);
        if(scale > 1) 
            str_append(ea_str, size, &len, "*%u", scale);
    }

    // Displacement
    s32 disp = insn->disp;
    if(insn->addrsize == SIZE_WORD) disp = (s16) disp;

    if(len == 0) {
        str_append(ea_str, size, &len, "0x%X", (u32) disp);
    } else if(disp < 0) {
        str_append(ea_str, size, &len, "-0x%X", 0u - (u32) disp);
    } else if(disp > 0) {
        str_append(ea_str, size, &len, "+0x%X", (u32) disp);
    }
}

static void format_operand(X86Insn *insn, int op_idx, char *out) {
    u8 spec = insn->entry->operands[op_idx];
    u8 size = spec_size(spec, insn);
    size_t n = sizeof(insn->ops[op_idx].str);
    Operand *op = &insn->ops[op_idx];
    switch(spec_addr(spec)) {
        case OPG_A:
            snprintf(out, n, "0x%X:0x%X", op->seg, op->imm);
            break;
        case OPG_E: case OPG_M: case OPG_R: {
            if(insn->modrm.mod == 3) {
                snprintf(out, n, "%s", gpr_name(size, insn->modrm.rm));
            } else {
                char ea[100];
                decompile_effective_address(insn, ea, sizeof(ea));
                snprintf(out, n, "%s [%s]", size_ptr(size), ea);
            }
            break;
        }
        case OPG_G:
            snprintf(out, n, "%s", gpr_name(size, insn->modrm.reg));
            break;
        case OPG_I:
            snprintf(out, n, "0x%X", size == SIZE_BYTE ? insn->imm & 0xFF :
                                     size == SIZE_WORD ? insn->imm & 0xFFFF : insn->imm);
            break;
        case OPG_J: {
            u32 target = op->ea;
            if (insn->opsize == SIZE_WORD) target &= 0xFFFF;
            snprintf(out, n, "0x%X", target);
            break;
        }
        case OPG_O:
            snprintf(out, n, "%s [0x%X]", size_ptr(size), insn->disp);
            break;
        case OPG_S: case OPG_SEG:    // segment 
            snprintf(out, n, "%s", x86_sreg_names[insn->modrm.reg & 7]); break;
        case OPG_C: snprintf(out, n, "cr%u", insn->modrm.reg); break;
        case OPG_D: snprintf(out, n, "dr%u", insn->modrm.reg); break;
        case OPG_T: snprintf(out, n, "tr%u", insn->modrm.reg); break;

        case OPG_X: snprintf(out, n, "%s [%s]", size_ptr(size),
                        insn->addrsize == SIZE_WORD ? "SI" : "ESI"); break;
        case OPG_Y: snprintf(out, n, "%s es:[%s]", size_ptr(size),
                        insn->addrsize == SIZE_WORD ? "DI" : "EDI"); break;
        case OPG_Z: snprintf(out, n, "%s", gpr_name(size, insn->opcode & 7)); break;
        case OPG_REG:    // register literal
            snprintf(out, n, "%s", gpr_name(size, op->reg));
            break;
        default:
            out[0] = '\0';
            break;
    }
}
void decompile_instruction(X86Insn *insn, const OpcodeEntry *e, char *out, size_t n) {
    size_t len = (size_t) snprintf(out, n, "%s", e->mnemonic);
    for(int idx=0; idx<3 && insn->ops[idx].kind != OPK_NONE; idx++) {
        format_operand(insn, idx, insn->ops[idx].str);
        int w = snprintf(out + len, n - len, "%s%s", idx ? ", " : " ", insn->ops[idx].str);
        if (w > 0) len += (size_t)w;
    }
}

