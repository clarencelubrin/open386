// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* BIOS System Services *********************************************
 * @file bios_system.c
 * @author Lubrin, Clarence, U.
 * @details INT 11h/12h/15h: equipment, conventional memory, E820h/E801h/88h memory map, A20 (2401h), wait 86h.
 */
#include "bios/bios.h"
#include "machine/machine.h"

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
            
        // AH = 86h with CF set is the standard "function not supported" answer
        default:
            LOG(LOG_WARN, LOGC_BIOS, "INT 15h: unsupported function AX=%04Xh", ax);
            cpu_set_reg(cpu, REG_AH, SIZE_BYTE, 0x86);
            bios_set_carry(cpu, true);
            break;
    }
}
