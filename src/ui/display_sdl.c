// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* SDL Display *********************************************
 * @file display_sdl.c
 * @author Lubrin, Clarence, U.
 * @details SDL2 front end for text and graphics modes: one window showing the VGA frame, host keys turned
 *          into scan code set 1 for the 8042, and the host mouse as a PS/2 mouse while it is grabbed.
 *          Compile-time optional: built with "make SDL=1" (-Dopen386_WITH_SDL), otherwise init fails cleanly.
 */
#include "ui/display.h"
#include "dev/vga.h"
#include "dev/kbd8042.h"
#include "util/log.h"

#ifdef open386_WITH_SDL
#include <stdlib.h>
#include <SDL.h>
#include "ui/icon.h"

#define SDL_WINDOW_TITLE        "open386"
#define SDL_WINDOW_TITLE_GRAB   "open386 - Ctrl+Alt+G releases the mouse"
#define SDL_WINDOW_WIDTH        720     // text mode 3 is 720x400, shown at 4:3
#define SDL_WINDOW_HEIGHT       540
#define KEY_EXTENDED            DISPLAY_SCAN_EXTENDED   // table flag: the make code is sent after an E0h prefix
#define RECENTRE_TRIES          3       // failed moves to the middle before the host is left alone

typedef struct {
    SDL_Window   *window;
    SDL_Renderer *renderer;
    SDL_Texture  *texture;      // streaming texture, same size as the VGA frame
    u16  tex_width, tex_height; // size the texture was created with
    bool grabbed;               // host mouse is captured and feeds the PS/2 mouse
    u8   buttons;               // bit 0 left, bit 1 right, bit 2 middle
    bool have_last;             // a pointer position has been seen since the grab
    int  last_x, last_y;        // that position, in window pixels
    bool recentred;             // the pointer was just sent to the middle, the next position tells if it went
    u8   recentre_failed;       // times in a row the host left the pointer where it was
    bool watch_bounce;          // the pointer went to the middle, the next position tells if it stays there
    int  before_x, before_y;    // where the pointer was when it was sent to the middle
    bool recentre_off;          // the host puts the pointer back by itself, it is never moved again
    HeldKeys held;              // keys the guest believes are down, released when the window loses focus
    u32  pixels[VGA_RGB_MAX_WIDTH * VGA_RGB_MAX_HEIGHT];    // XRGB frame from vga_render_rgb
} SDLState;

