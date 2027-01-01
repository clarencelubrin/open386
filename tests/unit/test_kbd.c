/********************************************* Keyboard Controller Tests *********************************************
 * @file test_kbd.c
 * @author Lubrin, Clarence, U.
 * @details 8042 keyboard controller + PS/2 keyboard and mouse tests
 *
 * The controller is driven only through its public API and its two I/O ports. The machine side is two fake
 * IRQ wires (IRQ1, IRQ12) that record their level and rising edges, a fake A20 gate and a reset counter.
 */
#include "test.h"
#include "dev/kbd8042.h"
#include "dev/irq.h"

static KBD8042 kbd;

/* fake IRQ wires, indexed by IRQ number */
static bool irq_level[16];   // current level of each wire
static int  irq_rises[16];   // rising edges seen on each wire

static void fake_set_irq(void *ctx, u8 irq, bool level) {
    (void) ctx;
    if(level && !irq_level[irq]) irq_rises[irq]++;
    irq_level[irq] = level;
}
static const IRQLine line1  = { fake_set_irq, NULL, 1 };
static const IRQLine line12 = { fake_set_irq, NULL, 12 };

/* fake A20 gate and CPU reset line */
static int  a20_calls;
static bool a20_state;
static int  reset_calls;

static void fake_a20_set(void *ctx, bool enabled) {
    (void) ctx;
    a20_calls++;
    a20_state = enabled;
}
static void fake_reset(void *ctx) {
    (void) ctx;
    reset_calls++;
}

/* power-on: init + reset, then forget the edges the reset itself made */
static void fresh(void) {
    memset(&kbd, 0, sizeof kbd);
    memset(irq_level, 0, sizeof irq_level);
    kbd_init(&kbd, &line1, &line12, fake_a20_set, fake_reset, NULL);
    kbd_reset(&kbd);
    memset(irq_rises, 0, sizeof irq_rises);
    a20_calls = 0;
    a20_state = false;
    reset_calls = 0;
}

static void out(u16 port, u8 v) {
    kbd_io_write(&kbd, port, 1, v);
}
static u8 in(u16 port) {
    return (u8) kbd_io_read(&kbd, port, 1);
}

/* the guest's view: status at 64h, commands to 64h, data to/from 60h */
static u8 status(void) {
    return in(KBD_PORT_STATUS);
}
static void cmd(u8 v) {
    out(KBD_PORT_CMD, v);
}
static void data(u8 v) {
    out(KBD_PORT_DATA, v);
}
/* read 60h expecting a fresh byte: a stale one would hide a missing reply */
static u8 rd(void) {
    TEST_ASSERT(in(KBD_PORT_STATUS) & KBD_STATUS_OBF);
    return in(KBD_PORT_DATA);
}

/* controller command followed by its argument byte */
static void cmd_arg(u8 c, u8 v) {
    cmd(c);
    data(v);
}
/* send a byte to the mouse through D4h */
static void mouse(u8 v) {
    cmd_arg(KBD_CMD_WRITE_AUX, v);
}

static u8 read_cmdbyte(void) {
    cmd(KBD_CMD_READ_CMDBYTE);
    return rd();
}
static u8 read_outport(void) {
    cmd(KBD_CMD_READ_OUTPORT);
    return rd();
}

#define CMDBYTE_DEFAULT 0x45    // KBD_INT | SYS | XLAT: what a real BIOS leaves behind
#define CMDBYTE_AUX_IRQ 0x47    // the same plus AUX_INT, as an OS enables it for a mouse
#define OUTPORT_DEFAULT 0xDD    // A20 off, reset line idle (bit 0 high)

/* reset and the status register */

