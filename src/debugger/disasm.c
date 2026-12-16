// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Disassembler *********************************************
 * @file disasm.c
 * @author Lubrin, Clarence, U.
 * @details Disassembler (stub, M0). Shares tables with cpu/decode.c.
 */
#include "debugger/disasm.h"

int disasm_one(const u8 *code, size_t len, const DisasmOptions *opts, char *out, size_t out_len) {
    O386_STUB_TODO(M1);
    return -1;
}
int disasm_insn(const X86Insn *insn, const DisasmOptions *opts, char *out, size_t out_len) {
    O386_STUB_TODO(M1);
    return -1;
}
const char *disasm_operand_spec_name(u8 spec) {
    O386_STUB_TODO(M1);
    return "";
}
void disasm_format_operand(const X86Insn *insn, const Operand *op, const DisasmOptions *opts,
                           char *out, size_t out_len) { O386_STUB_TODO(M1); }
