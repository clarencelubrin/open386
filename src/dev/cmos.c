/********************************************* CMOS RTC *********************************************
 * @file cmos.c
 * @author Lubrin, Clarence, U.
 * @details MC146818 RTC/CMOS
 * 
 * Motorolla MC14618
 * 
 * Real-time clock (RTC) 
 * - Records seconds, minutes, hours, day, month and year. 
 * - This is the only place a PC can learn the date at boot. The PIT only measures intervals.
 *
 * Battery-backed RAM
 * - 114 spare bytes that survives power-off.
 * - BIOS stores machien configuration there. Memory size, floppy type, hard disk types
 * 
 * Ports
 * - 70h - choose which byte/indexes byte, stores the index
 * - 71h - read/write that byte through data port, uses the index
 * Note: bit 7 gates the NMI. 
 * 
 * Register map
 * > 00-09 - the clock
 * > 0A (status A)        - bit 7 update in progress, don't read now
 *                        - bits 3-0 rate select for the periodic interrupt
 * > 0B (status B)        - what the lock does and how it reports
 * > 0C (status C)        - why it interrupted, read it to acknowledge
 * > 0D (status D)        - bit 7 indicates battery OK
 * > 0E (diagnostic)      - POST error flags
 * > 0F (shutdown status) - tells tehBIOS what to do after soft reset
 * > 10 (floppy types)    - high nibble = drive A, low nibble = drive B
 * > 12, 14 (disk type, equipment byte)
 * > 15-16 (base memory in KB)
 * > 17-18 (extended memory in KB)
 * > 2E-2F (checksum in 0x10-0x2D)
 * > 30-31 (extended memory)
 * > 32 (century) - (0x19/0x20)
 * 
 * Status B (0x0B) sets how time are formatted, and how to encode them
 * - BINARY (bit 2) - 0 means clock reports value in BCD.
 * - 24h (bit 1) - chooses 24-hour or 12-hour time
 * - PIE, AIE, UIE (bits 6, 5, 4) - enables three interrupt sources: periodic, alarm, and update-ended (once per second)
 * - SET (bit 7) - freezes the clock while software writes a new time
 * 
 * Status C (0x0C) is read acknowledge, reading it returns which source fired and clears it.
 * - Bit 7=any irq; 6=periodic; 5=alarm; 4=update
 * - If IRQ8 handler forgets to read register C, the chip never raises IRQ8 again
 * 
 * Shutdown status (0x0F)
 * - resets the CPU through the 8042 (machine_request_reset) and BIOS reads 0x0F at boot to resume the program
 *   instead of running a full POST.
 * 
 * IRQ8 - the second timer in the PC
 * - RTC raises IRQ8, which goes to the slave PIC line 0, then cascade, then master IR2
 * 
 * Source
 * - Periodic     (enabled by B.PIE) - 32768 >> (rate − 1) Hz from A[3:0]. The default rate 6 gives 1024 Hz.
 * - Update-ended (enabled by B.UIE) - once per second, right after the seconds tick over
 * - Alarm        (enabled by B.AIE) - when hh:mm:ss matches the alarm registers
 */
#include "dev/cmos.h"

/* Store core_hz, copy the IRQ line, call reset */
void cmos_init(CMOSRtc *cmos, u32 core_hz, const IRQLine *irq8) {
    O386_STUB_TODO(M1);
}
/* Reset the cmos chip */
void cmos_reset(CMOSRtc *cmos) {
    O386_STUB_TODO(M1);
}
/* Write 0x15/0x16, 0x17/0x18, 0x30/0x31, then recompute the checksum at 0x2E/0x2F */
void cmos_set_memory_sizes(CMOSRtc *cmos, u32 base_kb, u32 extended_kb) {
    O386_STUB_TODO(M1);
}
/* Sets the floppy drives A/B to the cmos */
void cmos_set_floppy_types(CMOSRtc *cmos, u8 drive_a, u8 drive_b) {
    O386_STUB_TODO(M1);
}
/* Read CMOS from port */
u32 cmos_io_read(void *ctx, u16 port, u8 size) {
    O386_STUB_TODO(M1);
    return 0xFF;
}
/* Write to CMOS from port */
void cmos_io_write(void *ctx, u16 port, u8 size, u32 value) {
    O386_STUB_TODO(M1);
}
/* Fire due events, set the flag bits in status C, raise IRQ8 if enabled, schedule the next periodic edge */
void cmos_tick(CMOSRtc *cmos, u64 now_cycles) {
    O386_STUB_TODO(M3);
}
/* Comvert byte value to BCD */
u8 cmos_to_bcd(u8 v) {
    O386_STUB_TODO(M1);
    return 0;
}
/* Convert BCD to hexadecimal */
u8 cmos_from_bcd(u8 v) {
    O386_STUB_TODO(M1);
    return 0;
}
