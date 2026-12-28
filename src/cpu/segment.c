// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************** Segmentation ********************************************
 * @file segment.c
 * @author Lubrin, Clarence, U.
 * @details Implements the seg-cache loading extension point and logical to linear address translation.
 * 
 * Segment Selector Format
 *  15                  3 2   1..0
 * [        INDEX        |TI| RPL ]
 *                         
 * (TI) Table Indicator                 - 0=GDTR; 1=LDTR
 * (RPL) Requestor's privilege level    - High bit: IDT (index refers to an IDT gate)
 *                                      - Low bit : EXT (event was external to a program (e.g. hardware interrupt))
 * 
 * Segment-Descriptor Format for DATA SEGMENT
 * 31               23              15               7               0
 * [      Base      |G|B|0|A|  LIM  |P|DPL |  TYPE   |      BASE     ]
 * [                | | | |V|       | |    |         |               ]
 * [                | | | |L|       | |    |1|0|E|W|A|               ]
 *      31..24                19..16       (S)            23...16
 * [           Segment Base         |         Segment Limit          ]
 *               15..0                           15..0
 *
 * Segment-Descriptor Format for EXECUTABLE SEGMENT
 * 31               23              15               7               0
 * [      Base      |G|D|0|A|  LIM  |P|DPL |  TYPE   |      BASE     ]
 * [                | | | |V|       | |    |         |               ]
 * [                | | | |L|       | |    |1|1|C|R|A|               ]
 *      31..24                19..16       (S)            23...16
 * [           Segment Base         |         Segment Limit          ]
 *               15..0                           15..0
 * 
 * Segment-Descriptor Format for SYSTEM SEGMENT
 * 31               23              15               7               0
 * [      Base      |G|X|0|A|  LIM  |P|DPL |  TYPE   |      BASE     ]
 * [                | | | |V|       | |    |         |               ]
 * [                | | | |L|       | |    |0|       |               ]
 *      31..24                19..16                      23...16
 * [           Segment Base         |         Segment Limit          ]
 *               15..0                           15..0
 * 
 * (A) Accessed     - set automatically by CPU when accessed
 * (AVL) Available for use by systems programmers
 * (B) Big          - 0=16-bit mode, use the 16-bit SP register; 
 *                    1=32-bit mode, use the 32-bit ESP register
 * (C) Conforming   - 0=Non-comforming
 *                    1=Conforming (may execute at a privilege level equal to or more privileged than DPL)
 * (D) Default      - 0=16-bit mode; 
 *                    1=32-bit mode
 * (DPL) Descriptor privilege level
 * (E) Expand-down  - 0=expand up (normal data); 
 *                    1=expand down (run only at privilege level of DPL unless transferred via a call gate);
 * (G) Granularity  - 0=limit is interpreted in units of one byte; 
 *                    1=limit is interpreted in units of 4 KB
 * (P) Segment Present
 * (R) Readable     - 0=Execute-only;   1=Read and executable
 * (W) Writable     - 0=Read-only data; 1=RW-data
 * 
 * 80836 Gate Descriptors
 *                          80836 Task Gate
 * 31               23              15               7               0
 * [           (Not Used)           |P|DPL |  TYPE   |  (Not Used)   ]
 * [                                | |    |0|0|1|0|1|               ]
 *
 * [            SELECTOR            |            (Not Used)          ]
 *               15..0                             15..0
 * 
 *                        80836 Interrupt Gate
 * 31               23              15               7               0
 * [             OFFSET             |P|DPL |  TYPE   |   |(Not Used) ]
 * [                                | |    |0|1|1|1|0|000|           ]
 *               31..16
 * [            SELECTOR            |             OFFSET             ]
 *               15..0                             15..0
 * 
 *                          80836 Trap Gate
 * 31               23              15               7               0
 * [             OFFSET             |P|DPL |  TYPE   |   |(Not Used) ]
 * [                                | |    |0|1|1|1|1|000|           ]
 *               31..16
 * [            SELECTOR            |             OFFSET             ]
 *               15..0                             15..0
 * 
*                          80836 Call Gate
 * 31               23              15               7               0
 * [             OFFSET             |P|DPL |  TYPE   |   |   DWORD   ]
 * [                                | |    |0|1|1|0|0|000|   COUNT   ]
 *               31..16
 * [            SELECTOR            |             OFFSET             ]
 *               15..0                             15..0
 * 
 */
