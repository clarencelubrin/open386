// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************** Interrupt & Exception ********************************************
 * @file interrupt.c
 * @author Lubrin, Clarence, U.
 * @details Declares exception and interrupt delivery extension points.
 *
 * Interrupts
 * (1) Maskable interrupts - signallede via INTR pin
 * (2) Non-maskable interrupts - which are signalled via NMI pin
 * 
 * Exception
 * (1) Processor detected - further classified as faults, traps, and aborts
 * (2) Programmed - instruction INTO, INT3, INT n, and BOUND can trigger instruction. Software interrupt but processor handle them as exception
 * 
 * Exception Classification:
 * (1) Faults - Exceptions that are reported "before" the instruction causing the exception
 *            - Restores the machine state to the state prior of the beginning of the execution of the faulting execution
 * (2) Traps  - Exception that is reported at the instruction boundary immediately after the instruction in which the exception was detected.
 *            - Allows execution of the program or task to be continued without loss of program continuity.
 * (3) Abort  - Permits neither precise location of the instruction causing the exception nor restart of the program that caused the exception.
 *            - Used to report severe errors, such as hardware errors.
 * 
 * Enabling and Disabling interrupts
 * - Processor services interrupt and exception only between end of one instruction and beginning of the next.
 * - For repeat prefix, interrupt and exception may occur between operation.
 * 
 * NMI Mask further NMIs
 * - While NMI handler is executing, processor ignores further interrupt signals at the NMI pin until the next IRET instruction is executed.
 * 
 * IF Mask INTR
 * - Interrupt-enable flag controls the acceptance of external interrupts signalled via INTR pin.
 * - IR=0, INTR interrupts are inhibited
 * - IR=1, INTR interrupts are enabled
 * 
 * CLI (Clear interrupt-enable flag) and STI (Set interrupt-enable flag)
 * - Can only executed only if CPL <= IOPL
 * - Protection exception occurs if CPL > IOPL
 * 
 * RF Masks Debug Faults
 * - RF bit in EFLAGS controls the recognition of debug faults.
 * - Permits debug faults to be raised for a given instruction at most once, no matter how many times the instruction is restarted
 * 
 * MOV/POP to SS Mask some Interrupts and Exceptions
 * - If an interrupt or exception is processed after SS has been changed but before ESP has received the corresponding change,
 *   the two parts of the stack pointer SS:ESP are inconsistent for the duration
 *      
 *      MOV SS, AX
 *                  <- interrupt happened here, SS:ESP will be inconsistent
 *      MOV ESP, StackTop
 * 
 * - The processor after both a MOV to SS and POP to SS instruction, inhibit NMI, INTR, debug exception, single-step traps at the instruction boundary.
 * - Some exceptions can still occur, page fault and general protection fault.
 *
 * Priority among Simultaneous Interrupts and Exceptions
 * - Processor services one of them at a time
 * - The processor first services pending interrupt/exception from class with highest priority
 * - Lower priority is discarded
 * - Discarded exception will be rediscovered when the interrupt handler returns control to the point of interruption
 * 
 * Interrupt Descriptor Table
 * - Associate each interrupt or exception identifier with a descriptor that service the event.
 * - IDT is an array of 8-byte descriptors
 * - To index IDT, processor multiplies the interrupt/exception identifier by eight
 * - IDT are only up to 256 entries
 * 
 * LIDT (Load IDT register) 
 * - loads the IDT register with the linear base address and limit values contained in the memory operand
 * - Can only be loaded when CPL=0
 * SIDT (Store IDT register)
 * - Copies the base and limit value stored in IDTR to a memory location
 * - Can be executed at any privilege level
 * 
 * PRIORITY     Class of interrupt or Exception
 * HIGHEST      Faults except debug faults
 *              Trap instruction INTO, INT n, INT 3
 *              Debug traps for this instruction
 *              Debug trap for next instruction
 *              NMI interrupt
 * LOWEST       INTR interrupt
 * 
 * IDT Descriptors
 * - The IDT may contain any of three kinds of descriptors
 *      > Task gates
 *      > Interrupt gates
 *      > Trap gates
 * 
 * Interrupt Task and Interrupt Procedures
 * - Interrupt or exception can call an interrupt handler that is either a procedure or a task
 * - When responding, the processor uses the interrupt or exception identify to index a descriptor in the IDT
 * - If it index to an interrupt gate or trap gate, it invokes the handler in a manner similar to a CALL to a call gate
 * - If the processor finds a task gate, it causes a task switch in a manner similar to a CALL to a task gate
 * 
 * Interrupt Procedures
 * - An interrupt gate or trap gate points indirectly to a procedure which it will execute in a contet of the currently executing task
 * - Selector of the gate points to an executable-segment descriptor in either the GDT or LDT.
 * - Offset field of the gate points to the beginning of the interrupt or exception handling procedure
 * 
 *        IDT                                           Executable Segment
 * +-----------------+                                +--------------------+
 * |   Trap/Inter.   |------------------------------->| Entry point        |
 * |    Gate         |-----+                          |                    |
 * +-----------------+     |    LDT/GDT               |                    |
 * |    ...          |     |    +-----------------+   |                    |
 * +-----------------+     +--->| Seg. Descriptor |-->+--------------------+
 * |                 |          +-----------------+            Base
 * |                 |          |                 |
 * 
 * Stack of Interrupt Procedure
 * - control transfer to an interrupt or exception handling procedure uses he stack to store information needed for returning to original procedure
 * - Interrupt pushes the EFLAGS register to stack, before pointer to the interrupted exception
 * 
 * Returning from an Interrupt Procedure
 * - IRET instruction is used to exit from an interrupt procedure
 * - IRET increments the EIP by an extra four bytes (because of the flags on the stack) and moves the saved flags into EFLAGS register
 * - IOPL field of EFLAGS is changed only if CPL is zero
 * - IF flag is changed only if CPL <= IOPL
 * 
 * Flag Usage by Interrupt Procedure
 * - Interrupt that vector through interrupt/trap gates cause trap flag (TF) to be reset after the current value of TF is saved on stack as part of EFLAGS
 * - Processor prevents debugging the activity that uses single-stepping from affecting interrupt responce
 * - Subsequent IRET instruction restores TF
 * - Interrupt gate
 *      > resets IF, to prevent other interrupts from interfering with current interrupt handler
 *      > IRET instruction restores IF to the values in the EFLAGS image on the stack
 * - Trap gate
 *      > Does not change IF
 * 
 * Protection in Interrupt Procedures
 * - CPU does not permit an interrupt to transfer control to a procedure in a segment of lesser privilege
 * - Raises a general protection exception if it is violated
 * - Two strategies to ensure privilage rule is never violated
 *      (1) Place the handler in a conforming segment
 *      (2) Place the handler procedure in a privilege level zero segment
 * 
 * Interrupt Tasks
 * - Task gate in the IDT points indirectly to a task
 * - When interrupt or exception vectors to a task gate in the IDT, task switch results
 * - If task switch caused by an exception with error code, processor automatically pushes the error code to the stack 
 *   that corresponds to the privilege level of the first instruction to be executed in the interrupt task
 * 
 * Error Code
 * - Processor pushes error code onto the stack of the exception handler
 * 
 * Error Code Format
 * 31                   15                 3  2  1  0
 * [      UNDEFINED     |   SELECTOR IDX    |TI| I|EX]
 * 
 * EXT-bit          - enabled if an event external to the program caused the exception
 * I-bit (IDT-bit)  - enabled if the index portion of the error code refers to a gate descriptor in the IDT
 * TI-bit           - if I-bit=0, TI indicates whether the error code refers to GDT (TI=0) or LDT (TI=1)
 * 
 */