TEST_CASE(reset_leaves_the_post_bios_state) {
    fresh();
    // Expected: only SYS in the status, nothing waiting, both wires low
    TEST_ASSERT_EQ_U32(status(), KBD_STATUS_SYS);
    TEST_ASSERT(!kbd_has_pending_output(&kbd));
    TEST_ASSERT(!irq_level[1]);
    TEST_ASSERT(!irq_level[12]);
    // Expected: the BIOS command byte and output port
    TEST_ASSERT_EQ_U32(read_cmdbyte(), CMDBYTE_DEFAULT);
    TEST_ASSERT_EQ_U32(read_outport(), OUTPORT_DEFAULT);
    // Expected: the keyboard scans, the mouse is in stream mode but not reporting
    TEST_ASSERT(kbd.keyboard.enabled);
    TEST_ASSERT_EQ_U32(kbd.keyboard.leds, 0);
    TEST_ASSERT(!kbd.mouse.enabled);
    TEST_ASSERT(kbd.mouse.streaming);
    TEST_ASSERT_EQ_U32(kbd.mouse.sample_rate, 100);
    TEST_ASSERT_EQ_U32(kbd.mouse.resolution, 2);
}
TEST_CASE(reset_drops_queued_bytes_and_lowers_irq1) {
    fresh();
    // Initial values: two scan codes, the first one in the buffer with IRQ1 high
    kbd_push_scancode(&kbd, 0x1E);
    kbd_push_scancode(&kbd, 0x9E);
    TEST_ASSERT(irq_level[1]);

    kbd_reset(&kbd);

    // Expected
    TEST_ASSERT(!kbd_has_pending_output(&kbd));
    TEST_ASSERT(!(status() & KBD_STATUS_OBF));
    TEST_ASSERT(!irq_level[1]);
}
TEST_CASE(status_read_has_no_side_effect) {
    fresh();
    kbd_push_scancode(&kbd, 0x1E);
    // Reading 64h any number of times leaves the byte in the buffer
    TEST_ASSERT(status() & KBD_STATUS_OBF);
    TEST_ASSERT(status() & KBD_STATUS_OBF);
    TEST_ASSERT_EQ_U32(rd(), 0x1E);
}
TEST_CASE(cmd_bit_tracks_the_last_port_written) {
    fresh();
    // A write to 64h is a command
    cmd(KBD_CMD_WRITE_CMDBYTE);
    TEST_ASSERT(status() & KBD_STATUS_CMD);
    // A write to 60h is data
    data(CMDBYTE_DEFAULT);
    TEST_ASSERT(!(status() & KBD_STATUS_CMD));
}

/* the command byte */

TEST_CASE(command_byte_round_trips) {
    fresh();
    cmd_arg(KBD_CMD_WRITE_CMDBYTE, CMDBYTE_AUX_IRQ);
    TEST_ASSERT_EQ_U32(read_cmdbyte(), CMDBYTE_AUX_IRQ);
}
TEST_CASE(controller_argument_is_consumed) {
    fresh();
    cmd_arg(KBD_CMD_WRITE_CMDBYTE, CMDBYTE_DEFAULT);
    // Expected: 60h is no longer pending, so the next data byte goes to the keyboard
    data(0xEE);
    TEST_ASSERT_EQ_U32(rd(), 0xEE);
    TEST_ASSERT_EQ_U32(read_cmdbyte(), CMDBYTE_DEFAULT);
}
TEST_CASE(command_byte_sys_bit_shows_in_status) {
    fresh();
    // Clearing SYS in the command byte clears it in the status, and nothing else appears there
    cmd_arg(KBD_CMD_WRITE_CMDBYTE, CMDBYTE_DEFAULT & ~KBD_CMDBYTE_SYS);
    TEST_ASSERT_EQ_U32(status(), 0x00);
    // Setting it again brings it back
    cmd_arg(KBD_CMD_WRITE_CMDBYTE, CMDBYTE_DEFAULT);
    TEST_ASSERT_EQ_U32(status(), KBD_STATUS_SYS);
}
TEST_CASE(cmdbyte_argument_skips_the_keyboard) {
    fresh();
    // 60h is pending, so the EDh belongs to the controller, not the keyboard
    cmd_arg(KBD_CMD_WRITE_CMDBYTE, 0xED);
    // Expected: no ACK and no LED command waiting in the keyboard
    TEST_ASSERT(!(status() & KBD_STATUS_OBF));
    TEST_ASSERT_EQ_U32(kbd.keyboard.pending_cmd, 0);
    TEST_ASSERT_EQ_U32(kbd.command_byte, 0xED);
}
TEST_CASE(enabling_kbd_int_raises_irq1_for_a_waiting_byte) {
    fresh();
    // Initial values: interrupts off, a scan code arrives
    cmd_arg(KBD_CMD_WRITE_CMDBYTE, CMDBYTE_DEFAULT & ~KBD_CMDBYTE_KBD_INT);
    kbd_push_scancode(&kbd, 0x1E);
    TEST_ASSERT(status() & KBD_STATUS_OBF);
    TEST_ASSERT(!irq_level[1]);
    // Turning KBD_INT on exposes it
    cmd_arg(KBD_CMD_WRITE_CMDBYTE, CMDBYTE_DEFAULT);
    TEST_ASSERT(irq_level[1]);
}
TEST_CASE(port_enables_toggle_the_command_byte) {
    fresh();
    cmd(KBD_CMD_KBD_DISABLE);
    TEST_ASSERT(read_cmdbyte() & KBD_CMDBYTE_KBD_DIS);
    cmd(KBD_CMD_KBD_ENABLE);
    TEST_ASSERT(!(read_cmdbyte() & KBD_CMDBYTE_KBD_DIS));
    cmd(KBD_CMD_AUX_DISABLE);
    TEST_ASSERT(read_cmdbyte() & KBD_CMDBYTE_AUX_DIS);
    cmd(KBD_CMD_AUX_ENABLE);
    TEST_ASSERT(!(read_cmdbyte() & KBD_CMDBYTE_AUX_DIS));
}

