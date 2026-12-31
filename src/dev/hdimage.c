// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Hard Drive Image *********************************************
 * @file hdimage.c
 * @author Lubrin, Clarence, U.
 * @details Hard Drive Image
 */
// Ask for the 64-bit file offset calls, must come before any include
#ifndef _WIN32
#define _FILE_OFFSET_BITS 64
#endif

#include "dev/hdimage.h"

/* The size of the host file in bytes, leaves the position at the start */
static bool host_size(FILE *f, u64 *bytes) {
#ifdef _WIN32
    if(_fseeki64(f, 0, SEEK_END) != 0) return false;
    __int64 end = _ftelli64(f);
#else
    if(fseeko(f, 0, SEEK_END) != 0) return false;
    off_t end = ftello(f);
#endif
    if(end < 0) return false;
    rewind(f);
    *bytes = (u64) end;
    return true;
}
/* The heads and sectors per track of the first partition entry that makes sense, false if none does */
static bool geometry_from_table(const u8 *mbr, u64 image_sectors, u8 *heads, u8 *sectors) {
    if(mbr[510] != 0x55 || mbr[511] != 0xAA) return false;     // no partition table
    for(u8 i=0; i<4; i++) {
        const u8 *e = mbr + 0x1BE + i * 16;
        u8 type       = e[4];
        u8 end_head   = e[5];
        u8 end_sector = e[6] & 0x3F;
        u32 start = e[8]  | (u32) e[9]  << 8 | (u32) e[10] << 16 | (u32) e[11] << 24;
        u32 count = e[12] | (u32) e[13] << 8 | (u32) e[14] << 16 | (u32) e[15] << 24;

        if(type == 0 || count == 0)          continue;  // empty entry
        if(end_sector == 0 || end_head == 0) continue;
        if(end_head == 255)                  continue;  // 256 heads, DOS cannot use it

        u32 per_cylinder = (u32) (end_head + 1) * end_sector;
        if(((u64) start + count) % per_cylinder != 0) continue;    // does not end on a cylinder
        if(image_sectors / per_cylinder == 0) continue;

        *heads   = end_head + 1;
        *sectors = end_sector;
        return true;
    }
    return false;
}
/* Load hard disk default geometry, find head based on image sectors */
static void geometry_default(u64 image_sectors, u8 *heads, u8 *sectors) {
    static const u8 choices[5] = {16, 32, 64, 128, 255};
    *sectors = 63;
    *heads = 255;
    
    // Find heads among choices based on image sectors
    for(u8 i=0; i<5; i++) {
        if(image_sectors / (choices[i] * 63) <= HD_MAX_CYLINDERS) {
            *heads = choices[i];
            break;
        }
    }
}
/* Move the host file to a byte offset from its start */
static bool host_seek(FILE *f, u64 offset) {
#ifdef _WIN32
    return _fseeki64(f, (__int64) offset, SEEK_SET) == 0;
#else
    return fseeko(f, (off_t) offset, SEEK_SET) == 0;
#endif
}
/* Attach hard disk drive based from path */
int hd_attach(HDImage *hd, const char *path) {
    hd_detach(hd);
    FILE *f = fopen(path, "r+b");   // open with read-write enabled
    bool protected = false;

    // If file did not open, try opening with read-only
    if(f == NULL) {
        f = fopen(path, "rb");
        protected = true;
        if(f == NULL) return -1;
    }

    // Get bytes from host size
    u64 bytes;
    if(!host_size(f, &bytes)) {
        fclose(f);
        return -1;
    }

    // Validate image sectors from minimum set disk sectors
    u64 image_sectors = bytes / HD_SECTOR_SIZE;
    if(image_sectors < HD_MIN_SECTORS) {
        fclose(f);
        return -2;
    }

    u8 mbr[512];
    if(fread(mbr, 1, 512, f) != 512) {
        fclose(f);
        return -1;
    }

    u8 heads, sectors;
    if(!geometry_from_table(mbr, image_sectors, &heads, &sectors)) 
        // Fallback to default disk geometry if reading geometry failed
        geometry_default(image_sectors, &heads, &sectors);
    
    u32 per_cylinder = heads * sectors;
    u64 cylinders = image_sectors / per_cylinder;

    if(cylinders > HD_MAX_CYLINDERS) {
        // Warn and allow if cylinders exceed the maximum supported cylinders in disk
        cylinders = HD_MAX_CYLINDERS;   // clamp
        LOG(LOG_WARN, LOGC_DEV, "hard disk image is larger than CHS can address");
    }

    u64 reachable = cylinders * per_cylinder;
    if(reachable < image_sectors) {
        // The sectors past the last whole cylinder cannot be addressed
        LOG(LOG_WARN, LOGC_DEV, "hard disk image has %llu sectors out of reach of CHS", (unsigned long long) (image_sectors - reachable));
    }

    // Fill Hard Disk struct
    hd->image = f;
    hd->write_protected = protected;
    hd->cylinders = cylinders;
    hd->heads = heads;
    hd->sectors = sectors;
    hd->total_sectors = reachable;
    hd->image_sectors = image_sectors;
    hd->present = true;

    return 0;
}
/* Detach file from hard disk */
void hd_detach(HDImage *hd) {
    if(hd->image == NULL) return;
    fclose(hd->image);
    hd->image = NULL;
    hd->present = false;
}
/* Read hard disk sector at lba */
int hd_read_sectors(HDImage *hd, u32 lba, u32 count, u8 *dst) {
    // validate hard drive and the lba given
    if(!hd->present || hd->image == NULL) return HD_NO_DISK;
    if(count == 0) return HD_OK;
    if(lba >= hd->image_sectors || count > hd->image_sectors - lba)
        return HD_BAD_ADDRESS;
    
    // Seek and read the block at lba
    u64 offset = (u64) lba * HD_SECTOR_SIZE;
    u32 length = count * HD_SECTOR_SIZE;
    if(!host_seek(hd->image, offset))              return HD_IO;
    if(fread(dst, 1, length, hd->image) != length) return HD_IO;

    return HD_OK;
}
/* Write hard disk sector at lba */
int hd_write_sectors(HDImage *hd, u32 lba, u32 count, const u8 *src) {
    // validate hard drive and the lba given
    if(!hd->present || hd->image == NULL) return HD_NO_DISK;
    if(count == 0) return HD_OK;
    if(lba >= hd->image_sectors || count > hd->image_sectors - lba)
        return HD_BAD_ADDRESS;

    if(hd->write_protected) return HD_PROTECTED;

    // Seek, writem and fflush the block at lba
    u64 offset = (u64) lba * HD_SECTOR_SIZE;
    u32 length = count * HD_SECTOR_SIZE;
    if(!host_seek(hd->image, offset))               return HD_IO;
    if(fwrite(src, 1, length, hd->image) != length) return HD_IO;
    if(fflush(hd->image) != 0)                      return HD_IO;

    return HD_OK;
}