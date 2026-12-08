/********************************************* Decoder Tests *********************************************
 * @file test_decode.c
 * @author Lubrin, Clarence, U.
 * @details Decoder tests: ModR/M and SIB addressing forms, prefixes, and the 15-byte limit.
 */
#include "test.h"
#include "cpu/cpu.h"
#include "cpu/exec.h"
#include "cpu_fixture.h"

#define MAKE_INSN(entry_ptr, op_size, addr_size) (X86Insn) {    \
    .entry = (entry_ptr),       \
    .opsize = (op_size),        \
    .addrsize = (addr_size),    \
    .seg_override = SEG_NONE    \
}

static void load_code(CPU *cpu, u32 eip, u32 *bytes, u8 n) {
    cpu->eip = eip;
    for(u8 i=0; i<n; i++)
        mem_write8(cpu->mem, eip+i, bytes[i]);
}
static void decode_operands_wrapper(CPU *cpu, void *args) {
    decode_operands(cpu, (X86Insn *) args);
}
static void decode_instruction_wrapper(CPU *cpu, void *args) {
    decode_instruction(cpu, (X86Insn *) args);
}
static void set_distinct_regs(CPU *cpu, u32 eax, u32 ecx, u32 edx, u32 ebx, u32 esp, u32 ebp, u32 esi, u32 edi) {
    cpu->gpr[REG_EAX] = eax;
    cpu->gpr[REG_ECX] = ecx;
    cpu->gpr[REG_EDX] = edx;
    cpu->gpr[REG_EBX] = ebx;
    cpu->gpr[REG_ESP] = esp;
    cpu->gpr[REG_EBP] = ebp;
    cpu->gpr[REG_ESI] = esi;
    cpu->gpr[REG_EDI] = edi;
}

