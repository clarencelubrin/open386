/********************************************* Protection Tests *********************************************
 * @file test_protection.c
 * @author Lubrin, Clarence, U.
 * @details Protected-mode control transfer tests: far jump, far call and far return to a code segment, privilege rules
 *          for conforming and nonconforming segments, the pushed return address, faults and their error codes.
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
/* arguments of prot_far_call */
typedef struct {
    u16 selector;
    u32 offset;
    u8 opsize;
} FarCallArgs;
/* wrapper function for prot_far_call used for exception_wrapper func arg */
static void prot_far_call_wrapper(CPU *cpu, void *_args) {
    FarCallArgs *args = (FarCallArgs*) _args;
    prot_far_call(cpu, args->selector, args->offset, args->opsize);
}
/* give SS a flat expand-up stack of 16-bit or 32-bit width and set the stack pointer */
static void set_stack(CPU *cpu, bool b, u32 esp) {
    cpu->seg[SEG_SS].base = 0;
    cpu->seg[SEG_SS].type = 0x3;
    cpu->seg[SEG_SS].db = b;
    cpu->seg[SEG_SS].limit = b ? 0xFFFFFFFF : 0xFFFF;
    cpu->gpr[REG_ESP] = esp;
}
/* arguments of prot_far_return */
typedef struct {
    u16 pop_bytes;
    u8 opsize;
} FarReturnArgs;
/* wrapper function for prot_far_return used for exception_wrapper func arg */
static void prot_far_return_wrapper(CPU *cpu, void *_args) {
    FarReturnArgs *args = (FarReturnArgs*) _args;
    prot_far_return(cpu, args->pop_bytes, args->opsize);
}
/* write a far return address of two dwords on top of a 32-bit stack at 0x2000 */
static void push_return_address32(CPU *cpu, u16 selector, u32 offset) {
    set_stack(cpu, true, 0x2000);
    mem_write32(cpu->mem, 0x2000, offset);                  // return EIP
    mem_write32(cpu->mem, 0x2004, 0xFFFF0000 | selector);   // return CS, the padding half is not zero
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
TEST_CASE(far_call_32bit_pushes_cs_then_eip) {
    fixture_init(MEM_EXTENDED_BASE);
    FarCallArgs args;
    load_protected_gdt(&cpu);
    set_stack(&cpu, true, 0x2000);
    mem_write32(cpu.mem, 0x1FFC, 0xFFFFFFFF);

    // Call 0x08:0x8789 with a 32-bit operand, from 0x1000:0x1234
    args.selector = 0x08;
    args.offset = 0x8789;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_call_wrapper, (void *) &args);

    // Expected: two dwords, CS above EIP, the upper half of the CS slot is zero
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x1FF8);               // ESP=0x1FF8
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FFC), 0x00001000);    // old CS
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FF8), 0x00001234);    // old EIP
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x08);         // CS=0x08
    TEST_ASSERT_EQ_U32(cpu.eip, 0x8789);                        // EIP=0x8789
    fixture_destroy();
}
TEST_CASE(far_call_16bit_pushes_two_words) {
    fixture_init(MEM_EXTENDED_BASE);
    FarCallArgs args;
    load_protected_gdt(&cpu);
    set_stack(&cpu, false, 0xABCD2000);
    mem_write32(cpu.mem, 0x1FF8, 0xFFFFFFFF);

    // Call 0x08 with a 16-bit operand, the upper half of the offset is not used
    args.selector = 0x08;
    args.offset = 0x12345678;
    args.opsize = SIZE_WORD;
    RaisedException exc = exception_wrapper(prot_far_call_wrapper, (void *) &args);

    // Expected: two words, the upper half of ESP is kept on a 16-bit stack
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0xABCD1FFC);           // SP=0x1FFC
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x1FFE), 0x1000);    // old CS
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x1FFC), 0x1234);    // old IP
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FF8), 0xFFFFFFFF);    // nothing below the two words
    TEST_ASSERT_EQ_U32(cpu.eip, 0x5678);                        // EIP=0x5678
    fixture_destroy();
}
TEST_CASE(far_call_loads_cs_like_a_far_jump) {
    fixture_init(MEM_EXTENDED_BASE);
    FarCallArgs args;
    load_protected_gdt(&cpu);
    set_stack(&cpu, true, 0x2000);

    // Call selector 0x08, access=0x9A
    args.selector = 0x08;
    args.offset = 0x8789;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_call_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x08);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].base, 0);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].limit, 0xFFFFFFFF);
    TEST_ASSERT(cpu.seg[SEG_CS].db);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].type, 0xB);                              // type=0xB
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 0);                                   // CPL=0
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8E84 + 0x08 + 4), 0x00CF9B00);     // access=0x9B
    fixture_destroy();
}
TEST_CASE(far_call_conforming_keeps_cpl) {
    fixture_init(MEM_EXTENDED_BASE);
    FarCallArgs args;
    load_protected_gdt(&cpu);
    set_stack(&cpu, true, 0x2000);

    // Initial values: CPL=3, target is conforming code with DPL=0
    cpu_set_cpl(&cpu, 3);
    args.selector = 0x18;
    args.offset = 0x0100;
    args.opsize = SIZE_WORD;
    RaisedException exc = exception_wrapper(prot_far_call_wrapper, (void *) &args);

    // Expected: the RPL bits of CS are the CPL
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);                   // CPL=3
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x1B);         // CS=0x1B
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x1FFC);
    fixture_destroy();
}
TEST_CASE(far_call_null_selector_raises_gp_0) {
    fixture_init(MEM_EXTENDED_BASE);
    FarCallArgs args;
    load_protected_gdt(&cpu);
    set_stack(&cpu, true, 0x2000);

    // Call selector 0x0000
    args.selector = 0x0000;
    args.offset = 0x8789;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_call_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x2000);
    fixture_destroy();
}
TEST_CASE(far_call_to_data_descriptor_raises_gp_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    FarCallArgs args;
    load_protected_gdt(&cpu);
    set_stack(&cpu, true, 0x2000);

    // Call selector 0x10, a data segment
    args.selector = 0x10;
    args.offset = 0x8789;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_call_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x10);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x2000);
    fixture_destroy();
}
TEST_CASE(far_call_nonconforming_needs_dpl_equal_cpl) {
    fixture_init(MEM_EXTENDED_BASE);
    FarCallArgs args;
    load_protected_gdt(&cpu);
    set_stack(&cpu, true, 0x2000);

    // Call selector 0x28 at CPL=0: nonconforming code with DPL=3
    args.selector = 0x28;
    args.offset = 0x8789;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_call_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x28);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x2000);
    fixture_destroy();
}
TEST_CASE(far_call_not_present_raises_np_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    FarCallArgs args;
    load_protected_gdt(&cpu);
    set_stack(&cpu, true, 0x2000);

    // Call selector 0x38, P=0
    args.selector = 0x38;
    args.offset = 0x8789;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_call_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_NP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x38);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x2000);
    fixture_destroy();
}
TEST_CASE(far_call_room_for_one_slot_raises_ss_0) {
    fixture_init(MEM_EXTENDED_BASE);
    FarCallArgs args;
    load_protected_gdt(&cpu);
    set_stack(&cpu, true, 0x2000);

    // Initial values: expand-down stack, valid offsets start at 0x1FFC, room for the CS slot only
    cpu.seg[SEG_SS].type = 0x7;
    cpu.seg[SEG_SS].limit = 0x1FFB;
    mem_write32(cpu.mem, 0x1FFC, 0xFFFFFFFF);

    // Call 0x08:0x8789
    args.selector = 0x08;
    args.offset = 0x8789;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_call_wrapper, (void *) &args);

    // Expected: #SS(0), nothing pushed, CS and EIP are the same as before
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_SS);
    TEST_ASSERT_EQ_U32(exc.error_code, 0);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x2000);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FFC), 0xFFFFFFFF);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x1000);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x1234);
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0x8E84 + 0x08 + 5), 0x9A);    // access=0x9A, not accessed
    fixture_destroy();
}
TEST_CASE(far_call_stack_fault_comes_before_offset_fault) {
    fixture_init(MEM_EXTENDED_BASE);
    FarCallArgs args;
    load_protected_gdt(&cpu);
    set_stack(&cpu, true, 0x2000);

    // Initial values: no stack room at all, and the offset is past the 64 KiB limit of selector 0x18
    cpu.seg[SEG_SS].limit = 0x0FFF;
    args.selector = 0x18;
    args.offset = 0x10000;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_call_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_SS);
    TEST_ASSERT_EQ_U32(exc.error_code, 0);
    fixture_destroy();
}
TEST_CASE(far_call_offset_past_new_limit_pushes_nothing) {
    fixture_init(MEM_EXTENDED_BASE);
    FarCallArgs args;
    load_protected_gdt(&cpu);
    set_stack(&cpu, true, 0x2000);
    mem_write32(cpu.mem, 0x1FFC, 0xFFFFFFFF);
    mem_write32(cpu.mem, 0x1FF8, 0xFFFFFFFF);

    // Call 0x18:0x10000, the limit of selector 0x18 is 0xFFFF
    args.selector = 0x18;
    args.offset = 0x10000;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_call_wrapper, (void *) &args);

    // Expected: #GP(0), the stack is the same as before
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x2000);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FFC), 0xFFFFFFFF);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FF8), 0xFFFFFFFF);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x1000);
    fixture_destroy();
}
TEST_CASE(far_call_pushes_wrap_on_16bit_stack) {
    fixture_init(MEM_EXTENDED_BASE);
    FarCallArgs args;
    load_protected_gdt(&cpu);
    set_stack(&cpu, false, 0x0004);

    // Call with a 32-bit operand at SP=4: the CS slot is at 0x0000, the EIP slot wraps to 0xFFFC
    args.selector = 0x08;
    args.offset = 0x8789;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_call_wrapper, (void *) &args);

    // Expected: both slots are inside the 64 KiB stack, no fault
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0xFFFC);               // SP=0xFFFC
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x0000), 0x00001000);    // old CS
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0xFFFC), 0x00001234);    // old EIP
    fixture_destroy();
}
TEST_CASE(far_call_slot_past_top_of_stack_raises_ss) {
    fixture_init(MEM_EXTENDED_BASE);
    FarCallArgs args;
    load_protected_gdt(&cpu);
    set_stack(&cpu, false, 0x0006);

    // Call with a 32-bit operand at SP=6: the EIP slot starts at 0xFFFE and runs past 0xFFFF
    args.selector = 0x08;
    args.offset = 0x8789;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_call_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_SS);
    TEST_ASSERT_EQ_U32(exc.error_code, 0);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x0006);
    fixture_destroy();
}
TEST_CASE(far_call_fault_changes_nothing) {
    fixture_init(MEM_EXTENDED_BASE);
    FarCallArgs args;
    u8 count_wrong = 0;
    load_protected_gdt(&cpu);
    set_stack(&cpu, true, 0x2000);
    mem_write32(cpu.mem, 0x1FFC, 0xFFFFFFFF);
    mem_write32(cpu.mem, 0x1FF8, 0xFFFFFFFF);

    // Every call here faults: null, outside the table, data, DPL=3, not present, LDT, offset past the limit
    u16 selectors[7] = {0x00, 0x48, 0x10, 0x28, 0x38, 0x40, 0x18};
    for(u8 i=0; i<7; i++) {
        args.selector = selectors[i];
        args.offset = 0x12345;
        args.opsize = SIZE_DWORD;
        RaisedException exc = exception_wrapper(prot_far_call_wrapper, (void *) &args);
        if(!exc.raised) count_wrong++;
        // CS, EIP, CPL and the stack are the same as before the call
        if(cpu.seg[SEG_CS].selector != 0x1000) count_wrong++;
        if(cpu.eip != 0x1234) count_wrong++;
        if(cpu_get_cpl(&cpu) != 0) count_wrong++;
        if(cpu.gpr[REG_ESP] != 0x2000) count_wrong++;
        if(mem_read32(cpu.mem, 0x1FFC) != 0xFFFFFFFF) count_wrong++;
        if(mem_read32(cpu.mem, 0x1FF8) != 0xFFFFFFFF) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(far_call_instruction_pushes_next_instruction) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    set_stack(&cpu, false, 0x2000);

    // Initial values: 16-bit code at selector 0x18 with base 0
    cpu.seg[SEG_CS].selector = 0x18;
    cpu.seg[SEG_CS].base = 0;
    // 66 9A 89 87 00 00 08 00 = CALL 0x0008:0x00008789 from 16-bit code
    load_code(&cpu, 0x8770, (u8[]){0x66, 0x9A, 0x89, 0x87, 0x00, 0x00, 0x08, 0x00}, 8);

    cpu_step(&cpu);

    // Expected: the return address is the byte after the instruction
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x08);         // CS=0x08
    TEST_ASSERT_EQ_U32(cpu.eip, 0x8789);                        // EIP=0x8789
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x1FF8);               // SP=0x1FF8
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FFC), 0x00000018);    // old CS
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FF8), 0x00008778);    // old EIP
    fixture_destroy();
}
TEST_CASE(far_return_32bit_pops_eip_then_cs) {
    fixture_init(MEM_EXTENDED_BASE);
    FarReturnArgs args;
    load_protected_gdt(&cpu);

    // Return to 0x08:0x8789 with a 32-bit operand
    push_return_address32(&cpu, 0x08, 0x8789);
    args.pop_bytes = 0;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_return_wrapper, (void *) &args);

    // Expected: two dwords released, the padding half of the CS slot is not used
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x08);     // CS=0x08
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].limit, 0xFFFFFFFF);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x8789);                    // EIP=0x8789
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x2008);           // ESP=0x2008
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 0);               // CPL=0
    fixture_destroy();
}
TEST_CASE(far_return_16bit_pops_two_words) {
    fixture_init(MEM_EXTENDED_BASE);
    FarReturnArgs args;
    load_protected_gdt(&cpu);
    set_stack(&cpu, false, 0xABCD2000);
    mem_write16(cpu.mem, 0x2000, 0x8789);   // return IP
    mem_write16(cpu.mem, 0x2002, 0x0008);   // return CS

    // Return with a 16-bit operand
    args.pop_bytes = 0;
    args.opsize = SIZE_WORD;
    RaisedException exc = exception_wrapper(prot_far_return_wrapper, (void *) &args);

    // Expected: two words released, the upper half of ESP is kept on a 16-bit stack
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x08);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x8789);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0xABCD2004);       // SP=0x2004
    fixture_destroy();
}
TEST_CASE(far_return_releases_parameter_bytes) {
    fixture_init(MEM_EXTENDED_BASE);
    FarReturnArgs args;
    load_protected_gdt(&cpu);

    // Return with 12 parameter bytes
    push_return_address32(&cpu, 0x08, 0x8789);
    args.pop_bytes = 12;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_return_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x2014);           // ESP=0x2000+8+12
    fixture_destroy();
}
TEST_CASE(far_return_undoes_far_call) {
    fixture_init(MEM_EXTENDED_BASE);
    FarCallArgs call_args;
    FarReturnArgs args;
    u8 count_wrong = 0;
    u8 opsizes[2] = {SIZE_WORD, SIZE_DWORD};
    load_protected_gdt(&cpu);

    for(u8 i=0; i<2; i++) {
        // Initial values: running in the 16-bit code segment at 0x18:0x1234
        set_stack(&cpu, true, 0x2000);
        cpu.seg[SEG_CS].selector = 0x18;
        cpu.eip = 0x1234;

        // Call 0x08:0x8789 then return
        call_args.selector = 0x08;
        call_args.offset = 0x8789;
        call_args.opsize = opsizes[i];
        RaisedException exc = exception_wrapper(prot_far_call_wrapper, (void *) &call_args);
        if(exc.raised) count_wrong++;
        args.pop_bytes = 0;
        args.opsize = opsizes[i];
        exc = exception_wrapper(prot_far_return_wrapper, (void *) &args);
        if(exc.raised) count_wrong++;

        // Expected: back where the call started
        if(cpu.seg[SEG_CS].selector != 0x18) count_wrong++;
        if(cpu.seg[SEG_CS].limit != 0xFFFF) count_wrong++;
        if(cpu.eip != 0x1234) count_wrong++;
        if(cpu.gpr[REG_ESP] != 0x2000) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(far_return_at_cpl3_keeps_cpl) {
    fixture_init(MEM_EXTENDED_BASE);
    FarReturnArgs args;
    load_protected_gdt(&cpu);

    // Initial values: CPL=3, return selector 0x2B is nonconforming code with DPL=3 and RPL=3
    cpu_set_cpl(&cpu, 3);
    push_return_address32(&cpu, 0x2B, 0x8789);
    args.pop_bytes = 0;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_return_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x2B);     // CS=0x2B
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);               // CPL=3
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x2008);
    fixture_destroy();
}
TEST_CASE(far_return_sets_accessed_bit) {
    fixture_init(MEM_EXTENDED_BASE);
    FarReturnArgs args;
    load_protected_gdt(&cpu);

    // Return to selector 0x08, access=0x9A
    push_return_address32(&cpu, 0x08, 0x8789);
    args.pop_bytes = 0;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_return_wrapper, (void *) &args);

    // Expected: bit set in the table and in the register
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0x8E84 + 0x08 + 5), 0x9B);    // access=0x9B
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].type, 0xB);                      // type=0xB
    fixture_destroy();
}
TEST_CASE(far_return_rpl_below_cpl_raises_gp_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    FarReturnArgs args;
    load_protected_gdt(&cpu);

    // Initial values: CPL=3
    cpu_set_cpl(&cpu, 3);
    // Return selector 0x08 has RPL=0, below the CPL
    push_return_address32(&cpu, 0x08, 0x8789);
    args.pop_bytes = 0;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_return_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x08);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x2000);
    fixture_destroy();
}
TEST_CASE(far_return_null_selector_raises_gp_0) {
    fixture_init(MEM_EXTENDED_BASE);
    FarReturnArgs args;
    load_protected_gdt(&cpu);

    // Return selector 0x0000 at CPL=0
    push_return_address32(&cpu, 0x0000, 0x8789);
    args.pop_bytes = 0;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_return_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x2000);
    fixture_destroy();
}
TEST_CASE(far_return_null_at_cpl3_fails_rpl_first) {
    fixture_init(MEM_EXTENDED_BASE);
    FarReturnArgs args;
    load_protected_gdt(&cpu);

    // Initial values: CPL=3
    cpu_set_cpl(&cpu, 3);
    // Return selector 0x0000 has RPL=0, the RPL test comes before the null test
    push_return_address32(&cpu, 0x0000, 0x8789);
    args.pop_bytes = 0;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_return_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x2000);
    fixture_destroy();
}
TEST_CASE(far_return_outside_table_raises_gp_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    FarReturnArgs args;
    load_protected_gdt(&cpu);

    // Return selector 0x48, the GDT ends at 0x47
    push_return_address32(&cpu, 0x48, 0x8789);
    args.pop_bytes = 0;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_return_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x48);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x2000);
    fixture_destroy();
}
TEST_CASE(far_return_to_data_raises_gp_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    FarReturnArgs args;
    load_protected_gdt(&cpu);

    // Return selector 0x10, a data segment
    push_return_address32(&cpu, 0x10, 0x8789);
    args.pop_bytes = 0;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_return_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x10);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x2000);
    fixture_destroy();
}
TEST_CASE(far_return_to_call_gate_raises_gp_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    FarReturnArgs args;
    load_protected_gdt(&cpu);

    // Initial values: one more GDT entry, a present 32-bit call gate to 0x08:0x8789
    cpu.gdtr.limit = 0x4F;
    write_table_entry(&cpu, cpu.gdtr.base, 0x48, 0x00008C00, 0x00088789);
    // Return selector 0x48, a 32-bit call gate
    push_return_address32(&cpu, 0x48, 0x8789);
    args.pop_bytes = 0;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_return_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x48);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x2000);
    fixture_destroy();
}
TEST_CASE(far_return_nonconforming_needs_dpl_equal_cpl) {
    fixture_init(MEM_EXTENDED_BASE);
    FarReturnArgs args;
    load_protected_gdt(&cpu);

    // Return selector 0x28 at CPL=0: nonconforming code with DPL=3
    push_return_address32(&cpu, 0x28, 0x8789);
    args.pop_bytes = 0;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_return_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x28);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x2000);
    fixture_destroy();
}
TEST_CASE(far_return_conforming_needs_dpl_at_most_cpl) {
    fixture_init(MEM_EXTENDED_BASE);
    FarReturnArgs args;
    load_protected_gdt(&cpu);

    // Return selector 0x30 at CPL=0: conforming code with DPL=3
    push_return_address32(&cpu, 0x30, 0x8789);
    args.pop_bytes = 0;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_return_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x30);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x2000);
    fixture_destroy();
}
TEST_CASE(far_return_not_present_raises_np_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    FarReturnArgs args;
    load_protected_gdt(&cpu);

    // Return selector 0x38, P=0
    push_return_address32(&cpu, 0x38, 0x8789);
    args.pop_bytes = 0;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_return_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_NP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x38);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x2000);
    fixture_destroy();
}
TEST_CASE(far_return_offset_past_new_limit_raises_gp_0) {
    fixture_init(MEM_EXTENDED_BASE);
    FarReturnArgs args;
    load_protected_gdt(&cpu);

    // Return to 0x18:0x10000, the limit of selector 0x18 is 0xFFFF
    push_return_address32(&cpu, 0x18, 0x10000);
    args.pop_bytes = 0;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_return_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x2000);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x1000);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x1234);
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0x8E84 + 0x18 + 5), 0x9E);    // access=0x9E, not accessed
    fixture_destroy();
}
TEST_CASE(far_return_cs_slot_outside_stack_raises_ss_0) {
    fixture_init(MEM_EXTENDED_BASE);
    FarReturnArgs args;
    load_protected_gdt(&cpu);

    // Initial values: the stack ends at 0x2003, only the EIP slot is inside
    push_return_address32(&cpu, 0x08, 0x8789);
    cpu.seg[SEG_SS].limit = 0x2003;
    args.pop_bytes = 0;
    args.opsize = SIZE_DWORD;
    RaisedException exc = exception_wrapper(prot_far_return_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_SS);
    TEST_ASSERT_EQ_U32(exc.error_code, 0);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x2000);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x1000);
    fixture_destroy();
}
TEST_CASE(far_return_fault_changes_nothing) {
    fixture_init(MEM_EXTENDED_BASE);
    FarReturnArgs args;
    u8 count_wrong = 0;
    load_protected_gdt(&cpu);

    // Every return here faults: null, outside the table, data, DPL=3, not present, LDT, offset past the limit
    u16 selectors[7] = {0x00, 0x48, 0x10, 0x28, 0x38, 0x40, 0x18};
    for(u8 i=0; i<7; i++) {
        push_return_address32(&cpu, selectors[i], 0x12345);
        args.pop_bytes = 8;
        args.opsize = SIZE_DWORD;
        RaisedException exc = exception_wrapper(prot_far_return_wrapper, (void *) &args);
        if(!exc.raised) count_wrong++;
        // CS, EIP, CPL and ESP are the same as before the return
        if(cpu.seg[SEG_CS].selector != 0x1000) count_wrong++;
        if(cpu.seg[SEG_CS].limit != 0xFFFF) count_wrong++;
        if(cpu.eip != 0x1234) count_wrong++;
        if(cpu_get_cpl(&cpu) != 0) count_wrong++;
        if(cpu.gpr[REG_ESP] != 0x2000) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(far_ret_instruction_returns_and_releases_imm16) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);

    // Initial values: 16-bit code at selector 0x18 with base 0, return address 0x08:0x8789 on the stack
    push_return_address32(&cpu, 0x08, 0x8789);
    cpu.seg[SEG_CS].selector = 0x18;
    cpu.seg[SEG_CS].base = 0;
    // 66 CA 08 00 = RETF 8 with a 32-bit operand from 16-bit code
    load_code(&cpu, 0x8770, (u8[]){0x66, 0xCA, 0x08, 0x00}, 4);

    cpu_step(&cpu);

    // Expected
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x08);     // CS=0x08
    TEST_ASSERT_EQ_U32(cpu.eip, 0x8789);                    // EIP=0x8789
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x2010);           // ESP=0x2000+8+8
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
TEST_RUN(far_call_32bit_pushes_cs_then_eip);
TEST_RUN(far_call_16bit_pushes_two_words);
TEST_RUN(far_call_loads_cs_like_a_far_jump);
TEST_RUN(far_call_conforming_keeps_cpl);
TEST_RUN(far_call_null_selector_raises_gp_0);
TEST_RUN(far_call_to_data_descriptor_raises_gp_selector);
TEST_RUN(far_call_nonconforming_needs_dpl_equal_cpl);
TEST_RUN(far_call_not_present_raises_np_selector);
TEST_RUN(far_call_room_for_one_slot_raises_ss_0);
TEST_RUN(far_call_stack_fault_comes_before_offset_fault);
TEST_RUN(far_call_offset_past_new_limit_pushes_nothing);
TEST_RUN(far_call_pushes_wrap_on_16bit_stack);
TEST_RUN(far_call_slot_past_top_of_stack_raises_ss);
TEST_RUN(far_call_fault_changes_nothing);
TEST_RUN(far_call_instruction_pushes_next_instruction);
TEST_RUN(far_return_32bit_pops_eip_then_cs);
TEST_RUN(far_return_16bit_pops_two_words);
TEST_RUN(far_return_releases_parameter_bytes);
TEST_RUN(far_return_undoes_far_call);
TEST_RUN(far_return_at_cpl3_keeps_cpl);
TEST_RUN(far_return_sets_accessed_bit);
TEST_RUN(far_return_rpl_below_cpl_raises_gp_selector);
TEST_RUN(far_return_null_selector_raises_gp_0);
TEST_RUN(far_return_null_at_cpl3_fails_rpl_first);
TEST_RUN(far_return_outside_table_raises_gp_selector);
TEST_RUN(far_return_to_data_raises_gp_selector);
TEST_RUN(far_return_to_call_gate_raises_gp_selector);
TEST_RUN(far_return_nonconforming_needs_dpl_equal_cpl);
TEST_RUN(far_return_conforming_needs_dpl_at_most_cpl);
TEST_RUN(far_return_not_present_raises_np_selector);
TEST_RUN(far_return_offset_past_new_limit_raises_gp_0);
TEST_RUN(far_return_cs_slot_outside_stack_raises_ss_0);
TEST_RUN(far_return_fault_changes_nothing);
TEST_RUN(far_ret_instruction_returns_and_releases_imm16);
TEST_MAIN_END()
