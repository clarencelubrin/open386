// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* PIT 8254 *********************************************
 * @file pit8254.c
 * @author Lubrin, Clarence, U.
 * @details 8254 Programmable Interval Timer
 * 
 * The Intel 8254 is a counter/timer device designed to solvethe common timing control problems in microcomputer
 * system design. It provides three independent 16-bit counters, each capable of handling clock inputs up to 10MHz
 * All modes are software programmable. The 8254 is a superset of the 8253.
 * 
 * The PIT is the device that raises IRQ0 on a steady schedule. 
 * 
 * Block Diagram
 * 
 *          +----------+    |     +----------+
 * D7-D0 -> | Data Bus |===>|<===>| Counter  |<- CLK 0  --------+
 *          | Buffer   |    |     |     0    |<- GATE 0 -- ON   |
 *          |          |    |     |          |-> OUT 0          |
 *          +----------+    |     +----------+                  |
 *                |         |Bus        ^                       |
 *          +----------+    |           |                       |
 * RDB ---->|          |    | +---------+                       |
 * WRB ---->| Read/    |    | |   +----------+                  |
 *          | Write    |--+ |<===>| Counter  |<- CLK 1  --------+
 *          | Logic    |  | | |   |     1    |<- GATE 1 -- ON   |
 * A0 ----->|          |  | | |   |          |-> OUT 1          |
 * A1 ----->|          |  | | |   +----------+                  |
 *          +----------+  | | |         ^                       |
 *               ^        | | |         |                       |
 *               |        | | +---------+                       |
 * CB -----------+        | | |   +----------+                  |
 *          +----------+  | | |   | Counter  |<- CLK 2  --------+
 *          | Control  |<-+ | |   |     2    |<- GATE 2 --+     |
 *          | Word     |    | |   |          |-> OUT 2  ------------> Port 61h bit
 *          | Register |    | |   +----------+            |     |     bit 1
 *          |          |<-==| |         ^             Port 61h  |
 *          +----------+    | |         |              Bit 0    |
 *               |            |         |                 +-----+---- 1.193182 MHz
 *               +------------+---------+
 * 
 * Control Word Format
 * +--------------------------------------------+
 * | SC1   SC0   RW1   RW0   M2   M1   M0   BCD |
 * +--------------------------------------------+
 * - SC (Select counter)
 *      > 00 - Select counter 0
 *      > 01 - Select counter 1
 *      > 10 - Select counter 2
 *      > 11 - Read-back operations
 * - RW (Read/write)
 *      > 00 - Counter latch command
 *      > 01 - R/W least significant bit only
 *      > 10 - R/W most significant bit only
 *      > 11 - R/W LSB first then MSB.
 * - M (Mode 0-5)
 * - BCD - BCD=0 Binary counter 16-bits; 
 *         BCD=1 Binary coded decimal counter (4 Decades) 
 * 
 * Program Ports
 * 0x43 - Control word ports
 * 0x40/0x41/0x42 - Channel ports
 * 
 * Modes
 * - Mode 0 (Interrupt on terminal count) - one shot delays
 * - Mode 2 (Rate generator) - for system tick (IRQ0)
 * - Mode 3 (Square wave) - for speaker tones, also IRQ0 on many BIOSes
 */
#include "dev/pit8254.h"
#include "util/log.h"

