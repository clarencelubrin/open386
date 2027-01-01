// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Terminal Display *********************************************
 * @file display_term.c
 * @author Lubrin, Clarence, U.
 * @details Curses terminal front end for VGA text mode: the 80x25 screen drawn in the middle of the host terminal
 *          with its colours and CP437 glyphs, typed characters turned into scan code set 1 for the 8042.
 *          Log messages would scribble over the screen, so the newest one is shown on the status line instead.
 *          Compile-time optional: on when ncursesw is installed (-Dopen386_WITH_CURSES), otherwise init fails cleanly.
 */
#ifdef open386_WITH_CURSES
#define _XOPEN_SOURCE_EXTENDED 1    // asks <curses.h> for the wide-character functions, must come before any include
#endif
#include "ui/display.h"
#include "dev/vga.h"
#include "dev/kbd8042.h"
#include "util/log.h"

#ifdef open386_WITH_CURSES
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <wchar.h>
#include <curses.h>

#define TERM_QUIT_KEY       0x1D    // Ctrl+], Ctrl+C belongs to the guest in raw mode
#define TERM_SWAP_KEY       0x1C    // Ctrl+\, puts the next floppy image in drive A
#define TERM_STATUS_TEXT    "open386 - Ctrl+] quits"
#define TERM_ESC_DELAY_MS   25      // how long curses waits to tell Esc from an arrow-key sequence
#define TERM_KEY_BYTES      8       // room one typed key needs in the 8042 queue, press and release together

typedef struct term_state {
    bool colors;            // terminal can show colour at all
    bool wide_pairs;        // 16 colours and 256 pairs: bright colours are real, not faked with bold
    char log_line[LOG_HOOK_TEXT_MAX + 16];  // newest log message with its level label, for the status line
    u8   cells[VGA_TEXT_MAX_COLS * VGA_TEXT_MAX_ROWS * 2];  // (character, attribute) pairs from vga_render_text
} TermState;

static bool curses_active = false;  // initscr was called and endwin was not, for the exit handler

// VGA colour index -> curses colour number
// VGA orders the bits blue, green, red and curses red, green, blue, so 1 and 4 trade places, as do 3 and 6
static const u8 vga_to_curses[8] = {
    COLOR_BLACK, COLOR_BLUE, COLOR_GREEN, COLOR_CYAN, COLOR_RED, COLOR_MAGENTA, COLOR_YELLOW, COLOR_WHITE
};
// CP437 -> Unicode for the two ranges that are not ASCII, 20h-7Eh map to themselves
// In text mode the codes below 20h are glyphs (faces, card suits, arrows), not control characters
static const u16 cp437_low[0x20] = {
    0x0020, 0x263A, 0x263B, 0x2665, 0x2666, 0x2663, 0x2660, 0x2022, 0x25D8, 0x25CB, 0x25D9, 0x2642, 0x2640, 0x266A, 0x266B, 0x263C,
    0x25BA, 0x25C4, 0x2195, 0x203C, 0x00B6, 0x00A7, 0x25AC, 0x21A8, 0x2191, 0x2193, 0x2192, 0x2190, 0x221F, 0x2194, 0x25B2, 0x25BC
};
static const u16 cp437_high[0x81] = {
    0x2302,                                                                                                         // 7F
    0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7, 0x00EA, 0x00EB, 0x00E8, 0x00EF, 0x00EE, 0x00EC, 0x00C4, 0x00C5, // 80
    0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9, 0x00FF, 0x00D6, 0x00DC, 0x00A2, 0x00A3, 0x00A5, 0x20A7, 0x0192, // 90
    0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA, 0x00BA, 0x00BF, 0x2310, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB, // A0
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556, 0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B, 0x2510, // B0
    0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F, 0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567, // C0
    0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256B, 0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580, // D0
    0x03B1, 0x00DF, 0x0393, 0x03C0, 0x03A3, 0x03C3, 0x00B5, 0x03C4, 0x03A6, 0x0398, 0x03A9, 0x03B4, 0x221E, 0x03C6, 0x03B5, 0x2229, // E0
    0x2261, 0x00B1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00F7, 0x2248, 0x00B0, 0x2219, 0x00B7, 0x221A, 0x207F, 0x00B2, 0x25A0, 0x00A0  // F0
};

