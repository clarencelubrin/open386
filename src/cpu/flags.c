// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* EFLAGS *********************************************
 * @file flags.c
 * @author Lubrin, Clarence, U.
 * @details EFLAGS and lazy status flags. cpu->eflags is only trustworthy for status flags when lazy.op == FLAGOP_NONE. Everything that reads/writes EFLAGS as a whole goes through wrapper functions.
 */
#include "cpu/cpu.h"
#include "cpu/exec.h"
#include "cpu/protection.h"

const char *const x86_cond_names[16] = {"O", "NO", "B", "NB", "E", "NE", "BE", "NBE",
                                        "S", "NS", "P", "NP", "L", "NL", "LE", "NLE"};
/* Check if flagop op have old records that needs to be unchanged */
static bool flagop_is_partial(enum flag_op op) {
    return op == FLAGOP_INC || op == FLAGOP_DEC ||
           op == FLAGOP_ROL || op == FLAGOP_ROR ||
           op == FLAGOP_RCL || op == FLAGOP_RCR ||
           op == FLAGOP_BT || op == FLAGOP_BSF_BSR ||
           op == FLAGOP_MUL || op == FLAGOP_IMUL;
}
u32 cpu_get_eflags(CPU *cpu) {
    flags_materialize(cpu);
    return cpu->eflags | EFLAGS_RSVD1;
}
void cpu_set_eflags(CPU *cpu, u32 value, u32 mask) {
    flags_materialize(cpu);                                 // Materialize
    cpu->eflags = (cpu->eflags & ~mask) | (value & mask);   // Apply the mask
    cpu->eflags = (cpu->eflags | EFLAGS_RSVD1);             // Force bit 1 on
    // Clear lazy.op
    cpu->lazy.op = FLAGOP_NONE; // eflags now holds the status flag
    // Bits 3, 5 and 15 are reserved and read as 0. They stay 0 as long as no caller puts them in a mask.
}
/* Records to the cpu->lazy flag struct in order to be materialized later when accessed. */
void flags_set_lazy(CPU *cpu, enum flag_op op, u8 size, u32 src1, u32 src2, u32 result, u32 aux) {
    if(op == FLAGOP_NONE) {
        LOG(LOG_ERROR, LOGC_CPU, "flags_set_lazy opcode %d instruction is invalid ", cpu->lazy.op);
        abort();
    }
    if(flagop_is_partial(op))   // INC, DEC, rotates, BT, BSF/BSR, MUL/IMUL
        flags_materialize(cpu); // the flags it preserves must be real in eflags first

    u32 mask = exec_size_mask(size);
    // store op, size, src & mask, src2 & mask, result & mask, aux
    cpu->lazy = (LazyFlags) {
        .op = op,
        .size = size,
        .src1 = src1 & mask,
        .src2 = src2 & mask,
        .result = result & mask,
        .aux = aux
    };
}
void flags_materialize(CPU *cpu) {
    if(cpu->lazy.op == FLAGOP_NONE) return;

    u32 computed_bits = 0;

    // take local copies of lazy flags
    enum flag_op op = cpu->lazy.op;
    u8 size = cpu->lazy.size;
    u32 src1 = cpu->lazy.src1;
    u32 src2 = cpu->lazy.src2;
    u32 r = cpu->lazy.result;
    u32 cin = cpu->lazy.aux;

    u32 bits = size * 8;
    u32 sign = 1u << (bits - 1);

    // Compute CF, PF, AF, ZF, SF, OF from lazy {op, size, src1, src2, result, aux}
    // Compute for shared flags
    if(r == 0)                      computed_bits |= EFLAGS_ZF;
    if(r & sign)                    computed_bits |= EFLAGS_SF;
    if(flags_parity_even(r & 0xFF)) computed_bits |= EFLAGS_PF;

    // Compute cf, af, and of, as boolean, then set bits after the switch
    bool cf = false, af = false, of = false;
    u32 keep = 0;
    switch(op) {
        case FLAGOP_ADD: 
        case FLAGOP_ADC: {
            if(op == FLAGOP_ADD) cf = r < src1;
            if(op == FLAGOP_ADC) cf = ((u64)src1 + src2 + cin) >> bits;
            af = (src1 ^ src2 ^ r) & 0x10;
            of = (src1 ^ r) & (src2 ^ r) & sign;
            break;
        }
        case FLAGOP_SUB:
        case FLAGOP_SBB: {
            if(op == FLAGOP_SUB) cf = src1 < src2;
            if(op == FLAGOP_SBB) cf = (u64)src1 < (u64)src2 + cin;
            af = (src1 ^ src2 ^ r) & 0x10;
            of = (src1 ^ src2) & (src1 ^ r) & sign;
            break;
        }
        // opcode INC/DEC preserve CF. When they set up lazy state, they must first materialize the previous op
        // so the old CF is in EFLAGS
        case FLAGOP_INC: {
            af = (src1 ^ src2 ^ r) & 0x10;
            of = (src1 ^ r) & (src2 ^ r) & sign;
            keep |= EFLAGS_CF;
            break;
        }
        case FLAGOP_DEC:
        case FLAGOP_NEG: {
            af = (src1 ^ src2 ^ r) & 0x10;
            of = (src1 ^ src2) & (src1 ^ r) & sign;
            if(op == FLAGOP_DEC) keep |= EFLAGS_CF;
            if(op == FLAGOP_NEG) cf = src2 != 0;
            break;
        }
        case FLAGOP_LOGIC: {
            cf = false; af = false; of = false; break;
        }
        default: {
            LOG(LOG_ERROR, LOGC_CPU, "flag_materialize opcode %d instruction not supported ", cpu->lazy.op);
            abort();
        }
    }

    if(cf) computed_bits |= EFLAGS_CF;
    if(af) computed_bits |= EFLAGS_AF;
    if(of) computed_bits |= EFLAGS_OF;

    u32 changing = EFLAGS_STATUS_MASK & ~keep;
    cpu->eflags = (cpu->eflags & ~changing) | computed_bits;
    cpu->lazy.op = FLAGOP_NONE;
}
bool flags_get(CPU *cpu, u32 flag_bit) {
    if(flag_bit & EFLAGS_STATUS_MASK) flags_materialize(cpu);
    return (cpu->eflags & flag_bit) != 0;
}
void flags_set(CPU *cpu, u32 flag_bit, bool value) {
    if(flag_bit & EFLAGS_STATUS_MASK) flags_materialize(cpu);
    // Set or clear bit in EFLAG
    if(value) cpu->eflags |= flag_bit;
    else      cpu->eflags &= (~flag_bit);
}
bool cpu_test_condition(CPU *cpu, enum x86_cond cond) {
    flags_materialize(cpu); // materialize once
    bool r = false;
    u32 eflags = cpu->eflags;
    bool of = (eflags & EFLAGS_OF) != 0;
    bool cf = (eflags & EFLAGS_CF) != 0;
    bool zf = (eflags & EFLAGS_ZF) != 0;
    bool sf = (eflags & EFLAGS_SF) != 0;
    bool pf = (eflags & EFLAGS_PF) != 0;
    switch(cond >> 1) {
        case 0: r = of; break;
        case 1: r = cf ; break;
        case 2: r = zf; break;
        case 3: r = cf || zf; break;
        case 4: r = sf; break;
        case 5: r = pf; break;
        case 6: r = sf != of; break;
        case 7: r = zf || (sf != of); break;
        default: {
            LOG(LOG_ERROR, LOGC_CPU, "cpu_test_condition cond %d instruction is invalid ", cond);
            abort();
        }
    }
    return r ^ (cond & 1);
}
/* PF is set when the low byte of the result has an even number of 1 bits */
bool flags_parity_even(u8 v) {
    v ^= v >> 4;
    v ^= v >> 2;
    v ^= v >> 1;
    return (v & 1) == 0;
}
u32 flags_popf_writable_mask(CPU *cpu, u8 opsize) {
    u32 mask;
    switch(cpu_get_mode(cpu)) {
        case CPU_MODE_REAL: {
            // Real mode runs at CPL 0, so IOPL and IF are writable
            mask = (EFLAGS_STATUS_MASK | EFLAGS_TF | EFLAGS_IF | EFLAGS_DF | EFLAGS_IOPL_MASK | EFLAGS_NT);
            if(opsize == 4) mask |= EFLAGS_RF;
            // post-386 bits (AC, ID)
            // Add only if the model has the feature
            return mask;
        }
        case CPU_MODE_PROTECTED:
            // Protected rules
            // IOPL is altered only when executing at cpl=0
            // IF is altered only if iopl <= cpl
            mask = (EFLAGS_STATUS_MASK | EFLAGS_TF | EFLAGS_DF | EFLAGS_NT);
            if(opsize == 4)            mask |= EFLAGS_RF;
            if(cpu_get_cpl(cpu) == 0)  mask |= EFLAGS_IOPL_MASK;
            if(prot_iopl_permits(cpu)) mask |= EFLAGS_IF;
            return mask;
        case CPU_MODE_V8086:
            // V86 rules
            O386_STUB_TODO(M5);
            break;
    }
    LOG(LOG_ERROR, LOGC_CPU, "flags_popf_writable_mask cpu mode unknown, currently set to %d", cpu_get_mode(cpu));
    abort();
}
