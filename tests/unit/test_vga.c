/********************************************* VGA Tests *********************************************
 * @file test_vga.c
 * @author Lubrin, Clarence, U.
 * @details VGA tests: register ports, CPU memory paths (odd/even, chain-4, planar write/read modes),
 *          retrace timing, mode decoding and the text/RGB renderers.
 *
 * The card is driven through its public API, the port and MMIO handlers the machine registers,
 * plus vga_tick / vga_set_mode / vga_render_* / vga_dump_text. The planar cases seed and check
 * vga.vram directly, because an MMIO read would reload the latches. No clock pointer is wired, so
 * 3DAh reads use whatever state the last explicit vga_tick() left.
 *
 */
#include "test.h"
#include "dev/vga.h"

static VGA vga;     // 256 KiB of VRAM

// Scratch buffers sized for the largest snapshot the renderers may produce
static u8  cells[VGA_TEXT_MAX_COLS * VGA_TEXT_MAX_ROWS * 2];
static u32 fb[VGA_RGB_MAX_WIDTH * VGA_RGB_MAX_HEIGHT];

#define CORE_HZ     28322000u   // equals the mode 3 dot clock: one scanline = 100 chars * 9 dots = 900 cycles
#define CYC_LINE    900u
#define CYC_FRAME   (CYC_LINE * 449u)

#define RGB_WHITE   0x00FFFFFFu
#define RGB_BLUE    0x000000AAu
#define RGB_RED     0x00AA0000u

/* Fixture helpers */

/* power-on: init + reset into mode 3 */
static inline void fresh(void) {
    vga_init(&vga);
    vga_reset(&vga);
}
/* power-on, then switch to a BIOS graphics mode with cleared memory */
static inline void fresh_mode(u8 mode) {
    fresh();
    vga_set_mode(&vga, mode, true);
}
/* port access, the way the I/O bus calls the handlers */
static inline void out(u16 port, u8 size, u32 v) { 
    vga_io_write(&vga, port, size, v); 
}
static inline u32  in(u16 port, u8 size)         { 
    return vga_io_read(&vga, port, size); 
}
/* memory access, the way the MMIO region calls the handlers */
static inline void wr(u32 paddr, u8 size, u32 v) { 
    vga_mmio_write(&vga, paddr, size, v); 
}
static inline u32 rd(u32 paddr, u8 size) { 
    return vga_mmio_read(&vga, paddr, size); 
}
/* indexed register writes as one 16-bit OUT (index low, data high) */
static inline void seq_w(u8 i, u8 v) {
    out(VGA_PORT_SEQ_INDEX, 2, ((u32)v << 8) | i);
}
static inline void gc_w(u8 i, u8 v) {
    out(VGA_PORT_GC_INDEX, 2, ((u32)v << 8) | i);
}
static inline void crtc_w(u8 i, u8 v) {
    out(VGA_PORT_CRTC_INDEX, 2, ((u32)v << 8) | i);
}
static inline u8 seq_r(u8 i) {
    out(VGA_PORT_SEQ_INDEX, 1, i);
    return (u8)in(VGA_PORT_SEQ_DATA, 1);
}
static inline u8 gc_r(u8 i) {
    out(VGA_PORT_GC_INDEX, 1, i);
    return (u8)in(VGA_PORT_GC_DATA, 1);
}
static inline u8 crtc_r(u8 i) {
    out(VGA_PORT_CRTC_INDEX, 1, i);
    return (u8)in(VGA_PORT_CRTC_DATA, 1);
}
/* attribute controller: reset the flip-flop, index (bit 5 = PAS), then data */
static inline void ac_w(u8 index, u8 v) {
    in(VGA_PORT_INSTAT1, 1);
    out(VGA_PORT_AC_INDEX, 1, index);
    out(VGA_PORT_AC_INDEX, 1, v);
}
static inline u8 ac_r(u8 index) {
    in(VGA_PORT_INSTAT1, 1);
    out(VGA_PORT_AC_INDEX, 1, index);
    u8 v = (u8)in(VGA_PORT_AC_READ, 1);
    in(VGA_PORT_INSTAT1, 1);    // leave the flip-flop expecting an index
    return v;
}
/* DAC: read / write one RGB triple */
static inline void dac_read(u8 index, u8 rgb[3]) {
    out(VGA_PORT_DAC_RINDEX, 1, index);
    for(int c=0; c<3; c++) rgb[c] = (u8)in(VGA_PORT_DAC_DATA, 1);
}
static inline void dac_write(u8 index, u8 r, u8 g, u8 b) {
    out(VGA_PORT_DAC_WINDEX, 1, index);
    out(VGA_PORT_DAC_DATA, 1, r);
    out(VGA_PORT_DAC_DATA, 1, g);
    out(VGA_PORT_DAC_DATA, 1, b);
}
#define ASSERT_DAC(index, r, g, b)                  \
    do {                                            \
        u8 _rgb[3];                                 \
        dac_read((index), _rgb);                    \
        TEST_ASSERT_EQ_U32(_rgb[0], (r));           \
        TEST_ASSERT_EQ_U32(_rgb[1], (g));           \
        TEST_ASSERT_EQ_U32(_rgb[2], (b));           \
    } while(0)
/* the four plane bytes at one plane offset */
static inline void seed(u32 off, u8 p0, u8 p1, u8 p2, u8 p3) {
    vga.vram[0][off] = p0; vga.vram[1][off] = p1;
    vga.vram[2][off] = p2; vga.vram[3][off] = p3;
}
#define ASSERT_PLANES(off, p0, p1, p2, p3)                  \
    do {                                                    \
        TEST_ASSERT_EQ_U32(vga.vram[0][(off)], (p0));       \
        TEST_ASSERT_EQ_U32(vga.vram[1][(off)], (p1));       \
        TEST_ASSERT_EQ_U32(vga.vram[2][(off)], (p2));       \
        TEST_ASSERT_EQ_U32(vga.vram[3][(off)], (p3));       \
    } while(0)
/* text cell (char, attr) at a cell index */
static inline void put_cell(u32 cell, u8 ch, u8 attr) {
    wr(VGA_TEXT_BASE + 2 * cell, 2, ((u32)attr << 8) | ch);
}
/* mode 13h -> unchained 320x240 (Mode X): chain-4 off, byte mode, 480 lines, row repeat 2 */
static inline void enter_modex(void) {
    fresh_mode(0x13);
    seq_w(VGA_SEQ_MEM_MODE, 0x06);
    out(VGA_PORT_MISC_WRITE, 1, 0xE3);
    crtc_w(0x11, 0x2C);     // unprotect CRTC 00h-07h
    crtc_w(0x06, 0x0D);
    crtc_w(0x07, 0x3E);
    crtc_w(0x10, 0xEA);
    crtc_w(0x11, 0xAC);
    crtc_w(0x12, 0xDF);
    crtc_w(0x14, 0x00);
    crtc_w(0x15, 0xE7);
    crtc_w(0x16, 0x06);
    crtc_w(0x17, 0xE3);
}

/* reset and modes */