TEST_CASE(modrm_16bit_forms_match_table_17_2) {
    fixture_init(MEM_EXTENDED_BASE);
    set_distinct_regs(&cpu, 0x1000, 0x2000, 0x3000, 0x4000, 0x5000, 0x6000, 0x7000, 0x8000);

    X86Insn insn = MAKE_INSN(NULL, SIZE_WORD, SIZE_WORD);
    insn.sib.present = false;
    insn.modrm.present = true;

    insn.modrm.mod = 0; insn.modrm.rm = 0; insn.disp = 0;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0xB000);
    insn.modrm.mod = 0; insn.modrm.rm = 1; insn.disp = 0;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0xC000);
    insn.modrm.mod = 0; insn.modrm.rm = 2; insn.disp = 0;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0xD000);
    insn.modrm.mod = 0; insn.modrm.rm = 3; insn.disp = 0;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0xE000);
    insn.modrm.mod = 0; insn.modrm.rm = 4; insn.disp = 0;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0x7000);
    insn.modrm.mod = 0; insn.modrm.rm = 5; insn.disp = 0;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0x8000);
    insn.modrm.mod = 0; insn.modrm.rm = 6; insn.disp = 0x1234;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0x1234);
    insn.modrm.mod = 0; insn.modrm.rm = 7; insn.disp = 0;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0x4000);
    insn.modrm.mod = 1; insn.modrm.rm = 6; insn.disp = -2;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0x5FFE);
    insn.modrm.mod = 2; insn.modrm.rm = 1; insn.disp = 0x8000;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0x4000);
    fixture_destroy();
}
TEST_CASE(modrm_32bit_forms_match_table_17_3) {
    fixture_init(MEM_EXTENDED_BASE);
    set_distinct_regs(&cpu, 0x1000, 0x2000, 0x3000, 0x4000, 0x5000, 0x6000, 0x7000, 0x8000);

    X86Insn insn = MAKE_INSN(NULL, SIZE_DWORD, SIZE_DWORD);
    insn.sib.present = false;
    insn.modrm.present = true;

    insn.modrm.mod = 0; insn.modrm.rm = 0; insn.disp = 0;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0x1000);
    insn.modrm.mod = 0; insn.modrm.rm = 1; insn.disp = 0;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0x2000);
    insn.modrm.mod = 0; insn.modrm.rm = 3; insn.disp = 0;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0x4000);
    insn.modrm.mod = 0; insn.modrm.rm = 5; insn.disp = 0x12345678;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0x12345678);
    insn.modrm.mod = 0; insn.modrm.rm = 6; insn.disp = 0;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0x7000);
    insn.modrm.mod = 0; insn.modrm.rm = 7; insn.disp = 0;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0x8000);
    insn.modrm.mod = 1; insn.modrm.rm = 5; insn.disp = 8;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0x6008);
    insn.modrm.mod = 1; insn.modrm.rm = 3; insn.disp = -4;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0x3FFC);
    insn.modrm.mod = 2; insn.modrm.rm = 2; insn.disp = 0x100;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0x3100);
    insn.modrm.mod = 2; insn.modrm.rm = 5; insn.disp = -16;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0x5FF0);
    fixture_destroy();
}
TEST_CASE(sib_forms_match_table_17_4) {
    fixture_init(MEM_EXTENDED_BASE);
    set_distinct_regs(&cpu, 0x1000, 0x2000, 0x3000, 0x4000, 0x5000, 0x6000, 0x7000, 0x8000);

    X86Insn insn = MAKE_INSN(NULL, SIZE_DWORD, SIZE_DWORD);
    insn.modrm.rm = 4;
    insn.sib.present = true;
    insn.modrm.present = true;
    
    insn.modrm.mod = 0; insn.sib.scale = 0; insn.sib.index = 6; insn.sib.base = 3; insn.disp = 0;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0xB000);
    insn.modrm.mod = 0; insn.sib.scale = 1; insn.sib.index = 6; insn.sib.base = 3; insn.disp = 0;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0x12000);
    insn.modrm.mod = 0; insn.sib.scale = 2; insn.sib.index = 6; insn.sib.base = 3; insn.disp = 0;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0x20000);
    insn.modrm.mod = 0; insn.sib.scale = 3; insn.sib.index = 6; insn.sib.base = 3; insn.disp = 0;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0x3C000);
    insn.modrm.mod = 0; insn.sib.scale = 0; insn.sib.index = 4; insn.sib.base = 4; insn.disp = 0;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0x5000);
    insn.modrm.mod = 0; insn.sib.scale = 0; insn.sib.index = 4; insn.sib.base = 5; insn.disp = 0x12345678;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0x12345678);
    insn.modrm.mod = 1; insn.sib.scale = 0; insn.sib.index = 4; insn.sib.base = 4; insn.disp = 8;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0x5008);
    insn.modrm.mod = 1; insn.sib.scale = 1; insn.sib.index = 1; insn.sib.base = 5; insn.disp = 0x10;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0xA010);
    insn.modrm.mod = 0; insn.sib.scale = 2; insn.sib.index = 1; insn.sib.base = 5; insn.disp = 0x100;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0x8100);
    insn.modrm.mod = 2; insn.sib.scale = 1; insn.sib.index = 7; insn.sib.base = 0; insn.disp = 0x1000;
    TEST_ASSERT_EQ_U32(decode_effective_address(&cpu, &insn), 0x12000);
    fixture_destroy();
}
TEST_CASE(operands_modrm_register_forms) {
    fixture_init(MEM_EXTENDED_BASE);
    OpcodeEntry e = {.operands = {OPS_Ev, OPS_Gv, OPS_NONE}};
    X86Insn insn = MAKE_INSN(&e, SIZE_WORD, SIZE_WORD);

    insn.modrm.mod = 3; insn.modrm.rm = 6; insn.modrm.reg = 1;
    decode_operands(&cpu, &insn);
    TEST_ASSERT_EQ_U32(insn.ops[0].kind, OPK_REG);
    TEST_ASSERT_EQ_U32(insn.ops[0].reg, 6);
    TEST_ASSERT_EQ_U32(insn.ops[0].size, 2);
    TEST_ASSERT_EQ_U32(insn.ops[1].kind, OPK_REG);
    TEST_ASSERT_EQ_U32(insn.ops[1].reg, 1);
    TEST_ASSERT_EQ_U32(insn.ops[1].size, 2);
    TEST_ASSERT_EQ_U32(insn.op_count, 2);
    TEST_ASSERT_EQ_U32(insn.len, 0);

    e = (OpcodeEntry) {.operands = {OPS_Eb, OPS_Gb, OPS_NONE}};
    
    insn.modrm.mod = 3; insn.modrm.rm = 4; insn.modrm.reg = 7;
    decode_operands(&cpu, &insn);
    TEST_ASSERT_EQ_U32(insn.ops[0].kind, OPK_REG8);
    TEST_ASSERT_EQ_U32(insn.ops[0].reg, 4);
    TEST_ASSERT_EQ_U32(insn.ops[0].size, 1);
    TEST_ASSERT_EQ_U32(insn.ops[1].kind, OPK_REG8);
    TEST_ASSERT_EQ_U32(insn.ops[1].reg, 7);
    TEST_ASSERT_EQ_U32(insn.ops[1].size, 1);
    TEST_ASSERT_EQ_U32(insn.op_count, 2);
    TEST_ASSERT_EQ_U32(insn.len, 0);

    e = (OpcodeEntry) {.operands = {OPS_Ev, OPS_Sw, OPS_NONE}};
    
    insn.modrm.mod = 3; insn.modrm.rm = 0; insn.modrm.reg = 3;
    decode_operands(&cpu, &insn);
    TEST_ASSERT_EQ_U32(insn.ops[1].kind, OPK_SREG);
    TEST_ASSERT_EQ_U32(insn.ops[1].reg, 3);
    TEST_ASSERT_EQ_U32(insn.ops[1].size, 2);
    TEST_ASSERT_EQ_U32(insn.op_count, 2);
    TEST_ASSERT_EQ_U32(insn.len, 0);

    fixture_destroy();
}
TEST_CASE(operands_modrm_memory_forms) {
    fixture_init(MEM_EXTENDED_BASE);
    set_distinct_regs(&cpu, 0x1000, 0x2000, 0x3000, 0x4000, 0x5000, 0x6000, 0x7000, 0x8000);
    OpcodeEntry e = {.operands = {OPS_Ev, OPS_Gv, OPS_NONE}};
    X86Insn insn = MAKE_INSN(&e, SIZE_WORD, SIZE_WORD);

    insn.modrm.mod = 1; insn.modrm.rm = 6; insn.disp = -2; insn.addrsize = 2;
    decode_operands(&cpu, &insn);
    TEST_ASSERT_EQ_U32(insn.ops[0].kind, OPK_MEM);
    TEST_ASSERT_EQ_U32(insn.ops[0].ea, 0x5FFE);
    TEST_ASSERT_EQ_U32(insn.ops[0].seg, SEG_SS);

    insn.seg_override = SEG_ES;
    decode_operands(&cpu, &insn);
    TEST_ASSERT_EQ_U32(insn.ops[0].kind, OPK_MEM);
    TEST_ASSERT_EQ_U32(insn.ops[0].ea, 0x5FFE);
    TEST_ASSERT_EQ_U32(insn.ops[0].seg, SEG_ES);

    e = (OpcodeEntry) {.operands = {OPS_Mp, OPS_NONE}};
    insn.modrm.mod = 3;

    RaisedException exc = exception_wrapper(decode_operands_wrapper, &insn);
    TEST_ASSERT(exc.raised);
    TEST_ASSERT(exc.vector == EXC_UD);

    fixture_destroy();
}
TEST_CASE(operands_immediates) {
    fixture_init(MEM_EXTENDED_BASE);
    OpcodeEntry e = {.operands = {OPS_Eb, OPS_Ib, OPS_NONE}};
    X86Insn insn = MAKE_INSN(&e, SIZE_WORD, SIZE_WORD);
    insn.modrm.mod = 3;

    load_code(&cpu, 0, (u32[]){0xFE}, 1);
    decode_operands(&cpu, &insn);
    TEST_ASSERT_EQ_U32(insn.ops[1].kind, OPK_IMM);
    TEST_ASSERT_EQ_U32(insn.ops[1].imm, 0xFE);
    TEST_ASSERT_EQ_U32(insn.ops[1].size, 1);
    TEST_ASSERT_EQ_U32(insn.len, 1);
    
    e = (OpcodeEntry) {.operands = {OPS_Ev, OPS_Iv, OPS_NONE}};
    insn = MAKE_INSN(&e, SIZE_WORD, SIZE_WORD);
    insn.modrm.mod = 3;

    load_code(&cpu, 0, (u32[]){0x34, 0x12}, 2);
    decode_operands(&cpu, &insn);
    TEST_ASSERT_EQ_U32(insn.ops[1].kind, OPK_IMM);
    TEST_ASSERT_EQ_U32(insn.ops[1].imm, 0x1234);
    TEST_ASSERT_EQ_U32(insn.ops[1].size, 2);
    TEST_ASSERT_EQ_U32(insn.len, 2);

    insn = MAKE_INSN(&e, SIZE_DWORD, SIZE_DWORD);
    insn.modrm.mod = 3;

    load_code(&cpu, 0, (u32[]){0x78, 0x56, 0x34, 0x12}, 4);
    decode_operands(&cpu, &insn);
    TEST_ASSERT_EQ_U32(insn.ops[1].kind, OPK_IMM);
    TEST_ASSERT_EQ_U32(insn.ops[1].imm, 0x12345678);
    TEST_ASSERT_EQ_U32(insn.ops[1].size, 4);
    TEST_ASSERT_EQ_U32(insn.len, 4);

    e = (OpcodeEntry) {.operands = {OPS_Ev, OPS_Ibs, OPS_NONE}};
    insn = MAKE_INSN(&e, SIZE_WORD, SIZE_WORD);
    insn.modrm.mod = 3;

    load_code(&cpu, 0, (u32[]){0xFE}, 1);
    decode_operands(&cpu, &insn);
    TEST_ASSERT_EQ_U32(insn.ops[1].kind, OPK_IMM);
    TEST_ASSERT_EQ_U32(insn.ops[1].imm, 0xFFFE);
    TEST_ASSERT_EQ_U32(insn.ops[1].size, 2);
    TEST_ASSERT_EQ_U32(insn.len, 1);
    TEST_ASSERT_EQ_U32(insn.imm_size, 1);

    insn = MAKE_INSN(&e, SIZE_DWORD, SIZE_DWORD);
    insn.modrm.mod = 3;

    load_code(&cpu, 0, (u32[]){0xFE}, 1);
    decode_operands(&cpu, &insn);
    TEST_ASSERT_EQ_U32(insn.ops[1].kind, OPK_IMM);
    TEST_ASSERT_EQ_U32(insn.ops[1].imm, 0xFFFFFFFE);
    TEST_ASSERT_EQ_U32(insn.ops[1].size, 4);

    insn = MAKE_INSN(&e, SIZE_WORD, SIZE_WORD);
    insn.modrm.mod = 3;

    load_code(&cpu, 0, (u32[]){0x7F}, 1);
    decode_operands(&cpu, &insn);
    TEST_ASSERT_EQ_U32(insn.ops[1].kind, OPK_IMM);
    TEST_ASSERT_EQ_U32(insn.ops[1].imm, 0x007F);
    TEST_ASSERT_EQ_U32(insn.ops[1].size, 2);

    e = (OpcodeEntry) {.operands = {OPS_Iw, OPS_Ib, OPS_NONE}};
    insn = MAKE_INSN(&e, SIZE_WORD, SIZE_WORD);

    load_code(&cpu, 0, (u32[]){0x10, 0x00, 0x02}, 3);
    decode_operands(&cpu, &insn);
    TEST_ASSERT_EQ_U32(insn.imm, 0x10);
    TEST_ASSERT_EQ_U32(insn.imm2, 2);
    TEST_ASSERT_EQ_U32(insn.imm_size, 2);
    TEST_ASSERT_EQ_U32(insn.imm2_size, 1);
    fixture_destroy();
}
TEST_CASE(operands_relative_and_far) {
    fixture_init(MEM_EXTENDED_BASE);
    OpcodeEntry e = {.operands = {OPS_Jb, OPS_NONE}};
    X86Insn insn = MAKE_INSN(&e, SIZE_WORD, SIZE_WORD);

    load_code(&cpu, 0, (u32[]){0xFE}, 1);
    decode_operands(&cpu, &insn);
    TEST_ASSERT_EQ_U32(insn.ops[0].kind, OPK_REL);
    TEST_ASSERT_EQ_U32(insn.ops[0].imm, 0xFFFFFFFE);
    TEST_ASSERT_EQ_U32(insn.ops[0].size, 2);
    TEST_ASSERT_EQ_U32(insn.len, 1);

    insn = MAKE_INSN(&e, SIZE_WORD, SIZE_WORD);

    load_code(&cpu, 0, (u32[]){0x7F}, 1);
    decode_operands(&cpu, &insn);
    TEST_ASSERT_EQ_U32(insn.ops[0].kind, OPK_REL);
    TEST_ASSERT_EQ_U32(insn.ops[0].imm, 0x0000007F);
    TEST_ASSERT_EQ_U32(insn.ops[0].size, 2);
    TEST_ASSERT_EQ_U32(insn.len, 1);

    e = (OpcodeEntry) {.operands = {OPS_Jv, OPS_NONE}};
    insn = MAKE_INSN(&e, SIZE_WORD, SIZE_WORD);

    load_code(&cpu, 0, (u32[]){0xFD, 0xFF}, 2);
    decode_operands(&cpu, &insn);
    TEST_ASSERT_EQ_U32(insn.ops[0].kind, OPK_REL);
    TEST_ASSERT_EQ_U32(insn.ops[0].imm, 0xFFFFFFFD);
    TEST_ASSERT_EQ_U32(insn.ops[0].size, 2);
    TEST_ASSERT_EQ_U32(insn.len, 2);

    e = (OpcodeEntry) {.operands = {OPS_Ap, OPS_NONE}};
    insn = MAKE_INSN(&e, SIZE_WORD, SIZE_WORD);

    load_code(&cpu, 0, (u32[]){0x34, 0x12, 0x00, 0x20}, 4);
    decode_operands(&cpu, &insn);
    TEST_ASSERT_EQ_U32(insn.ops[0].kind, OPK_FAR_PTR);
    TEST_ASSERT_EQ_U32(insn.ops[0].imm, 0x1234);
    TEST_ASSERT_EQ_U32(insn.ops[0].far_sel, 0x2000);
    TEST_ASSERT_EQ_U32(insn.imm2, 0x2000);
    TEST_ASSERT_EQ_U32(insn.imm2_size, 2);
    TEST_ASSERT_EQ_U32(insn.len, 4);

    insn = MAKE_INSN(&e, SIZE_DWORD, SIZE_DWORD);

    load_code(&cpu, 0, (u32[]){0x78, 0x56, 0x34, 0x12, 0x00, 0x20}, 6);
    decode_operands(&cpu, &insn);
    TEST_ASSERT_EQ_U32(insn.ops[0].kind, OPK_FAR_PTR);
    TEST_ASSERT_EQ_U32(insn.ops[0].imm, 0x12345678);
    TEST_ASSERT_EQ_U32(insn.ops[0].far_sel, 0x2000);
    TEST_ASSERT_EQ_U32(insn.len, 6);

    fixture_destroy();
}
TEST_CASE(operands_moffs_and_fixed) {
    fixture_init(MEM_EXTENDED_BASE);
    OpcodeEntry e = {.operands = {OPS_eAX, OPS_Ov, OPS_NONE}};
    X86Insn insn = MAKE_INSN(&e, SIZE_WORD, SIZE_WORD);

    load_code(&cpu, 0, (u32[]){0x34, 0x12}, 2);
    decode_operands(&cpu, &insn);
    TEST_ASSERT_EQ_U32(insn.ops[0].kind, OPK_REG);
    TEST_ASSERT_EQ_U32(insn.ops[0].reg, 0);
    TEST_ASSERT_EQ_U32(insn.ops[0].size, 2);
    TEST_ASSERT_EQ_U32(insn.ops[1].kind, OPK_MOFFS);
    TEST_ASSERT_EQ_U32(insn.ops[1].ea, 0x1234);
    TEST_ASSERT_EQ_U32(insn.ops[1].seg, SEG_DS);
    TEST_ASSERT_EQ_U32(insn.ops[1].size, 2);

    insn = MAKE_INSN(&e, SIZE_WORD, SIZE_WORD);
    insn.seg_override = SEG_ES;
    TEST_ASSERT_EQ_U32(insn.ops[1].seg, SEG_ES);

    e = (OpcodeEntry) {.operands = {OPS_AL, OPS_Ob, OPS_NONE}};
    insn = MAKE_INSN(&e, SIZE_WORD, SIZE_WORD);

    load_code(&cpu, 0, (u32[]){0x34, 0x12}, 2);
    decode_operands(&cpu, &insn);
    TEST_ASSERT_EQ_U32(insn.ops[1].kind, OPK_MOFFS);
    TEST_ASSERT_EQ_U32(insn.ops[1].ea, 0x1234);
    TEST_ASSERT_EQ_U32(insn.ops[1].seg, SEG_DS);
    TEST_ASSERT_EQ_U32(insn.ops[1].size, 1);
    TEST_ASSERT_EQ_U32(insn.len, 2);

    e = (OpcodeEntry) {.operands = {OPS_AL, OPS_DX, OPS_NONE}};
    insn = MAKE_INSN(&e, SIZE_DWORD, SIZE_DWORD);

    decode_operands(&cpu, &insn);
    TEST_ASSERT_EQ_U32(insn.ops[1].kind, OPK_REG);
    TEST_ASSERT_EQ_U32(insn.ops[1].reg, 2);
    TEST_ASSERT_EQ_U32(insn.ops[1].size, 2);

    e = (OpcodeEntry) {.operands = {OPS_Ev, OPS_1, OPS_NONE}};
    insn = MAKE_INSN(&e, SIZE_DWORD, SIZE_DWORD);
    insn.modrm.mod = 3;

    decode_operands(&cpu, &insn);
    TEST_ASSERT_EQ_U32(insn.ops[1].kind, OPK_IMM);
    TEST_ASSERT_EQ_U32(insn.ops[1].imm, 1);
    TEST_ASSERT_EQ_U32(insn.imm_size, 0);

    e = (OpcodeEntry) {.operands = {OPS_Yb, OPS_Xb, OPS_NONE}};
    insn = MAKE_INSN(&e, SIZE_DWORD, SIZE_DWORD);
    insn.seg_override = SEG_FS;
    insn.modrm.rm = 2;

    decode_operands(&cpu, &insn);
    TEST_ASSERT_EQ_U32(insn.ops[0].kind, OPK_STRING);
    TEST_ASSERT_EQ_U32(insn.ops[0].seg, SEG_ES);
    TEST_ASSERT_EQ_U32(insn.ops[1].seg, SEG_FS);

    insn = MAKE_INSN(&e, SIZE_DWORD, SIZE_DWORD);
    insn.modrm.rm = 2;

    decode_operands(&cpu, &insn);
    TEST_ASSERT_EQ_U32(insn.ops[0].kind, OPK_STRING);
    TEST_ASSERT_EQ_U32(insn.ops[0].seg, SEG_ES);
    TEST_ASSERT_EQ_U32(insn.ops[1].seg, SEG_DS);

    fixture_destroy();
}
TEST_CASE(default_segment_is_ss_for_bp_ebp_esp_bases) {
    fixture_init(MEM_EXTENDED_BASE);
    X86Insn insn = MAKE_INSN(NULL, SIZE_WORD, SIZE_WORD);

    // Addrsize = SIZE_WORD
    insn.modrm.mod = 0; insn.modrm.rm = 2; 
    TEST_ASSERT_EQ_U32(decode_default_segment(&insn), SEG_SS);
    insn.modrm.mod = 0; insn.modrm.rm = 2; 
    TEST_ASSERT_EQ_U32(decode_default_segment(&insn), SEG_SS);
    insn.modrm.mod = 1; insn.modrm.rm = 6; 
    TEST_ASSERT_EQ_U32(decode_default_segment(&insn), SEG_SS);
    insn.modrm.mod = 0; insn.modrm.rm = 6; 
    TEST_ASSERT_EQ_U32(decode_default_segment(&insn), SEG_DS);
    insn.modrm.mod = 0; insn.modrm.rm = 7; 
    TEST_ASSERT_EQ_U32(decode_default_segment(&insn), SEG_DS);

    insn.addrsize = SIZE_DWORD; // Addrsize = SIZE_DWORD
    insn.modrm.mod = 1; insn.modrm.rm = 5; 
    TEST_ASSERT_EQ_U32(decode_default_segment(&insn), SEG_SS);
    insn.modrm.mod = 0; insn.modrm.rm = 5; 
    TEST_ASSERT_EQ_U32(decode_default_segment(&insn), SEG_DS);
    insn.sib.present = true;    // Enable sib
    insn.modrm.mod = 0; insn.modrm.rm = 4; insn.sib.base = 4;
    TEST_ASSERT_EQ_U32(decode_default_segment(&insn), SEG_SS);
    insn.modrm.mod = 1; insn.modrm.rm = 4; insn.sib.base = 5;
    TEST_ASSERT_EQ_U32(decode_default_segment(&insn), SEG_SS);
    insn.modrm.mod = 0; insn.modrm.rm = 4; insn.sib.base = 5;
    TEST_ASSERT_EQ_U32(decode_default_segment(&insn), SEG_DS);
    insn.modrm.mod = 0; insn.modrm.rm = 4; insn.sib.base = 3;
    TEST_ASSERT_EQ_U32(decode_default_segment(&insn), SEG_DS);

    fixture_destroy();
}

