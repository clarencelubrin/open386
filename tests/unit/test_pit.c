/********************************************* PIT 8254 Tests *********************************************
 * @file test_pit.c
 * @details 8254 interval timer: control word decode (SC/RW/M/BCD, modes 6/7 aliasing), LO/HI/LOHI count
 *          writes and reads, the counter latch command, count 0 = 65536, lazy counting from the cycle
 *          clock (count = N - ticks % N), IRQ0 edges from pit_tick for modes 0, 2 and 3, deadline rounding,
 *          late ticks coalescing into one edge, and the IRQLine helpers the PIT drives IRQ0 through
 *          (Intel 8254 datasheet: "Control Word Format", "Read Operations", "Mode Definitions").
 *
 * The PIT is driven only through its public API and its four I/O ports. The machine side is a fake
 * cycle clock (pit.clock points at it) and a fake IRQ0 wire that records its level and edges.
 */
#include "test.h"
#include "dev/pit8254.h"
#include "dev/irq.h"

/* exactly 4 CPU cycles per PIT tick, so expected deadlines are easy integers */
#define CPT 4u
#define HZ  (PIT_FREQ_HZ * CPT)

static PIT8254 pit;
static u64  clock_now;
static bool irq_level;       // current level of the IRQ0 wire
static int  rises, falls;    // edges seen on it
static u8   last_irq;

static void fake_set_irq(void *ctx, u8 irq, bool level) {
    (void) ctx;
    last_irq = irq;
    if(level && !irq_level) rises++;
    if(!level && irq_level) falls++;
    irq_level = level;
}
static const IRQLine line0 = { fake_set_irq, NULL, 0 };

static void fresh_hz(u32 hz) {
    memset(&pit, 0, sizeof pit);
    clock_now = 0;
    irq_level = false;
    rises = falls = 0;
    last_irq = 0xFF;
    pit_init(&pit, hz, &line0);
    pit.clock = &clock_now;      // what machine_create does
    pit_reset(&pit);
}
static void fresh(void) { fresh_hz(HZ); }

static void out(u16 port, u8 v) { pit_io_write(&pit, port, 1, v); }
static u8   in(u16 port)        { return (u8) pit_io_read(&pit, port, 1); }

/* control word, then a LOHI count to the channel the control word selected */
static void program(u8 control, u16 count) {
    u16 port = (u16) (0x40 + (control >> 6));
    out(PIT_PORT_CONTROL, control);
    out(port, (u8) (count & 0xFF));
    out(port, (u8) (count >> 8));
}
/* counter latch command for channel ch, then the two LOHI reads */
static u16 latch_read(u8 ch) {
    out(PIT_PORT_CONTROL, (u8) (ch << 6));
    u8 lo = in((u16) (0x40 + ch));
    u8 hi = in((u16) (0x40 + ch));
    return (u16) (lo | hi << 8);
}

#define CH0_MODE0 0x30      // ch0, LOHI, mode 0, binary
#define CH0_MODE2 0x34      // ch0, LOHI, mode 2, binary
#define CH0_MODE3 0x36      // ch0, LOHI, mode 3, binary (what the BIOS writes)
#define CH2_MODE3 0xB6      // ch2, LOHI, mode 3, binary
#define DISARMED  (~0ull)

/* the IRQ line helpers the PIT signals through */

TEST_CASE(irq_line_helpers_drive_the_set_fn) {
    fresh();
    IRQLine l;
    irq_line_init(&l, fake_set_irq, NULL, 5);
    irq_line_raise(&l);
    TEST_ASSERT(irq_level);
    TEST_ASSERT_EQ_U32(last_irq, 5);
    irq_line_lower(&l);
    TEST_ASSERT(!irq_level);
    irq_line_pulse(&l);                             // raise then lower: one rising edge, line ends low 
    TEST_ASSERT_EQ_U32(rises, 2);
    TEST_ASSERT_EQ_U32(falls, 2);
    TEST_ASSERT(!irq_level);
}

