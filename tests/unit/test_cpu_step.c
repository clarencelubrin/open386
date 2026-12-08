/********************************************* CPU Step Tests *********************************************
 * @file test_cpu_step.c
 * @author Lubrin, Clarence, U.
 * @details CPU step tests. Check EIP values, interrupt and exception handling. 
 *          Later will implement cycle count accuracy.
 */
#include "test.h"
#include "cpu/cpu.h"
#include "cpu_fixture.h"

TEST_CASE(step_with_no_exception_pending) {
    fixture_init(MEM_EXTENDED_BASE);
    load_code(&cpu, 0x100, (u8[]){0x12}, 1);
    cpu_step(&cpu);
    fixture_destroy();
}
TEST_CASE(increment_eip_with_the_size_of_the_instruction) {
    TEST_SKIP(M1);
}
TEST_CASE(raise_exception_push_ip_on_stack) {
    TEST_SKIP(M1);
}
TEST_CASE(vector_13_taken_pushed_ip_is_start_address) {
    TEST_SKIP(M1);
}
TEST_CASE(vector_13_taken_pushed_ip_on_immediate) {
    TEST_SKIP(M1);
}
TEST_CASE(vector_6_raise_exception) {
    TEST_SKIP(M1);
}
TEST_CASE(cpu_halted_retain_eip_on_the_same_ptr) {
    TEST_SKIP(M1);
}
TEST_CASE(cpu_shutdown_returns_zero) {
    TEST_SKIP(M1);
}

TEST_MAIN_BEGIN("paging")
TEST_RUN(step_with_no_exception_pending);
TEST_RUN(increment_eip_with_the_size_of_the_instruction);
TEST_RUN(raise_exception_push_ip_on_stack);
TEST_RUN(vector_13_taken_pushed_ip_is_start_address);
TEST_RUN(vector_13_taken_pushed_ip_on_immediate);
TEST_RUN(vector_6_raise_exception);
TEST_RUN(cpu_halted_retain_eip_on_the_same_ptr);
TEST_RUN(cpu_shutdown_returns_zero);
TEST_MAIN_END()
