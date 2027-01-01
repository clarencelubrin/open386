// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Web Display *********************************************
 * @file display_web.c
 * @author Lubrin, Clarence, U.
 * @details Front end of the web build (-Dopen386_WEB_SUPPORT), where the emulator runs in a worker of the
 *          page: frames go to the page's canvas through web/js/library.js, and the keys and mouse motion the
 *          page collects come in through open386_web_key, open386_web_char and open386_web_mouse.
 *          In every other build init fails cleanly.
 */
#include "ui/display.h"
#include "dev/vga.h"
#include "dev/kbd8042.h"
#include "util/log.h"

#ifdef open386_WEB_SUPPORT
#include <stdlib.h>
#include <string.h>
#include <emscripten.h>

#define WEB_EVENT_MAX   256     // input events kept between two frames, later ones are dropped
#define KEY_EXTENDED    0x100   // flag on a key: the make code is sent after an E0h prefix

/* Implemented by the page's worker (web/js/library.js): draw width x height pixels of 4 bytes, R G B A */
extern void open386_web_show_frame(const u32 *pixels, int width, int height);

enum web_event_kind {
    WEB_EVENT_KEY,              // a key of a real keyboard, by its position
    WEB_EVENT_CODES,            // half of a typed character, already as scan code bytes
    WEB_EVENT_MOUSE
};
typedef struct {
    u8   kind;                  // enum web_event_kind
    bool pressed;               // key: pressed or released
    u16  key;                   // key: scan code set 1 make code, with KEY_EXTENDED
    u8   codes[4];              // codes: the bytes to hand to the 8042
    u8   count;                 // codes: how many of them
    s32  dx, dy;                // mouse: motion since the event before, host Y grows downwards
    u8   buttons;               // mouse: bit 0 left, bit 1 right, bit 2 middle
} WebEvent;

typedef struct {
    u16 width, height;          // size of the frame the canvas shows, 0 before the first one
    int shown;                  // which of the two frames below the canvas shows
    u32 frames[2][VGA_RGB_MAX_WIDTH * VGA_RGB_MAX_HEIGHT];
} WebState;

// Input waiting for the next poll
// The page's calls arrive between two frames with no Display at hand, so the queue is the file's own
static WebEvent web_events[WEB_EVENT_MAX];
static u32      web_event_count;

/* Called by the page: a key went down or up. `key` is its scan code set 1 make code, with KEY_EXTENDED. */
EMSCRIPTEN_KEEPALIVE void open386_web_key(int key, int pressed) {
    if(web_event_count >= WEB_EVENT_MAX) return;
    web_events[web_event_count++] = (WebEvent) { .kind = WEB_EVENT_KEY, .key = (u16) key, .pressed = pressed != 0 };
}
/*
 * Called by the page: a character was typed on an on-screen keyboard, which reports what was written and
 * not which key did it. `ch` is its ASCII code, 08h for Backspace and 0Dh or 0Ah for Enter.
 * The key that produces it is pressed and released at once, with Shift around it when it needs one.
 */
EMSCRIPTEN_KEEPALIVE void open386_web_char(int ch) {
    for(int pressed = 1; pressed >= 0; pressed--) {
        if(web_event_count >= WEB_EVENT_MAX) return;
        WebEvent e = { .kind = WEB_EVENT_CODES };
        int n = display_key_to_scancode(ch, pressed != 0, e.codes, sizeof(e.codes));
        if(n <= 0) return;              // nothing on a PC/AT keyboard produces this character
        e.count = (u8) n;
        web_events[web_event_count++] = e;
    }
}
/* Called by the page while it holds the pointer for the guest: motion, or a button that changed. */
EMSCRIPTEN_KEEPALIVE void open386_web_mouse(int dx, int dy, int buttons) {
    // Motion with the same buttons joins the event before it, a fast mouse cannot fill the queue
    if(web_event_count > 0) {
        WebEvent *last = &web_events[web_event_count - 1];
        if(last->kind == WEB_EVENT_MOUSE && last->buttons == (u8) buttons) {
            last->dx += dx;
            last->dy += dy;
            return;
        }
    }
    if(web_event_count >= WEB_EVENT_MAX) return;
    web_events[web_event_count++] = (WebEvent) { .kind = WEB_EVENT_MOUSE, .dx = dx, .dy = dy, .buttons = (u8) buttons };
}

