// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Arithmetic Operations *********************************************
 * @file exec_arith.c
 * @author Lubrin, Clarence, U.
 * @details Binary arithmetic handlers.
 */
#include "cpu/cpu.h"
#include "cpu/exec.h"

static void alu_calculate(CPU *cpu, X86Insn *insn, enum flag_op op, bool write_back) {
    Operand *ops = insn->ops;
    u8 size = ops[0].size;
    u32 a = 0, b = 0;
    
    // Fetch a and b operand values
    a = exec_read_operand(cpu, insn, &ops[0]);
    if(op != FLAGOP_INC && op != FLAGOP_DEC && op != FLAGOP_NEG)
        b = exec_read_operand(cpu, insn, &ops[1]);

    u32 cin = (op == FLAGOP_ADC) || (op == FLAGOP_SBB) ? flags_get(cpu, EFLAGS_CF) : 0;
    u32 r = 0;
    if(op == FLAGOP_ADD || op == FLAGOP_ADC)
        r = a + b + cin;
    if(op == FLAGOP_SUB || op == FLAGOP_SBB)
        r = a - b - cin;
    if(op == FLAGOP_INC) {
        b = 1;
        r = a + b;
    }
    if(op == FLAGOP_DEC) {
        b = 1;
        r = a - b;
    }
    if(op == FLAGOP_NEG) {
        b = a; // src2 = a
        a = 0;
        r = a - b;
    }
    // Write if it is not a CMP instruction
    if(write_back)
        exec_write_operand(cpu, insn, &ops[0], r);
    // Lazy update flags
    flags_set_lazy(cpu, op, size, a, b, r, cin);
}
void op_add(CPU *cpu, X86Insn *insn) {
    alu_calculate(cpu, insn, FLAGOP_ADD, true);
}
void op_adc(CPU *cpu, X86Insn *insn) {
    alu_calculate(cpu, insn, FLAGOP_ADC, true);
}
void op_sub(CPU *cpu, X86Insn *insn) {
    alu_calculate(cpu, insn, FLAGOP_SUB, true);
}
void op_sbb(CPU *cpu, X86Insn *insn) {
    alu_calculate(cpu, insn, FLAGOP_SBB, true);
}
void op_cmp(CPU *cpu, X86Insn *insn) {
    alu_calculate(cpu, insn, FLAGOP_SUB, false);
}
void op_inc(CPU *cpu, X86Insn *insn) {
    alu_calculate(cpu, insn, FLAGOP_INC, true);
}
void op_dec(CPU *cpu, X86Insn *insn) {
    alu_calculate(cpu, insn, FLAGOP_DEC, true);
}
void op_neg(CPU *cpu, X86Insn *insn) {
    alu_calculate(cpu, insn, FLAGOP_NEG, true);
}
static void store_wide_registers(CPU *cpu, u8 size, u32 lo, u32 hi) {
     if(size == SIZE_BYTE) {
        cpu_set_reg(cpu, REG_AL, SIZE_BYTE, lo);
        cpu_set_reg(cpu, REG_AH, SIZE_BYTE, hi);
    } else {
        cpu_set_reg(cpu, REG_EAX, size, lo);
        cpu_set_reg(cpu, REG_EDX, size, hi);
    }
}
void op_mul(CPU *cpu, X86Insn *insn) {
    Operand *ops = insn->ops;
    u8 size = ops[0].size;              // size of operands
    u32 mask = exec_size_mask(size);    // get mask based on size
    u32 bits = size * 8;
    // Calculate the product
    u64 prod = (u64) cpu_get_reg(cpu, REG_EAX, size) * exec_read_operand(cpu, insn, &ops[0]);
    // Split to low and high bit
    u32 lo = prod & mask;
    u32 hi = (prod >> bits) & mask;
    store_wide_registers(cpu, size, lo, hi);
    flags_set(cpu, EFLAGS_CF, hi != 0);
    flags_set(cpu, EFLAGS_OF, hi != 0);
}
void op_imul(CPU *cpu, X86Insn *insn) {
    Operand *ops = insn->ops;
    u8 size = ops[0].size;              // size of operands
    u32 mask = exec_size_mask(size);    // get mask based on size
    u32 bits = size * 8;
    u32 a = 0, b = 0;
    if(insn->op_count == 1) {
        a = cpu_get_reg(cpu, REG_EAX, size);
        b = exec_read_operand(cpu, insn, &ops[0]);
    } else if(insn->op_count == 2) {
        a = exec_read_operand(cpu, insn, &ops[0]);
        b = exec_read_operand(cpu, insn, &ops[1]);
    } else if(insn->op_count == 3) {
        a = exec_read_operand(cpu, insn, &ops[1]);
        b = exec_read_operand(cpu, insn, &ops[2]);
    }
    // Sign-extend operands a and b
    s64 sa = (s64)(s32)exec_sign_extend(a, size, SIZE_DWORD);
    s64 sb = (s64)(s32)exec_sign_extend(b, size, SIZE_DWORD);
    s64 prod = sa * sb;
    u32 lo = prod & mask;
    u32 hi = (prod >> bits) & mask;
    // Save the calculated value
    if(insn->op_count == 1)
        store_wide_registers(cpu, size, lo, hi);
    else
        exec_write_operand(cpu, insn, &ops[0], lo);
    bool flag = ((s32)exec_sign_extend(lo, size, SIZE_DWORD) != prod);
    flags_set(cpu, EFLAGS_CF, flag);
    flags_set(cpu, EFLAGS_OF, flag);
}
static u64 get_dividend(CPU *cpu, u8 size) {
    if(size == 1) return cpu_get_reg(cpu, REG_EAX, SIZE_WORD);
    if(size == 2) return cpu_get_reg(cpu, REG_EDX, SIZE_WORD) << 16 | cpu_get_reg(cpu, REG_EAX, SIZE_WORD);
    if(size == 4) return (u64)cpu_get_reg(cpu, REG_EDX, SIZE_DWORD) << 32 | cpu_get_reg(cpu, REG_EAX, SIZE_DWORD);
    // Log then abort the error
    LOG(LOG_ERROR, LOGC_CPU, "invalid dividend size operand size %d", size);
    abort();
}
void op_div(CPU *cpu, X86Insn *insn) {
    Operand *ops = insn->ops;
    u8 size = ops[0].size;              // size of operands
    u32 mask = exec_size_mask(size);    // get mask based on size
    
    // Get dividend and divisor
    // Raise #DE for division by zero
    u64 dividend = get_dividend(cpu, size);
    u64 d = exec_read_operand(cpu, insn, &ops[0]);
    if(d == 0) cpu_raise_exception(cpu, EXC_DE, 0);

    // calculate division and remainder
    u64 q = dividend / d;
    u64 r = dividend % d;

    if(q > mask) cpu_raise_exception(cpu, EXC_DE, 0);
    store_wide_registers(cpu, size, q, r);
}
void op_idiv(CPU *cpu, X86Insn *insn) {
    Operand *ops = insn->ops;
    u8 size = ops[0].size;              // size of operands
    u32 bits = size * 8;

    // Get dividend and divisor
    // Raise #DE for division by zero
    u64 raw_dividend = get_dividend(cpu, size);
    u64 raw_divisor = exec_read_operand(cpu, insn, &ops[0]);
    // sign extend the raw dividend and raw divisor
    s64 dividend = 1, d = 1;
    if(size == 1) dividend = (s64)(s16)raw_dividend;
    if(size == 2) dividend = (s64)(s32)raw_dividend;
    if(size == 4) dividend = (s64)raw_dividend;
    d = (s64)(s32)exec_sign_extend(raw_divisor, size, SIZE_DWORD);

    // Two checks before dividing
    // Check for division by zero and integer overflow
    if(d == 0) cpu_raise_exception(cpu, EXC_DE, 0);
    if(dividend == INT64_MIN && d == -1) cpu_raise_exception(cpu, EXC_DE, 0);

    // Calculate division
    s64 q = dividend / d;
    s64 r = dividend % d;

    // Calculate minimum and maximum values depending on the size
    // if q is less than the min or q exceeds max, raise #DE
    s64 min = -((s64)1 << (bits - 1));
    s64 max = -min - 1;

    if(q < min || q > max) cpu_raise_exception(cpu, EXC_DE, 0);
    
    // store to appropriate two registers
    store_wide_registers(cpu, size, (u32)q, (u32)r);
}
