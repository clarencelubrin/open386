// SPDX-License-Identifier: GPL-2.0-or-later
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
#include <math.h>

/* Calculate and update the checksum in the CMOS RAM */
static void update_checksum(CMOSRtc *cmos) {
    u32 sum = 0;
    // sum out ram from 0x10-0x2D
    for(int i=0x10; i<=0x2D; i++) {
        sum += cmos->ram[i];
    }
    cmos->ram[0x2E] = sum >> 8;   // high byte
    cmos->ram[0x2F] = sum & 0xFF; // low byte
}
static u64 guess_seconds(CMOSRtc *cmos, u64 now) {
    return cmos->base_time + (now - cmos->base_cycle) / cmos->core_hz;
}
static u32 encode(CMOSRtc *cmos, u32 v) {
    return (cmos->ram[CMOS_STATUS_B] & CMOS_STATUS_B_BINARY) ? v : cmos_to_bcd(v);
}
static u8 decode(CMOSRtc *cmos, u8 v) {
    if(cmos->ram[CMOS_STATUS_B] & CMOS_STATUS_B_BINARY)
        return v;
    return cmos_from_bcd(v);
}
static bool check_uip(CMOSRtc *cmos, u64 now) {
    u64 frac = (now - cmos->base_cycle) % cmos->core_hz;
    return frac >= cmos->core_hz - cmos->core_hz / 4096;        // ~244 microsec window before the boundary
}
static void update_irq(CMOSRtc *cmos) {
    // PF/AU/UF that are enabled
    // the three flags are aligned in the same bit position deliberately by Motorolla
    u8 pending = cmos->ram[CMOS_STATUS_C] & cmos->ram[CMOS_STATUS_B] & 0x70;
    // Set/unset the IRQF flag and raise/lower the IRQ line
    if(pending) {
        cmos->ram[CMOS_STATUS_C] |= CMOS_STATUS_C_IRQF;
        irq_line_raise(&cmos->irq8);
    } else {
        cmos->ram[CMOS_STATUS_C] &= ~CMOS_STATUS_C_IRQF;
        irq_line_lower(&cmos->irq8);
    }
}
static void refresh_clock(CMOSRtc *cmos, u64 now) {
    time_t t = (time_t) guess_seconds(cmos, now);
    struct tm tm_buf;                       // gmtime_r fills a struct YOU own
    struct tm *tm_ptr = &tm_buf;
    gmtime_r(&t, tm_ptr);   // UTC, local time can be a config option later
    cmos->ram[CMOS_SECONDS] = encode(cmos, tm_ptr->tm_sec);
    cmos->ram[CMOS_MINUTES] = encode(cmos, tm_ptr->tm_min);
    if(cmos->ram[CMOS_STATUS_B] & CMOS_STATUS_B_24H)
        cmos->ram[0x04] = encode(cmos, tm_ptr->tm_hour);
    else {
        u32 h = tm_ptr->tm_hour % 12;
        if(h == 0) h = 12;
        // MSB is the PM flag
        cmos->ram[0x04] = encode(cmos, h) | (tm_ptr->tm_hour >= 12 ? 0x80 : 0);
    }
    cmos->ram[CMOS_DAY_OF_WEEK] = encode(cmos, tm_ptr->tm_wday + 1);    // 1 = sunday
    cmos->ram[CMOS_DAY_OF_MONTH] = encode(cmos, tm_ptr->tm_mday);       // day of month
    cmos->ram[CMOS_MONTH] = encode(cmos, tm_ptr->tm_mon + 1);           // tm_mon is 0-11
    cmos->ram[CMOS_YEAR] = encode(cmos, tm_ptr->tm_year % 100);         // cap to 99 yrs
    cmos->ram[CMOS_CENTURY] = encode(cmos, (tm_ptr->tm_year + 1900) / 100); // century
}
static bool is_leap(u32 year) {
    return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}
