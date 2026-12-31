// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Instruction Decoder *********************************************
 * @file decode.c
 * @author Lubrin, Clarence, U.
 * @details Instruction decoder.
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
#include <stdarg.h>
#include <string.h>

/* Base and index encoding used for effective address on ModR/M 16-bits */
static const u8 rm_16bit_base_encoding[REG_GPR_COUNT]  = {REG_EBX, REG_EBX, REG_EBP, REG_EBP, REG_ESI, REG_EDI, REG_EBP, REG_EBX};
static const u8 rm_16bit_index_encoding[REG_GPR_COUNT] = {REG_ESI, REG_EDI, REG_ESI, REG_EDI, REG_NONE, REG_NONE, REG_NONE, REG_NONE};

// These are set in the decode_from_bytes function
// Used for buffered mode (no cpu-mode for testing)
static const u8 *src_bytes;
static size_t src_len;
static jmp_buf src_fail;

/* Handle #vector exception for non buffered mode. Longjmp to src_fail for buffered mode */
static void decode_fail(CPU *cpu, enum x86_exception vector) {
    if(cpu != NULL) cpu_raise_exception(cpu, vector, 0);
    else            longjmp(src_fail, 1);
}

static u32 decode_fetch(CPU *cpu, X86Insn *insn, u8 size) {
    if((insn->len + size) > 15) decode_fail(cpu, EXC_GP);
    // buffered mode when cpu is NULL
    // this is used for decode_from_bytes function in order to
    // decode from raw bytes without cpu struct
    u32 b = 0, temp_byte = 0;
    if(cpu == NULL) {
        if((insn->len + size) > src_len) decode_fail(cpu, EXC_GP);
        // Read size bytes from src_bytes[len...]
        for(u8 i=0; i<size; i++) {
            temp_byte = src_bytes[insn->len];
            b |= (u32) temp_byte << (8*i);
            insn->bytes[insn->len] = temp_byte;
            insn->len += 1;
        }
        return b;
    }
    // The instruction's bytes are readable in place (cpu_code_window): no check can fail, only EIP moves
    if(cpu->code != NULL) {
        const u8 *code = cpu->code + insn->len;
        for(u8 i=0; i<size; i++) {
            b |= (u32) code[i] << (8*i);
            insn->bytes[insn->len + i] = code[i];
        }
        insn->len += size;
        cpu->eip += size;
        return b;
    }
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
    return byte == (PREFIX_LOCK) || byte == (PREFIX_REPNE) || byte == (PREFIX_REP) || byte == (PREFIX_SEG_CS) || 
           byte == (PREFIX_SEG_SS) || byte == (PREFIX_SEG_DS) || byte == (PREFIX_SEG_ES) || byte == (PREFIX_SEG_FS) || 
           byte == (PREFIX_SEG_GS) || byte == (PREFIX_OPSIZE) || byte == (PREFIX_ADDRSIZE); 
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
        // sign extend to 32 bits -> insn->disp
        u32 raw = decode_fetch(cpu, insn, disp_size);
        insn->disp = exec_sign_extend(raw, disp_size, SIZE_DWORD);
    }
    insn->disp_size = disp_size;
}
static bool entry_has_spec(X86Insn *insn, u8 spec) {
    for(int i=0; i<3; i++)
        if(insn->entry->operands[i] == spec) return true;
    return false;
}
void decode_core(CPU *cpu, X86Insn *insn, u8 opsize_init, u8 addrsize_init) {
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
    insn->opsize = opsize_init;
    insn->addrsize = addrsize_init;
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

        // If entry has OPS_Rd operand, force modrm.mod=3
        if(entry_has_spec(insn, OPS_Rd))
            insn->modrm.mod = 3;

        decode_modrm_tail(cpu, insn);
    }
    // If the entry has OPF_GROUP, replace entry with opcode_groups[entry->group][modrm.reg].
    if(insn->entry->flags & OPF_GROUP) {
        insn->entry = &opcode_groups[insn->entry->group][insn->modrm.reg];
    }
    // If the entry has OPF_INVALID -> #UD. 
    if(insn->entry->flags & OPF_INVALID)
        decode_fail(cpu, EXC_UD);
    // If PFX_LOCK is set and the entry is not OPF_LOCKABLE, or mod == 3 -> #UD.
    if(insn->prefixes & PFX_LOCK)
        if(!(insn->entry->flags & OPF_LOCKABLE) || insn->modrm.mod == 3)
            decode_fail(cpu, EXC_UD);

    decode_operands(cpu, insn);
}
/* Wrapper for the decode code, to handle buffered mode (no cpu) */
void decode_instruction(CPU *cpu, X86Insn *insn) {
    cpu->code = cpu_code_window(cpu);   // looked up again for every instruction, so it is never stale
    decode_core(cpu, insn, cpu_default_opsize(cpu), cpu_default_addrsize(cpu));
}
/* helper: the first `len` bytes at a and b are the same. Both must be readable for 15 bytes. */
static bool same_code(const u8 *a, const u8 *b, u8 len) {
    // Eight bytes at a time. The bytes past `len` are not part of the instruction and are masked off.
    u64 x, y;
    memcpy(&x, a, 8);
    memcpy(&y, b, 8);
    if(len < 8) {
        // Row n keeps the first n bytes in memory, whatever the host's byte order
        static const u8 keep[8][8] = {
            {0},
            {0xFF},
            {0xFF, 0xFF},
            {0xFF, 0xFF, 0xFF},
            {0xFF, 0xFF, 0xFF, 0xFF},
            {0xFF, 0xFF, 0xFF, 0xFF, 0xFF},
            {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF},
            {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF},
        };
        u64 mask;
        memcpy(&mask, keep[len], 8);
        return ((x ^ y) & mask) == 0;
    }
    if(x != y) return false;
    for(u8 i=8; i<len; i++)
        if(a[i] != b[i]) return false;
    return true;
}
/*
 * Decode the instruction at CS:EIP for cpu_step, which has set cur.start_eip and cur.start_esp.
 * Returns the instruction to run: an entry of the decode cache when its bytes can be read in place,
 * cpu->cur when they have to be fetched one by one. The entry belongs to the cache, a handler must not
 * write to it.
 */
