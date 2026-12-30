// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Floppy Controller *********************************************
 * @file fdc82077.h
 * @author Lubrin, Clarence, U.
 * @details 82077AA floppy disk controller (ports 3F0h-3F7h, IRQ6, DMA channel 2), 1.44 MB drive A.
 *          Used by GRUB (via the BIOS INT 13h path) and directly by ICS-OS (kernel/hardware/floppy/floppy.c).
 */
#ifndef open386_DEV_FDC82077_H
#define open386_DEV_FDC82077_H

#include <stdio.h>
#include "types.h"
#include "dev/irq.h"

#define FDC_RESET_DELAY_CYCLES      1
#define FDC_SEEK_DELAY_CYCLES       1
#define FDC_TRANSFER_DELAY_CYCLES   1

#define FDC_PORT_SRA            0x3F0
#define FDC_PORT_SRB            0x3F1
#define FDC_PORT_DOR            0x3F2
#define FDC_PORT_TDR            0x3F3
#define FDC_PORT_MSR            0x3F4       // read
#define FDC_PORT_DSR            0x3F4       // write
#define FDC_PORT_FIFO           0x3F5
#define FDC_PORT_DIR            0x3F7       // read: disk change
#define FDC_PORT_CCR            0x3F7       // write: data rate

/* Main status register bits. */
#define FDC_MSR_DRV0_BUSY       (1u << 0)
#define FDC_MSR_CB              (1u << 4)    // command busy
#define FDC_MSR_NDMA            (1u << 5)
#define FDC_MSR_DIO             (1u << 6)    // 1 = FIFO -> CPU
#define FDC_MSR_RQM             (1u << 7)

/* Digital output register bits. */
#define FDC_DOR_DRIVE_MASK      0x03u
#define FDC_DOR_RESET_N         (1u << 2)   // 0 = held in reset
#define FDC_DOR_DMA_EN          (1u << 3)
#define FDC_DOR_MOTOR(n)        (1u << (4 + (n)))

/* Commands (low 5 bits). */
#define FDC_CMD_READ_TRACK      0x02
#define FDC_CMD_SPECIFY         0x03
#define FDC_CMD_SENSE_DRIVE     0x04
#define FDC_CMD_WRITE_DATA      0x05
#define FDC_CMD_READ_DATA       0x06
#define FDC_CMD_RECALIBRATE     0x07
#define FDC_CMD_SENSE_INT       0x08
#define FDC_CMD_READ_ID         0x0A
#define FDC_CMD_FORMAT_TRACK    0x0D
#define FDC_CMD_SEEK            0x0F
#define FDC_CMD_VERSION         0x10
#define FDC_CMD_CONFIGURE       0x13
#define FDC_CMD_LOCK            0x14
#define FDC_CMD_DUMPREG         0x0E
#define FDC_CMD_PERPENDICULAR   0x12

enum fdc_phase {
    FDC_PHASE_IDLE = 0,
    FDC_PHASE_COMMAND,
    FDC_PHASE_EXECUTION,
    FDC_PHASE_RESULT
};

enum fdc_event {
    FDC_EVENT_NONE = 0,
    FDC_EVENT_RESET_POLL,   // leaving reset: raise IRQ6, guest sends 4 x SENSE INTERRUPT
    FDC_EVENT_SEEK_DONE,    // SEEK / RECALIBRATE finished
    FDC_EVENT_TRANSFER      // READ DATA / WRITE DATA / READ ID execution
};

enum fdc_error {
    FDC_DIRECT_OK = 0,
    FDC_DIRECT_NO_DRIVE,    // drive number is not 0 or 1
    FDC_DIRECT_NO_DISK,     // nothing inserted
    FDC_DIRECT_BAD_ADDRESS, // CHS out of range, or the run passes the end of the image
    FDC_DIRECT_PROTECTED,   // write to a protected disk
    FDC_DIRECT_IO,          // the host seek, read or write failed
};

typedef struct fdc_drive {
    bool present;
    FILE *image;
    u32  image_size;
    u8   cylinders;      // 80
    u8   heads;          // 2
    u8   sectors;        // 18
    u8   current_cylinder;
    u8   current_head;
    bool motor_on;
    bool disk_changed;
    bool write_protected;
    bool seek_done;
} FDCDrive;

typedef struct dma8237 DMA8237;

typedef struct fdc82077 {
    u8 dor, dsr, ccr, tdr;
    u8 st0, st1, st2, st3;
    enum fdc_phase phase;
    u8 cmd[16];                 // command and parameter bytes received so far
    u8 cmd_len;                 // length of cmd
    u8 cmd_expected;            // total bytes the command needs
    u8 result[16];              // result bytes waiting for the guest
    u8 result_len;              // length of result
    u8 result_pos;              // index of the next one to hand out
    u8 selected_drive;          // drive chosen by DOR bits 0-1
    u8 srt, hut, hlt;           // SPECIFY timings
    bool non_dma;
    bool reset_sense_pending;   // 4 × SENSE INTERRUPT after reset
    u8   reset_sense_count;
    bool irq_pending;
    u8   sector_buffer[512];    // one sector in transit between the image and DMA
    u64  busy_until_cycle;
    enum fdc_event event;       // what fdc_tick finishes when busy_until_cycle is reached
    u8   seek_drive;            // drive the pending seek belongs to
    u8   seek_target;           // cylinder to land on (0 for RECALIBRATE)
    bool seek_irq_pending;      // a SEEK / RECALIBRATE finished, SENSE INTERRUPT has not collected it yet
    u8   drive_busy;            // MSR bits 3-0, one bit per drive
    bool seek_flag;             // a SEEK / RECALIBRATE finished and was not sensed yet
    FDCDrive drives[2];         // drives A and B
    IRQLine irq6;
    DMA8237 *dma;
    bool implied_seek, fifo_enabled, polling_enabled;
    const u64 *clock;           // fdc clock and timing
    bool lock;                  // LOCK command: CONFIGURE values survive a software reset
    u8   pretrk;                // CONFIGURE byte 4, only reported by DUMPREGg
    u8   fifo_threshold;
} FDC82077;

void fdc_init(FDC82077 *fdc, const IRQLine *irq6, DMA8237 *dma);
void fdc_reset(FDC82077 *fdc, bool hardware);
int fdc_attach_image(FDC82077 *fdc, u8 drive, const char *path, bool read_only);
void fdc_detach_image(FDC82077 *fdc, u8 drive);
u32 fdc_io_read(void *ctx, u16 port, u8 size);
void fdc_io_write(void *ctx, u16 port, u8 size, u32 value);
void fdc_tick(FDC82077 *fdc, u64 now_cycles);
u64 fdc_next_deadline(const FDC82077 *fdc);
/* Direct sector access used by the HLE BIOS INT 13h (bypasses the controller state machine). */
int fdc_read_sectors_direct(FDC82077 *fdc, u8 drive, u8 cyl, u8 head, u8 sector, u8 count, u8 *dst);
int fdc_write_sectors_direct(FDC82077 *fdc, u8 drive, u8 cyl, u8 head, u8 sector, u8 count, const u8 *src);
u32 fdc_lba_from_chs(const FDCDrive *drive, u8 cyl, u8 head, u8 sector);

#endif // open386_DEV_FDC82077_H