/* controller self-tests */

TEST_CASE(self_test_replies_55_and_sets_sys) {
    fresh();
    cmd_arg(KBD_CMD_WRITE_CMDBYTE, CMDBYTE_DEFAULT & ~KBD_CMDBYTE_SYS);
    cmd(KBD_CMD_SELF_TEST);
    TEST_ASSERT(status() & KBD_STATUS_SYS);
    TEST_ASSERT_EQ_U32(rd(), 0x55);
}
TEST_CASE(interface_tests_reply_00) {
    fresh();
    cmd(KBD_CMD_KBD_TEST);
    TEST_ASSERT_EQ_U32(rd(), 0x00);
    cmd(KBD_CMD_AUX_TEST);
    TEST_ASSERT_EQ_U32(rd(), 0x00);
}
TEST_CASE(controller_reply_ignores_kbd_disable) {
    fresh();
    // Linux disables the keyboard port before it reads the command byte
    cmd(KBD_CMD_KBD_DISABLE);
    cmd(KBD_CMD_READ_CMDBYTE);
    TEST_ASSERT(status() & KBD_STATUS_OBF);
    TEST_ASSERT_EQ_U32(rd(), CMDBYTE_DEFAULT | KBD_CMDBYTE_KBD_DIS);
}

/* output port: A20 and reset */

TEST_CASE(output_port_bit1_opens_and_closes_a20) {
    fresh();
    // Enable A20 the classic way: D1h, DFh
    cmd_arg(KBD_CMD_WRITE_OUTPORT, 0xDF);
    TEST_ASSERT(a20_calls >= 1);
    TEST_ASSERT(a20_state);
    TEST_ASSERT_EQ_U32(read_outport(), 0xDF);
    // And close it again
    cmd_arg(KBD_CMD_WRITE_OUTPORT, OUTPORT_DEFAULT);
    TEST_ASSERT(!a20_state);
    TEST_ASSERT_EQ_U32(read_outport(), OUTPORT_DEFAULT);
    // Expected: neither write had bit 0 low
    TEST_ASSERT_EQ_U32(reset_calls, 0);
}
TEST_CASE(output_port_bit0_low_resets_the_cpu) {
    fresh();
    // DEh: A20 on, reset line driven low
    cmd_arg(KBD_CMD_WRITE_OUTPORT, 0xDE);
    TEST_ASSERT_EQ_U32(reset_calls, 1);
}
TEST_CASE(outport_argument_skips_the_keyboard) {
    fresh();
    // EDh after D1h is an output port value: A20 off, reset idle, LEDs untouched
    cmd_arg(KBD_CMD_WRITE_OUTPORT, 0xED);
    TEST_ASSERT(!a20_state);
    TEST_ASSERT_EQ_U32(reset_calls, 0);
    TEST_ASSERT_EQ_U32(kbd.keyboard.pending_cmd, 0);
    TEST_ASSERT(!(status() & KBD_STATUS_OBF));
}
TEST_CASE(pulse_fe_resets_the_cpu) {
    fresh();
    cmd(0xFE);
    TEST_ASSERT_EQ_U32(reset_calls, 1);
}
TEST_CASE(pulse_ff_pulses_nothing) {
    fresh();
    // FFh: every line bit is 1, so no line is pulsed low
    cmd(0xFF);
    TEST_ASSERT_EQ_U32(reset_calls, 0);
}

/* the output buffer and IRQ1 */

