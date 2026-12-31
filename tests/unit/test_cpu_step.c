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
/* Decode cache: an instruction decoded once is run again from the cache while its bytes stay the same */
TEST_CASE(loop_runs_the_same_instructions_again) {
    fixture_init(MEM_EXTENDED_BASE);
    // 0100: inc ax    0101: jmp 0100
    load_code(&cpu, 0x100, (u8[]){0x40, 0xEB, 0xFD}, 3);
    for(u8 i=0; i<20; i++)
        cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], 10);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x100);
    fixture_destroy();
}
TEST_CASE(memory_operand_follows_the_register_on_each_run) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 data[4] = {0x11, 0x22, 0x33, 0x44};
    for(u8 i=0; i<4; i++) mem_write8(cpu.mem, 0x200 + i, data[i]);
    // 0100: mov al, [bx]    0102: inc bx    0103: jmp 0100
    load_code(&cpu, 0x100, (u8[]){0x8A, 0x07, 0x43, 0xEB, 0xFB}, 5);
    cpu.gpr[REG_EBX] = 0x200;

    u8 count_wrong = 0;
    for(u8 i=0; i<4; i++) {
        cpu_step(&cpu);     // mov
        if((cpu.gpr[REG_EAX] & 0xFF) != data[i]) count_wrong++;
        cpu_step(&cpu);     // inc
        cpu_step(&cpu);     // jmp
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(rewritten_code_is_decoded_again) {
    fixture_init(MEM_EXTENDED_BASE);
    // mov al, 11h
    load_code(&cpu, 0x100, (u8[]){0xB0, 0x11}, 2);
    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], 0x0011);

    // another opcode at the same address: mov ah, 22h
    load_code(&cpu, 0x100, (u8[]){0xB4, 0x22}, 2);
    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], 0x2211);

    // only the immediate changes: mov ah, 33h
    load_code(&cpu, 0x100, (u8[]){0xB4, 0x33}, 2);
    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], 0x3311);

    // a shorter instruction: nop, the old immediate is still behind it
    load_code(&cpu, 0x100, (u8[]){0x90}, 1);
    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], 0x3311);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x101);
    fixture_destroy();
}
TEST_CASE(same_bytes_decode_by_the_default_size_of_cs) {
    fixture_init(MEM_EXTENDED_BASE);
    // 16-bit: mov ax, 1234h and two more bytes.   32-bit: mov eax, 56781234h
    load_code(&cpu, 0x100, (u8[]){0xB8, 0x34, 0x12, 0x78, 0x56}, 5);
    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], 0x1234);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x103);

    // the same address through a 32-bit code segment
    cpu_set_mode(&cpu, CPU_MODE_PROTECTED);
    cpu_set_cpl(&cpu, 0);
    cpu.seg[SEG_CS].type = 0xB;
    cpu.seg[SEG_CS].db = true;
    cpu.eip = 0x100;
    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], 0x56781234);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x105);

    // and back to 16-bit
    cpu.seg[SEG_CS].db = false;
    cpu.gpr[REG_EAX] = 0;
    cpu.eip = 0x100;
    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], 0x1234);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x103);
    fixture_destroy();
}
TEST_CASE(repeated_string_instruction_returns_to_its_own_start) {
    fixture_init(MEM_EXTENDED_BASE);
    segment_load_real_mode(&cpu, SEG_ES, 0);
    // rep stosb
    load_code(&cpu, 0x100, (u8[]){0xF3, 0xAA}, 2);
    cpu.gpr[REG_EAX] = 0x5A;
    cpu.gpr[REG_ECX] = 4;
    cpu.gpr[REG_EDI] = 0x300;
    for(u8 i=0; i<4; i++)
        cpu_step(&cpu);

    u8 count_wrong = 0;
    for(u8 i=0; i<4; i++)
        if(mem_read8(cpu.mem, 0x300 + i) != 0x5A) count_wrong++;
    if(mem_read8(cpu.mem, 0x304) != 0x00) count_wrong++;
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ECX], 0);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x102);
    fixture_destroy();
}
TEST_CASE(fault_in_an_instruction_run_before_pushes_its_start) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu.gpr[REG_ESP] = 0x1000;
    cpu.idtr.base = 0x0;
    cpu.idtr.limit = 0x3FF;
    write_ivt_entry(&cpu, 0x0, 0x0500, 0x0);
    // div bl
    load_code(&cpu, 0x100, (u8[]){0xF6, 0xF3}, 2);
    cpu.gpr[REG_EAX] = 0x0010;
    cpu.gpr[REG_EBX] = 0x02;
    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], 0x0008);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x102);

    // the same instruction again, this time dividing by zero
    cpu.eip = 0x100;
    cpu.gpr[REG_EBX] = 0x00;
    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x500);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x0FFA);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x0FFA), 0x0100);
    fixture_destroy();
}
TEST_CASE(instruction_in_the_last_bytes_of_the_segment_runs) {
    fixture_init(MEM_EXTENDED_BASE);
    // mov al, 77h in the last two bytes below the limit, where no 15 bytes can be read ahead
    load_code(&cpu, 0xFFFE, (u8[]){0xB0, 0x77}, 2);
    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], 0x77);

    // and again with another immediate
    load_code(&cpu, 0xFFFE, (u8[]){0xB0, 0x78}, 2);
    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], 0x78);
    fixture_destroy();
}
TEST_CASE(instruction_running_past_the_limit_raises_gp) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu.gpr[REG_ESP] = 0x1000;
    cpu.idtr.base = 0x0;
    cpu.idtr.limit = 0x3FF;
    write_ivt_entry(&cpu, 0x0, 0x0600, 0x0D);
    // mov al, imm8 with the immediate one byte past the limit
    load_code(&cpu, 0xFFFF, (u8[]){0xB0}, 1);
    cpu_step(&cpu);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x600);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x0FFA), 0xFFFF);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], 0);
    fixture_destroy();
}
TEST_CASE(flags_stay_lazy_over_an_instruction_that_ignores_them) {
    fixture_init(MEM_EXTENDED_BASE);
    // 0100: add al, 1    0102: mov bl, al
    load_code(&cpu, 0x100, (u8[]){0x04, 0x01, 0x88, 0xC3}, 4);
    cpu.gpr[REG_EAX] = 0xFF;
    cpu_step(&cpu);
    cpu_step(&cpu);
    // nothing has asked for the flags of the add yet
    TEST_ASSERT(cpu.lazy.op != FLAGOP_NONE);
    // and they are right once something does
    u32 eflags = cpu_get_eflags(&cpu);
    TEST_ASSERT(eflags & EFLAGS_ZF);
    TEST_ASSERT(eflags & EFLAGS_CF);
    TEST_ASSERT(!(eflags & EFLAGS_SF));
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
TEST_RUN(loop_runs_the_same_instructions_again);
TEST_RUN(memory_operand_follows_the_register_on_each_run);
TEST_RUN(rewritten_code_is_decoded_again);
TEST_RUN(same_bytes_decode_by_the_default_size_of_cs);
TEST_RUN(repeated_string_instruction_returns_to_its_own_start);
TEST_RUN(fault_in_an_instruction_run_before_pushes_its_start);
TEST_RUN(instruction_in_the_last_bytes_of_the_segment_runs);
TEST_RUN(instruction_running_past_the_limit_raises_gp);
TEST_RUN(flags_stay_lazy_over_an_instruction_that_ignores_them);
TEST_MAIN_END()
