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
        GateDescriptor gate;
        gate_parse(&raw, &gate);
        prot_call_gate_transfer(cpu, selector, &gate, opsize, operation);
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
/* Holds every check for a far return to a less privileged level, then commits. */
static void prot_far_return_outer(CPU *cpu, u16 cs_sel, u32 pop_bytes, u8 opsize) {
    u8 new_cpl = SEL_RPL(cs_sel);
    u16 cs_err = ERRCODE_SELECTOR(cs_sel, false);

    // Read the whole frame, each peek will check if it is within the limit
    u32 new_eip = cpu_stack_peek(cpu, 0, opsize);
    // The stack pointer of the caller sits above the parameter bytes
    u32 new_esp = cpu_stack_peek(cpu, 2*opsize + pop_bytes, opsize);
    u16 new_ss  = cpu_stack_peek(cpu, 3*opsize + pop_bytes, opsize) & 0xFFFF;

    // Check and validate the CS selector
    if(SEL_IS_NULL(cs_sel)) cpu_raise_exception(cpu, EXC_GP, 0);
    // Fetch then parse the CS descriptor from the CS selector
    // Then validate the CS descriptor
    DescriptorRaw raw;
    SegmentDescriptor cs_desc;
    u32 cs_addr = descriptor_fetch(cpu, cs_sel, &raw, EXC_GP, cs_err);
    descriptor_parse(&raw, &cs_desc);

    if(!desc_is_code(&cs_desc)) cpu_raise_exception(cpu, EXC_GP, cs_err);
    // Compared against the selector's RPL
    bool conforming = desc_is_conforming_code(&cs_desc);
    if(conforming && cs_desc.dpl > new_cpl)   cpu_raise_exception(cpu, EXC_GP, cs_err);
    if(!conforming && cs_desc.dpl != new_cpl) cpu_raise_exception(cpu, EXC_GP, cs_err);
    if(!cs_desc.present) cpu_raise_exception(cpu, EXC_NP, cs_err);

    // Caller stack segment
    SegmentDescriptor ss_desc;
    u32 ss_addr = prot_validate_outer_stack(cpu, new_ss, new_cpl, &ss_desc);

    // Return offset
    new_eip = cpu_check_target(cpu, opsize, new_eip, cs_desc.limit);

    // Commit to CPU state
    // Set accessed on the CS and SS descriptors
    cs_desc.type |= DESC_TYPE_ACCESSED;
    descriptor_set_accessed(cpu, cs_addr);
    ss_desc.type |= DESC_TYPE_ACCESSED;
    descriptor_set_accessed(cpu, ss_addr);

    segment_load_cs(cpu, cs_sel, &cs_desc, new_cpl);
    cpu->eip = new_eip;
    segment_cache_from_descriptor(&cpu->seg[SEG_SS], new_ss, &ss_desc);

    // Release the parameters on the caller's stack, at the new stack width
    // A 16-bit stack keeps the upper half of ESP
    if(ss_desc.db) cpu_set_reg(cpu, REG_ESP, SIZE_DWORD, new_esp + pop_bytes);
    else           cpu_set_reg(cpu, REG_ESP, SIZE_WORD,  new_esp + pop_bytes);
    // Data segments the caller may not use are invalidated
    segment_invalidate_for_cpl(cpu, new_cpl);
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
        prot_far_return_outer(cpu, cs, pop_bytes, opsize);
        return;
    }
    // RPL = CPL goes to same level
    // The return offset is read from the stack by prot_code_segment_transfer after its checks
    prot_far_control(cpu, cs, 0, opsize, PROT_OP_RET);
    // Release both slots and the parameter bytes, no check can fault after the transfer
    cpu_stack_adjust(cpu, 2 * opsize + pop_bytes);
}
/* Holds every check for a far jump or far call through a call gate, then commits. */
void prot_call_gate_transfer(CPU *cpu, u16 gate_selector, const GateDescriptor *gate, u8 opsize, u8 operation) {
    // A call to more privileged code switches to the inner stack and copies the parameters
    u8 cpl = cpu_get_cpl(cpu);
    u16 gate_err = ERRCODE_SELECTOR(gate_selector, false);

    // Slot and offset width come from the gate type, not from the instruction's operand size
    // A 32-bit gate pushes dwords, a 16-bit gate pushes words, so opsize is not used here
    u8 size = (gate->type == DESC_SYS_CALLGATE32) ? SIZE_DWORD : SIZE_WORD;

    // Privilege check for the gate
    // The gate DPL must be at least the CPL and at least the RPL of the gate selector
    if(gate->dpl < cpl) cpu_raise_exception(cpu, EXC_GP, gate_err);
    if(gate->dpl < SEL_RPL(gate_selector)) cpu_raise_exception(cpu, EXC_GP, gate_err);
    // Present check for the gate
    if(!gate->present)  cpu_raise_exception(cpu, EXC_NP, gate_err);

    // The target comes from the gate, the offset of the instruction is ignored
    u16 cs_sel = gate->selector;
    u16 cs_err = ERRCODE_SELECTOR(cs_sel, false);

    // Reject the null selector
    if(SEL_IS_NULL(cs_sel))     cpu_raise_exception(cpu, EXC_GP, cs_err);

    // Fetch the target descriptor then parse the raw descriptor
    // to the segment descriptor
    DescriptorRaw raw;
    SegmentDescriptor cs_desc;
    u32 cs_addr = descriptor_fetch(cpu, cs_sel, &raw, EXC_GP, cs_err);
    descriptor_parse(&raw, &cs_desc);

    // The target must be a code segment, a gate cannot point to another gate
    if(!desc_is_code(&cs_desc)) cpu_raise_exception(cpu, EXC_GP, cs_err);

    bool conforming = desc_is_conforming_code(&cs_desc);
    bool inner = false;     // true when a call goes to more privileged code

    // Privilege check for the target, by operation and conforming bit
    if(operation == PROT_OP_JMP) {
        // A jump can never change CPL
        if(conforming  && cs_desc.dpl > cpl)  cpu_raise_exception(cpu, EXC_GP, cs_err);
        if(!conforming && cs_desc.dpl != cpl) cpu_raise_exception(cpu, EXC_GP, cs_err);
        inner = false;
    }
    else {
        // A call can go to the same or to a more privileged level
        if(cs_desc.dpl > cpl) cpu_raise_exception(cpu, EXC_GP, cs_err);
        inner = (!conforming && cs_desc.dpl < cpl);
    }

    // Present check for the target descriptor
    if(!cs_desc.present) cpu_raise_exception(cpu, EXC_NP, cs_err);
    u8 new_cpl = inner ? cs_desc.dpl : cpl;

    // Call to a more privileged level
    // Every check and every read comes first, nothing restores the stack if a fault comes after the switch
    if(inner) {
        u16 new_ss; u32 new_esp;
        // 5-bit count
        // dwords for a 32-bit gate, words for a 16-bit gate
        u8 count = gate->param_count & 0x1F;    

        // The new stack pointer comes from the task state segment
        task_get_privileged_stack(cpu, new_cpl, &new_ss, &new_esp);
        // Validate the new stack segment, a null selector is an invalid TSS fault with error code 0
        SegmentDescriptor ss_desc;
        u32 ss_addr = prot_validate_inner_stack(cpu, new_ss, new_cpl, false, EXC_TS, &ss_desc);

        // The new stack must have room for the whole frame
        // Checked against a temporary cache so SS is not touched yet
        SegCache new_ss_cache;
        segment_cache_from_descriptor(&new_ss_cache, new_ss, &ss_desc);
        u32 new_mask = ss_desc.db ? 0xFFFFFFFF : 0xFFFF;

        // Old SS, old ESP, the parameters, old CS, old EIP
        u8 slots = 4 + count;                      
        for(int i=1; i<=slots; i++)
            cpu_check_segment_limit(cpu, &new_ss_cache, SEG_SS, (new_esp - i*size) & new_mask, size, ACCESS_WRITE);

        // Offset check
        // Mask the gate offset according to the gate size
        // then compare against the new descriptor limit
        u32 new_eip = cpu_check_target(cpu, size, gate->offset, cs_desc.limit);

        // Read the parameters from the old stack, top of stack first
        // The read faults if they lie outside the old stack limit
        u32 params[31];
        for(int i=0; i<count; i++)
            params[i] = cpu_stack_peek(cpu, i*size, size);

        // Commit, nothing below can fail
        // Save the old stack pointer and the return address
        u16 old_ss  = cpu->seg[SEG_SS].selector;
        u32 old_esp = cpu_get_reg(cpu, REG_ESP, SIZE_DWORD);
        u16 old_cs  = cpu->seg[SEG_CS].selector;
        u32 old_eip = cpu->eip;

        // Switch to the new stack
        descriptor_set_accessed(cpu, ss_addr);
        ss_desc.type |= DESC_TYPE_ACCESSED;
        segment_cache_from_descriptor(&cpu->seg[SEG_SS], new_ss, &ss_desc);
        cpu_set_reg(cpu, REG_ESP, SIZE_DWORD, new_esp);

        // Build the frame
        // old stack pointer, the parameters in the caller's order, return address
        cpu_push_sys(cpu, old_ss,  size);
        cpu_push_sys(cpu, old_esp, size);
        prot_copy_gate_parameters(cpu, params, count, size);
        cpu_push_sys(cpu, old_cs,  size);
        cpu_push_sys(cpu, old_eip, size);

        // Commit the new descriptor, the CPL becomes the DPL of the target
        cs_desc.type |= DESC_TYPE_ACCESSED;
        descriptor_set_accessed(cpu, cs_addr);
        segment_load_cs(cpu, cs_sel, &cs_desc, new_cpl);
        cpu->eip = new_eip;
        return;
    
    }
    // Same privilege level, a jump or a call that keeps the CPL and the stack
    // For a call, the stack must have room for the return address
    // Both pushes land just below the stack pointer, wrapped by the stack width
    if(operation == PROT_OP_CALL) {
        u32 mask = cpu_stack_mask(cpu);
        u32 esp  = cpu->gpr[REG_ESP];
        u32 cs_slot  = (esp - size)     & mask;   // first push: old CS
        u32 eip_slot = (esp - 2 * size) & mask;   // second push: old EIP
        cpu_check_access(cpu, SEG_SS, cs_slot,  size, ACCESS_WRITE);
        cpu_check_access(cpu, SEG_SS, eip_slot, size, ACCESS_WRITE);
    }
    // Offset check
    // Mask the gate offset according to the gate size
    // then compare against the new descriptor limit
    u32 new_eip = cpu_check_target(cpu, size, gate->offset, cs_desc.limit);

    // For a call, push the old CS and EIP after every check and before the commit
    if(operation == PROT_OP_CALL) {
        cpu_push(cpu, cpu->seg[SEG_CS].selector, size);
        cpu_push(cpu, cpu->eip,    size);
    }

    // Commit the new descriptor, the CPL does not change
    cs_desc.type |= DESC_TYPE_ACCESSED;
    descriptor_set_accessed(cpu, cs_addr);
    segment_load_cs(cpu, cs_sel, &cs_desc, cpl);
    cpu->eip = new_eip;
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
void prot_copy_gate_parameters(CPU *cpu, const u32 *params, u8 count, u8 size) {    // params[0] was on top of the old stack, so it must be pushed last
    // The inner stack is written as supervisor, whatever the CPL of the caller
    for(int i=count-1; i>=0; i--)
        cpu_push_sys(cpu, params[i], size);
}
/* false for null or outside the table, never raises */
bool prot_validate_descriptor(CPU *cpu, u16 selector, SegmentDescriptor *out, DescriptorRaw *raw) {
    if(SEL_IS_NULL(selector)) 
        return false;

    // Determine if the selector uses LDT or GDT
    // A selector to the LDT needs a loaded LDTR
    if(SEL_IS_LDT(selector) && !cpu->ldtr.valid) return false;
    u32 base  = SEL_IS_LDT(selector) ? cpu->ldtr.base  : cpu->gdtr.base;
    u32 limit = SEL_IS_LDT(selector) ? cpu->ldtr.limit : cpu->gdtr.limit;

    // All eight bytes of the entry must be within the table limit
    u32 entry = (u32) SEL_INDEX(selector) * 8;
    if(entry + 7 > limit) return false;

    // Read the two DWORD at base + index*8 into raw descriptor
    raw->lo = cpu_sys_read(cpu, base + entry, SIZE_DWORD);
    raw->hi = cpu_sys_read(cpu, base + entry + 4, SIZE_DWORD);
    
    descriptor_parse(raw, out);
    return true;
}
/* Shared privilege rule, where descriptor is visible when DPL >= CPL and DPL >= RPL */
static bool prot_desc_visible(const CPU *cpu, const SegmentDescriptor *d, u8 rpl) {
    return d->dpl >= cpu_get_cpl(cpu) && d->dpl >= rpl;
}
/* True when the type of a system descriptor is in this list */
static bool prot_sys_type_in(const SegmentDescriptor *d, const u8 *types, u8 count) {
    for(u8 i=0; i<count; i++)
        if(types[i] == d->type) return true;
    return false;
}
bool prot_lar_allowed(const CPU *cpu, const SegmentDescriptor *d, u8 rpl) {
    // Code and data segments
    // Conforming code is visible from any privilege level
    if(d->s) {
        if(desc_is_conforming_code(d)) return true;
        return prot_desc_visible(cpu, d, rpl);
    }
    // System types
    // TSS16 (1/3), LDT (2), call gates (4/C), task gate (5), TSS32 (9/B)
    static const u8 allowed_types[8] = {DESC_SYS_TSS16_AVAIL, DESC_SYS_TSS16_BUSY, DESC_SYS_LDT, DESC_SYS_CALLGATE16,
                                        DESC_SYS_CALLGATE32, DESC_SYS_TASKGATE, DESC_SYS_TSS32_AVAIL, DESC_SYS_TSS32_BUSY};
    // The type must be in the set of allowed types
    if(!prot_sys_type_in(d, allowed_types, 8)) return false;
    return prot_desc_visible(cpu, d, rpl);
}
bool prot_lsl_allowed(const CPU *cpu, const SegmentDescriptor *d, u8 rpl) {
    // Code and data segments
    // Conforming code is visible from any privilege level
    if(d->s) {
        if(desc_is_conforming_code(d)) return true;
        return prot_desc_visible(cpu, d, rpl);
    }
    // System types, gates have no limit
    // TSS16 (1/3), LDT (2), TSS32 (9/B)
    static const u8 allowed_types[5] = {DESC_SYS_TSS16_AVAIL, DESC_SYS_TSS16_BUSY, DESC_SYS_LDT,
                                        DESC_SYS_TSS32_AVAIL, DESC_SYS_TSS32_BUSY};
    // The type must be in the set of allowed types
    if(!prot_sys_type_in(d, allowed_types, 5)) return false;
    return prot_desc_visible(cpu, d, rpl);
}
bool prot_verr_allowed(const CPU *cpu, const SegmentDescriptor *d, u8 rpl) {
    // Must denote a code or data segment descriptor
    if(!d->s) return false;
    // Data is always readable, code only when its readable bit is set
    if(desc_is_code(d) && !desc_is_readable_code(d)) return false;
    // Conforming code isn't checked for privilege level
    if(desc_is_conforming_code(d)) return true;
    // DPL must be greater than or equal to both CPL and RPL
    return prot_desc_visible(cpu, d, rpl);
}
bool prot_verw_allowed(const CPU *cpu, const SegmentDescriptor *d, u8 rpl) {
    // Must be writable data segment
    if(!d->s || desc_is_code(d))  return false;
    if(!desc_is_writable_data(d)) return false;

    // Segment must be readable and of appropriate privilege level
    // DPL must be greater than equal to both CPL and RPL
    return prot_desc_visible(cpu, d, rpl);
}
