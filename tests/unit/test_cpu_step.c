/********************************************* CPU Step Tests *********************************************
 * @file test_cpu_step.c
 * @author Lubrin, Clarence, U.
 * @details CPU step tests. Check EIP values, interrupt and exception handling. 
 *          Later will implement cycle count accuracy.
 */
#include "test.h"
#include "cpu_fixture.h"
#include "cpu/cpu.h"
#include "cpu/memaccess.h"

TEST_CASE(step_with_no_exception_pending) {
    fixture_init(MEM_EXTENDED_BASE);
    load_code(&cpu, 0x100, (u8[]){0x90}, 1);
    // Uncomment when the cycle accuracy is implemented per insn handler
    u32 cycle_count = cpu_step(&cpu);
    (void)cycle_count;  // supress unused errors for now
    // TEST_ASSERT_EQ_U32(cycle_count, 1);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x101);
    fixture_destroy();
}
TEST_CASE(increment_eip_with_the_size_of_the_instruction) {
    fixture_init(MEM_EXTENDED_BASE);
    load_code(&cpu, 0x100, (u8[]){0xB8, 0x34, 0x12}, 3);
    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x103);
    fixture_destroy();
}
TEST_CASE(raise_exception_push_ip_on_stack) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu.gpr[REG_ESP] = 0x1000;          // set esp at known value
    cpu.eflags = 0x0202;                // check later if pushed and cleared
    load_code(&cpu, 0x100, (u8[]){0xD6}, 1);

    cpu.idtr.base = 0x0;                // set ivt table base and limit
    cpu.idtr.limit = 0x3FF;
    // write ivt entry for 0x6 exception
    write_ivt_entry(&cpu, 0x0, 0x0500, 0x6);

    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x500);
    TEST_ASSERT_EQ_U32(cpu.eflags, EFLAGS_RESET_VALUE);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x0FFA);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x0FFA), 0x0100);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x0FFC), 0x0000);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x0FFE), 0x0202);
    TEST_ASSERT_EQ_U32(cpu.exc.pending, false);
    TEST_ASSERT_EQ_U32(shutdown_calls, 0);
    fixture_destroy();
}
TEST_CASE(vector_13_taken_pushed_ip_is_start_address) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu.gpr[REG_ESP] = 0x1000;          // set esp at known value
    cpu.eflags = 0x0202;                // check later if pushed and cleared
    load_code(&cpu, 0x100, (u8[]){0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x90}, 16);

    cpu.idtr.base = 0x0;                // set ivt table base and limit
    cpu.idtr.limit = 0x3FF;
    // write ivt entry for 0x0D exception
    write_ivt_entry(&cpu, 0x0, 0x0600, 0x0D);

    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x600);
    TEST_ASSERT_EQ_U32(cpu.eflags, EFLAGS_RESET_VALUE);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x0FFA);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x0FFA), 0x0100);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x0FFC), 0x0000);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x0FFE), 0x0202);
    TEST_ASSERT_EQ_U32(cpu.exc.pending, false);

    cpu.gpr[REG_ESP] = 0x1000;          // set esp at known value
    cpu.eflags = 0x0202;                // check later if pushed and cleared
    load_code(&cpu, 0x100, (u8[]){0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x90}, 16);

    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x10F);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x1000);
    TEST_ASSERT_EQ_U32(cpu.exc.pending, false);
    fixture_destroy();
}
TEST_CASE(vector_13_taken_pushed_ip_on_immediate) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu.gpr[REG_ESP] = 0x1000;          // set esp at known value
    cpu.eflags = 0x0202;                // check later if pushed and cleared
    load_code(&cpu, 0xFFFE, (u8[]){0xB8, 0x34, 0x12}, 3);

    cpu.idtr.base = 0x0;                // set ivt table base and limit
    cpu.idtr.limit = 0x3FF;
    // write ivt entry for 0x0D exception
    write_ivt_entry(&cpu, 0x0, 0x0600, 0x0D);

    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x600);
    TEST_ASSERT_EQ_U32(cpu.eflags, EFLAGS_RESET_VALUE);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x0FFA);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x0FFA), 0xFFFE);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x0FFC), 0x0000);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x0FFE), 0x0202);
    TEST_ASSERT_EQ_U32(cpu.exc.pending, false);
    fixture_destroy();
}
TEST_CASE(vector_6_raise_exception) {
   fixture_init(MEM_EXTENDED_BASE);
    cpu.gpr[REG_ESP] = 0x1000;          // set esp at known value
    cpu.eflags = 0x0202;                // check later if pushed and cleared
    load_code(&cpu, 0x0100, (u8[]){0x0F, 0x00, 0xC0}, 3);

    cpu.idtr.base = 0x0;                // set ivt table base and limit
    cpu.idtr.limit = 0x3FF;
    // write ivt entry for 0x6 exception
    write_ivt_entry(&cpu, 0x0, 0x0500, 0x6);

    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x0500);
    TEST_ASSERT_EQ_U32(cpu.eflags, EFLAGS_RESET_VALUE);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x0FFA);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x0FFA), 0x0100);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x0FFC), 0x0000);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x0FFE), 0x0202);
    TEST_ASSERT_EQ_U32(cpu.exc.pending, false);
    fixture_destroy();
}
TEST_CASE(cpu_halted_retain_eip_on_the_same_ptr) {
    fixture_init(MEM_EXTENDED_BASE);
    load_code(&cpu, 0x100, (u8[]){0x90}, 1);
    cpu.halted = true;
    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x100);
    fixture_destroy();
}
TEST_CASE(cpu_shutdown_returns_zero) {
    fixture_init(MEM_EXTENDED_BASE);
    load_code(&cpu, 0x100, (u8[]){0x90}, 1);
    cpu.shutdown = true;
    TEST_ASSERT_EQ_U32(cpu_step(&cpu), 0);
    fixture_destroy();
}
TEST_CASE(cpu_whole_step_for_mov_instruction) {
    fixture_init(MEM_EXTENDED_BASE);
    load_code(&cpu, 0x100, (u8[]){0xB8, 0x34, 0x12}, 3);
    cpu_set_reg(&cpu, REG_EAX, SIZE_DWORD, 0xAAAAAAAA);

    TEST_ASSERT_EQ_U32(cpu_step(&cpu), 1);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x103);
    TEST_ASSERT_EQ_U32(cpu_get_reg(&cpu, REG_EAX, SIZE_DWORD), 0xAAAA1234);

    load_code(&cpu, 0x100, (u8[]){0x66, 0xB8, 0x78, 0x56, 0x34, 0x12}, 6);
    cpu_set_reg(&cpu, REG_EAX, SIZE_DWORD, 0xAAAAAAAA);

    TEST_ASSERT_EQ_U32(cpu_step(&cpu), 1);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x106);
    TEST_ASSERT_EQ_U32(cpu_get_reg(&cpu, REG_EAX, SIZE_DWORD), 0x12345678);

    fixture_destroy();
}
TEST_CASE(cpu_whole_step_for_add_instruction) {
    fixture_init(MEM_EXTENDED_BASE);
    // ADD AL, BL
    load_code(&cpu, 0x100, (u8[]){0x00, 0xD8}, 2);
    cpu_set_reg(&cpu, REG_AL, SIZE_BYTE, 0xFF);
    cpu_set_reg(&cpu, REG_BL, SIZE_BYTE, 0x01);

    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu_get_reg(&cpu, REG_AL, SIZE_BYTE), 0x00);
    TEST_ASSERT(flags_get(&cpu, EFLAGS_CF));
    TEST_ASSERT(flags_get(&cpu, EFLAGS_ZF));
    TEST_ASSERT(flags_get(&cpu, EFLAGS_AF));
    TEST_ASSERT(!flags_get(&cpu, EFLAGS_OF));

    // ADD AX, BX
    cpu.eflags = EFLAGS_RESET_VALUE;
    load_code(&cpu, 0x100, (u8[]){0x01, 0xD8}, 2);
    cpu_set_reg(&cpu, REG_EAX, SIZE_WORD, 0x7FFF);
    cpu_set_reg(&cpu, REG_BL, SIZE_BYTE, 0x01);

    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu_get_reg(&cpu, REG_AL, SIZE_WORD), 0x8000);
    TEST_ASSERT(flags_get(&cpu, EFLAGS_OF));
    TEST_ASSERT(flags_get(&cpu, EFLAGS_SF));
    TEST_ASSERT(!flags_get(&cpu, EFLAGS_CF));

    // ADD AX, -1
    cpu.eflags = EFLAGS_RESET_VALUE;
    load_code(&cpu, 0x100, (u8[]){0x83, 0xC0, 0xFF}, 3);
    cpu_set_reg(&cpu, REG_EAX, SIZE_WORD, 1);

    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu_get_reg(&cpu, REG_EAX, SIZE_WORD), 0);
    TEST_ASSERT(flags_get(&cpu, EFLAGS_CF));

    // ADC AL, BL
    cpu.eflags = EFLAGS_RESET_VALUE;
    load_code(&cpu, 0x100, (u8[]){0x10, 0xD8}, 2);
    cpu_set_reg(&cpu, REG_AL, SIZE_BYTE, 0xFF);
    cpu_set_reg(&cpu, REG_BL, SIZE_BYTE, 0xFF);
    flags_set(&cpu, EFLAGS_CF, true);

    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu_get_reg(&cpu, REG_AL, SIZE_BYTE), 0xFF);
    TEST_ASSERT(flags_get(&cpu, EFLAGS_CF));
    fixture_destroy();
}
TEST_CASE(cpu_whole_step_for_sub_cmp_instruction) {
    fixture_init(MEM_EXTENDED_BASE);
    // SBB AL, BL
    load_code(&cpu, 0x100, (u8[]){0x18, 0xD8}, 2);
    cpu_set_reg(&cpu, REG_AL, SIZE_BYTE, 0x00);
    cpu_set_reg(&cpu, REG_BL, SIZE_BYTE, 0xFF);
    flags_set(&cpu, EFLAGS_CF, true);

    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x102);
    TEST_ASSERT_EQ_U32(cpu_get_reg(&cpu, REG_AL, SIZE_BYTE), 0x00);
    TEST_ASSERT(flags_get(&cpu, EFLAGS_CF));
    TEST_ASSERT(flags_get(&cpu, EFLAGS_ZF));

    // CMP AL, BL
    load_code(&cpu, 0x100, (u8[]){0x38, 0xD8}, 2);
    cpu_set_reg(&cpu, REG_AL, SIZE_BYTE, 0x01);
    cpu_set_reg(&cpu, REG_BL, SIZE_BYTE, 0x02);

    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x102);
    TEST_ASSERT_EQ_U32(cpu_get_reg(&cpu, REG_AL, SIZE_BYTE), 0x01);
    TEST_ASSERT(flags_get(&cpu, EFLAGS_CF));
    TEST_ASSERT(flags_get(&cpu, EFLAGS_SF));
    fixture_destroy();
}
TEST_CASE(cpu_whole_step_for_inc_dec_neg_instruction) {
    fixture_init(MEM_EXTENDED_BASE);
    // INC AX
    load_code(&cpu, 0x100, (u8[]){0x40}, 1);
    cpu_set_reg(&cpu, REG_EAX, SIZE_WORD, 0xFFFF);
    flags_set(&cpu, EFLAGS_CF, true);

    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x101);
    TEST_ASSERT_EQ_U32(cpu_get_reg(&cpu, REG_EAX, SIZE_WORD), 0x0);
    TEST_ASSERT(flags_get(&cpu, EFLAGS_CF));
    TEST_ASSERT(flags_get(&cpu, EFLAGS_ZF));

    // DEC AX
    load_code(&cpu, 0x100, (u8[]){0x48}, 1);
    cpu_set_reg(&cpu, REG_EAX, SIZE_WORD, 0x8000);

    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x101);
    TEST_ASSERT_EQ_U32(cpu_get_reg(&cpu, REG_EAX, SIZE_WORD), 0x7FFF);
    TEST_ASSERT(flags_get(&cpu, EFLAGS_OF));

    // NEG AL three times
    load_code(&cpu, 0x100, (u8[]){0xF6, 0xD8}, 2);
    cpu_set_reg(&cpu, REG_AL, SIZE_BYTE, 0);

    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu_get_reg(&cpu, REG_AL, SIZE_BYTE), 0x0);
    TEST_ASSERT(!flags_get(&cpu, EFLAGS_CF));

    cpu_set_reg(&cpu, REG_AL, SIZE_BYTE, 1);
    cpu.eip = 0x100;
    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu_get_reg(&cpu, REG_AL, SIZE_BYTE), 0xFF);
    TEST_ASSERT(flags_get(&cpu, EFLAGS_CF));

    cpu_set_reg(&cpu, REG_AL, SIZE_BYTE, 0x80);
    cpu.eip = 0x100;
    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu_get_reg(&cpu, REG_AL, SIZE_BYTE), 0x80);
    TEST_ASSERT(flags_get(&cpu, EFLAGS_CF));
    fixture_destroy();
}
TEST_CASE(cpu_whole_step_for_mul_instruction) {
    fixture_init(MEM_EXTENDED_BASE);
    // MUL BL
    load_code(&cpu, 0x100, (u8[]){0xF6, 0xE3}, 2);
    cpu_set_reg(&cpu, REG_AL, SIZE_BYTE, 0x10);
    cpu_set_reg(&cpu, REG_BL, SIZE_BYTE, 0x10);

    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu_get_reg(&cpu, REG_EAX, SIZE_WORD), 0x0100);
    TEST_ASSERT(flags_get(&cpu, EFLAGS_CF));
    TEST_ASSERT(flags_get(&cpu, EFLAGS_OF));

    // MUL BX
    load_code(&cpu, 0x100, (u8[]){0xF7, 0xE3}, 2);
    cpu_set_reg(&cpu, REG_EAX, SIZE_WORD, 0xFFFF);
    cpu_set_reg(&cpu, REG_EBX, SIZE_WORD, 0xFFFF);

    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu_get_reg(&cpu, REG_EDX, SIZE_WORD), 0xFFFE);
    TEST_ASSERT_EQ_U32(cpu_get_reg(&cpu, REG_EAX, SIZE_WORD), 0x0001);

    // IMUL BL
    load_code(&cpu, 0x100, (u8[]){0xF6, 0xEB}, 2);
    cpu_set_reg(&cpu, REG_AL, SIZE_BYTE, 0xFF);
    cpu_set_reg(&cpu, REG_BL, SIZE_BYTE, 0x02);

    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu_get_reg(&cpu, REG_EAX, SIZE_WORD), 0xFFFE);
    TEST_ASSERT(!flags_get(&cpu, EFLAGS_CF));
    TEST_ASSERT(!flags_get(&cpu, EFLAGS_OF));

    // IMUL BL
    cpu.eip = 0x100;
    cpu_set_reg(&cpu, REG_AL, SIZE_BYTE, 0x40);
    cpu_set_reg(&cpu, REG_BL, SIZE_BYTE, 0x02);

    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu_get_reg(&cpu, REG_EAX, SIZE_WORD), 0x0080);
    TEST_ASSERT(flags_get(&cpu, EFLAGS_CF));
    TEST_ASSERT(flags_get(&cpu, EFLAGS_OF));

    // IMUL AX, BX, -2
    load_code(&cpu, 0x100, (u8[]){0x6B, 0xC3, 0xFE}, 3);
    cpu_set_reg(&cpu, REG_EBX, SIZE_WORD, 0x03);

    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu_get_reg(&cpu, REG_EAX, SIZE_WORD), 0xFFFA);
    TEST_ASSERT(!flags_get(&cpu, EFLAGS_CF));

    fixture_destroy();
}
TEST_CASE(cpu_whole_step_for_div_instruction) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initialize the IVT table
    // Add the #DE entry to the IVT table
    cpu.idtr.limit = 0x3FF;
    write_ivt_entry(&cpu, 0x2000, 0x0670, EXC_DE);

    // DIV BL
    load_code(&cpu, 0x100, (u8[]){0xF6, 0xF3}, 2);
    cpu_set_reg(&cpu, REG_EAX, SIZE_WORD, 0x0064);
    cpu_set_reg(&cpu, REG_BL, SIZE_BYTE, 0x7);

    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu_get_reg(&cpu, REG_AL, SIZE_BYTE), 0x0E);
    TEST_ASSERT_EQ_U32(cpu_get_reg(&cpu, REG_AH, SIZE_BYTE), 0x02);

    // DIV BL
    cpu.eip = 0x100;
    cpu_set_reg(&cpu, REG_EAX, SIZE_WORD, 0xBEEF);
    cpu_set_reg(&cpu, REG_BL, SIZE_BYTE, 0x0);

    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x0670);    // eip at #DE entry
    TEST_ASSERT_EQ_U32(cpu_get_reg(&cpu, REG_EAX, SIZE_WORD), 0xBEEF);

    // DIV BL
    cpu.eip = 0x100;    // reset eip
    segment_load_real_mode(&cpu, SEG_CS, 0x0000);
    cpu_set_reg(&cpu, REG_EAX, SIZE_WORD, 0x0200);
    cpu_set_reg(&cpu, REG_BL, SIZE_BYTE, 0x1);
    
    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x670);

    // IDIV BL
    load_code(&cpu, 0x100, (u8[]){0xF6, 0xFB}, 2);
    segment_load_real_mode(&cpu, SEG_CS, 0x0000);
    cpu_set_reg(&cpu, REG_EAX, SIZE_WORD, 0xFFF9);
    cpu_set_reg(&cpu, REG_BL, SIZE_BYTE, 0x2);

    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x102);
    TEST_ASSERT_EQ_U32(cpu_get_reg(&cpu, REG_EAX, SIZE_WORD), 0xFFFD);

    // IDIV BL
    cpu.eip = 0x100;    // reset eip
    segment_load_real_mode(&cpu, SEG_CS, 0x0000);
    cpu_set_reg(&cpu, REG_EAX, SIZE_WORD, 0xFF80);
    cpu_set_reg(&cpu, REG_BL, SIZE_BYTE, 0x1);

    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x102);
    TEST_ASSERT_EQ_U32(cpu_get_reg(&cpu, REG_EAX, SIZE_WORD), 0x80);

    // IDIV BL
    cpu.eip = 0x100;    // reset eip
    segment_load_real_mode(&cpu, SEG_CS, 0x0000);
    cpu_set_reg(&cpu, REG_EAX, SIZE_WORD, 0x0080);
    cpu_set_reg(&cpu, REG_BL, SIZE_BYTE, 0x1);

    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x670);

    // IDIV EBX
    load_code(&cpu, 0x100, (u8[]){0x66, 0xF7, 0xFB}, 3);

    cpu.eip = 0x100;    // reset eip
    segment_load_real_mode(&cpu, SEG_CS, 0x0000);

    cpu_set_reg(&cpu, REG_EDX, SIZE_DWORD, 0x80000000);
    cpu_set_reg(&cpu, REG_EAX, SIZE_DWORD, 0x0);
    cpu_set_reg(&cpu, REG_EBX, SIZE_DWORD, 0xFFFFFFFF);

    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x670);

    fixture_destroy();
}
TEST_MAIN_BEGIN("cpu step")
TEST_RUN(step_with_no_exception_pending);
TEST_RUN(increment_eip_with_the_size_of_the_instruction);
TEST_RUN(raise_exception_push_ip_on_stack);
TEST_RUN(vector_13_taken_pushed_ip_is_start_address);
TEST_RUN(vector_13_taken_pushed_ip_on_immediate);
TEST_RUN(vector_6_raise_exception);
TEST_RUN(cpu_halted_retain_eip_on_the_same_ptr);
TEST_RUN(cpu_shutdown_returns_zero);
TEST_RUN(cpu_whole_step_for_mov_instruction);
TEST_RUN(cpu_whole_step_for_add_instruction);
TEST_RUN(cpu_whole_step_for_sub_cmp_instruction);
TEST_RUN(cpu_whole_step_for_mul_instruction);
TEST_RUN(cpu_whole_step_for_div_instruction);
TEST_RUN(cpu_whole_step_for_inc_dec_neg_instruction);
TEST_MAIN_END()
