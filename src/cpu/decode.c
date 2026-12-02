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
 */
#include "cpu/cpu.h"
#include "cpu/exec.h"
#include "cpu/memaccess.h"
#include "util/log.h"
static u32 decode_fetch(CPU *cpu, X86Insn *insn, u8 size) {
    if((insn->len + size) > 15) cpu_raise_exception(cpu, EXC_GP, 0);
    u32 b = 0;
    switch(size) {
        case SIZE_BYTE:     b |= cpu_fetch8(cpu); break;
        case SIZE_WORD:     b |= cpu_fetch16(cpu); break;
        case SIZE_DWORD:    b |= cpu_fetch32(cpu); break;
        default: {
            LOG(LOG_ERROR, LOGC_CPU, "decode_fetch size %d is invalid. aborting...", size);
            abort();
        }
    }
    // record b in insn->bytes[len], len += 1
    for(u8 i=0; i<size; i++) {
        insn->bytes[insn->len] = (b >> (8*i)) & 0xFF;
        insn->len += 1;
    }
    return b;
}
static bool is_decode_prefix(u8 byte) {
    return
        byte == (PREFIX_LOCK)   ||
        byte == (PREFIX_REPNE)  ||
        byte == (PREFIX_REP)    ||
        byte == (PREFIX_SEG_CS) ||
        byte == (PREFIX_SEG_SS) ||
        byte == (PREFIX_SEG_DS) ||
        byte == (PREFIX_SEG_ES) ||
        byte == (PREFIX_SEG_FS) ||
        byte == (PREFIX_SEG_GS) ||
        byte == (PREFIX_OPSIZE) ||
        byte == (PREFIX_ADDRSIZE);
}
static void set_prefix_flag(X86Insn *insn, enum prefix_flags pf_flag) {
    insn->prefixes |= pf_flag;
}
/* After the ModR/M byte has been fetched and split, consume the bytes that belong to the addressing form */
static void decode_modrm_tail(CPU *cpu, X86Insn *insn) {
    u8 current_byte, disp_size=0;
    if(insn->modrm.mod == 3) return;
    if(insn->addrsize == SIZE_WORD) {
        // Pick disp size from mod/rm, fetch it
        if(insn->modrm.mod == 0 && insn->modrm.rm == 6) disp_size = 2;
        else if (insn->modrm.mod == 1) disp_size = 1;
        else if (insn->modrm.mod == 2) disp_size = 2;
    } else {
        if(insn->modrm.rm == 4) {
            // fetch SIB
            current_byte = decode_fetch(cpu, insn, SIZE_BYTE);
            // split into scale/index/base
            insn->sib.scale = (current_byte >> 6) & 0x3;
            insn->sib.index = (current_byte >> 3) & 0x7;
            insn->sib.base  = current_byte & 0x7;
            // mark SIB as present
            insn->sib.present = true;
        }
        // pick disp size from mod.rm/sib.base, fetch it
        if(insn->modrm.mod == 0 && insn->modrm.rm == 5) disp_size = 4;
        else if(insn->modrm.mod == 0 && insn->sib.present && insn->sib.base == 5) disp_size = 4;
        else if(insn->modrm.mod == 1) disp_size = 1;
        else if(insn->modrm.mod == 2) disp_size = 4;
    }
    // store disp (sign-extended) and disp size
    if(disp_size != 0) {
        // fetch disp_size bytes
        u32 disp_raw = decode_fetch(cpu, insn, disp_size);
        // sign extend to 32 bits -> insn->disp
        insn->disp = (s32) disp_raw;
    }
    insn->disp_size = disp_size;
}
void decode_instruction(CPU *cpu, X86Insn *insn) {
    // Reset previous instruction values
    insn->len = 0;
    insn->prefixes = 0;
    insn->rep = 0;
    insn->two_byte = 0;
    insn->modrm.present = false;
    insn->sib.present = false;
    insn->disp = 0;
    insn->disp_size = 0;
    // Set defaults
    insn->seg_override = SEG_NONE;
    // Sizes from cpu_default_opsize/cpu_default_addrsize
    insn->opsize = cpu_default_opsize(cpu);
    insn->addrsize = cpu_default_addrsize(cpu);
    // Prefix loop
    insn->prefix_count = 0;
    u8 current_byte = decode_fetch(cpu, insn, SIZE_BYTE);
    while(is_decode_prefix(current_byte)) {
        // While the byte is one of the 11 prefix bytes
        // Set it PFX_* flag (and seg_override or rep)
        switch(current_byte) {
            case PREFIX_LOCK:       set_prefix_flag(insn, PFX_LOCK); break;
            case PREFIX_REPNE:      set_prefix_flag(insn, PFX_REPNZ); insn->rep = current_byte; break;
            case PREFIX_REP:        set_prefix_flag(insn, PFX_REPZ);  insn->rep = current_byte; break;
            case PREFIX_SEG_CS:     set_prefix_flag(insn, PFX_SEG); insn->seg_override = SEG_CS; break;
            case PREFIX_SEG_SS:     set_prefix_flag(insn, PFX_SEG); insn->seg_override = SEG_SS; break;
            case PREFIX_SEG_DS:     set_prefix_flag(insn, PFX_SEG); insn->seg_override = SEG_DS; break;
            case PREFIX_SEG_ES:     set_prefix_flag(insn, PFX_SEG); insn->seg_override = SEG_ES; break;
            case PREFIX_SEG_FS:     set_prefix_flag(insn, PFX_SEG); insn->seg_override = SEG_FS; break;
            case PREFIX_SEG_GS:     set_prefix_flag(insn, PFX_SEG); insn->seg_override = SEG_GS; break;
            case PREFIX_OPSIZE:     set_prefix_flag(insn, PFX_OPSIZE); break;
            case PREFIX_ADDRSIZE:   set_prefix_flag(insn, PFX_ADDRSIZE); break;
        }
        (insn->prefix_count) += 1;  // Bump prefix_count, and fetch the next byte
        current_byte = decode_fetch(cpu, insn, SIZE_BYTE);
    }
    // After the loop, apply 0x66/0x67
    // If flag is set, the size is the opposite of the default
    if(insn->prefixes & PFX_OPSIZE)   insn->opsize   = (insn->opsize == SIZE_WORD)   ? SIZE_DWORD : SIZE_WORD;
    if(insn->prefixes & PFX_ADDRSIZE) insn->addrsize = (insn->addrsize == SIZE_WORD) ? SIZE_DWORD : SIZE_WORD;

    // If the byte is 0F, set two_byte and fetch the real opcode. 
    // Look up entry in the matching table.
    if(current_byte == OPCODE_ESCAPE_0F) {
        insn->two_byte = true;
        // fetch the real opcode
        current_byte = decode_fetch(cpu, insn, SIZE_BYTE);
        insn->entry = &opcode_table_2byte[current_byte];
    } else {
        insn->entry = &opcode_table_1byte[current_byte];
    }
    insn->opcode = current_byte;
    // If the entry has OPF_MODRM, fetch the ModR/M byte and split it into mod/reg/rm.
    if(insn->entry->flags & OPF_MODRM) {
        current_byte = decode_fetch(cpu, insn, SIZE_BYTE);
        insn->modrm.mod = (current_byte >> 6) & 0x3;
        insn->modrm.reg = (current_byte >> 3) & 0x7;
        insn->modrm.rm  = current_byte & 0x7;
        insn->modrm.raw = current_byte;
        insn->modrm.present = true;
        decode_modrm_tail(cpu, insn);
    }
    // If the entry has OPF_GROUP, replace entry with opcode_groups[entry->group][modrm.reg].
    if(insn->entry->flags & OPF_GROUP) {
        insn->entry = &opcode_groups[insn->entry->group][insn->modrm.reg];
    }
    // If the entry has OPF_INVALID -> #UD. 
    if(insn->entry->flags & OPF_INVALID)
        cpu_raise_exception(cpu, EXC_UD, 0);
    // If PFX_LOCK is set and the entry is not OPF_LOCKABLE, or mod == 3 -> #UD.
    if(insn->prefixes & PFX_LOCK)
        if(!(insn->entry->flags & OPF_LOCKABLE) || insn->modrm.mod == 3)
            cpu_raise_exception(cpu, EXC_UD, 0);
}
static u8 rm_16bit_base_encoding[REG_GPR_COUNT]  = {REG_EBX, REG_EBX, REG_EBP, REG_EBP, REG_ESI, REG_EDI, REG_EBP, REG_EBX};
static u8 rm_16bit_index_encoding[REG_GPR_COUNT] = {REG_ESI, REG_EDI, REG_ESI, REG_EDI, REG_NONE, REG_NONE, REG_NONE, REG_NONE};

