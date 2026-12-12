/********************************************* PIC 8259A Tests *********************************************
 * @file test_pic.c
 * @details 8259A pair: ICW1-ICW4 initialization, OCW1 mask, OCW2 EOI/priority, OCW3 IRR/ISR reads and
 *          poll, fully nested priority with ISR blocking, edge latching, the IR2 cascade, spurious IR7,
 *          automatic EOI and ICW1 LTIM (Intel 8259A datasheet: "Programming the 8259A",
 *          "Fully Nested Mode", "Edge and Level Triggered Modes").
 *
 * The PIC is driven only through its public API and its four I/O ports, as the BIOS and guests do.
 * The CPU side is a double that records the INTR level.
 */
#include "test.h"
#include "dev/pic8259.h"

static PICPair pic;
static bool intr;          // current INTR level seen by the "CPU" 
static int  intr_calls;

static void fake_intr_out(void *ctx, bool level) {
    (void) ctx;
    intr = level;
    intr_calls++;
}

static void out(u16 port, u8 v) { pic_io_write(&pic, port, 1, v); }
static u8   in(u16 port)        { return (u8) pic_io_read(&pic, port, 1); }

/* Edge-triggered request as devices send it: raise then lower in one go. */
static void pulse(u8 irq) { pic_set_irq(&pic, irq, true); pic_set_irq(&pic, irq, false); }

/* OCW3 reads: select the register, then read the command port. */
static u8 read_irr(u16 cmd) { out(cmd, 0x0A); return in(cmd); }
static u8 read_isr(u16 cmd) { out(cmd, 0x0B); return in(cmd); }
#define MASTER_IRR() read_irr(PIC_MASTER_CMD)
#define MASTER_ISR() read_isr(PIC_MASTER_CMD)
#define SLAVE_ISR()  read_isr(PIC_SLAVE_CMD)

/* OCW2 */
static void eoi(u16 cmd)               { out(cmd, 0x20); }
static void specific_eoi(u16 cmd, u8 l) { out(cmd, (u8) (0x60 | l)); }

/* The PC/AT BIOS sequence: cascade, ICW4, bases 08h/70h, slave on IR2, 8086 mode, all unmasked. */
static void bios_program(void) {
    out(PIC_MASTER_CMD, 0x11); out(PIC_MASTER_DATA, 0x08); out(PIC_MASTER_DATA, 0x04); out(PIC_MASTER_DATA, 0x01);
    out(PIC_SLAVE_CMD,  0x11); out(PIC_SLAVE_DATA,  0x70); out(PIC_SLAVE_DATA,  0x02); out(PIC_SLAVE_DATA,  0x01);
    out(PIC_MASTER_DATA, 0x00);
    out(PIC_SLAVE_DATA,  0x00);
}

static void fresh(void) {
    intr = false;
    intr_calls = 0;
    memset(&pic, 0, sizeof pic);
    pic_init(&pic, fake_intr_out, NULL);
}
static void fresh_programmed(void) { fresh(); bios_program(); }

/* reset and initialization */

TEST_CASE(reset_masks_every_line) {
    fresh();
    pulse(0);
    pulse(1);
    TEST_ASSERT(!intr);
    TEST_ASSERT_EQ_U32(in(PIC_MASTER_DATA), 0xFF);
    TEST_ASSERT_EQ_U32(in(PIC_SLAVE_DATA), 0xFF);
}

TEST_CASE(icw1_clears_the_mask) {
    fresh();
    out(PIC_MASTER_CMD, 0x11);                     // ICW1 alone clears IMR 
    TEST_ASSERT_EQ_U32(in(PIC_MASTER_DATA), 0x00);
}

TEST_CASE(icw4_byte_is_not_taken_as_the_mask) {
    fresh();
    out(PIC_MASTER_CMD, 0x11); out(PIC_MASTER_DATA, 0x08); out(PIC_MASTER_DATA, 0x04);
    out(PIC_MASTER_DATA, 0x01);                    // ICW4 = 8086 mode, NOT OCW1 
    TEST_ASSERT_EQ_U32(in(PIC_MASTER_DATA), 0x00); // IRQ0 must not be masked by the ICW4 byte 
    out(PIC_MASTER_DATA, 0x5A);                    // the next data write is OCW1 
    TEST_ASSERT_EQ_U32(in(PIC_MASTER_DATA), 0x5A);
}

TEST_CASE(icw2_sets_vector_base_ignoring_low_bits) {
    fresh();
    out(PIC_MASTER_CMD, 0x11); out(PIC_MASTER_DATA, 0x27);  // low 3 bits are the line number 
    out(PIC_MASTER_DATA, 0x04); out(PIC_MASTER_DATA, 0x01);
    out(PIC_MASTER_DATA, 0x00);
    pulse(0);
    TEST_ASSERT_EQ_U32(pic_acknowledge(&pic), 0x20);
}

