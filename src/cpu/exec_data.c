// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Data Movement Operations *********************************************
 * @file exec_data.c
 * @author Lubrin, Clarence, U.
 * @details Data movement handlers.
 */
#include "cpu/cpu.h"
#include "cpu/exec.h"
#include "cpu/memaccess.h"

void op_mov(CPU *cpu, X86Insn *insn) {
    u32 v = exec_read_operand(cpu, insn, &insn->ops[1]);    // get value from source
    exec_write_operand(cpu, insn, &insn->ops[0], v);        // write to dest
}
void op_mov_sreg(CPU *cpu, X86Insn *insn) {
    if(insn->opcode == 0x8C) {  // MOV r/m16, sreg
        op_mov(cpu, insn);
        return;
    }
    // If destination is segment register, then data from a descriptor is loaded to register
    // The data for register is obtained from descriptor table entry for selector given
    // Null selector (0000-0003) can be loaded into DS and ES register without raising exc.
    // But use of DS or ES causes #GP(0), and no memory references occur.
    // MOV to SS inhibits all interrupts until after the execution fo the next instruction
    // (which is presumable MOV to eSP)
    
    u8 seg = insn->ops[0].reg;
    SegCache *s = &cpu->seg[seg];
    u32 selector = exec_read_operand(cpu, insn, &insn->ops[1]);
    switch(cpu_current_mode(cpu)){
        case CPU_MODE_REAL: {
            // Write to segment register
            // Mask the selector to 16-bit value
            if (seg == SEG_CS || seg > SEG_GS) cpu_raise_exception(cpu, EXC_UD, 0);
            segment_load_real_mode(cpu, seg, selector & 0xFFFF);
            if (seg == SEG_SS) cpu->inhibit_interrupts = 1; // set after the load succeeds
            break;
        }
        case CPU_MODE_PROTECTED: {
            O386_STUB_TODO(M2);
            u8 cpl = cpu_get_cpl(cpu);
            // If SS is loaded
            if(seg == SEG_SS) {
                if(selector <= 0x3      ||
                   selector >= s->limit ||
                   SEL_RPL(selector) != cpl  ||
                   DESC_ACCESS_TYPE(s->type) == 0 ||
                   s->dpl != cpl)             cpu_raise_exception(cpu, EXC_GP, selector);
                if(!s->present)                    cpu_raise_exception(cpu, EXC_SS, selector);
                // Load SS with selector, then load SS with descriptor
                s->selector = selector;
                // TODO: load SS with descriptor
            } if(seg == SEG_DS || seg == SEG_ES || seg == SEG_FS || seg == SEG_GS) {
                if(selector <= 0x3) {   // if loaded with non-null selector
                    // Selector must be within descriptor table limits
                    // AR must indicate readable code segment
                    if (selector >= s->limit || DESC_ACCESS_TYPE(s->type) == 0)
                        cpu_raise_exception(cpu, EXC_GP, selector);
                
                    // If data or non-conforming code segment
                    // then it must be both RPL and CPL <= DPL in AR byte

                    // Segment must be marked present
                    if(!s->present) cpu_raise_exception(cpu, EXC_NP, selector);

                    // Load segment with selector
                    // Load segment with descriptor
                } else {
                    // Load segment with selector
                    // Clear descriptor valid bit
                }
            }
            break;
        }
        case CPU_MODE_V8086:
            // V86 rules
            O386_STUB_TODO(M5);
            break;
        default:
            LOG(LOG_ERROR, LOGC_CPU, "op_mov_sreg cpu mode unknown, currently set to %d", cpu_current_mode(cpu));
            break;
    }
}
void op_mov_moffs(CPU *cpu, X86Insn *insn) {
    op_mov(cpu, insn);
}
void op_xchg(CPU *cpu, X86Insn *insn) {
    u32 a = exec_read_operand(cpu, insn, &insn->ops[0]);
    u32 b = exec_read_operand(cpu, insn, &insn->ops[1]);
    exec_write_operand(cpu, insn, &insn->ops[0], b);
    exec_write_operand(cpu, insn, &insn->ops[1], a);
}
void op_push(CPU *cpu, X86Insn *insn) {
    u32 v = exec_read_operand(cpu, insn, &insn->ops[0]);
    cpu_push(cpu, v, insn->opsize);
}
void op_push_imm(CPU *cpu, X86Insn *insn) {
    op_push(cpu, insn);
}
void op_push_sreg(CPU *cpu, X86Insn *insn) {
    op_push(cpu, insn);
}
void op_pop(CPU *cpu, X86Insn *insn) {
    u32 v = cpu_pop(cpu, insn->opsize);
    exec_write_operand(cpu, insn, &insn->ops[0], v);
}
void op_pop_sreg(CPU *cpu, X86Insn *insn) {
    u8 seg = insn->ops[0].reg;
    u32 v = cpu_pop(cpu, insn->opsize);
    // Load segment by mode
    switch(cpu_current_mode(cpu)){
        case CPU_MODE_REAL: {
            segment_load_real_mode(cpu, seg, v & 0xFFFF);
            break;
        }
        case CPU_MODE_PROTECTED:
            // Protected rules
            O386_STUB_TODO(M2);
            break;
        case CPU_MODE_V8086:
            // V86 rules
            O386_STUB_TODO(M5);
            break;
        default:
            LOG(LOG_ERROR, LOGC_CPU, "op_pop_sreg cpu mode unknown, currently set to %d", cpu_current_mode(cpu));
            break;
    }
    if (seg == SEG_SS) cpu->inhibit_interrupts = 1; // set after the load succeeds
    // For POP SS, add ESP to the rollback listusing cur.start_esp
}
void op_pusha(CPU *cpu, X86Insn *insn) {
    u32 esp = cpu_get_reg(cpu, REG_ESP, insn->opsize);  // temp for esp
    cpu_push(cpu, cpu_get_reg(cpu, REG_EAX, insn->opsize), insn->opsize);
    cpu_push(cpu, cpu_get_reg(cpu, REG_ECX, insn->opsize), insn->opsize);
    cpu_push(cpu, cpu_get_reg(cpu, REG_EDX, insn->opsize), insn->opsize);
    cpu_push(cpu, cpu_get_reg(cpu, REG_EBX, insn->opsize), insn->opsize);
    cpu_push(cpu, esp, insn->opsize);
    cpu_push(cpu, cpu_get_reg(cpu, REG_EBP, insn->opsize), insn->opsize);
    cpu_push(cpu, cpu_get_reg(cpu, REG_ESI, insn->opsize), insn->opsize);
    cpu_push(cpu, cpu_get_reg(cpu, REG_EDI, insn->opsize), insn->opsize);
}
void op_popa(CPU *cpu, X86Insn *insn) {
    cpu_set_reg(cpu, REG_EDI, insn->opsize, cpu_pop(cpu, insn->opsize)); // DI
    cpu_set_reg(cpu, REG_ESI, insn->opsize, cpu_pop(cpu, insn->opsize)); // SI
    cpu_set_reg(cpu, REG_EBP, insn->opsize, cpu_pop(cpu, insn->opsize)); // BP
    cpu_pop(cpu, insn->opsize); // skip saved SP
    cpu_set_reg(cpu, REG_EBX, insn->opsize, cpu_pop(cpu, insn->opsize)); // BX
    cpu_set_reg(cpu, REG_EDX, insn->opsize, cpu_pop(cpu, insn->opsize)); // DX
    cpu_set_reg(cpu, REG_ECX, insn->opsize, cpu_pop(cpu, insn->opsize)); // CX
    cpu_set_reg(cpu, REG_EAX, insn->opsize, cpu_pop(cpu, insn->opsize)); // AX
}
void op_movsx(CPU *cpu, X86Insn *insn) {
    u32 v = exec_read_operand(cpu, insn, &insn->ops[1]);
    u32 sign_ext_v = exec_sign_extend(v, insn->ops[1].size, insn->ops[0].size);
    exec_write_operand(cpu, insn, &insn->ops[0], sign_ext_v);
}
void op_movzx(CPU *cpu, X86Insn *insn) {
    u32 v = exec_read_operand(cpu, insn, &insn->ops[1]);
    exec_write_operand(cpu, insn, &insn->ops[0], v);
}
/* Convert byte to word / Convert word to doubleword */
void op_cbw_cwde(CPU *cpu, X86Insn *insn) {
    // for opsize word, AX = sign-extend(AL)
    // while for dword, EAX = sign-extend(AX)
    u8 src_size = (insn->opsize == SIZE_WORD) ? SIZE_BYTE : SIZE_WORD;
    u8 dest_size = insn->opsize;
    u32 reg = cpu_get_reg(cpu, REG_EAX, src_size);
    u32 ext = exec_sign_extend(reg, src_size, dest_size);
    cpu_set_reg(cpu, REG_EAX, dest_size, ext);
}
/* Convert word to doubleword / Convert doubleword to quadword */
void op_cwd_cdq(CPU *cpu, X86Insn *insn) {
    // for opsize word, DX = 0xFFFF if AX is negative, else 0
    // while for dword, EDX = 0xFFFFFFFF if EAX is negative, else 0
    u8 size = insn->opsize;
    u32 a = cpu_get_reg(cpu, REG_EAX, size);
    u32 sign = 1u << (size*8 - 1);
    cpu_set_reg(cpu, REG_EDX, size, (a & sign) ? exec_size_mask(size) : 0);
}
void op_lea(CPU *cpu, X86Insn *insn) {
    exec_write_operand(cpu, insn, &insn->ops[0], insn->ops[1].ea);
}
/* Table look-up translation */
void op_xlat(CPU *cpu, X86Insn *insn) {
    // Changes AL register from the table index to the table entry
    // AL shoulc be unsigned index into a table addressed by DS:BX or DS:EBX
    u32 base = cpu_get_reg(cpu, REG_EBX, insn->addrsize);
    u32 offset = (base + cpu_get_reg(cpu, REG_AL, SIZE_BYTE)) & exec_size_mask(insn->addrsize);
    // Allows for the possibility of a segment override
    u32 seg = (insn->seg_override != SEG_NONE) ? insn->seg_override : SEG_DS;
    // Get the value from the DS:BX or DS:EBX to AL register
    u32 al = cpu_read(cpu, seg, offset, SIZE_BYTE);
    cpu_set_reg(cpu, REG_AL, SIZE_BYTE, al);
}
