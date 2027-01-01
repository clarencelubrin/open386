// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Keyboard Controller *********************************************
 * @file kbd8042.c
 * @author Lubrin, Clarence, U.
 * @details 8042 keyboard controller + PS/2 devices
 * 
 * The Intel 8042 is a microcontroller with its own CPU, ROM and 256 bytes of RAM, 
 * running firmware IBM wrote. The keyboard has a second microcontroller inside it.
 * 
 * It is a keyboard controller and also runs the mouse, the A20 gate, and the CPU
 * reset line.
 * 
 *            Port 60h/64h
 * +-----------+         +---------------+ serial cable    +---------------+
 * | CPU       |<------->| 8042          |<--------------->| keyboard MCU  |
 * +-----------+         | (motherboard) |                 | (in keyboard) |
 *      ^                |               |<--------------->| PS/2 mouse    |
 *      | IRQ1/IRQ12     |               | second channel  +---------------+
 *      +----------------|               |
 *           A20 gate <--| Output port   |
 *          CPU reset <--|               |
 *                       +---------------+
 * 
 * Ports
 * > 60h - Read: the output buffer, one byte from the keyboard, the mouse or the controller
 *         Write: a byte for the keyboard, or the argument of a 64h command
 * > 64h - Read: the status register
 *         Write: a controller command (KBD_CMD_*)
 * 
 * Status register
 * - 8042 has one output byte, the output_buffer, plus the status bits that describe it
 * 
 * Status bits
 * > Bit 0 - Output buffer full (OBF) - byte for the CPU at 60h, reading 60h clears it
 * > Bit 1 - Input buffer full (IBF)  - 8042 hasn't consumed your last write yet, so wait before writing again
 * > Bit 2 - Self-tested passed (SYS) - set by the firmware at power-on
 * > Bit 3 - Command (CMD)            - last write went to 64h (command)
 * > Bit 4 - Auxiliary (AUXB)         - the byte in the buffer came from mouse
 * 
 * Command byte
 * > Bit 0 - KBD_INT - raise IRQ1 when keyboard data arrives
 * > Bit 1 - AUX_INT - raise IRQ12 when mouse data arrives
 * > Bit 4 - KBD_DIS - disable the keyboard clock (no data)
 * > Bit 5 - AUX_DIS - disable the mouse clock
 * > Bit 6 - XLAT    - set 2 -> set 1 translation
 */
#include "dev/kbd8042.h"
#include "util/log.h"
#include <string.h>

/* KBDQueue helpers */

