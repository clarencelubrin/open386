// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* CPU *********************************************
 * @file cpu.c
 * @details CPU core: reset, step loop, mode tracking, control-register writes.
 * @author Lubrin, Clarence, U.
 */
#include <stdlib.h>
#include <string.h>
#include "cpu/cpu.h"
#include "cpu/exec.h"

const char *const x86_gpr_names32[REG_GPR_COUNT] = {"EAX", "ECX", "EDX", "EBX", "ESP", "EBP", "ESI", "EDI"};
const char *const x86_gpr_names16[REG_GPR_COUNT] = {"AX", "CX", "DX", "BX", "SP", "BP", "SI", "DI"};
const char *const x86_reg8_names[8] = {"AL", "CL", "DL", "BL", "AH", "CH", "DH", "BH"};
const char *const x86_sreg_names[SEG_COUNT] = {"ES", "CS", "SS", "DS", "FS", "GS"};
const char *const x86_creg_names[CREG_COUNT] = {"CR0", "CR1", "CR2", "CR3", "CR4", "CR5", "CR6", "CR7"};
const char *const x86_dreg_names[DREG_COUNT] = {"DR0", "DR1", "DR2", "DR3", "DR4", "DR5", "DR6", "DR7"};

/* Helper function that initializes segment register */
static void seg_init(SegCache *sc) {
    sc->selector = 0;
    sc->base     = 0;
    sc->limit    = CPU_RESET_DESC_LIMIT;
    sc->valid    = true;
    sc->present  = true;
    sc->s        = true; // set as code/data descriptor
    sc->dpl      = 0;
    sc->type     = 0x3;  // W=1, A=1, data segment
}
/* Initialize the cpu with zeroes, and link structs (model, mem, io, hooks) to the cpu struct */
int cpu_init(CPU *cpu, const CPUModel *model, PhysicalMemory *mem, IOBus *io, const CPUHooks *hooks) { 
    if(!cpu || !model || !mem || !io || !hooks ) return -1;
    memset(cpu, 0, sizeof(CPU));
    cpu->model = model;
    cpu->mem   = mem;
    cpu->io    = io;
    cpu->hooks = *hooks;
    cpu_reset(cpu);
    exec_tables_init();
    return 0; 
}
/* Reset the cpu state */
void cpu_reset(CPU *cpu) {
    cpu->gpr[REG_EAX] = 0;          // holds zero if the 80386 passed the test
                                    // Self-test may be requested externally by assertion of BUSY# at the end of RESET
    cpu->gpr[REG_EDX] = cpu->model->reset_edx;  // DX holds the component identifier and revision number after RESET
                                                // DH contains 3, indicates an 80386 component
                                                // DL contains a unique identifier of the revision level
    cpu->gpr[REG_EBX] = 0;          // Initialize the other registers
    cpu->gpr[REG_ECX] = 0;
    cpu->gpr[REG_ESI] = 0;
    cpu->gpr[REG_EDI] = 0;
    cpu->gpr[REG_EBP] = 0;
    cpu->gpr[REG_ESP] = 0;

    // Reset control registers
    cpu->cr[CREG_CR0] = cpu->model->reset_cr0; // CR0 power up settings
    cpu->cr[CREG_CR2] = 0;
    cpu->cr[CREG_CR3] = 0;
    cpu->cr[CREG_CR4] = 0;

    // Initialize the TLB
    tlb_init(&cpu->tlb);
    
    // Reset dr
    cpu->dr[DREG_DR6] = cpu->model->dr6_reset;
    cpu->dr[DREG_DR7] = cpu->model->dr7_reset;

    cpu->eflags = 0x00000002;       // Set init flags
    cpu->eip = CPU_RESET_EIP;       // Execution start at 0x0000FFF0
    
    seg_init(&cpu->seg[SEG_CS]);    // Initialize the segment registers
    seg_init(&cpu->seg[SEG_SS]);
    seg_init(&cpu->seg[SEG_DS]);
    seg_init(&cpu->seg[SEG_ES]);
    seg_init(&cpu->seg[SEG_FS]);
    seg_init(&cpu->seg[SEG_GS]);

    // Set initial CS register
    cpu->seg[SEG_CS].selector = CPU_RESET_CS_SEL; 
    cpu->seg[SEG_CS].base     = CPU_RESET_CS_BASE; 
    cpu->seg[SEG_CS].type     = 0xB;  // R=1, A=1, code segment
    
    // Set the IDTR
    cpu->idtr.base  = 0;
    cpu->idtr.limit = CPU_RESET_IDTR_LIMIT;

    cpu->gdtr.base  = 0;
    cpu->gdtr.limit = CPU_RESET_DESC_LIMIT;

    cpu->exc_in_progress = 0xFF;
    cpu->halted = false;
    cpu->shutdown = false;
    cpu->nmi_pending = false;
    cpu->inhibit_interrupts = 0;
    cpu->lazy.op = FLAGOP_NONE;
    cpu_set_mode(cpu, CPU_MODE_REAL);
    cpu_set_cpl(cpu, 0);

    // TODO: TLB Flush, for paging
}
/* What every step ends with, whether its instruction ran to the end or was left by a fault */
static inline u32 step_finish(CPU *cpu) {
    // if pending, deliver it through cpu_dispatch_event
    // Detect SHUTDOWN if cpu_dispatch_event return false
    if(cpu->exc.pending && !cpu_dispatch_event(cpu, cpu->exc.vector, cpu->exc.source, cpu->exc.has_error_code, cpu->exc.error_code))
        return 0;

    if(cpu->inhibit_interrupts) {
        cpu->inhibit_interrupts = 0;        // used up, protects exactly one
    } else if(cpu->nmi_pending || cpu->intr_line) {
        // debug_deliver_pending_traps      (later)
        cpu_service_pending_events(cpu);    // (IRQ/NMI, honoring IF)
    }
    return 1;                    // Return the cycle count from either path
}
u32 cpu_step_armed(CPU *cpu) {
    // One step for a caller that has called setjmp(cpu->exc_jmp) itself and is still inside the function
    // that did. A fault leaves the instruction by jumping there, and the caller then finishes this step
    // with cpu_step_caught. A run loop sets the target once this way, in place of once per instruction.
    if(cpu->shutdown) return 0;
    u32 lin = cpu->seg[SEG_CS].base + cpu->eip;
    // Check if the linear EIP is inside F0000-FFFFF -> it is inside the BIOS
    bool in_rom = lin >= 0xF0000 && lin <= 0xFFFFF;
    if(cpu->hooks.code_fetch_hook && in_rom && !paging_enabled(cpu))
        if(cpu->hooks.code_fetch_hook(cpu->hooks.ctx, lin)) {
            // The trap stands in for one instruction, so interrupts are sampled after it too
            // Without this a BIOS service that waits on its stub (INT 16h) never sees IRQ1
            cpu_service_pending_events(cpu);    // (IRQ/NMI, honoring IF)
            return 1;                           // return small cycle count
        }
    // Store the current EIP and ESP before any prefix byte is fetched
    cpu->cur.start_eip = cpu->eip;
    cpu->cur.start_esp = cpu->gpr[REG_ESP];

    if(!cpu->halted) {
        // The jump target only counts while an instruction runs, delivery below catches its own faults
        cpu->exc_jmp_valid = true;
        // Decode the instruction at CS:EIP
        // It implicitly increments eip via cpu_fetch8/16/32
        X86Insn *insn = decode_next(cpu);
        // Trace line, while the registers still hold the state the instruction starts from
        if(cpu->hooks.trace_insn) cpu->hooks.trace_insn(cpu->hooks.ctx, insn);
        // Execute handler
        exec_instruction(cpu, insn);
        cpu->exc_jmp_valid = false;
    }
    return step_finish(cpu);
}
/* The rest of a step whose instruction raised an exception: called where setjmp returned nonzero */
u32 cpu_step_caught(CPU *cpu) {
    cpu->exc_jmp_valid = false;
    // Check exception_class_off(exc.vector)
    switch(exception_class_of(cpu->exc.vector)) {   
        // If fault, set EIP back to cur.start_eip, restore whatever else step 1 snapshots
        case EXC_CLASS_FAULT:
            cpu->eip = cpu->cur.start_eip;
            cpu->gpr[REG_ESP] = cpu->cur.start_esp;
            break;
        case EXC_CLASS_TRAP: break;                  // If trap, leave EIP where the instruction left it
        default:             break;
    }
    return step_finish(cpu);
}
u32 cpu_step(CPU *cpu) {
    // call setjmp and branch on the result
    if(setjmp(cpu->exc_jmp) == 0)
        return cpu_step_armed(cpu);     // Normal path
    return cpu_step_caught(cpu);        // Caught path (nonzero)
}
void cpu_set_intr(CPU *cpu, bool level) {
    cpu->intr_line = level;
}
void cpu_raise_nmi(CPU *cpu) {
    cpu->nmi_pending = true;
}

