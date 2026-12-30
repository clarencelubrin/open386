// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Floppy Controller *********************************************
 * @file fdc82077.c
 * @author Lubrin, Clarence, U.
 * @details 82077AA floppy controller.
 * 
 * CHMOS Single-chip Floppy Disk Controller
 * 
 * The 82077AA is an Intel floppy disk controller (FDC) from 1989, a single-chip successor of the NEC uPD765 / Intel 8272A.
 * The CPU cannot talk to a floppy drive directly (step pulses, motors, magnetic flux). The FDC sits between them:
 *
 *              +-----+ --> ports 3F0-3F7 --> +-----+ --> motor, select, step  --> +-------+
 *              | CPU | <-- IRQ6          <-- | FDC | <-- track 0, disk change <-- | Drive |
 *              +-----+                       |     | <--> sector data        <--> +-------+
 *              +-----+ <-- DRQ2          <-- |     |
 *              | DMA | --> DACK2, TC     --> |     |       
 *              +-----+ <--> data bytes  <--> +-----+       
 * 
 * - Takes commands from the guest as a sequence of bytes through one port (3F5)
 * - Moves the head, reads or writes sectors, moves the data through DMA channel 2
 * - Raises IRQ6 when a command finishes, then hands back result bytes
 *
 * Ports (PC-AT mode, base 3F0)
 *      3F2  R/W  DOR  - digital output: drive select, reset, DMA gate, motors
 *      3F4  R    MSR  - main status: whose turn it is on the FIFO
 *      3F4  W    DSR  - data rate select, bit 7 = software reset (self-clearing)
 *      3F5  R/W  FIFO - command, parameter, result bytes
 *      3F7  R    DIR  - bit 7 = disk changed
 *      3F7  W    CCR  - data rate (00=500K, 01=300K, 10=250K, 11=1M)
 *      3F0, 3F1 (SRA, SRB) do not exist in PC-AT mode, 3F3 (TDR) is tape select, just store it
 *
 * DOR (3F2)
 *        7      6      5      4       3        2       1    0
 *      MOT3   MOT2   MOT1   MOT0   DMAGATE   RESET#   DRIVE SEL
 * - RESET# = 0 holds the chip in reset, the guest must write it back to 1
 * - DMAGATE = 0 disconnects IRQ6 and DRQ2 from the bus
 * - 0x1C = drive 0 selected, motor 0 on, out of reset, DMA gate on
 *
 * MSR (3F4)
 *       7     6      5        4       3..0
 *      RQM   DIO   NON-DMA  CMD BSY   DRVx BUSY
 * > RQM - FIFO is ready for the next byte
 * > DIO - direction, 0 = CPU writes to FDC, 1 = CPU reads from FDC
 * > CB  - a command is in progress, set after the first byte, cleared after the last result byte
 * > DRV BUSY - drive is seeking or recalibrating
 *      0x80 idle, waiting for a command        0x90 waiting for more parameter bytes
 *      0x10 executing (DMA mode)               0xD0 result bytes waiting to be read
 *
 * Commands (bytes in / bytes out)
 *      03 SPECIFY              3 / 0   step rate, head load time, ND bit (1 = non-DMA). No IRQ
 *      04 SENSE DRIVE STATUS   2 / 1   returns ST3. No IRQ
 *      07 RECALIBRATE          2 / 0   move head to track 0. IRQ when done
 *      0F SEEK                 3 / 0   move head to cylinder NCN. IRQ when done
 *      08 SENSE INTERRUPT      1 / 2   returns ST0, PCN (present cylinder). Clears the IRQ
 *      0A READ ID              2 / 7   returns the ID of the sector under the head. IRQ
 *      06 READ DATA            9 / 7   IRQ at end
 *      05 WRITE DATA           9 / 7   IRQ at end
 *      10 VERSION              1 / 1   returns 0x90
 *      13 CONFIGURE            4 / 0   implied seek, FIFO, polling
 * - READ/WRITE first byte has flags on top: bit 7 MT (multi-track), bit 6 MFM, bit 5 SK
 *   so 0xE6 and 0x46 are both READ DATA. Mask with 0x1F to get the command
 * - READ/WRITE bytes in:  cmd, (head<<2 | drive), C, H, R, N, EOT, GPL, DTL
 *   READ/WRITE bytes out: ST0, ST1, ST2, C, H, R, N
 * - Sector size = 128 << N, so N = 2 is 512 bytes
 *
 * Seek and Recalibrate
 * - They have no result phase, the guest must ask what happened:
 *      guest (SEEK) ---> FDC (head moves) ---> IRQ6 ---> guest (SENSE INTERRUPT) ---> ST0 = 0x20 | drive, PCN
 * - SENSE INTERRUPT with nothing pending returns one byte, 0x80
 *
 * Read and Write
 * - Guest programs the DMA (address, count, mode) on channel 2, then sends the 9 command bytes
 * - FDC finds sector C/H/R on the disk and transfers it byte by byte through DMA
 * - R increments after each sector, the transfer continues to the next sector (multi-sector)
 * - DMA count runs out -> TC (terminal count) -> FDC stops, enters result phase, raises IRQ6
 * - R passes EOT without TC -> abnormal end, ST0 = 0x40, ST1 = 0x80 (end of cylinder)
 * - Result C/H/R point to the next sector (R+1, or R=1 on the next head/cylinder when R was EOT)
 * - The image offset of a sector:
 *      LBA = (C * heads + H) * sectors_per_track + (R - 1)         1.44 MB = 80 cyl, 2 heads, 18 sectors
 *
 * Status registers
 * > ST0 - bits 7-6 interrupt code (00 normal, 01 abnormal, 10 invalid command, 11 polling)
 *         0x20 seek end, 0x10 equipment check, 0x04 head, bits 1-0 drive
 * > ST1 - 0x80 end of cylinder, 0x04 no data (sector not found), 0x02 not writable
 * > ST2 - CRC and deleted mark errors, always 0 for an image file
 * > ST3 - 0x40 write protected, 0x10 track 0, 0x04 head, bits 1-0 drive, bits 5 and 3 always 1
 *
 * Reset
 * - Three ways: hardware pin, DOR bit 2 = 0 (stays until written 1), DSR bit 7 = 1 (clears itself)
 * - Reset clears the command state and status registers, SPECIFY values are kept
 * - Hardware reset also sets the data rate back to 250K and clears the DOR
 * - Leaving reset raises IRQ6. The guest must then send SENSE INTERRUPT four times,
 *   one for each drive, and gets ST0 = 0xC0, 0xC1, 0xC2, 0xC3 (polling)
 *
 * Setup Sequence
 * - What a guest driver does before the first read:
 *      > DOR  = 0x00 then 0x0C  - pulse reset, enable DMA gate
 *      > wait for IRQ6, SENSE INTERRUPT x4
 *      > CCR  = 0x00            - 500 kbps for 1.44 MB
 *      > SPECIFY                - step rate, head times, DMA mode
 *      > DOR  = 0x1C            - motor on, select drive 0
 *      > RECALIBRATE, wait for IRQ6, SENSE INTERRUPT
 * - Then for each transfer: SEEK, wait IRQ6, SENSE INTERRUPT, program DMA, READ/WRITE DATA,
 *   wait IRQ6, read 7 result bytes.
 */
