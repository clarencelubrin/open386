// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************** Paging ********************************************
 * @file paging.c
 * @author Lubrin, Clarence, U.
 * @details Implements the paging and TLB extension point.
 * 
 * Page Tables
 * - Array of 32-bit page specifiers
 * - Page table is itself a page (4KB), up most of 1K 32-bit page entries
 * CR3 (PTBR) - holds the base address of the page table
 *
 * Page Table Entries
 *  31                                12 11                        0
 * [        Page Frame Address          | AVAIL |00|D|A|00|U/S|R/W|P]
 * 
 * (P) Present bit       - indicates whether a PTE can be used in address translation. Set before a r/w operation to a page
 * (R/W) Read/write      - set in second-level PT to one before write to an address covered by the PTE
 *                       - R/W=0 Read-only; R/W=1 Read/write access
 * (U/S) User/supervisor - U/S=0 Supervisor level - for the OS and other system software and related data.
 *                          * All pages are addressable
 *                          * All pages are readable and writable
 *                          > user-mode accesses are not allowed to the 4-KByte page referenced by this entry 
 *                       - U/S=1 User level       - for application procedures and data
 *                          * only user pages are addressable
 *                          * Only user level pages that are marked read/write access are writable
 *                       - if CPL is either 0,1,2 -> supervisor; if CPL == 3 -> user level
 * (D) Dirty
 * (AVAIL) Available     - available for system programmer use
 *
 * NOTE: 0 indicates Intel reserved. Do not use.
 * - Present and dirty bit is not cleared by the processor
 *
 * Page Directory Entries
 *  31                                12 11                        0
 * [     Page Table Base Address        |AVAIL|0|Z|0|A|C|W|U/S|R/W|P]
 * 
 * (Z) Page size - hardwired to 0 on 80386 (4KB pages only)
 * (C) Cache disabled - control caching. 1=do not cache this page table; 0=caching allowed
 * 
 * Page Frame Address
 * - Specifies the physical starting address of the page
 * - Low-order 12 bits are always zero
 * 
 * Page Translation Cache
 * - Processor stores the most recently used page-table data in the TLB.
 * - Can be flushed by either (1) reloading CR3 with MOV (2) performing task switch to a TSS that has different CR3 image
 *
 * Linear Address to a 4KB page using 32-bit Paging
 *  31                22 21              12 11                    0
 * [      Directory     |      Table       |         Offset        ] 
 *  | (10 bits)                 | (10 bits)               | (12 bits)      
 *  |                           |                         |        4-KByte Page
 *  |      Page Directory       |        Page Table       |     +---------------+
 *  |     +---------------+     |    +---------------+    +---->| Physical Addr.|
 *  |     |               |     |    |               |          +---------------+
 *  |     |      ...      |     |    +---------------+          |               |
 *  |     |               |     +--->|  PTE          |--------->+---------------+
 *  |     +---------------+          +---------------+  (20 bits)
 *  +---->| PDE with PS=0 |-----+    |               |
 *        +---------------+     |    +---------------+
 *        |               |     |            ^
 *        |               |     |            | (20 bits)
 *  +---->+---------------+     +------------+
 *  |
 *  CR3 (32 bits)
 * 
 * 
 */