/* helper: draw the current VGA frame on the canvas, used for text and graphics modes alike */
static void present(Display *d, const VGA *vga) {
    WebState *s = d->priv;
    if(!s) return;

    // Ask the VGA for the frame
    // It goes into the buffer the canvas is not showing, so the two can be compared
    u32 *frame = s->frames[!s->shown];
    u16 width = 0, height = 0;
    vga_render_rgb(vga, frame, &width, &height);
    if(width == 0 || height == 0) return;
    u32 count = (u32) width * height;

    // The VGA gives XRGB numbers, a canvas wants the bytes R G B A in that order
    for(u32 i = 0; i < count; i++) {
        u32 p = frame[i];
        frame[i] = 0xFF000000u | ((p & 0xFF) << 16) | (p & 0xFF00) | ((p >> 16) & 0xFF);
    }

    // Nothing changed since the last frame: leave the canvas alone
    // Most frames of a text screen are like this, and drawing is the costly part
    if(width == s->width && height == s->height && memcmp(frame, s->frames[s->shown], count * sizeof(u32)) == 0)
        return;

    // The page stretches the canvas to 4:3 whatever the frame's size is
    open386_web_show_frame(frame, width, height);
    s->shown  = !s->shown;
    s->width  = width;
    s->height = height;
    d->frames++;
}

/* The canvas belongs to the page, so there is only the frame memory to get. */
static int web_init(Display *d, const Config *cfg) {
    // Two full 800x600 frames, too large for the stack
    WebState *s = calloc(1, sizeof(*s));
    if(!s) return -1;
    web_event_count = 0;
    d->priv     = s;
    d->headless = false;
    d->frames   = 0;
    return 0;
}
static void web_shutdown(Display *d) {
    free(d->priv);
    d->priv = NULL;
}
/* Text modes: the VGA renders its own glyphs from plane 2, so this is the same path as graphics. */
static void web_render_text(Display *d, const VGA *vga) {
    present(d, vga);
}
static void web_render_graphics(Display *d, const VGA *vga) {
    present(d, vga);
}
/* Move the input that arrived since the last poll into the 8042. The page has no quit, so always true. */
static bool web_poll_input(Display *d, KBD8042 *kbd) {
    for(u32 i = 0; i < web_event_count; i++) {
        const WebEvent *e = &web_events[i];
        if(e->kind == WEB_EVENT_MOUSE) {
            kbd_mouse_event(kbd, e->dx, e->dy, e->buttons);     // flips Y for PS/2
            continue;
        }
        if(e->kind == WEB_EVENT_CODES) {
            kbd_push_key(kbd, e->codes, e->count);      // the whole sequence or none of it
            continue;
        }
        // A release is the make code with bit 7 set
        // The E0h prefix comes first for both press and release
        u8 bytes[2];
        u8 count = 0;
        if(e->key & KEY_EXTENDED)
            bytes[count++] = 0xE0;
        bytes[count++] = (u8) ((e->key & 0x7F) | (e->pressed ? 0x00 : 0x80));
        kbd_push_key(kbd, bytes, count);
    }
    web_event_count = 0;
    return true;
}

#else /* !open386_WEB_SUPPORT */

/* Not the web build: selecting this front end fails at init so the caller can fall back. */
static int web_init(Display *d, const Config *cfg) {
    LOG(LOG_ERROR, LOGC_UI, "web: this front end exists only in the web build, see `make web`");
    return -1;
}
static void web_shutdown(Display *d) {}
static void web_render_text(Display *d, const VGA *vga) {}
static void web_render_graphics(Display *d, const VGA *vga) {}
static bool web_poll_input(Display *d, KBD8042 *kbd) {
    return true;
}

#endif /* open386_WEB_SUPPORT */

const DisplayOps display_web_ops = {
    .name = "web",
    .init = web_init,
    .shutdown = web_shutdown,
    .render_text = web_render_text,
    .render_graphics = web_render_graphics,
    .poll_input = web_poll_input,
};
