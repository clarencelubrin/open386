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
 * 
 * Sequencer (port 3C4/3C5)   
 * - memory plane access (map mask), chain-4
 * - the memory side of the card. It controls CPU writes into the planes and the basic dot timing
 * - details how the VGA hardware rasterize the display buffer
 * registers:
 *      1h Clocking Mode: 8- or 9-dot characters, screen off.
 *      2h Map Mask: which planes a write reaches.
 *      3h Character Map Select: which font slot is used.
 *      4h Memory Mode: odd/even and chain-4 addressing.
 * 
 * Attribute control (port 3C0 + 3C1 read)  
 * - 16-entry color pallete, mode bits
 * - the color stage. It turns the 4-bit color from VRAM (text attribute or planar pixel) 
 *   into a DAC index, and controls blink and the border.
 * registers:
 *      00h–0Fh palette.
 *      10h mode control: text/graphics, blink, line graphics.
 *      11h overscan color.
 *      12h color plane enable.
 *      13h panning.
 *      14h color select.
 * 
 * Digital to Analog Converter (DAC) (port 3C7/3C8/3C9)
 * - Converts intensity values (from pallete data) to analog signal values
 * - Uses the palette lookup table (CLUT)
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
 * Misc output (port 3C2 write / 3CC read) 
 * - color/mono port base clocks
 * - one byte of global settings
 * 
 *           writes                    reads
 * CPU ------> SEQ --+            +---- GC ------> CPU
 *                   v            |
 *             +-------------------+
 *             |  VRAM (4 planes)  |  vram[VGA_PLANE_COUNT][VGA_PLANE_SIZE]
 *             +-------------------+
 *                       |  CRTC decides what to fetch and when
 *                       v
 *                      AC  ------->  DAC  ------->  monitor
 *                 (attribute -> color index)   (index -> RGB)
 * MISC - board-level switches (port addresses, clocks, sync polarity)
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
 * - Plane 2 stores the btmaps for the characters.
 *
 * Attribute byte of Text mode 3
 * > bits 0-3 - foreground (including bright bit 3)
 * > bits 4-7 - background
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
 * CPU read  -> plane offset -> load latches[0..3] -> read mode 0 (one plane) or 1 (color compare)
 * 
 * Scanout   -> CRTC address counter (MA) -> vram[0..3][addr] -> shift: text/planar/CGA/256
 *             (start, pitch, line compare,     -> AC palette -> PEL mask -> DAC -> XRGB
 *              byte/word/dword, CGA banking)
 * 
 */
#include "dev/vga.h"
#include "util/log.h"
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
    .ac   = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x14, 0x07, 0x38, 0x39,
             0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x01, 0x00, 0x0F, 0x00, 0x00},
    .crtc = {0x5F, 0x4F, 0x50, 0x82, 0x54, 0x80, 0x0B, 0x3E, 0x00, 0x40, 0x00, 0x00,
             0x00, 0x00, 0x00, 0x00, 0xEA, 0x8C, 0xDF, 0x28, 0x00, 0xE7, 0x04, 0xE3, 0xFF},
    .gc   = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x0F, 0xFF},
    .misc = 0xE3,
    .seq  = {0x03, 0x01, 0x0F, 0x00, 0x06}
};
static const VGAModeRegs MODE_13 = {
    .ac   = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09,
             0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x41, 0x00, 0x0F, 0x00, 0x00},
    .crtc = {0x5F, 0x4F, 0x50, 0x82, 0x54, 0x80, 0xBF, 0x1F, 0x00, 0x41, 0x00, 0x00,
             0x00, 0x00, 0x00, 0x00, 0x9C, 0x8E, 0x8F, 0x28, 0x40, 0x96, 0xB9, 0xA3, 0xFF},
    .misc = 0x63,
    .gc   = {0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x05, 0x0F, 0xFF},
    .seq  = {0x03, 0x01, 0x0F, 0x00, 0x0E},
};
// Not a BIOS mode number, so vga_set_mode does not select it yet.
static const VGAModeRegs MODE_X __attribute__((unused)) = {
    .ac   = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09,
             0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x41, 0x00, 0x0F, 0x00, 0x00},
    .crtc = {0x5F, 0x4F, 0x50, 0x82, 0x54, 0x80, 0x0D, 0x3E, 0x00, 0x41, 0x00, 0x00,
             0x00, 0x00, 0x00, 0x00, 0xEA, 0xAC, 0xDF, 0x28, 0x00, 0xE7, 0x06, 0xE3, 0xFF},
    .misc = 0xE3,
    .gc   = {0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x05, 0x0F, 0xFF},
    .seq  = {0x03, 0x01, 0x0F, 0x00, 0x06},
};

// All values are 6-bit DAC levels (0..3Fh)
// Which EGA64 entries hold the 16 standard colors
static const u8 CGA16_FROM_EGA64[16] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x14, 0x07,
                                        0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F};

// Grey ramp/gradient for entries 16..31
static const u8 GREYS[16] = {0x00, 0x05, 0x08, 0x0B, 0x0E, 0x11, 0x14, 0x18,
                             0x1C, 0x20, 0x24, 0x28, 0x2D, 0x32, 0x38, 0x3F};

// 9 ramps of 5 levels for hues from off to on
// Order: intensity high -> low, and within each, saturation high -> low
static const u8 HUE_RAMPS[9][5] = {
    {0x00, 0x10, 0x1F, 0x2F, 0x3F}, {0x1F, 0x27, 0x2F, 0x37, 0x3F}, {0x2D, 0x31, 0x36, 0x3A ,0x3F},  //  32..103
    {0x00, 0x07, 0x0E, 0x15, 0x1C}, {0x0E, 0x11, 0x15, 0x18, 0x1C}, {0x14, 0x16, 0x18, 0x1A, 0x1C},  // 104..175
    {0x00, 0x04, 0x08, 0x0C, 0x10}, {0x08, 0x0A, 0x0C, 0x0E, 0x10}, {0x0B, 0x0C, 0x0D, 0x0F, 0x10},  // 176..247
};

