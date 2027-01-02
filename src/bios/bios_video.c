// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* BIOS Video Services *********************************************
 * @file bios_video.c
 * @author Lubrin, Clarence, U.
 * @details INT 10h video services.
 */
#include "bios/bios.h"
#include "machine/machine.h"

typedef enum {
    SCROLL_UP, SCROLL_DOWN
} ScrollDirection;

static void teletype_put(BIOS *bios, u8 ch, u8 attr, bool use_attr);

/* Store the cursor for a page in the BDA and, for the visible page, in the CRTC */
static void set_cursor(BIOS *bios, u8 page, u8 row, u8 col) {
    Machine *m = bios->m;
    bios_bda_write16(bios, BDA_CURSOR_POS + page * 2, (row << 8) | col);   // column low byte, row high byte
    if(page == bios_bda_read8(bios, BDA_VIDEO_PAGE)) {
        u16 start = bios_bda_read16(bios, BDA_VIDEO_PAGE_OFF) / 2;  // bytes to cells
        u32 pos = start + row * 80 + col;                           // the CRTC counts from the start of video memory
        io_write(&m->io, 0x3D4, 1, 0x0E);  
        io_write(&m->io, 0x3D5, 1, pos >> 8);
        io_write(&m->io, 0x3D4, 1, 0x0F);  
        io_write(&m->io, 0x3D5, 1, pos & 0xFF);
    }
}
static u32 find_cell(BIOS *bios, u8 page) {
    u16 pos = bios_bda_read16(bios, BDA_CURSOR_POS + page * 2);
    u8 row = pos >> 8;
    u8 col = pos & 0xFF;
    return (u32)row * 80 + col; // cell
}
/* Text-mode services (mode, cursor, character output). */
void bios_int10_video(BIOS *bios, CPU *cpu) {
    Machine *m = bios->m;

    // Unpack the registers
    u8 ah = cpu_get_reg(cpu, REG_AH,  SIZE_BYTE);      // function
    u8 al = cpu_get_reg(cpu, REG_AL,  SIZE_BYTE);
    u8 bh = cpu_get_reg(cpu, REG_BH,  SIZE_BYTE);
    u8 bl = cpu_get_reg(cpu, REG_BL,  SIZE_BYTE);
    u8 ch = cpu_get_reg(cpu, REG_CH,  SIZE_BYTE);
    u8 cl = cpu_get_reg(cpu, REG_CL,  SIZE_BYTE);
    u8 dh = cpu_get_reg(cpu, REG_DH,  SIZE_BYTE);
    u8 dl = cpu_get_reg(cpu, REG_DL,  SIZE_BYTE);
    u16 dx = cpu_get_reg(cpu, REG_EDX, SIZE_WORD);
    u16 cx = cpu_get_reg(cpu, REG_ECX, SIZE_WORD);
    
    // Dispatch on AH, none of these use CF
    // Every function that moves the cursor updates two places
    // the BDA (BDA_CURSOR_POS, column in the low byte, row in the high byte) 
    // and the CRTC registers 0Eh/0Fh through ports 3D4h/3D5h.
    switch(ah) {
        // Set video mode
        case 0x00: {
            u8 mode = al & 0x7F;
            bool keep_text = (al & 0x80) != 0;  // bit 7 indicate clear the screen
            // Modes the VGA can be programmed for
            // 02h and 03h are the same 80x25 text screen on a VGA, 02h only turned the colour burst off on a CGA
            // 12h is 640x480 in 16 colours, 13h is 320x200 in 256 colours
            bool text = mode == 0x02 || mode == 0x03;
            if(!text && mode != 0x12 && mode != 0x13) {
                LOG(LOG_WARN, LOGC_BIOS, "INT 10h: unsupported video mode %02Xh", mode);
                break;
            }
            // Program the registers, palette and font, and clear the screen unless asked to keep it
            vga_set_mode(&m->vga, text ? 0x03 : mode, !keep_text);
            // Text screens are also cleared through guest memory, the way a real BIOS writes B8000h
            if(text && !keep_text)
                for (u32 cell = 0; cell < 80 * 25; cell++)
                    mem_write16(&m->mem, 0xB8000 + cell * 2, 0x0720);   // space, grey on black

            bios_bda_write8 (bios, BDA_VIDEO_MODE, mode);
            bios_bda_write16(bios, BDA_VIDEO_COLS, mode == 0x13 ? 40 : 80);     // text columns of 8 pixels
            bios_bda_write8 (bios, BDA_VIDEO_ROWS, 24);
            bios_bda_write8 (bios, BDA_VIDEO_PAGE, 0);
            bios_bda_write16(bios, BDA_VIDEO_PAGE_OFF, 0);                      // the device starts at page 0 again
            if(text)
                bios_bda_write8(bios, BDA_VIDEO_MODE_REG, 0x29);                // text, 80 columns, blink on

            for (u8 page = 0; page < 8; page++)
                set_cursor(bios, page, 0, 0);

            bios->video.mode = mode;
            break;
        }
        // Set cursor shape
        case 0x01: {
            u8 start = ch;  // first scan line; bit 5 set hides the cursor
            u8 end   = cl;  // last scan line
            bios_bda_write16(bios, BDA_CURSOR_SHAPE, ((u16)start << 8) | end);
            io_write(&m->io, 0x3D4, 1, 0x0A);  
            io_write(&m->io, 0x3D5, 1, start);
            io_write(&m->io, 0x3D4, 1, 0x0B);  
            io_write(&m->io, 0x3D5, 1, end);
            bios->video.cursor_start = start;
            bios->video.cursor_end   = end;
            break;
        }
        // Set cursor position
        case 0x02: {
            u8 page = bh & 0x07;
            if(dh < 25 && dl < 80)
                set_cursor(bios, page, dh, dl);
            break;
        }
        // get cursor position and shape
        case 0x03: {
            u8 page = bh & 0x07;
            u16 pos = bios_bda_read16(bios, BDA_CURSOR_POS + page * 2);
            u16 shape = bios_bda_read16(bios, BDA_CURSOR_SHAPE);
            cpu_set_reg(cpu, REG_EDX, SIZE_WORD, pos);      // DH = row, DL = column
            cpu_set_reg(cpu, REG_ECX, SIZE_WORD, shape);    // CH = start, CL = end
            break;
        }
        // Select page
        case 0x05: {
            u8 page = al;
            // No change, no warning needed
            if(page > 7) break;

            u16 size = bios_bda_read16(bios, BDA_VIDEO_PAGE_SIZE);  // 1000h bytes
            u16 offset = page * size;       // bytes from B8000h
            u16 start = offset / 2;         // cells

            bios_bda_write8(bios, BDA_VIDEO_PAGE, page);
            bios_bda_write16(bios, BDA_VIDEO_PAGE_OFF, offset);
            io_write(&m->io, 0x3D4, 1, 0x0C);  
            io_write(&m->io, 0x3D5, 1, start >> 8);
            io_write(&m->io, 0x3D4, 1, 0x0D);  
            io_write(&m->io, 0x3D5, 1, start & 0xFF);

            u16 pos = bios_bda_read16(bios, BDA_CURSOR_POS + page * 2);
            set_cursor(bios, page, pos >> 8, pos & 0xFF);
            break;
        }
        // Scroll Up
        case 0x06: {
            bios_scroll_window(bios, al, bh, ch, cl, dh, dl, SCROLL_UP);
            break;
        }
        // Scroll down
        case 0x07: {
            bios_scroll_window(bios, al, bh, ch, cl, dh, dl, SCROLL_DOWN);
            break;
        }
        // read the character and attribute at the cursor position
        case 0x08: {
            u8 page = bh & 0x07;
            // Find the cell
            u32 cell = find_cell(bios, page);
            // Read the cell
            u32 base = 0xB8000 + (u32)page * bios_bda_read16(bios, BDA_VIDEO_PAGE_SIZE);
            u16 value = mem_read16(&m->mem, base + cell * 2);
            // Return to AL=character at the cursor 
            // and AH=attribute at the cursor
            cpu_set_reg(cpu, REG_EAX, SIZE_WORD, value);
            break;
        }
        // write character and attribute at the cursor, CX times
        case 0x09: {
            u8 page = bh & 0x07;
            u32 cell = find_cell(bios, page);
            u32 base = 0xB8000 + (u32)page * bios_bda_read16(bios, BDA_VIDEO_PAGE_SIZE);
            u16 value = ((u16)bl << 8) | al;               // attribute high, character low

            for (u16 i = 0; i < cx && cell < 80 * 25; i++, cell++)
                mem_write16(&m->mem, base + cell * 2, value);
            // the cursor does not move
            break;
        }
        // AX=0x11xx family
        case 0x11: {
            // dispatch based on the AL
            switch(al) {
                // Text mode char generation
                // Load ROM 8x16 character set
                case 0x04: {
                    u8 block = bl & 0x07;   // font block 0 to 7
                    vga_load_font(&m->vga, block);
                    break;
                }
                // Get font information
                case 0x30: {
                    // only the 8x16 ROM font has a pointer to hand back
                    if(bh != 0x06) {
                        LOG(LOG_WARN, LOGC_BIOS, "INT 10h: unsupported function AX=1130h BH=%02Xh", bh);
                        break;
                    }
                    // ES:BP points at the font in the ROM
                    segment_load_real_mode(cpu, SEG_ES, BIOS_ROM_SEGMENT);
                    cpu_set_reg(cpu, REG_EBP, SIZE_WORD, BIOS_FONT_8X16);

                    u16 height = bios_bda_read16(bios, BDA_CHAR_HEIGHT);
                    u8  rows   = bios_bda_read8(bios, BDA_VIDEO_ROWS);
                    cpu_set_reg(cpu, REG_ECX, SIZE_WORD, height);   // bytes per character
                    cpu_set_reg(cpu, REG_DL, SIZE_BYTE, rows);      // rows - 1
                    break;
                }
                default: 
                    LOG(LOG_WARN, LOGC_BIOS, "INT 10h: unsupported function AX=11%02Xh", al);
                    break;
            }
            break;
        }
        // Write string
        case 0x13: {
            u8 page = bh & 0x07;
            bool move = al & 0x01;      // leave the cursor after the string
            bool has_attr = al & 0x02;  // string is char, attr pairs

            u16 bp = cpu_get_reg(cpu, REG_EBP, SIZE_WORD);
            u32 es_base = cpu->seg[SEG_ES].base;

            if(al > 3) break;
            if(dh >= 25 || dl >= 80) break;
            if(page != bios_bda_read8(bios, BDA_VIDEO_PAGE)) {
                LOG(LOG_WARN, LOGC_BIOS, "INT 10h: write string to inactive page %02Xh", page);
                break;
            }

            u16 saved = bios_bda_read16(bios, BDA_CURSOR_POS + page * 2);
            set_cursor(bios, page, dh, dl);

            for(u16 i=0; i<cx; i++) {
                u8 ch = mem_read8(cpu->mem, es_base + bp);
                bp++;   // u16, wraps inside the segment
                u8 attr = bl;
                if(has_attr) {
                    attr = mem_read8(cpu->mem, es_base + bp); 
                    bp++;
                }
                teletype_put(bios, ch, attr, true);
            }
            
            if(!move)
                set_cursor(bios, page, saved >> 8, saved & 0xFF);
            break;
        }
        // Alternate select
        case 0x12: {
            switch(bl) {
                case 0x10: {
                    cpu_set_reg(cpu, REG_BH, SIZE_BYTE, 0x00);      // color
                    cpu_set_reg(cpu, REG_BL, SIZE_BYTE, 0x03);      // 256K
                    cpu_set_reg(cpu, REG_ECX, SIZE_WORD, 0x0009);   // CH feature bits, CL switches
                    break;
                }
                default: {
                    LOG(LOG_WARN, LOGC_BIOS, "INT 10h: unsupported function AH=12h BL=%02Xh", bl);
                    break;
                }
            }
            break;
        }
        // Display combination
        case 0x1A: {
            switch(al) {
                // Get display combination
                case 0x00: {
                    cpu_set_reg(cpu, REG_AL, SIZE_BYTE, 0x1A);      // function supported
                    cpu_set_reg(cpu, REG_BL, SIZE_BYTE, 0x08);      // active display, color VGA
                    cpu_set_reg(cpu, REG_BH, SIZE_BYTE, 0x00);      // no alternate display
                    break;
                }
                // Set display combination
                case 0x01: {
                    cpu_set_reg(cpu, REG_AL, SIZE_BYTE, 0x1A);      // accepted, nothing stored
                    break;
                }
                default: {
                    LOG(LOG_WARN, LOGC_BIOS, "INT 10h: unsupported function AX=1A%02Xh", al);
                    break;
                }
            }
            break;
        }
        // AX=0x10xx family
        case 0x10: {
            switch(al) {
                // Toggle blink or intensity
                case 0x03: {
                    bool blink = bl & 0x01;     // 0 is sixteen backgrounds, 1 is blink

                    // Attribute controller mode register, bit 3 is blink
                    io_read(&m->io, 0x3DA, 1);              // resets the index and data flip flop
                    io_write(&m->io, 0x3C0, 1, 0x30);       // register 10h, bit 5 keeps the display on
                    u8 mode = io_read(&m->io, 0x3C1, 1);
                    mode = blink ? (mode | 0x08) : (mode & ~0x08);
                    io_write(&m->io, 0x3C0, 1, mode);

                    // Copy of the mode control byte, bit 5 is blink
                    u8 reg = bios_bda_read8(bios, BDA_VIDEO_MODE_REG);
                    reg = blink ? (reg | 0x20) : (reg & ~0x20);
                    bios_bda_write8(bios, BDA_VIDEO_MODE_REG, reg);
                    break;
                }
                // Set one color register
                case 0x10: {
                    // BX = color number, DH = red, CH = green, CL = blue
                    io_write(&m->io, 0x3C8, SIZE_BYTE, bl);
                    io_write(&m->io, 0x3C9, SIZE_BYTE, dh);     // red
                    io_write(&m->io, 0x3C9, SIZE_BYTE, ch);     // green
                    io_write(&m->io, 0x3C9, SIZE_BYTE, cl);     // blue
                    break;
                }
                // Set a block of color registers
                case 0x12: {
                    // first colour, CX = count, ES:DX = table of 3 bytes per colour (red, green, blue)
                    u32 base = cpu->seg[SEG_ES].base;
                    u16 offset = dx;
                    io_write(&m->io, 0x3C8, SIZE_BYTE, bl);

                    for(u16 i=0; i<cx && i < 256 - bl; i++) {
                        // For each red, green, and blue
                        for(int c=0; c<3; c++) {
                            u8 byte = mem_read8(cpu->mem, base + offset);
                            io_write(&m->io, 0x3C9, SIZE_BYTE, byte);
                            offset++;
                        }
                    }
                    break;
                }
                // Read one color register
                case 0x15: {
                    // BL = colour number
                    io_write(&m->io, 0x3C7, SIZE_BYTE, bl);
                    // Set the following registers from port 0x3C9
                    // DH = red, CH = green, CL = blue
                    cpu_set_reg(cpu, REG_DH, SIZE_BYTE, io_read(&m->io, 0x3C9, SIZE_BYTE));
                    cpu_set_reg(cpu, REG_CH, SIZE_BYTE, io_read(&m->io, 0x3C9, SIZE_BYTE));
                    cpu_set_reg(cpu, REG_CL, SIZE_BYTE, io_read(&m->io, 0x3C9, SIZE_BYTE));
                    break;
                }
                // Read a block of color registers
                case 0x17: {
                    // BX = first colour, CX = count, ES:DX = buffer
                    u32 base = cpu->seg[SEG_ES].base;
                    u16 offset = dx;
                    io_write(&m->io, 0x3C7, SIZE_BYTE, bl);

                    for(u16 i=0; i<cx && i < 256 - bl; i++) {
                        // For each red, green, and blue
                        for(int c=0; c<3; c++) {
                            u8 byte = io_read(&m->io, 0x3C9, SIZE_BYTE);
                            mem_write8(cpu->mem, base + offset, byte);
                            offset++;
                        }
                    }
                    // Out buffer filled, 3 bytes per color
                    break;
                }
                default: {
                    LOG(LOG_WARN, LOGC_BIOS, "INT 10h: unsupported function AX=10%02Xh", al);
                    break;
                }
            }
            break;
        }
        // Write character only at cursor position
        case 0x0A: {
            u8 page = bh & 0x07;
            u32 cell = find_cell(bios, page);
            u32 base = 0xB8000 + (u32)page * bios_bda_read16(bios, BDA_VIDEO_PAGE_SIZE);

            for(u16 i=0; i<cx && cell < 80*25; i++, cell++) 
                mem_write8(cpu->mem, base + cell * 2, al);    // attribute byte untouched
            break;
        }
        // teletype output
        case 0x0E:
            bios_teletype(bios, al, bl);
            break;

        // get current video mode
        case 0x0F:
            cpu_set_reg(cpu, REG_AL, SIZE_BYTE, bios_bda_read8(bios, BDA_VIDEO_MODE));
            cpu_set_reg(cpu, REG_AH, SIZE_BYTE, bios_bda_read16(bios, BDA_VIDEO_COLS) & 0xFF);
            cpu_set_reg(cpu, REG_BH, SIZE_BYTE, bios_bda_read8(bios, BDA_VIDEO_PAGE));
            break;

        default:
            LOG(LOG_WARN, LOGC_BIOS, "INT 10h: unsupported function %02Xh", ah);
            break;
    }
}
void bios_scroll_window(BIOS *bios, u8 lines, u8 attr, u8 top, u8 left, u8 bottom, u8 right, u8 dir) {
    Machine *m = bios->m;
    u8 mode = bios_bda_read8(bios, BDA_VIDEO_MODE);
    if(mode != 0x02 && mode != 0x03) return;
    
    // Clamp and validate the window
    u16 rows = bios_bda_read8(bios, BDA_VIDEO_ROWS) + 1;  // 25
    u16 cols = bios_bda_read16(bios, BDA_VIDEO_COLS);     // 80
    if(bottom >= rows) bottom = rows - 1;
    if(right  >= cols) right  = cols - 1;
    if(top > bottom || left > right) return;

    // Normalize the line count
    u8 height = bottom - top + 1;
    if(lines == 0 || lines >= height) 
        lines = height;   // clear all
    u8 keep = height - lines;       // rows that survive the scroll

    // Locate the page and build the blank
    u8 page = bios_bda_read8(bios, BDA_VIDEO_PAGE);
    u16 page_size = bios_bda_read16(bios, BDA_VIDEO_PAGE_SIZE);
    u32 base = 0xB8000 + (u32)page * page_size;
    u16 blank = (attr << 8) | 0x20;

    // Move the surviving rows
    u8 src_row = 0, dst_row = 0;
    for(u8 i=0; i<keep; i++) {
        if(dir == SCROLL_UP) {
            dst_row = top + i;          // walk downwards
            src_row = dst_row + lines;
        }
        else if(dir == SCROLL_DOWN) {
            dst_row = bottom - i;       // walk upwards
            src_row = dst_row - lines;
        }
        for(u16 col=left; col<=right; col++) {
            u32 src = base + ((u32) src_row * cols + col) * 2;
            u32 dst = base + ((u32) dst_row * cols + col) * 2;
            u16 value = mem_read16(&m->mem, src);
            mem_write16(&m->mem, dst, value);
        }
    }
    
    // Blank the vacated rows
    u8 first = (dir == SCROLL_UP) ? top + keep : top;
    for(u8 i=0; i<lines; i++) {
        u8 row = first + i;
        for(u16 col = left; col<=right; col++) {
            u32 addr = base + ((u32)row * cols + col) * 2;
            mem_write16(&m->mem, addr, blank);
        }
    }
}
/* Print one character at the cursor, advancing and scrolling like a terminal */
static void teletype_put(BIOS *bios, u8 ch, u8 attr, bool use_attr) {
    Machine *m = bios->m;

    // Read the cursor from the BDA.
    u8 page = bios_bda_read8(bios, BDA_VIDEO_PAGE);
    u16 pos = bios_bda_read16(bios, BDA_CURSOR_POS + page * 2);
    u8 row = pos >> 8;
    u8 col = pos & 0xFF;
    u32 base = 0xB8000 + (u32)page * bios_bda_read16(bios, BDA_VIDEO_PAGE_SIZE);
    
    // Control codes: 07h nothing, 08h column back one (not below 0), 
    // 0Ah row down, 0Dh column to 0.
    switch(ch) {
        // bell: no sound, no movement
        case 0x07:  
            break;
        // backspace: left one, never past column 0
        case 0x08:  
            if(col > 0)
                col = col - 1;
            break;
        // line feed: down one, same column
        case 0x0A:  
            row = row + 1;
            break;
        // carriage return: back to column 0
        case 0x0D:  
            col = 0;
            break;
        // printable: draw it and advance
        default: {  
            u32 addr = base + ((u32)row * 80 + col) * 2;
            // character byte, the attribute byte stays unless the caller supplies one
            mem_write8(&m->mem, addr, ch);
            if(use_attr)
                mem_write8(&m->mem, addr + 1, attr);
            col = col + 1;
            if(col >= 80) { // past the right edge: wrap
                col = 0;
                row = row + 1;
            }
            break;
        }
    }
    // Write the character byte at B8000h + (row x 80 + column) x 2, 
    // leave the attribute byte as it is, and advance the column. 
    // Past column 79, wrap to the next row.
    if(row >= 25) {
        // move rows 1..24 up to rows 0..23
        for(u32 cell = 0; cell < 80 * 24; cell++) {
            u16 value = mem_read16(&m->mem, base + (cell + 80) * 2);
            mem_write16(&m->mem, base + cell * 2, value);
        }
        // blank the last row
        for(u32 cell = 80 * 24; cell < 80 * 25; cell++)
            mem_write16(&m->mem, base + cell * 2, 0x0720);   // space, grey on black
        row = 24;
    }
    // Past row 24
    // move rows 1-24 up one, blank the last row with attribute 07h, and stay on row 24.
    // Store the cursor in both places.
    set_cursor(bios, page, row, col);
}
/* Print one character at the cursor, advancing and scrolling like a terminal. */
void bios_teletype(BIOS *bios, u8 ch, u8 attr) {
    teletype_put(bios, ch, attr, false);    // AH=0Eh leaves the attribute byte alone
}
