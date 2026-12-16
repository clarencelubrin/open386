// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* PIC 8259 *********************************************
 * @file pic8259.c
 * @author Lubrin, Clarence, U.
 * @details 8259A Programmable Interrupt Controller
 * 
 * The 8259A is an Intel chip from 1976 that manages hardware interrupt requests for the CPU. 
 * The CPU has one INTR pin, and a PC has many devices that want attention. The PIC sits between them:
 *                                  +-----+              +-----+
 *      Devices ->           IR0 -> |     | -> INTR   -> | CPU |
 *              -> IRQ Lines ... -> | PIC | <- INTA   <- |     |     
 *              ->           IR7 -> |     | -> vector -> |     |
 *                                  +-----+              +-----+
 * - Watches for interrupt request from devices based on the IRQ line
 * - Applies mask and priority among multiple requests
 * - Determine which handler should run, tells CPU a vector number
 * 
 * Cascading PIC
 * - IRQ2 serves as the slave output of the slave PIC
 * 
 *          IRQ0 PIT Timer
 *  Master  IRQ1 keyboard                               IRQ8        CMOS clock
 *          IRQ2 <---------- Slave output ----- SLAVE   IRQ9        (redirect)
 *          IRQ3 COM2                                   IRQ10-11    free
 *          IRQ4 COM1                                   IRQ11       PS/2 mouse
 *          IRQ5 LPT2/sound                             IRQ12       FPU
 *          IRQ6 floppy                                 IRQ14-15    IDE disks
 *          IRQ7 LPT1
 *           |
 *           +----------------> INTR ----------> CPU
 * 
 * Three registers that matters in PIC8259A
 * > IRR (interrupt request)    - which interrupt line is requesting, changed by the device raising its IRQ
 * > IMR (interrupt mask)       - ignore the interrupt line, set by the guest writing port 0x21/0xA1
 * > ISR (interrupt in service) - which interrupt line handler is running right now, set on INTA, cleared by EOI
 *
 * Priority
 * - Lower IRQ number has higher priority.
 * - Higher priority IRQ can preempt lower priority ones.
 *
 * EOI (End of interrupt)
 * - signal of handler to signify that the interrupt handler is finished executing
 * 
 * Setup Sequence
 * - At power-on, the PIC doesn't know which vectors to use. The BIOS programs it with ICWs (Initialization Command Words)
 *   a fixed 4-byte sequence per chip
 *      > ICW1 - port 0x20 - start initialization and cascaded, ICW4 follows
 *      > ICW2 - port 0x21 - vector base 0x08 for the master, 0x70 for the slave
 *      > ICW3 - port 0x21 - cascade wiring, slave is on IRQ2
 *      > ICW4 - port 0x21 - mode (8086 mode, normal EOI)
 * - After initialization, writes to the ports are OCWs (Operation command words),
 *   writing the IMR, sending EOI, and selecting whether a read of 0x20 return IRR or ISR.
 */
#include "dev/pic8259.h"

