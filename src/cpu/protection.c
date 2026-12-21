// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Protection *********************************************
 * @file protection.c
 * @author Lubrin, Clarence, U.
 * @details Privilege checks and gated transfers.
 */
#include "cpu/cpu.h"
#include "cpu/protection.h"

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
    O386_STUB_TODO(M2);
}
bool prot_iopl_permits(const CPU *cpu) {
    O386_STUB_TODO(M2);
    return true;
}
void prot_check_io(CPU *cpu, u16 port, u8 size) {
    O386_STUB_TODO(M2);
}
void prot_check_iopl_sensitive(CPU *cpu) {
    O386_STUB_TODO(M2);
}
void prot_far_jump(CPU *cpu, u16 selector, u32 offset, u8 opsize) {
    O386_STUB_TODO(M2);
}
void prot_far_call(CPU *cpu, u16 selector, u32 offset, u8 opsize) {
    O386_STUB_TODO(M2);
}
void prot_far_return(CPU *cpu, u16 pop_bytes, u8 opsize) {
    O386_STUB_TODO(M2);
}
void prot_call_gate_transfer(CPU *cpu, u16 gate_selector, const GateDescriptor *gate,
                             bool is_call, u8 opsize) { O386_STUB_TODO(M2); }
void prot_code_segment_transfer(CPU *cpu, u16 selector, const SegmentDescriptor *d, u32 offset,
                                bool is_call, u8 opsize) { O386_STUB_TODO(M2); }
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