/* Seconds from 1970-01-01 00:00:00 to the given date and time. month is 1-12, day is 1-31. */
static u64 to_epoch(u32 year, u8 month, u8 day, u8 hour, u8 min, u8 sec) {
    static const u16 before_month[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    
    // whole years before this one
    u32 y = year - 1;                                      
    u64 days = (u64) y * 365 + y / 4 - y / 100 + y / 400;
    days = days - 719162;

    // whole months before this one
    days = days + before_month[month - 1];
    if(month > 2 && is_leap(year))
        days = days + 1;

    // whole days before this one
    days = days + (day - 1);                 

    return days * 86400 + (u64) hour * 3600 + (u64) min * 60 + sec;
}
/* The guest changed the clock registers, make the time in the RAM the new starting point. */
static void rebase_clock(CMOSRtc *cmos, u64 now) {
    // Decode the fields the guest left in the RAM
    u8 raw_hour = cmos->ram[CMOS_HOURS];
    u8 sec   = decode(cmos, cmos->ram[CMOS_SECONDS]);
    u8 min   = decode(cmos, cmos->ram[CMOS_MINUTES]);
    u8 day   = decode(cmos, cmos->ram[CMOS_DAY_OF_MONTH]);
    u8 month = decode(cmos, cmos->ram[CMOS_MONTH]);
    u32 year = (u32) decode(cmos, cmos->ram[CMOS_CENTURY]) * 100 + decode(cmos, cmos->ram[CMOS_YEAR]);
    u8 hour;
    if(cmos->ram[CMOS_STATUS_B] & CMOS_STATUS_B_24H)
        hour = decode(cmos, raw_hour);
    else {
        hour = decode(cmos, raw_hour & 0x7F) % 12;      // 12 AM is hour 0
        if(raw_hour & 0x80) hour = hour + 12;           // bit 7 is the PM flag
    }

    // Refuse a date that cannot be converted, the old time keeps running
    if(sec > 59 || min > 59 || hour > 23)        return;
    if(day < 1 || day > 31 || month < 1 || month > 12 || year < 1970) return;
    if(month == 2 && day > 28 && !is_leap(year)) return;
    
    // The clock now counts from this moment
    cmos->base_time = (time_t) to_epoch(year, month, day, hour, min, sec);
    cmos->base_cycle = now;
    cmos->next_update_cycle = now + cmos->core_hz;
}
/* Store core_hz, copy the IRQ line, call reset */
void cmos_init(CMOSRtc *cmos, u32 core_hz, const IRQLine *irq8) {
    cmos->core_hz = core_hz;
    cmos->irq8 = *irq8;
    cmos_reset(cmos);
}
/* Reset the cmos chip */
void cmos_reset(CMOSRtc *cmos) {
    cmos->ram[CMOS_STATUS_A] = 0x26;    // divider 010 (32.768 kHz), rate 6 (1024 Hz)
    cmos->ram[CMOS_STATUS_B] = 0x02;    // 24-hour, BCD, all interrupts off
    cmos->ram[CMOS_STATUS_C] = 0x00;
    cmos->ram[CMOS_STATUS_D] = 0x80;    // VRT battery OK
    cmos->index = 0;
    cmos->nmi_disabled = false;
    cmos->base_cycle = cmos->clock ? *(cmos->clock) : 0;
    cmos->next_update_cycle = cmos->base_cycle + cmos->core_hz;
    cmos->next_periodic_cycle = ~0; // PIE is off
    cmos->base_time = time(NULL);
    irq_line_lower(&cmos->irq8);    // lower the irq8 line
}
static u64 rate_hz(CMOSRtc *cmos) {
    u32 rs = cmos->ram[CMOS_STATUS_A] & 0x0F;
    if(rs == 0) return 0;       // off
    if(rs < 3)  rs += 7;        // chip quirk. 1,2 behave like 8,9
    return 32768 >> (rs - 1);   // 6 -> 1024 Hz, 15 -> 2 Hz
}
static void reprogram_periodic(CMOSRtc *cmos, u64 now) {
    u64 f = rate_hz(cmos);
    // when periodic IRQ bit is not set or freq is off
    // set next periodic cycle to MAX value
    if(!(cmos->ram[CMOS_STATUS_B] & CMOS_STATUS_B_PIE) || f == 0) {
        cmos->next_periodic_cycle = ~0;
        return;
    }
    cmos->periodic_anchor = now;
    cmos->next_periodic_cycle = now + (cmos->core_hz + f - 1) / f;
}
u64 cmos_next_deadline(const CMOSRtc *cmos) {
    return cmos->next_update_cycle < cmos->next_periodic_cycle
         ? cmos->next_update_cycle : cmos->next_periodic_cycle;   // C has no built-in min()
}
/* Write 0x15/0x16, 0x17/0x18, 0x30/0x31, then recompute the checksum at 0x2E/0x2F */
void cmos_set_memory_sizes(CMOSRtc *cmos, u32 base_kb, u32 extended_kb) {
    // Load base low byte, high byte, then
    // load extended low byte, high byte to 0x17/0x18, 0x30/0x31
    cmos->ram[0x15] = base_kb & 0xFF;     cmos->ram[0x16] = base_kb >> 8;
    cmos->ram[0x17] = extended_kb & 0xFF; cmos->ram[0x18] = extended_kb >> 8;
    cmos->ram[0x30] = extended_kb & 0xFF; cmos->ram[0x31] = extended_kb >> 8;
    update_checksum(cmos);
}
/* Sets the floppy drives A/B to the cmos */
void cmos_set_floppy_types(CMOSRtc *cmos, u8 drive_a, u8 drive_b) {
    cmos->ram[CMOS_FLOPPY_TYPE] = (drive_a << 4) | (drive_b & 0x0F);
    update_checksum(cmos);
}
u8 cmos_get_floppy_type(CMOSRtc *cmos) {
    return cmos->ram[CMOS_FLOPPY_TYPE];
}
/* Read CMOS from port */
u32 cmos_io_read(void *ctx, u16 port, u8 size) {
    CMOSRtc *cmos = (CMOSRtc *) ctx;
    u8 idx = cmos->index;
    // Port 0x70 cannot read
    if((port & 1) == 0) return 0xFF;

    // Port 0x71 read
    // Case 0x00..0x09, 0x32
    if(idx <= 0x09 || idx == 0x32) {
        if(!(cmos->ram[CMOS_STATUS_B] & CMOS_STATUS_B_SET)) 
            refresh_clock(cmos, *cmos->clock);
        return cmos->ram[idx];
    } 
    // Case CMOS_STATUS_A
    else if(idx == CMOS_STATUS_A) {
        // check for update in progress (UIP) then set the flag
        // to indicate if there is an internal time/date update actively happening
        // or update cycle is complete/haven't started yet.
        bool uip = check_uip(cmos, *cmos->clock);
        return (cmos->ram[CMOS_STATUS_A] & 0x7F) | (uip ? 0x80 : 0);
    }     
    // Case CMOS_STATUS_C
    else if(idx == CMOS_STATUS_C) {
        u8 r = cmos->ram[CMOS_STATUS_C];
        cmos->ram[CMOS_STATUS_C] = 0;
        update_irq(cmos);
        return r;                           // read = acknowledge
    } 
    // Default case
    return cmos->ram[idx];
}
/* Write to CMOS from port */
void cmos_io_write(void *ctx, u16 port, u8 size, u32 value) {
    CMOSRtc *cmos = (CMOSRtc *) ctx;
    u64 now = *cmos->clock;
    u8 v = value & 0xFF;
    
    // Port 0x70, write index and nmi_disabled entry
    if((port & 1) == 0) {
        cmos->index = v & 0x7F;
        cmos->nmi_disabled = v & 0x80;
        return;
    }
    // Port 0x71, write based on the value
    switch(cmos->index) {
        case CMOS_STATUS_C: case CMOS_STATUS_D:
            return; // readonly
        case CMOS_STATUS_A:
            cmos->ram[CMOS_STATUS_A] = (cmos->ram[CMOS_STATUS_A] & 0x80) | (v & 0x7F);
            reprogram_periodic(cmos, now);
            break;
        case CMOS_STATUS_B: {
            u8 old = cmos->ram[CMOS_STATUS_B];
            bool set_on  = !(old & CMOS_STATUS_B_SET) &&  (v & CMOS_STATUS_B_SET);
            bool set_off =  (old & CMOS_STATUS_B_SET) && !(v & CMOS_STATUS_B_SET);

            // SET turns on
            // bring the registers up to date, they stay frozen from here
            if(set_on) refresh_clock(cmos, now);

            cmos->ram[CMOS_STATUS_B] = v;

            // SET turns off
            // the registers hold the time the guest wants, count from it
            if(set_off) rebase_clock(cmos, now);

            reprogram_periodic(cmos, now);
            update_irq(cmos);
            break;
        }
        default:
            cmos->ram[cmos->index] = v;
    }
}
static bool alarm_matches(CMOSRtc *cmos) {
    u8 alarms[3] = {1, 3, 5};   // alarm
    u8 fields[3] = {0, 2, 4};   // expected field
    for(int i=0; i<3; i++) {
        u8 alarm = alarms[i]; 
        u8 field = fields[i];
        if(cmos->ram[alarm] >= 0xC0) continue;  // dont care values
        if(cmos->ram[alarm] != cmos->ram[field]) return false;
    }
    return true;
}
static u64 elapsed_periods(CMOSRtc *cmos, u64 now_cycles) {
    u64 f = rate_hz(cmos);
    return (now_cycles - cmos->periodic_anchor) * f / cmos->core_hz;
}
/* Fire due events, set the flag bits in status C, raise IRQ8 if enabled, schedule the next periodic edge */
void cmos_tick(CMOSRtc *cmos, u64 now_cycles) {
    if(now_cycles >= cmos->next_update_cycle && !(cmos->ram[CMOS_STATUS_B] & CMOS_STATUS_B_SET)) {
        cmos->ram[CMOS_STATUS_C] |= CMOS_STATUS_C_UF;
        refresh_clock(cmos, now_cycles);
        if(alarm_matches(cmos))
            cmos->ram[CMOS_STATUS_C] |= CMOS_STATUS_C_AF;
        u64 s = (now_cycles - cmos->base_cycle) / cmos->core_hz + 1;
        cmos->next_update_cycle = cmos->base_cycle + s * cmos->core_hz;
    }

    if(now_cycles >= cmos->next_periodic_cycle) {
        cmos->ram[CMOS_STATUS_C] |= CMOS_STATUS_C_PF;
        u64 n = elapsed_periods(cmos, now_cycles) + 1;
        u64 f = rate_hz(cmos);
        cmos->next_periodic_cycle = cmos->periodic_anchor + (n * cmos->core_hz + f - 1) / f;
    }
    update_irq(cmos);
}
/* Comvert byte value to BCD */
u8 cmos_to_bcd(u8 v) {
    return ((v / 10) << 4) | (v % 10);
}
/* Convert BCD to hexadecimal */
u8 cmos_from_bcd(u8 v) {
    return (v >> 4) * 10 + (v & 0x0F);
}