// SDL scan code -> scan code set 1 make code, 0 = key not on a PC/AT keyboard
// SDL scan codes name key positions, not characters, which is what the 8042 expects too
static const u16 scancode_set1[SDL_NUM_SCANCODES] = {
    [SDL_SCANCODE_ESCAPE] = 0x01,
    [SDL_SCANCODE_1] = 0x02, [SDL_SCANCODE_2] = 0x03, [SDL_SCANCODE_3] = 0x04, [SDL_SCANCODE_4] = 0x05,
    [SDL_SCANCODE_5] = 0x06, [SDL_SCANCODE_6] = 0x07, [SDL_SCANCODE_7] = 0x08, [SDL_SCANCODE_8] = 0x09,
    [SDL_SCANCODE_9] = 0x0A, [SDL_SCANCODE_0] = 0x0B,
    [SDL_SCANCODE_MINUS] = 0x0C, [SDL_SCANCODE_EQUALS] = 0x0D,
    [SDL_SCANCODE_BACKSPACE] = 0x0E, [SDL_SCANCODE_TAB] = 0x0F,
    [SDL_SCANCODE_Q] = 0x10, [SDL_SCANCODE_W] = 0x11, [SDL_SCANCODE_E] = 0x12, [SDL_SCANCODE_R] = 0x13,
    [SDL_SCANCODE_T] = 0x14, [SDL_SCANCODE_Y] = 0x15, [SDL_SCANCODE_U] = 0x16, [SDL_SCANCODE_I] = 0x17,
    [SDL_SCANCODE_O] = 0x18, [SDL_SCANCODE_P] = 0x19,
    [SDL_SCANCODE_LEFTBRACKET] = 0x1A, [SDL_SCANCODE_RIGHTBRACKET] = 0x1B,
    [SDL_SCANCODE_RETURN] = 0x1C, [SDL_SCANCODE_LCTRL] = 0x1D,
    [SDL_SCANCODE_A] = 0x1E, [SDL_SCANCODE_S] = 0x1F, [SDL_SCANCODE_D] = 0x20, [SDL_SCANCODE_F] = 0x21,
    [SDL_SCANCODE_G] = 0x22, [SDL_SCANCODE_H] = 0x23, [SDL_SCANCODE_J] = 0x24, [SDL_SCANCODE_K] = 0x25,
    [SDL_SCANCODE_L] = 0x26,
    [SDL_SCANCODE_SEMICOLON] = 0x27, [SDL_SCANCODE_APOSTROPHE] = 0x28, [SDL_SCANCODE_GRAVE] = 0x29,
    [SDL_SCANCODE_LSHIFT] = 0x2A, [SDL_SCANCODE_BACKSLASH] = 0x2B,
    [SDL_SCANCODE_Z] = 0x2C, [SDL_SCANCODE_X] = 0x2D, [SDL_SCANCODE_C] = 0x2E, [SDL_SCANCODE_V] = 0x2F,
    [SDL_SCANCODE_B] = 0x30, [SDL_SCANCODE_N] = 0x31, [SDL_SCANCODE_M] = 0x32,
    [SDL_SCANCODE_COMMA] = 0x33, [SDL_SCANCODE_PERIOD] = 0x34, [SDL_SCANCODE_SLASH] = 0x35,
    [SDL_SCANCODE_RSHIFT] = 0x36, [SDL_SCANCODE_KP_MULTIPLY] = 0x37,
    [SDL_SCANCODE_LALT] = 0x38, [SDL_SCANCODE_SPACE] = 0x39, [SDL_SCANCODE_CAPSLOCK] = 0x3A,
    [SDL_SCANCODE_F1] = 0x3B, [SDL_SCANCODE_F2] = 0x3C, [SDL_SCANCODE_F3] = 0x3D, [SDL_SCANCODE_F4] = 0x3E,
    [SDL_SCANCODE_F5] = 0x3F, [SDL_SCANCODE_F6] = 0x40, [SDL_SCANCODE_F7] = 0x41, [SDL_SCANCODE_F8] = 0x42,
    [SDL_SCANCODE_F9] = 0x43, [SDL_SCANCODE_F10] = 0x44,
    [SDL_SCANCODE_NUMLOCKCLEAR] = 0x45, [SDL_SCANCODE_SCROLLLOCK] = 0x46,
    [SDL_SCANCODE_KP_7] = 0x47, [SDL_SCANCODE_KP_8] = 0x48, [SDL_SCANCODE_KP_9] = 0x49,
    [SDL_SCANCODE_KP_MINUS] = 0x4A,
    [SDL_SCANCODE_KP_4] = 0x4B, [SDL_SCANCODE_KP_5] = 0x4C, [SDL_SCANCODE_KP_6] = 0x4D,
    [SDL_SCANCODE_KP_PLUS] = 0x4E,
    [SDL_SCANCODE_KP_1] = 0x4F, [SDL_SCANCODE_KP_2] = 0x50, [SDL_SCANCODE_KP_3] = 0x51,
    [SDL_SCANCODE_KP_0] = 0x52, [SDL_SCANCODE_KP_PERIOD] = 0x53,
    [SDL_SCANCODE_NONUSBACKSLASH] = 0x56,
    [SDL_SCANCODE_F11] = 0x57, [SDL_SCANCODE_F12] = 0x58,
    // keys added by the enhanced keyboard: same codes as their older twins, behind an E0h prefix
    [SDL_SCANCODE_KP_ENTER]  = KEY_EXTENDED | 0x1C, [SDL_SCANCODE_RCTRL]    = KEY_EXTENDED | 0x1D,
    [SDL_SCANCODE_KP_DIVIDE] = KEY_EXTENDED | 0x35, [SDL_SCANCODE_RALT]     = KEY_EXTENDED | 0x38,
    [SDL_SCANCODE_HOME]      = KEY_EXTENDED | 0x47, [SDL_SCANCODE_UP]       = KEY_EXTENDED | 0x48,
    [SDL_SCANCODE_PAGEUP]    = KEY_EXTENDED | 0x49, [SDL_SCANCODE_LEFT]     = KEY_EXTENDED | 0x4B,
    [SDL_SCANCODE_RIGHT]     = KEY_EXTENDED | 0x4D, [SDL_SCANCODE_END]      = KEY_EXTENDED | 0x4F,
    [SDL_SCANCODE_DOWN]      = KEY_EXTENDED | 0x50, [SDL_SCANCODE_PAGEDOWN] = KEY_EXTENDED | 0x51,
    [SDL_SCANCODE_INSERT]    = KEY_EXTENDED | 0x52, [SDL_SCANCODE_DELETE]   = KEY_EXTENDED | 0x53,
    // Print Screen without its fake shift, which is what the key sends while Shift or Ctrl is held
    [SDL_SCANCODE_PRINTSCREEN] = KEY_EXTENDED | 0x37,
};

