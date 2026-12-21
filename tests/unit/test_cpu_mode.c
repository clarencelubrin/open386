/********************************************* CPU Mode Tests *********************************************
 * @file test_cpu_mode.c
 * @author Lubrin, Clarence, U.
 * @details CPU mode and privilege level tests: mode from PE and VM, CPL per mode,
 *          switching to protected mode and back, segment registers across the switch.
 */
#include "test.h"
#include "cpu/cpu.h"
#include "cpu_fixture.h"

TEST_CASE(reset_state_is_real_mode_cpl_0) {
    fixture_init(MEM_EXTENDED_BASE);
    // Expected
    TEST_ASSERT_EQ_U32(cpu_get_mode(&cpu), CPU_MODE_REAL);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 0);               // CPL=0
    TEST_ASSERT(!(cpu.cr[CREG_CR0] & CR0_PE));              // PE clear
    fixture_destroy();
}
TEST_CASE(mode_follows_pe_and_vm) {
    fixture_init(MEM_EXTENDED_BASE);
    // PE=0, VM=0
    TEST_ASSERT_EQ_U32(cpu_get_mode(&cpu), CPU_MODE_REAL);

    // PE=1, VM=0
    cpu.cr[CREG_CR0] |= CR0_PE;
    TEST_ASSERT_EQ_U32(cpu_get_mode(&cpu), CPU_MODE_PROTECTED);

    // PE=1, VM=1
    cpu.eflags |= EFLAGS_VM;
    TEST_ASSERT_EQ_U32(cpu_get_mode(&cpu), CPU_MODE_V8086);

    // PE=1, VM=0 again
    cpu.eflags &= ~EFLAGS_VM;
    TEST_ASSERT_EQ_U32(cpu_get_mode(&cpu), CPU_MODE_PROTECTED);
    fixture_destroy();
}
TEST_CASE(set_mode_sets_pe_and_vm) {
    fixture_init(MEM_EXTENDED_BASE);
    // Protected: PE set, VM clear
    cpu_set_mode(&cpu, CPU_MODE_PROTECTED);
    TEST_ASSERT_EQ_U32(cpu_get_mode(&cpu), CPU_MODE_PROTECTED);
    TEST_ASSERT(cpu.cr[CREG_CR0] & CR0_PE);
    TEST_ASSERT(!(cpu.eflags & EFLAGS_VM));

    // V86: PE set, VM set
    cpu_set_mode(&cpu, CPU_MODE_V8086);
    TEST_ASSERT_EQ_U32(cpu_get_mode(&cpu), CPU_MODE_V8086);
    TEST_ASSERT(cpu.cr[CREG_CR0] & CR0_PE);
    TEST_ASSERT(cpu.eflags & EFLAGS_VM);

    // Back to protected from V86: VM is cleared
    cpu_set_mode(&cpu, CPU_MODE_PROTECTED);
    TEST_ASSERT_EQ_U32(cpu_get_mode(&cpu), CPU_MODE_PROTECTED);

    // Real: PE clear, VM clear
    cpu_set_mode(&cpu, CPU_MODE_V8086);
    cpu_set_mode(&cpu, CPU_MODE_REAL);
    TEST_ASSERT_EQ_U32(cpu_get_mode(&cpu), CPU_MODE_REAL);
    TEST_ASSERT(!(cpu.cr[CREG_CR0] & CR0_PE));
    TEST_ASSERT(!(cpu.eflags & EFLAGS_VM));
    fixture_destroy();
}
TEST_CASE(setting_pe_enters_protected_mode_at_cpl_0) {
    fixture_init(MEM_EXTENDED_BASE);
    // Set PE the way MOV CR0 does
    cpu_write_cr0(&cpu, cpu.cr[CREG_CR0] | CR0_PE);

    // Expected
    TEST_ASSERT_EQ_U32(cpu_get_mode(&cpu), CPU_MODE_PROTECTED);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 0);               // CPL starts at 0
    fixture_destroy();
}
TEST_CASE(setting_pe_keeps_segment_registers) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values: real-mode segments
    segment_load_real_mode(&cpu, SEG_CS, 0x1000);
    segment_load_real_mode(&cpu, SEG_SS, 0x2000);
    segment_load_real_mode(&cpu, SEG_DS, 0x3000);
    cpu.seg[SEG_CS].limit = 0xFFFF;
    cpu.seg[SEG_SS].limit = 0xFFFF;
    cpu.seg[SEG_DS].limit = 0xFFFF;

    cpu_write_cr0(&cpu, cpu.cr[CREG_CR0] | CR0_PE);

    // Expected: selector, base and limit point to the same place as before
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x1000);   // CS=0x1000
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].base, 0x10000);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].limit, 0xFFFF);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].selector, 0x2000);   // SS=0x2000
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].base, 0x20000);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].limit, 0xFFFF);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_DS].selector, 0x3000);   // DS=0x3000
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_DS].base, 0x30000);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_DS].limit, 0xFFFF);
    fixture_destroy();
}
TEST_CASE(setting_pe_keeps_16bit_default_size_until_cs_is_loaded) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu_write_cr0(&cpu, cpu.cr[CREG_CR0] | CR0_PE);

    // Expected: CS still has the real-mode descriptor, the far jump after it is decoded as 16-bit
    TEST_ASSERT_EQ_U32(cpu_default_opsize(&cpu), SIZE_WORD);
    TEST_ASSERT_EQ_U32(cpu_default_addrsize(&cpu), SIZE_WORD);
    fixture_destroy();
}
TEST_CASE(cpl_is_stored_in_protected_mode) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu_write_cr0(&cpu, cpu.cr[CREG_CR0] | CR0_PE);

    // Every level is read back
    cpu_set_cpl(&cpu, 3);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);
    cpu_set_cpl(&cpu, 1);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 1);
    cpu_set_cpl(&cpu, 2);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 2);
    cpu_set_cpl(&cpu, 0);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 0);
    fixture_destroy();
}
TEST_CASE(cpl_does_not_come_from_cs_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    // Real mode: CS with the two low bits set
    segment_load_real_mode(&cpu, SEG_CS, 0x1003);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 0);               // CPL=0 in real mode

    // Set PE, CS still holds the real-mode value until the far jump
    cpu_write_cr0(&cpu, cpu.cr[CREG_CR0] | CR0_PE);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x1003);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 0);               // CPL=0, not 3
    fixture_destroy();
}
TEST_CASE(clearing_pe_returns_to_real_mode_at_cpl_0) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values: protected mode with CS holding a protected-mode selector
    cpu_write_cr0(&cpu, cpu.cr[CREG_CR0] | CR0_PE);
    cpu.seg[SEG_CS].selector = 0x0018;
    cpu.seg[SEG_CS].base = 0;
    cpu.seg[SEG_CS].limit = 0xFFFF;

    // Clear PE
    cpu_write_cr0(&cpu, cpu.cr[CREG_CR0] & ~CR0_PE);

    // Expected
    TEST_ASSERT_EQ_U32(cpu_get_mode(&cpu), CPU_MODE_REAL);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 0);               // CPL=0
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x0018);   // CS unchanged until the far jump
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].base, 0);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].limit, 0xFFFF);
    fixture_destroy();
}
TEST_CASE(real_mode_cpl_is_0_whatever_is_stored) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu_set_cpl(&cpu, 3);

    // Expected
    TEST_ASSERT_EQ_U32(cpu_get_mode(&cpu), CPU_MODE_REAL);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 0);
    fixture_destroy();
}
TEST_CASE(setting_pe_starts_at_cpl_0_whatever_was_stored) {
    fixture_init(MEM_EXTENDED_BASE);
    // A value left in the stored CPL while in real mode
    cpu_set_cpl(&cpu, 3);

    cpu_write_cr0(&cpu, cpu.cr[CREG_CR0] | CR0_PE);

    // Expected: protected mode does not pick the old value up
    TEST_ASSERT_EQ_U32(cpu_get_mode(&cpu), CPU_MODE_PROTECTED);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 0);
    fixture_destroy();
}
TEST_CASE(v86_mode_cpl_is_3_whatever_is_stored) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu_set_mode(&cpu, CPU_MODE_V8086);
    cpu_set_cpl(&cpu, 0);

    // Expected
    TEST_ASSERT_EQ_U32(cpu_get_mode(&cpu), CPU_MODE_V8086);
    TEST_ASSERT_EQ_U32(cpu_get_cpl(&cpu), 3);
    fixture_destroy();
}

TEST_MAIN_BEGIN("cpu_mode")
TEST_RUN(reset_state_is_real_mode_cpl_0);
TEST_RUN(mode_follows_pe_and_vm);
TEST_RUN(set_mode_sets_pe_and_vm);
TEST_RUN(setting_pe_enters_protected_mode_at_cpl_0);
TEST_RUN(setting_pe_keeps_segment_registers);
TEST_RUN(setting_pe_keeps_16bit_default_size_until_cs_is_loaded);
TEST_RUN(cpl_is_stored_in_protected_mode);
TEST_RUN(cpl_does_not_come_from_cs_selector);
TEST_RUN(clearing_pe_returns_to_real_mode_at_cpl_0);
TEST_RUN(real_mode_cpl_is_0_whatever_is_stored);
TEST_RUN(setting_pe_starts_at_cpl_0_whatever_was_stored);
TEST_RUN(v86_mode_cpl_is_3_whatever_is_stored);
TEST_MAIN_END()
