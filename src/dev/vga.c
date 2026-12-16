// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* VGA *********************************************
 * @file vga.c
 * @author Lubrin, Clarence, U.
 * @details VGA Hardware. Register usage: ics-os/ics-os/kernel/hardware/vga/dexvga.c.
 * 
 * VGA display process
 * 
 * +-----+ MOV [0xB8000], ... +-----------+ scan 70x/s    +-----------+ 
 * | CPU |------------------->| VGA card  |-------------->| Monitor   |
 * |     |------------------->|           | pixels/sync   |           |
 * +-----+ OUT 0x3D4, ...     +-----------+               +-----------+ 
 * 
 * Monitor is the UI layer. It calls vga_render_text or vga_render_rgb to get
 * a snapshot, and the dirty flag tells it when something changed.
 * 
 * VGA Card
 * - video RAM (256 KiB)
 * - Registers: SEQ, CRTC, GC, AC, DAC, MISC
 * 
 * Two windows into the card
 * - Memory (0xA0000-0xBFFFF) - mem_map_mmio(0xA0000, 0x20000, vga_mmio_*);
 * - I/O ports (0x3B0-0x3DF)  - iobus_register(0x3B0, 0x30, vga_io_*);
 * 
 * VGA Registers Groups
 * Sequencer (port 3C4/3C5)   
 * - memory plane access (map mask), chain-4
 * - the memory side of the card. It controls CPU writes into the planes and the basic dot timing.
 * registers:
 *      1h Clocking Mode: 8- or 9-dot characters, screen off.
 *      2h Map Mask: which planes a write reaches.
 *      3h Character Map Select: which font slot is used.
 *      4h Memory Mode: odd/even and chain-4 addressing.
 * 
 * CRTC (port 3D4/3D5)        
 * - timing, cursor, start address
 * - the scan-out timer. It generates horizontal and vertical sync and walks through VRAM 
 *   to decide which memory is shown where on the screen.
 * registers:
 *      01h horizontal display end, which gives the number of columns.
 *      09h max scan line, which gives the character height.
 *      0Ah/0Bh cursor shape.
 *      0Ch/0Dh start address high/low, which cell is the top-left (hardware scroll), 
 *              used for scrolling and page flips.
 *      0Eh/0Fh cursor location high/low, in cells
 *      11h write protect.
 *      12h vertical display end, which gives the number of rows.
 * 
 * Graphics control (port 3CE/3CF)         
 * - memory window, read/write modes
 * - the CPU-side data path. It controls CPU reads from the planes and the logic 
 *   that combines CPU data, latches and masks during writes.
 * registers:
 *      00h/01h Set/Reset and Enable Set/Reset.
 *      03h rotate and ALU function (AND/OR/XOR).
 *      04h Read Map Select.
 *      05h read and write modes, odd/even.
 *      06h memory map select (the A0000/B0000/B8000 window) and text/graphics.
 *      08h Bit Mask.
 * 
 * Attribute control (port 3C0 +3C1 read)  
 * - 16-entry colour pallete, mode bits
 * - the colour stage. It turns the 4-bit colour from VRAM (text attribute or planar pixel) 
 *   into a DAC index, and controls blink and the border.
 * registers:
 *      00h–0Fh palette.
 *      10h mode control: text/graphics, blink, line graphics.
 *      11h overscan colour.
 *      12h colour plane enable.
 *      13h panning.
 *      14h colour select.
 * 
 * DAC (port 3C7/3C8/3C9)
 * - final RGB colors
 * 
 * Misc output (port 3C2 write / 3CC read) 
 * - color/mono port base clocks
 * - one byte of global settings
 * 
 *              writes                    reads
 * CPU ------> SEQ --+            +---- GC ------> CPU
 *                   v            |
 *             +-------------------+
 *             |  VRAM (4 planes)  |  vram[VGA_PLANE_COUNT][VGA_PLANE_SIZE]
 *             +-------------------+
 *                       |  CRTC decides what to fetch and when
 *                       v
 *                      AC  -->  DAC  -->  monitor
 *           (attribute -> colour index)   (index -> RGB)
 * MISC - board-level switches (port addresses, clocks, sync polarity)
 * 
 * 
 * Memory window is split three ways for backwards compatibility with older cards:
 * > 0xA0000-0xAFFFF graphics mode (EGA/VGA)
 * > 0xB0000-0xB7FFF monochrome text (MDA)
 * > 0xB8000-0xBFFFF color text (CGA) - mode 3
 * 
 * VGA Modes
 * - Mode 3 (text mode)
 * - Mode 12h (Planar 16 color mode)
 * - Mode 13h (Linear 256 color mode)
 * - Mode X (Planar 256 color mode)
 * 
 * Text mode 3 (80x25 cells)
 * - Each screen position is a cell of 2 bytes, 
 *   character code (CP437), then an attribute.
 * 
 * Attribute byte of Text mode 3
 * > bits 0-3 - foreground (including bright bit 3)
 * > bits 4-6 - background
 * > bit 7 - blink
 * 
 * Address position byte of Text mode 3
 * - each cell compose of two bytes: character byte and attribute byte
 *      > address of (row, col) = 0xB8000 + (row * 80 cells + col) * 2 bytes
 * - cursor is located at cell number calculated as (16-bit value):
 *      > cursor of (row, col) = row * 80 cells + col
 * 
 * Odd/even addressing
 * - makes even CPU addresses go to plane 0 (charaters), and odd ones go to plane 1 (attributes)
 *   at offset o & ~1. Address bit 0 picks the plane and masked off.
 * 
 * Graphics Mode
 * - CPU graphics window A0000h-AFFFFh is only 64 KiB but the VGA card has 256 KiB of VRAM.
 * - IBM's solution was to build the memory as 4 planes of 64 KiB side by side, all at the same address
 *      > CPU address 0xA0000 + offset, masked to select a plane
 * 
 * Planar 16-color (Mode 12h, 640x480) - one bit per plane
 * - 4-bit color is spread across the planes, one bit in each. One byte covers 8 horizontal pixels
 *      > offset = y * 80 + x / 8       (640 px / 8 = 80 bytes per line)
 *      > bit    = 7 - (x % 8)          (leftmost pixel = bit 7)
 *      > color  = plane3.bit | plane2.bit | plane1.bit | plane0.bit
 * - Sequencer map mask - chooses which planes a CPU write goes to.
 * - GC read map select - masks the plane to perform a CPU read.
 * 
 * Latches
 * - Acts as the hidden 4-byte register
 * - Every CPU read from the window also copies all four plane bytes at the offset into latches[4]
 * - Writes can then combine the latches with new data
 * 
 * Write modes - data path from CPU to planes
 * - The write mode is gc[5] bits 0-1
 * 
 * Write mode 0
 * - Standard write mode
 *      1. The input byte is rotated right by the amount specified in Rotate Count, 
 *         with all bits shifted off being fed into bit 7
 *      2. The resulting byte is distributed over 4 separate paths, one for each plane of memory
 *      3. Set/reset if gc[1] bit p, replace with 0xFF or 0x00 if gc[0] bit p is set
 *      4. The resulting value and the latch value are passed to the ALU
 *      5. Bit mask gc[8], bit=1 take new value, bit=0 keep latch[p]
 * Write mode 1
 * - latches copied straight back. Acts as a blitter/copy mode VRAM to VRAM.
 * Write mode 2
 * - CPU bits 0-3 are color, plane p gets 0xFF/0x00 from bit p, then logical op and bit mask.
 * Write mode 3
 * - The color comes from the Set/Reset register, and the CPU byte is ANDed into the Bit Mask.
 * 
 * Chain-4 (mode 0x13, 320x200x256) 
 * - For 256 colors, one pixel is a whole byte. Chain-4 makes the planes look like a flat array.
 * - Consecutive bytes rotate through the planes. Only 64KiB is reachable, there's only
 *   one page and no hardware flipping
 *      > CPU offset o -> plane = o & 3
 *      > offset inside plane   = o >> 2
 *      > pixel (x, y) at A0000h + y × 320 + x
 * 
 * Mode X
 * - 256 colors, chain-4 off, CPU addresses planes directly.
 * - All 256KiB is usable. 4 pages of 320x240, double-buffering and page flipping work throug
 *   the CRTC start address 0x0C/0x0D.
 * - The latch blitter works, copying 4 pixels per byte to the latch
 *
 * Three datapaths
 * CPU write -> plane select -> GC write pipeline -> vram[p][poff]  (map mask gates planes)
 *             (chain-4 / odd-even / planar)      (rotate, set/reset, ALU, bit mask, latches)
 * 
 * CPU read  -> plane offset -> load latches[0..3] -> read mode 0 (one plane) or 1 (colour compare)
 * 
 * Scanout   -> CRTC address counter (MA) -> vram[0..3][addr] -> shift: text/planar/CGA/256
 *             (start, pitch, line compare,     -> AC palette -> PEL mask -> DAC -> XRGB
 *              byte/word/dword, CGA banking)
 * 
 */
