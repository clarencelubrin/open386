/********************************************* Paging Tests *********************************************
 * @file test_paging.c
 * @author Lubrin, Clarence, U.
 * @details Paging tests (no WP on the 386).
 */
#include "test.h"
#include "cpu/cpu.h"
#include "cpu/memaccess.h"
#include "cpu_fixture.h"

#define PD_BASE   0x1000u      // page directory
#define PT_BASE   0x2000u      // first page table handed out by map_page
#define LIN       0x08049F10u  // directory index 0x20, table index 0x49, offset 0xF10
#define FRAME     0x00030000u
#define FRAME2    0x00050000u
#define SUP_RW    (PTE_P | PTE_RW)
#define SUP_RO    (PTE_P)
#define USER_RW   (PTE_P | PTE_RW | PTE_US)
#define USER_RO   (PTE_P | PTE_US)

/* arguments of paging_translate, phys holds the result */
typedef struct {
    u32 linear;
    enum mem_access access;
    bool user_mode;
    u32 phys;
} TranslateArgs;
/* wrapper function for paging_translate used for exception_wrapper func arg */
static void translate_wrapper(CPU *cpu, void *_args) {
    TranslateArgs *args = (TranslateArgs *) _args;
    args->phys = paging_translate(cpu, args->linear, args->access, args->user_mode);
}
/* result of the last translate call */
static u32 last_phys;
/* translate one address, returns the raised exception */
static RaisedException translate(u32 linear, enum mem_access access, bool user_mode) {
    TranslateArgs args = {.linear=linear, .access=access, .user_mode=user_mode, .phys=0};
    RaisedException exc = exception_wrapper(translate_wrapper, (void *) &args);
    last_phys = args.phys;
    return exc;
}
/* arguments of cpu_linear_read and cpu_linear_write */
typedef struct {
    u32 linear;
    u8 size;
    u32 value;
    bool user_mode;
} LinearArgs;
/* wrapper function for cpu_linear_read used for exception_wrapper func arg */
static void linear_read_wrapper(CPU *cpu, void *_args) {
    LinearArgs *args = (LinearArgs *) _args;
    args->value = cpu_linear_read(cpu, args->linear, args->size, args->user_mode, ACCESS_READ);
}
/* wrapper function for cpu_linear_write used for exception_wrapper func arg */
static void linear_write_wrapper(CPU *cpu, void *_args) {
    LinearArgs *args = (LinearArgs *) _args;
    cpu_linear_write(cpu, args->linear, args->size, args->value, args->user_mode);
}
/* arguments of cpu_linear_read_bytes and cpu_linear_write_bytes */
typedef struct {
    u32 linear;
    u8 *buf;
    u32 len;
    bool user_mode;
} BytesArgs;
/* wrapper function for cpu_linear_write_bytes used for exception_wrapper func arg */
static void write_bytes_wrapper(CPU *cpu, void *_args) {
    BytesArgs *args = (BytesArgs *) _args;
    cpu_linear_write_bytes(cpu, args->linear, args->buf, args->len, args->user_mode);
}
/* wrapper function for cpu_linear_read_bytes used for exception_wrapper func arg */
static void read_bytes_wrapper(CPU *cpu, void *_args) {
    BytesArgs *args = (BytesArgs *) _args;
    cpu_linear_read_bytes(cpu, args->linear, args->buf, args->len, args->user_mode);
}
/* protected mode at the given CPL with paging on, CR3 points at an empty directory at 0x1000 */
static void enable_paging(CPU *cpu, u8 cpl) {
    cpu->cr[CREG_CR0] |= CR0_PE | CR0_PG;
    cpu->cr[CREG_CR3] = PD_BASE;
    cpu_set_cpl(cpu, cpl);
}
/* physical address of the directory entry of a linear address */
static u32 pde_addr(u32 linear) {
    return PD_BASE + PDE_INDEX(linear) * 4;
}
/* physical address of the table entry of a linear address, one table per directory index */
static u32 pte_addr(u32 linear) {
    return PT_BASE + (PDE_INDEX(linear) & 0xF) * PAGE_SIZE + PTE_INDEX(linear) * 4;
}
/* map the page of a linear address to a frame with the given flags on each level */
static void map_page(CPU *cpu, u32 linear, u32 frame, u32 pde_flags, u32 pte_flags) {
    u32 table = PT_BASE + (PDE_INDEX(linear) & 0xF) * PAGE_SIZE;
    mem_write32(cpu->mem, pde_addr(linear), table | pde_flags);
    mem_write32(cpu->mem, pte_addr(linear), frame | pte_flags);
}

/* wrapper function for cpu_write_cr0 used for exception_wrapper func arg */
static void write_cr0_wrapper(CPU *cpu, void *_args) {
    u32 *value = (u32 *) _args;
    cpu_write_cr0(cpu, *value);
}
/* number of times the fetch hook was called */
static int hook_calls;
/* fetch hook that claims every address it is asked about */
static bool counting_fetch_hook(void *ctx, u32 phys_eip) {
    hook_calls++;
    return true;
}