/* init and reset */

TEST_CASE(init_leaves_every_channel_disarmed) {
    memset(&pit, 0x5A, sizeof pit);                 // garbage, as an uninitialized struct would hold 
    clock_now = 0;
    pit_init(&pit, HZ, &line0);
    pit.clock = &clock_now;
    TEST_ASSERT(pit_next_deadline(&pit) == DISARMED);
}

TEST_CASE(reset_disarms_a_running_channel) {
    fresh();
    program(CH0_MODE2, 100);
    TEST_ASSERT(pit_next_deadline(&pit) != DISARMED);
    pit_reset(&pit);
    TEST_ASSERT(pit_next_deadline(&pit) == DISARMED);
}

TEST_CASE(control_port_reads_ff) {
    fresh();
    TEST_ASSERT_EQ_U32(in(PIT_PORT_CONTROL), 0xFF);
}

/* count writes and the deadline they arm */

TEST_CASE(lohi_count_arms_one_period_ahead) {
    fresh();
    clock_now = 1000;
    program(CH0_MODE2, 100);
    TEST_ASSERT(pit_next_deadline(&pit) == 1000 + 100 * CPT);
}

TEST_CASE(lohi_needs_both_bytes) {
    fresh();
    out(PIT_PORT_CONTROL, CH0_MODE2);
    out(PIT_PORT_CH0, 100);                         // low byte only: count not loaded yet 
    TEST_ASSERT(pit_next_deadline(&pit) == DISARMED);
    out(PIT_PORT_CH0, 0);
    TEST_ASSERT(pit_next_deadline(&pit) == 100 * CPT);
}

TEST_CASE(lohi_takes_low_byte_first) {
    fresh();
    program(CH0_MODE2, 0x0102);                     // writes 02h then 01h: 258 ticks, not 513 
    TEST_ASSERT(pit_next_deadline(&pit) == 0x0102 * CPT);
}

TEST_CASE(count_zero_means_65536) {
    fresh();
    program(CH0_MODE2, 0);
    TEST_ASSERT(pit_next_deadline(&pit) == 65536ull * CPT);
}

TEST_CASE(bios_control_0x36_is_ch0_square_wave_18hz) {
    fresh();
    program(CH0_MODE3, 0);                          // 1193182 / 65536 = 18.2 Hz 
    TEST_ASSERT(pit_next_deadline(&pit) == 65536ull * CPT);
    clock_now = 65536ull * CPT;
    pit_tick(&pit, clock_now);
    TEST_ASSERT_EQ_U32(rises, 1);
    TEST_ASSERT(pit_next_deadline(&pit) == 2 * 65536ull * CPT);
}

TEST_CASE(lo_only_access_writes_one_byte) {
    fresh();
    out(PIT_PORT_CONTROL, 0x14);                    // ch0, LO only, mode 2 
    out(PIT_PORT_CH0, 100);                         // complete after one byte, high byte = 0 
    TEST_ASSERT(pit_next_deadline(&pit) == 100 * CPT);
}

TEST_CASE(hi_only_access_writes_one_byte) {
    fresh();
    out(PIT_PORT_CONTROL, 0x24);                    // ch0, HI only, mode 2 
    out(PIT_PORT_CH0, 0x01);                        // 0100h = 256 ticks 
    TEST_ASSERT(pit_next_deadline(&pit) == 256 * CPT);
}

TEST_CASE(full_data_byte_is_used) {
    fresh();
    out(PIT_PORT_CONTROL, 0x14);                    // ch0, LO only, mode 2 
    out(PIT_PORT_CH0, 0xF0);                        // 240 ticks: all eight bits, not just the low nibble 
    TEST_ASSERT(pit_next_deadline(&pit) == 0xF0 * CPT);
}