/* Push byte to the KBDQueue */
static bool q_push(KBDQueue *q, u8 b) {
    if(q->count == KBD_QUEUE_SIZE) return false;
    q->data[q->tail] = b;
    q->tail = (q->tail + 1) % KBD_QUEUE_SIZE;
    q->count++;
    return true;
}
/* Pop byte to the KBDQueue */
static u8 q_pop(KBDQueue *q) {
    if(q->count == 0) return -1;
    u8 b = q->data[q->head];
    q->head = (q->head + 1) % KBD_QUEUE_SIZE;
    q->count--;
    return b;
}
/* Check if KBDQueue is empty */
static bool q_empty(const KBDQueue *q) {
    return q->count == 0;
}
/* Clear the KBDQueue */
static void q_clear(KBDQueue *q) {
    q->head = 0;
    q->tail = 0;
    q->count = 0;
}
/* Reset the keyboard device */
static void keyboard_reset(PS2Keyboard *k) {
    k->enabled = true;
    k->pending_cmd = 0;
    k->leds = 0;
    k->scancode_set = 2;
}
/* Reset the mouse device */
static void mouse_reset(PS2Mouse *m) {
    memset(m, 0, sizeof(*m));   // set all to zero/false
    m->streaming = true;
    m->sample_rate = 100;
    m->resolution = 2;
}
/* Raise or lower the IRQ1/IRQ12 line based on the output buffer flag and kbd/aux interrupt */
static void update_irqs(KBD8042 *kbd) {
    bool full = kbd->status & KBD_STATUS_OBF;   // check if the output buffer is full
    bool aux = kbd->status & KBD_STATUS_AUXB;   // check if the mouse is selected
    // determine if irq1/irq12 to raise or lower 
    if(full && !aux && (kbd->command_byte & KBD_CMDBYTE_KBD_INT))
        irq_line_raise(&kbd->irq1);
    else
        irq_line_lower(&kbd->irq1);
    if(full && aux && (kbd->command_byte & KBD_CMDBYTE_AUX_INT))
        irq_line_raise(&kbd->irq12);
    else
        irq_line_lower(&kbd->irq12);
}
/* Refill the buffer by popping from the queue */
static void refill(KBD8042 *kbd) {
    if(kbd->status & KBD_STATUS_OBF) return;    // buffer is occupied, caller must wait
    // kbd_queue not empty and keyboard is not disabled
    if(!q_empty(&kbd->kbd_queue) && !(kbd->command_byte & KBD_CMDBYTE_KBD_DIS)) {
        kbd->output_buffer = q_pop(&kbd->kbd_queue);
        kbd->output_is_aux = false; // set its from keyboard
        kbd->status = (kbd->status | KBD_STATUS_OBF) & ~KBD_STATUS_AUXB;
    }
    else if(!q_empty(&kbd->aux_queue) && !(kbd->command_byte & KBD_CMDBYTE_AUX_DIS)) {
        kbd->output_buffer = q_pop(&kbd->aux_queue);
        kbd->output_is_aux = true; // set its from mouse/aux
        kbd->status |= KBD_STATUS_OBF | KBD_STATUS_AUXB;
    }
    update_irqs(kbd);
}
/* Send reply from the controller */
static void controller_reply(KBD8042 *kbd, u8 b) {
    // replies skip the queue because KBD_DIS blocks it
    // drivers flush 60h in practice before they send controller commands
    kbd->output_buffer = b;     // set output buffer
    kbd->output_is_aux = false; // set the aux indicator to false
    kbd->status = (kbd->status | KBD_STATUS_OBF) & ~KBD_STATUS_AUXB;
    update_irqs(kbd);           // update the irq1/12
}
/* Queue the keyboard reply */
static void kbd_reply(KBD8042 *kbd, u8 b) {
    q_push(&kbd->kbd_queue, b);
    refill(kbd);
}
/* Queue the mouse reply */
static void aux_reply(KBD8042 *kbd, u8 b) {
    q_push(&kbd->aux_queue, b);
    refill(kbd);
}
/* Handle mouse writes */
static void mouse_write(KBD8042 *kbd, u8 value) {
    PS2Mouse *m = &kbd->mouse;
    if(m->pending_cmd) {
        u8 cmd = m->pending_cmd;
        m->pending_cmd = 0;
        switch(cmd) {
            case 0xF3:
                m->sample_rate = value;
                break;
            case 0xE8:
                m->resolution = value & 3;
                break;
        }
        aux_reply(kbd, 0xFA);
        return;
    }
    switch(value) {
        case 0xF3: case 0xE8:
            aux_reply(kbd, 0xFA);
            m->pending_cmd = value; // argument follows
            break;
        case 0xE6:
            m->scaling_2to1 = false;
            aux_reply(kbd, 0xFA);
            break;
        case 0xE7:
            m->scaling_2to1 = true;
            aux_reply(kbd, 0xFA);
            break;
        case 0xEA:
            m->streaming = true;    // stream mode
            aux_reply(kbd, 0xFA);
            break;
        case 0xF0:
            m->streaming = false;   // remote mode
            aux_reply(kbd, 0xFA);
            break;
        case 0xF4:
            m->enabled = true;
            aux_reply(kbd, 0xFA);
            break;
        case 0xF5:
            m->enabled = false;
            aux_reply(kbd, 0xFA);
            break;
        case 0xF6:
            m->sample_rate = 100;
            m->resolution = 2;
            m->enabled = false;
            m->scaling_2to1 = 0;
            aux_reply(kbd, 0xFA);
            break;
        case 0xF2:
            aux_reply(kbd, 0xFA);
            aux_reply(kbd, 0x00);   // ID 00 = standard PS/2 mouse
            break;
        case 0xE9: {
            // status byte puts the buttons in a different order from the movement packet
            u8 left     = (m->buttons >> 0) & 1;
            u8 right    = (m->buttons >> 1) & 1;
            u8 middle   = (m->buttons >> 2) & 1;

            u8 status = (m->streaming ? 0 : 0x40)    |  // bit 6: 1=remote mode, 0=streaming
                        (m->enabled ? 0x20 : 0)      |  // bit 5
                        (m->scaling_2to1 ? 0x10 : 0) |  // bit 4
                        (left << 2)   |
                        (middle << 1) |
                        (right << 0);

            aux_reply(kbd, 0xFA);
            aux_reply(kbd, status);
            aux_reply(kbd, m->resolution);
            aux_reply(kbd, m->sample_rate);
            break;
        }
        case 0xFF:
            mouse_reset(m);
            aux_reply(kbd, 0xFA);
            aux_reply(kbd, 0xAA);
            aux_reply(kbd, 0x00);
            break;
        default:
            aux_reply(kbd, 0xFE);   // resend
            break;
    }
}
/* Handle keyboard writes */
static void keyboard_write(KBD8042 *kbd, u8 value) {
    PS2Keyboard *kb = &kbd->keyboard;
    // If there is a pending command from the previous instruction
    // This current command is the second parameter of the prev instruction
    if(kb->pending_cmd) {
        u8 cmd = kb->pending_cmd;
        kb->pending_cmd = 0;   // clear pending cmd first
        switch(cmd) {
            case 0xED:
                kb->leds = value & 7;
                kbd_reply(kbd, 0xFA);    // reply 0xFA
                return;
            case 0xF3:
                // ignore rate
                kbd_reply(kbd, 0xFA);    // reply 0xFA
                return;
            case 0xF0:
                kbd_reply(kbd, 0xFA);    // reply 0xFA
                if(value == 0) kbd_reply(kbd, kb->scancode_set);
                else           kb->scancode_set = value;
                return;
        }
    }
    // Treat as new instruction, act based on the value
    switch(value) {
        case 0xED: case 0xF3: case 0xF0:
            kbd_reply(kbd, 0xFA);
            kb->pending_cmd = value;
            break;
        case 0xEE:  // echo, the one byte with no 0xFA
            kbd_reply(kbd, 0xEE);
            break;
        case 0xF2:  // MF2 keyboard ID (translated)
            kbd_reply(kbd, 0xFA);
            kbd_reply(kbd, 0xAB);
            kbd_reply(kbd, 0x41);
            break;
        case 0xF4:
            kb->enabled = true;
            kbd_reply(kbd, 0xFA);
            break;
        case 0xF5:
            kb->enabled = false;
            kbd_reply(kbd, 0xFA);
            break;
        case 0xF6:  // defaults
            kbd_reply(kbd, 0xFA);
            break;
        case 0xFF:  // reset + self-test passed
            kb->leds = 0;
            kb->enabled = true;
            kbd_reply(kbd, 0xFA);
            kbd_reply(kbd, 0xAA);
            break;
        default:
            kbd_reply(kbd, 0xFE);    // resend unknown
    }
}
/* Initialize the KBD device */
void kbd_init(KBD8042 *kbd, const IRQLine *irq1, const IRQLine *irq12,
              void (*a20_set)(void *ctx, bool enabled), 
              void (*system_reset)(void *ctx), void *ctx) { 
    kbd->irq1 = *irq1;
    kbd->irq12 = *irq12;
    kbd->a20_set = a20_set;
    kbd->system_reset = system_reset;
    kbd->ctx = ctx;
}
/* Reset the KBD device */
void kbd_reset(KBD8042 *kbd) {
    // reset straight into the state a real BIOS leaves behind
    // since the High-level emulated bioBIOS doesn't run POST to configure the controller
    kbd->status = KBD_STATUS_SYS;   // self-test already passed
    kbd->command_byte = KBD_CMDBYTE_KBD_INT | KBD_CMDBYTE_SYS | KBD_CMDBYTE_XLAT;
    kbd->output_port = 0xDD;        // A20 off, reset lien idle (bit 0 = 1)
    kbd->pending_cmd = 0;
    kbd->output_buffer = 0;
    kbd->output_is_aux = false;
    q_clear(&kbd->aux_queue);
    q_clear(&kbd->kbd_queue);
    keyboard_reset(&kbd->keyboard); // Keyboard reset
    mouse_reset(&kbd->mouse);       // Mouse reset
    irq_line_lower(&kbd->irq1);
    irq_line_lower(&kbd->irq12);
}
/* Perform IO read on KBD */
u32 kbd_io_read(void *ctx, u16 port, u8 size) {
    KBD8042 *kbd = (KBD8042 *) ctx;
    if(port == 0x64) return kbd->status;
    if(port == 0x60) {
        u8 v = kbd->output_buffer;
        // clear the OBF and AUXB status flags to indicate
        // that the buffer and the auxb is read and cleared
        kbd->status &= ~(KBD_STATUS_OBF | KBD_STATUS_AUXB);
        update_irqs(kbd);   // wire drops, matches the empty buffer
        refill(kbd);
        return v;
    }
    return 0xFF;    // if port is unknown
}
/* Perform IO write on KBD */
void kbd_io_write(void *ctx, u16 port, u8 size, u32 value) {
    KBD8042 *kbd = (KBD8042 *) ctx;
    if(port == 0x64) {
        kbd->status |= KBD_STATUS_CMD;
        switch(value) {
            case 0x20:
                controller_reply(kbd, kbd->command_byte); break;
            case 0x60: case 0xD1: case 0xD4:
                kbd->pending_cmd = value; break;
            case 0xA7: // Set AUX_DIS in command byte
                kbd->command_byte |= KBD_CMDBYTE_AUX_DIS; break;
            case 0xA8: // Clear AUX_DIS in command byte
                kbd->command_byte &= ~KBD_CMDBYTE_AUX_DIS; break;
            case 0xAD: // Set KBD_DIS,
                kbd->command_byte |= KBD_CMDBYTE_KBD_DIS; 
                break;
            case 0xAE: // Clear KBD_DIS, refill
                kbd->command_byte &= ~KBD_CMDBYTE_KBD_DIS; 
                refill(kbd);
                break;
            case 0xA9: case 0xAB:
                controller_reply(kbd, 0x00); // interface test OK
                break;
            case 0xAA:
                kbd->status |= KBD_STATUS_SYS;
                controller_reply(kbd, 0x55); // self test passed
                break;
            case 0xD0:
                controller_reply(kbd, kbd->output_port); break;
            case 0xF0: case 0xF1: case 0xF2: case 0xF3: case 0xF4: case 0xF5: case 0xF6: case 0xF7: case 0xF8: case 0xF9:
            case 0xFA: case 0xFB: case 0xFC: case 0xFD: case 0xFE: case 0xFF:
                if(!(value & 1)) kbd->system_reset(kbd->ctx); // 0xFE pulses bit 0 low
                break;
            default: {
                LOG(LOG_WARN, LOGC_DEV, "kbd: unknown cmd 0x%02X", value);
            }
        }
    }
    if(port == 0x60) {
        kbd->status &= ~KBD_STATUS_CMD;
        if(kbd->pending_cmd) {
            u8 cmd = kbd->pending_cmd;
            kbd->pending_cmd = 0;   // clear pending cmd first
            switch(cmd) {
                case 0x60:
                    kbd->command_byte = value;
                    kbd->status = (kbd->status & ~KBD_STATUS_SYS) | (kbd->command_byte & KBD_CMDBYTE_SYS);
                    update_irqs(kbd);
                    refill(kbd);
                    break;
                case 0xD1:
                    kbd->output_port = value;
                    // output-port handler (a20_set on change, reset if bit 0 low)
                    kbd->a20_set(kbd->ctx, kbd->output_port & 0x2);
                    if(!(kbd->output_port & 0x1)) kbd->system_reset(kbd->ctx);
                    break;
                case 0xD4:
                    mouse_write(kbd, value); break;
            }
        }
        else {
            kbd->command_byte &= ~KBD_CMDBYTE_KBD_DIS;
            keyboard_write(kbd, value);
        }
    }
}
/* Push every byte of one key to the kbd_queue, or none of them when there is no room for all */
bool kbd_push_key(KBD8042 *kbd, const u8 *bytes, u8 count) {
    if(!kbd->keyboard.enabled || count == 0) return false;
    // Half a key is worse than no key, a prefix without its code or a make without its break
    if(KBD_QUEUE_SIZE - kbd->kbd_queue.count < count) return false;
    for(u8 i=0; i<count; i++)
        q_push(&kbd->kbd_queue, bytes[i]);
    refill(kbd);
    return true;
}
/* Push scancode to the kbd_queue */
void kbd_push_scancode(KBD8042 *kbd, u8 scancode) {
    kbd_push_key(kbd, &scancode, 1);
}
/* Push the mouse event to the aux_queue */
void kbd_mouse_event(KBD8042 *kbd, s32 dx, s32 dy, u8 buttons) {
    PS2Mouse *m = &kbd->mouse;
    m->buttons = buttons & 7;
    if(!(m->enabled && m->streaming)) return;
    // only if aux_queue has 3 free slots
    if(KBD_QUEUE_SIZE - kbd->aux_queue.count < 3) return;   // all-or-nothing
    // dy = -dy since PS2 Y points up, while host Y points down
    dy = -dy;
    // Clamp dx, dy to -256..256
    bool xo = dx > 255 || dx < -256;
    bool yo = dy > 255 || dy < -256;
    dx = MAX(-256, MIN(255, dx));
    dy = MAX(-256, MIN(255, dy));
    // b0 = 0x08 | (buttons & 7) | (dx<0 ? 0x10:0) | (dy<0 ? 0x20:0)
    s32 b0 = 0x08               // bit 3 always 1 (sync bit)
          | (m->buttons & 7)    // bit 0 L, 1 R, 2 M
          | (dx < 0 ? 0x10 : 0) | (dy < 0 ? 0x20 : 0) // 9th bit
          | (xo ? 0x40 : 0)     | (yo ? 0x80 : 0);    // indicate if overflow
    // push b0, dx & 0xFF, dy & 0xFF, then refill
    q_push(&kbd->aux_queue, b0);
    q_push(&kbd->aux_queue, dx);
    q_push(&kbd->aux_queue, dy);
    refill(kbd);
}
/* Perform a clock tick based on now_cycles for KBD */
void kbd_tick(KBD8042 *kbd, u64 now_cycles) {
    // machine.c has no kbd timer yet
    // will implement kbd_tick when machine.c has kbd timer
    refill(kbd); // safety net
}
/* Check if there is pending output on KBD */
bool kbd_has_pending_output(const KBD8042 *kbd) {
    return (kbd->status & KBD_STATUS_OBF) || !q_empty(&kbd->aux_queue) || !q_empty(&kbd->kbd_queue);
}
