// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* VGA *********************************************
 * @file vga.h
 * @author Lubrin, Clarence, U.
 * @details VGA Hardware. text mode 3 renderer, Sequencer/CRTC/Graphics/Attribute/DAC registers, 
 *          planar and chain-4, graphics modes. 
 */
#ifndef open386_DEV_VGA_H
#define open386_DEV_VGA_H

#include <stdio.h>
#include "types.h"

#define VGA_PLANE_SIZE          (64u * 1024u)
#define VGA_PLANE_COUNT         4
#define VGA_VRAM_SIZE           (VGA_PLANE_COUNT * VGA_PLANE_SIZE) // 4 planes × 64 KiB
#define VGA_TEXT_BASE           0xB8000u
#define VGA_TEXT_MAX_COLS       132
#define VGA_TEXT_MAX_ROWS       60
#define VGA_MONO_BASE           0xB0000u
#define VGA_GFX_BASE            0xA0000u
#define VGA_REFRESH_HZ          70
#define VGA_IDLE_POLL_GAP       16            // most cycles between two reads of 3DAh in a loop that only waits
#define VGA_FONT_STRIDE         32            // bytes per glyph slot in plane 2
#define VGA_FONT_HEIGHT         16
#define VGA_DOTCLOCK_25         25175000u     // misc bits 2–3 = 00
#define VGA_DOTCLOCK_28         28322000u     // misc bits 2–3 = 01
#define VGA_RGB_MAX_WIDTH       800
#define VGA_RGB_MAX_HEIGHT      600

// VGA Ports
#define VGA_PORT_AC_INDEX       0x3C0  // attribute (index and data), alternating via the flip flop
#define VGA_PORT_AC_READ        0x3C1  // attribute (read and select register)
#define VGA_PORT_INSTAT0        0x3C2  // read
#define VGA_PORT_MISC_WRITE     0x3C2  // misc output (same port as INSTAT0, other direction)
#define VGA_PORT_SEQ_INDEX      0x3C4  // sequencer
#define VGA_PORT_SEQ_DATA       0x3C5
#define VGA_PORT_DAC_MASK       0x3C6
#define VGA_PORT_DAC_STATE      0x3C7  // select if read or write mode
#define VGA_PORT_DAC_RINDEX     0x3C7  // start reading at color N
#define VGA_PORT_DAC_WINDEX     0x3C8  // start writing at color N
#define VGA_PORT_DAC_DATA       0x3C9  // RGB triples
#define VGA_PORT_FEATURE_R      0x3CA  // feature control readback
#define VGA_PORT_MISC_READ      0x3CC  // misc output readback
#define VGA_PORT_GC_INDEX       0x3CE  // graphics controller
#define VGA_PORT_GC_DATA        0x3CF
#define VGA_PORT_CRTC_INDEX     0x3D4  // CRTC (3B4h in mono mode)
#define VGA_PORT_CRTC_DATA      0x3D5
#define VGA_PORT_INSTAT1        0x3DA  // retrace bits and resets the AC flip flop
#define VGA_PORT_FEATURE_W      0x3DA  // feature control write

// VGA Registers
#define VGA_SEQ_REGS            5
#define VGA_CRTC_REGS           25
#define VGA_GC_REGS             9
#define VGA_AC_REGS             21
#define VGA_AC_PALETTE_REGS     16

// VGA CRTC
#define VGA_CRTC_HTOTAL         0x00   
#define VGA_CRTC_HDISP_END      0x01  
#define VGA_CRTC_VTOTAL         0x06  
#define VGA_CRTC_OVERFLOW       0x07
#define VGA_CRTC_PRESET_ROW     0x08  
#define VGA_CRTC_MAX_SCAN       0x09  
#define VGA_CRTC_CURSOR_START   0x0A
#define VGA_CRTC_CURSOR_END     0x0B  
#define VGA_CRTC_START_HI       0x0C  
#define VGA_CRTC_START_LO       0x0D
#define VGA_CRTC_CURSOR_HI      0x0E   
#define VGA_CRTC_CURSOR_LO      0x0F 
#define VGA_CRTC_VRETRACE_START 0x10
#define VGA_CRTC_VRETRACE_END   0x11 
#define VGA_CRTC_VDISP_END      0x12 
#define VGA_CRTC_OFFSET         0x13
#define VGA_CRTC_UNDERLINE      0x14   
#define VGA_CRTC_MODE_CTRL      0x17 
#define VGA_CRTC_LINE_COMPARE   0x18

// VGA Sequencer
#define VGA_SEQ_RESET           0x00   
#define VGA_SEQ_CLOCKING        0x01   
#define VGA_SEQ_MAP_MASK        0x02
#define VGA_SEQ_CHARMAP         0x03 
#define VGA_SEQ_MEM_MODE        0x04

// VGA Graphics controller
#define VGA_GC_SET_RESET        0x00  
#define VGA_GC_ENABLE_SR        0x01  
#define VGA_GC_COLOR_CMP        0x02  
#define VGA_GC_ROTATE           0x03
#define VGA_GC_READ_MAP         0x04   
#define VGA_GC_MODE             0x05       
#define VGA_GC_MISC             0x06       
#define VGA_GC_DONT_CARE        0x07
#define VGA_GC_BIT_MASK         0x08

// Pallete count
#define VGA_DAC_ENTRIES         256

// VGA Attribute controller
#define VGA_AC_MODE             0x10  
#define VGA_AC_OVERSCAN         0x11  
#define VGA_AC_PLANE_ENABLE     0x12
#define VGA_AC_PANNING          0x13  
#define VGA_AC_COLOR_SELECT     0x14

