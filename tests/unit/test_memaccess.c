/********************************************* Memory Access Test *********************************************
 * @file test_memaccess.c
 * @author Lubrin, Clarence, U.
 * @details Memory access tests: stack push/pop and wrap on 16-bit and 32-bit stacks, segment limit checks,
 *          1 MiB wrap with A20 off.
 */
#include "test.h"
#include "cpu/cpu.h"
#include "cpu/memaccess.h"
#include "mem/memory.h"
#include "cpu_fixture.h"

/* Helper functions and type definitions */

/* Arguments for memory access functions */
typedef struct {
    u32 value;
    u32 result;
    u8 size;
} MemAccessArgs;
/* wrapper function for cpu_push used for exception_wrapper func arg */
static void cpu_push_wrapper(CPU *cpu, void *_args) {
    MemAccessArgs *args = (MemAccessArgs *) _args;
    cpu_push(cpu, args->value, args->size);
}
/* wrapper function for cpu_read used for exception_wrapper func arg */
static void mem_read_wrapper(CPU *cpu, void *_args) {
    MemAccessArgs *args = (MemAccessArgs *) _args;
    cpu_read(cpu, SEG_DS, args->value, args->size);
}
/* wrapper function for cpu_stack_peek used for exception_wrapper func arg */
static void cpu_stack_peek_wrapper(CPU *cpu, void *_args) {
    MemAccessArgs *args = (MemAccessArgs *) _args;
    args->result = cpu_stack_peek(cpu, args->value, args->size);
}
/* arguments of one access through a segment register */
typedef struct {
    u8 seg;
    u8 access;
} SegAccessArgs;
/* wrapper function for cpu_logical_to_linear used for exception_wrapper func arg */
static void segment_access_wrapper(CPU *cpu, void *_args) {
    SegAccessArgs *args = (SegAccessArgs *) _args;
    cpu_logical_to_linear(cpu, args->seg, 0x1000, SIZE_BYTE, args->access);
}
/* enter protected mode and give a segment register a code/data type with a 4 GiB limit */
static void set_protected_segment(CPU *cpu, u8 seg, u8 type) {
    cpu_set_mode(cpu, CPU_MODE_PROTECTED);
    cpu->seg[seg].type = type;
    cpu->seg[seg].s = true;
    cpu->seg[seg].valid = true;
    cpu->seg[seg].limit = 0xFFFFFFFF;
}
/* true when the access through the segment register raises #GP(0) */
static bool access_raises_gp0(u8 seg, u8 access) {
    SegAccessArgs args = {.seg=seg, .access=access};
    RaisedException exc = exception_wrapper(segment_access_wrapper, (void *) &args);
    return exc.raised && exc.vector == EXC_GP && exc.error_code == 0;
}
/* true when the access through the segment register raises nothing */
static bool access_passes(u8 seg, u8 access) {
    SegAccessArgs args = {.seg=seg, .access=access};
    RaisedException exc = exception_wrapper(segment_access_wrapper, (void *) &args);
    return !exc.raised;
}
TEST_CASE(push_pop_round_trip_16bit) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu.seg[SEG_SS].selector = 0x1000;
    cpu.seg[SEG_SS].base = 0x10000;
    cpu.gpr[REG_ESP] = 0x0100;
    cpu_push(&cpu, 0x1234, SIZE_WORD); // Push word 0x1234
    // Assert
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x00FE);               // sp=0x00FE
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x100FE), 0x1234);   // mem_read16(0x100FE)=0x1234
    TEST_ASSERT_EQ_U32(cpu_pop(&cpu, SIZE_WORD), 0x1234);       // pop returns 0x1234
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x100);                // sp=0x0100
    fixture_destroy();
}
TEST_CASE(push_keeps_esp_upper_half_on_16bit_stack) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu.gpr[REG_ESP] = 0xABCD0100;
    cpu.seg[SEG_SS].db = 0;
    cpu_push(&cpu, 0xFFFF, SIZE_WORD);  // Push word
    // Assert
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0xABCD00FE);
    fixture_destroy();   
}
TEST_CASE(push_wraps_sp_from_zero) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu.gpr[REG_ESP] = 0x0000;
    cpu_push(&cpu, 0x1234, SIZE_WORD);  // Push word
    // Assert
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0xFFFE);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0xFFFE), 0x1234);
    fixture_destroy();   
}
TEST_CASE(push_at_sp_1_raises_ss_keeps_esp) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu.gpr[REG_ESP] = 0x0001;
    u32 prev_value = mem_read8(cpu.mem, 0xFFFF);

    MemAccessArgs *args = &(MemAccessArgs) {.value=0x1234, .size=SIZE_WORD};
    RaisedException exc = exception_wrapper(*cpu_push_wrapper, (void *) args);
    
    TEST_ASSERT(exc.raised);
    TEST_ASSERT(exc.vector == EXC_SS);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x0001);
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0xFFFF), prev_value);   
    fixture_destroy();   
}
TEST_CASE(stack_peek_wraps_on_16bit_stack) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu.gpr[REG_ESP] = 0xFFFE;
    cpu.seg[SEG_SS].selector = 0x0000;
    cpu.seg[SEG_SS].db = 0;
    mem_write16(cpu.mem, 0x0000, 0xBEEF);
    
    MemAccessArgs *args = &(MemAccessArgs) {.value=0x2, .size=SIZE_WORD};
    RaisedException exc = exception_wrapper(*cpu_stack_peek_wrapper, (void *) args);
    
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(args->result, 0xBEEF);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0xFFFE);

    fixture_destroy();  
}
TEST_CASE(push_32bit_stack) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu.gpr[REG_ESP] = 0x2000;
    cpu.seg[SEG_SS].db = 1;
    cpu_push(&cpu, 0x12345678, SIZE_DWORD);  // DWORD push

    // Assertion
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x1FFC);                   // ESP=0x1FFC
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FFC), 0x12345678);    // full DWORD in memory
    fixture_destroy();   
}
TEST_CASE(data_word_at_ffff_raises_gp) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu.seg[SEG_DS].limit = 0xFFFF;

    // Assertion
    MemAccessArgs *args = &(MemAccessArgs) {.value=0xFFFF, .size=SIZE_BYTE};
    RaisedException exc = exception_wrapper(*mem_read_wrapper, (void *) args);
    
    TEST_ASSERT(!exc.raised);

    args->size = SIZE_WORD;
    exc = exception_wrapper(*mem_read_wrapper, (void *) args);
    
    TEST_ASSERT(exc.raised);
    TEST_ASSERT(exc.vector == EXC_GP);
    fixture_destroy();   
}
TEST_CASE(limit_check_is_overflow_safe) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu.seg[SEG_DS].limit = 0xFFFFFFFF;

    // Assertion
    MemAccessArgs *args = &(MemAccessArgs) {.value=0xFFFFFFFF, .size=SIZE_DWORD};
    RaisedException exc = exception_wrapper(*mem_read_wrapper, (void *) args);
    
    TEST_ASSERT(exc.raised);
    TEST_ASSERT(exc.vector == EXC_GP);
    fixture_destroy();   
}
TEST_CASE(type_check_read_only_data_rejects_write) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_protected_segment(&cpu, SEG_DS, 0x1);   // type=data, read-only, accessed
    // Assert
    TEST_ASSERT(access_passes(SEG_DS, ACCESS_READ));
    TEST_ASSERT(access_raises_gp0(SEG_DS, ACCESS_WRITE));
    fixture_destroy();
}
TEST_CASE(type_check_writable_data_allows_write) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_protected_segment(&cpu, SEG_DS, 0x3);   // type=data, writable, accessed
    // Assert
    TEST_ASSERT(access_passes(SEG_DS, ACCESS_READ));
    TEST_ASSERT(access_passes(SEG_DS, ACCESS_WRITE));
    fixture_destroy();
}
TEST_CASE(type_check_execute_only_code_rejects_read) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_protected_segment(&cpu, SEG_CS, 0x9);   // type=code, execute-only, accessed
    // Assert
    TEST_ASSERT(access_passes(SEG_CS, ACCESS_EXEC));
    TEST_ASSERT(access_raises_gp0(SEG_CS, ACCESS_READ));
    TEST_ASSERT(access_raises_gp0(SEG_CS, ACCESS_WRITE));
    fixture_destroy();
}
TEST_CASE(type_check_readable_code_rejects_write) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_protected_segment(&cpu, SEG_CS, 0xB);   // type=code, readable, accessed
    // Assert
    TEST_ASSERT(access_passes(SEG_CS, ACCESS_EXEC));
    TEST_ASSERT(access_passes(SEG_CS, ACCESS_READ));
    TEST_ASSERT(access_raises_gp0(SEG_CS, ACCESS_WRITE));
    fixture_destroy();
}
TEST_CASE(type_check_readable_code_in_data_register) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_protected_segment(&cpu, SEG_ES, 0xA);   // type=code, readable
    // Assert
    TEST_ASSERT(access_passes(SEG_ES, ACCESS_READ));
    TEST_ASSERT(access_raises_gp0(SEG_ES, ACCESS_WRITE));
    fixture_destroy();
}
TEST_CASE(type_check_conforming_bit_does_not_matter) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_protected_segment(&cpu, SEG_DS, 0xE);   // type=code, readable, conforming
    set_protected_segment(&cpu, SEG_ES, 0xC);   // type=code, execute-only, conforming
    // Assert
    TEST_ASSERT(access_passes(SEG_DS, ACCESS_READ));
    TEST_ASSERT(access_raises_gp0(SEG_DS, ACCESS_WRITE));
    TEST_ASSERT(access_raises_gp0(SEG_ES, ACCESS_READ));
    fixture_destroy();
}
TEST_CASE(type_check_every_type_against_table) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong = 0;
    for(u8 type=0; type<16; type++) {
        // Skip expand-down data, its limit rule is checked on its own
        bool is_code = (type & 0x8) != 0;
        if(!is_code && (type & 0x4)) continue;
        // Initial values
        set_protected_segment(&cpu, SEG_FS, type);
        // Expected
        bool bit1 = (type & 0x2) != 0;
        bool read_allowed = !is_code || bit1;   // data is always readable, code needs R=1
        bool write_allowed = !is_code && bit1;  // only data with W=1
        // Assert
        if(access_passes(SEG_FS, ACCESS_READ) != read_allowed) count_wrong++;
        if(access_passes(SEG_FS, ACCESS_WRITE) != write_allowed) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(type_check_null_loaded_register_raises_gp) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_protected_segment(&cpu, SEG_DS, 0x3);   // type=data, writable, accessed
    cpu.seg[SEG_DS].selector = 0x0000;
    cpu.seg[SEG_DS].valid = false;
    // Assert
    TEST_ASSERT(access_raises_gp0(SEG_DS, ACCESS_READ));
    TEST_ASSERT(access_raises_gp0(SEG_DS, ACCESS_WRITE));
    fixture_destroy();
}
TEST_CASE(type_check_is_skipped_in_real_mode) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values: caches left over from protected mode
    set_protected_segment(&cpu, SEG_CS, 0xB);   // type=code, readable, accessed
    set_protected_segment(&cpu, SEG_DS, 0x1);   // type=data, read-only, accessed
    cpu_set_mode(&cpu, CPU_MODE_REAL);
    // Assert
    TEST_ASSERT(access_passes(SEG_CS, ACCESS_WRITE));
    TEST_ASSERT(access_passes(SEG_DS, ACCESS_WRITE));
    fixture_destroy();
}
TEST_CASE(type_check_after_reset_passes_in_real_mode) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong = 0;
    // Assert
    TEST_ASSERT(access_passes(SEG_CS, ACCESS_EXEC));
    for(u8 seg=0; seg<6; seg++) {
        if(!access_passes(seg, ACCESS_READ)) count_wrong++;
        if(!access_passes(seg, ACCESS_WRITE)) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(type_check_reset_caches_pass_in_protected_mode) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong = 0;
    // Initial values: PE set, no segment register reloaded yet
    cpu_set_mode(&cpu, CPU_MODE_PROTECTED);
    // Assert
    TEST_ASSERT(access_passes(SEG_CS, ACCESS_EXEC));
    TEST_ASSERT(access_passes(SEG_CS, ACCESS_READ));
    for(u8 seg=0; seg<6; seg++) {
        if(seg == SEG_CS) continue;
        if(!access_passes(seg, ACCESS_READ)) count_wrong++;
        if(!access_passes(seg, ACCESS_WRITE)) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(sys_read_wraps_at_1mib_with_a20_off) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu.mem->a20_enabled= false; // A20 off
    mem_write16(cpu.mem, 0x00010, 0x4267); // Write at physicall addr 0x00010
    TEST_ASSERT_EQ_U32(cpu_sys_read(&cpu, 0x100010, SIZE_WORD), 0x4267);
    fixture_destroy();   
}

TEST_MAIN_BEGIN("memaccess");
TEST_RUN(push_pop_round_trip_16bit);
TEST_RUN(push_keeps_esp_upper_half_on_16bit_stack);
TEST_RUN(push_wraps_sp_from_zero);
TEST_RUN(push_at_sp_1_raises_ss_keeps_esp);
TEST_RUN(stack_peek_wraps_on_16bit_stack);
TEST_RUN(push_32bit_stack);
TEST_RUN(data_word_at_ffff_raises_gp);
TEST_RUN(limit_check_is_overflow_safe);
TEST_RUN(type_check_read_only_data_rejects_write);
TEST_RUN(type_check_writable_data_allows_write);
TEST_RUN(type_check_execute_only_code_rejects_read);
TEST_RUN(type_check_readable_code_rejects_write);
TEST_RUN(type_check_readable_code_in_data_register);
TEST_RUN(type_check_conforming_bit_does_not_matter);
TEST_RUN(type_check_every_type_against_table);
TEST_RUN(type_check_null_loaded_register_raises_gp);
TEST_RUN(type_check_is_skipped_in_real_mode);
TEST_RUN(type_check_after_reset_passes_in_real_mode);
TEST_RUN(type_check_reset_caches_pass_in_protected_mode);
TEST_RUN(sys_read_wraps_at_1mib_with_a20_off);
TEST_MAIN_END()