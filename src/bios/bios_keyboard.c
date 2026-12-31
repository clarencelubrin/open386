// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* BIOS Keyboard Services *********************************************
 * @file bios_keyboard.c
 * @author Lubrin, Clarence, U.
 * @details INT 16h keyboard services (AH=00h, 01h, 02h, 05h, 10h, 11h, 12h) and the IRQ1 handler feeding the BDA buffer.
 */
#include "bios/bios.h"
#include "machine/machine.h"
#include "cpu/memaccess.h"

// One row per make code 00h to 58h, a whole key word for each modifier state
// High byte is the scan code the program sees, low byte is the ASCII
// 0 means the combination queues nothing
struct key_row {
    u16 normal;
    u16 shift;
    u16 ctrl;
    u16 alt;
};
#define KEY_ROWS 0x59
static const struct key_row key_table[KEY_ROWS] = {
    {0,      0,      0,      0     },   // 00
    {0x011B, 0x011B, 0x011B, 0x01F0},   // 01 Esc
    {0x0231, 0x0221, 0,      0x7800},   // 02 1
    {0x0332, 0x0340, 0x0300, 0x7900},   // 03 2
    {0x0433, 0x0423, 0,      0x7A00},   // 04 3
    {0x0534, 0x0524, 0,      0x7B00},   // 05 4
    {0x0635, 0x0625, 0,      0x7C00},   // 06 5
    {0x0736, 0x075E, 0x071E, 0x7D00},   // 07 6
    {0x0837, 0x0826, 0,      0x7E00},   // 08 7
    {0x0938, 0x092A, 0,      0x7F00},   // 09 8
    {0x0A39, 0x0A28, 0,      0x8000},   // 0A 9
    {0x0B30, 0x0B29, 0,      0x8100},   // 0B 0
    {0x0C2D, 0x0C5F, 0x0C1F, 0x8200},   // 0C minus
    {0x0D3D, 0x0D2B, 0,      0x8300},   // 0D equals
    {0x0E08, 0x0E08, 0x0E7F, 0x0EF0},   // 0E Backspace
    {0x0F09, 0x0F00, 0x9400, 0xA5F0},   // 0F Tab
    {0x1071, 0x1051, 0x1011, 0x1000},   // 10 Q
    {0x1177, 0x1157, 0x1117, 0x1100},   // 11 W
    {0x1265, 0x1245, 0x1205, 0x1200},   // 12 E
    {0x1372, 0x1352, 0x1312, 0x1300},   // 13 R
    {0x1474, 0x1454, 0x1414, 0x1400},   // 14 T
    {0x1579, 0x1559, 0x1519, 0x1500},   // 15 Y
    {0x1675, 0x1655, 0x1615, 0x1600},   // 16 U
    {0x1769, 0x1749, 0x1709, 0x1700},   // 17 I
    {0x186F, 0x184F, 0x180F, 0x1800},   // 18 O
    {0x1970, 0x1950, 0x1910, 0x1900},   // 19 P
    {0x1A5B, 0x1A7B, 0x1A1B, 0x1AF0},   // 1A left bracket
    {0x1B5D, 0x1B7D, 0x1B1D, 0x1BF0},   // 1B right bracket
    {0x1C0D, 0x1C0D, 0x1C0A, 0x1CF0},   // 1C Enter
    {0,      0,      0,      0     },   // 1D Ctrl
    {0x1E61, 0x1E41, 0x1E01, 0x1E00},   // 1E A
    {0x1F73, 0x1F53, 0x1F13, 0x1F00},   // 1F S
    {0x2064, 0x2044, 0x2004, 0x2000},   // 20 D
    {0x2166, 0x2146, 0x2106, 0x2100},   // 21 F
    {0x2267, 0x2247, 0x2207, 0x2200},   // 22 G
    {0x2368, 0x2348, 0x2308, 0x2300},   // 23 H
    {0x246A, 0x244A, 0x240A, 0x2400},   // 24 J
    {0x256B, 0x254B, 0x250B, 0x2500},   // 25 K
    {0x266C, 0x264C, 0x260C, 0x2600},   // 26 L
    {0x273B, 0x273A, 0,      0x27F0},   // 27 semicolon
    {0x2827, 0x2822, 0,      0x28F0},   // 28 quote
    {0x2960, 0x297E, 0,      0x29F0},   // 29 backquote
    {0,      0,      0,      0     },   // 2A left Shift
    {0x2B5C, 0x2B7C, 0x2B1C, 0x2BF0},   // 2B backslash
    {0x2C7A, 0x2C5A, 0x2C1A, 0x2C00},   // 2C Z
    {0x2D78, 0x2D58, 0x2D18, 0x2D00},   // 2D X
    {0x2E63, 0x2E43, 0x2E03, 0x2E00},   // 2E C
    {0x2F76, 0x2F56, 0x2F16, 0x2F00},   // 2F V
    {0x3062, 0x3042, 0x3002, 0x3000},   // 30 B
    {0x316E, 0x314E, 0x310E, 0x3100},   // 31 N
    {0x326D, 0x324D, 0x320D, 0x3200},   // 32 M
    {0x332C, 0x333C, 0,      0x33F0},   // 33 comma
    {0x342E, 0x343E, 0,      0x34F0},   // 34 period
    {0x352F, 0x353F, 0,      0x35F0},   // 35 slash
    {0,      0,      0,      0     },   // 36 right Shift
    {0x372A, 0x372A, 0x9600, 0x37F0},   // 37 keypad star
    {0,      0,      0,      0     },   // 38 Alt
    {0x3920, 0x3920, 0x3920, 0x3920},   // 39 space
    {0,      0,      0,      0     },   // 3A Caps Lock
    {0x3B00, 0x5400, 0x5E00, 0x6800},   // 3B F1
    {0x3C00, 0x5500, 0x5F00, 0x6900},   // 3C F2
    {0x3D00, 0x5600, 0x6000, 0x6A00},   // 3D F3
    {0x3E00, 0x5700, 0x6100, 0x6B00},   // 3E F4
    {0x3F00, 0x5800, 0x6200, 0x6C00},   // 3F F5
    {0x4000, 0x5900, 0x6300, 0x6D00},   // 40 F6
    {0x4100, 0x5A00, 0x6400, 0x6E00},   // 41 F7
    {0x4200, 0x5B00, 0x6500, 0x6F00},   // 42 F8
    {0x4300, 0x5C00, 0x6600, 0x7000},   // 43 F9
    {0x4400, 0x5D00, 0x6700, 0x7100},   // 44 F10
    {0,      0,      0,      0     },   // 45 Num Lock
    {0,      0,      0,      0     },   // 46 Scroll Lock
    {0x4700, 0x4737, 0x7700, 0     },   // 47 keypad 7 Home
    {0x4800, 0x4838, 0x8D00, 0     },   // 48 keypad 8 Up
    {0x4900, 0x4939, 0x8400, 0     },   // 49 keypad 9 PgUp
    {0x4A2D, 0x4A2D, 0x8E00, 0x4AF0},   // 4A keypad minus
    {0x4B00, 0x4B34, 0x7300, 0     },   // 4B keypad 4 Left
    {0x4C00, 0x4C35, 0x8F00, 0     },   // 4C keypad 5
    {0x4D00, 0x4D36, 0x7400, 0     },   // 4D keypad 6 Right
    {0x4E2B, 0x4E2B, 0x9000, 0x4EF0},   // 4E keypad plus
    {0x4F00, 0x4F31, 0x7500, 0     },   // 4F keypad 1 End
    {0x5000, 0x5032, 0x9100, 0     },   // 50 keypad 2 Down
    {0x5100, 0x5133, 0x7600, 0     },   // 51 keypad 3 PgDn
    {0x5200, 0x5230, 0x9200, 0     },   // 52 keypad 0 Ins
    {0x5300, 0x532E, 0x9300, 0     },   // 53 keypad period Del
    {0,      0,      0,      0     },   // 54 SysRq
    {0,      0,      0,      0     },   // 55
    {0x565C, 0x567C, 0,      0     },   // 56 extra backslash key
    {0x8500, 0x8700, 0x8900, 0x8B00},   // 57 F11
    {0x8600, 0x8800, 0x8A00, 0x8C00}    // 58 F12
};
// The two grey keys that share a make code with a key of the main block
static const struct key_row key_grey_enter = {0xE00D, 0xE00D, 0xE00A, 0xA600};
static const struct key_row key_grey_slash = {0xE02F, 0xE02F, 0x9500, 0xA400};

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
/* Rewrite a key word for the old functions, which know nothing of the grey keys */
static u16 kbd_legacy(u16 key) {
    u8 ascii = key & 0xFF;
    if(ascii == 0xE0 && (key & 0xFF00) != 0)
        return key & 0xFF00;                // grey arrow looks like the keypad one
    if(key == 0xE00D || key == 0xE00A)
        return 0x1C00 | ascii;              // grey Enter looks like the main Enter
    if(key == 0xE02F)
        return 0x352F;                      // grey slash looks like the main slash
    return key;
}
/* Clear the F0h marker the table uses for Alt combinations with no ASCII */
static u16 kbd_strip_marker(u16 key) {
    if((key & 0xFF) == 0xF0 && (key & 0xFF00) != 0)
        return key & 0xFF00;
    return key;
}
/* INT 16h: read a key (waiting if needed), check for a key, store a key, report shift state. */
void bios_int16_keyboard(BIOS *bios, CPU *cpu) {
    u8 ah = cpu_get_reg(cpu, REG_AH, SIZE_BYTE);    // function
    u16 key = 0;                                    // scan code high byte, ASCII low byte

    switch(ah) {
        // Read a key, waiting if there is none
        // 00h hides the grey keys, 10h returns the word as stored
        case 0x00:
        case 0x10:
            if(bios_kbd_buffer_pop(bios, &key, false)) {    // false = remove it from the buffer
                if(ah == 0x00)
                    key = kbd_legacy(key);
                key = kbd_strip_marker(key);
                cpu_set_reg(cpu, REG_EAX, SIZE_WORD, key);  // AH = scan code, AL = ASCII
            }
            else {
                // nothing yet: stay on this stub and let IRQ1 deliver a key
                cpu_set_eflags(cpu, EFLAGS_IF, EFLAGS_IF);  // INT cleared IF; turn interrupts back on
                bios->skip_iret = true;                     // no IRET, so the trap fires again
            }
            break;

        // Check if there is a key waiting
        // 01h hides the grey keys, 11h returns the word as stored
        case 0x01:
        case 0x11:
            if(bios_kbd_buffer_pop(bios, &key, true)){      // true = peek
                if(ah == 0x01)
                    key = kbd_legacy(key);
                key = kbd_strip_marker(key);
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
        // Store a key as if it had been typed
        case 0x05: {
            u16 cx = cpu_get_reg(cpu, REG_ECX, SIZE_WORD);  // CH = scan code, CL = ASCII
            bool stored = bios_kbd_buffer_push(bios, cx);
            cpu_set_reg(cpu, REG_AL, SIZE_BYTE, stored ? 0x00 : 0x01);  // 01h = buffer full
            break;
        }
        // Extended shift state
        case 0x12: {
            u8 flags1 = bios_bda_read8(bios, BDA_KBD_FLAGS1);
            u8 flags2 = bios_bda_read8(bios, BDA_KBD_FLAGS2);
            u8 flags3 = bios_bda_read8(bios, BDA_KBD_FLAGS3);
            // left Ctrl and Alt and the held locks come from 18h, right Ctrl and Alt from 96h
            u8 held = (flags2 & ~0x0C) | (flags3 & 0x0C);
            cpu_set_reg(cpu, REG_AL, SIZE_BYTE, flags1);
            cpu_set_reg(cpu, REG_AH, SIZE_BYTE, held);
            break;
        }
        default:
            LOG(LOG_WARN, LOGC_BIOS, "INT 16h: unsupported function %02Xh", ah);
            break;
    }
}
/* Set or clear one bit of a flag byte */
static u8 kbd_hold(u8 flags, u8 bit, bool released) {
    if(released) return flags & ~bit;
    else         return flags | bit;
}
/* Turn one scan code into a buffered key or a flag change, then acknowledge IRQ1 */
static void kbd_process(BIOS *bios, CPU *cpu, u8 code) {
    Machine *m = bios->m;

    bool released = (code & 0x80) != 0;
    // Bit 7 indicate if pressed or released, low bit 7 identifies the keys
    u8 make = code & 0x7F;
    u8 flags1 = bios_bda_read8(bios, BDA_KBD_FLAGS1);   // active states
    u8 flags2 = bios_bda_read8(bios, BDA_KBD_FLAGS2);   // keys held, left side and locks
    u8 flags3 = bios_bda_read8(bios, BDA_KBD_FLAGS3);   // prefixes and keys held, right side
    bool do_break = false;                              // this code is a Ctrl-Break press

    // Pause key
    // Arrives as E1 1D 45 then E1 9D C5, none of it is a key press
    // The code after E1 is always Ctrl, the one after that ends the half
    if(flags3 & 0x01) {
        if(make != 0x1D)
            flags3 = flags3 & ~0x01;
        goto store;
    }
    if(code == 0xE1) {
        flags3 = flags3 | 0x01;         // remember the next two codes belong to Pause
        goto store;
    }

    // Extended-key prefix
    // Keys added after the original PC keyboard (arrow keys, right ctrl, right alt)
    // arrives as two interrupts. E0h, then the code.
    // First interrupt only sets the flags.
    if(code == 0xE0) {
        flags3 = flags3 | 0x02;         // remember next code is extended
        goto store;
    }
    // The second reads the flags then clears it.
    bool extended = (flags3 & 0x02) != 0;
    flags3 = flags3 & ~0x02;            // the prefix covers one code only

    // Codes that are dropped
    // The keyboard wraps some grey keys in a fake Shift press and release
    // Print Screen is not a key for the buffer
    if(extended && (make == 0x2A || make == 0x36))
        goto store;
    if(extended && make == 0x37)
        goto store;

    // Ctrl-Break
    // Arrives as E0 46, or as a Scroll Lock press while Ctrl is held
    // The break itself runs after the flags are stored and the interrupt acknowledged
    if(extended && make == 0x46) {
        do_break = !released;           // its release is dropped
        goto store;
    }
    if(make == 0x46 && !released && (flags1 & 0x04) != 0) {
        do_break = true;
        goto store;
    }

    // Modifier keys, never queued
    // Press sets a bit in BDA flag byte and release clears it
    switch(make) {
        case 0x36: flags1 = kbd_hold(flags1, 0x01, released); goto store;   // right Shift
        case 0x2A: flags1 = kbd_hold(flags1, 0x02, released); goto store;   // left Shift
        case 0x1D:                                                          // Ctrl
            if(extended) flags3 = kbd_hold(flags3, 0x04, released);         // right one
            else         flags2 = kbd_hold(flags2, 0x01, released);         // left one
            // active while either side is held
            flags1 = kbd_hold(flags1, 0x04, !((flags2 & 0x01) || (flags3 & 0x04)));
            goto store;
        case 0x38:                                                          // Alt
            if(extended) flags3 = kbd_hold(flags3, 0x08, released);
            else         flags2 = kbd_hold(flags2, 0x02, released);
            flags1 = kbd_hold(flags1, 0x08, !((flags2 & 0x02) || (flags3 & 0x08)));
            goto store;
    }
    // Lock keys, never queued
    // The state flips on each press, the held bit follows the key
    u8 lock = 0;
    switch(make) {
        case 0x3A: lock = 0x40; break;      // Caps Lock
        case 0x45: lock = 0x20; break;      // Num Lock
        case 0x46: lock = 0x10; break;      // Scroll Lock
    }
    if(lock != 0) {
        if(!released)
            flags1 = flags1 ^ lock;
        flags2 = kbd_hold(flags2, lock, released);
        goto store;
    }

    // Ignore releases of ordinary keys and codes past the table
    if(released || make >= KEY_ROWS)
        goto store;

    // Pick the row
    const struct key_row *row = &key_table[make];
    if(extended && make == 0x1C) row = &key_grey_enter;
    if(extended && make == 0x35) row = &key_grey_slash;

    // Pick the column
    // Alt wins over Ctrl, Ctrl wins over Shift
    // Num Lock inverts Shift for the keypad, Caps Lock inverts it for letters
    u16 key = 0;
    u8 plain = row->normal & 0xFF;
    bool keypad = make >= 0x47 && make <= 0x53;
    bool letter = plain >= 'a' && plain <= 'z';
    bool alt    = (flags1 & 0x08) != 0;
    bool ctrl   = (flags1 & 0x04) != 0;
    bool shift  = (flags1 & 0x03) != 0;
    bool num    = (flags1 & 0x20) != 0;
    bool caps   = (flags1 & 0x40) != 0;

    if(alt)
        key = row->alt;
    else if(ctrl)
        key = row->ctrl;
    else {
        if((keypad && num) || (letter && caps))
            shift = !shift;
        key = shift ? row->shift : row->normal;
    }

    // Grey arrows and editing keys
    // They carry E0h in the low byte so the enhanced read can tell them from the keypad
    if(extended && keypad) {
        if(alt) key = (u16)(make + 0x50) << 8;
        else    key = (key & 0xFF00) | 0xE0;
    }

    // Queue the key
    // Word stored is scan code in the high byte and ASCII in low byte
    if(key != 0)
        bios_kbd_buffer_push(bios, key);    // dropped silently if the buffer is full

    // Write the flag bytes back
    store:
        bios_bda_write8(bios, BDA_KBD_FLAGS1, flags1);
        bios_bda_write8(bios, BDA_KBD_FLAGS2, flags2);
        bios_bda_write8(bios, BDA_KBD_FLAGS3, flags3);

    // Acknowledge the interrupt
    io_write(&m->io, 0x20, 1, 0x20);        // end-of-interrupt to the master PIC
    if(!do_break)
        return;

    // Break
    // Raise the flag and throw away what was typed so far
    // The acknowledge is already sent, so a break routine that never returns leaves the keyboard alive
    u8 flag = bios_bda_read8(bios, BDA_BREAK_FLAG);
    bios_bda_write8(bios, BDA_BREAK_FLAG, flag | 0x80);
    bios_bda_write16(bios, BDA_KBD_BUF_HEAD, KBD_BUF_START);
    bios_bda_write16(bios, BDA_KBD_BUF_TAIL, KBD_BUF_START);

    // A guest that has hooked INT 1Bh is told, the empty word waits until its routine returns
    if(bios_vector_hooked(bios, BIOS_INT_CTRL_BREAK)) {
        bios_call_guest(bios, cpu, BIOS_INT_CTRL_BREAK, BIOS_RESUME_IRQ1_BRK);
        return;
    }
    bios_kbd_buffer_push(bios, 0x0000);     // the empty word tells the reader a break happened
}
/* IRQ1: fetch a scan code, let a hooked INT 15h AH=4Fh see it, then translate it. */
void bios_irq1_keyboard(BIOS *bios, CPU *cpu) {
    Machine *m = bios->m;

    // Fetch the byte
    // Read port 60h takes the scan code out of the keyboard controller
    // also raise the next IRQ1 line
    u8 code = io_read(&m->io, 0x60, 1);

    // Nobody hooked INT 15h, the answer would be to process the key
    if(!bios_vector_hooked(bios, BIOS_INT_SYSTEM)) {
        kbd_process(bios, cpu, code);
        return;
    }

    // Ask the hook
    // The interrupted program's AX is kept on its own stack while AX carries the question
    u16 ax = cpu_get_reg(cpu, REG_EAX, SIZE_WORD);
    cpu_push(cpu, ax, SIZE_WORD);
    cpu_set_reg(cpu, REG_AH, SIZE_BYTE, 0x4F);
    cpu_set_reg(cpu, REG_AL, SIZE_BYTE, code);
    cpu_set_eflags(cpu, EFLAGS_CF, EFLAGS_CF);      // a hook that only returns means process the key
    bios_call_guest(bios, cpu, BIOS_INT_SYSTEM, BIOS_RESUME_IRQ1_KEY);
}
/* IRQ1 after the INT 15h AH=4Fh hook has returned, AL is the scan code and CF the answer */
void bios_irq1_key_resume(BIOS *bios, CPU *cpu) {
    Machine *m = bios->m;
    u8 code = cpu_get_reg(cpu, REG_AL, SIZE_BYTE);          // the hook may have changed it
    bool keep = (cpu_get_eflags(cpu) & EFLAGS_CF) != 0;

    // Give the interrupted program its AX back before anything else can nest
    u16 ax = cpu_pop(cpu, SIZE_WORD);
    cpu_set_reg(cpu, REG_EAX, SIZE_WORD, ax);

    if(keep)
        kbd_process(bios, cpu, code);
    else
        io_write(&m->io, 0x20, 1, 0x20);    // swallowed, only the end-of-interrupt is left
}
/* IRQ1 after the INT 1Bh hook has returned, the empty word tells the reader a break happened */
void bios_irq1_break_resume(BIOS *bios, CPU *cpu) {
    bios_kbd_buffer_push(bios, 0x0000);
}
