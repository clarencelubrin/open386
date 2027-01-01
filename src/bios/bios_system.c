// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* BIOS System Services *********************************************
 * @file bios_system.c
 * @author Lubrin, Clarence, U.
 * @details INT 11h/12h/15h: equipment, conventional memory, E820h/E801h/88h memory map, A20 (2401h), wait 86h.
 */
#include "bios/bios.h"
#include "machine/machine.h"
#include "cpu/memaccess.h"

/* Read the 8042 command byte, controller command 20h. */
static u8 kbc_read_command_byte(BIOS *bios) {
    io_write(&bios->m->io, 0x64, SIZE_BYTE, 0x20);
    return io_read(&bios->m->io, 0x60, SIZE_BYTE);
}
/* Write the 8042 command byte, controller command 60h. */
static void kbc_write_command_byte(BIOS *bios, u8 value) {
    io_write(&bios->m->io, 0x64, SIZE_BYTE, 0x60);
    io_write(&bios->m->io, 0x60, SIZE_BYTE, value);
}
/* Take one reply byte from the mouse. False when the byte waiting at port 60h is not from the mouse. */
static bool mouse_read(BIOS *bios, u8 *byte) {
    // A keyboard byte must stay where it is for IRQ1, reading it here would lose the key
    u8 status = io_read(&bios->m->io, 0x64, SIZE_BYTE);
    if((status & (KBD_STATUS_OBF | KBD_STATUS_AUXB)) != (KBD_STATUS_OBF | KBD_STATUS_AUXB))
        return false;
    *byte = io_read(&bios->m->io, 0x60, SIZE_BYTE);
    return true;
}
/* Send one byte to the mouse and take its acknowledge. Every byte needs its own D4h prefix. */
static bool mouse_command(BIOS *bios, u8 byte) {
    u8 ack = 0;
    io_write(&bios->m->io, 0x64, SIZE_BYTE, 0xD4);
    io_write(&bios->m->io, 0x60, SIZE_BYTE, byte);
    return mouse_read(bios, &ack) && ack == 0xFA;
}
/* Reset the mouse: acknowledge, then the self-test result AAh and the device id 00h. */
static bool mouse_reset(BIOS *bios, u8 *result, u8 *id) {
    if(!mouse_command(bios, 0xFF)) return false;
    if(!mouse_read(bios, result) || !mouse_read(bios, id)) return false;
    // A new packet starts with the next byte
    bios->mouse_have = 0;
    return true;
}
/* INT 11h: return the equipment word from the BDA in AX. */
void bios_int11_equipment(BIOS *bios, CPU *cpu) {
    // The equipment word was written by POST: floppy present, coprocessor, video type
    // This service takes no input and reports no error, so CF is left alone
    u16 equipment = bios_bda_read16(bios, BDA_EQUIPMENT);
    cpu_set_reg(cpu, REG_EAX, SIZE_WORD, equipment);
}
/* INT 12h: return conventional memory in KiB from the BDA in AX. */
void bios_int12_memsize(BIOS *bios, CPU *cpu) {
    // Memory below 640 KiB, as stored by POST
    // Read from the BDA and not from bios->base_mem_kb, a guest may lower it to reserve memory
    u16 memory_kb = bios_bda_read16(bios, BDA_MEMORY_KB);
    cpu_set_reg(cpu, REG_EAX, SIZE_WORD, memory_kb);
}
/* INT 15h AH=C2h: the PS/2 mouse services */
static void bios_int15_c2(BIOS *bios, CPU *cpu) {
    IOBus *io = &bios->m->io;
    u8 al = cpu_get_reg(cpu, REG_AL, SIZE_BYTE);
    u8 bh = cpu_get_reg(cpu, REG_BH, SIZE_BYTE);

    // Status codes: 00h done, 01h bad function, 02h bad input, 03h interface error, 05h no handler
    u8 status = 0x00;

    // A keyboard byte waiting at port 60h belongs to IRQ1
    // Reading the command byte would overwrite it, so the call is refused and the key is kept
    // Mouse bytes left from before are dropped, the answers below must be the next thing read
    for(int i = 0; i < 64; i++) {
        u8 waiting = io_read(io, 0x64, SIZE_BYTE);
        if(!(waiting & KBD_STATUS_OBF)) break;
        if(!(waiting & KBD_STATUS_AUXB)) {
            cpu_set_reg(cpu, REG_AH, SIZE_BYTE, 0x03);
            bios_set_carry(cpu, true);
            return;
        }
        io_read(io, 0x60, SIZE_BYTE);
        bios->mouse_have = 0;
    }

    // While commands are exchanged the mouse port is open and its interrupt is off
    // Otherwise each reply byte would raise IRQ12 and be taken for part of a movement packet
    // cb is written back on the way out, a function that changes the mouse state changes cb
    u8 cb = kbc_read_command_byte(bios);
    kbc_write_command_byte(bios, cb & ~(KBD_CMDBYTE_AUX_INT | KBD_CMDBYTE_AUX_DIS));

    switch(al) {
        // Enable or disable the mouse
        // BH = 1 or 0
        case 0x00: {
            if(bh > 1) {
                status = 0x02;
                break;
            }
            if(bh == 1) {
                // Nothing to call yet
                if(bios->mouse_handler_seg == 0 && bios->mouse_handler_off == 0) {
                    status = 0x05;
                    break;
                }
                if(!mouse_command(bios, 0xF4)) {
                    status = 0x03;
                    break;
                }
                cb = (cb | KBD_CMDBYTE_AUX_INT) & ~KBD_CMDBYTE_AUX_DIS;

                // Unmask IRQ12 on the slave and the cascade line on the master
                io_write(io, 0xA1, SIZE_BYTE, io_read(io, 0xA1, SIZE_BYTE) & ~0x10u);
                io_write(io, 0x21, SIZE_BYTE, io_read(io, 0x21, SIZE_BYTE) & ~0x04u);
            }
            else {
                if(!mouse_command(bios, 0xF5)) {
                    status = 0x03;
                    break;
                }
                cb &= ~KBD_CMDBYTE_AUX_INT;
            }
            bios->mouse_have = 0;
            break;
        }

        // Reset
        // BH = device id and BL = AAh on return
        case 0x01: {
            u8 result = 0, id = 0;
            if(!mouse_reset(bios, &result, &id)) {
                status = 0x03;
                break;
            }
            // A reset mouse reports nothing until it is enabled again
            cb &= ~KBD_CMDBYTE_AUX_INT;
            cpu_set_reg(cpu, REG_EBX, SIZE_WORD, (u16)((id << 8) | result));
            break;
        }

        // Sample rate
        // BH = 0 to 6 picks the reports per second
        case 0x02: {
            static const u8 rates[7] = {10, 20, 40, 60, 80, 100, 200};
            if(bh > 6) {
                status = 0x02;
                break;
            }
            // The command, then its argument
            if(!mouse_command(bios, 0xF3) || !mouse_command(bios, rates[bh]))
                status = 0x03;
            break;
        }

        // Resolution, 
        // BH = 0 to 3 for 1, 2, 4 or 8 counts per millimeter
        case 0x03: {
            if(bh > 3) {
                status = 0x02;
                break;
            }
            if(!mouse_command(bios, 0xE8) || !mouse_command(bios, bh))
                status = 0x03;
            break;
        }

        // Device type
        // BH = the id byte on return
        case 0x04: {
            u8 id = 0;
            if(!mouse_command(bios, 0xF2) || !mouse_read(bios, &id)) {
                status = 0x03;
                break;
            }
            cpu_set_reg(cpu, REG_BH, SIZE_BYTE, id);
            break;
        }

        // Initialise
        // BH = packet size, a PS/2 mouse sends 3 bytes
        case 0x05: {
            u8 result = 0, id = 0;
            if(bh != 3) {
                status = 0x02;
                break;
            }
            if(!mouse_reset(bios, &result, &id)) {
                status = 0x03;
                break;
            }
            cb &= ~KBD_CMDBYTE_AUX_INT;
            break;
        }

        // Extended commands
        // BH = 0 status, 1 scaling 1:1, 2 scaling 2:1
        case 0x06: {
            if(bh == 0) {
                // Three bytes follow the acknowledge: status, resolution, sample rate
                u8 state = 0, resolution = 0, rate = 0;
                if(!mouse_command(bios, 0xE9) || !mouse_read(bios, &state) ||
                   !mouse_read(bios, &resolution) || !mouse_read(bios, &rate)) {
                    status = 0x03;
                    break;
                }
                cpu_set_reg(cpu, REG_BL, SIZE_BYTE, state);
                cpu_set_reg(cpu, REG_CL, SIZE_BYTE, resolution);
                cpu_set_reg(cpu, REG_DL, SIZE_BYTE, rate);
            }
            else if(bh == 1 || bh == 2) {
                if(!mouse_command(bios, bh == 1 ? 0xE6 : 0xE7))
                    status = 0x03;
            }
            else
                status = 0x02;
            break;
        }

        // Set the handler the BIOS calls with each packet
        // ES:BX, 0:0 removes it
        case 0x07:
            bios->mouse_handler_seg = cpu->seg[SEG_ES].selector;
            bios->mouse_handler_off = cpu_get_reg(cpu, REG_EBX, SIZE_WORD);
            break;

        default:
            status = 0x01;
            break;
    }

    // Put the command byte back, with the changes the function made
    kbc_write_command_byte(bios, cb);

    // AH returns the status, CF is set on an error.
    cpu_set_reg(cpu, REG_AH, SIZE_BYTE, status);
    bios_set_carry(cpu, status != 0x00);
}
/* End of interrupt for a line on the slave PIC: the slave first, then the cascade line on the master. */
static void mouse_end_of_interrupt(BIOS *bios) {
    io_write(&bios->m->io, 0xA0, SIZE_BYTE, 0x20);
    io_write(&bios->m->io, 0x20, SIZE_BYTE, 0x20);
}
/* IRQ12 on vector 74h: collect one byte of a movement packet, call the guest's handler with a whole one. */
void bios_irq12_mouse(BIOS *bios, CPU *cpu) {
    IOBus *io = &bios->m->io;

    // Fetch the byte
    // An interrupt with no mouse byte waiting has nothing to collect
    u8 waiting = io_read(io, 0x64, SIZE_BYTE);
    if((waiting & (KBD_STATUS_OBF | KBD_STATUS_AUXB)) != (KBD_STATUS_OBF | KBD_STATUS_AUXB)) {
        mouse_end_of_interrupt(bios);
        return;
    }
    u8 byte = io_read(io, 0x60, SIZE_BYTE);

    // Bit 3 is always set in the first byte of a packet
    // A byte without it cannot start one, dropping it brings a stream that lost a byte back in step
    if(bios->mouse_have == 0 && !(byte & 0x08)) {
        mouse_end_of_interrupt(bios);
        return;
    }
    bios->mouse_packet[bios->mouse_have++] = byte;

    // The packet is not whole yet
    if(bios->mouse_have < 3) {
        mouse_end_of_interrupt(bios);
        return;
    }
    bios->mouse_have = 0;

    // Nobody to give it to
    if(bios->mouse_handler_seg == 0 && bios->mouse_handler_off == 0) {
        mouse_end_of_interrupt(bios);
        return;
    }

    // Keep the interrupted program's registers on its own stack, the handler may use any of them
    cpu_push(cpu, cpu_get_reg(cpu, REG_EAX, SIZE_WORD), SIZE_WORD);
    cpu_push(cpu, cpu_get_reg(cpu, REG_ECX, SIZE_WORD), SIZE_WORD);
    cpu_push(cpu, cpu_get_reg(cpu, REG_EDX, SIZE_WORD), SIZE_WORD);
    cpu_push(cpu, cpu_get_reg(cpu, REG_EBX, SIZE_WORD), SIZE_WORD);
    cpu_push(cpu, cpu_get_reg(cpu, REG_EBP, SIZE_WORD), SIZE_WORD);
    cpu_push(cpu, cpu_get_reg(cpu, REG_ESI, SIZE_WORD), SIZE_WORD);
    cpu_push(cpu, cpu_get_reg(cpu, REG_EDI, SIZE_WORD), SIZE_WORD);
    cpu_push(cpu, cpu->seg[SEG_DS].selector, SIZE_WORD);
    cpu_push(cpu, cpu->seg[SEG_ES].selector, SIZE_WORD);

    // The handler is a far procedure with four words of arguments: status, X, Y and a zero
    // It leaves them on the stack, the resume step takes them off
    cpu_push(cpu, bios->mouse_packet[0], SIZE_WORD);
    cpu_push(cpu, bios->mouse_packet[1], SIZE_WORD);
    cpu_push(cpu, bios->mouse_packet[2], SIZE_WORD);
    cpu_push(cpu, 0x0000, SIZE_WORD);

    // Its far return lands on the resume stub
    cpu_push(cpu, BIOS_ROM_SEGMENT, SIZE_WORD);
    cpu_push(cpu, bios->entry_points[BIOS_RESUME_IRQ12] - BIOS_ROM_BASE, SIZE_WORD);

    // Enter the handler, interrupts stay off as the interrupt left them
    // The end of interrupt waits until it returns, so a second packet cannot nest inside it
    segment_load_real_mode(cpu, SEG_CS, bios->mouse_handler_seg);
    cpu->eip = bios->mouse_handler_off;
    bios->skip_iret = true;
}
/* IRQ12 after the guest's mouse handler has returned: drop its arguments, restore, acknowledge. */
void bios_irq12_resume(BIOS *bios, CPU *cpu) {
    // The four argument words
    u16 sp = cpu_get_reg(cpu, REG_ESP, SIZE_WORD);
    cpu_set_reg(cpu, REG_ESP, SIZE_WORD, (u16)(sp + 8));

    // The interrupted program's registers, in the reverse of the order they were kept
    segment_load_real_mode(cpu, SEG_ES, cpu_pop(cpu, SIZE_WORD));
    segment_load_real_mode(cpu, SEG_DS, cpu_pop(cpu, SIZE_WORD));
    cpu_set_reg(cpu, REG_EDI, SIZE_WORD, cpu_pop(cpu, SIZE_WORD));
    cpu_set_reg(cpu, REG_ESI, SIZE_WORD, cpu_pop(cpu, SIZE_WORD));
    cpu_set_reg(cpu, REG_EBP, SIZE_WORD, cpu_pop(cpu, SIZE_WORD));
    cpu_set_reg(cpu, REG_EBX, SIZE_WORD, cpu_pop(cpu, SIZE_WORD));
    cpu_set_reg(cpu, REG_EDX, SIZE_WORD, cpu_pop(cpu, SIZE_WORD));
    cpu_set_reg(cpu, REG_ECX, SIZE_WORD, cpu_pop(cpu, SIZE_WORD));
    cpu_set_reg(cpu, REG_EAX, SIZE_WORD, cpu_pop(cpu, SIZE_WORD));

    // Only the acknowledge is left, the IRET that follows returns to the interrupted program
    mouse_end_of_interrupt(bios);
}
/* INT 15h: memory size queries, A20 control and wait. */
void bios_int15_system(BIOS *bios, CPU *cpu) {
    Machine *m = bios->m;

    // Older functions are selected by AH alone, newer ones by the whole of AX
    u16 ax = cpu_get_reg(cpu, REG_EAX, SIZE_WORD);
    u8  ah = ax >> 8;

    // Functions selected by the whole of AX
    switch(ax) {
        // Memory map, one entry per call
        // The caller asks for entry number EBX and supplies a buffer at ES:DI
        // EBX returns the next entry number, or 0 after the last one
        case 0xE820: {
            u32 signature = cpu_get_reg(cpu, REG_EDX, SIZE_DWORD);  // must be "SMAP"
            u32 index     = cpu_get_reg(cpu, REG_EBX, SIZE_DWORD);  // which entry, 0 on the first call
            u32 size      = cpu_get_reg(cpu, REG_ECX, SIZE_DWORD);  // caller's buffer size
            u16 di        = cpu_get_reg(cpu, REG_EDI, SIZE_WORD);

            if(signature != BIOS_E820_SIGNATURE || index >= bios->e820_count || size < BIOS_E820_ENTRY_SIZE) {
                cpu_set_reg(cpu, REG_AH, SIZE_BYTE, 0x86);
                bios_set_carry(cpu, true);
                return;
            }

            // Written field by field: the C struct is 24 bytes with padding, the guest expects 20
            const E820Entry *e = &bios->e820[index];
            u32 dest = cpu->seg[SEG_ES].base + di;
            mem_write32(&m->mem, dest +  0, (u32)(e->base));            // base, low half
            mem_write32(&m->mem, dest +  4, (u32)(e->base >> 32));      // base, high half
            mem_write32(&m->mem, dest +  8, (u32)(e->length));          // length, low half
            mem_write32(&m->mem, dest + 12, (u32)(e->length >> 32));    // length, high half
            mem_write32(&m->mem, dest + 16, e->type);

            u32 next = index + 1;
            if(next >= bios->e820_count)
                next = 0;                                               // 0 = that was the last entry

            cpu_set_reg(cpu, REG_EAX, SIZE_DWORD, BIOS_E820_SIGNATURE); // "SMAP" echoed back
            cpu_set_reg(cpu, REG_ECX, SIZE_DWORD, BIOS_E820_ENTRY_SIZE);// bytes written
            cpu_set_reg(cpu, REG_EBX, SIZE_DWORD, next);
            bios_set_carry(cpu, false);
            return;
        }

        // Memory above 1 MiB, in two pieces
        // AX/CX = KiB from 1 MiB to 16 MiB (at most 3C00h = 15 MiB)
        // BX/DX = 64 KiB blocks above 16 MiB
        case 0xE801: {
            u32 ext_kb  = bios->ext_mem_kb;
            u16 below16 = (ext_kb > 0x3C00) ? 0x3C00 : ext_kb;
            u16 above16 = (ext_kb > 0x3C00) ? (ext_kb - 0x3C00) / 64 : 0;

            cpu_set_reg(cpu, REG_EAX, SIZE_WORD, below16);
            cpu_set_reg(cpu, REG_ECX, SIZE_WORD, below16);
            cpu_set_reg(cpu, REG_EBX, SIZE_WORD, above16);
            cpu_set_reg(cpu, REG_EDX, SIZE_WORD, above16);
            bios_set_carry(cpu, false);
            return;
        }

        // A20 gate off (2400h) / on (2401h)
        // A boot loader switches it on before entering protected mode
        case 0x2400:
        case 0x2401:
            mem_set_a20(&m->mem, ax == 0x2401);
            cpu_set_reg(cpu, REG_AH, SIZE_BYTE, 0x00);
            bios_set_carry(cpu, false);
            return;

        // Query the A20 gate, AL = 1 if it is on
        case 0x2402:
            cpu_set_reg(cpu, REG_AL, SIZE_BYTE, mem_get_a20(&m->mem) ? 1 : 0);
            cpu_set_reg(cpu, REG_AH, SIZE_BYTE, 0x00);
            bios_set_carry(cpu, false);
            return;

        // Which A20 methods exist
        case 0x2403:
            cpu_set_reg(cpu, REG_EBX, SIZE_WORD, 0x0003);   // keyboard controller and port 92h
            cpu_set_reg(cpu, REG_AH,  SIZE_BYTE, 0x00);
            bios_set_carry(cpu, false);
            return;
        
        default:
            break;
    }

    // Functions selected by AH alone
    switch(ah) {
        // Extended memory size, KiB above 1 MiB in AX
        // The answer is 16 bits wide, so it tops out at about 64 MiB
        case 0x88: {
            u32 ext_kb = bios->ext_mem_kb;
            if(ext_kb > 0xFFFF)
                ext_kb = 0xFFFF;
            cpu_set_reg(cpu, REG_EAX, SIZE_WORD, ext_kb);
            bios_set_carry(cpu, false);
            break;
        }

        // Wait CX:DX microseconds
        // Returning at once is harmless, the guest just runs faster than it expects
        case 0x86:
            bios_set_carry(cpu, false);
            break;

        // Keyboard intercept
        // process the key, AX unchanged
        case 0x4F:
            bios_set_carry(cpu, true);
            break;
        
        // Mouse interrupt
        case 0xC2:
            bios_int15_c2(bios, cpu);
            break;
        
        // AH = 86h with CF set is the standard "function not supported" answer
        default:
            LOG(LOG_WARN, LOGC_BIOS, "INT 15h: unsupported function AX=%04Xh", ax);
            cpu_set_reg(cpu, REG_AH, SIZE_BYTE, 0x86);
            bios_set_carry(cpu, true);
            break;
    }
}
