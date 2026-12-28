// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Protection *********************************************
 * @file protection.c
 * @author Lubrin, Clarence, U.
 * @details Privilege checks and gated transfers.
 */
#include <stdlib.h>
#include "cpu/cpu.h"
#include "cpu/protection.h"
#include "cpu/memaccess.h"
#include "cpu/task.h"

typedef enum {
    PROT_OP_JMP,
    PROT_OP_CALL,
    PROT_OP_RET
} ProtControlOp;

/* Perform protection check for data segments*/
bool prot_data_access_allowed(const CPU *cpu, const SegmentDescriptor *d, u8 rpl) {
    // System descriptors are never loaded into a data segment register
    if(desc_is_system(d)) return false;
    // Conforming code is accessible from any privilege level, no check
    if(desc_is_conforming_code(d)) return true;
    // Data or nonconforming code: both RPL and CPL must be less than or equal to DPL
    return (rpl <= d->dpl) && (cpu_get_cpl(cpu) <= d->dpl);
}
void prot_require_cpl0(CPU *cpu) {
    // Real mode succeeds everytime (since cpl=0 by default)
    // V86 mode fails everytime (cpl=3 by default)
    if(cpu_get_cpl(cpu) != 0) cpu_raise_exception(cpu, EXC_GP, 0);
}
bool prot_iopl_permits(CPU *cpu) {
    u32 iopl = IOPL(cpu_get_eflags(cpu));
    return cpu_get_cpl(cpu) <= iopl;
}
void prot_check_io(CPU *cpu, u16 port, u8 size) {
    switch(cpu_get_mode(cpu)) {
        case CPU_MODE_REAL:
            break;
        case CPU_MODE_PROTECTED:
            // IOPL is tried first, and the bit map is a second chance only when IOPL check fails.
            if(prot_iopl_permits(cpu)) return;
            if(!task_io_permitted(cpu, port, size))
                cpu_raise_exception(cpu, EXC_GP, 0);
            break;
        case CPU_MODE_V8086:
            // IOPL is not used for port I/O, while bitmap is always consulted
            if(!task_io_permitted(cpu, port, size))
                cpu_raise_exception(cpu, EXC_GP, 0);
            break;
    }
}
void prot_check_iopl_sensitive(CPU *cpu) {
    O386_STUB_TODO(M2);
}
/* Shared code for far jump and far call, let the caller choose the is_call option */
static void prot_far_control(CPU *cpu, u16 selector, u32 offset, u8 opsize, u8 operation) {
    // Reject the null selector
    if(SEL_IS_NULL(selector)) cpu_raise_exception(cpu, EXC_GP, 0);
    // Fetch the descriptor then parse the raw descriptor
    // to the segment descriptor
    DescriptorRaw raw; 
    SegmentDescriptor desc;
    u32 desc_linear_addr = descriptor_fetch(cpu, selector, &raw, EXC_GP, ERRCODE_SELECTOR(selector, false));
    descriptor_parse(&raw, &desc);
    // Dispatch the type
    // Code segment
    if(desc_is_code(&desc)){
        prot_code_segment_transfer(cpu, selector, &desc, desc_linear_addr, offset, opsize, operation);
    }
    // A far return only goes to a code segment, gates and task state segments are not return targets
    else if(operation == PROT_OP_RET) {
        cpu_raise_exception(cpu, EXC_GP, ERRCODE_SELECTOR(selector, false));
    }
    // Call gate, 16-bit or 32-bit
    else if(!desc.s && (desc.type == DESC_SYS_CALLGATE16 || desc.type == DESC_SYS_CALLGATE32)) {
        O386_STUB_TODO(M2);
        LOG(LOG_ERROR, LOGC_CPU, "prot_far_control call gate not implemented, selector %04X type %d", selector, desc.type);
        abort();
    }
    // Task gate
    else if(!desc.s && desc.type == DESC_SYS_TASKGATE) {
        O386_STUB_TODO(M3);
        LOG(LOG_ERROR, LOGC_CPU, "prot_far_control task gate not implemented, selector %04X", selector);
        abort();
    }
    // Task state segment
    else if(desc_is_tss(&desc)) {
        O386_STUB_TODO(M3);
        LOG(LOG_ERROR, LOGC_CPU, "prot_far_control TSS not implemented, selector %04X type %d", selector, desc.type);
        abort();
    }
    // Anything else is not a transfer target: data, LDT, interrupt and trap gates, reserved types
    else cpu_raise_exception(cpu, EXC_GP, ERRCODE_SELECTOR(selector, false));
}
/* Validates the selector, fetches descriptor, and decides which path handles it */
void prot_far_jump(CPU *cpu, u16 selector, u32 offset, u8 opsize) {
    prot_far_control(cpu, selector, offset, opsize, PROT_OP_JMP);
}
void prot_far_call(CPU *cpu, u16 selector, u32 offset, u8 opsize) {
    prot_far_control(cpu, selector, offset, opsize, PROT_OP_CALL);
}
void prot_far_return(CPU *cpu, u16 pop_bytes, u8 opsize) {
    // CS slot must be within the stack limit
    // Second word at 16-bit size, and third word at 32-bit size
    u16 cs = cpu_stack_peek(cpu, opsize, opsize) & 0xFFFF;
    u8 cpl = cpu_get_cpl(cpu);

    // Return selector RPL must be >= CPL
    if(SEL_RPL(cs) < cpl)
        cpu_raise_exception(cpu, EXC_GP, ERRCODE_SELECTOR(cs, false));
    // RPL > CPL goes to outer privilege level
    if(SEL_RPL(cs) > cpl) {
        O386_STUB_TODO(M2);
        LOG(LOG_ERROR, LOGC_CPU, "prot_far_return outer privilege level not implemented, selector %04X", cs);
        abort();
    }
    // RPL = CPL goes to same level
    // The return offset is read from the stack by prot_code_segment_transfer after its checks
    prot_far_control(cpu, cs, 0, opsize, PROT_OP_RET);
    // Release both slots and the parameter bytes, no check can fault after the transfer
    cpu_stack_adjust(cpu, 2 * opsize + pop_bytes);
}
void prot_call_gate_transfer(CPU *cpu, u16 gate_selector, const GateDescriptor *gate, u8 opsize) {
    O386_STUB_TODO(M2); 
}
/* Holds every check for direct transfer to a code segment, then commits */
void prot_code_segment_transfer(CPU *cpu, u16 selector, SegmentDescriptor *d, u32 desc_linear_addr, u32 offset, u8 opsize, u8 operation) {
    u8 cpl = cpu_get_cpl(cpu);
    // Privilege check by conforming bit
    // For conforming descriptor, RPL is not checked, DPL <= CPL
    if(desc_is_conforming_code(d) && d->dpl > cpl) 
        cpu_raise_exception(cpu, EXC_GP, ERRCODE_SELECTOR(selector, false));
    // While for nonconforming descriptor, RPL <= CPL, DPL = CPL
    if(!desc_is_conforming_code(d) && (SEL_RPL(selector) > cpl || d->dpl != cpl)) 
        cpu_raise_exception(cpu, EXC_GP, ERRCODE_SELECTOR(selector, false));
    // Present check for the descriptor
    if(!d->present)
        cpu_raise_exception(cpu, EXC_NP, ERRCODE_SELECTOR(selector, false));
    // For a call, the stack must have room for the return address
    // Both pushes land just below the stack pointer, wrapped by the stack width
    if(operation == PROT_OP_CALL) {
        u32 mask = cpu_stack_mask(cpu);
        u32 esp  = cpu->gpr[REG_ESP];
        u32 cs_slot  = (esp - opsize)     & mask;   // first push: old CS
        u32 eip_slot = (esp - 2 * opsize) & mask;   // second push: old EIP
        cpu_check_access(cpu, SEG_SS, cs_slot,  opsize, ACCESS_WRITE);
        cpu_check_access(cpu, SEG_SS, eip_slot, opsize, ACCESS_WRITE);
    }
    // For a ret, the EIP slot must be within the stack limit.
    // Return offset must be within the new limit
    if(operation == PROT_OP_RET) {
        offset = cpu_stack_peek(cpu, 0, opsize);    // top slot: return EIP
    }
    // Offset check
    // Mask the offset according to the offsize
    // then compare againts the new descriptor limit
    u32 masked_offset = cpu_check_target(cpu, opsize, offset, d->limit);
    // For a call, push the old CS and EIP after every check and before the commit
    if(operation == PROT_OP_CALL) {
        cpu_push(cpu, cpu->seg[SEG_CS].selector, opsize);
        cpu_push(cpu, cpu->eip, opsize);
    }
    // Commit the new descriptor
    d->type |= DESC_TYPE_ACCESSED;
    segment_load_cs(cpu, selector, d, cpu_get_cpl(cpu));
    descriptor_set_accessed(cpu, desc_linear_addr);
    cpu->eip = masked_offset;
}
u32 prot_validate_inner_stack(CPU* cpu, u16 ss_selector, u8 target_dpl, bool ext, u8 null_vector, SegmentDescriptor *desc) {
    u32 err = ERRCODE_SELECTOR(ss_selector, ext);

    // Check null selector 
    // This is the only check whose vector depends on the caller
    if(SEL_IS_NULL(ss_selector))
        cpu_raise_exception(cpu, null_vector, err);
    
    // Table limit, raised by descriptor_fetch when error
    DescriptorRaw raw;
    u32 addr = descriptor_fetch(cpu, ss_selector, &raw, EXC_TS, err);
    descriptor_parse(&raw, desc);

    // RPL and DPL are compared with the target level, not with CPL
    if(SEL_RPL(ss_selector) != target_dpl)  cpu_raise_exception(cpu, EXC_TS, err);
    if(desc->dpl != target_dpl)             cpu_raise_exception(cpu, EXC_TS, err);
    if(!desc_is_writable_data(desc))        cpu_raise_exception(cpu, EXC_TS, err);
    if(!desc->present)                      cpu_raise_exception(cpu, EXC_SS, err);

    return addr;
}
u32 prot_validate_outer_stack(CPU *cpu, u16 ss_selector, u8 new_cpl, SegmentDescriptor *desc) {
    u32 err = ERRCODE_SELECTOR(ss_selector, false);

    // Check null selector 
    if(SEL_IS_NULL(ss_selector))
        cpu_raise_exception(cpu, EXC_GP, err);
    
    // Table limit, raised by descriptor_fetch when error
    DescriptorRaw raw;
    u32 addr = descriptor_fetch(cpu, ss_selector, &raw, EXC_GP, err);
    descriptor_parse(&raw, desc);

    // RPL must be equal to the new CPL
    if(SEL_RPL(ss_selector) != new_cpl)     cpu_raise_exception(cpu, EXC_GP, err);
    // Must be a writable data segment
    if(!desc_is_writable_data(desc))        cpu_raise_exception(cpu, EXC_GP, err);
    // DPL must be equal to the new CPL
    if(desc->dpl != new_cpl)                cpu_raise_exception(cpu, EXC_GP, err);
    // Must be present
    if(!desc->present)                      cpu_raise_exception(cpu, EXC_NP, err);

    return addr;
}
void prot_copy_gate_parameters(CPU *cpu, u16 old_ss, u32 old_esp, u8 count, bool dword_params) {
    O386_STUB_TODO(M2);
}
bool prot_validate_descriptor(CPU *cpu, u16 selector, SegmentDescriptor *out, DescriptorRaw *raw) {
    O386_STUB_TODO(M2);
    return false;
}
bool prot_lar_allowed(const CPU *cpu, const SegmentDescriptor *d, u8 rpl) {
    O386_STUB_TODO(M2);
    return false;
}
bool prot_lsl_allowed(const CPU *cpu, const SegmentDescriptor *d, u8 rpl) {
    O386_STUB_TODO(M2);
    return false;
}
bool prot_verr_allowed(const CPU *cpu, const SegmentDescriptor *d, u8 rpl) {
    O386_STUB_TODO(M2);
    return false;
}
bool prot_verw_allowed(const CPU *cpu, const SegmentDescriptor *d, u8 rpl) {
    O386_STUB_TODO(M2);
    return false;
}