TEST_CASE(two_level_walk_produces_frame_plus_offset) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    // Initial values
    mem_write32(cpu.mem, 0x1080, 0x00023067);  // directory entry 0x20 -> table at 0x23000
    mem_write32(cpu.mem, 0x23124, 0x00030025); // table entry 0x49 -> frame 0x30000
    // Expected
    RaisedException exc = translate(LIN, ACCESS_READ, false);

    // Assert
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(last_phys, 0x00030F10);
    fixture_destroy();
}
TEST_CASE(every_offset_of_the_page_lands_in_the_same_frame) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    map_page(&cpu, LIN, FRAME, SUP_RW, SUP_RW);
    u32 count_wrong = 0;
    for(u32 offset=0; offset<PAGE_SIZE; offset+=0x111) {
        RaisedException exc = translate((LIN & PAGE_MASK) + offset, ACCESS_READ, false);
        if(exc.raised || last_phys != FRAME + offset) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(not_present_directory_entry_raises_pf_with_p0_and_cr2) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    // Initial values
    mem_write32(cpu.mem, pde_addr(LIN), 0xFFFFF000);   // every bit set but Present
    // Expected
    RaisedException exc = translate(LIN, ACCESS_READ, false);

    // Assert
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_PF);
    TEST_ASSERT_EQ_U32(exc.error_code, 0);                          // P=0 W=0 U=0
    TEST_ASSERT_EQ_U32(cpu.cr[CREG_CR2], LIN);
    fixture_destroy();
}
TEST_CASE(not_present_raises_pf_with_p0_and_cr2) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    // Initial values
    map_page(&cpu, LIN, FRAME, SUP_RW, 0xFFFFFFFE);       // table entry, every bit set but Present
    // Expected
    RaisedException exc = translate(LIN, ACCESS_WRITE, false);

    // Assert
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_PF);
    TEST_ASSERT_EQ_U32(exc.error_code, PF_ERR_WR);  // P=0, W=1, U=0
    TEST_ASSERT_EQ_U32(cpu.cr[CREG_CR2], LIN);
    fixture_destroy();
}
TEST_CASE(not_present_from_user_mode_reports_us) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 3);
    RaisedException exc = translate(LIN, ACCESS_READ, true);
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.error_code, PF_ERR_US);  // P=0, W=0, U=1
    fixture_destroy();
}
TEST_CASE(not_present_page_is_walked_again_after_the_handler_maps_it) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    // Initial values
    map_page(&cpu, LIN, FRAME, SUP_RW, 0);
    RaisedException first = translate(LIN, ACCESS_READ, false);
    // The handler maps the page and retries, no flush in between
    mem_write32(cpu.mem, pte_addr(LIN), FRAME | SUP_RW);
    RaisedException second = translate(LIN, ACCESS_READ, false);

    // Assert
    TEST_ASSERT(first.raised);
    TEST_ASSERT(!second.raised);
    TEST_ASSERT_EQ_U32(last_phys, FRAME + 0xF10);
    fixture_destroy();
}
TEST_CASE(supervisor_write_to_read_only_allowed_on_i386) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    // Initial values, read-only on either level
    u32 flags[3][2] = {{SUP_RW, SUP_RO}, {SUP_RO, SUP_RW}, {USER_RO, USER_RO}};
    u32 count_wrong = 0;
    for(u8 i=0; i<3; i++) {
        map_page(&cpu, LIN, FRAME, flags[i][0], flags[i][1]);
        cpu_write_cr3(&cpu, PD_BASE);
        RaisedException exc = translate(LIN, ACCESS_WRITE, false);
        if(exc.raised || last_phys != FRAME + 0xF10) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(supervisor_levels_1_and_2_reach_supervisor_pages) {
    u32 count_wrong = 0;
    for(u8 cpl=0; cpl<3; cpl++) {
        fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, cpl);
        map_page(&cpu, LIN, FRAME, SUP_RW, SUP_RW);
        RaisedException exc = translate(LIN, ACCESS_WRITE, cpu_is_user_mode(&cpu));
        if(exc.raised) count_wrong++;
        fixture_destroy();
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
}
TEST_CASE(only_cpl_3_is_user_mode) {
    u32 count_wrong = 0;
    for(u8 cpl=0; cpl<4; cpl++) {
        fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, cpl);
        if(cpu_is_user_mode(&cpu) != (cpl == 3)) count_wrong++;
        fixture_destroy();
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
}
TEST_CASE(user_read_of_supervisor_page_raises_pf_p1_us) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 3);
    // Initial values, supervisor on either level or both
    u32 flags[3][2] = {{SUP_RW, USER_RW}, {USER_RW, SUP_RW}, {SUP_RW, SUP_RW}};
    u32 count_wrong = 0;
    for(u8 i=0; i<3; i++) {
        map_page(&cpu, LIN, FRAME, flags[i][0], flags[i][1]);
        cpu_write_cr3(&cpu, PD_BASE);
        RaisedException exc = translate(LIN, ACCESS_READ, true);
        if(!exc.raised || exc.vector != EXC_PF) count_wrong++;
        if(exc.error_code != (PF_ERR_P | PF_ERR_US)) count_wrong++;
        if(cpu.cr[CREG_CR2] != LIN) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(user_write_to_supervisor_page_raises_pf_p1_wr_us) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 3);
    // Initial values
    map_page(&cpu, LIN, FRAME, SUP_RW, SUP_RW);

    // Expected
    RaisedException exc = translate(LIN, ACCESS_WRITE, true);

    // Assert
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_PF);
    TEST_ASSERT_EQ_U32(exc.error_code, PF_ERR_P | PF_ERR_WR | PF_ERR_US);   // P=1 W=1 U=1
    TEST_ASSERT_EQ_U32(cpu.cr[CREG_CR2], LIN);
    fixture_destroy();
}
TEST_CASE(user_write_to_read_only_user_page_raises_pf_p1_wr_us) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 3);
    // Initial values, read-only on either level or both
    u32 flags[3][2] = {{USER_RW, USER_RO}, {USER_RO, USER_RW}, {USER_RO, USER_RO}};
    u32 count_wrong = 0;
    for(u8 i=0; i<3; i++) {
        map_page(&cpu, LIN, FRAME, flags[i][0], flags[i][1]);
        cpu_write_cr3(&cpu, PD_BASE);
        RaisedException exc = translate(LIN, ACCESS_WRITE, true);
        if(!exc.raised || exc.vector != EXC_PF) count_wrong++;
        if(exc.error_code != (PF_ERR_P | PF_ERR_WR | PF_ERR_US)) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(user_reads_and_writes_a_user_page) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 3);
    map_page(&cpu, LIN, FRAME, USER_RW, USER_RW);
    RaisedException read = translate(LIN, ACCESS_READ, true);
    RaisedException write = translate(LIN, ACCESS_WRITE, true);
    TEST_ASSERT(!read.raised);
    TEST_ASSERT(!write.raised);
    TEST_ASSERT_EQ_U32(last_phys, FRAME + 0xF10);
    fixture_destroy();
}
TEST_CASE(user_reads_a_read_only_user_page) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 3);
    map_page(&cpu, LIN, FRAME, USER_RW, USER_RO);
    RaisedException exc = translate(LIN, ACCESS_READ, true);
    TEST_ASSERT(!exc.raised);
    fixture_destroy();
}
TEST_CASE(system_access_at_cpl_3_reaches_a_supervisor_page) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 3);
    // Initial values, a descriptor table read made while user code runs
    map_page(&cpu, LIN, FRAME, SUP_RW, SUP_RW);

    // Expected
    RaisedException read = translate(LIN, ACCESS_READ, false);
    RaisedException write = translate(LIN, ACCESS_WRITE, false);

    // Assert
    TEST_ASSERT(!read.raised);
    TEST_ASSERT(!write.raised);
    fixture_destroy();
}
TEST_CASE(user_access_flag_decides_not_the_cpl) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    // Initial values
    map_page(&cpu, LIN, FRAME, SUP_RW, SUP_RW);

    // Expected
    RaisedException exc = translate(LIN, ACCESS_READ, true);

    // Assert
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.error_code, PF_ERR_P | PF_ERR_US);   // P=1 W=0 U=1
    fixture_destroy();
}
TEST_CASE(fetch_is_checked_like_a_read) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 3);
    // Initial values
    map_page(&cpu, LIN, FRAME, USER_RW, USER_RO);
    map_page(&cpu, LIN + PAGE_SIZE, FRAME2, USER_RW, SUP_RW);  // same directory entry, supervisor in the table
    // Expected
    RaisedException allowed = translate(LIN, ACCESS_EXEC, true);
    RaisedException refused = translate(LIN + PAGE_SIZE, ACCESS_EXEC, true);

    // Assert
    TEST_ASSERT(!allowed.raised);
    TEST_ASSERT(refused.raised);
    TEST_ASSERT_EQ_U32(refused.error_code, PF_ERR_P | PF_ERR_US);  // W=0 for a fetch
    fixture_destroy();
}
TEST_CASE(accessed_set_on_pde_and_pte_dirty_on_write) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    // Initial values
    map_page(&cpu, LIN, FRAME, SUP_RW, SUP_RW);
    // A read sets Accessed on both levels and no Dirty
    translate(LIN, ACCESS_READ, false);
    u32 pde_after_read = mem_read32(cpu.mem, pde_addr(LIN));
    u32 pte_after_read = mem_read32(cpu.mem, pte_addr(LIN));
    // A write on another page sets Dirty in the table entry only
    map_page(&cpu, LIN + PAGE_SIZE, FRAME2, SUP_RW, SUP_RW);
    translate(LIN + PAGE_SIZE, ACCESS_WRITE, false);
    u32 pde_after_write = mem_read32(cpu.mem, pde_addr(LIN + PAGE_SIZE));
    u32 pte_after_write = mem_read32(cpu.mem, pte_addr(LIN + PAGE_SIZE));

    // Assert
    TEST_ASSERT(pde_after_read & PTE_A);
    TEST_ASSERT(pte_after_read & PTE_A);
    TEST_ASSERT(!(pte_after_read & PTE_D));
    TEST_ASSERT(pde_after_write & PTE_A);
    TEST_ASSERT(!(pde_after_write & PTE_D));
    TEST_ASSERT(pte_after_write & PTE_A);
    TEST_ASSERT(pte_after_write & PTE_D);
    fixture_destroy();
}
TEST_CASE(accessed_and_dirty_leave_the_other_bits_alone) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    // Initial values, available bits set on both levels
    map_page(&cpu, LIN, FRAME, SUP_RW | PTE_AVL_MASK, SUP_RW | PTE_AVL_MASK);
    u32 pde_before = mem_read32(cpu.mem, pde_addr(LIN));
    u32 pte_before = mem_read32(cpu.mem, pte_addr(LIN));
    translate(LIN, ACCESS_WRITE, false);

    // Assert
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, pde_addr(LIN)), pde_before | PTE_A);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, pte_addr(LIN)), pte_before | PTE_A | PTE_D);
    fixture_destroy();
}
TEST_CASE(faulting_access_sets_no_accessed_or_dirty) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 3);
    // Initial values
    map_page(&cpu, LIN, FRAME, USER_RW, USER_RO);
    u32 pde_before = mem_read32(cpu.mem, pde_addr(LIN));
    u32 pte_before = mem_read32(cpu.mem, pte_addr(LIN));

    // Expected
    RaisedException exc = translate(LIN, ACCESS_WRITE, true);

    // Assert
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, pde_addr(LIN)), pde_before);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, pte_addr(LIN)), pte_before);
    fixture_destroy();
}
TEST_CASE(first_write_after_a_cached_read_sets_dirty) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    // Initial values
    map_page(&cpu, LIN, FRAME, SUP_RW, SUP_RW);
    translate(LIN, ACCESS_READ, false);
    bool dirty_after_read = (mem_read32(cpu.mem, pte_addr(LIN)) & PTE_D) != 0;
    translate(LIN, ACCESS_WRITE, false);
    bool dirty_after_write = (mem_read32(cpu.mem, pte_addr(LIN)) & PTE_D) != 0;

    // Assert
    TEST_ASSERT(!dirty_after_read);
    TEST_ASSERT(dirty_after_write);
    TEST_ASSERT_EQ_U32(last_phys, FRAME + 0xF10);
    fixture_destroy();
}
TEST_CASE(second_access_is_a_tlb_hit) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    map_page(&cpu, LIN, FRAME, SUP_RW, SUP_RW);
    translate(LIN, ACCESS_READ, false);
    u64 hits = cpu.tlb.hits;
    u64 misses = cpu.tlb.misses;
    translate(LIN + 4, ACCESS_READ, false);
    TEST_ASSERT(cpu.tlb.hits == hits + 1);
    TEST_ASSERT(cpu.tlb.misses == misses);
    TEST_ASSERT_EQ_U32(last_phys, FRAME + 0xF14);
    fixture_destroy();
}
TEST_CASE(cached_page_still_refuses_a_user_write) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 3);
    // Initial values
    map_page(&cpu, LIN, FRAME, USER_RW, USER_RO);
    RaisedException read = translate(LIN, ACCESS_READ, true);
    RaisedException write = translate(LIN, ACCESS_WRITE, true);

    // Assert
    TEST_ASSERT(!read.raised);
    TEST_ASSERT(write.raised);
    TEST_ASSERT_EQ_U32(write.error_code, PF_ERR_P | PF_ERR_WR | PF_ERR_US);   // P=1 W=1 U=1
    TEST_ASSERT_EQ_U32(cpu.cr[CREG_CR2], LIN);
    fixture_destroy();
}
TEST_CASE(cached_supervisor_page_still_refuses_a_user_read) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 3);
    // Initial values, cached by a system access first
    map_page(&cpu, LIN, FRAME, SUP_RW, SUP_RW);
    RaisedException system = translate(LIN, ACCESS_READ, false);
    RaisedException user = translate(LIN, ACCESS_READ, true);

    // Assert
    TEST_ASSERT(!system.raised);
    TEST_ASSERT(user.raised);
    TEST_ASSERT_EQ_U32(user.error_code, PF_ERR_P | PF_ERR_US);   // P=1 W=0 U=1
    fixture_destroy();
}
TEST_CASE(write_fault_on_a_cached_page_is_retried_against_the_new_entry) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 3);
    // Initial values, copy on write: read, write faults, handler remaps, retry
    map_page(&cpu, LIN, FRAME, USER_RW, USER_RO);
    translate(LIN, ACCESS_READ, true);
    RaisedException fault = translate(LIN, ACCESS_WRITE, true);
    mem_write32(cpu.mem, pte_addr(LIN), FRAME2 | USER_RW);
    RaisedException retry = translate(LIN, ACCESS_WRITE, true);

    // Assert
    TEST_ASSERT(fault.raised);
    TEST_ASSERT(!retry.raised);
    TEST_ASSERT_EQ_U32(last_phys, FRAME2 + 0xF10);
    fixture_destroy();
}
TEST_CASE(cached_translation_is_used_until_a_flush) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    // Initial values
    map_page(&cpu, LIN, FRAME, SUP_RW, SUP_RW);
    translate(LIN, ACCESS_READ, false);
    // The table entry changes with no flush
    mem_write32(cpu.mem, pte_addr(LIN), FRAME2 | SUP_RW);
    translate(LIN, ACCESS_READ, false);

    // Assert
    TEST_ASSERT_EQ_U32(last_phys, FRAME + 0xF10);
    fixture_destroy();
}
TEST_CASE(mov_cr3_flushes_tlb) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    // Initial values
    map_page(&cpu, LIN, FRAME, SUP_RW, SUP_RW);
    translate(LIN, ACCESS_READ, false);
    mem_write32(cpu.mem, pte_addr(LIN), FRAME2 | SUP_RW);
    u64 flushes = cpu.tlb.flushes;

    // Expected
    cpu_write_cr3(&cpu, PD_BASE);
    translate(LIN, ACCESS_READ, false);

    // Assert
    TEST_ASSERT_EQ_U32(last_phys, FRAME2 + 0xF10);
    TEST_ASSERT(cpu.tlb.flushes == flushes + 1);
    fixture_destroy();
}
TEST_CASE(cr3_keeps_only_the_directory_base) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    cpu_write_cr3(&cpu, 0x00012FFF);
    TEST_ASSERT_EQ_U32(cpu.cr[CREG_CR3], 0x00012000);
    fixture_destroy();
}
TEST_CASE(cr0_pg_change_flushes_tlb) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    // Initial values
    map_page(&cpu, LIN, FRAME, SUP_RW, SUP_RW);
    translate(LIN, ACCESS_READ, false);
    mem_write32(cpu.mem, pte_addr(LIN), FRAME2 | SUP_RW);
    // Paging off and on again
    cpu_write_cr0(&cpu, cpu.cr[CREG_CR0] & ~CR0_PG);
    cpu_write_cr0(&cpu, cpu.cr[CREG_CR0] | CR0_PG);
    translate(LIN, ACCESS_READ, false);

    // Assert
    TEST_ASSERT_EQ_U32(last_phys, FRAME2 + 0xF10);
    fixture_destroy();
}
TEST_CASE(flush_page_drops_that_page_only) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    // Initial values, two cached pages, both table entries then change
    map_page(&cpu, LIN, FRAME, SUP_RW, SUP_RW);
    map_page(&cpu, LIN + PAGE_SIZE, FRAME, SUP_RW, SUP_RW);
    translate(LIN, ACCESS_READ, false);
    translate(LIN + PAGE_SIZE, ACCESS_READ, false);
    mem_write32(cpu.mem, pte_addr(LIN), FRAME2 | SUP_RW);
    mem_write32(cpu.mem, pte_addr(LIN + PAGE_SIZE), FRAME2 | SUP_RW);

    // Expected
    tlb_flush_page(&cpu, LIN + 0x20);               // any address inside the page
    translate(LIN, ACCESS_READ, false);
    u32 flushed = last_phys;
    translate(LIN + PAGE_SIZE, ACCESS_READ, false);
    u32 kept = last_phys;

    // Assert
    TEST_ASSERT_EQ_U32(flushed, FRAME2 + 0xF10);
    TEST_ASSERT_EQ_U32(kept, FRAME + 0xF10);
    fixture_destroy();
}
TEST_CASE(flush_page_keeps_another_page_in_the_same_slot) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    // Initial values, the two addresses share a TLB slot
    u32 other = LIN + TLB_ENTRIES * PAGE_SIZE;
    map_page(&cpu, LIN, FRAME, SUP_RW, SUP_RW);
    translate(LIN, ACCESS_READ, false);
    mem_write32(cpu.mem, pte_addr(LIN), FRAME2 | SUP_RW);

    // Expected
    tlb_flush_page(&cpu, other);
    translate(LIN, ACCESS_READ, false);

    // Assert
    TEST_ASSERT_EQ_U32(last_phys, FRAME + 0xF10);
    fixture_destroy();
}
TEST_CASE(two_pages_in_the_same_slot_translate_to_their_own_frames) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    // Initial values
    u32 other = LIN + TLB_ENTRIES * PAGE_SIZE;
    map_page(&cpu, LIN, FRAME, SUP_RW, SUP_RW);
    map_page(&cpu, other, FRAME2, SUP_RW, SUP_RW);
    u32 count_wrong = 0;
    for(u8 i=0; i<4; i++) {
        translate(LIN, ACCESS_READ, false);
        if(last_phys != FRAME + 0xF10) count_wrong++;
        translate(other, ACCESS_READ, false);
        if(last_phys != FRAME2 + 0xF10) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(nofault_returns_the_address_of_a_mapped_page) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    // Initial values
    map_page(&cpu, LIN, FRAME, SUP_RW, SUP_RW);
    u32 phys = 0;

    // Expected
    bool ok = paging_translate_nofault(&cpu, LIN, ACCESS_READ, false, &phys);

    // Assert
    TEST_ASSERT(ok);
    TEST_ASSERT_EQ_U32(phys, FRAME + 0xF10);
    fixture_destroy();
}
TEST_CASE(nofault_refuses_without_raising_or_touching_state) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 3);
    // Initial values, one page not present, one not allowed
    map_page(&cpu, LIN, FRAME, USER_RW, 0);
    map_page(&cpu, LIN + PAGE_SIZE, FRAME, USER_RW, USER_RO);
    cpu.cr[CREG_CR2] = 0x12345678;
    u32 phys = 0;

    // Expected
    bool not_present = paging_translate_nofault(&cpu, LIN, ACCESS_READ, true, &phys);
    bool not_allowed = paging_translate_nofault(&cpu, LIN + PAGE_SIZE, ACCESS_WRITE, true, &phys);

    // Assert
    TEST_ASSERT(!not_present);
    TEST_ASSERT(!not_allowed);
    TEST_ASSERT_EQ_U32(cpu.cr[CREG_CR2], 0x12345678);
    fixture_destroy();
}
TEST_CASE(nofault_sets_no_accessed_or_dirty_and_caches_nothing) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    // Initial values
    map_page(&cpu, LIN, FRAME, SUP_RW, SUP_RW);
    u32 pde_before = mem_read32(cpu.mem, pde_addr(LIN));
    u32 pte_before = mem_read32(cpu.mem, pte_addr(LIN));
    u32 phys = 0;
    paging_translate_nofault(&cpu, LIN, ACCESS_WRITE, false, &phys);
    u32 pde_after = mem_read32(cpu.mem, pde_addr(LIN));
    u32 pte_after = mem_read32(cpu.mem, pte_addr(LIN));
    // A later change of the entry must be seen at once
    mem_write32(cpu.mem, pte_addr(LIN), FRAME2 | SUP_RW);
    translate(LIN, ACCESS_READ, false);

    // Assert
    TEST_ASSERT_EQ_U32(pde_after, pde_before);
    TEST_ASSERT_EQ_U32(pte_after, pte_before);
    TEST_ASSERT_EQ_U32(last_phys, FRAME2 + 0xF10);
    TEST_ASSERT(cpu.tlb.hits == 0);
    fixture_destroy();
}
TEST_CASE(nofault_with_paging_off_returns_the_linear_address) {
    fixture_init(MEM_EXTENDED_BASE);
    u32 phys = 0;
    bool ok = paging_translate_nofault(&cpu, 0x00012345, ACCESS_READ, false, &phys);
    TEST_ASSERT(ok);
    TEST_ASSERT_EQ_U32(phys, 0x00012345);
    fixture_destroy();
}
TEST_CASE(linear_read_inside_one_page_goes_through_the_tables) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    // Initial values
    map_page(&cpu, LIN, FRAME, SUP_RW, SUP_RW);
    mem_write32(cpu.mem, FRAME + 0xF10, 0xCAFEBABE);

    // Assert
    TEST_ASSERT_EQ_U32(cpu_linear_read(&cpu, LIN, SIZE_DWORD, false, ACCESS_READ), 0xCAFEBABE);
    TEST_ASSERT_EQ_U32(cpu_linear_read(&cpu, LIN, SIZE_WORD, false, ACCESS_READ), 0xBABE);
    TEST_ASSERT_EQ_U32(cpu_linear_read(&cpu, LIN, SIZE_BYTE, false, ACCESS_READ), 0xBE);
    fixture_destroy();
}
TEST_CASE(linear_read_across_pages_joins_two_frames) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    // Initial values, the two frames are not neighbours
    u32 page = LIN & PAGE_MASK;
    map_page(&cpu, page, FRAME2, SUP_RW, SUP_RW);
    map_page(&cpu, page + PAGE_SIZE, FRAME, SUP_RW, SUP_RW);
    mem_write8(cpu.mem, FRAME2 + 0xFFD, 0x11);
    mem_write8(cpu.mem, FRAME2 + 0xFFE, 0x22);
    mem_write8(cpu.mem, FRAME2 + 0xFFF, 0x33);
    mem_write8(cpu.mem, FRAME + 0x000, 0x44);
    mem_write8(cpu.mem, FRAME + 0x001, 0x55);
    mem_write8(cpu.mem, FRAME + 0x002, 0x66);

    // Assert, every split of a dword and the one split of a word
    TEST_ASSERT_EQ_U32(cpu_linear_read(&cpu, page + 0xFFD, SIZE_DWORD, false, ACCESS_READ), 0x44332211);
    TEST_ASSERT_EQ_U32(cpu_linear_read(&cpu, page + 0xFFE, SIZE_DWORD, false, ACCESS_READ), 0x55443322);
    TEST_ASSERT_EQ_U32(cpu_linear_read(&cpu, page + 0xFFF, SIZE_DWORD, false, ACCESS_READ), 0x66554433);
    TEST_ASSERT_EQ_U32(cpu_linear_read(&cpu, page + 0xFFF, SIZE_WORD, false, ACCESS_READ), 0x4433);
    fixture_destroy();
}
TEST_CASE(linear_write_across_pages_splits_into_two_frames) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    // Initial values
    u32 page = LIN & PAGE_MASK;
    map_page(&cpu, page, FRAME2, SUP_RW, SUP_RW);
    map_page(&cpu, page + PAGE_SIZE, FRAME, SUP_RW, SUP_RW);

    // Expected
    cpu_linear_write(&cpu, page + 0xFFE, SIZE_DWORD, 0xDDCCBBAA, false);

    // Assert
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, FRAME2 + 0xFFE), 0xAA);
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, FRAME2 + 0xFFF), 0xBB);
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, FRAME + 0x000), 0xCC);
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, FRAME + 0x001), 0xDD);
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, FRAME2 + 0x1000), 0x00);  // nothing past the first frame
    fixture_destroy();
}
TEST_CASE(linear_read_across_pages_faults_with_the_second_page_in_cr2) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    // Initial values, second page not present
    u32 page = LIN & PAGE_MASK;
    map_page(&cpu, page, FRAME2, SUP_RW, SUP_RW);
    LinearArgs args = {.linear=page + 0xFFE, .size=SIZE_DWORD, .value=0, .user_mode=false};

    // Expected
    RaisedException exc = exception_wrapper(linear_read_wrapper, (void *) &args);

    // Assert
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_PF);
    TEST_ASSERT_EQ_U32(exc.error_code, 0);                          // P=0 W=0 U=0
    TEST_ASSERT_EQ_U32(cpu.cr[CREG_CR2], page + PAGE_SIZE);
    fixture_destroy();
}
TEST_CASE(linear_write_across_pages_changes_nothing_when_the_second_page_faults) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 3);
    // Initial values, second page read-only for the user
    u32 page = LIN & PAGE_MASK;
    map_page(&cpu, page, FRAME2, USER_RW, USER_RW);
    map_page(&cpu, page + PAGE_SIZE, FRAME, USER_RW, USER_RO);
    mem_write8(cpu.mem, FRAME2 + 0xFFE, 0x5A);
    mem_write8(cpu.mem, FRAME2 + 0xFFF, 0x5A);
    LinearArgs args = {.linear=page + 0xFFE, .size=SIZE_DWORD, .value=0xDDCCBBAA, .user_mode=true};

    // Expected
    RaisedException exc = exception_wrapper(linear_write_wrapper, (void *) &args);

    // Assert
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.error_code, PF_ERR_P | PF_ERR_WR | PF_ERR_US);   // P=1 W=1 U=1
    TEST_ASSERT_EQ_U32(cpu.cr[CREG_CR2], page + PAGE_SIZE);
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, FRAME2 + 0xFFE), 0x5A);
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, FRAME2 + 0xFFF), 0x5A);
    fixture_destroy();
}
TEST_CASE(linear_access_with_paging_off_uses_the_address_as_is) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu_linear_write(&cpu, 0x00030FFE, SIZE_DWORD, 0x12345678, false);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x00030FFE), 0x12345678);
    TEST_ASSERT_EQ_U32(cpu_linear_read(&cpu, 0x00030FFE, SIZE_DWORD, false, ACCESS_READ), 0x12345678);
    fixture_destroy();
}
TEST_CASE(write_bytes_across_pages_lands_in_each_frame) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    // Initial values, 16 bytes, 6 in the first frame and 10 in the second
    u32 page = LIN & PAGE_MASK;
    map_page(&cpu, page, FRAME2, SUP_RW, SUP_RW);
    map_page(&cpu, page + PAGE_SIZE, FRAME, SUP_RW, SUP_RW);
    u8 src[16];
    for(u8 i=0; i<16; i++) src[i] = 0xA0 + i;

    // Expected
    cpu_linear_write_bytes(&cpu, page + 0xFFA, src, 16, false);

    // Assert
    u32 count_wrong = 0;
    for(u8 i=0; i<6; i++)
        if(mem_read8(cpu.mem, FRAME2 + 0xFFA + i) != src[i]) count_wrong++;
    for(u8 i=6; i<16; i++)
        if(mem_read8(cpu.mem, FRAME + (i - 6)) != src[i]) count_wrong++;
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(write_bytes_changes_nothing_when_a_later_page_faults) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    // Initial values, second page not present
    u32 page = LIN & PAGE_MASK;
    map_page(&cpu, page, FRAME2, SUP_RW, SUP_RW);
    u8 src[16];
    for(u8 i=0; i<16; i++) src[i] = 0xA0 + i;
    BytesArgs args = {.linear=page + 0xFFA, .buf=src, .len=16, .user_mode=false};

    // Expected
    RaisedException exc = exception_wrapper(write_bytes_wrapper, (void *) &args);

    // Assert
    u32 count_wrong = 0;
    for(u8 i=0; i<6; i++)
        if(mem_read8(cpu.mem, FRAME2 + 0xFFA + i) != 0) count_wrong++;
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.error_code, PF_ERR_WR);   // P=0 W=1 U=0
    TEST_ASSERT_EQ_U32(cpu.cr[CREG_CR2], page + PAGE_SIZE);
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(read_bytes_across_pages_collects_from_each_frame) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    // Initial values
    u32 page = LIN & PAGE_MASK;
    map_page(&cpu, page, FRAME2, SUP_RW, SUP_RW);
    map_page(&cpu, page + PAGE_SIZE, FRAME, SUP_RW, SUP_RW);
    for(u8 i=0; i<6; i++) mem_write8(cpu.mem, FRAME2 + 0xFFA + i, 0xA0 + i);
    for(u8 i=6; i<16; i++) mem_write8(cpu.mem, FRAME + (i - 6), 0xA0 + i);
    u8 dst[16];
    for(u8 i=0; i<16; i++) dst[i] = 0;
    BytesArgs args = {.linear=page + 0xFFA, .buf=dst, .len=16, .user_mode=false};

    // Expected
    RaisedException exc = exception_wrapper(read_bytes_wrapper, (void *) &args);

    // Assert
    u32 count_wrong = 0;
    for(u8 i=0; i<16; i++)
        if(dst[i] != 0xA0 + i) count_wrong++;
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(cr0_keeps_only_the_386_bits) {
    fixture_init(MEM_EXTENDED_BASE);

    cpu_write_cr0(&cpu, 0xFFFFFFFF);

    // Expected: PE, MP, EM, TS and PG, the model has no coprocessor so ET stays clear
    TEST_ASSERT_EQ_U32(cpu.cr[CREG_CR0], CR0_PE | CR0_MP | CR0_EM | CR0_TS | CR0_PG);
    fixture_destroy();
}
TEST_CASE(cr0_pg_without_pe_raises_gp_0_and_keeps_cr0) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    u32 before = cpu.cr[CREG_CR0];
    u32 value = CR0_PG;

    // Expected
    RaisedException exc = exception_wrapper(write_cr0_wrapper, (void *) &value);

    // Assert
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0);
    TEST_ASSERT_EQ_U32(cpu.cr[CREG_CR0], before);
    fixture_destroy();
}
TEST_CASE(cr0_write_that_keeps_pg_keeps_the_tlb) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    // Initial values
    map_page(&cpu, LIN, FRAME, SUP_RW, SUP_RW);
    translate(LIN, ACCESS_READ, false);
    mem_write32(cpu.mem, pte_addr(LIN), FRAME2 | SUP_RW);
    u64 flushes = cpu.tlb.flushes;

    // Expected: TS changes, PG does not
    cpu_write_cr0(&cpu, cpu.cr[CREG_CR0] | CR0_TS);
    translate(LIN, ACCESS_READ, false);

    // Assert
    TEST_ASSERT(cpu.tlb.flushes == flushes);
    TEST_ASSERT_EQ_U32(last_phys, FRAME + 0xF10);       // still the cached frame
    fixture_destroy();
}
TEST_CASE(reset_drops_cached_translations) {
    fixture_init(MEM_EXTENDED_BASE);
    enable_paging(&cpu, 0);
    // Initial values
    map_page(&cpu, LIN, FRAME, SUP_RW, SUP_RW);
    translate(LIN, ACCESS_READ, false);
    mem_write32(cpu.mem, pte_addr(LIN), FRAME2 | SUP_RW);

    // Expected: paging is off after the reset, and on again without a control register write
    cpu_reset(&cpu);
    bool paging_after_reset = paging_enabled(&cpu);
    enable_paging(&cpu, 0);
    translate(LIN, ACCESS_READ, false);

    // Assert
    TEST_ASSERT(!paging_after_reset);
    TEST_ASSERT_EQ_U32(cpu.cr[CREG_CR3], PD_BASE);
    TEST_ASSERT_EQ_U32(last_phys, FRAME2 + 0xF10);      // walked again
    fixture_destroy();
}
TEST_CASE(mov_to_cr3_loads_the_base_and_flushes) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    cpu.gpr[REG_EAX] = 0x00012FFF;
    u64 flushes = cpu.tlb.flushes;
    load_code(&cpu, 0x100, (u8[]){0x0F, 0x22, 0xD8}, 3);    // MOV CR3, EAX

    cpu_step(&cpu);

    // Assert
    TEST_ASSERT_EQ_U32(cpu.eip, 0x103);
    TEST_ASSERT_EQ_U32(cpu.cr[CREG_CR3], 0x00012000);       // low 12 bits dropped
    TEST_ASSERT(cpu.tlb.flushes == flushes + 1);
    fixture_destroy();
}
TEST_CASE(mov_from_cr_reads_cr0_cr2_and_cr3) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    cpu.cr[CREG_CR0] |= CR0_MP | CR0_TS;
    cpu.cr[CREG_CR2] = 0x1234ABCD;
    cpu.cr[CREG_CR3] = 0x00045000;
    u32 cr0 = cpu.cr[CREG_CR0];
    load_code(&cpu, 0x100, (u8[]){0x0F, 0x20, 0xC0,         // MOV EAX, CR0
                                  0x0F, 0x20, 0xD3,         // MOV EBX, CR2
                                  0x0F, 0x20, 0xD9}, 9);    // MOV ECX, CR3

    cpu_step(&cpu);
    cpu_step(&cpu);
    cpu_step(&cpu);

    // Assert
    TEST_ASSERT_EQ_U32(cpu.eip, 0x109);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], cr0);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EBX], 0x1234ABCD);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_ECX], 0x00045000);
    fixture_destroy();
}
TEST_CASE(mov_to_cr2_writes_all_32_bits) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    cpu.gpr[REG_EDX] = 0xDEADBEEF;
    load_code(&cpu, 0x100, (u8[]){0x0F, 0x22, 0xD2}, 3);    // MOV CR2, EDX

    cpu_step(&cpu);

    // Assert
    TEST_ASSERT_EQ_U32(cpu.eip, 0x103);
    TEST_ASSERT_EQ_U32(cpu.cr[CREG_CR2], 0xDEADBEEF);
    fixture_destroy();
}
TEST_CASE(mov_cr_ignores_the_mod_bits) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values, mod=00 would be a memory operand anywhere else
    cpu.gpr[REG_EAX] = 0x00067000;
    load_code(&cpu, 0x100, (u8[]){0x0F, 0x22, 0x18}, 3);    // MOV CR3, EAX with mod=00

    cpu_step(&cpu);

    // Assert
    TEST_ASSERT_EQ_U32(cpu.eip, 0x103);
    TEST_ASSERT_EQ_U32(cpu.cr[CREG_CR3], 0x00067000);
    fixture_destroy();
}
TEST_CASE(mov_cr1_raises_ud) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    cpu.gpr[REG_ESP] = 0x1000;
    cpu.idtr.base = 0x0;
    cpu.idtr.limit = 0x3FF;
    write_ivt_entry(&cpu, 0x0, 0x0500, 0x6);
    load_code(&cpu, 0x100, (u8[]){0x0F, 0x20, 0xC8}, 3);    // MOV EAX, CR1

    cpu_step(&cpu);

    // Expected: the invalid opcode handler, return address is the instruction itself
    TEST_ASSERT_EQ_U32(cpu.eip, 0x500);
    TEST_ASSERT_EQ_U32(mem_read16(cpu.mem, 0x0FFA), 0x0100);
    fixture_destroy();
}
TEST_CASE(mov_cr0_sets_pg_and_the_next_fetch_is_translated) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values, linear page 0 maps to another frame once paging is on
    cpu.cr[CREG_CR3] = PD_BASE;
    map_page(&cpu, 0x00000000, FRAME, SUP_RW, SUP_RW);
    mem_write8(cpu.mem, FRAME + 0x103, 0x40);               // INC AX, seen through the tables
    cpu.gpr[REG_EAX] = CR0_PE | CR0_PG;
    load_code(&cpu, 0x100, (u8[]){0x0F, 0x22, 0xC0,         // MOV CR0, EAX
                                  0x90}, 4);                // NOP, seen without the tables

    cpu_step(&cpu);
    bool paging_after_mov = paging_enabled(&cpu);
    cpu_step(&cpu);

    // Assert
    TEST_ASSERT(paging_after_mov);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x104);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX] & 0xFFFF, 0x0002);  // AX was 0x0001, the INC ran
    fixture_destroy();
}
TEST_CASE(fetch_hook_is_asked_in_the_rom_range_with_paging_off) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values
    hook_calls = 0;
    cpu.hooks.code_fetch_hook = counting_fetch_hook;
    segment_load_real_mode(&cpu, SEG_CS, 0xF000);
    cpu.eip = 0x0100;

    cpu_step(&cpu);

    // Expected: the hook stands in for the instruction
    TEST_ASSERT_EQ_U32(hook_calls, 1);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x0100);
    fixture_destroy();
}
TEST_CASE(fetch_hook_is_not_asked_with_paging_on) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values, the same linear address now maps to ordinary memory
    hook_calls = 0;
    cpu.hooks.code_fetch_hook = counting_fetch_hook;
    segment_load_real_mode(&cpu, SEG_CS, 0xF000);
    cpu.eip = 0x0100;
    enable_paging(&cpu, 0);
    map_page(&cpu, 0x000F0000, FRAME, SUP_RW, SUP_RW);
    mem_write8(cpu.mem, FRAME + 0x100, 0x90);               // NOP

    cpu_step(&cpu);

    // Expected: the instruction in the mapped frame runs
    TEST_ASSERT_EQ_U32(hook_calls, 0);
    TEST_ASSERT_EQ_U32(cpu.eip, 0x0101);
    fixture_destroy();
}
TEST_CASE(reserved_bits_ignored_on_i386_fault_when_gated) {
    TEST_SKIP(M7);
}
TEST_CASE(invlpg_flushes_single_entry_when_gated) {
    TEST_SKIP(M3);
}