// Pause has no release and no table entry, the whole sequence goes out when the key is pressed
static const u8 pause_sequence[6] = { 0xE1, 0x1D, 0x45, 0xE1, 0x9D, 0xC5 };

/* helper: send one host key to the keyboard controller as scan code set 1 */
static void push_key(SDLState *s, KBD8042 *kbd, SDL_Scancode host, bool pressed) {
    if((u32) host >= SDL_NUM_SCANCODES) return;
    u16 entry = scancode_set1[host];
    if(entry == 0) return;                      // no such key on the emulated keyboard

    // The prefix and the code go as one key, and the key is remembered while it is down
    display_send_key(&s->held, kbd, entry, pressed);
}
/* helper: capture or release the host mouse, the title says how to get it back */
static void set_grab(SDLState *s, bool grab) {
    s->grabbed = grab;
    // SDL's relative mode is not used, on hosts whose pointer is a position on the screen it reports
    // motion reversed or measured from the middle of the window. The positions themselves are right everywhere
    SDL_SetWindowGrab(s->window, grab ? SDL_TRUE : SDL_FALSE);      // the pointer stays inside the window
    SDL_ShowCursor(grab ? SDL_DISABLE : SDL_ENABLE);
    SDL_SetWindowTitle(s->window, grab ? SDL_WINDOW_TITLE_GRAB : SDL_WINDOW_TITLE);

    // The first position after a grab is where motion starts from, not a move
    s->have_last = false;
    s->recentred = false;
    s->watch_bounce = false;
    s->recentre_failed = 0;
}
/* helper: turn the pointer's new position into PS/2 motion, and keep the pointer away from the window edges */
static void mouse_moved(SDLState *s, KBD8042 *kbd) {
    // Window pixels, the same size whatever video mode the guest is in
    int x = 0, y = 0, width = 0, height = 0;
    SDL_GetMouseState(&x, &y);
    SDL_GetWindowSize(s->window, &width, &height);
    int mid_x = width / 2, mid_y = height / 2;

    if(!s->have_last) {
        s->last_x = x;
        s->last_y = y;
        s->have_last = true;
        return;
    }

    // After a move to the middle the pointer is either there or still where it was, the host decides
    // Motion is measured from whichever of the two is nearer, so nothing false is sent in either case
    if(s->recentred) {
        s->recentred = false;
        long to_mid  = labs((long) x - mid_x) + labs((long) y - mid_y);
        long to_last = labs((long) x - s->last_x) + labs((long) y - s->last_y);
        if(to_mid < to_last) {
            s->last_x = mid_x;
            s->last_y = mid_y;
            s->recentre_failed = 0;
            s->watch_bounce = true;
        }
        else if(s->recentre_failed < RECENTRE_TRIES)
            s->recentre_failed++;
    }
    // Some hosts show the pointer in the middle once and then put it back where the real one is
    // Taken as motion that jump would repeat with every move to the middle and spin the guest's mouse
    // It is measured from where the pointer was instead, and this host's pointer is left alone from now on
    else if(s->watch_bounce) {
        s->watch_bounce = false;
        long to_mid    = labs((long) x - mid_x) + labs((long) y - mid_y);
        long to_before = labs((long) x - s->before_x) + labs((long) y - s->before_y);
        // Right beside the old place, a real move from the middle does not land there in one step
        if(to_before * 4 < to_mid) {
            s->last_x = s->before_x;
            s->last_y = s->before_y;
            s->recentre_off = true;
        }
    }

    // Host Y grows downwards, kbd_mouse_event flips it for PS/2
    int dx = x - s->last_x, dy = y - s->last_y;
    s->last_x = x;
    s->last_y = y;
    if(dx != 0 || dy != 0)
        kbd_mouse_event(kbd, dx, dy, s->buttons);

    // In the outer quarter of the window the pointer goes back to the middle, so it never reaches an edge
    // A host that ignores this a few times, or undoes it, is not asked again, there the motion stops at the edge
    bool near_edge = x < width / 4 || x >= width - width / 4 || y < height / 4 || y >= height - height / 4;
    if(near_edge && !s->recentre_off && s->recentre_failed < RECENTRE_TRIES) {
        s->before_x = x;
        s->before_y = y;
        SDL_WarpMouseInWindow(s->window, mid_x, mid_y);
        s->recentred = true;
    }
}
/* helper: give the window the open386 mark as its icon, the window just keeps the host default if this fails */
static void set_icon(SDL_Window *window) {
    // The surface only wraps the table, SDL copies the pixels when the icon is set
    // The cast drops const because the surface API takes a writable pointer, nothing writes through it
    SDL_Surface *icon = SDL_CreateRGBSurfaceWithFormatFrom((void *) icon_argb, ICON_SIZE, ICON_SIZE, 32,
                                                           ICON_SIZE * (int) sizeof(u32),
                                                           SDL_PIXELFORMAT_ARGB8888);
    if(!icon) {
        LOG(LOG_WARN, LOGC_UI, "sdl: cannot build the window icon: %s", SDL_GetError());
        return;
    }
    SDL_SetWindowIcon(window, icon);
    SDL_FreeSurface(icon);
}
/* helper: draw the current VGA frame into the window, used for text and graphics modes alike */
static void present(Display *d, const VGA *vga) {
    SDLState *s = d->priv;
    if(!s) return;

    // Ask the VGA for the frame
    // vga_render_rgb draws every mode from the registers, text glyphs and cursor included
    u16 width = 0, height = 0;
    vga_render_rgb(vga, s->pixels, &width, &height);
    if(width == 0 || height == 0) return;

    // The guest changed resolution: the texture must match the frame
    // Every PC mode is meant for a 4:3 screen, so 320x200 and 720x400 are stretched to that shape
    if(!s->texture || width != s->tex_width || height != s->tex_height) {
        if(s->texture)
            SDL_DestroyTexture(s->texture);
        s->texture = SDL_CreateTexture(s->renderer, SDL_PIXELFORMAT_RGB888,     // 32-bit XRGB
                                       SDL_TEXTUREACCESS_STREAMING, width, height);
        if(!s->texture) {
            LOG(LOG_ERROR, LOGC_UI, "sdl: cannot create a %ux%u texture: %s", width, height, SDL_GetError());
            return;
        }
        s->tex_width  = width;
        s->tex_height = height;
        SDL_RenderSetLogicalSize(s->renderer, width, width * 3 / 4);
    }

    // Upload and show
    // The pitch is in bytes, one row of the frame is width pixels of 4 bytes
    SDL_UpdateTexture(s->texture, NULL, s->pixels, width * (int) sizeof(u32));
    SDL_RenderClear(s->renderer);                                   // black bars when the window is not 4:3
    SDL_RenderCopy(s->renderer, s->texture, NULL, NULL);            // stretched over the logical area
    SDL_RenderPresent(s->renderer);
    d->frames++;
}