TEST_CASE(reset_loads_mode3_registers) {
    // misc, a few SEQ/CRTC/GC/AC values from the mode 3 table, 80x25, mode = TEXT
    fresh();
    TEST_ASSERT_EQ_U32(in(VGA_PORT_MISC_READ, 1), 0x67);
    TEST_ASSERT_EQ_U32(seq_r(VGA_SEQ_MAP_MASK), 0x03);
    TEST_ASSERT_EQ_U32(seq_r(VGA_SEQ_MEM_MODE), 0x02);
    TEST_ASSERT_EQ_U32(crtc_r(VGA_CRTC_HDISP_END), 0x4F);
    TEST_ASSERT_EQ_U32(crtc_r(VGA_CRTC_MAX_SCAN), 0x4F);
    TEST_ASSERT_EQ_U32(crtc_r(VGA_CRTC_VDISP_END), 0x8F);
    TEST_ASSERT_EQ_U32(crtc_r(VGA_CRTC_OFFSET), 0x28);
    TEST_ASSERT_EQ_U32(gc_r(VGA_GC_MODE), 0x10);
    TEST_ASSERT_EQ_U32(gc_r(VGA_GC_MISC), 0x0E);
    TEST_ASSERT_EQ_U32(gc_r(VGA_GC_BIT_MASK), 0xFF);
    TEST_ASSERT_EQ_U32(ac_r(0x20 | VGA_AC_MODE), 0x0C);
    TEST_ASSERT_EQ_U32(vga.text_cols, 80);
    TEST_ASSERT_EQ_U32(vga.text_rows, 25);
    TEST_ASSERT(vga.mode == VGA_MODE_TEXT);
    TEST_ASSERT_EQ_U32(vga.cursor_pos, 0);
    TEST_ASSERT_EQ_U32(vga.start_address, 0);
}
TEST_CASE(reset_loads_ega_palette_into_dac) {
    // EGA64 layout in DAC 00h-3Fh, e.g. entry 14h is brown, 38h is dark grey; pel_mask = FFh
    fresh();
    ASSERT_DAC(0x00, 0x00, 0x00, 0x00);
    ASSERT_DAC(0x07, 0x2A, 0x2A, 0x2A);
    ASSERT_DAC(0x14, 0x2A, 0x15, 0x00);
    ASSERT_DAC(0x38, 0x15, 0x15, 0x15);
    ASSERT_DAC(0x3F, 0x3F, 0x3F, 0x3F);
    TEST_ASSERT_EQ_U32(in(VGA_PORT_DAC_MASK, 1), 0xFF);
}
TEST_CASE(reset_loads_font_into_plane2) {
    // plane 2 holds vga_font_8x16 at a 32-byte stride per glyph
    fresh();
    u8 any = 0;
    for(int r=0; r<VGA_FONT_HEIGHT; r++) {
        TEST_ASSERT_EQ_U32(vga.vram[2]['A' * VGA_FONT_STRIDE + r], vga_font_8x16['A' * VGA_FONT_HEIGHT + r]);
        any |= vga.vram[2]['A' * VGA_FONT_STRIDE + r];
    }
    TEST_ASSERT(any != 0);  // the glyph is not blank
    for(int r=VGA_FONT_HEIGHT; r<VGA_FONT_STRIDE; r++)
        TEST_ASSERT_EQ_U32(vga.vram[2]['A' * VGA_FONT_STRIDE + r], 0x00);
}
TEST_CASE(set_mode_rejects_unknown_mode) {
    // unsupported BIOS mode number: error return, registers unchanged
    fresh();
    wr(0xB8000, 2, 0x1F41);
    u8 misc = vga.misc_output;
    u8 seq[VGA_SEQ_REGS], crtc[VGA_CRTC_REGS], gc[VGA_GC_REGS], ac[VGA_AC_REGS];
    memcpy(seq,  vga.seq,  sizeof(seq));
    memcpy(crtc, vga.crtc, sizeof(crtc));
    memcpy(gc,   vga.gc,   sizeof(gc));
    memcpy(ac,   vga.ac,   sizeof(ac));
    vga.dirty = false;

    TEST_ASSERT(vga_set_mode(&vga, 0x55, true) == -1);
    TEST_ASSERT_EQ_U32(vga.misc_output, misc);
    TEST_ASSERT(memcmp(seq,  vga.seq,  sizeof(seq))  == 0);
    TEST_ASSERT(memcmp(crtc, vga.crtc, sizeof(crtc)) == 0);
    TEST_ASSERT(memcmp(gc,   vga.gc,   sizeof(gc))   == 0);
    TEST_ASSERT(memcmp(ac,   vga.ac,   sizeof(ac))   == 0);
    TEST_ASSERT(vga.mode == VGA_MODE_TEXT);
    TEST_ASSERT_EQ_U32(vga.vram[0][0], 0x41);   // memory not cleared
    TEST_ASSERT(!vga.dirty);
}
TEST_CASE(set_mode_13h_selects_chain4) {
    // chain-4 on, 256-colour shift, A0000h 64K window
    fresh();
    TEST_ASSERT(vga_set_mode(&vga, 0x13, true) == 0);
    TEST_ASSERT_EQ_U32(seq_r(VGA_SEQ_MEM_MODE), 0x0E);
    TEST_ASSERT_EQ_U32(gc_r(VGA_GC_MODE), 0x40);
    TEST_ASSERT_EQ_U32(gc_r(VGA_GC_MISC), 0x05);
    TEST_ASSERT_EQ_U32(in(VGA_PORT_MISC_READ, 1), 0x63);
    TEST_ASSERT(vga.mode == VGA_MODE_CHAIN4);
    // the window moved to A0000h
    wr(0xA0000, 1, 0x55);
    TEST_ASSERT_EQ_U32(rd(0xA0000, 1), 0x55);
    TEST_ASSERT_EQ_U32(rd(0xB8000, 1), 0xFF);
    // 256-colour default palette: 16 CGA colours, grey ramp, hue ramps
    ASSERT_DAC(0x06, 0x2A, 0x15, 0x00);
    ASSERT_DAC(0x14, 0x0E, 0x0E, 0x0E);
    ASSERT_DAC(0x20, 0x00, 0x00, 0x3F);
    ASSERT_DAC(0x21, 0x10, 0x00, 0x3F);
    ASSERT_DAC(0xF8, 0x00, 0x00, 0x00);
}

/* port I/O */

