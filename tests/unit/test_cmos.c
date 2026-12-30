/********************************************* CMOS RTC Tests *********************************************
 * @file test_cmos.c
 * @details MC146818 RTC / CMOS RAM: the 70h index port (NMI bit 7 kept out of the index), status register
 *          defaults and read-only bits, battery-backed bytes surviving reset, the IBM memory/floppy bytes
 *          and their 2Eh/2Fh checksum, BCD/binary and 12/24-hour clock encoding from the cycle anchor,
 *          the SET freeze, the UIP window, and IRQ8 from the update-ended, alarm and periodic sources with
 *          status C as read-to-acknowledge (Motorola MC146818 datasheet: "Address Map", "Registers",
 *          "Interrupts", "Update Cycle"; IBM PC/AT Technical Reference: "CMOS RAM Address Map").
 *
 * The RTC is driven only through its public API and its two I/O ports. The machine side is a fake cycle
 * clock (cmos.clock points at it) and a fake IRQ8 wire that records its level and edges. Each test pins
 * the host-time anchor (base_time, base_cycle) to a fixed moment so every clock byte is predictable.
 */
#include "test.h"
#include "dev/cmos.h"
#include "dev/irq.h"

/* 2^20 cycles per second: 1024 Hz is exactly 1024 cycles, so periodic deadlines are easy integers */
#define HZ (1u << 20)

#define T_SAT_2105   1772917509     // 2026-03-07 21:05:09 UTC, a Saturday
#define T_SUN_0030   1772929800     // 2026-03-08 00:30:00 UTC, a Sunday
#define T_Y2K_EVE    946684799      // 1999-12-31 23:59:59 UTC, a Friday

static CMOSRtc cmos;
static u64  clock_now;
static bool irq_level;       // current level of the IRQ8 wire
static int  rises, falls;    // edges seen on it

static void fake_set_irq(void *ctx, u8 irq, bool level) {
    (void) ctx; (void) irq;
    if(level && !irq_level) rises++;
    if(!level && irq_level) falls++;
    irq_level = level;
}
static const IRQLine line8 = { fake_set_irq, NULL, 8 };

static void fresh_at(u32 hz, time_t t) {
    memset(&cmos, 0, sizeof cmos);
    clock_now = 0;
    irq_level = false;
    rises = falls = 0;
    cmos.clock = &clock_now;     // what machine_create does
    cmos_init(&cmos, hz, &line8);
    cmos.base_time  = t;         // pin the anchor: guest second 0 is this host time
    cmos.base_cycle = 0;
}
static void fresh(void) { fresh_at(HZ, T_SAT_2105); }

static void out(u16 port, u8 v) { cmos_io_write(&cmos, port, 1, v); }
static u8   in(u16 port)        { return (u8) cmos_io_read(&cmos, port, 1); }

/* select a register through 70h, then read or write it through 71h */
static u8   rd(u8 reg)       { out(CMOS_PORT_INDEX, reg); return in(CMOS_PORT_DATA); }
static void wr(u8 reg, u8 v) { out(CMOS_PORT_INDEX, reg); out(CMOS_PORT_DATA, v); }

/* the clock is read when the guest reads it, ticked when the machine's timer fires */
static void at(u64 cycle)    { clock_now = cycle; }
static void tick(u64 cycle)  { clock_now = cycle; cmos_tick(&cmos, cycle); }

#define B_DEFAULT 0x02      // 24-hour, BCD, no interrupts (the reset value)
#define DISARMED  (~0ull)

/* BCD helpers */

TEST_CASE(bcd_round_trips) {
    TEST_ASSERT_EQ_U32(cmos_to_bcd(45), 0x45);
    TEST_ASSERT_EQ_U32(cmos_to_bcd(0), 0x00);
    TEST_ASSERT_EQ_U32(cmos_to_bcd(99), 0x99);
    TEST_ASSERT_EQ_U32(cmos_from_bcd(0x45), 45);
    TEST_ASSERT_EQ_U32(cmos_from_bcd(0x99), 99);
    TEST_ASSERT_EQ_U32(cmos_from_bcd(0x09), 9);
}

/* reset and the ports */

TEST_CASE(reset_sets_status_defaults) {
    fresh();
    TEST_ASSERT_EQ_U32(rd(CMOS_STATUS_A), 0x26);    /* 32.768 kHz divider, rate 6 = 1024 Hz */
    TEST_ASSERT_EQ_U32(rd(CMOS_STATUS_B), B_DEFAULT);
    TEST_ASSERT_EQ_U32(rd(CMOS_STATUS_C), 0x00);
    TEST_ASSERT_EQ_U32(rd(CMOS_STATUS_D), 0x80);    /* VRT: battery good */
}