/* Open the window: SDL video, a resizable 4:3 window and a renderer to draw the VGA frame with. */
static int sdl_init(Display *d, const Config *cfg) {
    // The state holds a full 800x600 frame, too large for the stack
    SDLState *s = calloc(1, sizeof(*s));
    if(!s) return -1;

    if(SDL_Init(SDL_INIT_VIDEO) != 0) {
        LOG(LOG_ERROR, LOGC_UI, "sdl: SDL_Init failed: %s", SDL_GetError());
        free(s);
        return -1;
    }
    // Scale with nearest neighbour so text and pixel art stay sharp
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");

    s->window = SDL_CreateWindow(SDL_WINDOW_TITLE, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                 SDL_WINDOW_WIDTH, SDL_WINDOW_HEIGHT, SDL_WINDOW_RESIZABLE);
    // No vsync: presenting must never block the emulation loop
    if(s->window)
        s->renderer = SDL_CreateRenderer(s->window, -1, 0);
    if(!s->window || !s->renderer) {
        LOG(LOG_ERROR, LOGC_UI, "sdl: cannot open the window: %s", SDL_GetError());
        if(s->window)
            SDL_DestroyWindow(s->window);
        SDL_Quit();
        free(s);
        return -1;
    }
    SDL_SetRenderDrawColor(s->renderer, 0, 0, 0, 255);
    set_icon(s->window);

    // The texture is created by the first frame, when the VGA resolution is known
    d->priv     = s;
    d->headless = false;
    d->frames   = 0;
    return 0;
}
/* Close the window and give everything back, safe to call after a failed init. */
static void sdl_shutdown(Display *d) {
    SDLState *s = d->priv;
    if(!s) return;

    if(s->grabbed)
        set_grab(s, false);                     // never leave the host pointer captured
    if(s->texture)
        SDL_DestroyTexture(s->texture);
    SDL_DestroyRenderer(s->renderer);
    SDL_DestroyWindow(s->window);
    SDL_Quit();
    free(s);
    d->priv = NULL;
}
/* Text modes: the VGA renders its own glyphs from plane 2, so this is the same path as graphics. */
static void sdl_render_text(Display *d, const VGA *vga) {
    present(d, vga);
}
/* Graphics modes: planar, chain-4 and CGA frames come out of the VGA as XRGB pixels. */
static void sdl_render_graphics(Display *d, const VGA *vga) {
    present(d, vga);
}
/* Drain the host event queue into the 8042: keys as scan codes, mouse as PS/2 motion. False on quit. */
static bool sdl_poll_input(Display *d, KBD8042 *kbd) {
    SDLState *s = d->priv;
    if(!s) return true;

    SDL_Event e;
    bool moved = false;         // the pointer moved while grabbed, handled once after the queue is empty
    while(SDL_PollEvent(&e)) {
        switch(e.type) {
            // Window closed
            case SDL_QUIT:
                return false;

            // Key pressed or released
            // Host auto-repeat arrives as more key-down events, the same as typematic make codes
            case SDL_KEYDOWN:
            case SDL_KEYUP: {
                bool pressed = e.type == SDL_KEYDOWN;
                SDL_Scancode host = e.key.keysym.scancode;
                // Ctrl+Alt+G toggles the mouse grab and is not seen by the guest
                // Its release still goes through, a break code without a make code is harmless
                bool ctrl_alt = (e.key.keysym.mod & KMOD_CTRL) && (e.key.keysym.mod & KMOD_ALT);
                if(pressed && host == SDL_SCANCODE_G && ctrl_alt) {
                    if(!e.key.repeat)
                        set_grab(s, !s->grabbed);
                    break;
                }
                // Ctrl+Alt+F puts the next floppy image in drive A, the machine does the swap
                if(pressed && host == SDL_SCANCODE_F && ctrl_alt) {
                    if(!e.key.repeat)
                        d->swap_floppy = true;
                    break;
                }
                // Pause sends everything on the press and nothing on the release or while held
                if(host == SDL_SCANCODE_PAUSE) {
                    if(pressed && !e.key.repeat)
                        kbd_push_key(kbd, pause_sequence, sizeof(pause_sequence));
                    break;
                }
                push_key(s, kbd, host, pressed);
                break;
            }

            // Mouse moved
            // Only while grabbed, otherwise the pointer just crossing the window would move the guest's
            // However many events are waiting they make one move, measured after the loop
            case SDL_MOUSEMOTION:
                if(s->grabbed)
                    moved = true;
                break;

            // Mouse button pressed or released
            // The first click into the window grabs the mouse and is not sent to the guest
            case SDL_MOUSEBUTTONDOWN:
            case SDL_MOUSEBUTTONUP: {
                bool down = e.type == SDL_MOUSEBUTTONDOWN;
                if(!s->grabbed) {
                    if(down)
                        set_grab(s, true);
                    break;
                }
                u8 bit = 0;
                switch(e.button.button) {
                    case SDL_BUTTON_LEFT:   bit = 0x01; break;
                    case SDL_BUTTON_RIGHT:  bit = 0x02; break;
                    case SDL_BUTTON_MIDDLE: bit = 0x04; break;
                    default: break;
                }
                if(down) s->buttons |= bit;
                else     s->buttons &= (u8) ~bit;
                kbd_mouse_event(kbd, 0, 0, s->buttons);             // a button change with no motion
                break;
            }

            // Window lost focus
            // Release the held keys and buttons for the guest, their release will never arrive here
            case SDL_WINDOWEVENT:
                if(e.window.event != SDL_WINDOWEVENT_FOCUS_LOST) break;
                display_release_held(&s->held, kbd);
                if(s->grabbed) {
                    set_grab(s, false);     // give the pointer back
                    s->buttons = 0;
                    kbd_mouse_event(kbd, 0, 0, 0);
                }
                break;

            default:
                break;
        }
    }
    // A grab that was dropped inside the loop takes its pending motion with it
    if(moved && s->grabbed)
        mouse_moved(s, kbd);
    return true;
}

#else /* !open386_WITH_SDL */

/* Built without SDL2: selecting this front end fails at init so the caller can fall back. */
static int sdl_init(Display *d, const Config *cfg) {
    LOG(LOG_ERROR, LOGC_UI, "sdl: this build has no SDL2 front end, rebuild with `make SDL=1`");
    return -1;
}
static void sdl_shutdown(Display *d) {}
static void sdl_render_text(Display *d, const VGA *vga) {}
static void sdl_render_graphics(Display *d, const VGA *vga) {}
static bool sdl_poll_input(Display *d, KBD8042 *kbd) {
    return true;
}

#endif /* open386_WITH_SDL */

const DisplayOps display_sdl_ops = {
    .name = "sdl",
    .init = sdl_init,
    .shutdown = sdl_shutdown,
    .render_text = sdl_render_text,
    .render_graphics = sdl_render_graphics,
    .poll_input = sdl_poll_input,
};