#include <stdlib.h>
#include <string.h>
#include "cpu/cpu.h"
#include "cpu/memaccess.h"
#include "cpu/segment.h"
#include "cpu/task.h"
#include "cpu/protection.h"

/* Raise exceptions for faults and aborts */
O386_NORETURN void cpu_raise_exception(CPU *cpu, enum x86_exception vector, u32 error_code) {
    // If exc_jmp_valid is false, nothing is ready to catch the jump
    if(!cpu->exc_jmp_valid) {
        // longjmp would be undefine behavior
        // log the vector and abort or panic
        LOG(LOG_ERROR, LOGC_CPU, "vector %d %s with error code 0x%X, exc_jm_valid is false. aborting...", vector, exception_name(vector), error_code);
        abort();
    }
    // Record into cpu->exc (pending, vector, has_error_code, error_code, and source EVENT_EXCEPTION)
    cpu->exc.pending        = true;
    cpu->exc.has_error_code = exception_has_error_code(vector);
    cpu->exc.error_code     = error_code;
    cpu->exc.source         = EVENT_EXCEPTION;
    cpu->exc.vector         = vector;

    // longjmp to cpu->exc_jmp with a nonzero value
    // setjmp returns 0 on the first pass, so 0 can't mean "caught"
    longjmp(cpu->exc_jmp, 1);
    abort();
}
O386_NORETURN void cpu_raise_exception_noerr(CPU *cpu, enum x86_exception vector) {
    cpu_raise_exception(cpu, vector, 0);
    abort();
}
O386_NORETURN void cpu_raise_page_fault(CPU *cpu, u32 linear, u32 error_code) {
    cpu->cr[CREG_CR2] = linear;
    cpu_raise_exception(cpu, EXC_PF, error_code);
    abort();
}
/* Violation of privilege rules or memory segmentation limits, without referencing a specific segment descriptor */
O386_NORETURN void cpu_raise_gp0(CPU *cpu) {
    cpu_raise_exception(cpu, EXC_GP, 0);
    abort();
}
/* Route the deliver event to the appropriate cpu_mode */
void cpu_deliver_event(CPU *cpu, u8 vector, enum event_source source, bool has_error_code, u32 error_code) {
    // An interrupt wakes HLT, pushes IP = after halt
    if(cpu->halted) cpu->halted = false;
    if(source == EVENT_NMI) cpu->nmi_masked = true;
    switch(cpu_get_mode(cpu)) {     // always read cpu_get_mode(cpu) from cpu_get_mode function
        case CPU_MODE_REAL:         cpu_deliver_real_mode(cpu, vector); break; // error code dropped
        case CPU_MODE_PROTECTED:
        case CPU_MODE_V8086:        cpu_deliver_protected_mode(cpu, vector, source, has_error_code, error_code); break;
        default: LOG(LOG_ERROR, LOGC_CPU, "vector 0x%X %s. invalid cpu mode", vector, exception_name(vector)); break;
    }
}
/* 
 * Deliver exception in real mode. Check the entry if within the IDTR limit.
 * Read the IVT entry then push to stack frame.
 * Commit the flags, eip, and segment.
 */
