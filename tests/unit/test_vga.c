/********************************************* VGA Tests *********************************************
 * @file test_vga.c
 * @author Lubrin, Clarence, U.
 * @details VGA tests: register ports, CPU memory paths (odd/even, chain-4, planar write/read modes),
 *          retrace timing, mode decoding and the text/RGB renderers.
 *
 * The card is driven only through its public API: the port and MMIO handlers the machine registers,
 * plus vga_tick / vga_set_mode / vga_render_* / vga_dump_text. No clock pointer is wired, so 3DAh
 * reads use whatever state the last explicit vga_tick() left.
 *
 * Stubs: every case below is a TEST_SKIP placeholder. Replace the skip with the setup and asserts.
 */
#include "test.h"
#include "dev/vga.h"

static VGA vga;     // 256 KiB of VRAM: keep it static, not on the stack

/* Fixture helpers. static inline so the ones you don't use yet don't trip -Werror. */

/* power-on: init + reset into mode 3 */
static inline void fresh(void) {
    vga_init(&vga);
    vga_reset(&vga);
}
/* port access, the way the I/O bus calls the handlers */
static inline void out(u16 port, u8 size, u32 v) {
    vga_io_write(&vga, port, size, v);
}
static inline u32 in(u16 port, u8 size) {
    return vga_io_read(&vga, port, size);
}
/* memory access, the way the MMIO region calls the handlers */
static inline void wr(u32 paddr, u8 size, u32 v) {
    vga_mmio_write(&vga, paddr, size, v);
}
static inline u32 rd(u32 paddr, u8 size) {
    return vga_mmio_read(&vga, paddr, size);
}

/* ---------------------------------------- reset and modes ---------------------------------------- */

TEST_CASE(reset_loads_mode3_registers) {
    /* misc, a few SEQ/CRTC/GC/AC values from the mode 3 table, 80x25, mode = TEXT */
    TEST_SKIP(M1);
}
TEST_CASE(reset_loads_ega_palette_into_dac) {
    /* EGA64 layout in DAC 00h-3Fh, e.g. entry 14h is brown, 38h is dark grey; pel_mask = FFh */
    TEST_SKIP(M5);
}
TEST_CASE(reset_loads_font_into_plane2) {
    /* plane 2 holds vga_font_8x16 at a 32-byte stride per glyph */
    TEST_SKIP(M5);
}
TEST_CASE(set_mode_rejects_unknown_mode) {
    /* unsupported BIOS mode number: error return, registers unchanged */
    TEST_SKIP(M5);
}
TEST_CASE(set_mode_13h_selects_chain4) {
    /* chain-4 on, 256-colour shift, A0000h 64K window */
    TEST_SKIP(M5);
}

/* ---------------------------------------- port I/O ---------------------------------------- */

