/********************************************* Machine Tests *********************************************
 * @file test_machine.c
 * @author Lubrin, Clarence, U.
 * @details Run loop tests: the cycle-limited run a frame-driven host uses, a halted guest inside it,
 *          the ways the machine stops, the cached deadline of the timer queue, a changed core clock,
 *          the skip over a guest that only polls the BIOS clock, the pacing of the guest against
 *          the host clock, and the keys a front end holds for the guest.
 */
#include "test.h"
#include "machine/machine.h"
#include "cpu/flags.h"
#include "ui/display.h"
#include "util/hosttime.h"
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
/* a running machine that paces and is level with the host right now */
static void machine_that_paces(void) {
    // jmp $
    static const u8 code[] = { 0xEB, 0xFE };
    machine_with_code(code, sizeof code);
    m.pace_enabled = true;
    m.pace_anchor_clock = m.clock;
    m.pace_anchor_ns = host_now_ns();
    m.pace_lag_count = 0;
    m.pace_warned = false;
}
/* move the host anchor back, as if the host had run `ns` longer than the guest */
static void host_runs_ahead_by(u64 ns) {
    m.pace_anchor_clock = m.clock;
    m.pace_anchor_ns = host_now_ns() - ns;
}
/* run cli then hlt through machine_run, it stops at once on the dead halt */
static void run_to_the_dead_halt(void) {
    static const u8 code[] = { 0xFA, 0xF4 };
    place_code(code, sizeof code);
    machine_run(&m);
}

