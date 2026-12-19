/********************************************* Floppy Controller Tests *********************************************
 * @file test_fdc.c
 * @author Lubrin, Clarence, U.
 * @details 82077AA floppy controller tests: registers in PC-AT mode, the three resets, the command / result
 *          state machine seen through the MSR, SENSE INTERRUPT, SEEK / RECALIBRATE, READ ID, CONFIGURE / LOCK /
 *          DUMPREG, disk images and the direct sector path used by the HLE BIOS
 *          (Intel 82077AA datasheet 290166-007: 2.1 registers, 2.2 reset, 4 phases, table 5-1 commands, 6 status).
 *
 * The FDC is driven through its public API and its ports. The machine side is a fake cycle clock
 * (fdc.clock points at it) and a fake IRQ6 wire that records its level and edges.
 */
#include <stdlib.h>
#include <unistd.h>
#include "test.h"
#include "dev/fdc82077.h"
#include "dev/dma8237.h"
#include "dev/irq.h"

#define SIZE_144M   1474560u
#define SIZE_720K    737280u
#define NO_DEADLINE (~0ull)

#define MSR_RESET   0x00    // held in reset
#define MSR_IDLE    0x80    // RQM
#define MSR_PARAM   0x90    // RQM | CB
#define MSR_EXEC    0x10    // CB (DMA mode)
#define MSR_RESULT  0xD0    // RQM | DIO | CB

/* writes all the bytes of one command to the FIFO */
#define COMMAND(...) command((u8[]) {__VA_ARGS__}, sizeof((u8[]) {__VA_ARGS__}))

static FDC82077 fdc;
static DMA8237  dma;
static u64  clock_now;
static bool irq_level;       // current level of the IRQ6 wire
static int  rises, falls;    // edges seen on it
static u8   last_irq;
static char image_path[64];

static void fake_set_irq(void *ctx, u8 irq, bool level) {
    (void) ctx;
    last_irq = irq;
    if(level && !irq_level) rises++;
    if(!level && irq_level) falls++;
    irq_level = level;
}
static const IRQLine line6 = { fake_set_irq, NULL, 6 };

static void out(u16 port, u8 v) {
    fdc_io_write(&fdc, port, 1, v);
}
static u8 in(u16 port) {
    return (u8) fdc_io_read(&fdc, port, 1);
}
static void command(const u8 *bytes, size_t n) {
    for(size_t i = 0; i < n; i++)
        out(FDC_PORT_FIFO, bytes[i]);
}
/* jump the clock to the pending deadline and let the FDC finish that event */
static void elapse(void) {
    u64 deadline = fdc_next_deadline(&fdc);
    if(deadline == NO_DEADLINE) return;
    clock_now = deadline;
    fdc_tick(&fdc, clock_now);
}
/* power-on state: hardware reset, DOR = 0, chip held in reset */
static void fresh(void) {
    memset(&fdc, 0, sizeof fdc);
    memset(&dma, 0, sizeof dma);
    clock_now = 0;
    irq_level = false;
    rises = falls = 0;
    last_irq = 0xFF;
    image_path[0] = '\0';
    dma_init(&dma, NULL);
    fdc_init(&fdc, &line6, &dma);
    fdc.clock = &clock_now;      // what machine_create does
    fdc_reset(&fdc, true);
}
/* what a guest does first: leave reset, take the polling interrupt, 4 x SENSE INTERRUPT */
static void fresh_ready(void) {
    fresh();
    out(FDC_PORT_DOR, 0x0C);
    elapse();
    for(int i = 0; i < 4; i++) {
        COMMAND(FDC_CMD_SENSE_INT);
        in(FDC_PORT_FIFO);
        in(FDC_PORT_FIFO);
    }
    rises = falls = 0;
}
/* every byte of sector `lba` is a function of the lba and its offset, so any mix-up shows */
static u8 pattern(u32 lba, u32 i) {
    return (u8) (lba * 7 + i);
}
static void make_image(u32 size) {
    strcpy(image_path, "/tmp/open386_fdc_XXXXXX");
    int fd = mkstemp(image_path);
    FILE *f = fdopen(fd, "wb");
    u8 sector[512];
    for(u32 lba = 0; lba < size / 512; lba++) {
        for(u32 i = 0; i < 512; i++)
            sector[i] = pattern(lba, i);
        fwrite(sector, 1, 512, f);
    }
    fclose(f);
}
static void drop_image(void) {
    fdc_detach_image(&fdc, 0);
    fdc_detach_image(&fdc, 1);
    if(image_path[0]) remove(image_path);
    image_path[0] = '\0';
}
static bool sector_matches(const u8 *buf, u32 lba) {
    for(u32 i = 0; i < 512; i++)
        if(buf[i] != pattern(lba, i)) return false;
    return true;
}
/* SEEK drive 0 to `cyl`, wait for IRQ6, SENSE INTERRUPT */
static void seek_to(u8 cyl) {
    COMMAND(FDC_CMD_SEEK, 0x00, cyl);
    elapse();
    COMMAND(FDC_CMD_SENSE_INT);
    in(FDC_PORT_FIFO);
    in(FDC_PORT_FIFO);
}

