// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Entry Point *********************************************
 * @file main.c
 * @author Lubrin, Clarence, U.
 * @details Entry point. Parses the configuration, builds the machine, runs it.
 *          Target command line: open386 -fda ics-os/ics-os/ics-os-demo-floppy.img -m 64
 *          Built for the browser (`make web`, -Dopen386_WEB_SUPPORT) the page calls main once a disk image
 *          is in place, and the browser then drives the machine one frame at a time.
 */
#include <stdio.h>
#include <stdlib.h>
#include "util/config.h"
#include "util/log.h"
#include "machine/machine.h"

#ifdef open386_WEB_SUPPORT
#include <emscripten.h>

#define WEB_MAX_OWED_NS     50000000ull     // most guest time the machine may be behind, 50 ms. More is dropped.
// Host time one slice may spend running the guest before it gives the worker's event loop a turn.
// The emulator has the worker thread to itself, so a guest that needs all of it gets slice after slice
// with nothing in between but the page's messages (keys, mouse, a new disk) and, 60 times a second, a frame.
#define WEB_SLICE_MS        8.0
#define WEB_CHUNK_CYCLES    5000u           // guest cycles between two looks at the host clock, under 1 ms of work
#define WEB_MAX_MHZ         10000           // the same limit -mhz has

/* Implemented by the page (web/js/library.js) */
extern void open386_web_started(void);              // the machine is built and about to run
extern void open386_web_stopped(int exit_code);     // the machine stopped, until the page restarts it
extern void open386_web_run(void);                  // start calling open386_web_slice and open386_web_frame

static Machine *web_machine;        // the one machine of this page
static bool     web_looping;        // the worker is calling open386_web_slice, false once the machine has stopped
static double   web_last_ms;        // browser time of the previous slice
static u64      web_owed;           // guest cycles the slices before this one did not get to

/*
 * Called by the worker, again and again: run the guest for the time that passed since the last call.
 * Returns 1 when the guest is behind and wants the next slice at once, 0 when it has caught up and the
 * next slice can wait for the next frame, -1 when the machine has stopped.
 */
EMSCRIPTEN_KEEPALIVE int open386_web_slice(void) {
    Machine *m = web_machine;
    if(!m || !web_looping) return -1;

    // Guest time follows host time, so the guest runs at -mhz however the slices fall
    // What one slice does not get to is owed to the next, up to a limit. A host too slow for -mhz stays at
    // that limit and the guest runs slower than real time, but the page keeps its input and its frames.
    // A hidden tab gets no slices at all, and the same limit keeps it from replaying those minutes later.
    double now_ms = emscripten_get_now();
    u64 elapsed_ns = (now_ms > web_last_ms) ? (u64) ((now_ms - web_last_ms) * 1000000.0) : 0;
    web_last_ms = now_ms;
    if(elapsed_ns > WEB_MAX_OWED_NS)
        elapsed_ns = WEB_MAX_OWED_NS;
    u64 most = machine_cycles_from_ns(m, WEB_MAX_OWED_NS);
    u64 cycles = web_owed + machine_cycles_from_ns(m, elapsed_ns);
    if(cycles > most)
        cycles = most;

    // Run in small pieces and watch the host clock
    double stop_ms = now_ms + WEB_SLICE_MS;
    bool alive = true;
    machine_frame_begin(m);
    while(alive && cycles > 0) {
        u64 chunk = (cycles < WEB_CHUNK_CYCLES) ? cycles : WEB_CHUNK_CYCLES;
        alive = machine_run_cycles(m, chunk);
        cycles -= chunk;
        if(emscripten_get_now() >= stop_ms)
            break;
    }
    web_owed = cycles;
    if(alive) return cycles > 0 ? 1 : 0;

    // Stopped
    // The machine is left as it is instead of destroyed: closing the display would blank the canvas, and
    // the last frame is what tells the user why the guest stopped. The page restarts this same machine.
    // The disk image needs no closing either, every guest write has already reached the file.
    web_looping = false;
    machine_frame_end(m);
    open386_web_stopped(m->exit_code);
    return -1;
}
/* Called by the worker before each repaint of the page: draw what the guest shows now. */
EMSCRIPTEN_KEEPALIVE void open386_web_frame(void) {
    if(web_machine && web_looping) machine_frame_end(web_machine);
}
/* Have the worker call the two functions above from now on */
static void web_start_loop(void) {
    web_last_ms = emscripten_get_now();
    web_owed = 0;
    web_looping = true;
    machine_start(web_machine);
    open386_web_run();
}
/* Power-on reset of the page's machine, which then runs again even when it had stopped. */
static void web_restart(void) {
    Machine *m = web_machine;
    // Called by the page between two slices, so no instruction is cut in half
    machine_reset(m);
    m->shutdown_requested = false;
    m->exit_code = MACHINE_EXIT_OK;
    web_owed = 0;               // the time the machine was behind is gone with what it was running
    if(web_looping) machine_start(m);
    else            web_start_loop();
}
/*
 * Called by the page: put another disk image in drive A, the way a disk is changed by hand. Returns 0 when
 * it is in. The machine keeps running, so a guest that asked for its next disk finds it there.
 */
