/********************************************* Protection Tests *********************************************
 * @file test_protection.c
 * @author Lubrin, Clarence, U.
 * @details Protected-mode control transfer tests: far jump to a code segment, privilege rules for
 *          conforming and nonconforming segments, faults and their error codes.
 */
#include "test.h"
#include "cpu/cpu.h"
#include "cpu/segment.h"
#include "cpu/protection.h"
#include "cpu_fixture.h"

/* write a raw descriptor into the entry of a descriptor table that selector points to */
static void write_table_entry(CPU *cpu, u32 table_base, u16 selector, u32 hi, u32 lo) {
    u32 entry_address = table_base + SEL_INDEX(selector) * 8;
    mem_write32(cpu->mem, entry_address,     lo);   // low dword first
    mem_write32(cpu->mem, entry_address+4,   hi);   // then high dword
}
/* enter protected mode at CPL=0 with the GRUB Legacy GDT followed by four entries for the privilege cases */
static void load_protected_gdt(CPU *cpu) {
    cpu->gdtr.base = 0x8E84;
    cpu->gdtr.limit = 0x47;
    write_table_entry(cpu, cpu->gdtr.base, 0x00, 0x00000000, 0x00000000);   // null descriptor
    write_table_entry(cpu, cpu->gdtr.base, 0x08, 0x00CF9A00, 0x0000FFFF);   // 32-bit code, DPL=0
    write_table_entry(cpu, cpu->gdtr.base, 0x10, 0x00CF9200, 0x0000FFFF);   // 32-bit data, DPL=0
    write_table_entry(cpu, cpu->gdtr.base, 0x18, 0x00009E00, 0x0000FFFF);   // 16-bit conforming code, DPL=0
    write_table_entry(cpu, cpu->gdtr.base, 0x20, 0x00009200, 0x0000FFFF);   // 16-bit data, DPL=0
    write_table_entry(cpu, cpu->gdtr.base, 0x28, 0x00CFFA00, 0x0000FFFF);   // 32-bit code, DPL=3
    write_table_entry(cpu, cpu->gdtr.base, 0x30, 0x00CFFE00, 0x0000FFFF);   // 32-bit conforming code, DPL=3
    write_table_entry(cpu, cpu->gdtr.base, 0x38, 0x00CF1A00, 0x0000FFFF);   // 32-bit code, not present
    write_table_entry(cpu, cpu->gdtr.base, 0x40, 0x00008200, 0x00000067);   // LDT descriptor
    cpu_set_mode(cpu, CPU_MODE_PROTECTED);
    cpu_set_cpl(cpu, 0);
    // CS still holds what real mode left in it
    cpu->seg[SEG_CS].selector = 0x1000;
    cpu->seg[SEG_CS].base = 0x10000;
    cpu->seg[SEG_CS].limit = 0xFFFF;
    cpu->eip = 0x1234;
}
/* arguments of prot_far_jump */
typedef struct {
    u16 selector;
    u32 offset;
    u8 opsize;
} FarJumpArgs;
/* wrapper function for prot_far_jump used for exception_wrapper func arg */
static void prot_far_jump_wrapper(CPU *cpu, void *_args) {
    FarJumpArgs *args = (FarJumpArgs*) _args;
    prot_far_jump(cpu, args->selector, args->offset, args->opsize);
}
TEST_CASE(far_jump_loads_cs_and_eip) {
    fixture_init(MEM_EXTENDED_BASE);
    FarJumpArgs args;
    load_protected_gdt(&cpu);

    // Jump to 0x08:0x8789 with a 32-bit operand
    args.selector = 0x08;
    args.offset = 0x8789;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_jump_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x08);     // CS=0x08
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].base, 0);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].limit, 0xFFFFFFFF);
    TEST_ASSERT(cpu.seg[SEG_CS].db);
    TEST_ASSERT(cpu.seg[SEG_CS].valid);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x8789);                    // EIP=0x8789
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 0);               // CPL=0
    TEST_ASSERT_EQ_U32(cpu_default_opsize(&cpu), SIZE_DWORD);
    fixture_destroy();
}
TEST_CASE(far_jump_16bit_operand_clears_upper_eip) {
    fixture_init(MEM_EXTENDED_BASE);
    FarJumpArgs args;
    load_protected_gdt(&cpu);

    // Jump to 0x08 with a 16-bit operand, the upper half of the offset is not used
    args.selector = 0x08;
    args.offset = 0x12345678;
    args.opsize = SIZE_WORD;
    RaisedException exc = exception_wrapper(prot_far_jump_wrapper, (void *) &args);

    // Expected: the operand size decides, not the D bit of the new segment
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x08);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x5678);                    // EIP=0x5678
    fixture_destroy();
}
TEST_CASE(far_jump_to_16bit_code_keeps_16bit_default_size) {
    fixture_init(MEM_EXTENDED_BASE);
    FarJumpArgs args;
    load_protected_gdt(&cpu);

    // Jump to 0x18:0x0100
    args.selector = 0x18;
    args.offset = 0x0100;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_jump_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x18);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].limit, 0xFFFF);
    TEST_ASSERT(!cpu.seg[SEG_CS].db);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x0100);
    TEST_ASSERT_EQ_U32(cpu_default_opsize(&cpu), SIZE_WORD);
    fixture_destroy();
}
TEST_CASE(far_jump_null_selector_raises_gp_0) {
    fixture_init(MEM_EXTENDED_BASE);
    FarJumpArgs args;
    load_protected_gdt(&cpu);

    // Jump to selector 0x0000
    args.selector = 0x0000;
    args.offset = 0x8789;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_jump_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0);

    // Jump to selector 0x0003: still null
    args.selector = 0x0003;
    exc = exception_wrapper(prot_far_jump_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0);
    fixture_destroy();
}
TEST_CASE(far_jump_outside_table_limit_raises_gp_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    FarJumpArgs args;
    load_protected_gdt(&cpu);

    // Jump to selector 0x48, the first entry after the table
    args.selector = 0x48;
    args.offset = 0x8789;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_jump_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x48);
    fixture_destroy();
}
TEST_CASE(far_jump_to_data_or_ldt_descriptor_raises_gp_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    FarJumpArgs args;
    load_protected_gdt(&cpu);

    // Jump to selector 0x10: data segment
    args.selector = 0x10;
    args.offset = 0x8789;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_jump_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x10);

    // Jump to selector 0x40: LDT descriptor
    args.selector = 0x40;
    exc = exception_wrapper(prot_far_jump_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x40);
    fixture_destroy();
}
TEST_CASE(far_jump_to_interrupt_or_trap_gate_raises_gp_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    FarJumpArgs args;
    load_protected_gdt(&cpu);

    // Initial values: entry 0x28 is a 32-bit interrupt gate, entry 0x30 is a 32-bit trap gate
    write_table_entry(&cpu, cpu.gdtr.base, 0x28, 0x00008E00, 0x00088789);
    write_table_entry(&cpu, cpu.gdtr.base, 0x30, 0x00008F00, 0x00088789);

    // Jump to selector 0x28
    args.selector = 0x28;
    args.offset = 0;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_jump_wrapper, (void *) &args);

    // Expected: these gates are only used from the IDT
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x28);

    // Jump to selector 0x30
    args.selector = 0x30;
    exc = exception_wrapper(prot_far_jump_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x30);
    fixture_destroy();
}
TEST_CASE(far_jump_not_present_raises_np_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    FarJumpArgs args;
    load_protected_gdt(&cpu);

    // Jump to selector 0x38: code segment with P=0
    args.selector = 0x38;
    args.offset = 0x8789;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_jump_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_NP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x38);
    fixture_destroy();
}
TEST_CASE(far_jump_offset_is_checked_against_new_limit) {
    fixture_init(MEM_EXTENDED_BASE);
    FarJumpArgs args;
    load_protected_gdt(&cpu);

    // Jump to 0x18:0x10000, one byte past its limit of 0xFFFF
    args.selector = 0x18;
    args.offset = 0x10000;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_jump_wrapper, (void *) &args);

    // Expected: #GP(0), the selector is not the problem
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0);

    // Jump to 0x18:0xFFFF, the last byte inside
    args.offset = 0xFFFF;
    exc = exception_wrapper(prot_far_jump_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.eip, 0xFFFF);

    // Jump to 0x08:0x20000: beyond the limit of the CS just loaded, inside the new one
    args.selector = 0x08;
    args.offset = 0x20000;
    exc = exception_wrapper(prot_far_jump_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x20000);
    fixture_destroy();
}
TEST_CASE(far_jump_nonconforming_needs_dpl_equal_cpl) {
    fixture_init(MEM_EXTENDED_BASE);
    FarJumpArgs args;
    load_protected_gdt(&cpu);

    // CPL=0, jump to selector 0x28: DPL=3
    args.selector = 0x28;
    args.offset = 0x8789;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_jump_wrapper, (void *) &args);

    // Expected: a jump cannot lower the privilege
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x28);

    // CPL=3, jump to selector 0x0B: DPL=0 with RPL=3
    cpu_set_cpl(&cpu, 3);
    args.selector = 0x0B;
    exc = exception_wrapper(prot_far_jump_wrapper, (void *) &args);

    // Expected: a jump cannot raise the privilege either
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x08);

    // CPL=3, jump to selector 0x2B: DPL=3 with RPL=3
    args.selector = 0x2B;
    exc = exception_wrapper(prot_far_jump_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x2B);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);
    fixture_destroy();
}
TEST_CASE(far_jump_nonconforming_needs_rpl_at_most_cpl) {
    fixture_init(MEM_EXTENDED_BASE);
    FarJumpArgs args;
    load_protected_gdt(&cpu);

    // CPL=0, jump to selector 0x0B: DPL=0 with RPL=3
    args.selector = 0x0B;
    args.offset = 0x8789;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_jump_wrapper, (void *) &args);

    // Expected: DPL is right but RPL is above CPL
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x08);

    // CPL=3, jump to selector 0x28: DPL=3 with RPL=0
    cpu_set_cpl(&cpu, 3);
    args.selector = 0x28;
    exc = exception_wrapper(prot_far_jump_wrapper, (void *) &args);

    // Expected: RPL below CPL is allowed, CS reads back with RPL=CPL
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x2B);     // CS=0x2B
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);
    fixture_destroy();
}
TEST_CASE(far_jump_conforming_keeps_cpl) {
    fixture_init(MEM_EXTENDED_BASE);
    FarJumpArgs args;
    load_protected_gdt(&cpu);

    // CPL=3, jump to selector 0x18: conforming, DPL=0
    cpu_set_cpl(&cpu, 3);
    args.selector = 0x18;
    args.offset = 0x0100;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_jump_wrapper, (void *) &args);

    // Expected: allowed, the code runs at the caller's privilege
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);               // CPL=3, not DPL
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x1B);     // CS=0x1B
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].dpl, 0);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x0100);
    fixture_destroy();
}
TEST_CASE(far_jump_conforming_needs_dpl_at_most_cpl) {
    fixture_init(MEM_EXTENDED_BASE);
    FarJumpArgs args;
    load_protected_gdt(&cpu);

    // CPL=0, jump to selector 0x30: conforming, DPL=3
    args.selector = 0x30;
    args.offset = 0x8789;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_jump_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x30);
    fixture_destroy();
}
TEST_CASE(far_jump_conforming_ignores_rpl) {
    fixture_init(MEM_EXTENDED_BASE);
    FarJumpArgs args;
    load_protected_gdt(&cpu);

    // CPL=0, jump to selector 0x1B: conforming, DPL=0 with RPL=3
    args.selector = 0x1B;
    args.offset = 0x0100;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_jump_wrapper, (void *) &args);

    // Expected: allowed, the RPL bits of CS are replaced with CPL
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x18);     // CS=0x18
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 0);
    fixture_destroy();
}
TEST_CASE(far_jump_sets_accessed_bit) {
    fixture_init(MEM_EXTENDED_BASE);
    FarJumpArgs args;
    load_protected_gdt(&cpu);

    // Jump to selector 0x08, access=0x9A
    args.selector = 0x08;
    args.offset = 0x8789;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_jump_wrapper, (void *) &args);

    // Expected: bit set in the table and in the register
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8E84 + 0x08),     0x0000FFFF);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8E84 + 0x08 + 4), 0x00CF9B00);     // access=0x9B
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].type, 0xB);                              // type=0xB
    fixture_destroy();
}
TEST_CASE(far_jump_fault_changes_nothing) {
    fixture_init(MEM_EXTENDED_BASE);
    FarJumpArgs args;
    u8 count_wrong = 0;
    load_protected_gdt(&cpu);

    // Every jump here faults: null, outside the table, data, DPL=3, not present, LDT, offset past the limit
    u16 selectors[7] = {0x00, 0x48, 0x10, 0x28, 0x38, 0x40, 0x18};
    for(u8 i=0; i<7; i++) {
        args.selector = selectors[i];
        args.offset = 0x12345;
        args.opsize = SIZE_DWORD;
        RaisedException exc = exception_wrapper(prot_far_jump_wrapper, (void *) &args);
        if(!exc.raised) count_wrong++;
        // CS, EIP and CPL are the same as before the jump
        if(cpu.seg[SEG_CS].selector != 0x1000) count_wrong++;
        if(cpu.seg[SEG_CS].base != 0x10000) count_wrong++;
        if(cpu.seg[SEG_CS].limit != 0xFFFF) count_wrong++;
        if(cpu.eip != 0x1234) count_wrong++;
        if(cpu_get_cpl(&cpu) != 0) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);

    // Expected: no Accessed bit was written
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0x8E84 + 0x10 + 5), 0x92);    // data
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0x8E84 + 0x18 + 5), 0x9E);    // offset past the limit
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0x8E84 + 0x28 + 5), 0xFA);    // DPL=3
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0x8E84 + 0x38 + 5), 0x1A);    // not present
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0x8E84 + 0x40 + 5), 0x82);    // LDT
    fixture_destroy();
}
TEST_CASE(far_jmp_instruction_enters_32bit_code) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);

    // Initial values: CS base is 0 as GRUB has it when it sets PE
    cpu.seg[SEG_CS].selector = 0x0000;
    cpu.seg[SEG_CS].base = 0;
    // 66 EA 89 87 00 00 08 00 = JMP 0x0008:0x00008789 from 16-bit code
    load_code(&cpu, 0x8770, (u8[]){0x66, 0xEA, 0x89, 0x87, 0x00, 0x00, 0x08, 0x00}, 8);

    cpu_step(&cpu);

    // Expected
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x08);     // CS=0x08
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].limit, 0xFFFFFFFF);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x8789);                    // EIP=0x8789
    TEST_ASSERT_EQ_U32(cpu_default_opsize(&cpu), SIZE_DWORD);
    fixture_destroy();
}

