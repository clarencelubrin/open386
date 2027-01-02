// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Memory Access *********************************************
 * @file memaccess.c
 * @details Logical, linear, and stack memory access
 * @author Lubrin, Clarence, U.
 */
#include "cpu/cpu.h"
#include "mem/memory.h"
#include "cpu/memaccess.h"

u32 cpu_fetch(CPU *cpu, u8 seg, u32 offset, u8 size) {
    u32 linear = cpu_logical_to_linear(cpu, seg, offset, size, ACCESS_EXEC);
    return cpu_linear_read(cpu, linear, size, cpu_is_user_mode(cpu), ACCESS_EXEC);
}
u32 cpu_read(CPU *cpu, u8 seg, u32 offset, u8 size) {
    u32 linear = cpu_logical_to_linear(cpu, seg, offset, size, ACCESS_READ);
    return cpu_linear_read(cpu, linear, size, cpu_is_user_mode(cpu), ACCESS_READ);
}
void cpu_write(CPU *cpu, u8 seg, u32 offset, u8 size, u32 value) {
    u32 linear = cpu_logical_to_linear(cpu, seg, offset, size, ACCESS_WRITE);
    cpu_linear_write(cpu, linear, size, value, cpu_is_user_mode(cpu));
}
u64 cpu_read64(CPU *cpu, u8 seg, u32 offset) {
    u32 linear = cpu_logical_to_linear(cpu, seg, offset, 8, ACCESS_READ);
    bool user = cpu_is_user_mode(cpu);
    
    // Read the raw bytes
    u8 bytes[8];
    cpu_linear_read_bytes(cpu, linear, bytes, 8, user);

    // Construct into a u64 value
    u64 value = 0;
    for(u8 i=0; i<8; i++) 
        value |= (u64) bytes[i] << (i * 8);

    return value;
}
void cpu_write64(CPU *cpu, u8 seg, u32 offset, u64 value) {
    u32 linear = cpu_logical_to_linear(cpu, seg, offset, 8, ACCESS_WRITE);
    bool user = cpu_is_user_mode(cpu);
    
    // Split into 8 bytes
    u8 bytes[8];
    for(u8 i=0; i<8; i++) 
        bytes[i] = (u8) (value >> (i * 8));

    // Write the split 8 bytes
    cpu_linear_write_bytes(cpu, linear, bytes, 8, user);
}
void cpu_read_bytes(CPU *cpu, u8 seg, u32 offset, void *dst, u32 len) {
    if(len == 0) return;
    cpu_check_access(cpu, seg, offset, len, ACCESS_READ);

    u32 linear = cpu->seg[seg].base + offset;
    cpu_linear_read_bytes(cpu, linear, dst, len, cpu_is_user_mode(cpu));
}
void cpu_write_bytes(CPU *cpu, u8 seg, u32 offset, const void *src, u32 len) {
    if(len == 0) return;
    cpu_check_access(cpu, seg, offset, len, ACCESS_WRITE);

    u32 linear = cpu->seg[seg].base + offset;
    cpu_linear_write_bytes(cpu, linear, src, len, cpu_is_user_mode(cpu));
}
void cpu_check_access(CPU *cpu, u8 seg, u32 offset, u32 len, enum mem_access access) {
    SegCache *sc = &cpu->seg[seg];
    cpu_check_segment_limit(cpu, sc, seg, offset, len, access);
    cpu_check_segment_type(cpu, sc, seg, access);
}
const u8 *cpu_code_window(CPU *cpu) {
    const SegCache *cs = &cpu->seg[SEG_CS];
    u32 eip = cpu->eip;
    // The window is only for the case where none of the checks of a byte by byte fetch can fail.
    // Every other case is left to those fetches, which raise the right fault at the right byte.
    if(!cs->valid || paging_enabled(cpu)) return NULL;
    // All 15 bytes inside the limit
    if(eip > cs->limit || cs->limit - eip < X86_MAX_INSN_LEN - 1) return NULL;
    // A data segment in CS: expand-down limits run the other way, and protected mode refuses to execute it
    if(cs->s && !(cs->type & DESC_TYPE_CODE) &&
       ((cs->type & DESC_TYPE_DATA_EXPAND_DOWN) || cpu_get_mode(cpu) == CPU_MODE_PROTECTED))
        return NULL;
    // And all of them in RAM: not in ROM, not in a device's window, not wrapping where A20 is off
    return mem_ram_ptr(cpu->mem, cs->base + eip, X86_MAX_INSN_LEN);
}
u8 cpu_fetch8(CPU *cpu) {
    u32 value = cpu_fetch(cpu, SEG_CS, cpu->eip, SIZE_BYTE);
    (cpu->eip) += SIZE_BYTE;
    return value;
}
u16 cpu_fetch16(CPU *cpu) {
    u32 value = cpu_fetch(cpu, SEG_CS, cpu->eip, SIZE_WORD);
    (cpu->eip) += SIZE_WORD;
    return value;
}
u32 cpu_fetch32(CPU *cpu) {
    u32 value = cpu_fetch(cpu, SEG_CS, cpu->eip, SIZE_DWORD);
    (cpu->eip) += SIZE_DWORD;
    return value;
}
/* Push to SS:(E)SP */
void cpu_push(CPU *cpu, u32 value, u8 size) {
    u32 mask = cpu_stack_mask(cpu);
    u32 new_sp = (cpu->gpr[REG_ESP] - size) & mask;             // decrement the ESP by size, mask by SS.B pointer width
    cpu_write(cpu, SEG_SS, new_sp, size, value);                // write to the new_sp stack
    cpu->gpr[REG_ESP] = (cpu->gpr[REG_ESP]  & ~mask) | new_sp;  // save the decremented ESP
}
/* Pop from SS:(E)SP */
u32 cpu_pop(CPU *cpu, u8 size) {
    u32 mask = cpu_stack_mask(cpu);
    u32 sp = cpu->gpr[REG_ESP] & mask;                          // get the current ESP, mask by SS.B pointer width
    u32 value = cpu_read(cpu, SEG_SS, sp, size);                // read from the new_sp stack
    cpu->gpr[REG_ESP] = (cpu->gpr[REG_ESP] & ~mask) | ((sp + size) & mask);   // save the incremented ESP
    return value;
}
u32 cpu_stack_peek(CPU *cpu, u32 byte_offset, u8 size) {
    u32 mask = cpu_stack_mask(cpu);
    u32 sp = cpu->gpr[REG_ESP] & mask;                                  // get the current ESP, mask by SS.B pointer width
    u32 value = cpu_read(cpu, SEG_SS, (sp+byte_offset) & mask, size);   // read from the new_sp stack
    return value;
}
/* Calculate the mask. Pointer width comes from SS.B.*/
u32 cpu_stack_mask(const CPU *cpu) {
    return cpu->seg[SEG_SS].db ? 0xFFFFFFFF : 0xFFFF;
}
void cpu_stack_adjust(CPU *cpu, s32 delta) {
    u32 mask = cpu_stack_mask(cpu);
    u32 sp = cpu->gpr[REG_ESP] & mask;                                  
    cpu->gpr[REG_ESP] = (cpu->gpr[REG_ESP] & ~mask) | ((sp + delta) & mask);
}
u32 cpu_logical_to_linear(CPU *cpu, u8 seg, u32 offset, u8 size, enum mem_access access) {
    SegCache *sc = &cpu->seg[seg];
    cpu_check_segment_limit(cpu, sc, seg, offset, size, access);
    cpu_check_segment_type(cpu, sc, seg, access);
    return sc->base + offset;
}
void cpu_check_segment_limit(CPU *cpu, const SegCache *sc, u8 seg, u32 offset, u32 len, enum mem_access access) { 
    // Check if the segment is valid
    if(!sc->valid) cpu_raise_exception(cpu, EXC_GP, 0); 
    u32 last = len - 1;
    // Expand-down, a data segment only (the same bit means conforming in a code segment)
    if(sc->s && !(sc->type & DESC_TYPE_CODE) && (sc->type & DESC_TYPE_DATA_EXPAND_DOWN)) {
        // Valid offsets run from limit + 1 up to 64K - 1 (B=0) or 4G - 1 (B=1)
        // The cached limit is already scaled by granularity
        u32 high_bound = (sc->db) ? 0xFFFFFFFF : 0xFFFF;
        if (offset <= sc->limit || offset > high_bound || last > high_bound - offset) {
            if(seg == SEG_SS)   cpu_raise_exception(cpu, EXC_SS, 0);
            else                cpu_raise_exception(cpu, EXC_GP, 0);
        }
    } 
    // Expand-up
    else {
        if (offset > sc->limit || last > sc->limit - offset) {
            if(seg == SEG_SS)   cpu_raise_exception(cpu, EXC_SS, 0);
            else                cpu_raise_exception(cpu, EXC_GP, 0);
        }
    }
}
void cpu_check_segment_type(CPU *cpu, const SegCache *sc, u8 seg, enum mem_access access) {
    // Exempt real mode and V86 mode from protection
    if(cpu_get_mode(cpu) != CPU_MODE_PROTECTED) return;
    // Check if the segment is valid
    if(!sc->valid) cpu_raise_exception(cpu, EXC_GP, 0); 
    // System segment
    if(!sc->s) return;
    // Executable segment
    if(sc->type & DESC_TYPE_CODE) {
        switch(access) {
            case ACCESS_READ:
                if((sc->type & DESC_TYPE_CODE_READABLE) == 0)
                    cpu_raise_exception(cpu, EXC_GP, 0); 
                break;
            case ACCESS_WRITE:
                cpu_raise_exception(cpu, EXC_GP, 0); 
                break;
            case ACCESS_EXEC:   
                break;
        }
    }
    // Data segment
    else {
        switch(access) {
            case ACCESS_READ:   
                break;
            case ACCESS_WRITE:
                if((sc->type & DESC_TYPE_DATA_WRITABLE) == 0)
                    cpu_raise_exception(cpu, EXC_GP, 0); 
                break;
            case ACCESS_EXEC:   
                cpu_raise_exception(cpu, EXC_GP, 0); 
                break;
        }
    }
}
u32 cpu_linear_read(CPU *cpu, u32 linear, u8 size, bool user_mode, enum mem_access access) {
    if(!paging_enabled(cpu))
        return mem_read(cpu->mem, linear, size);

    u32 first = PAGE_SIZE - PAGE_OFFSET(linear);    // bytes left in this page
    if(size <= first)
        return mem_read(cpu->mem, paging_translate(cpu, linear, access, user_mode), size);

    // Handle reads that cross a page
    // Each page is translated in its own and assembled byte by byte.
    // Second translate uses the first address of the next page. CR2 names the page that actually faulted
    u32 phys_lo = paging_translate(cpu, linear, access, user_mode);
    u32 phys_hi = paging_translate(cpu, linear + first, access, user_mode);

    u32 value = 0;
    for(u8 i=0; i<size; i++) {
        u32 p = (i < first) ? phys_lo + i : phys_hi + (i - first);
        value |= (u32) mem_read8(cpu->mem, p) << (8 * i);
    }

    return value;
}
void cpu_linear_write(CPU *cpu, u32 linear, u8 size, u32 value, bool user_mode) {
    if(!paging_enabled(cpu)) {
        mem_write(cpu->mem, linear, size, value);
        return;
    }
    u32 first = PAGE_SIZE - PAGE_OFFSET(linear);    // bytes left in this page
    if(size <= first) {
        mem_write(cpu->mem, paging_translate(cpu, linear, ACCESS_WRITE, user_mode), size, value);
        return;
    }
    // Handle write that cross a page
    // If second page faults, memory is unchanged and instruction can restart
    // but first page access and dirty bits are already set in this case.
    u32 phys_lo = paging_translate(cpu, linear, ACCESS_WRITE, user_mode);
    u32 phys_hi = paging_translate(cpu, linear + first, ACCESS_WRITE, user_mode);

    
    for(u8 i=0; i<size; i++) {
        u32 p = (i < first) ? phys_lo + i : phys_hi + (i - first);
        mem_write8(cpu->mem, p, (u8)(value >> (8 * i)));
    }
}
/* Copy len bytes between guest memory and a host buffer, src is set for a write and dst for a read */
static void cpu_linear_access_bytes(CPU *cpu, u32 linear, const void *src, void *dst, u32 len, bool user_mode, enum mem_access access) {
    // Every page must allow the access before anything is copied
    // Translate page per chunk
    if(paging_enabled(cpu)) {
        for(u32 done=0; done<len; ) {
            u32 chunk = MIN(len - done, PAGE_SIZE - PAGE_OFFSET(linear + done));
            paging_translate(cpu, linear + done, access, user_mode);
            done += chunk;
        }
    }
    // Copy page by page
    for(u32 done=0; done<len; ) {
        u32 chunk = MIN(len - done, PAGE_SIZE - PAGE_OFFSET(linear + done));
        u32 phys  = paging_enabled(cpu) ? 
                        paging_translate(cpu, linear + done, access, user_mode) : 
                        linear + done;
        if(access == ACCESS_WRITE)
            mem_write_block(cpu->mem, phys, (const u8 *) src + done, chunk);
        else
            mem_read_block(cpu->mem, phys, (u8 *) dst + done, chunk);
        done += chunk;
    }
}
void cpu_linear_read_bytes(CPU *cpu, u32 linear, void *dst, u32 len, bool user_mode) {
    cpu_linear_access_bytes(cpu, linear, NULL, dst, len, user_mode, ACCESS_READ);
}
void cpu_linear_write_bytes(CPU *cpu, u32 linear, const void *src, u32 len, bool user_mode) {
    cpu_linear_access_bytes(cpu, linear, src, NULL, len, user_mode, ACCESS_WRITE);
}
u32 cpu_sys_read(CPU *cpu, u32 linear, u8 size) {
    return cpu_linear_read(cpu, linear, size, false, ACCESS_READ);
}
void cpu_sys_write(CPU *cpu, u32 linear, u8 size, u32 value) {
    cpu_linear_write(cpu, linear, size, value, false);
}
void cpu_push_sys(CPU *cpu, u32 value, u8 size) {
    u32 mask = cpu_stack_mask(cpu);
    u32 sp = cpu_get_reg(cpu, REG_ESP, SIZE_DWORD);
    // Calculate the new sp
    u32 new_sp = (sp - size) & mask;
    // Push the value then set the new sp register
    u32 linear = cpu_logical_to_linear(cpu, SEG_SS, new_sp, size, ACCESS_WRITE);
    cpu_sys_write(cpu, linear, size, value);
    cpu_set_reg(cpu, REG_ESP, SIZE_DWORD, (sp & ~mask) | new_sp);
}
