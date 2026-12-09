#ifndef open386_ASM_FIXTURE_H
#define open386_ASM_FIXTURE_H
#include "cpu/cpu.h"
#include "mem/memory.h"
#include "io/ioport.h"

/* Fixture state */
static CPU cpu;
static CPUHooks hooks;
static PhysicalMemory mem;
static IOBus io;

/* Shared common function used across unit tests */
/* Load code to memory starting on eip with n bytes. */
__attribute__((unused)) static void load_code(CPU *cpu, u32 eip, u8 *bytes, u8 n) {
    cpu->eip = eip;
    for(u8 i=0; i<n; i++)
        mem_write8(cpu->mem, eip+i, bytes[i]);
}
/* Write ivt entry to ivt table */
__attribute__((unused)) static void write_ivt_entry(CPU *cpu, u32 segment, u32 offset, u8 vector) {
    u32 entry_address = cpu->idtr.base + vector * 4;
    mem_write16(cpu->mem, entry_address,     offset);   // write to offset first
    mem_write16(cpu->mem, entry_address+2,   segment);  // then write to segment
}

/* Fixture initialization */
static void fixture_init(u32 ram_bytes, const char *path) {
    if (mem_init(&mem, ram_bytes) != 0) {
        LOG(LOG_ERROR, LOGC_MACHINE, "cpu fixture initialization failed on mem_init.");
        abort();
    }
    iobus_init(&io);
    hooks = (CPUHooks) {
        .ctx = NULL,
        .intr_ack = NULL,
        .halt = NULL,
        .shutdown = NULL,
        .code_fetch_hook = NULL,
    };
    if (cpu_init(&cpu, &cpu_model_i386dx, &mem, &io, &hooks) != 0) {
        LOG(LOG_ERROR, LOGC_MACHINE, "cpu fixture initialization on cpu_init.");
        abort();
    }
    // Put the CPU in a known real-mode state
    segment_load_real_mode(&cpu, SEG_ES, 0);
    segment_load_real_mode(&cpu, SEG_CS, 0);
    segment_load_real_mode(&cpu, SEG_SS, 0);
    segment_load_real_mode(&cpu, SEG_DS, 0);

    // fill 0x0400..0x04FF with F4
    for(u32 addr=0x0400; addr <= 0x04FF; addr++)
        mem_write8(cpu.mem, addr, 0xF4);
    
    // for v in 0..255: IVT[v] = 0000:(0x0400 + v)
    cpu.idtr.base = 0x0;                // set ivt table base and limit
    cpu.idtr.limit = 0x03FF;
    for(u32 v=0; v<0x100; v++)
        write_ivt_entry(&cpu, 0x0000, 0x0400+v, v);

    // fill the results area with 0xCC
    for(u32 addr=0x0600; addr < 0x7C00; addr++)
        mem_write8(cpu.mem, addr, 0xCC);

    // read the file into memory at 0x7C00
    FILE *f = fopen(path, "rb");
    if(f == NULL) {
        LOG(LOG_ERROR, LOGC_MACHINE, "cpu fixture cannot read the file.");
        abort();
    }
    static u8 buf[0x1000];
    size_t n = fread(buf, 1, sizeof(buf), f);
    if(n == 0) {
        LOG(LOG_ERROR, LOGC_MACHINE, "empty or unreadable file");
        abort();
    } else if (!feof(f)) {
        LOG(LOG_ERROR, LOGC_MACHINE, "test binary is too large (must be at most 4096 bytes)");
        abort(); 
    }
    fclose(f);
    mem_write_block(cpu.mem, 0x7C00, buf, n);

    // ESP, EFLAGS to known values
    cpu.eip = 0x7C00;
    cpu.gpr[REG_ESP] = 0x7C00;
    cpu.eflags = EFLAGS_RESET_VALUE;
}

/* Fixture cleanup */
static void fixture_destroy(void) {
    mem_destroy(&mem);
}
#endif