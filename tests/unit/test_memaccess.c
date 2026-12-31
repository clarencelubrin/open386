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
/* arguments of one sized access through a segment register */
typedef struct {
    u8 seg;
    u32 offset;
    u8 size;
} LimitArgs;
/* wrapper function for cpu_check_segment_limit used for exception_wrapper func arg */
static void segment_limit_wrapper(CPU *cpu, void *_args) {
    LimitArgs *args = (LimitArgs *) _args;
    cpu_check_segment_limit(cpu, &cpu->seg[args->seg], args->seg, args->offset, args->size, ACCESS_READ);
}
/* true when an access of size bytes at offset is inside the limit of the segment register */
static bool offset_in_limit(u8 seg, u32 offset, u8 size) {
    LimitArgs args = {.seg=seg, .offset=offset, .size=size};
    RaisedException exc = exception_wrapper(segment_limit_wrapper, (void *) &args);
    return !exc.raised;
}
/* give a segment register a writable expand-down data type with a limit and a B bit */
static void set_expand_down_segment(CPU *cpu, u8 seg, u32 limit, bool b) {
    cpu->seg[seg].type = 0x7;
    cpu->seg[seg].s = true;
    cpu->seg[seg].valid = true;
    cpu->seg[seg].limit = limit;
    cpu->seg[seg].db = b;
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
        bool is_code = (type & 0x8) != 0;
        // Initial values
        set_protected_segment(&cpu, SEG_FS, type);
        if(!is_code && (type & 0x4)) cpu.seg[SEG_FS].limit = 0;    // expand-down data: keep the offset in range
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
TEST_CASE(expand_down_limit_ffff_16bit_is_empty) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_expand_down_segment(&cpu, SEG_DS, 0xFFFF, false);   // limit=0xFFFF, B=0
    // Assert
    TEST_ASSERT(!offset_in_limit(SEG_DS, 0x0000, SIZE_BYTE));
    TEST_ASSERT(!offset_in_limit(SEG_DS, 0xFFFF, SIZE_BYTE));
    TEST_ASSERT(!offset_in_limit(SEG_DS, 0x10000, SIZE_BYTE));
    fixture_destroy();
}
TEST_CASE(expand_down_limit_ffffffff_32bit_is_empty) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_expand_down_segment(&cpu, SEG_DS, 0xFFFFFFFF, true);    // limit=0xFFFFFFFF, B=1
    // Assert
    TEST_ASSERT(!offset_in_limit(SEG_DS, 0x00000000, SIZE_BYTE));
    TEST_ASSERT(!offset_in_limit(SEG_DS, 0xFFFFFFFF, SIZE_BYTE));
    fixture_destroy();
}
TEST_CASE(expand_down_limit_zero_excludes_offset_0) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_expand_down_segment(&cpu, SEG_DS, 0x0000, true);    // limit=0, B=1
    // Assert
    TEST_ASSERT(!offset_in_limit(SEG_DS, 0x00000000, SIZE_BYTE));
    TEST_ASSERT(offset_in_limit(SEG_DS, 0x00000001, SIZE_BYTE));
    TEST_ASSERT(offset_in_limit(SEG_DS, 0xFFFFFFFC, SIZE_DWORD));
    fixture_destroy();
}
TEST_CASE(expand_down_access_must_not_wrap_past_the_top) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_expand_down_segment(&cpu, SEG_DS, 0x0FFF, true);    // limit=0x0FFF, B=1
    // Assert
    TEST_ASSERT(offset_in_limit(SEG_DS, 0xFFFFFFFE, SIZE_WORD));
    TEST_ASSERT(!offset_in_limit(SEG_DS, 0xFFFFFFFF, SIZE_WORD));
    TEST_ASSERT(!offset_in_limit(SEG_DS, 0xFFFFFFFD, SIZE_DWORD));
    fixture_destroy();
}
TEST_CASE(expand_down_bit_ignored_in_code_segment) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_expand_down_segment(&cpu, SEG_DS, 0x0FFF, false);
    cpu.seg[SEG_DS].type = 0xE;     // type=code, readable, conforming: limit works expand-up
    // Assert
    TEST_ASSERT(offset_in_limit(SEG_DS, 0x0000, SIZE_BYTE));
    TEST_ASSERT(offset_in_limit(SEG_DS, 0x0FFF, SIZE_BYTE));
    TEST_ASSERT(!offset_in_limit(SEG_DS, 0x1000, SIZE_BYTE));
    fixture_destroy();
}
TEST_CASE(expand_down_stack_push_below_limit_raises_ss) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values: 16-bit expand-down stack, valid offsets are 0x1000 to 0xFFFF
    set_expand_down_segment(&cpu, SEG_SS, 0x0FFF, false);
    cpu.gpr[REG_ESP] = 0x1002;

    // Push a word: lands on 0x1000, the lowest valid offset
    MemAccessArgs *args = &(MemAccessArgs) {.value=0x1234, .size=SIZE_WORD};
    RaisedException exc = exception_wrapper(*cpu_push_wrapper, (void *) args);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x1000);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x1000), 0x1234);

    // Push one more word: would land on 0x0FFE, below the limit
    exc = exception_wrapper(*cpu_push_wrapper, (void *) args);

    // Expected: #SS(0), ESP is the same as before
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_SS);
    TEST_ASSERT_EQ_U32(exc.error_code, 0);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ESP], 0x1000);
    fixture_destroy();
}
TEST_CASE(expand_down_data_register_raises_gp) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    set_expand_down_segment(&cpu, SEG_DS, 0x0FFF, false);   // limit=0x0FFF, B=0

    // Read a byte at the limit
    MemAccessArgs *args = &(MemAccessArgs) {.value=0x0FFF, .size=SIZE_BYTE};
    RaisedException exc = exception_wrapper(*mem_read_wrapper, (void *) args);

    // Expected: #GP(0)
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0);
    fixture_destroy();
}
TEST_CASE(sys_read_wraps_at_1mib_with_a20_off) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu.mem->a20_enabled= false; // A20 off
    mem_write16(cpu.mem, 0x00010, 0x4267); // Write at physicall addr 0x00010
    TEST_ASSERT_EQ_U32(cpu_sys_read(&cpu, 0x100010, SIZE_WORD), 0x4267);
    fixture_destroy();   
}

