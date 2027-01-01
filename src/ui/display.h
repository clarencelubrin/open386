// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Display *********************************************
 * @file display.h
 * @author Lubrin, Clarence, U.
 * @details Front-end interface: renders the VGA state and feeds host input to the 8042.
 */
#ifndef open386_UI_DISPLAY_H
#define open386_UI_DISPLAY_H

#include "types.h"
#include "util/config.h"

typedef struct vga VGA;
typedef struct kbd8042 KBD8042;
typedef struct display Display;

typedef struct display_ops {
    const char *name;
    int  (*init)(Display *d, const Config *cfg);
    void (*shutdown)(Display *d);
    void (*render_text)(Display *d, const VGA *vga);
    void (*render_graphics)(Display *d, const VGA *vga);
    /* Poll host input, pushing scan codes / mouse events into the controller. Returns false on quit. */
    bool (*poll_input)(Display *d, KBD8042 *kbd);
} DisplayOps;

typedef struct display {
    const DisplayOps *ops;
    void *priv;
    bool headless;
    u32  frames;
    u64  last_render_ns;    // host time of the last frame shown, for pacing
    bool swap_floppy;       // the swap key was pressed, the machine clears it when the next disk is in
} Display;

/* Keys that are not characters, for display_key_to_scancode. Characters are passed as their ASCII code. */
enum display_key {
    DISPLAY_KEY_UP = 0x100,
    DISPLAY_KEY_DOWN,
    DISPLAY_KEY_LEFT,
    DISPLAY_KEY_RIGHT,
    DISPLAY_KEY_HOME,
    DISPLAY_KEY_END,
    DISPLAY_KEY_PAGEUP,
    DISPLAY_KEY_PAGEDOWN,
    DISPLAY_KEY_INSERT,
    DISPLAY_KEY_DELETE,
    DISPLAY_KEY_F1,         // F1..F10 are consecutive
    DISPLAY_KEY_F2,
    DISPLAY_KEY_F3,
    DISPLAY_KEY_F4,
    DISPLAY_KEY_F5,
    DISPLAY_KEY_F6,
    DISPLAY_KEY_F7,
    DISPLAY_KEY_F8,
    DISPLAY_KEY_F9,
    DISPLAY_KEY_F10,
    DISPLAY_KEY_F11,
    DISPLAY_KEY_F12
};

/* A key of scan code set 1 as a front end names it, the make code with DISPLAY_SCAN_EXTENDED for an E0h prefix */
#define DISPLAY_SCAN_EXTENDED   0x100
#define DISPLAY_SCAN_KEYS       0x200

/* Keys the guest believes are down, so a front end can release them when their release will never arrive */
typedef struct held_keys {
    bool down[DISPLAY_SCAN_KEYS];
} HeldKeys;

extern const DisplayOps display_null_ops;  /* headless */
extern const DisplayOps display_term_ops;  /* curses text console */
extern const DisplayOps display_sdl_ops;   /* SDL2 (compile-time optional) */
extern const DisplayOps display_web_ops;   /* canvas of the page (web build only) */

int display_create(Display *d, enum display_kind kind, const Config *cfg);
void display_destroy(Display *d);
void display_render(Display *d, const VGA *vga);     /* at most 60 times per host second */
void display_present(Display *d, const VGA *vga);    /* now, for a host that paces the frames itself */
bool display_poll(Display *d, KBD8042 *kbd);
/* Host key (ASCII code or enum display_key) -> scan code set 1 bytes; returns the count, 0 unknown, -1 too small. */
int display_key_to_scancode(int host_key, bool pressed, u8 *out, size_t out_len);
/* Send the press or release of one key to the controller and remember it. False when the key did not go. */
bool display_send_key(HeldKeys *held, KBD8042 *kbd, u16 key, bool pressed);
/* Send the release of every key that is still down, for a window that lost the keyboard. */
void display_release_held(HeldKeys *held, KBD8042 *kbd);

#endif /* open386_UI_DISPLAY_H */