TEST_CASE(reset_keeps_battery_backed_bytes) {
    fresh();
    cmos_set_memory_sizes(&cmos, 640, 15360);
    wr(0x40, 0x5A);
    cmos_reset(&cmos);
    TEST_ASSERT_EQ_U32(rd(CMOS_BASE_MEM_LO), 0x80);  /* the "battery" kept them */
    TEST_ASSERT_EQ_U32(rd(0x40), 0x5A);
}

TEST_CASE(reset_lowers_irq8) {
    fresh();
    wr(CMOS_STATUS_B, B_DEFAULT | CMOS_STATUS_B_UIE);
    tick(HZ);
    TEST_ASSERT(irq_level);
    cmos_reset(&cmos);
    TEST_ASSERT(!irq_level);
    TEST_ASSERT_EQ_U32(rd(CMOS_STATUS_C), 0x00);
}

TEST_CASE(index_port_reads_ff) {
    fresh();
    TEST_ASSERT_EQ_U32(in(CMOS_PORT_INDEX), 0xFF);
}

TEST_CASE(nmi_bit_is_not_part_of_the_index) {
    fresh();
    cmos_set_memory_sizes(&cmos, 640, 0);            /* 640 = 0280h */
    out(CMOS_PORT_INDEX, CMOS_NMI_DISABLE | CMOS_BASE_MEM_LO);
    TEST_ASSERT(cmos.nmi_disabled);
    TEST_ASSERT_EQ_U32(in(CMOS_PORT_DATA), 0x80);    /* register 15h, not 95h */
    out(CMOS_PORT_INDEX, CMOS_BASE_MEM_HI);
    TEST_ASSERT(!cmos.nmi_disabled);
    TEST_ASSERT_EQ_U32(in(CMOS_PORT_DATA), 0x02);
}

TEST_CASE(plain_ram_reads_back) {
    fresh();
    wr(0x40, 0xA5);
    wr(0x7F, 0x3C);                                  /* last byte of the 128 */
    TEST_ASSERT_EQ_U32(rd(0x40), 0xA5);
    TEST_ASSERT_EQ_U32(rd(0x7F), 0x3C);
}

TEST_CASE(status_c_and_d_are_read_only) {
    fresh();
    wr(CMOS_STATUS_C, 0xFF);
    wr(CMOS_STATUS_D, 0x00);
    TEST_ASSERT_EQ_U32(rd(CMOS_STATUS_C), 0x00);
    TEST_ASSERT_EQ_U32(rd(CMOS_STATUS_D), 0x80);
}

TEST_CASE(uip_bit_is_read_only) {
    fresh();
    wr(CMOS_STATUS_A, 0xA6);                         /* guest tries to set UIP */
    TEST_ASSERT_EQ_U32(rd(CMOS_STATUS_A), 0x26);     /* mid-second: UIP clear, low bits kept */
}

/* the IBM configuration bytes */

TEST_CASE(memory_sizes_and_checksum) {
    fresh();
    cmos_set_memory_sizes(&cmos, 640, 15360);        /* 0280h, 3C00h */
    TEST_ASSERT_EQ_U32(rd(CMOS_BASE_MEM_LO), 0x80);
    TEST_ASSERT_EQ_U32(rd(CMOS_BASE_MEM_HI), 0x02);
    TEST_ASSERT_EQ_U32(rd(CMOS_EXT_MEM_LO), 0x00);
    TEST_ASSERT_EQ_U32(rd(CMOS_EXT_MEM_HI), 0x3C);
    TEST_ASSERT_EQ_U32(rd(CMOS_EXT_MEM2_LO), 0x00);  /* the second copy, outside the checksum */
    TEST_ASSERT_EQ_U32(rd(CMOS_EXT_MEM2_HI), 0x3C);
    TEST_ASSERT_EQ_U32(rd(0x2E), 0x00);              /* 80 + 02 + 00 + 3C = 00BEh, high byte first */
    TEST_ASSERT_EQ_U32(rd(0x2F), 0xBE);
}

