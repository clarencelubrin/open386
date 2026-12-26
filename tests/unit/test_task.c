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
TEST_RUN(jmp_to_tss_clears_old_busy_sets_new_busy);
TEST_RUN(call_to_tss_sets_nt_and_back_link);
TEST_RUN(iret_with_nt_returns_to_back_link_task);
TEST_RUN(jmp_to_busy_tss_raises_gp_selector);
TEST_RUN(tss_limit_below_103_raises_ts);
TEST_RUN(task_gate_on_page_fault_pushes_error_code_on_new_stack);
TEST_RUN(task_switch_sets_cr0_ts_and_flushes_tlb);
TEST_MAIN_END()
