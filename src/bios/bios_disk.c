// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* BIOS Disk Services *********************************************
 * @file bios_disk.c
 * @author Lubrin, Clarence, U.
 * @details INT 13h diskette services.
 */
#include "bios/bios.h"
#include "machine/machine.h"
#include "dev/cmos.h"
#include <string.h>

/* The INT 13h status for a result of the direct read and write functions of the floppy device */
static u8 disk_status(int code) {
    switch(code) {
        case FDC_DIRECT_OK:           return 0;
        case FDC_DIRECT_NO_DISK:      return 0x80;  // not ready
        case FDC_DIRECT_BAD_ADDRESS:  return 0x04;  // sector not found
        case FDC_DIRECT_PROTECTED:    return 0x03;  // write protected
        case FDC_DIRECT_NO_DRIVE:     return 0x01;  // invalid parameter
        case FDC_DIRECT_IO:           return 0x20;  // controller failure
    }
    return 0xFF;
}
/* Read, write or verify AL sectors at the CHS in the registers, sets AL to the sectors moved and returns the status */
static u32 disk_transfer(BIOS *bios, CPU *cpu, u8 op) {
    u8 al = cpu_get_reg(cpu, REG_AL, SIZE_BYTE);
    u8 ch = cpu_get_reg(cpu, REG_CH, SIZE_BYTE);       
    u8 cl = cpu_get_reg(cpu, REG_CL, SIZE_BYTE);
    u8 dh = cpu_get_reg(cpu, REG_DH, SIZE_BYTE);      
    u8 dl = cpu_get_reg(cpu, REG_DL, SIZE_BYTE);
    u16 bx = cpu_get_reg(cpu, REG_EBX, SIZE_WORD);
    
    Machine *m = bios->m;
    // Find the drive DL refers to
    FDCDrive *disk = NULL;
    if(dl < 2 && m->fdc.drives[dl].present)
        disk = &m->fdc.drives[dl];
    u32 status = 0x00;

    // op is the AH value, 02h read, 03h write, 04h verify
    u8 count = al;
    u8 head  = dh;
    u8 sector = cl & 0x3F;                      // 1-based
    u16 cylinder = ch | ((cl & 0xC0) << 2);     // CL bits 7-6 are cylinder bits 9-8

    u8 done = 0;
    if(dl < 2 && !m->fdc.drives[dl].present)
        status = 0x80;      // no disk in the drive
    else if(disk == NULL)
        status = 0x01;
    else if(count == 0)
        status = 0x01;
    else if(cylinder >= disk->cylinders || head >= disk->heads ||
            sector == 0 || sector > disk->sectors)
        status = 0x04;      // sector not found
    else if (bx + count * 512 > 0x10000)
        status = 0x09;      // would run past the segment end
    else {
        // Perform the direct read, write or verify of the sectors
        // using the cylinder, head, sector parameters from the registers
        // one sector at a time until the desired count is done.
        while(done < count) {
            u8 buffer[512];
            u32 addr = cpu->seg[SEG_ES].base + ((bx + done * 512) & 0xFFFF);
            int code = FDC_DIRECT_OK;

            switch(op) {
                // Read disk sector
                case 0x02: {
                    code = fdc_read_sectors_direct(&m->fdc, dl, cylinder, head, sector, 1, buffer);
                    if(code == FDC_DIRECT_OK)
                        mem_write_block(&m->mem, addr, buffer, 512);
                    break;
                }
                // Write disk sector
                case 0x03: {
                    mem_read_block(&m->mem, addr, buffer, 512);
                    code = fdc_write_sectors_direct(&m->fdc, dl, cylinder, head, sector, 1, buffer);
                    break;
                }
                // Verify disk sector
                case 0x04: {
                    // nothing moves
                    break;
                }
            }

            if(code != FDC_DIRECT_OK) {
                status = disk_status(code);
                break;
            }
            done++;

            // step to the next sector on the disk
            // iterate the sector, head, and cylinder geometry of the floppy
            sector++;
            if(sector > disk->sectors) { 
                sector = 1;
                head++;
            }
            if(head >= disk->heads) {
                head = 0;
                cylinder++;
            }
            if(cylinder >= disk->cylinders && done < count) {
                status = 0x04;
                break;
            }
        }
    }
    cpu_set_reg(cpu, REG_AL, SIZE_BYTE, done);   // sectors actually transferred
    return status;
}
/* Fill the track at CH, DH with the fill byte after checking the AL address fields at ES:BX, returns the status */
static u32 disk_format(BIOS *bios, CPU *cpu, FDCDrive *disk) {
    Machine *m = bios->m;

    u8 count    = cpu_get_reg(cpu, REG_AL, SIZE_BYTE);
    u8 cylinder = cpu_get_reg(cpu, REG_CH, SIZE_BYTE);
    u8 head     = cpu_get_reg(cpu, REG_DH, SIZE_BYTE);
    u8 dl       = cpu_get_reg(cpu, REG_DL, SIZE_BYTE);
    u16 bx      = cpu_get_reg(cpu, REG_EBX, SIZE_WORD);
    u32 es_base = cpu->seg[SEG_ES].base;

    // Validate the disk to be formatted
    if(dl >= 2)      return 0x01;    // floppy only, hard disk later
    if(disk == NULL) return 0x80;
    if(count == 0)   return 0x01;
    if(cylinder >= disk->cylinders || head >= disk->heads) return 0x04;
    if(count != disk->sectors)   return 0x04;   // the image has a fixed track length
    if(bx + count * 4 > 0x10000) return 0x09;   // field buffer runs past the segment

    // Check every address field at ES:BX before anything is written
    for(u8 i=0; i<count; i++) {
        u32 addr = es_base + ((bx + i * 4) & 0xFFFF);
        u8 c = mem_read8(cpu->mem, addr + 0); // cylinder
        u8 h = mem_read8(cpu->mem, addr + 1); // head
        u8 r = mem_read8(cpu->mem, addr + 2); // sector number, 1-based
        u8 n = mem_read8(cpu->mem, addr + 3); // size code, 02h is 512 bytes
        if(c != cylinder || h != head || r == 0 || r > disk->sectors || n != 0x02)
            return 0x04;
    }

    // Fill byte
    u16 table_off = mem_read16(cpu->mem, 0x1E * 4);     // vector 1Eh is a data pointer
    u16 table_seg = mem_read16(cpu->mem, 0x1E * 4 + 2);
    u8 fill = mem_read8(cpu->mem, (u32)table_seg * 16 + ((table_off + 8) & 0xFFFF));

    u8 buffer[512];
    memset(buffer, fill, 512);
    for(u8 sector = 1; sector <= disk->sectors; sector++) {
        int code = fdc_write_sectors_direct(&m->fdc, dl, cylinder, head, sector, 1, buffer);
        if(code != FDC_DIRECT_OK)
            return disk_status(code);   // 03h on a protected disk
    }
    return 0x00;
}
/* INT 13h: diskette reset, status, CHS read, parameters, extensions check. */
void bios_int13_disk(BIOS *bios, CPU *cpu) {
    // BIOS Interrupt 13h: Diskette
    // Provides access to diskette drives
    Machine *m = bios->m;

    // Unpack the registers
    u8 al = cpu_get_reg(cpu, REG_AL, SIZE_BYTE);
    u8 ah = cpu_get_reg(cpu, REG_AH, SIZE_BYTE);    // diskette function operation
    u8 dl = cpu_get_reg(cpu, REG_DL, SIZE_BYTE);
    u8 ch = cpu_get_reg(cpu, REG_CH, SIZE_BYTE);
    u8 cl = cpu_get_reg(cpu, REG_CL, SIZE_BYTE);

    // Find the drive DL refers to
    FDCDrive *disk = NULL;
    if(dl < 2 && m->fdc.drives[dl].present)
        disk = &m->fdc.drives[dl];

    u32 status = 0x00;

    u8 types = cmos_get_floppy_type(&m->cmos);  // A in high nibble, B in low nibble
    u8 type = (dl == 0) ? types >> 4 : types & 0x0F;
    // Check if the drive is fitted
    bool exists = dl < 2 && type != 0;

    // Execute according to diskette functions
    switch(ah) {
        // Reset disk system
        case 0x00:
            if(disk == NULL && dl >= 0x80)
                status = 0x01;              // no hard disks here
            else if(disk != NULL)
                disk->disk_changed = false; // only when a disk is in the drive
            break;
        // Read the status of the last operation
        case 0x01:
            status = bios_bda_read8(bios, BDA_FLOPPY_STATUS);
            break;
        // Read, write, verify desired sectors into memory
        case 0x02: case 0x03: case 0x04:
            status = disk_transfer(bios, cpu, ah);
            break;
        // Format disk
        case 0x05:
            status = disk_format(bios, cpu, disk);
            break;
        // Read drive parameters
        case 0x08:
            if(disk == NULL) {
                status = 0x01;
                break;
            }
            u16 max_cyl = disk->cylinders - 1;
            cpu_set_reg(cpu, REG_AL, SIZE_BYTE, 0);
            // BH = 0, BL = type (4 = 1.44 MB)
            cpu_set_reg(cpu, REG_EBX, SIZE_WORD, type);
            cpu_set_reg(cpu, REG_CH, SIZE_BYTE, max_cyl & 0xFF);
            cpu_set_reg(cpu, REG_CL, SIZE_BYTE, disk->sectors | ((max_cyl >> 8) << 6));
            cpu_set_reg(cpu, REG_DH, SIZE_BYTE, disk->heads - 1);
            // number of present floppy entries in disks[]
            cpu_set_reg(cpu, REG_DL, SIZE_BYTE, 1); 

            segment_load_real_mode(cpu, SEG_ES, BIOS_ROM_SEGMENT);
            cpu_set_reg(cpu, REG_EDI, SIZE_WORD, BIOS_DISKETTE_TABLE);
            break;
        // Get drive type
        case 0x15: {
            u8 kind = exists ? 0x02 : 0x00;  // 0x02 floppy with change line, 0x00 no such drive
            // For success, AH represents the type code
            bios_bda_write8(bios, BDA_FLOPPY_STATUS, 0x00);
            cpu_set_reg(cpu, REG_AH, SIZE_BYTE, kind);
            bios_set_carry(cpu, 0);
            return;
        }
        // Detect disk change
        case 0x16: {
            if(!exists)
                status = 0x80;  // drive not ready or not present
            else if(disk == NULL || disk->disk_changed)
                status = 0x06;  // change line active
            break;
        }
        // Set disk type
        case 0x17: {
            u8 kind = al;
            bool ok = (type == 1 && kind == 0x01)                       // 360K disk in a 360K drive
                    || (type == 2 && (kind == 0x02 || kind == 0x03))    // 360K or 1.2M disk in a 1.2M drive
                    || ((type == 3 || type == 4) && kind == 0x04);      // 720K disk in a 3.5 inch drive 
            
            if(!exists || !ok)
                status = 0x01;
            break;
        }
        // Set media type
        case 0x18: {
            u16 max_cyl = ch | ((cl & 0xC0) << 2);  // highest cylinder number
            u8 sectors = cl & 0x3F;                 // sectors per track

            if(!exists)
                status = 0x01;
            else if(disk == NULL)
                status = 0x80;
            else if(max_cyl != disk->cylinders - 1 || sectors != disk->sectors)
                status = 0x0C;  // media type not supported
            else {
                segment_load_real_mode(cpu, SEG_ES, BIOS_ROM_SEGMENT);
                cpu_set_reg(cpu, REG_EDI, SIZE_WORD, BIOS_DISKETTE_TABLE);
            }
            break;
        }
        // Extensions installation check
        case 0x41:
            status = 0x01;  // "not supported", caller falls back to CHS
            break;
        // Unknown/currently unsupported function handler
        default:
            LOG(LOG_WARN, LOGC_BIOS, "INT 13h: unsupported function %02Xh", ah);
            status = 0x01;
            break;
    }

    bios_bda_write8(bios, BDA_FLOPPY_STATUS, status);
    cpu_set_reg(cpu, REG_AH, SIZE_BYTE, status);
    bios_set_carry(cpu, status != 0);
}
/* IRQ6: note that the controller interrupted, then acknowledge the PIC. */
void bios_irq6_floppy(BIOS *bios, CPU *cpu) {
    Machine *m = bios->m;
    // Record that the floppy controller is interrupted
    u8 flags = bios_bda_read8(bios, BDA_FLOPPY_RECAL);
    flags |= 0x80;  // bit 7 set to indicate interrupt occured
    bios_bda_write8(bios, BDA_FLOPPY_RECAL, flags);

    // Indicate end-of-interrupt to the master PIC
    io_write(&m->io, 0x20, 1, 0x20);
}
/* INT 19h: load the first sector of a boot drive to 0000:7C00 and jump to it. */
void bios_int19_bootstrap(BIOS *bios, CPU *cpu) {
    Machine *m = bios->m;

    // Try each drive in the boot order
    for(int i=0; i<2; i++) {
        u8 drive = bios->boot_order[i];

        // only floppies exist for now
        if(drive >= 2 || !m->fdc.drives[drive].present)
            continue;

        // Read cylinder 0, head 0, sector 1 into a host buffer
        u8 sector[512];
        if(fdc_read_sectors_direct(&m->fdc, drive, 0, 0, 1, 1, sector) != 0)
            continue;

        // A bootable sector ends with 55h, AAh
        if(sector[510] != 0x55 || sector[511] != 0xAA)
            continue;

        // Place it at 0000:7C00
        mem_write_block(&m->mem, 0x7C00, sector, 512);

        // Hand over the CPU
        segment_load_real_mode(cpu, SEG_CS, BIOS_BOOT_SEGMENT);     // 0000h
        cpu->eip = BIOS_BOOT_OFFSET;                                // 7C00h
        segment_load_real_mode(cpu, SEG_DS, 0x0000);
        segment_load_real_mode(cpu, SEG_ES, 0x0000);
        segment_load_real_mode(cpu, SEG_SS, 0x0000);
        cpu_set_reg(cpu, REG_ESP, SIZE_DWORD, 0x7C00);              // stack grows down, below the boot sector
        cpu_set_reg(cpu, REG_EDX, SIZE_DWORD, drive);               // DL = boot drive
        cpu_set_eflags(cpu, EFLAGS_IF, EFLAGS_IF);                  // interrupts on

        bios->skip_iret = true;                                     // CS:IP is already set; no IRET
        return;
    }

    // Nothing bootable
    char *message = "No bootable device.\r\n";
    for(size_t c=0; c < strlen(message); c++)
        bios_teletype(bios, message[c], 0x07);

    cpu->halted = true;
    bios->skip_iret = true;
}
