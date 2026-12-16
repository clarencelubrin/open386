// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* String Operations *********************************************
 * @file exec_string.c
 * @author Lubrin, Clarence, U.
 * @details String operation handlers.
 */
#include "cpu/cpu.h"
#include "cpu/exec.h"
#include "cpu/memaccess.h"
#include "cpu/protection.h"
#include "io/ioport.h"

typedef enum {
    OPST_MOVS,
    OPST_CMPS,
    OPST_SCAS,
    OPST_LODS,
    OPST_STOS
} StringOp;

/* Shared helpers for the calculate functions */
static bool rep_should_skip(CPU *cpu, X86Insn *insn) {
    u32 cx = cpu_get_reg(cpu, REG_ECX, insn->addrsize);
    return (insn->rep && cx == 0);
}
static void string_advance(CPU *cpu, X86Insn *insn, u8 size, bool si_enable, bool di_enable) {
    u32 src_idx = 0, dst_idx = 0;
    if(si_enable)
        src_idx = cpu_get_reg(cpu, REG_ESI, insn->addrsize);
    if(di_enable)
        dst_idx = cpu_get_reg(cpu, REG_EDI, insn->addrsize);

    // Determine if direction is inc or dec
    u32 inc_dec = 0;
    if(flags_get(cpu, EFLAGS_DF) == 0) inc_dec = size;
    else inc_dec = -size;

    if(si_enable)
        src_idx += inc_dec;
    if(di_enable)
        dst_idx += inc_dec;

    // Writeback depending on the enable bits for the corresponding
    // SI and DI registers
    if(di_enable)
        cpu_set_reg(cpu, REG_EDI, insn->addrsize, dst_idx);
    if(si_enable)
        cpu_set_reg(cpu, REG_ESI, insn->addrsize, src_idx);
}
static void rep_finish(CPU *cpu, X86Insn *insn, bool compare) {
    // Iterate CX if there is REP prefix
    if(insn->rep) {
        u32 cx = cpu_get_reg(cpu, REG_ECX, insn->addrsize) - 1;
        cpu_set_reg(cpu, REG_ECX, insn->addrsize, cx);
        if(cx != 0 && (!compare || flags_get(cpu, EFLAGS_ZF) == (insn->rep == PREFIX_REP))) 
            cpu->eip = cpu->cur.start_eip;
    }
}
/* Move data from string to string */
static void string_calculate(CPU *cpu, X86Insn *insn, u8 str_op) {
    // Handle prefix REP
    if(rep_should_skip(cpu, insn)) return;
    u8 size = insn->ops[0].size;    // get size from spec_size for Xb/Yb

    // Compare dst with src
    if(str_op == OPST_CMPS || str_op == OPST_SCAS)
        op_cmp(cpu, insn);
    if(str_op == OPST_MOVS || str_op == OPST_STOS || str_op == OPST_LODS)
        op_mov(cpu, insn);

    bool si_enable = (str_op == OPST_MOVS || str_op == OPST_CMPS || str_op == OPST_LODS);
    bool di_enable = (str_op == OPST_MOVS || str_op == OPST_CMPS || str_op == OPST_SCAS || str_op == OPST_STOS);
    string_advance(cpu, insn, size, si_enable, di_enable);

    rep_finish(cpu, insn, (str_op == OPST_CMPS || str_op == OPST_SCAS));
}
static void string_io(CPU *cpu, X86Insn *insn, bool is_in) {
    if(rep_should_skip(cpu, insn)) return;
    u8 size = (insn->ops[0].kind == OPK_STRING) ? 
                insn->ops[0].size : insn->ops[1].size;
    u32 port = cpu_get_reg(cpu, REG_EDX, SIZE_WORD);
    // Check IO protection level depending on the cpu mode
    prot_check_io(cpu, port, size);
    if(is_in) {
        u32 v = io_read(cpu->io, port, size);
        exec_write_operand(cpu, insn, &insn->ops[0], v);
    } else {
        u32 v = exec_read_operand(cpu, insn, &insn->ops[1]);
        io_write(cpu->io, port, size, v);
    }
    string_advance(cpu, insn, size, !is_in, is_in);
    rep_finish(cpu, insn, false);
}
void op_movs(CPU *cpu, X86Insn *insn) {
    string_calculate(cpu, insn, OPST_MOVS);
}
void op_cmps(CPU *cpu, X86Insn *insn) {
    string_calculate(cpu, insn, OPST_CMPS);
}
void op_scas(CPU *cpu, X86Insn *insn) {
    string_calculate(cpu, insn, OPST_SCAS);
}
void op_lods(CPU *cpu, X86Insn *insn) {
    string_calculate(cpu, insn, OPST_LODS);
}
void op_stos(CPU *cpu, X86Insn *insn) {
    string_calculate(cpu, insn, OPST_STOS);
}
/* Input from port to string */
void op_ins(CPU *cpu, X86Insn *insn) {
    string_io(cpu, insn, true);
}
/* Output from port to string */
void op_outs(CPU *cpu, X86Insn *insn) {
    string_io(cpu, insn, false);
}
