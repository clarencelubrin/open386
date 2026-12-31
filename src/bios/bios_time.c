// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* BIOS Time Services *********************************************
 * @file bios_time.c
 * @author Lubrin, Clarence, U.
 * @details INT 1Ah time services and the IRQ0 tick handler.
 */
#include "bios/bios.h"
#include "machine/machine.h"

#define BIOS_IDLE_POLL_GAP  64      // most cycles between two tick reads of a loop that does nothing but wait

/* Read one CMOS register through the index/data ports */
static u8 cmos_read(BIOS *bios, u8 reg) {
    Machine *m = bios->m;
    io_write(&m->io, 0x70, 1, reg);     // select the register
    return io_read(&m->io, 0x71, 1);    // read its value
}
/* Write one CMOS register through the index/data ports */
static void cmos_write(BIOS *bios, u8 reg, u8 value) {
    Machine *m = bios->m;
    io_write(&m->io, 0x70, 1, reg);     // select the register
    io_write(&m->io, 0x71, 1, value);   // store its value
}
/* INT 1Ah: tick count since midnight and the real-time clock's time of day. */
void bios_int1a_time(BIOS *bios, CPU *cpu) {
    // AH selects the function, as in every BIOS service.
    u8 ah = cpu_get_reg(cpu, REG_AH, SIZE_BYTE);

    switch(ah) {
        // Read the tick count
        // The count is a 32-bit number in BDA, split to high and low half in CX/DX
        // AL reports whether midnight has passed since the last call
        case 0x00: {
            u16 low   = bios_bda_read16(bios, BDA_TIMER_TICKS);
            u16 high  = bios_bda_read16(bios, BDA_TIMER_TICKS + 2);
            u8 rolled = bios_bda_read8(bios, BDA_TIMER_OVERFLOW);

            cpu_set_reg(cpu, REG_ECX, SIZE_WORD, high);     // CX:DX = ticks since midnight
            cpu_set_reg(cpu, REG_EDX, SIZE_WORD, low);
            cpu_set_reg(cpu, REG_AL,  SIZE_BYTE, rolled);   // non-zero if midnight passed
            bios_bda_write8(bios, BDA_TIMER_OVERFLOW, 0);   // reading clears the flag
            bios_set_carry(cpu, false);

            // A guest that only waits
            // The same count as a few instructions ago means a loop that asks again and again until the
            // tick changes. Nothing else happens in it, so the machine may jump to the next timer event.
            // A loop that does real work between two reads takes longer than the gap and is left alone.
            Machine *m = bios->m;
            if(m->cfg.idle_skip) {
                u32 ticks = ((u32) high << 16) | low;
                if(ticks == bios->poll_ticks && m->clock - bios->poll_cycle <= BIOS_IDLE_POLL_GAP)
                    m->idle_wait = true;
                bios->poll_ticks = ticks;
                bios->poll_cycle = m->clock;
            }
            break;
        }

        // Set the tick count
        // Join CX and DX and store them
        case 0x01: {
            u16 high = cpu_get_reg(cpu, REG_ECX, SIZE_WORD);
            u16 low  = cpu_get_reg(cpu, REG_EDX, SIZE_WORD);
            bios_bda_write32(bios, BDA_TIMER_TICKS, ((u32)high << 16) | low);
            bios_bda_write8 (bios, BDA_TIMER_OVERFLOW, 0);
            bios_set_carry(cpu, false);
            break;
        }

        // Read the real-time clock
        // Battery-backed chip, reached through port 70h and 71h
        // Registers 04h, 02h and 00h are hours, minutes and seconds
        // They are stored in BCD, which is also the format the caller expects
        case 0x02: {
            u8 hours   = cmos_read(bios, 0x04);         // already BCD
            u8 minutes = cmos_read(bios, 0x02);
            u8 seconds = cmos_read(bios, 0x00);

            cpu_set_reg(cpu, REG_CH, SIZE_BYTE, hours);
            cpu_set_reg(cpu, REG_CL, SIZE_BYTE, minutes);
            cpu_set_reg(cpu, REG_DH, SIZE_BYTE, seconds);
            cpu_set_reg(cpu, REG_DL, SIZE_BYTE, 0);     // no daylight saving
            bios_set_carry(cpu, false);
            break;
        }

        // Set the real-time clock's time
        // CH, CL and DH are hours, minutes and seconds in BCD, DL bit 0 is daylight saving
        // SET freezes the clock while the three registers change
        // Clearing it makes the device count from the new time
        case 0x03: {
            u8 hours    = cpu_get_reg(cpu, REG_CH, SIZE_BYTE);
            u8 minutes  = cpu_get_reg(cpu, REG_CL, SIZE_BYTE);
            u8 seconds  = cpu_get_reg(cpu, REG_DH, SIZE_BYTE);
            u8 dst      = cpu_get_reg(cpu, REG_DL, SIZE_BYTE) & 0x01;
            u8 status_b = cmos_read(bios, 0x0B);

            cmos_write(bios, 0x0B, status_b | 0x80);        // SET on
            cmos_write(bios, 0x00, seconds);
            cmos_write(bios, 0x02, minutes);
            cmos_write(bios, 0x04, hours);

            // keep the periodic and alarm enables, 24-hour, BCD, SET off
            status_b = (status_b & 0x60) | 0x02 | dst;
            cmos_write(bios, 0x0B, status_b);
            bios_set_carry(cpu, false);
            break;
        }

        // Read the real-time clock's date
        // Registers 32h, 09h, 08h and 07h are century, year, month and day
        // They are stored in BCD, which is also the format the caller expects
        case 0x04: {
            u8 century = cmos_read(bios, 0x32);             // already BCD
            u8 year    = cmos_read(bios, 0x09);
            u8 month   = cmos_read(bios, 0x08);
            u8 day     = cmos_read(bios, 0x07);

            cpu_set_reg(cpu, REG_CH, SIZE_BYTE, century);
            cpu_set_reg(cpu, REG_CL, SIZE_BYTE, year);
            cpu_set_reg(cpu, REG_DH, SIZE_BYTE, month);
            cpu_set_reg(cpu, REG_DL, SIZE_BYTE, day);
            bios_set_carry(cpu, false);
            break;
        }

        // Set the real-time clock's date
        // CH, CL, DH and DL are century, year, month and day in BCD
        // The other bits of status B stay as they were
        case 0x05: {
            u8 century  = cpu_get_reg(cpu, REG_CH, SIZE_BYTE);
            u8 year     = cpu_get_reg(cpu, REG_CL, SIZE_BYTE);
            u8 month    = cpu_get_reg(cpu, REG_DH, SIZE_BYTE);
            u8 day      = cpu_get_reg(cpu, REG_DL, SIZE_BYTE);
            u8 status_b = cmos_read(bios, 0x0B);

            cmos_write(bios, 0x0B, status_b | 0x80);        // SET on
            cmos_write(bios, 0x32, century);
            cmos_write(bios, 0x09, year);
            cmos_write(bios, 0x08, month);
            cmos_write(bios, 0x07, day);
            cmos_write(bios, 0x0B, status_b & 0x7F);        // SET off
            bios_set_carry(cpu, false);
            break;
        }

        default:
            LOG(LOG_WARN, LOGC_BIOS, "INT 1Ah: unsupported function %02Xh", ah);
            bios_set_carry(cpu, true);
            break;
    }

}
/* IRQ0, 18.2 times a second: advance the BDA tick count and wrap at midnight. */
void bios_irq0_timer(BIOS *bios, CPU *cpu) {
    Machine *m = bios->m;

    // Advance the tick count
    // The PIT fires IRQ0 about 18.2 times a second, and each one adds 1.
    u32 ticks = bios_bda_read16(bios, BDA_TIMER_TICKS)
              | ((u32)bios_bda_read16(bios, BDA_TIMER_TICKS + 2) << 16);
    ticks = ticks + 1;

    // Wrap at midnight
    if(ticks >= BIOS_TICKS_PER_DAY) {
        ticks = 0;
        bios_bda_write8(bios, BDA_TIMER_OVERFLOW, 1);
    }
    bios_bda_write32(bios, BDA_TIMER_TICKS, ticks);

    // Floppy motor timeout
    // The timer interrupt decrements it and switches the motors off when it reaches 0.
    // The value 0Ch written to the controller's DOR keeps it out of reset 
    // with interrupts enabled, and all motor bits clear.
    u8 timeout = bios_bda_read8(bios, BDA_FLOPPY_TIMEOUT);
    if(timeout > 0) {
        timeout = timeout - 1;
        bios_bda_write8(bios, BDA_FLOPPY_TIMEOUT, timeout);
        if(timeout == 0) {
            u8 motors = bios_bda_read8(bios, BDA_FLOPPY_MOTOR);
            bios_bda_write8(bios, BDA_FLOPPY_MOTOR, motors & 0xF0);   // clear the motor-on bits
            io_write(&m->io, 0x3F2, 1, 0x0C);                         // DOR: motors off, controller enabled
        }
    }

    // User tick
    // A guest that has hooked INT 1Ch gets one call per tick
    // The acknowledge waits until its routine returns to the resume stub
    if(bios_vector_hooked(bios, BIOS_INT_USER_TICK)) {
        bios_call_guest(bios, cpu, BIOS_INT_USER_TICK, BIOS_RESUME_IRQ0);
        return;
    }

    // Acknowledge the interrupt
    io_write(&m->io, 0x20, 1, 0x20);                                  // end-of-interrupt to the master PIC
}
/* IRQ0 after the INT 1Ch hook has returned, only the acknowledge is left */
void bios_irq0_resume(BIOS *bios, CPU *cpu) {
    Machine *m = bios->m;
    io_write(&m->io, 0x20, 1, 0x20);                                  // end-of-interrupt to the master PIC
}