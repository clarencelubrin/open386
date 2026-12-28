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
 * 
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
 * Stack Switching
 * - If the destination code segment of the call gate is at a different privilege level than the CPL,
 *   an interlevel transfer is being requested.
 * - Each privilege level has a separate stack. To assure sufficient stack space to process calls from less privilege levels
 * 
 * Task State Segment
 * - Processor locates these stacks via task state segment.
 * - Each task have a separate TSS, permitting task to have seperate stacks.
 * - Initial stack pointers in the TSS are strictly read-only, processor never changes them during execution
 * - Uses DPL of target CS (the new CPL) to index initial stack pointer for PL 0, PL 1, or PL 2.
 */
#include "cpu/cpu.h"
#include "cpu/task.h"
#include "cpu/memaccess.h"

void task_switch(CPU *cpu, u16 new_tss_selector, const SegmentDescriptor *new_tss_desc,
                 u32 new_tss_desc_addr, enum task_switch_reason reason, bool has_error_code, u32 error_code) { 
    O386_STUB_TODO(M3); 
}
void task_validate_segments(CPU *cpu, const TSS32 *tss) {
    O386_STUB_TODO(M3);
}
/* Get the SS and ESP based on the privilege level given to the function */
void task_get_privileged_stack(CPU *cpu, u8 privilege, u16 *ss_out, u32 *esp_out) {
    // Handles what stack does it switch to when the CPU switches to a
    // more privilege level since each level has its own stack (except ring 3).
    // The function reads two fields from the TSS and hands them back.

    // Calculate the error code for the #TS interrupt
    u32 tss_error = ERRCODE_SELECTOR(cpu->tr.selector, false);
    // Validate the privilege level
    if(privilege > 2) {
        LOG(LOG_ERROR, LOGC_TASK, "privilege level %d is not allowed in task_get_privileged_stack", privilege);
        abort();
    }
    // No TSS loaded, nothing to read from
    if(!cpu->tr.valid) cpu_raise_exception(cpu, EXC_TS, tss_error);
    // for 32-bit TSS
    if(cpu->tr.type & DESC_TSS_SIZE_BIT) {
        // Each level is 8 bytes, ESP DWORD, SS DWORD, 2 reserved bytes
        u32 esp_offset = TSS32_ESP0 + privilege * 8;
        u32 ss_offset  = TSS32_SS0 + privilege * 8;
        u32 last_byte = ss_offset + 1;
        
        // Check if the last byte is within the limit of tss
        if(last_byte > cpu->tr.limit) cpu_raise_exception(cpu, EXC_TS, tss_error);

        // Read the value of esp and ss
        *esp_out = cpu_sys_read(cpu, cpu->tr.base + esp_offset, SIZE_DWORD);
        *ss_out  = cpu_sys_read(cpu, cpu->tr.base + ss_offset,  SIZE_WORD);
    }
    // for 16-bit TSS
    else {
        // Each level is 4 bytes, SP word, SS word
        u32 esp_offset = TSS16_SP0 + privilege * 4;
        u32 ss_offset  = TSS16_SS0 + privilege * 4;
        u32 last_byte = ss_offset + 1;
        
        // Check if the last byte is within the limit of tss
        if(last_byte > cpu->tr.limit) cpu_raise_exception(cpu, EXC_TS, tss_error);

        // Read the value of esp and ss
        *esp_out = cpu_sys_read(cpu, cpu->tr.base + esp_offset, SIZE_WORD);
        *ss_out  = cpu_sys_read(cpu, cpu->tr.base + ss_offset,  SIZE_WORD);
    }
}
/* Check if the current task I/O permission bit map allow the selected ports */
bool task_io_permitted(CPU *cpu, u16 port, u8 size) {
    // Is TSS loaded at all
    if(!cpu->tr.valid) return false;
    // 16-bit TSS has no map
    if(!(cpu->tr.type & DESC_TSS_SIZE_BIT)) return false;
    // Is the map base field inside the TSS
    if(cpu->tr.limit < TSS32_MIN_LIMIT) return false;

    // Read the map base, no map if it starts at or beyond the limit
    u32 map_base = cpu_sys_read(cpu, cpu->tr.base + TSS32_IOMAP_BASE, SIZE_WORD);
    if(map_base >= cpu->tr.limit) return false;

    // Check for one (or more depending on the size) port if io is permitted.
    // If the bit is set, it is not permitted. Otherwise if it is clear, it is permitted.
    // Size word checks for p and p+1, dword checks for p to p+3.
    for(u32 i=0; i<size; i++) {
        // Derive the byte offset and bit number from the port number
        u32 byte_index = (port+i) / 8;
        u8 bit_number  = (port+i) % 8;

        // Ports that the map does not span are treated as if their bits were set
        if(map_base + byte_index > cpu->tr.limit)
            return false;

        // Read the map byte and test the bit of this port
        u8 port_entry = cpu_sys_read(cpu, cpu->tr.base + map_base + byte_index, SIZE_BYTE);
        if(port_entry & (1u << bit_number))
            return false;
    }
    return true;
}
void task_save_state(CPU *cpu, u32 tss_base, bool is_32bit) {
    O386_STUB_TODO(M3);
}
void task_load_state(CPU *cpu, u32 tss_base, bool is_32bit) {
    O386_STUB_TODO(M3);
}
bool task_tss_is_32bit(const SegmentDescriptor *tss_desc) {
    return tss_desc->type & DESC_TSS_SIZE_BIT;
}
void task_read_tss32(CPU *cpu, u32 tss_base, TSS32 *out) {
    O386_STUB_TODO(M3);
}
void task_write_tss32(CPU *cpu, u32 tss_base, const TSS32 *in) {
    O386_STUB_TODO(M3);
}