u32 decode_effective_address(CPU *cpu, const X86Insn *insn) {
    u32 base = 0, index = 0, ea = 0;
    // branch on the address size first
    if(insn->addrsize == SIZE_WORD) {           // 16-bits
        // If rm=6 and mod=0, which v=0 -> the disp16 is the whole address
        if(insn->modrm.rm == 6 && insn->modrm.mod == 0)
            return insn->disp & 0xFFFF;
        // rm=3 means BP+DI under 16-bit addresing
        base = cpu_get_reg(cpu,  rm_16bit_base_encoding[insn->modrm.rm], SIZE_WORD);
        if(rm_16bit_index_encoding[insn->modrm.rm] != REG_NONE)
            index = cpu_get_reg(cpu, rm_16bit_index_encoding[insn->modrm.rm], SIZE_WORD);
    } else if (insn->addrsize == SIZE_DWORD) {  // 32-bits
        // rm=3 means EBX under 32-bit addresing
        if(insn->sib.present) {
            // sib.base and sib.index are the register numbers
            base = (insn->sib.base == 5 && insn->modrm.mod == 0) ? 0 : cpu->gpr[insn->sib.base];
            if(insn->sib.index != 4)
                index = cpu->gpr[insn->sib.index] << insn->sib.scale;
        } else {
            // rm is the register number
            base = (insn->modrm.mod == 0 && insn->modrm.rm == 5) ? 0 : cpu->gpr[insn->modrm.rm];
            // No index in this form
        }
    }
    ea = base + index + insn->disp;
    if(insn->addrsize == SIZE_WORD)
        ea &= 0xFFFF;
    return ea;
}
u8 decode_default_segment(const X86Insn *insn) {
    // SS for 16-bit rm=010/011 and rm=110 with mod!=00
    if(insn->addrsize == SIZE_WORD &&
      (insn->modrm.rm == 0x2 || insn->modrm.rm == 0x3 || (insn->modrm.rm == 0x6 && insn->modrm.mod != 0)))
      return SEG_SS;
    // SS for 32-bit forms base is EBP (mod!=00) or ESP.
    if(insn->addrsize == SIZE_DWORD) {
        if(insn->sib.present) {
            if(insn->sib.base == 4) return SEG_SS;                           // REG_ESP
            if(insn->sib.base == 5 && insn->modrm.mod != 0) return SEG_SS;   // REG_EBP
        }
        else if(insn->modrm.rm == 5 && insn->modrm.mod != 0)
            return SEG_SS;  // REG_EBP
    }
    // DS otherwise
    // Override is applied later, where the operand is built
    return SEG_DS;
}
void decode_operands(CPU *cpu, X86Insn *insn) {
    O386_STUB_TODO(M1);
    // Walk entry->opearnds[0..2] and fill one Operand per spec
    // Immediates are fetched, because they come after the displacement and in operand order
    
    // 
}
int decode_from_bytes(const u8 *bytes, size_t len, u32 eip, bool opsize32, bool addrsize32, X86Insn *insn) {
    O386_STUB_TODO(M1);
    return -1;
}
