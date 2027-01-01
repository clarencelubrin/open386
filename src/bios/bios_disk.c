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
static u8 fixed_status(int code) {
    switch(code) {
        case HD_OK:           return 0x00;
        case HD_NO_DISK:      return 0xAA;      // drive not ready
        case HD_BAD_ADDRESS:  return 0x04;      // sector not found
        case HD_PROTECTED:    return 0x03;      // write protected
        case HD_IO:           return 0x20;      // controller failure
        default:              return 0xFF;
    }
}
/* Perform read, write, and verify for hard disk drive */
static u32 fixed_transfer(BIOS *bios, CPU *cpu, u8 op) {
    Machine *m = bios->m;
    HDImage *hd = &m->hd;

    u8 count    = cpu_get_reg(cpu, REG_AL, SIZE_BYTE);
    u8 cl       = cpu_get_reg(cpu, REG_CL, SIZE_BYTE);
    u8 sector   = cl & 0x3F;
    u16 cylinder = cpu_get_reg(cpu, REG_CH, SIZE_BYTE) | ((cl & 0xC0) << 2);    // CL bits 7-6 are cylinder bits 9-8
    u8 head     = cpu_get_reg(cpu, REG_DH, SIZE_BYTE);
    u16 bx      = cpu_get_reg(cpu, REG_EBX, SIZE_WORD);

    u32 status = 0x00;
    u8 done = 0;

    if(count == 0 || count > 128)
        status = 0x01;
    else if(cylinder >= hd->cylinders || head >= hd->heads || sector == 0 || sector > hd->sectors)
        status = 0x04;
    else if(bx + count * 512 > 0x10000)
        status = 0x09;
    else {
        u32 lba = ((u32)cylinder * hd->heads + head) * hd->sectors + sector - 1;
        // Perform the direct read, write or verify of the sectors
        // using the cylinder, head, sector parameters from the registers
        // one sector at a time until the desired count is done.
        while(done < count) {
            u8 buffer[512];
            u32 addr = cpu->seg[SEG_ES].base + ((bx + done * 512) & 0xFFFF);
            int code = HD_OK;

            // The device reaches the whole file, a CHS address ends with the last cylinder
            if(lba + done >= hd->total_sectors) {
                status = fixed_status(HD_BAD_ADDRESS);
                break;
            }

            switch(op) {
                // Read disk sector
                case 0x02: {
                    code = hd_read_sectors(hd, lba + done, 1, buffer);
                    if(code == HD_OK)
                        mem_write_block(&m->mem, addr, buffer, 512);
                    break;
                }
                // Write disk sector
                case 0x03: {
                    mem_read_block(&m->mem, addr, buffer, 512);
                    code = hd_write_sectors(hd, lba + done, 1, buffer);
                    break;
                }
                // Verify disk sector
                case 0x04: {
                    // nothing moves
                    break;
                }
            }
            // Stop at the first sector that fails, AL reports the ones before it
            if(code != HD_OK) {
                status = fixed_status(code);
                break;
            }
            done++;
        }
    }
    cpu_set_reg(cpu, REG_AL, SIZE_BYTE, done);   // sectors actually transferred
    return status;
}
/* One field of the disk address packet or result buffer at DS and SI, the offset wraps inside the segment */
static u16 packet_read16(CPU *cpu, u16 field) {
    u16 si = cpu_get_reg(cpu, REG_ESI, SIZE_WORD);
    u32 base = cpu->seg[SEG_DS].base;
    return mem_read8(cpu->mem, base + ((si + field) & 0xFFFF)) |
           (mem_read8(cpu->mem, base + ((si + field + 1) & 0xFFFF)) << 8);
}
static void packet_write16(CPU *cpu, u16 field, u16 value) {
    u16 si = cpu_get_reg(cpu, REG_ESI, SIZE_WORD);
    u32 base = cpu->seg[SEG_DS].base;
    mem_write8(cpu->mem, base + ((si + field) & 0xFFFF), value & 0xFF);
    mem_write8(cpu->mem, base + ((si + field + 1) & 0xFFFF), value >> 8);
}
static void packet_write32(CPU *cpu, u16 field, u32 value) {
    packet_write16(cpu, field, value & 0xFFFF);
    packet_write16(cpu, field + 2, value >> 16);
}
/* Extended read, write, verify and seek, the address is the LBA of the packet at DS and SI */
static u32 fixed_packet_transfer(BIOS *bios, CPU *cpu, u8 op) {
    Machine *m = bios->m;
    HDImage *hd = &m->hd;

    // Disk address packet
    u8  size     = packet_read16(cpu, 0x00) & 0xFF;     // 10h or more
    u16 count    = packet_read16(cpu, 0x02);            // sectors to move
    u16 offset   = packet_read16(cpu, 0x04);            // buffer
    u16 segment  = packet_read16(cpu, 0x06);
    u32 lba      = packet_read16(cpu, 0x08) | ((u32) packet_read16(cpu, 0x0A) << 16);
    u32 lba_high = packet_read16(cpu, 0x0C) | ((u32) packet_read16(cpu, 0x0E) << 16);

    if(size < 0x10) return 0x01;        // not a packet, nothing is written back

    u32 status = 0x00;
    u16 done = 0;

    // Seek moves no data, only the address is checked
    if(op == 0x47) {
        if(lba_high != 0)                  return 0x01;
        if(lba >= hd->image_sectors)       return 0x04;
        return 0x00;
    }

    if(count == 0 || count > 127 || lba_high != 0)
        status = 0x01;
    else if(offset + count * 512 > 0x10000)
        status = 0x09;      // would run past the segment end
    else {
        // One sector at a time until the desired count is done
        while(done < count) {
            u8 buffer[512];
            u32 addr = ((u32) segment << 4) + offset + done * 512;
            int code = HD_OK;

            switch(op) {
                // Extended read
                case 0x42: {
                    code = hd_read_sectors(hd, lba + done, 1, buffer);
                    if(code == HD_OK)
                        mem_write_block(&m->mem, addr, buffer, 512);
                    break;
                }
                // Extended write
                case 0x43: {
                    mem_read_block(&m->mem, addr, buffer, 512);
                    code = hd_write_sectors(hd, lba + done, 1, buffer);
                    break;
                }
                // Extended verify
                case 0x44: {
                    code = (u64) lba + done < hd->image_sectors ? HD_OK : HD_BAD_ADDRESS;
                    break;
                }
            }
            // Stop at the first sector that fails
            if(code != HD_OK) {
                status = fixed_status(code);
                break;
            }
            done++;
        }
    }
    packet_write16(cpu, 0x02, done);    // the packet reports the sectors actually transferred
    return status;
}
/* Extended drive parameters, written to the buffer at DS and SI */
static u32 fixed_parameters(BIOS *bios, CPU *cpu) {
    HDImage *hd = &bios->m->hd;

    if(packet_read16(cpu, 0x00) < 0x1A) return 0x01;    // no room for the answer

    // The CHS numbers describe the disk only while they reach all of it but a ragged tail
    u32 per_cylinder = (u32) hd->heads * hd->sectors;
    bool chs_valid = hd->image_sectors - hd->total_sectors < per_cylinder;

    packet_write16(cpu, 0x00, 0x1A);                    // bytes written
    packet_write16(cpu, 0x02, chs_valid ? 0x0002 : 0x0000);
    packet_write32(cpu, 0x04, hd->cylinders);
    packet_write32(cpu, 0x08, hd->heads);
    packet_write32(cpu, 0x0C, hd->sectors);
    packet_write32(cpu, 0x10, hd->image_sectors & 0xFFFFFFFF);
    packet_write32(cpu, 0x14, hd->image_sectors >> 32);
    packet_write16(cpu, 0x18, HD_SECTOR_SIZE);
    return 0x00;
}
/* INT 13h for drive 80h and up, the hard disk image */
static void disk_fixed(BIOS *bios, CPU *cpu) {
    Machine *m = bios->m;
    HDImage *hd = &m->hd;

    u8 ah = cpu_get_reg(cpu, REG_AH, SIZE_BYTE);
    u8 dl = cpu_get_reg(cpu, REG_DL, SIZE_BYTE);
    u8 cl = cpu_get_reg(cpu, REG_CL, SIZE_BYTE);
    u8 ch = cpu_get_reg(cpu, REG_CH, SIZE_BYTE);
    u8 dh = cpu_get_reg(cpu, REG_DH, SIZE_BYTE);

    u32 status = 0x00;
    bool exists = dl == 0x80 && hd->present;

    // AH represents the answer, not the status
    if(ah == 0x15) {
        bios_bda_write8(bios, BDA_HD_STATUS, 0x00);
        if(exists) {
            cpu_set_reg(cpu, REG_AH, SIZE_BYTE, 0x03);
            cpu_set_reg(cpu, REG_ECX, SIZE_WORD, hd->total_sectors >> 16);
            cpu_set_reg(cpu, REG_EDX, SIZE_WORD, hd->total_sectors & 0xFFFF);
        }
        else {
            cpu_set_reg(cpu, REG_AH, SIZE_BYTE, 0x00);  // no such drive
        }
        bios_set_carry(cpu, false);
        return;
    }

    if(!exists)
        status = 0x01;
    else {
        switch(ah) {
            case 0x00: case 0x0D:               // reset, nothing to do
            case 0x10: case 0x11: case 0x14:    // ready, recalibrate, diagnostic
                break;
            case 0x01:
                status = bios_bda_read8(bios, BDA_HD_STATUS);
                break;
            case 0x02: case 0x03: case 0x04:
                status = fixed_transfer(bios, cpu, ah);
                break;
            case 0x08: {
                u16 last = hd->cylinders - 1;
                cpu_set_reg(cpu, REG_AL, SIZE_BYTE, 0);
                cpu_set_reg(cpu, REG_CH, SIZE_BYTE, last & 0xFF);
                cpu_set_reg(cpu, REG_CL, SIZE_BYTE, hd->sectors | ((last >> 8) << 6));
                cpu_set_reg(cpu, REG_DH, SIZE_BYTE, hd->heads - 1);
                cpu_set_reg(cpu, REG_DL, SIZE_BYTE, 1);             // number of fixed disks
                break;
            }
            case 0x0C: {    // seek
                u16 cylinder = ch | ((cl & 0xC0) << 2);
                if (cylinder >= hd->cylinders || dh >= hd->heads)
                    status = 0x04;
                break;
            }
            // Extensions installation check
            case 0x41: {
                if(!bios->int13_extensions || cpu_get_reg(cpu, REG_EBX, SIZE_WORD) != 0x55AA) {
                    status = 0x01;  // the caller falls back to CHS
                    break;
                }
                // AH represents the version, not the status
                bios_bda_write8(bios, BDA_HD_STATUS, 0x00);
                cpu_set_reg(cpu, REG_AH, SIZE_BYTE, 0x01);          // version 1.x
                cpu_set_reg(cpu, REG_EBX, SIZE_WORD, 0xAA55);       // the signature, swapped
                cpu_set_reg(cpu, REG_ECX, SIZE_WORD, 0x0001);       // extended disk access, 42h to 44h, 47h and 48h
                bios_set_carry(cpu, false);
                return;
            }
            // Extended read, write, verify and seek
            case 0x42: case 0x43: case 0x44: case 0x47:
                status = bios->int13_extensions ? fixed_packet_transfer(bios, cpu, ah) : 0x01;
                break;
            // Extended drive parameters
            case 0x48:
                status = bios->int13_extensions ? fixed_parameters(bios, cpu) : 0x01;
                break;
            default:
                LOG(LOG_WARN, LOGC_BIOS, "INT 13h: unsupported fixed disk function %02Xh", ah);
                status = 0x01;
        }
    }

    // Write the status and error code if any
    bios_bda_write8(bios, BDA_HD_STATUS, status);
    cpu_set_reg(cpu, REG_AH, SIZE_BYTE, status);
    bios_set_carry(cpu, status != 0);
}
enum boot_read {
    BOOT_READ_OK,
    BOOT_READ_ABSENT,       // no such drive, or nothing in it
    BOOT_READ_FAILED,       // the device could not read the sector
    BOOT_READ_UNSIGNED      // the sector was read but does not end with 55h, AAh
};
/* Say why the one drive that was asked for did not boot */
static const char *boot_failure(u8 drive, int result) {
    bool disk = drive >= 0x80;
    if(result == BOOT_READ_FAILED)
        return disk ? "Boot failed: the hard disk could not be read." : "Boot failed: the floppy could not be read.";
    if(result == BOOT_READ_UNSIGNED)
        return disk ? "Boot failed: the hard disk is not bootable."   : "Boot failed: the floppy is not bootable.";
    return disk ? "Boot failed: there is no hard disk." : "Boot failed: there is no floppy in the drive.";
}
/* Read the first sector of a floppy or the hard disk into the 512 bytes at sector */
static int boot_read(BIOS *bios, u8 drive, u8 *sector) {
    // Sector is 512 bytes
    Machine *m = bios->m;

    if(drive < 2) {
        if(!m->fdc.drives[drive].present)
            return BOOT_READ_ABSENT;
        int code = fdc_read_sectors_direct(&m->fdc, drive, 0, 0, 1, 1, sector);
        return code == FDC_DIRECT_OK ? BOOT_READ_OK : BOOT_READ_FAILED;
    }

    if(drive == 0x80) {
        if(!m->hd.present)                                     
            return BOOT_READ_ABSENT;
        int code = hd_read_sectors(&m->hd, 0, 1, sector);      // LBA 0
        return code == HD_OK ? BOOT_READ_OK : BOOT_READ_FAILED;
    }
    
    return BOOT_READ_ABSENT;    // no such drive number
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

    // Route to hard disk interrupt handling
    if(dl >= 0x80) {
        disk_fixed(bios, cpu);
        return;
    }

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
            if(disk != NULL)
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
            // number of diskette drives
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

    // Try each drive in the boot order, or only the first one when there is no fallback
    int tries = bios->boot_fallback ? 2 : 1;
    int result = BOOT_READ_ABSENT;
    for(int i=0; i<tries; i++) {
        u8 drive = bios->boot_order[i];
        u8 sector[512];
        result = boot_read(bios, drive, sector);

        if(result == BOOT_READ_ABSENT)
            continue;   // silent, nothing was there to try
        if(result == BOOT_READ_FAILED) {
            LOG(LOG_WARN, LOGC_BIOS, "boot: drive %02Xh could not be read", drive);
            continue;
        }
        // A bootable sector ends with 55h, AAh
        if(sector[510] != 0x55 || sector[511] != 0xAA) {
            LOG(LOG_WARN, LOGC_BIOS, "boot: drive %02Xh has no boot signature", drive);
            result = BOOT_READ_UNSIGNED;
            continue;
        }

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

    // Nothing bootable. With no fallback the error names the drive that was asked for and what was wrong with it
    const char *message = "No bootable device.";
    if(!bios->boot_fallback) {
        message = boot_failure(bios->boot_order[0], result);
        LOG(LOG_ERROR, LOGC_BIOS, "%s", message);
    }
    for(size_t c=0; c < strlen(message); c++)
        bios_teletype(bios, message[c], 0x07);
    bios_teletype(bios, '\r', 0x07);
    bios_teletype(bios, '\n', 0x07);

    cpu->halted = true;
    bios->skip_iret = true;
}