TEST_CASE(io_read8_returns_crtc_data) {
    // 1-byte read of 3D5h after selecting an index (regression: the size-1 loop)
    fresh();
    out(0x3D4, 1, 0x01);
    TEST_ASSERT_EQ_U32(in(0x3D5, 1), 0x4F);
}
TEST_CASE(io_write16_splits_into_index_and_data) {
    // OUT DX,AX on 3D4h writes the index byte, then the data byte
    fresh();
    out(0x3D4, 2, 0x050E);
    TEST_ASSERT_EQ_U32(in(0x3D4, 1), 0x0E);
    TEST_ASSERT_EQ_U32(in(0x3D5, 1), 0x05);
    TEST_ASSERT_EQ_U32(vga.cursor_pos, 0x0500);
}
TEST_CASE(io_read16_returns_index_and_data) {
    // IN AX,DX on 3D4h returns index | data << 8 (regression: missing shift)
    fresh();
    out(0x3D4, 1, 0x09);
    TEST_ASSERT_EQ_U32(in(0x3D4, 2), 0x4F09);
}
TEST_CASE(io_read16_with_high_byte_ff) {
    // GC index 08h (bit mask = FFh) read back as 16 bits on 3CEh
    fresh();
    out(0x3CE, 1, 0x08);
    TEST_ASSERT_EQ_U32(in(0x3CE, 2), 0xFF08);
}
TEST_CASE(io_read32_of_inactive_mono_ports_is_all_ones) {
    // colour mode: 3B4h-3B7h read FFFFFFFFh (regression: UB shift of a high byte)
    fresh();
    TEST_ASSERT_EQ_U32(in(0x3B4, 4), 0xFFFFFFFF);
}
TEST_CASE(misc_write_moves_crtc_to_mono_ports) {
    // clear misc bit 0: CRTC answers on 3B4h/3B5h, 3D4h/3D5h go dead
    fresh();
    out(VGA_PORT_MISC_WRITE, 1, 0x66);
    TEST_ASSERT_EQ_U32(in(VGA_PORT_MISC_READ, 1), 0x66);
    out(0x3B4, 1, 0x01);
    TEST_ASSERT_EQ_U32(in(0x3B5, 1), 0x4F);
    out(0x3D4, 1, 0x09);                        // dropped
    TEST_ASSERT_EQ_U32(in(0x3B4, 1), 0x01);
    TEST_ASSERT_EQ_U32(in(0x3D4, 1), 0xFF);
    TEST_ASSERT_EQ_U32(in(0x3D5, 1), 0xFF);
    // input status 1 moves with it
    TEST_ASSERT_EQ_U32(in(0x3DA, 1), 0xFF);
    TEST_ASSERT_EQ_U32(in(0x3BA, 1), 0x00);
}
TEST_CASE(out_of_range_index_reads_ff) {
    // SEQ/GC/CRTC data reads with an index past the register count
    fresh();
    TEST_ASSERT_EQ_U32(seq_r(VGA_SEQ_REGS), 0xFF);
    TEST_ASSERT_EQ_U32(gc_r(VGA_GC_REGS), 0xFF);
    TEST_ASSERT_EQ_U32(crtc_r(VGA_CRTC_REGS), 0xFF);
    TEST_ASSERT_EQ_U32(ac_r(0x20 | VGA_AC_REGS), 0xFF);
    // a data write at such an index lands nowhere
    out(VGA_PORT_SEQ_DATA, 1, 0xAA);
    TEST_ASSERT_EQ_U32(seq_r(VGA_SEQ_MEM_MODE), 0x02);
}
TEST_CASE(crtc_write_protect_blocks_regs_0_to_7) {
    // CRTC 11h bit 7 set: writes to 00h-06h are ignored
    fresh();
    TEST_ASSERT(crtc_r(VGA_CRTC_VRETRACE_END) & 0x80);  // mode 3 leaves protection on
    crtc_w(0x00, 0xAA);
    crtc_w(0x06, 0xAA);
    TEST_ASSERT_EQ_U32(crtc_r(0x00), 0x5F);
    TEST_ASSERT_EQ_U32(crtc_r(0x06), 0xBF);
    crtc_w(0x0A, 0x0C);                                 // 08h and up are never protected
    TEST_ASSERT_EQ_U32(crtc_r(0x0A), 0x0C);
    crtc_w(VGA_CRTC_VRETRACE_END, 0x0E);                // protection off
    crtc_w(0x00, 0xAA);
    TEST_ASSERT_EQ_U32(crtc_r(0x00), 0xAA);
}
TEST_CASE(crtc_write_protect_lets_reg7_bit4_through) {
    // while protected, CRTC 07h only takes bit 4 (line compare bit 8)
    fresh();
    TEST_ASSERT_EQ_U32(crtc_r(VGA_CRTC_OVERFLOW), 0x1F);
    crtc_w(VGA_CRTC_OVERFLOW, 0x00);
    TEST_ASSERT_EQ_U32(crtc_r(VGA_CRTC_OVERFLOW), 0x0F);
    crtc_w(VGA_CRTC_OVERFLOW, 0xF0);
    TEST_ASSERT_EQ_U32(crtc_r(VGA_CRTC_OVERFLOW), 0x1F);
}
TEST_CASE(crtc_write_updates_cursor_and_start_address) {
    // 0Ch-0Fh writes refresh start_address / cursor_pos and set dirty
    fresh();
    vga.dirty = false;
    crtc_w(VGA_CRTC_CURSOR_HI, 0x01);
    crtc_w(VGA_CRTC_CURSOR_LO, 0x23);
    TEST_ASSERT_EQ_U32(vga.cursor_pos, 0x0123);
    TEST_ASSERT(vga.dirty);
    vga.dirty = false;
    crtc_w(VGA_CRTC_START_HI, 0x00);
    crtc_w(VGA_CRTC_START_LO, 0x50);
    TEST_ASSERT_EQ_U32(vga.start_address, 0x0050);
    TEST_ASSERT(vga.dirty);
}
TEST_CASE(instat1_read_resets_ac_flipflop) {
    // a read of 3DAh between writes makes the next 3C0h write an index again
    fresh();
    out(VGA_PORT_AC_INDEX, 1, 0x10);
    in(VGA_PORT_INSTAT1, 1);
    out(VGA_PORT_AC_INDEX, 1, 0x12);
    TEST_ASSERT_EQ_U32(in(VGA_PORT_AC_INDEX, 1), 0x12);
    TEST_ASSERT_EQ_U32(vga.ac[VGA_AC_MODE], 0x0C);
    // control: without the read, the second byte is data for register 10h
    fresh();
    out(VGA_PORT_AC_INDEX, 1, 0x10);
    out(VGA_PORT_AC_INDEX, 1, 0x12);
    TEST_ASSERT_EQ_U32(vga.ac[VGA_AC_MODE], 0x12);
}
TEST_CASE(ac_index_read_reports_pas_bit) {
    // reading 3C0h returns the index with bit 5 = palette address source
    fresh();
    TEST_ASSERT_EQ_U32(in(VGA_PORT_AC_INDEX, 1), 0x20);
    in(VGA_PORT_INSTAT1, 1);
    out(VGA_PORT_AC_INDEX, 1, 0x32);
    TEST_ASSERT_EQ_U32(in(VGA_PORT_AC_INDEX, 1), 0x32);
    in(VGA_PORT_INSTAT1, 1);
    out(VGA_PORT_AC_INDEX, 1, 0x12);
    TEST_ASSERT_EQ_U32(in(VGA_PORT_AC_INDEX, 1), 0x12);
}
TEST_CASE(ac_palette_locked_while_pas_set) {
    // AC 00h-0Fh ignore writes while PAS = 1, take them while PAS = 0
    fresh();
    ac_w(0x21, 0x3F);
    TEST_ASSERT_EQ_U32(in(VGA_PORT_AC_READ, 1), 0x01);
    ac_w(0x31, 0x05);                           // overscan is not a palette register
    TEST_ASSERT_EQ_U32(in(VGA_PORT_AC_READ, 1), 0x05);
    ac_w(0x01, 0x3F);
    TEST_ASSERT_EQ_U32(in(VGA_PORT_AC_READ, 1), 0x3F);
}
TEST_CASE(dac_write_then_read_round_trips_6bit) {
    // write an RGB triple via 3C8h/3C9h, read it back via 3C7h/3C9h, values masked to 6 bits
    fresh();
    dac_write(0x40, 0xFF, 0x4A, 0x15);
    ASSERT_DAC(0x40, 0x3F, 0x0A, 0x15);
}
TEST_CASE(dac_index_autoincrements_after_triple) {
    // after three data bytes the index moves to the next entry; 3C8h reads it back
    fresh();
    out(VGA_PORT_DAC_WINDEX, 1, 0x10);
    TEST_ASSERT_EQ_U32(in(VGA_PORT_DAC_WINDEX, 1), 0x10);
    out(VGA_PORT_DAC_DATA, 1, 1);
    out(VGA_PORT_DAC_DATA, 1, 2);
    TEST_ASSERT_EQ_U32(in(VGA_PORT_DAC_WINDEX, 1), 0x10);
    out(VGA_PORT_DAC_DATA, 1, 3);
    TEST_ASSERT_EQ_U32(in(VGA_PORT_DAC_WINDEX, 1), 0x11);
    out(VGA_PORT_DAC_DATA, 1, 4);
    out(VGA_PORT_DAC_DATA, 1, 5);
    out(VGA_PORT_DAC_DATA, 1, 6);
    TEST_ASSERT_EQ_U32(in(VGA_PORT_DAC_WINDEX, 1), 0x12);
    // reads auto-increment the same way: 10h then 11h without a new index
    out(VGA_PORT_DAC_RINDEX, 1, 0x10);
    for(u32 want=1; want<=6; want++)
        TEST_ASSERT_EQ_U32(in(VGA_PORT_DAC_DATA, 1), want);
    // the index wraps at 256
    dac_write(0xFF, 1, 2, 3);
    TEST_ASSERT_EQ_U32(in(VGA_PORT_DAC_WINDEX, 1), 0x00);
}
TEST_CASE(dac_state_reports_read_or_write_mode) {
    // 3C7h reads 00b after a 3C8h write, 11b after a 3C7h write
    fresh();
    out(VGA_PORT_DAC_WINDEX, 1, 0x00);
    TEST_ASSERT_EQ_U32(in(VGA_PORT_DAC_STATE, 1), 0x00);
    out(VGA_PORT_DAC_RINDEX, 1, 0x00);
    TEST_ASSERT_EQ_U32(in(VGA_PORT_DAC_STATE, 1), 0x03);
}