TEST_CASE(io_read8_returns_crtc_data) {
    /* 1-byte read of 3D5h after selecting an index (regression: the size-1 loop) */
    TEST_SKIP(M1);
}
TEST_CASE(io_write16_splits_into_index_and_data) {
    /* OUT DX,AX on 3D4h writes the index byte, then the data byte */
    TEST_SKIP(M1);
}
TEST_CASE(io_read16_returns_index_and_data) {
    /* IN AX,DX on 3D4h returns index | data << 8 (regression: missing shift) */
    TEST_SKIP(M1);
}
TEST_CASE(io_read16_with_high_byte_ff) {
    /* GC index 08h (bit mask = FFh) read back as 16 bits on 3CEh */
    TEST_SKIP(M1);
}
TEST_CASE(io_read32_of_inactive_mono_ports_is_all_ones) {
    /* colour mode: 3B4h-3B7h read FFFFFFFFh (regression: UB shift of a high byte) */
    TEST_SKIP(M1);
}
TEST_CASE(misc_write_moves_crtc_to_mono_ports) {
    /* clear misc bit 0: CRTC answers on 3B4h/3B5h, 3D4h/3D5h go dead */
    TEST_SKIP(M1);
}
TEST_CASE(out_of_range_index_reads_ff) {
    /* SEQ/GC/CRTC data reads with an index past the register count */
    TEST_SKIP(M1);
}
TEST_CASE(crtc_write_protect_blocks_regs_0_to_7) {
    /* CRTC 11h bit 7 set: writes to 00h-06h are ignored */
    TEST_SKIP(M1);
}
TEST_CASE(crtc_write_protect_lets_reg7_bit4_through) {
    /* while protected, CRTC 07h only takes bit 4 (line compare bit 8) */
    TEST_SKIP(M1);
}
TEST_CASE(crtc_write_updates_cursor_and_start_address) {
    /* 0Ch-0Fh writes refresh start_address / cursor_pos and set dirty */
    TEST_SKIP(M1);
}
TEST_CASE(instat1_read_resets_ac_flipflop) {
    /* a read of 3DAh between writes makes the next 3C0h write an index again */
    TEST_SKIP(M1);
}
TEST_CASE(ac_index_read_reports_pas_bit) {
    /* reading 3C0h returns the index with bit 5 = palette address source */
    TEST_SKIP(M1);
}
TEST_CASE(ac_palette_locked_while_pas_set) {
    /* AC 00h-0Fh ignore writes while PAS = 1, take them while PAS = 0 */
    TEST_SKIP(M1);
}
TEST_CASE(dac_write_then_read_round_trips_6bit) {
    /* write an RGB triple via 3C8h/3C9h, read it back via 3C7h/3C9h, values masked to 6 bits */
    TEST_SKIP(M1);
}
TEST_CASE(dac_index_autoincrements_after_triple) {
    /* after three data bytes the index moves to the next entry; 3C8h reads it back */
    TEST_SKIP(M1);
}
TEST_CASE(dac_state_reports_read_or_write_mode) {
    /* 3C7h reads 00b after a 3C8h write, 11b after a 3C7h write */
    TEST_SKIP(M1);
}

/* ---------------------------------------- CPU memory: text (odd/even) ---------------------------------------- */

TEST_CASE(text_write16_splits_char_and_attr_planes) {
    /* word at B8000h: char lands in plane 0, attribute in plane 1, same plane offset */
    TEST_SKIP(M1);
}
TEST_CASE(text_read16_returns_char_and_attr) {
    /* read back the word just written (regression: missing shift) */
    TEST_SKIP(M1);
}
TEST_CASE(text_read32_with_high_attr_byte) {
    /* dword with attribute 8Fh round-trips, e.g. 8F418F41h (regression: UB shift) */
    TEST_SKIP(M1);
}
TEST_CASE(text_read16_at_odd_address_crosses_cells) {
    /* B8001h reads one cell's attribute and the next cell's character */
    TEST_SKIP(M1);
}
TEST_CASE(write_outside_active_window_ignored) {
    /* mode 3 (B8000h window): A0000h writes are dropped, reads return FFh */
    TEST_SKIP(M1);
}
TEST_CASE(ram_enable_off_blocks_access) {
    /* misc bit 1 clear: writes ignored, reads FFh */
    TEST_SKIP(M1);
}

/* ---------------------------------------- CPU memory: graphics ---------------------------------------- */

