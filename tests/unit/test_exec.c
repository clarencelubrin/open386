/********************************************* Executor Tests *********************************************
 * @file test_features.c
 * @author Lubrin, Clarence, U.
 * @details Exector tests.
 */
#include "test.h"
#include "cpu/cpu.h"
#include "cpu/exec.h"
#include "cpu_fixture.h"

TEST_CASE(read_register_operand_from_exec) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu.gpr[REG_EAX] = 0x12345678;

    Operand op = (Operand) {.kind = OPK_REG, .size = 4, .reg = REG_EAX};
    TEST_ASSERT_EQ_U32(exec_read_operand(&cpu, &cpu.cur, &op), 0x12345678);
    op.size = 2;
    TEST_ASSERT_EQ_U32(exec_read_operand(&cpu, &cpu.cur, &op), 0x5678);
    op.reg = REG_AL; op.kind = OPK_REG8;
    TEST_ASSERT_EQ_U32(exec_read_operand(&cpu, &cpu.cur, &op), 0x78);
    op.reg = REG_AH; op.kind = OPK_REG8;
    TEST_ASSERT_EQ_U32(exec_read_operand(&cpu, &cpu.cur, &op), 0x56);
    fixture_destroy();
}
TEST_CASE(write_register_operand_from_exec) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu.gpr[REG_EAX] = 0x12345678;

    Operand op = (Operand) {.kind = OPK_REG, .size = 2, .reg = REG_EAX};
    exec_write_operand(&cpu, &cpu.cur, &op, 0xABCD);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], 0x1234ABCD);

    cpu.gpr[REG_EAX] = 0x12345678;
    op.reg = REG_AH; op.kind = OPK_REG8;
    exec_write_operand(&cpu, &cpu.cur, &op, 0xEE);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], 0x1234EE78);

    cpu.gpr[REG_EAX] = 0x12345678;
    op.reg = REG_AL; op.kind = OPK_REG8;
    exec_write_operand(&cpu, &cpu.cur, &op, 0x1FF);
    TEST_ASSERT_EQ_U32(cpu.gpr[REG_EAX], 0x123456FF);
    fixture_destroy();
}
TEST_CASE(read_immediate_value_from_op_imm) {
    fixture_init(MEM_EXTENDED_BASE);
    Operand op = (Operand) {.kind = OPK_IMM, .imm = 0x42, .size = 1};
    TEST_ASSERT_EQ_U32(exec_read_operand(&cpu, &cpu.cur, &op), 0x42);
    fixture_destroy();
}
TEST_CASE(read_memory_with_segment_ds) {
    fixture_init(MEM_EXTENDED_BASE);
    segment_load_real_mode(&cpu, SEG_DS, 0x0010);
    mem_write16(cpu.mem, 0x300, 0xBEEF);

    Operand op = (Operand) {.kind = OPK_MEM, .seg = SEG_DS, .ea = 0x200, .size = 2};
    TEST_ASSERT_EQ_U32(exec_read_operand(&cpu, &cpu.cur, &op), 0xBEEF);

    fixture_destroy();
}
TEST_CASE(write_memory_with_segment_ds) {
    fixture_init(MEM_EXTENDED_BASE);
    segment_load_real_mode(&cpu, SEG_DS, 0x0010);

    Operand op = (Operand) {.kind = OPK_MEM, .seg = SEG_DS, .ea = 0x200, .size = 4};
    exec_write_operand(&cpu, &cpu.cur, &op, 0x11223344);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x300), 0x11223344);

    fixture_destroy();
}
TEST_CASE(read_sreg_using_reg_set_to_ds) {
    fixture_init(MEM_EXTENDED_BASE);
    segment_load_real_mode(&cpu, SEG_DS, 0x0010);
    segment_load_real_mode(&cpu, SEG_ES, 0x0020);

    Operand op = (Operand) {.kind = OPK_SREG, .reg = SEG_DS, .size = 2};
    TEST_ASSERT_EQ_U32(exec_read_operand(&cpu, &cpu.cur, &op), 0x0010);

    fixture_destroy();
}
typedef struct {
    X86Insn *insn;
    Operand *op;
    u32 *ret;
} ExecReadArgs;
static void exec_read_operand_wrapper(CPU *cpu, void *_args) {
    ExecReadArgs *args = (ExecReadArgs *) _args;
    *(args->ret) = exec_read_operand(cpu, args->insn, args->op);
}
TEST_CASE(read_memory_with_segment_ss_raises_ss_exception) {
    fixture_init(MEM_EXTENDED_BASE);
    segment_load_real_mode(&cpu, SEG_SS, 0x0010);

    Operand op = (Operand) {.kind = OPK_MEM, .seg = SEG_SS, .ea = 0xFFFF, .size = 2};
    u32 ret;
    ExecReadArgs *args = &(ExecReadArgs) {
        .insn=&cpu.cur,
        .op=&op,
        .ret=&ret
    };
    RaisedException exc = exception_wrapper(exec_read_operand_wrapper, (void *) args);
    TEST_ASSERT(exc.raised);
    TEST_ASSERT(exc.vector == EXC_SS);
    fixture_destroy();
}
TEST_CASE(read_memory_with_segment_ds_raises_gp_exception) {
    fixture_init(MEM_EXTENDED_BASE);
    segment_load_real_mode(&cpu, SEG_DS, 0x0020);

    Operand op = (Operand) {.kind = OPK_MEM, .seg = SEG_DS, .ea = 0xFFFF, .size = 2};
    u32 ret;
    ExecReadArgs *args = &(ExecReadArgs) {
        .insn=&cpu.cur,
        .op=&op,
        .ret=&ret
    };
    RaisedException exc = exception_wrapper(exec_read_operand_wrapper, (void *) args);
    TEST_ASSERT(exc.raised);
    TEST_ASSERT(exc.vector == EXC_GP);
    fixture_destroy();
}
TEST_MAIN_BEGIN("executor")
TEST_RUN(read_register_operand_from_exec);
TEST_RUN(write_register_operand_from_exec);
TEST_RUN(read_immediate_value_from_op_imm);
TEST_RUN(read_sreg_using_reg_set_to_ds);
TEST_RUN(read_memory_with_segment_ds);
TEST_RUN(write_memory_with_segment_ds);
TEST_RUN(read_memory_with_segment_ss_raises_ss_exception);
TEST_RUN(read_memory_with_segment_ds_raises_gp_exception);
TEST_MAIN_END()
