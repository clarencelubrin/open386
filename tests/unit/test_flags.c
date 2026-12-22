/********************************************* Flag Tests *********************************************
 * @file test_flags.c
 * @author Lubrin, Clarence, U.
 * @details Status-flag tests: status flag summary, flag definitions, condition codes, and the
 *          shift-count masking rule.
 */
#include "test.h"
#include "cpu/cpu.h"
#include "cpu_fixture.h"

static u8 count_ones(u8 v) {
    // loop over the 8 bits, count the 1s
    u8 count = 0;
    for(int i=0; i<8; i++) {
        count += (v >> i) & 1u;
    }
    return count;
}
static u32 expected_flags(bool cf, bool af, bool of, u8 result) {
    u32 bits = 0;
    if(cf)                          bits |= EFLAGS_CF;
    if(af)                          bits |= EFLAGS_AF;
    if(of)                          bits |= EFLAGS_OF;
    if(result == 0)                 bits |= EFLAGS_ZF;
    if(result & 0x80)               bits |= EFLAGS_SF;
    if(count_ones(result) % 2 == 0) bits |= EFLAGS_PF;
    return bits;
}
static u32 status(CPU *cpu) {
    return cpu_get_eflags(cpu) & EFLAGS_STATUS_MASK;
}
TEST_CASE(add8_exhaustive_cf_pf_af_zf_sf_of) {
    fixture_init(MEM_EXTENDED_BASE);
    u32 count_wrong = 0;
    for(int a=0; a<0x100; a++) {
        for(int b=0; b<0x100; b++) {
            for(int cin=0; cin<=1; cin++) {
                u32 sum = a + b + cin;
                s32 ssum = (s8)a + (s8)b + cin;
                u32 want = expected_flags(
                    sum > 0xFF,
                    (a & 0xF) + (b & 0xF) + cin > 0xF,
                    ssum < -128 || ssum > 127,
                    (u8)sum
                );
                cpu.eflags = EFLAGS_RESET_VALUE; // Reset flags
                cpu.lazy.op = FLAGOP_NONE;
                flags_set_lazy(&cpu, cin ? FLAGOP_ADC : FLAGOP_ADD, 1, a, b, sum, cin);
                if(status(&cpu) != want) { // compare status(&cpu) with 
                    count_wrong++;
                }
            }
        }
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(sub8_exhaustive_cf_pf_af_zf_sf_of) {
    fixture_init(MEM_EXTENDED_BASE);
    u32 count_wrong = 0;
    for(int a=0; a<0x100; a++) {
        for(int b=0; b<0x100; b++) {
            for(int cin=0; cin<=1; cin++) {
                u32 diff  = a - b - cin;
                s32 sdiff = (s8)a - (s8)b - cin;
                u32 want = expected_flags(
                    a < b + cin,
                    (a & 0xF) < (b & 0xF) + cin,
                    sdiff < -128 || sdiff > 127,
                    (u8)diff
                );
                cpu.eflags = EFLAGS_RESET_VALUE; // Reset flags
                cpu.lazy.op = FLAGOP_NONE;
                flags_set_lazy(&cpu, cin ? FLAGOP_SBB : FLAGOP_SUB, 1, a, b, diff, cin);
                if(status(&cpu) != want) count_wrong++;
            }
        }
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(inc_dec_preserve_cf) {
    fixture_init(MEM_EXTENDED_BASE);
    flags_set_lazy(&cpu, FLAGOP_ADD, SIZE_BYTE, 0xFF, 0x01, 0xFF+0x01, 0);
    flags_set_lazy(&cpu, FLAGOP_INC, SIZE_BYTE, 0x10, 0, 0x11, 0);
    // Expect CF set, ZF clear
    u32 cur_eflag = status(&cpu);
    TEST_ASSERT(cur_eflag & EFLAGS_CF);
    TEST_ASSERT(cur_eflag & ~EFLAGS_ZF);
    cpu.eflags = EFLAGS_RESET_VALUE;

    flags_set_lazy(&cpu, FLAGOP_ADD, SIZE_BYTE, 0x01, 0x01, 0x01+0x01, 0);
    flags_set_lazy(&cpu, FLAGOP_INC, SIZE_BYTE, 0x10, 0, 0x11, 0);
    // Expect CF set, ZF clear
    cur_eflag = status(&cpu);
    TEST_ASSERT(cur_eflag & ~EFLAGS_CF);
    cpu.eflags = EFLAGS_RESET_VALUE;

    flags_set_lazy(&cpu, FLAGOP_SUB, SIZE_BYTE, 0x00, 0x01, 0x00-0x01, 0);
    flags_set_lazy(&cpu, FLAGOP_DEC, SIZE_BYTE, 0x10, 0, 0x0F, 0);
    // Expect CF set, ZF clear
    cur_eflag = status(&cpu);
    TEST_ASSERT(cur_eflag & EFLAGS_CF);
    cpu.eflags = EFLAGS_RESET_VALUE;

    u32 count_wrong_inc = 0, count_wrong_dec = 0;
    for(u32 a=0; a<0x100; a++) {
        for(u32 cf=0; cf<=1; cf++) {
            cpu.eflags = cf ? EFLAGS_CF : 0;
            flags_set_lazy(&cpu, FLAGOP_INC, SIZE_BYTE, a, 1, a+1, 0);
            u32 want_inc = expected_flags(
                cf,
                (a & 0xF) == 0xF,
                a == 0x7F,
                (u8)(a+1)
            );
            if(status(&cpu) != want_inc) count_wrong_inc++;
            flags_set_lazy(&cpu, FLAGOP_DEC, SIZE_BYTE, a, 1, a-1, 0);
            u32 want_dec = expected_flags(
                cf,
                (a & 0xF) == 0x0,
                a == 0x80,
                (u8)(a-1)
            );
            if(status(&cpu) != want_dec) count_wrong_dec++;
        }
    }
    TEST_ASSERT_EQ_U32(count_wrong_inc, 0);
    TEST_ASSERT_EQ_U32(count_wrong_dec, 0);
    fixture_destroy();
}
TEST_CASE(logic_ops_clear_cf_of) {
    fixture_init(MEM_EXTENDED_BASE);
    flags_set_lazy(&cpu, FLAGOP_LOGIC, SIZE_WORD, 0, 0, 0x8000, 0);
    // Expect CF and PF set, ZF clear
    u32 cur_eflag = status(&cpu);
    TEST_ASSERT(cur_eflag & EFLAGS_SF);
    TEST_ASSERT(cur_eflag & EFLAGS_PF);
    TEST_ASSERT(cur_eflag & ~EFLAGS_ZF);
    cpu.eflags = EFLAGS_RESET_VALUE;

    flags_set_lazy(&cpu, FLAGOP_LOGIC, SIZE_DWORD, 0, 0, 0, 0);
    // Expect CF and PF set, ZF clear
    cur_eflag = status(&cpu);
    TEST_ASSERT(cur_eflag & ~EFLAGS_SF);
    TEST_ASSERT(cur_eflag & EFLAGS_PF);
    TEST_ASSERT(cur_eflag & EFLAGS_ZF);
    cpu.eflags = EFLAGS_RESET_VALUE;

    u32 wrong_count=0;
    for(u32 r=0; r<0x100; r++) {
        cpu.eflags = EFLAGS_STATUS_MASK;
        cpu.lazy.op = FLAGOP_NONE;
        flags_set_lazy(&cpu, FLAGOP_LOGIC, 1, 0, 0, r, 0);
        u32 want = expected_flags(0, 0, 0, r);
        if(status(&cpu) != want) wrong_count++;
    }
    TEST_ASSERT_EQ_U32(wrong_count, 0);
    fixture_destroy();
}
TEST_CASE(shift_count_masked_to_five_bits) {
    TEST_SKIP(M1);
}
TEST_CASE(shift_count_zero_leaves_flags) {
    TEST_SKIP(M1);
}
TEST_CASE(condition_codes_match_appendix_d) {
    fixture_init(MEM_EXTENDED_BASE);
    u32 wrong_count=0;
    for(u32 m=0; m<0x20; m++) {
        bool O = ((m >> 0) & 1u) != 0;
        bool S = ((m >> 1) & 1u) != 0;
        bool Z = ((m >> 2) & 1u) != 0;
        bool C = ((m >> 3) & 1u) != 0;
        bool P = ((m >> 4) & 1u) != 0;

        cpu.lazy.op = FLAGOP_NONE;
        cpu.eflags = EFLAGS_RSVD1 
                | (O ? EFLAGS_OF : 0)
                | (S ? EFLAGS_SF : 0)
                | (Z ? EFLAGS_ZF : 0)
                | (C ? EFLAGS_CF : 0)
                | (P ? EFLAGS_PF : 0);

        u32 want[16] =  {
            O, !O,            // O   NO
            C, !C,            // B   NB
            Z, !Z,            // E   NE
            C||Z, !(C||Z),    // BE  NBE
            S, !S,            // S   NS
            P, !P,            // P   NP
            S!=O, S==O,       // L   NL
            Z||S!=O, !(Z||S!=O)   // LE  NLE
        };
        for(u32 cond=0; cond<0x10; cond++)
            if(cpu_test_condition(&cpu, cond) != want[cond]) wrong_count++;
    }
    TEST_ASSERT_EQ_U32(wrong_count, 0);

    flags_set_lazy(&cpu, FLAGOP_SUB, SIZE_BYTE, 5, 7, 5-7, 0);
    TEST_ASSERT(cpu_test_condition(&cpu, COND_B));
    TEST_ASSERT(cpu_test_condition(&cpu, COND_L));
    TEST_ASSERT(!cpu_test_condition(&cpu, COND_E));

    flags_set_lazy(&cpu, FLAGOP_SUB, SIZE_BYTE, 0xFF, 0x01, 0xFF-0x01, 0);
    TEST_ASSERT(!cpu_test_condition(&cpu, COND_B));
    TEST_ASSERT(cpu_test_condition(&cpu, COND_L));
    TEST_ASSERT(!cpu_test_condition(&cpu, COND_E));

    flags_set_lazy(&cpu, FLAGOP_SUB, SIZE_BYTE, 0x80, 0x01, 0x80-0x01, 0);
    TEST_ASSERT(!cpu_test_condition(&cpu, COND_B));
    TEST_ASSERT(cpu_test_condition(&cpu, COND_L));
    TEST_ASSERT(!cpu_test_condition(&cpu, COND_E));

    flags_set_lazy(&cpu, FLAGOP_SUB, SIZE_WORD, 0x1234, 0x1234, 0x1234-0x1234, 0);
    TEST_ASSERT(!cpu_test_condition(&cpu, COND_B));
    TEST_ASSERT(!cpu_test_condition(&cpu, COND_L));
    TEST_ASSERT(cpu_test_condition(&cpu, COND_E));

    fixture_destroy();
}
TEST_CASE(popf_mask_follows_cpl_and_iopl) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong = 0;
    for(u8 cpl=0; cpl<4; cpl++) {
        for(u8 iopl=0; iopl<4; iopl++) {
            // Initial values
            cpu_set_mode(&cpu, CPU_MODE_PROTECTED);
            cpu_set_cpl(&cpu, cpl);
            cpu.eflags = (u32) iopl << EFLAGS_IOPL_SHIFT;
            u32 mask = flags_popf_writable_mask(&cpu, SIZE_WORD);
            // Expected
            bool iopl_writable = (cpl == 0);
            bool if_writable = (cpl <= iopl);
            // Assert
            if(((mask & EFLAGS_IOPL_MASK) == EFLAGS_IOPL_MASK) != iopl_writable) count_wrong++;
            if(!iopl_writable && (mask & EFLAGS_IOPL_MASK) != 0) count_wrong++;
            if(((mask & EFLAGS_IF) != 0) != if_writable) count_wrong++;
            // The status flags, TF, DF and NT do not depend on privilege, VM is never writable
            if((mask & EFLAGS_STATUS_MASK) != EFLAGS_STATUS_MASK) count_wrong++;
            if((mask & (EFLAGS_TF | EFLAGS_DF | EFLAGS_NT)) != (EFLAGS_TF | EFLAGS_DF | EFLAGS_NT)) count_wrong++;
            if(mask & EFLAGS_VM) count_wrong++;
        }
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(reserved_bit1_always_set_and_ac_id_not_writable_on_i386dx) {
    TEST_SKIP(M2);
}
TEST_CASE(flag_set_and_clear_touch_only_that_bit) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu.eflags = 0x11223344;
    flags_set(&cpu, EFLAGS_IF, false);
    TEST_ASSERT_EQ_U32(cpu.eflags, (0x11223344 & ~EFLAGS_IF));

    cpu.eflags = 0x11223344;
    flags_set(&cpu, EFLAGS_TF, false);
    TEST_ASSERT_EQ_U32(cpu.eflags, (0x11223344 & ~EFLAGS_TF));
    
    flags_set(&cpu, EFLAGS_TF, true);
    TEST_ASSERT_EQ_U32(cpu.eflags, 0x11223344);

    fixture_destroy();
}
TEST_CASE(cpu_get_eflags_forces_reserved_bit1) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu.eflags = 0;
    TEST_ASSERT_EQ_U32(cpu_get_eflags(&cpu), EFLAGS_RSVD1);
    fixture_destroy();
}
TEST_CASE(cpu_set_eflags_honors_the_mask) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu.eflags = 0;
    cpu_set_eflags(&cpu, 0xFFFFFFFF, EFLAGS_IF);
    TEST_ASSERT_EQ_U32(cpu_get_eflags(&cpu), (EFLAGS_IF | EFLAGS_RSVD1));
    fixture_destroy();
}
TEST_MAIN_BEGIN("flags")
TEST_RUN(add8_exhaustive_cf_pf_af_zf_sf_of);
TEST_RUN(sub8_exhaustive_cf_pf_af_zf_sf_of);
TEST_RUN(inc_dec_preserve_cf);
TEST_RUN(logic_ops_clear_cf_of);
TEST_RUN(shift_count_masked_to_five_bits);
TEST_RUN(shift_count_zero_leaves_flags);
TEST_RUN(condition_codes_match_appendix_d);
TEST_RUN(popf_mask_follows_cpl_and_iopl);
TEST_RUN(reserved_bit1_always_set_and_ac_id_not_writable_on_i386dx);
TEST_RUN(flag_set_and_clear_touch_only_that_bit);
TEST_RUN(cpu_get_eflags_forces_reserved_bit1);
TEST_RUN(cpu_set_eflags_honors_the_mask);
TEST_MAIN_END()