#include "cpu/cpu.h"
#include "mem/memory.h"
void tlb_init(TLB *tlb) {
    for(u32 i=0; i<TLB_ENTRIES; i++) 
        tlb->entries[i].valid = false;
    
    tlb->hits = 0;
    tlb->misses = 0;
    tlb->flushes = 0;
}
void tlb_flush_all(CPU *cpu) {
    for(u32 i=0; i<TLB_ENTRIES; i++) 
        cpu->tlb.entries[i].valid = false;
    cpu->tlb.flushes++;
}
void tlb_flush_nonglobal(CPU *cpu) {
    O386_STUB_TODO(M7);
}
void tlb_flush_page(CPU *cpu, u32 linear) {
    u32 page = linear & PAGE_MASK;
    u32 index = (linear >> PAGE_SHIFT) & (TLB_ENTRIES - 1);
    TLBEntry *e = &cpu->tlb.entries[index];
    if(e->valid && e->linear_page == page)
        e->valid = false;
}
static O386_NORETURN void paging_fault(CPU *cpu, u32 linear, bool present, enum mem_access access, bool user_mode) {
    u32 err = 0;
    if(present) 
        err |= PF_ERR_P;
    if(access == ACCESS_WRITE) 
        err |= PF_ERR_WR;
    if(user_mode)
        err |= PF_ERR_US;
    cpu_raise_page_fault(cpu, linear, err);
}
static void tlb_fill(CPU *cpu, TLBEntry *e, u32 linear, enum mem_access access, bool user_mode) {
    // Get the PDE address from the linear address and PTBR
    u32 pde_addr = (cpu->cr[CREG_CR3] & CR3_PDBR_MASK) + PDE_INDEX(linear) * 4;
    u32 pde = mem_read(cpu->mem, pde_addr, SIZE_DWORD);

    if(!(pde & PTE_P))
        paging_fault(cpu, linear, false, access, user_mode);
    
    // Get the PTE address from the pde and linear address
    u32 pte_addr = (pde & PTE_FRAME_MASK) + PTE_INDEX(linear) * 4;
    u32 pte = mem_read32(cpu->mem, pte_addr);

    if(!(pte & PTE_P))
        paging_fault(cpu, linear, false, access, user_mode);

    u32 combined = pde & pte;
    // Set access bits for PDE and PTE
    if(!paging_access_allowed(cpu, combined, access, user_mode))
        paging_fault(cpu, linear, true, access, user_mode);

    if(!(pde & PTE_A)) {
        pde |= PTE_A;
        mem_write32(cpu->mem, pde_addr, pde);
    }
    if(!(pte & PTE_A)) {
        pte |= PTE_A;
        mem_write32(cpu->mem, pte_addr, pte);
    }
    // Set dirty bits for access writes
    if(access == ACCESS_WRITE && !(pte & PTE_D)) {
        pte |= PTE_D;
        mem_write32(cpu->mem, pte_addr, pte);
    }
    // Fill up the tlb entry
    e->valid = true;
    e->linear_page = linear & PAGE_MASK; 
    e->phys_page = pte & PTE_FRAME_MASK;
    e->user     = (combined & PTE_US) != 0;
    e->writable = (combined & PTE_RW) != 0;
    e->dirty    = (pte & PTE_D) != 0;
    e->global = false;
}
bool paging_enabled(const CPU *cpu) {
    return (cpu->cr[CREG_CR0] & CR0_PG);
}
u32 paging_translate(CPU *cpu, u32 linear, enum mem_access access, bool user_mode) {
    u32 page = linear & PAGE_MASK;
    u32 index = (linear >> PAGE_SHIFT) & (TLB_ENTRIES - 1);

    // TLB cache lookup
    TLBEntry *e = &cpu->tlb.entries[index];
    bool hit = e->valid && e->linear_page == page;

    // First write to a page cached as clean
    // walk again so the walk sets Dirty
    if(hit && access == ACCESS_WRITE && !e->dirty)
        hit = false;

    if(hit)
        cpu->tlb.hits++;
    else {
        cpu->tlb.misses++;
        tlb_fill(cpu, e, linear, access, user_mode);
    }

    // Check and return the physical address
    u32 bits = PTE_P;
    if(e->user)     bits |= PTE_US;
    if(e->writable) bits |= PTE_RW;

    if(!paging_access_allowed(cpu, bits, access, user_mode)) {
        e->valid = false;
        paging_fault(cpu, linear, true, access, user_mode);
    }

    return e->phys_page | PAGE_OFFSET(linear);
}
bool paging_translate_nofault(CPU *cpu, u32 linear, enum mem_access access, bool user_mode, u32 *phys_out) {
    if(!paging_enabled(cpu)) {
        *phys_out = linear;
        return true;
    }

    // Get the PDE address from the linear address and PTBR
    u32 pde_addr = (cpu->cr[CREG_CR3] & CR3_PDBR_MASK) + PDE_INDEX(linear) * 4;
    u32 pde = mem_read(cpu->mem, pde_addr, SIZE_DWORD);

    if(!(pde & PTE_P)) return false;
    
    // Get the PTE address from the pde and linear address
    u32 pte_addr = (pde & PTE_FRAME_MASK) + PTE_INDEX(linear) * 4;
    u32 pte = mem_read32(cpu->mem, pte_addr);

    if(!(pte & PTE_P)) return false;

    if(!paging_access_allowed(cpu, pde & pte, access, user_mode)) return false;

    *phys_out = (pte & PTE_FRAME_MASK) | PAGE_OFFSET(linear);
    return true;
}
void paging_on_cr0_write(CPU *cpu, u32 old_cr0, u32 new_cr0) {
    u32 changed = old_cr0 ^ new_cr0;
    if(changed & CR0_PG)
        tlb_flush_all(cpu);    
}
void paging_on_cr3_write(CPU *cpu, u32 new_cr3) {
    tlb_flush_all(cpu);
}
bool paging_access_allowed(const CPU *cpu, u32 combined_bits, enum mem_access access, bool user_mode) {
    bool present  = (combined_bits & PTE_P)  != 0;
    bool user_ok  = (combined_bits & PTE_US) != 0;
    bool writable = (combined_bits & PTE_RW) != 0;
    
    // Check present bit
    if(!present) return false;
    // supervisor, everything is readable and writable
    if(!user_mode) return true;

    // User mode checks
    if(!user_ok) return false;
    if(access == ACCESS_WRITE && !writable) return false;

    return true;
}
void tlb_test_write_tr6(CPU *cpu, u32 value) {
    O386_STUB_TODO(M5);
}
void tlb_test_write_tr7(CPU *cpu, u32 value) {
    O386_STUB_TODO(M5);
}
u32 tlb_test_read_tr6(CPU *cpu) {
    O386_STUB_TODO(M5);
    return 0;
}
u32 tlb_test_read_tr7(CPU *cpu) {
    O386_STUB_TODO(M5);
    return 0;
}
