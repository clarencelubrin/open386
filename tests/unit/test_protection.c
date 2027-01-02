/********************************************* Protection Tests *********************************************
 * @file test_protection.c
 * @author Lubrin, Clarence, U.
 * @details Protected-mode control transfer tests: far jump, far call and far return to a code segment, privilege rules
 *          for conforming and nonconforming segments, the pushed return address, faults and their error codes.
 *          Privileged and IOPL-sensitive instructions at each CPL, CLTS, LLDT, SLDT, LTR and STR.
 */
#include "test.h"
#include "cpu/cpu.h"
#include "cpu/segment.h"
#include "cpu/protection.h"
#include "cpu/decode.h"
#include "cpu/exec.h"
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
/* wrapper function that decodes and executes the instruction at CS:EIP, used for exception_wrapper func arg */
static void run_instruction_wrapper(CPU *cpu, void *_args) {
    decode_instruction(cpu, &cpu->cur);
    exec_instruction(cpu, &cpu->cur);
}
/* enter protected mode at a CPL and IOPL with flat 16-bit code, data and stack segments */
static void set_protected_cpl_iopl(CPU *cpu, u8 cpl, u8 iopl) {
    cpu_set_mode(cpu, CPU_MODE_PROTECTED);
    cpu_set_cpl(cpu, cpl);
    cpu->seg[SEG_CS].selector = 0x08 | cpl;
    cpu->seg[SEG_CS].base = 0;
    cpu->seg[SEG_CS].limit = 0xFFFF;
    cpu->seg[SEG_CS].type = 0xB;
    cpu->eflags = (cpu->eflags & ~EFLAGS_IOPL_MASK) | ((u32) iopl << EFLAGS_IOPL_SHIFT);
    cpu->gpr[REG_ESP] = 0x2000;
}
/* load one instruction at 0x0000:0x8000 and execute it, returns the raised exception */
static RaisedException run_instruction(CPU *cpu, u8 *bytes, u8 n) {
    load_code(cpu, 0x8000, bytes, n);
    return exception_wrapper(run_instruction_wrapper, NULL);
}
/* true when the exception is #GP(0) */
static bool is_gp0(RaisedException exc) {
    return exc.raised && exc.vector == EXC_GP && exc.error_code == 0;
}
/* add an available 32-bit TSS at selector 0x48 to the GDT of load_protected_gdt, base=0x7000, limit=0x67 */
static void add_tss_entry(CPU *cpu) {
    cpu->gdtr.limit = 0x4F;
    write_table_entry(cpu, cpu->gdtr.base, 0x48, 0x00008900, 0x70000067);
}
/* point TR to a busy 32-bit TSS at 0x7000 whose bit map covers ports 0 to 255 and denies only port 0x61 */
static void set_io_tss(CPU *cpu) {
    cpu->tr.selector = 0x48;
    cpu->tr.base = 0x7000;
    cpu->tr.limit = 0x87;
    cpu->tr.type = DESC_SYS_TSS32_BUSY;
    cpu->tr.valid = true;
    for(u32 i=0; i<0x88; i++) mem_write8(cpu->mem, 0x7000 + i, 0x00);
    mem_write16(cpu->mem, 0x7000 + 102, 0x68);      // bit map starts right after the TSS fields
    mem_write8(cpu->mem, 0x7000 + 0x68 + 12, 0x02); // port 0x61
}
/* port device that counts the accesses it receives */
static u32 counting_port_read(void *ctx, u16 port, u8 size) {
    (*(u32 *) ctx)++;
    return 0xA5;
}
static void counting_port_write(void *ctx, u16 port, u8 size, u32 value) {
    (*(u32 *) ctx)++;
}
/* arguments and results of prot_validate_inner_stack */
typedef struct {
    u16 selector;
    u8 target_dpl;
    bool ext;
    u8 null_vector;
    SegmentDescriptor desc;
    u32 desc_addr;
} InnerStackArgs;
/* wrapper function for prot_validate_inner_stack used for exception_wrapper func arg */
static void inner_stack_wrapper(CPU *cpu, void *_args) {
    InnerStackArgs *args = (InnerStackArgs*) _args;
    args->desc_addr = prot_validate_inner_stack(cpu, args->selector, args->target_dpl, args->ext, args->null_vector, &args->desc);
}
/* validate one stack selector for the target level, returns the raised exception */
static RaisedException validate_inner_stack(u16 selector, u8 target_dpl, bool ext, u8 null_vector) {
    InnerStackArgs args = {.selector=selector, .target_dpl=target_dpl, .ext=ext, .null_vector=null_vector};
    return exception_wrapper(inner_stack_wrapper, (void *) &args);
}
/* GDT of load_protected_gdt followed by three stack candidates */
static void load_stack_gdt(CPU *cpu) {
    load_protected_gdt(cpu);
    cpu->gdtr.limit = 0x5F;
    write_table_entry(cpu, cpu->gdtr.base, 0x48, 0x00CFF200, 0x0000FFFF);   // 32-bit data, DPL=3
    write_table_entry(cpu, cpu->gdtr.base, 0x50, 0x00CF9000, 0x0000FFFF);   // read-only data, DPL=0
    write_table_entry(cpu, cpu->gdtr.base, 0x58, 0x00CF1200, 0x0000FFFF);   // 32-bit data, not present
}
/* true when the exception has this vector and error code */
static bool is_fault(RaisedException exc, u8 vector, u32 error_code) {
    return exc.raised && exc.vector == vector && exc.error_code == error_code;
}
/* load_stack_gdt followed by the call gates at 0x100 and up, TR holds SS0:ESP0 = 0x10:0x6000 */
static void load_gate_gdt(CPU *cpu) {
    load_stack_gdt(cpu);
    cpu->gdtr.limit = 0x15F;
    for(u32 i=0x60; i<0x160; i++) mem_write8(cpu->mem, cpu->gdtr.base + i, 0x00);
    write_table_entry(cpu, cpu->gdtr.base, 0x100, 0x0000EC02, 0x00083000);  // 32-bit gate DPL=3 to 0x08:0x3000, 2 params
    write_table_entry(cpu, cpu->gdtr.base, 0x108, 0x00008C00, 0x00083000);  // 32-bit gate DPL=0 to 0x08:0x3000
    write_table_entry(cpu, cpu->gdtr.base, 0x110, 0x0000E402, 0x00083000);  // 16-bit gate DPL=3 to 0x08:0x3000, 2 params
    write_table_entry(cpu, cpu->gdtr.base, 0x118, 0x00006C00, 0x00083000);  // gate not present
    write_table_entry(cpu, cpu->gdtr.base, 0x120, 0x0000EC00, 0x00003000);  // target is the null selector
    write_table_entry(cpu, cpu->gdtr.base, 0x128, 0x0000EC00, 0x00103000);  // target is a data segment
    write_table_entry(cpu, cpu->gdtr.base, 0x130, 0x0000EC00, 0x00383000);  // target code is not present
    write_table_entry(cpu, cpu->gdtr.base, 0x138, 0x0000EC00, 0x00283000);  // target is code DPL=3
    write_table_entry(cpu, cpu->gdtr.base, 0x140, 0x0000EC00, 0x00183000);  // target is conforming code DPL=0
    write_table_entry(cpu, cpu->gdtr.base, 0x148, 0x0000CC00, 0x00083000);  // 32-bit gate DPL=2 to 0x08:0x3000
    write_table_entry(cpu, cpu->gdtr.base, 0x150, 0x0000EC00, 0x01003000);  // target is another gate
    write_table_entry(cpu, cpu->gdtr.base, 0x158, 0x0001EC00, 0x00180000);  // offset 0x10000 beyond limit 0xFFFF
    // Task register
    cpu->tr.selector = 0x60;
    cpu->tr.base = 0x7000;
    cpu->tr.limit = 0x67;
    cpu->tr.type = DESC_SYS_TSS32_BUSY;
    cpu->tr.valid = true;
    mem_write32(cpu->mem, 0x7000 + 4, 0x00006000);      // ESP0
    mem_write32(cpu->mem, 0x7000 + 8, 0x00000010);      // SS0
    for(u32 i=0; i<0x40; i++) mem_write8(cpu->mem, 0x5FC0 + i, 0xCC);
}
/* caller at this CPL in a flat 32-bit stack at ESP=0x4FF8 with two dwords on it, CS:EIP = code:0x1234 */
static void set_gate_caller(CPU *cpu, u8 cpl) {
    cpu_set_cpl(cpu, cpl);
    cpu->seg[SEG_CS].selector = (cpl == 3) ? 0x2B : 0x08;
    cpu->seg[SEG_SS].selector = (cpl == 3) ? 0x4B : 0x10;
    cpu->seg[SEG_SS].s = true;
    cpu->seg[SEG_SS].valid = true;
    set_stack(cpu, true, 0x4FF8);
    for(u32 i=0; i<0x40; i++) mem_write8(cpu->mem, 0x4FC0 + i, 0xCC);
    mem_write32(cpu->mem, 0x4FF8, 0x11111111);          // top of stack: last pushed parameter
    mem_write32(cpu->mem, 0x4FFC, 0x22222222);
    cpu->eip = 0x1234;
}
/* identity map of the first megabyte as user pages, directory at 0x20000 and table at 0x21000, paging on */
static void map_low_memory(CPU *cpu) {
    mem_write32(cpu->mem, 0x20000, 0x00021000 | PTE_P | PTE_RW | PTE_US);
    for(u32 i=0; i<0x100; i++)
        mem_write32(cpu->mem, 0x21000 + i * 4, (i << PAGE_SHIFT) | PTE_P | PTE_RW | PTE_US);
    cpu->cr[CREG_CR0] |= CR0_PG;
    cpu_write_cr3(cpu, 0x20000);
}
/* change the flags of one page of map_low_memory */
static void set_page_flags(CPU *cpu, u32 linear, u32 flags) {
    mem_write32(cpu->mem, 0x21000 + (linear >> PAGE_SHIFT) * 4, (linear & PAGE_MASK) | flags);
    cpu_write_cr3(cpu, 0x20000);
}
/* far CALL to this selector, the offset of the instruction is 0xDEAD */
static RaisedException call_gate(u16 selector) {
    FarCallArgs args = {.selector=selector, .offset=0xDEAD, .opsize=SIZE_DWORD};
    return exception_wrapper(prot_far_call_wrapper, (void *) &args);
}
/* far JMP to this selector, the offset of the instruction is 0xDEAD */
static RaisedException jmp_gate(u16 selector) {
    FarJumpArgs args = {.selector=selector, .offset=0xDEAD, .opsize=SIZE_DWORD};
    return exception_wrapper(prot_far_jump_wrapper, (void *) &args);
}
/* true when the caller of set_gate_caller has not moved */
static bool caller_untouched(CPU *cpu, u8 cpl) {
    return cpu_get_cpl(cpu) == cpl && cpu->seg[SEG_CS].selector == ((cpl == 3) ? 0x2B : 0x08) &&
           cpu->seg[SEG_SS].selector == ((cpl == 3) ? 0x4B : 0x10) && cpu->gpr[REG_ESP] == 0x4FF8 && cpu->eip == 0x1234;
}
/* far RET with this immediate and operand size */
static RaisedException far_return(u16 pop_bytes, u8 opsize) {
    FarReturnArgs args = {.pop_bytes=pop_bytes, .opsize=opsize};
    return exception_wrapper(prot_far_return_wrapper, (void *) &args);
}
/* ring 0 at 0x08:0x3000 on the inner stack, holding the frame of a call from 0x2B:0x1234 with SS:ESP = 0x4B:0x4FF8 */
static void set_outer_return_frame(CPU *cpu, u16 pop_bytes) {
    set_gate_caller(cpu, 0);
    write_table_entry(cpu, cpu->gdtr.base, 0x68, 0x00CF7200, 0x0000FFFF);   // data DPL=3 not present
    write_table_entry(cpu, cpu->gdtr.base, 0x70, 0x00CFF000, 0x0000FFFF);   // read-only data DPL=3
    write_table_entry(cpu, cpu->gdtr.base, 0x78, 0x00CF7A00, 0x0000FFFF);   // code DPL=3 not present
    write_table_entry(cpu, cpu->gdtr.base, 0x80, 0x0040FA00, 0x00000FFF);   // code DPL=3 limit 0x0FFF
    cpu->eip = 0x3000;
    cpu->gpr[REG_ESP] = 0x5FF0 - pop_bytes;
    u32 esp = cpu->gpr[REG_ESP];
    mem_write32(cpu->mem, esp, 0x00001234);                     // return EIP
    mem_write32(cpu->mem, esp + 4, 0x0000002B);                 // return CS
    for(u16 i=0; i<pop_bytes; i++) mem_write8(cpu->mem, esp + 8 + i, 0xAA);
    mem_write32(cpu->mem, esp + 8 + pop_bytes, 0x00004FF8);     // caller ESP
    mem_write32(cpu->mem, esp + 12 + pop_bytes, 0x0000004B);    // caller SS
}
/* true when the ring 0 state of set_outer_return_frame has not moved */
static bool inner_untouched(CPU *cpu, u16 pop_bytes) {
    return cpu_get_cpl(cpu) == 0 && cpu->seg[SEG_CS].selector == 0x08 && cpu->seg[SEG_SS].selector == 0x10 &&
           cpu->gpr[REG_ESP] == (u32)(0x5FF0 - pop_bytes) && cpu->eip == 0x3000;
}
/* arguments and result of prot_validate_descriptor */
typedef struct {
    u16 selector;
    SegmentDescriptor desc;
    DescriptorRaw raw;
    bool found;
} ValidateArgs;
/* wrapper function for prot_validate_descriptor used for exception_wrapper func arg */
static void validate_descriptor_wrapper(CPU *cpu, void *_args) {
    ValidateArgs *args = (ValidateArgs*) _args;
    args->found = prot_validate_descriptor(cpu, args->selector, &args->desc, &args->raw);
}
/* true when the lookup of this selector finds a descriptor and raises nothing */
static bool descriptor_found(u16 selector, ValidateArgs *args) {
    args->selector = selector;
    args->found = false;
    RaisedException exc = exception_wrapper(validate_descriptor_wrapper, (void *) args);
    return !exc.raised && args->found;
}
/* true when the lookup of this selector finds nothing and raises nothing */
static bool descriptor_missing(u16 selector, ValidateArgs *args) {
    args->selector = selector;
    args->found = true;
    RaisedException exc = exception_wrapper(validate_descriptor_wrapper, (void *) args);
    return !exc.raised && !args->found;
}
/* give LDTR a two-entry table at 0x9000, entry 0x08 is 32-bit data DPL=3 */
static void load_small_ldt(CPU *cpu) {
    cpu->ldtr.selector = 0x40;
    cpu->ldtr.base = 0x9000;
    cpu->ldtr.limit = 0x0F;
    cpu->ldtr.valid = true;
    write_table_entry(cpu, 0x9000, 0x00, 0x00000000, 0x00000000);
    write_table_entry(cpu, 0x9000, 0x08, 0x00CFF200, 0x0000FFFF);
}
/* a present descriptor with this type, S bit and DPL */
static SegmentDescriptor make_descriptor(u8 type, bool s, u8 dpl) {
    SegmentDescriptor d = {.type=type, .s=s, .dpl=dpl, .present=true, .limit=0xFFFF, .limit_raw=0xFFFF};
    return d;
}
/* load_protected_gdt followed by descriptors with DPL=3 for the pointer validation instructions */
static void load_pointer_gdt(CPU *cpu) {
    load_protected_gdt(cpu);
    cpu->gdtr.limit = 0x7F;
    write_table_entry(cpu, cpu->gdtr.base, 0x48, 0x00CFF200, 0x0000FFFF);   // writable data
    write_table_entry(cpu, cpu->gdtr.base, 0x50, 0x00CFF000, 0x0000FFFF);   // read-only data
    write_table_entry(cpu, cpu->gdtr.base, 0x58, 0x00CFF800, 0x0000FFFF);   // execute-only code
    write_table_entry(cpu, cpu->gdtr.base, 0x60, 0x0000EC00, 0x00083000);   // 32-bit call gate
    write_table_entry(cpu, cpu->gdtr.base, 0x68, 0x0000EE00, 0x00083000);   // 32-bit interrupt gate
    write_table_entry(cpu, cpu->gdtr.base, 0x70, 0x0000E900, 0x70000067);   // available 32-bit TSS, limit 0x67
    write_table_entry(cpu, cpu->gdtr.base, 0x78, 0x0000F200, 0x00001234);   // 16-bit data, limit 0x1234
}
/* 16-bit protected mode code at this CPL with CF, PF, AF, SF and OF set */
static void set_pointer_state(CPU *cpu, u8 cpl) {
    set_protected_cpl_iopl(cpu, cpl, 0);
    cpu->eflags |= EFLAGS_CF | EFLAGS_PF | EFLAGS_AF | EFLAGS_SF | EFLAGS_OF;
}
/* true when the instruction raises nothing, sets ZF and keeps the other status flags */
static bool sets_zf(CPU *cpu, u8 *bytes, u8 n) {
    u32 others = EFLAGS_CF | EFLAGS_PF | EFLAGS_AF | EFLAGS_SF | EFLAGS_OF;
    cpu->eflags &= ~EFLAGS_ZF;
    RaisedException exc = run_instruction(cpu, bytes, n);
    return !exc.raised && (cpu->eflags & EFLAGS_ZF) && (cpu->eflags & others) == others;
}
/* true when the instruction raises nothing, clears ZF and keeps the other status flags */
static bool clears_zf(CPU *cpu, u8 *bytes, u8 n) {
    u32 others = EFLAGS_CF | EFLAGS_PF | EFLAGS_AF | EFLAGS_SF | EFLAGS_OF;
    cpu->eflags |= EFLAGS_ZF;
    RaisedException exc = run_instruction(cpu, bytes, n);
    return !exc.raised && !(cpu->eflags & EFLAGS_ZF) && (cpu->eflags & others) == others;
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
TEST_CASE(privileged_instructions_at_cpl3_raise_gp_0) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong = 0;
    // HLT, CLTS, MOV CR0/EAX, MOV EAX/CR0, MOV DR0/EAX, LGDT [BX], LIDT [BX], LMSW AX, LLDT AX, LTR AX
    u8 code[10][3] = {
        {0xF4, 0x90, 0x90}, {0x0F, 0x06, 0x90}, {0x0F, 0x22, 0xC0}, {0x0F, 0x20, 0xC0}, {0x0F, 0x23, 0xC0},
        {0x0F, 0x01, 0x17}, {0x0F, 0x01, 0x1F}, {0x0F, 0x01, 0xF0}, {0x0F, 0x00, 0xD0}, {0x0F, 0x00, 0xD8}
    };
    for(u8 i=0; i<10; i++) {
        // Initial values
        set_protected_cpl_iopl(&cpu, 3, 3);     // IOPL does not help a privileged instruction
        cpu.cr[CREG_CR0] |= CR0_TS;
        cpu.gpr[REG_EAX] = 0;
        cpu.gpr[REG_EBX] = 0x3000;
        u32 prev_cr0 = cpu.cr[CREG_CR0];
        u32 prev_gdtr_base = cpu.gdtr.base;
        u32 prev_idtr_base = cpu.idtr.base;
        RaisedException exc = run_instruction(&cpu, code[i], 3);
        // Expected: #GP(0) and nothing changed
        if(!is_gp0(exc)) count_wrong++;
        if(cpu.halted) count_wrong++;
        if(cpu.cr[CREG_CR0] != prev_cr0) count_wrong++;
        if(cpu.gdtr.base != prev_gdtr_base) count_wrong++;
        if(cpu.idtr.base != prev_idtr_base) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(privileged_at_cpl1_and_cpl2_raise_gp_0) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong = 0;
    for(u8 cpl=1; cpl<3; cpl++) {
        // Initial values
        set_protected_cpl_iopl(&cpu, cpl, 3);
        RaisedException exc = run_instruction(&cpu, (u8[]){0x0F, 0x06}, 2);    // 0F 06 = CLTS
        if(!is_gp0(exc)) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(hlt_at_cpl0_halts) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_protected_cpl_iopl(&cpu, 0, 0);
    RaisedException exc = run_instruction(&cpu, (u8[]){0xF4}, 1);       // F4 = HLT
    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT(cpu.halted);
    fixture_destroy();
}
TEST_CASE(lgdt_at_cpl0_loads_gdtr) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values: limit=0x0027, base=0x00008E84 at DS:0x3000
    set_protected_cpl_iopl(&cpu, 0, 0);
    cpu.gpr[REG_EBX] = 0x3000;
    mem_write16(cpu.mem, 0x3000, 0x0027);
    mem_write32(cpu.mem, 0x3002, 0x00008E84);
    RaisedException exc = run_instruction(&cpu, (u8[]){0x66, 0x0F, 0x01, 0x17}, 4);     // 66 0F 01 17 = LGDT [BX]
    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gdtr.limit, 0x0027);
    TEST_ASSERT_EQ_U32(cpu.gdtr.base, 0x00008E84);
    fixture_destroy();
}
TEST_CASE(mov_from_cr0_at_cpl0_reads_cr0) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_protected_cpl_iopl(&cpu, 0, 0);
    cpu.gpr[REG_EAX] = 0;
    RaisedException exc = run_instruction(&cpu, (u8[]){0x0F, 0x20, 0xC0}, 3);   // 0F 20 C0 = MOV EAX, CR0
    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], cpu.cr[CREG_CR0]);
    TEST_ASSERT(cpu.gpr[REG_EAX] & CR0_PE);
    fixture_destroy();
}
TEST_CASE(privileged_instructions_pass_in_real_mode) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    cpu.cr[CREG_CR0] |= CR0_TS;
    RaisedException exc = run_instruction(&cpu, (u8[]){0x0F, 0x06}, 2);     // 0F 06 = CLTS
    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT(!(cpu.cr[CREG_CR0] & CR0_TS));

    exc = run_instruction(&cpu, (u8[]){0xF4}, 1);                           // F4 = HLT
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT(cpu.halted);
    fixture_destroy();
}
TEST_CASE(store_instructions_are_not_privileged) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_protected_cpl_iopl(&cpu, 3, 0);
    cpu.gdtr.base = 0x00008E84;
    cpu.gdtr.limit = 0x0027;
    cpu.idtr.base = 0x00012340;
    cpu.idtr.limit = 0x07FF;
    cpu.gpr[REG_EAX] = 0;
    cpu.gpr[REG_EBX] = 0x3000;

    // 0F 01 E0 = SMSW AX
    RaisedException exc = run_instruction(&cpu, (u8[]){0x0F, 0x01, 0xE0}, 3);
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX] & 0xFFFF, cpu.cr[CREG_CR0] & 0xFFFF);

    // 0F 01 07 = SGDT [BX]
    exc = run_instruction(&cpu, (u8[]){0x0F, 0x01, 0x07}, 3);
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x3000), 0x0027);

    // 0F 01 0F = SIDT [BX]
    exc = run_instruction(&cpu, (u8[]){0x0F, 0x01, 0x0F}, 3);
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x3000), 0x07FF);
    fixture_destroy();
}
TEST_CASE(clts_clears_only_ts) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_protected_cpl_iopl(&cpu, 0, 0);
    cpu.cr[CREG_CR0] |= CR0_TS | CR0_MP | CR0_EM;
    u32 prev_cr0 = cpu.cr[CREG_CR0];
    RaisedException exc = run_instruction(&cpu, (u8[]){0x0F, 0x06}, 2);     // 0F 06 = CLTS
    // Expected: TS=0, every other bit is the same as before
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.cr[CREG_CR0], prev_cr0 & ~CR0_TS);
    TEST_ASSERT_EQ_U32(cpu_get_mode(&cpu), CPU_MODE_PROTECTED);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 0);
    fixture_destroy();
}
TEST_CASE(cli_at_cpl_above_iopl_raises_gp_0) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_protected_cpl_iopl(&cpu, 3, 0);     // CPL=3, IOPL=0
    cpu.eflags |= EFLAGS_IF;
    RaisedException exc = run_instruction(&cpu, (u8[]){0xFA}, 1);       // FA = CLI
    // Expected
    TEST_ASSERT(is_gp0(exc));
    TEST_ASSERT(cpu.eflags & EFLAGS_IF);    // IF=1
    fixture_destroy();
}
TEST_CASE(cli_at_cpl_within_iopl_clears_if) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_protected_cpl_iopl(&cpu, 3, 3);     // CPL=3, IOPL=3
    cpu.eflags |= EFLAGS_IF;
    RaisedException exc = run_instruction(&cpu, (u8[]){0xFA}, 1);       // FA = CLI
    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT(!(cpu.eflags & EFLAGS_IF)); // IF=0
    fixture_destroy();
}
TEST_CASE(sti_at_cpl_above_iopl_raises_gp_0) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_protected_cpl_iopl(&cpu, 2, 1);     // CPL=2, IOPL=1
    RaisedException exc = run_instruction(&cpu, (u8[]){0xFB}, 1);       // FB = STI
    // Expected
    TEST_ASSERT(is_gp0(exc));
    TEST_ASSERT(!(cpu.eflags & EFLAGS_IF)); // IF=0
    fixture_destroy();
}
TEST_CASE(sti_at_cpl_within_iopl_sets_if) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_protected_cpl_iopl(&cpu, 0, 0);     // CPL=0, IOPL=0
    RaisedException exc = run_instruction(&cpu, (u8[]){0xFB}, 1);       // FB = STI
    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT(cpu.eflags & EFLAGS_IF);    // IF=1
    fixture_destroy();
}
TEST_CASE(cli_sti_allowed_only_when_cpl_at_most_iopl) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong = 0;
    for(u8 cpl=0; cpl<4; cpl++) {
        for(u8 iopl=0; iopl<4; iopl++) {
            // Initial values
            set_protected_cpl_iopl(&cpu, cpl, iopl);
            bool allowed = cpl <= iopl;
            // FA = CLI
            RaisedException exc = run_instruction(&cpu, (u8[]){0xFA}, 1);
            if(exc.raised == allowed) count_wrong++;
            if(!allowed && !is_gp0(exc)) count_wrong++;
            // FB = STI
            exc = run_instruction(&cpu, (u8[]){0xFB}, 1);
            if(exc.raised == allowed) count_wrong++;
            if(!allowed && !is_gp0(exc)) count_wrong++;
        }
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(port_io_at_cpl_within_iopl_passes) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_protected_cpl_iopl(&cpu, 0, 0);     // CPL=0, IOPL=0
    RaisedException exc = run_instruction(&cpu, (u8[]){0xE4, 0x80}, 2);     // E4 80 = IN AL, 0x80
    TEST_ASSERT(!exc.raised);

    set_protected_cpl_iopl(&cpu, 3, 3);     // CPL=3, IOPL=3
    exc = run_instruction(&cpu, (u8[]){0xE6, 0x80}, 2);                     // E6 80 = OUT 0x80, AL
    TEST_ASSERT(!exc.raised);
    fixture_destroy();
}
TEST_CASE(io_bitmap_decides_when_cpl_above_iopl) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_protected_cpl_iopl(&cpu, 3, 0);     // CPL=3, IOPL=0
    set_io_tss(&cpu);

    RaisedException exc = run_instruction(&cpu, (u8[]){0xE4, 0x60}, 2);     // E4 60 = IN AL, 0x60
    TEST_ASSERT(!exc.raised);
    exc = run_instruction(&cpu, (u8[]){0xE4, 0x61}, 2);                     // E4 61 = IN AL, 0x61
    TEST_ASSERT(is_gp0(exc));
    exc = run_instruction(&cpu, (u8[]){0xE6, 0x60}, 2);                     // E6 60 = OUT 0x60, AL
    TEST_ASSERT(!exc.raised);
    exc = run_instruction(&cpu, (u8[]){0xE6, 0x61}, 2);                     // E6 61 = OUT 0x61, AL
    TEST_ASSERT(is_gp0(exc));
    fixture_destroy();
}
TEST_CASE(io_bitmap_is_skipped_when_cpl_within_iopl) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_protected_cpl_iopl(&cpu, 3, 3);     // CPL=3, IOPL=3
    set_io_tss(&cpu);
    RaisedException exc = run_instruction(&cpu, (u8[]){0xE4, 0x61}, 2);     // E4 61 = IN AL, 0x61
    TEST_ASSERT(!exc.raised);

    set_protected_cpl_iopl(&cpu, 0, 0);     // CPL=0, IOPL=0
    exc = run_instruction(&cpu, (u8[]){0xE6, 0x61}, 2);                     // E6 61 = OUT 0x61, AL
    TEST_ASSERT(!exc.raised);
    fixture_destroy();
}
TEST_CASE(io_port_allowed_by_iopl_or_by_bitmap) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong = 0;
    for(u8 cpl=0; cpl<4; cpl++) {
        for(u8 iopl=0; iopl<4; iopl++) {
            // Initial values
            set_protected_cpl_iopl(&cpu, cpl, iopl);
            set_io_tss(&cpu);
            bool within_iopl = cpl <= iopl;
            // Port 0x60 is clear in the bit map: always allowed
            RaisedException exc = run_instruction(&cpu, (u8[]){0xE4, 0x60}, 2);
            if(exc.raised) count_wrong++;
            // Port 0x61 is set in the bit map: only IOPL can allow it
            exc = run_instruction(&cpu, (u8[]){0xE4, 0x61}, 2);
            if(exc.raised == within_iopl) count_wrong++;
            if(!within_iopl && !is_gp0(exc)) count_wrong++;
        }
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(io_bitmap_checks_every_port_of_the_operand) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_protected_cpl_iopl(&cpu, 3, 0);     // CPL=3, IOPL=0
    set_io_tss(&cpu);

    RaisedException exc = run_instruction(&cpu, (u8[]){0xE5, 0x5E}, 2);     // E5 5E = IN AX, 0x5E
    TEST_ASSERT(!exc.raised);
    exc = run_instruction(&cpu, (u8[]){0xE5, 0x60}, 2);                     // E5 60 = IN AX, 0x60
    TEST_ASSERT(is_gp0(exc));
    exc = run_instruction(&cpu, (u8[]){0x66, 0xE5, 0x5E}, 3);               // 66 E5 5E = IN EAX, 0x5E
    TEST_ASSERT(is_gp0(exc));
    exc = run_instruction(&cpu, (u8[]){0x66, 0xE5, 0x62}, 3);               // 66 E5 62 = IN EAX, 0x62
    TEST_ASSERT(!exc.raised);
    fixture_destroy();
}
TEST_CASE(io_denied_out_never_reaches_the_device) {
    fixture_init(MEM_EXTENDED_BASE);
    u32 accesses = 0;
    // Initial values
    set_protected_cpl_iopl(&cpu, 3, 0);     // CPL=3, IOPL=0
    set_io_tss(&cpu);
    iobus_register(cpu.io, 0x60, 2, counting_port_read, counting_port_write, &accesses, "counter");

    RaisedException exc = run_instruction(&cpu, (u8[]){0xE6, 0x61}, 2);     // E6 61 = OUT 0x61, AL
    // Expected
    TEST_ASSERT(is_gp0(exc));
    TEST_ASSERT_EQ_U32(accesses, 0);

    exc = run_instruction(&cpu, (u8[]){0xE6, 0x60}, 2);                     // E6 60 = OUT 0x60, AL
    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(accesses, 1);
    fixture_destroy();
}
TEST_CASE(io_denied_in_reads_no_device_and_keeps_al) {
    fixture_init(MEM_EXTENDED_BASE);
    u32 accesses = 0;
    // Initial values
    set_protected_cpl_iopl(&cpu, 3, 0);     // CPL=3, IOPL=0
    set_io_tss(&cpu);
    iobus_register(cpu.io, 0x60, 2, counting_port_read, counting_port_write, &accesses, "counter");
    cpu.gpr[REG_EAX] = 0x00000055;

    RaisedException exc = run_instruction(&cpu, (u8[]){0xE4, 0x61}, 2);     // E4 61 = IN AL, 0x61
    // Expected
    TEST_ASSERT(is_gp0(exc));
    TEST_ASSERT_EQ_U32(accesses, 0);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], 0x00000055);

    exc = run_instruction(&cpu, (u8[]){0xE4, 0x60}, 2);                     // E4 60 = IN AL, 0x60
    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(accesses, 1);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], 0x000000A5);
    fixture_destroy();
}
TEST_CASE(io_bitmap_applies_to_dx_forms) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong = 0;
    // Initial values
    set_protected_cpl_iopl(&cpu, 3, 0);     // CPL=3, IOPL=0
    set_io_tss(&cpu);

    // EC = IN AL, DX   ED = IN AX, DX   EE = OUT DX, AL   EF = OUT DX, AX
    u8 opcodes[4] = {0xEC, 0xED, 0xEE, 0xEF};
    for(u8 i=0; i<4; i++) {
        cpu.gpr[REG_EDX] = 0x0061;
        RaisedException exc = run_instruction(&cpu, (u8[]){opcodes[i]}, 1);
        if(!is_gp0(exc)) count_wrong++;

        cpu.gpr[REG_EDX] = 0x0062;
        exc = run_instruction(&cpu, (u8[]){opcodes[i]}, 1);
        if(exc.raised) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(io_bitmap_applies_to_string_io) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_protected_cpl_iopl(&cpu, 3, 0);     // CPL=3, IOPL=0
    set_io_tss(&cpu);
    cpu.gpr[REG_EDX] = 0x0061;
    cpu.gpr[REG_ESI] = 0x3000;
    cpu.gpr[REG_EDI] = 0x4000;
    mem_write8(cpu.mem, 0x4000, 0x77);

    RaisedException exc = run_instruction(&cpu, (u8[]){0x6C}, 1);           // 6C = INSB
    // Expected: nothing stored, EDI not advanced
    TEST_ASSERT(is_gp0(exc));
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0x4000), 0x77);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EDI], 0x4000);

    exc = run_instruction(&cpu, (u8[]){0x6E}, 1);                           // 6E = OUTSB
    // Expected: ESI not advanced
    TEST_ASSERT(is_gp0(exc));
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESI], 0x3000);

    // Port 0x60 is clear in the bit map
    cpu.gpr[REG_EDX] = 0x0060;
    exc = run_instruction(&cpu, (u8[]){0x6C}, 1);                           // 6C = INSB
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EDI], 0x4001);
    exc = run_instruction(&cpu, (u8[]){0x6E}, 1);                           // 6E = OUTSB
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESI], 0x3001);
    fixture_destroy();
}
TEST_CASE(io_rep_ins_with_zero_count_does_not_fault) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_protected_cpl_iopl(&cpu, 3, 0);     // CPL=3, IOPL=0
    set_io_tss(&cpu);
    cpu.gpr[REG_EDX] = 0x0061;
    cpu.gpr[REG_ECX] = 0;
    cpu.gpr[REG_EDI] = 0x4000;

    RaisedException exc = run_instruction(&cpu, (u8[]){0xF3, 0x6C}, 2);     // F3 6C = REP INSB
    // Expected: no iteration, no port access, no check
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EDI], 0x4000);

    cpu.gpr[REG_ECX] = 1;
    exc = run_instruction(&cpu, (u8[]){0xF3, 0x6C}, 2);
    TEST_ASSERT(is_gp0(exc));
    fixture_destroy();
}
TEST_CASE(io_without_tss_above_iopl_raises_gp_0) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_protected_cpl_iopl(&cpu, 3, 0);     // CPL=3, IOPL=0
    set_io_tss(&cpu);
    cpu.tr.valid = false;

    RaisedException exc = run_instruction(&cpu, (u8[]){0xE4, 0x60}, 2);     // E4 60 = IN AL, 0x60
    TEST_ASSERT(is_gp0(exc));
    exc = run_instruction(&cpu, (u8[]){0xE6, 0x60}, 2);                     // E6 60 = OUT 0x60, AL
    TEST_ASSERT(is_gp0(exc));
    fixture_destroy();
}
TEST_CASE(io_port_beyond_the_bitmap_raises_gp_0) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_protected_cpl_iopl(&cpu, 3, 0);     // CPL=3, IOPL=0
    set_io_tss(&cpu);

    cpu.gpr[REG_EDX] = 0x00FF;
    RaisedException exc = run_instruction(&cpu, (u8[]){0xEC}, 1);           // EC = IN AL, DX
    TEST_ASSERT(!exc.raised);
    cpu.gpr[REG_EDX] = 0x03F8;
    exc = run_instruction(&cpu, (u8[]){0xEC}, 1);
    TEST_ASSERT(is_gp0(exc));
    fixture_destroy();
}
TEST_CASE(io_bitmap_does_not_rescue_cli_and_sti) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_protected_cpl_iopl(&cpu, 3, 0);     // CPL=3, IOPL=0
    set_io_tss(&cpu);

    RaisedException exc = run_instruction(&cpu, (u8[]){0xFA}, 1);           // FA = CLI
    TEST_ASSERT(is_gp0(exc));
    exc = run_instruction(&cpu, (u8[]){0xFB}, 1);                           // FB = STI
    TEST_ASSERT(is_gp0(exc));
    fixture_destroy();
}
TEST_CASE(io_real_mode_ignores_the_bitmap) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_io_tss(&cpu);

    RaisedException exc = run_instruction(&cpu, (u8[]){0xE4, 0x61}, 2);     // E4 61 = IN AL, 0x61
    TEST_ASSERT(!exc.raised);
    exc = run_instruction(&cpu, (u8[]){0xE6, 0x61}, 2);                     // E6 61 = OUT 0x61, AL
    TEST_ASSERT(!exc.raised);
    fixture_destroy();
}
TEST_CASE(popf_at_cpl3_keeps_iopl_and_if_without_fault) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values: CPL=3, IOPL=0, IF=0, the popped word asks for IOPL=3, IF=1, CF=1
    set_protected_cpl_iopl(&cpu, 3, 0);
    mem_write16(cpu.mem, 0x2000, 0x3203);
    RaisedException exc = run_instruction(&cpu, (u8[]){0x9D}, 1);       // 9D = POPF
    // Expected: no fault, the privileged bits are the same as before
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x2002);
    TEST_ASSERT(cpu_get_eflags(&cpu) & EFLAGS_CF);                      // CF=1
    TEST_ASSERT(!(cpu_get_eflags(&cpu) & EFLAGS_IF));                   // IF=0
    TEST_ASSERT_EQ_U32(IOPL(cpu_get_eflags(&cpu)), 0);                  // IOPL=0
    fixture_destroy();
}
TEST_CASE(popf_at_cpl0_loads_iopl_and_if) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values: CPL=0, IOPL=0, IF=0, the popped word asks for IOPL=3, IF=1
    set_protected_cpl_iopl(&cpu, 0, 0);
    mem_write16(cpu.mem, 0x2000, 0x3202);
    RaisedException exc = run_instruction(&cpu, (u8[]){0x9D}, 1);       // 9D = POPF
    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT(cpu_get_eflags(&cpu) & EFLAGS_IF);                      // IF=1
    TEST_ASSERT_EQ_U32(IOPL(cpu_get_eflags(&cpu)), 3);                  // IOPL=3
    fixture_destroy();
}
TEST_CASE(lldt_register_operand_loads_ldtr) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values: selector 0x40 is the LDT descriptor, base=0, limit=0x67
    load_protected_gdt(&cpu);
    set_protected_cpl_iopl(&cpu, 0, 0);
    cpu.ldtr.valid = false;
    cpu.gpr[REG_EAX] = 0xFFFF0040;      // only the low word is the selector
    RaisedException exc = run_instruction(&cpu, (u8[]){0x0F, 0x00, 0xD0}, 3);   // 0F 00 D0 = LLDT AX
    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.ldtr.selector, 0x40);
    TEST_ASSERT_EQ_U32(cpu.ldtr.base, 0);
    TEST_ASSERT_EQ_U32(cpu.ldtr.limit, 0x67);       // limit=0x67
    TEST_ASSERT(cpu.ldtr.valid);
    fixture_destroy();
}
TEST_CASE(lldt_memory_operand_loads_ldtr) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values: the selector is the word at DS:0x3000
    load_protected_gdt(&cpu);
    set_protected_cpl_iopl(&cpu, 0, 0);
    cpu.ldtr.valid = false;
    cpu.gpr[REG_EBX] = 0x3000;
    mem_write16(cpu.mem, 0x3000, 0x0040);
    RaisedException exc = run_instruction(&cpu, (u8[]){0x0F, 0x00, 0x17}, 3);   // 0F 00 17 = LLDT [BX]
    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.ldtr.selector, 0x40);
    TEST_ASSERT_EQ_U32(cpu.ldtr.limit, 0x67);
    TEST_ASSERT(cpu.ldtr.valid);
    fixture_destroy();
}
TEST_CASE(lldt_null_selector_marks_ldtr_invalid) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    load_protected_gdt(&cpu);
    set_protected_cpl_iopl(&cpu, 0, 0);
    cpu.ldtr.selector = 0x40;
    cpu.ldtr.valid = true;
    cpu.gpr[REG_EAX] = 0x0000;
    RaisedException exc = run_instruction(&cpu, (u8[]){0x0F, 0x00, 0xD0}, 3);   // 0F 00 D0 = LLDT AX
    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT(!cpu.ldtr.valid);
    TEST_ASSERT_EQ_U32(cpu.ldtr.selector, 0x0000);
    fixture_destroy();
}
TEST_CASE(lldt_at_cpl3_raises_gp_0) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    load_protected_gdt(&cpu);
    set_protected_cpl_iopl(&cpu, 3, 3);
    cpu.ldtr.valid = false;
    cpu.gpr[REG_EAX] = 0x0040;
    RaisedException exc = run_instruction(&cpu, (u8[]){0x0F, 0x00, 0xD0}, 3);   // 0F 00 D0 = LLDT AX
    // Expected
    TEST_ASSERT(is_gp0(exc));
    TEST_ASSERT(!cpu.ldtr.valid);
    fixture_destroy();
}
TEST_CASE(lldt_to_data_descriptor_raises_gp_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    load_protected_gdt(&cpu);
    set_protected_cpl_iopl(&cpu, 0, 0);
    cpu.ldtr.valid = false;
    cpu.gpr[REG_EAX] = 0x0010;          // selector 0x10 is a data segment
    RaisedException exc = run_instruction(&cpu, (u8[]){0x0F, 0x00, 0xD0}, 3);   // 0F 00 D0 = LLDT AX
    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x10);
    TEST_ASSERT(!cpu.ldtr.valid);
    fixture_destroy();
}
TEST_CASE(lldt_and_sldt_raise_ud_in_real_mode) {
    fixture_init(MEM_EXTENDED_BASE);
    // 0F 00 D0 = LLDT AX
    RaisedException exc = run_instruction(&cpu, (u8[]){0x0F, 0x00, 0xD0}, 3);
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_UD);

    // 0F 00 C0 = SLDT AX
    exc = run_instruction(&cpu, (u8[]){0x0F, 0x00, 0xC0}, 3);
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_UD);
    fixture_destroy();
}
TEST_CASE(sldt_stores_selector_loaded_by_lldt) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    load_protected_gdt(&cpu);
    set_protected_cpl_iopl(&cpu, 0, 0);
    cpu.gpr[REG_EAX] = 0x0040;
    RaisedException exc = run_instruction(&cpu, (u8[]){0x0F, 0x00, 0xD0}, 3);   // 0F 00 D0 = LLDT AX
    TEST_ASSERT(!exc.raised);

    cpu.gpr[REG_ECX] = 0xABCDFFFF;
    exc = run_instruction(&cpu, (u8[]){0x0F, 0x00, 0xC1}, 3);                   // 0F 00 C1 = SLDT CX
    // Expected: only the low word of the register is written
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ECX], 0xABCD0040);       // CX=0x0040
    fixture_destroy();
}
TEST_CASE(sldt_after_null_load_stores_zero) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    load_protected_gdt(&cpu);
    set_protected_cpl_iopl(&cpu, 0, 0);
    cpu.ldtr.selector = 0x40;
    cpu.gpr[REG_EAX] = 0x0000;
    RaisedException exc = run_instruction(&cpu, (u8[]){0x0F, 0x00, 0xD0}, 3);   // 0F 00 D0 = LLDT AX
    TEST_ASSERT(!exc.raised);

    cpu.gpr[REG_ECX] = 0xFFFF;
    exc = run_instruction(&cpu, (u8[]){0x0F, 0x00, 0xC1}, 3);                   // 0F 00 C1 = SLDT CX
    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ECX] & 0xFFFF, 0x0000);  // CX=0x0000
    fixture_destroy();
}
TEST_CASE(sldt_memory_operand_writes_one_word) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    load_protected_gdt(&cpu);
    set_protected_cpl_iopl(&cpu, 0, 0);
    cpu.ldtr.selector = 0x40;
    cpu.gpr[REG_EBX] = 0x3000;
    mem_write32(cpu.mem, 0x3000, 0xFFFFFFFF);
    RaisedException exc = run_instruction(&cpu, (u8[]){0x0F, 0x00, 0x07}, 3);   // 0F 00 07 = SLDT [BX]
    // Expected: two bytes, the next two are the same as before
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x3000), 0xFFFF0040);
    fixture_destroy();
}
TEST_CASE(sldt_is_not_privileged) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    load_protected_gdt(&cpu);
    set_protected_cpl_iopl(&cpu, 3, 0);
    cpu.ldtr.selector = 0x40;
    cpu.gpr[REG_ECX] = 0;
    RaisedException exc = run_instruction(&cpu, (u8[]){0x0F, 0x00, 0xC1}, 3);   // 0F 00 C1 = SLDT CX
    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ECX] & 0xFFFF, 0x0040);
    fixture_destroy();
}
TEST_CASE(sldt_to_read_only_segment_raises_gp_0) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values: DS is read-only data
    load_protected_gdt(&cpu);
    set_protected_cpl_iopl(&cpu, 0, 0);
    cpu.ldtr.selector = 0x40;
    cpu.seg[SEG_DS].type = 0x1;
    cpu.gpr[REG_EBX] = 0x3000;
    mem_write16(cpu.mem, 0x3000, 0xFFFF);
    RaisedException exc = run_instruction(&cpu, (u8[]){0x0F, 0x00, 0x07}, 3);   // 0F 00 07 = SLDT [BX]
    // Expected
    TEST_ASSERT(is_gp0(exc));
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x3000), 0xFFFF);
    fixture_destroy();
}
TEST_CASE(ltr_register_operand_loads_tr_and_marks_busy) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    load_protected_gdt(&cpu);
    add_tss_entry(&cpu);
    set_protected_cpl_iopl(&cpu, 0, 0);
    cpu.tr.valid = false;
    cpu.gpr[REG_EAX] = 0xFFFF0048;      // only the low word is the selector
    RaisedException exc = run_instruction(&cpu, (u8[]){0x0F, 0x00, 0xD8}, 3);   // 0F 00 D8 = LTR AX
    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.tr.selector, 0x48);
    TEST_ASSERT_EQ_U32(cpu.tr.base, 0x7000);        // base=0x7000
    TEST_ASSERT_EQ_U32(cpu.tr.limit, 0x67);         // limit=0x67
    TEST_ASSERT(cpu.tr.valid);
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0x8E84 + 0x48 + 5), 0x8B);    // access=0x8B
    fixture_destroy();
}
TEST_CASE(ltr_memory_operand_loads_tr) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values: the selector is the word at DS:0x3000
    load_protected_gdt(&cpu);
    add_tss_entry(&cpu);
    set_protected_cpl_iopl(&cpu, 0, 0);
    cpu.tr.valid = false;
    cpu.gpr[REG_EBX] = 0x3000;
    mem_write16(cpu.mem, 0x3000, 0x0048);
    RaisedException exc = run_instruction(&cpu, (u8[]){0x0F, 0x00, 0x1F}, 3);   // 0F 00 1F = LTR [BX]
    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.tr.selector, 0x48);
    TEST_ASSERT_EQ_U32(cpu.tr.base, 0x7000);
    TEST_ASSERT(cpu.tr.valid);
    fixture_destroy();
}
TEST_CASE(ltr_at_cpl3_raises_gp_0) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    load_protected_gdt(&cpu);
    add_tss_entry(&cpu);
    set_protected_cpl_iopl(&cpu, 3, 3);
    cpu.tr.valid = false;
    cpu.gpr[REG_EAX] = 0x0048;
    RaisedException exc = run_instruction(&cpu, (u8[]){0x0F, 0x00, 0xD8}, 3);   // 0F 00 D8 = LTR AX
    // Expected: TR and the GDT entry are the same as before
    TEST_ASSERT(is_gp0(exc));
    TEST_ASSERT(!cpu.tr.valid);
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0x8E84 + 0x48 + 5), 0x89);    // access=0x89
    fixture_destroy();
}
TEST_CASE(ltr_to_data_descriptor_raises_gp_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    load_protected_gdt(&cpu);
    add_tss_entry(&cpu);
    set_protected_cpl_iopl(&cpu, 0, 0);
    cpu.tr.valid = false;
    cpu.gpr[REG_EAX] = 0x0010;          // selector 0x10 is a data segment
    RaisedException exc = run_instruction(&cpu, (u8[]){0x0F, 0x00, 0xD8}, 3);   // 0F 00 D8 = LTR AX
    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x10);
    TEST_ASSERT(!cpu.tr.valid);
    fixture_destroy();
}
TEST_CASE(ltr_twice_raises_gp_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    load_protected_gdt(&cpu);
    add_tss_entry(&cpu);
    set_protected_cpl_iopl(&cpu, 0, 0);
    cpu.gpr[REG_EAX] = 0x0048;
    RaisedException exc = run_instruction(&cpu, (u8[]){0x0F, 0x00, 0xD8}, 3);   // 0F 00 D8 = LTR AX
    TEST_ASSERT(!exc.raised);

    // The first load marked the TSS busy
    exc = run_instruction(&cpu, (u8[]){0x0F, 0x00, 0xD8}, 3);
    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x48);
    fixture_destroy();
}
TEST_CASE(ltr_and_str_raise_ud_in_real_mode) {
    fixture_init(MEM_EXTENDED_BASE);
    // 0F 00 D8 = LTR AX
    RaisedException exc = run_instruction(&cpu, (u8[]){0x0F, 0x00, 0xD8}, 3);
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_UD);

    // 0F 00 C8 = STR AX
    exc = run_instruction(&cpu, (u8[]){0x0F, 0x00, 0xC8}, 3);
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_UD);
    fixture_destroy();
}
TEST_CASE(str_stores_selector_loaded_by_ltr) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    load_protected_gdt(&cpu);
    add_tss_entry(&cpu);
    set_protected_cpl_iopl(&cpu, 0, 0);
    cpu.gpr[REG_EAX] = 0x0048;
    RaisedException exc = run_instruction(&cpu, (u8[]){0x0F, 0x00, 0xD8}, 3);   // 0F 00 D8 = LTR AX
    TEST_ASSERT(!exc.raised);

    cpu.gpr[REG_ECX] = 0xABCDFFFF;
    exc = run_instruction(&cpu, (u8[]){0x0F, 0x00, 0xC9}, 3);                   // 0F 00 C9 = STR CX
    // Expected: only the low word of the register is written
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ECX], 0xABCD0048);       // CX=0x0048
    fixture_destroy();
}
TEST_CASE(str_memory_operand_writes_one_word) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    load_protected_gdt(&cpu);
    set_protected_cpl_iopl(&cpu, 0, 0);
    cpu.tr.selector = 0x48;
    cpu.gpr[REG_EBX] = 0x3000;
    mem_write32(cpu.mem, 0x3000, 0xFFFFFFFF);
    RaisedException exc = run_instruction(&cpu, (u8[]){0x0F, 0x00, 0x0F}, 3);   // 0F 00 0F = STR [BX]
    // Expected: two bytes, the next two are the same as before
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x3000), 0xFFFF0048);
    fixture_destroy();
}
TEST_CASE(str_is_not_privileged) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    load_protected_gdt(&cpu);
    set_protected_cpl_iopl(&cpu, 3, 0);
    cpu.tr.selector = 0x48;
    cpu.gpr[REG_ECX] = 0;
    RaisedException exc = run_instruction(&cpu, (u8[]){0x0F, 0x00, 0xC9}, 3);   // 0F 00 C9 = STR CX
    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ECX] & 0xFFFF, 0x0048);
    fixture_destroy();
}
TEST_CASE(inner_stack_valid_selector_returns_descriptor) {
    fixture_init(MEM_EXTENDED_BASE);
    InnerStackArgs args = {.selector=0x10, .target_dpl=0, .ext=false, .null_vector=EXC_TS};
    load_stack_gdt(&cpu);

    RaisedException exc = exception_wrapper(inner_stack_wrapper, (void *) &args);

    // Expected: the descriptor of 0x10 and the address of its GDT entry
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(args.desc_addr, 0x8E84 + 0x10);
    TEST_ASSERT_EQ_U32(args.desc.limit, 0xFFFFFFFF);
    TEST_ASSERT_EQ_U32(args.desc.dpl, 0);
    TEST_ASSERT(args.desc.db);
    TEST_ASSERT(args.desc.present);
    fixture_destroy();
}
TEST_CASE(inner_stack_validation_loads_nothing) {
    fixture_init(MEM_EXTENDED_BASE);
    load_stack_gdt(&cpu);

    // Initial values
    cpu.seg[SEG_SS].selector = 0x23;
    cpu.gpr[REG_ESP] = 0x00001234;
    u32 prev_entry = mem_read32(cpu.mem, 0x8E84 + 0x10 + 4);

    RaisedException exc = validate_inner_stack(0x10, 0, false, EXC_TS);

    // Expected: SS, ESP and the Accessed bit are left to the caller
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].selector, 0x23);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x00001234);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8E84 + 0x10 + 4), prev_entry);
    fixture_destroy();
}
TEST_CASE(inner_stack_null_uses_the_callers_vector) {
    fixture_init(MEM_EXTENDED_BASE);
    load_stack_gdt(&cpu);

    // Interrupt delivery
    RaisedException exc = validate_inner_stack(0x00, 0, true, EXC_GP);
    TEST_ASSERT(is_fault(exc, EXC_GP, 1));
    exc = validate_inner_stack(0x00, 0, false, EXC_GP);
    TEST_ASSERT(is_fault(exc, EXC_GP, 0));
    // Call gate
    exc = validate_inner_stack(0x00, 0, false, EXC_TS);
    TEST_ASSERT(is_fault(exc, EXC_TS, 0));
    // A null selector with RPL bits is still null
    exc = validate_inner_stack(0x03, 0, false, EXC_TS);
    TEST_ASSERT(is_fault(exc, EXC_TS, 0));
    fixture_destroy();
}
TEST_CASE(inner_stack_outside_table_raises_ts_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    load_stack_gdt(&cpu);

    RaisedException exc = validate_inner_stack(0x60, 0, false, EXC_GP);
    TEST_ASSERT(is_fault(exc, EXC_TS, 0x60));
    fixture_destroy();
}
TEST_CASE(inner_stack_rpl_must_equal_target_level) {
    fixture_init(MEM_EXTENDED_BASE);
    load_stack_gdt(&cpu);

    // 0x10 is DPL=0, the selector carries RPL=3
    RaisedException exc = validate_inner_stack(0x13, 0, false, EXC_GP);
    TEST_ASSERT(is_fault(exc, EXC_TS, 0x10));
    // 0x48 is DPL=3, the selector carries RPL=0
    exc = validate_inner_stack(0x48, 3, false, EXC_GP);
    TEST_ASSERT(is_fault(exc, EXC_TS, 0x48));
    fixture_destroy();
}
TEST_CASE(inner_stack_dpl_must_equal_target_level) {
    fixture_init(MEM_EXTENDED_BASE);
    load_stack_gdt(&cpu);

    // 0x48 is DPL=3, target level is 0
    RaisedException exc = validate_inner_stack(0x48, 0, false, EXC_GP);
    TEST_ASSERT(is_fault(exc, EXC_TS, 0x48));
    // 0x10 is DPL=0, target level is 1 and RPL matches it
    exc = validate_inner_stack(0x11, 1, false, EXC_GP);
    TEST_ASSERT(is_fault(exc, EXC_TS, 0x10));
    fixture_destroy();
}
TEST_CASE(inner_stack_levels_are_compared_with_target) {
    fixture_init(MEM_EXTENDED_BASE);
    load_stack_gdt(&cpu);

    // CPL=0 and the target level is 3: only the target matters
    RaisedException exc = validate_inner_stack(0x4B, 3, false, EXC_GP);
    TEST_ASSERT(!exc.raised);
    // CPL=3 and the target level is 0
    cpu_set_cpl(&cpu, 3);
    exc = validate_inner_stack(0x10, 0, false, EXC_GP);
    TEST_ASSERT(!exc.raised);
    fixture_destroy();
}
TEST_CASE(inner_stack_must_be_writable_data) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong = 0;
    load_stack_gdt(&cpu);

    // 0x50 read-only data, 0x08 code, 0x18 conforming code, 0x40 LDT descriptor
    u16 selector[4] = {0x50, 0x08, 0x18, 0x40};
    for(u8 i=0; i<4; i++) {
        RaisedException exc = validate_inner_stack(selector[i], 0, false, EXC_GP);
        if(!is_fault(exc, EXC_TS, selector[i])) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(inner_stack_not_present_raises_ss_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    load_stack_gdt(&cpu);

    RaisedException exc = validate_inner_stack(0x58, 0, false, EXC_GP);
    TEST_ASSERT(is_fault(exc, EXC_SS, 0x58));
    fixture_destroy();
}
TEST_CASE(inner_stack_ext_bit_is_added_to_error_codes) {
    fixture_init(MEM_EXTENDED_BASE);
    load_stack_gdt(&cpu);

    RaisedException exc = validate_inner_stack(0x60, 0, true, EXC_GP);      // outside the table
    TEST_ASSERT(is_fault(exc, EXC_TS, 0x61));
    exc = validate_inner_stack(0x13, 0, true, EXC_GP);                      // RPL
    TEST_ASSERT(is_fault(exc, EXC_TS, 0x11));
    exc = validate_inner_stack(0x48, 0, true, EXC_GP);                      // DPL
    TEST_ASSERT(is_fault(exc, EXC_TS, 0x49));
    exc = validate_inner_stack(0x50, 0, true, EXC_GP);                      // not writable
    TEST_ASSERT(is_fault(exc, EXC_TS, 0x51));
    exc = validate_inner_stack(0x58, 0, true, EXC_GP);                      // not present
    TEST_ASSERT(is_fault(exc, EXC_SS, 0x59));
    fixture_destroy();
}
TEST_CASE(inner_stack_type_is_checked_before_present) {
    fixture_init(MEM_EXTENDED_BASE);
    load_stack_gdt(&cpu);

    // 0x38 is a code segment that is not present
    RaisedException exc = validate_inner_stack(0x38, 0, false, EXC_GP);
    TEST_ASSERT(is_fault(exc, EXC_TS, 0x38));
    fixture_destroy();
}
TEST_CASE(call_gate_inward_enters_ring0_on_new_stack) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_gate_caller(&cpu, 3);

    RaisedException exc = call_gate(0x103);

    // Expected: target comes from the gate, the offset of the instruction is ignored
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 0);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x08);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x3000);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].selector, 0x10);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x5FE8);
    fixture_destroy();
}
TEST_CASE(call_gate_inward_frame_layout) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_gate_caller(&cpu, 3);

    RaisedException exc = call_gate(0x103);

    // Expected: old stack pointer, the two parameters in the same order, return address
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x5FFC), 0x0000004B);    // old SS
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x5FF8), 0x00004FF8);    // old ESP
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x5FF4), 0x22222222);    // second parameter
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x5FF0), 0x11111111);    // first parameter
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x5FEC), 0x0000002B);    // old CS
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x5FE8), 0x00001234);    // old EIP
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x5FE4), 0xCCCCCCCC);    // nothing below
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x4FF4), 0xCCCCCCCC);    // old stack untouched
    fixture_destroy();
}
TEST_CASE(call_gate_inward_pushes_frame_on_supervisor_page) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_gate_caller(&cpu, 3);
    map_low_memory(&cpu);
    set_page_flags(&cpu, 0x5000, PTE_P | PTE_RW);       // ring 0 stack page, supervisor only

    RaisedException exc = call_gate(0x103);

    // Expected: old stack pointer, both parameters and the return address, although the caller is CPL 3
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 0);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x5FE8);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x5FFC), 0x0000004B);    // old SS
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x5FF8), 0x00004FF8);    // old ESP
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x5FF4), 0x22222222);    // second parameter
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x5FF0), 0x11111111);    // first parameter
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x5FEC), 0x0000002B);    // old CS
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x5FE8), 0x00001234);    // old EIP
    fixture_destroy();
}
TEST_CASE(call_gate_inward_stack_page_not_present_raises_pf_as_supervisor) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_gate_caller(&cpu, 3);
    map_low_memory(&cpu);
    set_page_flags(&cpu, 0x5000, 0);                    // ring 0 stack page, not present

    RaisedException exc = call_gate(0x103);

    // Expected: a supervisor write although the caller is CPL 3
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_PF);
    TEST_ASSERT_EQ_U32(exc.error_code, PF_ERR_WR);      // P=0 W=1 U=0
    TEST_ASSERT_EQ_U32(cpu.cr[CREG_CR2], 0x00005FFC);   // first slot of the frame
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);
    fixture_destroy();
}
TEST_CASE(call_gate_parameters_are_read_as_the_caller) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_gate_caller(&cpu, 3);
    map_low_memory(&cpu);
    set_page_flags(&cpu, 0x4000, PTE_P | PTE_RW);       // caller stack page, supervisor only

    RaisedException exc = call_gate(0x103);

    // Expected: the old stack is the user's own, a user read
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_PF);
    TEST_ASSERT_EQ_U32(exc.error_code, PF_ERR_P | PF_ERR_US);       // P=1 W=0 U=1
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);
    fixture_destroy();
}
TEST_CASE(call_gate_inward_sets_accessed_bits) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_gate_caller(&cpu, 3);

    RaisedException exc = call_gate(0x103);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT(mem_read32(cpu.mem, 0x8E84 + 0x08 + 4) & 0x00000100);   // 0x08 code
    TEST_ASSERT(mem_read32(cpu.mem, 0x8E84 + 0x10 + 4) & 0x00000100);   // 0x10 data
    TEST_ASSERT(cpu.seg[SEG_SS].valid);
    fixture_destroy();
}
TEST_CASE(call_gate16_inward_pushes_words) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_gate_caller(&cpu, 3);
    mem_write16(cpu.mem, 0x4FF8, 0x1111);
    mem_write16(cpu.mem, 0x4FFA, 0x2222);

    RaisedException exc = call_gate(0x113);

    // Expected: six words
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 0);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x3000);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x5FF4);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x5FFE), 0x004B);        // old SS
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x5FFC), 0x4FF8);        // old SP
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x5FFA), 0x2222);        // second parameter
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x5FF8), 0x1111);        // first parameter
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x5FF6), 0x002B);        // old CS
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x5FF4), 0x1234);        // old IP
    fixture_destroy();
}
TEST_CASE(call_gate_without_parameters_pushes_four_slots) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_gate_caller(&cpu, 3);
    write_table_entry(&cpu, cpu.gdtr.base, 0x100, 0x0000EC00, 0x00083000);  // count=0

    RaisedException exc = call_gate(0x103);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x5FF0);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x5FF8), 0x00004FF8);    // old ESP
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x5FF4), 0x0000002B);    // old CS
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x5FF0), 0x00001234);    // old EIP
    fixture_destroy();
}
TEST_CASE(call_gate_same_level_pushes_return_address) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_gate_caller(&cpu, 0);

    RaisedException exc = call_gate(0x108);

    // Expected: no stack switch, no parameter copy
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 0);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x08);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x3000);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].selector, 0x10);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x4FF0);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x4FF4), 0x00000008);    // old CS
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x4FF0), 0x00001234);    // old EIP
    fixture_destroy();
}
TEST_CASE(call_gate_to_conforming_code_keeps_cpl_and_stack) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_gate_caller(&cpu, 3);

    RaisedException exc = call_gate(0x143);

    // Expected: CS gets RPL=3
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x1B);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x3000);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].selector, 0x4B);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x4FF0);
    fixture_destroy();
}
TEST_CASE(jmp_gate_same_level_loads_target_without_stack) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_gate_caller(&cpu, 0);

    RaisedException exc = jmp_gate(0x108);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x08);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x3000);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x4FF8);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x4FF4), 0xCCCCCCCC);
    fixture_destroy();
}
TEST_CASE(jmp_gate_cannot_go_inward) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_gate_caller(&cpu, 3);

    RaisedException exc = jmp_gate(0x103);

    // Expected: the target is ring 0 non-conforming code
    TEST_ASSERT(is_fault(exc, EXC_GP, 0x08));
    TEST_ASSERT(caller_untouched(&cpu, 3));

    // A conforming target is fine
    exc = jmp_gate(0x143);
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x1B);
    fixture_destroy();
}
TEST_CASE(call_gate_dpl_below_cpl_raises_gp_gate) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_gate_caller(&cpu, 3);

    RaisedException exc = call_gate(0x10B);     // gate DPL=0

    // Expected
    TEST_ASSERT(is_fault(exc, EXC_GP, 0x108));
    TEST_ASSERT(caller_untouched(&cpu, 3));
    fixture_destroy();
}
TEST_CASE(call_gate_dpl_below_rpl_raises_gp_gate) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_gate_caller(&cpu, 0);

    RaisedException exc = call_gate(0x14B);     // gate DPL=2, selector RPL=3

    // Expected
    TEST_ASSERT(is_fault(exc, EXC_GP, 0x148));
    exc = call_gate(0x14A);                     // RPL=2
    TEST_ASSERT(!exc.raised);
    fixture_destroy();
}
TEST_CASE(call_gate_not_present_raises_np_gate) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_gate_caller(&cpu, 3);

    RaisedException exc = call_gate(0x11B);

    // Expected
    TEST_ASSERT(is_fault(exc, EXC_NP, 0x118));
    TEST_ASSERT(caller_untouched(&cpu, 3));
    fixture_destroy();
}
TEST_CASE(call_gate_bad_target_raises_gp) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_gate_caller(&cpu, 3);

    RaisedException exc = call_gate(0x123);     // null target
    TEST_ASSERT(is_fault(exc, EXC_GP, 0));
    exc = call_gate(0x12B);                     // data segment
    TEST_ASSERT(is_fault(exc, EXC_GP, 0x10));
    exc = call_gate(0x153);                     // another gate
    TEST_ASSERT(is_fault(exc, EXC_GP, 0x100));
    exc = call_gate(0x133);                     // code not present
    TEST_ASSERT(is_fault(exc, EXC_NP, 0x38));
    TEST_ASSERT(caller_untouched(&cpu, 3));
    fixture_destroy();
}
TEST_CASE(call_gate_target_less_privileged_raises_gp) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_gate_caller(&cpu, 0);

    RaisedException exc = call_gate(0x138);     // target code DPL=3, CPL=0

    // Expected
    TEST_ASSERT(is_fault(exc, EXC_GP, 0x28));
    TEST_ASSERT(caller_untouched(&cpu, 0));
    fixture_destroy();
}
TEST_CASE(call_gate_offset_beyond_limit_raises_gp_0) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_gate_caller(&cpu, 3);

    RaisedException exc = call_gate(0x15B);

    // Expected
    TEST_ASSERT(is_fault(exc, EXC_GP, 0));
    TEST_ASSERT(caller_untouched(&cpu, 3));
    fixture_destroy();
}
TEST_CASE(call_gate_bad_inner_stack_raises_ts) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    u8 count_wrong = 0;

    // RPL=3, DPL=3 data, read-only data, code, outside the GDT
    u16 ss0[5] = {0x13, 0x48, 0x50, 0x08, 0x160};
    for(u8 i=0; i<5; i++) {
        set_gate_caller(&cpu, 3);
        mem_write32(cpu.mem, 0x7000 + 8, ss0[i]);
        RaisedException exc = call_gate(0x103);
        if(!is_fault(exc, EXC_TS, ss0[i] & 0xFFFC)) count_wrong++;
        if(!caller_untouched(&cpu, 3)) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);

    // Null is #TS(0), not present is #SS(selector)
    mem_write32(cpu.mem, 0x7000 + 8, 0x00);
    RaisedException exc = call_gate(0x103);
    TEST_ASSERT(is_fault(exc, EXC_TS, 0));
    mem_write32(cpu.mem, 0x7000 + 8, 0x58);
    exc = call_gate(0x103);
    TEST_ASSERT(is_fault(exc, EXC_SS, 0x58));
    TEST_ASSERT(caller_untouched(&cpu, 3));
    fixture_destroy();
}
TEST_CASE(call_gate_stack_outside_tss_raises_ts_tr) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_gate_caller(&cpu, 3);
    cpu.tr.limit = 0x08;

    RaisedException exc = call_gate(0x103);

    // Expected
    TEST_ASSERT(is_fault(exc, EXC_TS, 0x60));
    TEST_ASSERT(caller_untouched(&cpu, 3));
    fixture_destroy();
}
TEST_CASE(call_gate_no_room_on_inner_stack_raises_ss_0) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    u8 count_wrong = 0;

    // Two parameters: 24 bytes are needed on the new stack, SS0 is a 32-bit stack with limit 0xFFFF
    write_table_entry(&cpu, cpu.gdtr.base, 0x68, 0x00409200, 0x0000FFFF);
    mem_write32(cpu.mem, 0x7000 + 8, 0x00000068);
    u32 esp0[2] = {0x14, 0x18};
    bool fits[2] = {false, true};
    for(u8 i=0; i<2; i++) {
        set_gate_caller(&cpu, 3);
        mem_write32(cpu.mem, 0x7000 + 4, esp0[i]);
        RaisedException exc = call_gate(0x103);
        if(fits[i] && (exc.raised || cpu.gpr[REG_ESP] != 0)) count_wrong++;
        if(!fits[i] && !is_fault(exc, EXC_SS, 0)) count_wrong++;
        if(!fits[i] && !caller_untouched(&cpu, 3)) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(call_gate_params_outside_old_stack_raise_ss_0) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_gate_caller(&cpu, 3);
    cpu.seg[SEG_SS].limit = 0x4FFB;     // only the first parameter is inside

    RaisedException exc = call_gate(0x103);

    // Expected: nothing switched
    TEST_ASSERT(is_fault(exc, EXC_SS, 0));
    TEST_ASSERT(caller_untouched(&cpu, 3));
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x5FFC), 0xCCCCCCCC);
    fixture_destroy();
}
TEST_CASE(call_gate_same_level_without_room_raises_ss_0) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_gate_caller(&cpu, 0);
    cpu.seg[SEG_SS].limit = 0xFFFF;     // 32-bit stack that cannot wrap below zero
    cpu.gpr[REG_ESP] = 0x0004;

    RaisedException exc = call_gate(0x108);

    // Expected
    TEST_ASSERT(is_fault(exc, EXC_SS, 0));
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x0004);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x1234);
    fixture_destroy();
}
TEST_CASE(outer_return_restores_caller_cs_and_stack) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_outer_return_frame(&cpu, 0);

    RaisedException exc = far_return(0, SIZE_DWORD);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x2B);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x1234);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].selector, 0x4B);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x4FF8);
    fixture_destroy();
}
TEST_CASE(outer_return_releases_parameters_on_both_stacks) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_outer_return_frame(&cpu, 8);

    RaisedException exc = far_return(8, SIZE_DWORD);

    // Expected: ESP and SS are read above the parameters, then the caller's ESP moves by 8 too
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].selector, 0x4B);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x5000);
    fixture_destroy();
}
TEST_CASE(outer_return_after_call_gate_round_trip) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_gate_caller(&cpu, 3);

    // Call inward with two dword parameters, then return
    RaisedException exc = call_gate(0x103);
    TEST_ASSERT(!exc.raised);
    exc = far_return(8, SIZE_DWORD);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x2B);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x1234);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].selector, 0x4B);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x5000);
    fixture_destroy();
}
TEST_CASE(outer_return_16bit_reads_word_slots) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_outer_return_frame(&cpu, 0);
    cpu.gpr[REG_ESP] = 0x5FF4;
    mem_write16(cpu.mem, 0x5FF4, 0x1234);       // return IP
    mem_write16(cpu.mem, 0x5FF6, 0x002B);       // return CS
    mem_write16(cpu.mem, 0x5FF8, 0xAAAA);       // two word parameters
    mem_write16(cpu.mem, 0x5FFA, 0xAAAA);
    mem_write16(cpu.mem, 0x5FFC, 0x4FF8);       // caller SP
    mem_write16(cpu.mem, 0x5FFE, 0x004B);       // caller SS

    RaisedException exc = far_return(4, SIZE_WORD);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x2B);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x1234);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].selector, 0x4B);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x4FFC);
    fixture_destroy();
}
TEST_CASE(outer_return_to_conforming_code_uses_rpl) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_outer_return_frame(&cpu, 0);
    mem_write32(cpu.mem, 0x5FF4, 0x0000001B);   // conforming code DPL=0, RPL=3

    RaisedException exc = far_return(0, SIZE_DWORD);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x1B);
    fixture_destroy();
}
TEST_CASE(outer_return_sets_accessed_bits) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_outer_return_frame(&cpu, 0);
    u32 cs_hi = cpu.gdtr.base + 0x28 + 4;
    u32 ss_hi = cpu.gdtr.base + 0x48 + 4;
    mem_write32(cpu.mem, cs_hi, mem_read32(cpu.mem, cs_hi) & ~0x00000100u);
    mem_write32(cpu.mem, ss_hi, mem_read32(cpu.mem, ss_hi) & ~0x00000100u);

    RaisedException exc = far_return(0, SIZE_DWORD);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT(mem_read32(cpu.mem, cs_hi) & 0x00000100);
    TEST_ASSERT(mem_read32(cpu.mem, ss_hi) & 0x00000100);
    fixture_destroy();
}
TEST_CASE(outer_return_invalidates_inner_data_segments) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_outer_return_frame(&cpu, 0);
    cpu.seg[SEG_DS].selector = 0x10;            // ring 0 data
    cpu.seg[SEG_DS].valid = true;
    cpu.seg[SEG_DS].s = true;
    cpu.seg[SEG_DS].type = 0x3;
    cpu.seg[SEG_DS].dpl = 0;
    cpu.seg[SEG_ES].selector = 0x4B;            // ring 3 data
    cpu.seg[SEG_ES].valid = true;
    cpu.seg[SEG_ES].s = true;
    cpu.seg[SEG_ES].type = 0x3;
    cpu.seg[SEG_ES].dpl = 3;

    RaisedException exc = far_return(0, SIZE_DWORD);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_DS].selector, 0);
    TEST_ASSERT(!cpu.seg[SEG_DS].valid);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_ES].selector, 0x4B);
    TEST_ASSERT(cpu.seg[SEG_ES].valid);
    fixture_destroy();
}
TEST_CASE(outer_return_bad_cs_raises_gp) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    u8 count_wrong = 0;

    // Null with RPL=3, data, code DPL=0 with RPL=3, outside the GDT
    u16 cs[4] = {0x0003, 0x4B, 0x0B, 0x163};
    for(u8 i=0; i<4; i++) {
        set_outer_return_frame(&cpu, 0);
        mem_write32(cpu.mem, 0x5FF4, cs[i]);
        RaisedException exc = far_return(0, SIZE_DWORD);
        if(!is_fault(exc, EXC_GP, cs[i] & 0xFFFC)) count_wrong++;
        if(!inner_untouched(&cpu, 0)) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);

    // Not present is #NP(selector)
    mem_write32(cpu.mem, 0x5FF4, 0x7B);
    RaisedException exc = far_return(0, SIZE_DWORD);
    TEST_ASSERT(is_fault(exc, EXC_NP, 0x78));
    TEST_ASSERT(inner_untouched(&cpu, 0));
    fixture_destroy();
}
TEST_CASE(outer_return_bad_ss_raises_gp) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    u8 count_wrong = 0;

    // Null, data DPL=0, RPL=2, code, read-only data
    u16 ss[5] = {0x0003, 0x13, 0x4A, 0x2B, 0x73};
    for(u8 i=0; i<5; i++) {
        set_outer_return_frame(&cpu, 0);
        mem_write32(cpu.mem, 0x5FFC, ss[i]);
        RaisedException exc = far_return(0, SIZE_DWORD);
        if(!is_fault(exc, EXC_GP, ss[i] & 0xFFFC)) count_wrong++;
        if(!inner_untouched(&cpu, 0)) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);

    // Not present is #NP(selector)
    mem_write32(cpu.mem, 0x5FFC, 0x6B);
    RaisedException exc = far_return(0, SIZE_DWORD);
    TEST_ASSERT(is_fault(exc, EXC_NP, 0x68));
    TEST_ASSERT(inner_untouched(&cpu, 0));
    fixture_destroy();
}
TEST_CASE(outer_return_offset_beyond_limit_raises_gp_0) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    set_outer_return_frame(&cpu, 0);
    mem_write32(cpu.mem, 0x5FF4, 0x00000083);   // code DPL=3 limit 0x0FFF, return EIP=0x1234

    RaisedException exc = far_return(0, SIZE_DWORD);

    // Expected
    TEST_ASSERT(is_fault(exc, EXC_GP, 0));
    TEST_ASSERT(inner_untouched(&cpu, 0));
    fixture_destroy();
}
TEST_CASE(outer_return_frame_outside_stack_raises_ss_0) {
    fixture_init(MEM_EXTENDED_BASE);
    load_gate_gdt(&cpu);
    u8 count_wrong = 0;

    // The SS slot is the last dword of the frame, above the eight parameter bytes
    u32 limit[2] = {0x5FFE, 0x5FFF};
    bool fits[2] = {false, true};
    for(u8 i=0; i<2; i++) {
        set_outer_return_frame(&cpu, 8);
        cpu.seg[SEG_SS].limit = limit[i];
        RaisedException exc = far_return(8, SIZE_DWORD);
        if(fits[i] && (exc.raised || cpu_get_cpl(&cpu) != 3)) count_wrong++;
        if(!fits[i] && !is_fault(exc, EXC_SS, 0)) count_wrong++;
        if(!fits[i] && !inner_untouched(&cpu, 8)) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(validate_descriptor_reads_gdt_entry) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    ValidateArgs args;

    // Expected: 0x28 is 32-bit code DPL=3
    TEST_ASSERT(descriptor_found(0x28, &args));
    TEST_ASSERT_EQ_U32(args.raw.lo, 0x0000FFFF);
    TEST_ASSERT_EQ_U32(args.raw.hi, 0x00CFFA00);
    TEST_ASSERT(args.desc.s);
    TEST_ASSERT_EQ_U32(args.desc.type, 0xA);
    TEST_ASSERT_EQ_U32(args.desc.dpl, 3);
    TEST_ASSERT_EQ_U32(args.desc.limit, 0xFFFFFFFF);
    fixture_destroy();
}
TEST_CASE(validate_descriptor_ignores_rpl_bits) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    ValidateArgs args;
    u8 count_wrong = 0;

    // Every RPL selects the same entry
    for(u8 rpl=0; rpl<4; rpl++) {
        if(!descriptor_found(0x10 | rpl, &args)) count_wrong++;
        if(args.raw.hi != 0x00CF9200) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(validate_descriptor_null_selector_is_missing) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    ValidateArgs args;

    // Expected: the RPL bits do not make a null selector valid
    TEST_ASSERT(descriptor_missing(0x0000, &args));
    TEST_ASSERT(descriptor_missing(0x0003, &args));
    fixture_destroy();
}
TEST_CASE(validate_descriptor_beyond_gdt_limit_is_missing) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    ValidateArgs args;

    // The GDT limit is 0x47, 0x40 is the last entry
    TEST_ASSERT(descriptor_found(0x40, &args));
    TEST_ASSERT(descriptor_missing(0x48, &args));
    TEST_ASSERT(descriptor_missing(0xFFF8, &args));

    // All eight bytes of the entry must be inside
    cpu.gdtr.limit = 0x46;
    TEST_ASSERT(descriptor_missing(0x40, &args));
    TEST_ASSERT(descriptor_found(0x38, &args));
    fixture_destroy();
}
TEST_CASE(validate_descriptor_does_not_check_present) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    ValidateArgs args;

    // Expected: 0x38 is code that is not present
    TEST_ASSERT(descriptor_found(0x38, &args));
    TEST_ASSERT(!args.desc.present);
    fixture_destroy();
}
TEST_CASE(validate_descriptor_finds_system_descriptor) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    ValidateArgs args;

    // Expected: 0x40 is the LDT descriptor
    TEST_ASSERT(descriptor_found(0x40, &args));
    TEST_ASSERT(!args.desc.s);
    TEST_ASSERT_EQ_U32(args.desc.type, DESC_SYS_LDT);
    TEST_ASSERT_EQ_U32(args.desc.limit, 0x67);
    fixture_destroy();
}
TEST_CASE(validate_descriptor_reads_ldt_entry) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    ValidateArgs args;
    load_small_ldt(&cpu);

    // Expected: the table bit selects the LDT, not GDT entry 0x08
    TEST_ASSERT(descriptor_found(0x0F, &args));
    TEST_ASSERT_EQ_U32(args.raw.hi, 0x00CFF200);
    TEST_ASSERT_EQ_U32(args.desc.dpl, 3);
    TEST_ASSERT(descriptor_missing(0x14, &args));       // beyond the LDT limit 0x0F
    fixture_destroy();
}
TEST_CASE(validate_descriptor_ldt_index_zero_is_usable) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    ValidateArgs args;
    load_small_ldt(&cpu);
    write_table_entry(&cpu, 0x9000, 0x00, 0x00CF9200, 0x0000FFFF);

    // Expected: only GDT index 0 is the null selector
    TEST_ASSERT(descriptor_found(0x04, &args));
    TEST_ASSERT_EQ_U32(args.raw.hi, 0x00CF9200);
    fixture_destroy();
}
TEST_CASE(validate_descriptor_without_ldt_is_missing) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    ValidateArgs args;
    load_small_ldt(&cpu);
    cpu.ldtr.valid = false;

    // Expected
    TEST_ASSERT(descriptor_missing(0x0F, &args));
    fixture_destroy();
}
TEST_CASE(verr_data_at_same_level_is_readable) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    cpu_set_cpl(&cpu, 3);
    SegmentDescriptor writable = make_descriptor(0x2, true, 3);
    SegmentDescriptor read_only = make_descriptor(0x0, true, 3);
    SegmentDescriptor expand_down = make_descriptor(0x6, true, 3);

    // Expected: every data segment is readable
    TEST_ASSERT(prot_verr_allowed(&cpu, &writable, 3));
    TEST_ASSERT(prot_verr_allowed(&cpu, &read_only, 3));
    TEST_ASSERT(prot_verr_allowed(&cpu, &expand_down, 3));
    fixture_destroy();
}
TEST_CASE(verr_data_needs_dpl_at_least_cpl_and_rpl) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    u8 count_wrong = 0;

    // Every combination of CPL, DPL and RPL
    for(u8 cpl=0; cpl<4; cpl++) {
        for(u8 dpl=0; dpl<4; dpl++) {
            for(u8 rpl=0; rpl<4; rpl++) {
                cpu_set_cpl(&cpu, cpl);
                SegmentDescriptor d = make_descriptor(0x2, true, dpl);
                bool expected = dpl >= cpl && dpl >= rpl;
                if(prot_verr_allowed(&cpu, &d, rpl) != expected) count_wrong++;
            }
        }
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(verr_readable_code_follows_privilege) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    SegmentDescriptor ring3 = make_descriptor(0xA, true, 3);
    SegmentDescriptor ring0 = make_descriptor(0xA, true, 0);

    // Expected at CPL=3
    cpu_set_cpl(&cpu, 3);
    TEST_ASSERT(prot_verr_allowed(&cpu, &ring3, 3));
    TEST_ASSERT(!prot_verr_allowed(&cpu, &ring0, 3));

    // Expected at CPL=0: the RPL of the selector still counts
    cpu_set_cpl(&cpu, 0);
    TEST_ASSERT(prot_verr_allowed(&cpu, &ring0, 0));
    TEST_ASSERT(!prot_verr_allowed(&cpu, &ring0, 3));
    fixture_destroy();
}
TEST_CASE(verr_execute_only_code_is_not_readable) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    cpu_set_cpl(&cpu, 0);
    SegmentDescriptor execute_only = make_descriptor(0x8, true, 0);
    SegmentDescriptor conforming = make_descriptor(0xC, true, 0);

    // Expected: conforming does not make it readable
    TEST_ASSERT(!prot_verr_allowed(&cpu, &execute_only, 0));
    TEST_ASSERT(!prot_verr_allowed(&cpu, &conforming, 0));
    fixture_destroy();
}
TEST_CASE(verr_conforming_code_skips_privilege_check) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    u8 count_wrong = 0;

    // Readable conforming code with DPL=0, from every CPL and RPL
    SegmentDescriptor d = make_descriptor(0xE, true, 0);
    for(u8 cpl=0; cpl<4; cpl++) {
        for(u8 rpl=0; rpl<4; rpl++) {
            cpu_set_cpl(&cpu, cpl);
            if(!prot_verr_allowed(&cpu, &d, rpl)) count_wrong++;
        }
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(verr_system_descriptor_is_never_readable) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    u8 count_wrong = 0;
    cpu_set_cpl(&cpu, 0);

    // TSS, LDT, gates and reserved types, all with DPL=3
    for(u8 type=0; type<16; type++) {
        SegmentDescriptor d = make_descriptor(type, false, 3);
        if(prot_verr_allowed(&cpu, &d, 0)) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(verr_does_not_check_present_or_accessed) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    cpu_set_cpl(&cpu, 0);
    SegmentDescriptor d = make_descriptor(0x3, true, 0);    // accessed data
    d.present = false;

    // Expected
    TEST_ASSERT(prot_verr_allowed(&cpu, &d, 0));
    fixture_destroy();
}
TEST_CASE(verw_writable_data_at_same_level_is_writable) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    cpu_set_cpl(&cpu, 3);
    SegmentDescriptor writable = make_descriptor(0x2, true, 3);
    SegmentDescriptor expand_down = make_descriptor(0x6, true, 3);

    // Expected
    TEST_ASSERT(prot_verw_allowed(&cpu, &writable, 3));
    TEST_ASSERT(prot_verw_allowed(&cpu, &expand_down, 3));
    fixture_destroy();
}
TEST_CASE(verw_read_only_data_is_not_writable) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    cpu_set_cpl(&cpu, 0);
    SegmentDescriptor read_only = make_descriptor(0x0, true, 0);
    SegmentDescriptor expand_down = make_descriptor(0x4, true, 0);

    // Expected
    TEST_ASSERT(!prot_verw_allowed(&cpu, &read_only, 0));
    TEST_ASSERT(!prot_verw_allowed(&cpu, &expand_down, 0));
    fixture_destroy();
}
TEST_CASE(verw_data_needs_dpl_at_least_cpl_and_rpl) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    u8 count_wrong = 0;

    // Every combination of CPL, DPL and RPL
    for(u8 cpl=0; cpl<4; cpl++) {
        for(u8 dpl=0; dpl<4; dpl++) {
            for(u8 rpl=0; rpl<4; rpl++) {
                cpu_set_cpl(&cpu, cpl);
                SegmentDescriptor d = make_descriptor(0x2, true, dpl);
                bool expected = dpl >= cpl && dpl >= rpl;
                if(prot_verw_allowed(&cpu, &d, rpl) != expected) count_wrong++;
            }
        }
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(verw_code_is_never_writable) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    u8 count_wrong = 0;
    cpu_set_cpl(&cpu, 0);

    // Every code type: bit 1 means readable here, not writable
    for(u8 type=0x8; type<16; type++) {
        SegmentDescriptor d = make_descriptor(type, true, 3);
        if(prot_verw_allowed(&cpu, &d, 0)) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(verw_system_descriptor_is_never_writable) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    u8 count_wrong = 0;
    cpu_set_cpl(&cpu, 0);

    // TSS, LDT, gates and reserved types, all with DPL=3
    for(u8 type=0; type<16; type++) {
        SegmentDescriptor d = make_descriptor(type, false, 3);
        if(prot_verw_allowed(&cpu, &d, 0)) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(verw_does_not_check_present_or_accessed) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    cpu_set_cpl(&cpu, 0);
    SegmentDescriptor d = make_descriptor(0x3, true, 0);    // accessed writable data
    d.present = false;

    // Expected
    TEST_ASSERT(prot_verw_allowed(&cpu, &d, 0));
    fixture_destroy();
}
TEST_CASE(lar_segment_needs_dpl_at_least_cpl_and_rpl) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    u8 count_wrong = 0;

    // Data and non-conforming code, every combination of CPL, DPL and RPL
    u8 type[2] = {0x2, 0xA};
    for(u8 t=0; t<2; t++) {
        for(u8 cpl=0; cpl<4; cpl++) {
            for(u8 dpl=0; dpl<4; dpl++) {
                for(u8 rpl=0; rpl<4; rpl++) {
                    cpu_set_cpl(&cpu, cpl);
                    SegmentDescriptor d = make_descriptor(type[t], true, dpl);
                    bool expected = dpl >= cpl && dpl >= rpl;
                    if(prot_lar_allowed(&cpu, &d, rpl) != expected) count_wrong++;
                }
            }
        }
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(lar_accepts_every_code_and_data_type) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    u8 count_wrong = 0;
    cpu_set_cpl(&cpu, 0);

    // Read-only data and execute-only code have access rights too
    for(u8 type=0; type<16; type++) {
        SegmentDescriptor d = make_descriptor(type, true, 0);
        if(!prot_lar_allowed(&cpu, &d, 0)) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(lar_conforming_code_skips_privilege_check) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    u8 count_wrong = 0;

    // Conforming code with DPL=0, readable or not, from every CPL and RPL
    u8 type[2] = {0xC, 0xE};
    for(u8 t=0; t<2; t++) {
        for(u8 cpl=0; cpl<4; cpl++) {
            for(u8 rpl=0; rpl<4; rpl++) {
                cpu_set_cpl(&cpu, cpl);
                SegmentDescriptor d = make_descriptor(type[t], true, 0);
                if(!prot_lar_allowed(&cpu, &d, rpl)) count_wrong++;
            }
        }
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(lar_system_type_table) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    u8 count_wrong = 0;
    cpu_set_cpl(&cpu, 0);

    // TSS, LDT, call gates and the task gate are valid, interrupt gates, trap gates and reserved types are not
    bool valid[16] = {false, true, true, true, true, true, false, false,
                      false, true, false, true, true, false, false, false};
    for(u8 type=0; type<16; type++) {
        SegmentDescriptor d = make_descriptor(type, false, 0);
        if(prot_lar_allowed(&cpu, &d, 0) != valid[type]) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(lar_system_descriptor_follows_privilege) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    SegmentDescriptor gate0 = make_descriptor(DESC_SYS_CALLGATE32, false, 0);
    SegmentDescriptor gate3 = make_descriptor(DESC_SYS_CALLGATE32, false, 3);
    SegmentDescriptor tss2 = make_descriptor(DESC_SYS_TSS32_AVAIL, false, 2);

    // Expected at CPL=3
    cpu_set_cpl(&cpu, 3);
    TEST_ASSERT(!prot_lar_allowed(&cpu, &gate0, 3));
    TEST_ASSERT(prot_lar_allowed(&cpu, &gate3, 3));

    // Expected at CPL=0: the RPL of the selector still counts
    cpu_set_cpl(&cpu, 0);
    TEST_ASSERT(prot_lar_allowed(&cpu, &tss2, 2));
    TEST_ASSERT(!prot_lar_allowed(&cpu, &tss2, 3));
    fixture_destroy();
}
TEST_CASE(lar_does_not_check_present) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    cpu_set_cpl(&cpu, 0);
    SegmentDescriptor d = make_descriptor(0x2, true, 0);
    SegmentDescriptor gate = make_descriptor(DESC_SYS_CALLGATE32, false, 0);
    d.present = false;
    gate.present = false;

    // Expected
    TEST_ASSERT(prot_lar_allowed(&cpu, &d, 0));
    TEST_ASSERT(prot_lar_allowed(&cpu, &gate, 0));
    fixture_destroy();
}
TEST_CASE(lsl_segment_needs_dpl_at_least_cpl_and_rpl) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    u8 count_wrong = 0;

    // Data and non-conforming code, every combination of CPL, DPL and RPL
    u8 type[2] = {0x2, 0xA};
    for(u8 t=0; t<2; t++) {
        for(u8 cpl=0; cpl<4; cpl++) {
            for(u8 dpl=0; dpl<4; dpl++) {
                for(u8 rpl=0; rpl<4; rpl++) {
                    cpu_set_cpl(&cpu, cpl);
                    SegmentDescriptor d = make_descriptor(type[t], true, dpl);
                    bool expected = dpl >= cpl && dpl >= rpl;
                    if(prot_lsl_allowed(&cpu, &d, rpl) != expected) count_wrong++;
                }
            }
        }
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(lsl_accepts_every_code_and_data_type) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    u8 count_wrong = 0;
    cpu_set_cpl(&cpu, 0);

    // Read-only data and execute-only code have a limit too
    for(u8 type=0; type<16; type++) {
        SegmentDescriptor d = make_descriptor(type, true, 0);
        if(!prot_lsl_allowed(&cpu, &d, 0)) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(lsl_conforming_code_skips_privilege_check) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    u8 count_wrong = 0;

    // Conforming code with DPL=0, readable or not, from every CPL and RPL
    u8 type[2] = {0xC, 0xE};
    for(u8 t=0; t<2; t++) {
        for(u8 cpl=0; cpl<4; cpl++) {
            for(u8 rpl=0; rpl<4; rpl++) {
                cpu_set_cpl(&cpu, cpl);
                SegmentDescriptor d = make_descriptor(type[t], true, 0);
                if(!prot_lsl_allowed(&cpu, &d, rpl)) count_wrong++;
            }
        }
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(lsl_system_type_table) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    u8 count_wrong = 0;
    cpu_set_cpl(&cpu, 0);

    // TSS and LDT are valid, a gate has no limit
    bool valid[16] = {false, true, true, true, false, false, false, false,
                      false, true, false, true, false, false, false, false};
    for(u8 type=0; type<16; type++) {
        SegmentDescriptor d = make_descriptor(type, false, 0);
        if(prot_lsl_allowed(&cpu, &d, 0) != valid[type]) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(lsl_system_descriptor_follows_privilege) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    SegmentDescriptor ldt0 = make_descriptor(DESC_SYS_LDT, false, 0);
    SegmentDescriptor ldt3 = make_descriptor(DESC_SYS_LDT, false, 3);
    SegmentDescriptor tss2 = make_descriptor(DESC_SYS_TSS32_AVAIL, false, 2);

    // Expected at CPL=3
    cpu_set_cpl(&cpu, 3);
    TEST_ASSERT(!prot_lsl_allowed(&cpu, &ldt0, 3));
    TEST_ASSERT(prot_lsl_allowed(&cpu, &ldt3, 3));

    // Expected at CPL=0: the RPL of the selector still counts
    cpu_set_cpl(&cpu, 0);
    TEST_ASSERT(prot_lsl_allowed(&cpu, &tss2, 2));
    TEST_ASSERT(!prot_lsl_allowed(&cpu, &tss2, 3));
    fixture_destroy();
}
TEST_CASE(lsl_does_not_check_present) {
    fixture_init(MEM_EXTENDED_BASE);
    load_protected_gdt(&cpu);
    cpu_set_cpl(&cpu, 0);
    SegmentDescriptor d = make_descriptor(0x2, true, 0);
    SegmentDescriptor tss = make_descriptor(DESC_SYS_TSS32_BUSY, false, 0);
    d.present = false;
    tss.present = false;

    // Expected
    TEST_ASSERT(prot_lsl_allowed(&cpu, &d, 0));
    TEST_ASSERT(prot_lsl_allowed(&cpu, &tss, 0));
    fixture_destroy();
}
TEST_CASE(verr_sets_zf_for_readable_segment) {
    fixture_init(MEM_EXTENDED_BASE);
    load_pointer_gdt(&cpu);
    set_pointer_state(&cpu, 3);

    // Ring 3 data, then conforming code with DPL=0
    cpu.gpr[REG_EAX] = 0x4B;
    TEST_ASSERT(sets_zf(&cpu, (u8[]){0x0F, 0x00, 0xE0}, 3));        // 0F 00 E0 = VERR AX
    cpu.gpr[REG_EAX] = 0x1B;
    TEST_ASSERT(sets_zf(&cpu, (u8[]){0x0F, 0x00, 0xE0}, 3));
    fixture_destroy();
}
TEST_CASE(verr_clears_zf_without_fault) {
    fixture_init(MEM_EXTENDED_BASE);
    load_pointer_gdt(&cpu);
    set_pointer_state(&cpu, 3);
    u8 count_wrong = 0;

    // Ring 0 data, execute-only code, LDT, call gate, null, beyond the GDT limit
    u16 selector[6] = {0x13, 0x5B, 0x43, 0x63, 0x0000, 0x83};
    for(u8 i=0; i<6; i++) {
        cpu.gpr[REG_EAX] = selector[i];
        if(!clears_zf(&cpu, (u8[]){0x0F, 0x00, 0xE0}, 3)) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(verr_checks_rpl_of_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    load_pointer_gdt(&cpu);
    set_pointer_state(&cpu, 0);

    // Ring 0 data at CPL=0: RPL=0 passes, RPL=3 does not
    cpu.gpr[REG_EAX] = 0x10;
    TEST_ASSERT(sets_zf(&cpu, (u8[]){0x0F, 0x00, 0xE0}, 3));
    cpu.gpr[REG_EAX] = 0x13;
    TEST_ASSERT(clears_zf(&cpu, (u8[]){0x0F, 0x00, 0xE0}, 3));
    fixture_destroy();
}
TEST_CASE(verr_memory_operand_reads_selector_word) {
    fixture_init(MEM_EXTENDED_BASE);
    load_pointer_gdt(&cpu);
    set_pointer_state(&cpu, 3);
    cpu.gpr[REG_EBX] = 0x3000;
    mem_write32(cpu.mem, 0x3000, 0xFFFF004B);       // only the low word is the selector

    // Expected
    TEST_ASSERT(sets_zf(&cpu, (u8[]){0x0F, 0x00, 0x27}, 3));        // 0F 00 27 = VERR [BX]
    mem_write16(cpu.mem, 0x3000, 0x0013);
    TEST_ASSERT(clears_zf(&cpu, (u8[]){0x0F, 0x00, 0x27}, 3));
    fixture_destroy();
}
TEST_CASE(verw_sets_zf_for_writable_segment) {
    fixture_init(MEM_EXTENDED_BASE);
    load_pointer_gdt(&cpu);
    set_pointer_state(&cpu, 3);

    // Expected
    cpu.gpr[REG_EAX] = 0x4B;
    TEST_ASSERT(sets_zf(&cpu, (u8[]){0x0F, 0x00, 0xE8}, 3));        // 0F 00 E8 = VERW AX
    cpu.gpr[REG_EBX] = 0x3000;
    mem_write16(cpu.mem, 0x3000, 0x004B);
    TEST_ASSERT(sets_zf(&cpu, (u8[]){0x0F, 0x00, 0x2F}, 3));        // 0F 00 2F = VERW [BX]
    fixture_destroy();
}
TEST_CASE(verw_clears_zf_without_fault) {
    fixture_init(MEM_EXTENDED_BASE);
    load_pointer_gdt(&cpu);
    set_pointer_state(&cpu, 3);
    u8 count_wrong = 0;

    // Read-only data, readable code, conforming code, ring 0 data, null, beyond the GDT limit
    u16 selector[6] = {0x53, 0x2B, 0x33, 0x13, 0x0000, 0x83};
    for(u8 i=0; i<6; i++) {
        cpu.gpr[REG_EAX] = selector[i];
        if(!clears_zf(&cpu, (u8[]){0x0F, 0x00, 0xE8}, 3)) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(lar_loads_access_rights_word) {
    fixture_init(MEM_EXTENDED_BASE);
    load_pointer_gdt(&cpu);
    set_pointer_state(&cpu, 3);
    cpu.gpr[REG_EAX] = 0xAAAA5555;
    cpu.gpr[REG_EBX] = 0x4B;

    // Expected: the upper half of EAX is kept at 16-bit size
    TEST_ASSERT(sets_zf(&cpu, (u8[]){0x0F, 0x02, 0xC3}, 3));        // 0F 02 C3 = LAR AX, BX
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], 0xAAAAF200);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EBX], 0x4B);
    fixture_destroy();
}
TEST_CASE(lar_32bit_loads_masked_dword) {
    fixture_init(MEM_EXTENDED_BASE);
    load_pointer_gdt(&cpu);
    set_pointer_state(&cpu, 3);
    cpu.gpr[REG_EAX] = 0xAAAA5555;
    cpu.gpr[REG_EBX] = 0x4B;

    // Expected: the limit bits 16 to 19 are masked out
    TEST_ASSERT(sets_zf(&cpu, (u8[]){0x66, 0x0F, 0x02, 0xC3}, 4));  // 66 0F 02 C3 = LAR EAX, EBX
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], 0x00C0F200);
    fixture_destroy();
}
TEST_CASE(lar_reads_system_descriptors) {
    fixture_init(MEM_EXTENDED_BASE);
    load_pointer_gdt(&cpu);
    set_pointer_state(&cpu, 3);

    // Call gate, TSS, then the LDT descriptor with DPL=0 at CPL=0
    cpu.gpr[REG_EBX] = 0x63;
    TEST_ASSERT(sets_zf(&cpu, (u8[]){0x0F, 0x02, 0xC3}, 3));
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX] & 0xFFFF, 0xEC00);
    cpu.gpr[REG_EBX] = 0x73;
    TEST_ASSERT(sets_zf(&cpu, (u8[]){0x0F, 0x02, 0xC3}, 3));
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX] & 0xFFFF, 0xE900);
    cpu_set_cpl(&cpu, 0);
    cpu.gpr[REG_EBX] = 0x40;
    TEST_ASSERT(sets_zf(&cpu, (u8[]){0x0F, 0x02, 0xC3}, 3));
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX] & 0xFFFF, 0x8200);
    fixture_destroy();
}
TEST_CASE(lar_failure_keeps_destination) {
    fixture_init(MEM_EXTENDED_BASE);
    load_pointer_gdt(&cpu);
    set_pointer_state(&cpu, 3);
    u8 count_wrong = 0;

    // Ring 0 data, interrupt gate, null, beyond the GDT limit
    u16 selector[4] = {0x13, 0x6B, 0x0000, 0x83};
    for(u8 i=0; i<4; i++) {
        cpu.gpr[REG_EAX] = 0xAAAA5555;
        cpu.gpr[REG_EBX] = selector[i];
        if(!clears_zf(&cpu, (u8[]){0x66, 0x0F, 0x02, 0xC3}, 4)) count_wrong++;
        if(cpu.gpr[REG_EAX] != 0xAAAA5555) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(lar_memory_operand_reads_selector_word) {
    fixture_init(MEM_EXTENDED_BASE);
    load_pointer_gdt(&cpu);
    set_pointer_state(&cpu, 3);
    cpu.gpr[REG_EAX] = 0x5555;
    cpu.gpr[REG_EBX] = 0x3000;
    mem_write32(cpu.mem, 0x3000, 0xFFFF0053);       // read-only data

    // Expected
    TEST_ASSERT(sets_zf(&cpu, (u8[]){0x0F, 0x02, 0x07}, 3));        // 0F 02 07 = LAR AX, [BX]
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], 0xF000);
    fixture_destroy();
}
TEST_CASE(lsl_32bit_loads_byte_granular_limit) {
    fixture_init(MEM_EXTENDED_BASE);
    load_pointer_gdt(&cpu);
    set_pointer_state(&cpu, 3);
    cpu.gpr[REG_EAX] = 0x5555;
    cpu.gpr[REG_EBX] = 0x4B;                        // limit 0xFFFFF with G=1

    // Expected
    TEST_ASSERT(sets_zf(&cpu, (u8[]){0x66, 0x0F, 0x03, 0xC3}, 4));  // 66 0F 03 C3 = LSL EAX, EBX
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], 0xFFFFFFFF);
    fixture_destroy();
}
TEST_CASE(lsl_16bit_loads_low_word_of_limit) {
    fixture_init(MEM_EXTENDED_BASE);
    load_pointer_gdt(&cpu);
    set_pointer_state(&cpu, 3);
    cpu.gpr[REG_EAX] = 0xAAAA5555;
    cpu.gpr[REG_EBX] = 0x7B;                        // limit 0x1234

    // Expected: the upper half of EAX is kept
    TEST_ASSERT(sets_zf(&cpu, (u8[]){0x0F, 0x03, 0xC3}, 3));        // 0F 03 C3 = LSL AX, BX
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], 0xAAAA1234);
    cpu.gpr[REG_EBX] = 0x4B;
    TEST_ASSERT(sets_zf(&cpu, (u8[]){0x0F, 0x03, 0xC3}, 3));
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], 0xAAAAFFFF);
    fixture_destroy();
}
TEST_CASE(lsl_reads_tss_and_ldt_limit) {
    fixture_init(MEM_EXTENDED_BASE);
    load_pointer_gdt(&cpu);
    set_pointer_state(&cpu, 3);

    // TSS with DPL=3, then the LDT descriptor with DPL=0 at CPL=0
    cpu.gpr[REG_EBX] = 0x73;
    TEST_ASSERT(sets_zf(&cpu, (u8[]){0x66, 0x0F, 0x03, 0xC3}, 4));
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], 0x67);
    cpu_set_cpl(&cpu, 0);
    cpu.gpr[REG_EAX] = 0;
    cpu.gpr[REG_EBX] = 0x40;
    TEST_ASSERT(sets_zf(&cpu, (u8[]){0x66, 0x0F, 0x03, 0xC3}, 4));
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], 0x67);
    fixture_destroy();
}
TEST_CASE(lsl_failure_keeps_destination) {
    fixture_init(MEM_EXTENDED_BASE);
    load_pointer_gdt(&cpu);
    set_pointer_state(&cpu, 3);
    u8 count_wrong = 0;

    // Call gate, ring 0 data, null, beyond the GDT limit
    u16 selector[4] = {0x63, 0x13, 0x0000, 0x83};
    for(u8 i=0; i<4; i++) {
        cpu.gpr[REG_EAX] = 0xAAAA5555;
        cpu.gpr[REG_EBX] = selector[i];
        if(!clears_zf(&cpu, (u8[]){0x66, 0x0F, 0x03, 0xC3}, 4)) count_wrong++;
        if(cpu.gpr[REG_EAX] != 0xAAAA5555) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(lsl_memory_operand_reads_selector_word) {
    fixture_init(MEM_EXTENDED_BASE);
    load_pointer_gdt(&cpu);
    set_pointer_state(&cpu, 3);
    cpu.gpr[REG_EAX] = 0x5555;
    cpu.gpr[REG_EBX] = 0x3000;
    mem_write32(cpu.mem, 0x3000, 0xFFFF007B);

    // Expected
    TEST_ASSERT(sets_zf(&cpu, (u8[]){0x0F, 0x03, 0x07}, 3));        // 0F 03 07 = LSL AX, [BX]
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], 0x1234);
    fixture_destroy();
}
TEST_CASE(arpl_raises_rpl_to_source) {
    fixture_init(MEM_EXTENDED_BASE);
    load_pointer_gdt(&cpu);
    set_pointer_state(&cpu, 3);
    cpu.gpr[REG_EBX] = 0xAAAA0008;
    cpu.gpr[REG_EAX] = 0x002B;

    // Expected: only the two RPL bits change
    TEST_ASSERT(sets_zf(&cpu, (u8[]){0x63, 0xC3}, 2));              // 63 C3 = ARPL BX, AX
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EBX], 0xAAAA000B);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], 0x002B);
    fixture_destroy();
}
TEST_CASE(arpl_keeps_larger_or_equal_rpl) {
    fixture_init(MEM_EXTENDED_BASE);
    load_pointer_gdt(&cpu);
    set_pointer_state(&cpu, 3);

    // Larger
    cpu.gpr[REG_EBX] = 0x002B;
    cpu.gpr[REG_EAX] = 0x0008;
    TEST_ASSERT(clears_zf(&cpu, (u8[]){0x63, 0xC3}, 2));
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EBX], 0x002B);

    // Equal
    cpu.gpr[REG_EBX] = 0x000A;
    cpu.gpr[REG_EAX] = 0x0012;
    TEST_ASSERT(clears_zf(&cpu, (u8[]){0x63, 0xC3}, 2));
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EBX], 0x000A);
    fixture_destroy();
}
TEST_CASE(arpl_memory_operand_writes_selector_word) {
    fixture_init(MEM_EXTENDED_BASE);
    load_pointer_gdt(&cpu);
    set_pointer_state(&cpu, 3);
    cpu.gpr[REG_EBX] = 0x3000;
    cpu.gpr[REG_EAX] = 0x0003;
    mem_write32(cpu.mem, 0x3000, 0xCCCC0010);

    // Expected: the word after the selector is untouched
    TEST_ASSERT(sets_zf(&cpu, (u8[]){0x63, 0x07}, 2));              // 63 07 = ARPL [BX], AX
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x3000), 0xCCCC0013);
    fixture_destroy();
}
TEST_CASE(arpl_does_not_look_at_descriptors) {
    fixture_init(MEM_EXTENDED_BASE);
    load_pointer_gdt(&cpu);
    set_pointer_state(&cpu, 3);
    cpu.gpr[REG_EBX] = 0xFFF8;                      // far beyond the GDT limit
    cpu.gpr[REG_EAX] = 0x0002;

    // Expected
    TEST_ASSERT(sets_zf(&cpu, (u8[]){0x63, 0xC3}, 2));
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EBX], 0xFFFA);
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
TEST_RUN(privileged_instructions_at_cpl3_raise_gp_0);
TEST_RUN(privileged_at_cpl1_and_cpl2_raise_gp_0);
TEST_RUN(hlt_at_cpl0_halts);
TEST_RUN(lgdt_at_cpl0_loads_gdtr);
TEST_RUN(mov_from_cr0_at_cpl0_reads_cr0);
TEST_RUN(privileged_instructions_pass_in_real_mode);
TEST_RUN(store_instructions_are_not_privileged);
TEST_RUN(clts_clears_only_ts);
TEST_RUN(cli_at_cpl_above_iopl_raises_gp_0);
TEST_RUN(cli_at_cpl_within_iopl_clears_if);
TEST_RUN(sti_at_cpl_above_iopl_raises_gp_0);
TEST_RUN(sti_at_cpl_within_iopl_sets_if);
TEST_RUN(cli_sti_allowed_only_when_cpl_at_most_iopl);
TEST_RUN(port_io_at_cpl_within_iopl_passes);
TEST_RUN(io_bitmap_decides_when_cpl_above_iopl);
TEST_RUN(io_bitmap_is_skipped_when_cpl_within_iopl);
TEST_RUN(io_port_allowed_by_iopl_or_by_bitmap);
TEST_RUN(io_bitmap_checks_every_port_of_the_operand);
TEST_RUN(io_denied_out_never_reaches_the_device);
TEST_RUN(io_denied_in_reads_no_device_and_keeps_al);
TEST_RUN(io_bitmap_applies_to_dx_forms);
TEST_RUN(io_bitmap_applies_to_string_io);
TEST_RUN(io_rep_ins_with_zero_count_does_not_fault);
TEST_RUN(io_without_tss_above_iopl_raises_gp_0);
TEST_RUN(io_port_beyond_the_bitmap_raises_gp_0);
TEST_RUN(io_bitmap_does_not_rescue_cli_and_sti);
TEST_RUN(io_real_mode_ignores_the_bitmap);
TEST_RUN(popf_at_cpl3_keeps_iopl_and_if_without_fault);
TEST_RUN(popf_at_cpl0_loads_iopl_and_if);
TEST_RUN(lldt_register_operand_loads_ldtr);
TEST_RUN(lldt_memory_operand_loads_ldtr);
TEST_RUN(lldt_null_selector_marks_ldtr_invalid);
TEST_RUN(lldt_at_cpl3_raises_gp_0);
TEST_RUN(lldt_to_data_descriptor_raises_gp_selector);
TEST_RUN(lldt_and_sldt_raise_ud_in_real_mode);
TEST_RUN(sldt_stores_selector_loaded_by_lldt);
TEST_RUN(sldt_after_null_load_stores_zero);
TEST_RUN(sldt_memory_operand_writes_one_word);
TEST_RUN(sldt_is_not_privileged);
TEST_RUN(sldt_to_read_only_segment_raises_gp_0);
TEST_RUN(ltr_register_operand_loads_tr_and_marks_busy);
TEST_RUN(ltr_memory_operand_loads_tr);
TEST_RUN(ltr_at_cpl3_raises_gp_0);
TEST_RUN(ltr_to_data_descriptor_raises_gp_selector);
TEST_RUN(ltr_twice_raises_gp_selector);
TEST_RUN(ltr_and_str_raise_ud_in_real_mode);
TEST_RUN(str_stores_selector_loaded_by_ltr);
TEST_RUN(str_memory_operand_writes_one_word);
TEST_RUN(str_is_not_privileged);
TEST_RUN(inner_stack_valid_selector_returns_descriptor);
TEST_RUN(inner_stack_validation_loads_nothing);
TEST_RUN(inner_stack_null_uses_the_callers_vector);
TEST_RUN(inner_stack_outside_table_raises_ts_selector);
TEST_RUN(inner_stack_rpl_must_equal_target_level);
TEST_RUN(inner_stack_dpl_must_equal_target_level);
TEST_RUN(inner_stack_levels_are_compared_with_target);
TEST_RUN(inner_stack_must_be_writable_data);
TEST_RUN(inner_stack_not_present_raises_ss_selector);
TEST_RUN(inner_stack_ext_bit_is_added_to_error_codes);
TEST_RUN(inner_stack_type_is_checked_before_present);
TEST_RUN(call_gate_inward_enters_ring0_on_new_stack);
TEST_RUN(call_gate_inward_frame_layout);
TEST_RUN(call_gate_inward_pushes_frame_on_supervisor_page);
TEST_RUN(call_gate_inward_stack_page_not_present_raises_pf_as_supervisor);
TEST_RUN(call_gate_parameters_are_read_as_the_caller);
TEST_RUN(call_gate_inward_sets_accessed_bits);
TEST_RUN(call_gate16_inward_pushes_words);
TEST_RUN(call_gate_without_parameters_pushes_four_slots);
TEST_RUN(call_gate_same_level_pushes_return_address);
TEST_RUN(call_gate_to_conforming_code_keeps_cpl_and_stack);
TEST_RUN(jmp_gate_same_level_loads_target_without_stack);
TEST_RUN(jmp_gate_cannot_go_inward);
TEST_RUN(call_gate_dpl_below_cpl_raises_gp_gate);
TEST_RUN(call_gate_dpl_below_rpl_raises_gp_gate);
TEST_RUN(call_gate_not_present_raises_np_gate);
TEST_RUN(call_gate_bad_target_raises_gp);
TEST_RUN(call_gate_target_less_privileged_raises_gp);
TEST_RUN(call_gate_offset_beyond_limit_raises_gp_0);
TEST_RUN(call_gate_bad_inner_stack_raises_ts);
TEST_RUN(call_gate_stack_outside_tss_raises_ts_tr);
TEST_RUN(call_gate_no_room_on_inner_stack_raises_ss_0);
TEST_RUN(call_gate_params_outside_old_stack_raise_ss_0);
TEST_RUN(call_gate_same_level_without_room_raises_ss_0);
TEST_RUN(outer_return_restores_caller_cs_and_stack);
TEST_RUN(outer_return_releases_parameters_on_both_stacks);
TEST_RUN(outer_return_after_call_gate_round_trip);
TEST_RUN(outer_return_16bit_reads_word_slots);
TEST_RUN(outer_return_to_conforming_code_uses_rpl);
TEST_RUN(outer_return_sets_accessed_bits);
TEST_RUN(outer_return_invalidates_inner_data_segments);
TEST_RUN(outer_return_bad_cs_raises_gp);
TEST_RUN(outer_return_bad_ss_raises_gp);
TEST_RUN(outer_return_offset_beyond_limit_raises_gp_0);
TEST_RUN(outer_return_frame_outside_stack_raises_ss_0);
TEST_RUN(validate_descriptor_reads_gdt_entry);
TEST_RUN(validate_descriptor_ignores_rpl_bits);
TEST_RUN(validate_descriptor_null_selector_is_missing);
TEST_RUN(validate_descriptor_beyond_gdt_limit_is_missing);
TEST_RUN(validate_descriptor_does_not_check_present);
TEST_RUN(validate_descriptor_finds_system_descriptor);
TEST_RUN(validate_descriptor_reads_ldt_entry);
TEST_RUN(validate_descriptor_ldt_index_zero_is_usable);
TEST_RUN(validate_descriptor_without_ldt_is_missing);
TEST_RUN(verr_data_at_same_level_is_readable);
TEST_RUN(verr_data_needs_dpl_at_least_cpl_and_rpl);
TEST_RUN(verr_readable_code_follows_privilege);
TEST_RUN(verr_execute_only_code_is_not_readable);
TEST_RUN(verr_conforming_code_skips_privilege_check);
TEST_RUN(verr_system_descriptor_is_never_readable);
TEST_RUN(verr_does_not_check_present_or_accessed);
TEST_RUN(verw_writable_data_at_same_level_is_writable);
TEST_RUN(verw_read_only_data_is_not_writable);
TEST_RUN(verw_data_needs_dpl_at_least_cpl_and_rpl);
TEST_RUN(verw_code_is_never_writable);
TEST_RUN(verw_system_descriptor_is_never_writable);
TEST_RUN(verw_does_not_check_present_or_accessed);
TEST_RUN(lar_segment_needs_dpl_at_least_cpl_and_rpl);
TEST_RUN(lar_accepts_every_code_and_data_type);
TEST_RUN(lar_conforming_code_skips_privilege_check);
TEST_RUN(lar_system_type_table);
TEST_RUN(lar_system_descriptor_follows_privilege);
TEST_RUN(lar_does_not_check_present);
TEST_RUN(lsl_segment_needs_dpl_at_least_cpl_and_rpl);
TEST_RUN(lsl_accepts_every_code_and_data_type);
TEST_RUN(lsl_conforming_code_skips_privilege_check);
TEST_RUN(lsl_system_type_table);
TEST_RUN(lsl_system_descriptor_follows_privilege);
TEST_RUN(lsl_does_not_check_present);
TEST_RUN(verr_sets_zf_for_readable_segment);
TEST_RUN(verr_clears_zf_without_fault);
TEST_RUN(verr_checks_rpl_of_selector);
TEST_RUN(verr_memory_operand_reads_selector_word);
TEST_RUN(verw_sets_zf_for_writable_segment);
TEST_RUN(verw_clears_zf_without_fault);
TEST_RUN(lar_loads_access_rights_word);
TEST_RUN(lar_32bit_loads_masked_dword);
TEST_RUN(lar_reads_system_descriptors);
TEST_RUN(lar_failure_keeps_destination);
TEST_RUN(lar_memory_operand_reads_selector_word);
TEST_RUN(lsl_32bit_loads_byte_granular_limit);
TEST_RUN(lsl_16bit_loads_low_word_of_limit);
TEST_RUN(lsl_reads_tss_and_ldt_limit);
TEST_RUN(lsl_failure_keeps_destination);
TEST_RUN(lsl_memory_operand_reads_selector_word);
TEST_RUN(arpl_raises_rpl_to_source);
TEST_RUN(arpl_keeps_larger_or_equal_rpl);
TEST_RUN(arpl_memory_operand_writes_selector_word);
TEST_RUN(arpl_does_not_look_at_descriptors);
TEST_MAIN_END()