#include "dev/fdc82077.h"
#include <string.h>

static u32 formats[4][4] = {
    // size, cylinder, heads, sectors
    { 1474560, 80, 2, 18 },   // 1.44 MB 3.5"
    {  737280, 80, 2,  9 },   // 720 KB  3.5"
    { 1228800, 80, 2, 15 },   // 1.2 MB  5.25"
    {  368640, 40, 2,  9 },   // 360 KB  5.25"
};

/* Initialize the fdc struct */
void fdc_init(FDC82077 *fdc, const IRQLine *irq6, DMA8237 *dma) {
    const u64 *clock_retain = fdc->clock;       // retain the clock set by the machine
    memset(fdc, 0, sizeof(*fdc));               // zero out the struct      
    memcpy(&fdc->irq6, irq6, sizeof(*irq6));    // copy the IRQ line and store the DMA pointer
    fdc->dma = dma;
    fdc_reset(fdc, true);
    // restore the clock ptr from the machine
    fdc->clock = clock_retain;
}
/* Perform FDC chip reset */
void fdc_reset(FDC82077 *fdc, bool hardware) {
    // Reset IRQ6 line
    irq_line_lower(&fdc->irq6);
    fdc->irq_pending = false;
    // Clear the command state machine and ST0–ST3.
    fdc->phase = FDC_PHASE_IDLE;
    fdc->st0 = 0; fdc->st1 = 0; fdc->st2 = 0; fdc->st3 = 0;
    fdc->cmd_len = 0;
    fdc->cmd_expected = 0;
    fdc->result_len = 0;
    fdc->result_pos = 0;
    // Clear the reset-polling state and the drive busy bits.
    fdc->reset_sense_pending = false;
    fdc->reset_sense_count = 0;
    fdc->busy_until_cycle = ~0ull;
    fdc->event = FDC_EVENT_NONE;
    fdc->drives[0].seek_done = false;
    fdc->drives[1].seek_done = false;
    fdc->drive_busy = 0;
    fdc->seek_flag = false;
    if(hardware) {
        fdc->dor = 0;   
        fdc->ccr = 0x02;  // data rate to 250K (binary 10)
        fdc->dsr = 0x02;
        fdc->tdr = 0;

        // CONFIGURE values to defaults
        fdc->lock = 0;
        fdc->selected_drive = 0;
        
        fdc->drives[0].motor_on = false;
        fdc->drives[1].motor_on = false;
        // HLE BIOS writes the 0Ch for DOR
    }
    // Restore CONFIGURE defaults, if hardware or not locked.
    if(hardware || !fdc->lock) {
        fdc->implied_seek = false;
        fdc->fifo_enabled = false;
        fdc->polling_enabled = true;
        fdc->fifo_threshold = 0;
        fdc->pretrk = 0;
    }
}
/* Attach the image/disk into the drive specified by the drive index */
int fdc_attach_image(FDC82077 *fdc, u8 drive, const char *path, bool read_only) {
    // Reject drive index of 2 or more
    if(drive >= 2) return -1;
    FDCDrive *d = &fdc->drives[drive];
    // Detach the old disk
    fdc_detach_image(fdc, drive);
    // Open read-write unless read_only
    // If read-write fails, fallback to read-only and set write_protected
    FILE *f = fopen(path, (read_only) ? "rb" : "r+b");
    d->write_protected = read_only;
    if(f == NULL) {
        f = fopen(path, "rb");
        if(f == NULL) return -1;
        d->write_protected = true;
    }
    // Get the size and drive geometry from it
    if (fseek(f, 0, SEEK_END) != 0) { 
        fclose(f); 
        return -1; 
    }
    long size = ftell(f);
    if (size < 0) { 
        fclose(f); 
        return -1; 
    }
    rewind(f);
    // Math it againts known formats, reject sizes you do not recognise.
    bool found = false;
    for (size_t i = 0; i < sizeof formats / sizeof formats[0]; i++) {
        if ((u32)size == formats[i][0]) {
            d->cylinders = formats[i][1];
            d->heads     = formats[i][2];
            d->sectors   = formats[i][3];
            found = true;
            break;
        }
    }
    if (!found) { fclose(f); return -1; }   // unrecognised size

    d->image = f;
    d->image_size = (u32)size;
    // Set present and disk_changed, put head at cylinder to 0.
    d->present = true;
    d->disk_changed = true;
    d->current_cylinder = 0;
    return 0;
}
/* Detach the disk from the drive */
void fdc_detach_image(FDC82077 *fdc, u8 drive) {
    FDCDrive *d = &fdc->drives[drive];
    if(d->image == NULL) return;
    // Close the file, clear present, set disk_changed
    fclose(d->image);
    d->present = false;
    d->disk_changed = true;
    d->image = NULL;
}
/* Compute the MSR byte from the state */
static u32 fdc_msr(FDC82077 *fdc) {
    // if DOR bit 2 is 0, return held in reset
    if(!(fdc->dor & 0x4)) return 0x00;
    // Start from drive busy bits 0-3
    u8 msr = fdc->drive_busy & 0x0F;
    // Add bits by phase
    switch(fdc->phase) {
        case FDC_PHASE_IDLE:
            msr |= FDC_MSR_RQM; break;
        case FDC_PHASE_COMMAND:
            msr |= FDC_MSR_RQM | FDC_MSR_CB; break;
        case FDC_PHASE_EXECUTION: {
            msr |= FDC_MSR_CB;
            if(fdc->non_dma) {
                msr |= FDC_MSR_RQM | FDC_MSR_NDMA;
                if((fdc->cmd[0] & 0x1F) != FDC_CMD_WRITE_DATA)
                    msr |= FDC_MSR_DIO;
            }
            break;
        }
        case FDC_PHASE_RESULT:
            msr |= FDC_MSR_RQM | FDC_MSR_DIO | FDC_MSR_CB;
            break;
    }
    return msr;
}
/* Set the irq line on the fdc */
static void fdc_set_irq(FDC82077 *fdc, bool level) {
    fdc->irq_pending = level;   // record the chips own state
    // drive the wire depending if an interrupt is pending
    // and the DOR DMA gate bit is set
    if(fdc->irq_pending && (fdc->dor & FDC_DOR_DMA_EN))
        irq_line_raise(&fdc->irq6);
    else
        irq_line_lower(&fdc->irq6);    
}
/* Ends a command that has no result bytes */
static void to_idle(FDC82077 *fdc) {
    // Set phase to idle, command counters to 0
    fdc->phase = FDC_PHASE_IDLE;
    fdc->cmd_len = 0;
    fdc->cmd_expected = 0;
}
/* Starts the result phase */
static void to_result(FDC82077 *fdc, u8 n) {
    // This sets the length, rewinds the read position and changes the phase.
    fdc->result_len = n;
    fdc->result_pos = 0;
    fdc->phase = FDC_PHASE_RESULT;
}
/* Books work for later. Stores which event is pending and set deadline */
static void schedule(FDC82077 *fdc, u8 event, u64 delay) {
    fdc->event = event;
    fdc->busy_until_cycle = *fdc->clock + delay;
}
/* Rebuilds the CONFIGURE byte for DUMPREG from the separate fields */
static u8 build_config_byte(FDC82077 *fdc) {
    // Build the config byte
    //   7     6      5       4      3..0
    //   0    EIS   EFIFO   POLL   FIFOTHR
    u8 cfg = (fdc->implied_seek  ? 0x40 : 0) |      // bit 6 set if implied seek
             (!fdc->fifo_enabled ? 0x20 : 0) |      // bit 5 set if fifo disabled
             (!fdc->polling_enabled      ? 0x10 : 0) |   // bit 4 set if polling disabled
             (fdc->fifo_threshold & 0x0F);               // bits 0-3 enabled if fifo_treshold & 0x0F
    return cfg;
}
/* Sense what sets of the interrupt then act accordingly */
static void sense_interrupt(FDC82077 *fdc) {
    u8 n;
    // Polling after reset returns C0h + drie number and cylinder of 0
    // it counts up after the fourth, the sequence is over
    if(fdc->reset_sense_pending) {
        fdc->st0 = 0xC0 | fdc->reset_sense_count;
        fdc->result[0] = fdc->st0;
        fdc->result[1] = 0;
        (fdc->reset_sense_count)++;
        if(fdc->reset_sense_count == 4)
            fdc->reset_sense_pending = false;
        n = 2;
    }  
    // Seek finished, st0 was set by fdc_tick
    // Returns the ST0 that fdc_tick prepared and the drive's cylinder. 
    // Clear that drive's busy bit and the seek flag.
    else if(fdc->seek_flag) {                
        u8 drv = fdc->seek_drive;
        fdc->result[0] = fdc->st0;
        fdc->result[1] = (drv < 2) ? fdc->drives[drv].current_cylinder : fdc->seek_target;
        fdc->drive_busy &= ~(1 << drv);
        fdc->seek_flag = false;
        n = 2;
    } 
    // Nothing pending. Return the single byte 80h.
    else {
        fdc->st0 = 0x80;
        fdc->result[0] = 0x80;
        n = 1;
    }
    fdc_set_irq(fdc, false);
    to_result(fdc, n);
}
/* Runs a command once all its bytes are in */
static void fdc_execute(FDC82077 *fdc) {
    u8 opcode = fdc->cmd[0] & 0x1F;
    u8 drive  = fdc->cmd[1] & 0x03;                // only meaningful for commands with a drive byte
    u8 head   = (fdc->cmd[1] >> 2) & 0x01;

    switch(opcode) {
        case FDC_CMD_SPECIFY:   // SRT/HUT, HLT/ND
            fdc->srt = fdc->cmd[1] >> 4;
            fdc->hut = fdc->cmd[1] & 0x0F;
            fdc->hlt = fdc->cmd[2] >> 1;
            fdc->non_dma = fdc->cmd[2] & 0x01;
            to_idle(fdc);
            break;
        case FDC_CMD_SENSE_DRIVE: {
            u8 st3 = 0x28 | (head << 2) | drive;   // bits 5 and 3 always read 1
            if(drive < 2) {
                FDCDrive *d = &fdc->drives[drive];
                if(d->current_cylinder == 0)  st3 |= 0x10;      // track 0
                if(d->write_protected)        st3 |= 0x40;
            }
            fdc->st3       = st3;
            fdc->result[0] = st3;
            to_result(fdc, 1);
            break;
        }
        case FDC_CMD_SENSE_INT:
            sense_interrupt(fdc);   // below
            break;
        case FDC_CMD_RECALIBRATE:   // target is cylinder 0
        case FDC_CMD_SEEK:          // target is cmd[2]
            fdc->seek_drive  = drive;
            fdc->seek_target = (opcode == FDC_CMD_SEEK) ? fdc->cmd[2] : 0;
            // MSR bit, cleared by SENSE INTERRUPT
            fdc->drive_busy |= (1 << drive);        
            schedule(fdc, FDC_EVENT_SEEK_DONE, FDC_SEEK_DELAY_CYCLES);
            to_idle(fdc);           // CB clears now, interrupt comes from fdc_tick
            break;
        case FDC_CMD_READ_ID:
        case FDC_CMD_READ_DATA:
        case FDC_CMD_WRITE_DATA:
            // cmd[] stays intact, fdc_tick reads C/H/R/N/EOT from it
            fdc->phase = FDC_PHASE_EXECUTION;       
            schedule(fdc, FDC_EVENT_TRANSFER, FDC_TRANSFER_DELAY_CYCLES);
            break;
        case FDC_CMD_VERSION:
            fdc->result[0] = 0x90;
            to_result(fdc, 1);
            break;
        case FDC_CMD_CONFIGURE:
            // cmd[1] is 0, cmd[2] is the config byte
            fdc->implied_seek = (fdc->cmd[2] & 0x40) != 0;
            fdc->fifo_enabled = (fdc->cmd[2] & 0x20) == 0;      // EFIFO is active low
            fdc->polling_enabled = (fdc->cmd[2] & 0x10) == 0;   // needs a field
            fdc->fifo_threshold = fdc->cmd[2] & 0x0F;
            fdc->pretrk = fdc->cmd[3];
            to_idle(fdc);
            break;
        case FDC_CMD_LOCK:
            fdc->lock      = (fdc->cmd[0] & 0x80) != 0;
            fdc->result[0] = fdc->lock ? 0x10 : 0x00;
            to_result(fdc, 1);
            break;
        case FDC_CMD_PERPENDICULAR: // accepted and ignored
            to_idle(fdc);
            break;
        case FDC_CMD_DUMPREG:
            fdc->result[0] = fdc->drives[0].current_cylinder;
            fdc->result[1] = fdc->drives[1].current_cylinder;
            fdc->result[2] = 0;     // drives 2 and 3 do not exist
            fdc->result[3] = 0;
            fdc->result[4] = (fdc->srt << 4) | fdc->hut;
            fdc->result[5] = (fdc->hlt << 1) | fdc->non_dma;
            fdc->result[6] = 0;     // SC/EOT of the last command, 0 is fine
            fdc->result[7] = fdc->lock ? 0x80 : 0x00;
            fdc->result[8] = build_config_byte(fdc);
            fdc->result[9] = fdc->pretrk;
            to_result(fdc, 10);
            break;
        default:
            // command_length() should make this unreachable
            fdc->st0 = 0x80;
            fdc->result[0] = 0x80;
            to_result(fdc, 1);
            break;
    }
}
/* Perform an IO read for the FDC device */
u32 fdc_io_read(void *ctx, u16 port, u8 size) {
    FDC82077 *fdc = (FDC82077 *) ctx;
    switch(port) {
        case FDC_PORT_SRA: case FDC_PORT_SRB: case 0x3F6: 
            return 0xFF;
        case FDC_PORT_DOR: 
            return fdc->dor;
        case FDC_PORT_MSR: 
            // MSR, computed from phase
            return fdc_msr(fdc);
        case FDC_PORT_TDR:
            return fdc->tdr;
        case FDC_PORT_FIFO: { // next result byte
            // if the phase is not result, return FFh and change nothing
            if(fdc->phase != FDC_PHASE_RESULT) return 0xFF;
            // take result[result_pos] and increment result_pos
            u8 res = fdc->result[fdc->result_pos];
            (fdc->result_pos)++;
            // clear irq_pending throught the helper.
            fdc_set_irq(fdc, false);
            // if result_pos == result len, set the phase to idle and zero both counters
            if(fdc->result_pos == fdc->result_len) {
                fdc->phase = FDC_PHASE_IDLE;
                fdc->result_pos = 0;
            }
            return res;
        }
        case FDC_PORT_DIR: {
            // Take the drive selected by DOR bits 1-0. 
            u8 sel = fdc->dor & FDC_DOR_DRIVE_MASK;
            // If the index is 2 or 3, there is no drive.
            // Bit 7 is set when that drive's disk_changed is true or no disk is present.
            // Bits 6-0 are not driven in PC/AT mode.
            if(sel >= 2) return 0x80;
            FDCDrive *d = &fdc->drives[sel];
            if(!d->present || d->disk_changed) return 0x80;
            return 0x00;
        }
    }
    return 0xFF;
}
/* Called when the chip comes out of reset */
static void leave_reset(FDC82077 *fdc) {
    // check if polling is disabled by CONFIGURE
    if(!fdc->polling_enabled) return;
    fdc->reset_sense_pending = true;
    fdc->reset_sense_count = 0;
    fdc->event = FDC_EVENT_RESET_POLL;
    fdc->busy_until_cycle = *fdc->clock + FDC_RESET_DELAY_CYCLES;
}
/* Fetches the byte command length */
static u8 command_length(u8 byte) {
    u8 opcode = byte & 0x1F;
    u8 flags = byte & 0xE0;
    u8 allowed, len;
    switch(opcode) {
        case FDC_CMD_SPECIFY:       allowed = 0x00;  len = 3; break;
        case FDC_CMD_SENSE_DRIVE:   allowed = 0x00;  len = 2; break;
        case FDC_CMD_WRITE_DATA:    allowed = 0xC0;  len = 9; break;
        case FDC_CMD_READ_DATA:     allowed = 0xE0;  len = 9; break;
        case FDC_CMD_RECALIBRATE:   allowed = 0x00;  len = 2; break;
        case FDC_CMD_SENSE_INT:     allowed = 0x00;  len = 1; break;
        case FDC_CMD_READ_ID:       allowed = 0x40;  len = 2; break;
        case FDC_CMD_DUMPREG:       allowed = 0x00;  len = 1; break;
        case FDC_CMD_SEEK:          allowed = 0x00;  len = 3; break;
        case FDC_CMD_VERSION:       allowed = 0x00;  len = 1; break;
        case FDC_CMD_PERPENDICULAR: allowed = 0x00;  len = 2; break;
        case FDC_CMD_CONFIGURE:     allowed = 0x00;  len = 4; break;
        case FDC_CMD_LOCK:          allowed = 0x80;  len = 1; break;
        default:                    return 0;
    }
    if(flags & ~allowed) return 0;
    return len;
}
/* Writes the DOR byte in the FDC */
static void write_dor(FDC82077 *fdc, u8 v) {
    u8 old = fdc->dor;
    fdc->dor = v;       // stored even while held in reset

    // Update the drives selected drive and motor on
    // based on the new value of DOR
    fdc->selected_drive = v & FDC_DOR_DRIVE_MASK;
    fdc->drives[0].motor_on = (v & FDC_DOR_MOTOR(0)) != 0;
    fdc->drives[1].motor_on = (v & FDC_DOR_MOTOR(1)) != 0;

    bool was_out = (old & FDC_DOR_RESET_N) != 0;
    bool is_out  = (v & FDC_DOR_RESET_N) != 0;

    if(was_out && !is_out)      // high to low, enter reset
        fdc_reset(fdc, false);
    else if(!was_out && is_out) // low to high, leave reset
        leave_reset(fdc);
    
    fdc_set_irq(fdc, fdc->irq_pending);
}
/* Writes the DSR and CCR byte in the FDC */
static void write_dsr(FDC82077 *fdc, u8 v) {
    fdc->dsr = v & 0x7F;    // bit 7 is a pulse, never stored
    fdc->ccr = v & 0x03;    // same data-rate latch as CCR

    if(v & 0x80) {          // software reset, self-clearing
        fdc_reset(fdc, false);
        if(fdc->dor & FDC_DOR_RESET_N)  // DOR may still hold the chip in reset
            leave_reset(fdc);
    }
}
/* Writes the FIFO for the FDC */
static void write_fifo(FDC82077 *fdc, u8 v) { 
    // guard the chip if it is accepting a byte right now
    if(!(fdc->dor & FDC_DOR_RESET_N)) return;       // held in reset
    if(fdc->phase == FDC_PHASE_RESULT) return;      // guest must read, not write
    if(fdc->phase == FDC_PHASE_EXECUTION) return;   // in dma mode, nothing to write

    // write first byte of command
    if(fdc->phase == FDC_PHASE_IDLE) {
        fdc->cmd[0] = v;
        fdc->cmd_len = 1;
        u8 cmd_expected = command_length(v);

        // invalid command
        if(cmd_expected == 0) {     
            fdc->st0 = 0x80;
            fdc->result[0] = 0x80;
            fdc->result_len = 1;
            fdc->result_pos = 0;
            fdc->phase = FDC_PHASE_RESULT;  // no interrupt
            return;   
        }

        fdc->cmd_expected = cmd_expected;
        if(cmd_expected == 1) {
            fdc_execute(fdc);           // sense INT, VERSION, DUMPREG, LOCK
        } else {
            fdc->phase = FDC_PHASE_COMMAND;
        }
        return;
    }

    // Parameter byte, command phase of write
    fdc->cmd[fdc->cmd_len] = v;
    (fdc->cmd_len)++;
    if(fdc->cmd_len == fdc->cmd_expected) 
        fdc_execute(fdc);                   // sets the new phase itself
}
/* Performs IO write for the FDC device */
void fdc_io_write(void *ctx, u16 port, u8 size, u32 value) {
    FDC82077 *fdc = (FDC82077 *) ctx;
    u8 v = value & 0xFF;    // 8-bit chip, upper bytes ignored
    switch(port) {
        case FDC_PORT_DOR:  write_dor(fdc, v);   break;
        case FDC_PORT_TDR:  fdc->tdr = v & 0x03; break;
        case FDC_PORT_DSR:  write_dsr(fdc, v);   break;
        case FDC_PORT_CCR:  
            fdc->ccr = v & 0x03;
            fdc->dsr = (fdc->dsr & ~0x03) | (v & 0x03);
            break;
        case FDC_PORT_FIFO: write_fifo(fdc, v);  break;
    }
}
/* Called by the machine's timer when the deadline arrives */
void fdc_tick(FDC82077 *fdc, u64 now_cycles) {
    // Early exit if nothing is pending or it is too early
    if(fdc->event == FDC_EVENT_NONE || now_cycles < fdc->busy_until_cycle) return;

    // clear the pending event first, then finish it
    enum fdc_event event = fdc->event;
    fdc->event = FDC_EVENT_NONE;
    fdc->busy_until_cycle = ~0ull;

    switch(event) {
        case FDC_EVENT_RESET_POLL:
            // Reset polling, raise the interrupt.
            fdc_set_irq(fdc, true);
            break;
        case FDC_EVENT_SEEK_DONE: {
            // Seek done, move the head to the target, clear disk_changed if a disk is in, 
            // set ST0 to 20h plus the drive, set the seek flag, raise the interrupt.
            u8 drv = fdc->seek_drive;
            if(drv < 2) {
                FDCDrive *d = &fdc->drives[drv];
                d->current_cylinder = fdc->seek_target;
                // a step with a disk in clears it
                if(d->present) d->disk_changed = false; 
            }
            fdc->st0 = 0x20 | drv;  // seek end, normal
            fdc->seek_flag = true;
            fdc_set_irq(fdc, true);
            break;
        }
        case FDC_EVENT_TRANSFER: {
            // Event transfer
            u8 drv  = fdc->cmd[1] & 0x03;
            u8 head = (fdc->cmd[1] >> 2) & 0x01;
            // for READ ID, build the seven result bytes from the head position, 
            // enter the result phase and raise the interrupt. 
            // READ DATA and WRITE DATA are not handled yet.
            if((fdc->cmd[0] & 0x1F) == FDC_CMD_READ_ID) {
                fdc->st0 = (head << 2) | drv;
                fdc->result[0] = fdc->st0;
                fdc->result[1] = 0;     // ST1
                fdc->result[2] = 0;     // ST2
                fdc->result[3] = (drv < 2) ? fdc->drives[drv].current_cylinder : 0;
                fdc->result[4] = head;
                fdc->result[5] = 1;     // R, any sector on the track
                fdc->result[6] = 2;     // N, 512 bytes
                to_result(fdc, 7);
                fdc_set_irq(fdc, true);
            }
            // READ DATA / WRITE DATA: later, with the DMA controller
            break;
        }
        default:
            break;
    }
}
/* The machine uses it to arm the timer. Returns the pending deadline, or ~0ull for none. */
u64 fdc_next_deadline(const FDC82077 *fdc) {
    return fdc->busy_until_cycle;
}
/* Directly read sectors for HLE bios */
int fdc_read_sectors_direct(FDC82077 *fdc, u8 drive, u8 cyl, u8 head, u8 sector, u8 count, u8 *dst) {
    // Valdiate the drive, presence, and CHS
    if(drive >= 2) return FDC_DIRECT_NO_DRIVE;
    FDCDrive *d = &fdc->drives[drive];

    // Validate the CHS, cylinder and head in range, 
    // sector from 1 to the track's sector count.
    if(!d->present || d->image == NULL)     return FDC_DIRECT_NO_DISK;
    if(cyl >= d->cylinders)                 return FDC_DIRECT_BAD_ADDRESS;
    if(head >= d->heads)                    return FDC_DIRECT_BAD_ADDRESS;
    if(sector == 0 || sector > d->sectors)  return FDC_DIRECT_BAD_ADDRESS;
    // Zero count succeeds without doing anything
    if(count == 0)                          return FDC_DIRECT_OK;

    // Validate the range againts the image
    // Check that lba + count fits inside the image
    u32 lba = fdc_lba_from_chs(d, cyl, head, sector);
    u32 offset = lba * 512;
    u32 length = count * 512;
    if(offset + length > d->image_size)     return FDC_DIRECT_BAD_ADDRESS;

    // Seek to lba * 512 and move count * 512 bytes
    if(fseek(d->image, offset, SEEK_SET) != 0)      return FDC_DIRECT_IO;
    if(fread(dst, 1, length, d->image) != length)   return FDC_DIRECT_IO;
    return 0;
}
/* Directly write sectors for HLE bios */
int fdc_write_sectors_direct(FDC82077 *fdc, u8 drive, u8 cyl, u8 head, u8 sector, u8 count, const u8 *src) {
    // Valdiate the drive, presence, and CHS
    // Check that lba + count fits inside the image
    if(drive >= 2) return FDC_DIRECT_NO_DRIVE;
    FDCDrive *d = &fdc->drives[drive];
    if(!d->present || d->image == NULL)     return FDC_DIRECT_NO_DISK;
    if(cyl >= d->cylinders)                 return FDC_DIRECT_BAD_ADDRESS;
    if(head >= d->heads)                    return FDC_DIRECT_BAD_ADDRESS;
    if(sector == 0 || sector > d->sectors)  return FDC_DIRECT_BAD_ADDRESS;
    if(count == 0)                          return FDC_DIRECT_OK;    // nothing to do

    // Validate the range againts the image
    u32 lba = fdc_lba_from_chs(d, cyl, head, sector);
    u32 offset = lba * 512;
    u32 length = count * 512;
    if(offset + length > d->image_size)     return FDC_DIRECT_BAD_ADDRESS;
    if(d->write_protected)                  return FDC_DIRECT_PROTECTED;

    // Seek to lba * 512 and move count * 512 bytes
    // The write refuses a protected disk and flushes afterwards
    if(fseek(d->image, offset, SEEK_SET) != 0)       return FDC_DIRECT_IO;
    if(fwrite(src, 1, length, d->image) != length)   return FDC_DIRECT_IO;
    fflush(d->image);
    return 0;
}
u32 fdc_lba_from_chs(const FDCDrive *drive, u8 cyl, u8 head, u8 sector) {
    // validate not allowing sector 0 in the caller of this function.
    return (cyl * drive->heads + head) * drive->sectors + (sector - 1);
}