TEST_CASE(scancode_sets_obf_and_raises_irq1) {
    fresh();
    kbd_push_scancode(&kbd, 0x1E);   // A make
    // Expected: keyboard data, not mouse data
    TEST_ASSERT(status() & KBD_STATUS_OBF);
    TEST_ASSERT(!(status() & KBD_STATUS_AUXB));
    TEST_ASSERT(irq_level[1]);
    TEST_ASSERT(!irq_level[12]);
    // Expected: a byte in the buffer counts as pending output even with empty queues
    TEST_ASSERT(kbd_has_pending_output(&kbd));
}
TEST_CASE(reading_60h_clears_obf_and_lowers_irq1) {
    fresh();
    kbd_push_scancode(&kbd, 0x1E);
    TEST_ASSERT_EQ_U32(rd(), 0x1E);
    TEST_ASSERT(!(status() & KBD_STATUS_OBF));
    TEST_ASSERT(!irq_level[1]);
}
TEST_CASE(reading_an_empty_buffer_returns_the_last_byte) {
    fresh();
    kbd_push_scancode(&kbd, 0x1E);
    rd();
    // Expected: the stale byte, and OBF stays clear
    TEST_ASSERT_EQ_U32(in(KBD_PORT_DATA), 0x1E);
    TEST_ASSERT(!(status() & KBD_STATUS_OBF));
}
TEST_CASE(scancodes_arrive_in_order) {
    fresh();
    // Up arrow: E0 48 make, E0 C8 break
    kbd_push_scancode(&kbd, 0xE0);
    kbd_push_scancode(&kbd, 0x48);
    kbd_push_scancode(&kbd, 0xE0);
    kbd_push_scancode(&kbd, 0xC8);
    TEST_ASSERT_EQ_U32(rd(), 0xE0);
    TEST_ASSERT_EQ_U32(rd(), 0x48);
    TEST_ASSERT_EQ_U32(rd(), 0xE0);
    TEST_ASSERT_EQ_U32(rd(), 0xC8);
    TEST_ASSERT(!kbd_has_pending_output(&kbd));
}
TEST_CASE(each_byte_gets_its_own_irq1_edge) {
    fresh();
    // Initial values: two bytes, one in the buffer and one queued
    kbd_push_scancode(&kbd, 0x1E);
    kbd_push_scancode(&kbd, 0x9E);
    TEST_ASSERT_EQ_U32(irq_rises[1], 1);
    // Reading the first loads the second: the edge-triggered PIC needs a new rising edge
    rd();
    TEST_ASSERT(irq_level[1]);
    TEST_ASSERT_EQ_U32(irq_rises[1], 2);
    rd();
    TEST_ASSERT(!irq_level[1]);
}
TEST_CASE(kbd_int_off_keeps_irq1_low) {
    fresh();
    cmd_arg(KBD_CMD_WRITE_CMDBYTE, CMDBYTE_DEFAULT & ~KBD_CMDBYTE_KBD_INT);
    kbd_push_scancode(&kbd, 0x1E);
    // Expected: polled mode, the byte is there but no interrupt
    TEST_ASSERT(status() & KBD_STATUS_OBF);
    TEST_ASSERT(!irq_level[1]);
    TEST_ASSERT_EQ_U32(irq_rises[1], 0);
}
TEST_CASE(disabled_kbd_port_holds_scancodes_until_enabled) {
    fresh();
    cmd(KBD_CMD_KBD_DISABLE);
    kbd_push_scancode(&kbd, 0x1E);
    // Expected: queued, not delivered
    TEST_ASSERT(!(status() & KBD_STATUS_OBF));
    TEST_ASSERT(kbd_has_pending_output(&kbd));
    // AEh releases it
    cmd(KBD_CMD_KBD_ENABLE);
    TEST_ASSERT(status() & KBD_STATUS_OBF);
    TEST_ASSERT(irq_level[1]);
    TEST_ASSERT_EQ_U32(rd(), 0x1E);
}

/* keyboard device commands (60h with nothing pending) */

TEST_CASE(keyboard_reset_acks_then_passes) {
    fresh();
    data(0xFF);
    // Expected: both bytes, in order, none overwritten
    TEST_ASSERT_EQ_U32(rd(), 0xFA);
    TEST_ASSERT_EQ_U32(rd(), 0xAA);
    TEST_ASSERT(!kbd_has_pending_output(&kbd));
}
TEST_CASE(set_leds_acks_the_command_and_the_argument) {
    fresh();
    // EDh: the keyboard ACKs and waits for the mask
    data(0xED);
    TEST_ASSERT_EQ_U32(rd(), 0xFA);
    // 04h: Caps Lock, ACKed again
    data(0x04);
    TEST_ASSERT_EQ_U32(rd(), 0xFA);
    TEST_ASSERT_EQ_U32(kbd.keyboard.leds, 0x04);
    TEST_ASSERT_EQ_U32(kbd.keyboard.pending_cmd, 0);
}
TEST_CASE(byte_after_the_led_mask_is_a_new_command) {
    fresh();
    data(0xED); rd();
    data(0x02); rd();
    // EEh is echoed, not taken as another LED mask
    data(0xEE);
    TEST_ASSERT_EQ_U32(rd(), 0xEE);
    TEST_ASSERT_EQ_U32(kbd.keyboard.leds, 0x02);
}
TEST_CASE(echo_returns_ee_without_ack) {
    fresh();
    data(0xEE);
    TEST_ASSERT_EQ_U32(rd(), 0xEE);
    TEST_ASSERT(!kbd_has_pending_output(&kbd));
}
TEST_CASE(identify_returns_mf2_id) {
    fresh();
    data(0xF2);
    TEST_ASSERT_EQ_U32(rd(), 0xFA);
    TEST_ASSERT_EQ_U32(rd(), 0xAB);
    TEST_ASSERT_EQ_U32(rd(), 0x41);
}
TEST_CASE(set_scancode_set_acks_twice) {
    fresh();
    data(0xF0);
    TEST_ASSERT_EQ_U32(rd(), 0xFA);
    data(0x01);
    TEST_ASSERT_EQ_U32(rd(), 0xFA);
    TEST_ASSERT_EQ_U32(kbd.keyboard.scancode_set, 1);
}
TEST_CASE(disable_scanning_drops_keys) {
    fresh();
    data(0xF5);
    TEST_ASSERT_EQ_U32(rd(), 0xFA);
    kbd_push_scancode(&kbd, 0x1E);
    TEST_ASSERT(!kbd_has_pending_output(&kbd));
    // F4h turns scanning back on
    data(0xF4);
    TEST_ASSERT_EQ_U32(rd(), 0xFA);
    kbd_push_scancode(&kbd, 0x1E);
    TEST_ASSERT_EQ_U32(rd(), 0x1E);
}
TEST_CASE(unknown_keyboard_command_asks_for_resend) {
    fresh();
    data(0x01);
    TEST_ASSERT_EQ_U32(rd(), 0xFE);
}
TEST_CASE(sending_to_the_keyboard_reenables_its_port) {
    fresh();
    cmd(KBD_CMD_KBD_DISABLE);
    data(0xEE);
    // Expected: the echo comes through and KBD_DIS is gone, AUX_DIS untouched
    TEST_ASSERT_EQ_U32(rd(), 0xEE);
    TEST_ASSERT(!(kbd.command_byte & KBD_CMDBYTE_KBD_DIS));
    TEST_ASSERT_EQ_U32(kbd.command_byte & KBD_CMDBYTE_AUX_DIS, 0);
}

