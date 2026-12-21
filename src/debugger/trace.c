// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Trace *********************************************
 * @file trace.c
 * @author Lubrin, Clarence, U.
 * @details Trace writer.
 *          Instruction line: CS:EIP  bytes  disasm  [EAX=… EFLAGS=… CPL=n MODE=x when TRACE_REGS is on]
 *          The instruction text comes from debugger/disasm.c.
 */
#include <stdarg.h>
#include <string.h>
#include "debugger/trace.h"
#include "debugger/disasm.h"
#include "cpu/cpu.h"

static const struct { const char *name; u32 bit; } trace_names[] = {
    { "cpu",  TRACE_CPU  }, { "regs", TRACE_REGS }, { "int",  TRACE_INT  },
    { "io",   TRACE_IO   }, { "pf",   TRACE_PF   }, { "task", TRACE_TASK },
    { "bios", TRACE_BIOS }, { "dev",  TRACE_DEV  }, { "mode", TRACE_MODE },
};

static const char *mode_name(enum cpu_mode mode) {
    switch(mode) {
        case CPU_MODE_REAL:      return "REAL";
        case CPU_MODE_PROTECTED: return "PROT";
        case CPU_MODE_V8086:     return "V86";
        default:                 return "?";
    }
}
/* Line buffer helpers. The caller sizes the buffer for the longest line, so there is no bounds check here. */
static inline char *put_str(char *p, const char *s) {
    while(*s) *p++ = *s++;
    return p;
}
/* %04X and %08X */
static inline char *put_hex(char *p, u32 v, int digits) {
    static const char hex[] = "0123456789ABCDEF";
    for(int shift = (digits - 1) * 4; shift >= 0; shift -= 4) *p++ = hex[(v >> shift) & 0xF];
    return p;
}
static inline char *put_field(char *p, const char *name, u32 v, int digits) {
    p = put_str(p, name);
    return put_hex(p, v, digits);
}
#define REGS_TEXT_MAX 192   // the register fields are 176 characters
/* Register fields in the order of `qemu-system-i386 -d cpu`: EAX EBX ECX EDX ESI EDI EBP ESP, then the segments */
static char *put_registers(char *p, const CPU *cpu) {
    // Reading EFLAGS computes the lazy status flags. That changes where they are stored, not their value,
    // so the CPU the caller sees is the same before and after.
    u32 eflags = cpu_get_eflags((CPU *) cpu);
    p = put_field(p, "EAX=",  cpu->gpr[REG_EAX], 8);
    p = put_field(p, " EBX=", cpu->gpr[REG_EBX], 8);
    p = put_field(p, " ECX=", cpu->gpr[REG_ECX], 8);
    p = put_field(p, " EDX=", cpu->gpr[REG_EDX], 8);
    p = put_field(p, " ESI=", cpu->gpr[REG_ESI], 8);
    p = put_field(p, " EDI=", cpu->gpr[REG_EDI], 8);
    p = put_field(p, " EBP=", cpu->gpr[REG_EBP], 8);
    p = put_field(p, " ESP=", cpu->gpr[REG_ESP], 8);
    p = put_field(p, " ES=",  cpu->seg[SEG_ES].selector, 4);
    p = put_field(p, " CS=",  cpu->seg[SEG_CS].selector, 4);
    p = put_field(p, " SS=",  cpu->seg[SEG_SS].selector, 4);
    p = put_field(p, " DS=",  cpu->seg[SEG_DS].selector, 4);
    p = put_field(p, " FS=",  cpu->seg[SEG_FS].selector, 4);
    p = put_field(p, " GS=",  cpu->seg[SEG_GS].selector, 4);
    p = put_field(p, " EFLAGS=", eflags, 8);
    p = put_str(p, " CPL=");
    *p++ = (char) ('0' + (cpu_get_cpl(cpu) & 3));
    p = put_str(p, " MODE=");
    return put_str(p, mode_name(cpu_current_mode(cpu)));
}
/* "CS:EIP  " in front of every line */
static inline char *put_address(char *p, u16 cs, u32 eip) {
    p = put_hex(p, cs, 4);
    *p++ = ':';
    p = put_hex(p, eip, 8);
    *p++ = ' ';
    *p++ = ' ';
    return p;
}