#include "cpu/cpu.h"
#include "cpu/segment.h"
#include "cpu/memaccess.h"
#include "cpu/protection.h"
#include "cpu/interrupt.h"
static const char *const system_names[16] = {
    [DESC_SYS_RESERVED0]   = "Reserved",
    [DESC_SYS_TSS16_AVAIL] = "16-bit TSS (Available)",
    [DESC_SYS_LDT]         = "LDT",
    [DESC_SYS_TSS16_BUSY]  = "16-bit TSS (Busy)",
    [DESC_SYS_CALLGATE16]  = "16-bit Call Gate",
    [DESC_SYS_TASKGATE]    = "Task Gate",
    [DESC_SYS_INTGATE16]   = "16-bit Interrupt Gate",
    [DESC_SYS_TRAPGATE16]  = "16-bit Trap Gate",
    [DESC_SYS_RESERVED8]   = "Reserved",
    [DESC_SYS_TSS32_AVAIL] = "32-bit TSS (Available)",
    [DESC_SYS_RESERVED10]  = "Reserved",
    [DESC_SYS_TSS32_BUSY]  = "32-bit TSS (Busy)",
    [DESC_SYS_CALLGATE32]  = "32-bit Call Gate",
    [DESC_SYS_RESERVED13]  = "Reserved",
    [DESC_SYS_INTGATE32]   = "32-bit Interrupt Gate",
    [DESC_SYS_TRAPGATE32]  = "32-bit Trap Gate",
};