TEST_CASE(chain4_write_selects_plane_by_low_bits) {
    /* mode 13h: offset n goes to plane n & 3 at plane offset n & ~3 */
    TEST_SKIP(M5);
}
TEST_CASE(modex_map_mask_writes_all_planes) {
    /* chain-4 off, map mask 0Fh: one byte write fills all four planes */
    TEST_SKIP(M5);
}
TEST_CASE(read_loads_all_four_latches) {
    /* any read copies the four plane bytes at that offset into the latches */
    TEST_SKIP(M5);
}
TEST_CASE(read_map_select_picks_plane) {
    /* read mode 0, planar: GC 04h chooses which plane's byte is returned */
    TEST_SKIP(M5);
}
TEST_CASE(read_mode1_color_compare) {
    /* colour compare + colour don't care: 1 bits where the pixel matches */
    TEST_SKIP(M5);
}
TEST_CASE(write_mode0_set_reset) {
    /* enable set/reset on some planes: those planes get FFh/00h instead of the CPU byte */
    TEST_SKIP(M5);
}
TEST_CASE(write_mode0_rotate_and_bit_mask) {
    /* rotate count applied first; bit mask keeps latch bits where the mask is 0 */
    TEST_SKIP(M5);
}
TEST_CASE(write_mode0_logic_ops) {
    /* AND / OR / XOR against the latches (GC 03h bits 3-4) */
    TEST_SKIP(M5);
}
TEST_CASE(write_mode1_copies_latches) {
    /* read source offset, write destination: all planes copied, CPU byte ignored */
    TEST_SKIP(M5);
}
TEST_CASE(write_mode2_spreads_color_bits) {
    /* CPU bits 0-3 become FFh/00h per plane, then logic op and bit mask */
    TEST_SKIP(M5);
}
TEST_CASE(write_mode3_masks_with_cpu_byte) {
    /* colour from set/reset; rotated CPU byte ANDed into the bit mask */
    TEST_SKIP(M5);
}

/* ---------------------------------------- timing (3DAh) ---------------------------------------- */

TEST_CASE(tick_sets_vretrace_inside_window) {
    /* a cycle count that lands in the vertical retrace lines sets 3DAh bit 3 */
    TEST_SKIP(M1);
}
TEST_CASE(tick_clears_vretrace_mid_frame) {
    /* a cycle count in the visible area leaves bit 3 clear */
    TEST_SKIP(M1);
}
TEST_CASE(instat1_bit0_set_in_hblank) {
    /* a position past the horizontal display end sets bit 0 */
    TEST_SKIP(M1);
}
TEST_CASE(frame_counter_advances_per_frame) {
    /* ticking one frame later bumps frame_counter by one */
    TEST_SKIP(M1);
}

/* ---------------------------------------- mode decoding and rendering ---------------------------------------- */

TEST_CASE(update_mode_reports_text_80x25) {
    TEST_SKIP(M1);
}
TEST_CASE(update_mode_reports_chain4_320x200) {
    TEST_SKIP(M5);
}
TEST_CASE(update_mode_reports_modex_320x240) {
    /* from 13h: chain-4 off, byte mode, 480 lines with a row repeat of 2 */
    TEST_SKIP(M5);
}
TEST_CASE(render_text_reports_cells_and_cursor) {
    /* cells hold (char, attr) pairs; cursor is the cell index */
    TEST_SKIP(M1);
}
TEST_CASE(render_text_honours_start_address) {
    /* start address = one row: render row 0 shows memory row 1 */
    TEST_SKIP(M1);
}
TEST_CASE(render_text_hides_disabled_cursor) {
    /* CRTC 0Ah bit 5 set, or cursor off-screen: cursor = FFFFh */
    TEST_SKIP(M1);
}
TEST_CASE(dump_text_prints_rows) {
    /* write a string, dump into an fmemopen buffer, first line matches */
    TEST_SKIP(M1);
}
TEST_CASE(dump_text_in_graphics_mode_prints_size) {
    TEST_SKIP(M5);
}
TEST_CASE(render_rgb_text_glyph_uses_palette) {
    /* a glyph pixel is the foreground's DAC colour, a blank pixel the background's */
    TEST_SKIP(M5);
}
TEST_CASE(render_rgb_13h_pixel) {
    /* one pixel written via MMIO shows up at (x, y) as its DAC colour, 6-bit expanded */
    TEST_SKIP(M5);
}
TEST_CASE(render_rgb_line_compare_split_screen) {
    /* lines from the line compare value down restart at VRAM offset 0 */
    TEST_SKIP(M5);
}
TEST_CASE(render_rgb_modex_page_flip) {
    /* start address pointing at page 1 shows page 1's pixels */
    TEST_SKIP(M5);
}
TEST_CASE(render_rgb_screen_off_is_black) {
    /* SEQ 01h bit 5 set: every pixel 0 */
    TEST_SKIP(M5);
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