enum cpu_mode cpu_get_mode(const CPU *cpu) {
    // Processor can enter V86 mode by two means:
    // EFLAGS.VM=1 indicates that the new task is executin 8086 instructions, 
    // or from IRET indicates that the procedure to which control is being returned is an 8086 procedure
    if(cpu->eflags & EFLAGS_VM) return CPU_MODE_V8086;
    
    // Real-address mode is in effect after a signal on the RESET pin
    // Processor enters protected mode when CR0.PE (protection enable) bit is enabled
    if(cpu->cr[CREG_CR0] & CR0_PE) return CPU_MODE_PROTECTED;

    return CPU_MODE_REAL;
}
void cpu_set_mode(CPU *cpu, u8 mode) {
    // Directly manipulate VM and PE flags according to mode.
    // Only used for initialization.
    switch(mode) {
        case CPU_MODE_REAL:
            cpu->eflags &= ~(EFLAGS_VM);
            cpu->cr[CREG_CR0] &= ~(CR0_PE);
            break;
        case CPU_MODE_PROTECTED:
            cpu->eflags &= ~(EFLAGS_VM);
            cpu->cr[CREG_CR0] |= (CR0_PE);
            break;
        case CPU_MODE_V8086:
            cpu->eflags |= (EFLAGS_VM);
            cpu->cr[CREG_CR0] |= (CR0_PE);
            break;
    }
}
u8 cpu_get_cpl(const CPU *cpu) {
    // For real mode, cpl always return 0 
    // While for V86 mode, cpl returns 3
    // regardless of the actual value of cpl
    enum cpu_mode mode = cpu_get_mode(cpu);
    if(mode == CPU_MODE_REAL)  return 0;
    if(mode == CPU_MODE_V8086) return 3;
    // Else return the set value of cpl
    return cpu->cpl;
}
void cpu_set_cpl(CPU *cpu, u8 cpl) {
    // Set the cpu->cpl value
    cpu->cpl = cpl;
}
bool cpu_is_user_mode(const CPU *cpu) {
    return cpu_get_cpl(cpu) == 3;
}
u8 cpu_default_opsize(const CPU *cpu) {
    // For CPU_MODE_REAL and CPU_MODE_V8086, default is 16 bits
    if(cpu_get_mode(cpu) != CPU_MODE_PROTECTED) return SIZE_WORD;
    // For CPU_MODE_PROTECTED, every CS has a default operand-size attr
    // Attributes are selected with d (default size) flag in segment descriptor
    if(cpu->seg[SEG_CS].db) return SIZE_DWORD;
    return SIZE_WORD;
}
u8 cpu_default_addrsize(const CPU *cpu) {
    // For CPU_MODE_REAL and CPU_MODE_V8086, default is 16 bits
    if(cpu_get_mode(cpu) != CPU_MODE_PROTECTED) return SIZE_WORD;
    // For CPU_MODE_PROTECTED, every CS has a default address-size attr
    // Attributes are selected with d (default size) flag in segment descriptor
    if(cpu->seg[SEG_CS].db) return SIZE_DWORD;
    return SIZE_WORD;
}
u8 cpu_stack_addrsize(const CPU *cpu) {
    // SS.b=0 selects a stack address-size of 16-bits, otherwise 32-bits
    if(cpu->seg[SEG_SS].db) return SIZE_DWORD;
    return SIZE_WORD;
}
void cpu_write_cr0(CPU *cpu, u32 value) {
    u32 old = cpu->cr[0];
    if((value & CR0_PG) && !(value & CR0_PE)) 
        cpu_raise_exception(cpu, EXC_GP, 0);
    
    u32 new = value & cpu->model->cr0_writable_mask;
    new |= old & CR0_ET;
    cpu->cr[CREG_CR0] = new;

    if((old ^ new) & CR0_PE) cpu_set_cpl(cpu, 0);
    paging_on_cr0_write(cpu, old, new);
}
void cpu_write_cr3(CPU *cpu, u32 value) {
    cpu->cr[CREG_CR3] = value & CR3_PDBR_MASK;
    paging_on_cr3_write(cpu, cpu->cr[CREG_CR3]);
}
void cpu_write_cr4(CPU *cpu, u32 value) {
    O386_STUB_TODO(M7);
}
u32 cpu_read_cr(CPU *cpu, u8 n) {
    return cpu->cr[n];
}
/* Get register value from 3-bit register field */
u32 cpu_get_reg(const CPU *cpu, u8 reg, u8 size) {
    switch(size) {
        case SIZE_DWORD:    return (cpu->gpr[reg]);             // Get the value from reg and return the whole 32-bit
        case SIZE_WORD:     return (cpu->gpr[reg]) & 0xFFFFu;   // Get from reg then get the 16-bit value
        case SIZE_BYTE: {
            if(reg < 4) return (cpu->gpr[reg]) & 0xFFu;         // Get the lower 8-bits of AL/CL/DL/BL
            else        return (cpu->gpr[reg & 3] >> 8) & 0xFFu;// Get the higher 8-bits of AH/CH/DH/BH
        }
        default:    return (u32) -1;
    }
}
void cpu_set_reg(CPU *cpu, u8 reg, u8 size, u32 value) {
    switch(size) {
        // Set the value to reg and return the whole 32-bit
        case SIZE_DWORD:    cpu->gpr[reg] = value; break;                                     
        // Set the register to the value (masked with 16-bits)  
        case SIZE_WORD:     cpu->gpr[reg] = (cpu->gpr[reg] & ~0xFFFFu) | (value & 0xFFFFu); break;  
        case SIZE_BYTE: {
            // Set the lower 8-bits of AL/CL/DL/BL
            if(reg < 4) cpu->gpr[reg]     = (cpu->gpr[reg] & ~0xFFu) | (value & 0xFFu);
            // Set the higher 8-bits of AH/CH/DH/BH
            else        cpu->gpr[reg & 3] = (cpu->gpr[reg & 3] & ~0xFF00u) | ((value & 0xFFu) << 8); 
            break;
        }
        default:    return;
    }
}
void cpu_dump_state(const CPU *cpu, FILE *out) {
    O386_STUB_TODO(M1);
}
void cpu_dump_segment(const SegCache *sc, const char *name, FILE *out) {
    O386_STUB_TODO(M1);
}
u32 cpu_check_target(CPU *cpu, u32 opsize, u32 target, u32 limit) {
    target &= exec_size_mask(opsize);     // mask then check the bounds
    if(target > limit)
        cpu_raise_exception(cpu, EXC_GP, 0);
    return target;
}
