/********************************************* Task Switch Tests *********************************************
 * @file test_task.c
 * @author Lubrin, Clarence, U.
 * @details Task-switch tests: TSS offsets, privileged stack pointers, switch steps, busy bit,
 *          busy/NT/back-link per source, #TS.
 *          Mirrors the ICS-OS usage: `jmp TSS:0`, task gates for IRQ0 and #PF, manual busy-bit reset.
 */
#include "test.h"
#include "cpu/cpu.h"
#include "cpu/task.h"
#include "cpu_fixture.h"

/* arguments and results of task_get_privileged_stack */
typedef struct {
    u8 privilege;
    u16 ss;
    u32 esp;
} StackArgs;
/* wrapper function for task_get_privileged_stack used for exception_wrapper func arg */
static void privileged_stack_wrapper(CPU *cpu, void *_args) {
    StackArgs *args = (StackArgs*) _args;
    task_get_privileged_stack(cpu, args->privilege, &args->ss, &args->esp);
}
/* point TR to a busy 32-bit TSS at 0x7000 with three different stack pointer pairs */
static void load_tss32(CPU *cpu, u32 limit) {
    cpu->tr.selector = 0x28;
    cpu->tr.base = 0x7000;
    cpu->tr.limit = limit;
    cpu->tr.type = DESC_SYS_TSS32_BUSY;
    cpu->tr.valid = true;
    mem_write32(cpu->mem, 0x7000 + 4,  0x00090000);     // ESP0
    mem_write32(cpu->mem, 0x7000 + 8,  0xFFFF0010);     // SS0, reserved half is all ones
    mem_write32(cpu->mem, 0x7000 + 12, 0x00091000);     // ESP1
    mem_write32(cpu->mem, 0x7000 + 16, 0xFFFF0019);     // SS1
    mem_write32(cpu->mem, 0x7000 + 20, 0x00092000);     // ESP2
    mem_write32(cpu->mem, 0x7000 + 24, 0xFFFF0022);     // SS2
}
/* point TR to a busy 16-bit TSS at 0x7800 with three different stack pointer pairs */
static void load_tss16(CPU *cpu, u32 limit) {
    cpu->tr.selector = 0x30;
    cpu->tr.base = 0x7800;
    cpu->tr.limit = limit;
    cpu->tr.type = DESC_SYS_TSS16_BUSY;
    cpu->tr.valid = true;
    mem_write16(cpu->mem, 0x7800 + 0,  0xAAAA);     // back link
    mem_write16(cpu->mem, 0x7800 + 2,  0x9000);     // SP0
    mem_write16(cpu->mem, 0x7800 + 4,  0x0010);     // SS0
    mem_write16(cpu->mem, 0x7800 + 6,  0x9100);     // SP1
    mem_write16(cpu->mem, 0x7800 + 8,  0x0019);     // SS1
    mem_write16(cpu->mem, 0x7800 + 10, 0x9200);     // SP2
    mem_write16(cpu->mem, 0x7800 + 12, 0x0022);     // SS2
    mem_write16(cpu->mem, 0x7800 + 14, 0xBBBB);     // IP
}
/* arguments and result of task_io_permitted */
typedef struct {
    u16 port;
    u8 size;
    bool permitted;
} IoArgs;
/* wrapper function for task_io_permitted used for exception_wrapper func arg */
static void io_permitted_wrapper(CPU *cpu, void *_args) {
    IoArgs *args = (IoArgs*) _args;
    args->permitted = task_io_permitted(cpu, args->port, args->size);
}
/* true when the bit map allows the access and nothing was raised */
static bool io_permitted(u16 port, u8 size) {
    IoArgs args = {.port=port, .size=size, .permitted=false};
    RaisedException exc = exception_wrapper(io_permitted_wrapper, (void *) &args);
    return !exc.raised && args.permitted;
}
/* point TR to a busy 32-bit TSS at 0x7000 whose bit map starts at map_base and is all clear */
static void load_io_tss(CPU *cpu, u16 map_base, u32 limit) {
    cpu->tr.selector = 0x28;
    cpu->tr.base = 0x7000;
    cpu->tr.limit = limit;
    cpu->tr.type = DESC_SYS_TSS32_BUSY;
    cpu->tr.valid = true;
    for(u32 i=0; i<0x2100; i++) mem_write8(cpu->mem, 0x7000 + i, 0x00);
    mem_write16(cpu->mem, 0x7000 + 102, map_base);
}
/* set the bit of one port in the bit map that starts at map_base */
static void deny_port(CPU *cpu, u16 map_base, u16 port) {
    u32 addr = 0x7000 + map_base + port / 8;
    mem_write8(cpu->mem, addr, mem_read8(cpu->mem, addr) | (1 << (port % 8)));
}
TEST_CASE(tss32_struct_offsets_match_figure_7_1) {
    /* Pure layout check: available already in M0 since the struct is declared. */
    TEST_ASSERT_EQ_U32(offsetof(TSS32, cr3), TSS32_CR3);
    TEST_ASSERT_EQ_U32(offsetof(TSS32, eip), TSS32_EIP);
    TEST_ASSERT_EQ_U32(offsetof(TSS32, eflags), TSS32_EFLAGS);
    TEST_ASSERT_EQ_U32(offsetof(TSS32, es), TSS32_ES);
    TEST_ASSERT_EQ_U32(offsetof(TSS32, ldt), TSS32_LDT);
    TEST_ASSERT_EQ_U32(offsetof(TSS32, iomap_base), TSS32_IOMAP_BASE);
    TEST_ASSERT_EQ_U32(sizeof(TSS32), TSS32_SIZE);
    TEST_ASSERT_EQ_U32(sizeof(TSS16), TSS16_SIZE);
}
TEST_CASE(privileged_stack_tss32_level0) {
    fixture_init(MEM_EXTENDED_BASE);
    StackArgs args = {.privilege=0};
    load_tss32(&cpu, 0x67);

    RaisedException exc = exception_wrapper(privileged_stack_wrapper, (void *) &args);

    // Expected: SS is 16 bits, the reserved half of its slot is not part of it
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(args.esp, 0x00090000);       // ESP0
    TEST_ASSERT_EQ_U32(args.ss, 0x0010);            // SS0
    fixture_destroy();
}
TEST_CASE(privileged_stack_tss32_level1_and_level2) {
    fixture_init(MEM_EXTENDED_BASE);
    StackArgs args = {.privilege=1};
    load_tss32(&cpu, 0x67);

    RaisedException exc = exception_wrapper(privileged_stack_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(args.esp, 0x00091000);       // ESP1
    TEST_ASSERT_EQ_U32(args.ss, 0x0019);            // SS1

    args.privilege = 2;
    exc = exception_wrapper(privileged_stack_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(args.esp, 0x00092000);       // ESP2
    TEST_ASSERT_EQ_U32(args.ss, 0x0022);            // SS2
    fixture_destroy();
}
TEST_CASE(privileged_stack_tss16_all_levels) {
    fixture_init(MEM_EXTENDED_BASE);
    StackArgs args;
    u8 count_wrong = 0;
    load_tss16(&cpu, 0x2B);

    // Expected: SP and SS of each level, the upper half of ESP is zero
    u32 expected_sp[3] = {0x9000, 0x9100, 0x9200};
    u16 expected_ss[3] = {0x0010, 0x0019, 0x0022};
    for(u8 level=0; level<3; level++) {
        args.privilege = level;
        args.esp = 0xFFFFFFFF;
        args.ss = 0xFFFF;
        RaisedException exc = exception_wrapper(privileged_stack_wrapper, (void *) &args);
        if(exc.raised) count_wrong++;
        if(args.esp != expected_sp[level]) count_wrong++;
        if(args.ss != expected_ss[level]) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(privileged_stack_tss32_limit_ends_on_ss_field) {
    fixture_init(MEM_EXTENDED_BASE);
    StackArgs args = {.privilege=0};

    // TSS limit 0x09: the last byte of SS0 is the last byte of the TSS
    load_tss32(&cpu, 0x09);
    RaisedException exc = exception_wrapper(privileged_stack_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(args.esp, 0x00090000);
    TEST_ASSERT_EQ_U32(args.ss, 0x0010);

    // TSS limit 0x08: one byte short
    load_tss32(&cpu, 0x08);
    exc = exception_wrapper(privileged_stack_wrapper, (void *) &args);

    // Expected: #TS with the TR selector
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_TS);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x28);
    fixture_destroy();
}
TEST_CASE(privileged_stack_tss32_limit_per_level) {
    fixture_init(MEM_EXTENDED_BASE);
    StackArgs args;
    u8 count_wrong = 0;

    // The SS field of level n ends on offset 9 + 8n
    for(u8 level=0; level<3; level++) {
        args.privilege = level;
        load_tss32(&cpu, 9 + 8*level);
        RaisedException exc = exception_wrapper(privileged_stack_wrapper, (void *) &args);
        if(exc.raised) count_wrong++;

        load_tss32(&cpu, 8 + 8*level);
        exc = exception_wrapper(privileged_stack_wrapper, (void *) &args);
        if(!exc.raised) count_wrong++;
        if(exc.vector != EXC_TS) count_wrong++;
        if(exc.error_code != 0x28) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(privileged_stack_tss16_limit_per_level) {
    fixture_init(MEM_EXTENDED_BASE);
    StackArgs args;
    u8 count_wrong = 0;

    // The SS field of level n ends on offset 5 + 4n
    for(u8 level=0; level<3; level++) {
        args.privilege = level;
        load_tss16(&cpu, 5 + 4*level);
        RaisedException exc = exception_wrapper(privileged_stack_wrapper, (void *) &args);
        if(exc.raised) count_wrong++;

        load_tss16(&cpu, 4 + 4*level);
        exc = exception_wrapper(privileged_stack_wrapper, (void *) &args);
        if(!exc.raised) count_wrong++;
        if(exc.vector != EXC_TS) count_wrong++;
        if(exc.error_code != 0x30) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(privileged_stack_error_code_drops_rpl_bits) {
    fixture_init(MEM_EXTENDED_BASE);
    StackArgs args = {.privilege=0};
    load_tss32(&cpu, 0x03);
    cpu.tr.selector = 0x2B;     // index 5 with RPL=3

    RaisedException exc = exception_wrapper(privileged_stack_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_TS);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x28);
    fixture_destroy();
}
TEST_CASE(privileged_stack_no_tss_loaded_raises_ts) {
    fixture_init(MEM_EXTENDED_BASE);
    StackArgs args = {.privilege=0};
    load_tss32(&cpu, 0x67);
    cpu.tr.valid = false;

    RaisedException exc = exception_wrapper(privileged_stack_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_TS);
    fixture_destroy();
}
TEST_CASE(privileged_stack_changes_no_cpu_state) {
    fixture_init(MEM_EXTENDED_BASE);
    StackArgs args = {.privilege=0};
    load_tss32(&cpu, 0x67);

    // Initial values
    cpu.seg[SEG_SS].selector = 0x23;
    cpu.gpr[REG_ESP] = 0x00001234;
    cpu_set_cpl(&cpu, 3);

    RaisedException exc = exception_wrapper(privileged_stack_wrapper, (void *) &args);

    // Expected: the function only reads, the caller does the switch
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].selector, 0x23);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x00001234);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x7000 + 4), 0x00090000);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x7000 + 8), 0xFFFF0010);
    fixture_destroy();
}
TEST_CASE(io_map_clear_bits_permit_ports) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong = 0;
    load_io_tss(&cpu, 0x68, 0x87);      // 32 map bytes, ports 0 to 255

    for(u16 port=0; port<256; port++)
        if(!io_permitted(port, 1)) count_wrong++;
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(io_map_set_bit_denies_only_that_port) {
    fixture_init(MEM_EXTENDED_BASE);
    load_io_tss(&cpu, 0x68, 0x87);

    // Initial values: port 41 is bit 1 of the sixth map byte
    mem_write8(cpu.mem, 0x7000 + 0x68 + 5, 0x02);

    // Expected
    TEST_ASSERT(!io_permitted(41, 1));
    TEST_ASSERT(io_permitted(40, 1));
    TEST_ASSERT(io_permitted(42, 1));
    fixture_destroy();
}
TEST_CASE(io_map_every_port_of_the_access_is_checked) {
    fixture_init(MEM_EXTENDED_BASE);
    load_io_tss(&cpu, 0x68, 0x87);
    deny_port(&cpu, 0x68, 43);

    // Expected: a word covers two ports, a dword covers four
    TEST_ASSERT(io_permitted(41, 2));       // ports 41-42
    TEST_ASSERT(!io_permitted(42, 2));      // ports 42-43
    TEST_ASSERT(!io_permitted(43, 2));      // ports 43-44
    TEST_ASSERT(io_permitted(44, 2));       // ports 44-45
    TEST_ASSERT(!io_permitted(40, 4));      // ports 40-43
    TEST_ASSERT(!io_permitted(43, 4));      // ports 43-46
    TEST_ASSERT(io_permitted(44, 4));       // ports 44-47
    fixture_destroy();
}
TEST_CASE(io_map_access_straddles_two_map_bytes) {
    fixture_init(MEM_EXTENDED_BASE);

    // Port 8 denied: bit 0 of the second map byte
    load_io_tss(&cpu, 0x68, 0x87);
    deny_port(&cpu, 0x68, 8);
    TEST_ASSERT(io_permitted(7, 1));
    TEST_ASSERT(!io_permitted(7, 2));       // ports 7-8
    TEST_ASSERT(!io_permitted(6, 4));       // ports 6-9

    // Port 6 denied: ports 7-8 do not touch it
    load_io_tss(&cpu, 0x68, 0x87);
    deny_port(&cpu, 0x68, 6);
    TEST_ASSERT(io_permitted(7, 2));
    fixture_destroy();
}
TEST_CASE(io_map_base_is_read_from_the_tss) {
    fixture_init(MEM_EXTENDED_BASE);
    load_io_tss(&cpu, 0x80, 0x9F);          // the map starts at offset 0x80

    // Initial values: port 0 denied in the real map, other bytes before it are set too
    mem_write8(cpu.mem, 0x7000 + 0x80, 0x01);
    mem_write8(cpu.mem, 0x7000 + 0x68, 0xFE);

    // Expected
    TEST_ASSERT(!io_permitted(0, 1));
    TEST_ASSERT(io_permitted(1, 1));
    TEST_ASSERT(io_permitted(7, 1));
    fixture_destroy();
}
TEST_CASE(io_map_ports_beyond_the_tss_limit_are_denied) {
    fixture_init(MEM_EXTENDED_BASE);
    load_io_tss(&cpu, 0x68, 0x87);          // the last map byte is the last byte of the TSS

    // Expected
    TEST_ASSERT(io_permitted(255, 1));
    TEST_ASSERT(!io_permitted(256, 1));
    TEST_ASSERT(!io_permitted(255, 2));     // second port is outside
    TEST_ASSERT(!io_permitted(0x3F8, 1));
    fixture_destroy();
}
TEST_CASE(io_map_high_port_numbers) {
    fixture_init(MEM_EXTENDED_BASE);
    load_io_tss(&cpu, 0x68, 0x2067);        // full map, ports 0 to 0xFFFF
    deny_port(&cpu, 0x68, 0x3F8);
    deny_port(&cpu, 0x68, 0xFFFF);

    // Expected
    TEST_ASSERT(!io_permitted(0x3F8, 1));
    TEST_ASSERT(io_permitted(0x3F9, 1));
    TEST_ASSERT(io_permitted(0x2F8, 1));
    TEST_ASSERT(!io_permitted(0xFFFF, 1));
    TEST_ASSERT(io_permitted(0xFFFE, 1));
    TEST_ASSERT(!io_permitted(0xFFFE, 2));
    fixture_destroy();
}
TEST_CASE(io_map_base_at_or_beyond_limit_denies_all) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong = 0;

    u16 map_base[3] = {0x87, 0x88, 0xFFFF};
    for(u8 i=0; i<3; i++) {
        load_io_tss(&cpu, map_base[i], 0x87);
        if(io_permitted(0, 1)) count_wrong++;
        if(io_permitted(0x60, 1)) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(io_map_base_field_outside_limit_denies_all) {
    fixture_init(MEM_EXTENDED_BASE);
    load_io_tss(&cpu, 0x20, 0x66);          // the map base field ends on offset 0x67

    // Expected
    TEST_ASSERT(!io_permitted(0, 1));
    TEST_ASSERT(!io_permitted(0x60, 1));
    fixture_destroy();
}
TEST_CASE(io_map_tss16_denies_all) {
    fixture_init(MEM_EXTENDED_BASE);
    load_io_tss(&cpu, 0x68, 0x87);
    cpu.tr.type = DESC_SYS_TSS16_BUSY;

    // Expected
    TEST_ASSERT(!io_permitted(0, 1));
    TEST_ASSERT(!io_permitted(0x60, 1));
    fixture_destroy();
}
TEST_CASE(io_map_no_tss_loaded_denies_all) {
    fixture_init(MEM_EXTENDED_BASE);
    load_io_tss(&cpu, 0x68, 0x87);
    cpu.tr.valid = false;

    // Expected
    TEST_ASSERT(!io_permitted(0, 1));
    TEST_ASSERT(!io_permitted(0x60, 1));
    fixture_destroy();
}
TEST_CASE(io_map_denied_access_raises_nothing) {
    fixture_init(MEM_EXTENDED_BASE);
    IoArgs args = {.port=0x60, .size=1, .permitted=true};
    u8 count_wrong = 0;

    // Denied by a set bit
    load_io_tss(&cpu, 0x68, 0x87);
    deny_port(&cpu, 0x68, 0x60);
    RaisedException exc = exception_wrapper(io_permitted_wrapper, (void *) &args);
    if(exc.raised) count_wrong++;

    // No map at all
    load_io_tss(&cpu, 0x88, 0x87);
    exc = exception_wrapper(io_permitted_wrapper, (void *) &args);
    if(exc.raised) count_wrong++;

    // 16-bit TSS
    cpu.tr.type = DESC_SYS_TSS16_BUSY;
    exc = exception_wrapper(io_permitted_wrapper, (void *) &args);
    if(exc.raised) count_wrong++;

    // Expected: the caller decides what a denied access raises
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(jmp_to_tss_clears_old_busy_sets_new_busy) {
    TEST_SKIP(M3);
}
TEST_CASE(call_to_tss_sets_nt_and_back_link) {
    TEST_SKIP(M3);
}
TEST_CASE(iret_with_nt_returns_to_back_link_task) {
    TEST_SKIP(M3);
}
TEST_CASE(jmp_to_busy_tss_raises_gp_selector) {
    TEST_SKIP(M3);
}
TEST_CASE(tss_limit_below_103_raises_ts) {
    TEST_SKIP(M3);
}
TEST_CASE(task_gate_on_page_fault_pushes_error_code_on_new_stack) {
    TEST_SKIP(M3);
}
TEST_CASE(task_switch_sets_cr0_ts_and_flushes_tlb) {
    TEST_SKIP(M3);
}

TEST_MAIN_BEGIN("task")
TEST_RUN(tss32_struct_offsets_match_figure_7_1);
TEST_RUN(privileged_stack_tss32_level0);
TEST_RUN(privileged_stack_tss32_level1_and_level2);
TEST_RUN(privileged_stack_tss16_all_levels);
TEST_RUN(privileged_stack_tss32_limit_ends_on_ss_field);
TEST_RUN(privileged_stack_tss32_limit_per_level);
TEST_RUN(privileged_stack_tss16_limit_per_level);
TEST_RUN(privileged_stack_error_code_drops_rpl_bits);
TEST_RUN(privileged_stack_no_tss_loaded_raises_ts);
TEST_RUN(privileged_stack_changes_no_cpu_state);
TEST_RUN(io_map_clear_bits_permit_ports);
TEST_RUN(io_map_set_bit_denies_only_that_port);
TEST_RUN(io_map_every_port_of_the_access_is_checked);
TEST_RUN(io_map_access_straddles_two_map_bytes);
TEST_RUN(io_map_base_is_read_from_the_tss);
TEST_RUN(io_map_ports_beyond_the_tss_limit_are_denied);
TEST_RUN(io_map_high_port_numbers);
TEST_RUN(io_map_base_at_or_beyond_limit_denies_all);
TEST_RUN(io_map_base_field_outside_limit_denies_all);
TEST_RUN(io_map_tss16_denies_all);
TEST_RUN(io_map_no_tss_loaded_denies_all);
TEST_RUN(io_map_denied_access_raises_nothing);
TEST_RUN(jmp_to_tss_clears_old_busy_sets_new_busy);
TEST_RUN(call_to_tss_sets_nt_and_back_link);
TEST_RUN(iret_with_nt_returns_to_back_link_task);
TEST_RUN(jmp_to_busy_tss_raises_gp_selector);
TEST_RUN(tss_limit_below_103_raises_ts);
TEST_RUN(task_gate_on_page_fault_pushes_error_code_on_new_stack);
TEST_RUN(task_switch_sets_cr0_ts_and_flushes_tlb);
TEST_MAIN_END()
