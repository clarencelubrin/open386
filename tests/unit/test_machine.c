/********************************************* Machine Tests *********************************************
 * @file test_machine.c
 * @author Lubrin, Clarence, U.
 * @details Run loop tests: the cycle-limited run a frame-driven host uses, a halted guest inside it,
 *          the ways the machine stops, and the cached deadline of the timer queue.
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

/* the earliest deadline found by looking at the timers themselves, not at the cached value */
static u64 searched_deadline(void) {
    u64 best = UINT64_MAX;
    for(int i = 0; i < MACHINE_MAX_TIMERS; i++)
        if(m.timers[i].active && m.timers[i].deadline < best)
            best = m.timers[i].deadline;
    return best;
}
static int fired;           // times a test timer went off
static int periodic_id;     // id of the timer fire_periodic arms again

/* a timer that goes off once and stays off */
static void fire_once(void *ctx, u64 now) {
    fired++;
}
/* a timer that arms itself again 100 cycles later */
static void fire_periodic(void *ctx, u64 now) {
    fired++;
    machine_arm_timer(ctx, periodic_id, now + 100);
}

TEST_CASE(deadline_matches_the_timers_after_reset) {
    // jmp $
    static const u8 code[] = { 0xEB, 0xFE };
    machine_with_code(code, sizeof code);

    // reset armed the device timers
    TEST_ASSERT(machine_next_deadline(&m) != UINT64_MAX);
    TEST_ASSERT(machine_next_deadline(&m) == searched_deadline());
    machine_destroy(&m);
}
TEST_CASE(arming_an_earlier_timer_lowers_the_deadline) {
    // jmp $
    static const u8 code[] = { 0xEB, 0xFE };
    machine_with_code(code, sizeof code);
    int id = machine_add_timer(&m, fire_once, &m, "test");
    TEST_ASSERT(m.clock + 100 < machine_next_deadline(&m));

    machine_arm_timer(&m, id, m.clock + 100);

    TEST_ASSERT(machine_next_deadline(&m) == m.clock + 100);
    machine_destroy(&m);
}
TEST_CASE(arming_a_later_timer_keeps_the_deadline) {
    // jmp $
    static const u8 code[] = { 0xEB, 0xFE };
    machine_with_code(code, sizeof code);
    int id = machine_add_timer(&m, fire_once, &m, "test");
    u64 before = machine_next_deadline(&m);

    machine_arm_timer(&m, id, before + 1000);

    TEST_ASSERT(machine_next_deadline(&m) == before);
    machine_destroy(&m);
}
TEST_CASE(rearming_the_earliest_later_raises_the_deadline) {
    // jmp $
    static const u8 code[] = { 0xEB, 0xFE };
    machine_with_code(code, sizeof code);
    int id = machine_add_timer(&m, fire_once, &m, "test");
    u64 device_deadline = machine_next_deadline(&m);
    machine_arm_timer(&m, id, m.clock + 100);

    // later, but still the earliest
    machine_arm_timer(&m, id, m.clock + 5000);
    TEST_ASSERT(machine_next_deadline(&m) == m.clock + 5000);

    // later than the device timers, which are the earliest again
    machine_arm_timer(&m, id, device_deadline + 1000);
    TEST_ASSERT(machine_next_deadline(&m) == device_deadline);
    machine_destroy(&m);
}
TEST_CASE(cancelling_the_earliest_falls_back_to_the_next) {
    // jmp $
    static const u8 code[] = { 0xEB, 0xFE };
    machine_with_code(code, sizeof code);
    int id = machine_add_timer(&m, fire_once, &m, "test");
    u64 device_deadline = machine_next_deadline(&m);
    machine_arm_timer(&m, id, m.clock + 100);

    machine_cancel_timer(&m, id);

    TEST_ASSERT(machine_next_deadline(&m) == device_deadline);
    TEST_ASSERT(machine_next_deadline(&m) == searched_deadline());
    machine_destroy(&m);
}
TEST_CASE(no_active_timer_means_no_deadline) {
    // jmp $
    static const u8 code[] = { 0xEB, 0xFE };
    machine_with_code(code, sizeof code);

    machine_cancel_timer(&m, m.pit_timer);
    machine_cancel_timer(&m, m.fdc_timer);
    machine_cancel_timer(&m, m.cmos_timer);

    TEST_ASSERT(searched_deadline() == UINT64_MAX);
    TEST_ASSERT(machine_next_deadline(&m) == UINT64_MAX);

    // and the run loop never looks for timers to fire
    TEST_ASSERT(machine_run_cycles(&m, 1000));
    TEST_ASSERT(machine_next_deadline(&m) == UINT64_MAX);
    machine_destroy(&m);
}
TEST_CASE(timer_that_fires_once_leaves_the_deadline) {
    // jmp $
    static const u8 code[] = { 0xEB, 0xFE };
    machine_with_code(code, sizeof code);
    int id = machine_add_timer(&m, fire_once, &m, "test");
    u64 device_deadline = machine_next_deadline(&m);
    u64 due = m.clock + 100;
    machine_arm_timer(&m, id, due);
    fired = 0;

    // not before its time
    machine_run_cycles(&m, 50);
    TEST_ASSERT_EQ_U32(fired, 0);

    // once, at its time, and its deadline is gone from the cache
    machine_run_cycles(&m, 100);
    TEST_ASSERT_EQ_U32(fired, 1);
    TEST_ASSERT(!m.timers[id].active);
    TEST_ASSERT(machine_next_deadline(&m) == device_deadline);

    // never again
    machine_run_cycles(&m, 1000);
    TEST_ASSERT_EQ_U32(fired, 1);
    TEST_ASSERT(machine_next_deadline(&m) == searched_deadline());
    machine_destroy(&m);
}
TEST_CASE(timer_that_rearms_itself_keeps_firing) {
    // jmp $
    static const u8 code[] = { 0xEB, 0xFE };
    machine_with_code(code, sizeof code);
    periodic_id = machine_add_timer(&m, fire_periodic, &m, "test");
    machine_arm_timer(&m, periodic_id, m.clock + 100);
    fired = 0;

    machine_run_cycles(&m, 1050);

    // every 100 cycles, and the cache holds its next turn
    TEST_ASSERT_EQ_U32(fired, 10);
    TEST_ASSERT(m.timers[periodic_id].active);
    TEST_ASSERT(machine_next_deadline(&m) == m.timers[periodic_id].deadline);
    TEST_ASSERT(machine_next_deadline(&m) == searched_deadline());
    machine_destroy(&m);
}
TEST_CASE(device_timers_keep_the_deadline_current) {
    // sti ; jmp $
    static const u8 code[] = { 0xFB, 0xEB, 0xFE };
    machine_with_code(code, sizeof code);
    u64 first = machine_next_deadline(&m);

    // run across several device timer events, the cache follows each one
    int count_wrong = 0;
    for(int i = 0; i < 40; i++) {
        machine_run_cycles(&m, 250000);
        if(machine_next_deadline(&m) != searched_deadline()) count_wrong++;
        if(machine_next_deadline(&m) <= m.clock) count_wrong++;     // nothing due is left waiting
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT(machine_next_deadline(&m) > first);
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
TEST_RUN(deadline_matches_the_timers_after_reset);
TEST_RUN(arming_an_earlier_timer_lowers_the_deadline);
TEST_RUN(arming_a_later_timer_keeps_the_deadline);
TEST_RUN(rearming_the_earliest_later_raises_the_deadline);
TEST_RUN(cancelling_the_earliest_falls_back_to_the_next);
TEST_RUN(no_active_timer_means_no_deadline);
TEST_RUN(timer_that_fires_once_leaves_the_deadline);
TEST_RUN(timer_that_rearms_itself_keeps_firing);
TEST_RUN(device_timers_keep_the_deadline_current);
TEST_MAIN_END()
