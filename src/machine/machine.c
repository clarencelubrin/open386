// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Machine *********************************************
 * @file machine.c
 * @author Lubrin, Clarence, U.
 * @details Board wiring and run loop.
 */
#include "machine/machine.h"
#include "ui/display.h"
#include "debugger/trace.h"
#include "util/hosttime.h"
#include "util/log.h"
#include <stdlib.h>
#include <string.h>

static u32 debug_port_read(void *ctx, u16 port, u8 size) {
    return 0xFF;
}
static void debug_port_write(void *ctx, u16 port, u8 size, u32 value) {
    putchar(value & 0xFF);
    fflush(stdout);
}
/* Wrapper I/O writes to PIT, then re-arm the device's machine timer */
static void pit_port_write(void *ctx, u16 port, u8 size, u32 value) {
    Machine *m = ctx;
    pit_io_write(&m->pit, port, size, value);
    machine_arm_timer(m, m->pit_timer, pit_next_deadline(&m->pit));
}
/* Wrapper for the PIT I/O read to get the pit from the machine context */
static u32 pit_port_read(void *ctx, u16 port, u8 size) {
    Machine *m = ctx;
    return pit_io_read(&m->pit, port, size);
}
/* Wrapper I/O write for CMOS */
static void cmos_port_write(void *ctx, u16 port, u8 size, u32 value) {
    Machine *m = ctx;
    cmos_io_write(&m->cmos, port, size, value);
    machine_arm_timer(m, m->cmos_timer, cmos_next_deadline(&m->cmos));
}
/* Wrapper I/O read for CMOS */
static u32 cmos_port_read(void *ctx, u16 port, u8 size) {
    Machine *m = ctx;
    return cmos_io_read(&m->cmos, port, size);
}
/* Wrapper I/O write for FDC */
static void fdc_port_write(void *ctx, u16 port, u8 size, u32 value) {
    Machine *m = ctx;
    fdc_io_write(&m->fdc, port, size, value);
    machine_arm_timer(m, m->fdc_timer, fdc_next_deadline(&m->fdc));
}
/* Wrapper I/O read for FDC */
static u32 fdc_port_read(void *ctx, u16 port, u8 size) {
    Machine *m = ctx;
    return fdc_io_read(&m->fdc_timer, port, size);
}
static void pit_timer_fn(void *ctx, u64 now) {
    Machine *m = ctx;
    pit_tick(&m->pit, now);                                         // let the PIT advance and raise IRQ0
    machine_arm_timer(m, m->pit_timer, pit_next_deadline(&m->pit)); // schedule its next event
}
static void fdc_timer_fn(void *ctx, u64 now) {
    Machine *m = ctx;
    fdc_tick(&m->fdc, now);                                         // let the FDC advance and raise IRQ0
    machine_arm_timer(m, m->fdc_timer, fdc_next_deadline(&m->fdc)); // schedule its next event
}
static void cmos_timer_fn(void *ctx, u64 now) {
    Machine *m = ctx;
    cmos_tick(&m->cmos, now);
    machine_arm_timer(m, m->cmos_timer, now + cmos_next_deadline(&m->cmos));
}
/* CPU hook: one trace line per instruction, after decode and before the handler runs */
static void machine_trace_insn(void *ctx, const X86Insn *insn) {
    Machine *m = ctx;
    if(trace_enabled(m->trace, TRACE_CPU)) trace_instruction(m->trace, &m->cpu, insn);  // adds the registers when "regs" is on
    else                                   trace_registers(m->trace, &m->cpu);          // "regs" alone
}
static void pace_anchor(Machine *m) {
    m->pace_anchor_clock = m->clock;
    m->pace_anchor_ns = host_now_ns();
}
static void pace_warn(Machine *m, u64 cycles, u64 host_ns) {
    // One hiccup (window drag, debugger stop) is not a slow host
    m->pace_lag_count += 1;
    if(m->pace_warned || m->pace_lag_count < PACE_WARN_AFTER)
        return;
    
    // What the host actually managed over this window
    u32 achieved_mips = cycles * 1000 / host_ns;    // cycles per ns, times 1000
    LOG(LOG_WARN, LOGC_MACHINE, "host runs the guest at about %u MIPS, below -mhz %u: guest time is slow. Lower -mhz to %u or less.", achieved_mips, m->cfg.core_mhz, achieved_mips);
    m->pace_warned = true;
}
enum pace_action pace_decide(u64 virt_ns, u64 host_ns, u64 *sleep_ns) {
    // Guest ahead of the host
    if(virt_ns > host_ns) {
        if(virt_ns - host_ns < PACE_MIN_SLEEP_NS) return PACE_RUN;
        *sleep_ns = virt_ns - host_ns;
        return PACE_SLEEP;
    }
    // Guest behind past the cap
    // the host cannot keep up
    if(host_ns - virt_ns > PACE_MAX_LAG_NS)
        return PACE_RESYNC;
    