/* helper: the Unicode character a CP437 screen code is drawn as */
static wchar_t glyph_of(u8 code) {
    if(code < 0x20) return (wchar_t) cp437_low[code];
    if(code < 0x7F) return (wchar_t) code;
    return (wchar_t) cp437_high[code - 0x7F];
}
/* helper: exit handler, gives the terminal back if the process ends without a shutdown */
static void restore_terminal(void) {
    if(curses_active && !isendwin())
        endwin();
    curses_active = false;
}
/* helper: log hook, keeps the newest message for the status line instead of printing over the screen */
static void keep_log_line(enum log_level level, const char *text, void *ctx) {
    TermState *s = ctx;
    // Once the terminal is given back there is no screen to protect
    if(!curses_active || isendwin()) {
        fprintf(stderr, "[%s] %s\n", log_level_name(level), text);
        return;
    }
    snprintf(s->log_line, sizeof(s->log_line), "[%s] %s", log_level_name(level), text);
}
/* helper: where a block of rows x cols starts so that it sits in the middle of the terminal, 0 when it does not fit */
static void center_of(int rows, int cols, int *out_row, int *out_col) {
    int term_rows, term_cols;
    getmaxyx(stdscr, term_rows, term_cols);
    *out_row = term_rows > rows ? (term_rows - rows) / 2 : 0;
    *out_col = term_cols > cols ? (term_cols - cols) / 2 : 0;
}
/* helper: the status line at (row, col), at most width cells: the quit hint, then the newest log message */
static void draw_status(const TermState *s, int row, int col, int width) {
    int term_rows, term_cols;
    getmaxyx(stdscr, term_rows, term_cols);
    if(row >= term_rows) return;                // no spare row under the guest screen
    if(width > term_cols - col) width = term_cols - col;

    int hint = (int) sizeof(TERM_STATUS_TEXT) - 1;
    attrset(A_REVERSE);
    mvaddnstr(row, col, TERM_STATUS_TEXT, width);
    attrset(A_NORMAL);
    if(s->log_line[0] != '\0' && width > hint + 2)
        mvaddnstr(row, col + hint + 2, s->log_line, width - hint - 2);
}
/* helper: the curses attributes and colour pair that show one VGA attribute byte */
static void attr_of(const TermState *s, u8 attr, bool blink_mode, attr_t *out_attrs, short *out_pair) {
    u8 fg = attr & 0x0F;            // bits 0-3: colour, bit 3 is intensity
    u8 bg = (attr >> 4) & 0x0F;     // bits 4-6: colour, bit 7 is blink or intensity
    attr_t attrs = A_NORMAL;

    // Bit 7 means blink when the attribute controller says so, a bright background otherwise
    if(blink_mode) {
        if(bg & 0x08) attrs |= A_BLINK;
        bg &= 0x07;
    }

    // No colour: only intensity and reverse video can be shown
    if(!s->colors) {
        if(fg & 0x08) attrs |= A_BOLD;
        if((bg & 0x07) != 0 && (fg & 0x07) == 0) attrs |= A_REVERSE;   // dark text on a lit background
        *out_attrs = attrs;
        *out_pair  = 0;
        return;
    }
    // 16 colours: every (foreground, background) has its own pair, numbered from 1
    if(s->wide_pairs) {
        *out_attrs = attrs;
        *out_pair  = (short) (1 + bg * 16 + fg);
        return;
    }
    // 8 colours: bold stands in for a bright foreground, a bright background cannot be shown
    if(fg & 0x08) attrs |= A_BOLD;
    *out_attrs = attrs;
    *out_pair  = (short) (1 + (bg & 0x07) * 8 + (fg & 0x07));
}
/* helper: send one typed key to the keyboard controller, a terminal never reports the release so both go at once */
static void push_key(KBD8042 *kbd, int host_key) {
    u8 bytes[4];
    for(int pressed = 1; pressed >= 0; pressed--) {
        int n = display_key_to_scancode(host_key, pressed != 0, bytes, sizeof(bytes));
        if(n > 0)
            kbd_push_key(kbd, bytes, (u8) n);   // the modifier and the key go together or not at all
    }
}

