/********************************************* Interrupt Tests *********************************************
 * @file test_interrupt.c
 * @author Lubrin, Clarence, U.
 * @details Interrupt/exception tests: fault/trap/abort and return address, error-code presence,
 *          frame layouts, TF/IF handling, double-fault classes.
 */
#include "test.h"
#include "cpu/cpu.h"
#include "cpu/memaccess.h"
#include "cpu_fixture.h"

/* wrapper function for cpu_iret used for exception_wrapper func arg */
static void cpu_iret_wrapper(CPU *cpu, void *_args) {
    u8 *opsize = (u8*) _args;
    cpu_iret(cpu, *opsize);
}
/* arguments of cpu_push_interrupt_frame for a same-level frame */
typedef struct {
    bool to_32bit_gate;
    bool has_error_code;
    u32 error_code;
} FrameArgs;
/* wrapper function for cpu_push_interrupt_frame used for exception_wrapper func arg */
static void push_frame_wrapper(CPU *cpu, void *_args) {
    FrameArgs *args = (FrameArgs*) _args;
    cpu_push_interrupt_frame(cpu, args->to_32bit_gate, false, false, 0, 0, args->has_error_code, args->error_code);
}
/* protected mode at CPL 0 with a flat stack, CS=0x08 EIP=0x00011234 EFLAGS has IF set */
static void set_interrupted_state(CPU *cpu, bool stack_32bit, u32 esp) {
    cpu_set_mode(cpu, CPU_MODE_PROTECTED);
    cpu_set_cpl(cpu, 0);
    cpu->seg[SEG_CS].selector = 0x08;
    cpu->seg[SEG_SS].selector = 0x10;
    cpu->seg[SEG_SS].base = 0;
    cpu->seg[SEG_SS].limit = 0xFFFF;
    cpu->seg[SEG_SS].type = 0x3;
    cpu->seg[SEG_SS].db = stack_32bit;
    cpu->seg[SEG_SS].valid = true;
    cpu->gpr[REG_ESP] = esp;
    cpu->eip = 0x00011234;
    cpu->eflags = 0x00010202;       // RF, IF and the fixed bit 1
    for(u32 i=0; i<0x40; i++) mem_write8(cpu->mem, 0x1FC0 + i, 0xCC);
}
/* arguments of cpu_push_interrupt_frame for a frame with a privilege change */
typedef struct {
    bool to_32bit_gate;
    bool privilege_change;
    u16 old_ss;
    u32 old_esp;
    bool has_error_code;
    u32 error_code;
} InterFrameArgs;
/* wrapper function for cpu_push_interrupt_frame with the old stack pointer */
static void push_inter_frame_wrapper(CPU *cpu, void *_args) {
    InterFrameArgs *args = (InterFrameArgs*) _args;
    cpu_push_interrupt_frame(cpu, args->to_32bit_gate, args->privilege_change, false, args->old_ss, args->old_esp,
                             args->has_error_code, args->error_code);
}
/* new stack already loaded at SS=0x10 ESP=esp, interrupted code was CS=0x2B EIP=0x00011234 */
static void set_switched_stack(CPU *cpu, u32 esp) {
    set_interrupted_state(cpu, true, esp);
    cpu->seg[SEG_CS].selector = 0x2B;
    cpu->eflags = 0x00000202;
}
/* arguments of cpu_deliver_protected_mode */
typedef struct {
    u8 vector;
    enum event_source source;
    bool has_error_code;
    u32 error_code;
} DeliverArgs;
/* wrapper function for cpu_deliver_protected_mode used for exception_wrapper func arg */
static void deliver_wrapper(CPU *cpu, void *_args) {
    DeliverArgs *args = (DeliverArgs*) _args;
    cpu_deliver_protected_mode(cpu, args->vector, args->source, args->has_error_code, args->error_code);
}
/* deliver one event without an error code, returns the raised exception */
static RaisedException deliver(u8 vector, enum event_source source) {
    DeliverArgs args = {.vector=vector, .source=source, .has_error_code=false, .error_code=0};
    return exception_wrapper(deliver_wrapper, (void *) &args);
}
/* write one 8-byte table entry */
static void write_entry(CPU *cpu, u32 addr, u32 lo, u32 hi) {
    mem_write32(cpu->mem, addr, lo);
    mem_write32(cpu->mem, addr + 4, hi);
}
/* write one gate of the IDT at 0x5000 */
static void set_gate(CPU *cpu, u8 vector, u16 selector, u32 offset, u8 type, u8 dpl, bool present) {
    u32 lo = ((u32) selector << 16) | (offset & 0xFFFF);
    u32 hi = (offset & 0xFFFF0000) | ((u32) present << 15) | ((u32) dpl << 13) | ((u32) type << 8);
    write_entry(cpu, 0x5000 + (u32) vector * 8, lo, hi);
}
/* GDT at 0x6000 and IDT at 0x5000 with one gate per case, interrupted code is CPL 0 at 0x08:0x00011234 */
static void load_idt(CPU *cpu) {
    set_interrupted_state(cpu, true, 0x2000);
    cpu->gdtr.base = 0x6000;
    cpu->gdtr.limit = 0x3F;
    write_entry(cpu, 0x6008, 0x0000FFFF, 0x004F9A00);   // 0x08 code, DPL=0, limit=0xFFFFF
    write_entry(cpu, 0x6010, 0x0000FFFF, 0x00409200);   // 0x10 data, DPL=0
    write_entry(cpu, 0x6018, 0x0000FFFF, 0x00401A00);   // 0x18 code, not present
    write_entry(cpu, 0x6020, 0x0000FFFF, 0x00409E00);   // 0x20 conforming code, DPL=0
    write_entry(cpu, 0x6028, 0x0000FFFF, 0x0040FA00);   // 0x28 code, DPL=3
    write_entry(cpu, 0x6030, 0x00000FFF, 0x00409A00);   // 0x30 code, limit=0x0FFF
    write_entry(cpu, 0x6038, 0x0000FFFF, 0x00408900);   // 0x38 available TSS
    cpu->idtr.base = 0x5000;
    cpu->idtr.limit = 0x17F;                            // vectors 0x00 to 0x2F
    for(u32 i=0; i<0x180; i++) mem_write8(cpu->mem, 0x5000 + i, 0x00);
    set_gate(cpu, 0x20, 0x08, 0x00013000, DESC_SYS_INTGATE32,  0, true);
    set_gate(cpu, 0x21, 0x08, 0x00013100, DESC_SYS_TRAPGATE32, 0, true);
    set_gate(cpu, 0x22, 0x08, 0x00003200, DESC_SYS_INTGATE16,  0, true);
    set_gate(cpu, 0x23, 0x08, 0x00003300, DESC_SYS_CALLGATE32, 0, true);
    set_gate(cpu, 0x24, 0x08, 0x00003400, DESC_SYS_INTGATE32,  0, false);
    set_gate(cpu, 0x25, 0x00, 0x00003500, DESC_SYS_INTGATE32,  0, true);    // null selector
    set_gate(cpu, 0x26, 0x40, 0x00003600, DESC_SYS_INTGATE32,  0, true);    // outside the GDT
    set_gate(cpu, 0x27, 0x10, 0x00003700, DESC_SYS_INTGATE32,  0, true);    // data segment
    set_gate(cpu, 0x28, 0x18, 0x00003800, DESC_SYS_INTGATE32,  0, true);    // code not present
    set_gate(cpu, 0x29, 0x28, 0x00003900, DESC_SYS_INTGATE32,  0, true);    // code DPL=3
    set_gate(cpu, 0x2A, 0x20, 0x00003A00, DESC_SYS_INTGATE32,  0, true);    // conforming code
    set_gate(cpu, 0x2B, 0x30, 0x00002000, DESC_SYS_INTGATE32,  0, true);    // offset beyond the limit
    set_gate(cpu, 0x2C, 0x20, 0x00003C00, DESC_SYS_TRAPGATE32, 3, true);    // gate DPL=3, conforming code
    set_gate(cpu, 0x2D, 0x38, 0x00003D00, DESC_SYS_INTGATE32,  0, true);    // TSS descriptor
}
/* load_idt with the interrupted code moved to ring 3 and a TSS that holds SS0:ESP0 = 0x10:0x9000 */
static void load_ring3_idt(CPU *cpu) {
    load_idt(cpu);
    cpu->gdtr.limit = 0x5F;
    write_entry(cpu, 0x6040, 0x0000FFFF, 0x0040F200);   // 0x40 data, DPL=3
    write_entry(cpu, 0x6048, 0x0000FFFF, 0x00409000);   // 0x48 read-only data, DPL=0
    write_entry(cpu, 0x6050, 0x0000FFFF, 0x00401200);   // 0x50 data, not present
    set_gate(cpu, 0x2E, 0x08, 0x00013E00, DESC_SYS_INTGATE32, 3, true);     // gate DPL=3, ring 0 handler
    // Task register
    cpu->tr.selector = 0x38;
    cpu->tr.base = 0x7000;
    cpu->tr.limit = 0x67;
    cpu->tr.type = DESC_SYS_TSS32_BUSY;
    cpu->tr.valid = true;
    mem_write32(cpu->mem, 0x7000 + 4, 0x00009000);      // ESP0
    mem_write32(cpu->mem, 0x7000 + 8, 0x00000010);      // SS0
    for(u32 i=0; i<0x40; i++) mem_write8(cpu->mem, 0x8FC0 + i, 0xCC);
    for(u32 i=0; i<0x40; i++) mem_write8(cpu->mem, 0x7FC0 + i, 0xCC);
    // Interrupted code at CPL 3
    cpu_set_cpl(cpu, 3);
    cpu->seg[SEG_CS].selector = 0x2B;
    cpu->seg[SEG_SS].selector = 0x43;
    cpu->gpr[REG_ESP] = 0x00007FF0;
    cpu->eflags = 0x00000202;
}
/* true when CPL, CS, SS, ESP and EIP are still the ring 3 ones of load_ring3_idt */
static bool ring3_untouched(CPU *cpu) {
    return cpu_get_cpl(cpu) == 3 && cpu->seg[SEG_CS].selector == 0x2B && cpu->seg[SEG_SS].selector == 0x43 &&
           cpu->gpr[REG_ESP] == 0x00007FF0 && cpu->eip == 0x00011234;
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
/* handler state at CPL 0 on the ring 0 stack with a five-slot return frame on top, uses load_ring3_idt */
static void set_outer_iret_frame(CPU *cpu, u8 opsize, u32 eip, u16 cs, u32 eflags, u32 esp, u16 ss) {
    load_ring3_idt(cpu);
    cpu->gdtr.limit = 0x67;
    write_entry(cpu, 0x6058, 0x0000FFFF, 0x00407200);   // 0x58 data, DPL=3, not present
    write_entry(cpu, 0x6060, 0x0000FFFF, 0x0040F000);   // 0x60 read-only data, DPL=3
    cpu_set_cpl(cpu, 0);
    cpu->seg[SEG_CS].selector = 0x08;
    cpu->seg[SEG_SS].selector = 0x10;
    cpu->eflags = 0x00000002;
    cpu->gpr[REG_ESP] = 0x9000 - 5 * opsize;
    if(opsize == SIZE_DWORD) {
        mem_write32(cpu->mem, 0x8FEC, eip);
        mem_write32(cpu->mem, 0x8FF0, cs);
        mem_write32(cpu->mem, 0x8FF4, eflags);
        mem_write32(cpu->mem, 0x8FF8, esp);
        mem_write32(cpu->mem, 0x8FFC, 0xFFFF0000 | ss);     // upper half of the SS slot is ignored
    } else {
        mem_write16(cpu->mem, 0x8FF6, eip);
        mem_write16(cpu->mem, 0x8FF8, cs);
        mem_write16(cpu->mem, 0x8FFA, eflags);
        mem_write16(cpu->mem, 0x8FFC, esp);
        mem_write16(cpu->mem, 0x8FFE, ss);
    }
}
/* put a loaded data segment in the cache of one segment register */
static void set_cached_data(CPU *cpu, u8 reg, u16 selector, u8 dpl) {
    cpu->seg[reg].selector = selector;
    cpu->seg[reg].base = 0;
    cpu->seg[reg].limit = 0xFFFF;
    cpu->seg[reg].type = 0x3;
    cpu->seg[reg].s = true;
    cpu->seg[reg].dpl = dpl;
    cpu->seg[reg].present = true;
    cpu->seg[reg].valid = true;
}
/* true when the handler is still at CPL 0 on the ring 0 stack of set_outer_iret_frame */
static bool ring0_untouched(CPU *cpu, u8 opsize) {
    return cpu_get_cpl(cpu) == 0 && cpu->seg[SEG_CS].selector == 0x08 && cpu->seg[SEG_SS].selector == 0x10 &&
           cpu->gpr[REG_ESP] == (u32)(0x9000 - 5 * opsize) && cpu->eip == 0x00011234;
}
/* write a three-slot return frame at SS:0x2000, ESP is left at 0x2000 */
static void set_iret_frame(CPU *cpu, u8 opsize, u32 eip, u16 cs, u32 eflags) {
    cpu->gpr[REG_ESP] = 0x2000;
    if(opsize == SIZE_DWORD) {
        mem_write32(cpu->mem, 0x2000, eip);
        mem_write32(cpu->mem, 0x2004, 0xFFFF0000 | cs);     // upper half of the CS slot is ignored
        mem_write32(cpu->mem, 0x2008, eflags);
    } else {
        mem_write16(cpu->mem, 0x2000, eip);
        mem_write16(cpu->mem, 0x2002, cs);
        mem_write16(cpu->mem, 0x2004, eflags);
    }
}
/* execute IRET with this operand size, returns the raised exception */
static RaisedException iret(u8 opsize) {
    return exception_wrapper(cpu_iret_wrapper, (void *) &opsize);
}
/* interrupted state of load_idt moved to CPL 3 in the DPL=3 code segment with this IOPL */
static void set_cpl3(CPU *cpu, u8 iopl) {
    cpu_set_cpl(cpu, 3);
    cpu->seg[SEG_CS].selector = 0x2B;
    cpu->eflags = 0x00000002 | ((u32) iopl << EFLAGS_IOPL_SHIFT);
}
/* true when the exception has this vector and error code */
static bool is_fault(RaisedException exc, u8 vector, u32 error_code) {
    return exc.raised && exc.vector == vector && exc.error_code == error_code;
}
/* true when CS, EIP, ESP and EFLAGS are still the ones of set_interrupted_state */
static bool state_untouched(CPU *cpu) {
    return cpu->seg[SEG_CS].selector == 0x08 && cpu->eip == 0x00011234 &&
           cpu->gpr[REG_ESP] == 0x2000 && cpu->eflags == 0x00010202;
}
TEST_CASE(error_code_presence_matches_table_9_7) {
    TEST_SKIP(M2);
}
TEST_CASE(exception_classes_match_table_9_6) {
    TEST_SKIP(M1);
}
TEST_CASE(real_mode_frame_is_flags_cs_ip) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    cpu.idtr.base = 0x0100;
    cpu.idtr.limit = 0x2000;
    cpu.eip = 0x0204;
    segment_load_real_mode(&cpu, SEG_CS, 0x1000);

    cpu.gpr[REG_ESP] = 0x0100;

    // Write to the IVT entry
    write_ivt_entry(&cpu, 0x2000, 0x0100, 0x21);

    // EFLAGS have IF and TF set
    flags_set(&cpu, EFLAGS_IF, true);
    flags_set(&cpu, EFLAGS_TF, true);
    
    // Dispatch EVENT_SOFTWARE_INT
    cpu_dispatch_event(&cpu, 0x21, EVENT_SOFTWARE_INT, false, 0);

    // Expected
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x00FA);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x00FA),     0x0204);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x00FA + 2), 0x1000);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x00FA + 4), (EFLAGS_IF | EFLAGS_TF | EFLAGS_RESET_VALUE));
    TEST_ASSERT(!flags_get(&cpu, EFLAGS_IF));
    TEST_ASSERT(!flags_get(&cpu, EFLAGS_TF));

    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x2000);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].base,     0x20000);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x0100);

    // Check if guard is cleaned
    TEST_ASSERT(!cpu.exc_jmp_valid);
    TEST_ASSERT(!cpu.exc.pending);
    fixture_destroy();
}
TEST_CASE(no_error_code_in_real_mode) {
    fixture_init(MEM_EXTENDED_BASE);
    // Dispatch #GP as EVENT_EXCEPTION with has_error_code = true
    cpu.gpr[REG_ESP] = 0x0100;
    cpu_dispatch_event(&cpu, EXC_GP, EVENT_EXCEPTION, true, 0);

    // Expected
    TEST_ASSERT_EQ_U32(0x0100 - cpu.gpr[REG_ESP], 6);   // SP drops by 6, not 8

    // Check if guard is cleaned
    TEST_ASSERT(!cpu.exc_jmp_valid);
    TEST_ASSERT(!cpu.exc.pending);
    fixture_destroy();
}
TEST_CASE(fault_during_int_reports_the_int) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    cpu.idtr.limit = 0x3F;
    cpu.cur.start_eip = 0x0100;
    cpu.eip = 0x0102;

    cpu.gpr[REG_ESP] = 0x0100;
    write_ivt_entry(&cpu, 0x2000, 0x200, 0xD);

    // Dispatch EVENT_SOFTWARE_INT
    cpu_dispatch_event(&cpu, 0x21, EVENT_SOFTWARE_INT, false, 0);

    // IVT[13] handler entered, pushed IP = 0x100
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x00FA), 0x0100);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x200);

    // Check if guard is cleaned
    TEST_ASSERT(!cpu.exc_jmp_valid);
    TEST_ASSERT(!cpu.exc.pending);
    fixture_destroy();
}
TEST_CASE(gp_on_gp_becomes_df) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    cpu.idtr.limit = 0x23;
    write_ivt_entry(&cpu, 0x2000, 0x100, 0x8);

    // Dispatch #GP as EVENT_EXCEPTION
    bool exc_return = cpu_dispatch_event(&cpu, EXC_GP, EVENT_EXCEPTION, false, 0);

    // IVT[8] handler entered
    TEST_ASSERT(shutdown_calls == 0);   // shutdown_calls == 0
    TEST_ASSERT_EQ_U32(cpu.eip, 0x100);
    TEST_ASSERT(exc_return);
    // Check if guard is cleaned
    TEST_ASSERT(!cpu.exc_jmp_valid);
    TEST_ASSERT(!cpu.exc.pending);
    fixture_destroy();
}
TEST_CASE(triple_fault_causes_shutdown) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    cpu.idtr.limit = 0x0;

    // Dispatch #GP
    bool exc_return = cpu_dispatch_event(&cpu, EXC_GP, EVENT_EXCEPTION, false, 0);

    TEST_ASSERT(!exc_return);            // Expect return false
    TEST_ASSERT(shutdown_calls == 1);    // shutdown_calls == 1
    TEST_ASSERT(cpu.shutdown);           // cpu.shutdown must be set

    // Check if guard is cleaned
    TEST_ASSERT(!cpu.exc_jmp_valid);
    TEST_ASSERT(!cpu.exc.pending);
    fixture_destroy();
}
TEST_CASE(esp_wrap_when_overflow_for_interrupts) {
    fixture_init(MEM_EXTENDED_BASE);
    // Start at SP = 0x0002
    cpu.gpr[REG_ESP] = 0x0002;
    cpu.eip = 0x0204;

    segment_load_real_mode(&cpu, SEG_CS, 0x1000);
    flags_set(&cpu, EFLAGS_IF, true);
    
    cpu.idtr.limit = 0x2000;
    write_ivt_entry(&cpu, 0x2000, 0x0100, 0x80);

    // Dispatch
    cpu_dispatch_event(&cpu, 0x80, EVENT_SOFTWARE_INT, false, 0);

    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0xFFFC);   // Expect SP = 0xFFFC
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x0000), (EFLAGS_IF | EFLAGS_RESET_VALUE));    // EFLAGS at 0x0000
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0xFFFE), 0x1000);    // CS at 0xFFFE
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0xFFFC), 0x0204);    // IP at 0xFFFC

    // Check if guard is cleaned
    TEST_ASSERT(!cpu.exc_jmp_valid);
    TEST_ASSERT(!cpu.exc.pending);
    fixture_destroy();
}
TEST_CASE(full_round_trip_int_to_iret) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu.nmi_masked = true;
    cpu.gpr[REG_ESP] = 0x0100;
    cpu.eip = 0x0204;
    
    // frame test setup
    cpu.idtr.limit = 0x2000;
    write_ivt_entry(&cpu, 0x2000, 0x100, 0x21);
    segment_load_real_mode(&cpu, SEG_CS, 0x1000);

    // set the flags
    flags_set(&cpu, EFLAGS_IF, true);
    flags_set(&cpu, EFLAGS_TF, true);

    // dispatch INT 0x21
    cpu_dispatch_event(&cpu, 0x21, EVENT_SOFTWARE_INT, false, 0);
    // IRET with opsize of 2
    cpu_iret(&cpu, 2);

    // Assert
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x1000);   // CS=0x1000
    TEST_ASSERT_EQ_U32(cpu.eip, 0x0204);                    // EIP=0x0204
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x0100);           // SP=0x0100
    TEST_ASSERT(flags_get(&cpu, EFLAGS_IF));                // IF and TF set again
    TEST_ASSERT(flags_get(&cpu, EFLAGS_TF));
    // Check cleanup
    TEST_ASSERT(cpu.nmi_masked == false);
    fixture_destroy();
}
TEST_CASE(reserved_bits_filtered) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu.nmi_masked = true;
    cpu.gpr[REG_ESP] = 0x0100;
    cpu.eip = 0x0204;

    // frame test setup
    cpu.idtr.limit = 0x2000;
    write_ivt_entry(&cpu, 0x2000, 0x100, 0x21);
    segment_load_real_mode(&cpu, SEG_CS, 0x1000);
    
    // dispatch INT 0x21
    cpu_dispatch_event(&cpu, 0x21, EVENT_SOFTWARE_INT, false, 0);
    u32 address = cpu.seg[SEG_SS].base + 0x00FE;
    mem_write16(cpu.mem, address, 0xFFFF);
    // IRET with opsize of 2
    cpu_iret(&cpu, 2);

    // low 16 bits of EFLAG == 0x7FD7
    TEST_ASSERT_EQ_U32(cpu_get_eflags(&cpu), 0x7FD7);
    // Check cleanup
    TEST_ASSERT(cpu.nmi_masked == false);
    fixture_destroy();
}
TEST_CASE(faulting_iret_changes_nothing) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu.nmi_masked = true;
    cpu.gpr[REG_ESP] = 0xFFFF;
    cpu.eip = 0x0204;
    segment_load_real_mode(&cpu, SEG_CS, 0x1000);

    // IRET with opsize of 2
    u8 opsize = 2;
    RaisedException exc = exception_wrapper(cpu_iret_wrapper, (void *) &opsize);

    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_SS);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x1000);   // CS=0x1000
    TEST_ASSERT_EQ_U32(cpu.eip, 0x0204);                    // EIP=0x0204
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0xFFFF);           // SP=0xFFFF

    fixture_destroy();
}
TEST_CASE(same_level_frame_with_and_without_error_code) {
    TEST_SKIP(M2);
    // fixture_init(MEM_EXTENDED_BASE);
    // fixture_destroy();
}
TEST_CASE(inter_level_frame_pushes_ss_esp_from_tss) {
    TEST_SKIP(M2);
}
TEST_CASE(v86_frame_pushes_gs_fs_ds_es) {
    TEST_SKIP(M5);
}
TEST_CASE(interrupt_gate_clears_if_trap_gate_keeps_if_both_clear_tf) {
    TEST_SKIP(M2);
}
TEST_CASE(int_n_from_cpl3_into_dpl0_gate_raises_gp) {
    TEST_SKIP(M2);
}
TEST_CASE(double_fault_classes_match_table_7_5) {
    TEST_SKIP(M2);
}
TEST_CASE(mov_ss_inhibits_interrupts_for_one_instruction) {
    TEST_SKIP(M1);
}
TEST_CASE(frame32_pushes_eflags_cs_eip) {
    fixture_init(MEM_EXTENDED_BASE);
    FrameArgs args = {.to_32bit_gate=true, .has_error_code=false};
    set_interrupted_state(&cpu, true, 0x2000);

    RaisedException exc = exception_wrapper(push_frame_wrapper, (void *) &args);

    // Expected: three dwords
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x1FF4);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FFC), 0x00010202);    // EFLAGS
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FF8), 0x00000008);    // CS, upper half zero
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FF4), 0x00011234);    // EIP
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FF0), 0xCCCCCCCC);    // nothing below
    fixture_destroy();
}
TEST_CASE(frame32_error_code_is_on_top) {
    fixture_init(MEM_EXTENDED_BASE);
    FrameArgs args = {.to_32bit_gate=true, .has_error_code=true, .error_code=0x0010};
    set_interrupted_state(&cpu, true, 0x2000);

    RaisedException exc = exception_wrapper(push_frame_wrapper, (void *) &args);

    // Expected: four dwords
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x1FF0);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FFC), 0x00010202);    // EFLAGS
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FF8), 0x00000008);    // CS
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FF4), 0x00011234);    // EIP
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FF0), 0x00000010);    // error code
    fixture_destroy();
}
TEST_CASE(frame16_pushes_three_words) {
    fixture_init(MEM_EXTENDED_BASE);
    FrameArgs args = {.to_32bit_gate=false, .has_error_code=false};
    set_interrupted_state(&cpu, true, 0x2000);

    RaisedException exc = exception_wrapper(push_frame_wrapper, (void *) &args);

    // Expected: the low halves of EFLAGS and EIP
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x1FFA);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x1FFE), 0x0202);        // FLAGS
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x1FFC), 0x0008);        // CS
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x1FFA), 0x1234);        // IP
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x1FF8), 0xCCCC);        // nothing below
    fixture_destroy();
}
TEST_CASE(frame16_error_code_is_one_word) {
    fixture_init(MEM_EXTENDED_BASE);
    FrameArgs args = {.to_32bit_gate=false, .has_error_code=true, .error_code=0x0052};
    set_interrupted_state(&cpu, true, 0x2000);

    RaisedException exc = exception_wrapper(push_frame_wrapper, (void *) &args);

    // Expected: four words
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x1FF8);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x1FFA), 0x1234);        // IP
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x1FF8), 0x0052);        // error code
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x1FF6), 0xCCCC);        // nothing below
    fixture_destroy();
}
TEST_CASE(frame_error_code_needs_the_flag) {
    fixture_init(MEM_EXTENDED_BASE);
    FrameArgs args = {.to_32bit_gate=true, .has_error_code=false, .error_code=0x1234};
    set_interrupted_state(&cpu, true, 0x2000);

    RaisedException exc = exception_wrapper(push_frame_wrapper, (void *) &args);

    // Expected: the value is ignored
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x1FF4);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FF0), 0xCCCCCCCC);
    fixture_destroy();
}
TEST_CASE(frame_on_16bit_stack_moves_only_sp) {
    fixture_init(MEM_EXTENDED_BASE);
    FrameArgs args = {.to_32bit_gate=true, .has_error_code=false};
    set_interrupted_state(&cpu, false, 0x00052000);     // SS.B=0

    RaisedException exc = exception_wrapper(push_frame_wrapper, (void *) &args);

    // Expected: the upper half of ESP is kept, the frame is at SS:SP
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x00051FF4);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FFC), 0x00010202);    // EFLAGS
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FF4), 0x00011234);    // EIP
    fixture_destroy();
}
TEST_CASE(frame_on_16bit_stack_wraps_sp) {
    fixture_init(MEM_EXTENDED_BASE);
    FrameArgs args = {.to_32bit_gate=false, .has_error_code=false};
    set_interrupted_state(&cpu, false, 0x0002);         // SS.B=0

    RaisedException exc = exception_wrapper(push_frame_wrapper, (void *) &args);

    // Expected: SP wraps from 0x0000 to 0xFFFE, no fault
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0xFFFC);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x0000), 0x0202);        // FLAGS
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0xFFFE), 0x0008);        // CS
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0xFFFC), 0x1234);        // IP
    fixture_destroy();
}
TEST_CASE(frame_changes_only_esp) {
    fixture_init(MEM_EXTENDED_BASE);
    FrameArgs args = {.to_32bit_gate=true, .has_error_code=true, .error_code=0};
    set_interrupted_state(&cpu, true, 0x2000);

    RaisedException exc = exception_wrapper(push_frame_wrapper, (void *) &args);

    // Expected: the caller loads CS:EIP and clears the flags
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x08);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].selector, 0x10);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00011234);
    TEST_ASSERT_EQ_U32(cpu.eflags, 0x00010202);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 0);
    fixture_destroy();
}
TEST_CASE(frame_without_stack_room_raises_ss_0) {
    fixture_init(MEM_EXTENDED_BASE);
    FrameArgs args = {.to_32bit_gate=true, .has_error_code=false};
    u8 count_wrong = 0;

    // ESP=8 leaves room for two dwords, 12 are needed
    set_interrupted_state(&cpu, true, 0x0008);
    RaisedException exc = exception_wrapper(push_frame_wrapper, (void *) &args);
    if(!exc.raised || exc.vector != EXC_SS || exc.error_code != 0) count_wrong++;

    // ESP=12 fits the frame but not the error code
    set_interrupted_state(&cpu, true, 0x000C);
    exc = exception_wrapper(push_frame_wrapper, (void *) &args);
    if(exc.raised) count_wrong++;
    set_interrupted_state(&cpu, true, 0x000C);
    args.has_error_code = true;
    exc = exception_wrapper(push_frame_wrapper, (void *) &args);
    if(!exc.raised || exc.vector != EXC_SS || exc.error_code != 0) count_wrong++;

    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(frame_without_stack_room_pushes_nothing) {
    fixture_init(MEM_EXTENDED_BASE);
    FrameArgs args = {.to_32bit_gate=true, .has_error_code=false};
    set_interrupted_state(&cpu, true, 0x0008);
    mem_write32(cpu.mem, 0x0000, 0xCCCCCCCC);
    mem_write32(cpu.mem, 0x0004, 0xCCCCCCCC);

    RaisedException exc = exception_wrapper(push_frame_wrapper, (void *) &args);

    // Expected: the room is checked before the first push
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x0008);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x0004), 0xCCCCCCCC);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x0000), 0xCCCCCCCC);
    fixture_destroy();
}
TEST_CASE(inter_frame32_pushes_old_ss_esp_first) {
    fixture_init(MEM_EXTENDED_BASE);
    InterFrameArgs args = {.to_32bit_gate=true, .privilege_change=true, .old_ss=0x33, .old_esp=0x00017FF0};
    set_switched_stack(&cpu, 0x2000);

    RaisedException exc = exception_wrapper(push_inter_frame_wrapper, (void *) &args);

    // Expected: five dwords, the old stack pointer is the deepest
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x1FEC);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FFC), 0x00000033);    // old SS, upper half zero
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FF8), 0x00017FF0);    // old ESP
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FF4), 0x00000202);    // EFLAGS
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FF0), 0x0000002B);    // CS
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FEC), 0x00011234);    // EIP
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FE8), 0xCCCCCCCC);    // nothing below
    fixture_destroy();
}
TEST_CASE(inter_frame32_error_code_is_on_top) {
    fixture_init(MEM_EXTENDED_BASE);
    InterFrameArgs args = {.to_32bit_gate=true, .privilege_change=true, .old_ss=0x33, .old_esp=0x00017FF0,
                           .has_error_code=true, .error_code=0x0010};
    set_switched_stack(&cpu, 0x2000);

    RaisedException exc = exception_wrapper(push_inter_frame_wrapper, (void *) &args);

    // Expected: six dwords
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x1FE8);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FFC), 0x00000033);    // old SS
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FF8), 0x00017FF0);    // old ESP
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FEC), 0x00011234);    // EIP
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FE8), 0x00000010);    // error code
    fixture_destroy();
}
TEST_CASE(inter_frame16_pushes_five_words) {
    fixture_init(MEM_EXTENDED_BASE);
    InterFrameArgs args = {.to_32bit_gate=false, .privilege_change=true, .old_ss=0x33, .old_esp=0x00017FF0};
    set_switched_stack(&cpu, 0x2000);

    RaisedException exc = exception_wrapper(push_inter_frame_wrapper, (void *) &args);

    // Expected: the old stack pointer is stored as SP
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x1FF6);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x1FFE), 0x0033);        // old SS
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x1FFC), 0x7FF0);        // old SP
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x1FFA), 0x0202);        // FLAGS
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x1FF8), 0x002B);        // CS
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x1FF6), 0x1234);        // IP
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x1FF4), 0xCCCC);        // nothing below
    fixture_destroy();
}
TEST_CASE(inter_frame16_error_code_is_one_word) {
    fixture_init(MEM_EXTENDED_BASE);
    InterFrameArgs args = {.to_32bit_gate=false, .privilege_change=true, .old_ss=0x33, .old_esp=0x7FF0,
                           .has_error_code=true, .error_code=0x0052};
    set_switched_stack(&cpu, 0x2000);

    RaisedException exc = exception_wrapper(push_inter_frame_wrapper, (void *) &args);

    // Expected: six words
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x1FF4);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x1FF6), 0x1234);        // IP
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x1FF4), 0x0052);        // error code
    fixture_destroy();
}
TEST_CASE(inter_frame_old_stack_needs_the_flag) {
    fixture_init(MEM_EXTENDED_BASE);
    InterFrameArgs args = {.to_32bit_gate=true, .privilege_change=false, .old_ss=0x33, .old_esp=0x00017FF0};
    set_switched_stack(&cpu, 0x2000);

    RaisedException exc = exception_wrapper(push_inter_frame_wrapper, (void *) &args);

    // Expected: the same-level frame, the old stack pointer is ignored
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x1FF4);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FFC), 0x00000202);    // EFLAGS
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FF4), 0x00011234);    // EIP
    fixture_destroy();
}
TEST_CASE(inter_frame_changes_only_esp) {
    fixture_init(MEM_EXTENDED_BASE);
    InterFrameArgs args = {.to_32bit_gate=true, .privilege_change=true, .old_ss=0x33, .old_esp=0x00017FF0};
    set_switched_stack(&cpu, 0x2000);
    cpu_set_cpl(&cpu, 3);

    RaisedException exc = exception_wrapper(push_inter_frame_wrapper, (void *) &args);

    // Expected: the caller loads CS:EIP, clears the flags and sets CPL
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x2B);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].selector, 0x10);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00011234);
    TEST_ASSERT_EQ_U32(cpu.eflags, 0x00000202);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);
    fixture_destroy();
}
TEST_CASE(inter_frame_room_is_checked_on_new_stack) {
    fixture_init(MEM_EXTENDED_BASE);
    InterFrameArgs args = {.to_32bit_gate=true, .privilege_change=true, .old_ss=0x33, .old_esp=0x00017FF0};
    u8 count_wrong = 0;

    // 20 bytes are needed, 24 with an error code
    u32 esp[4] = {0x10, 0x14, 0x14, 0x18};
    bool has_error_code[4] = {false, false, true, true};
    bool fits[4] = {false, true, false, true};
    for(u8 i=0; i<4; i++) {
        set_switched_stack(&cpu, esp[i]);
        args.has_error_code = has_error_code[i];
        RaisedException exc = exception_wrapper(push_inter_frame_wrapper, (void *) &args);
        if(fits[i] && exc.raised) count_wrong++;
        if(fits[i] && cpu.gpr[REG_ESP] != 0) count_wrong++;
        if(!fits[i] && (!exc.raised || exc.vector != EXC_SS || exc.error_code != 0)) count_wrong++;
        if(!fits[i] && cpu.gpr[REG_ESP] != esp[i]) count_wrong++;      // nothing pushed
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(deliver_interrupt_gate32_enters_handler) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);
    cpu.eflags |= EFLAGS_TF | EFLAGS_NT;

    RaisedException exc = deliver(0x20, EVENT_EXTERNAL_INTR);

    // Expected: handler at 0x08:0x00013000, IF TF NT cleared
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x08);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00013000);
    TEST_ASSERT(!(cpu.eflags & EFLAGS_IF));
    TEST_ASSERT(!(cpu.eflags & EFLAGS_TF));
    TEST_ASSERT(!(cpu.eflags & EFLAGS_NT));
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 0);
    fixture_destroy();
}
TEST_CASE(deliver_frame_holds_interrupted_state) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);
    cpu.eflags |= EFLAGS_TF;

    RaisedException exc = deliver(0x20, EVENT_EXTERNAL_INTR);

    // Expected: the flags are pushed before IF and TF are cleared
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x1FF4);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FFC), 0x00010302);    // EFLAGS with IF and TF
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FF8), 0x00000008);    // CS
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FF4), 0x00011234);    // EIP
    fixture_destroy();
}
TEST_CASE(deliver_trap_gate_keeps_if) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);
    cpu.eflags |= EFLAGS_TF | EFLAGS_NT;

    RaisedException exc = deliver(0x21, EVENT_EXTERNAL_INTR);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00013100);
    TEST_ASSERT(cpu.eflags & EFLAGS_IF);
    TEST_ASSERT(!(cpu.eflags & EFLAGS_TF));
    TEST_ASSERT(!(cpu.eflags & EFLAGS_NT));
    fixture_destroy();
}
TEST_CASE(deliver_gate16_pushes_words) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);

    RaisedException exc = deliver(0x22, EVENT_EXTERNAL_INTR);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00003200);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x1FFA);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x1FFE), 0x0202);        // FLAGS
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x1FFC), 0x0008);        // CS
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x1FFA), 0x1234);        // IP
    TEST_ASSERT(!(cpu.eflags & EFLAGS_IF));
    fixture_destroy();
}
TEST_CASE(deliver_error_code_is_on_top_of_frame) {
    fixture_init(MEM_EXTENDED_BASE);
    DeliverArgs args = {.vector=0x20, .source=EVENT_EXCEPTION, .has_error_code=true, .error_code=0x0052};
    load_idt(&cpu);

    RaisedException exc = exception_wrapper(deliver_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x1FF0);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FF0), 0x00000052);    // error code
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FF4), 0x00011234);    // EIP
    fixture_destroy();
}
TEST_CASE(deliver_sets_accessed_bit_of_handler_segment) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);

    RaisedException exc = deliver(0x20, EVENT_EXTERNAL_INTR);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT(mem_read32(cpu.mem, 0x600C) & 0x00000100);
    TEST_ASSERT(cpu.seg[SEG_CS].valid);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].limit, 0xFFFFF);
    fixture_destroy();
}
TEST_CASE(deliver_vector_outside_idt_limit_raises_gp) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);

    // Vector 0x30 is the first one outside
    RaisedException exc = deliver(0x30, EVENT_SOFTWARE_INT);
    TEST_ASSERT(is_fault(exc, EXC_GP, 0x30 * 8 + 2));
    TEST_ASSERT(state_untouched(&cpu));

    // The last byte of the gate has to be inside
    cpu.idtr.limit = 0x20 * 8 + 6;
    exc = deliver(0x20, EVENT_SOFTWARE_INT);
    TEST_ASSERT(is_fault(exc, EXC_GP, 0x20 * 8 + 2));
    cpu.idtr.limit = 0x20 * 8 + 7;
    exc = deliver(0x20, EVENT_SOFTWARE_INT);
    TEST_ASSERT(!exc.raised);
    fixture_destroy();
}
TEST_CASE(deliver_ext_bit_follows_the_event_source) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong = 0;
    load_idt(&cpu);

    // Expected: EXT=0 when the program asked for the event
    enum event_source source[7] = {EVENT_SOFTWARE_INT, EVENT_INT3, EVENT_INTO, EVENT_EXCEPTION,
                                   EVENT_BOUND, EVENT_EXTERNAL_INTR, EVENT_NMI};
    u8 expected_ext[7] = {0, 0, 0, 1, 1, 1, 1};
    for(u8 i=0; i<7; i++) {
        RaisedException exc = deliver(0x30, source[i]);
        if(!is_fault(exc, EXC_GP, 0x30 * 8 + 2 + expected_ext[i])) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(deliver_wrong_gate_type_raises_gp) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);

    // Call gate
    RaisedException exc = deliver(0x23, EVENT_SOFTWARE_INT);
    TEST_ASSERT(is_fault(exc, EXC_GP, 0x23 * 8 + 2));
    // Empty entry
    exc = deliver(0x2F, EVENT_EXTERNAL_INTR);
    TEST_ASSERT(is_fault(exc, EXC_GP, 0x2F * 8 + 3));
    TEST_ASSERT(state_untouched(&cpu));
    fixture_destroy();
}
TEST_CASE(deliver_software_int_checks_gate_dpl) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong = 0;
    load_idt(&cpu);
    cpu_set_cpl(&cpu, 3);

    // Gate 0x2A has DPL=0, gate 0x2C has DPL=3, both enter a conforming segment
    enum event_source source[3] = {EVENT_SOFTWARE_INT, EVENT_INT3, EVENT_INTO};
    for(u8 i=0; i<3; i++) {
        load_idt(&cpu);
        cpu_set_cpl(&cpu, 3);
        RaisedException exc = deliver(0x2A, source[i]);
        if(!is_fault(exc, EXC_GP, 0x2A * 8 + 2)) count_wrong++;

        exc = deliver(0x2C, source[i]);
        if(exc.raised) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(deliver_hardware_events_skip_gate_dpl) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong = 0;

    // Gate 0x2A has DPL=0 and the interrupted code is CPL 3
    enum event_source source[4] = {EVENT_EXCEPTION, EVENT_BOUND, EVENT_EXTERNAL_INTR, EVENT_NMI};
    for(u8 i=0; i<4; i++) {
        load_idt(&cpu);
        cpu_set_cpl(&cpu, 3);
        RaisedException exc = deliver(0x2A, source[i]);
        if(exc.raised) count_wrong++;
        if(cpu.eip != 0x00003A00) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(deliver_gate_not_present_raises_np) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);

    RaisedException exc = deliver(0x24, EVENT_SOFTWARE_INT);
    TEST_ASSERT(is_fault(exc, EXC_NP, 0x24 * 8 + 2));
    exc = deliver(0x24, EVENT_EXTERNAL_INTR);
    TEST_ASSERT(is_fault(exc, EXC_NP, 0x24 * 8 + 3));
    TEST_ASSERT(state_untouched(&cpu));
    fixture_destroy();
}
TEST_CASE(deliver_gate_dpl_is_checked_before_present) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);
    cpu_set_cpl(&cpu, 3);

    // Gate 0x24 is not present and has DPL=0
    RaisedException exc = deliver(0x24, EVENT_SOFTWARE_INT);
    TEST_ASSERT(is_fault(exc, EXC_GP, 0x24 * 8 + 2));
    fixture_destroy();
}
TEST_CASE(deliver_null_handler_selector_raises_gp_ext) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);

    RaisedException exc = deliver(0x25, EVENT_SOFTWARE_INT);
    TEST_ASSERT(is_fault(exc, EXC_GP, 0));
    exc = deliver(0x25, EVENT_EXTERNAL_INTR);
    TEST_ASSERT(is_fault(exc, EXC_GP, 1));
    TEST_ASSERT(state_untouched(&cpu));
    fixture_destroy();
}
TEST_CASE(deliver_handler_selector_outside_gdt_raises_gp) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);

    RaisedException exc = deliver(0x26, EVENT_SOFTWARE_INT);
    TEST_ASSERT(is_fault(exc, EXC_GP, 0x40));
    exc = deliver(0x26, EVENT_EXTERNAL_INTR);
    TEST_ASSERT(is_fault(exc, EXC_GP, 0x41));
    fixture_destroy();
}
TEST_CASE(deliver_handler_not_code_raises_gp_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);

    // Data segment
    RaisedException exc = deliver(0x27, EVENT_SOFTWARE_INT);
    TEST_ASSERT(is_fault(exc, EXC_GP, 0x10));
    // TSS descriptor
    exc = deliver(0x2D, EVENT_EXTERNAL_INTR);
    TEST_ASSERT(is_fault(exc, EXC_GP, 0x39));
    TEST_ASSERT(state_untouched(&cpu));
    fixture_destroy();
}
TEST_CASE(deliver_handler_not_present_raises_np_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);

    RaisedException exc = deliver(0x28, EVENT_SOFTWARE_INT);
    TEST_ASSERT(is_fault(exc, EXC_NP, 0x18));
    exc = deliver(0x28, EVENT_EXTERNAL_INTR);
    TEST_ASSERT(is_fault(exc, EXC_NP, 0x19));
    TEST_ASSERT(state_untouched(&cpu));
    fixture_destroy();
}
TEST_CASE(deliver_handler_less_privileged_raises_gp) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);

    // Handler segment DPL=3, interrupted code CPL=0
    RaisedException exc = deliver(0x29, EVENT_SOFTWARE_INT);
    TEST_ASSERT(is_fault(exc, EXC_GP, 0x28));
    TEST_ASSERT(state_untouched(&cpu));
    fixture_destroy();
}
TEST_CASE(deliver_offset_beyond_handler_limit_raises_gp_0) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);

    RaisedException exc = deliver(0x2B, EVENT_EXTERNAL_INTR);
    TEST_ASSERT(is_fault(exc, EXC_GP, 0));
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x08);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00011234);
    fixture_destroy();
}
TEST_CASE(deliver_without_stack_room_raises_ss_0) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);
    cpu.gpr[REG_ESP] = 0x0008;

    RaisedException exc = deliver(0x20, EVENT_EXTERNAL_INTR);

    // Expected: nothing loaded
    TEST_ASSERT(is_fault(exc, EXC_SS, 0));
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x08);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00011234);
    TEST_ASSERT_EQ_U32(cpu.eflags, 0x00010202);
    fixture_destroy();
}
TEST_CASE(deliver_conforming_handler_keeps_cpl) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);
    cpu_set_cpl(&cpu, 3);
    cpu.seg[SEG_CS].selector = 0x2B;

    RaisedException exc = deliver(0x2A, EVENT_EXTERNAL_INTR);

    // Expected: the handler runs at CPL 3, CS gets RPL=3
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x23);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00003A00);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FF8), 0x0000002B);    // old CS in the frame
    fixture_destroy();
}
TEST_CASE(deliver_gate_selector_rpl_is_ignored) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);
    set_gate(&cpu, 0x2E, 0x0B, 0x00003E00, DESC_SYS_INTGATE32, 0, true);    // 0x08 with RPL=3

    RaisedException exc = deliver(0x2E, EVENT_EXTERNAL_INTR);

    // Expected: CS gets RPL=CPL
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x08);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00003E00);
    fixture_destroy();
}
TEST_CASE(inner_deliver_enters_handler_on_ring0_stack) {
    fixture_init(MEM_EXTENDED_BASE);
    load_ring3_idt(&cpu);

    RaisedException exc = deliver(0x20, EVENT_EXTERNAL_INTR);

    // Expected: CPL 0 on SS0:ESP0, five dwords pushed
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 0);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x08);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00013000);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].selector, 0x10);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x8FEC);
    TEST_ASSERT(!(cpu.eflags & EFLAGS_IF));
    fixture_destroy();
}
TEST_CASE(inner_deliver_frame_holds_ring3_state) {
    fixture_init(MEM_EXTENDED_BASE);
    load_ring3_idt(&cpu);

    RaisedException exc = deliver(0x20, EVENT_EXTERNAL_INTR);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8FFC), 0x00000043);    // old SS
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8FF8), 0x00007FF0);    // old ESP
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8FF4), 0x00000202);    // EFLAGS with IF
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8FF0), 0x0000002B);    // old CS
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8FEC), 0x00011234);    // old EIP
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x7FEC), 0xCCCCCCCC);    // ring 3 stack untouched
    fixture_destroy();
}
TEST_CASE(inner_deliver_error_code_is_on_top) {
    fixture_init(MEM_EXTENDED_BASE);
    DeliverArgs args = {.vector=0x20, .source=EVENT_EXCEPTION, .has_error_code=true, .error_code=0x0052};
    load_ring3_idt(&cpu);

    RaisedException exc = exception_wrapper(deliver_wrapper, (void *) &args);

    // Expected: six dwords
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x8FE8);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8FE8), 0x00000052);    // error code
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8FEC), 0x00011234);    // old EIP
    fixture_destroy();
}
TEST_CASE(inner_deliver_trap_gate_keeps_if) {
    fixture_init(MEM_EXTENDED_BASE);
    load_ring3_idt(&cpu);

    RaisedException exc = deliver(0x21, EVENT_EXTERNAL_INTR);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 0);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00013100);
    TEST_ASSERT(cpu.eflags & EFLAGS_IF);
    fixture_destroy();
}
TEST_CASE(inner_deliver_gate16_pushes_five_words) {
    fixture_init(MEM_EXTENDED_BASE);
    load_ring3_idt(&cpu);

    RaisedException exc = deliver(0x22, EVENT_EXTERNAL_INTR);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00003200);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x8FF6);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x8FFE), 0x0043);        // old SS
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x8FFC), 0x7FF0);        // old SP
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x8FFA), 0x0202);        // FLAGS
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x8FF8), 0x002B);        // old CS
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x8FF6), 0x1234);        // old IP
    fixture_destroy();
}
TEST_CASE(inner_deliver_sets_accessed_on_cs_and_ss) {
    fixture_init(MEM_EXTENDED_BASE);
    load_ring3_idt(&cpu);

    RaisedException exc = deliver(0x20, EVENT_EXTERNAL_INTR);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT(mem_read32(cpu.mem, 0x600C) & 0x00000100);          // 0x08 code
    TEST_ASSERT(mem_read32(cpu.mem, 0x6014) & 0x00000100);          // 0x10 data
    TEST_ASSERT(cpu.seg[SEG_SS].valid);
    TEST_ASSERT(cpu.seg[SEG_SS].db);
    fixture_destroy();
}
TEST_CASE(inner_deliver_pushes_frame_on_supervisor_page) {
    fixture_init(MEM_EXTENDED_BASE);
    load_ring3_idt(&cpu);
    map_low_memory(&cpu);
    set_page_flags(&cpu, 0x8000, PTE_P | PTE_RW);       // ring 0 stack page, supervisor only

    RaisedException exc = deliver(0x20, EVENT_EXTERNAL_INTR);

    // Expected: the frame is pushed although the interrupted code is CPL 3
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 0);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x8FEC);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8FFC), 0x00000043);    // old SS
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8FF8), 0x00007FF0);    // old ESP
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8FEC), 0x00011234);    // old EIP
    fixture_destroy();
}
TEST_CASE(inner_deliver_error_code_goes_on_supervisor_page) {
    fixture_init(MEM_EXTENDED_BASE);
    load_ring3_idt(&cpu);
    map_low_memory(&cpu);
    set_page_flags(&cpu, 0x8000, PTE_P | PTE_RW);       // ring 0 stack page, supervisor only
    DeliverArgs args = {.vector=0x20, .source=EVENT_EXCEPTION, .has_error_code=true, .error_code=0x00000005};

    RaisedException exc = exception_wrapper(deliver_wrapper, (void *) &args);

    // Expected: six dwords, the error code on top
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x8FE8);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8FE8), 0x00000005);    // error code
    fixture_destroy();
}
TEST_CASE(inner_deliver_stack_page_not_present_raises_pf_as_supervisor) {
    fixture_init(MEM_EXTENDED_BASE);
    load_ring3_idt(&cpu);
    map_low_memory(&cpu);
    set_page_flags(&cpu, 0x8000, 0);                    // ring 0 stack page, not present

    RaisedException exc = deliver(0x20, EVENT_EXTERNAL_INTR);

    // Expected: a supervisor write although the interrupted code is CPL 3
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_PF);
    TEST_ASSERT_EQ_U32(exc.error_code, PF_ERR_WR);      // P=0 W=1 U=0
    TEST_ASSERT_EQ_U32(cpu.cr[CREG_CR2], 0x00008FFC);   // first slot of the frame
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);
    fixture_destroy();
}
TEST_CASE(same_level_frame_at_cpl3_is_a_user_write) {
    fixture_init(MEM_EXTENDED_BASE);
    load_ring3_idt(&cpu);
    map_low_memory(&cpu);
    set_page_flags(&cpu, 0x7000, PTE_P | PTE_RW);       // ring 3 stack page, supervisor only
    FrameArgs args = {.to_32bit_gate=true, .has_error_code=false};

    RaisedException exc = exception_wrapper(push_frame_wrapper, (void *) &args);

    // Expected: no stack switch, so the push is checked as the user's own
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_PF);
    TEST_ASSERT_EQ_U32(exc.error_code, PF_ERR_P | PF_ERR_WR | PF_ERR_US);   // P=1 W=1 U=1
    TEST_ASSERT_EQ_U32(cpu.cr[CREG_CR2], 0x00007FEC);   // EFLAGS slot
    fixture_destroy();
}
TEST_CASE(inner_deliver_software_int_needs_gate_dpl3) {
    fixture_init(MEM_EXTENDED_BASE);
    load_ring3_idt(&cpu);

    // Gate 0x20 has DPL=0: refused before the TSS is read
    cpu.tr.valid = false;
    RaisedException exc = deliver(0x20, EVENT_SOFTWARE_INT);
    TEST_ASSERT(is_fault(exc, EXC_GP, 0x20 * 8 + 2));
    TEST_ASSERT(ring3_untouched(&cpu));

    // Gate 0x2E has DPL=3
    cpu.tr.valid = true;
    exc = deliver(0x2E, EVENT_SOFTWARE_INT);
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 0);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00013E00);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x8FEC);
    fixture_destroy();
}
TEST_CASE(inner_deliver_stack_outside_tss_raises_ts) {
    fixture_init(MEM_EXTENDED_BASE);
    load_ring3_idt(&cpu);

    // The TSS limit cuts off SS0
    cpu.tr.limit = 0x08;
    RaisedException exc = deliver(0x20, EVENT_EXTERNAL_INTR);
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_TS);
    TEST_ASSERT_EQ_U32(exc.error_code & 0xFFFC, 0x38);
    TEST_ASSERT(ring3_untouched(&cpu));
    fixture_destroy();
}
TEST_CASE(inner_deliver_null_ss0_raises_gp_ext) {
    fixture_init(MEM_EXTENDED_BASE);
    load_ring3_idt(&cpu);
    mem_write32(cpu.mem, 0x7000 + 8, 0x00000000);       // SS0

    RaisedException exc = deliver(0x2E, EVENT_SOFTWARE_INT);
    TEST_ASSERT(is_fault(exc, EXC_GP, 0));
    exc = deliver(0x20, EVENT_EXTERNAL_INTR);
    TEST_ASSERT(is_fault(exc, EXC_GP, 1));
    TEST_ASSERT(ring3_untouched(&cpu));
    fixture_destroy();
}
TEST_CASE(inner_deliver_bad_ss0_raises_ts_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong = 0;

    // RPL=3, DPL=3 data, read-only data, code, outside the GDT
    u16 ss0[5] = {0x13, 0x40, 0x48, 0x08, 0x60};
    for(u8 i=0; i<5; i++) {
        load_ring3_idt(&cpu);
        mem_write32(cpu.mem, 0x7000 + 8, ss0[i]);
        RaisedException exc = deliver(0x2E, EVENT_SOFTWARE_INT);
        if(!is_fault(exc, EXC_TS, ss0[i] & 0xFFFC)) count_wrong++;
        if(!ring3_untouched(&cpu)) count_wrong++;

        exc = deliver(0x20, EVENT_EXTERNAL_INTR);
        if(!is_fault(exc, EXC_TS, (ss0[i] & 0xFFFC) | 1)) count_wrong++;
        if(!ring3_untouched(&cpu)) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(inner_deliver_ss0_not_present_raises_ss) {
    fixture_init(MEM_EXTENDED_BASE);
    load_ring3_idt(&cpu);
    mem_write32(cpu.mem, 0x7000 + 8, 0x00000050);       // SS0

    RaisedException exc = deliver(0x2E, EVENT_SOFTWARE_INT);
    TEST_ASSERT(is_fault(exc, EXC_SS, 0x50));
    exc = deliver(0x20, EVENT_EXTERNAL_INTR);
    TEST_ASSERT(is_fault(exc, EXC_SS, 0x51));
    TEST_ASSERT(ring3_untouched(&cpu));
    fixture_destroy();
}
TEST_CASE(inner_deliver_offset_beyond_limit_raises_gp_0) {
    fixture_init(MEM_EXTENDED_BASE);
    load_ring3_idt(&cpu);

    // Gate 0x2B enters a ring 0 segment with limit 0x0FFF at offset 0x2000
    RaisedException exc = deliver(0x2B, EVENT_EXTERNAL_INTR);
    TEST_ASSERT(is_fault(exc, EXC_GP, 0));
    TEST_ASSERT(ring3_untouched(&cpu));
    fixture_destroy();
}
TEST_CASE(inner_deliver_no_room_on_new_stack_raises_ss_0) {
    fixture_init(MEM_EXTENDED_BASE);
    load_ring3_idt(&cpu);
    mem_write32(cpu.mem, 0x7000 + 4, 0x00000010);       // ESP0 leaves 16 bytes, 20 are needed

    RaisedException exc = deliver(0x20, EVENT_EXTERNAL_INTR);

    // Expected: the handler is not entered
    TEST_ASSERT(is_fault(exc, EXC_SS, 0));
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x2B);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00011234);
    fixture_destroy();
}
TEST_CASE(inner_deliver_from_ring0_stays_on_same_stack) {
    fixture_init(MEM_EXTENDED_BASE);
    load_ring3_idt(&cpu);
    cpu_set_cpl(&cpu, 0);
    cpu.seg[SEG_CS].selector = 0x08;
    cpu.seg[SEG_SS].selector = 0x10;
    cpu.tr.valid = false;

    RaisedException exc = deliver(0x20, EVENT_EXTERNAL_INTR);

    // Expected: three dwords on the current stack, the TSS is not read
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].selector, 0x10);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x7FE4);
    fixture_destroy();
}
TEST_CASE(dispatch_bad_ss0_delivers_ts_on_ring3_stack) {
    fixture_init(MEM_EXTENDED_BASE);
    load_ring3_idt(&cpu);
    mem_write32(cpu.mem, 0x7000 + 8, 0x00000048);       // SS0 is read-only
    set_gate(&cpu, EXC_TS, 0x20, 0x00004A00, DESC_SYS_INTGATE32, 0, true);  // conforming handler

    bool delivered = cpu_dispatch_event(&cpu, 0x20, EVENT_EXTERNAL_INTR, false, 0);

    // Expected: the #TS handler runs at CPL 3, error code names SS0 with EXT
    TEST_ASSERT(delivered);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00004A00);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].selector, 0x43);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x7FE0);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x7FE0), 0x49);
    fixture_destroy();
}
TEST_CASE(dispatch_no_room_on_ring0_stack_restores_ring3) {
    fixture_init(MEM_EXTENDED_BASE);
    load_ring3_idt(&cpu);
    mem_write32(cpu.mem, 0x7000 + 4, 0x00000010);       // ESP0 leaves 16 bytes
    set_gate(&cpu, EXC_SS, 0x20, 0x00004C00, DESC_SYS_INTGATE32, 0, true);  // conforming handler

    bool delivered = cpu_dispatch_event(&cpu, 0x20, EVENT_EXTERNAL_INTR, false, 0);

    // Expected: the #SS handler runs on the ring 3 stack, the half switch is undone
    TEST_ASSERT(delivered);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00004C00);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].selector, 0x43);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x7FE0);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x7FE0), 0);             // error code
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x7FE8), 0x0000002B);    // old CS
    fixture_destroy();
}
TEST_CASE(dispatch_missing_gate_delivers_gp_with_idt_code) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);
    set_gate(&cpu, EXC_GP, 0x08, 0x00014000, DESC_SYS_INTGATE32, 0, true);

    // Vector 0x2F has no gate
    bool delivered = cpu_dispatch_event(&cpu, 0x2F, EVENT_EXTERNAL_INTR, false, 0);

    // Expected: the #GP handler runs, error code names the IDT entry
    TEST_ASSERT(delivered);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00014000);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x1FF0);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FF0), 0x2F * 8 + 3);
    fixture_destroy();
}
TEST_CASE(dispatch_fault_without_gp_gate_delivers_df) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);
    set_gate(&cpu, EXC_DF, 0x08, 0x00015000, DESC_SYS_INTGATE32, 0, true);

    // #NP has no gate and neither has #GP
    bool delivered = cpu_dispatch_event(&cpu, EXC_NP, EVENT_EXCEPTION, true, 0x18);

    // Expected: double fault with error code 0
    TEST_ASSERT(delivered);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00015000);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FF0), 0);
    fixture_destroy();
}
TEST_CASE(dispatch_empty_idt_shuts_down) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);
    cpu.idtr.limit = 0;

    bool delivered = cpu_dispatch_event(&cpu, EXC_GP, EVENT_EXCEPTION, true, 0);

    // Expected: triple fault
    TEST_ASSERT(!delivered);
    TEST_ASSERT(cpu.shutdown);
    TEST_ASSERT_EQ_U32(shutdown_calls, 1);
    fixture_destroy();
}
TEST_CASE(iret32_same_level_loads_cs_eip_eflags) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);
    cpu.eflags = 0x00000002;
    set_iret_frame(&cpu, SIZE_DWORD, 0x00012000, 0x08, 0x00000203);

    RaisedException exc = iret(SIZE_DWORD);

    // Expected: three dwords released
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x08);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00012000);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x200C);
    TEST_ASSERT(cpu.eflags & EFLAGS_IF);
    TEST_ASSERT(cpu.eflags & EFLAGS_CF);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 0);
    fixture_destroy();
}
TEST_CASE(iret16_pops_three_words) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);
    cpu.eflags = 0x00000002;
    cpu.eip = 0x00055555;
    set_iret_frame(&cpu, SIZE_WORD, 0x3000, 0x08, 0x0203);

    RaisedException exc = iret(SIZE_WORD);

    // Expected: the upper half of EIP is zero
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x08);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00003000);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x2006);
    TEST_ASSERT(cpu.eflags & EFLAGS_IF);
    TEST_ASSERT(cpu.eflags & EFLAGS_CF);
    fixture_destroy();
}
TEST_CASE(iret_after_delivery_restores_everything) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);
    cpu.eflags = 0x00000302;        // IF and TF set
    u32 before_eflags = cpu.eflags;

    // Deliver through the 32-bit interrupt gate then return
    RaisedException exc = deliver(0x20, EVENT_EXTERNAL_INTR);
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00013000);
    exc = iret(SIZE_DWORD);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x08);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00011234);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x2000);
    TEST_ASSERT_EQ_U32(cpu.eflags, before_eflags);
    fixture_destroy();
}
TEST_CASE(iret_after_16bit_gate_restores_everything) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);
    cpu.eflags = 0x00000202;
    cpu.eip = 0x00001234;

    RaisedException exc = deliver(0x22, EVENT_EXTERNAL_INTR);
    TEST_ASSERT(!exc.raised);
    exc = iret(SIZE_WORD);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00001234);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x2000);
    TEST_ASSERT_EQ_U32(cpu.eflags, 0x00000202);
    fixture_destroy();
}
TEST_CASE(iret_at_cpl0_loads_iopl_and_if) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);
    cpu.eflags = 0x00000002;
    set_iret_frame(&cpu, SIZE_DWORD, 0x00012000, 0x08, 0x00003202);     // IOPL=3, IF=1

    RaisedException exc = iret(SIZE_DWORD);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(IOPL(cpu.eflags), 3);
    TEST_ASSERT(cpu.eflags & EFLAGS_IF);
    fixture_destroy();
}
TEST_CASE(iret_at_cpl3_keeps_iopl_and_if_without_fault) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);
    set_cpl3(&cpu, 0);      // CPL=3, IOPL=0, IF=0
    set_iret_frame(&cpu, SIZE_DWORD, 0x00002000, 0x2B, 0x00003A03);     // IOPL=3, IF=1, OF=1, CF=1

    RaisedException exc = iret(SIZE_DWORD);

    // Expected: the protected bits keep their old value, the others load
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00002000);
    TEST_ASSERT_EQ_U32(IOPL(cpu.eflags), 0);
    TEST_ASSERT(!(cpu.eflags & EFLAGS_IF));
    TEST_ASSERT(cpu.eflags & EFLAGS_OF);
    TEST_ASSERT(cpu.eflags & EFLAGS_CF);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);
    fixture_destroy();
}
TEST_CASE(iret_at_cpl3_with_iopl3_loads_if_only) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);
    set_cpl3(&cpu, 3);      // CPL=3, IOPL=3, IF=0
    set_iret_frame(&cpu, SIZE_DWORD, 0x00002000, 0x2B, 0x00000202);     // IOPL=0, IF=1

    RaisedException exc = iret(SIZE_DWORD);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(IOPL(cpu.eflags), 3);
    TEST_ASSERT(cpu.eflags & EFLAGS_IF);
    fixture_destroy();
}
TEST_CASE(iret32_restores_rf) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);
    cpu.eflags = 0x00000002;
    set_iret_frame(&cpu, SIZE_DWORD, 0x00012000, 0x08, 0x00010002);     // RF=1

    RaisedException exc = iret(SIZE_DWORD);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT(cpu.eflags & EFLAGS_RF);
    fixture_destroy();
}
TEST_CASE(iret16_keeps_upper_half_of_eflags) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);
    cpu.eflags = 0x00010002;        // RF=1
    set_iret_frame(&cpu, SIZE_WORD, 0x3000, 0x08, 0x0202);

    RaisedException exc = iret(SIZE_WORD);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT(cpu.eflags & EFLAGS_RF);
    TEST_ASSERT(cpu.eflags & EFLAGS_IF);
    fixture_destroy();
}
TEST_CASE(iret_conforming_segment_keeps_cpl) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);
    set_cpl3(&cpu, 0);
    set_iret_frame(&cpu, SIZE_DWORD, 0x00002000, 0x23, 0x00000002);     // conforming DPL=0, RPL=3

    RaisedException exc = iret(SIZE_DWORD);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x23);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);
    fixture_destroy();
}
TEST_CASE(iret_unmasks_nmi) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);
    cpu.eflags = 0x00000002;
    cpu.nmi_masked = true;
    set_iret_frame(&cpu, SIZE_DWORD, 0x00012000, 0x08, 0x00000002);

    RaisedException exc = iret(SIZE_DWORD);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT(!cpu.nmi_masked);
    fixture_destroy();
}
TEST_CASE(iret_null_cs_raises_gp_0) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);
    set_iret_frame(&cpu, SIZE_DWORD, 0x00012000, 0x00, 0x00000002);

    RaisedException exc = iret(SIZE_DWORD);

    // Expected
    TEST_ASSERT(is_fault(exc, EXC_GP, 0));
    TEST_ASSERT(state_untouched(&cpu));
    fixture_destroy();
}
TEST_CASE(iret_cs_outside_gdt_raises_gp_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);
    set_iret_frame(&cpu, SIZE_DWORD, 0x00012000, 0x40, 0x00000002);

    RaisedException exc = iret(SIZE_DWORD);

    // Expected
    TEST_ASSERT(is_fault(exc, EXC_GP, 0x40));
    TEST_ASSERT(state_untouched(&cpu));
    fixture_destroy();
}
TEST_CASE(iret_cs_not_code_raises_gp_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);

    // Data segment
    set_iret_frame(&cpu, SIZE_DWORD, 0x00012000, 0x10, 0x00000002);
    RaisedException exc = iret(SIZE_DWORD);
    TEST_ASSERT(is_fault(exc, EXC_GP, 0x10));
    // TSS descriptor
    set_iret_frame(&cpu, SIZE_DWORD, 0x00012000, 0x38, 0x00000002);
    exc = iret(SIZE_DWORD);
    TEST_ASSERT(is_fault(exc, EXC_GP, 0x38));
    TEST_ASSERT(state_untouched(&cpu));
    fixture_destroy();
}
TEST_CASE(iret_cs_not_present_raises_np_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);
    set_iret_frame(&cpu, SIZE_DWORD, 0x00012000, 0x18, 0x00000002);

    RaisedException exc = iret(SIZE_DWORD);

    // Expected
    TEST_ASSERT(is_fault(exc, EXC_NP, 0x18));
    TEST_ASSERT(state_untouched(&cpu));
    fixture_destroy();
}
TEST_CASE(iret_cs_rpl_below_cpl_raises_gp_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);
    set_cpl3(&cpu, 0);
    set_iret_frame(&cpu, SIZE_DWORD, 0x00012000, 0x08, 0x00000002);     // RPL=0 at CPL=3

    RaisedException exc = iret(SIZE_DWORD);

    // Expected
    TEST_ASSERT(is_fault(exc, EXC_GP, 0x08));
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x2B);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x2000);
    fixture_destroy();
}
TEST_CASE(iret_cs_dpl_mismatch_raises_gp_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);
    set_iret_frame(&cpu, SIZE_DWORD, 0x00002000, 0x28, 0x00000002);     // DPL=3 code with RPL=0

    RaisedException exc = iret(SIZE_DWORD);

    // Expected
    TEST_ASSERT(is_fault(exc, EXC_GP, 0x28));
    TEST_ASSERT(state_untouched(&cpu));
    fixture_destroy();
}
TEST_CASE(iret_eip_beyond_cs_limit_raises_gp_0) {
    fixture_init(MEM_EXTENDED_BASE);
    load_idt(&cpu);
    set_iret_frame(&cpu, SIZE_DWORD, 0x00001000, 0x30, 0x00000002);     // limit=0x0FFF

    RaisedException exc = iret(SIZE_DWORD);

    // Expected
    TEST_ASSERT(is_fault(exc, EXC_GP, 0));
    TEST_ASSERT(state_untouched(&cpu));

    // The last byte inside the limit is fine
    set_iret_frame(&cpu, SIZE_DWORD, 0x00000FFF, 0x30, 0x00000002);
    exc = iret(SIZE_DWORD);
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00000FFF);
    fixture_destroy();
}
TEST_CASE(iret_frame_outside_stack_raises_ss_0) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong = 0;

    // SS limit is 0xFFFF: the frame needs 12 bytes from ESP
    u32 esp[3] = {0xFFF4, 0xFFF8, 0xFFFC};
    bool fits[3] = {true, false, false};
    for(u8 i=0; i<3; i++) {
        load_idt(&cpu);
        cpu.gpr[REG_ESP] = esp[i];
        mem_write32(cpu.mem, esp[i], 0x00012000);
        mem_write32(cpu.mem, esp[i] + 4, 0x08);
        mem_write32(cpu.mem, esp[i] + 8, 0x00000002);
        RaisedException exc = iret(SIZE_DWORD);
        if(fits[i] && exc.raised) count_wrong++;
        if(!fits[i] && !is_fault(exc, EXC_SS, 0)) count_wrong++;
        if(!fits[i] && cpu.gpr[REG_ESP] != esp[i]) count_wrong++;
        if(!fits[i] && cpu.eip != 0x00011234) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(outer_iret32_returns_to_ring3) {
    fixture_init(MEM_EXTENDED_BASE);
    set_outer_iret_frame(&cpu, SIZE_DWORD, 0x00002000, 0x2B, 0x00000203, 0x00007FF0, 0x43);

    RaisedException exc = iret(SIZE_DWORD);

    // Expected: CPL 3 with CS:EIP, SS:ESP and EFLAGS from the frame
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x2B);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00002000);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].selector, 0x43);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x00007FF0);
    TEST_ASSERT(cpu.eflags & EFLAGS_IF);
    TEST_ASSERT(cpu.eflags & EFLAGS_CF);
    fixture_destroy();
}
TEST_CASE(outer_iret16_pops_five_words) {
    fixture_init(MEM_EXTENDED_BASE);
    set_outer_iret_frame(&cpu, SIZE_WORD, 0x2000, 0x2B, 0x0203, 0x7FF0, 0x43);
    cpu.eip = 0x00055555;

    RaisedException exc = iret(SIZE_WORD);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x2B);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00002000);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].selector, 0x43);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x00007FF0);
    TEST_ASSERT(cpu.eflags & EFLAGS_IF);
    fixture_destroy();
}
TEST_CASE(outer_iret_loads_ss_descriptor) {
    fixture_init(MEM_EXTENDED_BASE);
    set_outer_iret_frame(&cpu, SIZE_DWORD, 0x00002000, 0x2B, 0x00000002, 0x00007FF0, 0x43);
    cpu.seg[SEG_SS].dpl = 0;

    RaisedException exc = iret(SIZE_DWORD);

    // Expected: cache from the ring 3 data descriptor, Accessed bit set in the GDT
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT(cpu.seg[SEG_SS].valid);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].dpl, 3);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].limit, 0xFFFF);
    TEST_ASSERT(mem_read32(cpu.mem, 0x6044) & 0x00000100);
    fixture_destroy();
}
TEST_CASE(outer_iret_nulls_ring0_data_registers) {
    fixture_init(MEM_EXTENDED_BASE);
    set_outer_iret_frame(&cpu, SIZE_DWORD, 0x00002000, 0x2B, 0x00000002, 0x00007FF0, 0x43);

    // Initial values
    set_cached_data(&cpu, SEG_DS, 0x10, 0);     // ring 0 data
    set_cached_data(&cpu, SEG_ES, 0x43, 3);     // ring 3 data
    set_cached_data(&cpu, SEG_FS, 0x10, 0);
    set_cached_data(&cpu, SEG_GS, 0x43, 3);

    RaisedException exc = iret(SIZE_DWORD);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT(!cpu.seg[SEG_DS].valid);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_DS].selector, 0);
    TEST_ASSERT(cpu.seg[SEG_ES].valid);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_ES].selector, 0x43);
    TEST_ASSERT(!cpu.seg[SEG_FS].valid);
    TEST_ASSERT(cpu.seg[SEG_GS].valid);
    fixture_destroy();
}
TEST_CASE(outer_iret_flag_mask_uses_cpl_before_return) {
    fixture_init(MEM_EXTENDED_BASE);
    set_outer_iret_frame(&cpu, SIZE_DWORD, 0x00002000, 0x2B, 0x00003202, 0x00007FF0, 0x43);   // IOPL=3, IF=1

    RaisedException exc = iret(SIZE_DWORD);

    // Expected: the handler ran at CPL 0, so IOPL and IF load
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(IOPL(cpu.eflags), 3);
    TEST_ASSERT(cpu.eflags & EFLAGS_IF);
    fixture_destroy();
}
TEST_CASE(outer_iret_to_conforming_segment_sets_cpl3) {
    fixture_init(MEM_EXTENDED_BASE);
    set_outer_iret_frame(&cpu, SIZE_DWORD, 0x00002000, 0x23, 0x00000002, 0x00007FF0, 0x43);   // conforming DPL=0

    RaisedException exc = iret(SIZE_DWORD);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x23);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].selector, 0x43);
    fixture_destroy();
}
TEST_CASE(outer_iret_after_delivery_restores_ring3) {
    fixture_init(MEM_EXTENDED_BASE);
    load_ring3_idt(&cpu);
    cpu.eflags = 0x00000302;        // IF and TF set
    cpu.eip = 0x00001234;           // inside the ring 3 code limit
    set_cached_data(&cpu, SEG_DS, 0x43, 3);

    // Interrupt at CPL 3 through the 32-bit interrupt gate then return
    RaisedException exc = deliver(0x20, EVENT_EXTERNAL_INTR);
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 0);
    exc = iret(SIZE_DWORD);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x2B);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00001234);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].selector, 0x43);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x00007FF0);
    TEST_ASSERT_EQ_U32(cpu.eflags, 0x00000302);
    TEST_ASSERT(cpu.seg[SEG_DS].valid);
    fixture_destroy();
}
TEST_CASE(outer_iret_after_16bit_gate_restores_ring3) {
    fixture_init(MEM_EXTENDED_BASE);
    load_ring3_idt(&cpu);
    cpu.eip = 0x00001234;

    RaisedException exc = deliver(0x22, EVENT_EXTERNAL_INTR);
    TEST_ASSERT(!exc.raised);
    exc = iret(SIZE_WORD);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x2B);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x00001234);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].selector, 0x43);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x00007FF0);
    TEST_ASSERT_EQ_U32(cpu.eflags, 0x00000202);
    fixture_destroy();
}
TEST_CASE(outer_iret_frame_outside_stack_raises_ss_0) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong = 0;

    // SS limit is 0xFFFF: the frame needs 20 bytes from ESP
    u32 esp[3] = {0xFFEC, 0xFFF0, 0xFFF4};
    bool fits[3] = {true, false, false};
    for(u8 i=0; i<3; i++) {
        set_outer_iret_frame(&cpu, SIZE_DWORD, 0x00002000, 0x2B, 0x00000002, 0x00007FF0, 0x43);
        cpu.gpr[REG_ESP] = esp[i];
        mem_write32(cpu.mem, esp[i], 0x00002000);
        mem_write32(cpu.mem, esp[i] + 4, 0x2B);
        mem_write32(cpu.mem, esp[i] + 8, 0x00000002);
        mem_write32(cpu.mem, esp[i] + 12, 0x00007FF0);
        mem_write32(cpu.mem, esp[i] + 16, 0x43);
        RaisedException exc = iret(SIZE_DWORD);
        if(fits[i] && (exc.raised || cpu_get_cpl(&cpu) != 3)) count_wrong++;
        if(!fits[i] && !is_fault(exc, EXC_SS, 0)) count_wrong++;
        if(!fits[i] && (cpu_get_cpl(&cpu) != 0 || cpu.gpr[REG_ESP] != esp[i])) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(outer_iret_null_ss_raises_gp_0) {
    fixture_init(MEM_EXTENDED_BASE);
    set_outer_iret_frame(&cpu, SIZE_DWORD, 0x00002000, 0x2B, 0x00000002, 0x00007FF0, 0x00);

    RaisedException exc = iret(SIZE_DWORD);

    // Expected
    TEST_ASSERT(is_fault(exc, EXC_GP, 0));
    TEST_ASSERT(ring0_untouched(&cpu, SIZE_DWORD));
    fixture_destroy();
}
TEST_CASE(outer_iret_bad_ss_raises_gp_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong = 0;

    // RPL=0, ring 0 data, read-only data, code, outside the GDT
    u16 ss[5] = {0x40, 0x13, 0x63, 0x2B, 0x6B};
    for(u8 i=0; i<5; i++) {
        set_outer_iret_frame(&cpu, SIZE_DWORD, 0x00002000, 0x2B, 0x00000002, 0x00007FF0, ss[i]);
        RaisedException exc = iret(SIZE_DWORD);
        if(!is_fault(exc, EXC_GP, ss[i] & 0xFFFC)) count_wrong++;
        if(!ring0_untouched(&cpu, SIZE_DWORD)) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(outer_iret_ss_not_present_raises_np_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    set_outer_iret_frame(&cpu, SIZE_DWORD, 0x00002000, 0x2B, 0x00000002, 0x00007FF0, 0x5B);

    RaisedException exc = iret(SIZE_DWORD);

    // Expected
    TEST_ASSERT(is_fault(exc, EXC_NP, 0x58));
    TEST_ASSERT(ring0_untouched(&cpu, SIZE_DWORD));
    fixture_destroy();
}
TEST_CASE(outer_iret_cs_dpl_must_equal_rpl) {
    fixture_init(MEM_EXTENDED_BASE);
    set_outer_iret_frame(&cpu, SIZE_DWORD, 0x00002000, 0x0B, 0x00000002, 0x00007FF0, 0x43);   // ring 0 code, RPL=3

    RaisedException exc = iret(SIZE_DWORD);

    // Expected
    TEST_ASSERT(is_fault(exc, EXC_GP, 0x08));
    TEST_ASSERT(ring0_untouched(&cpu, SIZE_DWORD));
    fixture_destroy();
}
TEST_CASE(outer_iret_eip_beyond_cs_limit_raises_gp_0) {
    fixture_init(MEM_EXTENDED_BASE);
    set_outer_iret_frame(&cpu, SIZE_DWORD, 0x00010000, 0x2B, 0x00000002, 0x00007FF0, 0x43);   // limit=0xFFFF

    RaisedException exc = iret(SIZE_DWORD);

    // Expected
    TEST_ASSERT(is_fault(exc, EXC_GP, 0));
    TEST_ASSERT(ring0_untouched(&cpu, SIZE_DWORD));
    fixture_destroy();
}
TEST_CASE(outer_iret_fault_keeps_data_registers) {
    fixture_init(MEM_EXTENDED_BASE);
    set_outer_iret_frame(&cpu, SIZE_DWORD, 0x00002000, 0x2B, 0x00000002, 0x00007FF0, 0x13);   // bad SS
    set_cached_data(&cpu, SEG_DS, 0x10, 0);

    RaisedException exc = iret(SIZE_DWORD);

    // Expected: nothing is invalidated when the return fails
    TEST_ASSERT(exc.raised);
    TEST_ASSERT(cpu.seg[SEG_DS].valid);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_DS].selector, 0x10);
    TEST_ASSERT_EQ_U32(cpu.eflags, 0x00000002);
    fixture_destroy();
}

TEST_MAIN_BEGIN("interrupt")
TEST_RUN(error_code_presence_matches_table_9_7);
TEST_RUN(exception_classes_match_table_9_6);
TEST_RUN(real_mode_frame_is_flags_cs_ip);
TEST_RUN(no_error_code_in_real_mode);
TEST_RUN(fault_during_int_reports_the_int);
TEST_RUN(gp_on_gp_becomes_df);
TEST_RUN(triple_fault_causes_shutdown);
TEST_RUN(esp_wrap_when_overflow_for_interrupts);
TEST_RUN(full_round_trip_int_to_iret);
TEST_RUN(reserved_bits_filtered);
TEST_RUN(faulting_iret_changes_nothing);
TEST_RUN(same_level_frame_with_and_without_error_code);
TEST_RUN(inter_level_frame_pushes_ss_esp_from_tss);
TEST_RUN(v86_frame_pushes_gs_fs_ds_es);
TEST_RUN(interrupt_gate_clears_if_trap_gate_keeps_if_both_clear_tf);
TEST_RUN(int_n_from_cpl3_into_dpl0_gate_raises_gp);
TEST_RUN(double_fault_classes_match_table_7_5);
TEST_RUN(mov_ss_inhibits_interrupts_for_one_instruction);
TEST_RUN(frame32_pushes_eflags_cs_eip);
TEST_RUN(frame32_error_code_is_on_top);
TEST_RUN(frame16_pushes_three_words);
TEST_RUN(frame16_error_code_is_one_word);
TEST_RUN(frame_error_code_needs_the_flag);
TEST_RUN(frame_on_16bit_stack_moves_only_sp);
TEST_RUN(frame_on_16bit_stack_wraps_sp);
TEST_RUN(frame_changes_only_esp);
TEST_RUN(frame_without_stack_room_raises_ss_0);
TEST_RUN(frame_without_stack_room_pushes_nothing);
TEST_RUN(inter_frame32_pushes_old_ss_esp_first);
TEST_RUN(inter_frame32_error_code_is_on_top);
TEST_RUN(inter_frame16_pushes_five_words);
TEST_RUN(inter_frame16_error_code_is_one_word);
TEST_RUN(inter_frame_old_stack_needs_the_flag);
TEST_RUN(inter_frame_changes_only_esp);
TEST_RUN(inter_frame_room_is_checked_on_new_stack);
TEST_RUN(deliver_interrupt_gate32_enters_handler);
TEST_RUN(deliver_frame_holds_interrupted_state);
TEST_RUN(deliver_trap_gate_keeps_if);
TEST_RUN(deliver_gate16_pushes_words);
TEST_RUN(deliver_error_code_is_on_top_of_frame);
TEST_RUN(deliver_sets_accessed_bit_of_handler_segment);
TEST_RUN(deliver_vector_outside_idt_limit_raises_gp);
TEST_RUN(deliver_ext_bit_follows_the_event_source);
TEST_RUN(deliver_wrong_gate_type_raises_gp);
TEST_RUN(deliver_software_int_checks_gate_dpl);
TEST_RUN(deliver_hardware_events_skip_gate_dpl);
TEST_RUN(deliver_gate_not_present_raises_np);
TEST_RUN(deliver_gate_dpl_is_checked_before_present);
TEST_RUN(deliver_null_handler_selector_raises_gp_ext);
TEST_RUN(deliver_handler_selector_outside_gdt_raises_gp);
TEST_RUN(deliver_handler_not_code_raises_gp_selector);
TEST_RUN(deliver_handler_not_present_raises_np_selector);
TEST_RUN(deliver_handler_less_privileged_raises_gp);
TEST_RUN(deliver_offset_beyond_handler_limit_raises_gp_0);
TEST_RUN(deliver_without_stack_room_raises_ss_0);
TEST_RUN(deliver_conforming_handler_keeps_cpl);
TEST_RUN(deliver_gate_selector_rpl_is_ignored);
TEST_RUN(inner_deliver_enters_handler_on_ring0_stack);
TEST_RUN(inner_deliver_frame_holds_ring3_state);
TEST_RUN(inner_deliver_error_code_is_on_top);
TEST_RUN(inner_deliver_trap_gate_keeps_if);
TEST_RUN(inner_deliver_gate16_pushes_five_words);
TEST_RUN(inner_deliver_sets_accessed_on_cs_and_ss);
TEST_RUN(inner_deliver_pushes_frame_on_supervisor_page);
TEST_RUN(inner_deliver_error_code_goes_on_supervisor_page);
TEST_RUN(inner_deliver_stack_page_not_present_raises_pf_as_supervisor);
TEST_RUN(same_level_frame_at_cpl3_is_a_user_write);
TEST_RUN(inner_deliver_software_int_needs_gate_dpl3);
TEST_RUN(inner_deliver_stack_outside_tss_raises_ts);
TEST_RUN(inner_deliver_null_ss0_raises_gp_ext);
TEST_RUN(inner_deliver_bad_ss0_raises_ts_selector);
TEST_RUN(inner_deliver_ss0_not_present_raises_ss);
TEST_RUN(inner_deliver_offset_beyond_limit_raises_gp_0);
TEST_RUN(inner_deliver_no_room_on_new_stack_raises_ss_0);
TEST_RUN(inner_deliver_from_ring0_stays_on_same_stack);
TEST_RUN(dispatch_bad_ss0_delivers_ts_on_ring3_stack);
TEST_RUN(dispatch_no_room_on_ring0_stack_restores_ring3);
TEST_RUN(dispatch_missing_gate_delivers_gp_with_idt_code);
TEST_RUN(dispatch_fault_without_gp_gate_delivers_df);
TEST_RUN(dispatch_empty_idt_shuts_down);
TEST_RUN(iret32_same_level_loads_cs_eip_eflags);
TEST_RUN(iret16_pops_three_words);
TEST_RUN(iret_after_delivery_restores_everything);
TEST_RUN(iret_after_16bit_gate_restores_everything);
TEST_RUN(iret_at_cpl0_loads_iopl_and_if);
TEST_RUN(iret_at_cpl3_keeps_iopl_and_if_without_fault);
TEST_RUN(iret_at_cpl3_with_iopl3_loads_if_only);
TEST_RUN(iret32_restores_rf);
TEST_RUN(iret16_keeps_upper_half_of_eflags);
TEST_RUN(iret_conforming_segment_keeps_cpl);
TEST_RUN(iret_unmasks_nmi);
TEST_RUN(iret_null_cs_raises_gp_0);
TEST_RUN(iret_cs_outside_gdt_raises_gp_selector);
TEST_RUN(iret_cs_not_code_raises_gp_selector);
TEST_RUN(iret_cs_not_present_raises_np_selector);
TEST_RUN(iret_cs_rpl_below_cpl_raises_gp_selector);
TEST_RUN(iret_cs_dpl_mismatch_raises_gp_selector);
TEST_RUN(iret_eip_beyond_cs_limit_raises_gp_0);
TEST_RUN(iret_frame_outside_stack_raises_ss_0);
TEST_RUN(outer_iret32_returns_to_ring3);
TEST_RUN(outer_iret16_pops_five_words);
TEST_RUN(outer_iret_loads_ss_descriptor);
TEST_RUN(outer_iret_nulls_ring0_data_registers);
TEST_RUN(outer_iret_flag_mask_uses_cpl_before_return);
TEST_RUN(outer_iret_to_conforming_segment_sets_cpl3);
TEST_RUN(outer_iret_after_delivery_restores_ring3);
TEST_RUN(outer_iret_after_16bit_gate_restores_ring3);
TEST_RUN(outer_iret_frame_outside_stack_raises_ss_0);
TEST_RUN(outer_iret_null_ss_raises_gp_0);
TEST_RUN(outer_iret_bad_ss_raises_gp_selector);
TEST_RUN(outer_iret_ss_not_present_raises_np_selector);
TEST_RUN(outer_iret_cs_dpl_must_equal_rpl);
TEST_RUN(outer_iret_eip_beyond_cs_limit_raises_gp_0);
TEST_RUN(outer_iret_fault_keeps_data_registers);
TEST_MAIN_END()
