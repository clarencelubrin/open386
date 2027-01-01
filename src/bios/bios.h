// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* HLE BIOS *********************************************
 * @file bios.h
 * @author Lubrin, Clarence, U.
 * @details High-level-emulated (HLE) BIOS.
 *
 * The ROM at F0000h holds the IVT bootstrap, the reset-vector jump at FFFF0h and one stub per service whose
 * first bytes are a trap marker. When the CPU fetches an instruction at a registered entry point the machine
 * calls bios_trap(), which performs the service in C against the CPU's register image and then lets the stub's
 * IRET run. Services are those used by GRUB Legacy 0.92 stage1/stage2 and by ICS-OS through Multiboot.
 */
#ifndef open386_BIOS_BIOS_H
#define open386_BIOS_BIOS_H

#include <stdio.h>
#include "types.h"

#define BIOS_ROM_BASE       0xF0000u
#define BIOS_ROM_SIZE       0x10000u
#define BIOS_ROM_SEGMENT    0xF000u
#define BIOS_RESET_OFFSET   0xFFF0u
#define BIOS_IVT_BASE       0x00000u
#define BIOS_BDA_BASE       0x00400u
#define BIOS_EBDA_SEGMENT   0x9FC0u
#define BIOS_BOOT_SEGMENT   0x0000u
#define BIOS_BOOT_OFFSET    0x7C00u
#define BIOS_BOOT_SIGNATURE 0xAA55u
#define BIOS_TICKS_PER_DAY  0x1800B0u

#define BIOS_STUB_BASE          0xE100
#define BIOS_STUB_COUNT         25
#define BIOS_DISKETTE_TABLE     0xEFC7
#define BIOS_FIXED_DISK_TABLE   0xE401      // 16 bytes, filled by POST when a hard disk is attached
#define BIOS_FONT_8X16          0xD000
#define RESET_TARGET            0xE05B

#define KBD_BUF_START  BDA_KBD_BUFFER            // 1Eh: first word of the buffer
#define KBD_BUF_END    (BDA_KBD_BUFFER + 32)     // 3Eh: one past the last word

/* BIOS data area offsets (from 0040:0000). */
enum bda_offset {
    BDA_COM_PORTS       = 0x00,
    BDA_LPT_PORTS       = 0x08,
    BDA_EBDA_SEGMENT    = 0x0E,
    BDA_EQUIPMENT       = 0x10,
    BDA_MEMORY_KB       = 0x13,
    BDA_KBD_FLAGS1      = 0x17,
    BDA_KBD_FLAGS2      = 0x18,
    BDA_KBD_BUF_HEAD    = 0x1A,
    BDA_KBD_BUF_TAIL    = 0x1C,
    BDA_KBD_BUFFER      = 0x1E, // 32 bytes
    BDA_FLOPPY_RECAL    = 0x3E,
    BDA_FLOPPY_MOTOR    = 0x3F,
    BDA_FLOPPY_TIMEOUT  = 0x40,
    BDA_FLOPPY_STATUS   = 0x41,
    BDA_VIDEO_MODE      = 0x49,
    BDA_VIDEO_COLS      = 0x4A,
    BDA_VIDEO_PAGE_SIZE = 0x4C,
    BDA_VIDEO_PAGE_OFF  = 0x4E,
    BDA_CURSOR_POS      = 0x50, // 8 pages × 2 bytes
    BDA_CURSOR_SHAPE    = 0x60,
    BDA_VIDEO_PAGE      = 0x62,
    BDA_CRTC_BASE       = 0x63,
    BDA_VIDEO_MODE_REG  = 0x65, // copy of the mode control byte, bit 5 is blink
    BDA_TIMER_TICKS     = 0x6C,
    BDA_TIMER_OVERFLOW  = 0x70,
    BDA_BREAK_FLAG      = 0x71,
    BDA_RESET_FLAG      = 0x72,
    BDA_HD_STATUS       = 0x74,
    BDA_HD_COUNT        = 0x75, // number of fixed disks
    BDA_VIDEO_ROWS      = 0x84,
    BDA_CHAR_HEIGHT     = 0x85,
    BDA_KBD_FLAGS3      = 0x96
};

