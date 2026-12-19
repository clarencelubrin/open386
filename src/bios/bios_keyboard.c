// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* BIOS Keyboard Services *********************************************
 * @file bios_keyboard.c
 * @author Lubrin, Clarence, U.
 * @details INT 16h keyboard services and the IRQ1 handler feeding the BDA buffer (stub, M0).
 */
#include "bios/bios.h"
#include "machine/machine.h"

// scan code set 1 -> ASCII, index = make code 00h..39h; 0 = no ASCII
static const u8 ascii_normal[0x3A] = {
    0,   0x1B,'1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', 0x08,0x09,   // 00-0F
    'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', 0x0D,0,   'a', 's',    // 10-1F
    'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'','`', 0,   '\\','z', 'x', 'c', 'v',    // 20-2F
    'b', 'n', 'm', ',', '.', '/', 0,   '*', 0,   ' '                                   // 30-39
};
static const u8 ascii_shifted[0x3A] = {
    0,   0x1B,'!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', 0x08,0x09,
    'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', 0x0D,0,   'A', 'S',
    'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~', 0,   '|', 'Z', 'X', 'C', 'V',
    'B', 'N', 'M', '<', '>', '?', 0,   '*', 0,   ' '
};
/* Slot after offset, wrapping from the end back to the start */
static u16 kbd_next(u16 offset) {
    offset = offset + 2;    // each key is one 16-bit word
    if (offset >= KBD_BUF_END)
        offset = KBD_BUF_START;
    return offset;
}
/* Append a key (scan code high, ASCII low) to the BDA ring buffer; false if full. */
bool bios_kbd_buffer_push(BIOS *bios, u16 scancode_ascii) {
    // Read both pointers (they are offsets from 0040:0000)
    u16 head = bios_bda_read16(bios, BDA_KBD_BUF_HEAD);     // next word to read
    u16 tail = bios_bda_read16(bios, BDA_KBD_BUF_TAIL);     // next word to write

    // Full if writing here would make tail catch up with head
    u16 next = kbd_next(tail);
    if(next == head)
        return false;   // key is dropped

    // Store the key, then publish it by advancing tail
    bios_bda_write16(bios, tail, scancode_ascii);
    bios_bda_write16(bios, BDA_KBD_BUF_TAIL, next);
    return true;
}
/* Fetch the oldest key; with peek the key stays in the buffer. False if empty. */
bool bios_kbd_buffer_pop(BIOS *bios, u16 *out, bool peek) {
    // Read both pointers
    u16 head = bios_bda_read16(bios, BDA_KBD_BUF_HEAD);
    u16 tail = bios_bda_read16(bios, BDA_KBD_BUF_TAIL);

    // Empty when they are equal
    if(head == tail)
        return false;   // *out is left untouched

    // Hand out the oldest key
    *out = bios_bda_read16(bios, head);

    // Remove it, unless the caller only wanted to look
    if(!peek)
        bios_bda_write16(bios, BDA_KBD_BUF_HEAD, kbd_next(head));
    return true;
}
/* INT 16h: read a key (waiting if needed), check for a key, report shift state. */
void bios_int16_keyboard(BIOS *bios, CPU *cpu) {
    u8 ah = cpu_get_reg(cpu, REG_AH, SIZE_BYTE);    // function
    u16 key = 0;                                    // scan code high byte, ASCII low byte

    switch(ah) {
        // Read a key, waiting if there is none
        case 0x00:
        case 0x10:
            if(bios_kbd_buffer_pop(bios, &key, false))     // false = remove it from the buffer
                cpu_set_reg(cpu, REG_EAX, SIZE_WORD, key);  // AH = scan code, AL = ASCII
            else {
                // nothing yet: stay on this stub and let IRQ1 deliver a key
                cpu_set_eflags(cpu, EFLAGS_IF, EFLAGS_IF);  // INT cleared IF; turn interrupts back on
                bios->skip_iret = true;                     // no IRET, so the trap fires again
            }
            break;

        // Check if there is a key waiting
        case 0x01:
        case 0x11:
            if(bios_kbd_buffer_pop(bios, &key, true)){      // true = peek
                cpu_set_reg(cpu, REG_EAX, SIZE_WORD, key);
                bios_set_zero(cpu, false);                  // ZF = 0: key available
            }
            else
                bios_set_zero(cpu, true);                   // ZF = 1: buffer empty, AX unchanged
            break;

        // Shift state
        case 0x02: {
            u8 flags = bios_bda_read8(bios, BDA_KBD_FLAGS1);
            cpu_set_reg(cpu, REG_AL, SIZE_BYTE, flags);     // bit 0 right Shift, 1 left Shift, 2 Ctrl, 3 Alt
            break;
        }
        default:
            LOG(LOG_WARN, LOGC_BIOS, "INT 16h: unsupported function %02Xh", ah);
            break;
    }
}
/* IRQ1: turn a scan code from the keyboard controller into a buffered key. */
void bios_irq1_keyboard(BIOS *bios, CPU *cpu) {
    Machine *m = bios->m;

    // Fetch the byte
    // Read port 60h takes the scan code out of the keyboard controller
    // also raise the next IRQ1 line
    u8 code = io_read(&m->io, 0x60, 1);
    bool released = (code & 0x80) != 0;
    // Bit 7 indicate if pressed or released, low bit 7 identifies the keys
    u8 make = code & 0x7F;
    u8 flags = bios_bda_read8(bios, BDA_KBD_FLAGS1);
    u8 flags3 = bios_bda_read8(bios, BDA_KBD_FLAGS3);

    // Extended-key prefix
    // Keys added after the original PC keyboard (arrow keys, right ctrl, right alt)
    // arrives as two interrupts. E0h, then the code.
    // First interrupt only sets the flags.
    if(code == 0xE0) {
        bios_bda_write8(bios, BDA_KBD_FLAGS3, flags3 | 0x02);     // remember next code is extended
        goto done;
    }
    // The second reads the flags then clears it.
    bool extended = (flags3 & 0x02) != 0;
    bios_bda_write8(bios, BDA_KBD_FLAGS3, flags3 & ~0x02);        // the prefix covers one code only

    // Modifier keys, never queued
    // Press sets a bit in BDA flag byte and release clears it
    u8 bit = 0;
    switch(make) {
        case 0x36: bit = 0x01; break;       // right Shift
        case 0x2A: bit = 0x02; break;       // left Shift
        case 0x1D: bit = 0x04; break;       // Ctrl
        case 0x38: bit = 0x08; break;       // Alt
    }
    if(bit != 0) {
        if(released) flags = flags & ~bit;
        else         flags = flags | bit;
        bios_bda_write8(bios, BDA_KBD_FLAGS1, flags);
        goto done;
    }
    if( make == 0x3A ) {                // Caps Lock: flips on each press
        if(!released)
            bios_bda_write8(bios, BDA_KBD_FLAGS1, flags ^ 0x40);
        goto done;
    }

    // Ignore releases of ordinary keys
    if (released)
        goto done;

    // Translate to ASCII
    // Pick the shifted or plain table according to modifier state
    // Caps lock act like shift for letters only, cancels only when both are active
    // Ctrl with letter gives control characters
    u8 ascii = 0;
    bool shift = (flags & 0x03) != 0;
    bool ctrl  = (flags & 0x04) != 0;
    bool caps  = (flags & 0x40) != 0;

    if(!extended && make < 0x3A) {
        u8 plain = ascii_normal[make];
        bool is_letter = plain >= 'a' && plain <= 'z';
        if(is_letter && caps)
            shift = !shift;         // Caps Lock inverts Shift for letters
        ascii = shift ? ascii_shifted[make] : plain;
        if (ctrl && is_letter)
            ascii = plain & 0x1F;   // Ctrl+C -> 03h, and so on
    }
    // Queue the key
    // Word stored is scan code in the high byte and ASCII in low byte
    u16 key = ((u16)make << 8) | ascii;
    bios_kbd_buffer_push(bios, key);        // dropped silently if the buffer is full

    // Acknowledge the interrupt
    done:
        io_write(&m->io, 0x20, 1, 0x20);    // end-of-interrupt to the master PIC
}
