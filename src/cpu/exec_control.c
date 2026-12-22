// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************** Control Transfer ********************************************
 * @file ops_ctrl.c
 * @author Lubrin, Clarence, U.
 * @details Implements control-transfer operation extension points.
 * 
 * Near form
 * - JMP, CALL, and RET transfer within the current code segment
 * - Subjected only to limit checking, no restricted control transfer check
 * 
 * Far form
 * - JMP and CALL refer to other segments. There are two ways JMP or CALL can refer to another segment:
 *      (a) The operand selects the descriptor of another executable segment
 *      (b) The operand selects the call gate descriptor.
 * - Require privilege checking. Two different privilege levels enter into a privilege check for a control transfer that does not use a call gate:
 *      -> CPL and DPL of the descriptor of the target segment
 * - The processor permits a JMP or CALL directly to another segment only if one of the following is satisfied:
 *      (1) DPL of the target is equal to CPL, or
 *      (2) The conforming bit of the target code-segment descriptor is set,
 *          and the DPL of the target is less than or equal to CPL
 * 
 * Conforming Segment
 * - Executable segment whose descriptor has the conforming bit set.
 * - The conforming-bit mechanism permits sharing procedures that may be called from various privilege levels but
 *   should execute at the privilege level of the calling procedure.
 * - When control is transferred to a conforming segment, CPL does not change.
 * 
 * Non-conforming Segment
 * - Control can be transferred without a gate only to executable segments at the same level of privilege
 * 
 * Call Gate
 * - Call gate descriptor reside in the GDT or LDT
 * - Has two primary functions:
 *      (1) To define an entry point of a procedure
 *      (2) To specify the privilege level of the entry point
 * - If destination selector refers to a gate selector -> operation of instruction is expanded as determined by the contents of the call gate
 * - Four different privilege levels are sed to check the validity of a control transfer via gate call:
 *      (1) CPL (current privilege level)   (2) RPL (requestor privilege level) of te selector used to specify the call gate
 *      (3) DPL of the gate selector        (4) DPL of the descriptor of the target executable segment
 * 
 * - Selector and offset field of gate form a pointer to the entry point of a procedure
 * - In far pointer operand, selector part of the pointer selects a gate, offset is not used
 * 
 * - Only CALL instructions can use gates to transfer to smaller privilege levels
 * - JMP instructions only transfer to an executable segment with same privilege level, or to a conforming segment
 * 
 * For JMP instruction to a nonconforming segment (Call Gate)
 *      (1) MAX (CPL, RPL) <= gate DPL
 *      (2) target segment DPL = CPL
 * For CALL instruction or JMP instruction to conforming segment
 *      (1) MAX (CPL, RPL) <= gate DPL
 *      (2) target segment DPL <= CPL
 * 
 * Format of Call Gate
 * 31               23              15               7               0
 * [            OFFSET              |P|DPL |  TYPE   |000|   DWORD   ]
 * [                                | |    |0|1|1|0|0|   |   COUNT   ]
 *              31...16
 * [           SELECTOR             |             OFFSET             ]
 *               15..0                           15..0
 */
#include "cpu/cpu.h"
#include "cpu/exec.h"
#include "cpu/memaccess.h"
#include "cpu/protection.h"

/* Shift double operation */
typedef enum {
    OPC_CALL_REL,
    OPC_CALL_RM
} CallOp;

