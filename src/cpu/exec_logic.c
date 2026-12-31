// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Logical Operations *********************************************
 * @file exec_logic.c
 * @author Lubrin, Clarence, U.
 * @details Logical, bit test/scan, shift, rotate, SETcc and TEST handlers.
 */
#include "cpu/cpu.h"
#include "cpu/exec.h"

// Private OP enum only used inside the exec_logic.c file
// Used to switch to specific operation inside general static functions
// that calculates for logic, shift, rotates, etc.

/* Logic operation */
typedef enum {
    OPL_AND,
    OPL_OR,
    OPL_XOR,
    OPL_NOT,
} LogicOp;

/* Shift operation */
typedef enum {
    OPSH_SHL,   // Shift the bits of the operand upward
    OPSH_SAR,   // Shift the bits of the operand downward
    OPSH_SHR
} ShiftOp;

/* Rotate operation */
typedef enum {
    OPR_RCL,
    OPR_RCR,
    OPR_ROL,
    OPR_ROR
} RotateOp;

/* Shift double operation */
typedef enum {
    OPSD_SHLD,
    OPSD_SHRD
} ShiftDoubleOp;

static void logic_calculate(CPU *cpu, X86Insn *insn, u8 logic_op, bool write_enable, bool flag_update)  {
    // Fetch a and b operand values
    u32 a = 0;
    u32 b = 0;
    u32 r = 0;

    a = exec_read_operand(cpu, insn, &insn->ops[0]);
    if(logic_op != OPL_NOT)
        b = exec_read_operand(cpu, insn, &insn->ops[1]);

    // Calculate the logical statement based on the LogicOp enum
    if(logic_op == OPL_AND) r = a & b;
    if(logic_op == OPL_OR)  r = a | b;
    if(logic_op == OPL_XOR) r = a ^ b;
    if(logic_op == OPL_NOT) r = ~a;

    // Update flags based on the calculated values
    // This logic is shared with AND, OR, XOR, NOT
    // which have the same flags affected and calculations
    if(flag_update) {
        u32 size = insn->ops[0].size;
        u32 sign = 1u << (size*8 - 1);
        flags_set(cpu, EFLAGS_SF, r & sign);
        flags_set(cpu, EFLAGS_ZF, r == 0);
        flags_set(cpu, EFLAGS_PF, flags_parity_even(r));
        flags_set(cpu, EFLAGS_CF, false);
        flags_set(cpu, EFLAGS_OF, false);
    }

    if(write_enable) 
        exec_write_operand(cpu, insn, &insn->ops[0], r);
}
static void bitscan_calculate(CPU *cpu, X86Insn *insn, bool reverse_enabled) {
    // Scans the bit in the second word/dword operand starting with bit 0
    // ZF flag is cleared if all 0; otherwise ZF is set and the
    // destination register is loaded with the bit index of the first set bit.
    u32 a = exec_read_operand(cpu, insn, &insn->ops[0]);
    u32 b = exec_read_operand(cpu, insn, &insn->ops[1]);
    u32 reg = 0;
    if(a == 0) {
        flags_set(cpu, EFLAGS_ZF, true);
        // register would be undefined
    } else {
        u32 temp = (reverse_enabled) ? insn->ops[0].size - 1 : 0;
        flags_set(cpu, EFLAGS_ZF, false);
        while((b & (1u << temp)) == 0) {
            temp = (reverse_enabled) ? temp - 1 : temp + 1;
            reg = temp;
        }
    }
    // Write-back
    exec_write_operand(cpu, insn, &insn->ops[0], reg);
}
static void shift_calculate(CPU *cpu, X86Insn *insn, u8 shift_op) {
    u32 a = exec_read_operand(cpu, insn, &insn->ops[0]);    // src1
    u32 b = exec_read_operand(cpu, insn, &insn->ops[1]);    // src2

    u32 count = b & 0x1F; // Shift the count to 5 bits (0-31)
    if(count == 0) return;

    u8 size = insn->ops[0].size;
    u32 bits = size * 8;
    u32 sign = 1u << (size*8 - 1);

    u32 v = a;  // result
    s32 vs = (s32) exec_sign_extend(v, size, SIZE_DWORD);

    bool cf = flags_get(cpu, EFLAGS_CF);    // get old cf
    bool of = flags_get(cpu, EFLAGS_OF);
    if(shift_op == OPSH_SHL)
        // CF is high order bit of r/m
        cf = (count <= bits) ? (v >> (bits - count)) & 1 : 0;   
    else if(shift_op == OPSH_SAR)
        cf = (vs >> (count - 1)) & 1;   // CF is low order bit of r/m
    else if(shift_op == OPSH_SHR)
        cf = (v >> (count-1)) & 1;

    if(shift_op == OPSH_SHL)
        v = v << count;
    else if(shift_op == OPSH_SHR)
        v = v >> count;
    else if(shift_op == OPSH_SAR)
        v = vs >> count;
    
    u32 msb_orig = (a >> (bits-1)) & 1;      // SHR: OF = msb_orig
    u32 msb_res  = (v >> (bits-1)) & 1;      // SHL: OF = msb_res ^ cf
    // Determine overflow for various instructions
    if(count == 1) {
        if(shift_op == OPSH_SHL)
            // OF is high-order bit of r/m != CF
            of = msb_res ^ cf;
        else if(shift_op == OPSH_SAR)
            // OF is 0
            of = false;
        else if(shift_op == OPSH_SHR)
            // OF is high order bit of the operand
            of = msb_orig;
    }

    // Update the flags
    flags_set(cpu, EFLAGS_CF, cf);  // update the cf
    flags_set(cpu, EFLAGS_OF, of);  // update the o
    flags_set(cpu, EFLAGS_SF, v & sign);
    flags_set(cpu, EFLAGS_ZF, v == 0);
    flags_set(cpu, EFLAGS_PF, flags_parity_even(v));

    // Writeback
    exec_write_operand(cpu, insn, &insn->ops[0], v);
}
static void rotate_calculate(CPU *cpu, X86Insn *insn, u8 rotate_op) {
    u32 a = exec_read_operand(cpu, insn, &insn->ops[0]);    // src1
    u32 b = exec_read_operand(cpu, insn, &insn->ops[1]);    // src2

    u32 count = b & 0x1F;
    u8 size = insn->ops[0].size;
    u32 bits = size * 8;
    u32 v = a;  // result

    u32 temp = count;
    while(temp != 0) {
        if(rotate_op == OPR_ROL) {
            u8 tmpcf = (v >> (bits - 1)) & 1;
            v = v * 2 + tmpcf;
            temp = temp - 1;
            flags_set(cpu, EFLAGS_CF, tmpcf);
        }
        if(rotate_op == OPR_ROR) {
            u8 tmpcf = v & 1u;
            v = v / 2 + (tmpcf << (bits - 1));
            temp = temp - 1;
            flags_set(cpu, EFLAGS_CF, tmpcf);
        }
        u8 oldcf = (u8) flags_get(cpu, EFLAGS_CF);
        if(rotate_op == OPR_RCL) {
            u8 tmpcf = (v >> (bits - 1)) & 1;
            v = v * 2 + oldcf;
            temp = temp - 1;
            flags_set(cpu, EFLAGS_CF, tmpcf);;
        }
        if(rotate_op == OPR_RCR) {
            u8 tmpcf = v & 1u;
            v = v / 2 + (oldcf << (bits - 1));
            temp = temp - 1;
            flags_set(cpu, EFLAGS_CF, tmpcf);
        }
    }

    u32 msb = (v >> (bits - 1)) & 1;
    u32 msb_next = (v >> (bits - 2)) & 1;
    bool cf = flags_get(cpu, EFLAGS_CF);
    if(count == 1) {
        if(rotate_op == OPR_ROL || rotate_op == OPR_RCL) 
            flags_set(cpu, EFLAGS_OF, msb ^ cf);
        if(rotate_op == OPR_ROR || rotate_op == OPR_RCR)
            flags_set(cpu, EFLAGS_OF, msb ^ msb_next);
    }
    // else OF is undefined

    // Writeback
    exec_write_operand(cpu, insn, &insn->ops[0], v);
}
static void shift_double_calculate(CPU *cpu, X86Insn *insn, u8 shift_op) {
    u32 d = exec_read_operand(cpu, insn, &insn->ops[0]);
    u32 s = exec_read_operand(cpu, insn, &insn->ops[1]);
    u32 count = exec_read_operand(cpu, insn, &insn->ops[2]) & 0x1F;

    u8 size = insn->ops[0].size;
    u32 sign = 1u << (size*8 - 1);
    u32 n = size * 8;
    if(count == 0) return;

    u64 cat = 0;
    u32 r = 0;
    bool cf = flags_get(cpu, EFLAGS_CF);
    if(shift_op == OPSD_SHLD) {
        cat = (u64) d << n | s;     // DEST:SRC
        r = (cat << count) >> n;    // take right half
        cf = (cat >> (2*n - count)) & 1;
    } else if(shift_op == OPSD_SHRD) {
        cat = (u64) s << n | d;     // SRC:DEST
        r = cat >> count;           // take lower half
        cf = (cat >> (count - 1)) & 1;
    }
    r &= exec_size_mask(size);

    u32 msb_r = (r >> (n - 1)) & 1;
    u32 msb_d = (d >> (n - 1)) & 1;

    flags_set(cpu, EFLAGS_CF, cf);
    flags_set(cpu, EFLAGS_SF, r & sign);
    flags_set(cpu, EFLAGS_ZF, r == 0);
    flags_set(cpu, EFLAGS_PF, flags_parity_even(r));
    
    if(count == 1)
        flags_set(cpu, EFLAGS_OF, msb_r ^ msb_d);

    // Writeback
    exec_write_operand(cpu, insn, &insn->ops[0], r);
}

