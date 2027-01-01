// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Keyboard Controller *********************************************
 * @file kbd8042.h
 * @author Lubrin, Clarence, U.
 * @details 8042 keyboard controller (ports 60h/64h), PS/2 keyboard (IRQ1) and PS/2 mouse (IRQ12),
 *          plus the A20 gate and system-reset outputs.
 */
#ifndef open386_DEV_KBD8042_H
#define open386_DEV_KBD8042_H

#include "types.h"
#include "dev/irq.h"

#define KBD_PORT_DATA   0x60
#define KBD_PORT_STATUS 0x64    // read
#define KBD_PORT_CMD    0x64    // write

/* Status register bits. */
#define KBD_STATUS_OBF     (1u << 0)    // output buffer full
#define KBD_STATUS_IBF     (1u << 1)    // input buffer full
#define KBD_STATUS_SYS     (1u << 2)
#define KBD_STATUS_CMD     (1u << 3)    // last write was a command
#define KBD_STATUS_INHIBIT (1u << 4)
#define KBD_STATUS_AUXB    (1u << 5)    // output buffer holds mouse data
#define KBD_STATUS_TIMEOUT (1u << 6)
#define KBD_STATUS_PARITY  (1u << 7)

/* Command byte bits (controller RAM byte 0). */
#define KBD_CMDBYTE_KBD_INT   (1u << 0)
#define KBD_CMDBYTE_AUX_INT   (1u << 1)
#define KBD_CMDBYTE_SYS       (1u << 2)
#define KBD_CMDBYTE_KBD_DIS   (1u << 4)
#define KBD_CMDBYTE_AUX_DIS   (1u << 5)
#define KBD_CMDBYTE_XLAT      (1u << 6) // scan code set 2 -> set 1 translation

/* Controller commands written to 64h. */
#define KBD_CMD_READ_CMDBYTE  0x20
#define KBD_CMD_WRITE_CMDBYTE 0x60
#define KBD_CMD_AUX_DISABLE   0xA7
#define KBD_CMD_AUX_ENABLE    0xA8
#define KBD_CMD_AUX_TEST      0xA9
#define KBD_CMD_SELF_TEST     0xAA
#define KBD_CMD_KBD_TEST      0xAB
#define KBD_CMD_KBD_DISABLE   0xAD
#define KBD_CMD_KBD_ENABLE    0xAE
#define KBD_CMD_READ_OUTPORT  0xD0
#define KBD_CMD_WRITE_OUTPORT 0xD1  // bit 1 = A20, bit 0 = reset (active low)
#define KBD_CMD_WRITE_AUX     0xD4
#define KBD_CMD_PULSE_BASE    0xF0  // F0-FF pulse output lines; FE = CPU reset

#define KBD_QUEUE_SIZE 64

typedef struct kbd_queue {
    u8 data[KBD_QUEUE_SIZE];
    u8 head, tail, count;
} KBDQueue;

typedef struct ps2_keyboard {
    bool enabled;         // scanning enabled (F4h), disabled by F5h
    u8   pending_cmd;     // keyboard command awaiting its argument byte (e.g. EDh LEDs, F3h typematic), 0 if none
    u8   leds;            // bit 0 = Scroll Lock, bit 1 = Num Lock, bit 2 = Caps Lock
    u8   scancode_set;
} PS2Keyboard;

typedef struct ps2_mouse {
    bool enabled;         // data reporting enabled (F4h)
    bool streaming;
    u8   sample_rate;
    u8   resolution;
    bool scaling_2to1;
    u8   buttons;
    s32  acc_dx, acc_dy;
    u8   pending_cmd;     // expecting an argument byte for the PS/2 mouse command
} PS2Mouse;

typedef struct kbd8042 {
    u8 status;
    u8 command_byte;
    u8 output_port;       // bit 1 = A20
    u8 pending_cmd;       // 8042 controller command awaiting its data byte, 0 if none
    u8 output_buffer;
    bool output_is_aux;   // remembers which queue the current byte came from, to set AUXB and pick the right IRQ
    KBDQueue kbd_queue;   // hold bytes waiting to enter the one-byte buffer.
    KBDQueue aux_queue;
    PS2Keyboard keyboard;
    PS2Mouse mouse;
    IRQLine irq1;
    IRQLine irq12;
    void (*a20_set)(void *ctx, bool enabled);
    void (*system_reset)(void *ctx);
    void *ctx;
} KBD8042;

void kbd_init(KBD8042 *kbd, const IRQLine *irq1, const IRQLine *irq12,
              void (*a20_set)(void *ctx, bool enabled), void (*system_reset)(void *ctx), void *ctx);
void kbd_reset(KBD8042 *kbd);
u32 kbd_io_read(void *ctx, u16 port, u8 size);
void kbd_io_write(void *ctx, u16 port, u8 size, u32 value);
/* Host input: scan code set 1 bytes (make/break), mouse motion/buttons. */
void kbd_push_scancode(KBD8042 *kbd, u8 scancode);
/* One key of several bytes (prefix and code, or a longer sequence), queued whole or not at all. */
bool kbd_push_key(KBD8042 *kbd, const u8 *bytes, u8 count);
void kbd_mouse_event(KBD8042 *kbd, s32 dx, s32 dy, u8 buttons);
/* Moves the next byte into output_buffer only when OBF is clear, then raises IRQ1 or IRQ12 */
void kbd_tick(KBD8042 *kbd, u64 now_cycles);   
bool kbd_has_pending_output(const KBD8042 *kbd);

#endif  // open386_DEV_KBD8042_H
