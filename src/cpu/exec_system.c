// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* System Operations *********************************************
 * @file exec_system.c
 * @author Lubrin, Clarence, U.
 * @details System instruction handlers.
 */
#include "cpu/cpu.h"
#include "cpu/exec.h"
#include "cpu/protection.h"
#include "cpu/memaccess.h"
#include "io/ioport.h"

static void load_desc_table(CPU *cpu, X86Insn *insn, bool is_global) {
    Operand *m = &insn->ops[0];
    u32 limit = cpu_read(cpu, m->seg, m->ea, SIZE_WORD);
    u32 base = cpu_read(cpu, m->seg, m->ea + 2, SIZE_DWORD);

    // Mask the base if SIZE_WORD
    if(insn->opsize == SIZE_WORD)   base &= 0x00FFFFFF;
    // Update the descriptor table
    DescTableReg n = (DescTableReg) {.base = base, .limit = limit};
    if(is_global)   cpu->gdtr = n;
    else            cpu->idtr = n;
}

static void store_desc_table(CPU *cpu, X86Insn *insn, bool is_global) {
    Operand *m = &insn->ops[0];
    u32 limit = (is_global) ? cpu->gdtr.limit : cpu->idtr.limit;
    u32 base  = (is_global) ? cpu->gdtr.base : cpu->idtr.base;

    // Mask the base if SIZE_WORD
    if(insn->opsize == SIZE_WORD)   base &= 0x00FFFFFF;

    cpu_write(cpu, m->seg, m->ea, SIZE_WORD, limit);
    cpu_write(cpu, m->seg, m->ea + 2, SIZE_DWORD, base);
}