/* Converts CR to period */
static u32 period(PITChannel *ch) {
    return ch->reload ? ch->reload : 65536;
}
/* CPU cycles since the anchor, converted to PIT ticks (rounds down) */
static u64 ticks_since(PIT8254 *pit, PITChannel *ch, u64 now) {
    // A low GATE stops the count where it was, or at the anchor when the count was written after that
    if(!ch->gate)
        now = ch->gate_low_cycle > ch->last_update_cycle ? ch->gate_low_cycle : ch->last_update_cycle;
    u64 c = now - ch->last_update_cycle;
    u64 hz = pit->core_hz;
    return (c / hz) * PIT_FREQ_HZ + 
           (c % hz) * PIT_FREQ_HZ / hz; // floor
}
/* PIT ticks converted to CPU cycles (rounds up, so a deadline never fires early) */
static u64 cycles_for(PIT8254 *pit, u64 ticks) {
    u64 hz = pit->core_hz;
    u64 t = ticks;
    return (t / PIT_FREQ_HZ) * hz + 
          ((t % PIT_FREQ_HZ) * hz + PIT_FREQ_HZ - 1) / PIT_FREQ_HZ;
}
/* What CE would hold now */
static u64 current_count(PIT8254 *pit, PITChannel *ch, u64 now) {
    u64 p = period(ch);
    u64 t = ticks_since(pit, ch, now);
    return p - (t % p);
}
void pit_init(PIT8254 *pit, u32 core_hz, const IRQLine *irq0) {
    pit->core_hz = core_hz;
    pit->irq0 = *irq0;
    pit_reset(pit);
}
static void ch_reset(PITChannel *ch, int i) {
    ch->mode = 0;
    ch->access = PIT_ACCESS_LOHI;
    ch->reload = 0;
    // Clear the flags
    ch->latched = false;
    ch->status_latched = false;
    ch->write_hi_next = false;
    ch->read_hi_next = false;
    ch->out = false;
    ch->null_count = true;
    ch->last_update_cycle = 0;
    ch->gate_low_cycle = 0;
    // Channels 0 and 1 have GATE wired high,
    // Channel 2's gate is port 61h bit 0, which starts as off
    ch->gate = (i != 2);
    ch->next_event_cycle = ~0ull;   // disarmed
}
void pit_reset(PIT8254 *pit) {
    for(int i=0; i<3; i++)
        ch_reset(&pit->ch[i], i);
}
/* Set who is told the level of channel 2's OUT pin */
void pit_set_speaker_callback(PIT8254 *pit, void (*cb)(void *ctx, bool level), void *ctx) {
    pit->speaker_out = cb;
    pit->speaker_ctx = ctx;
}
/* Drive the GATE pin of a channel. Only channel 2 has one that moves, port 61h bit 0. */
void pit_set_gate(PIT8254 *pit, u8 channel, bool level) {
    if(channel > 2) return;
    PITChannel *ch = &pit->ch[channel];
    if(ch->gate == level) return;       // no edge, and no clock needed before the machine has set one
    u64 now = *pit->clock;

    if(!level) {
        // Falling edge, the count stands still from here
        ch->gate = false;
        ch->gate_low_cycle = now;
    } else {
        // Rising edge
        // Modes 2 and 3 load the count again and start a new period
        // The other modes carry on from where they stopped, so the anchor moves by the time spent low
        bool counted_before = ch->gate_low_cycle > ch->last_update_cycle;
        if(ch->mode == 2 || ch->mode == 3 || !counted_before)
            ch->last_update_cycle = now;
        else
            ch->last_update_cycle += now - ch->gate_low_cycle;
        ch->gate = true;
        if(!ch->null_count && ch->mode != 0)
            ch->next_event_cycle = now + cycles_for(pit, period(ch));
    }
    if(channel == 2 && pit->speaker_out)
        pit->speaker_out(pit->speaker_ctx, pit_get_out(pit, 2));
}
/* Level of the OUT pin of a channel now, worked out from the count so no timer has to run for it */
bool pit_get_out(const PIT8254 *pit, u8 channel) {
    if(channel > 2) return false;
    // The helpers take the PIT without const, they only read it
    PIT8254 *p = (PIT8254 *) pit;
    PITChannel *ch = &p->ch[channel];
    if(!pit->clock) return ch->out;

    switch(ch->mode) {
        case 0:
            // Low from the count write until the count has run out, then high
            if(ch->null_count) return ch->out;
            return ticks_since(p, ch, *pit->clock) >= period(ch);
        case 2:
            // High, a low GATE holds it there
            // The one tick it goes low at the end of a period is too short to matter to a reader
            return true;
        case 3: {
            // High with no count yet or a low GATE, else high for the first half of each period
            // An odd count stays high for the longer half
            if(ch->null_count || !ch->gate) return true;
            u64 n = period(ch);
            return ticks_since(p, ch, *pit->clock) % n < (n + 1) / 2;
        }
        default:
            return ch->out;
    }
}
u32 pit_io_read(void *ctx, u16 port, u8 size) {
    PIT8254 *pit = (PIT8254 *) ctx;
    u8 idx = port & 3;
    if(idx == 3) return 0xFF;       // control registers can't be read on the 8254
    PITChannel *ch = &pit->ch[idx];
    if(ch->status_latched) {
        ch->status_latched = false; // clear status latched
        return ch->status_latch;
    }
    u32 value = ch->latched ? ch->latch : current_count(pit, ch, *pit->clock);
    switch(ch->access) {
        case PIT_ACCESS_LO:
            ch->latched = false;
            return value & 0xFF;
        case PIT_ACCESS_HI:
            ch->latched = false;
            return value >> 8;
        case PIT_ACCESS_LOHI:
            if(!ch->read_hi_next) {
                ch->read_hi_next = true;
                return value & 0xFF;        // low byte first
            } else {
                ch->read_hi_next = false;
                ch->latched = false;        // snapshot fully consumed
                return (value >> 8) & 0xFF; // then high byte
            }
        default:
            break;
    }
    return 0xFF;
}
void pit_io_write(void *ctx, u16 port, u8 size, u32 value) {
    PIT8254 *pit = (PIT8254 *) ctx;
    // Get the current time
    u64 now = *pit->clock;
    u8 idx = port & 3;
    u8 byte = value & 0xFF;  // get first byte in the value as the byte to write

    // Control word
    if(idx == 3) {
        // Decode the control word
        u8 sc = value >> 6;         // upper two bits
        u8 rw = (value >> 4) & 3;   // bits 4-6
        u8 mode = (value >> 1) & 7; // bits 1-3
        u8 bcd = value & 1;         // bit 0

        // Read-back command (8254 only), 
        // can be skipped at first, logged and return
        // simulating first byte of a LOHI count stops the counter
        if(sc == 3) {
            LOG(LOG_DEBUG, LOGC_MACHINE, "read-back command accessed for the first time. simulating LOHI count stops the counter.");
            return;
        }

        PITChannel *ch = &pit->ch[sc];
        // Get the channel from select counter bit
        if(rw == 0) {               // Counter latch command
            if(!ch->latched) {
                ch->latch = current_count(pit, ch, now);
                ch->latched = true;
            }
            // A second latch before reading is ignored
            // The first snapshot winds
            return;
        } else {                    // New mode programmed
            if(mode >= 6)           // 6 and 7 are aliases for 2 and 3
                mode -= 4;
            // set access, mode, and bcd
            ch->access = rw;
            ch->mode = mode;
            ch->bcd = bcd;
            // clear flags
            ch->write_hi_next = false;
            ch->read_hi_next = false;
            ch->latched = false;
            ch->null_count = true;
            ch->out = mode != 0;
            ch->next_event_cycle = ~0;
            if(sc == 0) irq_line_lower(&pit->irq0); // wire idles low
            return;
        }
    }
    // Count write, ports 0x40-0x42
    PITChannel *ch = &pit->ch[idx];
    switch(ch->access) {
        case PIT_ACCESS_LO:
            ch->reload = byte;
            break;
        case PIT_ACCESS_HI:
            ch->reload = byte << 8;
            break;
        case PIT_ACCESS_LOHI:
            if(!ch->write_hi_next) {    // low byte
                ch->reload = (ch->reload & 0xFF00) | byte;
                ch->write_hi_next = true;
                return;                 // will not continue to the on complete instructions below
            } else {                    // high byte
                ch->reload = (ch->reload & 0x00FF) | byte << 8;
                ch->read_hi_next = false;
            }
            break;
        default:
            break;
    }
    ch->last_update_cycle = now; // the anchpr, counting starts here
    ch->null_count = false;
    if(ch->mode == 0) {
        ch->out = false;    // set to lower irq0
        ch->null_count = false;
        if(idx == 0) irq_line_lower(&pit->irq0);
    }
    ch->next_event_cycle = now + cycles_for(pit, period(ch));
}
void pit_tick(PIT8254 *pit, u64 now_cycles) {
    // Only function whre edges happen
    // Get the current time
    for(int i=0; i<3; i++) {
        PITChannel *ch = &pit->ch[i];
        if(ch->next_event_cycle > now_cycles) continue;
        switch(ch->mode) {
            case 0:
                ch->out = true;             // set to high
                // irq line raise if ch0
                if(i == 0) irq_line_raise(&pit->irq0);
                ch->next_event_cycle = ~0;  // one shot, done
                break;
            case 2: case 3:
                // irq line pulse if ch0
                if(i == 0) irq_line_pulse(&pit->irq0);
                u32 p = period(ch);
                u64 k = ticks_since(pit, ch, now_cycles) / p + 1;
                // Next boundary strictly after now
                ch->next_event_cycle = ch->last_update_cycle + cycles_for(pit, k * p);
                break;
        }
    }
}
u64 pit_next_deadline(const PIT8254 *pit) {
    return pit->ch[0].next_event_cycle;
}
