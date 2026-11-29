/********************************************* Interrupt Tests *********************************************
 * @file test_interrupt.c
 * @author Lubrin, Clarence, U.
 * @details Interrupt/exception tests keyed to [i386 Table 9-6 p.172] (fault/trap/abort and return address),
 *          [i386 Table 9-7 p.173] (error-code presence), [i386 Fig 9-5 p.159] (frame layouts), [i386 Fig 9-7 p.161],
 *          [i386 §9.6.1.3 p.160] (TF/IF handling), [SDM 3A Table 7-5 p.3385] (double-fault classes).
 */
#include "test.h"
#include "cpu/cpu.h"
#include "cpu/memaccess.h"
#include "cpu_fixture.h"

static void write_ivt_entry(CPU *cpu, u32 segment, u32 offset, u8 vector) {
    u32 entry_address = cpu->idtr.base + vector * 4;
    mem_write16(cpu->mem, entry_address,     offset);   // write to offset first
    mem_write16(cpu->mem, entry_address+2,   segment);  // then write to segment
}

/* wrapper function for cpu_iret used for exception_wrapper func arg */
static void cpu_iret_wrapper(CPU *cpu, void *_args) {
    u8 *opsize = (u8*) _args;
    cpu_iret(cpu, *opsize);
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
TEST_MAIN_END()
