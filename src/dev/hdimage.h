// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Hard Drive Image *********************************************
 * @file hdimage.h
 * @author Lubrin, Clarence, U.
 * @details Hard Drive Image
 */
#ifndef open386_DEV_HDIMAGE_H
#define open386_DEV_HDIMAGE_H

#include <stdio.h>
#include "types.h"
#include "util/log.h"

#define HD_SECTOR_SIZE   512
#define HD_MIN_SECTORS   1008          // one cylinder of 16 heads and 63 sectors
#define HD_MAX_CYLINDERS 1024          // ten bits of cylinder in INT 13h

enum hd_error {
    HD_OK = 0,
    HD_NO_DISK,          // nothing attached
    HD_BAD_ADDRESS,      // the run passes total_sectors
    HD_PROTECTED,        // write to an image opened for reading only
    HD_IO,               // the host seek, read or write failed
};

typedef struct hd_image {
    bool  present;
    FILE *image;
    bool  write_protected;              // the host file could only be opened for reading
    u16   cylinders;                    // 1 to 1024
    u8    heads;                        // 2 to 255
    u8    sectors;                      // sectors per track, 1 to 63
    u32   total_sectors;                // cylinders * heads * sectors, what CHS can reach
    u64   image_sectors;                // every whole sector of the host file, what an LBA can reach
} HDImage;

int hd_attach(HDImage *hd, const char *path);      // 0 attached, -1 host failure, -2 too small
void hd_detach(HDImage *hd);
int hd_read_sectors(HDImage *hd, u32 lba, u32 count, u8 *dst);
int hd_write_sectors(HDImage *hd, u32 lba, u32 count, const u8 *src);

#endif // open386_DEV_HDIMAGE_H