/********************************************* Decoder Tests *********************************************
 * @file test_decode.c
 * @author Lubrin, Clarence, U.
 * @details Decoder tests keyed to [i386 Tables 17-2/17-3/17-4 p.243-245] (ModR/M and SIB addressing forms),
 *          [i386 §17.2 p.241] prefixes, and [i386 §14.7 item 6 p.211] the 15-byte limit.
 */
#include "test.h"
#include "cpu/cpu.h"
#include "cpu/exec.h"
#include "cpu_fixture.h"

TEST_CASE(modrm_16bit_forms_match_table_17_2) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu.gpr[REG_EAX] = 0x1000;
    cpu.gpr[REG_ECX] = 0x2000;
    cpu.gpr[REG_EDX] = 0x3000;
    cpu.gpr[REG_EBX] = 0x4000;
    cpu.gpr[REG_ESP] = 0x5000;
    cpu.gpr[REG_EBP] = 0x6000;
    cpu.gpr[REG_ESI] = 0x7000;
    cpu.gpr[REG_EDI] = 0x8000;
    X86Insn insn;
    insn.addrsize = SIZE_WORD;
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
    cpu.gpr[REG_EAX] = 0x1000;
    cpu.gpr[REG_ECX] = 0x2000;
    cpu.gpr[REG_EDX] = 0x3000;
    cpu.gpr[REG_EBX] = 0x4000;
    cpu.gpr[REG_ESP] = 0x5000;
    cpu.gpr[REG_EBP] = 0x6000;
    cpu.gpr[REG_ESI] = 0x7000;
    cpu.gpr[REG_EDI] = 0x8000;
    X86Insn insn;
    insn.addrsize = SIZE_DWORD;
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
    cpu.gpr[REG_EAX] = 0x1000;
    cpu.gpr[REG_ECX] = 0x2000;
    cpu.gpr[REG_EDX] = 0x3000;
    cpu.gpr[REG_EBX] = 0x4000;
    cpu.gpr[REG_ESP] = 0x5000;
    cpu.gpr[REG_EBP] = 0x6000;
    cpu.gpr[REG_ESI] = 0x7000;
    cpu.gpr[REG_EDI] = 0x8000;
    X86Insn insn;
    insn.addrsize = SIZE_DWORD;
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
TEST_CASE(default_segment_is_ss_for_bp_ebp_esp_bases) {
    TEST_SKIP(M1);
}
TEST_CASE(prefix_66_67_toggle_sizes) {
    TEST_SKIP(M1);
}
TEST_CASE(sixteen_bytes_of_prefixes_raise_gp) {
    TEST_SKIP(M1);
}
TEST_CASE(reserved_opcode_82_aliases_80) {
    TEST_SKIP(M1);
}
TEST_CASE(lock_on_non_lockable_form_raises_ud) {
    TEST_SKIP(M1);
}

TEST_MAIN_BEGIN("decode")
TEST_RUN(modrm_16bit_forms_match_table_17_2);
TEST_RUN(modrm_32bit_forms_match_table_17_3);
TEST_RUN(sib_forms_match_table_17_4);
TEST_RUN(default_segment_is_ss_for_bp_ebp_esp_bases);
TEST_RUN(prefix_66_67_toggle_sizes);
TEST_RUN(sixteen_bytes_of_prefixes_raise_gp);
TEST_RUN(reserved_opcode_82_aliases_80);
TEST_RUN(lock_on_non_lockable_form_raises_ud);
TEST_MAIN_END()