/* CPU memory: text (odd/even) */

TEST_CASE(text_write16_splits_char_and_attr_planes) {
    // word at B8000h: char lands in plane 0, attribute in plane 1, same plane offset
    fresh();
    TEST_ASSERT_EQ_U32(rd(0xB800A, 2), 0x0720);     // blank cell after reset
    u8 p2 = vga.vram[2][0x0A], p3 = vga.vram[3][0x0A];
    vga.dirty = false;
    wr(0xB800A, 2, 0x1F41);
    ASSERT_PLANES(0x0A, 0x41, 0x1F, p2, p3);
    TEST_ASSERT_EQ_U32(vga.vram[0][0x0B], 0x00);    // the odd byte did not go to plane 0
    TEST_ASSERT(vga.dirty);
}
TEST_CASE(text_read16_returns_char_and_attr) {
    // read back the word just written (regression: missing shift)
    fresh();
    wr(0xB8000, 2, 0x0741);
    TEST_ASSERT_EQ_U32(rd(0xB8000, 2), 0x0741);
}
TEST_CASE(text_read32_with_high_attr_byte) {
    // dword with attribute 8Fh round-trips, e.g. 8F418F41h (regression: UB shift)
    fresh();
    wr(0xB8000, 4, 0x8F418F41);
    TEST_ASSERT_EQ_U32(rd(0xB8000, 4), 0x8F418F41);
    TEST_ASSERT_EQ_U32(vga.vram[1][0], 0x8F);
    TEST_ASSERT_EQ_U32(vga.vram[1][2], 0x8F);
}
TEST_CASE(text_read16_at_odd_address_crosses_cells) {
    // B8001h reads one cell's attribute and the next cell's character
    fresh();
    wr(0xB8000, 2, 0x1F41);
    wr(0xB8002, 2, 0x2E42);
    TEST_ASSERT_EQ_U32(rd(0xB8001, 2), 0x421F);
}
TEST_CASE(write_outside_active_window_ignored) {
    // mode 3 (B8000h window): A0000h writes are dropped, reads return FFh
    fresh();
    vga.dirty = false;
    wr(0xA0000, 1, 0x55);
    TEST_ASSERT_EQ_U32(vga.vram[0][0], 0x20);
    TEST_ASSERT_EQ_U32(vga.vram[1][0], 0x07);
    TEST_ASSERT(!vga.dirty);
    TEST_ASSERT_EQ_U32(rd(0xA0000, 1), 0xFF);
    TEST_ASSERT_EQ_U32(rd(0xA0000, 4), 0xFFFFFFFF);
    // window edges
    TEST_ASSERT_EQ_U32(rd(0xB7FFF, 1), 0xFF);
    TEST_ASSERT_EQ_U32(rd(0xB8000, 1), 0x20);
    TEST_ASSERT_EQ_U32(rd(0xBFFFF, 1), 0x07);
}
TEST_CASE(ram_enable_off_blocks_access) {
    // misc bit 1 clear: writes ignored, reads FFh
    fresh();
    wr(0xB8000, 2, 0x1F41);
    out(VGA_PORT_MISC_WRITE, 1, 0x65);
    TEST_ASSERT_EQ_U32(rd(0xB8000, 2), 0xFFFF);
    wr(0xB8000, 2, 0x2E42);
    TEST_ASSERT_EQ_U32(vga.vram[0][0], 0x41);
    TEST_ASSERT_EQ_U32(vga.vram[1][0], 0x1F);
    out(VGA_PORT_MISC_WRITE, 1, 0x67);
    TEST_ASSERT_EQ_U32(rd(0xB8000, 2), 0x1F41);
}

/* CPU memory: graphics */