TEST_CASE(data_port_picks_the_channel) {
    fresh();
    pit_set_gate(&pit, 2, true);                    // ch2 only counts with its gate open
    program(CH0_MODE2, 100);
    program(CH2_MODE3, 0x0400);                     // ch2 must not disturb ch0 
    TEST_ASSERT(pit_next_deadline(&pit) == 100 * CPT);
    clock_now = 0x10 * CPT;
    TEST_ASSERT_EQ_U32(latch_read(2), 0x0400 - 0x10);
    TEST_ASSERT_EQ_U32(latch_read(0), 100 - 0x10);
}

TEST_CASE(new_control_word_disarms_until_a_count_arrives) {
    fresh();
    program(CH0_MODE2, 100);
    out(PIT_PORT_CONTROL, CH0_MODE2);
    TEST_ASSERT(pit_next_deadline(&pit) == DISARMED);
}

/* reading the count */

TEST_CASE(latched_count_reads_low_then_high) {
    fresh();
    program(CH0_MODE2, 0x1234);
    clock_now = 0x100 * CPT;                        // 256 ticks in 
    TEST_ASSERT_EQ_U32(latch_read(0), 0x1134);
}

TEST_CASE(count_wraps_with_the_period) {
    fresh();
    program(CH0_MODE2, 100);
    clock_now = 30 * CPT;
    TEST_ASSERT_EQ_U32(latch_read(0), 70);
    clock_now = 250 * CPT;                          // two whole periods and 50 ticks 
    TEST_ASSERT_EQ_U32(latch_read(0), 50);
}

TEST_CASE(count_is_measured_from_the_write) {
    fresh();
    clock_now = 5000;
    program(CH0_MODE2, 100);
    clock_now = 5000 + 10 * CPT;
    TEST_ASSERT_EQ_U32(latch_read(0), 90);
}

TEST_CASE(latch_freezes_the_value) {
    fresh();
    program(CH0_MODE2, 1000);
    clock_now = 100 * CPT;
    out(PIT_PORT_CONTROL, 0x00);                    // latch at 900 
    clock_now = 300 * CPT;                          // counter moves on to 700 
    u8 lo = in(PIT_PORT_CH0);
    u8 hi = in(PIT_PORT_CH0);
    TEST_ASSERT_EQ_U32(lo | hi << 8, 900);
}

TEST_CASE(latch_holds_until_the_high_byte_is_read) {
    fresh();
    program(CH0_MODE2, 1000);
    clock_now = 100 * CPT;
    out(PIT_PORT_CONTROL, 0x00);                    // latch 900 = 0384h 
    TEST_ASSERT_EQ_U32(in(PIT_PORT_CH0), 0x84);
    clock_now = 744 * CPT;                          // live count now 256 = 0100h 
    TEST_ASSERT_EQ_U32(in(PIT_PORT_CH0), 0x03);     // still the latched high byte 
    TEST_ASSERT_EQ_U32(in(PIT_PORT_CH0), 0x00);     // latch consumed: live low byte 
    TEST_ASSERT_EQ_U32(in(PIT_PORT_CH0), 0x01);     // live high byte 
}

TEST_CASE(second_latch_before_reading_is_ignored) {
    fresh();
    program(CH0_MODE2, 1000);
    clock_now = 100 * CPT;
    out(PIT_PORT_CONTROL, 0x00);                    // latches 900 
    clock_now = 200 * CPT;
    out(PIT_PORT_CONTROL, 0x00);                    // ignored: the first snapshot wins 
    u8 lo = in(PIT_PORT_CH0);
    u8 hi = in(PIT_PORT_CH0);
    TEST_ASSERT_EQ_U32(lo | hi << 8, 900);
}

TEST_CASE(latch_command_keeps_mode_and_count) {
    fresh();
    program(CH0_MODE2, 100);
    out(PIT_PORT_CONTROL, 0x00);                    // RW = 00 is a latch, not a new mode 
    TEST_ASSERT(pit_next_deadline(&pit) == 100 * CPT);
}

