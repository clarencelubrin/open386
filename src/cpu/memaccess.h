// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Memory Access *********************************************
 * @file memaccess.h
 * @author Lubrin, Clarence, U.
 * @details Logical, linear and stack memory access from the CPU core.
 *
 * Pipeline: selector:offset -> limit/type check on the cached descriptor -> linear ->
 * (paging) -> physical. 
 * 
 * Covers limit checking incl. expand-down, stack address size from SS.B,
 * real-mode wrap faults, and operands crossing offset 0/65535 -> #GP (data) / #SS (stack).
 */
#ifndef open386_CPU_MEMACCESS_H
#define open386_CPU_MEMACCESS_H

#include "types.h"
#include "cpu/paging.h"
#include "cpu/regs.h"

typedef struct cpu CPU;
typedef struct seg_cache SegCache;

/* Logical accesses (segment-relative). Size is 1, 2 or 4; wider accesses are split by the caller. */
u32 cpu_read(CPU *cpu, u8 seg, u32 offset, u8 size);
void cpu_write(CPU *cpu, u8 seg, u32 offset, u8 size, u32 value);
u64 cpu_read64(CPU *cpu, u8 seg, u32 offset);
void cpu_write64(CPU *cpu, u8 seg, u32 offset, u64 value);
void cpu_read_bytes(CPU *cpu, u8 seg, u32 offset, void *dst, u32 len);
void cpu_write_bytes(CPU *cpu, u8 seg, u32 offset, const void *src, u32 len);
/* Check only (used before committing multi-write instructions such as PUSHA, ENTER, task switch). */
void cpu_check_access(CPU *cpu, u8 seg, u32 offset, u32 len, enum mem_access access);

/*
 * The bytes at CS:EIP where they lie in RAM, when a whole instruction of the longest size can be read there
 * with no check failing. NULL otherwise, and the bytes are then fetched one by one with every check.
 */
const u8 *cpu_code_window(CPU *cpu);
/* Code fetch at CS:EIP, advancing EIP; raises #GP on CS limit violation. */
u8 cpu_fetch8(CPU *cpu);
u16 cpu_fetch16(CPU *cpu);
u32 cpu_fetch32(CPU *cpu);

/* Stack operations honour SS.B for the pointer width and the operand size for the datum. */
void cpu_push(CPU *cpu, u32 value, u8 size);
u32 cpu_pop(CPU *cpu, u8 size);
u32 cpu_stack_peek(CPU *cpu, u32 byte_offset, u8 size);
u32 cpu_stack_mask(const CPU *cpu); /* 0xFFFF when SS.B = 0, else 0xFFFFFFFF */
void cpu_stack_adjust(CPU *cpu, s32 delta);

/* Segment-level checks and translation. */
u32 cpu_logical_to_linear(CPU *cpu, u8 seg, u32 offset, u8 size, enum mem_access access);
void cpu_check_segment_limit(CPU *cpu, const SegCache *sc, u8 seg, u32 offset, u32 len,
                             enum mem_access access);
void cpu_check_segment_type(CPU *cpu, const SegCache *sc, u8 seg, enum mem_access access);

/* Linear accesses (post-segmentation), with paging and the supervisor/user attribute. */
u32 cpu_linear_read(CPU *cpu, u32 linear, u8 size, bool user_mode, enum mem_access access);
void cpu_linear_write(CPU *cpu, u32 linear, u8 size, u32 value, bool user_mode);
void cpu_linear_read_bytes(CPU *cpu, u32 linear, void *dst, u32 len, bool user_mode);
void cpu_linear_write_bytes(CPU *cpu, u32 linear, const void *src, u32 len, bool user_mode);
/* Supervisor-level linear access used for descriptor tables, TSS and IDT walks. */
u32 cpu_sys_read(CPU *cpu, u32 linear, u8 size);
void cpu_sys_write(CPU *cpu, u32 linear, u8 size, u32 value);
void cpu_push_sys(CPU *cpu, u32 value, u8 size);
#endif /* open386_CPU_MEMACCESS_H */
