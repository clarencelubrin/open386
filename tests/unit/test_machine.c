/********************************************* Machine Tests *********************************************
 * @file test_machine.c
 * @author Lubrin, Clarence, U.
 * @details Run loop tests: the cycle-limited run a frame-driven host uses, a halted guest inside it,
 *          the ways the machine stops, the cached deadline of the timer queue, a changed core clock,
 *          and the skip over a guest that only polls the BIOS clock.
 */
#include "test.h"
#include "machine/machine.h"
#include "cpu/flags.h"
#include "ui/display.h"
#include <stdlib.h>
#include <unistd.h>

#define CODE_BASE   0x1000u     // where the test program is placed, in conventional memory

static Machine m;

/* put `code` at 0000:1000 and point the CPU at it */
static void place_code(const u8 *code, u32 length) {
    for(u32 i = 0; i < length; i++)
        mem_write8(&m.mem, CODE_BASE + i, code[i]);
    m.cpu.seg[SEG_CS].selector = 0;
    m.cpu.seg[SEG_CS].base = 0;
    m.cpu.eip = CODE_BASE;
    m.cpu.halted = false;
    machine_start(&m);
}
static bool fixture_idle_skip;      // the next machine is built with -idle-skip

/* a headless machine after POST, in real mode, about to execute `code` at 0000:1000 */
static void machine_with_code(const u8 *code, u32 length) {
    Config cfg;
    config_set_defaults(&cfg);
    cfg.display = DISPLAY_NONE;
    cfg.idle_skip = fixture_idle_skip;
    fixture_idle_skip = false;
    cfg.max_instructions = 1ull << 62;      // never reached, it is there so that m.executed counts

    memset(&m, 0, sizeof m);
    if(machine_create(&m, &cfg) != 0) {
        printf("machine fixture: machine_create failed\n");
        exit(1);
    }
    machine_reset(&m);
    place_code(code, length);
}
/* the same machine reset at another core clock, about to execute `code` again */
static void machine_restart_at_mhz(u32 mhz, const u8 *code, u32 length) {
    machine_set_core_mhz(&m, mhz);
    machine_reset(&m);
    place_code(code, length);
}
/* BIOS timer ticks the guest counted while it ran for one guest second */
static u32 bios_ticks_in_a_second(void) {
    u32 before = mem_read32(&m.mem, 0x46C);
    machine_run_cycles(&m, m.core_hz);
    return mem_read32(&m.mem, 0x46C) - before;
}

#define DISK_720K   737280u
#define DISK_1440K  1474560u

static char disk_path[3][64];