/* Load global descriptor table register */
void op_lgdt(CPU *cpu, X86Insn *insn) {
    load_desc_table(cpu, insn, true);
}
/* Load local descriptor table register */
void op_lidt(CPU *cpu, X86Insn *insn) {
    load_desc_table(cpu, insn, false);
}
/* Store global descriptor table register */
void op_sgdt(CPU *cpu, X86Insn *insn) {
    store_desc_table(cpu, insn, true);
}
/* Store local descriptor table register */
void op_sidt(CPU *cpu, X86Insn *insn) {
    store_desc_table(cpu, insn, false);
}
/* Load local descriptor table register */
void op_lldt(CPU *cpu, X86Insn *insn) {
    u32 sel = exec_read_operand(cpu, insn, &insn->ops[0]);
    ldtr_load(cpu, sel & 0xFFFF);
}
/* Store local descriptor table register */
void op_sldt(CPU *cpu, X86Insn *insn) {
    // Store the LDTR selector, a null load leaves the null selector here
    exec_write_operand(cpu, insn, &insn->ops[0], cpu->ldtr.selector);
}
/* Load task register */
void op_ltr(CPU *cpu, X86Insn *insn) {
    u32 sel = exec_read_operand(cpu, insn, &insn->ops[0]);
    tr_load(cpu, sel & 0xFFFF);
}
/* Store task register */
void op_str(CPU *cpu, X86Insn *insn) {
    exec_write_operand(cpu, insn, &insn->ops[0], cpu->tr.selector);
}
/* Load machine status word */
void op_lmsw(CPU *cpu, X86Insn *insn) {
    u32 src = exec_read_operand(cpu, insn, &insn->ops[0]);
    u32 old = cpu->cr[CREG_CR0];
    u32 new = (old & ~CR0_MSW_MASK) | (src & CR0_MSW_MASK);
    new |= old & CR0_PE;
    cpu_write_cr0(cpu, new);
}
/* Store machine status word */
void op_smsw(CPU *cpu, X86Insn *insn) {
    exec_write_operand(cpu, insn, &insn->ops[0], cpu->cr[0] & 0xFFFF);
}
/* Clear task-switched flag in CR0 */
void op_clts(CPU *cpu, X86Insn *insn) {
    u32 new_cr0 = cpu->cr[CREG_CR0] & ~CR0_TS;
    cpu_write_cr0(cpu, new_cr0);
}
/* Move control register*/
void op_mov_cr(CPU *cpu, X86Insn *insn) {
    u8 n = (insn->ops[0].kind == OPK_CREG) ?
                insn->ops[0].reg : insn->ops[1].reg;
    u8 reg = (insn->ops[0].kind == OPK_REG) ?
            insn->ops[0].reg : insn->ops[1].reg;
    // If CR is not 0, 2, or 3
    // CR4 only with pentium feature
    if(!(n == 0 || n == 2 || n == 3 || (n == 4 && cpu_has_feature(cpu, CPUF_CR4))))
        cpu_raise_exception(cpu, EXC_UD, 0);
    if(insn->opcode == 0x20)
        cpu_set_reg(cpu, reg, SIZE_DWORD, cpu_read_cr(cpu, n));
    else {
        u32 v = cpu_get_reg(cpu, reg, SIZE_DWORD);
        if(n == 0) cpu_write_cr0(cpu, v);
        if(n == 3) cpu_write_cr3(cpu, v);
        if(n == 2) cpu->cr[CREG_CR2] = v;
    }
}
void op_mov_dr(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
void op_mov_tr(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
/* Load Access Rights */
void op_lar(CPU *cpu, X86Insn *insn) {
    // Verify that a pointer refers to a segment of the proper privilege level and type.
    // The descriptor must be visible at the privilege level (maximum of CPL and RPL).
    // The selector is the source operand, the destination is the register
    u32 selector = exec_read_operand(cpu, insn, &insn->ops[1]);

    DescriptorRaw raw;
    SegmentDescriptor desc;
    // Once loaded, the access-rights can be tested
    // No access-rights value is returned (and ZF cleared) if RPL or CPL > DPL, or if selector is outside table range
    // Conforming code segment may be accessed from any privilege level
    if(!(prot_validate_descriptor(cpu, selector, &desc, &raw) && prot_lar_allowed(cpu, &desc, SEL_RPL(selector)))) {
        flags_set(cpu, EFLAGS_ZF, false);
        return;
    }
    // If the descriptor is visible, LAR obtains masked form
    // which is stored into the specified 32-bit destination registers
    u32 value = raw.hi & 0x00F0FF00;

    if(insn->opsize == SIZE_DWORD)
        exec_write_operand(cpu, insn, &insn->ops[0], value);
    else
        exec_write_operand(cpu, insn, &insn->ops[0], value & 0xFF00);

    // Set ZF=1
    flags_set(cpu, EFLAGS_ZF, true);
}
/* Load Segment Limit */
void op_lsl(CPU *cpu, X86Insn *insn) {
    // Test the limit of a descriptor
    // The selector is the source operand, the destination is the register
    u32 selector = exec_read_operand(cpu, insn, &insn->ops[1]);

    DescriptorRaw raw;
    SegmentDescriptor desc;
    // If descriptor is visible at CPL, load the specified 32-bit register with
    // a 32-bit, byte granular, unscrambled limit that is calculated from fragmented limit fields
    // and the G-bit of that descriptor
    // Can only be done for segments. Gate descriptors are inaccessible
    // ZF is set if loading was performed, otherwise ZF is cleared
    if(!(prot_validate_descriptor(cpu, selector, &desc, &raw) && prot_lsl_allowed(cpu, &desc, SEL_RPL(selector)))) {
        flags_set(cpu, EFLAGS_ZF, false);
        return;
    }

    u32 value = desc.limit;

    if(insn->opsize == SIZE_DWORD)
        exec_write_operand(cpu, insn, &insn->ops[0], value);
    else
        exec_write_operand(cpu, insn, &insn->ops[0], value & 0xFFFF);

    // Set ZF=1
    flags_set(cpu, EFLAGS_ZF, true);
}
/* Verify for Reading */
void op_verr(CPU *cpu, X86Insn *insn) {
    // Verifies a segment for reading and loads ZF with 1
    // if that segment is readable from the CPL
    u32 selector = exec_read_operand(cpu, insn, &insn->ops[0]);
    DescriptorRaw raw;
    SegmentDescriptor desc;
    // Checks that the selector points to a descriptor with bounds of the GDT/LDT
    // and perform protection check based on the RPL and DPL
    bool ok = prot_validate_descriptor(cpu, selector, &desc, &raw) && prot_verr_allowed(cpu, &desc, SEL_RPL(selector));
    flags_set(cpu, EFLAGS_ZF, ok);
}
/* Verify for Writing */
void op_verw(CPU *cpu, X86Insn *insn) {
    // Verify a segment for writing and loads ZF if the result
    // of the writability check is positive.
    u32 selector = exec_read_operand(cpu, insn, &insn->ops[0]);
    DescriptorRaw raw;
    SegmentDescriptor desc;
    // Checks that the selector points to a descriptor with bounds of the GDT/LDT
    // and perform protection check based on the RPL and DPL
    bool ok = prot_validate_descriptor(cpu, selector, &desc, &raw) && prot_verw_allowed(cpu, &desc, SEL_RPL(selector));
    flags_set(cpu, EFLAGS_ZF, ok);
}
/* Adjust Requestor's Privilege Level */
void op_arpl(CPU *cpu, X86Insn *insn) {
    // Adjusts the RPL field of a selector to become the larger of its
    // original value and the value of the RPL field in a specific register.
    u32 dest = exec_read_operand(cpu, insn, &insn->ops[0]);
    u32 src  = exec_read_operand(cpu, insn, &insn->ops[1]);
    if(SEL_RPL(dest) < SEL_RPL(src)) {
        exec_write_operand(cpu, insn, &insn->ops[0], (dest & ~3) | SEL_RPL(src));
        flags_set(cpu, EFLAGS_ZF, true);
    }
    else {
        flags_set(cpu, EFLAGS_ZF, false);
    }
}
void op_hlt(CPU *cpu, X86Insn *insn) {
    // Set halted state to true
    // call halt hook function if present
    cpu->halted = true;
    if(cpu->hooks.halt != NULL) cpu->hooks.halt(cpu->hooks.ctx);
}

/* Input from port */
void op_in(CPU *cpu, X86Insn *insn) {
    u8 size = insn->ops[0].size;
    u32 port = exec_read_operand(cpu, insn, &insn->ops[1]);

    // Check protection rules depending on the cpu mode
    prot_check_io(cpu, port, size);

    // Read the io then writeback to effective address
    u32 v = io_read(cpu->io, port, size);
    exec_write_operand(cpu, insn, &insn->ops[0], v);
}
/* Output from port */
void op_out(CPU *cpu, X86Insn *insn) {
    u8 size = insn->ops[1].size;
    u32 port = exec_read_operand(cpu, insn, &insn->ops[0]);

    // Check protection rules depending on the cpu mode
    prot_check_io(cpu, port, size);

    // Read the operand then writeback to io
    u32 v = exec_read_operand(cpu, insn, &insn->ops[1]);
    io_write(cpu->io, port, size, v);
}
