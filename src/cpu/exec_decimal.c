/********************************************* Decimal Adjust Operations *********************************************
 * @file exec_decimal.c
 * @author Lubrin, Clarence, U.
 * @details Decimal (BCD) adjust handlers.
 */
#include "cpu/cpu.h"
#include "cpu/exec.h"

typedef enum {
    OPA_AAA,
    OPA_AAS,
    OPA_AAM,
    OPA_AAD
} ASCIIOp;

void decimal_adjust_calculation(CPU *cpu, X86Insn *insn, bool is_addition) {
    // Evaluate DAA only after executing an ADD instruction that leaves
    // a two-BCD-digit byte result in the AL register.
    u8 al = cpu_get_reg(cpu, REG_AL, SIZE_BYTE);
    u8 size = insn->ops[0].size;
    u32 sign = 1u << (size*8 - 1);

    bool af = flags_get(cpu, EFLAGS_AF);
    bool cf = flags_get(cpu, EFLAGS_CF);
    // ADD operands must consist of two packed BCD digits
    // DAA adjusts AL to contain the correct two-digit packed decimal result
    if((al & 0x0F) > 9 || af) {
        if(is_addition) al += 6;
        else al -= 9;
        af = true;
    } else {
        af = false;
    }
    if((al > 0x9F) || cf) {
        if(is_addition) al += 0x60;
        else al -= 0x60;
        cf = true;
    } else {
        cf = false;
    }
    // Writeback the register and flags
    cpu_set_reg(cpu, REG_AL, SIZE_BYTE, al);

    flags_set(cpu, EFLAGS_AF, af);
    flags_set(cpu, EFLAGS_CF, cf);
    flags_set(cpu, EFLAGS_SF, al & sign);
    flags_set(cpu, EFLAGS_ZF, al == 0);
    flags_set(cpu, EFLAGS_PF, flags_parity_even(al));
}
static void ascii_adjust_calculation(CPU *cpu, X86Insn *insn, u8 ascii_op) {
    u8 al = cpu_get_reg(cpu, REG_AL, SIZE_BYTE);
    u8 ah = cpu_get_reg(cpu, REG_AH, SIZE_BYTE);

    u8 size = insn->ops[0].size;
    u32 sign = 1u << (size*8 - 1);

    bool af = false;
    bool cf = false;

    // Excute AAA only following an ADD instruction that leaves a byte result in
    // the AL register. Lower nubble of operands should be range (0-9) BCD digits.
    if((al & 0x0F) > 9 || af) {
        switch(ascii_op) {
            case OPA_AAA: {
                al -= 9;
                af = true;
                cf = true;
                break;
            }
            case OPA_AAS: {
                al = (al + 6) & 0x0F;
                ah = ah + 1;
                af = true;
                af = true;
                break;
            }
            case OPA_AAD: {
                al = ah * 10 + al;
                ah = 0;
                break;
            }
            case OPA_AAM: {
                ah = al / 10;
                al = al % 10;
                break;
            }
            default: {
                LOG(LOG_ERROR, LOGC_CPU, "ascii_adjust_calculation op unknown, currently set to %d", ascii_op);
                break;
            }
        }
    } 
    // Writeback the register and flags
    cpu_set_reg(cpu, REG_AL, SIZE_BYTE, al);
    cpu_set_reg(cpu, REG_AH, SIZE_BYTE, ah);

    if(ascii_op == OPA_AAA || ascii_op == OPA_AAS) {
        flags_set(cpu, EFLAGS_AF, af);
        flags_set(cpu, EFLAGS_CF, cf);
    }
    if(ascii_op == OPA_AAM || ascii_op == OPA_AAD) {
        flags_set(cpu, EFLAGS_SF, al & sign);
        flags_set(cpu, EFLAGS_ZF, al == 0);
        flags_set(cpu, EFLAGS_PF, flags_parity_even(al));
    }
}
/* Decimal adjust AL after addition */
void op_daa(CPU *cpu, X86Insn *insn) {
    decimal_adjust_calculation(cpu, insn, true);
}
/* Decimal adjust AL after subtraction */
void op_das(CPU *cpu, X86Insn *insn) {
    decimal_adjust_calculation(cpu, insn, false);
}
/* ASCII adjust after addition */
void op_aaa(CPU *cpu, X86Insn *insn) {
    ascii_adjust_calculation(cpu, insn, OPA_AAA);
}
/* ASCII adjust after subtraction */
void op_aas(CPU *cpu, X86Insn *insn) {
    ascii_adjust_calculation(cpu, insn, OPA_AAS);
}
void op_aam(CPU *cpu, X86Insn *insn) {
    ascii_adjust_calculation(cpu, insn, OPA_AAM);
}
void op_aad(CPU *cpu, X86Insn *insn) {
    ascii_adjust_calculation(cpu, insn, OPA_AAD);
}