static void near_branch(CPU *cpu, X86Insn *insn, u32 target) {
    target = cpu_check_target(cpu, insn->opsize, target, cpu->seg[SEG_CS].limit);
    cpu->eip = target;
}
static void call_relative(CPU *cpu, X86Insn *insn, u8 call_op) {
    u32 target = (call_op == OPC_CALL_REL) ?                        // read target address
                    cpu->eip + insn->ops[0].imm :                   // relative address
                    exec_read_operand(cpu, insn, &insn->ops[0]);    // from operand
    target = cpu_check_target(cpu, insn->opsize, target, cpu->seg[SEG_CS].limit);
    cpu_push(cpu, cpu->eip, insn->opsize);      // push return address
    cpu->eip = target;                          // jump to the target address
}
static void read_far_pointer(CPU *cpu, X86Insn *insn, u32 *sel, u32 *off){
    if(insn->ops[0].kind == OPK_FAR_PTR) {
        *off = insn->ops[0].imm;
        *sel = insn->ops[0].far_sel;
    } else {
        *off = cpu_read(cpu, insn->ops[0].seg, insn->ops[0].ea, insn->opsize);
        *sel = cpu_read(cpu, insn->ops[0].seg, insn->ops[0].ea + insn->opsize, SIZE_WORD);
    }
}
void op_jmp_rel(CPU *cpu, X86Insn *insn) {
    near_branch(cpu, insn, cpu->eip + insn->ops[0].imm);
}
void op_jmp_rm(CPU *cpu, X86Insn *insn) {
    u32 addr = exec_read_operand(cpu, insn, &insn->ops[0]);
    near_branch(cpu, insn, addr);
}
void op_jmp_far(CPU *cpu, X86Insn *insn) {
    // Read the far pointer and get the selector and offset
    u32 sel = 0, off = 0;
    read_far_pointer(cpu, insn, &sel, &off);
    // Jump according to the cpu mode
    switch(cpu_get_mode(cpu)){
        case CPU_MODE_REAL: {
            off = cpu_check_target(cpu, insn->opsize, off, cpu->seg[SEG_CS].limit);
            // Load the segment selector and eip as offset
            segment_load_real_mode(cpu, SEG_CS, sel);
            cpu->eip = off;
            break;
        }
        case CPU_MODE_PROTECTED:
            // Protected rules
            prot_far_jump(cpu, sel, off, insn->opsize);
            break;
        case CPU_MODE_V8086:
            // V86 rules
            O386_STUB_TODO(M5);
            break;
        default:
            LOG(LOG_ERROR, LOGC_CPU, "op_jmp_far cpu mode unknown, currently set to %d", cpu_get_mode(cpu));
            break;
    }
}
void op_jcc(CPU *cpu, X86Insn *insn) {
    u32 count = 0;
    bool taken = false;
    if(!insn->two_byte && insn->opcode == 0xE3) { // JCXZ / JECXZ
        count = cpu_get_reg(cpu, REG_ECX, insn->addrsize);
        taken = (count == 0);
    } else {
        taken = cpu_test_condition(cpu, insn->opcode & 0xF);
    }
    if(taken) near_branch(cpu, insn, cpu->eip + insn->ops[0].imm);
}
void op_call_rel(CPU *cpu, X86Insn *insn) {
    call_relative(cpu, insn, OPC_CALL_REL);
}
void op_call_rm(CPU *cpu, X86Insn *insn) {
    call_relative(cpu, insn, OPC_CALL_RM);
}
void op_call_far(CPU *cpu, X86Insn *insn) {
    u32 sel = 0, off = 0;
    switch(cpu_get_mode(cpu)){
        case CPU_MODE_REAL: {
            read_far_pointer(cpu, insn, &sel, &off);        // read selector and offset
            off = cpu_check_target(cpu, insn->opsize, off, cpu->seg[SEG_CS].limit);
            // Push CS first, 32-bit opsize pushes a dword
            cpu_push(cpu, cpu->seg[SEG_CS].selector, insn->opsize);
            // Then push the return offset
            cpu_push(cpu, cpu->eip, insn->opsize);
            // Load CS and set EIP
            segment_load_real_mode(cpu, SEG_CS, sel);
            cpu->eip = off;
            break;
        }
        case CPU_MODE_PROTECTED:
            // Protected rules
            read_far_pointer(cpu, insn, &sel, &off);        // read selector and offset
            prot_far_call(cpu, sel, off, insn->opsize);
            break;
        case CPU_MODE_V8086:
            // V86 rules
            O386_STUB_TODO(M5);
            break;
        default:
            LOG(LOG_ERROR, LOGC_CPU, "op_call_far cpu mode unknown, currently set to %d", cpu_get_mode(cpu));
            break;
    }
}
void op_ret_near(CPU *cpu, X86Insn *insn) {
    u32 ip = cpu_stack_peek(cpu, 0, insn->opsize);  // get saved IP in the stack
    ip = cpu_check_target(cpu, insn->opsize, ip, cpu->seg[SEG_CS].limit);
    // pop + imm16 release, then restore the eip from the stack
    cpu_stack_adjust(cpu, insn->opsize + (insn->op_count ? insn->ops[0].imm : 0));
    cpu->eip = ip;
}
void op_ret_far(CPU *cpu, X86Insn *insn) {
    switch(cpu_get_mode(cpu)){
        case CPU_MODE_REAL: {
            u32 ip = cpu_stack_peek(cpu, 0, insn->opsize);  // get saved IP in the stack
            u32 cs = cpu_stack_peek(cpu, insn->opsize, insn->opsize) & 0xFFFF;
            ip = cpu_check_target(cpu, insn->opsize, ip, cpu->seg[SEG_CS].limit);
            // pop + imm16 release, then restore the eip from the stack
            cpu_stack_adjust(cpu, 2*insn->opsize + (insn->op_count ? insn->ops[0].imm : 0));
            // Load CS and set EIP
            segment_load_real_mode(cpu, SEG_CS, cs);
            cpu->eip = ip;
            break;
        }
        case CPU_MODE_PROTECTED:
            // Protected rules
            prot_far_return(cpu, insn->op_count ? insn->ops[0].imm : 0, insn->opsize);
            break;
        case CPU_MODE_V8086:
            // V86 rules
            O386_STUB_TODO(M5);
            break;
        default:
            LOG(LOG_ERROR, LOGC_CPU, "op_ret_far cpu mode unknown, currently set to %d", cpu_get_mode(cpu));
            break;
    }
}
void op_loop(CPU *cpu, X86Insn *insn) {
    u32 count = cpu_get_reg(cpu, REG_ECX, insn->addrsize) - 1;       // decrement first, then test
    cpu_set_reg(cpu, REG_ECX, insn->addrsize, count);               // save decremented ECX
    bool taken = (count != 0);                                      // check if ECX is 0
    if(insn->opcode == 0xE1) taken = taken && flags_get(cpu, EFLAGS_ZF);
    if(insn->opcode == 0xE0) taken = taken && !flags_get(cpu, EFLAGS_ZF);
    if(taken) near_branch(cpu, insn, cpu->eip + insn->ops[0].imm);  // loop back when ECX != 0
}
void op_int_n(CPU *cpu, X86Insn *insn) {
    cpu_request_event(cpu, insn->imm & 0xFF, EVENT_SOFTWARE_INT, false, 0);
}
void op_int3(CPU *cpu, X86Insn *insn) {
    cpu_request_event(cpu, 3, EVENT_INT3, false, 0);
}
void op_into(CPU *cpu, X86Insn *insn) {
    if(flags_get(cpu, EFLAGS_OF))
        cpu_request_event(cpu, 4, EVENT_INTO, false, 0);
}
void op_iret(CPU *cpu, X86Insn *insn) {
    cpu_iret(cpu, insn->opsize);
}
void op_bound(CPU *cpu, X86Insn *insn) {
    // Read lower/upper bounds from memory, index from register (needs operand decoding)
    u32 a = exec_read_operand(cpu, insn, &insn->ops[0]);
    u32 lower = cpu_read(cpu, insn->ops[1].seg, insn->ops[1].ea, insn->opsize);
    u32 upper = cpu_read(cpu, insn->ops[1].seg, insn->ops[1].ea + insn->opsize, insn->opsize);

    s32 idx = (s32) exec_sign_extend(a, insn->ops[0].size, SIZE_DWORD);
    s32 lower_se = (s32) exec_sign_extend(lower, insn->opsize, SIZE_DWORD);
    s32 upper_se = (s32) exec_sign_extend(upper, insn->opsize, SIZE_DWORD);

    if(idx < lower_se || idx > upper_se)
        cpu_raise_exception(cpu, EXC_BR, 0);    // faults, EIP rewinds to BOUNDS
}
