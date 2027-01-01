// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Configuration *********************************************
 * @file config.h
 * @author Lubrin, Clarence, U.
 * @details Command-line / run configuration.
 */
#ifndef open386_UTIL_CONFIG_H
#define open386_UTIL_CONFIG_H

#include "types.h"

enum display_kind {
    DISPLAY_NONE = 0, // headless; VGA text buffer can still be dumped
    DISPLAY_TERM,     // curses text console
    DISPLAY_SDL,      // SDL2 window, text + graphics modes (optional build)
    DISPLAY_WEB       // canvas of the web build's page
};

#define CONFIG_MAX_FLOPPIES 16  // images one drive can be given, -fda once for each

typedef struct config {
    const char *floppy_a_path;       // the image in drive A at power on, the first -fda
    const char *floppy_a_list[CONFIG_MAX_FLOPPIES];  // every -fda in order, the swap key steps through them
    u8          floppy_a_count;
    const char *floppy_b_path;
    const char *hd_path;             // optional IDE image (M7+)
    const char *bios_rom_path;       // NULL = built-in HLE BIOS
    u32         ram_mb;              // default 64
    const char *cpu_model;           // "i386dx", "i386-icsos" (default), "i486dx", "pentium"
    const char *cpu_overrides;       // e.g. "+cpuid,-fpu"
    u32         core_mhz;            // virtual core clock used to pace devices, default 33
    enum display_kind display;
    bool        start_stopped;       // wait for the debugger before the first instruction
    u16         gdb_port;            // 0 = disabled
    u32         trace_mask;          // enum trace_flags bits
    const char *trace_path;
    u64         max_instructions;    // 0 = unlimited; used by tests
    const char *vga_dump_path;       // headless: dump VGA text buffer here on exit
    bool        boot_from_floppy;    // INT 19h order: true = A: first (QEMU `-boot a`)
    bool        boot_fallback;       // try the other drive when the first cannot boot, off once -boot names one
    bool        idle_skip;           // skip the time a guest spends only polling the BIOS clock or the retrace
    bool        int13_extensions;    // INT 13h AH=41h to 48h for the hard disk, off unless asked for
} Config;

void config_set_defaults(Config *cfg);
int config_parse_args(Config *cfg, int argc, char **argv);
void config_print_usage(const char *argv0);
int config_validate(const Config *cfg);

#endif /* open386_UTIL_CONFIG_H */
