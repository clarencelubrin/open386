// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* HLE BIOS *********************************************
 * @file bios.c
 * @author Lubrin, Clarence, U.
 * @details High-level Emulated BIOS. ROM construction, POST, trap dispatch, BDA helpers.
 */
#include "bios/bios.h"
#include "machine/machine.h"
#include <string.h>

/* One-time setup: link to the machine and fill in the tables that never change. */
int bios_init(BIOS *bios, Machine *m) {
    // zero the struct and store machine m
    memset(bios, 0, sizeof(*bios));
    bios->m = m;
    // Set base_mem_kb and ext_mem_kb from the machine's RAM size.
    // Uses 639 KiB to keep the EBDA at segment 9FC0h, since that reserves the top 1 KiB.
    bios->base_mem_kb = 639;
    bios->ext_mem_kb = (m->mem.ram_size >> 10) - 1024;
    // Build the e820[] entries and e820_count.
    bios->e820_count = 4;
    const u64 e820_bases[4]   = {0x00000000, 0x0009FC00, 0x000F0000, 0x00100000};
    const u64 e820_lengths[4] = {0x0009FC00, 0x00000400, 0x00010000, m->mem.ram_size - 0x100000};
    const u8 e820_type[4]     = {E820_USABLE, E820_RESERVED, E820_RESERVED, E820_USABLE};
    for(u8 i=0; i<bios->e820_count; i++) {
        bios->e820[i].base = e820_bases[i];
        bios->e820[i].length = e820_lengths[i];
        bios->e820[i].type = e820_type[i];
    }
    // Set boot_order to drive 00h and int13_extensions to false.
    bios->boot_order[0] = 0x00;        // floppy A first
    bios->boot_order[1] = 0x80;        // then the hard disk
    bios->boot_fallback = true;
    bios->int13_extensions = false;
    return 0;
}
/* Fill rom with one trap stub per vector, the reset jump and the ID bytes. */
void bios_build_rom(BIOS *bios) {
    // Fill the array with filler byte first
    memset(bios->rom, 0xFF, sizeof(bios->rom));

    // Trap stubs, one byte each and IRET (0xCF)
    static const u8 implemented[BIOS_STUB_COUNT] = { 
        0x00, 0x06, 0x07, 0x0B, 0x0C, 0x0D, 0x0F,
        0x08, 0x09, 0x0E,    // IRQ0, IRQ1, IRQ6
        0x10, 0x11, 0x12, 0x13, 0x15, 0x16, 0x19, 0x1A,
        0x1B, 0x1C, BIOS_RESUME_IRQ0, BIOS_RESUME_IRQ1_KEY, BIOS_RESUME_IRQ1_BRK,
        BIOS_INT_MOUSE_IRQ12, BIOS_RESUME_IRQ12,
    };
    u16 offset = BIOS_STUB_BASE;
    for(int i=0; i<BIOS_STUB_COUNT; i++) {
        u8 v = implemented[i];
        bios->rom[offset] = 0xCF;
        bios->entry_points[v] = BIOS_ROM_BASE + offset;
        offset = offset + 1;
    }
    
    // Catch-all stub for every other vector
    bios->rom[offset] = 0xCF;
    bios->entry_points[BIOS_INT_UNHANDLED] = BIOS_ROM_BASE + offset;
    offset = offset + 1;

    // Diskette parameter table (INT 1Eh will point here), 1.44 MB values
    static const u8 diskette_table[11] = {
        0xAF, 0x02, 0x25, 0x02, 0x12, 0x1B, 0xFF, 0x6C, 0xF6, 0x0F, 0x08
    };
    memcpy(&bios->rom[BIOS_DISKETTE_TABLE], diskette_table, sizeof(diskette_table));
    memcpy(&bios->rom[BIOS_FONT_8X16], vga_font_8x16, sizeof(vga_font_8x16));

    // Reset landing pad: a place for the reset jump to go
    bios->rom[RESET_TARGET]     = 0xF4;     // HLT
    bios->rom[RESET_TARGET + 1] = 0xEB;     // JMP short
    bios->rom[RESET_TARGET + 2] = 0xFD;     // back to the HLT
    
    // Reset vector at F000:FFF0 -> JMP FAR F000:RESET_TARGET
    u16 p = BIOS_RESET_OFFSET;
    bios->rom[p + 0] = 0xEA;
    bios->rom[p + 1] = RESET_TARGET & 0xFF;
    bios->rom[p + 2] = (RESET_TARGET >> 8) & 0xFF;
    bios->rom[p + 3] = BIOS_ROM_SEGMENT & 0xFF;           
    bios->rom[p + 4] = (BIOS_ROM_SEGMENT >> 8) & 0xFF;

    // Identification bytes
    memcpy(&bios->rom[0xFFF5], "12/19/26", 8);  // BIOS date, MM/DD/YY
    bios->rom[0xFFFE] = 0xFC;                   // model byte: PC/AT
}
/* Power-on work done in C: vector table, data area, device defaults, then boot. */
void bios_post(BIOS *bios) {
    Machine *m = bios->m;
    CPU *cpu = &m->cpu;

    // Fill up interrupt vector table
    // 256 entries of (offset, segment) at 0000:0000
    for(int v=0; v<256; v++) {
        u32 target = bios->entry_points[v];
        // Default catch-all stub
        if(target == 0 || v >= BIOS_RESUME_FIRST)
            target = bios->entry_points[BIOS_INT_UNHANDLED];

        mem_write16(cpu->mem, BIOS_IVT_BASE + v*4, target - BIOS_ROM_BASE);
        mem_write16(cpu->mem, BIOS_IVT_BASE + v*4 + 2, BIOS_ROM_SEGMENT);
    }
    // vector 1Eh is a data pointer, not code: the diskette parameter table
    mem_write16(cpu->mem, BIOS_IVT_BASE + 0x1E*4,     BIOS_DISKETTE_TABLE);
    mem_write16(cpu->mem, BIOS_IVT_BASE + 0x1E*4 + 2, BIOS_ROM_SEGMENT);

    // BIOS data area: clear all 256 bytes, then fill in the fields
    for(int i=0; i<256; i++) 
        bios_bda_write8(bios, i, 0);

    bios_bda_write16(bios, BDA_EBDA_SEGMENT, BIOS_EBDA_SEGMENT);

    // Fixed disk: the geometry is only known once an image is attached, so the table is filled here
    HDImage *hd = &m->hd;
    if(hd->present) {
        u8 *table = &bios->rom[BIOS_FIXED_DISK_TABLE];
        memset(table, 0, 16);
        table[0x00] = hd->cylinders & 0xFF;
        table[0x01] = hd->cylinders >> 8;
        table[0x02] = hd->heads;
        table[0x05] = 0xFF;                         // no write precompensation
        table[0x06] = 0xFF;
        table[0x08] = hd->heads > 8 ? 0x08 : 0x00;  // control byte, more than 8 heads
        table[0x0C] = hd->cylinders & 0xFF;         // landing zone
        table[0x0D] = hd->cylinders >> 8;
        table[0x0E] = hd->sectors;

        // vector 41h is a data pointer like 1Eh
        mem_write16(cpu->mem, BIOS_IVT_BASE + BIOS_INT_HD_PARMS*4,     BIOS_FIXED_DISK_TABLE);
        mem_write16(cpu->mem, BIOS_IVT_BASE + BIOS_INT_HD_PARMS*4 + 2, BIOS_ROM_SEGMENT);
        bios_bda_write8(bios, BDA_HD_COUNT, 1);
    }
    // bit 0 floppy present, bit 1 coprocessor, bits 5-4 = 10b 80x25 colour
    u16 equipment = 0x0025;
    if(cpu_has_feature(cpu, CPUF_FPU_387)) equipment |= 0x0002;
    bios_bda_write16(bios, BDA_EQUIPMENT, equipment);

    // bit 0 floppy present, bits 5-4 = 10b 80x25 colour
    // OR in 0x0002 to emulate the FPU
    bios_bda_write16(bios, BDA_MEMORY_KB, bios->base_mem_kb);
    bios_bda_write16(bios, BDA_KBD_BUF_HEAD, BDA_KBD_BUFFER);
    bios_bda_write16(bios, BDA_KBD_BUF_TAIL, BDA_KBD_BUFFER);
    bios_bda_write8(bios, BDA_KBD_FLAGS3, 0x10);          // enhanced keyboard installed

    bios_bda_write8(bios, BDA_VIDEO_MODE, 0x03);
    bios_bda_write16(bios, BDA_VIDEO_COLS, 80);
    bios_bda_write16(bios, BDA_VIDEO_PAGE_SIZE, 0x1000);
    bios_bda_write16(bios, BDA_VIDEO_PAGE_OFF, 0);
    bios_bda_write16(bios, BDA_CURSOR_SHAPE, 0x0607);    // start line 6, end line 7
    bios_bda_write8(bios, BDA_VIDEO_PAGE, 0);
    bios_bda_write8(bios, BDA_VIDEO_MODE_REG, 0x29);     // text, 80 columns, blink on
    bios_bda_write16(bios, BDA_CRTC_BASE, 0x3D4);
    bios_bda_write8(bios, BDA_VIDEO_ROWS, 24);           // rows - 1
    bios_bda_write16(bios, BDA_CHAR_HEIGHT, 16);

    // cursor positions, timer ticks and overflow flag are already 0 from the clear
    bios->video = (BIOSVideo) { 
        .mode=3, .cols=80, .rows=25, 
        .active_page=0, .cursor_start=6, .cursor_end=7 
    };

    // Interrupt controllers, vector bases 08h and 70h
    // master, start initialisation
    io_write(&m->io, 0x20, SIZE_BYTE, 0x11);    
    io_write(&m->io, 0x21, SIZE_BYTE, 0x08);    // IRQ0-7 -> vectors 08h-0Fh
    io_write(&m->io, 0x21, SIZE_BYTE, 0x04);    // slave is on IRQ2
    io_write(&m->io, 0x21, SIZE_BYTE, 0x01);    // 8086 mode
    // slave: start initialisation
    io_write(&m->io, 0xA0, SIZE_BYTE, 0x11);    
    io_write(&m->io, 0xA1, SIZE_BYTE, 0x70);    // IRQ8-15 -> vectors 70h-77h
    io_write(&m->io, 0xA1, SIZE_BYTE, 0x02);    // cascade identity 2
    io_write(&m->io, 0xA1, SIZE_BYTE, 0x01);    // 8086 mode

    io_write(&m->io, 0x21, SIZE_BYTE, 0xB8);    // master mask, enable IRQ0, 1, 2, 6
    io_write(&m->io, 0xA1, SIZE_BYTE, 0xFF);    // slave mask, all disabled

    // Timer device
    // Set channel 0, square wave, divisor 65536 -> 18.2 Hz
    io_write(&m->io, 0x43, SIZE_BYTE, 0x36);
    io_write(&m->io, 0x40, SIZE_BYTE, 0x00);
    io_write(&m->io, 0x40, SIZE_BYTE, 0x00);

    // VGA device
    // Set blank 80x25 text, cursor at top left
    for(int cell=0; cell<2000; cell++)
        mem_write16(&m->mem, 0xB8000 + cell*2, 0x0720);        // space, grey on black

    io_write(&m->io, 0x3D4, SIZE_BYTE, 0x0E);  io_write(&m->io, 0x3D5, SIZE_BYTE, 0);   // cursor position high
    io_write(&m->io, 0x3D4, SIZE_BYTE, 0x0F);  io_write(&m->io, 0x3D5, SIZE_BYTE, 0);   // cursor position low

    bios_int19_bootstrap(bios, cpu);
}
/* True if the address is the first byte of one of our trap stubs. */
bool bios_is_entry_point(const BIOS *bios, u32 phys_addr) {
    u32 first = BIOS_ROM_BASE + BIOS_STUB_BASE;
    u32 last  = first + BIOS_STUB_COUNT;    // the catch-all stub sits right after the vector stubs
    if(phys_addr < first || phys_addr > last)
        return false;
    // Compare against every non-zero entry_points[] value.
    // This runs on every instruction fetched from F0000h-FFFFFh.
    // Checking the stub area's address range first is enough.
    for(int v=0; v<256; v++)
        if(bios->entry_points[v] != 0 && bios->entry_points[v] == phys_addr)
            return true;
    return false;
}
bool bios_vector_hooked(BIOS *bios, u8 vector) {
    u16 offset  = mem_read(&bios->m->mem, BIOS_IVT_BASE + vector*4, SIZE_WORD);
    u16 segment = mem_read(&bios->m->mem, BIOS_IVT_BASE + vector*4 + 2, SIZE_WORD);
    u16 ours = bios->entry_points[vector] - BIOS_ROM_BASE;
    return segment != BIOS_ROM_SEGMENT || offset != ours;
}
void bios_call_guest(BIOS *bios, CPU *cpu, u8 vector, u8 resume) {
    segment_load_real_mode(cpu, SEG_CS, BIOS_ROM_SEGMENT);
    cpu->eip = bios->entry_points[resume] - BIOS_ROM_BASE;
    cpu_deliver_real_mode(cpu, vector); // pushes FLAGS, CS, IP, and jumps through the IVT
    bios->skip_iret = true;
}
/* A CPU fault with no guest handler, report where it happened and stop the machine. */
void bios_fault(BIOS *bios, CPU *cpu, u8 vector) {
    // IP, CS, FLAGS of the faulting instruction
    u32 frame = cpu->seg[SEG_SS].base + cpu_get_reg(cpu, REG_ESP, SIZE_WORD);   
    u16 ip    = mem_read16(&bios->m->mem, frame + 0);
    u16 cs    = mem_read16(&bios->m->mem, frame + 2);
    u16 ax    = cpu_get_reg(cpu, REG_EAX, SIZE_WORD);
    u16 bx    = cpu_get_reg(cpu, REG_EBX, SIZE_WORD);
    u16 cx    = cpu_get_reg(cpu, REG_ECX, SIZE_WORD);
    u16 dx    = cpu_get_reg(cpu, REG_EDX, SIZE_WORD);
    const char *name = "";
    switch(vector) {
        case BIOS_INT_DIVIDE:     name = "divide error";       break;
        case BIOS_INT_INVALID_OP: name = "invalid opcode";     break;
        case BIOS_INT_NO_FPU:     name = "no coprocessor";     break;
        case BIOS_INT_IRQ4:       name = "stack fault";        break;
        case BIOS_INT_IRQ5:       name = "general protection"; break;
    }
    LOG(LOG_ERROR, LOGC_BIOS,
        "CPU exception %02Xh (%s) at %04X:%04X, AX=%04Xh BX=%04Xh CX=%04Xh DX=%04Xh, halted",
        vector, name, cs, ip, ax, bx, cx, dx);
    // No IRET, the saved flags would turn interrupts back on and a tick would run the fault again
    cpu->halted     = true;
    bios->skip_iret = true;
}
/* In-service register of the master PIC, one bit per line being handled */
static u8 pic_in_service(Machine *m) {
    io_write(&m->io, 0x20, SIZE_BYTE, 0x0B);    // next read of port 20h gives the in-service register
    u8 isr = io_read(&m->io, 0x20, SIZE_BYTE);
    io_write(&m->io, 0x20, SIZE_BYTE, 0x0A);    // back to the request register
    return isr;
}
/* Vectors 0Bh to 0Fh without a service, an unhandled interrupt, a CPU fault or a spurious one. */
void bios_unexpected_irq(BIOS *bios, CPU *cpu, u8 vector) {
    u8 line = vector - 0x08;    // 3, 4, 5 or 7
    u8 bit  = 1 << line;
    u8 isr  = pic_in_service(bios->m);

    // a real interrupt nobody handles
    if(isr & bit) {                             
        u8 mask = io_read(&bios->m->io, 0x21, SIZE_BYTE);
        io_write(&bios->m->io, 0x21, SIZE_BYTE, mask | bit);    // do not let it fire again
        io_write(&bios->m->io, 0x20, SIZE_BYTE, 0x60 | line);   // specific end-of-interrupt for this line
        LOG(LOG_WARN, LOGC_BIOS, "unexpected IRQ%d masked", line);
        return;
    }

    // not from the PIC, so from the CPU
    if(vector == 0x0C || vector == 0x0D) { 
        bios_fault(bios, cpu, vector);
        return;
    }
    
    // 0Bh or 0Fh with nothing in service
    LOG(LOG_WARN, LOGC_BIOS, "spurious IRQ%d", line);    
}
/* Run the C handler for the stub at phys_addr, then return to the caller with IRET. */
void bios_trap(BIOS *bios, u32 phys_addr) {
    CPU *cpu = &bios->m->cpu;
    // Find the vector whose entry point matches.
    int vector = -1;
    for(int v=0; v<256; v++) {
        if(bios->entry_points[v] != 0 && bios->entry_points[v] == phys_addr) {
            vector = v;
            break;
        }
    }
    if(vector == -1) return;    // vector not found
    // Clear skip_iret, count the trap, and dispatch on the vector to the right handler.
    (bios->trap_count)++;
    bios->skip_iret = false;
    bool handled = true;
    // Run the service
    switch(vector) {
        case BIOS_INT_TIMER_IRQ0:  bios_irq0_timer(bios, cpu);          break;
        case BIOS_INT_KBD_IRQ1:    bios_irq1_keyboard(bios, cpu);       break;
        case BIOS_INT_FLOPPY_IRQ6: bios_irq6_floppy(bios, cpu);         break;
        case BIOS_INT_VIDEO:       bios_int10_video(bios, cpu);         break;
        case BIOS_INT_EQUIPMENT:   bios_int11_equipment(bios, cpu);     break;
        case BIOS_INT_MEMSIZE:     bios_int12_memsize(bios, cpu);       break;
        case BIOS_INT_DISK:        bios_int13_disk(bios, cpu);          break;
        case BIOS_INT_SYSTEM:      bios_int15_system(bios, cpu);        break;
        case BIOS_INT_KEYBOARD:    bios_int16_keyboard(bios, cpu);      break;
        case BIOS_INT_BOOTSTRAP:   bios_int19_bootstrap(bios, cpu);     break;
        case BIOS_INT_TIME:        bios_int1a_time(bios, cpu);          break;
        case BIOS_INT_CTRL_BREAK:
        case BIOS_INT_USER_TICK:   break;                               // default is a plain IRET
        case BIOS_RESUME_IRQ0:     bios_irq0_resume(bios, cpu);         break;
        case BIOS_RESUME_IRQ1_KEY: bios_irq1_key_resume(bios, cpu);     break;
        case BIOS_RESUME_IRQ1_BRK: bios_irq1_break_resume(bios, cpu);   break;
        case BIOS_INT_MOUSE_IRQ12: bios_irq12_mouse(bios, cpu);         break;
        case BIOS_RESUME_IRQ12:    bios_irq12_resume(bios, cpu);        break;
        case 0x00: case 0x06: case 0x07:        
            bios_fault(bios, cpu, vector);
            break;
        case 0x0B: case 0x0C: case 0x0D: case 0x0F:  
            bios_unexpected_irq(bios, cpu, vector);
            break;
        default:    
            // the catch-all stub
            // bios_unhandled counts services_unhandled itself
            bios_unhandled(bios, cpu, vector); 
            handled = false;
            break;
    }
    // if vector is one of the vector cases
    if(handled) (bios->services_handled)++;
    // Return to the caller, unless the handler took over CS:IP
    if(!bios->skip_iret) cpu_iret(cpu, SIZE_WORD);   // operand size in bytes: 16-bit real-mode frame
}
/* Catch-all for vectors with no service: count it and log it, change nothing. */
void bios_unhandled(BIOS *bios, CPU *cpu, u8 vector) {
    // Count it
    (bios->services_unhandled)++;

    // Gather what helps you find the caller later
    u16 ax        = cpu_get_reg(cpu, REG_EAX, SIZE_WORD);
    u32 frame     = cpu->seg[SEG_SS].base + cpu_get_reg(cpu, REG_ESP, SIZE_WORD);    // SS:SP -> IP, CS, FLAGS
    u16 caller_ip = mem_read16(&bios->m->mem, frame + 0);
    u16 caller_cs = mem_read16(&bios->m->mem, frame + 2);

    // Log it
    LOG(LOG_WARN, LOGC_BIOS,
        "unhandled BIOS interrupt %02Xh, AX=%04Xh, called from %04X:%04X",
        vector, ax, caller_cs, caller_ip);
}
/* Set or clear CF in the FLAGS image the IRET will restore. */
void bios_set_carry(CPU *cpu, bool set) {
    // Locate the FLAGS word the INT pushed: SS:SP + 4
    u16 sp    = cpu_get_reg(cpu, REG_ESP, SIZE_WORD);
    u32 addr  = cpu->seg[SEG_SS].base + ((sp + 4) & 0xFFFF);

    // Read it, change one bit, write it back
    u16 flags = mem_read16(cpu->mem, addr);
    if(set)
        flags = flags | EFLAGS_CF;
    else
        flags = flags & ~EFLAGS_CF;
    mem_write16(cpu->mem, addr, flags);
}
/* Set or clear ZF in the FLAGS image the IRET will restore. */
void bios_set_zero(CPU *cpu, bool set) {
    // Locate the FLAGS word the INT pushed: SS:SP + 4
    u16 sp    = cpu_get_reg(cpu, REG_ESP, SIZE_WORD);
    u32 addr  = cpu->seg[SEG_SS].base + ((sp + 4) & 0xFFFF);

    // Read it, change one bit, write it back
    u16 flags = mem_read16(cpu->mem, addr);
    if(set)
        flags = flags | EFLAGS_ZF;
    else
        flags = flags & ~EFLAGS_ZF;
    mem_write16(cpu->mem, addr, flags);
}
/* Read from BIOS data area field (8-bits). offset is relative to 0040:0000. */
u8 bios_bda_read8(BIOS *bios, u16 offset) {
    return mem_read8(&bios->m->mem, BIOS_BDA_BASE + offset);
}
/* Read from BIOS data area field (16-bits). offset is relative to 0040:0000. */
u16 bios_bda_read16(BIOS *bios, u16 offset) {
    return mem_read16(&bios->m->mem, BIOS_BDA_BASE + offset);
}
/* Write to BIOS data area field (8-bits). offset is relative to 0040:0000. */
void bios_bda_write8(BIOS *bios, u16 offset, u8 value) {
    mem_write8(&bios->m->mem, BIOS_BDA_BASE + offset, value);
}
/* Write to BIOS data area field (16-bits). offset is relative to 0040:0000. */
void bios_bda_write16(BIOS *bios, u16 offset, u16 value) {
    mem_write16(&bios->m->mem, BIOS_BDA_BASE + offset, value);
}
/* Write to BIOS data area field (32-bits). offset is relative to 0040:0000. */
void bios_bda_write32(BIOS *bios, u16 offset, u32 value) {
    mem_write32(&bios->m->mem, BIOS_BDA_BASE + offset, value);
}