void op_and(CPU *cpu, X86Insn *insn) {
    logic_calculate(cpu, insn, OPL_AND, true, true);
}
void op_or(CPU *cpu, X86Insn *insn) {
    logic_calculate(cpu, insn, OPL_OR, true, true);
}
void op_xor(CPU *cpu, X86Insn *insn) {
    logic_calculate(cpu, insn, OPL_XOR, true, true);
}
void op_not(CPU *cpu, X86Insn *insn) {
    logic_calculate(cpu, insn, OPL_NOT, true, false);
}
void op_test(CPU *cpu, X86Insn *insn) {
    logic_calculate(cpu, insn, OPL_AND, false, true);
}
enum calc_bt_action {
    BT_ACTION_NONE,
    BT_ACTION_SET,
    BT_ACTION_RESET,
    BT_ACTION_COMPLEMENT
};
static void calc_bt(CPU *cpu, X86Insn *insn, u8 action) {
    u32 base = exec_read_operand(cpu, insn, &insn->ops[0]);
    u32 offset = exec_read_operand(cpu, insn, &insn->ops[1]);

    // Select the bit
    offset = offset % (insn->opsize * 8);
    u32 mask = 1u << offset;

    // CF is the old value of the bit, for all four
    flags_set(cpu, EFLAGS_CF, (base & mask) != 0);

    // Write back
    switch(action) {
        case BT_ACTION_NONE:        break;
        case BT_ACTION_SET:         exec_write_operand(cpu, insn, &insn->ops[0], base | mask);  break;
        case BT_ACTION_RESET:       exec_write_operand(cpu, insn, &insn->ops[0], base & ~mask); break;
        case BT_ACTION_COMPLEMENT:  exec_write_operand(cpu, insn, &insn->ops[0], base ^ mask);  break;
    }
}
/* Bit test saves the value of the bit indicated by base and bit offset to carry flag */
void op_bt(CPU *cpu, X86Insn *insn) {
    calc_bt(cpu, insn, BT_ACTION_NONE);
}
/* Bit test and reset. Stores bit test to CF then store 0 in the bit */
void op_bts(CPU *cpu, X86Insn *insn) {
    calc_bt(cpu, insn, BT_ACTION_SET);
}
/* Bit test and set. Stores bit test to CF then store 1 in the bit */
void op_btr(CPU *cpu, X86Insn *insn) {
    calc_bt(cpu, insn, BT_ACTION_RESET);
}
/* Bit test and complement. It saves the value indicated by base and bit offset into carry flag then complements the bit*/
void op_btc(CPU *cpu, X86Insn *insn) {
    calc_bt(cpu, insn, BT_ACTION_COMPLEMENT);
}
/* Bit scan forward */
void op_bsf(CPU *cpu, X86Insn *insn) {
    bitscan_calculate(cpu, insn, false);
}
/* Bit scan reverse. Start in the MSB to LSB. */
void op_bsr(CPU *cpu, X86Insn *insn) {
    bitscan_calculate(cpu, insn, true);
}
void op_shl(CPU *cpu, X86Insn *insn) {
    shift_calculate(cpu, insn, OPSH_SHL);
}
void op_shr(CPU *cpu, X86Insn *insn) {
    shift_calculate(cpu, insn, OPSH_SHR);
}
void op_sar(CPU *cpu, X86Insn *insn) {
    shift_calculate(cpu, insn, OPSH_SAR);
}
void op_rol(CPU *cpu, X86Insn *insn) {
    rotate_calculate(cpu, insn, OPR_ROL);
}
void op_ror(CPU *cpu, X86Insn *insn) {
    rotate_calculate(cpu, insn, OPR_ROR);
}
void op_rcl(CPU *cpu, X86Insn *insn) {
    rotate_calculate(cpu, insn, OPR_RCL);
}
void op_rcr(CPU *cpu, X86Insn *insn) {
    rotate_calculate(cpu, insn, OPR_RCR);
}
void op_shld(CPU *cpu, X86Insn *insn) {
    shift_double_calculate(cpu, insn, OPSD_SHLD);
}
void op_shrd(CPU *cpu, X86Insn *insn) {
    shift_double_calculate(cpu, insn, OPSD_SHRD);
}
void op_setcc(CPU *cpu, X86Insn *insn) {
    u32 cond = insn->opcode & 0x0F;
    exec_write_operand(cpu, insn, &insn->ops[0], cpu_test_condition(cpu, cond) ? 1 : 0);
}