TEST_MAIN_BEGIN("paging")
TEST_RUN(two_level_walk_produces_frame_plus_offset);
TEST_RUN(every_offset_of_the_page_lands_in_the_same_frame);
TEST_RUN(not_present_directory_entry_raises_pf_with_p0_and_cr2);
TEST_RUN(not_present_raises_pf_with_p0_and_cr2);
TEST_RUN(not_present_from_user_mode_reports_us);
TEST_RUN(not_present_page_is_walked_again_after_the_handler_maps_it);
TEST_RUN(supervisor_write_to_read_only_allowed_on_i386);
TEST_RUN(supervisor_levels_1_and_2_reach_supervisor_pages);
TEST_RUN(only_cpl_3_is_user_mode);
TEST_RUN(user_read_of_supervisor_page_raises_pf_p1_us);
TEST_RUN(user_write_to_supervisor_page_raises_pf_p1_wr_us);
TEST_RUN(user_write_to_read_only_user_page_raises_pf_p1_wr_us);
TEST_RUN(user_reads_and_writes_a_user_page);
TEST_RUN(user_reads_a_read_only_user_page);
TEST_RUN(system_access_at_cpl_3_reaches_a_supervisor_page);
TEST_RUN(user_access_flag_decides_not_the_cpl);
TEST_RUN(fetch_is_checked_like_a_read);
TEST_RUN(accessed_set_on_pde_and_pte_dirty_on_write);
TEST_RUN(accessed_and_dirty_leave_the_other_bits_alone);
TEST_RUN(faulting_access_sets_no_accessed_or_dirty);
TEST_RUN(first_write_after_a_cached_read_sets_dirty);
TEST_RUN(second_access_is_a_tlb_hit);
TEST_RUN(cached_page_still_refuses_a_user_write);
TEST_RUN(cached_supervisor_page_still_refuses_a_user_read);
TEST_RUN(write_fault_on_a_cached_page_is_retried_against_the_new_entry);
TEST_RUN(cached_translation_is_used_until_a_flush);
TEST_RUN(mov_cr3_flushes_tlb);
TEST_RUN(cr3_keeps_only_the_directory_base);
TEST_RUN(cr0_pg_change_flushes_tlb);
TEST_RUN(flush_page_drops_that_page_only);
TEST_RUN(flush_page_keeps_another_page_in_the_same_slot);
TEST_RUN(two_pages_in_the_same_slot_translate_to_their_own_frames);
TEST_RUN(nofault_returns_the_address_of_a_mapped_page);
TEST_RUN(nofault_refuses_without_raising_or_touching_state);
TEST_RUN(nofault_sets_no_accessed_or_dirty_and_caches_nothing);
TEST_RUN(nofault_with_paging_off_returns_the_linear_address);
TEST_RUN(linear_read_inside_one_page_goes_through_the_tables);
TEST_RUN(linear_read_across_pages_joins_two_frames);
TEST_RUN(linear_write_across_pages_splits_into_two_frames);
TEST_RUN(linear_read_across_pages_faults_with_the_second_page_in_cr2);
TEST_RUN(linear_write_across_pages_changes_nothing_when_the_second_page_faults);
TEST_RUN(linear_access_with_paging_off_uses_the_address_as_is);
TEST_RUN(write_bytes_across_pages_lands_in_each_frame);
TEST_RUN(write_bytes_changes_nothing_when_a_later_page_faults);
TEST_RUN(read_bytes_across_pages_collects_from_each_frame);
TEST_RUN(cr0_keeps_only_the_386_bits);
TEST_RUN(cr0_pg_without_pe_raises_gp_0_and_keeps_cr0);
TEST_RUN(cr0_write_that_keeps_pg_keeps_the_tlb);
TEST_RUN(reset_drops_cached_translations);
TEST_RUN(mov_to_cr3_loads_the_base_and_flushes);
TEST_RUN(mov_from_cr_reads_cr0_cr2_and_cr3);
TEST_RUN(mov_to_cr2_writes_all_32_bits);
TEST_RUN(mov_cr_ignores_the_mod_bits);
TEST_RUN(mov_cr1_raises_ud);
TEST_RUN(mov_cr0_sets_pg_and_the_next_fetch_is_translated);
TEST_RUN(fetch_hook_is_asked_in_the_rom_range_with_paging_off);
TEST_RUN(fetch_hook_is_not_asked_with_paging_on);
TEST_RUN(reserved_bits_ignored_on_i386_fault_when_gated);
TEST_RUN(invlpg_flushes_single_entry_when_gated);
TEST_MAIN_END()