void cpu_deliver_real_mode(CPU *cpu, u8 vector) {
    // Check if entry is outside the idtr limit
    u32 entry = (u32) vector * 4;
    if(entry + 3 > cpu->idtr.limit) cpu_raise_exception(cpu, EXC_GP, 0);

    // Read the IVT entry before any write
    u32 new_ip = cpu_sys_read(cpu, cpu->idtr.base + entry, SIZE_WORD);      // get the new instruction pointer
    u32 new_cs = cpu_sys_read(cpu, cpu->idtr.base + entry + 2, SIZE_WORD);  // get the new code segment

    // Push the frame
    // This section may raise #SS
    cpu_push(cpu, cpu_get_eflags(cpu) & 0xFFFF, SIZE_WORD);
    cpu_push(cpu, cpu->seg[SEG_CS].selector,    SIZE_WORD);
    cpu_push(cpu, cpu->eip & 0xFFFF,            SIZE_WORD);

    // Commit
    // This section cannot fail
    flags_set(cpu, EFLAGS_IF, false);
    flags_set(cpu, EFLAGS_TF, false);
    segment_load_real_mode(cpu, SEG_CS, new_cs);
    cpu->eip = new_ip;
}
/* Turns a vector number into a transfer to a handler in protected mode */
void cpu_deliver_protected_mode(CPU *cpu, u8 vector, enum event_source source, bool has_error_code, u32 error_code) { 
    // Cases not handled yet
    if(cpu_get_mode(cpu) == CPU_MODE_V8086) {
        O386_STUB_TODO(M5);
        LOG(LOG_WARN, LOGC_INT, "cpu_deliver_protected_mode from V86 not implemented");
        abort();
    }
   
    // EXT=0 when event came from outside the program, otherwise EXT=1
    bool software = (source == EVENT_SOFTWARE_INT || 
                     source == EVENT_INT3 || 
                     source == EVENT_INTO);
    bool ext = !software;
    u8 cpl = cpu_get_cpl(cpu);

    // Find and validate the gate of the IDT
    // Check if gate is outside the idtr limit
    u32 idt_err = ERRCODE_IDT_VECTOR(vector, ext);
    u32 entry = (u32) vector * 8;
    if(entry + 7 > cpu->idtr.limit) cpu_raise_exception(cpu, EXC_GP, idt_err);
    
    // Read the gate
    DescriptorRaw raw;
    GateDescriptor gate;
    raw.lo = cpu_sys_read(cpu, cpu->idtr.base + entry, SIZE_DWORD);
    raw.hi = cpu_sys_read(cpu, cpu->idtr.base + entry + 4, SIZE_DWORD);
    gate_parse(&raw, &gate);

    // Type check the gate. Only allowed types are task gate, interrupt gate, and trap gate
    if (gate.type != DESC_SYS_TASKGATE && 
        gate.type != DESC_SYS_INTGATE16 && gate.type != DESC_SYS_INTGATE32 &&
        gate.type != DESC_SYS_TRAPGATE16 && gate.type != DESC_SYS_TRAPGATE32)
        cpu_raise_exception(cpu, EXC_GP, idt_err);

    if(software && gate.dpl < cpl) cpu_raise_exception(cpu, EXC_GP, idt_err);
    if(!gate.present)              cpu_raise_exception(cpu, EXC_NP, idt_err);
    if(gate.type == DESC_SYS_TASKGATE) {
        O386_STUB_TODO(M3);
        LOG(LOG_WARN, LOGC_INT, "cpu_deliver_protected_mode from task gate not implemented yet");
        abort();
    }
    // Kept apart from prot_code_segment_transfer,
    // no RPL check, EXT bit, other frame
    u32 sel_err = ERRCODE_SELECTOR(gate.selector, ext);  // null selector gives 0 + EXT
    if(SEL_IS_NULL(gate.selector))
        cpu_raise_exception(cpu, EXC_GP, sel_err);
    
    // Get the descriptor that the gate points to
    // Then parse the descriptor into the SegmentDescriptor struct
    u32 desc_addr = descriptor_fetch(cpu, gate.selector, &raw, EXC_GP, sel_err);
    SegmentDescriptor desc;
    descriptor_parse(&raw, &desc);

    // Validate descriptor if code segment and present
    if(!desc_is_code(&desc)) cpu_raise_exception(cpu, EXC_GP, sel_err);
    if(!desc.present)        cpu_raise_exception(cpu, EXC_NP, sel_err);

    // Handle stack switch when not conforming and dpl < cpl
    bool conforming = desc_is_conforming_code(&desc);
    bool inner = (!conforming && desc.dpl < cpl);

    if(!conforming && desc.dpl > cpl) cpu_raise_exception(cpu, EXC_GP, sel_err);

    u8 new_cpl = inner ? desc.dpl : cpl;

    // Target check
    bool is32 = IDT_GATE_IS_32BIT(gate.type);
    u8 opsize = is32 ? SIZE_DWORD : SIZE_WORD;

    // New SS and ESP for switching privilege level down (dpl < cpl)
    u16 new_ss; u32 new_esp; u32 ss_addr;
    SegmentDescriptor ss_desc;

    if(inner) {
        // New stack for the handler's level
        task_get_privileged_stack(cpu, new_cpl, &new_ss, &new_esp);
        // Validate the new stack
        ss_addr = prot_validate_inner_stack(cpu, new_ss, new_cpl, ext, EXC_GP, &ss_desc);
    }

    // Check the target offset then set as the new EIP
    u32 new_eip = cpu_check_target(cpu, opsize, gate.offset, desc.limit);   // #GP(0)

    if(inner) {
        // Stack switch and frame
        u16 old_ss = cpu->seg[SEG_SS].selector;
        u32 old_esp = cpu_get_reg(cpu, REG_ESP, SIZE_DWORD);

        // Switch to the new stack, cpu_dispatch_event restores SS and ESP if the push faults
        ss_desc.type |= DESC_TYPE_ACCESSED;
        segment_cache_from_descriptor(&cpu->seg[SEG_SS], new_ss, &ss_desc);
        cpu_set_reg(cpu, REG_ESP, SIZE_DWORD, new_esp);

        cpu_push_interrupt_frame(cpu, is32, true, false, old_ss, old_esp, has_error_code, error_code);   // #SS(0)
    }
    // still the old CS, EIP and EFLAGS at this point
    else {
        cpu_push_interrupt_frame(cpu, is32, false, false, 0, 0, has_error_code, error_code);    // #SS(0)
    }

    // Commit the new state

    // Set the new SS descriptor access bit and set the new cpl
    if(inner) {
        descriptor_set_accessed(cpu, ss_addr);
        cpu_set_cpl(cpu, new_cpl);
    }

    // Set the new descriptor address bit and set the new dpl
    descriptor_set_accessed(cpu, desc_addr);
    u32 new_sel = (gate.selector & 0xFFFC) | new_cpl;
    // Write the new selector to the CS segment register
    segment_cache_from_descriptor(&cpu->seg[SEG_CS], new_sel, &desc);
    cpu->eip = new_eip;

    // Clear IF flag if interrupt gate
    if(gate.type == DESC_SYS_INTGATE16 || gate.type == DESC_SYS_INTGATE32)
        flags_set(cpu, EFLAGS_IF, false);
    
    // Clear TF and NT flag
    flags_set(cpu, EFLAGS_TF, false);
    flags_set(cpu, EFLAGS_NT, false);
}
void cpu_request_event(CPU *cpu, u8 vector, enum event_source source, bool has_error_code, u32 error_code) {
    if(cpu->exc.pending == true) {
        LOG(LOG_ERROR, LOGC_CPU, "vector 0x%X %s. cpu request event is currently pending", vector, exception_name(vector));
        return;
    }
    // Fill cpu.exc
    // No longjmp, just return
    cpu->exc = (PendingException) {
        .vector = vector,
        .source = source,
        .pending = true,
        .error_code = error_code,
        .has_error_code = has_error_code
    };
    return;
}
/* 
 * Handle and deliver multi-level exception calls. 
 * Call only at an instruction boundary. The single delivery funnel for all events
 */