    // Behind within the cap
    // run flat out and catch up
    return PACE_RUN;
}
u64 cycles_to_ns(Machine *m, u64 cycles) {
    // Split so cycles times a billion cannot overflow
    const u64 NS_PER_SEC = 1000000000ull;
    return (cycles / m->core_hz) * NS_PER_SEC +
           (cycles % m->core_hz) * NS_PER_SEC / m->core_hz;
}
void machine_pace(Machine *m) {
    if(!m->pace_enabled) return;

    // Elapsed on both clocks since the anchor
    u64 virt_ns = cycles_to_ns(m, m->clock - m->pace_anchor_clock);
    u64 host_ns = host_now_ns() - m->pace_anchor_ns;
    u64 sleep_ns;

    // Decide and act
    switch(pace_decide(virt_ns, host_ns, &sleep_ns)) {
        case PACE_SLEEP:
            host_sleep_ns(sleep_ns);
            m->pace_lag_count = 0;
            break;
        case PACE_RUN:
            m->pace_lag_count = 0;
            break;
        case PACE_RESYNC:
            pace_warn(m, m->clock - m->pace_anchor_clock, host_ns);
            pace_anchor(m); // drop the debt
            return;
    }

    // Rebase once a second, moving both anchors by the same guest time
    if(virt_ns >= PACE_REBASE_NS) {
        m->pace_anchor_clock = m->clock;
        m->pace_anchor_ns += virt_ns;
    }
}
int machine_create(Machine *m, const Config *cfg) {
    memset(m, 0, sizeof *m);
    m->cfg = *cfg;
    m->next_deadline = UINT64_MAX;  // no timer is armed yet

    // Trace writer, only when -trace asked for something. No -trace-file means stderr
    if(cfg->trace_mask) {
        m->trace = calloc(1, sizeof(*m->trace));
        if(!m->trace || trace_open(m->trace, cfg->trace_path, cfg->trace_mask) != 0) {
            LOG(LOG_ERROR, LOGC_MACHINE, "cannot open trace file '%s'", cfg->trace_path ? cfg->trace_path : "(stderr)");
            goto fail;
        }
    }
    m->core_hz = cfg->core_mhz ? cfg->core_mhz * 1000000 : MACHINE_DEFAULT_CORE_HZ;
    
    // Initialize memory and iobus
    if(mem_init(&m->mem, cfg->ram_mb << 20) != 0) goto fail;
    iobus_init(&m->io);

    // Initialize CPU
    const CPUModel *model = cpu_model_find(cfg->cpu_model);
    if(!model) {
        LOG(LOG_ERROR, LOGC_MACHINE, "cannot find model, cpu model unknown");
        goto fail;
    }
    CPUHooks hooks = (CPUHooks) {
        .ctx = m,
        .intr_ack   = machine_intr_ack,
        .halt       = machine_cpu_halted,
        .shutdown   = machine_request_shutdown,
        .code_fetch_hook = machine_code_fetch_hook,
        // Left NULL without -trace cpu/regs, so an untraced run only pays for the NULL test in cpu_step
        .trace_insn = (cfg->trace_mask & (TRACE_CPU | TRACE_REGS)) ? machine_trace_insn : NULL
    };
    if(cpu_init(&m->cpu, model, &m->mem, &m->io, &hooks) != 0) goto fail;

    // Initialize devices
    pic_init(&m->pic, machine_pic_intr_out, m);
    irq_line_init(&m->irq_lines[0], machine_set_irq, m, 0);
    irq_line_init(&m->irq_lines[1], machine_set_irq, m, 1);
    irq_line_init(&m->irq_lines[6], machine_set_irq, m, 6);
    irq_line_init(&m->irq_lines[8], machine_set_irq, m, 8);
    irq_line_init(&m->irq_lines[12], machine_set_irq, m, 12);
    dma_init(&m->dma, &m->mem);
    pit_init(&m->pit, m->core_hz, &m->irq_lines[0]);
    kbd_init(&m->kbd, &m->irq_lines[1], &m->irq_lines[12], machine_set_a20, machine_request_reset, m);
    fdc_init(&m->fdc, &m->irq_lines[6], &m->dma);
    cmos_init(&m->cmos, m->core_hz, &m->irq_lines[8]);  

    u32 ram_kb = cfg->ram_mb * 1024;
    cmos_set_memory_sizes(&m->cmos, 640, ram_kb > 1024 ? ram_kb - 1024 : 0);
    vga_init(&m->vga);

    speaker_init(&m->speaker, &m->pit);
    pit_set_speaker_callback(&m->pit, speaker_set_pit_out, &m->speaker);

    // Register timers
    m->pit_timer = machine_add_timer(m, pit_timer_fn, m, "pit");
    m->fdc_timer = machine_add_timer(m, fdc_timer_fn, m, "fdc");
    m->cmos_timer = machine_add_timer(m, cmos_timer_fn, m, "cmos");
    m->pit.clock = &m->clock;
    m->cmos.clock = &m->clock;
    // Later: kbd, vga timers
    m->vga.clock = &m->clock;
    m->vga.core_hz = m->core_hz;
    m->vga.idle = cfg->idle_skip ? &m->idle_wait : NULL;
    m->fdc.clock = &m->clock;

    // Ports
    if(iobus_register(&m->io, 0x00, 0x10, dma_io_read, dma_io_write, &m->dma, "DMA") != 0) goto fail;
    if(iobus_register(&m->io, 0x81, 0x0F, dma_io_read, dma_io_write, &m->dma, "DMA") != 0) goto fail;
    if(iobus_register(&m->io, 0xC0, 0x20, dma_io_read, dma_io_write, &m->dma, "DMA") != 0) goto fail;
    if(iobus_register(&m->io, 0x20, 0x02, pic_io_read, pic_io_write, &m->pic, "PIC master") != 0) goto fail;
    if(iobus_register(&m->io, 0xA0, 0x02, pic_io_read, pic_io_write, &m->pic, "PIC slave") != 0) goto fail;
    if(iobus_register(&m->io, 0x40, 0x04, pit_port_read, pit_port_write, m, "PIT") != 0) goto fail;
    if(iobus_register(&m->io, 0x60, 0x01, kbd_io_read, kbd_io_write, &m->kbd, "KBD") != 0) goto fail;
    if(iobus_register(&m->io, 0x64, 0x01, kbd_io_read, kbd_io_write, &m->kbd, "KBD") != 0) goto fail;
    if(iobus_register(&m->io, 0x70, 0x02, cmos_port_read, cmos_port_write, m, "CMOS") != 0) goto fail;
    if(iobus_register(&m->io, 0x80, 0x01, machine_port_io_read, machine_port_io_write, m, "board (POST)") != 0) goto fail;
    if(iobus_register(&m->io, 0x92, 0x01, machine_port_io_read, machine_port_io_write, m, "board (fast A20)") != 0) goto fail;
    if(iobus_register(&m->io, 0x3F0, 0x08, fdc_port_read, fdc_port_write, m, "FDC") != 0) goto fail;
    if(iobus_register(&m->io, 0x3B0, 0x30, vga_io_read, vga_io_write, &m->vga, "VGA") != 0) goto fail;
    if(iobus_register(&m->io, 0xE9, 0x01, debug_port_read, debug_port_write, NULL, "debug console") != 0) goto fail;
    if(iobus_register(&m->io, 0x61, 1, speaker_io_read, speaker_io_write, &m->speaker, "speaker") != 0) goto fail;
    // MMIO
    if(mem_map_mmio(&m->mem, 0xA0000, 0x20000, vga_mmio_read, vga_mmio_write, &m->vga, "VGA") != 0) goto fail;

    // BIOS ROM
    if(bios_init(&m->bios, m) != 0) goto fail;
    bios_build_rom(&m->bios);
    if(mem_map_rom(&m->mem, BIOS_ROM_BASE, m->bios.rom, BIOS_ROM_SIZE, "bios") != 0) goto fail;
    if(mem_map_rom_alias(&m->mem, 0xFFFF0000, BIOS_ROM_BASE, BIOS_ROM_SIZE, "bios-high") != 0) goto fail;

    if(!cfg->boot_from_floppy) {
        m->bios.boot_order[0] = 0x80;
        m->bios.boot_order[1] = 0x00;
    }
    m->bios.boot_fallback    = cfg->boot_fallback;
    m->bios.int13_extensions = cfg->int13_extensions;
    
    if(cfg->floppy_a_path)
        if(machine_attach_floppy(m, 0, cfg->floppy_a_path) != 0)
            // goto fail register device timers 
            goto fail;

    // Hard disk image, attached before POST so the BIOS can describe it
    if(cfg->hd_path) {
        int code = hd_attach(&m->hd, cfg->hd_path);
        if(code == -2)      // too small to hold one cylinder, start without it
            LOG(LOG_WARN, LOGC_MACHINE, "hard disk image '%s' is smaller than %u sectors, not attached", cfg->hd_path, HD_MIN_SECTORS);
        else if(code != 0)  // the host file cannot be opened or read
            goto fail;
    }

    u8 type_a = cfg->floppy_a_path ? 4 : 0; // 4 = 1.44MB
    u8 type_b = 0;                          // floppy b is never attached yet...
    cmos_set_floppy_types(&m->cmos, type_a, type_b);

    // Front end, falls back to headless on its own when the chosen one cannot start
    m->display = calloc(1, sizeof(*m->display));
    if(!m->display || display_create(m->display, cfg->display, cfg) != 0) {
        free(m->display);
        m->display = NULL;
        goto fail;
    }
    return 0;

    fail:
        if(m->trace) trace_close(m->trace);
        free(m->trace);
        m->trace = NULL;
        mem_destroy(&m->mem); 
        return -1;
}
void machine_destroy(Machine *m) {
    display_destroy(m->display);    // closes the window, if any
    free(m->display);
    m->display = NULL;
    fdc_detach_image(&m->fdc, 0);   // closes the image file
    fdc_detach_image(&m->fdc, 1);
    hd_detach(&m->hd);
    mem_destroy(&m->mem);           // frees RAM
    if(m->trace) trace_close(m->trace);     // flushes and closes the trace file
    free(m->trace);
    m->trace = NULL;
}
void machine_reset(Machine *m) {
    cpu_reset(&m->cpu);
    pic_reset(&m->pic);
    pit_reset(&m->pit);
    dma_reset(&m->dma);
    kbd_reset(&m->kbd);
    cmos_reset(&m->cmos);
    vga_reset(&m->vga);
    mem_set_a20(&m->mem, false);
    fdc_reset(&m->fdc, true);
    speaker_reset(&m->speaker);

    // rearm device timers
    machine_arm_timer(m, m->pit_timer,  pit_next_deadline(&m->pit));
    machine_arm_timer(m, m->fdc_timer,  fdc_next_deadline(&m->fdc));
    machine_arm_timer(m, m->cmos_timer, m->clock + cmos_next_deadline(&m->cmos));

    bios_post(&m->bios);
    m->reset_requested = false;
    m->idle_wait = false;
}
/*
 * Change how many cycles make one guest second, for the machine and for the devices that keep their own copy.
 * The devices remember moments as cycle counts taken at the old speed, a running guest would see its
 * timer and its clock jump. So the caller resets the machine next, which starts all of them again.
 */