TEST_CASE(chain4_write_selects_plane_by_low_bits) {
    // mode 13h: offset n goes to plane n & 3 at plane offset n & ~3
    fresh_mode(0x13);
    for(u32 n=4; n<8; n++)
        wr(0xA0000 + n, 1, 0x10 + n);
    ASSERT_PLANES(4, 0x14, 0x15, 0x16, 0x17);
    TEST_ASSERT_EQ_U32(rd(0xA0004, 4), 0x17161514);
}
TEST_CASE(modex_map_mask_writes_all_planes) {
    // chain-4 off, map mask 0Fh: one byte write fills all four planes
    fresh_mode(0x13);
    seq_w(VGA_SEQ_MEM_MODE, 0x06);
    seq_w(VGA_SEQ_MAP_MASK, 0x0F);
    wr(0xA0010, 1, 0x2A);
    ASSERT_PLANES(0x10, 0x2A, 0x2A, 0x2A, 0x2A);
    seq_w(VGA_SEQ_MAP_MASK, 0x02);
    wr(0xA0011, 1, 0x33);
    ASSERT_PLANES(0x11, 0x00, 0x33, 0x00, 0x00);
}
TEST_CASE(read_loads_all_four_latches) {
    // any read copies the four plane bytes at that offset into the latches
    fresh_mode(0x12);
    seed(0x20, 0x11, 0x22, 0x33, 0x44);
    TEST_ASSERT_EQ_U32(rd(0xA0020, 1), 0x11);
    TEST_ASSERT_EQ_U32(vga.latches[0], 0x11);
    TEST_ASSERT_EQ_U32(vga.latches[1], 0x22);
    TEST_ASSERT_EQ_U32(vga.latches[2], 0x33);
    TEST_ASSERT_EQ_U32(vga.latches[3], 0x44);
}
TEST_CASE(read_map_select_picks_plane) {
    // read mode 0, planar: GC 04h chooses which plane's byte is returned
    fresh_mode(0x12);
    seed(0x20, 0x11, 0x22, 0x33, 0x44);
    for(u32 p=0; p<VGA_PLANE_COUNT; p++) {
        gc_w(VGA_GC_READ_MAP, (u8)p);
        TEST_ASSERT_EQ_U32(rd(0xA0020, 1), 0x11 * (p + 1));
    }
}
TEST_CASE(read_mode1_color_compare) {
    // colour compare + colour don't care: 1 bits where the pixel matches
    fresh_mode(0x12);
    seed(0x30, 0xF0, 0xCC, 0xAA, 0x00);     // pixel colours left to right: 7 3 5 1 6 2 4 0
    gc_w(VGA_GC_MODE, 0x08);
    gc_w(VGA_GC_COLOR_CMP, 0x05);
    TEST_ASSERT_EQ_U32(rd(0xA0030, 1), 0x20);   // only the third pixel is colour 5
    gc_w(VGA_GC_DONT_CARE, 0x03);               // compare planes 0 and 1 only
    TEST_ASSERT_EQ_U32(rd(0xA0030, 1), 0x30);
    gc_w(VGA_GC_DONT_CARE, 0x00);               // nothing compared: everything matches
    TEST_ASSERT_EQ_U32(rd(0xA0030, 1), 0xFF);
}
TEST_CASE(write_mode0_set_reset) {
    // enable set/reset on some planes: those planes get FFh/00h instead of the CPU byte
    fresh_mode(0x12);
    seed(0x40, 0x00, 0xFF, 0x00, 0x00);
    gc_w(VGA_GC_SET_RESET, 0x01);
    gc_w(VGA_GC_ENABLE_SR, 0x03);
    wr(0xA0040, 1, 0x5A);
    ASSERT_PLANES(0x40, 0xFF, 0x00, 0x5A, 0x5A);
}
TEST_CASE(write_mode0_rotate_and_bit_mask) {
    // rotate count applied first; bit mask keeps latch bits where the mask is 0
    fresh_mode(0x12);
    gc_w(VGA_GC_ROTATE, 0x01);
    wr(0xA0051, 1, 0x01);                       // rotate alone: 01h -> 80h
    ASSERT_PLANES(0x51, 0x80, 0x80, 0x80, 0x80);
    seed(0x50, 0xFF, 0xFF, 0xFF, 0xFF);
    rd(0xA0050, 1);                             // latches = FFh
    gc_w(VGA_GC_BIT_MASK, 0x0F);
    wr(0xA0050, 1, 0x13);                       // 13h ror 1 = 89h; low nibble data, high nibble latch
    ASSERT_PLANES(0x50, 0xF9, 0xF9, 0xF9, 0xF9);
}
TEST_CASE(write_mode0_logic_ops) {
    // AND / OR / XOR against the latches (GC 03h bits 3-4)
    fresh_mode(0x12);
    seed(0x60, 0x0F, 0x0F, 0x0F, 0x0F);
    rd(0xA0060, 1);                             // latches = 0Fh, kept across the writes below
    gc_w(VGA_GC_ROTATE, 0x08);
    wr(0xA0060, 1, 0x3C);
    ASSERT_PLANES(0x60, 0x0C, 0x0C, 0x0C, 0x0C);
    gc_w(VGA_GC_ROTATE, 0x10);
    wr(0xA0060, 1, 0x3C);
    ASSERT_PLANES(0x60, 0x3F, 0x3F, 0x3F, 0x3F);
    gc_w(VGA_GC_ROTATE, 0x18);
    wr(0xA0060, 1, 0x3C);
    ASSERT_PLANES(0x60, 0x33, 0x33, 0x33, 0x33);
}
TEST_CASE(write_mode1_copies_latches) {
    // read source offset, write destination: all planes copied, CPU byte ignored
    fresh_mode(0x12);
    seed(0x70, 0x11, 0x22, 0x33, 0x44);
    gc_w(VGA_GC_MODE, 0x01);
    rd(0xA0070, 1);
    wr(0xA0071, 1, 0xEE);
    ASSERT_PLANES(0x71, 0x11, 0x22, 0x33, 0x44);
}
TEST_CASE(write_mode2_spreads_color_bits) {
    // CPU bits 0-3 become FFh/00h per plane, then logic op and bit mask
    fresh_mode(0x12);
    gc_w(VGA_GC_MODE, 0x02);
    wr(0xA0080, 1, 0xF5);                       // high nibble ignored
    ASSERT_PLANES(0x80, 0xFF, 0x00, 0xFF, 0x00);
    gc_w(VGA_GC_BIT_MASK, 0x80);                // one pixel
    rd(0xA0081, 1);                             // latches = 00h
    wr(0xA0081, 1, 0x0A);
    ASSERT_PLANES(0x81, 0x00, 0x80, 0x00, 0x80);
}
TEST_CASE(write_mode3_masks_with_cpu_byte) {
    // colour from set/reset; rotated CPU byte ANDed into the bit mask
    fresh_mode(0x12);
    seed(0x90, 0xFF, 0xFF, 0xFF, 0xFF);
    rd(0xA0090, 1);                             // latches = FFh
    gc_w(VGA_GC_MODE, 0x03);
    gc_w(VGA_GC_SET_RESET, 0x06);
    gc_w(VGA_GC_BIT_MASK, 0xF0);
    wr(0xA0090, 1, 0x3C);                       // effective mask = F0h & 3Ch = 30h
    ASSERT_PLANES(0x90, 0xCF, 0xFF, 0xFF, 0xCF);
}

/* timing (3DAh) */
/* Mode 3 with core_hz = CORE_HZ: 900 cycles per line, 449 lines per frame, lines 0-399 and
 * columns 0-79 (of 100) visible, vertical retrace on lines 412-413. */

TEST_CASE(tick_sets_vretrace_inside_window) {
    // a cycle count that lands in the vertical retrace lines sets 3DAh bit 3
    fresh();
    vga.core_hz = CORE_HZ;
    TEST_ASSERT_EQ_U32(in(VGA_PORT_INSTAT1, 1), 0x00);
    vga_tick(&vga, 412 * CYC_LINE);
    TEST_ASSERT_EQ_U32(in(VGA_PORT_INSTAT1, 1), 0x09);
    vga_tick(&vga, 413 * CYC_LINE + 450);
    TEST_ASSERT_EQ_U32(in(VGA_PORT_INSTAT1, 1), 0x09);
    vga_tick(&vga, 414 * CYC_LINE);             // retrace over, still vertical blanking
    TEST_ASSERT_EQ_U32(in(VGA_PORT_INSTAT1, 1), 0x01);
}
TEST_CASE(tick_clears_vretrace_mid_frame) {
    // a cycle count in the visible area leaves bit 3 clear
    fresh();
    vga.core_hz = CORE_HZ;
    vga_tick(&vga, 412 * CYC_LINE);
    vga_tick(&vga, CYC_FRAME + 200 * CYC_LINE + 90);    // next frame, line 200, column 10
    TEST_ASSERT_EQ_U32(in(VGA_PORT_INSTAT1, 1), 0x00);
}
TEST_CASE(instat1_bit0_set_in_hblank) {
    // a position past the horizontal display end sets bit 0
    fresh();
    vga.core_hz = CORE_HZ;
    vga_tick(&vga, 200 * CYC_LINE + 810);       // column 90
    TEST_ASSERT_EQ_U32(in(VGA_PORT_INSTAT1, 1), 0x01);
    vga_tick(&vga, 200 * CYC_LINE + 719);       // column 79: last visible
    TEST_ASSERT_EQ_U32(in(VGA_PORT_INSTAT1, 1), 0x00);
    vga_tick(&vga, 200 * CYC_LINE + 720);       // column 80: first blanked
    TEST_ASSERT_EQ_U32(in(VGA_PORT_INSTAT1, 1), 0x01);
}
TEST_CASE(frame_counter_advances_per_frame) {
    // ticking one frame later bumps frame_counter by one
    fresh();
    vga.core_hz = CORE_HZ;
    vga_tick(&vga, 100);
    TEST_ASSERT_EQ_U32(vga.frame_counter, 0);
    vga_tick(&vga, 100 + CYC_FRAME);
    TEST_ASSERT_EQ_U32(vga.frame_counter, 1);
    vga.dirty = false;
    vga_tick(&vga, 2 * (u64)CYC_FRAME);
    TEST_ASSERT_EQ_U32(vga.frame_counter, 2);
    TEST_ASSERT(!vga.dirty);                    // no blink phase change
    vga_tick(&vga, 8 * (u64)CYC_FRAME);
    TEST_ASSERT_EQ_U32(vga.frame_counter, 8);
    TEST_ASSERT(vga.dirty);                     // cursor blink bit flipped
}