TEST_CASE(floppy_types_pack_into_nibbles) {
    fresh();
    cmos_set_floppy_types(&cmos, 4, 3);              /* A: 1.44 MB, B: 720 KB */
    TEST_ASSERT_EQ_U32(rd(CMOS_FLOPPY_TYPE), 0x43);
    TEST_ASSERT_EQ_U32(rd(0x2F), 0x43);              /* covered by the checksum */
}

TEST_CASE(checksum_carries_into_the_high_byte) {
    fresh();
    cmos_set_memory_sizes(&cmos, 0xFFFF, 0xFFFF);    /* FF + FF + FF + FF = 03FCh */
    TEST_ASSERT_EQ_U32(rd(0x2E), 0x03);
    TEST_ASSERT_EQ_U32(rd(0x2F), 0xFC);
}

TEST_CASE(guest_writes_keep_the_guest_checksum) {
    fresh();
    wr(0x2E, 0x12);
    wr(0x2F, 0x34);
    wr(0x20, 0x01);                                  /* the guest owns the checksum after a write */
    TEST_ASSERT_EQ_U32(rd(0x2E), 0x12);
    TEST_ASSERT_EQ_U32(rd(0x2F), 0x34);
}

/* the clock */

TEST_CASE(clock_reads_bcd_by_default) {
    fresh();                                         /* 2026-03-07 21:05:09, Saturday */
    TEST_ASSERT_EQ_U32(rd(CMOS_SECONDS), 0x09);
    TEST_ASSERT_EQ_U32(rd(CMOS_MINUTES), 0x05);
    TEST_ASSERT_EQ_U32(rd(CMOS_HOURS), 0x21);
    TEST_ASSERT_EQ_U32(rd(CMOS_DAY_OF_WEEK), 0x07);  /* 1 = Sunday ... 7 = Saturday */
    TEST_ASSERT_EQ_U32(rd(CMOS_DAY_OF_MONTH), 0x07);
    TEST_ASSERT_EQ_U32(rd(CMOS_MONTH), 0x03);
    TEST_ASSERT_EQ_U32(rd(CMOS_YEAR), 0x26);
    TEST_ASSERT_EQ_U32(rd(CMOS_CENTURY), 0x20);
}

TEST_CASE(clock_advances_with_cycles) {
    fresh();
    at(2 * HZ + HZ / 2);                             /* 2.5 s later: whole seconds only */
    TEST_ASSERT_EQ_U32(rd(CMOS_SECONDS), 0x11);
    at(60 * HZ);
    TEST_ASSERT_EQ_U32(rd(CMOS_SECONDS), 0x09);
    TEST_ASSERT_EQ_U32(rd(CMOS_MINUTES), 0x06);
}

TEST_CASE(binary_mode_skips_bcd) {
    fresh();
    wr(CMOS_STATUS_B, B_DEFAULT | CMOS_STATUS_B_BINARY);
    TEST_ASSERT_EQ_U32(rd(CMOS_SECONDS), 9);
    TEST_ASSERT_EQ_U32(rd(CMOS_HOURS), 21);
    TEST_ASSERT_EQ_U32(rd(CMOS_YEAR), 26);
    TEST_ASSERT_EQ_U32(rd(CMOS_CENTURY), 20);
}

TEST_CASE(twelve_hour_mode_sets_the_pm_bit) {
    fresh();
    wr(CMOS_STATUS_B, 0x00);                         /* 12-hour, BCD */
    TEST_ASSERT_EQ_U32(rd(CMOS_HOURS), 0x89);        /* 9 PM: 09h | 80h */
}

TEST_CASE(midnight_is_12_am) {
    fresh_at(HZ, T_SUN_0030);
    wr(CMOS_STATUS_B, 0x00);
    TEST_ASSERT_EQ_U32(rd(CMOS_HOURS), 0x12);        /* 00:30 is 12:30 AM, no PM bit */
    TEST_ASSERT_EQ_U32(rd(CMOS_DAY_OF_WEEK), 0x01);  /* Sunday */
}

TEST_CASE(clock_rolls_into_2000) {
    fresh_at(HZ, T_Y2K_EVE);
    TEST_ASSERT_EQ_U32(rd(CMOS_YEAR), 0x99);
    TEST_ASSERT_EQ_U32(rd(CMOS_CENTURY), 0x19);
    at(HZ);
    TEST_ASSERT_EQ_U32(rd(CMOS_SECONDS), 0x00);
    TEST_ASSERT_EQ_U32(rd(CMOS_HOURS), 0x00);
    TEST_ASSERT_EQ_U32(rd(CMOS_DAY_OF_MONTH), 0x01);
    TEST_ASSERT_EQ_U32(rd(CMOS_MONTH), 0x01);
    TEST_ASSERT_EQ_U32(rd(CMOS_YEAR), 0x00);
    TEST_ASSERT_EQ_U32(rd(CMOS_CENTURY), 0x20);
}