/* mouse device commands (through D4h) and IRQ12 */

TEST_CASE(mouse_reply_sets_auxb) {
    fresh();
    mouse(0xF4);
    TEST_ASSERT(status() & KBD_STATUS_OBF);
    TEST_ASSERT(status() & KBD_STATUS_AUXB);
    TEST_ASSERT_EQ_U32(rd(), 0xFA);
    TEST_ASSERT(kbd.mouse.enabled);
    // Expected: reading clears AUXB with OBF
    TEST_ASSERT(!(status() & (KBD_STATUS_OBF | KBD_STATUS_AUXB)));
}
TEST_CASE(mouse_data_raises_irq12_only_with_aux_int) {
    fresh();
    // Default command byte: AUX_INT off
    mouse(0xF4);
    TEST_ASSERT(!irq_level[12]);
    TEST_ASSERT(!irq_level[1]);
    rd();
    // With AUX_INT on, the ACK raises IRQ12 and never IRQ1
    cmd_arg(KBD_CMD_WRITE_CMDBYTE, CMDBYTE_AUX_IRQ);
    mouse(0xF5);
    TEST_ASSERT(irq_level[12]);
    TEST_ASSERT(!irq_level[1]);
    rd();
    TEST_ASSERT(!irq_level[12]);
}
TEST_CASE(mouse_reset_returns_fa_aa_00) {
    fresh();
    mouse(0xFF);
    TEST_ASSERT_EQ_U32(rd(), 0xFA);
    TEST_ASSERT_EQ_U32(rd(), 0xAA);
    TEST_ASSERT_EQ_U32(rd(), 0x00);
}
TEST_CASE(mouse_identify_returns_00) {
    fresh();
    mouse(0xF2);
    TEST_ASSERT_EQ_U32(rd(), 0xFA);
    TEST_ASSERT_EQ_U32(rd(), 0x00);
    TEST_ASSERT(!kbd_has_pending_output(&kbd));
}
TEST_CASE(mouse_sample_rate_takes_an_argument) {
    fresh();
    mouse(0xF3);
    TEST_ASSERT_EQ_U32(rd(), 0xFA);
    mouse(40);
    TEST_ASSERT_EQ_U32(rd(), 0xFA);
    TEST_ASSERT_EQ_U32(kbd.mouse.sample_rate, 40);
    // Expected: the argument was consumed, so F2h is a command again
    mouse(0xF2);
    TEST_ASSERT_EQ_U32(rd(), 0xFA);
    TEST_ASSERT_EQ_U32(rd(), 0x00);
    TEST_ASSERT_EQ_U32(kbd.mouse.sample_rate, 40);
}
TEST_CASE(mouse_resolution_takes_an_argument) {
    fresh();
    mouse(0xE8); rd();
    mouse(0x03); rd();
    TEST_ASSERT_EQ_U32(kbd.mouse.resolution, 3);
    TEST_ASSERT_EQ_U32(kbd.mouse.pending_cmd, 0);
}
TEST_CASE(mouse_status_after_reset) {
    fresh();
    mouse(0xE9);
    // Expected: FA, then stream mode/disabled/1:1/no buttons, resolution 2, 100 samples/s
    TEST_ASSERT_EQ_U32(rd(), 0xFA);
    TEST_ASSERT_EQ_U32(rd(), 0x00);
    TEST_ASSERT_EQ_U32(rd(), 0x02);
    TEST_ASSERT_EQ_U32(rd(), 100);
}
TEST_CASE(mouse_status_reports_mode_bits) {
    fresh();
    mouse(0xF4); rd();   // enabled  -> bit 5
    mouse(0xE7); rd();   // 2:1      -> bit 4
    mouse(0xF0); rd();   // remote   -> bit 6
    mouse(0xE9);
    TEST_ASSERT_EQ_U32(rd(), 0xFA);
    TEST_ASSERT_EQ_U32(rd(), 0x70);
}
TEST_CASE(mouse_status_reorders_the_buttons) {
    fresh();
    // Packet order is L=bit0 R=bit1 M=bit2; status order is R=bit0 M=bit1 L=bit2
    kbd_mouse_event(&kbd, 0, 0, 0x01);   // left
    mouse(0xE9); rd();
    TEST_ASSERT_EQ_U32(rd(), 0x04);
    rd(); rd();
    kbd_mouse_event(&kbd, 0, 0, 0x02);   // right
    mouse(0xE9); rd();
    TEST_ASSERT_EQ_U32(rd(), 0x01);
    rd(); rd();
    kbd_mouse_event(&kbd, 0, 0, 0x04);   // middle
    mouse(0xE9); rd();
    TEST_ASSERT_EQ_U32(rd(), 0x02);
}
TEST_CASE(unknown_mouse_command_asks_for_resend) {
    fresh();
    mouse(0x01);
    TEST_ASSERT_EQ_U32(rd(), 0xFE);
}