/* waiting for the beam (-idle-skip) */
/* With vga.idle set, a guest seen reading 3DAh in a tight loop is reported, with the time its wait can end. */

static u64  beam_clock;     // stands in for the machine's clock
static bool beam_idle;      // and for its "guest is only waiting" flag

/* power-on in mode 3 with the clock at `now` and waits reported to beam_idle */
static void fresh_with_clock(u64 now) {
    fresh();
    vga.core_hz = CORE_HZ;
    beam_clock = now;
    beam_idle  = false;
    vga.clock  = &beam_clock;
    vga.idle   = &beam_idle;
}
TEST_CASE(tick_tells_when_the_status_can_change) {
    fresh();
    vga.core_hz = CORE_HZ;
    // in the visible part of a line: where it ends, column 80
    vga_tick(&vga, 200 * CYC_LINE + 90);
    TEST_ASSERT(vga.status_change == 200 * CYC_LINE + 720);
    vga_tick(&vga, 201 * CYC_LINE);
    TEST_ASSERT(vga.status_change == 201 * CYC_LINE + 720);
    // in the blanked part: where the next line starts
    vga_tick(&vga, 200 * CYC_LINE + 720);
    TEST_ASSERT(vga.status_change == 201 * CYC_LINE);
    vga_tick(&vga, 200 * CYC_LINE + 899);
    TEST_ASSERT(vga.status_change == 201 * CYC_LINE);
    // the last line of a frame leads into the next frame
    vga_tick(&vga, 448 * CYC_LINE + 800);
    TEST_ASSERT(vga.status_change == CYC_FRAME);
}
TEST_CASE(second_read_of_the_same_status_reports_a_wait) {
    fresh_with_clock(200 * CYC_LINE + 90);
    in(VGA_PORT_INSTAT1, 1);
    TEST_ASSERT(!beam_idle);

    // three instructions later, nothing has changed
    beam_clock += 3;
    in(VGA_PORT_INSTAT1, 1);
    TEST_ASSERT(beam_idle);
    TEST_ASSERT(vga.poll_until == 200 * CYC_LINE + 720);
}
TEST_CASE(read_after_real_work_reports_no_wait) {
    fresh_with_clock(200 * CYC_LINE + 90);
    in(VGA_PORT_INSTAT1, 1);

    // too long ago for a loop that only reads the port
    beam_clock += VGA_IDLE_POLL_GAP + 1;
    in(VGA_PORT_INSTAT1, 1);
    TEST_ASSERT(!beam_idle);
    TEST_ASSERT(vga.poll_until == 0);

    // the gap itself is still a wait
    beam_clock += VGA_IDLE_POLL_GAP;
    in(VGA_PORT_INSTAT1, 1);
    TEST_ASSERT(beam_idle);
}
TEST_CASE(read_of_a_changed_status_reports_no_wait) {
    fresh_with_clock(200 * CYC_LINE + 718);     // two cycles before the visible part ends
    TEST_ASSERT_EQ_U32(in(VGA_PORT_INSTAT1, 1), 0x00);

    // the bit the guest waits for has just flipped
    beam_clock += 3;
    TEST_ASSERT_EQ_U32(in(VGA_PORT_INSTAT1, 1), 0x01);
    TEST_ASSERT(!beam_idle);

    // it reads again: now it waits for the next change, the start of line 201
    beam_clock += 3;
    TEST_ASSERT_EQ_U32(in(VGA_PORT_INSTAT1, 1), 0x01);
    TEST_ASSERT(beam_idle);
    TEST_ASSERT(vga.poll_until == 201 * CYC_LINE);
}
TEST_CASE(no_wait_is_reported_without_idle_skip) {
    fresh_with_clock(200 * CYC_LINE + 90);
    vga.idle = NULL;
    in(VGA_PORT_INSTAT1, 1);
    beam_clock += 3;
    in(VGA_PORT_INSTAT1, 1);
    TEST_ASSERT(!beam_idle);
    TEST_ASSERT(vga.poll_until == 0);
}

/* mode decoding and rendering */