int trace_open(Trace *t, const char *path, u32 mask) {
    if(t == NULL) return -1;
    *t = (Trace) {0};
    if(path == NULL || strcmp(path, "-") == 0) {
        t->out = stderr;            // no file given: same place as the log
    } else {
        t->out = fopen(path, "w");
        if(t->out == NULL) return -1;
        t->owns_file = true;
    }
    t->mask = mask;
    return 0;
}
void trace_close(Trace *t) {
    if(t == NULL || t->out == NULL) return;
    if(t->owns_file) fclose(t->out);
    else             fflush(t->out);
    *t = (Trace) {0};
}
bool trace_enabled(const Trace *t, u32 flag) {
    return t != NULL && t->out != NULL && (t->mask & flag) != 0;
}
/* Call it after the instruction is decoded and before its handler runs: the registers are then the state
 * the instruction starts from, and CS still belongs to insn->start_eip. */
void trace_instruction(Trace *t, const CPU *cpu, const X86Insn *insn) {
    if(!trace_enabled(t, TRACE_CPU) || cpu == NULL || insn == NULL) return;
    static const DisasmOptions opts = { .show_bytes = true, .uppercase = true, .resolved_ea = true };
    enum { TEXT_MAX = 160 };
    char line[16 + TEXT_MAX + 2 + REGS_TEXT_MAX + 2];
    char *p = put_address(line, cpu->seg[SEG_CS].selector, insn->start_eip);

    // The instruction text goes straight into the line
    char *text = p;
    if(disasm_insn(insn, &opts, text, TEXT_MAX) < 0) p = put_str(text, "???");
    else                                             p = text + strlen(text);

    if(t->mask & TRACE_REGS) {
        while(p < text + 64) *p++ = ' ';        // registers start in the same column on every line
        *p++ = ' ';
        *p++ = ' ';
        p = put_registers(p, cpu);
    }
    *p++ = '\n';
    fwrite(line, 1, (size_t) (p - line), t->out);
    t->lines++;
}
void trace_registers(Trace *t, const CPU *cpu) {
    if(!trace_enabled(t, TRACE_REGS) || cpu == NULL) return;
    char line[16 + REGS_TEXT_MAX + 2];
    char *p = put_address(line, cpu->seg[SEG_CS].selector, cpu->eip);
    p = put_registers(p, cpu);
    *p++ = '\n';
    fwrite(line, 1, (size_t) (p - line), t->out);
    t->lines++;
}
/* Free-form line. There is no flag argument: the caller checks trace_enabled() with its own category first. */
void trace_event(Trace *t, const CPU *cpu, const char *fmt, ...) {
    if(t == NULL || t->out == NULL || fmt == NULL) return;
    if(cpu != NULL)
        fprintf(t->out, "%04X:%08X  ", cpu->seg[SEG_CS].selector, cpu->eip);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(t->out, fmt, ap);
    va_end(ap);
    fputc('\n', t->out);
    t->lines++;
}
void trace_io(Trace *t, bool is_write, u16 port, u8 size, u32 value) {
    if(!trace_enabled(t, TRACE_IO)) return;
    // value width follows the access size: 2, 4 or 8 hex digits
    fprintf(t->out, "IO %s port=%04X size=%u value=%0*X\n", is_write ? "OUT" : "IN ", port, size,
            size * 2, value);
    t->lines++;
}
/* 
 * "cpu,int,io" -> bits. "all" sets every bit. A name that is not a category adds nothing, so a single
 * unknown name gives 0. 
 */
u32 trace_parse_mask(const char *spec) {
    u32 mask = 0;
    if(spec == NULL) return 0;
    const char *p = spec;
    while(*p) {
        const char *q = strchr(p, ',');
        size_t n = q ? (size_t) (q - p) : strlen(p);
        if(n == 3 && strncmp(p, "all", 3) == 0) {
            mask = ~0u;
        } else {
            for(size_t i = 0; i < O386_ARRAY_LEN(trace_names); i++)
                if(strlen(trace_names[i].name) == n && strncmp(p, trace_names[i].name, n) == 0) {
                    mask |= trace_names[i].bit;
                    break;
                }
        }
        if(!q) break;
        p = q + 1;
    }
    return mask;
}