void machine_set_core_mhz(Machine *m, u32 mhz) {
    m->cfg.core_mhz = mhz;
    m->core_hz      = mhz * 1000000;
    m->pit.core_hz  = m->core_hz;
    m->cmos.core_hz = m->core_hz;
    m->vga.core_hz  = m->core_hz;
    pace_anchor(m);
}
/* Host side of the loop: take input, move it into the 8042, show the frame. Clears running on quit. */
static void machine_ui_poll(Machine *m) {
    m->next_ui_poll = m->clock + MACHINE_UI_POLL_CYCLES;
    if(!display_poll(m->display, &m->kbd)) {
        m->running = false;         // window closed
        return;
    }
    if(m->display && m->display->swap_floppy) {
        m->display->swap_floppy = false;
        machine_next_floppy(m);
    }
    kbd_tick(&m->kbd, m->clock);    // queued scan codes reach port 60h and raise IRQ1
    display_render(m->display, &m->vga);
    machine_pace(m);
}
/*
 * The guest is in a loop that only waits: for the timer tick (see INT 1Ah) or for the beam of the monitor
 * (see port 3DAh). Jump to the next event that can end the wait in place of running the loop until then,
 * the way a halted guest sleeps. Never past stop_clock.
 */
static void machine_idle_wait(Machine *m, u64 stop_clock) {
    m->idle_wait = false;
    u64 d = machine_next_deadline(m);
    if(m->vga.poll_until != 0) {
        // Waiting for the monitor: the status port changes at a known time, with or without interrupts.
        // A timer that is due sooner still fires on time.
        if(m->vga.poll_until < d) d = m->vga.poll_until;
        m->vga.poll_until = 0;
    } else {
        // Waiting for the tick
        // With interrupts off it cannot arrive, skipping would only make time race
        if(!flags_get(&m->cpu, EFLAGS_IF)) return;
        if(d == UINT64_MAX) return;     // no timer is armed, nothing to jump to
    }
    if(d > stop_clock) d = stop_clock;
    if(d <= m->clock) return;
    m->clock = d;
    machine_process_timers(m);
}
/* What follows a CPU step of cycles in the run loop. False when the run ends here. */
static inline bool machine_step_done(Machine *m, u32 cycles, u64 stop_clock) {
    m->clock += cycles;
    // Process timers once the earliest deadline is reached
    if(m->clock >= m->next_deadline)
        machine_process_timers(m);
    // Stop if it reached the max instructions, if any is set
    if(m->cfg.max_instructions && ++m->executed >= m->cfg.max_instructions) {
        m->running = false;
        return false;
    }
    if(m->idle_wait)
        machine_idle_wait(m, stop_clock);
    if(m->clock >= m->next_ui_poll)
        machine_ui_poll(m);
    return true;
}
/* Run the machine until a set amount of time is reached */
static bool machine_run_until(Machine *m, u64 stop_clock) {
    // Step the guest until the clock reaches stop_clock or the machine stops.
    // Returns true when it stopped only because of stop_clock, so it can be called again.

    // An instruction that faults leaves the CPU with a longjmp. Its target is set here, once for the whole
    // run, since setting it before every instruction costs more than most instructions do. A fault lands
    // on this line with a nonzero value, the step it cut short is finished and the loop carries on.
    if(setjmp(m->cpu.exc_jmp) != 0) {
        if(!machine_step_done(m, cpu_step_caught(&m->cpu), stop_clock))
            return m->running && !m->shutdown_requested;
    }

    while(m->running && !m->shutdown_requested && m->clock < stop_clock) {
        if(m->reset_requested) machine_reset(m);    // handle machine reset requests
        if(m->cpu.halted) {
            // Stop if it reached the max instructions, if any is set
            if(m->cfg.max_instructions && ++m->executed >= m->cfg.max_instructions) {
                m->running = false;
                break;
            }
            // Halt can be resumed by enabled interrupt, NMI, or reset.
            // If an interrupt (or NMI) is used to resume execution after HLT
            // Saved CS:IP value points to the instruction following HLT
            bool intr_flag = flags_get(&m->cpu, EFLAGS_IF);
            bool nmi_ok = m->cpu.nmi_pending && !m->cpu.nmi_masked;
            bool intr_ok = m->cpu.intr_line && intr_flag;
            if(nmi_ok || intr_ok) {
                // fall through machine step, cpu delivers it
            } else if(!intr_flag) {
                // Nothing can ever wake it since the interrupt flag is not set
                // No interrupts can ever wake it, since nmi is not ok
                LOG(LOG_ERROR, LOGC_MACHINE, "halted with interrupts disabled at 0x%X:0x%X", m->cpu.seg[SEG_CS].selector, m->cpu.eip);
                m->exit_code = MACHINE_EXIT_DEAD_HALT;
                m->running = false;
                break;
            } else {
                // Handle halted state
                u64 d = machine_next_deadline(m);
                if(d == UINT64_MAX) {
                    LOG(LOG_ERROR, LOGC_MACHINE, "halted with no wake source");
                    m->exit_code = MACHINE_EXIT_NO_WAKE;
                    m->running = false;
                    break;
                }
                // The wake-up is later than this run may go: sleep up to the limit, the next run carries on
                if(d > stop_clock) d = stop_clock;
                m->clock = d;   // fast forward virtual time, no instruction in between
                machine_process_timers(m);
                if(m->clock >= m->next_ui_poll)
                    machine_ui_poll(m);     // a halted guest still needs its window and keyboard
                continue;       // Busy wait for future IRQ
            }
        }
        if(!machine_step_done(m, cpu_step_armed(&m->cpu), stop_clock))
            break;
    }
    return m->running && !m->shutdown_requested;
}
int machine_run(Machine *m) {
    m->running  = true;
    m->executed = 0;
    m->pace_enabled = (m->cfg.max_instructions == 0) && !m->display->headless;
    pace_anchor(m);     // both clocks start level, the first check must not see a lag
    machine_run_until(m, UINT64_MAX);
    return m->exit_code;
}
/* Frame-driven hosts start */
void machine_start(Machine *m) {
    m->running  = true;
    m->executed = 0;
    m->pace_enabled = false;
}
/* Take the host input that arrived since the last frame. Clears running on quit. */
void machine_frame_begin(Machine *m) {
    if(!display_poll(m->display, &m->kbd))
        m->running = false;
    if(m->display && m->display->swap_floppy) {
        m->display->swap_floppy = false;
        machine_next_floppy(m);
    }
    kbd_tick(&m->kbd, m->clock);
    // No polling inside the frame: the host delivers nothing new until its callback returns
    m->next_ui_poll = UINT64_MAX;
}
/* Run the guest for `cycles` of its own time. False once the machine has stopped, exit_code then says why. */
bool machine_run_cycles(Machine *m, u64 cycles) {
    return machine_run_until(m, m->clock + cycles);
}
/* Show the frame. The host paces the frames, so it is always drawn. */
void machine_frame_end(Machine *m) {
    m->next_ui_poll = m->clock;
    display_present(m->display, &m->vga);
}
u32 machine_step(Machine *m) {
    u32 cycles = cpu_step(&m->cpu); // cpu step then update clock
    m->clock += cycles;
    // Process timers once the earliest deadline is reached
    // This runs after every instruction, so it reads the cached deadline instead of searching the timers
    if(m->clock >= m->next_deadline)
        machine_process_timers(m);
    return cycles;
}
void machine_request_reset(void *ctx) {
    Machine *m = (Machine *) ctx;
    m->reset_requested = true;
}
void machine_request_shutdown(void *ctx) {
    Machine *m = (Machine *) ctx;
    LOG(LOG_ERROR, LOGC_MACHINE, "CS:EIP at 0x%X:0x%X, vector 0x%X", m->cpu.seg[SEG_CS].selector, m->cpu.eip, m->cpu.exc.vector);
    m->shutdown_requested = true;
    m->exit_code = MACHINE_EXIT_SHUTDOWN;
}
/* IRQ line changing, device -> PIC */
void machine_set_irq(void *ctx, u8 irq, bool level) {
    Machine *m = (Machine *) ctx;
    pic_set_irq(&m->pic, irq, level);
}
/* INTR pin changing, PIC -> CPU */
void machine_pic_intr_out(void *ctx, bool level) {
    Machine *m = (Machine *) ctx;
    cpu_set_intr(&m->cpu, level);
}
/* INTA cycle, CPU -> PIC -> vector back */
u8 machine_intr_ack(void *ctx) {
    Machine *m = (Machine *) ctx;
    return pic_acknowledge(&m->pic);
}
void machine_set_a20(void *ctx, bool enabled) {
    Machine *m = (Machine *) ctx;
    mem_set_a20(&m->mem, enabled);
}
bool machine_code_fetch_hook(void *ctx, u32 phys_eip) {
    Machine *m = (Machine *) ctx;
    if(!bios_is_entry_point(&m->bios, phys_eip)) return false;
    // The trap replaces a whole BIOS routine, so no instruction line is written for it
    if(trace_enabled(m->trace, TRACE_BIOS))
        trace_event(m->trace, &m->cpu, "BIOS trap at %05Xh AX=%04X", phys_eip, m->cpu.gpr[REG_EAX] & 0xFFFF);
    bios_trap(&m->bios, phys_eip);
    return true;
}
void machine_cpu_halted(void *ctx) {
    O386_STUB_TODO(M1);
}
int machine_add_timer(Machine *m, machine_timer_fn fire, void *ctx, const char *name) {
    for(int i = 0; i < MACHINE_MAX_TIMERS; i++) {
        if(m->timers[i].fire == NULL) {
            m->timers[i] = (MachineTimer) {
                .active = false,
                .fire = fire,
                .ctx = ctx,
                .name = name
            };
            return i;
        }
    }
    return -1;
}
/*
 * Search the timers for the earliest deadline and keep it in next_deadline.
 * Everything that arms or disarms a timer ends with this, so the run loop can compare against one value.
 */
