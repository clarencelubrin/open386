// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Null Display *********************************************
 * @file display_null.c
 * @author Lubrin, Clarence, U.
 * @details Headless front end: no rendering, no input; VGA text can still be dumped.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ui/display.h"
#include "dev/vga.h"
#include "util/log.h"

typedef struct {
    const char *dump_path;  // -vga-dump FILE, NULL when no dump was asked for
    const VGA  *vga;        // the VGA seen by the last render call, dumped at shutdown
} NullState;

/* Start headless: nothing to open, only remember where the VGA text dump goes. Must never fail for lack of a screen. */
static int null_init(Display *d, const Config *cfg) {
    NullState *s = calloc(1, sizeof(*s));   // initialize a null state
    if(!s) return -1;
    s->dump_path = cfg->vga_dump_path;
    d->headless = true;
    d->frames = 0;
    d->priv = s;
    return 0;
}
/* Write the VGA text dump if one was asked for, then free the state. Safe to call twice. */
static void null_shutdown(Display *d) {
    NullState *s = d->priv;
    if(s == NULL) return;

    // Dump only when a path was given
    // The VGA pointer comes from the render calls, shutdown itself is not handed one
    if(s->dump_path != NULL) {
        if(s->vga == NULL)
            LOG(LOG_WARN, LOGC_UI, "vga dump: no frame was rendered, '%s' not written", s->dump_path);
        else {
            FILE *f = fopen(s->dump_path, "w");
            if(f == NULL)
                LOG(LOG_ERROR, LOGC_UI, "vga dump: cannot open '%s': %s", s->dump_path, strerror(errno));
            else {
                vga_dump_text(s->vga, f);   // in a graphics mode it writes "[graphics WxH]" instead
                fclose(f);
            }
        }
    }
    // Free the allocated null state
    free(s);
    d->priv = NULL;     // a second call finds nothing to free
}
/* Text frame: nothing is drawn, the VGA is remembered for the dump. */
static void null_render_text(Display *d, const VGA *vga) {
    NullState *s = d->priv;
    (d->frames)++;

    if(s == NULL) return;
    s->vga = vga;
}
/* Graphics frame: same as text, there is no screen to draw on. */
static void null_render_graphics(Display *d, const VGA *vga) {
    NullState *s = d->priv;
    (d->frames)++;

    if(s == NULL) return;
    s->vga = vga;
}
/* No input source: always asks the machine to keep running. */
static bool null_poll_input(Display *d, KBD8042 *kbd) {
    return true;
}

const DisplayOps display_null_ops = {
    .name = "none",
    .init = null_init,
    .shutdown = null_shutdown,
    .render_text = null_render_text,
    .render_graphics = null_render_graphics,
    .poll_input = null_poll_input,
};