/* Take over the terminal: raw non-blocking input, colour pairs for the 16 VGA colours. Fails when not on a terminal. */
static int term_init(Display *d, const Config *cfg) {
    // Only start on a real terminal
    // Under a pipe or in CI this fails and display_create falls back to headless
    if(!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        LOG(LOG_ERROR, LOGC_UI, "term: standard input and output must be a terminal");
        return -1;
    }
    TermState *s = calloc(1, sizeof(*s));
    if(!s) return -1;

    // Start curses
    // The locale comes first, without it the wide characters of the CP437 table print as garbage
    setlocale(LC_ALL, "");
    if(initscr() == NULL) {
        LOG(LOG_ERROR, LOGC_UI, "term: curses cannot start on this terminal");
        free(s);
        return -1;
    }
    if(!curses_active)
        atexit(restore_terminal);   // registered once, a second init reuses it
    curses_active = true;

    // Input mode
    raw();                          // keys arrive at once, Ctrl+C and Ctrl+Z go to the guest
    noecho();                       // the guest echoes what is typed, not the terminal
    keypad(stdscr, TRUE);           // arrows and function keys arrive as one KEY_ value
    nodelay(stdscr, TRUE);          // getch returns ERR instead of waiting, the machine loop must not block
    set_escdelay(TERM_ESC_DELAY_MS);
    curs_set(1);

    // Colour pairs
    // Pair 0 is reserved by curses, so pairs are numbered from 1
    if(has_colors()) {
        start_color();
        s->colors     = true;
        s->wide_pairs = COLORS >= 16 && COLOR_PAIRS > 256;
        int count = s->wide_pairs ? 16 : 8;
        for(int bg = 0; bg < count; bg++)
            for(int fg = 0; fg < count; fg++) {
                // colours 8-15 are the bright versions of 0-7 in the same order
                short f = (short) (vga_to_curses[fg & 7] + (fg & 8));
                short b = (short) (vga_to_curses[bg & 7] + (bg & 8));
                init_pair((short) (1 + bg * count + fg), f, b);
            }
    }
    erase();
    refresh();

    // Logs on the terminal would land in the middle of the picture, a redirected stderr is left alone
    if(isatty(STDERR_FILENO))
        log_set_hook(keep_log_line, s);

    d->priv     = s;
    d->headless = false;
    d->frames   = 0;
    return 0;
}
/* Give the terminal back and free the state. Safe to call twice. */
static void term_shutdown(Display *d) {
    TermState *s = d->priv;
    if(s == NULL) return;

    // Without endwin the shell is left with echo off and no line editing
    curs_set(1);                    // a frame may have hidden it
    restore_terminal();
    log_set_hook(NULL, NULL);       // the state it writes to is about to go
    free(s);
    d->priv = NULL;
}
/* Draw the VGA text screen in the middle of the terminal: every cell with its colours, then the hardware cursor. */
static void term_render_text(Display *d, const VGA *vga) {
    TermState *s = d->priv;
    if(s == NULL) return;

    // Ask the VGA for the cells
    // cursor is a cell index, FFFFh when the cursor is off or outside the screen
    u16 cols = 0, rows = 0, cursor = 0xFFFF;
    vga_render_text(vga, s->cells, &cols, &rows, &cursor);

    // Start from a blank terminal every frame, so nothing is left around the guest screen
    // after a resize, a mode change or a stray write. curses still only sends the cells that changed
    erase();

    // The terminal may be smaller than the guest screen, never draw outside it
    // The status line counts as one more row, so the two are centred together
    int term_rows, term_cols, top, left;
    getmaxyx(stdscr, term_rows, term_cols);
    center_of(rows + 1, cols, &top, &left);
    int show_rows = rows < term_rows ? rows : term_rows;
    int show_cols = cols < term_cols ? cols : term_cols;
    bool blink_mode = (vga->ac[VGA_AC_MODE] & 0x08) != 0;   // bit 3: attribute bit 7 blinks

    // Cells
    for(int row = 0; row < show_rows; row++)
        for(int col = 0; col < show_cols; col++) {
            const u8 *cell = &s->cells[2 * (row * cols + col)];
            wchar_t text[2] = { glyph_of(cell[0]), L'\0' };
            attr_t attrs;
            short pair;
            cchar_t out;
            attr_of(s, cell[1], blink_mode, &attrs, &pair);
            setcchar(&out, text, attrs, pair, NULL);
            mvadd_wch(top + row, left + col, &out);         // ERR on the bottom-right cell is expected
        }

    // Status line, under the guest screen and as wide as it
    draw_status(s, top + rows, left, cols);

    // Cursor
    int cur_row = cols ? cursor / cols : 0;
    int cur_col = cols ? cursor % cols : 0;
    if(cursor == 0xFFFF || cur_row >= show_rows || cur_col >= show_cols)
        curs_set(0);                // hidden by the guest, or outside the terminal
    else {
        curs_set(1);
        move(top + cur_row, left + cur_col);
    }
    refresh();
    d->frames++;
}
/* Graphics modes cannot be drawn with characters: show a notice in the middle of the terminal instead. */
static void term_render_graphics(Display *d, const VGA *vga) {
    TermState *s = d->priv;
    if(s == NULL) return;

    char notice[80];
    int len = snprintf(notice, sizeof(notice), "[graphics %ux%u: a terminal shows text modes only, use -display sdl]",
                       vga->width, vga->height);
    int top, left;
    center_of(2, len, &top, &left);

    erase();
    mvaddnstr(top, left, notice, COLS - left);
    draw_status(s, top + 1, left, len);
    curs_set(0);
    refresh();
    d->frames++;
}
/* Drain the typed keys into the 8042 as scan codes. False when the quit key was pressed. */
static bool term_poll_input(Display *d, KBD8042 *kbd) {
    TermState *s = d->priv;
    if(s == NULL) return true;

    // Stop while the 8042 queue still has room for a whole key
    // What is left stays in the terminal's own buffer for the next poll, so a paste is not lost
    while(KBD_QUEUE_SIZE - kbd->kbd_queue.count >= TERM_KEY_BYTES) {
        int key = getch();
        if(key == ERR) break;       // nothing waiting

        switch(key) {
            // Quit
            case TERM_QUIT_KEY:
                return false;

            // Next floppy, not a key for the guest, the machine does the swap
            case TERM_SWAP_KEY:
                d->swap_floppy = true;
                break;

            // Terminal resized: not a key, the next frame reads the new size
            case KEY_RESIZE:
                clearok(stdscr, TRUE);
                break;

            // Keys that are not characters
            // curses has its own numbers for them, display_key_to_scancode wants enum display_key
            case KEY_UP:        push_key(kbd, DISPLAY_KEY_UP);       break;
            case KEY_DOWN:      push_key(kbd, DISPLAY_KEY_DOWN);     break;
            case KEY_LEFT:      push_key(kbd, DISPLAY_KEY_LEFT);     break;
            case KEY_RIGHT:     push_key(kbd, DISPLAY_KEY_RIGHT);    break;
            case KEY_HOME:      push_key(kbd, DISPLAY_KEY_HOME);     break;
            case KEY_END:       push_key(kbd, DISPLAY_KEY_END);      break;
            case KEY_PPAGE:     push_key(kbd, DISPLAY_KEY_PAGEUP);   break;
            case KEY_NPAGE:     push_key(kbd, DISPLAY_KEY_PAGEDOWN); break;
            case KEY_IC:        push_key(kbd, DISPLAY_KEY_INSERT);   break;
            case KEY_DC:        push_key(kbd, DISPLAY_KEY_DELETE);   break;
            case KEY_BACKSPACE: push_key(kbd, 0x08);                 break;
            case KEY_ENTER:     push_key(kbd, '\n');                 break;

            default:
                // F1-F12 are consecutive in both numberings
                if(key >= KEY_F(1) && key <= KEY_F(12))
                    push_key(kbd, DISPLAY_KEY_F1 + (key - KEY_F(1)));
                // Characters go through as they are, anything else has no key on a PC/AT keyboard
                else if(key > 0 && key < 0x80)
                    push_key(kbd, key);
                break;
        }
    }
    return true;
}

#else /* !open386_WITH_CURSES */

/* Built without curses: selecting this front end fails at init so the caller can fall back. */
static int term_init(Display *d, const Config *cfg) {
    LOG(LOG_ERROR, LOGC_UI, "term: this build has no curses front end, install ncursesw and rebuild");
    return -1;
}
static void term_shutdown(Display *d) {
}
static void term_render_text(Display *d, const VGA *vga) {
}
static void term_render_graphics(Display *d, const VGA *vga) {
}
static bool term_poll_input(Display *d, KBD8042 *kbd) {
    return true;
}

#endif /* open386_WITH_CURSES */

const DisplayOps display_term_ops = {
    .name = "term",
    .init = term_init,
    .shutdown = term_shutdown,
    .render_text = term_render_text,
    .render_graphics = term_render_graphics,
    .poll_input = term_poll_input,
};
