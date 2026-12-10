/********************************************* String Operations *********************************************
 * @file exec_string.c
 * @author Lubrin, Clarence, U.
 * @details String operation handlers.
 */
#include "cpu/cpu.h"
#include "cpu/exec.h"
#include "cpu/memaccess.h"

typedef enum {
    OPST_MOVS,
    OPST_CMPS,
    OPST_SCAS,
    OPST_LODS,
    OPST_STOS
} StringOp;

/* Move data from string to string */
static void string_calculate(CPU *cpu, X86Insn *insn, u8 str_op) {
    // Handle prefix REP
    u32 cx = cpu_get_reg(cpu, REG_ECX, insn->addrsize);
    if(insn->rep && cx == 0) return;
    
    u32 src_idx = 0, dst_idx = 0;
    if(str_op != OPST_STOS)
        src_idx = cpu_get_reg(cpu, REG_ESI, insn->addrsize);
    if(str_op != OPST_LODS)
        dst_idx = cpu_get_reg(cpu, REG_EDI, insn->addrsize);

    u8 size = insn->ops[0].size;    // get size from spec_size for Xb/Yb

    // Write memory from src_idx to dst_idx
    if(str_op == OPST_MOVS) {
        u32 v = cpu_read(cpu, insn->ops[1].seg, src_idx, size);
        cpu_write(cpu, SEG_ES, dst_idx, size, v);
    }
    // Compare dst with src
    if(str_op == OPST_CMPS || str_op == OPST_SCAS)
        op_cmp(cpu, insn);
    if(str_op == OPST_STOS || str_op == OPST_LODS)
        op_mov(cpu, insn);

    // Determine if direction is inc or dec
    u32 inc_dec = 0;
    if(flags_get(cpu, EFLAGS_DF) == 0) inc_dec = size;
    else inc_dec = -size;

    if(str_op != OPST_STOS)
        src_idx += inc_dec;
    if(str_op != OPST_LODS)
        dst_idx += inc_dec;

    // Writeback for special case first before for the
    // normal cases with writeback for both src and dest registers
    if(str_op == OPST_SCAS || str_op == OPST_STOS) {
        cpu_set_reg(cpu, REG_EDI, insn->addrsize, dst_idx);
    } else if(str_op == OPST_LODS) {
        cpu_set_reg(cpu, REG_ESI, insn->addrsize, src_idx);
    } else {
        // Writeback for the source and dest index
        cpu_set_reg(cpu, REG_ESI, insn->addrsize, src_idx);
        cpu_set_reg(cpu, REG_EDI, insn->addrsize, dst_idx);
    }

    // Iterate CX if there is REP prefix
    bool zf = flags_get(cpu, EFLAGS_ZF);
    bool zf_want = (insn->rep == PREFIX_REP);
    if(insn->rep) {
        cx -= 1;
        cpu_set_reg(cpu, REG_ECX, insn->addrsize, cx);
        if(cx != 0 && ((str_op != OPST_CMPS && str_op != OPST_SCAS) || zf == zf_want)) 
            cpu->eip = cpu->cur.start_eip;
    }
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
    O386_STUB_TODO(M1);
}
/* Output from port to string */
void op_outs(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
