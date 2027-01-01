// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Display *********************************************
 * @file display.c
 * @author Lubrin, Clarence, U.
 * @details Display front-end selection, frame pacing and the key translation shared by the front ends.
 *          The machine talks to this layer only: it picks one DisplayOps table (none, term, sdl or web) and
 *          forwards render and input calls to it.
 */
#include <string.h>
#include <time.h>
#include "ui/display.h"
#include "dev/vga.h"
#include "dev/kbd8042.h"
#include "util/log.h"

#define DISPLAY_FRAME_NS    (1000000000ull / 60)    // draw at most 60 frames per host second
#define KEY_LSHIFT          0x2A                    // scan code set 1 make codes of the modifiers
#define KEY_LCTRL           0x1D
#define KEY_BREAK           0x80                    // a release is the make code with bit 7 set
#define KEY_PREFIX          0xE0                    // sent before the keys the enhanced keyboard added

// scan code set 1 -> character, index = make code 00h..39h, 0 = no character
// The same layout the BIOS uses the other way round: here a character is looked up to find its key
static const u8 key_plain[0x3A] = {
    0,   0x1B,'1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', 0x08,0x09,   // 00-0F
    'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', 0x0D,0,   'a', 's',    // 10-1F
    'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'','`', 0,   '\\','z', 'x', 'c', 'v',    // 20-2F
    'b', 'n', 'm', ',', '.', '/', 0,   '*', 0,   ' '                                   // 30-39
};
static const u8 key_shifted[0x3A] = {
    0,   0,   '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', 0,   0,
    'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', 0,   0,   'A', 'S',
    'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~', 0,   '|', 'Z', 'X', 'C', 'V',
    'B', 'N', 'M', '<', '>', '?', 0,   0,   0,   0
};

/* Host time in nanoseconds, from a clock that never jumps */
static u64 host_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64) ts.tv_sec * 1000000000ull + (u64) ts.tv_nsec;
}
/* The ops table for a display kind */
static const DisplayOps *ops_for(enum display_kind kind) {
    switch(kind) {
        case DISPLAY_TERM:  return &display_term_ops;
        case DISPLAY_SDL:   return &display_sdl_ops;
        case DISPLAY_WEB:   return &display_web_ops;
        case DISPLAY_NONE:
        default:            return &display_null_ops;
    }
}

/* Start the chosen front end, falling back to headless when it cannot start. */
int display_create(Display *d, enum display_kind kind, const Config *cfg) {
    if(!d) return -1;
    memset(d, 0, sizeof(*d));

    // Try the front end that was asked for
    // A front end that is not built in, or has no screen to open, fails here
    d->ops = ops_for(kind);
    if(d->ops->init(d, cfg) != 0) {
        if(d->ops == &display_null_ops) {
            d->ops = NULL;
            return -1;
        }
        // Keep the machine usable: the guest still runs, only nothing is shown
        LOG(LOG_WARN, LOGC_UI, "display '%s' failed to start, running headless", d->ops->name);
        memset(d, 0, sizeof(*d));
        d->ops = &display_null_ops;
        if(d->ops->init(d, cfg) != 0) {
            d->ops = NULL;
            return -1;
        }
    }
    d->headless = d->ops == &display_null_ops;
    LOG(LOG_INFO, LOGC_UI, "display: %s", d->ops->name);
    return 0;
}
/* Stop the front end, safe on a display that was never created. */
void display_destroy(Display *d) {
    if(!d || !d->ops) return;
    d->ops->shutdown(d);
    memset(d, 0, sizeof(*d));
}
/* Show the current VGA frame now, whatever the time since the last one. */
void display_present(Display *d, const VGA *vga) {
    if(!d || !d->ops || !vga) return;
    d->last_render_ns = host_now_ns();

    // Text modes and graphics modes have their own entry in the ops table
    // A terminal front end can only do the first, a window can do both
    if(vga->mode == VGA_MODE_TEXT)
        d->ops->render_text(d, vga);
    else
        d->ops->render_graphics(d, vga);
}
/* Show the current VGA frame, at most 60 times per host second. */
void display_render(Display *d, const VGA *vga) {
    if(!d || !d->ops || !vga) return;

    // Frame pacing
    // The machine calls this far more often than a screen can show, and drawing a frame is expensive
    u64 now = host_now_ns();
    if(d->last_render_ns != 0 && now - d->last_render_ns < DISPLAY_FRAME_NS)
        return;
    display_present(d, vga);
}
/* Feed host input to the keyboard controller. False when the user asked to quit. */
bool display_poll(Display *d, KBD8042 *kbd) {
    if(!d || !d->ops || !kbd) return true;
    return d->ops->poll_input(d, kbd);
}
/*
 * Host key -> scan code set 1 bytes for one press or one release.
 * host_key is an ASCII code (what a terminal delivers) or one of enum display_key.
 * Returns the number of bytes written to out, 0 for a key with no translation, -1 if out is too small.
 */
int display_key_to_scancode(int host_key, bool pressed, u8 *out, size_t out_len) {
    u8 make     = 0;        // make code of the key itself
    u8 modifier = 0;        // Shift or Ctrl held around it, 0 for none
    bool prefix = false;    // E0h goes before the make code

    // Keys that are not characters
    // The arrow and editing keys share their codes with the keypad, the E0h prefix tells them apart
    switch(host_key) {
        case DISPLAY_KEY_UP:        make = 0x48; prefix = true; break;
        case DISPLAY_KEY_DOWN:      make = 0x50; prefix = true; break;
        case DISPLAY_KEY_LEFT:      make = 0x4B; prefix = true; break;
        case DISPLAY_KEY_RIGHT:     make = 0x4D; prefix = true; break;
        case DISPLAY_KEY_HOME:      make = 0x47; prefix = true; break;
        case DISPLAY_KEY_END:       make = 0x4F; prefix = true; break;
        case DISPLAY_KEY_PAGEUP:    make = 0x49; prefix = true; break;
        case DISPLAY_KEY_PAGEDOWN:  make = 0x51; prefix = true; break;
        case DISPLAY_KEY_INSERT:    make = 0x52; prefix = true; break;
        case DISPLAY_KEY_DELETE:    make = 0x53; prefix = true; break;
        case DISPLAY_KEY_F11:       make = 0x57; break;
        case DISPLAY_KEY_F12:       make = 0x58; break;
        default:
            if(host_key >= DISPLAY_KEY_F1 && host_key <= DISPLAY_KEY_F10)
                make = (u8) (0x3B + (host_key - DISPLAY_KEY_F1));   // F1-F10 are 3Bh-44h in a row
            break;
    }

    // Characters
    // A terminal sends the character, not the key: work back to the key and the modifier that produce it
    if(make == 0 && host_key > 0 && host_key < 0x80) {
        u8 ch = (u8) host_key;
        if(ch == '\n') ch = 0x0D;       // Enter arrives as line feed on a terminal
        if(ch == 0x7F) ch = 0x08;       // and Backspace as DEL

        // Ctrl+letter arrives as 01h-1Ah, except the four that are keys of their own
        if(ch >= 0x01 && ch <= 0x1A && ch != 0x08 && ch != 0x09 && ch != 0x0D) {
            ch = (u8) ('a' + ch - 1);
            modifier = KEY_LCTRL;
        }
        for(u8 code = 1; code < sizeof(key_plain) && make == 0; code++) {
            if(key_plain[code] == ch)
                make = code;
            else if(key_shifted[code] == ch) {
                make = code;
                modifier = KEY_LSHIFT;
            }
        }
    }
    if(make == 0) return 0;             // nothing on a PC/AT keyboard produces this

    // Emit the bytes
    // Press:   modifier down, then the key.   Release: the key, then modifier up.
    size_t need = 1 + (prefix ? 1 : 0) + (modifier ? 1 : 0);
    if(!out || out_len < need) return -1;
    size_t n = 0;
    if(pressed && modifier)
        out[n++] = modifier;
    if(prefix)
        out[n++] = KEY_PREFIX;
    out[n++] = pressed ? make : (u8) (make | KEY_BREAK);
    if(!pressed && modifier)
        out[n++] = (u8) (modifier | KEY_BREAK);
    return (int) n;
}
/* Send the press or release of one key to the controller and remember it. */
bool display_send_key(HeldKeys *held, KBD8042 *kbd, u16 key, bool pressed) {
    u8 code = key & 0x7F;
    if(!held || !kbd || code == 0 || key >= DISPLAY_SCAN_KEYS) return false;

    // A release is the make code with bit 7 set
    // The E0h prefix comes first for both press and release
    u8 bytes[2];
    u8 count = 0;
    if(key & DISPLAY_SCAN_EXTENDED)
        bytes[count++] = 0xE0;
    bytes[count++] = (u8) (code | (pressed ? 0x00 : 0x80));

    // A key the controller refused never reached the guest, so its state stays as it was
    if(!kbd_push_key(kbd, bytes, count)) return false;
    held->down[key & ~0x80] = pressed;
    return true;
}
/* Send the release of every key that is still down. */
void display_release_held(HeldKeys *held, KBD8042 *kbd) {
    if(!held || !kbd) return;
    for(u16 key=0; key<DISPLAY_SCAN_KEYS; key++)
        if(held->down[key])
            display_send_key(held, kbd, key, false);
}