X86Insn *decode_next(CPU *cpu) {
    // Operand and address size have the same default, the D bit of CS in protected mode
    u8 size = cpu_default_opsize(cpu);
    cpu->code = cpu_code_window(cpu);   // looked up again for every instruction, so it is never stale
    // Without the window a fetch can fault part way, and that instruction is decoded byte by byte
    if(cpu->code == NULL) {
        decode_core(cpu, &cpu->cur, size, size);
        return &cpu->cur;
    }

    // Decoded before?
    // The same bytes with the same default size always decode to the same instruction
    u32 linear = cpu->seg[SEG_CS].base + cpu->eip;
    DecodedInsn *slot = &cpu->decoded[linear % DECODE_CACHE_SIZE];
    X86Insn *insn = &slot->insn;
    if(slot->linear == linear && slot->size == size && same_code(cpu->code, insn->bytes, insn->len)) {
        // The one thing decoding takes from the registers, which have moved on since
        for(u8 i=0; i<insn->op_count; i++)
            if(insn->ops[i].kind == OPK_MEM)
                insn->ops[i].ea = decode_effective_address(cpu, insn);
        cpu->eip += insn->len;
    } else {
        // Decoded in place. The entry holds nothing until that is done, so an instruction that faults
        // while decoding is never kept.
        slot->size = 0;
        decode_core(cpu, insn, size, size);
        slot->linear = linear;
        slot->size   = size;
    }
    // Where it starts belongs to this run of it, not to the cached decoding
    insn->start_eip = cpu->cur.start_eip;
    insn->start_esp = cpu->cur.start_esp;
    return insn;
}
/* Use modr/m and sib bytes to decode effective address of operand */
u32 decode_effective_address(CPU *cpu, const X86Insn *insn) {
    if(cpu == NULL) return 0;
    u32 base = 0, index = 0, ea = 0;
    // branch on the address size first
    if(insn->addrsize == SIZE_WORD) {                                                   // 16-bits addressing mode
        if(insn->modrm.rm == 6 && insn->modrm.mod == 0)                                 // if rm=6 and mod=0 -> disp16 is the whole address
            return insn->disp & 0xFFFF;                                                 // mask the disp to 16-bits
        base = cpu_get_reg(cpu,  rm_16bit_base_encoding[insn->modrm.rm], SIZE_WORD);    // Get the base from the value of the register
        if(rm_16bit_index_encoding[insn->modrm.rm] != REG_NONE)                         // If the idx encoding is valid, get the value of the register
            index = cpu_get_reg(cpu, rm_16bit_index_encoding[insn->modrm.rm], SIZE_WORD);
    } else if (insn->addrsize == SIZE_DWORD) {                                          // 32-bits addressing mode
        if(insn->sib.present) {
            // sib.base and sib.index are the register numbers
            // sib.base=5 and mod=0 means no base
            base = (insn->sib.base == 5 && insn->modrm.mod == 0) ? 0 : cpu->gpr[insn->sib.base];
            if(insn->sib.index != 4)                                                    // sib.index=4 means no scaled index
                index = cpu->gpr[insn->sib.index] << insn->sib.scale;
        } else {
            // rm is the register number, no index in this form
            base = (insn->modrm.mod == 0 && insn->modrm.rm == 5) ? 0 : cpu->gpr[insn->modrm.rm];
        }
    }
    ea = base + index + insn->disp;                 // calculate effective address
    if(insn->addrsize == SIZE_WORD) ea &= 0xFFFF;   // mask to word size value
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
/* Get the operand size based on the operant type */
u8 spec_size(u8 opspec, X86Insn *insn) {
    switch(opspec) {
        case OPS_Eb: case OPS_Gb: case OPS_Ib: case OPS_Jb:
        case OPS_Ob: case OPS_Xb: case OPS_Yb: case OPS_Zb: case OPS_Ibs:
            // b
            return 1;
        case OPS_Ew: case OPS_Gw: case OPS_Iw: case OPS_Sw:
            // w
            return 2;
        case OPS_Ed: case OPS_Cd: case OPS_Dd: case OPS_Td: case OPS_Rd:
            // d
            return 4;
        case OPS_Ev: case OPS_Gv: case OPS_Iv: case OPS_Jv:
        case OPS_Ov: case OPS_Xv: case OPS_Yv: case OPS_Zv:
            // v
            return insn->opsize;
        default:
            return 0;
    }
}
u8 spec_addr(u8 opspec) {
    switch(opspec) {
        case OPS_Eb: case OPS_Ev: case OPS_Ew: case OPS_Ed:         // ModR/M r/m: reg or mem
            return OPG_E;
        case OPS_Gb: case OPS_Gv: case OPS_Gw:                      // ModR/M reg field
            return OPG_G;
        case OPS_Ib: case OPS_Iv: case OPS_Iw: case OPS_Ibs:        // immediates (Ibs = sign-extended byte)
            return OPG_I;
        case OPS_Jb: case OPS_Jv:                                   // relative offsets
            return OPG_J;
        case OPS_Ap:                                                // far pointer immediate
            return OPG_A;
        case OPS_Ob: case OPS_Ov:                                   // moffs
            return OPG_O;
        case OPS_M: case OPS_Ma: case OPS_Mp: case OPS_Ms: case OPS_Mq: // memory-only forms (LEA, BOUND, LxS, LGDT/LIDT, x87)
            return OPG_M;
        case OPS_Sw:                                                // segment register in reg field
            return OPG_S;
        case OPS_Cd: 
            return OPG_C;
        case OPS_Dd: 
            return OPG_D;
        case OPS_Td:
            return OPG_T;
        case OPS_Rd:                                                // general register in r/m (mod must be 11)
            return OPG_R;
        case OPS_Xb: case OPS_Xv:                                   // DS:[E]SI string source
            return OPG_X;
        case OPS_Yb: case OPS_Yv:                                   // ES:[E]DI string destination
            return OPG_Y;
        case OPS_Zb: case OPS_Zv:                                   // register encoded in opcode bits 2:0
            return OPG_Z;
        case OPS_AL: case OPS_eAX: case OPS_DX: case OPS_CL: case OPS_1: // fixed operands
            return OPG_REG;
        case OPS_ES: case OPS_CS: case OPS_SS: case OPS_DS: case OPS_FS: case OPS_GS:
            return OPG_SEG;
        default:
            return OPG_NONE;
    }
}
void decode_operands(CPU *cpu, X86Insn *insn) {
    // Reset imm, imm2, and op_count
    insn->imm = 0;  insn->imm_size = 0;
    insn->imm2 = 0; insn->imm2_size = 0;
    insn->op_count = 0;
    // Walk entry->operands[0..2] and fill one Operand per spec
    // Immediates are fetched, because they come after the displacement and in operand order
    for(int i=0; i<3; i++) {
        u8 spec = insn->entry->operands[i];
        Operand *ops = &insn->ops[i];
        *ops = (Operand) {0};     // clear ops
        if(spec == OPS_NONE) return;
        // build ops[i] from spec
        switch(spec) {
            case OPS_Eb: case OPS_Ev: case OPS_Ew: case OPS_Ed:  
            case OPS_M:  case OPS_Ma: case OPS_Mp:  case OPS_Ms:  case OPS_Mq: {
                // r/m family
                ops->size = spec_size(spec, insn);
                if (insn->modrm.mod == 3) {
                    // For OPS_E* specs
                    if(spec == OPS_Eb || spec == OPS_Ev || spec == OPS_Ew || spec == OPS_Ed) {
                        ops->kind = (ops->size == 1) ? OPK_REG8 : OPK_REG;
                        ops->reg = insn->modrm.rm;
                    } else {
                    // For OPS_M* specs, it is memory only
                        decode_fail(cpu, EXC_UD);
                    }
                    break;
                } 
                ops->kind = OPK_MEM;
                ops->ea = decode_effective_address(cpu, insn);
                ops->seg = (insn->seg_override == SEG_NONE) ? decode_default_segment(insn) : insn->seg_override;
                break;
            }
            case OPS_Sw: case OPS_Cd: case OPS_Dd: case OPS_Td:   
            case OPS_Rd: case OPS_Gb: case OPS_Gv: case OPS_Gw: {
                // Set the ops size
                ops->size = spec_size(spec, insn);
                // Special reg
                // fill OPK_SREG / OPK_CREG / OPK_DREG / OPK_TREG
                if(spec == OPS_Sw)      ops->kind = OPK_SREG;
                else if(spec == OPS_Cd) ops->kind = OPK_CREG;
                else if(spec == OPS_Dd) ops->kind = OPK_DREG;
                else if(spec == OPS_Td) ops->kind = OPK_TREG;
                // Ordinary reg fields
                // OPS_Rd register only regardless of mod value
                // OPS_G* register field
                else                    ops->kind = (ops->size == 1) ? OPK_REG8 : OPK_REG;
                // For Rd, it uses modrm.rmm
                ops->reg = (spec == OPS_Rd) ? 
                    insn->modrm.rm : insn->modrm.reg;
                break;
            }
            case OPS_Zb: case OPS_Zv: {
                // Opcode reg
                // fill register, reg = opcode & 7
                ops->size = spec_size(spec, insn);
                ops->kind = (ops->size == 1) ? OPK_REG8 : OPK_REG;
                ops->reg = insn->opcode & 7;
                break;
            }
            case OPS_Ib: case OPS_Iv: case OPS_Iw: case OPS_Ibs: 
            {
                // immediate
                // Fetch in operand order
                // Each fetch goes through decode_fetch, so the 15-byte rule still applies
                u8 size = spec_size(spec, insn);
                u32 raw = decode_fetch(cpu, insn, size);
                if(spec == OPS_Ibs) {
                    // sign-extend raw byte
                    raw = exec_sign_extend(raw, SIZE_BYTE, insn->opsize);
                }
                // First immediate goes to insn->imm/imm_size
                // Second one goes into imm2/imm2_size
                if (insn->imm_size == 0) {
                    insn->imm = raw; insn->imm_size = size;
                } else {
                    insn->imm2 = raw; insn->imm2_size = size;
                }
                // Copy the value into operands too
                ops->imm = raw;
                ops->size = (spec == OPS_Ibs) ? insn->opsize : size;
                ops->kind = OPK_IMM;
                break;
            }
            case OPS_Jb: case OPS_Jv: {
                // relative
                // fetch, sign-extend, OPK_REL
                u8 size = spec_size(spec, insn);
                u32 raw = decode_fetch(cpu, insn, size);
                u32 value = exec_sign_extend(raw, size, SIZE_DWORD);
                
                insn->imm = value;
                insn->imm_size = size;

                ops->kind = OPK_REL;
                ops->imm = value;
                ops->size = insn->opsize;
                break;
            }
            case OPS_Ap: {
                // far pointer
                // fetch offset then selector, OPK_FAR_PTR
                u32 offset = decode_fetch(cpu, insn, insn->opsize);
                u32 selector = decode_fetch(cpu, insn, SIZE_WORD);

                insn->imm = offset;     insn->imm_size = insn->opsize;
                insn->imm2 = selector;  insn->imm2_size = SIZE_WORD;

                ops->kind = OPK_FAR_PTR;
                ops->imm = offset;
                ops->far_sel = selector;
                ops->size = insn->opsize;
                break;
            }
            case OPS_Ob: case OPS_Ov: {
                // Memory offset
                // fetch offset, OPK_MOFFS
                u32 offset = decode_fetch(cpu, insn, insn->addrsize);

                ops->kind = OPK_MOFFS;
                ops->ea = offset;
                ops->seg = (insn->seg_override == SEG_NONE) ? SEG_DS : insn->seg_override;
                ops->size = spec_size(spec, insn);
                break;
            }
            // fixed operands, nothing is fetched
            case OPS_AL: case OPS_CL: {
                ops->kind = OPK_REG8;
                ops->size = SIZE_BYTE;
                ops->reg = (spec == OPS_AL) ? REG_AL : REG_CL;
                break;
            }
            case OPS_eAX: {
                ops->kind = OPK_REG;
                ops->size = insn->opsize;
                ops->reg = REG_EAX;
                break;
            }
            case OPS_DX: {
                ops->kind = OPK_REG;
                ops->size = SIZE_WORD;
                ops->reg = REG_EDX;
                break;
            }
            case OPS_1: {
                ops->kind = OPK_IMM;
                ops->size = SIZE_BYTE;
                ops->imm = 1;
                break;
            }
            case OPS_ES: case OPS_CS: case OPS_SS: case OPS_DS: case OPS_FS: case OPS_GS:
            {
                ops->kind = OPK_SREG; 
                ops->size = SIZE_WORD; 
                if(spec == OPS_ES)      ops->reg = SEG_ES;
                else if(spec == OPS_CS) ops->reg = SEG_CS;
                else if(spec == OPS_SS) ops->reg = SEG_SS;
                else if(spec == OPS_DS) ops->reg = SEG_DS;
                else if(spec == OPS_FS) ops->reg = SEG_FS;
                else if(spec == OPS_GS) ops->reg = SEG_GS;
                break;
            }
            case OPS_Xb: case OPS_Xv: {
                // source, DS:(E)SI
                ops->kind = OPK_STRING;
                ops->size = spec_size(spec, insn);
                ops->reg = REG_ESI;
                ops->seg = (insn->seg_override == SEG_NONE) ? SEG_DS : insn->seg_override;
                break;
            }
            case OPS_Yb: case OPS_Yv: {
                // destination, ES:(E)DI
                ops->kind = OPK_STRING;
                ops->size = spec_size(spec, insn);
                ops->reg = REG_EDI;
                ops->seg = SEG_ES;
                break;
            }
            default: {
                LOG(LOG_ERROR, LOGC_CPU, "decode_operands spec %d is invalid. aborting...", spec);
                abort();
            }
        }
        insn->op_count += 1;
    }
}
int decode_from_bytes(const u8 *bytes, size_t len, u32 eip, bool opsize32, bool addrsize32, X86Insn *insn) {
    src_bytes = bytes;
    src_len = len;
    insn->start_eip = eip;

    if(setjmp(src_fail) != 0) return -1;
    decode_core(NULL, insn, opsize32 ? 4 : 2, addrsize32 ? 4 : 2);
    
    return insn->len;
}