/* Parse the descriptor from the low and high DWORD bytes to segment descriptor struct */
void descriptor_parse(const DescriptorRaw *raw, SegmentDescriptor *out) {
    // Parse limit
    u32 lim_hi  = raw->hi & 0x000F0000;
    u16 lim_low = raw->lo & 0xFFFF;
    out->limit  = lim_hi | lim_low;
    out->limit_raw = lim_hi | lim_low;
    
    // Parse base
    u32 base_hi  = (raw->hi & 0xFF000000);
    u32 base_mid = (raw->hi & 0xFF) << 16;
    u16 base_lo  = (raw->lo >> 16) & 0xFFFF;
    out->base    = base_hi | base_mid | base_lo;
    
    out->type = (raw->hi >> 8) & 0xF;
    out->s    = (raw->hi >> 12) & 1u;
    out->dpl  = (raw->hi >> 13) & 0x3;
    out->present = (raw->hi >> 15) & 1u;
    out->avl  = (raw->hi >> 20) & 1u;
    out->db   = (raw->hi >> 22) & 1u;
    out->granularity = (raw->hi >> 23) & 1u;
    out->reserved_set = (raw->hi >> 21) & 1u;

    // Convert the limit to byte granular if granularity is set to 1
    // If set, convert from units of 4KB to units of 1 bytes
    if(out->granularity) 
        out->limit = (out->limit << 12) | 0xFFF;
}
/* Parse the gate descriptor from the low and high DWORD bytes to gate descriptor struct */
void gate_parse(const DescriptorRaw *raw, GateDescriptor *out) {
    // Parse the common gate descriptor entries among gate types
    out->selector = (raw->lo >> 16) & 0xFFFF;
    out->present  = (raw->hi >> 15) & 1u;
    out->type = (raw->hi >> 8)  & 0xF;
    out->dpl  = (raw->hi >> 13) & 3;
    out->offset = 0;
    out->param_count = 0;

    // Task gate does not have an offset
    if(out->type != DESC_SYS_TASKGATE) {
        out->offset = raw->lo & 0xFFFF;
        // Type bit 3 marks the 32-bit gates
        // 286 gates have a 16-bit offset
        if(out->type & 0x8)
            out->offset |= raw->hi & 0xFFFF0000;
    }

    // For call gates, decode the 5-bit parameter count (dwords for 32-bit, words for 16-bit)
    if(out->type == DESC_SYS_CALLGATE16 || out->type == DESC_SYS_CALLGATE32)
        out->param_count = raw->hi & 0x1F;
}
/* Convert/pack segment descriptor struct to low and high DWORD bytes of descriptor */
void descriptor_pack(const SegmentDescriptor *desc, DescriptorRaw *out) {
    // Convert limit to high (4-bits) and low bytes (16-bits)
    u32 lim_hi  = desc->limit_raw & 0xF0000;
    u32 lim_low = desc->limit_raw & 0x0FFFF;

    // Convert base to high, mid, and low
    u32 base_hi  = (desc->base & 0xFF000000);
    u32 base_mid = (desc->base >> 16) & 0xFF;
    u32 base_low = (desc->base & 0xFFFF) << 16;
    
    // Convert data bits
    u32 type = (desc->type << 8);
    u32 s    = (desc->s << 12);
    u32 dpl  = (desc->dpl << 13);
    u32 present = (desc->present << 15);
    u32 avl  = (desc->avl << 20);
    u32 db   = (desc->db << 22);
    u32 granularity = (desc->granularity << 23);
    u32 reserved_set = (desc->reserved_set << 21);
    // Pack it into low and high DWORD bytes
    out->lo = base_low | lim_low;
    out->hi = base_hi | granularity | reserved_set | db | avl | lim_hi | 
              present | dpl | s | type | base_mid; 
}
/* Fetch the descriptor table entry from the selector index */
u32 descriptor_fetch(CPU *cpu, u16 selector, DescriptorRaw *out, u8 fault_vector, u32 fault_error_code) { 
    // Reject out-of-range selector first
    if(!descriptor_in_table_limit(cpu, selector)) cpu_raise_exception(cpu, fault_vector, fault_error_code);
    // Calculate the linear address of the entry
    // base + index*8
    u32 desc_laddr = SEL_INDEX(selector) * 8;
    u32 entry_laddr = (SEL_IS_LDT(selector)) ? cpu->ldtr.base + desc_laddr : cpu->gdtr.base + desc_laddr;
    // Read 8 bytes into out
    out->lo = cpu_sys_read(cpu, entry_laddr, SIZE_DWORD);
    out->hi = cpu_sys_read(cpu, entry_laddr+4, SIZE_DWORD);
    return entry_laddr; 
}
/* Check if a selector is within the descriptor table limit */
bool descriptor_in_table_limit(const CPU *cpu, u16 selector) {
    // Table limit is checked to the last valid byte of the descriptor
    // Convert selector to appropriate segment descriptor location (by multiplying 8)
    u32 base_entry = SEL_INDEX(selector) * 8;
    // TI bit decides between gdtr and ldtr registers.
    // LDTR register branch. Uses 32-bit limit and valid flag
    if(SEL_IS_LDT(selector)) {
        // Limit is the address of the last valid byte
        if(!cpu->ldtr.valid || base_entry + 7 > cpu->ldtr.limit) 
            return false;
    }
    // GDTR register branch. Uses 16-bit limit
    else {
        if(base_entry + 7 > cpu->gdtr.limit) 
            return false;
    }
    return true;
}
void descriptor_set_accessed(CPU *cpu, u32 desc_linear_addr) {
    // Access bit on lowest bit of the type bits of the descriptor
    // Type bits located on the 6th byte of desc_linear_addr
    u8 desc_byte = cpu_sys_read(cpu, desc_linear_addr+5, SIZE_BYTE);
    // Write the 6th byte of desc_linear_address with access byte set
    cpu_sys_write(cpu, desc_linear_addr+5, SIZE_BYTE, desc_byte | DESC_TYPE_ACCESSED);
}
void descriptor_set_tss_busy(CPU *cpu, u32 desc_linear_addr, bool busy) {
    u8 desc_byte = cpu_sys_read(cpu, desc_linear_addr+5, SIZE_BYTE);
    // Set/reset the 2nd bit in the type section of the tss descriptor
    cpu_sys_write(cpu, desc_linear_addr+5, SIZE_BYTE, (busy) ? desc_byte | DESC_TSS_BUSY_BIT : desc_byte & ~DESC_TSS_BUSY_BIT);
}
void segment_cache_from_descriptor(SegCache *cache, u16 selector, const SegmentDescriptor *desc) {
    // Selector is not part of the descriptor, the caller gives it
    cache->selector = selector;
    cache->base = desc->base;
    // Byte-granular limit, already expanded when G=1
    cache->limit = desc->limit;
    cache->type = desc->type;
    cache->s = desc->s;
    cache->dpl = desc->dpl;
    cache->present = desc->present;
    cache->db = desc->db;
    cache->granularity = desc->granularity;
    cache->avl = desc->avl;
    // A loaded descriptor makes the register usable
    cache->valid = true;
}
void segment_load(CPU *cpu, enum x86_sreg reg, u16 selector) {
    switch(reg) {
        case SEG_SS: {
            // Null selector can never be loaded into SS
            if(SEL_IS_NULL(selector)) 
                cpu_raise_exception(cpu, EXC_GP, 0);
            // Selector RPL must equal CPL
            if(SEL_RPL(selector) != cpu_get_cpl(cpu)) 
                cpu_raise_exception(cpu, EXC_GP, ERRCODE_SELECTOR(selector, false));
            // Selector index must be within its descriptor table limits (checked within descriptor fetch)
            DescriptorRaw raw;
            SegmentDescriptor desc;
            u32 desc_addr = descriptor_fetch(cpu, selector, &raw, EXC_GP, ERRCODE_SELECTOR(selector, false));
            descriptor_parse(&raw, &desc);
            // AR byte must indicate a writable data segment
            if(!desc_is_writable_data(&desc))   
                cpu_raise_exception(cpu, EXC_GP, ERRCODE_SELECTOR(selector, false));
            // DPL in the AR byte must equal CPL
            if(desc.dpl != cpu_get_cpl(cpu)) 
                cpu_raise_exception(cpu, EXC_GP, ERRCODE_SELECTOR(selector, false));
            // Segment must be marked present
            if(!desc.present)  
                cpu_raise_exception(cpu, EXC_SS, ERRCODE_SELECTOR(selector, false));
            // Every check passed: set the Accessed bit in the table and in the loaded type
            descriptor_set_accessed(cpu, desc_addr);
            desc.type |= DESC_TYPE_ACCESSED;
            segment_cache_from_descriptor(&cpu->seg[reg], selector, &desc);
            break;
        }
        case SEG_DS: case SEG_ES: case SEG_FS: case SEG_GS: {
            // If loaded with null selector, load segment register with selector
            // Then clear descriptor valid bit. The descriptor table is not read
            if(SEL_IS_NULL(selector)) {
                cpu->seg[reg].selector = selector;
                cpu->seg[reg].valid = false;
                break;
            }
            // Selector index must be within its descriptor table limits (checked within descriptor fetch)
            DescriptorRaw raw;
            SegmentDescriptor desc;
            u32 desc_addr = descriptor_fetch(cpu, selector, &raw, EXC_GP, ERRCODE_SELECTOR(selector, false));
            descriptor_parse(&raw, &desc);
            // AR byte must indicate data or readable code segment
            if(!desc_is_data(&desc) && !desc_is_readable_code(&desc))   
                cpu_raise_exception(cpu, EXC_GP, ERRCODE_SELECTOR(selector, false));
            // IF data or nonconforming code segment
            // THEN both the RPL and the CPL must be less than or equal to DPL in AR byte
            if(!prot_data_access_allowed(cpu, &desc, SEL_RPL(selector))) 
                cpu_raise_exception(cpu, EXC_GP, ERRCODE_SELECTOR(selector, false));
            // Segment must be marked present
            if(!desc.present)  
                cpu_raise_exception(cpu, EXC_NP, ERRCODE_SELECTOR(selector, false));
            // Every check passed: set the Accessed bit in the table and in the loaded type
            descriptor_set_accessed(cpu, desc_addr);
            desc.type |= DESC_TYPE_ACCESSED;
            segment_cache_from_descriptor(&cpu->seg[reg], selector, &desc);
            break;
        }
        default: break;
    }
}
void segment_load_cs(CPU *cpu, u16 selector, const SegmentDescriptor *desc, u8 new_cpl) {
    // Replace the RPL bits of the selector with the new CPL
    u16 cs_selector = (selector & ~SEL_RPL_MASK) | (new_cpl & SEL_RPL_MASK);
    // Fill the CS cache
    segment_cache_from_descriptor(&cpu->seg[SEG_CS], cs_selector, desc);
    // Then set the new cpl to the CPU's cpl
    cpu_set_cpl(cpu, new_cpl);
}
void segment_load_real_mode(CPU *cpu, enum x86_sreg reg, u16 selector) {
    cpu->seg[reg].selector = selector;          // Set the selector
    cpu->seg[reg].base = (u32) selector << 4;   // base = sel << 4
    cpu->seg[reg].valid = true;
    // leave limit/rights as they are
}
void segment_cache_init_real_mode(SegCache *cache, u16 selector) {
    O386_STUB_TODO(M1);
}
/* Invalidates data segments and non-conforming code segments with DPL < new CPL */
void segment_invalidate_for_cpl(CPU *cpu, u8 new_cpl) {
    // Check DS, ES, FS, and GS if it still holds segment the kernel loaded
    // when switching to lesser privilege level. This may hand ring 3 programs
    // access to ring 0 data.
    const u8 segs[4] = { SEG_ES, SEG_FS, SEG_GS, SEG_DS }; // SEGSS!!!

    // Register is kept if either a conforming segment, or it is a data
    // or non-conforming code segment with DPL >= new CPL
    for(int i=0; i<4; i++) {
        SegCache *cache = &cpu->seg[segs[i]];

        // If already unusable, nothing to protect
        if(!cache->valid) continue;

        // Conforming code is accessible from every level
        bool is_code = cache->s && (cache->type & 0x8);
        bool is_conforming = is_code && (cache->type & 0x4);

        if(is_conforming) continue;

        // Data or non-conforming code
        // Must be at least as unprivilege as the new level
        if(cache->dpl < new_cpl) {
            cache->selector = 0;
            cache->valid = false;
        }
    }
}
/* Load LDT register */
void ldtr_load(CPU *cpu, u16 selector) {
    // A null selector is legal, it marks the LDTR invalid without reading the table
    if(SEL_IS_NULL(selector)) {
        cpu->ldtr.valid = false;
        cpu->ldtr.selector = selector;
        return;
    }
    // The selector must point into the GDT
    if(SEL_IS_LDT(selector))
        cpu_raise_exception(cpu, EXC_GP, ERRCODE_SELECTOR(selector, false));

    DescriptorRaw raw;
    SegmentDescriptor desc;
    // Fetch does the table-limit check and raises the fault passed in
    descriptor_fetch(cpu, selector, &raw, EXC_GP, ERRCODE_SELECTOR(selector, false));
    descriptor_parse(&raw, &desc);

    // The entry must be a system descriptor of type LDT
    if(desc.s || desc.type != DESC_SYS_LDT)
        cpu_raise_exception(cpu, EXC_GP, ERRCODE_SELECTOR(selector, false));
    // Check if present
    if(!desc.present)
        cpu_raise_exception(cpu, EXC_NP, ERRCODE_SELECTOR(selector, false));
        
    // Every check passed, copy the parsed descriptor to the LDTR cache
    segment_cache_from_descriptor(&cpu->ldtr, selector, &desc);
}
/* Load task register from a given selector */
void tr_load(CPU *cpu, u16 selector) {
    // Null selector is not allowed
    if(SEL_IS_NULL(selector)) 
        cpu_raise_exception(cpu, EXC_GP, 0);
    // The selector must point into the GDT
    if(SEL_IS_LDT(selector))
        cpu_raise_exception(cpu, EXC_GP, ERRCODE_SELECTOR(selector, false));

    DescriptorRaw raw;
    SegmentDescriptor desc;
    // Fetch does the table-limit check and raises the fault passed in
    u32 desc_linear_addr = descriptor_fetch(cpu, selector, &raw, EXC_GP, ERRCODE_SELECTOR(selector, false));
    descriptor_parse(&raw, &desc);

    // Acceptable type is a TSS that is not busy
    if(!desc_is_tss(&desc) || (desc.type & DESC_TSS_BUSY_BIT))
        cpu_raise_exception(cpu, EXC_GP, ERRCODE_SELECTOR(selector, false));
    // Check if present
    if(!desc.present)
        cpu_raise_exception(cpu, EXC_NP, ERRCODE_SELECTOR(selector, false));

    // Mark the descriptor busy in the GDT
    descriptor_set_tss_busy(cpu, desc_linear_addr, true);
    // Fill cpu->tr from the descriptor
    desc.type |= DESC_TSS_BUSY_BIT;
    segment_cache_from_descriptor(&cpu->tr, selector, &desc);
    
}
bool desc_is_code(const SegmentDescriptor *d) {
    return (d->type & DESC_TYPE_CODE) && d->s;
}
bool desc_is_data(const SegmentDescriptor *d) {
    return !(d->type & DESC_TYPE_CODE) && d->s;
}
bool desc_is_system(const SegmentDescriptor *d) {
    return !d->s;
}
bool desc_is_writable_data(const SegmentDescriptor *d) {
    return desc_is_data(d) && (d->type & DESC_TYPE_DATA_WRITABLE);
}
bool desc_is_readable_code(const SegmentDescriptor *d) {
    return desc_is_code(d) && (d->type & DESC_TYPE_CODE_READABLE);
}
bool desc_is_conforming_code(const SegmentDescriptor *d) {
    return desc_is_code(d) && (d->type & DESC_TYPE_CODE_CONFORMING);
}
bool desc_is_expand_down(const SegmentDescriptor *d) {
    return desc_is_data(d) && (d->type & DESC_TYPE_DATA_EXPAND_DOWN);
}
bool desc_is_tss(const SegmentDescriptor *d) {
    if(d->s)
        return false;           // code/data, not a system descriptor
    return (d->type & 5) == 1;  // bit 0 set, bit 2 clear
}
bool desc_is_gate(const SegmentDescriptor *d) {
    if(d->s || d->type == DESC_SYS_RESERVED13) 
        return false;
    return (d->type & 4) != 0;
}
const char *desc_type_name(const SegmentDescriptor *d) {
    if(!d->s)
        return system_names[d->type];   // static table of 16 strings, indexed by the table above
    if(desc_is_code(d))
        return "Code Segment";
    return "Data Segment";
}