static void machine_refresh_deadline(Machine *m) {
    u64 best = UINT64_MAX;  // max means nothing is scheduled
    for(int i = 0; i < MACHINE_MAX_TIMERS; i++) {
        if(m->timers[i].active && m->timers[i].deadline < best)
            best = m->timers[i].deadline;
    }
    m->next_deadline = best;
}
void machine_arm_timer(Machine *m, int id, u64 deadline) {
    m->timers[id].deadline = deadline;
    m->timers[id].active = true;
    // A full search, not "keep the smaller": re-arming the earliest timer later must move the value up
    machine_refresh_deadline(m);
}
void machine_cancel_timer(Machine *m, int id) {
    m->timers[id].active = false;
    machine_refresh_deadline(m);
}
void machine_process_timers(Machine *m) {
    for(int i = 0; i < MACHINE_MAX_TIMERS; i++) {
        MachineTimer *t = &m->timers[i];
        if(t->active && t->deadline <= m->clock) {
            t->active = false;          // disarm first
            t->fire(t->ctx, m->clock);  // then call
        }
    }
    // A timer that fired without arming itself again was disarmed above, behind the back of arm and cancel
    machine_refresh_deadline(m);
}
u64 machine_next_deadline(const Machine *m) {
    return m->next_deadline;
}
u64 machine_cycles_from_ns(const Machine *m, u64 ns) {
    const u64 NS_PER_SEC = 1000000000ull;
    return (ns / NS_PER_SEC) * m->core_hz
         + (ns % NS_PER_SEC) * m->core_hz / NS_PER_SEC;
}
u64 machine_cycles_from_pit_ticks(const Machine *m, u64 ticks) {
    return ticks * m->core_hz / 1193182;
}