TEST_CASE(update_mode_reports_text_80x25) {
    fresh();
    TEST_ASSERT(vga.mode == VGA_MODE_TEXT);
    TEST_ASSERT_EQ_U32(vga.text_cols, 80);
    TEST_ASSERT_EQ_U32(vga.text_rows, 25);
    TEST_ASSERT_EQ_U32(vga.width, 720);
    TEST_ASSERT_EQ_U32(vga.height, 400);
    crtc_w(VGA_CRTC_MAX_SCAN, 0x47);            // 8-line characters: 80x50
    TEST_ASSERT_EQ_U32(vga.text_cols, 80);
    TEST_ASSERT_EQ_U32(vga.text_rows, 50);
}
TEST_CASE(update_mode_reports_chain4_320x200) {
    fresh_mode(0x13);
    TEST_ASSERT(vga.mode == VGA_MODE_CHAIN4);
    TEST_ASSERT_EQ_U32(vga.width, 320);
    TEST_ASSERT_EQ_U32(vga.height, 200);
}
TEST_CASE(update_mode_reports_modex_320x240) {
    // from 13h: chain-4 off, byte mode, 480 lines with a row repeat of 2
    enter_modex();
    TEST_ASSERT(vga.mode == VGA_MODE_MODEX);
    TEST_ASSERT_EQ_U32(vga.width, 320);
    TEST_ASSERT_EQ_U32(vga.height, 240);
}
TEST_CASE(render_text_reports_cells_and_cursor) {
    // cells hold (char, attr) pairs; cursor is the cell index
    u16 cols = 0, rows = 0, cursor = 0;
    fresh();
    put_cell(0, 'A', 0x1F);
    put_cell(805, 'Z', 0x4E);                   // row 10, column 5
    crtc_w(VGA_CRTC_CURSOR_HI, 0x03);
    crtc_w(VGA_CRTC_CURSOR_LO, 0x25);           // 805
    vga_render_text(&vga, cells, &cols, &rows, &cursor);
    TEST_ASSERT_EQ_U32(cols, 80);
    TEST_ASSERT_EQ_U32(rows, 25);
    TEST_ASSERT_EQ_U32(cells[0], 'A');
    TEST_ASSERT_EQ_U32(cells[1], 0x1F);
    TEST_ASSERT_EQ_U32(cells[2], ' ');
    TEST_ASSERT_EQ_U32(cells[3], 0x07);
    TEST_ASSERT_EQ_U32(cells[2 * 805], 'Z');
    TEST_ASSERT_EQ_U32(cells[2 * 805 + 1], 0x4E);
    TEST_ASSERT_EQ_U32(cursor, 805);
}
TEST_CASE(render_text_honours_start_address) {
    // start address = one row: render row 0 shows memory row 1
    u16 cols = 0, rows = 0, cursor = 0;
    fresh();
    put_cell(80, 'X', 0x2F);
    crtc_w(VGA_CRTC_START_HI, 0x00);
    crtc_w(VGA_CRTC_START_LO, 0x50);
    vga_render_text(&vga, cells, &cols, &rows, &cursor);
    TEST_ASSERT_EQ_U32(cells[0], 'X');
    TEST_ASSERT_EQ_U32(cells[1], 0x2F);
    TEST_ASSERT_EQ_U32(cursor, 0xFFFF);         // cursor at cell 0 is above the visible page
    crtc_w(VGA_CRTC_CURSOR_LO, 0x53);           // cell 83 = row 0, column 3 of the visible page
    vga_render_text(&vga, cells, &cols, &rows, &cursor);
    TEST_ASSERT_EQ_U32(cursor, 3);
}
TEST_CASE(render_text_hides_disabled_cursor) {
    // CRTC 0Ah bit 5 set, or cursor off-screen: cursor = FFFFh
    u16 cols = 0, rows = 0, cursor = 0xFFFF;
    fresh();
    vga_render_text(&vga, cells, &cols, &rows, &cursor);
    TEST_ASSERT_EQ_U32(cursor, 0);
    crtc_w(VGA_CRTC_CURSOR_START, 0x2D);        // cursor disable
    vga_render_text(&vga, cells, &cols, &rows, &cursor);
    TEST_ASSERT_EQ_U32(cursor, 0xFFFF);
    crtc_w(VGA_CRTC_CURSOR_START, 0x0D);
    crtc_w(VGA_CRTC_CURSOR_HI, 0x07);
    crtc_w(VGA_CRTC_CURSOR_LO, 0xD0);           // 2000: one past the last cell
    vga_render_text(&vga, cells, &cols, &rows, &cursor);
    TEST_ASSERT_EQ_U32(cursor, 0xFFFF);
}
/* the text dump as a string in buf, false when the host gives no temporary file */
static bool dump_to(char *buf, u32 size) {
    memset(buf, 0, size);
    FILE *f = tmpfile();
    if(!f) return false;
    vga_dump_text(&vga, f);
    rewind(f);
    size_t n = fread(buf, 1, size - 1, f);
    buf[n] = '\0';
    fclose(f);
    return true;
}
TEST_CASE(dump_text_prints_rows) {
    // write a string, dump it, first line matches
    static char buf[16384];
    const char *msg = "HELLO";
    fresh();
    for(u32 i=0; msg[i]; i++)
        put_cell(i, (u8)msg[i], 0x07);
    TEST_ASSERT(dump_to(buf, sizeof(buf)));
    TEST_ASSERT(strncmp(buf, "HELLO\n\n", 7) == 0);    // trailing spaces trimmed, row 1 empty
    u32 newlines = 0;
    for(const char *p = buf; *p; p++)
        if(*p == '\n') newlines++;
    TEST_ASSERT_EQ_U32(newlines, 25);
    TEST_ASSERT_EQ_U32(strlen(buf), 30);
}
TEST_CASE(dump_text_in_graphics_mode_prints_size) {
    static char buf[256];
    fresh_mode(0x13);
    TEST_ASSERT(dump_to(buf, sizeof(buf)));
    TEST_ASSERT(strcmp(buf, "[graphics 320x200]\n") == 0);
}
/* count the pixels of an 'A' cell at (x0, y0) that differ from the font: white on blue, 9 dots wide */
static u32 glyph_mismatches(u32 x0, u32 y0, u32 w) {
    u32 bad = 0;
    for(u32 y=0; y<VGA_FONT_HEIGHT; y++)
        for(u32 x=0; x<9; x++) {
            bool on = x < 8 && (vga_font_8x16['A' * VGA_FONT_HEIGHT + y] & (0x80 >> x));
            if(fb[(y0 + y) * w + x0 + x] != (on ? RGB_WHITE : RGB_BLUE)) bad++;
        }
    return bad;
}
TEST_CASE(render_rgb_text_glyph_uses_palette) {
    // a glyph pixel is the foreground's DAC colour, a blank pixel the background's
    u16 w = 0, h = 0;
    fresh();
    put_cell(1, 'A', 0x1F);                     // row 0, column 1 (cell 0 holds the cursor)
    put_cell(402, 'A', 0x1F);                   // row 5, column 2
    vga_render_rgb(&vga, fb, &w, &h);
    TEST_ASSERT_EQ_U32(w, 720);
    TEST_ASSERT_EQ_U32(h, 400);
    if(w != 720 || h != 400) return;
    TEST_ASSERT_EQ_U32(glyph_mismatches(9, 0, w), 0);
    TEST_ASSERT_EQ_U32(glyph_mismatches(18, 80, w), 0);
    TEST_ASSERT_EQ_U32(fb[0], 0x000000);        // default cell: black background
}
TEST_CASE(render_rgb_13h_pixel) {
    // one pixel written via MMIO shows up at (x, y) as its DAC colour, 6-bit expanded
    u16 w = 0, h = 0;
    fresh_mode(0x13);
    dac_write(0x80, 0x3F, 0x20, 0x01);
    wr(0xA0000 + 100 * 320 + 50, 1, 0x80);
    vga_render_rgb(&vga, fb, &w, &h);
    TEST_ASSERT_EQ_U32(w, 320);
    TEST_ASSERT_EQ_U32(h, 200);
    if(w != 320 || h != 200) return;
    TEST_ASSERT_EQ_U32(fb[100 * 320 + 50], 0xFF8204);
    TEST_ASSERT_EQ_U32(fb[100 * 320 + 49], 0x000000);
    TEST_ASSERT_EQ_U32(fb[100 * 320 + 51], 0x000000);
    out(VGA_PORT_DAC_MASK, 1, 0x0F);            // PEL mask folds index 80h onto entry 00h
    vga_render_rgb(&vga, fb, &w, &h);
    TEST_ASSERT_EQ_U32(fb[100 * 320 + 50], 0x000000);
}
TEST_CASE(render_rgb_line_compare_split_screen) {
    // lines from the line compare value down restart at VRAM offset 0
    u16 w = 0, h = 0;
    fresh_mode(0x13);
    wr(0xA0000, 1, 0x04);                       // (0, 0) red
    wr(0xA0000 + 80 * 320, 1, 0x01);            // (0, 80) blue
    vga_render_rgb(&vga, fb, &w, &h);
    TEST_ASSERT_EQ_U32(w, 320);
    TEST_ASSERT_EQ_U32(h, 200);
    if(w != 320 || h != 200) return;
    TEST_ASSERT_EQ_U32(fb[0], RGB_RED);
    TEST_ASSERT_EQ_U32(fb[80 * 320], RGB_BLUE);

    // line compare = scanline 160 = output row 80 (each row is two scanlines)
    crtc_w(VGA_CRTC_LINE_COMPARE, 0xA0);
    crtc_w(VGA_CRTC_OVERFLOW, 0x0F);            // bit 8 (overflow bit 4) = 0, allowed while protected
    crtc_w(VGA_CRTC_MAX_SCAN, 0x01);            // bit 9 (max scan bit 6) = 0, row repeat stays 2
    vga_render_rgb(&vga, fb, &w, &h);
    TEST_ASSERT_EQ_U32(h, 200);
    TEST_ASSERT_EQ_U32(fb[0], RGB_RED);
    TEST_ASSERT_EQ_U32(fb[79 * 320], 0x000000);
    TEST_ASSERT_EQ_U32(fb[80 * 320], RGB_RED);  // VRAM offset 0 again
    TEST_ASSERT_EQ_U32(fb[81 * 320], 0x000000);
}
TEST_CASE(render_rgb_modex_page_flip) {
    // start address pointing at page 1 shows page 1's pixels
    u16 w = 0, h = 0;
    enter_modex();
    seq_w(VGA_SEQ_MAP_MASK, 0x04);              // pixel x = 6 lives in plane 2, plane offset 1
    wr(0xA0001, 1, 0x01);                       // page 0: blue
    wr(0xA4B01, 1, 0x04);                       // page 1 (240 rows * 80 = 4B00h): red
    vga_render_rgb(&vga, fb, &w, &h);
    TEST_ASSERT_EQ_U32(w, 320);
    TEST_ASSERT_EQ_U32(h, 240);
    if(w != 320 || h != 240) return;
    TEST_ASSERT_EQ_U32(fb[6], RGB_BLUE);
    crtc_w(VGA_CRTC_START_HI, 0x4B);
    crtc_w(VGA_CRTC_START_LO, 0x00);
    vga_render_rgb(&vga, fb, &w, &h);
    TEST_ASSERT_EQ_U32(h, 240);
    TEST_ASSERT_EQ_U32(fb[6], RGB_RED);
}
/* number of non-zero pixels in the first n framebuffer entries */
static u32 lit_pixels(u32 n) {
    u32 lit = 0;
    for(u32 i=0; i<n; i++)
        if(fb[i]) lit++;
    return lit;
}
TEST_CASE(render_rgb_screen_off_is_black) {
    // SEQ 01h bit 5 set: every pixel 0
    u16 w = 0, h = 0;
    fresh();
    put_cell(0, 'A', 0x1F);
    vga_render_rgb(&vga, fb, &w, &h);
    TEST_ASSERT(lit_pixels(720 * 400) > 0);     // baseline: the blue cell is visible

    for(u32 i=0; i<720 * 400; i++) fb[i] = 0xDEADBEEF;
    seq_w(VGA_SEQ_CLOCKING, 0x20);
    vga_render_rgb(&vga, fb, &w, &h);
    TEST_ASSERT_EQ_U32(w, 720);
    TEST_ASSERT_EQ_U32(h, 400);
    TEST_ASSERT_EQ_U32(lit_pixels(720 * 400), 0);

    // palette address source = 0 blanks the screen the same way
    seq_w(VGA_SEQ_CLOCKING, 0x00);
    for(u32 i=0; i<720 * 400; i++) fb[i] = 0xDEADBEEF;
    in(VGA_PORT_INSTAT1, 1);
    out(VGA_PORT_AC_INDEX, 1, 0x00);
    vga_render_rgb(&vga, fb, &w, &h);
    TEST_ASSERT_EQ_U32(lit_pixels(720 * 400), 0);
}