static void pic_chip_reset(PIC8259 *pic) {
    // Everything masks until the guest programs it
    pic->irr = 0;
    pic->isr = 0;
    pic->imr = 0xFF;
    pic->init_state = PIC_INIT_NONE;
    pic->read_isr = false;
    pic->auto_eoi = false;
    pic->poll_mode = false;
    pic->priority_base = 7;     // IR7 the lowest, IR0 the highest
    pic->last_irr_lines = 0;    
    pic->elcr = 0;              // all edge-triggered
}
static void ack_line(PIC8259 *chip, u8 irq) {
    u8 bit = 1 << (irq & 7);
    if(!(chip->elcr & bit)) chip->irr &= ~bit;   // edge, request consumed
    if(!chip->auto_eoi)     chip->isr |=  bit;   // now "in service"
}
static int pic_highest_in_service(const PIC8259 *chip) {
    for(int k=0; k<8; k++) {
        u32 irq = (chip->priority_base + 1 + k) & 7;
        if(chip->isr & (1 << irq)) return irq;
    }
    return -1;
}
void pic_init(PICPair *pic, void (*intr_out)(void *ctx, bool level), void *ctx) {
    pic->intr_out = intr_out;
    pic->ctx = ctx;
    pic->master.is_master = true;
    pic->slave.is_master = false;
    pic_reset(pic);
}
void pic_reset(PICPair *pic) {
    // everything masked until the guest programs it
    pic_chip_reset(&pic->master);
    pic_chip_reset(&pic->slave);
    pic->master.vector_base = 0x08;
    pic->slave.vector_base = 0x70;
}
void pic_set_irq(PICPair *pic, u8 irq, bool level) {
    // ISA interrupts are edge triggered. PIC latches a request on rising edge.
    // request stays latched even after falling edge.
    PIC8259 *chip = (irq < 8) ? &pic->master : &pic->slave;
    u8 bit = 1 << (irq & 7);
    bool was = chip->last_irr_lines & bit;  // check previous irr line
    if(level) chip->last_irr_lines |= bit;  // set the bit
    else      chip->last_irr_lines &= ~bit; // clear bit
    if(chip->elcr & bit) {          // level-triggered, IRR follows the wire
        if(level) chip->irr |= bit;
        else chip->irr &= ~bit;
    } else if(level && !was) {      // edge, latch on 0->1 only
        chip->irr |= bit;
    }
    // edge + falling, leave IRR alone, the request stays latched
    pic_update_output(pic);
}
/* After receiving INTA, send the calculated vector based on the irq */
u8 pic_acknowledge(PICPair *pic) {
    int irq = pic_highest_pending(&pic->master);
    // CPP handles spurious interrupts by detecting IRQ7
    // this signals that the pending interrupt is lost
    if(irq < 0)                             // request vanished (level line dropped)
        return pic->master.vector_base + 7; // spurious IRQ7, no ISR bit set
    ack_line(&pic->master, irq);
    u8 vec = 0;
    if(irq == PIC_CASCADE_IRQ) {            // the winner is the slave chip
        int s = pic_highest_pending(&pic->slave);
        if(s < 0) vec = pic->slave.vector_base + 7;
        else {
            ack_line(&pic->slave, s);
            vec = pic->slave.vector_base + s;
        }
    } else {
        vec = pic->master.vector_base + irq;
    }
    pic_update_output(pic);
    return vec;
}
bool pic_has_pending(const PICPair *pic) {
    return pic_highest_pending(&pic->master) >= 0;
}
u32 pic_io_read(void *ctx, u16 port, u8 size) {
    PICPair *pair = (PICPair *) ctx;
    // Bits 0 and 7 of the port pick the target
    PIC8259 *chip = (port & 0x80) ? &pair->slave : &pair->master;
    u8 a0 = port & 1;       // 0=command port; 1=data port
    if(a0 == 1) return chip->imr;
    if(chip->poll_mode){    // poll acts like an ACK done by software
        chip->poll_mode = false;
        int irq = pic_highest_pending(chip);    // get highest priority pending irq
        if(irq < 0) return 0;                   // return if get irq fails
        ack_line(chip, irq);                    // set ack
        pic_update_output(pair);                // update the pic output
        return 0x80 | irq;
    }
    return chip->read_isr ? chip->isr : chip->irr;
}
/* Decodes the command written */
void pic_io_write(void *ctx, u16 port, u8 size, u32 value) {
    // PIC8259 have different types of command word, initialization command word and
    // operational control word. ICW1 (Initialization control word) sets the edge triggered level,
    // single/cascade mode, address interval/bits, and whenever ICW4 follows
    // OCW2 sends non-specific, or specific EOI and manages priority rotations
    // OCW3 selects IRR or ISR for reading, sets/resets special mask mode, or enables polling
    PICPair *pair = (PICPair *) ctx;
    // Bits 0 and 7 of the port pick the target
    PIC8259 *chip = (port & 0x80) ? &pair->slave : &pair->master;
    u8 a0 = port & 1;   // 0=command port; 1=data port

    // Command port (A0 = 0)
    if(a0 == 0) {
        // Bits 4 and 3 tell the three word types apart
        if(value & 0x10) {          // ICW1 (start initialization)
            chip->icw1 = value;
            chip->imr = 0; chip->isr = 0;       // clear interrupt service and mask
            chip->priority_base = 7;            // set priority base
            chip->special_mask_mode = false;    // clear special mask mode
            chip->single_mode = value & 0x02;   // set single mode based on the 2nd bit of value
            chip->elcr = (value & 0x8) ? 0xFF : 0;    // set elcr mask if LTIM is set
            chip->init_state = PIC_INIT_ICW2;   // set init state to ICW2
            // When IC4=0, clear all ICW4 functions
            if(!(value & 0x01)) {
                chip->auto_eoi = false;
                chip->icw4 = 0;
            }
        } else if(value & 0x08) {   // OCW3 (Register Reads, Polling, and Special Mask Mode)
            // RR=1 - RIS select ISR or IRR
            if(value & 0x02) chip->read_isr = value & 0x01;
            chip->poll_mode = value & 0x04;
        } else {                    // OCW2 (EOI and rotation)
            // OCW2 Bits
            // 0 R SL EOI 0 0 L2 L1 L0
            //   ^  ^  ^      ^  ^  ^
            //   |  |  |      |  |  |
            //   *  *  *      +--+--+---- IR Level to be act upon
            //   0  0  1 - Non specific EIO Command
            //   0  1  1 - Specific EIO commands
            //   1  0  1 - Rotate on non specific EIO command
            //   1  1  0 - Set priority command
            u32 cmd = value >> 5;
            int n = pic_highest_in_service(chip);
            // clear the highest-priority set ISR bit
            if(cmd == 0x1) {                                    // 0b001
                if(n >= 0) chip->isr &= ~(1 << n);
            }
            if(cmd == 0x3) chip->isr &= ~(1 << (value & 7));    // 0b011
            if(cmd == 0x6) chip->priority_base = value & 7;     // 0b110
            if(cmd == 0x5) {                                    // 0b101
                if(n >= 0) chip->isr &= ~(1 << n);  
                chip->priority_base = n;
            }
        }
    } 
    // Data port (A0 = 1)
    else {
        // What write means depend on init_state
        // State machine to determine what current state it is in
        switch(chip->init_state) {
            case PIC_INIT_ICW2:
                chip->vector_base = value & 0xF8;   // low three bits are the IRQ, so not part of the base
                chip->init_state = chip->single_mode ? 
                                    (chip->icw1 & 1 ? PIC_INIT_ICW4 : PIC_INIT_NONE) : 
                                    PIC_INIT_ICW3;
                break;
            case PIC_INIT_ICW3: 
                chip->icw3 = value;
                // ICW1 bit 0 indicates if ICW4 follows next
                chip->init_state = chip->icw1 & 1 ? PIC_INIT_ICW4 : PIC_INIT_NONE;
                break;
            case PIC_INIT_ICW4: 
                chip->icw4 = value;
                chip->auto_eoi = value & 0x02;
                chip->init_state = PIC_INIT_NONE;
                break;
            case PIC_INIT_NONE: 
                chip->imr = value;  // OCW1 mask
                break; 
        }
    }
    pic_update_output(pair);
}
int pic_highest_pending(const PIC8259 *pic) {
    // Walk the eight lanes from the highest priority to the lowest
    // If a pending request is hit first, it will be serviced
    // If in-service bit first, everything with lower priority is blocked
    u8 pending = pic->irr & ~pic->imr;
    for(int k=0; k<8; k++) {
        // loop in order, from highest priority to lowest priority
        // based on the set priority_base
        u8 irq = (pic->priority_base + 1 + k) & 7;
        if((pic->isr & (1 << irq)) && !pic->special_mask_mode)
            return -1;  // equal or higher means already in service, blocked
        if(pending & (1 << irq))
            return irq;
    }
    return -1;
}
void pic_update_output(PICPair *pic) {
    // slave output -> master IR2 (treat as a level wire)
    if(pic_highest_pending(&pic->slave) >= 0) 
        pic->master.irr |= (1 << 2);    // set bit
    else
        pic->master.irr &= ~(1 << 2);   // clear bit
    
    // master output -> CPU
    pic->intr_out(pic->ctx, pic_highest_pending(&pic->master) >= 0);
}