TEST_CASE(lo_only_read_returns_low_byte_each_time) {
    fresh();
    out(PIT_PORT_CONTROL, 0x14);                    // ch0, LO only, mode 2 
    out(PIT_PORT_CH0, 200);
    clock_now = 50 * CPT;
    out(PIT_PORT_CONTROL, 0x00);                    // latch 150 
    TEST_ASSERT_EQ_U32(in(PIT_PORT_CH0), 150);
    clock_now = 60 * CPT;                           // one read consumed the latch: now live 
    TEST_ASSERT_EQ_U32(in(PIT_PORT_CH0), 140);
}

/* IRQ0 edges from pit_tick */

TEST_CASE(tick_before_deadline_does_nothing) {
    fresh();
    program(CH0_MODE2, 100);
    pit_tick(&pit, 100 * CPT - 1);
    TEST_ASSERT_EQ_U32(rises, 0);
    TEST_ASSERT(pit_next_deadline(&pit) == 100 * CPT);
}

TEST_CASE(mode2_one_edge_per_period_and_rearms) {
    fresh();
    program(CH0_MODE2, 100);
    pit_tick(&pit, 100 * CPT);
    TEST_ASSERT_EQ_U32(rises, 1);
    TEST_ASSERT(!irq_level);                        // a pulse: the PIC latched the edge, the wire is low again 
    TEST_ASSERT(pit_next_deadline(&pit) == 200 * CPT);
    pit_tick(&pit, 200 * CPT);
    TEST_ASSERT_EQ_U32(rises, 2);
    TEST_ASSERT(pit_next_deadline(&pit) == 300 * CPT);
}

TEST_CASE(mode6_is_mode2) {
    fresh();
    program(0x3C, 100);                             // ch0, LOHI, mode 6 = mode 2 
    pit_tick(&pit, 100 * CPT);
    pit_tick(&pit, 200 * CPT);
    TEST_ASSERT_EQ_U32(rises, 2);                   // periodic, not a one-shot 
}

TEST_CASE(late_tick_coalesces_into_one_edge) {
    fresh();
    program(CH0_MODE2, 100);
    pit_tick(&pit, 5050 * CPT);                     // 50.5 periods late (a fast-forwarded halt) 
    TEST_ASSERT_EQ_U32(rises, 1);
    TEST_ASSERT(pit_next_deadline(&pit) == 5100 * CPT);
}

TEST_CASE(mode0_fires_once_at_terminal_count) {
    fresh();
    program(CH0_MODE0, 100);
    TEST_ASSERT(!irq_level);
    pit_tick(&pit, 100 * CPT);
    TEST_ASSERT(irq_level);                         // OUT goes high and stays high 
    TEST_ASSERT_EQ_U32(rises, 1);
    TEST_ASSERT(pit_next_deadline(&pit) == DISARMED);
    pit_tick(&pit, 1000 * CPT);
    TEST_ASSERT_EQ_U32(rises, 1);
}

TEST_CASE(mode0_new_count_lowers_out) {
    fresh();
    program(CH0_MODE0, 100);
    pit_tick(&pit, 100 * CPT);
    TEST_ASSERT(irq_level);
    clock_now = 200 * CPT;
    program(CH0_MODE0, 50);                         // new count: OUT low again, ready for a new edge 
    TEST_ASSERT(!irq_level);
    pit_tick(&pit, 250 * CPT);
    TEST_ASSERT_EQ_U32(rises, 2);
}

TEST_CASE(other_channels_never_touch_irq0) {
    fresh();
    program(CH2_MODE3, 10);
    pit_tick(&pit, 1000 * CPT);
    TEST_ASSERT_EQ_U32(rises, 0);
}