/* mouse movement packets */

TEST_CASE(disabled_mouse_sends_no_packet) {
    fresh();
    kbd_mouse_event(&kbd, 5, 5, 0x01);
    TEST_ASSERT(!kbd_has_pending_output(&kbd));
}
TEST_CASE(remote_mode_sends_no_packet) {
    fresh();
    mouse(0xF4); rd();
    mouse(0xF0); rd();
    kbd_mouse_event(&kbd, 5, 5, 0);
    TEST_ASSERT(!kbd_has_pending_output(&kbd));
}
TEST_CASE(packet_has_sync_bit_and_flips_y) {
    fresh();
    mouse(0xF4); rd();
    // Host: right 5, up 3 (host Y grows down)
    kbd_mouse_event(&kbd, 5, -3, 0x01);
    TEST_ASSERT(status() & KBD_STATUS_AUXB);
    TEST_ASSERT_EQ_U32(rd(), 0x09);      // sync | left
    TEST_ASSERT_EQ_U32(rd(), 0x05);
    TEST_ASSERT_EQ_U32(rd(), 0x03);      // PS/2 Y grows up
    TEST_ASSERT(!kbd_has_pending_output(&kbd));
}
TEST_CASE(negative_deltas_set_the_ninth_bit) {
    fresh();
    mouse(0xF4); rd();
    // Host: left 1, down 2 -> PS/2 dx = -1, dy = -2
    kbd_mouse_event(&kbd, -1, 2, 0);
    TEST_ASSERT_EQ_U32(rd(), 0x38);      // sync | X sign | Y sign
    TEST_ASSERT_EQ_U32(rd(), 0xFF);
    TEST_ASSERT_EQ_U32(rd(), 0xFE);
}
TEST_CASE(large_deltas_clamp_and_flag_overflow) {
    fresh();
    mouse(0xF4); rd();
    // X too far right, Y too far up (host -300 -> PS/2 +300)
    kbd_mouse_event(&kbd, 300, -300, 0);
    TEST_ASSERT_EQ_U32(rd(), 0xC8);      // sync | X overflow | Y overflow
    TEST_ASSERT_EQ_U32(rd(), 0xFF);      // +255
    TEST_ASSERT_EQ_U32(rd(), 0xFF);      // +255
    // X too far left, Y too far down
    kbd_mouse_event(&kbd, -300, 300, 0);
    TEST_ASSERT_EQ_U32(rd(), 0xF8);      // sync | both signs | both overflows
    TEST_ASSERT_EQ_U32(rd(), 0x00);      // -256
    TEST_ASSERT_EQ_U32(rd(), 0x00);      // -256
}
TEST_CASE(packet_raises_irq12_once_per_byte) {
    fresh();
    cmd_arg(KBD_CMD_WRITE_CMDBYTE, CMDBYTE_AUX_IRQ);
    mouse(0xF4); rd();
    memset(irq_rises, 0, sizeof irq_rises);
    kbd_mouse_event(&kbd, 1, 1, 0);
    rd(); rd(); rd();
    TEST_ASSERT_EQ_U32(irq_rises[12], 3);
    TEST_ASSERT_EQ_U32(irq_rises[1], 0);
}
TEST_CASE(full_queue_drops_whole_packets) {
    fresh();
    mouse(0xF4); rd();
    // 21 packets fill the buffer + 62 queued bytes; the 22nd does not fit and must not be split
    for(int i = 0; i < 22; i++)
        kbd_mouse_event(&kbd, 1, 0, 0);
    // Expected: exactly 21 whole packets, each starting with the sync bit
    int bytes = 0;
    while(status() & KBD_STATUS_OBF) {
        u8 b = rd();
        if(bytes % 3 == 0) TEST_ASSERT(b & 0x08);
        bytes++;
    }
    TEST_ASSERT_EQ_U32(bytes, 63);
}

