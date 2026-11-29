/********************************************* Instruction Decoder *********************************************
 * @file decode.c
 * @author Lubrin, Clarence, U.
 * @details Instruction decoder.
 *          Ref: [i386 §17.2 p.240-246, Tables 17-2/17-3/17-4]; [SDM 2A §2.1 Tables 2-1/2-2/2-3]; [i386 §14.7 item 6 p.211].
 *
 * Operand-Size and Address-size attributes
 * - 16-bit addresses imply both the use of 16-bit displacement in the instruction and 16-bit offset.
 * - an instruction that accesses words (16 bits) or doublewords (32 bits) has an operand-size attribute of either 16 or 32 bits.
 * 
 * Default Segment Attribute
 * - For Protected Mode:
 *      > D-bit in executable-segment determines the default attribute for both address size and operand size
 *      > default only apply to the execution of all instruction in the segment
 *      > D-bit=0 - sets to 16 bits; D-bit=1 - sets to 32 bits
 * - For real mode or virtual-8086 mode
 *      > Default is always 16-bits
 * 
 * Operand-size and Address-size instruction prefixes
 * - 67H - address-size prefix
 * - 66H - operand-size prefix
 * - prefixes override the default segment attributes for the instruction that follows
 * 
 * Address-Size Attribute for Stack
 * - implicit stack use has a stack address-size attribute of 16/32-bits.
 * - instruction with 32-bit stack address size use 32-bit ESP register to form the address of the TOS.
 * - stack address-size attribute is controlled by b-bit of the data-segment descriptor in the SS register
 *      > b-bit=0 - stack address size of 16 bits
 *      > b-bit=1 - stack address size of 32 bits
 * 
 * Instruction Format
 * Following are the allowable instruction prefix codes:
 * - F3H - REP prefix (used only with string instructions)
 * - F3H - REPE/REPZ prefix (used only with string instructions
 * - F2H - REPNE/REPNZ prefix (used only with string instructions)
 * - F0H - LOCK prefix
 * 
 * The following are the segment override prefixes:
 * - 2EH - CS segment override prefix
 * - 36H - SS segment override prefix
 * - 3EH - DS segment override prefix
 * - 26H - ES segment override prefix
 * - 64H - FS segment override prefix
 * - 65H - GS segment override prefix
 * - 66H - Operand-size override
 * - 67H - Address-size override
 * 
 * 80836 Instruction Format
 * [ INSTR PREFIX | ADDR-SIZE PREFIX | OPERAND-SIZE PREFIX | SEGMENT OVERRIDE ]
 * [   0-1 byte   |     0-1 byte     |       0-1 byte      |      0-1 byte    ]
 * 
 * [   OPCODE    |  MODR/M  |    SIB    |    DISPLACEMENT   |    IMMEDIATE    ]
 * [  1-2 byte   | 0-1 byte |  0-1 byte |     0-4 bytes     |    0-4 bytes    ] 
 * 
 * ModR/M and SIB bytes
 * - They contain the following information:
 *      > indexing type or register number to be used in the instruction
 *      > the register to be used, or more information to select the instruction
 *      > the base, index, and scale information
 * - The ModR/M byte contain three fields of information:
 *      > Mod field - it is with r/m field to form 32 possible values: 8 registers and 24 indexing modes
 *      > Reg field - specifies either register number or three more bits of opcode info. Meaning of reg field is determined by mod field
 *      > r/m field - specify a register as the location of an operand, can form part of the addressing-mode encoding in combination with the field above
 * - based indexed and scaled index forms of 32-bit addressing require the SIB byte:
 *      > ss field - specifies the scale factor
 *      > index field - specifies the register number of the index register
 *      > base field - specifies the register number of the base register
 * 
 * ModR/M Byte format
 *  7   6   5   4   3   2   1   0
 * [ MOD  | REG/OPCODE |   R/M   ]
 * 
 * SIB (Scale Index Base) Byte format
 *  7   6   5   4   3   2   1   0
 * [  SS  |   INDEX   |   BASE   ] 
 * 
 * 
 */
#include "cpu/cpu.h"
#include "cpu/exec.h"

void decode_instruction(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
u32 decode_effective_address(CPU *cpu, const X86Insn *insn) {
    O386_STUB_TODO(M1);
    return 0;
}
u8 decode_default_segment(const X86Insn *insn) {
    O386_STUB_TODO(M1);
    return SEG_DS;
}
void decode_operands(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
}
int decode_from_bytes(const u8 *bytes, size_t len, u32 eip, bool opsize32, bool addrsize32, X86Insn *insn) {
    O386_STUB_TODO(M1);
    return -1;
}