TEST_CASE(pace_runs_on_when_the_guest_is_level) {
    // Initial values
    u64 sleep_ns = 77;

    enum pace_action action = pace_decide(5000000, 5000000, &sleep_ns);

    // Expected
    TEST_ASSERT(action == PACE_RUN);
    TEST_ASSERT(sleep_ns == 77);                // untouched
}
TEST_CASE(pace_ignores_a_lead_below_the_shortest_sleep) {
    // Initial values
    u64 sleep_ns = 77;
    u64 host_ns = 5000000;
    u64 virt_ns = host_ns + PACE_MIN_SLEEP_NS - 1;

    enum pace_action action = pace_decide(virt_ns, host_ns, &sleep_ns);

    // Expected
    TEST_ASSERT(action == PACE_RUN);
    TEST_ASSERT(sleep_ns == 77);                // untouched
}
TEST_CASE(pace_sleeps_from_the_shortest_sleep_on) {
    // Initial values
    u64 sleep_ns = 0;
    u64 host_ns = 5000000;
    u64 virt_ns = host_ns + PACE_MIN_SLEEP_NS;

    enum pace_action action = pace_decide(virt_ns, host_ns, &sleep_ns);

    // Expected
    TEST_ASSERT(action == PACE_SLEEP);
    TEST_ASSERT(sleep_ns == PACE_MIN_SLEEP_NS);
}
TEST_CASE(pace_sleeps_the_lead_of_the_guest) {
    // Initial values
    u64 sleep_ns = 0;
    u64 host_ns = 20000000;                     // host=20ms
    u64 virt_ns = 25000000;                     // guest=25ms

    enum pace_action action = pace_decide(virt_ns, host_ns, &sleep_ns);

    // Expected
    TEST_ASSERT(action == PACE_SLEEP);
    TEST_ASSERT(sleep_ns == 5000000);           // sleep=5ms
}
TEST_CASE(pace_runs_flat_out_inside_the_lag_cap) {
    // Initial values
    u64 sleep_ns = 77;
    u64 virt_ns = 20000000;

    // Expected
    // behind by half the cap, and behind by exactly the cap
    TEST_ASSERT(pace_decide(virt_ns, virt_ns + PACE_MAX_LAG_NS / 2, &sleep_ns) == PACE_RUN);
    TEST_ASSERT(pace_decide(virt_ns, virt_ns + PACE_MAX_LAG_NS, &sleep_ns) == PACE_RUN);
    TEST_ASSERT(sleep_ns == 77);                // untouched
}
TEST_CASE(pace_resyncs_past_the_lag_cap) {
    // Initial values
    u64 sleep_ns = 77;
    u64 virt_ns = 20000000;

    enum pace_action action = pace_decide(virt_ns, virt_ns + PACE_MAX_LAG_NS + 1, &sleep_ns);

    // Expected
    TEST_ASSERT(action == PACE_RESYNC);
    TEST_ASSERT(sleep_ns == 77);                // untouched
}
TEST_CASE(cycles_to_ns_of_a_guest_second_at_any_core_mhz) {
    // Initial values
    static const u32 mhz[] = { 1, 4, 16, 33, 100, 4000 };
    machine_that_paces();

    // Expected
    // the cycles of one guest second are one second at every speed
    u8 count_wrong = 0;
    for(u8 i=0; i<6; i++) {
        machine_set_core_mhz(&m, mhz[i]);
        if(cycles_to_ns(&m, m.core_hz) != 1000000000ull) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    machine_destroy(&m);
}
TEST_CASE(cycles_to_ns_of_a_part_of_a_second) {
    // Initial values
    machine_that_paces();
    machine_set_core_mhz(&m, 33);

    // Expected
    TEST_ASSERT(cycles_to_ns(&m, 0) == 0);
    TEST_ASSERT(cycles_to_ns(&m, 33) == 1000);                      // 33 cycles=1us
    TEST_ASSERT(cycles_to_ns(&m, m.core_hz / 2) == 500000000ull);   // half a second
    TEST_ASSERT(cycles_to_ns(&m, m.core_hz / 4 * 5) == 1250000000ull);
    machine_destroy(&m);
}
TEST_CASE(cycles_to_ns_of_an_hour_does_not_overflow) {
    // Initial values
    machine_that_paces();
    machine_set_core_mhz(&m, 4000);

    // cycles times a billion would not fit in 64 bits here
    u64 hour = (u64) m.core_hz * 3600;

    // Expected
    TEST_ASSERT(cycles_to_ns(&m, hour) == 3600ull * 1000000000ull);
    TEST_ASSERT(cycles_to_ns(&m, hour + m.core_hz / 2) == 3600ull * 1000000000ull + 500000000ull);
    machine_destroy(&m);
}
TEST_CASE(frame_driven_start_turns_pacing_off) {
    // Initial values
    machine_that_paces();

    machine_start(&m);

    // Expected
    TEST_ASSERT(!m.pace_enabled);
    machine_destroy(&m);
}
TEST_CASE(windowed_run_without_a_limit_is_paced) {
    // Initial values
    machine_that_paces();
    m.pace_enabled = false;
    m.cfg.max_instructions = 0;
    m.display->headless = false;                // as a window would set it

    run_to_the_dead_halt();

    // Expected
    TEST_ASSERT(m.pace_enabled);
    TEST_ASSERT_EQ_U32(m.exit_code, MACHINE_EXIT_DEAD_HALT);
    m.display->headless = true;
    machine_destroy(&m);
}
TEST_CASE(run_with_an_instruction_limit_is_not_paced) {
    // Initial values
    machine_that_paces();
    m.cfg.max_instructions = 1000;
    m.display->headless = false;                // as a window would set it

    run_to_the_dead_halt();

    // Expected
    TEST_ASSERT(!m.pace_enabled);
    m.display->headless = true;
    machine_destroy(&m);
}
TEST_CASE(headless_run_is_not_paced) {
    // Initial values
    machine_that_paces();
    m.cfg.max_instructions = 0;

    run_to_the_dead_halt();

    // Expected
    TEST_ASSERT(m.display->headless);
    TEST_ASSERT(!m.pace_enabled);
    machine_destroy(&m);
}
TEST_CASE(pace_off_leaves_the_anchor) {
    // Initial values
    machine_that_paces();
    m.pace_enabled = false;
    host_runs_ahead_by(2ull * PACE_MAX_LAG_NS);
    u64 anchor_ns = m.pace_anchor_ns;

    machine_pace(&m);

    // Expected
    TEST_ASSERT(m.pace_anchor_ns == anchor_ns);
    TEST_ASSERT_EQ_U32(m.pace_lag_count, 0);
    machine_destroy(&m);
}
TEST_CASE(guest_ahead_sleeps_until_the_host_catches_up) {
    // Initial values
    machine_that_paces();
    m.clock += m.core_hz / 50;                  // the guest is 20ms ahead
    u64 before = host_now_ns();

    machine_pace(&m);

    // Expected
    // most of the lead was slept, the host may wake a little early or late
    u64 slept = host_now_ns() - before;
    TEST_ASSERT(slept >= 15000000);
    TEST_ASSERT_EQ_U32(m.pace_lag_count, 0);
    TEST_ASSERT(m.pace_anchor_clock != m.clock);    // no resync
    machine_destroy(&m);
}
TEST_CASE(guest_far_behind_drops_its_debt) {
    // Initial values
    machine_that_paces();
    host_runs_ahead_by(2ull * PACE_MAX_LAG_NS);
    u64 anchor_ns = m.pace_anchor_ns;
    u64 before = host_now_ns();

    machine_pace(&m);

    // Expected
    // anchored again at now, without sleeping and without a warning yet
    TEST_ASSERT(m.pace_anchor_ns >= before);
    TEST_ASSERT(m.pace_anchor_ns > anchor_ns);
    TEST_ASSERT(m.pace_anchor_clock == m.clock);
    TEST_ASSERT_EQ_U32(m.pace_lag_count, 1);
    TEST_ASSERT(!m.pace_warned);
    machine_destroy(&m);
}
TEST_CASE(host_is_called_slow_after_the_lag_windows) {
    // Initial values
    machine_that_paces();

    // Expected
    // no warning before the last of the windows
    u8 count_wrong = 0;
    for(u8 i=0; i<PACE_WARN_AFTER; i++) {
        if(m.pace_warned) count_wrong++;
        host_runs_ahead_by(2ull * PACE_MAX_LAG_NS);
        m.clock += m.core_hz / 100;             // some guest time passed in the window
        machine_pace(&m);
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT(m.pace_warned);
    TEST_ASSERT_EQ_U32(m.pace_lag_count, PACE_WARN_AFTER);
    machine_destroy(&m);
}
TEST_CASE(catching_up_clears_the_lag_count) {
    // Initial values
    machine_that_paces();
    host_runs_ahead_by(2ull * PACE_MAX_LAG_NS);
    machine_pace(&m);
    TEST_ASSERT_EQ_U32(m.pace_lag_count, 1);

    // level with the host again after the resync
    machine_pace(&m);

    // Expected
    TEST_ASSERT_EQ_U32(m.pace_lag_count, 0);
    TEST_ASSERT(!m.pace_warned);
    machine_destroy(&m);
}
TEST_CASE(rebase_moves_both_anchors_by_the_guest_time) {
    // Initial values
    // one second passed on both clocks
    machine_that_paces();
    host_runs_ahead_by(PACE_REBASE_NS);
    u64 anchor_ns = m.pace_anchor_ns;
    m.clock += m.core_hz;

    machine_pace(&m);

    // Expected
    // the host anchor moves by the guest second, not to the time of the call
    TEST_ASSERT(m.pace_anchor_clock == m.clock);
    TEST_ASSERT(m.pace_anchor_ns == anchor_ns + PACE_REBASE_NS);
    TEST_ASSERT_EQ_U32(m.pace_lag_count, 0);
    machine_destroy(&m);
}
TEST_CASE(pace_keeps_the_anchor_inside_a_second) {
    // Initial values
    // half a second passed on both clocks
    machine_that_paces();
    host_runs_ahead_by(PACE_REBASE_NS / 2);
    u64 anchor_ns = m.pace_anchor_ns;
    u64 anchor_clock = m.pace_anchor_clock;
    m.clock += m.core_hz / 2;

    machine_pace(&m);

    // Expected
    TEST_ASSERT(m.pace_anchor_clock == anchor_clock);
    TEST_ASSERT(m.pace_anchor_ns == anchor_ns);
    machine_destroy(&m);
}
TEST_CASE(core_mhz_change_anchors_the_pace_again) {
    // Initial values
    machine_that_paces();
    m.clock += 12345;
    m.pace_anchor_ns = 0;
    u64 before = host_now_ns();

    machine_set_core_mhz(&m, 8);

    // Expected
    TEST_ASSERT(m.pace_anchor_clock == m.clock);
    TEST_ASSERT(m.pace_anchor_ns >= before);
    machine_destroy(&m);
}

/* the keys a front end holds */

/* a machine whose keyboard a front end can type on, the guest does not run */
static void machine_with_keyboard(void) {
    // jmp $
    static const u8 code[] = { 0xEB, 0xFE };
    machine_with_code(code, sizeof code);
}
/* the next byte the keyboard has for the guest, read as the guest reads it */
static u8 typed(void) {
    TEST_ASSERT(kbd_io_read(&m.kbd, KBD_PORT_STATUS, 1) & KBD_STATUS_OBF);
    return (u8) kbd_io_read(&m.kbd, KBD_PORT_DATA, 1);
}

TEST_CASE(sent_key_reaches_the_guest_and_is_held) {
    // Initial values
    HeldKeys held = {0};
    machine_with_keyboard();

    // Expected: left shift make
    TEST_ASSERT(display_send_key(&held, &m.kbd, 0x2A, true));
    TEST_ASSERT_EQ_U32(typed(), 0x2A);
    TEST_ASSERT(held.down[0x2A]);
    machine_destroy(&m);
}
TEST_CASE(sent_extended_key_carries_its_prefix) {
    // Initial values
    HeldKeys held = {0};
    machine_with_keyboard();

    // Expected: up arrow make then break
    TEST_ASSERT(display_send_key(&held, &m.kbd, DISPLAY_SCAN_EXTENDED | 0x48, true));
    TEST_ASSERT_EQ_U32(typed(), 0xE0);
    TEST_ASSERT_EQ_U32(typed(), 0x48);
    TEST_ASSERT(held.down[DISPLAY_SCAN_EXTENDED | 0x48]);
    TEST_ASSERT(!held.down[0x48]);
    TEST_ASSERT(display_send_key(&held, &m.kbd, DISPLAY_SCAN_EXTENDED | 0x48, false));
    TEST_ASSERT_EQ_U32(typed(), 0xE0);
    TEST_ASSERT_EQ_U32(typed(), 0xC8);
    TEST_ASSERT(!held.down[DISPLAY_SCAN_EXTENDED | 0x48]);
    machine_destroy(&m);
}
TEST_CASE(released_key_is_no_longer_held) {
    // Initial values
    HeldKeys held = {0};
    machine_with_keyboard();
    display_send_key(&held, &m.kbd, 0x2A, true);
    typed();

    // Expected
    TEST_ASSERT(display_send_key(&held, &m.kbd, 0x2A, false));
    TEST_ASSERT_EQ_U32(typed(), 0xAA);
    TEST_ASSERT(!held.down[0x2A]);
    machine_destroy(&m);
}
TEST_CASE(key_without_a_code_is_not_sent) {
    // Initial values
    HeldKeys held = {0};
    machine_with_keyboard();

    // Expected
    TEST_ASSERT(!display_send_key(&held, &m.kbd, 0x00, true));
    TEST_ASSERT(!display_send_key(&held, &m.kbd, DISPLAY_SCAN_EXTENDED, true));
    TEST_ASSERT(!display_send_key(&held, &m.kbd, DISPLAY_SCAN_KEYS | 0x1E, true));
    TEST_ASSERT(!kbd_has_pending_output(&m.kbd));
    machine_destroy(&m);
}
TEST_CASE(key_the_keyboard_refused_is_not_held) {
    // Initial values: no room left
    HeldKeys held = {0};
    machine_with_keyboard();
    for(u8 i=0; i<1 + KBD_QUEUE_SIZE; i++)
        kbd_push_scancode(&m.kbd, 0x1E);

    // Expected
    TEST_ASSERT(!display_send_key(&held, &m.kbd, 0x2A, true));
    TEST_ASSERT(!held.down[0x2A]);
    machine_destroy(&m);
}
TEST_CASE(release_held_breaks_every_key_that_is_down) {
    // Initial values: left shift, up arrow and left ctrl down, then the ctrl let go
    HeldKeys held = {0};
    machine_with_keyboard();
    display_send_key(&held, &m.kbd, 0x2A, true);
    display_send_key(&held, &m.kbd, DISPLAY_SCAN_EXTENDED | 0x48, true);
    display_send_key(&held, &m.kbd, 0x1D, true);
    display_send_key(&held, &m.kbd, 0x1D, false);
    for(u8 i=0; i<5; i++)
        typed();

    display_release_held(&held, &m.kbd);

    // Expected: one break each for the two still down, none for the ctrl
    TEST_ASSERT_EQ_U32(typed(), 0xAA);
    TEST_ASSERT_EQ_U32(typed(), 0xE0);
    TEST_ASSERT_EQ_U32(typed(), 0xC8);
    TEST_ASSERT(!kbd_has_pending_output(&m.kbd));
    TEST_ASSERT(!held.down[0x2A]);
    TEST_ASSERT(!held.down[DISPLAY_SCAN_EXTENDED | 0x48]);
    machine_destroy(&m);
}
TEST_CASE(release_held_twice_sends_nothing_more) {
    // Initial values
    HeldKeys held = {0};
    machine_with_keyboard();
    display_send_key(&held, &m.kbd, 0x2A, true);
    display_release_held(&held, &m.kbd);
    typed();
    typed();

    display_release_held(&held, &m.kbd);

    // Expected
    TEST_ASSERT(!kbd_has_pending_output(&m.kbd));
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
TEST_RUN(pace_runs_on_when_the_guest_is_level);
TEST_RUN(pace_ignores_a_lead_below_the_shortest_sleep);
TEST_RUN(pace_sleeps_from_the_shortest_sleep_on);
TEST_RUN(pace_sleeps_the_lead_of_the_guest);
TEST_RUN(pace_runs_flat_out_inside_the_lag_cap);
TEST_RUN(pace_resyncs_past_the_lag_cap);
TEST_RUN(cycles_to_ns_of_a_guest_second_at_any_core_mhz);
TEST_RUN(cycles_to_ns_of_a_part_of_a_second);
TEST_RUN(cycles_to_ns_of_an_hour_does_not_overflow);
TEST_RUN(frame_driven_start_turns_pacing_off);
TEST_RUN(windowed_run_without_a_limit_is_paced);
TEST_RUN(run_with_an_instruction_limit_is_not_paced);
TEST_RUN(headless_run_is_not_paced);
TEST_RUN(pace_off_leaves_the_anchor);
TEST_RUN(guest_ahead_sleeps_until_the_host_catches_up);
TEST_RUN(guest_far_behind_drops_its_debt);
TEST_RUN(host_is_called_slow_after_the_lag_windows);
TEST_RUN(catching_up_clears_the_lag_count);
TEST_RUN(rebase_moves_both_anchors_by_the_guest_time);
TEST_RUN(pace_keeps_the_anchor_inside_a_second);
TEST_RUN(core_mhz_change_anchors_the_pace_again);
TEST_RUN(sent_key_reaches_the_guest_and_is_held);
TEST_RUN(sent_extended_key_carries_its_prefix);
TEST_RUN(released_key_is_no_longer_held);
TEST_RUN(key_without_a_code_is_not_sent);
TEST_RUN(key_the_keyboard_refused_is_not_held);
TEST_RUN(release_held_breaks_every_key_that_is_down);
TEST_RUN(release_held_twice_sends_nothing_more);
TEST_MAIN_END()
