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

#define WEB_MAX_FRAME_NS    50000000ull     // most guest time one frame may ask for, 50 ms
// Host time one frame may spend running the guest, out of 16.7 at 60 Hz
// The emulator has a worker thread to itself, so no page waits on this. The rest of the frame is for
// drawing it (about 3 ms for a full text screen) and for taking the page's messages: keys, mouse, a new disk.
#define WEB_WORK_MS         12.0
#define WEB_CHUNK_CYCLES    5000u           // guest cycles between two looks at the host clock, under 1 ms of work
#define WEB_MAX_MHZ         10000           // the same limit -mhz has

/* Implemented by the page (web/js/library.js) */
extern void open386_web_started(void);              // the machine is built and about to run
extern void open386_web_stopped(int exit_code);     // the machine stopped, until the page restarts it

static Machine *web_machine;        // the one machine of this page
static bool     web_looping;        // the browser is calling web_frame, false once the machine has stopped
static double   web_last_ms;        // browser time of the previous frame

/* Called by the browser before each repaint: run the guest for the time that passed since the last call. */
static void web_frame(void) {
    Machine *m = web_machine;
    if(!m || !web_looping) return;

    // Guest time follows host time, so the guest runs at -mhz whatever the refresh rate of the screen
    // A hidden tab gets no frames at all, the cap keeps it from replaying those minutes when it comes back
    double now_ms = emscripten_get_now();
    u64 elapsed_ns = (now_ms > web_last_ms) ? (u64) ((now_ms - web_last_ms) * 1000000.0) : 0;
    web_last_ms = now_ms;
    if(elapsed_ns > WEB_MAX_FRAME_NS)
        elapsed_ns = WEB_MAX_FRAME_NS;
    u64 cycles = machine_cycles_from_ns(m, elapsed_ns);

    // Run in small pieces and watch the host clock
    // A host too slow for -mhz stops early: the guest then runs slower than real time, but the page
    // keeps its frame rate and its input. Without this each late frame would ask for more work than the last.
    double stop_ms = now_ms + WEB_WORK_MS;
    bool alive = true;
    machine_frame_begin(m);
    while(alive && cycles > 0) {
        u64 chunk = (cycles < WEB_CHUNK_CYCLES) ? cycles : WEB_CHUNK_CYCLES;
        alive = machine_run_cycles(m, chunk);
        cycles -= chunk;
        if(emscripten_get_now() >= stop_ms)
            break;
    }
    machine_frame_end(m);
    if(alive) return;

    // Stopped
    // The machine is left as it is instead of destroyed: closing the display would blank the canvas, and
    // the last frame is what tells the user why the guest stopped. The page restarts this same machine.
    // The disk image needs no closing either, every guest write has already reached the file.
    emscripten_cancel_main_loop();
    web_looping = false;
    open386_web_stopped(m->exit_code);
}
/* Hand web_frame to the browser. With `unwind` the caller is left by unwinding and nothing after the call runs. */
static void web_start_loop(bool unwind) {
    web_last_ms = emscripten_get_now();
    web_looping = true;
    machine_start(web_machine);
    emscripten_set_main_loop(web_frame, 0, unwind);
}
/* Power-on reset of the page's machine, which then runs again even when it had stopped. */
static void web_restart(void) {
    Machine *m = web_machine;
    // Called by the page between two frames, so no instruction is cut in half
    machine_reset(m);
    m->shutdown_requested = false;
    m->exit_code = MACHINE_EXIT_OK;
    if(web_looping) machine_start(m);
    else            web_start_loop(false);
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
    // A browser owns the loop and calls back once per frame, so machine_run would never return.
    // Such a host calls machine_start once, then for every frame
    // machine_frame_begin, machine_run_cycles (once, or in pieces while it has time left), machine_frame_end
    web_machine = m;
    // The page can put a disk in drive A at any time, so the drive is fitted even when it starts empty
    cmos_set_floppy_types(&m->cmos, 4, 0);
    open386_web_started();
    web_start_loop(true);
    return EXIT_SUCCESS;
#else
    int rc = machine_run(m);
    machine_destroy(m);
    free(m);
    return rc;
#endif
}