static bool dispatch_event(CPU *cpu, u8 vector, enum event_source source, bool has_error_code, u32 error_code) {
    if(cpu->exc_jmp_valid) {
        // caller is inside an instruction (a jump target is still armed)
        // LOG error with vector and abort
        LOG(LOG_ERROR, LOGC_CPU, "vector 0x%X %s. caller is still inside an instruction when called cpu_dispatch_event.", vector, exception_name(vector));
        abort();
    }
    // set exc_in_progress to the vector being delivered
    cpu->exc_in_progress = vector;
    // current event lives in cpu->delivering fields (no volatile needed)
    cpu->delivering = (PendingException) {
        .vector=vector, 
        .source=source, 
        .has_error_code=has_error_code, 
        .error_code=error_code
    };
    // Take a pre-delivery snapshot of what delivery modifies
    // ESP and CS/SS/EFLAGS
    u32 start_esp = cpu->gpr[REG_ESP];
    u32 start_eflags = cpu->eflags;
    SegCache start_cs = cpu->seg[SEG_CS];
    SegCache start_ss = cpu->seg[SEG_SS];
    volatile int rounds;

    // traps report the trap instruction;
    // faults were already rolled back to start_eip by cpu_step
    // IRQs are at the boundary
    u32 fault_eip = (cpu->delivering.source == EVENT_SOFTWARE_INT || 
                     cpu->delivering.source == EVENT_INT3 || 
                     cpu->delivering.source == EVENT_INTO) ?
                        cpu->cur.start_eip : cpu->eip;
    
    for(rounds = 0; rounds < MAX_INTERRUPT_DELIVERY_ATTEMPTS; rounds++) {
        // If the frame push fails halfway, you have to undo the partial push before trying again
        if(setjmp(cpu->exc_jmp) == 0) { 
            cpu->exc_jmp_valid = true;
            cpu_deliver_event(cpu, cpu->delivering.vector, cpu->delivering.source, cpu->delivering.has_error_code, cpu->delivering.error_code); 
            cpu->exc_jmp_valid = false;
            cpu->exc_in_progress = 0xFF;    // On success, reset exc_in_progress to 0xFF
            cpu->exc.pending = false;       // Clear exc.pending, and return.
            return true;                    // Return success
        } else {
            PendingException *first_exc = &cpu->delivering;
            PendingException *second_exc = &cpu->exc;

            // If caught (a second exception during delivery),
            // restore the snapshot then decide what to do
            cpu->eip = fault_eip;
            cpu->gpr[REG_ESP] = start_esp;
            cpu->seg[SEG_CS] = start_cs;
            cpu->seg[SEG_SS] = start_ss;
            cpu->eflags = start_eflags;

            bool shutdown_enable = first_exc->vector == EXC_DF && (exception_is_contributory(second_exc->vector) || second_exc->vector == EXC_PF);
            bool first_exception = (first_exc->source == EVENT_EXCEPTION);
            
            if(first_exception && shutdown_enable) {
                break;      // Break and go to SHUTDOWN
            } else if(first_exception && exception_causes_double_fault(first_exc->vector, second_exc->vector)) {     // #DF
                // replace the event with EXC_DF with errcode 0, and loop
                cpu->delivering = (PendingException) {
                    .vector=EXC_DF, 
                    .source=EVENT_EXCEPTION, 
                    .has_error_code=true, 
                    .error_code=0
                };
            } else {        // Serial
                // forget the first event and deliver the second one normally
                cpu->delivering = cpu->exc;
            }
            cpu->exc_in_progress = cpu->delivering.vector;
            // Redeliver the exception
        }
    }
    if(rounds == MAX_INTERRUPT_DELIVERY_ATTEMPTS) 
        LOG(LOG_ERROR, LOGC_CPU, "delivery loop cap: first=%u second=%u", cpu->delivering.vector, cpu->exc.vector);
    else 
        LOG(LOG_TRACE, LOGC_CPU, "triple fault -> shutdown");

    // Shutdown
    cpu->exc_jmp_valid = false;
    cpu->exc.pending = false;
    // call hooks.shutdown (check if non-NULL), 
    if(cpu->hooks.shutdown != NULL) cpu->hooks.shutdown(cpu->hooks.ctx);
    // mark the CPU shutdown, and stop looping.
    cpu->shutdown = true;
    return false;
}
bool cpu_dispatch_event(CPU *cpu, u8 vector, enum event_source source, bool has_error_code, u32 error_code) {
    // Delivery catches its own faults with the CPU's one jump target. A run loop may be holding that
    // target for the instructions to come (cpu_step_armed), so it is put back the way it was found.
    jmp_buf outer;
    memcpy(&outer, &cpu->exc_jmp, sizeof outer);
    bool delivered = dispatch_event(cpu, vector, source, has_error_code, error_code);
    memcpy(&cpu->exc_jmp, &outer, sizeof outer);
    return delivered;
}
void cpu_push_interrupt_frame(CPU *cpu, bool to_32bit_gate, bool privilege_change, bool from_v86, u16 old_ss, u32 old_esp, bool has_error_code, u32 error_code) { 
    // Precondition, called before the handler's CS:EIP is loaded
    // and before IF/TF are cleared.
    // Cases not handled yet
    if(from_v86) {
        O386_STUB_TODO(M5);
        LOG(LOG_WARN, LOGC_INT, "frame from V86 not implemented");
        abort();
    }

    // One width for every slot
    u8 size = to_32bit_gate ? SIZE_DWORD : SIZE_WORD;
    // Stack room
    u8 slots = 3;
    if(privilege_change)
        slots += 2;     // add slots for SS and ESP
    if(has_error_code)
        slots += 1;     // add slot for error code

    // Room check on the current stack, every slot, one by one
    u32 mask  = cpu_stack_mask(cpu);
    u32 sp    = cpu_get_reg(cpu, REG_ESP, SIZE_DWORD) & mask;
    for(int i=1; i<=slots; i++) {
        u32 slot = (sp - i*size) & mask;
        cpu_check_access(cpu, SEG_SS, slot, size, ACCESS_WRITE);        // #SS(0) on failure
    }
    // Push the frame, the error code goes last so it sits on top
    // Old stack pointer first, so it ends up deepest
    if(privilege_change) {
        cpu_push_sys(cpu, old_ss, size);
        cpu_push_sys(cpu, old_esp, size);
        cpu_push_sys(cpu, cpu_get_eflags(cpu), size);
        cpu_push_sys(cpu, cpu->seg[SEG_CS].selector, size);     // upper half zero in a dword slot
        cpu_push_sys(cpu, cpu->eip, size);
        if(has_error_code)
            cpu_push_sys(cpu, error_code, size);
    }
    else {
        cpu_push(cpu, cpu_get_eflags(cpu), size);
        cpu_push(cpu, cpu->seg[SEG_CS].selector, size);     // upper half zero in a dword slot
        cpu_push(cpu, cpu->eip, size);
        if(has_error_code)
            cpu_push(cpu, error_code, size);
    }
}
void cpu_iret(CPU *cpu, u8 opsize) {
    switch(cpu_get_mode(cpu)) {
        case CPU_MODE_REAL: {
            // Read the stack frame
            u32 new_ip      = cpu_stack_peek(cpu, 0, opsize);
            u32 new_cs      = cpu_stack_peek(cpu, opsize, opsize) & 0xFFFF;
            u32 new_flags   = cpu_stack_peek(cpu, opsize*2, opsize);

            // Check if it is within CS bounds
            if(new_ip > cpu->seg[SEG_CS].limit) cpu_raise_exception(cpu, EXC_GP, 0);

            // Commit to the cpu
            cpu_stack_adjust(cpu, opsize*3);                // ESP advances by opsize*3
            segment_load_real_mode(cpu, SEG_CS, new_cs);    // update the code segment
            cpu_set_eflags(cpu, new_flags, flags_popf_writable_mask(cpu, opsize));
            
            cpu->eip = new_ip;
            cpu->nmi_masked = false;
            break;
        }
        case CPU_MODE_PROTECTED: {
            // Protected rules
            u8 cpl = cpu_get_cpl(cpu);

            // NT=1 indicates return to the previous task, not a stack return
            if(flags_get(cpu, EFLAGS_NT)) {
                O386_STUB_TODO(M3);
                LOG(LOG_WARN, LOGC_CPU, "IRET with NT=1 (task return) not implemented");
                abort();
            }
            
            // The three slots must be inside the stack, checked one by one
            u32 mask = cpu_stack_mask(cpu);
            u32 sp   = cpu_get_reg(cpu, REG_ESP, SIZE_DWORD) & mask;
            for(int i=0; i<3; i++)
                cpu_check_access(cpu, SEG_SS, (sp + i*opsize) & mask, opsize, ACCESS_READ);   // #SS(0)
            
            // Peek the frame, nothing is popped yet
            // TODO(M3): these stack reads are supervisor accesses under paging
            u32 new_eip = cpu_stack_peek(cpu, 0, opsize);
            u32 new_cs  = cpu_stack_peek(cpu, opsize, opsize) & 0xFFFF;
            u32 new_flags = cpu_stack_peek(cpu, opsize*2, opsize);

            // Return to V86, only possible from CPL 0 with 32-bit frame
            if(opsize == SIZE_DWORD && (new_flags & EFLAGS_VM) && cpl == 0) {
                O386_STUB_TODO(M5);
                LOG(LOG_WARN, LOGC_CPU, "IRET to V86 not implemented");
                abort();
            }

            // Calculate for the selector error code to be used for exceptions
            u32 sel_err = ERRCODE_SELECTOR(new_cs, false);

            // Classify by the RPL of the return CS
            // No EXT, IRET is an instruction
            if(SEL_IS_NULL(new_cs)) cpu_raise_exception(cpu, EXC_GP, 0);

            u8 rpl = SEL_RPL(new_cs);
            if(rpl < cpl) cpu_raise_exception(cpu, EXC_GP, sel_err);
            
            bool outer = (rpl > cpl);
            u8 new_cpl = rpl;

            // For switching privilege level to lesser privileged level
            u32 new_esp; u16 new_ss;

            if(outer) {
                // Two extra blocks must be inside the stack
                // Check access for slots 3 and 4
                cpu_check_access(cpu, SEG_SS, (sp + opsize*3) & mask, opsize, ACCESS_READ);   // #SS(0)
                cpu_check_access(cpu, SEG_SS, (sp + opsize*4) & mask, opsize, ACCESS_READ);   // #SS(0)

                // Peek the frame, nothing is popped yet
                new_esp = cpu_stack_peek(cpu, opsize*3, opsize);
                new_ss  = cpu_stack_peek(cpu, opsize*4, opsize) & 0xFFFF;
            }

            // Fetch and parse the descriptor based on the selector new_cs
            DescriptorRaw raw;
            SegmentDescriptor desc;
            descriptor_fetch(cpu, new_cs, &raw, EXC_GP, sel_err);
            descriptor_parse(&raw, &desc);

            // Validate the return code segment
            // Check if the descriptor is a code segment
            if(!desc_is_code(&desc)) cpu_raise_exception(cpu, EXC_GP, sel_err);
            // DPL <= RPL for conforming code
            if(desc_is_conforming_code(&desc)) {
                if(desc.dpl > rpl)   cpu_raise_exception(cpu, EXC_GP, sel_err);
            } 
            // DPL == RPL for non-conforming code
            else {
                if(desc.dpl != rpl)  cpu_raise_exception(cpu, EXC_GP, sel_err);
            }
            // Descriptor must be present
            if(!desc.present)        cpu_raise_exception(cpu, EXC_NP, sel_err);
            
            // Return SS for switching to lesser privilege level
            u32 ss_addr;
            SegmentDescriptor ss_desc;
            if(outer) {
                ss_addr = prot_validate_outer_stack(cpu, new_ss, new_cpl, &ss_desc);
            }

            // Return address inside the new CS
            new_eip = cpu_check_target(cpu, opsize, new_eip, desc.limit);

            // Flag mask, computed with the CPL before the return
            // IOPL only at CPL 0, IF flag only if CPL <= IOPL
            u32 mask_flags = flags_popf_writable_mask(cpu, opsize);
            // IRET restores RF, POPF does not
            if(opsize == SIZE_DWORD)
                mask_flags |= EFLAGS_RF;
            
            // Commit
            if(outer) {
                // Load the new stack instead of releasing three slots
                // if switching to lesser privilege level
                descriptor_set_accessed(cpu, ss_addr);
                ss_desc.type |= DESC_TYPE_ACCESSED;
                segment_cache_from_descriptor(&cpu->seg[SEG_SS], new_ss, &ss_desc);
                // Write the new SS depending on the b-bit (b=1 indicates 32-bit; b=0 16-bits)
                cpu_set_reg(cpu, REG_ESP, (ss_desc.db) ? SIZE_DWORD : SIZE_WORD, new_esp);
            }
            else {
                // Release three slots
                cpu_stack_adjust(cpu, opsize * 3);
            }

            segment_cache_from_descriptor(&cpu->seg[SEG_CS], new_cs, &desc);
            cpu->eip = new_eip;
            cpu_set_eflags(cpu, new_flags, mask_flags);
            cpu_set_cpl(cpu, new_cpl);

            if(outer) {
                segment_invalidate_for_cpl(cpu, new_cpl);
            }

            cpu->nmi_masked = false;

            break;
        }
        case CPU_MODE_V8086:
            // V86 rules
            O386_STUB_TODO(M5);
            break;
        default:
            LOG(LOG_ERROR, LOGC_CPU, "cpu_iret cpu mode unknown, currently set to %d", cpu_get_mode(cpu));
            break;
    }
}
bool exception_is_contributory(enum x86_exception vector) {
    return (vector == EXC_DE || vector == EXC_TS || vector == EXC_NP || vector == EXC_SS || vector == EXC_GP);
}
bool exception_causes_double_fault(enum x86_exception first, enum x86_exception second) {
    return (exception_is_contributory(first) && exception_is_contributory(second)) || 
           (first == EXC_PF && exception_is_contributory(second)) ||
           (first == EXC_PF && second == EXC_PF);
}
enum exception_class exception_class_of(enum x86_exception vector) {
    switch(vector) {
        case EXC_DE:    
        case EXC_BR:    
        case EXC_UD:    
        case EXC_NM:    
        case EXC_TS:    
        case EXC_NP:    
        case EXC_SS:    
        case EXC_GP:    
        case EXC_PF:    
        case EXC_RESERVED15:        
        case EXC_MF:        
        case EXC_AC:     
        case EXC_XM:    
        case EXC_VE:    
        case EXC_CP:    return EXC_CLASS_FAULT;
        case EXC_BP:    
        case EXC_OF:    return EXC_CLASS_TRAP;
        case EXC_DF:    
        case EXC_COPROC_SEG:        
        case EXC_MC:    return EXC_CLASS_ABORT; 
        case EXC_DB:    return EXC_CLASS_FAULT;     // Fault or trap
        // EXC_NMI never reaches this function (if it doesn't call exception_class_of, as it should...)
        default:        return EXC_CLASS_INVALID;   // Invalid exception vector
    }
}
bool exception_has_error_code(enum x86_exception vector) {
    switch(vector) {
        case EXC_DF:
        case EXC_TS:
        case EXC_NP:
        case EXC_SS:
        case EXC_GP:
        case EXC_PF:    return true;
        default:        return false;
    }
}
const char *exception_name(u8 vector) {
    switch(vector) {
        case EXC_DE:    return "Divide error";
        case EXC_DB:    return "Debug exceptions";
        case EXC_NMI:   return "NMI interrupt";
        case EXC_BP:    return "Breakpoint";
        case EXC_OF:    return "Overflow"; 
        case EXC_BR:    return "Bounds check";
        case EXC_UD:    return "Invalid opcode";
        case EXC_NM:    return "Coprocessor not available";
        case EXC_DF:    return "Double fault";
        case EXC_COPROC_SEG:      return "Coprocessor segment overrun";  
        case EXC_TS:    return "Invalid TSS";
        case EXC_NP:    return "Segment not present";
        case EXC_SS:    return "Stack fault";
        case EXC_GP:    return "General protection";
        case EXC_PF:    return "Page fault";
        case EXC_RESERVED15:      return "Intel reserved";  
        case EXC_MF:    return "Coprocessor error";        
        case EXC_AC:    return "Alignment check";
        case EXC_MC:    return "Machine check"; 
        case EXC_XM:    return "SIMD FP";
        case EXC_VE:    return "Virtualization exception";
        case EXC_CP:    return "Control protection exception";
    }
    if(vector > 20 && vector < 32) return "Reserved";
    return "External Interrupt";
}
bool cpu_service_pending_events(CPU *cpu) {
    // Call the cpu_dispatch_event directly
    if(cpu->nmi_pending && !cpu->nmi_masked) {
        // Masked until IRET
        cpu->nmi_pending = false; cpu->nmi_masked = true;
        cpu->halted = false;
        // Dispatch the EVENT_NMI
        cpu_dispatch_event(cpu, 2, EVENT_NMI, false, 0);
    }
    // Dispatch interrupts if any
    if(cpu->intr_line && flags_get(cpu, EFLAGS_IF) && cpu->hooks.intr_ack != NULL) {
        u32 vector = cpu->hooks.intr_ack(cpu->hooks.ctx);
        cpu->halted = false;
        cpu_dispatch_event(cpu, vector, EVENT_EXTERNAL_INTR, false, 0);
        return true;
    }
    return false;
}