TEST_CASE(idle_channel0_does_not_block_the_others) {
    fresh();
    pit_set_gate(&pit, 2, true);                    // ch2 only counts with its gate open
    program(CH2_MODE3, 10);                         // ch0 disarmed, ch2 due 
    pit_tick(&pit, 10 * CPT);
    clock_now = 15 * CPT;                           // ch2 must have been processed: count still sane 
    TEST_ASSERT_EQ_U32(latch_read(2), 5);
    TEST_ASSERT(pit.ch[2].next_event_cycle == 20 * CPT);
}

/* cycle <-> tick conversion */

TEST_CASE(deadline_rounds_up_at_33mhz) {
    fresh_hz(33000000);                             // 27.657... cycles per tick 
    clock_now = 1000;
    program(CH0_MODE2, 100);                        // 100 ticks = 2765.71 cycles 
    TEST_ASSERT(pit_next_deadline(&pit) == 1000 + 2766);
    pit_tick(&pit, 1000 + 2765);
    TEST_ASSERT_EQ_U32(rises, 0);                   // the edge has not happened yet 
    pit_tick(&pit, 1000 + 2766);
    TEST_ASSERT_EQ_U32(rises, 1);                   // firing at the deadline always finds the edge 
    TEST_ASSERT(pit_next_deadline(&pit) == 1000 + 5532);// 200 ticks = 5531.43 cycles 
}

TEST_CASE(survives_weeks_of_guest_time) {
    fresh();                                        // (cycles * 1193182) overflows u64 past ~1.5e13 cycles 
    program(CH0_MODE2, 0);
    u64 period = 65536ull * CPT;
    u64 k = 100000000ull;                           // 1e8 periods = 2.6e13 cycles, about 2 months 
    pit_tick(&pit, k * period + 1);
    TEST_ASSERT_EQ_U32(rises, 1);
    TEST_ASSERT(pit_next_deadline(&pit) == (k + 1) * period);
    clock_now = k * period + 100 * CPT;
    TEST_ASSERT_EQ_U32(latch_read(0), 65536 - 100);
}

TEST_MAIN_BEGIN("pit8254")
    TEST_RUN(irq_line_helpers_drive_the_set_fn);
    TEST_RUN(init_leaves_every_channel_disarmed);
    TEST_RUN(reset_disarms_a_running_channel);
    TEST_RUN(control_port_reads_ff);
    TEST_RUN(lohi_count_arms_one_period_ahead);
    TEST_RUN(lohi_needs_both_bytes);
    TEST_RUN(lohi_takes_low_byte_first);
    TEST_RUN(count_zero_means_65536);
    TEST_RUN(bios_control_0x36_is_ch0_square_wave_18hz);
    TEST_RUN(lo_only_access_writes_one_byte);
    TEST_RUN(hi_only_access_writes_one_byte);
    TEST_RUN(full_data_byte_is_used);
    TEST_RUN(data_port_picks_the_channel);
    TEST_RUN(new_control_word_disarms_until_a_count_arrives);
    TEST_RUN(latched_count_reads_low_then_high);
    TEST_RUN(count_wraps_with_the_period);
    TEST_RUN(count_is_measured_from_the_write);
    TEST_RUN(latch_freezes_the_value);
    TEST_RUN(latch_holds_until_the_high_byte_is_read);
    TEST_RUN(second_latch_before_reading_is_ignored);
    TEST_RUN(latch_command_keeps_mode_and_count);
    TEST_RUN(lo_only_read_returns_low_byte_each_time);
    TEST_RUN(tick_before_deadline_does_nothing);
    TEST_RUN(mode2_one_edge_per_period_and_rearms);
    TEST_RUN(mode6_is_mode2);
    TEST_RUN(late_tick_coalesces_into_one_edge);
    TEST_RUN(mode0_fires_once_at_terminal_count);
    TEST_RUN(mode0_new_count_lowers_out);
    TEST_RUN(other_channels_never_touch_irq0);
    TEST_RUN(idle_channel0_does_not_block_the_others);
    TEST_RUN(deadline_rounds_up_at_33mhz);
    TEST_RUN(survives_weeks_of_guest_time);
TEST_MAIN_END()