enum bios_vector {
    BIOS_INT_DIVIDE         = 0x00,
    BIOS_INT_INVALID_OP     = 0x06,
    BIOS_INT_NO_FPU         = 0x07,
    BIOS_INT_TIMER_IRQ0     = 0x08,
    BIOS_INT_KBD_IRQ1       = 0x09,
    BIOS_INT_IRQ3           = 0x0B,
    BIOS_INT_IRQ4           = 0x0C,          // also the stack fault
    BIOS_INT_IRQ5           = 0x0D,          // also general protection
    BIOS_INT_FLOPPY_IRQ6    = 0x0E,
    BIOS_INT_IRQ7           = 0x0F,
    BIOS_INT_VIDEO          = 0x10,
    BIOS_INT_EQUIPMENT      = 0x11,
    BIOS_INT_MEMSIZE        = 0x12,
    BIOS_INT_DISK           = 0x13,
    BIOS_INT_SERIAL         = 0x14,
    BIOS_INT_SYSTEM         = 0x15,
    BIOS_INT_KEYBOARD       = 0x16,
    BIOS_INT_PRINTER        = 0x17,
    BIOS_INT_BASIC          = 0x18,
    BIOS_INT_BOOTSTRAP      = 0x19,
    BIOS_INT_TIME           = 0x1A,
    BIOS_INT_CTRL_BREAK     = 0x1B,
    BIOS_INT_USER_TICK      = 0x1C,
    BIOS_INT_VIDEO_PARMS    = 0x1D,
    BIOS_INT_DISKETTE_PARMS = 0x1E,
    BIOS_INT_VIDEO_FONT     = 0x1F,
    BIOS_INT_HD_PARMS       = 0x41, // data pointer, the fixed disk parameter table
    BIOS_INT_RTC_IRQ8       = 0x70,
    BIOS_INT_MOUSE_IRQ12    = 0x74,
    BIOS_RESUME_FIRST       = 0xF0, // ids from here up are not real vectors
    BIOS_RESUME_IRQ0        = 0xF0, // IRQ0, after the INT 1Ch hook
    BIOS_RESUME_IRQ1_KEY    = 0xF1, // IRQ1, after the INT 15h AH=4Fh hook
    BIOS_RESUME_IRQ1_BRK    = 0xF2, // IRQ1, after the INT 1Bh hook
    BIOS_RESUME_IRQ12       = 0xF3, // IRQ12, after the guest's mouse handler
    BIOS_INT_UNHANDLED      = 0xFF  // catch-all stub: IRET
};

/* INT 15h E820h memory map. */
enum e820_type {
    E820_USABLE   = 1,
    E820_RESERVED = 2,
    E820_ACPI     = 3,
    E820_NVS      = 4
};

typedef struct e820_entry {
    u64 base;
    u64 length;
    u32 type;
} E820Entry;
#define BIOS_E820_MAX 8
#define BIOS_E820_SIGNATURE  0x534D4150u // "SMAP"
#define BIOS_E820_ENTRY_SIZE 20u         // bytes per entry as the guest sees it (base, length, type)

typedef struct bios_video {
    u8 mode, cols, rows, active_page;
    u8 cursor_start, cursor_end;
} BIOSVideo;

typedef struct machine Machine;
typedef struct cpu CPU;

typedef struct bios {
    Machine *m;
    u8   rom[BIOS_ROM_SIZE];
    u32  entry_points[256];   // physical address of each vector's trap stub, 0 if none
    u32  trap_count;
    E820Entry e820[BIOS_E820_MAX];
    u8   e820_count;
    u32  base_mem_kb;         // 640
    u32  ext_mem_kb;          // above 1 MiB
    u8   boot_order[2];       // drive numbers to try
    bool boot_fallback;       // false = only the first of them, it boots or the machine stops with an error
    BIOSVideo video;
    u64  tick_base_cycle;
    u32  poll_ticks;          // tick count the last INT 1Ah read returned, and the cycle it was asked at:
    u64  poll_cycle;          // two reads close together with the same answer are a guest that only waits
    bool int13_extensions;    // report EDD support? GRUB falls back to CHS when false
    bool skip_iret;
    u32  services_handled;
    u32  services_unhandled;
    u16  mouse_handler_seg;   // far pointer to the guest's mouse handler, 0:0 = none
    u16  mouse_handler_off;
    u8   mouse_packet[3];     // bytes of the packet being collected
    u8   mouse_have;          // how many of them have arrived, 0 to 2
} BIOS;

