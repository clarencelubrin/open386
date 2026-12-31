/********************************************* Machine Tests *********************************************
 * @file test_machine.c
 * @author Lubrin, Clarence, U.
 * @details Run loop tests: the cycle-limited run a frame-driven host uses, a halted guest inside it,
 *          and the ways the machine stops.
 */
#include "test.h"
#include "machine/machine.h"
#include "cpu/flags.h"

#define CODE_BASE   0x1000u     // where the test program is placed, in conventional memory

static Machine m;

/* a headless machine after POST, in real mode, about to execute `code` at 0000:1000 */
static void machine_with_code(const u8 *code, u32 length) {
    Config cfg;
    config_set_defaults(&cfg);
    cfg.display = DISPLAY_NONE;

    memset(&m, 0, sizeof m);
    if(machine_create(&m, &cfg) != 0) {
        printf("machine fixture: machine_create failed\n");
        exit(1);
    }
    machine_reset(&m);
    for(u32 i = 0; i < length; i++)
        mem_write8(&m.mem, CODE_BASE + i, code[i]);
    m.cpu.seg[SEG_CS].selector = 0;
    m.cpu.seg[SEG_CS].base = 0;
    m.cpu.eip = CODE_BASE;
    m.cpu.halted = false;
    machine_start(&m);
}

TEST_CASE(run_cycles_returns_at_the_limit) {
    // jmp $
    static const u8 code[] = { 0xEB, 0xFE };
    machine_with_code(code, sizeof code);
    u64 start = m.clock;

    bool alive = machine_run_cycles(&m, 1000);

    // still running, and no further than one instruction past the limit
    TEST_ASSERT(alive);
    TEST_ASSERT(m.clock >= start + 1000);
    TEST_ASSERT(m.clock < start + 1000 + 16);
    TEST_ASSERT_EQ_U32(m.cpu.eip, CODE_BASE);
    machine_destroy(&m);
}
TEST_CASE(run_cycles_continues_where_it_stopped) {
    // inc ax ; jmp $-1
    static const u8 code[] = { 0x40, 0xEB, 0xFD };
    machine_with_code(code, sizeof code);
    m.cpu.gpr[REG_EAX] = 0;

    // ten short runs execute as much as one long run
    for(int i = 0; i < 10; i++)
        machine_run_cycles(&m, 100);
    u32 in_pieces = m.cpu.gpr[REG_EAX] & 0xFFFF;
    machine_destroy(&m);

    machine_with_code(code, sizeof code);
    m.cpu.gpr[REG_EAX] = 0;
    machine_run_cycles(&m, 1000);
    u32 at_once = m.cpu.gpr[REG_EAX] & 0xFFFF;

    TEST_ASSERT(at_once > 0);
    TEST_ASSERT(in_pieces + 10 >= at_once && in_pieces <= at_once + 10);    // each run may end one instruction late
    machine_destroy(&m);
}
TEST_CASE(halted_guest_sleeps_only_to_the_limit) {
    // sti ; hlt
    static const u8 code[] = { 0xFB, 0xF4 };
    machine_with_code(code, sizeof code);
    machine_run_cycles(&m, 16);
    TEST_ASSERT(m.cpu.halted);

    // the next timer is far beyond this run
    u64 start = m.clock;
    u64 deadline = machine_next_deadline(&m);
    TEST_ASSERT(deadline > start + 5000);

    bool alive = machine_run_cycles(&m, 5000);

    // the clock stops exactly at the limit, not at the timer
    TEST_ASSERT(alive);
    TEST_ASSERT(m.clock == start + 5000);
    TEST_ASSERT(m.cpu.halted);
    TEST_ASSERT(machine_next_deadline(&m) == deadline);
    machine_destroy(&m);
}
TEST_CASE(halted_guest_wakes_at_its_timer) {
    // sti ; hlt ; jmp $
    static const u8 code[] = { 0xFB, 0xF4, 0xEB, 0xFE };
    machine_with_code(code, sizeof code);
    machine_run_cycles(&m, 16);
    TEST_ASSERT(m.cpu.halted);
    u64 deadline = machine_next_deadline(&m);

    // sleep in several runs, the last one crosses the timer
    bool alive = true;
    while(alive && m.clock < deadline + 1000)
        alive = machine_run_cycles(&m, 100000);

    // IRQ0 woke the CPU and its handler returned behind the HLT
    TEST_ASSERT(alive);
    TEST_ASSERT(!m.cpu.halted);
    TEST_ASSERT_EQ_U32(m.cpu.eip, CODE_BASE + 2);
    machine_destroy(&m);
}
TEST_CASE(dead_halt_stops_the_machine) {
    // cli ; hlt
    static const u8 code[] = { 0xFA, 0xF4 };
    machine_with_code(code, sizeof code);

    bool alive = machine_run_cycles(&m, 1000);

    TEST_ASSERT(!alive);
    TEST_ASSERT_EQ_U32(m.exit_code, MACHINE_EXIT_DEAD_HALT);

    // a stopped machine stays stopped and its clock stands still
    u64 stopped_at = m.clock;
    TEST_ASSERT(!machine_run_cycles(&m, 1000));
    TEST_ASSERT(m.clock == stopped_at);
    machine_destroy(&m);
}
TEST_CASE(machine_run_returns_the_exit_code) {
    // cli ; hlt
    static const u8 code[] = { 0xFA, 0xF4 };
    machine_with_code(code, sizeof code);

    int rc = machine_run(&m);

    TEST_ASSERT_EQ_U32(rc, MACHINE_EXIT_DEAD_HALT);
    machine_destroy(&m);
}
TEST_CASE(max_instructions_counts_across_runs) {
    // jmp $
    static const u8 code[] = { 0xEB, 0xFE };
    machine_with_code(code, sizeof code);
    m.cfg.max_instructions = 250;

    // the limit is for the whole session, not for each run
    TEST_ASSERT(machine_run_cycles(&m, 100));
    TEST_ASSERT(machine_run_cycles(&m, 100));
    TEST_ASSERT(!machine_run_cycles(&m, 100));
    TEST_ASSERT(m.executed == 250);
    TEST_ASSERT_EQ_U32(m.exit_code, MACHINE_EXIT_OK);
    machine_destroy(&m);
}
TEST_CASE(frame_polls_input_once_and_restores_polling) {
    // jmp $
    static const u8 code[] = { 0xEB, 0xFE };
    machine_with_code(code, sizeof code);

    // inside a frame the loop never polls the front end on its own
    machine_frame_begin(&m);
    TEST_ASSERT(m.next_ui_poll == UINT64_MAX);
    TEST_ASSERT(machine_run_cycles(&m, 3 * MACHINE_UI_POLL_CYCLES));
    TEST_ASSERT(m.next_ui_poll == UINT64_MAX);

    // after it machine_run would poll again right away
    machine_frame_end(&m);
    TEST_ASSERT(m.next_ui_poll == m.clock);
    machine_destroy(&m);
}

TEST_MAIN_BEGIN("machine")
TEST_RUN(run_cycles_returns_at_the_limit);
TEST_RUN(run_cycles_continues_where_it_stopped);
TEST_RUN(halted_guest_sleeps_only_to_the_limit);
TEST_RUN(halted_guest_wakes_at_its_timer);
TEST_RUN(dead_halt_stops_the_machine);
TEST_RUN(machine_run_returns_the_exit_code);
TEST_RUN(max_instructions_counts_across_runs);
TEST_RUN(frame_polls_input_once_and_restores_polling);
TEST_MAIN_END()