TEST_CASE(bios_vectors_08_and_70) {
    fresh_programmed();
    pulse(0);
    TEST_ASSERT(intr);
    TEST_ASSERT_EQ_U32(pic_acknowledge(&pic), 0x08);
    eoi(PIC_MASTER_CMD);
    pulse(1);
    TEST_ASSERT_EQ_U32(pic_acknowledge(&pic), 0x09);
    eoi(PIC_MASTER_CMD);
    pulse(8);
    TEST_ASSERT_EQ_U32(pic_acknowledge(&pic), 0x70);
}

TEST_CASE(imr_reads_back) {
    fresh_programmed();
    out(PIC_MASTER_DATA, 0xA5);
    out(PIC_SLAVE_DATA, 0x3C);
    TEST_ASSERT_EQ_U32(in(PIC_MASTER_DATA), 0xA5);
    TEST_ASSERT_EQ_U32(in(PIC_SLAVE_DATA), 0x3C);
}

/* request, acknowledge, mask */

TEST_CASE(ack_moves_irr_to_isr_and_drops_intr) {
    fresh_programmed();
    pulse(1);
    TEST_ASSERT(intr);
    TEST_ASSERT_EQ_U32(MASTER_IRR(), 0x02);
    TEST_ASSERT_EQ_U32(pic_acknowledge(&pic), 0x09);
    TEST_ASSERT(!intr);
    TEST_ASSERT_EQ_U32(MASTER_IRR(), 0x00);
    TEST_ASSERT_EQ_U32(MASTER_ISR(), 0x02);
}

TEST_CASE(masked_line_raises_no_intr_until_unmasked) {
    fresh_programmed();
    out(PIC_MASTER_DATA, 0x01);                    // mask IRQ0 
    pulse(0);
    TEST_ASSERT(!intr);
    TEST_ASSERT_EQ_U32(MASTER_IRR(), 0x01);        // still requested, just masked 
    out(PIC_MASTER_DATA, 0x00);                    // unmasking alone must raise INTR 
    TEST_ASSERT(intr);
    TEST_ASSERT_EQ_U32(pic_acknowledge(&pic), 0x08);
}

TEST_CASE(ocw3_selects_irr_or_isr) {
    fresh_programmed();
    pulse(1);
    pic_acknowledge(&pic);                         // ISR = 02 
    out(PIC_MASTER_DATA, 0x10);                    // mask IRQ4, then request it 
    pulse(4);                                      // IRR = 10 
    TEST_ASSERT_EQ_U32(MASTER_IRR(), 0x10);
    TEST_ASSERT_EQ_U32(MASTER_ISR(), 0x02);
    TEST_ASSERT_EQ_U32(in(PIC_MASTER_CMD), 0x02);  // the selection sticks until the next OCW3 
}

TEST_CASE(reads_irr_by_default) {
    fresh_programmed();
    pulse(1);
    pic_acknowledge(&pic);                         // ISR = 02, IRR = 00 
    out(PIC_MASTER_DATA, 0x08);
    pulse(3);                                      // IRR = 08 (masked) 
    TEST_ASSERT_EQ_U32(in(PIC_MASTER_CMD), 0x08);  // no OCW3 yet: IRR, even though ISR is non-zero 
}

/* fully nested priority */

TEST_CASE(lowest_number_wins) {
    fresh_programmed();
    pulse(5);
    pulse(3);
    TEST_ASSERT_EQ_U32(pic_acknowledge(&pic), 0x0B);
}

TEST_CASE(in_service_blocks_same_and_lower) {
    fresh_programmed();
    pulse(1);
    pic_acknowledge(&pic);                         // IRQ1 in service 
    pulse(1);
    TEST_ASSERT(!intr);                            // same level blocked 
    pulse(3);
    TEST_ASSERT(!intr);                            // lower level blocked 
    eoi(PIC_MASTER_CMD);
    TEST_ASSERT(intr);                             // EOI releases the queue 
    TEST_ASSERT_EQ_U32(pic_acknowledge(&pic), 0x09);
}

TEST_CASE(higher_preempts_in_service) {
    fresh_programmed();
    pulse(1);
    pic_acknowledge(&pic);
    pulse(0);
    TEST_ASSERT(intr);
    TEST_ASSERT_EQ_U32(pic_acknowledge(&pic), 0x08);
    TEST_ASSERT_EQ_U32(MASTER_ISR(), 0x03);
}