int bios_init(BIOS *bios, Machine *m);
void bios_build_rom(BIOS *bios);                 /* fill rom[] with IVT stubs, reset jump, signature */
void bios_post(BIOS *bios);                      /* IVT, BDA, CMOS, PIC/PIT defaults, then INT 19h */
bool bios_is_entry_point(const BIOS *bios, u32 phys_addr);
/* Dispatch a trapped service. Registers are read/written on the CPU; the caller then executes the stub's IRET. */
void bios_trap(BIOS *bios, u32 phys_addr);
bool bios_vector_hooked(BIOS *bios, u8 vector);  /* true if the guest replaced the BIOS entry of a vector */
void bios_call_guest(BIOS *bios, CPU *cpu, u8 vector, u8 resume);  /* run a guest vector, then trap at a resume stub */
void bios_fault(BIOS *bios, CPU *cpu, u8 vector);           /* report a CPU fault and halt */
void bios_unexpected_irq(BIOS *bios, CPU *cpu, u8 vector);  /* mask and acknowledge, or treat as a fault */

/* Service handlers. Each returns with the frame's CF set/cleared via bios_set_carry(). */
void bios_int10_video(BIOS *bios, CPU *cpu);
void bios_int11_equipment(BIOS *bios, CPU *cpu);
void bios_int12_memsize(BIOS *bios, CPU *cpu);
void bios_int13_disk(BIOS *bios, CPU *cpu);
void bios_int15_system(BIOS *bios, CPU *cpu);
void bios_int16_keyboard(BIOS *bios, CPU *cpu);
void bios_int19_bootstrap(BIOS *bios, CPU *cpu);
void bios_int1a_time(BIOS *bios, CPU *cpu);
void bios_irq0_timer(BIOS *bios, CPU *cpu);      /* BDA tick count, floppy motor timeout */
void bios_irq0_resume(BIOS *bios, CPU *cpu);     /* IRQ0 after the INT 1Ch hook, sends the EOI */
void bios_irq1_keyboard(BIOS *bios, CPU *cpu);   /* scan code -> BDA keyboard buffer */
void bios_irq1_key_resume(BIOS *bios, CPU *cpu);     /* IRQ1 after the INT 15h AH=4Fh hook */
void bios_irq1_break_resume(BIOS *bios, CPU *cpu);   /* IRQ1 after the INT 1Bh hook */
void bios_irq6_floppy(BIOS *bios, CPU *cpu);
void bios_irq12_mouse(BIOS *bios, CPU *cpu);     /* packet bytes -> the handler set by INT 15h AX=C207h */
void bios_irq12_resume(BIOS *bios, CPU *cpu);    /* IRQ12 after the mouse handler, restores and sends the EOI */
void bios_unhandled(BIOS *bios, CPU *cpu, u8 vector);

/* Helpers operating on the trapped frame (FLAGS image at SS:SP+4 in real mode). */
void bios_set_carry(CPU *cpu, bool set);
void bios_set_zero(CPU *cpu, bool set);
u8 bios_bda_read8(BIOS *bios, u16 offset);
u16 bios_bda_read16(BIOS *bios, u16 offset);
void bios_bda_write8(BIOS *bios, u16 offset, u8 value);
void bios_bda_write16(BIOS *bios, u16 offset, u16 value);
void bios_bda_write32(BIOS *bios, u16 offset, u32 value);
void bios_scroll_window(BIOS *bios, u8 lines, u8 attr, u8 top, u8 left, u8 bottom, u8 right, u8 dir);
void bios_teletype(BIOS *bios, u8 ch, u8 attr);
bool bios_kbd_buffer_push(BIOS *bios, u16 scancode_ascii);
bool bios_kbd_buffer_pop(BIOS *bios, u16 *out, bool peek);

#endif /* open386_BIOS_BIOS_H */