enum vga_mode_kind {
    VGA_MODE_TEXT = 0,
    VGA_MODE_PLANAR,    // 16-colour, 4 planes (640x480x16)
    VGA_MODE_CHAIN4,    // 256-colour linear (320x200x256, mode 13h)
    VGA_MODE_MODEX,     // 256-colour unchained
    VGA_MODE_CGA2,      // 2/4-colour CGA-compatible
    VGA_MODE_UNKNOWN
};
enum vga_hue_phase { 
    OFF, // L[0]
    ON,  // L[4]
    UP,  // L[k]
    DOWN // L[4-k]
};

enum vga_shift { 
    SHIFT_TEXT, 
    SHIFT_PLANAR, 
    SHIFT_CGA, 
    SHIFT_256 
};
enum vga_addr  { 
    ADDR_BYTE, 
    ADDR_WORD, 
    ADDR_DWORD 
};

typedef struct vga {
    u8 vram[VGA_PLANE_COUNT][VGA_PLANE_SIZE];
    u8 misc_output;             // miscellaneous output register
    u8 feature_control;
    u8 seq_index;               
    u8 seq[VGA_SEQ_REGS];       // sequencer
    u8 crtc_index;              
    u8 crtc[VGA_CRTC_REGS];     // CRT Controller
    u8 gc_index;                
    u8 gc[VGA_GC_REGS];         // graphics controller
    u8 ac_index;                
    u8 ac[VGA_AC_REGS];         // attrbute controller
    bool ac_flipflop;           // false = index expected
    bool ac_palette_enabled;    // bit 5 of the index write (screen on)
    u8 dac_read_index;          // sub_index counts R=0, G=1, B=2 within a triple
    u8 dac_write_index;
    u8 dac_sub_index;
    u8 dac_state;               // what 0x03C7 reads back
    u8 palette[256][3];         // 6-bit DAC values
    u8 pel_mask;
    u8 latches[4];              // graphics-controller read latches
    u32 frame_counter;          // counts frames, used for text blink and cursor blink (about every 16 frames)
    bool in_vretrace;           // the bit-3 state of 3DAh 
    bool display_disabled;      // the bit-0 state of 3DAh
    u64 last_retrace_cycle;     // the time anchor in_vretrace is derived from
    enum vga_mode_kind mode;
    u16 text_cols, text_rows;
    u16 width, height;          // current graphics resolution
    u32 start_address;          // CRTC 0Ch/0Dh
    u16 cursor_pos;
    bool dirty;
    const u64 *clock;           // VGA clock and timing
    u32 core_hz;
    // A guest that waits for the retrace by reading 3DAh in a loop (-idle-skip)
    bool *idle;                 // the machine's "guest is only waiting" flag, NULL when it does not skip waits
    u64 status_change;          // vga_tick: the earliest time the two status bits can change, 0 for unknown
    u8  poll_status;            // what the last read of 3DAh returned
    u64 poll_cycle;             // and when
    u64 poll_until;             // set with *idle: the time the machine may jump to, 0 for none
} VGA;

typedef struct {
    u8 misc;
    u8 seq[VGA_SEQ_REGS];
    u8 crtc[VGA_CRTC_REGS];
    u8 gc[VGA_GC_REGS];
    u8 ac[VGA_AC_REGS];
} VGAModeRegs;

/* Represents the metadata of the screen computed from the VGA registers */
typedef struct vga_geometry {
    bool text;          // gc[MISC] bit 0 clear
    u8   char_w;        // 8 or 9 dots per character clock
    u16  hde;           // horizontal display end, in character clocks
    u16  htotal;        // horizontal total, in character clocks (crtc[0] + 5)
    u16  total;         // vertical total, in scanlines
    u16  lines;         // vertical display end + 1, in scanlines
    u16  vrs;           // vertical retrace start scanline
    u8   char_h;        // scanlines per character row (max scan + 1)
    u8   scan_div;      // 2 with double scan, else 1
    u16  lcompare;      // line compare (split screen) scanline
    u16  pitch;         // MA units per row (crtc[OFFSET] * 2)
    enum vga_addr  addr;
    bool cga_bank;      // crtc[MODE_CTRL] bit 0 clear: row_scan bit 0 goes into address bit 13
    enum vga_shift shift;
    u8   px_per_char;   // pixels produced per character clock
    u16  width, height; // logical output size
} VGAGeometry;

extern const u8 vga_font_8x16[256 * VGA_FONT_HEIGHT];   // CP437 8x16 glyphs, defined in vga_font.c

void vga_init(VGA *vga);
void vga_reset(VGA *vga);
void vga_load_font(VGA *vga, u8 block);
int vga_set_mode(VGA *vga, u8 bios_mode, bool clear);
u32 vga_io_read(void *ctx, u16 port, u8 size);
void vga_io_write(void *ctx, u16 port, u8 size, u32 value);
u32 vga_mmio_read(void *ctx, u32 paddr, u8 size);               // A0000h-BFFFFh with GC read modes
void vga_mmio_write(void *ctx, u32 paddr, u8 size, u32 value);  // write modes 0-3, plane masks
void vga_tick(VGA *vga, u64 now_cycles);                        // retrace timing for 3DAh
void vga_update_mode(VGA *vga);                                 // derive mode kind/resolution from registers
/* Text-mode snapshot: cells as (char, attr) pairs, `cells` must hold cols*rows*2 bytes. */
void vga_render_text(const VGA *vga, u8 *cells, u16 *cols, u16 *rows, u16 *cursor);
/* Graphics snapshot into a 32-bit XRGB framebuffer of width*height pixels. */
void vga_render_rgb(const VGA *vga, u32 *framebuffer, u16 *width, u16 *height);
void vga_dump_text(const VGA *vga, FILE *out);

#endif // open386_DEV_VGA_H
