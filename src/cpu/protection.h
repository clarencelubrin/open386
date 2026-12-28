// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Protection *********************************************
 * @file protection.h
 * @author Lubrin, Clarence, U.
 * @details Privilege checks, far control transfers through gates, I/O protection.
 */
#ifndef open386_CPU_PROTECTION_H
#define open386_CPU_PROTECTION_H

#include "types.h"
#include "cpu/segment.h"

typedef struct cpu CPU;

/* Data-segment access rule: max(CPL, RPL) <= DPL (conforming code: no check). */
bool prot_data_access_allowed(const CPU *cpu, const SegmentDescriptor *d, u8 rpl);
/* Privileged instruction at CPL != 0 -> #GP(0). */
void prot_require_cpl0(CPU *cpu);
/* IOPL check for CLI/STI and the first half of the port I/O check: CPL <= IOPL. */
bool prot_iopl_permits(CPU *cpu);
void prot_check_io(CPU *cpu, u16 port, u8 size);            /* #GP(0) on violation */
void prot_check_iopl_sensitive(CPU *cpu);                    /* CLI/STI/PUSHF/POPF/INT n/IRET in V86 */

/* Far transfers (protected mode). The callers are JMP/CALL far, RET far, and the gate paths. */
void prot_far_jump(CPU *cpu, u16 selector, u32 offset, u8 opsize);
void prot_far_call(CPU *cpu, u16 selector, u32 offset, u8 opsize);
void prot_far_return(CPU *cpu, u16 pop_bytes, u8 opsize);
/* Transfer through a call gate: privilege check, parameter copy, stack switch. */
void prot_call_gate_transfer(CPU *cpu, u16 gate_selector, const GateDescriptor *gate, u8 opsize);
/* Direct transfer to a code segment (conforming or not). Sets the Accessed bit in d on success. */
void prot_code_segment_transfer(CPU *cpu, u16 selector, SegmentDescriptor *d, u32 desc_linear_addr, u32 offset, u8 opsize, u8 operation);
/* Copy `count` parameters from the outer stack during an inter-level call. */
void prot_copy_gate_parameters(CPU *cpu, u16 old_ss, u32 old_esp, u8 count, bool dword_params);

/* Pointer-validation helpers (ARPL/LAR/LSL/VERR/VERW). Return false when the selector is not accessible
 * (ZF semantics), never fault. */
bool prot_validate_descriptor(CPU *cpu, u16 selector, SegmentDescriptor *out, DescriptorRaw *raw);
bool prot_lar_allowed(const CPU *cpu, const SegmentDescriptor *d, u8 rpl);
bool prot_lsl_allowed(const CPU *cpu, const SegmentDescriptor *d, u8 rpl);
bool prot_verr_allowed(const CPU *cpu, const SegmentDescriptor *d, u8 rpl);
bool prot_verw_allowed(const CPU *cpu, const SegmentDescriptor *d, u8 rpl);
/* Validate the stack segment for a transfer to a more privileged level.
   Raises on failure. On success fills desc and returns the descriptor address.
   Loads nothing. */
u32 prot_validate_inner_stack(CPU* cpu, u16 ss_selector, u8 target_dpl, bool ext, u8 null_vector, SegmentDescriptor *desc);
/* Validate the stack segment for a return to a less privileged level.
   Raises on failure. Fills desc, returns the descriptor address. Loads nothing. */
u32 prot_validate_outer_stack(CPU *cpu, u16 ss_selector, u8 new_cpl, SegmentDescriptor *desc);
#endif /* open386_CPU_PROTECTION_H */
