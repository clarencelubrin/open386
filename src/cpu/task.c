// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Task Switching *********************************************
 * @file task.c
 * @author Lubrin, Clarence, U.
 * @details TSS and task switching.
 * 
 * Multitasking
 * - 80386 can rapidly switch execution from one task to another, saving the contex of the original task
 *   to be restarted later.
 * - Offers two other task management features.
 *      > Interrupts and dexceptions can cause task switches, but automatically switches back to the
 *        interrupted task when it is serviced
 *      > Can also switch to another LDT and to another page directory. Each task can have different
 *        logical-to-linear mapping, and different linear-to-physical mapping.
 * 
 * Task State Segment
 * 1. Dynamic set that the processor updates with each switch. e.g. GPR, segment registers, EFLAGS, EIP.
 * 2. Static set that the processor reads but does not change. e.g. selector of task's LDT, PDBR, pointers to stacks
 *    for privilege levels 0-2, T-bit, I/O map base.
 * 
 * TSS Descriptor Format
 * 31               23              15               7               0
 * [      Base      |G|0|0|A|  LIM  |P|DPL |  TYPE   |      BASE     ]
 * [                | | | |V|       | |    |         |               ]
 * [                | | | |L|       | |    |0|1|0|B|1|               ]
 *      31..24                19..16                      23...16
 * [              Base              |             Limit              ]
 *               15..0                            15..0
 * 
 * B-bit - indicates if the task is busy.
 *       - type code of 11 indicates busy task; type code of 9 indicates non-busy task.
 * LIMIT field 
 * - must have a value equal or greater than 103.
 * - larger limit is required if I/O permission map is present.
 * 
 * Task register
 * - identifies the currently executing task by pointig to the TSS
 * - Visible section: selector
 * - Hidden section: base and limit
 * 
 * Task Gate Descriptor
 *                          80836 Task Gate
 * 31               23              15               7               0
 * [           (Not Used)           |P|DPL |  TYPE   |  (Not Used)   ]
 * [                                | |    |0|0|1|0|1|               ]
 *
 * [            SELECTOR            |            (Not Used)          ]
 *               15..0                             15..0
 * 
 * - Provides indirect, protected references to a TSS
 * 
 * Selector - refers to a TSS descriptor, the value of the RPL in this selector
 *            is not used by the processor
 * DPL      - controls the right to use the descriptor to cause a task switch.
 *            must assert that MAX(RPL, CPL) <= DPL holds.
 * 
 * 
 */
#include "cpu/cpu.h"
#include "cpu/task.h"

void task_switch(CPU *cpu, u16 new_tss_selector, const SegmentDescriptor *new_tss_desc,
                 u32 new_tss_desc_addr, enum task_switch_reason reason, bool has_error_code, u32 error_code) { 
    O386_STUB_TODO(M3); 
}
void task_validate_segments(CPU *cpu, const TSS32 *tss) {
    O386_STUB_TODO(M3);
}
void task_get_privileged_stack(CPU *cpu, u8 privilege, u16 *ss_out, u32 *esp_out) {
    O386_STUB_TODO(M2);
}
bool task_io_permitted(CPU *cpu, u16 port, u8 size) {
    O386_STUB_TODO(M2);
    return false;
}
void task_save_state(CPU *cpu, u32 tss_base, bool is_32bit) {
    O386_STUB_TODO(M3);
}
void task_load_state(CPU *cpu, u32 tss_base, bool is_32bit) {
    O386_STUB_TODO(M3);
}
bool task_tss_is_32bit(const SegmentDescriptor *tss_desc) {
    O386_STUB_TODO(M3);
    return true;
}
void task_read_tss32(CPU *cpu, u32 tss_base, TSS32 *out) {
    O386_STUB_TODO(M3);
}
void task_write_tss32(CPU *cpu, u32 tss_base, const TSS32 *in) {
    O386_STUB_TODO(M3);
}