/* an empty floppy image of `size` bytes kept as disk `i` */
static void make_disk(u8 i, u32 size) {
    strcpy(disk_path[i], "/tmp/open386_swap_XXXXXX");
    int fd = mkstemp(disk_path[i]);
    if(fd < 0 || ftruncate(fd, size) != 0) {
        printf("machine fixture: cannot make a floppy image\n");
        exit(1);
    }
    close(fd);
}
/* a headless machine given `count` disks for drive A, 1.44 MB first and then 720 KB and 1.44 MB in turn */
static void machine_with_disks(u8 count) {
    Config cfg;
    config_set_defaults(&cfg);
    cfg.display = DISPLAY_NONE;
    for(u8 i=0; i<count; i++) {
        make_disk(i, (i & 1) ? DISK_720K : DISK_1440K);
        cfg.floppy_a_list[cfg.floppy_a_count++] = disk_path[i];
    }
    cfg.floppy_a_path = disk_path[0];

    memset(&m, 0, sizeof m);
    if(machine_create(&m, &cfg) != 0) {
        printf("machine fixture: machine_create failed\n");
        exit(1);
    }
    machine_reset(&m);
}
/* destroy the machine and remove its disks */
static void remove_disks(u8 count) {
    machine_destroy(&m);
    for(u8 i=0; i<count; i++)
        remove(disk_path[i]);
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
TEST_CASE(core_mhz_sets_the_cycles_in_a_second) {
    // jmp $
    static const u8 code[] = { 0xEB, 0xFE };
    machine_with_code(code, sizeof code);
    TEST_ASSERT(machine_cycles_from_ns(&m, 1000000000ull) == 33000000);

    machine_restart_at_mhz(4, code, sizeof code);

    TEST_ASSERT_EQ_U32(m.core_hz, 4000000);
    TEST_ASSERT(machine_cycles_from_ns(&m, 1000000000ull) == 4000000);
    TEST_ASSERT(machine_cycles_from_pit_ticks(&m, 1193182) == 4000000);
    machine_destroy(&m);
}
TEST_CASE(core_mhz_reaches_the_timed_devices) {
    // jmp $
    static const u8 code[] = { 0xEB, 0xFE };
    machine_with_code(code, sizeof code);

    machine_restart_at_mhz(4, code, sizeof code);

    TEST_ASSERT_EQ_U32(m.pit.core_hz, 4000000);
    TEST_ASSERT_EQ_U32(m.cmos.core_hz, 4000000);
    TEST_ASSERT_EQ_U32(m.vga.core_hz, 4000000);
    machine_destroy(&m);
}
TEST_CASE(lower_core_mhz_brings_the_timer_sooner) {
    // jmp $
    static const u8 code[] = { 0xEB, 0xFE };
    machine_with_code(code, sizeof code);
    u64 at_33 = m.timers[m.pit_timer].deadline - m.clock;

    machine_restart_at_mhz(4, code, sizeof code);
    u64 at_4 = m.timers[m.pit_timer].deadline - m.clock;

    // the same guest time, in cycles of a clock 4/33 as fast
    TEST_ASSERT(m.timers[m.pit_timer].active);
    TEST_ASSERT(at_4 < at_33);
    TEST_ASSERT(at_4 >= at_33 * 4 / 33 - 1 && at_4 <= at_33 * 4 / 33 + 1);
    TEST_ASSERT(machine_next_deadline(&m) == searched_deadline());
    machine_destroy(&m);
}
TEST_CASE(guest_second_has_the_same_ticks_at_any_core_mhz) {
    // sti ; jmp $
    static const u8 code[] = { 0xFB, 0xEB, 0xFE };
    machine_with_code(code, sizeof code);

    // 18.2 timer interrupts a second, whatever the clock
    TEST_ASSERT_EQ_U32(bios_ticks_in_a_second(), 18);

    machine_restart_at_mhz(4, code, sizeof code);
    TEST_ASSERT_EQ_U32(bios_ticks_in_a_second(), 18);

    machine_restart_at_mhz(66, code, sizeof code);
    TEST_ASSERT_EQ_U32(bios_ticks_in_a_second(), 18);
    machine_destroy(&m);
}
TEST_CASE(clock_runs_on_after_a_core_mhz_change) {
    // inc ax ; jmp $-1
    static const u8 code[] = { 0x40, 0xEB, 0xFD };
    machine_with_code(code, sizeof code);
    machine_run_cycles(&m, 1000);
    u64 clock_before = m.clock;

    machine_restart_at_mhz(4, code, sizeof code);

    // the clock goes on, it never runs backwards under the devices
    TEST_ASSERT(m.clock == clock_before);
    TEST_ASSERT(machine_run_cycles(&m, 1000));
    TEST_ASSERT(m.clock == clock_before + 1000);
    machine_destroy(&m);
}

// sti ; again: mov ah, 0 ; int 1Ah ; jmp again
static const u8 poll_loop[] = { 0xFB, 0xB4, 0x00, 0xCD, 0x1A, 0xEB, 0xFA };

TEST_CASE(polling_guest_skips_to_its_tick) {
    fixture_idle_skip = true;
    machine_with_code(poll_loop, sizeof poll_loop);

    // one guest second
    u32 ticks = bios_ticks_in_a_second();

    // every tick arrived, and the time between them cost next to nothing
    TEST_ASSERT_EQ_U32(ticks, 18);
    TEST_ASSERT(m.executed < 2000);
    machine_destroy(&m);
}
TEST_CASE(polling_guest_is_not_skipped_by_default) {
    machine_with_code(poll_loop, sizeof poll_loop);

    machine_run_cycles(&m, 500000);

    TEST_ASSERT(m.executed == 500000);
    TEST_ASSERT(!m.idle_wait);
    machine_destroy(&m);
}
TEST_CASE(idle_skip_stops_at_the_run_limit) {
    fixture_idle_skip = true;
    machine_with_code(poll_loop, sizeof poll_loop);
    u64 start = m.clock;

    // shorter than the way to the next tick: the skip ends where the run ends
    TEST_ASSERT(machine_run_cycles(&m, 1000));
    TEST_ASSERT(m.clock == start + 1000);
    TEST_ASSERT(m.executed < 1000);

    // and the next run carries on from there
    TEST_ASSERT(machine_run_cycles(&m, 1000));
    TEST_ASSERT(m.clock == start + 2000);
    machine_destroy(&m);
}
TEST_CASE(idle_skip_leaves_a_guest_with_interrupts_off) {
    // cli ; again: mov ah, 0 ; int 1Ah ; jmp again
    static const u8 code[] = { 0xFA, 0xB4, 0x00, 0xCD, 0x1A, 0xEB, 0xFA };
    fixture_idle_skip = true;
    machine_with_code(code, sizeof code);

    // its tick can never come, so time must not race ahead of it
    machine_run_cycles(&m, 100000);

    TEST_ASSERT(m.executed == 100000);
    machine_destroy(&m);
}
TEST_CASE(idle_skip_leaves_a_loop_that_does_work) {
    // sti ; again: mov cx, 100 ; loop $ ; mov ah, 0 ; int 1Ah ; jmp again
    static const u8 code[] = { 0xFB, 0xB9, 0x64, 0x00, 0xE2, 0xFE, 0xB4, 0x00, 0xCD, 0x1A, 0xEB, 0xF5 };
    fixture_idle_skip = true;
    machine_with_code(code, sizeof code);

    machine_run_cycles(&m, 100000);

    // no cycle was skipped: the clock moved only by what ran
    TEST_ASSERT(m.executed == 100000);
    machine_destroy(&m);
}
TEST_CASE(idle_skip_gives_the_guest_each_tick_once) {
    // sti ; xor bx, bx ; again: mov ah, 0 ; int 1Ah ; cmp dx, si ; je again ; mov si, dx ; inc bx ; jmp again
    static const u8 code[] = { 0xFB, 0x31, 0xDB, 0xB4, 0x00, 0xCD, 0x1A, 0x39, 0xF2, 0x74, 0xF8,
                               0x89, 0xD6, 0x43, 0xEB, 0xF3 };
    fixture_idle_skip = true;
    machine_with_code(code, sizeof code);
    m.cpu.gpr[REG_ESI] = mem_read16(&m.mem, 0x46C);     // the count the guest starts from

    // ten guest seconds
    machine_run_cycles(&m, (u64) m.core_hz * 10);

    // BX counted the changes the guest saw: 18.2 a second
    TEST_ASSERT_EQ_U32(m.cpu.gpr[REG_EBX] & 0xFFFF, 182);
    machine_destroy(&m);
}

// mov dx, 3DAh ; xor bx, bx
// live:  in al, dx ; test al, 8 ; jnz live         wait for the retrace under way to end
// blank: in al, dx ; test al, 8 ; jz blank         then for the next one to start
// inc bx ; jmp live                                BX counts the retraces
static const u8 retrace_loop[] = { 0xBA, 0xDA, 0x03, 0x31, 0xDB,
                                   0xEC, 0xA8, 0x08, 0x75, 0xFB,
                                   0xEC, 0xA8, 0x08, 0x74, 0xFB,
                                   0x43, 0xEB, 0xF3 };

TEST_CASE(retrace_polling_guest_skips_to_the_retrace) {
    fixture_idle_skip = true;
    machine_with_code(retrace_loop, sizeof retrace_loop);

    // one guest second of the 70 Hz text mode
    machine_run_cycles(&m, m.core_hz);

    // every retrace was seen, and the time between them cost next to nothing
    u32 seen = m.cpu.gpr[REG_EBX] & 0xFFFF;
    TEST_ASSERT(seen == 69 || seen == 70);
    TEST_ASSERT(m.executed < m.core_hz / 20);
    machine_destroy(&m);
}
TEST_CASE(retrace_polling_guest_is_not_skipped_by_default) {
    machine_with_code(retrace_loop, sizeof retrace_loop);

    // a tenth of a guest second
    machine_run_cycles(&m, m.core_hz / 10);

    u32 seen = m.cpu.gpr[REG_EBX] & 0xFFFF;
    TEST_ASSERT(seen == 6 || seen == 7);
    TEST_ASSERT(m.executed == m.core_hz / 10);
    TEST_ASSERT(!m.idle_wait);
    machine_destroy(&m);
}
TEST_CASE(retrace_skip_sees_the_same_retraces_as_no_skip) {
    u32 seen[2];
    for(u8 skip=0; skip<2; skip++) {
        fixture_idle_skip = skip;
        machine_with_code(retrace_loop, sizeof retrace_loop);
        machine_run_cycles(&m, m.core_hz / 5);
        seen[skip] = m.cpu.gpr[REG_EBX] & 0xFFFF;
        machine_destroy(&m);
    }
    TEST_ASSERT_EQ_U32(seen[1], seen[0]);
}
TEST_CASE(retrace_skip_stops_at_the_run_limit) {
    fixture_idle_skip = true;
    machine_with_code(retrace_loop, sizeof retrace_loop);
    u64 start = m.clock;

    // shorter than a scanline: the skip ends where the run ends
    TEST_ASSERT(machine_run_cycles(&m, 200));
    TEST_ASSERT(m.clock == start + 200);
    TEST_ASSERT(m.executed < 200);

    // and the next run carries on from there
    TEST_ASSERT(machine_run_cycles(&m, 200));
    TEST_ASSERT(m.clock == start + 400);
    machine_destroy(&m);
}
TEST_CASE(retrace_skip_keeps_the_timer_ticking) {
    // sti, then the retrace loop
    u8 code[1 + sizeof retrace_loop] = { 0xFB };
    memcpy(code + 1, retrace_loop, sizeof retrace_loop);
    fixture_idle_skip = true;
    machine_with_code(code, sizeof code);

    // one guest second: the skips never jump over a tick of the BIOS clock
    u32 ticks = bios_ticks_in_a_second();

    TEST_ASSERT_EQ_U32(ticks, 18);
    machine_destroy(&m);
}
TEST_CASE(retrace_skip_works_with_interrupts_off) {
    // cli, then the retrace loop
    u8 code[1 + sizeof retrace_loop] = { 0xFA };
    memcpy(code + 1, retrace_loop, sizeof retrace_loop);
    fixture_idle_skip = true;
    machine_with_code(code, sizeof code);

    // the beam moves whether or not interrupts are on
    machine_run_cycles(&m, m.core_hz / 10);

    u32 seen = m.cpu.gpr[REG_EBX] & 0xFFFF;
    TEST_ASSERT(seen == 6 || seen == 7);
    TEST_ASSERT(m.executed < m.core_hz / 200);
    machine_destroy(&m);
}

TEST_CASE(next_floppy_puts_the_second_disk_in) {
    // Initial values
    machine_with_disks(2);
    m.fdc.drives[0].disk_changed = false;       // as after the guest has used the first disk

    int code = machine_next_floppy(&m);

    // Expected
    TEST_ASSERT_EQ_U32(code, 0);
    TEST_ASSERT_EQ_U32(m.floppy_index, 1);
    TEST_ASSERT_EQ_U32(m.fdc.drives[0].image_size, DISK_720K);
    TEST_ASSERT(m.fdc.drives[0].disk_changed);  // the guest is told through the change line
    remove_disks(2);
}
TEST_CASE(next_floppy_returns_to_the_first_disk) {
    // Initial values
    machine_with_disks(3);

    machine_next_floppy(&m);
    machine_next_floppy(&m);
    int code = machine_next_floppy(&m);         // past the last one

    // Expected
    TEST_ASSERT_EQ_U32(code, 0);
    TEST_ASSERT_EQ_U32(m.floppy_index, 0);
    TEST_ASSERT_EQ_U32(m.fdc.drives[0].image_size, DISK_1440K);
    remove_disks(3);
}
TEST_CASE(next_floppy_needs_a_second_disk) {
    // Initial values
    machine_with_disks(1);
    m.fdc.drives[0].disk_changed = false;

    int code = machine_next_floppy(&m);

    // Expected
    TEST_ASSERT(code != 0);
    TEST_ASSERT_EQ_U32(m.floppy_index, 0);
    TEST_ASSERT(m.fdc.drives[0].present);
    TEST_ASSERT(!m.fdc.drives[0].disk_changed); // the drive was not touched
    remove_disks(1);
}
TEST_CASE(next_floppy_keeps_the_disk_when_refused) {
    // Initial values
    machine_with_disks(2);
    remove(disk_path[1]);                       // the second image is gone from the host

    int code = machine_next_floppy(&m);

    // Expected
    TEST_ASSERT(code != 0);
    TEST_ASSERT_EQ_U32(m.floppy_index, 0);
    TEST_ASSERT(m.fdc.drives[0].present);
    TEST_ASSERT_EQ_U32(m.fdc.drives[0].image_size, DISK_1440K);
    remove_disks(2);
}
TEST_CASE(swap_key_of_the_display_changes_the_disk) {
    // Initial values
    static const u8 code[] = { 0xEB, 0xFE };    // jmp $
    machine_with_disks(2);
    place_code(code, sizeof code);
    m.display->swap_floppy = true;              // what the front end sets for its swap key

    machine_frame_begin(&m);

    // Expected
    TEST_ASSERT_EQ_U32(m.floppy_index, 1);
    TEST_ASSERT(!m.display->swap_floppy);
    remove_disks(2);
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
TEST_RUN(core_mhz_sets_the_cycles_in_a_second);
TEST_RUN(core_mhz_reaches_the_timed_devices);
TEST_RUN(lower_core_mhz_brings_the_timer_sooner);
TEST_RUN(guest_second_has_the_same_ticks_at_any_core_mhz);
TEST_RUN(clock_runs_on_after_a_core_mhz_change);
TEST_RUN(polling_guest_skips_to_its_tick);
TEST_RUN(polling_guest_is_not_skipped_by_default);
TEST_RUN(idle_skip_stops_at_the_run_limit);
TEST_RUN(idle_skip_leaves_a_guest_with_interrupts_off);
TEST_RUN(idle_skip_leaves_a_loop_that_does_work);
TEST_RUN(idle_skip_gives_the_guest_each_tick_once);
TEST_RUN(retrace_polling_guest_skips_to_the_retrace);
TEST_RUN(retrace_polling_guest_is_not_skipped_by_default);
TEST_RUN(retrace_skip_sees_the_same_retraces_as_no_skip);
TEST_RUN(retrace_skip_stops_at_the_run_limit);
TEST_RUN(retrace_skip_keeps_the_timer_ticking);
TEST_RUN(retrace_skip_works_with_interrupts_off);
TEST_RUN(next_floppy_puts_the_second_disk_in);
TEST_RUN(next_floppy_returns_to_the_first_disk);
TEST_RUN(next_floppy_needs_a_second_disk);
TEST_RUN(next_floppy_keeps_the_disk_when_refused);
TEST_RUN(swap_key_of_the_display_changes_the_disk);
TEST_MAIN_END()