TEST_MAIN_BEGIN("vga")
TEST_RUN(reset_loads_mode3_registers);
TEST_RUN(reset_loads_ega_palette_into_dac);
TEST_RUN(reset_loads_font_into_plane2);
TEST_RUN(set_mode_rejects_unknown_mode);
TEST_RUN(set_mode_13h_selects_chain4);
TEST_RUN(io_read8_returns_crtc_data);
TEST_RUN(io_write16_splits_into_index_and_data);
TEST_RUN(io_read16_returns_index_and_data);
TEST_RUN(io_read16_with_high_byte_ff);
TEST_RUN(io_read32_of_inactive_mono_ports_is_all_ones);
TEST_RUN(misc_write_moves_crtc_to_mono_ports);
TEST_RUN(out_of_range_index_reads_ff);
TEST_RUN(crtc_write_protect_blocks_regs_0_to_7);
TEST_RUN(crtc_write_protect_lets_reg7_bit4_through);
TEST_RUN(crtc_write_updates_cursor_and_start_address);
TEST_RUN(instat1_read_resets_ac_flipflop);
TEST_RUN(ac_index_read_reports_pas_bit);
TEST_RUN(ac_palette_locked_while_pas_set);
TEST_RUN(dac_write_then_read_round_trips_6bit);
TEST_RUN(dac_index_autoincrements_after_triple);
TEST_RUN(dac_state_reports_read_or_write_mode);
TEST_RUN(text_write16_splits_char_and_attr_planes);
TEST_RUN(text_read16_returns_char_and_attr);
TEST_RUN(text_read32_with_high_attr_byte);
TEST_RUN(text_read16_at_odd_address_crosses_cells);
TEST_RUN(write_outside_active_window_ignored);
TEST_RUN(ram_enable_off_blocks_access);
TEST_RUN(chain4_write_selects_plane_by_low_bits);
TEST_RUN(modex_map_mask_writes_all_planes);
TEST_RUN(read_loads_all_four_latches);
TEST_RUN(read_map_select_picks_plane);
TEST_RUN(read_mode1_color_compare);
TEST_RUN(write_mode0_set_reset);
TEST_RUN(write_mode0_rotate_and_bit_mask);
TEST_RUN(write_mode0_logic_ops);
TEST_RUN(write_mode1_copies_latches);
TEST_RUN(write_mode2_spreads_color_bits);
TEST_RUN(write_mode3_masks_with_cpu_byte);
TEST_RUN(tick_sets_vretrace_inside_window);
TEST_RUN(tick_clears_vretrace_mid_frame);
TEST_RUN(instat1_bit0_set_in_hblank);
TEST_RUN(frame_counter_advances_per_frame);
TEST_RUN(tick_tells_when_the_status_can_change);
TEST_RUN(second_read_of_the_same_status_reports_a_wait);
TEST_RUN(read_after_real_work_reports_no_wait);
TEST_RUN(read_of_a_changed_status_reports_no_wait);
TEST_RUN(no_wait_is_reported_without_idle_skip);
TEST_RUN(update_mode_reports_text_80x25);
TEST_RUN(update_mode_reports_chain4_320x200);
TEST_RUN(update_mode_reports_modex_320x240);
TEST_RUN(render_text_reports_cells_and_cursor);
TEST_RUN(render_text_honours_start_address);
TEST_RUN(render_text_hides_disabled_cursor);
TEST_RUN(dump_text_prints_rows);
TEST_RUN(dump_text_in_graphics_mode_prints_size);
TEST_RUN(render_rgb_text_glyph_uses_palette);
TEST_RUN(render_rgb_13h_pixel);
TEST_RUN(render_rgb_line_compare_split_screen);
TEST_RUN(render_rgb_modex_page_flip);
TEST_RUN(render_rgb_screen_off_is_black);
TEST_MAIN_END()