TEST_CASE(set_bit_freezes_the_clock) {
    fresh();
    wr(CMOS_STATUS_B, B_DEFAULT | CMOS_STATUS_B_SET);
    wr(CMOS_SECONDS, 0x30);
    at(5 * HZ);
    TEST_ASSERT_EQ_U32(rd(CMOS_SECONDS), 0x30);      /* the guest's value, not host time */
}

TEST_CASE(uip_is_set_just_before_the_second) {
    fresh();
    at(HZ - 1);                                      /* inside the ~244 us before the update */
    TEST_ASSERT(rd(CMOS_STATUS_A) & CMOS_STATUS_A_UIP);
    at(HZ + 10);                                     /* the update is done */
    TEST_ASSERT(!(rd(CMOS_STATUS_A) & CMOS_STATUS_A_UIP));
}

/* setting the clock */

#define T_JAN_31     1769853600     // 2026-01-31 10:00:00 UTC, a Saturday

/* SET on: the guest owns the clock registers until release() */
static void freeze(void)  { wr(CMOS_STATUS_B, B_DEFAULT | CMOS_STATUS_B_SET); }
/* SET off: the clock counts from what the registers hold */
static void release(void) { wr(CMOS_STATUS_B, B_DEFAULT); }

TEST_CASE(time_set_under_set_is_read_back) {
    fresh();

    // Initial values: 08:15:30
    freeze();
    wr(CMOS_SECONDS, 0x30);
    wr(CMOS_MINUTES, 0x15);
    wr(CMOS_HOURS, 0x08);
    release();

    // Expected: the new time, and it keeps counting
    TEST_ASSERT_EQ_U32(rd(CMOS_HOURS), 0x08);
    TEST_ASSERT_EQ_U32(rd(CMOS_MINUTES), 0x15);
    TEST_ASSERT_EQ_U32(rd(CMOS_SECONDS), 0x30);
    at(5 * HZ);
    TEST_ASSERT_EQ_U32(rd(CMOS_SECONDS), 0x35);
}
TEST_CASE(time_set_keeps_the_date) {
    fresh();
    freeze();
    wr(CMOS_HOURS, 0x08);
    release();
    TEST_ASSERT_EQ_U32(rd(CMOS_DAY_OF_MONTH), 0x07);
    TEST_ASSERT_EQ_U32(rd(CMOS_MONTH), 0x03);
    TEST_ASSERT_EQ_U32(rd(CMOS_YEAR), 0x26);
    TEST_ASSERT_EQ_U32(rd(CMOS_CENTURY), 0x20);
}
TEST_CASE(date_set_survives_a_half_written_date) {
    fresh_at(HZ, T_JAN_31);

    // Initial values: month first, so the registers say 31 February for a while
    freeze();
    wr(CMOS_MONTH, 0x02);
    tick(HZ);                                       // a tick and a read in between change nothing
    TEST_ASSERT_EQ_U32(rd(CMOS_DAY_OF_MONTH), 0x31);
    wr(CMOS_DAY_OF_MONTH, 0x28);
    release();

    // Expected: 28 February, not a date in March
    TEST_ASSERT_EQ_U32(rd(CMOS_MONTH), 0x02);
    TEST_ASSERT_EQ_U32(rd(CMOS_DAY_OF_MONTH), 0x28);
    TEST_ASSERT_EQ_U32(rd(CMOS_DAY_OF_WEEK), 0x07); // 2026-02-28 is a Saturday
}
TEST_CASE(write_without_set_is_overwritten) {
    fresh();
    wr(CMOS_HOURS, 0x12);
    TEST_ASSERT_EQ_U32(rd(CMOS_HOURS), 0x21);       // the clock's hour, not the guest's
}
TEST_CASE(set_on_brings_the_registers_up_to_date) {
    fresh();
    TEST_ASSERT_EQ_U32(rd(CMOS_SECONDS), 0x09);
    at(5 * HZ);                                     // no tick and no read: the RAM still says :09

    freeze();
    wr(CMOS_HOURS, 0x08);
    release();

    // Expected: the seconds are the ones at the moment of the freeze
    TEST_ASSERT_EQ_U32(rd(CMOS_SECONDS), 0x14);
    TEST_ASSERT_EQ_U32(rd(CMOS_HOURS), 0x08);
}
TEST_CASE(set_off_without_a_write_restarts_from_the_frozen_time) {
    fresh();
    at(5 * HZ);
    freeze();                                       // frozen at :14
    at(10 * HZ);
    release();
    TEST_ASSERT_EQ_U32(rd(CMOS_SECONDS), 0x14);     // the 5 seconds under SET are lost
    at(12 * HZ);
    TEST_ASSERT_EQ_U32(rd(CMOS_SECONDS), 0x16);
}
TEST_CASE(set_bit_written_twice_rebases_once) {
    fresh();
    freeze();
    wr(CMOS_SECONDS, 0x30);
    release();
    at(5 * HZ);
    release();                                      // SET was already off: nothing happens
    TEST_ASSERT_EQ_U32(rd(CMOS_SECONDS), 0x35);
}
TEST_CASE(date_set_rolls_into_2000) {
    fresh();

    // Initial values: 1999-12-31 23:59:58
    freeze();
    wr(CMOS_CENTURY, 0x19);
    wr(CMOS_YEAR, 0x99);
    wr(CMOS_MONTH, 0x12);
    wr(CMOS_DAY_OF_MONTH, 0x31);
    wr(CMOS_HOURS, 0x23);
    wr(CMOS_MINUTES, 0x59);
    wr(CMOS_SECONDS, 0x58);
    release();
    at(3 * HZ);

    // Expected: 2000-01-01 00:00:01, a Saturday
    TEST_ASSERT_EQ_U32(rd(CMOS_CENTURY), 0x20);
    TEST_ASSERT_EQ_U32(rd(CMOS_YEAR), 0x00);
    TEST_ASSERT_EQ_U32(rd(CMOS_MONTH), 0x01);
    TEST_ASSERT_EQ_U32(rd(CMOS_DAY_OF_MONTH), 0x01);
    TEST_ASSERT_EQ_U32(rd(CMOS_SECONDS), 0x01);
    TEST_ASSERT_EQ_U32(rd(CMOS_DAY_OF_WEEK), 0x07);
}
TEST_CASE(date_set_accepts_a_leap_day) {
    fresh();
    freeze();
    wr(CMOS_YEAR, 0x28);
    wr(CMOS_MONTH, 0x02);
    wr(CMOS_DAY_OF_MONTH, 0x29);
    release();
    TEST_ASSERT_EQ_U32(rd(CMOS_MONTH), 0x02);
    TEST_ASSERT_EQ_U32(rd(CMOS_DAY_OF_MONTH), 0x29);
    at((u64) 86400 * HZ);
    TEST_ASSERT_EQ_U32(rd(CMOS_MONTH), 0x03);       // the next day is 1 March
    TEST_ASSERT_EQ_U32(rd(CMOS_DAY_OF_MONTH), 0x01);
}
TEST_CASE(unconvertible_time_is_refused) {
    u8 count_wrong = 0;

    // second 60, minute 60, hour 24, day 0, day 32, month 0, month 13, year 1969
    u8 reg[8]   = {CMOS_SECONDS, CMOS_MINUTES, CMOS_HOURS, CMOS_DAY_OF_MONTH, CMOS_DAY_OF_MONTH,
                   CMOS_MONTH, CMOS_MONTH, CMOS_CENTURY};
    u8 value[8] = {0x60, 0x60, 0x24, 0x00, 0x32, 0x00, 0x13, 0x19};
    u8 old[8]   = {0x09, 0x05, 0x21, 0x07, 0x07, 0x03, 0x03, 0x20};
    for(u8 i=0; i<8; i++) {
        fresh();
        freeze();
        wr(reg[i], value[i]);
        if(reg[i] == CMOS_CENTURY) wr(CMOS_YEAR, 0x69);
        release();
        if(rd(reg[i]) != old[i]) count_wrong++;     // the old time keeps running
        at(2 * HZ);
        if(rd(CMOS_SECONDS) != 0x11) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
}
TEST_CASE(time_set_in_12_hour_mode) {
    fresh();
    wr(CMOS_STATUS_B, CMOS_STATUS_B_SET);           // 12-hour, BCD, frozen
    wr(CMOS_HOURS, 0x83);                           // 3 PM
    wr(CMOS_STATUS_B, 0x00);
    TEST_ASSERT_EQ_U32(rd(CMOS_HOURS), 0x83);
    wr(CMOS_STATUS_B, B_DEFAULT);                   // the same moment on a 24-hour clock
    TEST_ASSERT_EQ_U32(rd(CMOS_HOURS), 0x15);
}
TEST_CASE(set_off_decodes_in_the_mode_it_selects) {
    fresh();
    wr(CMOS_STATUS_B, B_DEFAULT | CMOS_STATUS_B_BINARY | CMOS_STATUS_B_SET);
    wr(CMOS_HOURS, 17);                             // 11h, written while the mode is binary
    wr(CMOS_STATUS_B, B_DEFAULT);                   // SET off and back to BCD in one write
    TEST_ASSERT_EQ_U32(rd(CMOS_HOURS), 0x11);       // the byte is read as BCD: 11 o'clock
}
TEST_CASE(update_interrupt_follows_the_new_second) {
    fresh();
    at(HZ / 2);
    freeze();
    wr(CMOS_SECONDS, 0x30);
    wr(CMOS_STATUS_B, B_DEFAULT | CMOS_STATUS_B_UIE);

    // Expected: the next update is one whole second after the set
    TEST_ASSERT_EQ_U32(cmos_next_deadline(&cmos), HZ / 2 + HZ);
    tick(HZ / 2 + HZ);
    TEST_ASSERT(irq_level);
    TEST_ASSERT_EQ_U32(rd(CMOS_SECONDS), 0x31);
}

/* the update-ended interrupt and status C */

TEST_CASE(update_sets_uf_even_without_uie) {
    fresh();
    tick(HZ);
    TEST_ASSERT(!irq_level);                         /* flag only, no interrupt */
    TEST_ASSERT_EQ_U32(rd(CMOS_STATUS_C), CMOS_STATUS_C_UF);
}

TEST_CASE(uie_raises_irq8_each_second) {
    fresh();
    wr(CMOS_STATUS_B, B_DEFAULT | CMOS_STATUS_B_UIE);
    TEST_ASSERT(cmos_next_deadline(&cmos) == HZ);
    tick(HZ);
    TEST_ASSERT(irq_level);
    TEST_ASSERT_EQ_U32(rises, 1);
    TEST_ASSERT(cmos_next_deadline(&cmos) == 2ull * HZ);
}

TEST_CASE(reading_c_acknowledges) {
    fresh();
    wr(CMOS_STATUS_B, B_DEFAULT | CMOS_STATUS_B_UIE);
    tick(HZ);
    TEST_ASSERT_EQ_U32(rd(CMOS_STATUS_C), CMOS_STATUS_C_IRQF | CMOS_STATUS_C_UF);
    TEST_ASSERT(!irq_level);                         /* the read lowered IRQ8 */
    TEST_ASSERT_EQ_U32(rd(CMOS_STATUS_C), 0x00);     /* and cleared every flag */
}

TEST_CASE(unread_c_means_no_second_edge) {
    fresh();
    wr(CMOS_STATUS_B, B_DEFAULT | CMOS_STATUS_B_UIE);
    tick(HZ);
    tick(2ull * HZ);                                 /* handler never read C: the wire stays high */
    TEST_ASSERT_EQ_U32(rises, 1);
    rd(CMOS_STATUS_C);
    tick(3ull * HZ);
    TEST_ASSERT_EQ_U32(rises, 2);
}

TEST_CASE(enabling_uie_exposes_a_pending_flag) {
    fresh();
    tick(HZ);                                        /* UF set while UIE was off */
    TEST_ASSERT(!irq_level);
    wr(CMOS_STATUS_B, B_DEFAULT | CMOS_STATUS_B_UIE);
    TEST_ASSERT(irq_level);
}

TEST_CASE(disabling_uie_drops_irq8) {
    fresh();
    wr(CMOS_STATUS_B, B_DEFAULT | CMOS_STATUS_B_UIE);
    tick(HZ);
    wr(CMOS_STATUS_B, B_DEFAULT);
    TEST_ASSERT(!irq_level);
}

TEST_CASE(late_update_schedules_the_next_whole_second) {
    fresh();
    tick(5ull * HZ + HZ / 2);                        /* a fast-forwarded halt */
    TEST_ASSERT(cmos_next_deadline(&cmos) == 6ull * HZ);
}

TEST_CASE(set_bit_suppresses_updates) {
    fresh();
    wr(CMOS_STATUS_B, B_DEFAULT | CMOS_STATUS_B_SET | CMOS_STATUS_B_UIE);
    tick(HZ);
    TEST_ASSERT(!irq_level);
    TEST_ASSERT_EQ_U32(rd(CMOS_STATUS_C), 0x00);
}

/* the alarm */

TEST_CASE(alarm_fires_on_an_exact_match) {
    fresh();                                         /* 21:05:09 now */
    wr(CMOS_HOURS_ALARM, 0x21);
    wr(CMOS_MINUTES_ALARM, 0x05);
    wr(CMOS_SECONDS_ALARM, 0x11);
    wr(CMOS_STATUS_B, B_DEFAULT | CMOS_STATUS_B_AIE);
    tick(HZ);                                        /* 21:05:10: no match */
    TEST_ASSERT(!irq_level);
    tick(2ull * HZ);                                 /* 21:05:11 */
    TEST_ASSERT(irq_level);
    TEST_ASSERT(rd(CMOS_STATUS_C) & CMOS_STATUS_C_AF);
}

TEST_CASE(alarm_dont_care_matches_any_value) {
    fresh();
    wr(CMOS_HOURS_ALARM, 0xC0);                      /* C0h-FFh: any hour */
    wr(CMOS_MINUTES_ALARM, 0xFF);                    /* any minute */
    wr(CMOS_SECONDS_ALARM, 0x10);
    wr(CMOS_STATUS_B, B_DEFAULT | CMOS_STATUS_B_AIE);
    tick(HZ);                                        /* 21:05:10 */
    TEST_ASSERT(irq_level);
}

/* the periodic interrupt */

TEST_CASE(pie_off_leaves_only_the_update_deadline) {
    fresh();
    TEST_ASSERT(cmos_next_deadline(&cmos) == HZ);
}

TEST_CASE(periodic_1024hz_by_default) {
    fresh();
    wr(CMOS_STATUS_B, B_DEFAULT | CMOS_STATUS_B_PIE);
    TEST_ASSERT(cmos_next_deadline(&cmos) == 1024);  /* 2^20 / 1024 */
    tick(1023);
    TEST_ASSERT(!irq_level);
    tick(1024);
    TEST_ASSERT(irq_level);
    TEST_ASSERT_EQ_U32(rd(CMOS_STATUS_C), CMOS_STATUS_C_IRQF | CMOS_STATUS_C_PF);
    TEST_ASSERT(cmos_next_deadline(&cmos) == 2048);
}

TEST_CASE(rate_select_sets_the_frequency) {
    fresh();
    wr(CMOS_STATUS_A, 0x2F);                         /* rate 15: 2 Hz */
    wr(CMOS_STATUS_B, B_DEFAULT | CMOS_STATUS_B_PIE);
    TEST_ASSERT(cmos_next_deadline(&cmos) == HZ / 2);
}

TEST_CASE(rate_1_behaves_like_rate_8) {
    fresh();
    wr(CMOS_STATUS_A, 0x21);                         /* 1 is 256 Hz, not 32768 Hz */
    wr(CMOS_STATUS_B, B_DEFAULT | CMOS_STATUS_B_PIE);
    TEST_ASSERT(cmos_next_deadline(&cmos) == HZ / 256);
}

TEST_CASE(rate_0_disables_the_periodic_interrupt) {
    fresh();
    wr(CMOS_STATUS_A, 0x20);
    wr(CMOS_STATUS_B, B_DEFAULT | CMOS_STATUS_B_PIE);
    TEST_ASSERT(cmos_next_deadline(&cmos) == HZ);    /* only the update remains */
    tick(HZ);
    TEST_ASSERT_EQ_U32(rd(CMOS_STATUS_C), CMOS_STATUS_C_UF);  /* no PF ever */
}

TEST_CASE(rate_change_restarts_the_period) {
    fresh();
    wr(CMOS_STATUS_B, B_DEFAULT | CMOS_STATUS_B_PIE);
    at(500);
    wr(CMOS_STATUS_A, 0x27);                         /* rate 7: 512 Hz = 2048 cycles, from now */
    TEST_ASSERT(cmos_next_deadline(&cmos) == 500 + 2048);
}

TEST_CASE(clearing_pie_disarms_the_periodic_interrupt) {
    fresh();
    wr(CMOS_STATUS_B, B_DEFAULT | CMOS_STATUS_B_PIE);
    wr(CMOS_STATUS_B, B_DEFAULT);
    TEST_ASSERT(cmos_next_deadline(&cmos) == HZ);
}

TEST_CASE(late_periodic_tick_coalesces) {
    fresh();
    wr(CMOS_STATUS_B, B_DEFAULT | CMOS_STATUS_B_PIE);
    tick(10 * 1024 + 512);                           /* 10.5 periods late */
    TEST_ASSERT_EQ_U32(rises, 1);
    TEST_ASSERT(cmos_next_deadline(&cmos) == 11 * 1024);
}

TEST_CASE(periodic_deadline_rounds_up_at_33mhz) {
    fresh_at(33000000, T_SAT_2105);                  /* 32226.5625 cycles per 1024 Hz period */
    wr(CMOS_STATUS_B, B_DEFAULT | CMOS_STATUS_B_PIE);
    TEST_ASSERT(cmos_next_deadline(&cmos) == 32227);
    tick(32226);
    TEST_ASSERT(!irq_level);                         /* the edge has not happened yet */
    tick(32227);
    TEST_ASSERT(irq_level);                          /* firing at the deadline always finds it */
    TEST_ASSERT(cmos_next_deadline(&cmos) == 64454); /* 2 periods = 64453.125 */
}

TEST_MAIN_BEGIN("cmos")
    TEST_RUN(bcd_round_trips);
    TEST_RUN(reset_sets_status_defaults);
    TEST_RUN(reset_keeps_battery_backed_bytes);
    TEST_RUN(reset_lowers_irq8);
    TEST_RUN(index_port_reads_ff);
    TEST_RUN(nmi_bit_is_not_part_of_the_index);
    TEST_RUN(plain_ram_reads_back);
    TEST_RUN(status_c_and_d_are_read_only);
    TEST_RUN(uip_bit_is_read_only);
    TEST_RUN(memory_sizes_and_checksum);
    TEST_RUN(floppy_types_pack_into_nibbles);
    TEST_RUN(checksum_carries_into_the_high_byte);
    TEST_RUN(guest_writes_keep_the_guest_checksum);
    TEST_RUN(clock_reads_bcd_by_default);
    TEST_RUN(clock_advances_with_cycles);
    TEST_RUN(binary_mode_skips_bcd);
    TEST_RUN(twelve_hour_mode_sets_the_pm_bit);
    TEST_RUN(midnight_is_12_am);
    TEST_RUN(clock_rolls_into_2000);
    TEST_RUN(set_bit_freezes_the_clock);
    TEST_RUN(uip_is_set_just_before_the_second);
    TEST_RUN(time_set_under_set_is_read_back);
    TEST_RUN(time_set_keeps_the_date);
    TEST_RUN(date_set_survives_a_half_written_date);
    TEST_RUN(write_without_set_is_overwritten);
    TEST_RUN(set_on_brings_the_registers_up_to_date);
    TEST_RUN(set_off_without_a_write_restarts_from_the_frozen_time);
    TEST_RUN(set_bit_written_twice_rebases_once);
    TEST_RUN(date_set_rolls_into_2000);
    TEST_RUN(date_set_accepts_a_leap_day);
    TEST_RUN(unconvertible_time_is_refused);
    TEST_RUN(time_set_in_12_hour_mode);
    TEST_RUN(set_off_decodes_in_the_mode_it_selects);
    TEST_RUN(update_interrupt_follows_the_new_second);
    TEST_RUN(update_sets_uf_even_without_uie);
    TEST_RUN(uie_raises_irq8_each_second);
    TEST_RUN(reading_c_acknowledges);
    TEST_RUN(unread_c_means_no_second_edge);
    TEST_RUN(enabling_uie_exposes_a_pending_flag);
    TEST_RUN(disabling_uie_drops_irq8);
    TEST_RUN(late_update_schedules_the_next_whole_second);
    TEST_RUN(set_bit_suppresses_updates);
    TEST_RUN(alarm_fires_on_an_exact_match);
    TEST_RUN(alarm_dont_care_matches_any_value);
    TEST_RUN(pie_off_leaves_only_the_update_deadline);
    TEST_RUN(periodic_1024hz_by_default);
    TEST_RUN(rate_select_sets_the_frequency);
    TEST_RUN(rate_1_behaves_like_rate_8);
    TEST_RUN(rate_0_disables_the_periodic_interrupt);
    TEST_RUN(rate_change_restarts_the_period);
    TEST_RUN(clearing_pie_disarms_the_periodic_interrupt);
    TEST_RUN(late_periodic_tick_coalesces);
    TEST_RUN(periodic_deadline_rounds_up_at_33mhz);
TEST_MAIN_END()