TEST_CASE(nonspecific_eoi_clears_highest_in_service) {
    fresh_programmed();
    pulse(1); pic_acknowledge(&pic);
    pulse(0); pic_acknowledge(&pic);               // ISR = 03 
    eoi(PIC_MASTER_CMD);
    TEST_ASSERT_EQ_U32(MASTER_ISR(), 0x02);        // IRQ0 first: it is the highest 
    eoi(PIC_MASTER_CMD);
    TEST_ASSERT_EQ_U32(MASTER_ISR(), 0x00);
}

TEST_CASE(nonspecific_eoi_with_nothing_pending) {
    fresh_programmed();
    pulse(3);
    pic_acknowledge(&pic);                         // ISR = 08, IRR = 00, nothing else pending 
    eoi(PIC_MASTER_CMD);
    TEST_ASSERT_EQ_U32(MASTER_ISR(), 0x00);
}

TEST_CASE(specific_eoi_clears_named_level) {
    fresh_programmed();
    pulse(1); pic_acknowledge(&pic);
    pulse(0); pic_acknowledge(&pic);               // ISR = 03 
    specific_eoi(PIC_MASTER_CMD, 1);
    TEST_ASSERT_EQ_U32(MASTER_ISR(), 0x01);
}

TEST_CASE(set_priority_rotates_order) {
    fresh_programmed();
    out(PIC_MASTER_CMD, 0xC4);                     // OCW2 set priority: IR4 lowest, IR5 highest 
    pulse(3);
    pulse(6);
    TEST_ASSERT_EQ_U32(pic_acknowledge(&pic), 0x0E);  // IR6 beats IR3 now 
}

/* edge triggering */

TEST_CASE(pulse_is_latched_until_ack) {
    fresh_programmed();
    pic_set_irq(&pic, 0, true);
    pic_set_irq(&pic, 0, false);                   // line already low before the CPU acknowledges 
    TEST_ASSERT(intr);
    TEST_ASSERT_EQ_U32(pic_acknowledge(&pic), 0x08);
}

TEST_CASE(edge_needs_a_new_rising_edge) {
    fresh_programmed();
    pic_set_irq(&pic, 1, true);
    pic_acknowledge(&pic);
    eoi(PIC_MASTER_CMD);
    pic_set_irq(&pic, 1, true);                    // still high: no new edge 
    TEST_ASSERT(!intr);
    pic_set_irq(&pic, 1, false);
    pic_set_irq(&pic, 1, true);                    // 0 -> 1 again 
    TEST_ASSERT(intr);
}

/* cascade */

TEST_CASE(slave_request_goes_through_ir2) {
    fresh_programmed();
    pulse(8);
    TEST_ASSERT(intr);
    TEST_ASSERT_EQ_U32(pic_acknowledge(&pic), 0x70);
    TEST_ASSERT(!intr);
    TEST_ASSERT_EQ_U32(MASTER_ISR(), 0x04);        // both chips mark it in service 
    TEST_ASSERT_EQ_U32(SLAVE_ISR(), 0x01);
    eoi(PIC_SLAVE_CMD);
    eoi(PIC_MASTER_CMD);
    TEST_ASSERT_EQ_U32(MASTER_ISR(), 0x00);
    TEST_ASSERT_EQ_U32(SLAVE_ISR(), 0x00);
}

TEST_CASE(slave_ranks_at_ir2_among_master_lines) {
    fresh_programmed();
    pulse(3);
    pulse(9);
    TEST_ASSERT_EQ_U32(pic_acknowledge(&pic), 0x71);  // IR2 (slave) beats IR3 
    eoi(PIC_SLAVE_CMD);
    eoi(PIC_MASTER_CMD);
    TEST_ASSERT_EQ_U32(pic_acknowledge(&pic), 0x0B);
}

TEST_CASE(masked_slave_line_raises_nothing) {
    fresh_programmed();
    out(PIC_SLAVE_DATA, 0x10);                     // mask IRQ12 
    pulse(12);
    TEST_ASSERT(!intr);
    out(PIC_SLAVE_DATA, 0x00);
    TEST_ASSERT(intr);
    TEST_ASSERT_EQ_U32(pic_acknowledge(&pic), 0x74);
}

/* spurious, poll, automatic EOI */

TEST_CASE(ack_with_nothing_pending_is_spurious_ir7) {
    fresh_programmed();
    TEST_ASSERT_EQ_U32(pic_acknowledge(&pic), 0x0F);
    TEST_ASSERT_EQ_U32(MASTER_ISR(), 0x00);        // no in-service bit for a spurious ack 
}

