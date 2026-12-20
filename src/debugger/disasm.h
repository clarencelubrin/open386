// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Disassembler *********************************************
 * @file disasm.h
 * @author Lubrin, Clarence, U.
 * @details Disassembler sharing the decoder tables (so trace text is a second check on the decoder).
 *          Output syntax: Intel.
 */
#ifndef open386_DEBUGGER_DISASM_H
#define open386_DEBUGGER_DISASM_H

#include "types.h"
#include "cpu/decode.h"

typedef struct disasm_options {
    // Inputs of disasm_one only: it has raw bytes and no CPU to take them from.
    // disasm_insn ignores them, the instruction carries its own opsize, addrsize and start_eip.
    bool opsize32;
    bool addrsize32;
    u32  eip;           // address of the first byte, for relative targets

    bool show_bytes;    // put the instruction bytes in front of the text
    bool uppercase;     // true = everything uppercase, false = everything lowercase
    // true  = a ModR/M memory operand prints the address the decoder computed, "WORD DS:[0x7C10]" (op->ea)
    // false = it prints the addressing form, "WORD [BX+SI+0x10]"
    // op->ea needs the register values, so it is only valid for an instruction decoded on a CPU.
    // disasm_one decodes from bytes alone and always prints the addressing form.
    bool resolved_ea;
} DisasmOptions;

/* Disassemble one instruction from raw bytes. Returns its length in bytes, or -1 for an invalid/undecodable
 * sequence (out then holds "DB 0xNN" for the first byte). */
int disasm_one(const u8 *code, size_t len, const DisasmOptions *opts, char *out, size_t out_len);
/* Disassemble an already decoded instruction. opts == NULL means uppercase, no bytes, resolved_ea.
 * Returns the instruction length in bytes, or -1 if it has no opcode entry. */
int disasm_insn(const X86Insn *insn, const DisasmOptions *opts, char *out, size_t out_len);
/* The manual's name of an operand spec: OPS_Ev -> "Ev". "" for OPS_NONE or an unknown value. */
const char *disasm_operand_spec_name(u8 spec);
/* Text of one operand. `op` must point into insn->ops, its index selects the operand spec. */
void disasm_format_operand(const X86Insn *insn, const Operand *op, const DisasmOptions *opts,
                           char *out, size_t out_len);

#endif /* open386_DEBUGGER_DISASM_H */