#include "dev/vga.h"
#include <string.h>

// HLE BIOS has no VGA option ROM to program it.
// Define the value at reset with mode 3 as default here to be used by the vga_reset function.
// Initial values of mode 3 misc, seq, ctrc, gc, and ac used for VGA reset.
static const VGAModeRegs MODE_03 = {
    .ac = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x14, 0x07, 0x38, 0x39, 
           0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x0C, 0x00, 0x0F, 0x08, 0x00},
    .crtc = {0x5F, 0x4F, 0x50, 0x82, 0x55, 0x81, 0xBF, 0x1F, 0x00, 0x4F, 0x0D, 0x0E, 
             0x00, 0x00, 0x00, 0x00, 0x9C, 0x8E, 0x8F, 0x28, 0x1F, 0x96, 0xB9, 0xA3, 0xFF},
    .gc = {0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x0E, 0x00, 0xFF},
    .misc = 0x67,
    .seq =  {0x03, 0x00, 0x03, 0x00, 0x02}
};
static const VGAModeRegs MODE_12 = {
    .ac = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x14, 0x07, 0x38, 0x39, 
           0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x01, 0x00, 0x0F, 0x08, 0x00},
    .crtc = {0x5F, 0x40, 0x50, 0x82, 0x55, 0x81, 0xBF, 0x00, 0x00, 0x40, 0x0D, 0x0E, 
             0x00, 0x00, 0x00, 0x00, 0x9C, 0x8E, 0x8F, 0x28, 0x00, 0x96, 0xB9, 0xE3, 0xFF},
    .gc = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x00, 0xFF},
    .misc = 0xE3,
    .seq =  {0x06, 0x00, 0x06, 0x00, 0x02}
};
static const VGAModeRegs MODE_13 = {
    .ac = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x14, 0x07, 0x38, 0x39, 
           0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x41, 0x00, 0x0F, 0x08, 0x00},
    .crtc = {0x5F, 0x40, 0x50, 0x82, 0x55, 0x81, 0xBF, 0x40, 0x00, 0x40, 0x0D, 0x0E, 
             0x00, 0x00, 0x00, 0x00, 0x9C, 0x8E, 0x8F, 0x28, 0x40, 0x96, 0xB9, 0xA3, 0xFF},
    .gc = {0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x05, 0x00, 0xFF},
    .misc = 0x63,
    .seq =  {0x03, 0x00, 0x03, 0x00, 0x0E}
};
static const VGAModeRegs MODE_X = {
    .ac = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x14, 0x07, 0x38, 0x39, 
           0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x41, 0x00, 0x0F, 0x08, 0x00},
    .crtc = {0x5F, 0x41, 0x50, 0x82, 0x55, 0x81, 0xBF, 0x00, 0x00, 0x41, 0x0D, 0x0E, 
             0x00, 0x00, 0x00, 0x00, 0x9C, 0x8E, 0x8F, 0x28, 0x00, 0x96, 0xB9, 0xE3, 0xFF},
    .gc = {0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x05, 0x00, 0xFF},
    .misc = 0xE3,
    .seq =  {0x03, 0x00, 0x03, 0x00, 0x06}
};
static bool normalize_port(VGA *vga, u16 port, u16 *out) {
    u8 color = vga->misc_output & 1;
    // Route the port 0x3B0..0x3BF to 0x3D0..0x3DF if color is not set
    if(port >= 0x3B0 && port <= 0x3BF) {
        if(color) return false;
        port += 0x20;           
    } else if(port >= 0x3D0 && port <= 0x3DF && !color) {
        return false;
    }
    *out = port;
    return true;
}
static bool window_offset(VGA *vga, u32 paddr, u32 *off) {
    u32 base = 0, len = 0;
    // gc[6] bits 2-3 select the live part of A0000-BFFFF
    switch((vga->gc[6] >> 2) & 3) {
        case 0: base = VGA_GFX_BASE;  len = 2 * VGA_PLANE_SIZE; break;
        case 1: base = VGA_GFX_BASE;  len = VGA_PLANE_SIZE; break;
        case 2: base = VGA_MONO_BASE; len = 0x8000; break;
        case 3: base = VGA_TEXT_BASE; len = 0x8000; break;
    }
    // check if paddr is within the base and bounds
    if(paddr < base || paddr >= base + len) return false;
    *off = paddr - base;
    return true;
}
static void crtc_sync(VGA *vga) {
    vga->start_address = (vga->crtc[VGA_CRTC_START_HI] << 8) | vga->crtc[VGA_CRTC_START_LO];
    vga->cursor_pos    = (vga->crtc[VGA_CRTC_CURSOR_HI] << 8) | vga->crtc[VGA_CRTC_CURSOR_LO];
    vga->dirty = true;
}
static void load_font(VGA *vga) {
    for(int c=0; c<256; c++)
        for(int r=0; r<VGA_FONT_HEIGHT; r++)
            vga->vram[2][c * VGA_FONT_STRIDE + r] = vga_font_8x16[c * VGA_FONT_HEIGHT + r];
    
}
static int vga_set_mode(VGA *vga, u8 mode, u8 clear) {
    VGAModeRegs *t = (mode == 0x03) ? &MODE_03 : 
                     (mode == 0x12) ? &MODE_12 :
                     (mode == 0x12) ? &MODE_12 : NULL;
    if(!t) return -1;
    vga->misc_output = t->misc;
    // Copy seq, crtc, gc, ac
    *vga->seq = t->seq;
    *vga->crtc = t->crtc;
    *vga->gc = t->gc;
    *vga->ac = t->ac;
    // Set the AC flipflop and pallete enable flag
    vga->ac_flipflop = false;
    vga->ac_palette_enabled = true;
    load_default_dac(vga,mode);
    if(mode == VGA_MODE_TEXT) {
        load_font(vga);
        // Clear the characters if clear flag is set
        if(clear) {
            for(int i=0; i<VGA_PLANE_SIZE/2; i++) {
                vga->vram[0][2*i] = ' ';
                vga->vram[1][2*i] = 0x07;
            }
        }
    }
    // Zero out video memory for all planes
    else if(clear) {
        for(int p=0; p<VGA_PLANE_COUNT; p++)
            memset(vga->vram[p], 0, sizeof(vga->vram[p]));
    }
    crtc_sync(vga);
    vga_update_mode(vga);
    return 0;
}
void vga_init(VGA *vga) {
    memset(vga, 0, sizeof(*vga));
}
void vga_reset(VGA *vga) {
    vga->misc_output = MODE_03.misc;
    // copy the MODE 3 table into seq, crtc, gc, ac
    for(int i=0; i<VGA_SEQ_REGS; i++)
        vga->seq[i] = MODE_03.seq[i];
    for(int i=0; i<VGA_CRTC_REGS; i++)
        vga->crtc[i] = MODE_03.crtc[i];
    for(int i=0; i<VGA_GC_REGS; i++)
        vga->gc[i] = MODE_03.gc[i];
    for(int i=0; i<VGA_AC_REGS; i++)
        vga->ac[i] = MODE_03.ac[i];
    
    // Set indexes to zero
    vga->ac_index = 0; vga->gc_index = 0; vga->seq_index = 0; vga->crtc_index = 0;
    // Set the AC flag values
    vga->ac_flipflop = false;
    vga->ac_palette_enabled = true;
    // Set the DAC reset state
    vga->dac_sub_index = 0;
    vga->dac_read_index = 0;
    vga->dac_write_index = 0;
    vga->dac_state = 0;
    vga->pel_mask = 0xFF;
    // Clear the VRAM for all four planes
    memset(vga->vram, 0, sizeof(vga->vram));
    // Set all four latches to 0
    memset(vga->latches, 0, sizeof(vga->latches));
    // Set mode to VGA_MOD_TEXT and the according settings
    vga->mode = VGA_MODE_TEXT;
    vga->text_cols = 80;
    vga->text_rows = 25;
    vga->width = 720;
    vga->height = 400;
    // Set the couters, cycles
    vga->frame_counter = 0;
    vga->last_retrace_cycle = 0;
    vga->in_vretrace = false;
    crtc_sync(vga);
}
int vga_set_mode(VGA *vga, u8 bios_mode, bool clear) {

}
static void vga_io_write8(VGA *vga, u16 port, u8 value) {
    if(!normalize_port(vga, port, &port)) return;
    switch(port) {
        case VGA_PORT_AC_INDEX: {
            // index phase of write IO for AC index
            if(!vga->ac_flipflop) { 
                vga->ac_index = value & 0x1F;
                vga->ac_palette_enabled = value & 0x20;
            }
            // data phase of write IO for AC index
            else if(vga->ac_index < VGA_AC_REGS) {
                // pallete locked while PAS=1
                if(!(vga->ac_index < 16 && vga->ac_palette_enabled)) {
                    vga->ac[vga->ac_index] = value;
                    vga->dirty = true;
                }
            }
            // Flip the ac flipflop
            vga->ac_flipflop = !vga->ac_flipflop;
            break;
        }
        case VGA_PORT_MISC_WRITE:
            vga->misc_output = value; break;
        case VGA_PORT_SEQ_INDEX:
            vga->seq_index = value; break;
        case VGA_PORT_SEQ_DATA:
            // validate index before setting sequencer
            if(vga->seq_index < VGA_SEQ_REGS) 
                vga->seq[vga->seq_index] = value;
            break;
        case VGA_PORT_DAC_MASK:
            vga->pel_mask = value;
            break;
        case VGA_PORT_DAC_RINDEX:
            vga->dac_read_index = value;
            vga->dac_sub_index = 0;
            vga->dac_state = 0x03;
            break;
        case VGA_PORT_DAC_WINDEX:
            vga->dac_write_index = value;
            vga->dac_sub_index = 0;
            vga->dac_state = 0x00;
            break;
        case VGA_PORT_DAC_DATA:
            vga->palette[vga->dac_write_index][vga->dac_sub_index] = value & 0x3F;
            if(++vga->dac_sub_index == 3) {
                vga->dac_sub_index = 0;
                vga->dac_write_index++; // u8 wraps at 256
                vga->dirty = true;
            }
            break;
        case VGA_PORT_GC_INDEX:
            vga->gc_index = value;
            break;
        case VGA_PORT_GC_DATA:
            if(vga->gc_index < VGA_GC_REGS)
                vga->gc[vga->gc_index] = value;
            break;
        case VGA_PORT_CRTC_INDEX:
            vga->crtc_index = value;
            break;
        case VGA_PORT_CRTC_DATA: {
            if(vga->crtc_index >= VGA_CRTC_REGS) return;
            // Check write-protect
            if((vga->crtc[VGA_CRTC_VRETRACE_END] & 0x80) && vga->crtc_index <= 0x07) {
                if(vga->crtc_index == 0x07) {
                    vga->crtc[VGA_CRTC_OVERFLOW] = (vga->crtc[VGA_CRTC_OVERFLOW] & ~0x10) | (value & 0x10);
                }
                return;
            }
            vga->crtc[vga->crtc_index] = value;
            crtc_sync(vga);
            break;
        }
        case VGA_PORT_FEATURE_W:
            vga->feature_control = value;
            break;
        default:
            break;
    }
}
static u8 vga_io_read8(VGA *vga, u16 port) {
    if(!normalize_port(vga, port, &port)) return 0xFF;
    switch(port) {
        case VGA_PORT_AC_INDEX:   return vga->ac_index | (vga->ac_palette_enabled ? 0x20 : 0);
        case VGA_PORT_AC_READ:    return vga->ac_index < VGA_AC_REGS ? vga->ac[vga->ac_index] : 0xFF;
        case VGA_PORT_INSTAT0:    return 0x10;
        case VGA_PORT_SEQ_INDEX:  return vga->seq_index;
        case VGA_PORT_SEQ_DATA:   return vga->seq_index < VGA_SEQ_REGS ? vga->seq[vga->seq_index] : 0xFF;
        case VGA_PORT_DAC_MASK:   return vga->pel_mask;
        case VGA_PORT_DAC_STATE:  return vga->dac_state;
        case VGA_PORT_DAC_WINDEX: return vga->dac_write_index;
        case VGA_PORT_DAC_DATA: {
            u8 r = vga->palette[vga->dac_read_index][vga->dac_sub_index];
            if(++vga->dac_sub_index == 3) {
                vga->dac_sub_index = 0;
                vga->dac_read_index++;
            }
            return r;
        }
        case VGA_PORT_FEATURE_R:  return vga->feature_control;
        case VGA_PORT_MISC_READ:  return vga->misc_output;
        case VGA_PORT_GC_INDEX:   return vga->gc_index;
        case VGA_PORT_GC_DATA:    return vga->gc_index < VGA_GC_REGS ? vga->gc[vga->gc_index] : 0xFF;
        case VGA_PORT_CRTC_INDEX: return vga->crtc_index;
        case VGA_PORT_CRTC_DATA:  return vga->crtc_index < VGA_CRTC_REGS ? vga->crtc[vga->crtc_index] : 0xFF;
        case VGA_PORT_INSTAT1: {
            if(vga->clock) vga_tick(vga, *vga->clock);  // lazy retrace update
            vga->ac_flipflop = false;                   // side effect of the read
            return vga->in_vretrace ? (0x08 | 0x01) : 0x00; // bit 3 VR, bit 0 display disabled
        }
        default: return 0xFF;
    }
}
static u8 vga_mem_read8(VGA *vga, u32 paddr) {
    u32 off;
    if(!window_offset(vga, paddr, &off)) return 0xFF;
    if(vga->gc[VGA_GC_MODE] & 0x10) {
        // GC size, odd/even reads
        u32 plane = (vga->gc[VGA_GC_READ_MAP] & 0x02) | (off & 1);
        return vga->vram[plane][off & ~1];

    }
}
u32 vga_io_read(void *ctx, u16 port, u8 size) {
    VGA *vga = (VGA *) ctx;
    u32 v = 0;
    for(int i=0; i<size-1; i++) 
        v |= vga_io_read8(vga, port + i);
    return v;
}
void vga_io_write(void *ctx, u16 port, u8 size, u32 value) {
    VGA *vga = (VGA *) ctx;
    for(int i=0; i<size; i++)
        vga_io_write8(vga, port + i, (value >> 8*i) & 0xFF);
}
u32 vga_mmio_read(void *ctx, u32 paddr, u8 size) {
    VGA *vga = (VGA *) ctx;
    u32 v = 0;
    for(int i=0; i<size; i++) 
        v |= vga_mem_read8(vga, paddr + i);
    return v;
}
void vga_mmio_write(void *ctx, u32 paddr, u8 size, u32 value) {
    O386_STUB_TODO(M1);
}
void vga_tick(VGA *vga, u64 now_cycles) {
    O386_STUB_TODO(M1);
}
void vga_update_mode(VGA *vga) {
    O386_STUB_TODO(M5);
}
void vga_render_text(const VGA *vga, u8 *cells, u16 *cols, u16 *rows, u16 *cursor) {
    O386_STUB_TODO(M1);
}
void vga_render_rgb(const VGA *vga, u32 *framebuffer, u16 *width, u16 *height) {
    O386_STUB_TODO(M5);
}
void vga_dump_text(const VGA *vga, FILE *out) {
    O386_STUB_TODO(M1);
}