TEST_CASE(hardware_reset_holds_chip_in_reset) {
    fresh();
    TEST_ASSERT_EQ_U32(in(FDC_PORT_DOR), 0x00);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_RESET);
    TEST_ASSERT(fdc_next_deadline(&fdc) == NO_DEADLINE);
    TEST_ASSERT(!irq_level);
    TEST_ASSERT_EQ_U32(fdc.ccr, 0x02);              // 250K after a hardware reset

    // the FIFO takes no bytes and hands none back while held in reset
    out(FDC_PORT_FIFO, FDC_CMD_VERSION);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_RESET);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0xFF);
    TEST_ASSERT_EQ_U32(fdc.phase, FDC_PHASE_IDLE);
    TEST_ASSERT_EQ_U32(fdc.cmd_len, 0);

    // SRA and SRB do not exist in PC-AT mode
    TEST_ASSERT_EQ_U32(in(FDC_PORT_SRA), 0xFF);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_SRB), 0xFF);
}
TEST_CASE(dor_stores_select_and_motor_bits) {
    fresh();
    out(FDC_PORT_DOR, 0x1C);                        // drive 0, motor 0
    TEST_ASSERT_EQ_U32(in(FDC_PORT_DOR), 0x1C);
    TEST_ASSERT_EQ_U32(fdc.selected_drive, 0);
    TEST_ASSERT(fdc.drives[0].motor_on);
    TEST_ASSERT(!fdc.drives[1].motor_on);

    out(FDC_PORT_DOR, 0x2D);                        // drive 1, motor 1
    TEST_ASSERT_EQ_U32(in(FDC_PORT_DOR), 0x2D);
    TEST_ASSERT_EQ_U32(fdc.selected_drive, 1);
    TEST_ASSERT(!fdc.drives[0].motor_on);
    TEST_ASSERT(fdc.drives[1].motor_on);

    // still stored while held in reset
    out(FDC_PORT_DOR, 0x10);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_DOR), 0x10);
    TEST_ASSERT(fdc.drives[0].motor_on);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_RESET);

    // TDR keeps the two tape select bits
    out(FDC_PORT_TDR, 0xFF);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_TDR), 0x03);
    out(FDC_PORT_TDR, 0x01);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_TDR), 0x01);
}
TEST_CASE(leaving_reset_raises_polling_interrupt) {
    fresh();
    out(FDC_PORT_DOR, 0x0C);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_IDLE);
    TEST_ASSERT(!irq_level);                        // not inside the port write
    TEST_ASSERT(fdc_next_deadline(&fdc) == clock_now + FDC_RESET_DELAY_CYCLES);

    elapse();
    TEST_ASSERT(irq_level);
    TEST_ASSERT_EQ_U32(rises, 1);
    TEST_ASSERT_EQ_U32(last_irq, 6);
    TEST_ASSERT(fdc_next_deadline(&fdc) == NO_DEADLINE);

    // one SENSE INTERRUPT per drive, ST0 = C0h | drive, PCN = 0
    for(u8 drive = 0; drive < 4; drive++) {
        COMMAND(FDC_CMD_SENSE_INT);
        TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_RESULT);
        TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0xC0 | drive);
        TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x00);
        TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_IDLE);
        TEST_ASSERT(!irq_level);                    // dropped by the first one
    }
    TEST_ASSERT_EQ_U32(falls, 1);

    // a fifth one has nothing to report
    COMMAND(FDC_CMD_SENSE_INT);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x80);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_IDLE);
}
TEST_CASE(dor_reset_pulse_without_delay) {
    fresh_ready();
    out(FDC_PORT_DOR, 0x08);                        // enter reset
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_RESET);
    TEST_ASSERT(fdc_next_deadline(&fdc) == NO_DEADLINE);
    out(FDC_PORT_DOR, 0x08);                        // twice is harmless
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_RESET);
    out(FDC_PORT_DOR, 0x0C);                        // leave reset
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_IDLE);

    elapse();
    TEST_ASSERT(irq_level);
    TEST_ASSERT_EQ_U32(rises, 1);
    COMMAND(FDC_CMD_SENSE_INT);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0xC0);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x00);
}
TEST_CASE(dsr_software_reset_is_self_clearing) {
    fresh_ready();
    out(FDC_PORT_DSR, 0x80);
    TEST_ASSERT_EQ_U32(fdc.dsr & 0x80, 0);          // a pulse, never stored
    TEST_ASSERT_EQ_U32(in(FDC_PORT_DOR), 0x0C);     // DOR untouched
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_IDLE); // already out of reset again

    elapse();
    TEST_ASSERT(irq_level);
    COMMAND(FDC_CMD_SENSE_INT);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0xC0);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x00);

    // while DOR holds the chip in reset, the DSR pulse does not start polling
    fresh();
    out(FDC_PORT_DSR, 0x80);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_RESET);
    TEST_ASSERT(!fdc.reset_sense_pending);
    TEST_ASSERT(fdc_next_deadline(&fdc) == NO_DEADLINE);
}
TEST_CASE(ccr_and_dsr_share_the_data_rate) {
    fresh_ready();
    out(FDC_PORT_CCR, 0x00);                        // 500K
    TEST_ASSERT_EQ_U32(fdc.ccr, 0x00);
    TEST_ASSERT_EQ_U32(fdc.dsr & 0x03, 0x00);
    out(FDC_PORT_DSR, 0x03);                        // 1M
    TEST_ASSERT_EQ_U32(fdc.ccr, 0x03);
    out(FDC_PORT_CCR, 0xFD);                        // only bits 1-0 exist
    TEST_ASSERT_EQ_U32(fdc.ccr, 0x01);
    TEST_ASSERT_EQ_U32(fdc.dsr & 0x03, 0x01);

    // a software reset keeps the rate, a hardware reset goes back to 250K
    out(FDC_PORT_DOR, 0x08);
    out(FDC_PORT_DOR, 0x0C);
    TEST_ASSERT_EQ_U32(fdc.ccr, 0x01);
    fdc_reset(&fdc, true);
    TEST_ASSERT_EQ_U32(fdc.ccr, 0x02);
    TEST_ASSERT_EQ_U32(fdc.dsr & 0x03, 0x02);
}
TEST_CASE(dma_gate_masks_irq6) {
    fresh();
    out(FDC_PORT_DOR, 0x04);                        // out of reset, DMAGATE off
    elapse();
    TEST_ASSERT(fdc.irq_pending);                   // the chip has an interrupt
    TEST_ASSERT(!irq_level);                        // but the wire is disconnected
    out(FDC_PORT_DOR, 0x0C);
    TEST_ASSERT(irq_level);
    out(FDC_PORT_DOR, 0x04);
    TEST_ASSERT(!irq_level);
    TEST_ASSERT(fdc.irq_pending);
}
TEST_CASE(msr_follows_the_command_phases) {
    fresh_ready();
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_IDLE);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0xFF);    // nothing to read while idle
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_IDLE);

    // SPECIFY: 3 bytes in, no result
    out(FDC_PORT_FIFO, FDC_CMD_SPECIFY);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_PARAM);
    out(FDC_PORT_FIFO, 0xDF);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_PARAM);
    out(FDC_PORT_FIFO, 0x02);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_IDLE);

    // VERSION: 1 byte in, 1 byte out
    out(FDC_PORT_FIFO, FDC_CMD_VERSION);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_RESULT);
    out(FDC_PORT_FIFO, FDC_CMD_SPECIFY);            // writes are ignored in the result phase
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_RESULT);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x90);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_IDLE);
    TEST_ASSERT_EQ_U32(rises, 0);                   // neither raises IRQ6
}
TEST_CASE(specify_stores_timings_and_survives_reset) {
    fresh_ready();
    COMMAND(FDC_CMD_SPECIFY, 0xDF, 0x02);
    TEST_ASSERT_EQ_U32(fdc.srt, 0x0D);
    TEST_ASSERT_EQ_U32(fdc.hut, 0x0F);
    TEST_ASSERT_EQ_U32(fdc.hlt, 0x01);
    TEST_ASSERT(!fdc.non_dma);

    COMMAND(FDC_CMD_SPECIFY, 0xA1, 0x05);
    TEST_ASSERT_EQ_U32(fdc.srt, 0x0A);
    TEST_ASSERT_EQ_U32(fdc.hut, 0x01);
    TEST_ASSERT_EQ_U32(fdc.hlt, 0x02);
    TEST_ASSERT(fdc.non_dma);

    out(FDC_PORT_DSR, 0x80);                        // software reset
    TEST_ASSERT_EQ_U32(fdc.srt, 0x0A);
    TEST_ASSERT_EQ_U32(fdc.hlt, 0x02);
    TEST_ASSERT(fdc.non_dma);
    fdc_reset(&fdc, true);                          // hardware reset
    TEST_ASSERT_EQ_U32(fdc.srt, 0x0A);
    TEST_ASSERT_EQ_U32(fdc.hut, 0x01);
    TEST_ASSERT_EQ_U32(fdc.hlt, 0x02);
}
TEST_CASE(invalid_commands_return_st0_80) {
    fresh_ready();
    static const u8 invalid[] = {
        0x00, 0x01, 0xFF,
        0x8F,           // RELATIVE SEEK, not SEEK
        0x27,           // RECALIBRATE takes no SK bit
        0x83,           // SPECIFY takes no MT bit
        0x25,           // WRITE DATA takes no SK bit
        0x8A,           // READ ID takes no MT bit
    };
    for(size_t i = 0; i < sizeof invalid; i++) {
        out(FDC_PORT_FIFO, invalid[i]);
        TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_RESULT);
        TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x80);
        TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_IDLE);
    }
    TEST_ASSERT_EQ_U32(rises, 0);

    // the flag bits a command does allow are accepted
    out(FDC_PORT_FIFO, 0xE6);                       // READ DATA + MT, MFM, SK
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_PARAM);
    TEST_ASSERT_EQ_U32(fdc.cmd_expected, 9);
    out(FDC_PORT_DSR, 0x80);
    out(FDC_PORT_FIFO, 0xC5);                       // WRITE DATA + MT, MFM
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_PARAM);
    TEST_ASSERT_EQ_U32(fdc.cmd_expected, 9);
}
TEST_CASE(sense_interrupt_with_nothing_pending) {
    fresh_ready();
    COMMAND(FDC_CMD_SENSE_INT);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_RESULT);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x80);    // a single byte, no PCN
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_IDLE);
    TEST_ASSERT_EQ_U32(rises, 0);
}
TEST_CASE(sense_drive_status_builds_st3) {
    fresh_ready();
    COMMAND(FDC_CMD_SENSE_DRIVE, 0x00);             // drive 0, head 0, cylinder 0
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_RESULT);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x38);    // 28h | T0
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_IDLE);

    COMMAND(FDC_CMD_SENSE_DRIVE, 0x05);             // drive 1, head 1
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x3D);
    COMMAND(FDC_CMD_SENSE_DRIVE, 0x02);             // drive 2 does not exist: no T0
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x2A);

    seek_to(5);                                     // off track 0
    COMMAND(FDC_CMD_SENSE_DRIVE, 0x00);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x28);

    make_image(SIZE_144M);                          // write protected disk
    TEST_ASSERT_EQ_U32(fdc_attach_image(&fdc, 0, image_path, true), 0);
    COMMAND(FDC_CMD_SENSE_DRIVE, 0x00);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x78);    // 28h | T0 | WP
    TEST_ASSERT_EQ_U32(rises, 1);                   // only the seek raised IRQ6
    drop_image();
}
TEST_CASE(seek_completes_with_interrupt) {
    fresh_ready();
    COMMAND(FDC_CMD_SEEK, 0x00, 10);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_IDLE | FDC_MSR_DRV0_BUSY);   // CB clear, drive busy
    TEST_ASSERT(!irq_level);
    TEST_ASSERT(fdc_next_deadline(&fdc) == clock_now + FDC_SEEK_DELAY_CYCLES);

    elapse();
    TEST_ASSERT(irq_level);
    TEST_ASSERT_EQ_U32(rises, 1);
    TEST_ASSERT_EQ_U32(fdc.drives[0].current_cylinder, 10);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_IDLE | FDC_MSR_DRV0_BUSY);   // until SENSE INTERRUPT

    COMMAND(FDC_CMD_SENSE_INT);
    TEST_ASSERT(!irq_level);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x20);    // seek end, normal, drive 0
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 10);      // PCN
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_IDLE);

    // the head bit of the command does not show up in ST0
    COMMAND(FDC_CMD_SEEK, 0x04, 3);
    elapse();
    COMMAND(FDC_CMD_SENSE_INT);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x20);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 3);

    // and it is reported once only
    COMMAND(FDC_CMD_SENSE_INT);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x80);
}
TEST_CASE(recalibrate_returns_to_track_0) {
    fresh_ready();
    seek_to(40);
    TEST_ASSERT_EQ_U32(fdc.drives[0].current_cylinder, 40);
    rises = 0;

    COMMAND(FDC_CMD_RECALIBRATE, 0x00);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_IDLE | FDC_MSR_DRV0_BUSY);
    elapse();
    TEST_ASSERT_EQ_U32(rises, 1);
    COMMAND(FDC_CMD_SENSE_INT);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x20);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0);
    TEST_ASSERT_EQ_U32(fdc.drives[0].current_cylinder, 0);

    COMMAND(FDC_CMD_SENSE_DRIVE, 0x00);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x38);    // T0 is back
}
TEST_CASE(dir_reports_disk_change) {
    fresh_ready();
    out(FDC_PORT_DOR, 0x1C);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_DIR) & 0x80, 0x80);      // no disk in the drive

    make_image(SIZE_144M);
    TEST_ASSERT_EQ_U32(fdc_attach_image(&fdc, 0, image_path, false), 0);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_DIR) & 0x80, 0x80);      // new disk, not stepped yet
    TEST_ASSERT_EQ_U32(in(FDC_PORT_DIR) & 0x80, 0x80);      // reading does not clear it

    seek_to(1);                                             // a step with a disk in clears it
    TEST_ASSERT_EQ_U32(in(FDC_PORT_DIR) & 0x80, 0x00);

    out(FDC_PORT_DOR, 0x2D);                                // drive 1 is empty
    TEST_ASSERT_EQ_U32(in(FDC_PORT_DIR) & 0x80, 0x80);
    out(FDC_PORT_DOR, 0x1C);

    fdc_detach_image(&fdc, 0);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_DIR) & 0x80, 0x80);
    drop_image();
}
TEST_CASE(reset_aborts_a_command_in_progress) {
    fresh_ready();
    COMMAND(FDC_CMD_READ_DATA | 0x40, 0x00, 0x00);  // 3 of 9 bytes
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_PARAM);
    out(FDC_PORT_DSR, 0x80);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_IDLE);
    TEST_ASSERT_EQ_U32(fdc.cmd_len, 0);

    // the next byte is a new command, not parameter 4
    COMMAND(FDC_CMD_VERSION);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x90);

    // a reset in the result phase throws the result away
    COMMAND(FDC_CMD_VERSION);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_RESULT);
    out(FDC_PORT_DSR, 0x80);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_IDLE);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0xFF);

    // a reset during a seek cancels it: no busy bit, no seek interrupt
    COMMAND(FDC_CMD_SEEK, 0x00, 20);
    out(FDC_PORT_DOR, 0x08);
    out(FDC_PORT_DOR, 0x0C);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_IDLE);
    elapse();
    COMMAND(FDC_CMD_SENSE_INT);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0xC0);    // the polling interrupt, not 20h
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x00);
}
TEST_CASE(configure_and_dumpreg) {
    fresh_ready();
    // defaults: no implied seek, FIFO off, polling on, threshold 0
    COMMAND(FDC_CMD_DUMPREG);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_RESULT);
    for(int i = 0; i < 8; i++)
        in(FDC_PORT_FIFO);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x20);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x00);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_IDLE);

    COMMAND(FDC_CMD_SPECIFY, 0xA1, 0x04);
    COMMAND(FDC_CMD_CONFIGURE, 0x00, 0x47, 0x10);   // EIS, FIFO on, polling on, threshold 7, PRETRK 10h
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_IDLE);
    TEST_ASSERT(fdc.implied_seek);
    TEST_ASSERT(fdc.fifo_enabled);
    TEST_ASSERT_EQ_U32(fdc.fifo_threshold, 7);
    seek_to(3);

    static const u8 expected[10] = { 3, 0, 0, 0, 0xA1, 0x04, 0x00, 0x00, 0x47, 0x10 };
    COMMAND(FDC_CMD_DUMPREG);
    for(int i = 0; i < 10; i++) {
        TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_RESULT);
        TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), expected[i]);
    }
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_IDLE);
}
TEST_CASE(configure_can_disable_polling) {
    fresh_ready();
    COMMAND(FDC_CMD_CONFIGURE, 0x00, 0x10, 0x00);   // POLL = 1 disables it
    COMMAND(FDC_CMD_LOCK | 0x80);                   // keep it across the reset
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x10);
    out(FDC_PORT_DSR, 0x80);
    TEST_ASSERT(fdc_next_deadline(&fdc) == NO_DEADLINE);
    TEST_ASSERT(!fdc.reset_sense_pending);
    elapse();
    TEST_ASSERT_EQ_U32(rises, 0);
    COMMAND(FDC_CMD_SENSE_INT);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x80);
}
TEST_CASE(lock_keeps_configure_across_software_reset) {
    fresh_ready();
    COMMAND(FDC_CMD_CONFIGURE, 0x00, 0x47, 0x10);
    COMMAND(FDC_CMD_LOCK | 0x80);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_RESULT);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x10);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_IDLE);

    out(FDC_PORT_DSR, 0x80);
    TEST_ASSERT(fdc.implied_seek);
    TEST_ASSERT(fdc.fifo_enabled);
    TEST_ASSERT_EQ_U32(fdc.fifo_threshold, 7);
    TEST_ASSERT_EQ_U32(fdc.pretrk, 0x10);

    COMMAND(FDC_CMD_LOCK);                          // unlock
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x00);
    out(FDC_PORT_DSR, 0x80);
    TEST_ASSERT(!fdc.implied_seek);
    TEST_ASSERT(!fdc.fifo_enabled);
    TEST_ASSERT_EQ_U32(fdc.fifo_threshold, 0);
    TEST_ASSERT_EQ_U32(fdc.pretrk, 0);

    // a hardware reset ignores the lock and clears it
    COMMAND(FDC_CMD_CONFIGURE, 0x00, 0x47, 0x10);
    COMMAND(FDC_CMD_LOCK | 0x80);
    in(FDC_PORT_FIFO);
    fdc_reset(&fdc, true);
    TEST_ASSERT(!fdc.lock);
    TEST_ASSERT(!fdc.implied_seek);
    TEST_ASSERT(!fdc.fifo_enabled);
}
TEST_CASE(read_id_reports_the_head_position) {
    fresh_ready();
    make_image(SIZE_144M);
    TEST_ASSERT_EQ_U32(fdc_attach_image(&fdc, 0, image_path, false), 0);
    out(FDC_PORT_DOR, 0x1C);
    seek_to(7);
    rises = 0;

    COMMAND(FDC_CMD_READ_ID | 0x40, 0x04);          // MFM, head 1, drive 0
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_EXEC);
    TEST_ASSERT(!irq_level);
    TEST_ASSERT(fdc_next_deadline(&fdc) == clock_now + FDC_TRANSFER_DELAY_CYCLES);

    elapse();
    TEST_ASSERT(irq_level);
    TEST_ASSERT_EQ_U32(rises, 1);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_RESULT);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x04);    // ST0: normal, head 1, drive 0
    TEST_ASSERT(!irq_level);                        // dropped by reading the result
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x00);    // ST1
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 0x00);    // ST2
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 7);       // C
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 1);       // H
    u8 r = in(FDC_PORT_FIFO);                       // R: any sector on the track
    TEST_ASSERT(r >= 1 && r <= 18);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_RESULT);
    TEST_ASSERT_EQ_U32(in(FDC_PORT_FIFO), 2);       // N: 512 bytes
    TEST_ASSERT_EQ_U32(in(FDC_PORT_MSR), MSR_IDLE);
    drop_image();
}
TEST_CASE(attach_image_detects_geometry) {
    fresh();
    make_image(SIZE_144M);
    TEST_ASSERT_EQ_U32(fdc_attach_image(&fdc, 0, image_path, false), 0);
    TEST_ASSERT(fdc.drives[0].present);
    TEST_ASSERT(fdc.drives[0].disk_changed);
    TEST_ASSERT(!fdc.drives[0].write_protected);
    TEST_ASSERT_EQ_U32(fdc.drives[0].image_size, SIZE_144M);
    TEST_ASSERT_EQ_U32(fdc.drives[0].cylinders, 80);
    TEST_ASSERT_EQ_U32(fdc.drives[0].heads, 2);
    TEST_ASSERT_EQ_U32(fdc.drives[0].sectors, 18);

    // read-only, on the second drive, replacing nothing
    TEST_ASSERT_EQ_U32(fdc_attach_image(&fdc, 1, image_path, true), 0);
    TEST_ASSERT(fdc.drives[1].present);
    TEST_ASSERT(fdc.drives[1].write_protected);

    // re-attaching read-write clears the protection of the previous disk
    TEST_ASSERT_EQ_U32(fdc_attach_image(&fdc, 1, image_path, false), 0);
    TEST_ASSERT(!fdc.drives[1].write_protected);

    // there are only two drives
    TEST_ASSERT(fdc_attach_image(&fdc, 2, image_path, false) != 0);

    // detach, twice
    fdc_detach_image(&fdc, 0);
    TEST_ASSERT(!fdc.drives[0].present);
    TEST_ASSERT(fdc.drives[0].image == NULL);
    TEST_ASSERT(fdc.drives[0].disk_changed);
    fdc_detach_image(&fdc, 0);
    TEST_ASSERT(!fdc.drives[0].present);
    drop_image();

    // 720K
    make_image(SIZE_720K);
    TEST_ASSERT_EQ_U32(fdc_attach_image(&fdc, 0, image_path, false), 0);
    TEST_ASSERT_EQ_U32(fdc.drives[0].cylinders, 80);
    TEST_ASSERT_EQ_U32(fdc.drives[0].heads, 2);
    TEST_ASSERT_EQ_U32(fdc.drives[0].sectors, 9);
    drop_image();

    // a size that is no floppy format, and a file that does not exist
    make_image(512 * 100);
    TEST_ASSERT(fdc_attach_image(&fdc, 0, image_path, false) != 0);
    TEST_ASSERT(!fdc.drives[0].present);
    drop_image();
    TEST_ASSERT(fdc_attach_image(&fdc, 0, "/tmp/open386_fdc_no_such_image", false) != 0);
    TEST_ASSERT(!fdc.drives[0].present);
}
TEST_CASE(reset_keeps_the_attached_image) {
    fresh();
    make_image(SIZE_144M);
    TEST_ASSERT_EQ_U32(fdc_attach_image(&fdc, 0, image_path, false), 0);
    fdc_reset(&fdc, true);
    TEST_ASSERT(fdc.drives[0].present);
    TEST_ASSERT(fdc.drives[0].image != NULL);
    TEST_ASSERT_EQ_U32(fdc.drives[0].sectors, 18);
    out(FDC_PORT_DOR, 0x0C);
    out(FDC_PORT_DSR, 0x80);
    TEST_ASSERT(fdc.drives[0].present);

    static u8 buf[512];
    TEST_ASSERT_EQ_U32(fdc_read_sectors_direct(&fdc, 0, 0, 0, 1, 1, buf), 0);
    TEST_ASSERT(sector_matches(buf, 0));
    drop_image();
}
TEST_CASE(lba_from_chs_1440k) {
    FDCDrive d = { .cylinders = 80, .heads = 2, .sectors = 18 };
    TEST_ASSERT_EQ_U32(fdc_lba_from_chs(&d,  0, 0,  1), 0);
    TEST_ASSERT_EQ_U32(fdc_lba_from_chs(&d,  0, 0, 18), 17);
    TEST_ASSERT_EQ_U32(fdc_lba_from_chs(&d,  0, 1,  1), 18);
    TEST_ASSERT_EQ_U32(fdc_lba_from_chs(&d,  0, 1, 18), 35);
    TEST_ASSERT_EQ_U32(fdc_lba_from_chs(&d,  1, 0,  1), 36);
    TEST_ASSERT_EQ_U32(fdc_lba_from_chs(&d, 40, 1,  9), 1466);
    TEST_ASSERT_EQ_U32(fdc_lba_from_chs(&d, 79, 1, 18), 2879);

    FDCDrive d720 = { .cylinders = 80, .heads = 2, .sectors = 9 };
    TEST_ASSERT_EQ_U32(fdc_lba_from_chs(&d720,  0, 1, 1), 9);
    TEST_ASSERT_EQ_U32(fdc_lba_from_chs(&d720, 79, 1, 9), 1439);
}
TEST_CASE(direct_read_returns_sector_data) {
    fresh();
    make_image(SIZE_144M);
    TEST_ASSERT_EQ_U32(fdc_attach_image(&fdc, 0, image_path, false), 0);
    static u8 buf[512 * 3];

    TEST_ASSERT_EQ_U32(fdc_read_sectors_direct(&fdc, 0, 0, 0, 1, 1, buf), 0);
    TEST_ASSERT(sector_matches(buf, 0));
    TEST_ASSERT_EQ_U32(fdc_read_sectors_direct(&fdc, 0, 0, 0, 18, 1, buf), 0);     // last sector of a track
    TEST_ASSERT(sector_matches(buf, 17));
    TEST_ASSERT_EQ_U32(fdc_read_sectors_direct(&fdc, 0, 0, 1, 1, 1, buf), 0);      // head 1
    TEST_ASSERT(sector_matches(buf, 18));
    TEST_ASSERT_EQ_U32(fdc_read_sectors_direct(&fdc, 0, 79, 1, 18, 1, buf), 0);    // last sector of the disk
    TEST_ASSERT(sector_matches(buf, 2879));

    // several sectors in one call
    TEST_ASSERT_EQ_U32(fdc_read_sectors_direct(&fdc, 0, 2, 0, 5, 3, buf), 0);
    TEST_ASSERT(sector_matches(buf, 76));
    TEST_ASSERT(sector_matches(buf + 512, 77));
    TEST_ASSERT(sector_matches(buf + 1024, 78));

    // count 0 does nothing and is not an error
    memset(buf, 0xEE, 512);
    TEST_ASSERT_EQ_U32(fdc_read_sectors_direct(&fdc, 0, 0, 0, 1, 0, buf), 0);
    TEST_ASSERT_EQ_U32(buf[0], 0xEE);

    // bad CHS, bad drive, past the end of the disk
    TEST_ASSERT(fdc_read_sectors_direct(&fdc, 0,  0, 0,  0, 1, buf) != 0);
    TEST_ASSERT(fdc_read_sectors_direct(&fdc, 0,  0, 0, 19, 1, buf) != 0);
    TEST_ASSERT(fdc_read_sectors_direct(&fdc, 0,  0, 2,  1, 1, buf) != 0);
    TEST_ASSERT(fdc_read_sectors_direct(&fdc, 0, 80, 0,  1, 1, buf) != 0);
    TEST_ASSERT(fdc_read_sectors_direct(&fdc, 0, 79, 1, 18, 2, buf) != 0);
    TEST_ASSERT(fdc_read_sectors_direct(&fdc, 1,  0, 0,  1, 1, buf) != 0);         // no disk in B
    TEST_ASSERT(fdc_read_sectors_direct(&fdc, 2,  0, 0,  1, 1, buf) != 0);

    // the direct path bypasses the controller: no interrupt, no state, no protection change
    TEST_ASSERT_EQ_U32(rises, 0);
    TEST_ASSERT_EQ_U32(fdc.phase, FDC_PHASE_IDLE);
    TEST_ASSERT_EQ_U32(fdc.drives[0].current_cylinder, 0);
    drop_image();

    make_image(SIZE_144M);
    TEST_ASSERT_EQ_U32(fdc_attach_image(&fdc, 0, image_path, true), 0);
    TEST_ASSERT_EQ_U32(fdc_read_sectors_direct(&fdc, 0, 0, 0, 1, 1, buf), 0);
    TEST_ASSERT(fdc.drives[0].write_protected);
    drop_image();
}
TEST_CASE(direct_write_round_trip) {
    fresh();
    make_image(SIZE_144M);
    TEST_ASSERT_EQ_U32(fdc_attach_image(&fdc, 0, image_path, false), 0);
    static u8 src[1024], buf[1024];
    for(u32 i = 0; i < sizeof src; i++)
        src[i] = (u8) (0xA5 ^ i);

    // two sectors ending on the last sector of a track
    TEST_ASSERT_EQ_U32(fdc_write_sectors_direct(&fdc, 0, 3, 1, 17, 2, src), 0);
    TEST_ASSERT_EQ_U32(fdc_read_sectors_direct(&fdc, 0, 3, 1, 17, 2, buf), 0);
    TEST_ASSERT(memcmp(src, buf, sizeof src) == 0);

    // the neighbours are untouched
    TEST_ASSERT_EQ_U32(fdc_read_sectors_direct(&fdc, 0, 3, 1, 16, 1, buf), 0);
    TEST_ASSERT(sector_matches(buf, 141));
    TEST_ASSERT_EQ_U32(fdc_read_sectors_direct(&fdc, 0, 4, 0, 1, 1, buf), 0);
    TEST_ASSERT(sector_matches(buf, 144));

    // flushed: a second reader of the file sees it without a detach
    FILE *f = fopen(image_path, "rb");
    TEST_ASSERT(f != NULL);
    if(f != NULL) {
        fseek(f, 142 * 512, SEEK_SET);
        TEST_ASSERT_EQ_U32(fread(buf, 1, 1024, f), 1024);
        TEST_ASSERT(memcmp(src, buf, sizeof src) == 0);
        fclose(f);
    }

    // bad CHS and past the end of the disk
    TEST_ASSERT(fdc_write_sectors_direct(&fdc, 0,  0, 0,  0, 1, src) != 0);
    TEST_ASSERT(fdc_write_sectors_direct(&fdc, 0,  0, 0, 19, 1, src) != 0);
    TEST_ASSERT(fdc_write_sectors_direct(&fdc, 0, 79, 1, 18, 2, src) != 0);
    TEST_ASSERT(fdc_write_sectors_direct(&fdc, 1,  0, 0,  1, 1, src) != 0);
    TEST_ASSERT(!fdc.drives[0].write_protected);
    drop_image();
}
TEST_CASE(direct_write_refuses_a_protected_disk) {
    fresh();
    make_image(SIZE_144M);
    TEST_ASSERT_EQ_U32(fdc_attach_image(&fdc, 0, image_path, true), 0);
    static u8 src[512], buf[512];
    memset(src, 0x5A, sizeof src);

    TEST_ASSERT(fdc_write_sectors_direct(&fdc, 0, 0, 0, 1, 1, src) != 0);
    TEST_ASSERT(fdc.drives[0].write_protected);     // still protected afterwards
    TEST_ASSERT_EQ_U32(fdc_read_sectors_direct(&fdc, 0, 0, 0, 1, 1, buf), 0);
    TEST_ASSERT(sector_matches(buf, 0));            // and the sector is unchanged
    drop_image();
}
TEST_CASE(read_data_moves_sectors_through_dma) {
    // READ DATA 46h on drive 0 with DMA channel 2 programmed for N sectors:
    // MSR = 10h during execution, IRQ6 at terminal count, result ST0 ST1 ST2 C H R N (table 5-6)
    TEST_SKIP(M4_dma8237);
}
TEST_CASE(write_data_moves_sectors_through_dma) {
    // WRITE DATA 45h: same flow with memory -> image, ST1 = 02h on a write protected disk
    TEST_SKIP(M4_dma8237);
}
TEST_MAIN_BEGIN("fdc")
TEST_RUN(hardware_reset_holds_chip_in_reset);
TEST_RUN(dor_stores_select_and_motor_bits);
TEST_RUN(leaving_reset_raises_polling_interrupt);
TEST_RUN(dor_reset_pulse_without_delay);
TEST_RUN(dsr_software_reset_is_self_clearing);
TEST_RUN(ccr_and_dsr_share_the_data_rate);
TEST_RUN(dma_gate_masks_irq6);
TEST_RUN(msr_follows_the_command_phases);
TEST_RUN(specify_stores_timings_and_survives_reset);
TEST_RUN(invalid_commands_return_st0_80);
TEST_RUN(sense_interrupt_with_nothing_pending);
TEST_RUN(sense_drive_status_builds_st3);
TEST_RUN(seek_completes_with_interrupt);
TEST_RUN(recalibrate_returns_to_track_0);
TEST_RUN(dir_reports_disk_change);
TEST_RUN(reset_aborts_a_command_in_progress);
TEST_RUN(configure_and_dumpreg);
TEST_RUN(configure_can_disable_polling);
TEST_RUN(lock_keeps_configure_across_software_reset);
TEST_RUN(read_id_reports_the_head_position);
TEST_RUN(attach_image_detects_geometry);
TEST_RUN(reset_keeps_the_attached_image);
TEST_RUN(lba_from_chs_1440k);
TEST_RUN(direct_read_returns_sector_data);
TEST_RUN(direct_write_round_trip);
TEST_RUN(direct_write_refuses_a_protected_disk);
TEST_RUN(read_data_moves_sectors_through_dma);
TEST_RUN(write_data_moves_sectors_through_dma);
TEST_MAIN_END()