EMSCRIPTEN_KEEPALIVE int open386_web_mount(const char *path) {
    Machine *m = web_machine;
    if(!m) return -1;
    // The drive is left empty when the image is refused, the page then puts the previous one back
    return machine_attach_floppy(m, 0, path) == 0 ? 0 : -1;
}
/* Called by the page: take the disk out of drive A. The machine keeps running. */
EMSCRIPTEN_KEEPALIVE void open386_web_eject(void) {
    if(web_machine) fdc_detach_image(&web_machine->fdc, 0);
}
/*
 * Called by the page: attach a hard disk image, or take the hard disk away with an empty path.
 * Returns 0 when that is done. The BIOS only looks for a hard disk while it starts, so with `restart`
 * the machine is then reset, also when it had stopped. Without it the page is putting back the image
 * a refused one has just replaced, and the guest must not notice.
 */
EMSCRIPTEN_KEEPALIVE int open386_web_hard_disk(const char *path, int restart) {
    Machine *m = web_machine;
    if(!m) return -1;
    if(path == NULL || path[0] == '\0') hd_detach(&m->hd);
    else if(hd_attach(&m->hd, path) != 0) return -1;     // no hard disk is attached now
    if(restart) web_restart();
    return 0;
}
/*
 * Called by the page: choose the drive the BIOS tries first, the -boot of a machine that is already built.
 * The other drive stays the fallback. Returns 0 when it is set, the machine restarts to boot in that order.
 */
EMSCRIPTEN_KEEPALIVE int open386_web_set_boot(int floppy_first) {
    Machine *m = web_machine;
    if(!m) return -1;
    m->cfg.boot_from_floppy = floppy_first != 0;
    m->bios.boot_order[0] = floppy_first ? 0x00 : 0x80;
    m->bios.boot_order[1] = floppy_first ? 0x80 : 0x00;
    web_restart();
    return 0;
}
/*
 * Called by the page: change the virtual core clock, the -mhz of a machine that is already built.
 * Returns 0 when it is set. The machine restarts from its boot drive, also when it had stopped.
 */
EMSCRIPTEN_KEEPALIVE int open386_web_set_mhz(int mhz) {
    Machine *m = web_machine;
    if(!m || mhz < 1 || mhz > WEB_MAX_MHZ) return -1;
    machine_set_core_mhz(m, (u32) mhz);
    web_restart();
    return 0;
}
/* Called by the page: the reset button. Returns 0 when the machine starts again, also when it had stopped. */
EMSCRIPTEN_KEEPALIVE int open386_web_restart(void) {
    if(!web_machine) return -1;
    web_restart();
    return 0;
}
#endif /* open386_WEB_SUPPORT */

int main(int argc, char **argv) {
    Config cfg;
    config_set_defaults(&cfg);
    if (config_parse_args(&cfg, argc, argv) != 0 || config_validate(&cfg) != 0) {
        config_print_usage(argv[0]);
        return EXIT_FAILURE;
    }
#ifdef open386_WEB_SUPPORT
    // The page always passes -boot, as the drive to try first. Its other drive stays the fallback
    cfg.boot_fallback = true;
#endif
    Machine *m = calloc(1, sizeof(*m));
    if(m == NULL) {
        return EXIT_FAILURE;
    }
    if (machine_create(m, &cfg)) {
        free(m);
        return EXIT_FAILURE;
    }
    machine_reset(m);
#ifdef open386_WEB_SUPPORT
    // A browser owns the loop and calls back, so machine_run would never return.
    // Such a host calls machine_start once, then machine_frame_begin and machine_run_cycles for every
    // piece of guest time it has room for, and machine_frame_end when it is time to draw
    web_machine = m;
    // The page can put a disk in drive A at any time, so the drive is fitted even when it starts empty
    cmos_set_floppy_types(&m->cmos, 4, 0);
    open386_web_started();
    web_start_loop();
    return EXIT_SUCCESS;        // the runtime stays up, the worker's event loop does the calling from here
#else
    int rc = machine_run(m);
    machine_destroy(m);
    free(m);
    return rc;
#endif
}