// What each channel does in each of the 6 legs around the color wheel
// Defines the position and the level of the phase shift of the hue
static const u8 HUE_PHASES[6][3] = {
    //  R     G     B
    {  UP,  OFF,  ON  },          // blue    -> magenta
    {  ON,  OFF,  DOWN},          // magenta -> red
    {  ON,  UP,   OFF },          // red     -> yellow
    {  DOWN, ON,  OFF },          // yellow  -> green
    {  OFF, ON,   UP  },          // green   -> cyan
    {  OFF, DOWN, ON  },          // cyan    -> blue
};

/* Route the port 0x3B0-0x3BF to 0x3D0-0x3DF*/
static bool normalize_port(VGA *vga, u16 port, u16 *out) {
    u8 color = vga->misc_output & 1;
    // Convert the port from 0x3B0-0x3BF to 0x3D0-0x3DF if color is not set
    if(port >= 0x3B0 && port <= 0x3BF) {
        if(color) return false;
        port += 0x20;           
    } 
    // If not within 0x3B0-0x3BF and 0x3D0-0x3DF, return false
    else if(port >= 0x3D0 && port <= 0x3DF && !color) {
        return false;
    }
    *out = port;
    return true;
}
/* Calculate the window offset based on the graphics mode misc register */
static bool window_offset(VGA *vga, u32 paddr, u32 *off) {
    u32 base = 0, len = 0;
    // Memory map select bits
    // gc[VGA_GC_MISC] bits 2-3 select the live part of A0000-BFFFF
    switch((vga->gc[VGA_GC_MISC] >> 2) & 3) {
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
/* Sync the crt controller start address and cursor position */
static void crtc_sync(VGA *vga) {
    vga->start_address = (vga->crtc[VGA_CRTC_START_HI] << 8) | vga->crtc[VGA_CRTC_START_LO];
    vga->cursor_pos    = (vga->crtc[VGA_CRTC_CURSOR_HI] << 8) | vga->crtc[VGA_CRTC_CURSOR_LO];
    vga->dirty = true;
}
/* Calculates the ramp level based on the behavior */
static u8 ramp_level(const u8 L[5], u8 behavior, int k) {
    switch(behavior) {
        case OFF:  return L[0];
        case ON:   return L[4];
        case UP:   return L[k];
        case DOWN: return L[4-k];
        default: {
            LOG(LOG_ERROR, LOGC_DEV, "ramp_level behavior invalid, behavior %d unknown.", behavior);
            return 0;
        }
    }
}
/* Load the default colors and palletes for the DAC */
static void load_default_dac(VGA *vga, u8 mode) {
    // EGA 64-color layout (text and 16-color)
    // Each 6-bit index is rgbRGB, where
    // rgb is weak (15h) RBG is strong (2Ah)
    for(int i=0; i<64; i++) {
        vga->palette[i][0] = ((i >> 2) & 1) * 0x2A + ((i >> 5) & 1) * 0x15; // R
        vga->palette[i][1] = ((i >> 1) & 1) * 0x2A + ((i >> 4) & 1) * 0x15; // G
        vga->palette[i][2] = (i & 1) * 0x2A + ((i >> 3) & 1) * 0x15;        // B
    }
    // text and 16-color mode stops here
    if(mode != 0x13) return;    
    // Continue to standard colors, copied from pallete
    // Every source (0-5, 7, 14h, 38h-3Fh) is still an EGA64 value at this point
    for(int i=0; i<16; i++) {
        u8 src = CGA16_FROM_EGA64[i];
        for(int c=0; c<3; c++)
            vga->palette[i][c] = vga->palette[src][c];
    }
    // Set entries 16-31 to its equivalent grey ramp/gradient
    for(int i=0; i<16; i++)
        for(int c=0; c<3; c++)
            vga->palette[16 + i][c] = GREYS[i];
    // Set entries from 32-247 to the 216 hues derived from the groups, legs, and steps
    // defined in the ramp and hue phases
    int n = 32; // start from 32
    for(int grp=0; grp<9; grp++)
        for(int phase=0; phase<6; phase++)
            for(int k=0; k<4; k++) {
                for(int c=0; c<3; c++) {
                    vga->palette[n][c] = ramp_level(HUE_RAMPS[grp], HUE_PHASES[phase][c], k);
                }
                n++;
            }
    // Set entries from 248-255 to black
    for(int i=248; i<VGA_DAC_ENTRIES; i++)
        for(int c=0; c<3; c++) 
            vga->palette[i][c] = 0;
}

/* Fill vga geometry (screen metadata) based on the vga registers */
static void vga_geometry(const VGA *vga, VGAGeometry *g) {
    // This fills up the vga geometry which acts as a screen metadata
    // for the vga functions to easily access the screen data that it
    // will use without manually getting it from the various vga registers.

    // Array references from the VGA, acts as an alias
    const u8 *crtc = vga->crtc;
    const u8 *gc   = vga->gc;
    const u8 *seq  = vga->seq;

    u8 ovf = crtc[VGA_CRTC_OVERFLOW]; 
    u8 ms = crtc[VGA_CRTC_MAX_SCAN];

    g->text     = !(gc[VGA_GC_MISC] & VGA_GC_ENABLE_SR);
    g->char_w   = !(g->text) ? 8 : 
                  (seq[VGA_SEQ_CLOCKING] & VGA_GC_ENABLE_SR) ? 8 : 9;
    g->hde      = crtc[VGA_CRTC_HDISP_END] + 1;                       // character clocks
    g->htotal   = crtc[VGA_CRTC_HTOTAL] + 5;
    g->total    = (crtc[VGA_CRTC_VTOTAL]        | (ovf & 0x01) << 8    | (ovf & 0x20) << 4) + 2;
    g->lines    = (crtc[VGA_CRTC_VDISP_END]     | (ovf & 0x02) << 7      | (ovf & 0x40) << 3) + 1;
    g->vrs      = crtc[VGA_CRTC_VRETRACE_START] | (ovf & 0x04) << 6 | (ovf & 0x80) << 2;
    g->char_h   = (ms & 0x1F) + 1;
    g->scan_div = (ms & 0x80) ? 2 : 1;                                // double scan
    g->lcompare = crtc[VGA_CRTC_LINE_COMPARE] | (ovf & 0x10) << 4 | (ms & 0x40) << 3;
    g->pitch    = crtc[VGA_CRTC_OFFSET] * 2;                          // MA units per row
    g->addr     = crtc[VGA_CRTC_UNDERLINE] & 0x40 ? ADDR_DWORD
                : crtc[VGA_CRTC_MODE_CTRL] & 0x40 ? ADDR_BYTE : ADDR_WORD;
    g->cga_bank = !(crtc[VGA_CRTC_MODE_CTRL] & 0x01);
    g->shift    = (g->text) ? SHIFT_TEXT : 
                  (gc[VGA_GC_MODE] & 0x40) ? SHIFT_256 : 
                  (gc[VGA_GC_MODE] & 0x20) ? SHIFT_CGA : SHIFT_PLANAR;
    g->px_per_char = (g->text) ? g->char_w : 
                     (g->shift == SHIFT_256) ? 4 : 8;
    g->width    = g->hde * g->px_per_char;
    u16 eff     = g->lines / g->scan_div;
    g->height   = (g->text || g->cga_bank) ? eff : eff / g->char_h;
}
/* Convert CRTC screen position to the byte offset inside the plane */
static u32 crtc_address(const VGA *vga, const VGAGeometry *g, u32 ma, u8 row_scan) {
    // This function converts the memory address counter from the CRTC to plane offset.
    // The memory address (ma) counter is the CRTC's own counter, starts at the top of the screen, 
    // goes up by 1 every character clock, and moves forward by pitch at every row counts 
    // position of the screen. Plane offset indexes the actual address (index) in the VRAM.
    u32 a = 0;  // converted address
    switch(g->addr) {
        case ADDR_BYTE:  a = ma; break;
        case ADDR_WORD: {
            // AW=0, CGA mode and wrap at 16 KiB
            // AW=1, VGA mode and use all 64 KiB
            bool mode = vga->crtc[VGA_CRTC_MODE_CTRL] & 0x20;
            a = (ma << 1) |                       // each step skips 2 bytes
                ((ma >> (mode ? 15 : 13)) & 1);   // wrap if in CGA mode
            break;
        }
        case ADDR_DWORD: 
            a = (ma << 2) |         // each step skips 4 bytes
                ((ma >> 14) & 3);
            break;
    }
    // Imitates old CGA memory layout where even scanlines
    // lives at 0x0000 and odd scanlines at 0x2000
    if(!(vga->crtc[VGA_CRTC_MODE_CTRL] & 0x01))     // CGA bank 1
        a = (a & ~0x2000) |             // clear address bit 13
            ((row_scan & 1) << 13);     // puts bit 0 of the scanline-within row counter into bit 13
    if(!(vga->crtc[VGA_CRTC_MODE_CTRL] & 0x02))     // bank 2
        a = (a & ~0x4000) |
            ((row_scan & 2) << 13);   
    return a & (VGA_PLANE_SIZE - 1);
}
/* Load the font to VRAM from the vga_font_8x16 into one of the eight font blocks */
void vga_load_font(VGA *vga, u8 block) {
    // Font bitmap is loaded in plane 2
    // the block offset is the same one the renderer uses to pick a font
    u32 base = ((u32)(block & 3) << 14) | ((u32)(block & 4) << 11);  // 0K, 16K, 32K, 48K, 8K, 24K, 40K, 56K
    for(int c=0; c<256; c++)
        for(int r=0; r<VGA_FONT_HEIGHT; r++)
            vga->vram[2][base + c * VGA_FONT_STRIDE + r] = vga_font_8x16[c * VGA_FONT_HEIGHT + r];
    // Mark the display dirty
    vga->dirty = true;
}
/* Set VGA mode and its default values */
int vga_set_mode(VGA *vga, u8 mode, bool clear) {
    const VGAModeRegs *t = (mode == 0x03) ? &MODE_03 : 
                           (mode == 0x12) ? &MODE_12 :
                           (mode == 0x13) ? &MODE_13 : NULL;
    if(!t) return -1;
    vga->misc_output = t->misc;
    // Copy seq, crtc, gc, ac
    memcpy(vga->seq,  t->seq,  sizeof(vga->seq));
    memcpy(vga->crtc, t->crtc, sizeof(vga->crtc));
    memcpy(vga->gc,   t->gc,   sizeof(vga->gc));
    memcpy(vga->ac,   t->ac,   sizeof(vga->ac));
    // Set the AC flipflop and pallete enable flag
    vga->ac_flipflop = false;
    vga->ac_palette_enabled = true;
    load_default_dac(vga,mode);
    if(!(vga->gc[VGA_GC_MISC] & 0x01)) {
        vga_load_font(vga, 0);     // block 0 for mode 3 (text mode)
        // Clear the characters if clear flag is set
        if(clear) {
            for(u32 i=0; i<VGA_PLANE_SIZE/2; i++) {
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
/* Initialize VGA struct with zero values */
void vga_init(VGA *vga) {
    memset(vga, 0, sizeof(*vga));
}
/* Reset the VGA struct with default values (set to mode 3) */
void vga_reset(VGA *vga) {
    // Set indexes to zero
    vga->ac_index = 0; vga->gc_index = 0; vga->seq_index = 0; vga->crtc_index = 0;
    // Set the DAC reset state
    vga->dac_sub_index = 0;
    vga->dac_read_index = 0;
    vga->dac_write_index = 0;
    vga->dac_state = 0;
    vga->pel_mask = 0xFF;

    // Set all four latches to 0
    memset(vga->latches, 0, sizeof(vga->latches));

    // Set the couters, cycles
    vga->status_change = 0;
    vga->poll_status = 0;
    vga->poll_cycle = 0;
    vga->poll_until = 0;
    vga->frame_counter = 0;
    vga->last_retrace_cycle = 0;
    vga->in_vretrace = false;
    vga->display_disabled = false;
    // Clear the VRAM for all four planes
    memset(vga->vram, 0, sizeof(vga->vram));
    vga_set_mode(vga, 0x3, true);
}
/* Perform IO write on 8-bits */
static void vga_io_write8(VGA *vga, u16 port, u8 value) {
    if(!normalize_port(vga, port, &port)) return;
    switch(port) {
        case VGA_PORT_AC_INDEX: {
            // index phase of write IO for AC index
            if(!vga->ac_flipflop) { 
                vga->ac_index = value & 0x1F;
                vga->ac_palette_enabled = value & 0x20;
                vga->dirty = true;
            }
            // data phase of write IO for AC index
            else if(vga->ac_index < VGA_AC_REGS) {
                // pallete locked while PAS=1
                if(!(vga->ac_index < VGA_AC_PALETTE_REGS && vga->ac_palette_enabled)) {
                    vga->ac[vga->ac_index] = value & 0x3F;
                    vga->dirty = true;
                    vga_update_mode(vga);
                }
            }
            // Flip the ac flipflop
            vga->ac_flipflop = !vga->ac_flipflop;
            break;
        }
        case VGA_PORT_MISC_WRITE:
            vga->misc_output = value; 
            vga_update_mode(vga);
            break;
        case VGA_PORT_SEQ_INDEX:
            vga->seq_index = value; break;
        case VGA_PORT_SEQ_DATA:
            // validate index before setting sequencer
            if(vga->seq_index < VGA_SEQ_REGS) {
                vga->seq[vga->seq_index] = value;
                vga_update_mode(vga);
            }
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
            if(vga->gc_index < VGA_GC_REGS) {
                vga->gc[vga->gc_index] = value;
                vga_update_mode(vga);
            }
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
            vga_update_mode(vga);
            break;
        }
        case VGA_PORT_FEATURE_W:
            vga->feature_control = value;
            break;
        default:
            break;
    }
}
/* Perform IO read on 8-bits */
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
            u8 status = (vga->in_vretrace      ? 0x08 : 0) |
                        (vga->display_disabled ? 0x01 : 0); // bit 3 VR, bit 0 display disabled

            // A guest that only waits
            // The same status as a few instructions ago means a loop that reads the port again and again
            // until a bit flips. The beam is the only thing that flips one, so the machine may jump to the
            // next place on the screen where that can happen. A loop that does real work between two
            // reads takes longer than the gap and is left alone.
            if(vga->idle && vga->clock) {
                u64 now = *vga->clock;
                if(status == vga->poll_status && now - vga->poll_cycle <= VGA_IDLE_POLL_GAP && vga->status_change > now) {
                    vga->poll_until = vga->status_change;
                    *vga->idle = true;
                }
                vga->poll_status = status;
                vga->poll_cycle  = now;
            }
            return status;
        }
        default: return 0xFF;
    }
}
/* Read memory-mapped address with 8-bits */
static u8 vga_mem_read8(VGA *vga, u32 paddr) {
    u32 off, poff, plane;
    if(!(vga->misc_output & 0x02))       return 0xFF;   // ram enable off
    if(!window_offset(vga, paddr, &off)) return 0xFF;   // check if address is inside in a currently active window
    // Chain-4 mode
    // Consecutive bytes rotate through the planes, so the CPU sees 
    // one flat array of 256-color pixels.
    if(vga->seq[VGA_SEQ_MEM_MODE] & 0x08) {
        poff  = off & ~3;
        plane = off & 3;
    }
    // Text mode
    // Even addresses (characters) come from plane 0, 
    // while odd addresses (attributes) from plane 1.
    // Read Map Select bit 1 can move the pair to planes 2 and 3 instead.
    else if(vga->gc[VGA_GC_MODE] & 0x10) {
        poff  = off & ~1;
        plane = (vga->gc[VGA_GC_READ_MAP] & 0x02) | (off & 1);
    }
    // Planar mode
    // The address maps straight through, and the program decides 
    // which plane it wants to read.
    else {
        poff  = off;
        plane = vga->gc[VGA_GC_READ_MAP] & 0x03;
    }
    poff &= VGA_PLANE_SIZE - 1;

    // Load the latches as the side effect of memory-mapped read
    // this is essential for some writes that uses the latches
    // for arithmetic and logical operations and shifts.
    for(int p=0; p<VGA_PLANE_COUNT; p++) 
        vga->latches[p] = vga->vram[p][poff];
    
    // Read mode 1, comparison againts a reference color specified
    // by the color compare field. Masked by color don't care field.
    if(vga->gc[VGA_GC_MODE] & 0x08) {
        u8 res = 0xFF, want = 0;
        for(int p=0; p<VGA_PLANE_COUNT; p++) {
            if(!(vga->gc[VGA_GC_DONT_CARE] & (1 << p))) continue;   // plane ignore
            want = (vga->gc[VGA_GC_COLOR_CMP] & (1 << p)) ? 
                    0xFF : 0x00;                // bit p of the target color, spread over all 8 pixels
            res &= ~(vga->latches[p] ^ want);   // leaves 1 only where every plane matches
        }
        return res;
    }
    // Read mode 0, read one byte from a single plane of display memory
    // in this case already loaded to the latches selected by the read map select field
    return vga->latches[plane];
}
/* Calculate rotation for 8-bits */
static u8 ror8(u8 v, u8 n) { 
    n &= 7; 
    return (u8)((v >> n) | (v << ((8 - n) & 7))); 
}
/* Helper function for gc write pipeline, deciides what gets written into each planes */
static void gc_write_pipeline(VGA *vga, u8 value, u32 *out) {
    // Read the graphics control setttings
    u8 wm   = vga->gc[VGA_GC_MODE] & 0x03;          // write mode 0-3
    u8 rot  = vga->gc[VGA_GC_ROTATE] & 0x07;        // rotate CPU byte right by 0-7
    u8 func = (vga->gc[VGA_GC_ROTATE] >> 3) & 0x03; // 0 copy, 1 AND, 2 OR, 3 XOR
    u8 mask = vga->gc[VGA_GC_BIT_MASK];

    // latch copy (VRAM -> VRAM blit)
    if(wm == 1) {   
        for(int p=0; p<VGA_PLANE_COUNT; p++)
            out[p] = vga->latches[p];
        return;
    }
    // Rotate based on the rotate byte
    if(wm == 0 || wm == 3) 
        value = ror8(value, rot);
    // CPU byte becomes the bit mask
    if(wm == 3) 
        mask &= value;                               
    for(int p=0; p<VGA_PLANE_COUNT; p++) {
        u8 d = 0;
        // select what write mode
        switch(wm) {
            // d is set to CPU byte unless set/reset is enabled.
            // when set/reset enabled, the value is 0xFF/0x00.
            case 0: d = (vga->gc[VGA_GC_ENABLE_SR] & (1 << p))
                     ? ((vga->gc[VGA_GC_SET_RESET] & (1 << p)) ? 0xFF : 0x00) : value;
                    break;
            // Bit p of the CPU byte is spread over all 8 bits
            // CPU lower nibble is a color
            case 2: d = (value & (1 << p)) ? 0xFF : 0x00; break;
            // SET_RESET bit p spread over 8 bits
            // color always comes from set/reset
            case 3: d = (vga->gc[VGA_GC_SET_RESET] & (1 << p)) ? 0xFF : 0x00; break;
        }
        // apply logical operation
        switch(func) {
            case 1: d &= vga->latches[p]; break;
            case 2: d |= vga->latches[p]; break;
            case 3: d ^= vga->latches[p]; break;
        }
        // Apply the bit mask
        out[p] = (d & mask) | (vga->latches[p] & ~mask);
    }
}
/* Write memory-mapped address with 8-bits value */
static void vga_mem_write8(VGA *vga, u32 paddr, u32 value) {
    u32 off, poff, planes;
    if(!(vga->misc_output & 0x02))       return;   // ram enable off
    if(!window_offset(vga, paddr, &off)) return;   // check if address is inside in a currently active window
    // Chain-4 mode
    if(vga->seq[VGA_SEQ_MEM_MODE] & 0x08) {
        planes = 1 << (off & 3);
        poff  = off & ~3;
    }
    // odd/even (sequencer side)
    else if (!(vga->seq[VGA_SEQ_MEM_MODE] & 0x04)) {   
        planes = (off & 1) ? 0x0A : 0x05;  
        poff = off & ~1;
    }
    // Planar
    else {
        planes = 0x0F;                     
        poff = off;
    }
    // Apply map mask gates
    planes &= vga->seq[VGA_SEQ_MAP_MASK] & 0x0F;
    poff   &= VGA_PLANE_SIZE - 1;

    // run the graphics control write pipeline
    u32 out[VGA_PLANE_COUNT];
    gc_write_pipeline(vga, value, out);
    for(int p=0; p<VGA_PLANE_COUNT; p++)
        if(planes & (1 << p)) 
            vga->vram[p][poff] = out[p];
    vga->dirty = true;
}
u32 vga_io_read(void *ctx, u16 port, u8 size) {
    VGA *vga = (VGA *) ctx;
    u32 v = 0;
    for(int i=0; i<size; i++) 
        v |= (u32) vga_io_read8(vga, port + i) << (8*i);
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
        v |= (u32) vga_mem_read8(vga, paddr + i) << (8*i);
    return v;
}
void vga_mmio_write(void *ctx, u32 paddr, u8 size, u32 value) {
    VGA *vga = (VGA *) ctx;
    for(int i=0; i<size; i++) 
        vga_mem_write8(vga, paddr + i, (value >> 8*i) & 0xFF);
}
void vga_tick(VGA *vga, u64 now_cycles) {
    // Derive the electron beam position from the CRTC totals and pixel clocks
    // then sets the two status bits a program can read from port 3DAh
    VGAGeometry g;
    vga_geometry(vga, &g);
    vga->status_change = 0;     // not known until the beam is found
    // Find the pixel clock, how many pixels (dots) per second
    // Misc Output bits 2–3 choose the crystal: 
    // 25.175 MHz for 640-wide modes, or 28.322 MHz for 720-wide text.
    u32 dot = ((vga->misc_output >> 2) & 3) == 1 ? VGA_DOTCLOCK_28 : VGA_DOTCLOCK_25;
    // Sequencer Clocking bit 3 halves the clock, which 320-wide modes use.
    if(vga->seq[VGA_SEQ_CLOCKING] & 0x08) 
        dot /= 2;           // 320-wide modes

    // Convert scanline into CPU cycles
    u64 cyc_line = (u64)vga->core_hz * (g.htotal * g.char_w) / dot;
    u32 total = g.total;
    if (cyc_line == 0 || total < 2) {   // garbage registers -> fallback
        total    = 449;
        cyc_line = vga->core_hz / (VGA_REFRESH_HZ * 449);
    }
    if (cyc_line == 0) return;

    // Locate the beam
    u64 cyc_frame = cyc_line * total;   // cycles per whole frame
    u64 pos  = now_cycles % cyc_frame;  // how far into the current frame
    u64 line = pos / cyc_line;          // which scanline
    u64 col  = (pos % cyc_line) * g.htotal / cyc_line;       // character clock in the line
    u64 len  = (vga->crtc[VGA_CRTC_VRETRACE_END] - g.vrs) & 0x0F; 
    if(len == 0) len = 16;              // fallback value
    // Set the status bits
    vga->in_vretrace      = line >= g.vrs && line < g.vrs + len;
    vga->display_disabled = line >= g.lines || col >= g.hde;

    // When the status can change next
    // Both bits follow the beam and can only flip at two places of a scanline: where the visible part
    // ends, and where the next line starts. Whichever comes first, also when nothing flips there.
    u64 in_line = pos % cyc_line;
    u64 blank   = ((u64) g.hde * cyc_line + g.htotal - 1) / g.htotal;   // first cycle of the line with col >= hde
    u64 edge    = (in_line < blank && blank < cyc_line) ? blank : cyc_line;
    vga->status_change = now_cycles - in_line + edge;
    
    u64 f = now_cycles / cyc_frame;     // frames since power-on
    // Detect if blinked, mark dirty if blinked
    if((f ^ vga->frame_counter) & 0x18) 
        vga->dirty = true;              // cursor (bit 3) / blink (bit 4) flipped
    
    vga->frame_counter = f;
    // time when this frame's retrace started
    vga->last_retrace_cycle = now_cycles - pos + g.vrs * cyc_line;
}
void vga_update_mode(VGA *vga) {
    VGAGeometry g;
    vga_geometry(vga, &g);
    // Determine the mode of the vga
    vga->mode = (g.shift == SHIFT_TEXT) ? VGA_MODE_TEXT
              : (g.shift == SHIFT_256)  ? (vga->seq[VGA_SEQ_MEM_MODE] & 0x08 ? VGA_MODE_CHAIN4 : VGA_MODE_MODEX)
              : (g.shift == SHIFT_CGA || g.cga_bank) ? VGA_MODE_CGA2
              : VGA_MODE_PLANAR;
    vga->width = g.width; 
    vga->height = g.height;
    if(g.text) {
        vga->text_cols = g.hde;                 // character clocks per line = columns (80)
        vga->text_rows = g.lines / g.char_h;    // visible scanlines / scanlines per character (400 / 16 = 25)
    }
    vga->dirty = true;
}
void vga_render_text(const VGA *vga, u8 *cells, u16 *cols, u16 *rows, u16 *cursor) {
    VGAGeometry g;
    vga_geometry(vga, &g);
    // Get the screen size
    // clamping to have room at most VGA_TEXT_MAX_COLS and VGA_TEXT_MAX_ROWS
    u16 c = MIN(g.hde, VGA_TEXT_MAX_COLS); 
    u16 r = MIN(g.lines / g.char_h, VGA_TEXT_MAX_ROWS);
    // Copy the cells
    for(int row=0; row<r; row++)
        for(int col=0; col<c; col++) {
            // get the offset to access the vram bytes
            u32 a = crtc_address(vga, &g, vga->start_address + row * g.pitch + col, 0);
            cells[2*(row*c + col)]     = vga->vram[0][a];   // character byte
            cells[2*(row*c + col) + 1] = vga->vram[1][a];   // entry byte
        }
    // Set the return cols and rows to the screen size
    *cols = c; 
    *rows = r;
    // Calculate the cursor position
    u32 off = vga->cursor_pos - vga->start_address;         // cursor relative to the top-left cell
    u8 hidden = vga->crtc[VGA_CRTC_CURSOR_START] & 0x20;    // bit 5 = cursor disabled
    *cursor = (g.pitch == 0 || hidden ||                    // verify if screen have valid row width and cursor is not off
               vga->cursor_pos < vga->start_address ||      // check if cursor is above the screen
               off >= g.pitch * r ||    // check if cursor is below the screen
               off % g.pitch >= c) ?    // check if the cursor is right of the last visible column
                0xFFFF : (off / g.pitch) * c + off % g.pitch;
}
/* 6-bit DAC value -> 8-bit channel (0x3F -> 0xFF) */
static inline u32 expand6(u8 x) { 
    // VGA DAC stores each color channel as 6 bits (0-63)
    // a modern framebuffer uses 8 bits (0-255)
    // This translates 6-bit DAC value to 8-bit channel
    return (u32)((x << 2) | (x >> 4)); 
}
/* DAC index -> 0x00RRGGBB */
static u32 dac_rgb(const VGA *vga, u8 i) {
    i &= vga->pel_mask;     // apply the PEL mask
    return expand6(vga->palette[i][0]) << 16 |
           expand6(vga->palette[i][1]) << 8  |
           expand6(vga->palette[i][2]);
}
/* Pixel value from the shifter -> DAC index, through the attribute controller */
static u8 attribute_color(const VGA *vga, const VGAGeometry *g, u8 v) {
    // 256-color mode (8-bit pixel) is already a DAC index
    // AC palette is identity in 256 modes
    if (g->shift == SHIFT_256) return v;                      
    // apply mask off planes the program has disabled
    v &= vga->ac[VGA_AC_PLANE_ENABLE] & 0x0F;

    // Pallete lookup, maps 4-bit value to 6-bit color
    u8 c = vga->ac[v] & 0x3F;
    // P54S (ac[VGA_AC_MODE bit 7]) bits 4-5 from color select if enabled
    if (vga->ac[VGA_AC_MODE] & 0x80)                          
        c = (c & 0x0F) | 
            ((vga->ac[VGA_AC_COLOR_SELECT] & 0x03) << 4);     // set bits 4-5 from color select
    return c | ((vga->ac[VGA_AC_COLOR_SELECT] & 0x0C) << 4);  // bits 6-7 from color select
}
/* Horizontal pixel panning, in output pixels */
static u8 pixel_pan(const VGA *vga, const VGAGeometry *g) {
    u8 p = vga->ac[VGA_AC_PANNING] & 0x0F;
    // register value 8 means no shift, 0-7 mean shifts of 1-8
    if (g->text && g->char_w == 9) return p >= 8 ? 0 : p + 1; // 08h = no shift in 9-dot text
    // In 256-color mode, each pixels is 2 dots wide
    // thus the value is halved
    if (g->shift == SHIFT_256)     return (p >> 1) & 3;
    // default is 0-7 pixels
    return p & 7;
}
/* One character clock of text: writes char_w color indices to out, returns char_w */
static u8 text_pixels(const VGA *vga, const VGAGeometry *g, u32 ma, u8 code, u8 attr, u8 row_scan, u8 *out) {
    u8 s3 = vga->seq[VGA_SEQ_CHARMAP];  // get char map
    // Choose the fonts
    u8 fa = ((s3 >> 2) & 3) | ((s3 >> 3) & 4);               // font A (attr bit 3 = 1)
    u8 fb = (s3 & 3)        | ((s3 >> 2) & 4);               // font B (attr bit 3 = 0)
    u8 m  = (attr & 0x08) ? fa : fb;
    u32 base = ((u32)(m & 3) << 14) | ((u32)(m & 4) << 11);  // 0K, 16K, 32K, 48K, 8K, 24K, 40K, 56K
    // Get one row of the symbol from the vram (where fonts are loaded)
    // Each character's glyph is 32 bytes, one byte per scanline. 
    // row_scan picks the scanline being drawn. In bits, 
    // each 1 is a foreground pixel and each 0 is background.
    u8 bits  = vga->vram[2][(base + code * VGA_FONT_STRIDE + row_scan) & (VGA_PLANE_SIZE - 1)];

    // Color foreground and background
    // low nibble is foreground, high nibble is backgrond
    u8 fg = attr & 0x0F;
    u8 bg = attr >> 4;

    // when blink mode is set, attribute bit 7 means "blink" instead of "bright background". 
    // So bg keeps only 3 bits, and during the off phase (frame_counter bit 4) 
    // a blinking character's pixels are cleared.
    if (vga->ac[VGA_AC_MODE] & 0x08) {
        bg &= 0x07;
        if ((attr & 0x80) && (vga->frame_counter & 0x10)) bits = 0;
    }
    // if this scanline is the underline row and the attribute is the special underline value, 
    // the whole row is drawn as foreground. In mode 3 the underline row is set to 31, 
    // which no scanline reaches, so underline is effectively off.
    if ((vga->crtc[VGA_CRTC_UNDERLINE] & 0x1F) == row_scan && (attr & 0x77) == 0x01)
        bits = 0xFF;

    // Get cursor start and end
    u8 cs = vga->crtc[VGA_CRTC_CURSOR_START];
    u8 ce = vga->crtc[VGA_CRTC_CURSOR_END];
    if (ma == vga->cursor_pos && !(cs & 0x20) &&                // check if ma is cursor position
        row_scan >= (cs & 0x1F) && row_scan <= (ce & 0x1F) &&   // check if cursor position is within bounds
        (vga->frame_counter & 0x08))
        bits = 0xFF;

    // for each bit from left (bit 7) to right, write fg or bg.
    for (int x = 0; x < 8; x++)
        out[x] = (bits & (0x80 >> x)) ? fg : bg;

    // For 720-wide text, each cell is 9 dots wide. 
    // The 9th dot is normally background, so characters have a gap between them.
    // Line-graphics characters (C0h–DFh, the box-drawing set) 
    // instead copy their 8th dot into the 9th when ac[MODE] bit 2 is set, 
    // so lines and boxes join up without gaps.
    if (g->char_w == 9) {                                   // 9th column
        bool line_gfx = (vga->ac[VGA_AC_MODE] & 0x04) && code >= 0xC0 && code <= 0xDF;
        out[8] = (line_gfx && (bits & 1)) ? fg : bg;
    }
    return g->char_w;   // It returns how many pixels it wrote (8 or 9)
}
/* Render one output scanline into out[0..w-1] */
static void emit_line(const VGA *vga, const VGAGeometry *g, u32 ma_row, u8 row_scan, u8 pan, u32 *out, u32 w) {
    u8 idx[257 * 9];    // hde <= 256, +1 char for panning
    u32 n = 0;
    // It walks the CRTC address counter across the line. 
    // Each step reads the same offset from all 4 planes. 
    // It fetches one character more than is visible, 
    // which gives the panning shift extra pixels to scroll in from the right.
    for (u32 ch = 0; ch <= g->hde; ch++) {  // one extra character clock
        u32 ma = ma_row + ch;
        u32 a  = crtc_address(vga, g, ma, row_scan);
        u8 p0 = vga->vram[0][a];
        u8 p1 = vga->vram[1][a];
        u8 p2 = vga->vram[2][a];
        u8 p3 = vga->vram[3][a];

        switch (g->shift) {
            case SHIFT_TEXT:
                n += text_pixels(vga, g, ma, p0, p1, row_scan, &idx[n]);
                break;
            // Planar shift mode
            // Used for VGA 16 color modes, shifts the most significant bit
            // from the display memory (of every plane) to the pixel value (low nibble).
            // Plane 0 to 3 most significan bit shifted to pixel value bit 0 to 3.
            case SHIFT_PLANAR:
                for (int b = 7; b >= 0; b--)
                    idx[n++] = ((p0 >> b) & 1)        | (((p1 >> b) & 1) << 1) |
                               (((p2 >> b) & 1) << 2) | (((p3 >> b) & 1) << 3);
                break;
            // Packed shift mode
            // Used by the VGA bios to support video modes compatible with CGA video modes.
            // Interleaved 8 pixels with 4-bit color. 2 bits from a low plane + 2 bits from a high plane.
            case SHIFT_CGA:
                for (int i = 0; i < 4; i++)
                    idx[n++] = ((p0 >> (6 - 2*i)) & 3) |        // Plane 0, 2-bits to lower 2 bits
                               (((p2 >> (6 - 2*i)) & 3) << 2);  // Plane 2, 2-bits to higher 2 bits
                for (int i = 0; i < 4; i++)
                    idx[n++] = ((p1 >> (6 - 2*i)) & 3) |        // Plane 1, 2-bits to lower 2 bits
                               (((p3 >> (6 - 2*i)) & 3) << 2);  // Plane 3, 2-bits to higher 2 bits
                break;
            // 256-color shift mode
            // each pixel is one whole byte, and that byte is the DAC colour index directly. 
            // Four planes at one address give 4 pixels, plane 0, plane 1, plane 2, plane 3.
            case SHIFT_256:
                idx[n++] = p0; idx[n++] = p1; idx[n++] = p2; idx[n++] = p3;
                break;
        }
    }
    // Color stage
    for (u32 x = 0; x < w; x++)
        out[x] = dac_rgb(vga, attribute_color(vga, g, idx[x + pan]));
}
/* Renders the whole frame in RGB for VGA */
void vga_render_rgb(const VGA *vga, u32 *framebuffer, u16 *width, u16 *height) {
    VGAGeometry g;
    vga_geometry(vga, &g);
    // Clamp the width to the buffer size to prevent overflow
    u32 w = MIN(g.width, VGA_RGB_MAX_WIDTH);

    // Screen off
    // If sequencer screen-off bit set, or attribute palette not enabled (PAS = 0)
    // then the real VGA outputs black. Fill black and return.
    if ((vga->seq[VGA_SEQ_CLOCKING] & 0x20) || !vga->ac_palette_enabled) {
        u32 h = MIN(g.height, VGA_RGB_MAX_HEIGHT);
        memset(framebuffer, 0, (size_t) w * h * sizeof(u32));
        *width  = (u16)w; 
        *height = (u16)h;
        return;
    }

    u8 pan       = pixel_pan(vga, &g);
    u32 ma_row   = vga->start_address + ((vga->crtc[VGA_CRTC_PRESET_ROW] >> 5) & 3); // byte panning
    u8 row_scan  = vga->crtc[VGA_CRTC_PRESET_ROW] & 0x1F;                            // smooth scroll
    u8 sub       = 0;   // counts the erpeats for double scan
    u32 out_y    = 0;   // the next output row

    // Scanline loop, for each physical scanline y of the visible area
    for (u32 y = 0; y < g.lines; y++) {
        // Split screen
        if (y == g.lcompare) {
            // CRTC jumps back to MA 0
            // The lower part of the screen then shows the start of memory
            ma_row = 0; row_scan = 0; sub = 0;
            // if ac[VGA_AC_MODE] bit 5 is set, panning also stops for that part
            if (vga->ac[VGA_AC_MODE] & 0x20) pan = 0;
        }
        // Determine if the line should be drawn or omit the line
        bool distinct = g.text || g.cga_bank || row_scan == 0;
        // Emit if first of a double-scanned pair, distinct, and within vga max height
        if (sub == 0 && distinct && out_y < VGA_RGB_MAX_HEIGHT) {
            emit_line(vga, &g, ma_row, row_scan, pan, &framebuffer[out_y * w], w);
            out_y++;
        }
        // Advance the counters
        // when sub reaches scan_div, the double-scan pair is done
        if (++sub == g.scan_div) {
            sub = 0;
            // When row_scan reaches char_h, the character row is done, 
            // reset it and move ma_row down by pitch
            if (++row_scan >= g.char_h) { 
                row_scan = 0; ma_row += g.pitch; 
            }
        }
    }
    *width  = (u16)w;
    *height = (u16)out_y;
}
/* Dump the VGA text to a file out */
void vga_dump_text(const VGA *vga, FILE *out) {
    // Print graphics if not text mode, nothing to print
    if (vga->mode != VGA_MODE_TEXT) {
        fprintf(out, "[graphics %ux%u]\n", vga->width, vga->height);
        return;
    }
    u8  buf[VGA_TEXT_MAX_COLS * VGA_TEXT_MAX_ROWS * 2];
    u16 c, r, cur;
    vga_render_text(vga, buf, &c, &r, &cur);

    char line[VGA_TEXT_MAX_COLS + 1];
    // take only the characters, ignore attributes
    for (u16 row = 0; row < r; row++) {
        int len = 0;
        for (u16 col = 0; col < c; col++) {
            u8 ch = buf[2 * (row * c + col)];
            line[len++] = (ch == 0x00) ? ' ' : (ch < 0x20 || ch >= 0x7F) ? '.' : (char)ch;
        }
        while (len > 0 && line[len - 1] == ' ') len--;        // trim trailing spaces
        line[len] = '\0';
        fprintf(out, "%s\n", line);
    }
}