TEST_CASE(prefix_66_67_toggle_sizes) {
    fixture_init(MEM_EXTENDED_BASE);
    X86Insn insn = MAKE_INSN(NULL, SIZE_WORD, SIZE_WORD);
    set_distinct_regs(&cpu, 0x1000, 0x2000, 0x3000, 0x4000, 0x5000, 0x6000, 0x7000, 0x8000);
    
    load_code(&cpu, 0, (u32[]){0xB8, 0x34, 0x12}, 3);
    exception_wrapper(decode_instruction_wrapper, (void*) &insn);
    TEST_ASSERT_EQ_U32(insn.opsize, 2);
    TEST_ASSERT_EQ_U32(insn.len, 3);
    TEST_ASSERT_EQ_U32(insn.imm, 0x1234);

    load_code(&cpu, 0, (u32[]){0x66, 0xB8, 0x78, 0x56, 0x34, 0x12}, 6);
    exception_wrapper(decode_instruction_wrapper, (void*) &insn);
    TEST_ASSERT_EQ_U32(insn.opsize, 4);
    TEST_ASSERT_EQ_U32(insn.len, 6);
    TEST_ASSERT_EQ_U32(insn.imm, 0x12345678);

    load_code(&cpu, 0, (u32[]){0x67, 0x8B, 0x00}, 3);
    exception_wrapper(decode_instruction_wrapper, (void*) &insn);
    TEST_ASSERT_EQ_U32(insn.addrsize, 4);
    TEST_ASSERT_EQ_U32(insn.len, 3);
    TEST_ASSERT_EQ_U32(insn.ops[1].ea, cpu.gpr[REG_EAX]); // memory with base EAX

    load_code(&cpu, 0, (u32[]){0x8B, 0x00}, 2);
    exception_wrapper(decode_instruction_wrapper, (void*) &insn);
    TEST_ASSERT_EQ_U32(insn.addrsize, 2);
    TEST_ASSERT_EQ_U32(insn.len, 2);
    TEST_ASSERT_EQ_U32(insn.ops[1].ea, cpu.gpr[REG_EBX]+cpu.gpr[REG_ESI]); // memory [BX+SI]

    load_code(&cpu, 0, (u32[]){0x66, 0x66, 0xB8, 0x78, 0x56, 0x34, 0x12}, 7);
    exception_wrapper(decode_instruction_wrapper, (void*) &insn);
    TEST_ASSERT_EQ_U32(insn.opsize, 4);
    TEST_ASSERT_EQ_U32(insn.len, 7);
    TEST_ASSERT_EQ_U32(insn.imm, 0x12345678);

    fixture_destroy();
}
TEST_CASE(sixteen_bytes_of_prefixes_raise_gp) {
    fixture_init(MEM_EXTENDED_BASE);
    X86Insn insn = MAKE_INSN(NULL, SIZE_WORD, SIZE_WORD);
    set_distinct_regs(&cpu, 0x1000, 0x2000, 0x3000, 0x4000, 0x5000, 0x6000, 0x7000, 0x8000);
    
    load_code(&cpu, 0, (u32[]){0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x90}, 15);
    RaisedException exc = exception_wrapper(decode_instruction_wrapper, (void*) &insn);
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(insn.len, 15);
    
    load_code(&cpu, 0, (u32[]){0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x90}, 15);
    exc = exception_wrapper(decode_instruction_wrapper, (void*) &insn);
    TEST_ASSERT(exc.raised);
    TEST_ASSERT(exc.error_code == 0);
    TEST_ASSERT(exc.vector == EXC_GP);

    fixture_destroy();
}
TEST_CASE(reserved_opcode_82_aliases_80) {
    fixture_init(MEM_EXTENDED_BASE);
    X86Insn insn = MAKE_INSN(NULL, SIZE_WORD, SIZE_WORD);
    X86Insn insn2 = MAKE_INSN(NULL, SIZE_WORD, SIZE_WORD);
    set_distinct_regs(&cpu, 0x1000, 0x2000, 0x3000, 0x4000, 0x5000, 0x6000, 0x7000, 0x8000);
    
    load_code(&cpu, 0x10, (u32[]){0x80, 0xC0, 0x05}, 3);
    exception_wrapper(decode_instruction_wrapper, (void*) &insn);
    load_code(&cpu, 0x20, (u32[]){0x82, 0xC0, 0x05}, 3);
    exception_wrapper(decode_instruction_wrapper, (void*) &insn2);
    
    TEST_ASSERT_EQ_U32(insn.ops[0].kind, insn2.ops[0].kind);
    TEST_ASSERT_EQ_U32(insn.ops[1].kind, insn2.ops[1].kind);
    TEST_ASSERT_EQ_U32(insn.ops[2].kind, insn2.ops[2].kind);

    TEST_ASSERT_EQ_U32(insn.opsize, insn2.opsize);
    TEST_ASSERT_EQ_U32(insn.imm, insn2.imm);
    TEST_ASSERT_EQ_U32(insn.len, 3);
    TEST_ASSERT_EQ_U32(insn2.len, 3);
    TEST_ASSERT(insn2.entry[0].flags & ~OPF_ALIAS);
    TEST_ASSERT(insn2.entry[1].flags & OPF_ALIAS);
    TEST_ASSERT(insn2.entry[2].flags & ~OPF_ALIAS);

    fixture_destroy();    
}
TEST_CASE(lock_on_non_lockable_form_raises_ud) {
    fixture_init(MEM_EXTENDED_BASE);
    X86Insn insn = MAKE_INSN(NULL, SIZE_WORD, SIZE_WORD);
    set_distinct_regs(&cpu, 0x1000, 0x2000, 0x3000, 0x4000, 0x5000, 0x6000, 0x7000, 0x8000);
    
    load_code(&cpu, 0, (u32[]){0xF0, 0x01, 0x00}, 3);
    RaisedException exc = exception_wrapper(decode_instruction_wrapper, (void*) &insn);
    TEST_ASSERT(!exc.raised);
    
    load_code(&cpu, 0, (u32[]){0xF0, 0x01, 0xC0}, 3);
    exc = exception_wrapper(decode_instruction_wrapper, (void*) &insn);
    TEST_ASSERT(exc.raised);
    TEST_ASSERT(exc.error_code == 0);
    TEST_ASSERT(exc.vector == EXC_UD);

    load_code(&cpu, 0, (u32[]){0xF0, 0x89, 0x00}, 3);
    exc = exception_wrapper(decode_instruction_wrapper, (void*) &insn);
    TEST_ASSERT(exc.raised);
    TEST_ASSERT(exc.error_code == 0);
    TEST_ASSERT(exc.vector == EXC_UD);

    load_code(&cpu, 0, (u32[]){0xF0, 0x90}, 3);
    exc = exception_wrapper(decode_instruction_wrapper, (void*) &insn);
    TEST_ASSERT(exc.raised);
    TEST_ASSERT(exc.error_code == 0);
    TEST_ASSERT(exc.vector == EXC_UD);

    fixture_destroy();
}
TEST_CASE(decode_from_bytes_buffered_mode) {
    X86Insn insn = MAKE_INSN(NULL, SIZE_WORD, SIZE_WORD);
    TEST_ASSERT_EQ_U32(decode_from_bytes((u8[]) {0xB8, 0x34, 0x12}, 3, 0, false, false, &insn), 3);
    TEST_ASSERT_EQ_U32(insn.imm, 0x1234);

    insn = MAKE_INSN(NULL, SIZE_WORD, SIZE_WORD);
    TEST_ASSERT_EQ_U32(decode_from_bytes((u8[]) {0xB8, 0x78, 0x56, 0x34, 0x12}, 5, 0, true, false, &insn), 5);
    TEST_ASSERT_EQ_U32(insn.imm, 0x12345678);

    insn = MAKE_INSN(NULL, SIZE_WORD, SIZE_WORD);
    TEST_ASSERT_EQ_U32(decode_from_bytes((u8[]) {0xB8, 0x34}, 2, 0, false, false, &insn), -1);

    insn = MAKE_INSN(NULL, SIZE_WORD, SIZE_WORD);
    TEST_ASSERT_EQ_U32(decode_from_bytes((u8[]) {0xD6}, 1, 0, false, false, &insn), -1);

    insn = MAKE_INSN(NULL, SIZE_WORD, SIZE_WORD);
    TEST_ASSERT_EQ_U32(decode_from_bytes((u8[]) {0x8B, 0x46, 0xFE}, 3, 0, false, false, &insn), 3);
    TEST_ASSERT_EQ_U32(insn.disp, 0xFFFFFFFE);
    TEST_ASSERT_EQ_U32(insn.ops[1].ea, 0);
}
TEST_MAIN_BEGIN("decode")
TEST_RUN(modrm_16bit_forms_match_table_17_2);
TEST_RUN(modrm_32bit_forms_match_table_17_3);
TEST_RUN(sib_forms_match_table_17_4);
TEST_RUN(operands_modrm_register_forms);
TEST_RUN(operands_modrm_memory_forms);
TEST_RUN(operands_immediates);
TEST_RUN(operands_relative_and_far);
TEST_RUN(operands_moffs_and_fixed);
TEST_RUN(default_segment_is_ss_for_bp_ebp_esp_bases);
TEST_RUN(prefix_66_67_toggle_sizes);
TEST_RUN(sixteen_bytes_of_prefixes_raise_gp);
TEST_RUN(reserved_opcode_82_aliases_80);
TEST_RUN(lock_on_non_lockable_form_raises_ud);
TEST_RUN(decode_from_bytes_buffered_mode);
TEST_MAIN_END()
