// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Machine *********************************************
 * @file machine.h
 * @author Lubrin, Clarence, U.
 * @details The PC/AT-style board: CPU, memory, port bus, devices, BIOS, clock and run loop.
 */
#ifndef open386_MACHINE_MACHINE_H
#define open386_MACHINE_MACHINE_H

#include "types.h"
#include "util/config.h"
#include "cpu/cpu.h"
#include "mem/memory.h"
#include "io/ioport.h"
#include "dev/pic8259.h"
#include "dev/pit8254.h"
#include "dev/kbd8042.h"
#include "dev/dma8237.h"
#include "dev/fdc82077.h"
#include "dev/vga.h"
#include "dev/cmos.h"
#include "dev/speaker.h"
#include "dev/pci.h"
#include "dev/ide.h"
#include "dev/hdimage.h"
#include "bios/bios.h"

#define MACHINE_MAX_TIMERS      16
#define MACHINE_DEFAULT_CORE_HZ 33000000u
#define MACHINE_UI_POLL_CYCLES  200000u
#define MACHINE_PORT_POST       0x80 /* diagnostic port: writes ignored, reads return last value (delay loops) */
#define MACHINE_PORT_A20_FAST   0x92

typedef void (*machine_timer_fn)(void *ctx, u64 now_cycles);

typedef struct machine_timer {
    bool active;
    u64  deadline;
    machine_timer_fn fire;
    void *ctx;
    const char *name;
} MachineTimer;

typedef struct display Display;
typedef struct trace Trace;
typedef struct monitor Monitor;
typedef struct gdbstub GDBStub;

typedef struct machine {
    Config cfg;
    CPU    cpu;
    PhysicalMemory mem;
    IOBus  io;

    PICPair     pic;
    PIT8254     pit;
    KBD8042     kbd;
    DMA8237     dma;
    FDC82077    fdc;
    VGA         vga;
    CMOSRtc     cmos;
    PCSpeaker   speaker;
    PCIBus      pci;
    HDImage     hd;
    IDEChannel  ide;
    BIOS        bios;

    u8 post_code;

    // timer ids
    int pit_timer, fdc_timer, kbd_timer, cmos_timer, vga_timer; 

    u8 floppy_index;        // which -fda image is in drive A

    Display *display;
    Trace   *trace;
    Monitor *monitor;
    GDBStub *gdb;
    
    // For host pacing
    bool pace_enabled;
    u64 pace_anchor_clock;  // guest cycles at the achnor
    u64 pace_anchor_ns;     // host time at the anchor
    u8 pace_lag_count;      // consecutive checks that hit the lag cap
    bool pace_warned;       // lower -mhz warning when higher mhz runs slow

    // irq lines only used for initialization of devices
    // later on the devices will copy the contents and never refer to this again
    // might fix in another time...
    IRQLine irq_lines[16];      
    
    u64  clock;                 // virtual cycles
    u32  core_hz;
    MachineTimer timers[MACHINE_MAX_TIMERS];
    u64  next_deadline;         // earliest deadline of the active timers, UINT64_MAX when none is active
    u64  next_ui_poll;
    u64  executed;              // instructions run since the machine was started, for -max-insn
    bool running;
    bool reset_requested;
    bool shutdown_requested;
    bool idle_wait;             // the guest is only waiting, for the next tick or for the monitor (-idle-skip)
    int  exit_code;
} Machine;

enum machine_exit {
    MACHINE_EXIT_OK        = 0,  // guest asked to power off / normal end
    MACHINE_EXIT_SHUTDOWN  = 2,  // triple fault (what machine_request_shutdown already uses)
    MACHINE_EXIT_DEAD_HALT = 3,  // HLT with IF=0 and no NMI: can never resume
    MACHINE_EXIT_NO_WAKE   = 4,  // halted, IF=1, but no timer will ever fire
};

enum pace_action { 
    PACE_RUN, 
    PACE_SLEEP, 
    PACE_RESYNC 
};

int machine_create(Machine *m, const Config *cfg);
void machine_destroy(Machine *m);
void machine_reset(Machine *m);                  /* power-on: CPU reset + devices + BIOS POST */
/* Change the virtual core clock of a machine that exists. Follow it with machine_reset. */
void machine_set_core_mhz(Machine *m, u32 mhz);
int machine_run(Machine *m);                    /* until shutdown; returns exit code */
/* For a host that owns the loop and calls back once per frame (a browser), instead of machine_run. */
void machine_start(Machine *m);                     /* once, before the first frame */
void machine_frame_begin(Machine *m);               /* host input since the last frame */
bool machine_run_cycles(Machine *m, u64 cycles);    /* guest time only; false once stopped */
void machine_frame_end(Machine *m);                 /* draw the frame */
u32 machine_step(Machine *m);                   /* one CPU step + device ticks */
void machine_request_reset(void *ctx);
void machine_request_shutdown(void *ctx);

/* IRQ / INTA plumbing between devices, the 8259A pair and the CPU. */
void machine_set_irq(void *ctx, u8 irq, bool level);
void machine_pic_intr_out(void *ctx, bool level);
u8 machine_intr_ack(void *ctx);
void machine_set_a20(void *ctx, bool enabled);
bool machine_code_fetch_hook(void *ctx, u32 phys_eip);  /* HLE BIOS trap */
void machine_cpu_halted(void *ctx);

/* Timer queue. */
int machine_add_timer(Machine *m, machine_timer_fn fire, void *ctx, const char *name);
void machine_arm_timer(Machine *m, int id, u64 deadline);
void machine_cancel_timer(Machine *m, int id);
void machine_process_timers(Machine *m);
u64 machine_next_deadline(const Machine *m);
u64 machine_cycles_from_ns(const Machine *m, u64 ns);
u64 machine_cycles_from_pit_ticks(const Machine *m, u64 ticks);

/* Media. */
int machine_attach_floppy(Machine *m, u8 drive, const char *path);
int machine_next_floppy(Machine *m);    /* drive A gets the next -fda image, 0 when it is in */
int machine_load_bios_rom(Machine *m, const char *path); /* real ROM instead of HLE (M6+) */

/* Misc port handlers owned by the board (80h POST, 92h fast A20). */
u32 machine_port_io_read(void *ctx, u16 port, u8 size);
void machine_port_io_write(void *ctx, u16 port, u8 size, u32 value);

/* Host time pacing */
enum pace_action pace_decide(u64 virt_ns, u64 host_ns, u64 *sleep_ns);
u64 cycles_to_ns(Machine *m, u64 cycles);
void machine_pace(Machine *m);
#endif /* open386_MACHINE_MACHINE_H */