/* a key of several bytes */

/* fill the keyboard queue until `free_slots` are left, the first byte sits in the output buffer */
static void queue_with_free_slots(u8 free_slots) {
    fresh();
    kbd_push_scancode(&kbd, 0x1E);
    for(u8 i=0; i<KBD_QUEUE_SIZE - free_slots; i++)
        kbd_push_scancode(&kbd, 0x1E);
}
/* read everything that is pending and return how many bytes there were */
static u32 drain(void) {
    u32 bytes = 0;
    while(status() & KBD_STATUS_OBF) {
        rd();
        bytes++;
    }
    return bytes;
}

TEST_CASE(key_of_two_bytes_arrives_in_order) {
    // Initial values: right arrow make
    static const u8 key[] = { 0xE0, 0x4D };
    fresh();

    // Expected
    TEST_ASSERT(kbd_push_key(&kbd, key, 2));
    TEST_ASSERT_EQ_U32(rd(), 0xE0);
    TEST_ASSERT_EQ_U32(rd(), 0x4D);
    TEST_ASSERT(!kbd_has_pending_output(&kbd));
}
TEST_CASE(key_of_six_bytes_arrives_in_order) {
    // Initial values: pause
    static const u8 key[] = { 0xE1, 0x1D, 0x45, 0xE1, 0x9D, 0xC5 };
    u8 count_wrong = 0;
    fresh();

    TEST_ASSERT(kbd_push_key(&kbd, key, 6));

    // Expected
    for(u8 i=0; i<6; i++)
        if(rd() != key[i]) count_wrong++;
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT(!kbd_has_pending_output(&kbd));
}
TEST_CASE(key_raises_irq1_once_per_byte) {
    // Initial values
    static const u8 key[] = { 0xE0, 0x4D };
    fresh();

    kbd_push_key(&kbd, key, 2);

    // Expected: one edge for the prefix, the next when the read loads the code
    TEST_ASSERT_EQ_U32(irq_rises[1], 1);
    rd();
    TEST_ASSERT_EQ_U32(irq_rises[1], 2);
    rd();
    TEST_ASSERT(!irq_level[1]);
}
TEST_CASE(key_that_fits_the_last_slots_is_taken) {
    // Initial values
    static const u8 key[] = { 0xE0, 0x4D };
    queue_with_free_slots(2);

    // Expected: the byte in the buffer, 62 queued and the two of the key
    TEST_ASSERT(kbd_push_key(&kbd, key, 2));
    TEST_ASSERT_EQ_U32(drain(), 1 + KBD_QUEUE_SIZE);
}
TEST_CASE(key_is_refused_whole_when_one_slot_is_free) {
    // Initial values
    static const u8 key[] = { 0xE0, 0x4D };
    queue_with_free_slots(1);

    // Expected: no prefix left behind without its code
    TEST_ASSERT(!kbd_push_key(&kbd, key, 2));
    TEST_ASSERT_EQ_U32(drain(), 1 + KBD_QUEUE_SIZE - 1);
}
TEST_CASE(refused_key_fits_after_a_read) {
    // Initial values
    static const u8 key[] = { 0xE0, 0x4D };
    queue_with_free_slots(1);
    TEST_ASSERT(!kbd_push_key(&kbd, key, 2));

    // Expected: the read moves a queued byte to the buffer and frees its slot
    rd();
    TEST_ASSERT(kbd_push_key(&kbd, key, 2));
}
TEST_CASE(scancode_on_a_full_queue_is_dropped) {
    // Initial values
    queue_with_free_slots(0);

    kbd_push_scancode(&kbd, 0x9E);

    // Expected: nothing overwritten, the bytes that were there come out
    u8 count_wrong = 0;
    for(u8 i=0; i<1 + KBD_QUEUE_SIZE; i++)
        if(rd() != 0x1E) count_wrong++;
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT(!kbd_has_pending_output(&kbd));
}
TEST_CASE(key_with_scanning_off_is_refused) {
    // Initial values
    static const u8 key[] = { 0xE0, 0x4D };
    fresh();
    data(0xF5);
    TEST_ASSERT_EQ_U32(rd(), 0xFA);

    // Expected
    TEST_ASSERT(!kbd_push_key(&kbd, key, 2));
    TEST_ASSERT(!kbd_has_pending_output(&kbd));
}
TEST_CASE(key_of_no_bytes_is_refused) {
    // Initial values
    static const u8 key[] = { 0x1E };
    fresh();

    // Expected
    TEST_ASSERT(!kbd_push_key(&kbd, key, 0));
    TEST_ASSERT(!kbd_has_pending_output(&kbd));
}