TEST_CASE(poll_returns_level_and_acknowledges) {
    fresh_programmed();
    pulse(5);
    out(PIC_MASTER_CMD, 0x0C);                     // OCW3 poll 
    TEST_ASSERT_EQ_U32(in(PIC_MASTER_CMD), 0x85);
    TEST_ASSERT_EQ_U32(MASTER_ISR(), 0x20);
    TEST_ASSERT(!intr);
    out(PIC_MASTER_CMD, 0x0C);
    TEST_ASSERT_EQ_U32(in(PIC_MASTER_CMD), 0x00);  // nothing left: bit 7 clear 
}

TEST_CASE(auto_eoi_leaves_isr_clear) {
    fresh();
    out(PIC_MASTER_CMD, 0x11); out(PIC_MASTER_DATA, 0x08); out(PIC_MASTER_DATA, 0x04);
    out(PIC_MASTER_DATA, 0x03);                    // ICW4: 8086 mode + AEOI 
    out(PIC_MASTER_DATA, 0x00);
    pulse(1);
    TEST_ASSERT_EQ_U32(pic_acknowledge(&pic), 0x09);
    TEST_ASSERT_EQ_U32(MASTER_ISR(), 0x00);
    pulse(1);
    TEST_ASSERT(intr);                             // nothing blocks the next one 
}

TEST_CASE(icw1_without_ic4_resets_icw4_functions) {
    fresh();
    out(PIC_MASTER_CMD, 0x11); out(PIC_MASTER_DATA, 0x08); out(PIC_MASTER_DATA, 0x04);
    out(PIC_MASTER_DATA, 0x03);                    // AEOI on 
    out(PIC_MASTER_CMD, 0x10);                     // re-init, IC4 = 0: no ICW4, its functions cleared 
    out(PIC_MASTER_DATA, 0x08);
    out(PIC_MASTER_DATA, 0x04);
    out(PIC_MASTER_DATA, 0x00);                    // this is OCW1 now 
    pulse(1);
    TEST_ASSERT_EQ_U32(pic_acknowledge(&pic), 0x09);
    TEST_ASSERT_EQ_U32(MASTER_ISR(), 0x02);        // AEOI is off again 
}

/* level triggering (ICW1 LTIM) */

TEST_CASE(ltim_level_mode_follows_the_line) {
    fresh();
    out(PIC_MASTER_CMD, 0x19); out(PIC_MASTER_DATA, 0x08); out(PIC_MASTER_DATA, 0x04);
    out(PIC_MASTER_DATA, 0x01); out(PIC_MASTER_DATA, 0x00);
    pic_set_irq(&pic, 0, true);
    TEST_ASSERT_EQ_U32(pic_acknowledge(&pic), 0x08);
    eoi(PIC_MASTER_CMD);
    TEST_ASSERT(intr);                             // line still high: requested again, no edge needed 
    pic_set_irq(&pic, 0, false);
    TEST_ASSERT(!intr);                            // request drops with the line 
}

TEST_MAIN_BEGIN("pic8259")
    TEST_RUN(reset_masks_every_line);
    TEST_RUN(icw1_clears_the_mask);
    TEST_RUN(icw4_byte_is_not_taken_as_the_mask);
    TEST_RUN(icw2_sets_vector_base_ignoring_low_bits);
    TEST_RUN(bios_vectors_08_and_70);
    TEST_RUN(imr_reads_back);
    TEST_RUN(ack_moves_irr_to_isr_and_drops_intr);
    TEST_RUN(masked_line_raises_no_intr_until_unmasked);
    TEST_RUN(ocw3_selects_irr_or_isr);
    TEST_RUN(reads_irr_by_default);
    TEST_RUN(lowest_number_wins);
    TEST_RUN(in_service_blocks_same_and_lower);
    TEST_RUN(higher_preempts_in_service);
    TEST_RUN(nonspecific_eoi_clears_highest_in_service);
    TEST_RUN(nonspecific_eoi_with_nothing_pending);
    TEST_RUN(specific_eoi_clears_named_level);
    TEST_RUN(set_priority_rotates_order);
    TEST_RUN(pulse_is_latched_until_ack);
    TEST_RUN(edge_needs_a_new_rising_edge);
    TEST_RUN(slave_request_goes_through_ir2);
    TEST_RUN(slave_ranks_at_ir2_among_master_lines);
    TEST_RUN(masked_slave_line_raises_nothing);
    TEST_RUN(ack_with_nothing_pending_is_spurious_ir7);
    TEST_RUN(poll_returns_level_and_acknowledges);
    TEST_RUN(auto_eoi_leaves_isr_clear);
    TEST_RUN(icw1_without_ic4_resets_icw4_functions);
    TEST_RUN(ltim_level_mode_follows_the_line);
TEST_MAIN_END()