int machine_attach_floppy(Machine *m, u8 drive, const char *path) {
    return fdc_attach_image(&m->fdc, drive, path, false);
}
/*
 * Put the next image of the -fda list in drive A, after the last one comes the first again.
 * An image that is refused leaves the disk that was in. Returns 0 when the next disk is in.
 */
int machine_next_floppy(Machine *m) {
    u8 count = m->cfg.floppy_a_count;
    if(count < 2) {
        LOG(LOG_WARN, LOGC_MACHINE, "no other floppy to put in, give -fda once for each disk");
        return -1;
    }
    u8 next = (u8) ((m->floppy_index + 1) % count);
    const char *path = m->cfg.floppy_a_list[next];
    if(machine_attach_floppy(m, 0, path) != 0) {
        LOG(LOG_WARN, LOGC_MACHINE, "floppy image '%s' is refused, the disk before it stays in", path);
        machine_attach_floppy(m, 0, m->cfg.floppy_a_list[m->floppy_index]);
        return -1;
    }
    m->floppy_index = next;
    LOG(LOG_INFO, LOGC_MACHINE, "drive A now holds disk %u of %u, '%s'", next + 1, count, path);
    return 0;
}
int machine_load_bios_rom(Machine *m, const char *path) {
    O386_STUB_TODO(M6);
    return -1;
}
u32 machine_port_io_read(void *ctx, u16 port, u8 size) {
    Machine *m = ctx;
    switch(port) {
        case 0x80:
            return m->post_code;
        case 0x92:
            return mem_get_a20(&m->mem) << 1;
    }
    return 0xFF;
}
void machine_port_io_write(void *ctx, u16 port, u8 size, u32 value) {
    Machine *m = ctx;
    switch(port) {
        case 0x80:
            m->post_code = value;
            break;
        case 0x92:
            machine_set_a20(m, value & 2);
            if(value & 1) machine_request_reset(m);
            break;
    }
}