TEST_MAIN_BEGIN("kbd8042")
TEST_RUN(reset_leaves_the_post_bios_state);
TEST_RUN(reset_drops_queued_bytes_and_lowers_irq1);
TEST_RUN(status_read_has_no_side_effect);
TEST_RUN(cmd_bit_tracks_the_last_port_written);
TEST_RUN(command_byte_round_trips);
TEST_RUN(controller_argument_is_consumed);
TEST_RUN(command_byte_sys_bit_shows_in_status);
TEST_RUN(cmdbyte_argument_skips_the_keyboard);
TEST_RUN(enabling_kbd_int_raises_irq1_for_a_waiting_byte);
TEST_RUN(port_enables_toggle_the_command_byte);
TEST_RUN(self_test_replies_55_and_sets_sys);
TEST_RUN(interface_tests_reply_00);
TEST_RUN(controller_reply_ignores_kbd_disable);
TEST_RUN(output_port_bit1_opens_and_closes_a20);
TEST_RUN(output_port_bit0_low_resets_the_cpu);
TEST_RUN(outport_argument_skips_the_keyboard);
TEST_RUN(pulse_fe_resets_the_cpu);
TEST_RUN(pulse_ff_pulses_nothing);
TEST_RUN(scancode_sets_obf_and_raises_irq1);
TEST_RUN(reading_60h_clears_obf_and_lowers_irq1);
TEST_RUN(reading_an_empty_buffer_returns_the_last_byte);
TEST_RUN(scancodes_arrive_in_order);
TEST_RUN(each_byte_gets_its_own_irq1_edge);
TEST_RUN(kbd_int_off_keeps_irq1_low);
TEST_RUN(disabled_kbd_port_holds_scancodes_until_enabled);
TEST_RUN(keyboard_reset_acks_then_passes);
TEST_RUN(set_leds_acks_the_command_and_the_argument);
TEST_RUN(byte_after_the_led_mask_is_a_new_command);
TEST_RUN(echo_returns_ee_without_ack);
TEST_RUN(identify_returns_mf2_id);
TEST_RUN(set_scancode_set_acks_twice);
TEST_RUN(disable_scanning_drops_keys);
TEST_RUN(unknown_keyboard_command_asks_for_resend);
TEST_RUN(sending_to_the_keyboard_reenables_its_port);
TEST_RUN(mouse_reply_sets_auxb);
TEST_RUN(mouse_data_raises_irq12_only_with_aux_int);
TEST_RUN(mouse_reset_returns_fa_aa_00);
TEST_RUN(mouse_identify_returns_00);
TEST_RUN(mouse_sample_rate_takes_an_argument);
TEST_RUN(mouse_resolution_takes_an_argument);
TEST_RUN(mouse_status_after_reset);
TEST_RUN(mouse_status_reports_mode_bits);
TEST_RUN(mouse_status_reorders_the_buttons);
TEST_RUN(unknown_mouse_command_asks_for_resend);
TEST_RUN(disabled_mouse_sends_no_packet);
TEST_RUN(remote_mode_sends_no_packet);
TEST_RUN(packet_has_sync_bit_and_flips_y);
TEST_RUN(negative_deltas_set_the_ninth_bit);
TEST_RUN(large_deltas_clamp_and_flag_overflow);
TEST_RUN(packet_raises_irq12_once_per_byte);
TEST_RUN(full_queue_drops_whole_packets);
TEST_RUN(key_of_two_bytes_arrives_in_order);
TEST_RUN(key_of_six_bytes_arrives_in_order);
TEST_RUN(key_raises_irq1_once_per_byte);
TEST_RUN(key_that_fits_the_last_slots_is_taken);
TEST_RUN(key_is_refused_whole_when_one_slot_is_free);
TEST_RUN(refused_key_fits_after_a_read);
TEST_RUN(scancode_on_a_full_queue_is_dropped);
TEST_RUN(key_with_scanning_off_is_refused);
TEST_RUN(key_of_no_bytes_is_refused);
TEST_MAIN_END()