/* Code window: the bytes at CS:EIP read in place, only where a whole instruction can be fetched without a fault */
TEST_CASE(code_window_points_at_the_bytes_of_cs_eip) {
    fixture_init(MEM_EXTENDED_BASE);
    segment_load_real_mode(&cpu, SEG_CS, 0x0100);
    cpu.eip = 0x0234;
    mem_write8(cpu.mem, 0x1234, 0xAB);
    mem_write8(cpu.mem, 0x1242, 0xCD);
    const u8 *code = cpu_code_window(&cpu);
    TEST_ASSERT(code != NULL);
    TEST_ASSERT_EQ_U32(code[0], 0xAB);
    TEST_ASSERT_EQ_U32(code[14], 0xCD);
    fixture_destroy();
}
TEST_CASE(code_window_needs_15_bytes_below_the_limit) {
    fixture_init(MEM_EXTENDED_BASE);
    u32  eip[5]  = {0x0000, 0xFFF0, 0xFFF1, 0xFFF2, 0xFFFF};
    bool open[5] = {true,   true,   true,   false,  false};

    u8 count_wrong = 0;
    for(u8 i=0; i<5; i++) {
        cpu.eip = eip[i];
        if((cpu_code_window(&cpu) != NULL) != open[i]) count_wrong++;
    }
    // past the limit altogether
    cpu.eip = 0x10000;
    if(cpu_code_window(&cpu) != NULL) count_wrong++;
    // and a segment that is not usable
    cpu.eip = 0;
    cpu.seg[SEG_CS].valid = false;
    if(cpu_code_window(&cpu) != NULL) count_wrong++;
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(code_window_stops_at_the_end_of_ram) {
    fixture_init(MEM_EXTENDED_BASE);
    // 15 bytes that end on the last byte of conventional RAM
    cpu.seg[SEG_CS].base = 0x9FFF0;
    cpu.eip = 0x0001;
    TEST_ASSERT(cpu_code_window(&cpu) != NULL);
    // one byte further they reach into the video window
    cpu.eip = 0x0002;
    TEST_ASSERT(cpu_code_window(&cpu) == NULL);
    // nothing is mapped where the ROM would be
    cpu.seg[SEG_CS].base = 0xF0000;
    cpu.eip = 0x0000;
    TEST_ASSERT(cpu_code_window(&cpu) == NULL);
    fixture_destroy();
}
TEST_CASE(code_window_follows_the_a20_wrap) {
    fixture_init(MEM_EXTENDED_BASE * 2);
    mem_set_a20(cpu.mem, true);
    mem_write8(cpu.mem, 0x000000, 0x11);
    mem_write8(cpu.mem, 0x100000, 0x22);
    cpu.seg[SEG_CS].base = 0xFFFF0;
    cpu.eip = 0x0010;

    // A20 on: the byte above 1 MiB
    const u8 *code = cpu_code_window(&cpu);
    TEST_ASSERT(code != NULL);
    TEST_ASSERT_EQ_U32(code[0], 0x22);
    // A20 off: the same address is the first byte of memory
    mem_set_a20(cpu.mem, false);
    code = cpu_code_window(&cpu);
    TEST_ASSERT(code != NULL);
    TEST_ASSERT_EQ_U32(code[0], 0x11);
    fixture_destroy();
}
TEST_CASE(code_window_closed_for_a_segment_that_cannot_run) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu.eip = 0x100;
    // real mode does not look at the type
    cpu.seg[SEG_CS].type = 0x3;
    TEST_ASSERT(cpu_code_window(&cpu) != NULL);
    // but an expand-down limit runs the other way in every mode
    cpu.seg[SEG_CS].type = 0x7;
    TEST_ASSERT(cpu_code_window(&cpu) == NULL);

    // protected mode: only a code segment can be fetched from
    cpu_set_mode(&cpu, CPU_MODE_PROTECTED);
    cpu.seg[SEG_CS].type = 0x3;
    TEST_ASSERT(cpu_code_window(&cpu) == NULL);
    cpu.seg[SEG_CS].type = 0xB;
    TEST_ASSERT(cpu_code_window(&cpu) != NULL);
    fixture_destroy();
}
/* Physical memory: an access at the edge of RAM gives the same bytes as one in the middle of it */
TEST_CASE(word_across_the_top_of_conventional_ram) {
    fixture_init(MEM_EXTENDED_BASE);
    // the low byte lands in RAM, the high byte where nothing is mapped
    mem_write16(cpu.mem, 0x9FFFF, 0xBEEF);
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0x9FFFF), 0xEF);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x9FFFF), 0xFFEF);
    // the last whole word and dword
    mem_write32(cpu.mem, 0x9FFFC, 0x11223344);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x9FFFC), 0x11223344);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x9FFFE), 0x1122);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x9FFFD), 0xFF112233);
    fixture_destroy();
}
TEST_CASE(extended_ram_is_reached_only_with_a20_on) {
    fixture_init(MEM_EXTENDED_BASE * 2);
    mem_set_a20(cpu.mem, true);
    mem_write32(cpu.mem, 0x000000, 0x11111111);
    mem_write32(cpu.mem, 0x100000, 0x22222222);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x100000), 0x22222222);

    // A20 off: reads and writes at 1 MiB land at 0
    mem_set_a20(cpu.mem, false);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x100000), 0x11111111);
    mem_write16(cpu.mem, 0x100002, 0x3333);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x000000), 0x33331111);

    // and what was above 1 MiB is still there
    mem_set_a20(cpu.mem, true);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x100000), 0x22222222);
    fixture_destroy();
}
TEST_CASE(dword_across_the_end_of_extended_ram) {
    fixture_init(MEM_EXTENDED_BASE * 2);
    mem_set_a20(cpu.mem, true);
    mem_write32(cpu.mem, 0x1FFFFC, 0xAABBCCDD);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FFFFC), 0xAABBCCDD);
    // two bytes in RAM, two past its end
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x1FFFFE), 0xFFFFAABB);
    mem_write32(cpu.mem, 0x1FFFFE, 0x12345678);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x1FFFFE), 0x5678);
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
TEST_RUN(expand_down_limit_ffff_16bit_is_empty);
TEST_RUN(expand_down_limit_ffffffff_32bit_is_empty);
TEST_RUN(expand_down_limit_zero_excludes_offset_0);
TEST_RUN(expand_down_access_must_not_wrap_past_the_top);
TEST_RUN(expand_down_bit_ignored_in_code_segment);
TEST_RUN(expand_down_stack_push_below_limit_raises_ss);
TEST_RUN(expand_down_data_register_raises_gp);
TEST_RUN(sys_read_wraps_at_1mib_with_a20_off);
TEST_RUN(code_window_points_at_the_bytes_of_cs_eip);
TEST_RUN(code_window_needs_15_bytes_below_the_limit);
TEST_RUN(code_window_stops_at_the_end_of_ram);
TEST_RUN(code_window_follows_the_a20_wrap);
TEST_RUN(code_window_closed_for_a_segment_that_cannot_run);
TEST_RUN(word_across_the_top_of_conventional_ram);
TEST_RUN(extended_ram_is_reached_only_with_a20_on);
TEST_RUN(dword_across_the_end_of_extended_ram);
TEST_MAIN_END()