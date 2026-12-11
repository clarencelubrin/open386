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

/* Test FIFO device on ports 0xE0..0xE7, so asm tests can see port data.
 *   0xE0 write: push `size` bytes, little-endian.   read: pop `size` bytes (0xEE when empty).
 *   0xE4 read:  number of bytes queued.             write: empty the FIFO.
 * Ports 0xE1..0xE3 belong to the same handler so word/dword accesses at 0xE0
 * reach it in one call instead of being split per byte. */
#define TEST_FIFO_PORT  0xE0
#define TEST_COUNT_PORT 0xE4
static struct { u8 buf[256]; u8 head, tail; u16 count; } test_fifo;

static u32 test_fifo_read(void *ctx, u16 port, u8 size) {
    (void) ctx;
    if(port == TEST_COUNT_PORT) return test_fifo.count;
    if(port != TEST_FIFO_PORT) return 0;
    u32 v = 0;
    for(u8 i = 0; i < size; i++) {
        u8 b = 0xEE;
        if(test_fifo.count > 0) {
            b = test_fifo.buf[test_fifo.head++];
            test_fifo.count--;
        }
        v |= (u32) b << (8 * i);
    }
    return v;
}
static void test_fifo_write(void *ctx, u16 port, u8 size, u32 value) {
    (void) ctx;
    if(port == TEST_COUNT_PORT) {
        test_fifo.head = test_fifo.tail = 0;
        test_fifo.count = 0;
        return;
    }
    if(port != TEST_FIFO_PORT) return;
    for(u8 i = 0; i < size && test_fifo.count < sizeof(test_fifo.buf); i++) {
        test_fifo.buf[test_fifo.tail++] = (u8) (value >> (8 * i));
        test_fifo.count++;
    }
}

/* Test interrupt controller on ports 0xD0..0xD3, so asm tests can raise
 * hardware interrupts at a known instruction.
 *   0xD0 write: raise INTR with vector = value (level stays up until acknowledged)
 *   0xD1 read:  number of interrupt-acknowledge cycles so far
 *   0xD2 write: raise NMI
 *   0xD3 write: raise NMI and INTR (vector = value) in the same instruction
 * The CPU's intr_ack hook returns the vector and lowers the line, like an 8259A. */
#define TEST_PIC_PORT 0xD0
static struct { u8 vector; u8 acks; } test_pic;

static u32 test_pic_read(void *ctx, u16 port, u8 size) {
    (void) ctx; (void) size;
    if(port == TEST_PIC_PORT + 1) return test_pic.acks;
    return 0;
}
static void test_pic_write(void *ctx, u16 port, u8 size, u32 value) {
    (void) ctx; (void) size;
    switch(port - TEST_PIC_PORT) {
        case 0: test_pic.vector = (u8) value; cpu_set_intr(&cpu, true); break;
        case 2: cpu_raise_nmi(&cpu); break;
        case 3: test_pic.vector = (u8) value; cpu_set_intr(&cpu, true); cpu_raise_nmi(&cpu); break;
        default: break;
    }
}
static u8 test_pic_intr_ack(void *ctx) {
    (void) ctx;
    test_pic.acks++;
    cpu_set_intr(&cpu, false);
    return test_pic.vector;
}

/* Fixture initialization */
static void fixture_init(u32 ram_bytes, const char *path) {
    if (mem_init(&mem, ram_bytes) != 0) {
        LOG(LOG_ERROR, LOGC_MACHINE, "cpu fixture initialization failed on mem_init.");
        abort();
    }
    iobus_init(&io);
    iobus_register(&io, TEST_FIFO_PORT, 8, test_fifo_read, test_fifo_write, NULL, "test-fifo");
    iobus_register(&io, TEST_PIC_PORT, 4, test_pic_read, test_pic_write, NULL, "test-pic");
    hooks = (CPUHooks) {
        .ctx = NULL,
        .intr_ack = test_pic_intr_ack,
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