TEST_MAIN_BEGIN("protection")
TEST_RUN(far_jump_loads_cs_and_eip);
TEST_RUN(far_jump_16bit_operand_clears_upper_eip);
TEST_RUN(far_jump_to_16bit_code_keeps_16bit_default_size);
TEST_RUN(far_jump_null_selector_raises_gp_0);
TEST_RUN(far_jump_outside_table_limit_raises_gp_selector);
TEST_RUN(far_jump_to_data_or_ldt_descriptor_raises_gp_selector);
TEST_RUN(far_jump_to_interrupt_or_trap_gate_raises_gp_selector);
TEST_RUN(far_jump_not_present_raises_np_selector);
TEST_RUN(far_jump_offset_is_checked_against_new_limit);
TEST_RUN(far_jump_nonconforming_needs_dpl_equal_cpl);
TEST_RUN(far_jump_nonconforming_needs_rpl_at_most_cpl);
TEST_RUN(far_jump_conforming_keeps_cpl);
TEST_RUN(far_jump_conforming_needs_dpl_at_most_cpl);
TEST_RUN(far_jump_conforming_ignores_rpl);
TEST_RUN(far_jump_sets_accessed_bit);
TEST_RUN(far_jump_fault_changes_nothing);
TEST_RUN(far_jmp_instruction_enters_32bit_code);
TEST_MAIN_END()
